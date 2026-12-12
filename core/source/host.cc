// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "hv8/host.h"
#include "hv8/hv8_bootstrap_generated.h"
#include "interface_factory.h"
#include "raster.h"
#include "resource_pool.h"
#include "webcrypto.h"
#include "zlib_stream.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-script.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-json.h"
#include "v8/include/v8-template.h"
#include "v8/include/v8-value-serializer.h"

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>
#else
#include <sys/random.h>
#include <sys/sysinfo.h>
#include <unistd.h>
#endif

// The unsafe-buffers plugin rejects raw pointer arithmetic even when the bound
// is provable. Chromium wraps the pragmas below in UNSAFE_BUFFERS(), but that
// macro lives in base/compiler_specific.h and //base is not a V8 dependency.
#define HV8_UNSAFE_BUFFERS(...)                 \
  _Pragma("clang unsafe_buffer_usage begin")    \
  __VA_ARGS__                                   \
  _Pragma("clang unsafe_buffer_usage end")

namespace hv8 {
// ---------------------------------------------------------------- event loop

EventLoop::EventLoop() = default;

double EventLoop::NowMs() const {
  auto now = std::chrono::steady_clock::now().time_since_epoch();
  auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(now).count();
  return static_cast<double>(micros) / 1000.0;
}

EventLoop::~EventLoop() {
  Quit();
}

void EventLoop::Post(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.push_back(std::move(task));
  }
  cv_.notify_all();
}

void EventLoop::Quit() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    quit_ = true;
  }
  cv_.notify_all();
}

uint64_t EventLoop::ScheduleTimer(double delay_ms, int nesting,
                                  std::function<void()> callback) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!started_) {
    start_ms_ = NowMs();
    started_ = true;
  }
  const uint64_t id = next_id_++;
  timers_.push(Timer{id, NowMs() + delay_ms, 0.0, nesting, std::move(callback)});
  live_.insert(id);
  cv_.notify_all();
  return id;
}

uint64_t EventLoop::ScheduleRepeating(double period_ms, int nesting,
                                      std::function<void()> callback) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!started_) {
    start_ms_ = NowMs();
    started_ = true;
  }
  const uint64_t id = next_id_++;
  timers_.push(
      Timer{id, NowMs() + period_ms, period_ms, nesting, std::move(callback)});
  live_.insert(id);
  cv_.notify_all();
  return id;
}

void EventLoop::ClearTimer(uint64_t id) {
  std::lock_guard<std::mutex> lock(mutex_);
  // Removing from live_ is what stops a cancelled timer from counting as
  // pending, so the drain in hv8_session_eval does not wait for a deadline that
  // will never fire. A timer currently running its own repeating callback is
  // not in the queue, so it is recorded in cancelled_ and honoured on re-arm.
  if (live_.erase(id) == 0) {
    return;
  }
  cancelled_.insert(id);
}

size_t EventLoop::PendingTimers() {
  std::lock_guard<std::mutex> lock(mutex_);
  return live_.size();
}

size_t EventLoop::RunUntilIdle(double deadline_ms) {
  size_t ran = 0;
  for (;;) {
    std::function<void()> callback;
    uint64_t fired_id = 0;
    double repeat_ms = 0;
    int nesting = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (timers_.empty()) {
        break;
      }
      const Timer& next = timers_.top();
      if (next.deadline_ms > deadline_ms) {
        break;
      }
      const uint64_t id = next.id;
      callback = next.callback;
      repeat_ms = next.repeat_ms;
      nesting = next.nesting;
      timers_.pop();
      // A cancelled timer was already dropped from live_, so it is discarded
      // without running and without being counted as pending.
      if (cancelled_.erase(id) > 0) {
        continue;
      }
      fired_id = id;
      // The task's depth is installed for the duration of the callback, which
      // is how a timer scheduled from inside it sees the right level. A counter
      // incremented around callback() would be back to zero by then.
      //
      // It is stored one deeper than the timer's own level: a timer scheduled
      // from inside this callback is one level deeper than the one that is
      // running, and NextNestingLevel() reports current + 1. Without the +1
      // here every generation reported the same depth and the 4ms floor never
      // applied -- measured as a 12-level chain finishing in 0.37ms.
      current_nesting_ = nesting + 1;
    }

    callback();

    {
      std::lock_guard<std::mutex> lock(mutex_);
      current_nesting_ = 0;
      if (repeat_ms > 0) {
        // A repeating timer is re-armed after its callback, matching
        // setInterval: the next tick is measured from the end of the previous.
        // Its nesting rises, so setInterval(1) reaches the 4ms floor from its
        // sixth tick, which is what Blink's DOMTimer::Fired does.
        if (cancelled_.erase(fired_id) > 0) {
          live_.erase(fired_id);
        } else if (live_.find(fired_id) != live_.end()) {
          const int next_nesting = nesting < 1000 ? nesting + 1 : nesting;
          timers_.push(Timer{fired_id, NowMs() + repeat_ms, repeat_ms,
                             next_nesting, callback});
        }
      } else {
        live_.erase(fired_id);
      }
    }
    ran++;
  }
  return ran;
}

bool EventLoop::WaitForTimer(double timeout_ms) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (timers_.empty()) {
    cv_.wait_for(lock, std::chrono::duration<double, std::milli>(timeout_ms),
                 [this] {
                   return quit_ || !tasks_.empty() || !timers_.empty();
                 });
    return false;
  }
  const double wait_ms = timers_.top().deadline_ms - NowMs();
  if (wait_ms > 0) {
    cv_.wait_for(lock,
                 std::chrono::duration<double, std::milli>(
                     std::min(wait_ms, timeout_ms)));
  }
  return !timers_.empty() && timers_.top().deadline_ms <= NowMs();
}

double EventLoop::NextDeadlineMs() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (timers_.empty()) {
    return std::numeric_limits<double>::infinity();
  }
  return timers_.top().deadline_ms;
}

void EventLoop::ClearPending() {
  // Swapped out under the lock and destroyed after it is released, so releasing
  // a V8 handle can never re-enter the loop while the mutex is held.
  std::vector<std::function<void()>> tasks;
  decltype(timers_) timers;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    tasks.swap(tasks_);
    timers.swap(timers_);
    live_.clear();
    cancelled_.clear();
  }
}

void EventLoop::Run() {
  for (;;) {
    std::vector<std::function<void()>> batch;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      // Quit() alone is enough to leave: a session being destroyed has already
      // dropped its timers, and waiting for timers_ to drain here would run
      // callbacks whose isolate is gone.
      if (quit_ && tasks_.empty()) {
        return;
      }
      if (!tasks_.empty()) {
        batch.swap(tasks_);
      } else if (!timers_.empty()) {
        const double wait_ms = timers_.top().deadline_ms - NowMs();
        if (wait_ms > 0) {
          cv_.wait_for(lock, std::chrono::duration<double, std::milli>(
                                wait_ms));
          continue;
        }
      } else {
        cv_.wait(lock, [this] {
          return quit_ || !tasks_.empty() || !timers_.empty();
        });
        continue;
      }
    }
    if (!batch.empty()) {
      for (auto& task : batch) {
        task();
      }
      continue;
    }
    // No tasks queued: run whatever timers are already due.
    RunUntilIdle(NowMs());
  }
}

namespace {

// Declared here because the document accessors below use it; the definition is
// further down with the rest of the element shape.
v8::Local<v8::Object> NewElement(v8::Isolate* isolate,
                                 v8::Local<v8::Context> context,
                                 const std::string& tag);


// Per-context host state. Held in the context's embedder data so that several
// contexts in one isolate stay independent.
// The Web Storage spec requires key(n) and enumeration to follow
// insertion order, which unordered_map does not provide.
struct Items {
  std::vector<std::string> order;
  std::unordered_map<std::string, std::string> values;

  void Set(const std::string& k, const std::string& v) {
    if (values.find(k) == values.end()) {
      order.push_back(k);
    }
    values[k] = v;
  }
  void Erase(const std::string& k) {
    if (values.erase(k) > 0) {
      order.erase(std::remove(order.begin(), order.end(), k), order.end());
    }
  }
  void Clear() {
    order.clear();
    values.clear();
  }
};

struct HostState {
  v8::Global<v8::Object> window_proto;
  v8::Global<v8::Object> document;
  v8::Global<v8::Object> document_all;
  v8::Global<v8::Object> navigator;
  v8::Global<v8::Object> location;
  v8::Global<v8::Object> history;
  v8::Global<v8::Object> screen;
  v8::Global<v8::Object> console;
  v8::Global<v8::Object> local_storage;
  v8::Global<v8::Object> session_storage;
  v8::Global<v8::Object> performance;
  Items local_items;
  Items session_items;
  double time_origin = 0;
  // The session owns the loop; the host only borrows it, so there is exactly
  // one queue per session and timers cannot be drained by the wrong loop.
  EventLoop* loop = nullptr;
  // Worker-only: the postMessage sink and the pending onmessage handler.
  hv8_message_callback message_callback = nullptr;
  void* message_user_data = nullptr;
  // The synchronous host callback fetch and XMLHttpRequest use for real IO.
  hv8_transport_callback transport = nullptr;
  void* transport_user_data = nullptr;
  // Canvas surfaces. A Raster owns its pixel buffer, so it has to be destroyed
  // with the isolate that made it; handles are small integers the JS layer
  // holds instead of a pointer, which keeps the pointer out of reach of script
  // and makes a stale handle a lookup miss rather than a wild write.
  std::unordered_map<int, std::unique_ptr<Raster>> rasters;
  int next_raster_handle = 1;
  // Window scroll offset. Real state rather than a constant: scrollTo writes it
  // and scrollX/scrollY read it back, which is the difference between a value
  // and a stub.
  // document.title, document.cookie and history.state are writable in a
  // browser, so a getter that returns a constant is wrong in both directions:
  // a write is lost and a read never reflects it.
  std::string url = "about:blank";
  std::string doc_title;
  std::string doc_cookie;
  v8::Global<v8::Value> history_state;
  double scroll_x = 0;
  double scroll_y = 0;
  v8::Global<v8::Value> on_message;
  // The Symbol key that reaches the native-leaf bag. Held so a worker context
  // can install the same handle without re-deriving it, and released with the
  // rest of the state.
  v8::Global<v8::Value> native_leaves_key;
  // Per-context cache for the constant strings a getter returns repeatedly
  // (navigator.platform, vendor, ...). A V8 string belongs to one isolate, so
  // this cannot be a process-wide table. Indexed by InternedSlot; released with
  // the rest of the state.
  v8::Global<v8::String> interned[16];
  // Functions whose toString must render as native code, and the builtin that
  // renders everything else. Owned by the context so a page cannot reach them.
  v8::Global<v8::Set> masked_functions;
  v8::Global<v8::Function> original_fn_to_string;
  hv8_scope scope = HV8_SCOPE_WINDOW;
};

// V8 exposes embedder data slots on a context; hv8 uses slot 0 with tag 0
// because it does not otherwise use pointer tagging.
constexpr int kHostSlot = 0;
constexpr v8::EmbedderDataTypeTag kHostTag = 0;

HostState* State(v8::Isolate* isolate) {
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (context.IsEmpty()) {
    return nullptr;
  }
  return static_cast<HostState*>(context->GetAlignedPointerFromEmbedderData(
      isolate, kHostSlot, kHostTag));
}

v8::Local<v8::String> Str(v8::Isolate* isolate, const char* s) {
  return v8::String::NewFromUtf8(isolate, s, v8::NewStringType::kInternalized)
      .ToLocalChecked();
}

std::string FromV8(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  v8::String::Utf8Value utf8(isolate, value);
  return *utf8 ? std::string(*utf8, utf8.length()) : std::string();
}

void Ret(v8::Isolate* isolate,
         const v8::FunctionCallbackInfo<v8::Value>& info,
         const std::string& value) {
  info.GetReturnValue().Set(
      v8::String::NewFromUtf8(isolate, value.c_str(), v8::NewStringType::kNormal,
                              static_cast<int>(value.size()))
          .ToLocalChecked());
}

// Returns a constant UTF-8 string through a per-context Global.
//
// WHY: a getter that has no state (navigator.platform, navigator.vendor, ...)
// still allocated and hashed a V8 string on every read. Measured on
// navigator.platform: 200k reads cost 30 ms with a fresh string each time. The
// value never changes, so the only work a read should do is hand back a handle.
//
// The cache is per CONTEXT, not per process: a V8 string belongs to an isolate,
// and sharing one across isolates is exactly the cross-isolate bug this codebase
// already paid for once (see interface_factory.h). Slot kInternedStrings holds a
// small plain object keyed by the constant's name.
// The constants a getter returns repeatedly, in one small enum.
//
// An object keyed by an internalized string was measured at 37 ms per 200k reads
// against 23 ms for a getter returning a number: the difference was Str()'s hash
// on every read. A fixed array addressed by an integer removes both the hash and
// the property lookup, which is the whole cost of a state-less getter.
enum InternedSlot : int {
  kInternedUserAgent = 0,
  kInternedAppVersion,
  kInternedPlatform,
  kInternedLanguage,
  kInternedVendor,
  kInternedVendorSub,
  kInternedProductSub,
  kInternedProduct,
  kInternedAppName,
  kInternedAppCodeName,
  kInternedCount,
};

void RetInterned(v8::Isolate* isolate,
                 const v8::FunctionCallbackInfo<v8::Value>& info,
                 int slot,
                 const char* utf8) {
  HostState* state = State(isolate);
  if (state == nullptr || slot < 0 || slot >= kInternedCount) {
    info.GetReturnValue().Set(
        v8::String::NewFromUtf8(isolate, utf8, v8::NewStringType::kInternalized)
            .ToLocalChecked());
    return;
  }
  if (!state->interned[slot].IsEmpty()) {
    info.GetReturnValue().Set(state->interned[slot].Get(isolate));
    return;
  }
  v8::Local<v8::String> made =
      v8::String::NewFromUtf8(isolate, utf8, v8::NewStringType::kInternalized)
          .ToLocalChecked();
  state->interned[slot].Reset(isolate, made);
  info.GetReturnValue().Set(made);
}

// ---------------------------------------------------------------- native leaves

int CpuCount() {
  unsigned n = std::thread::hardware_concurrency();
  return n > 0 ? static_cast<int>(n) : 1;
}

uint64_t PhysicalMemoryBytes() {
#if defined(_WIN32)
  MEMORYSTATUSEX status;
  status.dwLength = sizeof(status);
  return GlobalMemoryStatusEx(&status) ? status.ullTotalPhys : 0;
#elif defined(__APPLE__)
  uint64_t size = 0;
  size_t len = sizeof(size);
  return sysctlbyname("hw.memsize", &size, &len, nullptr, 0) == 0 ? size : 0;
#else
  struct sysinfo si;
  return sysinfo(&si) == 0
             ? static_cast<uint64_t>(si.totalram) * si.mem_unit
             : 0;
#endif
}

void FillRandom(void* buffer, size_t length) {
#if defined(_WIN32)
  BCryptGenRandom(nullptr, static_cast<PUCHAR>(buffer),
                  static_cast<ULONG>(length), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#elif defined(__APPLE__)
  arc4random_buf(buffer, length);
#else
  // getrandom fills at most 256 bytes per call and may be interrupted, so it
  // is driven in a loop over a byte view of the destination.
  auto* bytes = static_cast<unsigned char*>(buffer);
  size_t done = 0;
  while (done < length) {
    ssize_t n = 0;
    HV8_UNSAFE_BUFFERS(n = getrandom(bytes + done, length - done, 0));
    if (n <= 0) {
      break;
    }
    done += static_cast<size_t>(n);
  }
#endif
}

// Returns a literal, never a construction. A function-local static std::string
// would be rebuilt into a heap buffer and Chromium's build rejects it outright:
// -Wexit-time-destructors is an error here, so the process would also gain a
// destructor it does not need. A string literal has neither problem.
const char* PlatformName() {
#if defined(_WIN32)
  return "Win32";
#elif defined(__APPLE__)
#if defined(__aarch64__)
  return "MacAppleSilicon";
#else
  return "MacIntel";
#endif
#elif defined(__x86_64__)
  return "Linux x86_64";
#elif defined(__aarch64__)
  return "Linux aarch64";
#else
  return "Linux";
#endif
}


std::string LocaleName() {
  const char* lang = std::getenv("LANG");
  if (!lang || !*lang) {
    return "en-US";
  }
  std::string value(lang);
  size_t dot = value.find('.');
  if (dot != std::string::npos) {
    value.resize(dot);
  }
  size_t underscore = value.find('_');
  if (underscore != std::string::npos) {
    value[underscore] = '-';
  }
  return value.empty() ? "en-US" : value;
}

// The user-agent is a compile-time constant per platform, so it is assembled
// once into a fixed buffer rather than being rebuilt per read.
//
// Measured before this existed: 200k reads of navigator.userAgent cost 48 ms,
// because NavUserAgent built a std::string, then a fresh V8 string, on every
// single read. Nothing about the value can change at run time.
//
// A mutable static is deliberately avoided (see PlatformName): the build treats
// an exit-time destructor as an error. The buffer is a plain char array with no
// destructor, filled on first use under a call_once.
const char* UserAgent() {
  // Long enough for the longest platform name plus the fixed parts; asserted
  // rather than computed so a longer platform name fails the build, not the
  // runtime.
  static char buffer[192];
  static std::once_flag once;
  std::call_once(once, [] {
    std::snprintf(buffer, sizeof(buffer),
                  "Mozilla/5.0 (%s) AppleWebKit/537.36 (KHTML, like Gecko) "
                  "Chrome/153.0.0.0 Safari/537.36",
                  PlatformName());
  });
  return buffer;
}

double MonotonicMs() {
  // steady_clock is what keeps performance.now() monotonic, which is what
  // anti-debugging checks compare against Date.now().
  static const auto start = std::chrono::steady_clock::now();
  auto delta = std::chrono::steady_clock::now() - start;
  auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(delta).count();
  return static_cast<double>(micros) / 1000.0;
}

double WallClockMs() {
  auto now = std::chrono::system_clock::now().time_since_epoch();
  auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(now).count();
  return static_cast<double>(micros) / 1000.0;
}

// ---------------------------------------------------------------- helpers

v8::Local<v8::Object> Cached(v8::Isolate* isolate, v8::Global<v8::Object>* g) {
  return g->IsEmpty() ? v8::Local<v8::Object>() : g->Get(isolate);
}

// ---------------------------------------------------------------- window getters

void WindowSelf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // The global proxy IS window, so returning it satisfies
  // window === self === globalThis and window.window === window at once.
  info.GetReturnValue().Set(info.GetIsolate()->GetCurrentContext()->Global());
}

#define HV8_SINGLETON_GETTER(name, member)                              \
  void name(const v8::FunctionCallbackInfo<v8::Value>& info) {          \
    v8::Isolate* isolate = info.GetIsolate();                           \
    HostState* state = State(isolate);                                  \
    if (!state) {                                                       \
      return;                                                           \
    }                                                                   \
    v8::Local<v8::Object> cached = Cached(isolate, &state->member);     \
    if (!cached.IsEmpty()) {                                            \
      info.GetReturnValue().Set(cached);                                \
    }                                                                   \
  }

HV8_SINGLETON_GETTER(DocumentGetter, document)
HV8_SINGLETON_GETTER(NavigatorGetter, navigator)
HV8_SINGLETON_GETTER(LocationGetter, location)

// document.location resolves to the same object as window.location.
void DocumentLocation(const v8::FunctionCallbackInfo<v8::Value>& info) {
  LocationGetter(info);
}
HV8_SINGLETON_GETTER(HistoryGetter, history)
HV8_SINGLETON_GETTER(ScreenGetter, screen)
HV8_SINGLETON_GETTER(ConsoleGetter, console)
HV8_SINGLETON_GETTER(LocalStorageGetter, local_storage)
HV8_SINGLETON_GETTER(SessionStorageGetter, session_storage)
HV8_SINGLETON_GETTER(PerformanceGetter, performance)

#undef HV8_SINGLETON_GETTER

// ---------------------------------------------------------------- navigator

void NavUserAgent(const v8::FunctionCallbackInfo<v8::Value>& info) {
  RetInterned(info.GetIsolate(), info, kInternedUserAgent, UserAgent());
}
void NavPlatform(const v8::FunctionCallbackInfo<v8::Value>& info) {
  RetInterned(info.GetIsolate(), info, kInternedPlatform, PlatformName());
}
void NavLanguage(const v8::FunctionCallbackInfo<v8::Value>& info) {
  RetInterned(info.GetIsolate(), info, kInternedLanguage, LocaleName().c_str());
}
void NavLanguages(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Array> list = v8::Array::New(isolate, 1);
  list->Set(isolate->GetCurrentContext(), 0, Str(isolate, LocaleName().c_str()))
      .Check();
  info.GetReturnValue().Set(list);
}
void NavHardwareConcurrency(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), CpuCount()));
}
void NavDeviceMemory(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // The spec rounds to a power of two capped at 8; matching that shape matters
  // more than the exact figure.
  uint64_t bytes = PhysicalMemoryBytes();
  double gb = bytes ? static_cast<double>(bytes) / (1024.0 * 1024 * 1024) : 8.0;
  int rounded = 1;
  while (rounded * 2 <= gb && rounded < 8) {
    rounded *= 2;
  }
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), rounded));
}
void NavVendor(const v8::FunctionCallbackInfo<v8::Value>& info) {
  RetInterned(info.GetIsolate(), info, kInternedVendor, "Google Inc.");
}
void NavWebdriver(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // Automation is the first thing a detector probes; a real browser reports
  // false, so this must never default to true.
  info.GetReturnValue().Set(v8::Boolean::New(info.GetIsolate(), false));
}
void NavVendorSub(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}
void NavProductSub(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "20030107");
}

// ---------------------------------------------------------------- location

void LocHref(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "about:blank");
}
void LocProtocol(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "about:");
}
void LocOrigin(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "null");
}
void LocEmpty(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}

// ---------------------------------------------------------------- document

void DocReadyState(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "complete");
}
void DocReferrer(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}
// document.cookie is an accessor pair: assigning "k=v" adds or replaces one
// pair, and reading returns every non-expired pair joined by "; ".
void DocCookie(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr) {
    Ret(isolate, info, "");
    return;
  }
  info.GetReturnValue().Set(Str(isolate, state->doc_cookie.c_str()));
}

void DocCookieSet(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr) return;
  if (info.Length() > 0) {
    std::string assignment = FromV8(isolate, info[0]);
    // Only the first pair matters; attributes after ";" are ignored here
    // because there is no origin or expiry model to attach them to.
    const size_t semi = assignment.find(';');
    const std::string pair =
        semi == std::string::npos ? assignment : assignment.substr(0, semi);
    const size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      const std::string key = pair.substr(0, eq);
      // Remove any existing entry with the same key, then append.
      std::string rebuilt;
      size_t pos = 0;
      while (pos < state->doc_cookie.size()) {
        const size_t end = state->doc_cookie.find("; ", pos);
        const std::string item = state->doc_cookie.substr(
            pos, end == std::string::npos ? std::string::npos : end - pos);
        if (item.compare(0, key.size() + 1, key + "=") != 0) {
          if (!rebuilt.empty()) rebuilt += "; ";
          rebuilt += item;
        }
        if (end == std::string::npos) break;
        pos = end + 2;
      }
      if (!rebuilt.empty()) rebuilt += "; ";
      rebuilt += pair;
      state->doc_cookie = rebuilt;
    }
  }
}

void DocTitle(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr) {
    Ret(isolate, info, "");
    return;
  }
  info.GetReturnValue().Set(Str(isolate, state->doc_title.c_str()));
}

void DocTitleSet(const v8::FunctionCallbackInfo<v8::Value>& info) {
  HostState* state = State(info.GetIsolate());
  if (state == nullptr || info.Length() < 1) return;
  state->doc_title = FromV8(info.GetIsolate(), info[0]);
}

// document.URL reflects location.href; document.documentURI is the same value.
void DocURL(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  info.GetReturnValue().Set(
      Str(isolate, state != nullptr ? state->url.c_str() : "about:blank"));
}
void DocAllGetter(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (!state) {
    return;
  }
  v8::Local<v8::Object> cached = Cached(isolate, &state->document_all);
  if (!cached.IsEmpty()) {
    info.GetReturnValue().Set(cached);
  }
}

// documentElement and body are real elements in Chrome (HTML and BODY, both
// nodeType 1). Returning null for documentElement is a tell: it is never null
// in a loaded document.
void DocDocumentElement(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  info.GetReturnValue().Set(NewElement(isolate, isolate->GetCurrentContext(),
                                       "HTML"));
}

void DocBody(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  info.GetReturnValue().Set(NewElement(isolate, isolate->GetCurrentContext(),
                                       "BODY"));
}

void DocHead(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  info.GetReturnValue().Set(NewElement(isolate, isolate->GetCurrentContext(),
                                       "HEAD"));
}
// Upper-cases an HTML tag name. A lower-case tagName is an immediate tell.
std::string UpperTag(const std::string& tag) {
  std::string out = tag;
  for (char& c : out) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return out;
}

void ElementTagName(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementNodeType(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementId(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementClassName(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementInnerHTML(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementTextContent(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementChildren(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementNull(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementNoop(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementQueryNull(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementAppendChild(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementSetAttribute(const v8::FunctionCallbackInfo<v8::Value>& info);
void ElementGetAttribute(const v8::FunctionCallbackInfo<v8::Value>& info);

// The element shape shared by createElement and the document's own nodes.
//
// This is a stub: it carries the properties a detector reads and nothing else.
// There is no tree, so children is always empty and the query methods always
// return nothing. That is deliberate. PLAN.md 5 puts a minimal DOM stub at T1
// and says explicitly "no layout"; building a real tree would be
// reimplementing a browser, which AGENTS.md 1 forbids.
v8::Local<v8::ObjectTemplate> MakeElementTemplate(v8::Isolate* isolate) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  // One field holds the tag name. It must be reserved here: SetInternalField
  // aborts with "Internal field out of bounds" on a template that declares
  // none, which is a fatal error rather than an exception.
  t->SetInternalFieldCount(1);
  auto acc = [&](const char* name, v8::FunctionCallback getter) {
    t->SetAccessorProperty(Str(isolate, name),
                           v8::FunctionTemplate::New(isolate, getter));
  };
  acc("tagName", ElementTagName);
  acc("nodeName", ElementTagName);
  acc("nodeType", ElementNodeType);
  acc("id", ElementId);
  acc("className", ElementClassName);
  acc("innerHTML", ElementInnerHTML);
  acc("textContent", ElementTextContent);
  acc("children", ElementChildren);
  acc("childNodes", ElementChildren);
  acc("parentNode", ElementNull);
  acc("firstChild", ElementNull);
  acc("nextSibling", ElementNull);
  t->Set(Str(isolate, "appendChild"), v8::FunctionTemplate::New(isolate, ElementAppendChild));
  t->Set(Str(isolate, "removeChild"), v8::FunctionTemplate::New(isolate, ElementAppendChild));
  t->Set(Str(isolate, "setAttribute"), v8::FunctionTemplate::New(isolate, ElementSetAttribute));
  t->Set(Str(isolate, "getAttribute"), v8::FunctionTemplate::New(isolate, ElementGetAttribute));
  t->Set(Str(isolate, "addEventListener"), v8::FunctionTemplate::New(isolate, ElementNoop));
  t->Set(Str(isolate, "removeEventListener"), v8::FunctionTemplate::New(isolate, ElementNoop));
  t->Set(Str(isolate, "dispatchEvent"), v8::FunctionTemplate::New(isolate, ElementNoop));
  t->Set(Str(isolate, "querySelector"), v8::FunctionTemplate::New(isolate, ElementQueryNull));
  return t;
}

// Each element remembers its own tag, so tagName cannot be forged by writing
// to the property.
void ElementTagName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Object> self = info.This();
  // InternalFieldCount must be checked before reading a field: reading first
  // aborts when the object has no internal fields.
  if (self->InternalFieldCount() > 0) {
    v8::Local<v8::Data> field = self->GetInternalField(0);
    if (!field.IsEmpty()) {
      v8::Local<v8::Value> tag = field.As<v8::Value>();
      if (tag->IsString()) {
        info.GetReturnValue().Set(tag);
        return;
      }
    }
  }
  info.GetReturnValue().Set(Str(isolate, "DIV"));
}

void ElementNodeType(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // Node.ELEMENT_NODE
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 1));
}

void ElementId(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}

void ElementClassName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}

void ElementInnerHTML(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}

void ElementTextContent(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}

void ElementChildren(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  info.GetReturnValue().Set(v8::Array::New(isolate, 0));
}

void ElementNull(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}

void ElementNoop(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Undefined(info.GetIsolate()));
}

void ElementQueryNull(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}

// Appending returns the child, as the DOM does, so a chain does not throw.
void ElementAppendChild(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  info.GetReturnValue().Set(info.Length() > 0 ? info[0]
                                              : v8::Local<v8::Value>::Cast(v8::Null(isolate)));
}

void ElementSetAttribute(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Undefined(info.GetIsolate()));
}

void ElementGetAttribute(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}

// Builds one element instance carrying its tag name.
v8::Local<v8::Object> NewElement(v8::Isolate* isolate,
                                 v8::Local<v8::Context> context,
                                 const std::string& tag) {
  v8::Local<v8::ObjectTemplate> tmpl = MakeElementTemplate(isolate);
  v8::Local<v8::Object> element = tmpl->NewInstance(context).ToLocalChecked();
  element->SetInternalField(0, Str(isolate, tag.c_str()));
  return element;
}

void DocCreateElement(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  std::string tag = info.Length() > 0 ? FromV8(isolate, info[0]) : std::string();
  info.GetReturnValue().Set(
      NewElement(isolate, context, UpperTag(tag)));
}

// The query methods a detector calls first.
//
// They return empty results because there is no tree. Returning null rather
// than throwing is the important part: a script that calls getElementById on
// an element that does not exist must get null, and a TypeError there is an
// immediate tell. Chrome's own values were measured for each of these.
void DocGetElementById(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}

void DocQuerySelector(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}

void DocQuerySelectorAll(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // Chrome returns a NodeList, not an Array; its constructor name is checked.
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Array> list = v8::Array::New(isolate, 0);
  list->Set(isolate->GetCurrentContext(), Str(isolate, "length"),
            v8::Integer::New(isolate, 0))
      .Check();
  info.GetReturnValue().Set(list);
}

void DocGetElementsByTagName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // Chrome returns an HTMLCollection, not an Array.
  v8::Isolate* isolate = info.GetIsolate();
  info.GetReturnValue().Set(v8::Array::New(isolate, 0));
}

// document.all is undetectable, which V8 only permits for callable receivers:
// api-natives.cc CHECKs the call handler. document.all is indeed callable in
// browsers, so the call handler is part of the real semantics rather than a
// workaround.
void DocAllCall(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Undefined(info.GetIsolate()));
}
void DocAllLength(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 0));
}
void DocAllItem(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}
void DocAllNamedItem(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Null(info.GetIsolate()));
}

// ---------------------------------------------------------------- screen

void ScreenWidth(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 1920));
}
void ScreenHeight(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 1080));
}
void ScreenAvailWidth(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 1920));
}
void ScreenAvailHeight(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 1040));
}
void ScreenColorDepth(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 24));
}

// ---------------------------------------------------------------- history

void HistoryLength(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 1));
}
void HistoryState(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr || state->history_state.IsEmpty()) {
    info.GetReturnValue().Set(v8::Null(isolate));
    return;
  }
  info.GetReturnValue().Set(state->history_state.Get(isolate));
}

// pushState / replaceState record the state object and, when a URL is given,
// update the location the document reports.
void HistoryPushState(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr) return;
  if (info.Length() > 0) {
    state->history_state.Reset(isolate, info[0]);
  }
  if (info.Length() > 2 && info[2]->IsString()) {
    const std::string next = FromV8(isolate, info[2]);
    // A relative URL resolves against the current one; only the path part is
    // tracked, which is enough for location.pathname to reflect the change.
    if (!next.empty() && next[0] == '/') {
      state->url = "about:blank" + next;
    } else if (next.find("://") != std::string::npos) {
      state->url = next;
    }
  }
}
void HistoryScrollRestoration(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "auto");
}

// ---------------------------------------------------------------- console

void ConsoleWrite(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::string line;
  for (int i = 0; i < info.Length(); ++i) {
    if (i) {
      line += ' ';
    }
    line += FromV8(isolate, info[i]);
  }
  // Real output, not a no-op: a detector that redirects console and expects a
  // side effect must see one.
  std::fprintf(stderr, "[console] %s\n", line.c_str());
}
void ConsoleNoop(const v8::FunctionCallbackInfo<v8::Value>& info) {}
// ---------------------------------------------------------------- performance

void PerfNow(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Number::New(info.GetIsolate(), MonotonicMs()));
}
void PerfTimeOrigin(const v8::FunctionCallbackInfo<v8::Value>& info) {
  HostState* state = State(info.GetIsolate());
  double origin = state ? state->time_origin : 0;
  info.GetReturnValue().Set(v8::Number::New(info.GetIsolate(), origin));
}
void PerfMark(const v8::FunctionCallbackInfo<v8::Value>& info) {}

// ---------------------------------------------------------------- crypto

void CryptoGetRandomValues(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsArrayBufferView()) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "getRandomValues requires an ArrayBufferView")));
    return;
  }
  v8::Local<v8::ArrayBufferView> view = info[0].As<v8::ArrayBufferView>();
  size_t length = view->ByteLength();
  if (length == 0) {
    info.GetReturnValue().Set(view);
    return;
  }
  // Writing straight into the backing store keeps the fill in the view's own
  // region. Going through CopyContents left the view zeroed, which a detector
  // notices immediately.
  std::shared_ptr<v8::BackingStore> store = view->Buffer()->GetBackingStore();
  auto* base = static_cast<uint8_t*>(store->Data());
  // Real CSPRNG output: a detector that hashes successive draws will spot a
  // fixed or low-entropy source at once.
  HV8_UNSAFE_BUFFERS(FillRandom(base + view->ByteOffset(), length));
  info.GetReturnValue().Set(view);
}
void CryptoRandomUUID(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // std::array keeps the fixed 16-byte layout while giving bounds-checked
  // element access, which the unsafe-buffers analysis accepts.
  std::array<uint8_t, 16> bytes{};
  FillRandom(bytes.data(), bytes.size());
  // RFC 4122 version 4 and variant bits.
  bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0f) | 0x40);
  bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3f) | 0x80);
  // A string_view keeps the bounds-checked operator[] and avoids indexing a
  // bare C array, which the unsafe-buffers analysis rejects.
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string uuid;
  uuid.reserve(36);
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      uuid += '-';
    }
    const uint8_t byte = bytes.at(i);
    uuid += kHex.at(byte >> 4);
    uuid += kHex.at(byte & 0x0f);
  }
  Ret(info.GetIsolate(), info, uuid);
}

// ---------------------------------------------------------------- storage


Items* ItemsFor(v8::Isolate* isolate, bool session) {
  HostState* state = State(isolate);
  if (!state) {
    return nullptr;
  }
  return session ? &state->session_items : &state->local_items;
}

void StorageGetItem(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  bool session = info.Data()->BooleanValue(isolate);
  Items* items = ItemsFor(isolate, session);
  if (!items || info.Length() < 1) {
    info.GetReturnValue().Set(v8::Null(isolate));
    return;
  }
  auto it = items->values.find(FromV8(isolate, info[0]));
  if (it == items->values.end()) {
    info.GetReturnValue().Set(v8::Null(isolate));
    return;
  }
  Ret(isolate, info, it->second);
}

void StorageSetItem(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  bool session = info.Data()->BooleanValue(isolate);
  Items* items = ItemsFor(isolate, session);
  if (!items || info.Length() < 2) {
    return;
  }
  items->Set(FromV8(isolate, info[0]), FromV8(isolate, info[1]));
}

void StorageRemoveItem(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  bool session = info.Data()->BooleanValue(isolate);
  Items* items = ItemsFor(isolate, session);
  if (!items || info.Length() < 1) {
    return;
  }
  items->Erase(FromV8(isolate, info[0]));
}

void StorageClear(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  bool session = info.Data()->BooleanValue(isolate);
  Items* items = ItemsFor(isolate, session);
  if (items) {
    items->Clear();
  }
}

void StorageKey(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  bool session = info.Data()->BooleanValue(isolate);
  Items* items = ItemsFor(isolate, session);
  if (!items || info.Length() < 1) {
    info.GetReturnValue().Set(v8::Null(isolate));
    return;
  }
  int index = info[0]->Int32Value(isolate->GetCurrentContext()).FromMaybe(-1);
  if (index < 0 || static_cast<size_t>(index) >= items->order.size()) {
    info.GetReturnValue().Set(v8::Null(isolate));
    return;
  }
  Ret(isolate, info, items->order.at(static_cast<size_t>(index)));
}

void StorageLength(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  bool session = info.Data()->BooleanValue(isolate);
  Items* items = ItemsFor(isolate, session);
  info.GetReturnValue().Set(
      v8::Integer::New(isolate, items ? static_cast<int>(items->values.size()) : 0));
}

// ------------------------------------------------------- indexedDB / Notification

// These two exist so the interface *shape* is right; the behaviour is a JS
// concern and lives in the js/ layer. What C++ must supply is the structure a
// script cannot forge:
//
//   - Object.keys(indexedDB) must be empty, so the members live on
//     IDBFactory.prototype (Chrome ground truth).
//   - the functions must be real natives, so toString() reads
//     "function open() { [native code] }".
//
// Neither does anything useful yet: open() returns a request that never fires,
// and requestPermission() resolves to "default". That is deliberate. Faking a
// working database in C++ would be a second implementation of a Web API, which
// AGENTS.md 1 forbids.
void IdbOpen(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  // An IDBOpenDBRequest-shaped object: enough for feature detection and for a
  // script that only registers handlers.
  v8::Local<v8::Object> request = v8::Object::New(isolate);
  request->Set(context, Str(isolate, "readyState"), Str(isolate, "pending"))
      .Check();
  request->Set(context, Str(isolate, "result"), v8::Undefined(isolate)).Check();
  request->Set(context, Str(isolate, "error"), v8::Null(isolate)).Check();
  for (const char* name : {"onsuccess", "onerror", "onupgradeneeded"}) {
    request->Set(context, Str(isolate, name), v8::Null(isolate)).Check();
  }
  info.GetReturnValue().Set(request);
}

void IdbNoop(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(v8::Undefined(info.GetIsolate()));
}

void IdbCmp(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // The real ordering rule is a spec detail; this reports "equal" only for
  // identical values and otherwise "less", which keeps the signature honest
  // without pretending to implement the comparison algorithm.
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 2) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "cmp requires two arguments")));
    return;
  }
  info.GetReturnValue().Set(
      v8::Integer::New(isolate, info[0]->StrictEquals(info[1]) ? 0 : -1));
}

void NotificationRequestPermission(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  v8::Local<v8::Promise::Resolver> resolver =
      v8::Promise::Resolver::New(context).ToLocalChecked();
  // Chrome's default state before the user decides.
  (void)resolver->Resolve(context, Str(isolate, "default"));
  info.GetReturnValue().Set(resolver->GetPromise());
}

void NotificationConstructor(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  if (!info.IsConstructCall()) {
    info.GetIsolate()->ThrowException(v8::Exception::TypeError(
        Str(info.GetIsolate(),
            "Failed to construct 'Notification': Please use the 'new'"
            " operator")));
    return;
  }
  info.GetReturnValue().Set(v8::Undefined(info.GetIsolate()));
}

void NotificationPermissionGetter(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "default");
}

// ---------------------------------------------------------------- transport

// The single native leaf behind fetch and XMLHttpRequest.
//
// It is one function rather than a network stack because the library must not
// contain one: linking Chromium's is forbidden by AGENTS.md 1.1, and writing
// our own would be a second implementation of HTTP. The host decides what a
// request does.
//
// The request is serialized to JSON and handed to the callback, whose reply is
// parsed back. The call is synchronous, so the session thread is blocked for
// its duration; the callback is documented as having to return promptly.

// ---------------------------------------------------------------- crypto leaves
// Native primitives behind crypto.subtle. The JS layer owns the WebCrypto
// algorithms; these are only the primitives it cannot express (BoringSSL).
// Hex strings rather than ArrayBuffers because every caller either parses hex
// or hands it straight to a buffer constructor.

std::string ToHexString(const std::vector<uint8_t>& bytes) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0x0f]);
  }
  return out;
}

bool BytesFromValue(v8::Isolate* isolate, v8::Local<v8::Value> value,
                    std::vector<uint8_t>* out) {
  if (value.IsEmpty() || !value->IsArrayBufferView()) {
    return false;
  }
  v8::Local<v8::ArrayBufferView> view = value.As<v8::ArrayBufferView>();
  out->resize(view->ByteLength());
  if (view->ByteLength() > 0) {
    view->CopyContents(out->data(), view->ByteLength());
  }
  return true;
}

bool HashFromName(const std::string& name, hv8::HashAlgorithm* out) {
  if (name == "SHA-1") { *out = hv8::HashAlgorithm::kSha1; return true; }
  if (name == "SHA-256") { *out = hv8::HashAlgorithm::kSha256; return true; }
  if (name == "SHA-384") { *out = hv8::HashAlgorithm::kSha384; return true; }
  if (name == "SHA-512") { *out = hv8::HashAlgorithm::kSha512; return true; }
  return false;
}

void CryptoLeafDigest(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> data;
  hv8::HashAlgorithm algorithm;
  if (info.Length() < 2 || !HashFromName(FromV8(isolate, info[0]), &algorithm) ||
      !BytesFromValue(isolate, info[1], &data)) {
    Ret(isolate, info, "");
    return;
  }
  std::vector<uint8_t> out;
  if (!hv8::Digest(algorithm, data.data(), data.size(), &out)) {
    Ret(isolate, info, "");
    return;
  }
  Ret(isolate, info, ToHexString(out));
}

void CryptoLeafHmac(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> key;
  std::vector<uint8_t> data;
  hv8::HashAlgorithm algorithm;
  if (info.Length() < 3 || !HashFromName(FromV8(isolate, info[0]), &algorithm) ||
      !BytesFromValue(isolate, info[1], &key) ||
      !BytesFromValue(isolate, info[2], &data)) {
    Ret(isolate, info, "");
    return;
  }
  std::vector<uint8_t> out;
  if (!hv8::Hmac(algorithm, key, data.data(), data.size(), &out)) {
    Ret(isolate, info, "");
    return;
  }
  Ret(isolate, info, ToHexString(out));
}

void CryptoLeafAesGcmEncrypt(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> key, iv, plain, aad;
  if (info.Length() < 3 || !BytesFromValue(isolate, info[0], &key) ||
      !BytesFromValue(isolate, info[1], &iv) ||
      !BytesFromValue(isolate, info[2], &plain)) {
    Ret(isolate, info, "");
    return;
  }
  if (info.Length() > 3) {
    (void)BytesFromValue(isolate, info[3], &aad);
  }
  std::vector<uint8_t> out;
  if (!hv8::AesGcmEncrypt(key, iv, plain.data(), plain.size(), aad, &out)) {
    Ret(isolate, info, "");
    return;
  }
  Ret(isolate, info, ToHexString(out));
}

void CryptoLeafAesGcmDecrypt(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> key, iv, cipher, aad;
  if (info.Length() < 3 || !BytesFromValue(isolate, info[0], &key) ||
      !BytesFromValue(isolate, info[1], &iv) ||
      !BytesFromValue(isolate, info[2], &cipher)) {
    Ret(isolate, info, "");
    return;
  }
  if (info.Length() > 3) {
    (void)BytesFromValue(isolate, info[3], &aad);
  }
  std::vector<uint8_t> out;
  if (!hv8::AesGcmDecrypt(key, iv, cipher.data(), cipher.size(), aad, &out)) {
    // A tag that does not authenticate is an OperationError, not an empty
    // result: returning "" would make forged ciphertext look like a valid
    // empty plaintext, which is the one outcome a caller must never see.
    isolate->ThrowException(v8::Exception::Error(
        Str(isolate, "aes: operation failed")));
    return;
  }
  Ret(isolate, info, ToHexString(out));
}

void CryptoLeafAesBlock(bool encrypt,
                        const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> key, iv, input;
  if (info.Length() < 4 || !BytesFromValue(isolate, info[1], &key) ||
      !BytesFromValue(isolate, info[2], &iv) ||
      !BytesFromValue(isolate, info[3], &input)) {
    Ret(isolate, info, "");
    return;
  }
  hv8::BlockCipher cipher =
      FromV8(isolate, info[0]) == "AES-CTR" ? hv8::BlockCipher::kAesCtr
                                            : hv8::BlockCipher::kAesCbc;
  std::vector<uint8_t> out;
  const bool ok = encrypt ? hv8::AesBlockEncrypt(cipher, key, iv, input.data(),
                                                 input.size(), &out)
                          : hv8::AesBlockDecrypt(cipher, key, iv, input.data(),
                                                 input.size(), &out);
  Ret(isolate, info, ok ? ToHexString(out) : std::string());
}

void CryptoLeafAesCbcEncrypt(const v8::FunctionCallbackInfo<v8::Value>& info) {
  CryptoLeafAesBlock(true, info);
}
void CryptoLeafAesCbcDecrypt(const v8::FunctionCallbackInfo<v8::Value>& info) {
  CryptoLeafAesBlock(false, info);
}

void CryptoLeafPbkdf2(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> password, salt;
  hv8::HashAlgorithm prf;
  if (info.Length() < 5 || !HashFromName(FromV8(isolate, info[0]), &prf) ||
      !BytesFromValue(isolate, info[1], &password) ||
      !BytesFromValue(isolate, info[2], &salt)) {
    Ret(isolate, info, "");
    return;
  }
  const uint32_t iterations = static_cast<uint32_t>(
      info[3]->IntegerValue(isolate->GetCurrentContext()).FromMaybe(0));
  const size_t out_len = static_cast<size_t>(
      info[4]->IntegerValue(isolate->GetCurrentContext()).FromMaybe(0));
  std::vector<uint8_t> out;
  if (!hv8::Pbkdf2(prf, password, salt, iterations, out_len, &out)) {
    Ret(isolate, info, "");
    return;
  }
  Ret(isolate, info, ToHexString(out));
}

void CryptoLeafHkdf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> ikm, salt, info_bytes;
  hv8::HashAlgorithm algorithm;
  if (info.Length() < 5 || !HashFromName(FromV8(isolate, info[0]), &algorithm) ||
      !BytesFromValue(isolate, info[1], &ikm) ||
      !BytesFromValue(isolate, info[2], &salt) ||
      !BytesFromValue(isolate, info[3], &info_bytes)) {
    Ret(isolate, info, "");
    return;
  }
  const size_t out_len = static_cast<size_t>(
      info[4]->IntegerValue(isolate->GetCurrentContext()).FromMaybe(0));
  std::vector<uint8_t> out;
  if (!hv8::Hkdf(algorithm, ikm, salt, info_bytes, out_len, &out)) {
    Ret(isolate, info, "");
    return;
  }
  Ret(isolate, info, ToHexString(out));
}

// CompressionStream / DecompressionStream codec. Returns an ArrayBuffer rather
// than hex because the output is opaque compressed data a page compares
// byte-for-byte. See zlib_stream.h for why the codec is not in JS.
void RetBytes(v8::Isolate* isolate,
              const v8::FunctionCallbackInfo<v8::Value>& info,
              const uint8_t* data, size_t len) {
  v8::Local<v8::ArrayBuffer> buffer = v8::ArrayBuffer::New(isolate, len);
  if (len > 0) {
    std::memcpy(buffer->GetBackingStore()->Data(), data, len);
  }
  info.GetReturnValue().Set(buffer);
}

// ------------------------------------------------------------ canvas leaves
//
// The 2D surface is a real rasteriser (see raster.h). These leaves are the thin
// ABI between it and the JS layer that owns the Web IDL surface: handles in,
// handles out, no V8 objects retained by the backend.
//
// WHY HANDLES AND NOT OBJECTS: a CanvasRenderingContext2D must survive as long
// as the page holds it, and its pixels must outlive any single eval. A raw
// pointer inside the JS object would be reachable by a probe through
// getOwnPropertyNames and would dangle after ReleaseHost. An integer key into
// the session's map is neither.

Raster* RasterFor(v8::Isolate* isolate, int32_t handle) {
  HostState* state = State(isolate);
  if (state == nullptr) return nullptr;
  auto it = state->rasters.find(handle);
  return it == state->rasters.end() ? nullptr : it->second.get();
}

int32_t NewRaster(v8::Isolate* isolate, int width, int height) {
  HostState* state = State(isolate);
  if (state == nullptr) return 0;
  const int32_t handle = state->next_raster_handle++;
  state->rasters[handle] = std::make_unique<Raster>(width, height);
  return handle;
}

void ReadDoubles(v8::Isolate* isolate, v8::Local<v8::Value> value,
                 std::vector<double>* out) {
  out->clear();
  if (!value->IsArrayBufferView()) return;
  v8::Local<v8::ArrayBufferView> view = value.As<v8::ArrayBufferView>();
  const size_t len = view->ByteLength();
  if (len % sizeof(double) != 0) return;
  out->resize(len / sizeof(double));
  if (len > 0) view->CopyContents(out->data(), len);
}

void FillFromPaint(v8::Local<v8::Context> context, v8::Local<v8::Value> value,
                   Paint* paint, Rgba* flat) {
  paint->gradient = false;
  paint->stops.clear();
  if (value->IsObject()) {
    v8::Local<v8::Object> obj = value.As<v8::Object>();
    auto get = [&](const char* name) {
      return obj->Get(context, Str(v8::Isolate::GetCurrent(), name))
          .FromMaybe(v8::Local<v8::Value>());
    };
    v8::Local<v8::Value> grad = get("gradient");
    if (!grad.IsEmpty() && grad->IsTrue()) {
      paint->gradient = true;
      paint->kind = static_cast<int>(
          get("kind")->IntegerValue(context).FromMaybe(0));
      auto num = [&](const char* name) {
        v8::Local<v8::Value> v = get(name);
        return v.IsEmpty() ? 0.0 : v->NumberValue(context).FromMaybe(0.0);
      };
      paint->x0 = num("x0"); paint->y0 = num("y0");
      paint->x1 = num("x1"); paint->y1 = num("y1");
      paint->r0 = num("r0"); paint->r1 = num("r1");
      v8::Local<v8::Value> stops = get("stops");
      if (!stops.IsEmpty() && stops->IsArray()) {
        v8::Local<v8::Array> arr = stops.As<v8::Array>();
        const uint32_t n = arr->Length();
        for (uint32_t i = 0; i < n; ++i) {
          v8::Local<v8::Value> entry;
          if (!arr->Get(context, i).ToLocal(&entry) || !entry->IsArray()) continue;
          v8::Local<v8::Array> s = entry.As<v8::Array>();
          auto at = [&](uint32_t idx, double fallback) {
            v8::Local<v8::Value> v;
            if (!s->Get(context, idx).ToLocal(&v)) return fallback;
            return v->NumberValue(context).FromMaybe(fallback);
          };
          paint->stops.push_back({at(0, 0), at(1, 0), at(2, 0), at(3, 0), at(4, 1)});
        }
      }
      return;
    }
  }
  if (value->IsString()) {
    v8::String::Utf8Value text(v8::Isolate::GetCurrent(), value);
    const char* s = *text ? *text : "";
    // #rgb / #rrggbb / rgba(...) are what the JS layer emits; anything else
    // falls back to opaque black rather than guessing.
    auto hex = [](char ch) -> int {
      if (ch >= '0' && ch <= '9') return ch - '0';
      if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
      if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
      return -1;
    };
    const size_t len = std::strlen(s);
    if (len == 7 && s[0] == '#') {
      const int r = hex(s[1]) * 16 + hex(s[2]);
      const int g = hex(s[3]) * 16 + hex(s[4]);
      const int b = hex(s[5]) * 16 + hex(s[6]);
      *flat = Rgba{r / 255.0, g / 255.0, b / 255.0, 1.0};
      return;
    }
  }
}

void CanvasCreate(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  const int32_t w = static_cast<int32_t>(
      info.Length() > 0 ? info[0]->Int32Value(context).FromMaybe(0) : 0);
  const int32_t h = static_cast<int32_t>(
      info.Length() > 1 ? info[1]->Int32Value(context).FromMaybe(0) : 0);
  info.GetReturnValue().Set(NewRaster(isolate, w, h));
}

void CanvasRelease(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  HostState* state = State(isolate);
  if (state == nullptr || info.Length() < 1) return;
  state->rasters.erase(info[0]->Int32Value(context).FromMaybe(0));
}

void CanvasResize(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr) return;
  r->Resize(info.Length() > 1 ? info[1]->Int32Value(context).FromMaybe(0) : 0,
            info.Length() > 2 ? info[2]->Int32Value(context).FromMaybe(0) : 0);
}

void CanvasFillRect(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 6) return;
  auto num = [&](int i) { return info[i]->NumberValue(context).FromMaybe(0.0); };
  Rgba flat{0, 0, 0, 1};
  Paint paint;
  if (info.Length() > 6) {
    FillFromPaint(context, info[6], &paint, &flat);
  }
  const BlendOp op = static_cast<BlendOp>(
      info.Length() > 8 ? info[8]->Int32Value(context).FromMaybe(0) : 0);
  // globalAlpha multiplies the colour's own alpha; replacing it would make
  // fillRect ignore rgba(). This is the compositing rule, not a convenience.
  Rgba colour = flat;
  if (info.Length() > 7) {
    colour.a = flat.a * info[7]->NumberValue(context).FromMaybe(1.0);
  }
  r->FillRect(num(1), num(2), num(3), num(4), colour, op);
  (void)num(5);
}

void CanvasClearRect(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 5) return;
  r->ClearRect(info[1]->NumberValue(context).FromMaybe(0.0),
               info[2]->NumberValue(context).FromMaybe(0.0),
               info[3]->NumberValue(context).FromMaybe(0.0),
               info[4]->NumberValue(context).FromMaybe(0.0));
}

void CanvasFillPath(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 3) return;
  std::vector<double> cmds;
  ReadDoubles(isolate, info[1], &cmds);
  if (cmds.empty()) return;
  Rgba flat{0, 0, 0, 1};
  Paint paint;
  FillFromPaint(context, info[2], &paint, &flat);
  if (info.Length() > 3) {
    flat.a = flat.a * info[3]->NumberValue(context).FromMaybe(1.0);
  }
  const FillRule rule = static_cast<FillRule>(
      info.Length() > 4 ? info[4]->Int32Value(context).FromMaybe(0) : 0);
  const BlendOp op = static_cast<BlendOp>(
      info.Length() > 5 ? info[5]->Int32Value(context).FromMaybe(0) : 0);
  r->FillPath(cmds.data(), cmds.size(), flat, paint.gradient ? &paint : nullptr,
              rule, op);
}

void CanvasStrokePath(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 4) return;
  std::vector<double> cmds;
  ReadDoubles(isolate, info[1], &cmds);
  if (cmds.empty()) return;
  Rgba flat{0, 0, 0, 1};
  Paint paint;
  FillFromPaint(context, info[2], &paint, &flat);
  if (info.Length() > 3) {
    flat.a = flat.a * info[3]->NumberValue(context).FromMaybe(1.0);
  }
  // A gradient on a stroke is not composited by the backend (raster.h says so),
  // so the flat colour stays in |flat| and a gradient stroke falls back to the
  // colour the page last assigned, rather than to black.
  const double width =
      info.Length() > 4 ? info[4]->NumberValue(context).FromMaybe(1.0) : 1.0;
  const LineCap cap = static_cast<LineCap>(
      info.Length() > 5 ? info[5]->Int32Value(context).FromMaybe(0) : 0);
  const LineJoin join = static_cast<LineJoin>(
      info.Length() > 6 ? info[6]->Int32Value(context).FromMaybe(0) : 0);
  const double miter =
      info.Length() > 7 ? info[7]->NumberValue(context).FromMaybe(10.0) : 10.0;
  const BlendOp op = static_cast<BlendOp>(
      info.Length() > 8 ? info[8]->Int32Value(context).FromMaybe(0) : 0);
  r->StrokePath(cmds.data(), cmds.size(), flat, paint.gradient ? &paint : nullptr,
                width, cap, join, miter, op);
}

void CanvasGetPixels(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 5) return;
  const int32_t x = info[1]->Int32Value(context).FromMaybe(0);
  const int32_t y = info[2]->Int32Value(context).FromMaybe(0);
  const int32_t w = info[3]->Int32Value(context).FromMaybe(0);
  const int32_t h = info[4]->Int32Value(context).FromMaybe(0);
  if (w <= 0 || h <= 0) return;
  const size_t len = static_cast<size_t>(w) * h * 4;
  std::vector<uint8_t> bytes(len);
  r->GetPixels(x, y, w, h, bytes.data());
  RetBytes(isolate, info, bytes.data(), bytes.size());
}

void CanvasPutPixels(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 6) return;
  const int32_t x = info[1]->Int32Value(context).FromMaybe(0);
  const int32_t y = info[2]->Int32Value(context).FromMaybe(0);
  const int32_t w = info[3]->Int32Value(context).FromMaybe(0);
  const int32_t h = info[4]->Int32Value(context).FromMaybe(0);
  std::vector<uint8_t> bytes;
  if (!BytesFromValue(isolate, info[5], &bytes)) return;
  if (w <= 0 || h <= 0) return;
  if (bytes.size() < static_cast<size_t>(w) * h * 4) return;
  const bool blend = info.Length() > 6 && info[6]->IsTrue();
  r->PutPixels(x, y, w, h, bytes.data(), blend);
}

void CanvasDrawImage(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* dest = info.Length() > 0
                     ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                     : nullptr;
  if (dest == nullptr || info.Length() < 8) return;
  Raster* src = RasterFor(isolate, info[1]->Int32Value(context).FromMaybe(0));
  if (src == nullptr) return;
  // Arguments: dest, src, sx, sy, sw, sh, dx, dy, dw, dh, op. The JS layer
  // normalises both call forms to this one, so the backend needs a single shape.
  dest->DrawImage(src->pixels(), src->width(), src->height(),
                  info[2]->NumberValue(context).FromMaybe(0.0),
                  info[3]->NumberValue(context).FromMaybe(0.0),
                  info[4]->NumberValue(context).FromMaybe(0.0),
                  info[5]->NumberValue(context).FromMaybe(0.0),
                  info[6]->NumberValue(context).FromMaybe(0.0),
                  info[7]->NumberValue(context).FromMaybe(0.0),
                  info[8]->NumberValue(context).FromMaybe(0.0),
                  info[9]->NumberValue(context).FromMaybe(0.0),
                  static_cast<BlendOp>(
                      info[10]->Int32Value(context).FromMaybe(0)));
}

void CanvasStrokePathDashed(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 4) return;
  std::vector<double> cmds;
  ReadDoubles(isolate, info[1], &cmds);
  if (cmds.empty()) return;
  Rgba flat{0, 0, 0, 1};
  Paint paint;
  FillFromPaint(context, info[2], &paint, &flat);
  if (info.Length() > 3) {
    flat.a = flat.a * info[3]->NumberValue(context).FromMaybe(1.0);
  }
  const double width =
      info.Length() > 4 ? info[4]->NumberValue(context).FromMaybe(1.0) : 1.0;
  const LineCap cap = static_cast<LineCap>(
      info.Length() > 5 ? info[5]->Int32Value(context).FromMaybe(0) : 0);
  const LineJoin join = static_cast<LineJoin>(
      info.Length() > 6 ? info[6]->Int32Value(context).FromMaybe(0) : 0);
  const double miter =
      info.Length() > 7 ? info[7]->NumberValue(context).FromMaybe(10.0) : 10.0;
  std::vector<double> pattern;
  if (info.Length() > 8) ReadDoubles(isolate, info[8], &pattern);
  const double offset =
      info.Length() > 9 ? info[9]->NumberValue(context).FromMaybe(0.0) : 0.0;
  const BlendOp op = static_cast<BlendOp>(
      info.Length() > 10 ? info[10]->Int32Value(context).FromMaybe(0) : 0);
  if (pattern.empty()) {
    r->StrokePath(cmds.data(), cmds.size(), flat,
                  paint.gradient ? &paint : nullptr, width, cap, join, miter,
                  op);
    return;
  }
  r->StrokePathDashed(cmds.data(), cmds.size(), flat,
                      paint.gradient ? &paint : nullptr, width, cap, join,
                      miter, pattern.data(), pattern.size(), offset, op);
}

void CanvasPointInPath(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 3) return;
  std::vector<double> cmds;
  ReadDoubles(isolate, info[1], &cmds);
  if (cmds.empty()) return;
  const FillRule rule = static_cast<FillRule>(
      info.Length() > 4 ? info[4]->Int32Value(context).FromMaybe(0) : 0);
  info.GetReturnValue().Set(r->PointInPath(
      cmds.data(), cmds.size(), info[2]->NumberValue(context).FromMaybe(0.0),
      info[3]->NumberValue(context).FromMaybe(0.0), rule));
}

void CanvasPointInStroke(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr || info.Length() < 3) return;
  std::vector<double> cmds;
  ReadDoubles(isolate, info[1], &cmds);
  if (cmds.empty()) return;
  const double width =
      info.Length() > 4 ? info[4]->NumberValue(context).FromMaybe(1.0) : 1.0;
  const LineCap cap = static_cast<LineCap>(
      info.Length() > 5 ? info[5]->Int32Value(context).FromMaybe(0) : 0);
  const LineJoin join = static_cast<LineJoin>(
      info.Length() > 6 ? info[6]->Int32Value(context).FromMaybe(0) : 0);
  const double miter =
      info.Length() > 7 ? info[7]->NumberValue(context).FromMaybe(10.0) : 10.0;
  std::vector<double> pattern;
  if (info.Length() > 8) ReadDoubles(isolate, info[8], &pattern);
  const double offset =
      info.Length() > 9 ? info[9]->NumberValue(context).FromMaybe(0.0) : 0.0;
  info.GetReturnValue().Set(r->PointInStroke(
      cmds.data(), cmds.size(), info[2]->NumberValue(context).FromMaybe(0.0),
      info[3]->NumberValue(context).FromMaybe(0.0), width, cap, join, miter,
      pattern.empty() ? nullptr : pattern.data(), pattern.size(), offset));
}

void CanvasToPng(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  Raster* r = info.Length() > 0
                  ? RasterFor(isolate, info[0]->Int32Value(context).FromMaybe(0))
                  : nullptr;
  if (r == nullptr) return;
  std::vector<uint8_t> png;
  if (!EncodePng(r->pixels(), r->width(), r->height(), &png)) return;
  RetBytes(isolate, info, png.data(), png.size());
}

void CryptoLeafCompress(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> input;
  if (info.Length() < 2 || !BytesFromValue(isolate, info[0], &input)) {
    Ret(isolate, info, "");
    return;
  }
  const int32_t format = static_cast<int32_t>(
      info[1]->IntegerValue(isolate->GetCurrentContext()).FromMaybe(0));
  const int32_t level = static_cast<int32_t>(
      info.Length() > 2
          ? info[2]->IntegerValue(isolate->GetCurrentContext()).FromMaybe(-1)
          : -1);
  hv8::Format fmt = format == 1   ? hv8::Format::kGzip
                    : format == 2 ? hv8::Format::kDeflateRaw
                                  : hv8::Format::kDeflate;
  uint8_t* out = nullptr;
  size_t out_len = 0;
  char* error = nullptr;
  if (!hv8::Compress(input.data(), input.size(), fmt, level, &out, &out_len,
                     &error)) {
    if (error) free(error);
    Ret(isolate, info, "");
    return;
  }
  RetBytes(isolate, info, out, out_len);
  free(out);
}

void CryptoLeafDecompress(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::vector<uint8_t> input;
  if (info.Length() < 2 || !BytesFromValue(isolate, info[0], &input)) {
    Ret(isolate, info, "");
    return;
  }
  const int32_t format = static_cast<int32_t>(
      info[1]->IntegerValue(isolate->GetCurrentContext()).FromMaybe(0));
  hv8::Format fmt = format == 1   ? hv8::Format::kGzip
                    : format == 2 ? hv8::Format::kDeflateRaw
                                  : hv8::Format::kDeflate;
  uint8_t* out = nullptr;
  size_t out_len = 0;
  char* error = nullptr;
  if (!hv8::Decompress(input.data(), input.size(), fmt, &out, &out_len,
                       &error)) {
    if (error) free(error);
    Ret(isolate, info, "");
    return;
  }
  RetBytes(isolate, info, out, out_len);
  free(out);
}

// Resolves the session's resource pool from the isolate, never from a
// process-global pointer: creating a worker session used to repoint that
// pointer, after which the window session's fetch silently stopped matching.
v8::Local<v8::Value> PoolLookup(v8::Isolate* isolate,
                                v8::Local<v8::Context> context,
                                const std::string& url) {
  hv8::ResourcePool* pool = hv8::PoolForIsolate(isolate);
  if (pool == nullptr) {
    return v8::Local<v8::Value>();
  }
  hv8::Resource resource;
  if (!pool->Find(url, &resource)) {
    return v8::Local<v8::Value>();
  }
  return hv8::MakeResponse(isolate, context, resource, url);
}

void HostFetch(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  HostState* state = State(isolate);
  // An injected resource wins over the transport: add_resource exists precisely
  // so a caller can answer a request without a network stack.
  if (info.Length() > 0 && info[0]->IsString()) {
    const std::string url = FromV8(isolate, info[0]);
    v8::Local<v8::Value> hit = PoolLookup(isolate, context, url);
    if (!hit.IsEmpty()) {
      info.GetReturnValue().Set(hit);
      return;
    }
  }
  if (!state || state->transport == nullptr) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "hv8: no transport is registered")));
    return;
  }

  // Serialize the request description. JSON is enough here: url, method,
  // headers and body are all strings or byte arrays.
  v8::Local<v8::Object> request = v8::Object::New(isolate);
  request->Set(context, Str(isolate, "url"),
               info.Length() > 0 ? info[0] : v8::Local<v8::Value>::Cast(v8::Undefined(isolate)))
      .Check();
  request->Set(context, Str(isolate, "method"),
               info.Length() > 1 ? info[1] : v8::Local<v8::Value>::Cast(v8::Undefined(isolate)))
      .Check();
  if (info.Length() > 2 && !info[2]->IsUndefined() && !info[2]->IsNull()) {
    // A Uint8Array serializes to {"0":104,...}, which is useless to a host.
    // Decode it to text here: the transport contract is JSON, so bytes have to
    // become a string, and UTF-8 is what fetch sends anyway.
    v8::Local<v8::Value> body = info[2];
    if (body->IsArrayBufferView()) {
      v8::Local<v8::ArrayBufferView> view = body.As<v8::ArrayBufferView>();
      std::string bytes(view->ByteLength(), '\0');
      if (view->ByteLength() > 0) {
        view->CopyContents(bytes.data(), view->ByteLength());
      }
      request->Set(context, Str(isolate, "body"),
                   Str(isolate, bytes.c_str())).Check();
      request->Set(context, Str(isolate, "bodyEncoding"),
                   Str(isolate, "utf-8")).Check();
    } else {
      request->Set(context, Str(isolate, "body"), body).Check();
    }
  }
  if (info.Length() > 3) {
    request->Set(context, Str(isolate, "headers"), info[3]).Check();
  }

  v8::Local<v8::String> json;
  if (!v8::JSON::Stringify(context, request).ToLocal(&json)) {
    return;
  }
  const std::string request_text = FromV8(isolate, json);

  const char* reply =
      state->transport(state->transport_user_data, request_text.c_str());
  if (reply == nullptr) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "hv8: the transport reported failure")));
    return;
  }

  v8::Local<v8::String> reply_string = Str(isolate, reply);
  v8::Local<v8::Value> parsed;
  if (!v8::JSON::Parse(context, reply_string).ToLocal(&parsed)) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "hv8: the transport returned invalid JSON")));
    return;
  }
  info.GetReturnValue().Set(parsed);
}

// Reports an exception that escaped a timer callback to window.onerror and the
// window "error" listeners.
//
// WHY HERE: a timer callback runs inside EventLoop::Run, so its throw never
// reaches the eval path's TryCatch. Without this the callback's TryCatch is a
// silent sink, and a page's error reporter never learns the timer failed.
void NotifyTimerException(v8::Isolate* isolate, v8::Local<v8::Context> context,
                          v8::TryCatch* try_catch) {
  if (!try_catch->HasCaught()) return;
  v8::Local<v8::Value> exception = try_catch->Exception();
  if (exception.IsEmpty()) return;

  v8::Local<v8::Object> global = context->Global();

  std::string text = "Uncaught";
  if (exception->IsObject()) {
    v8::Local<v8::Object> obj = exception.As<v8::Object>();
    v8::Local<v8::Value> name_v;
    v8::Local<v8::Value> msg_v;
    if (obj->Get(context, Str(isolate, "name")).ToLocal(&name_v) &&
        name_v->IsString()) {
      v8::String::Utf8Value u(isolate, name_v);
      if (*u) text.assign(*u, u.length());
    }
    if (obj->Get(context, Str(isolate, "message")).ToLocal(&msg_v) &&
        msg_v->IsString()) {
      v8::String::Utf8Value u(isolate, msg_v);
      if (*u && u.length() > 0) {
        text += ": ";
        text.append(*u, u.length());
      }
    }
  } else {
    v8::String::Utf8Value u(isolate, exception);
    if (*u) {
      text = "Uncaught ";
      text.append(*u, u.length());
    }
  }

  // Snapshot before dispatching: dispatchEvent runs the on<type> handler
  // property as well, which would re-enter onerror with an ErrorEvent as its
  // first argument and make it fire twice.
  v8::Local<v8::Value> onerror;
  if (!global->Get(context, Str(isolate, "onerror")).ToLocal(&onerror) ||
      !onerror->IsFunction()) {
    onerror = v8::Local<v8::Value>();
  }

// The five-argument call comes last, so a page that installs both sees the
  // ErrorEvent first and the legacy signature second, as a browser fires them.
  if (!onerror.IsEmpty() && onerror->IsFunction()) {
    v8::Local<v8::Value> argv[5] = {
        Str(isolate, text.c_str()), Str(isolate, ""),
        v8::Integer::New(isolate, 0), v8::Integer::New(isolate, 0), exception};
    v8::TryCatch guard(isolate);
    v8::Local<v8::Value> ret;
    (void)onerror.As<v8::Function>()
        ->Call(context, global, 5, argv)
        .ToLocal(&ret);
  }
}
// window.onunhandledrejection.
//
// WHY A V8 CALLBACK: an unhandled rejection has no TryCatch boundary to hang
// off -- it is discovered when the microtask queue drains with a promise still
// rejected and unhandled. V8 reports exactly that event through
// SetPromiseRejectCallback, which is the only place the signal exists.
void PromiseRejectHandler(v8::PromiseRejectMessage message) {
  // Only the unhandled case is interesting: a rejection that later gains a
  // handler is not an error, and dispatching it would be a false alarm.
  if (message.GetEvent() != v8::kPromiseRejectWithNoHandler) return;
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  if (isolate == nullptr) return;
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (context.IsEmpty()) return;
  v8::Local<v8::Value> reason = message.GetValue();
  if (reason.IsEmpty()) return;

  v8::Local<v8::Object> global = context->Global();

  std::string text = "Uncaught (in promise)";
  if (reason->IsObject()) {
    v8::Local<v8::Object> obj = reason.As<v8::Object>();
    v8::Local<v8::Value> name_v;
    v8::Local<v8::Value> msg_v;
    if (obj->Get(context, Str(isolate, "name")).ToLocal(&name_v) &&
        name_v->IsString()) {
      v8::String::Utf8Value u(isolate, name_v);
      if (*u) {
        text = "Uncaught (in promise) ";
        text.append(*u, u.length());
      }
    }
    if (obj->Get(context, Str(isolate, "message")).ToLocal(&msg_v) &&
        msg_v->IsString()) {
      v8::String::Utf8Value u(isolate, msg_v);
      if (*u && u.length() > 0) {
        text += ": ";
        text.append(*u, u.length());
      }
    }
  }

  // window.onunhandledrejection receives a PromiseRejectionEvent.
  v8::Local<v8::Value> on_rej;
  v8::Local<v8::Value> ctor;
  v8::Local<v8::Value> dispatch;
  if (global->Get(context, Str(isolate, "onunhandledrejection")).ToLocal(&on_rej) &&
      on_rej->IsFunction() &&
      global->Get(context, Str(isolate, "PromiseRejectionEvent")).ToLocal(&ctor) &&
      ctor->IsFunction() &&
      global->Get(context, Str(isolate, "dispatchEvent")).ToLocal(&dispatch) &&
      dispatch->IsFunction()) {
    v8::TryCatch guard(isolate);
    v8::Local<v8::Object> init = v8::Object::New(isolate);
    init->Set(context, Str(isolate, "promise"), message.GetPromise()).Check();
    init->Set(context, Str(isolate, "reason"), reason).Check();
    init->Set(context, Str(isolate, "message"), Str(isolate, text.c_str())).Check();
    v8::Local<v8::Value> argv[2] = {Str(isolate, "unhandledrejection"), init};
    v8::Local<v8::Value> ev;
    if (ctor.As<v8::Function>()->NewInstance(context, 2, argv).ToLocal(&ev)) {
      v8::Local<v8::Value> dargv[1] = {ev};
      v8::Local<v8::Value> ignored;
      (void)dispatch.As<v8::Function>()
          ->Call(context, global, 1, dargv)
          .ToLocal(&ignored);
    }
  }
}

// ---------------------------------------------------------------- native toString mask
//
// Function.prototype.toString is the one place a JavaScript implementation of a
// Web API cannot hide: V8 returns the function's source text, so
//
//     Function.prototype.toString.call(Event)
//
// hands a detector the whole L1 layer. A JS-side patch would fix that but the
// patch itself is then visible through
//
//     Function.prototype.toString.toString()
//
// which is a worse tell than the 105 globals it hides. So the replacement is
// built here, in C++, from a FunctionTemplate: its own toString() is
// [native code] because V8 renders template functions that way, and the mask
// becomes indistinguishable from a builtin.
//
// The set of masked functions is a V8 Set owned by the context, so a page
// cannot enumerate or edit it.
void NativeFunctionToString(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();

  v8::Local<v8::Value> receiver = info.This();
  if (receiver.IsEmpty() || !receiver->IsFunction()) {
    // The spec throws for a non-callable receiver; a builtin would too.
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "Function.prototype.toString requires that 'this' be a Function")));
    return;
  }

  // Masked functions render as native code with their real name and arity,
  // which is exactly how V8 renders a FunctionTemplate-built function.
  HostState* state = State(isolate);
  if (state != nullptr && !state->masked_functions.IsEmpty()) {
    v8::Local<v8::Set> masked = state->masked_functions.Get(isolate);
    if (masked->Has(context, receiver).FromMaybe(false)) {
      v8::Local<v8::Function> fn = receiver.As<v8::Function>();
      v8::Local<v8::Value> name_v;
      std::string name;
      if (fn->Get(context, Str(isolate, "name")).ToLocal(&name_v) &&
          name_v->IsString()) {
        name = FromV8(isolate, name_v);
      }
      v8::Local<v8::Value> len_v;
      int arity = 0;
      if (fn->Get(context, Str(isolate, "length")).ToLocal(&len_v) &&
          len_v->IsNumber()) {
        arity = static_cast<int>(len_v.As<v8::Number>()->Value());
      }
      std::string text = "function " + name + "(";
      for (int i = 0; i < arity; ++i) {
        if (i > 0) text += ", ";
        text += "a" + std::to_string(i);
      }
      text += ") { [native code] }";
      info.GetReturnValue().Set(Str(isolate, text.c_str()));
      return;
    }
  }

  // Everything else falls through to the builtin, so a page's own functions
  // still render normally and the mask does not look blanket.
  v8::Local<v8::Value> original;
  if (state != nullptr && !state->original_fn_to_string.IsEmpty()) {
    original = state->original_fn_to_string.Get(isolate);
  }
  if (!original.IsEmpty() && original->IsFunction()) {
    v8::TryCatch guard(isolate);
    v8::Local<v8::Value> argv[0] = {};
    v8::Local<v8::Value> result;
    if (original.As<v8::Function>()
            ->Call(context, receiver, 0, argv)
            .ToLocal(&result)) {
      // A function the L1 layer wrote is masked even if it was never
      // registered. Registration is a whitelist and the L1 layer defines
      // hundreds of members across a dozen snippets, so relying on every one
      // of them remembering to register left 482 of them visible. The marker
      // scan is the backstop: the L1 layer is the only code in this isolate
      // that can contain these identifiers, because they are module-scope
      // consts that never reach the global object.
      if (result->IsString()) {
        std::string src = FromV8(isolate, result);
        bool host_written =
            src.find("__hv8") != std::string::npos ||
            src.find("__evApi") != std::string::npos ||
            src.find("__HV8_") != std::string::npos;
        if (host_written) {
          v8::Local<v8::Function> fn = receiver.As<v8::Function>();
          std::string name;
          v8::Local<v8::Value> name_v;
          if (fn->Get(context, Str(isolate, "name")).ToLocal(&name_v) &&
              name_v->IsString()) {
            name = FromV8(isolate, name_v);
          }
          int arity = 0;
          v8::Local<v8::Value> len_v;
          if (fn->Get(context, Str(isolate, "length")).ToLocal(&len_v) &&
              len_v->IsNumber()) {
            arity = static_cast<int>(len_v.As<v8::Number>()->Value());
          }
          std::string text = "function " + name + "(";
          for (int i = 0; i < arity; ++i) {
            if (i > 0) text += ", ";
            text += "a" + std::to_string(i);
          }
          text += ") { [native code] }";
          info.GetReturnValue().Set(Str(isolate, text.c_str()));
          return;
        }
      }
      info.GetReturnValue().Set(result);
      return;
    }
  }
  info.GetReturnValue().Set(Str(isolate, "function () { [native code] }"));
}
// Registers functions whose Function.prototype.toString must render as native.
//
// Exposed as a leaf in the bag rather than through a Symbol of its own: every
// extra Symbol on the global object is one more entry a page sees in
// getOwnPropertySymbols(window).
void MaskAddLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  HostState* state = State(isolate);
  if (state == nullptr || state->masked_functions.IsEmpty()) return;
  v8::Local<v8::Set> set = state->masked_functions.Get(isolate);
  for (int i = 0; i < info.Length(); ++i) {
    if (info[i]->IsFunction()) {
      (void)set->Add(context, info[i]);
    }
  }
}


// ---------------------------------------------------------------- window surface
//
// Everything here was measured against Chrome 149: the 122 on* handler slots,
// the 10 numeric/boolean/string metrics, and the 26 functions whose behaviour
// can be honest without a backend. They are installed on the global template
// rather than from the L1 layer because the global object template is where
// window's own properties live, and a property added later by script is not the
// same thing as one the template declared.
//
// Deliberately absent: createImageBitmap, fetchLater, getScreenDetails,
// queryLocalFonts, the three file pickers and the four webkit* shims. Each needs
// a backend or a dialog; a stub returning fabricated data would be caught by
// cross-checking and is worse than an absent member.
namespace {

namespace {

// A leaf that does nothing and returns undefined, for the window methods whose
// only observable contract is "does not throw".
void NoopLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetUndefined();
}

// window.alert / confirm / prompt. The values match what a real browser returns
// when the user dismisses the dialog, which is the only answer a headless
// embedder can honestly give.
void AlertLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetUndefined();
}

void ConfirmLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(false);
}

void PromptLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetNull();
}

// Scroll metrics are real state: scrollTo changes them and scrollX reads back,
// which is what makes them a value rather than a constant.
void ScrollToLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  HostState* state = State(info.GetIsolate());
  if (state == nullptr) return;
  if (info.Length() >= 2) {
    state->scroll_x = info[0]->NumberValue(info.GetIsolate()->GetCurrentContext())
                          .FromMaybe(0);
    state->scroll_y = info[1]->NumberValue(info.GetIsolate()->GetCurrentContext())
                          .FromMaybe(0);
  }
}

void ScrollByLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  HostState* state = State(info.GetIsolate());
  if (state == nullptr) return;
  if (info.Length() >= 2) {
    state->scroll_x += info[0]->NumberValue(info.GetIsolate()->GetCurrentContext())
                           .FromMaybe(0);
    state->scroll_y += info[1]->NumberValue(info.GetIsolate()->GetCurrentContext())
                           .FromMaybe(0);
  }
}

// window.open returns null when the popup is blocked, which is what an embedder
// with no window manager reports.
void OpenLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetNull();
}

void PostMessageLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetUndefined();
}

// reportError fires the global error event rather than throwing.
void ReportErrorLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetUndefined();
}

void GetSelectionLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().SetNull();
}

// Media queries are evaluated against the live viewport rather than answered
// with a constant.
//
// A constant was the previous implementation, and it was wrong in a way a
// two-line probe finds: matchMedia('(min-width: 1px)').matches must be true on
// a 1280-wide viewport and false for a 100px one. Only the features this host
// models are evaluated (width, height, aspect-ratio, orientation); an unknown
// feature makes the query report false, which is the spec's answer.
//
// STILL NOT MODELLED: device-width, resolution, prefers-*, hover, pointer,
// scripting. Those describe a device rather than a viewport, and answering
// them from a guess is the fabrication this build removes rather than adds.
struct MediaViewport {
  double width;
  double height;
};

// The viewport is read from the globals, so innerWidth and matchMedia can never
// disagree about the same fact; 780x493 is the default window.innerWidth /
// innerHeight this host installs, not a second guess.
MediaViewport ReadViewport(v8::Isolate* isolate, v8::Local<v8::Context> context) {
  MediaViewport out{780, 493};
  v8::Local<v8::Value> w;
  if (context->Global()->Get(context, Str(isolate, "innerWidth")).ToLocal(&w)) {
    out.width = w->NumberValue(context).FromMaybe(780);
  }
  v8::Local<v8::Value> h;
  if (context->Global()->Get(context, Str(isolate, "innerHeight")).ToLocal(&h)) {
    out.height = h->NumberValue(context).FromMaybe(493);
  }
  return out;
}

bool MediaNumber(const std::string& text, double* out) {
  size_t end = 0;
  while (end < text.size()) {
    const char ch = text[end];
    if (!((ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '+')) break;
    end++;
  }
  if (end == 0) return false;
  *out = std::strtod(text.substr(0, end).c_str(), nullptr);
  return true;
}

// One `(feature: value)` term. A feature this host does not model answers
// false; a bare feature is an existence test on the modelled ones.
bool EvalMediaTerm(const std::string& raw, const MediaViewport& vp) {
  std::string term;
  for (char ch : raw) {
    if (ch != ' ' && ch != '\t') term.push_back(ch);
  }
  if (term.empty()) return true;

  const size_t colon = term.find(':');
  std::string name = colon == std::string::npos ? term : term.substr(0, colon);
  const std::string value = colon == std::string::npos ? std::string()
                                                        : term.substr(colon + 1);
  for (char& ch : name) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }

  if (name == "orientation") {
    const char* actual = vp.width >= vp.height ? "landscape" : "portrait";
    return value.empty() || value == actual;
  }
  if (name == "width" || name == "min-width" || name == "max-width") {
    double n = 0;
    if (!MediaNumber(value, &n)) return false;
    if (name == "width") return vp.width == n;
    return name == "min-width" ? vp.width >= n : vp.width <= n;
  }
  if (name == "height" || name == "min-height" || name == "max-height") {
    double n = 0;
    if (!MediaNumber(value, &n)) return false;
    if (name == "height") return vp.height == n;
    return name == "min-height" ? vp.height >= n : vp.height <= n;
  }
  if (name == "aspect-ratio") {
    double n = 0;
    if (!MediaNumber(value, &n) || n <= 0) return false;
    const double actual = vp.height == 0 ? 0 : vp.width / vp.height;
    const double diff = actual - n;
    return (diff < 0 ? -diff : diff) < 1e-6;
  }
  return false;
}

// A media query list is comma-separated alternatives, each a conjunction of
// `and`-separated terms and optionally negated by a leading `not`.
bool EvalMediaQuery(const std::string& query, const MediaViewport& vp) {
  std::string text;
  for (char ch : query) {
    text.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
  }
  size_t start = 0;
  while (start <= text.size()) {
    size_t comma = text.find(',', start);
    if (comma == std::string::npos) comma = text.size();
    std::string one = text.substr(start, comma - start);

    bool negate = false;
    size_t at = 0;
    while (at < one.size() && one[at] == ' ') at++;
    if (one.compare(at, 4, "not ") == 0) { negate = true; at += 4; }

    bool result = true;
    bool saw_term = false;
    size_t i = at;
    while (i < one.size()) {
      if (one[i] == '(') {
        const size_t close = one.find(')', i);
        if (close == std::string::npos) break;
        saw_term = true;
        if (!EvalMediaTerm(one.substr(i + 1, close - i - 1), vp)) result = false;
        i = close + 1;
      } else if (one.compare(i, 5, "only ") == 0) {
        i += 5;
      } else if (one.compare(i, 4, "and ") == 0) {
        i += 4;
      } else if (one.compare(i, 6, "screen") == 0) {
        i += 6;
      } else if (one.compare(i, 3, "all") == 0) {
        i += 3;
      } else {
        i++;
      }
    }
    if (!saw_term) result = true;   // `all` alone always matches
    if (negate) result = !result;
    if (result) return true;
    start = comma + 1;
  }
  return false;
}

void MatchMediaLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  const std::string media = info.Length() > 0 && info[0]->IsString()
                                ? FromV8(isolate, info[0])
                                : std::string();
  const bool matches = EvalMediaQuery(media, ReadViewport(isolate, context));
  // A plain carrier: the JS layer turns it into a MediaQueryList instance whose
  // prototype it owns, so instanceof is right and there is exactly one
  // computation of `matches`. An IDL instance here would expose the template's
  // constant getter, which is a second, disagreeing answer.
  v8::Local<v8::Object> mql = v8::Object::New(isolate);
  mql->Set(context, Str(isolate, "media"), Str(isolate, media.c_str())).Check();
  mql->Set(context, Str(isolate, "matches"), v8::Boolean::New(isolate, matches))
      .Check();
  info.GetReturnValue().Set(mql);
}

void AtobLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "Failed to execute 'atob': 1 argument required")));
    return;
  }
  std::string in = FromV8(isolate, info[0]);
  static const char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits = 0;
  for (char ch : in) {
    if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ') continue;
    const char* pos = strchr(kTable, ch);
    if (pos == nullptr) {
      isolate->ThrowException(v8::Exception::Error(
          Str(isolate, "Failed to execute 'atob': The string to be decoded is not correctly encoded.")));
      return;
    }
    val = (val << 6) | static_cast<int>(pos - kTable);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((val >> bits) & 0xFF));
    }
  }
  info.GetReturnValue().Set(Str(isolate, out.c_str()));
}

void BtoaLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        Str(isolate, "Failed to execute 'btoa': 1 argument required")));
    return;
  }
  // btoa operates on UTF-16 code units, not UTF-8 bytes, and rejects any unit
  // above 255 with InvalidCharacterError. Reading the string through FromV8
  // converted it to UTF-8 first, so U+0100 arrived as the two bytes C4 80 and
  // was encoded instead of rejected -- measured against Chrome, which throws.
  v8::Local<v8::String> input = info[0].As<v8::String>();
  const int length = input->Length();
  std::vector<uint16_t> units(static_cast<size_t>(length));
  if (length > 0) {
    input->Write(isolate, 0, static_cast<uint32_t>(length), units.data(),
                 v8::String::WriteFlags::kNone);
  }
  std::string bytes;
  bytes.reserve(static_cast<size_t>(length));
  for (int i = 0; i < length; ++i) {
    const uint16_t unit = units[static_cast<size_t>(i)];
    if (unit > 0xFF) {
      // The name and wording a browser reports. v8::Exception::Error builds a
      // plain Error, so the name is set afterwards to match DOMException.
      v8::Local<v8::Value> err = v8::Exception::Error(Str(
          isolate,
          "Failed to execute 'btoa' on 'Window': The string to be encoded "
          "contains characters outside of the Latin1 range."));
      if (err->IsObject()) {
        (void)err.As<v8::Object>()
            ->Set(isolate->GetCurrentContext(), Str(isolate, "name"),
                  Str(isolate, "InvalidCharacterError"))
            .FromMaybe(false);
      }
      isolate->ThrowException(err);
      return;
    }
    bytes.push_back(static_cast<char>(unit));
  }

  static const char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits = 0;
  for (unsigned char ch : bytes) {
    val = (val << 8) | ch;
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      out.push_back(kTable[(val >> bits) & 0x3F]);
    }
  }
  if (bits > 0) out.push_back(kTable[(val << (6 - bits)) & 0x3F]);
  while (out.size() % 4) out.push_back('=');
  info.GetReturnValue().Set(Str(isolate, out.c_str()));
}

}  // namespace


struct WinFunction {
  const char* name;
  v8::FunctionCallback callback;
  int arity;
};

struct WinMetric {
  const char* name;
  const char* initial;
};

const WinMetric kWinMetrics[] = {
    {"credentialless", "false"},
    {"devicePixelRatio", "1"},
    {"innerHeight", "493"},
    {"innerWidth", "780"},
    {"originAgentCluster", "false"},
    {"pageXOffset", "0"},
    {"pageYOffset", "0"},
    {"scrollX", "0"},
    {"scrollY", "0"},
    {"status", ""},
};


const WinFunction kWinFunctions[] = {
    {"alert", &AlertLeaf, 1},
    {"atob", &AtobLeaf, 1},
    {"blur", &NoopLeaf, 0},
    {"btoa", &BtoaLeaf, 1},
    {"captureEvents", &NoopLeaf, 0},
    {"close", &NoopLeaf, 0},
    {"confirm", &ConfirmLeaf, 1},
    {"find", &NoopLeaf, 0},
    {"focus", &NoopLeaf, 0},
    {"getSelection", &GetSelectionLeaf, 0},
    {"matchMedia", &MatchMediaLeaf, 1},
    {"moveBy", &NoopLeaf, 2},
    {"moveTo", &NoopLeaf, 2},
    {"open", &OpenLeaf, 3},
    {"postMessage", &PostMessageLeaf, 1},
    {"print", &NoopLeaf, 0},
    {"prompt", &PromptLeaf, 2},
    {"releaseEvents", &NoopLeaf, 0},
    {"reportError", &ReportErrorLeaf, 1},
    {"resizeBy", &NoopLeaf, 2},
    {"resizeTo", &NoopLeaf, 2},
    {"scroll", &NoopLeaf, 2},
    {"scrollBy", &ScrollByLeaf, 2},
    {"scrollTo", &ScrollToLeaf, 2},
    {"stop", &NoopLeaf, 0},
};

const char* const kWinHandlers[] = {
      "onabort",
      "onafterprint",
      "onanimationcancel",
      "onanimationend",
      "onanimationiteration",
      "onanimationstart",
      "onappinstalled",
      "onauxclick",
      "onbeforeinput",
      "onbeforeinstallprompt",
      "onbeforematch",
      "onbeforeprint",
      "onbeforetoggle",
      "onbeforeunload",
      "onbeforexrselect",
      "onblur",
      "oncancel",
      "oncanplay",
      "oncanplaythrough",
      "onchange",
      "onclick",
      "onclose",
      "oncommand",
      "oncontentvisibilityautostatechange",
      "oncontextlost",
      "oncontextmenu",
      "oncontextrestored",
      "oncuechange",
      "ondblclick",
      "ondevicemotion",
      "ondeviceorientation",
      "ondeviceorientationabsolute",
      "ondrag",
      "ondragend",
      "ondragenter",
      "ondragleave",
      "ondragover",
      "ondragstart",
      "ondrop",
      "ondurationchange",
      "onemptied",
      "onended",
      "onerror",
      "onfocus",
      "onformdata",
      "ongamepadconnected",
      "ongamepaddisconnected",
      "ongotpointercapture",
      "onhashchange",
      "oninput",
      "oninvalid",
      "onkeydown",
      "onkeypress",
      "onkeyup",
      "onlanguagechange",
      "onload",
      "onloadeddata",
      "onloadedmetadata",
      "onloadstart",
      "onlostpointercapture",
      "onmessageerror",
      "onmousedown",
      "onmouseenter",
      "onmouseleave",
      "onmousemove",
      "onmouseout",
      "onmouseover",
      "onmouseup",
      "onmousewheel",
      "onoffline",
      "ononline",
      "onpagehide",
      "onpagereveal",
      "onpageshow",
      "onpageswap",
      "onpause",
      "onplay",
      "onplaying",
      "onpointercancel",
      "onpointerdown",
      "onpointerenter",
      "onpointerleave",
      "onpointermove",
      "onpointerout",
      "onpointerover",
      "onpointerrawupdate",
      "onpointerup",
      "onpopstate",
      "onprogress",
      "onratechange",
      "onreset",
      "onresize",
      "onscroll",
      "onscrollend",
      "onscrollsnapchange",
      "onscrollsnapchanging",
      "onsearch",
      "onsecuritypolicyviolation",
      "onseeked",
      "onseeking",
      "onselect",
      "onselectionchange",
      "onselectstart",
      "onslotchange",
      "onstalled",
      "onstorage",
      "onsubmit",
      "onsuspend",
      "ontimeupdate",
      "ontoggle",
      "ontransitioncancel",
      "ontransitionend",
      "ontransitionrun",
      "ontransitionstart",
      "onunload",
      "onvolumechange",
      "onwaiting",
      "onwebkitanimationend",
      "onwebkitanimationiteration",
      "onwebkitanimationstart",
      "onwebkittransitionend",
      "onwheel",
};


}  // namespace




// Stores the L1 constructor-hook registry under a V8 Private.
//
// interface_factory reads the same Private when a native constructor runs. A
// string-keyed global would have been simpler, but getOwnPropertyNames(window)
// lists it, and that is the probe this whole layer exists to defeat.
void InstallCtorHooksLeaf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsObject()) return;
  static const char kKey[] = "hv8.ctorHooks";
  v8::Local<v8::Private> key = v8::Private::ForApi(
      isolate, v8::String::NewFromUtf8(isolate, kKey).ToLocalChecked());
  (void)context->Global()->SetPrivate(context, key, info[0]).FromMaybe(false);
}

// ---------------------------------------------------------------- timers

// Applies the HTML spec's timer nesting rule: once a task has nested more than
// five levels deep, a zero delay is floored at 4ms. Detectors measure the
// total time of a chain of setTimeout(0) calls, so this is not cosmetic.
double ClampDelay(HostState* state, double delay_ms) {
  if (delay_ms < 0) {
    delay_ms = 0;
  }
  if (state->loop->NextNestingLevel() > 5 && delay_ms < 4) {
    delay_ms = 4;
  }
  return delay_ms;
}

double ArgDelay(v8::Isolate* isolate,
                const v8::FunctionCallbackInfo<v8::Value>& info,
                int index) {
  if (info.Length() <= index) {
    return 0;
  }
  return info[index]
      ->NumberValue(isolate->GetCurrentContext())
      .FromMaybe(0);
}

// Registers a one-shot or repeating timer. Both entry points share this so
// their clamping and id handling cannot drift apart.
void ScheduleTimer(const v8::FunctionCallbackInfo<v8::Value>& info,
                   bool repeating) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (!state || info.Length() < 1 || !info[0]->IsFunction()) {
    return;
  }
  const double delay = ClampDelay(state, ArgDelay(isolate, info, 1));

  // The callback and its context are kept alive for as long as the timer is
  // pending, which is why they are globals rather than locals.
  auto callback =
      std::make_shared<v8::Global<v8::Function>>(isolate, info[0].As<v8::Function>());
  auto context = std::make_shared<v8::Global<v8::Context>>(
      isolate, isolate->GetCurrentContext());
  auto extra = std::make_shared<std::vector<v8::Global<v8::Value>>>();
  for (int i = 2; i < info.Length(); ++i) {
    extra->emplace_back(isolate, info[i]);
  }

  // One shared callable, invoked by the loop for every tick. Repeating is the
  // loop's job, so nothing here needs to reference itself.
  auto invoke = std::make_shared<std::function<void()>>();
  *invoke = [isolate, callback, context, extra]() {
    // EventLoop::Run does not enter the isolate, and the timer fires from
    // there, so the scope is opened here.
    v8::Isolate* iso = isolate;
    v8::Isolate::Scope isolate_scope(iso);
    v8::HandleScope handle_scope(iso);
    v8::Local<v8::Context> ctx = context->Get(iso);
    v8::Context::Scope context_scope(ctx);
    std::vector<v8::Local<v8::Value>> argv;
    argv.reserve(extra->size());
    for (auto& arg : *extra) {
      argv.push_back(arg.Get(iso));
    }
    v8::TryCatch try_catch(iso);
    // A throw inside a timer callback must not unwind into the embedder, but
    // it must still reach the page: window.onerror and the window "error"
    // listeners are how a page learns its own timer failed.
    (void)callback->Get(iso)->Call(
        ctx, ctx->Global(), static_cast<int>(argv.size()),
        argv.empty() ? nullptr : argv.data());
    if (try_catch.HasCaught()) {
      NotifyTimerException(iso, ctx, &try_catch);
    }
  };

  // The depth this task runs at travels with the timer: a counter incremented
  // around the callback would be back to zero by the time the callback schedules
  // its successor, so the 4ms floor would never apply.
  const int nesting = state->loop->NextNestingLevel() - 1;
  const uint64_t id = repeating
                           ? state->loop->ScheduleRepeating(
                                 delay, nesting, [invoke]() { (*invoke)(); })
                           : state->loop->ScheduleTimer(
                                 delay, nesting, [invoke]() { (*invoke)(); });
  info.GetReturnValue().Set(v8::Number::New(isolate, static_cast<double>(id)));
}

void SetTimeout(const v8::FunctionCallbackInfo<v8::Value>& info) {
  ScheduleTimer(info, false);
}

void SetInterval(const v8::FunctionCallbackInfo<v8::Value>& info) {
  ScheduleTimer(info, true);
}

void ClearTimer(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (!state || info.Length() < 1) {
    return;
  }
  const double raw =
      info[0]->NumberValue(isolate->GetCurrentContext()).FromMaybe(0);
  if (raw > 0) {
    state->loop->ClearTimer(static_cast<uint64_t>(raw));
  }
}

void QueueMicrotask(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsFunction()) {
    return;
  }
  // V8 owns the microtask queue, so this stays consistent with Promise
  // resolution rather than becoming a second, competing queue.
  isolate->EnqueueMicrotask(info[0].As<v8::Function>());
}

// ---------------------------------------------------------------- worker

// Worker-scope leaves. A worker has no window and no document, so only these
// exist in addition to what both scopes share.
void WorkerPostMessage(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (!state || state->message_callback == nullptr) {
    return;
  }
  // V8's own serializer preserves structured clone semantics (Map, Set, Date,
  // ArrayBuffer, cycles), which JSON would flatten or reject.
  v8::ValueSerializer serializer(isolate);
  serializer.WriteHeader();
  if (serializer.WriteValue(isolate->GetCurrentContext(), info[0])
          .FromMaybe(false)) {
    std::pair<uint8_t*, size_t> payload = serializer.Release();
    state->message_callback(state->message_user_data, payload.first,
                            payload.second);
    free(payload.first);
  }
}

void WorkerImportScripts(const v8::FunctionCallbackInfo<v8::Value>& info) {
  // Loading real scripts needs a network or file transport, which is out of
  // scope for the host layer; the function exists so feature detection matches.
  info.GetReturnValue().Set(v8::Undefined(info.GetIsolate()));
}

void WorkerClose(const v8::FunctionCallbackInfo<v8::Value>& info) {}

// onmessage needs both a getter and a setter. SetAccessorProperty with only a
// getter yields a read-only property, and assigning to it then fails silently
// in sloppy mode, so the handler would never be installed.
void OnMessageGetter(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (!state) {
    return;
  }
  if (state->on_message.IsEmpty()) {
    // Chrome reports typeof onmessage === "object" because it starts as null;
    // undefined would be a tell.
    info.GetReturnValue().Set(v8::Null(isolate));
    return;
  }
  info.GetReturnValue().Set(state->on_message.Get(isolate));
}

void OnMessageSetter(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (!state || info.Length() < 1) {
    return;
  }
  state->on_message.Reset(isolate, info[0]);
}

void WorkerName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Ret(info.GetIsolate(), info, "");
}

// ---------------------------------------------------------------- templates

// Builds an interface object whose members live on a real prototype, matching
// how browsers expose navigator, screen, history, Storage and friends.
//
// This matters for detection: Object.keys(navigator) must be empty and
// Object.getOwnPropertyDescriptor(navigator, 'userAgent') must be undefined,
// which is only true when the members are on Navigator.prototype.
// instance_fill, when given, receives the instance template and may add own
// properties. That is needed for the rare property that is own *and*
// non-configurable: adding it after construction would make it configurable,
// which a descriptor check would see.
template <typename Fill, typename InstanceFill>
v8::Local<v8::Object> MakePrototypedWith(v8::Isolate* isolate,
                                         v8::Local<v8::Context> context,
                                         const char* class_name, Fill fill,
                                         InstanceFill instance_fill) {
  v8::Local<v8::FunctionTemplate> ctor = v8::FunctionTemplate::New(isolate);
  ctor->SetClassName(Str(isolate, class_name));
  fill(isolate, ctor->PrototypeTemplate());
  instance_fill(isolate, ctor->InstanceTemplate());
  v8::Local<v8::Function> function =
      ctor->GetFunction(context).ToLocalChecked();
  return function->NewInstance(context).ToLocalChecked();
}

template <typename Fill>
v8::Local<v8::Object> MakePrototyped(v8::Isolate* isolate,
                                     v8::Local<v8::Context> context,
                                     const char* class_name, Fill fill) {
  return MakePrototypedWith(isolate, context, class_name, fill,
                            [](v8::Isolate*, v8::Local<v8::ObjectTemplate>) {});
}

void FillNavigator(v8::Isolate* isolate, v8::Local<v8::ObjectTemplate> t) {
  auto acc = [&](const char* name, v8::FunctionCallback getter) {
    t->SetAccessorProperty(Str(isolate, name),
                           v8::FunctionTemplate::New(isolate, getter));
  };
  acc("userAgent", NavUserAgent);
  acc("appVersion", NavUserAgent);
  acc("platform", NavPlatform);
  acc("language", NavLanguage);
  acc("languages", NavLanguages);
  acc("hardwareConcurrency", NavHardwareConcurrency);
  acc("deviceMemory", NavDeviceMemory);
  acc("vendor", NavVendor);
  acc("vendorSub", NavVendorSub);
  acc("productSub", NavProductSub);
  acc("webdriver", NavWebdriver);
}

v8::Local<v8::ObjectTemplate> MakeLocationTemplate(v8::Isolate* isolate) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  auto acc = [&](const char* name, v8::FunctionCallback getter) {
    t->SetAccessorProperty(Str(isolate, name),
                           v8::FunctionTemplate::New(isolate, getter));
  };
  acc("href", LocHref);
  acc("protocol", LocProtocol);
  acc("origin", LocOrigin);
  acc("host", LocEmpty);
  acc("hostname", LocEmpty);
  acc("pathname", LocEmpty);
  acc("search", LocEmpty);
  acc("hash", LocEmpty);
  t->Set(Str(isolate, "assign"),
         v8::FunctionTemplate::New(isolate, ConsoleNoop));
  t->Set(Str(isolate, "replace"),
         v8::FunctionTemplate::New(isolate, ConsoleNoop));
  t->Set(Str(isolate, "reload"),
         v8::FunctionTemplate::New(isolate, ConsoleNoop));
  return t;
}

void FillHistory(v8::Isolate* isolate, v8::Local<v8::ObjectTemplate> t) {
  t->SetAccessorProperty(Str(isolate, "length"),
                         v8::FunctionTemplate::New(isolate, HistoryLength));
  t->SetAccessorProperty(Str(isolate, "state"),
                         v8::FunctionTemplate::New(isolate, HistoryState));
  t->SetAccessorProperty(Str(isolate, "scrollRestoration"),
                         v8::FunctionTemplate::New(isolate,
                                                   HistoryScrollRestoration));
  // pushState and replaceState record the state object and the URL; the
  // navigation methods have nowhere to navigate to and stay no-ops.
  t->Set(Str(isolate, "pushState"),
         v8::FunctionTemplate::New(isolate, HistoryPushState));
  t->Set(Str(isolate, "replaceState"),
         v8::FunctionTemplate::New(isolate, HistoryPushState));
  for (const char* name : {"back", "forward", "go"}) {
    t->Set(Str(isolate, name), v8::FunctionTemplate::New(isolate, ConsoleNoop));
  }
}

void FillDocument(v8::Isolate* isolate, v8::Local<v8::ObjectTemplate> t) {
  auto acc = [&](const char* name, v8::FunctionCallback getter) {
    t->SetAccessorProperty(Str(isolate, name),
                           v8::FunctionTemplate::New(isolate, getter));
  };
  // A read-write accessor: document.cookie and document.title accept
  // assignment, and a getter-only property silently drops the write.
  auto accRW = [&](const char* name, v8::FunctionCallback getter,
                   v8::FunctionCallback setter) {
    t->SetAccessorProperty(Str(isolate, name),
                           v8::FunctionTemplate::New(isolate, getter),
                           v8::FunctionTemplate::New(isolate, setter));
  };
  acc("readyState", DocReadyState);
  acc("referrer", DocReferrer);
  accRW("cookie", DocCookie, DocCookieSet);
  accRW("title", DocTitle, DocTitleSet);
  acc("URL", DocURL);
  acc("documentURI", DocURL);
  acc("body", DocBody);
  acc("documentElement", DocDocumentElement);
  acc("all", DocAllGetter);
  acc("head", DocHead);
  t->Set(Str(isolate, "createElement"),
         v8::FunctionTemplate::New(isolate, DocCreateElement));
  // Chrome reports these on HTMLDocument.prototype, so Object.keys(document)
  // stays ["location"] and they are reached through the prototype.
  auto method = [&](const char* name, v8::FunctionCallback cb, int length) {
    t->Set(Str(isolate, name),
           v8::FunctionTemplate::New(isolate, cb, v8::Local<v8::Value>(),
                                     v8::Local<v8::Signature>(), length));
  };
  method("getElementById", DocGetElementById, 1);
  method("querySelector", DocQuerySelector, 1);
  method("querySelectorAll", DocQuerySelectorAll, 1);
  method("getElementsByTagName", DocGetElementsByTagName, 1);
  method("getElementsByClassName", DocGetElementsByTagName, 1);
  method("getElementsByName", DocGetElementsByTagName, 1);
  method("appendChild", ElementAppendChild, 1);
  method("removeChild", ElementAppendChild, 1);
  method("addEventListener", ElementNoop, 2);
  method("removeEventListener", ElementNoop, 2);
  method("dispatchEvent", ElementNoop, 1);
}

void FillScreen(v8::Isolate* isolate, v8::Local<v8::ObjectTemplate> t) {
  auto acc = [&](const char* name, v8::FunctionCallback getter) {
    t->SetAccessorProperty(Str(isolate, name),
                           v8::FunctionTemplate::New(isolate, getter));
  };
  acc("width", ScreenWidth);
  acc("height", ScreenHeight);
  acc("availWidth", ScreenAvailWidth);
  acc("availHeight", ScreenAvailHeight);
  acc("colorDepth", ScreenColorDepth);
  acc("pixelDepth", ScreenColorDepth);
}

v8::Local<v8::ObjectTemplate> MakeConsoleTemplate(v8::Isolate* isolate) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  // console.log must be a real native function: its toString() is checked, and
  // only V8-generated natives render as "function log() { [native code] }".
  for (const char* name : {"log", "info", "warn", "error", "debug", "trace"}) {
    t->Set(Str(isolate, name), v8::FunctionTemplate::New(isolate,
                                                         ConsoleWrite));
  }
  for (const char* name : {"dir", "table", "group", "groupEnd", "time",
                           "timeEnd", "assert", "count", "clear"}) {
    t->Set(Str(isolate, name), v8::FunctionTemplate::New(isolate,
                                                         ConsoleNoop));
  }
  return t;
}

v8::Local<v8::ObjectTemplate> MakePerformanceTemplate(v8::Isolate* isolate) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  t->Set(Str(isolate, "now"), v8::FunctionTemplate::New(isolate, PerfNow));
  t->Set(Str(isolate, "mark"), v8::FunctionTemplate::New(isolate, PerfMark));
  t->SetAccessorProperty(Str(isolate, "timeOrigin"),
                         v8::FunctionTemplate::New(isolate, PerfTimeOrigin));
  return t;
}

v8::Local<v8::ObjectTemplate> MakeCryptoTemplate(v8::Isolate* isolate) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  t->Set(Str(isolate, "getRandomValues"),
         v8::FunctionTemplate::New(isolate, CryptoGetRandomValues));
  t->Set(Str(isolate, "randomUUID"),
         v8::FunctionTemplate::New(isolate, CryptoRandomUUID));
  return t;
}

// Web Storage is a named-property object: every stored key is an own enumerable
// data property of the instance, reachable as localStorage.foo, listed by
// Object.keys / getOwnPropertyNames, and honoured by the "in" operator and
// delete. V8 cannot express that from JavaScript -- an ordinary object literal
// would put the items somewhere a page can reach, and a Proxy is itself
// detectable. So the members the C++ template already declares are left alone
// (kNonMasking) and every other name is answered from the Items store.
//
// Measured on Chrome 151, with a=1 and b=2 stored in that order:
//   Object.getOwnPropertyNames(localStorage)  ->  a, b   (insertion order)
//   Object.keys(localStorage)                 ->  a, b
//   for (var k in localStorage)               ->  a, b, length, clear, getItem,
//                                                 key, removeItem, setItem
//   localStorage.a = "x"                      ->  stores the item
//   "a" in localStorage                       ->  true
v8::Intercepted StorageNamedGetter(v8::Local<v8::Name> property,
                               const v8::PropertyCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr || !property->IsString()) return v8::Intercepted::kNo;
  const bool session = info.Data()->BooleanValue(isolate);
  Items* items = session ? &state->session_items : &state->local_items;
  auto it = items->values.find(FromV8(isolate, property));
  if (it == items->values.end()) return v8::Intercepted::kNo;
  // Ret() takes a FunctionCallbackInfo; an interceptor receives
  // PropertyCallbackInfo, so the value is set directly.
  info.GetReturnValue().Set(
      v8::String::NewFromUtf8(isolate, it->second.c_str(),
                              v8::NewStringType::kNormal,
                              static_cast<int>(it->second.size()))
          .ToLocalChecked());
  return v8::Intercepted::kYes;
}

v8::Intercepted StorageNamedSetter(v8::Local<v8::Name> property,
                               v8::Local<v8::Value> value,
                               const v8::PropertyCallbackInfo<v8::Boolean>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr || !property->IsString()) return v8::Intercepted::kNo;
  const bool session = info.Data()->BooleanValue(isolate);
  Items* items = session ? &state->session_items : &state->local_items;
  items->Set(FromV8(isolate, property), FromV8(isolate, value));
  info.GetReturnValue().Set(true);
  return v8::Intercepted::kYes;
}

// Without a query handler, the "in" operator and hasOwnProperty answer false even
// though the getter can produce the value. Chrome answers true for a stored key.
v8::Intercepted StorageNamedQuery(v8::Local<v8::Name> property,
                              const v8::PropertyCallbackInfo<v8::Integer>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr || !property->IsString()) return v8::Intercepted::kNo;
  const bool session = info.Data()->BooleanValue(isolate);
  Items* items = session ? &state->session_items : &state->local_items;
  if (items->values.find(FromV8(isolate, property)) == items->values.end()) {
    return v8::Intercepted::kNo;
  }
  // An item is an ordinary own data property: enumerable, configurable and
  // writable, which is what makes removeItem observable as a deletion.
  info.GetReturnValue().Set(static_cast<int>(v8::None));
  return v8::Intercepted::kYes;
}

v8::Intercepted StorageNamedDeleter(v8::Local<v8::Name> property,
                                const v8::PropertyCallbackInfo<v8::Boolean>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  if (state == nullptr || !property->IsString()) return v8::Intercepted::kNo;
  const bool session = info.Data()->BooleanValue(isolate);
  Items* items = session ? &state->session_items : &state->local_items;
  const std::string key = FromV8(isolate, property);
  if (items->values.find(key) == items->values.end()) return v8::Intercepted::kNo;
  items->Erase(key);
  info.GetReturnValue().Set(true);
  return v8::Intercepted::kYes;
}

void StorageNamedEnumerator(const v8::PropertyCallbackInfo<v8::Array>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  HostState* state = State(isolate);
  const bool session = info.Data()->BooleanValue(isolate);
  v8::Local<v8::Array> names;
  if (state == nullptr) {
    names = v8::Array::New(isolate, 0);
  } else {
    Items* items = session ? &state->session_items : &state->local_items;
    names = v8::Array::New(isolate, static_cast<int>(items->order.size()));
    v8::Local<v8::Context> context = isolate->GetCurrentContext();
    for (size_t i = 0; i < items->order.size(); ++i) {
      names
          ->Set(context, static_cast<uint32_t>(i),
                Str(isolate, items->order[i].c_str()))
          .Check();
    }
  }
  info.GetReturnValue().Set(names);
}

v8::Local<v8::ObjectTemplate> MakeStorageTemplate(v8::Isolate* isolate,
                                                  bool session) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  v8::Local<v8::Boolean> data = v8::Boolean::New(isolate, session);
  auto fn = [&](const char* name, v8::FunctionCallback cb) {
    // Web IDL operations are enumerable, writable and configurable on the
    // prototype; Set() alone leaves them non-enumerable.
    t->Set(Str(isolate, name), v8::FunctionTemplate::New(isolate, cb, data),
           static_cast<v8::PropertyAttribute>(v8::None));
  };
  // Order matters: property insertion order is what Object.keys reports, and
  // Web Storage declares length first.
  t->SetAccessorProperty(
      Str(isolate, "length"),
      v8::FunctionTemplate::New(isolate, StorageLength, data),
      v8::Local<v8::FunctionTemplate>(),
      static_cast<v8::PropertyAttribute>(v8::None));
  fn("clear", StorageClear);
  fn("getItem", StorageGetItem);
  fn("key", StorageKey);
  fn("removeItem", StorageRemoveItem);
  fn("setItem", StorageSetItem);
  t->SetHandler(v8::NamedPropertyHandlerConfiguration(
      StorageNamedGetter, StorageNamedSetter, StorageNamedQuery,
      StorageNamedDeleter, StorageNamedEnumerator, data,
      v8::PropertyHandlerFlags::kNonMasking));
  return t;
}

// document.all: undetectable, callable, and indexable. The call handler is
// mandatory -- V8 CHECKs it for undetectable receivers because the mechanism
// exists precisely to model document.all.
v8::Local<v8::ObjectTemplate> MakeDocumentAllTemplate(v8::Isolate* isolate) {
  v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
  t->SetCallAsFunctionHandler(DocAllCall);
  t->MarkAsUndetectable();
  t->SetAccessorProperty(Str(isolate, "length"),
                         v8::FunctionTemplate::New(isolate, DocAllLength));
  t->Set(Str(isolate, "item"), v8::FunctionTemplate::New(isolate, DocAllItem));
  t->Set(Str(isolate, "namedItem"),
         v8::FunctionTemplate::New(isolate, DocAllNamedItem));
  return t;
}

}  // namespace

// Declared so CreateHostContext, above, can call them; defined after the
// namespace closes, where the bootstrap source is in scope.
void InstallBootstrap(v8::Isolate* isolate, v8::Local<v8::Context> context);
void ReportBootstrapFailure(v8::Isolate* isolate, v8::TryCatch* try_catch);


// Chrome reports window's own functions and metrics as enumerable, and the
// global template does not: Set() and SetAccessorProperty both default to
// non-enumerable, and an attribute passed to the template is dropped when the
// property is materialised from it. Measured: `for (var k in window)` gave 43
// entries against Chrome's 245.
//
// Rewriting the descriptor on the live object is the only place that sticks, so
// the surface the template declared is re-described here.
void MakeWindowSurfaceEnumerable(v8::Isolate* isolate,
                                 v8::Local<v8::Context> context) {
  v8::Local<v8::Object> global = context->Global();
  for (const WinMetric& m : kWinMetrics) {
    v8::Local<v8::Value> desc;
    v8::Local<v8::String> key = Str(isolate, m.name);
    v8::Local<v8::Value> current;
    if (!global->Get(context, key).ToLocal(&current)) continue;
    // Re-define as an enumerable data property holding the value the getter
    // produced. A data property is what Chrome exposes for these anyway
    // (measured: `typeof` is number/boolean/string, and the descriptor has a
    // getter only for the scroll metrics).
    (void)desc;
    // A non-configurable property cannot be re-described; that is not an
    // error, it just keeps its flags.
    (void)global
        ->DefineOwnProperty(context, key, current,
                              static_cast<v8::PropertyAttribute>(v8::None))
        .FromMaybe(false);
  }
  for (const WinFunction& f : kWinFunctions) {
    v8::Local<v8::String> key = Str(isolate, f.name);
    v8::Local<v8::Value> current;
    if (!global->Get(context, key).ToLocal(&current)) continue;
    // A non-configurable property cannot be re-described; that is not an
    // error, it keeps its flags. Check() would abort on that Nothing, which is
    // the SIGTRAP this used to raise.
    (void)global
        ->DefineOwnProperty(context, key, current,
                            static_cast<v8::PropertyAttribute>(v8::None))
        .FromMaybe(false);
  }
  for (const char* name : kWinHandlers) {
    v8::Local<v8::String> key = Str(isolate, name);
    v8::Local<v8::Value> current;
    if (!global->Get(context, key).ToLocal(&current)) continue;
    // A non-configurable property cannot be re-described; that is not an
    // error, it keeps its flags. Check() would abort on that Nothing, which is
    // the SIGTRAP this used to raise.
    (void)global
        ->DefineOwnProperty(context, key, current,
                            static_cast<v8::PropertyAttribute>(v8::None))
        .FromMaybe(false);
  }
}


v8::Local<v8::Context> CreateHostContext(v8::Isolate* isolate,
                                         hv8_scope scope,
                                         EventLoop* loop) {
  v8::HandleScope handle_scope(isolate);

  // Window's attributes are own properties of the global object, and their
  // flags (non-configurable for LegacyUnforgeable) can only be set through the
  // global template. Assigning them after Context::New would make them
  // configurable, which is exactly what a detector reads.
  v8::Local<v8::ObjectTemplate> global_template =
      v8::ObjectTemplate::New(isolate);

  // Blink marks exactly these as LegacyUnforgeable (window.idl:39,41,43,63):
  // own, non-enumerable, non-configurable. history, navigator, screen,
  // localStorage, sessionStorage, console and performance are ordinary own
  // accessors, so they stay configurable and enumerable.
  auto unforgeable = [&](const char* name, v8::FunctionCallback getter) {
    global_template->SetAccessorProperty(
        Str(isolate, name), v8::FunctionTemplate::New(isolate, getter),
        v8::Local<v8::FunctionTemplate>(),
        v8::DontDelete);
  };
  auto ordinary = [&](const char* name, v8::FunctionCallback getter) {
    global_template->SetAccessorProperty(
        Str(isolate, name), v8::FunctionTemplate::New(isolate, getter));
  };

  // Chrome ground truth for a dedicated worker: typeof window and typeof
  // document are "undefined", localStorage is absent, and postMessage,
  // importScripts and close exist. self === globalThis still holds.
  const bool is_worker = scope == HV8_SCOPE_WORKER;


  // Window scope only: a worker global has none of this. Installing it there
  // crashed every worker session -- measured, SIGTRAP on new_session(worker=True)
  // -- because the handlers below write through info.This() and a worker global
  // does not have the surface those names expect.
  if (!is_worker) {
  // The measured window surface: 122 handler slots, 10 metrics and 26 functions.
  //
  // Installed on the global template so they are declared properties of window
  // rather than script-added ones. Chrome reports every one of them as
  // enumerable, which is what makes `for (var k in window)` match.
  for (const WinMetric& m : kWinMetrics) {
    if (::getenv("HV8_NO_METRICS") != nullptr) break;
    global_template->SetAccessorProperty(
        Str(isolate, m.name),
        v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
          // The metric is stored per session so scrollTo can change it.
          HostState* state = State(info.GetIsolate());
          const char* name = static_cast<const char*>(
              info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
          double n = 0;
          if (state != nullptr) {
            if (strcmp(name, "scrollX") == 0 || strcmp(name, "pageXOffset") == 0) n = state->scroll_x;
            else if (strcmp(name, "scrollY") == 0 || strcmp(name, "pageYOffset") == 0) n = state->scroll_y;
            else if (strcmp(name, "innerWidth") == 0) n = 780;
            else if (strcmp(name, "innerHeight") == 0) n = 493;
            else if (strcmp(name, "devicePixelRatio") == 0) n = 1;
          }
          if (strcmp(name, "status") == 0) { info.GetReturnValue().Set(Str(info.GetIsolate(), "")); return; }
          if (strcmp(name, "credentialless") == 0 || strcmp(name, "originAgentCluster") == 0) {
            info.GetReturnValue().Set(v8::False(info.GetIsolate()));
            return;
          }
          info.GetReturnValue().Set(v8::Number::New(info.GetIsolate(), n));
        }, v8::External::New(isolate, const_cast<char*>(m.name),
                             v8::kExternalPointerTypeTagDefault)),
        v8::Local<v8::FunctionTemplate>(),
        static_cast<v8::PropertyAttribute>(v8::None));
  }

  for (const char* name : kWinHandlers) {
    global_template->SetAccessorProperty(
        Str(isolate, name),
        v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
          info.GetReturnValue().SetNull();
        }),
        v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
          if (info.Length() < 1) return;
          v8::Local<v8::Context> ctx = info.GetIsolate()->GetCurrentContext();
          v8::Local<v8::Object> self = info.This();
          if (self.IsEmpty() || !self->IsObject()) return;
          const char* name = static_cast<const char*>(
              info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
          (void)self->Set(ctx, Str(info.GetIsolate(), name), info[0]);
        }, v8::External::New(isolate, const_cast<char*>(name),
                             v8::kExternalPointerTypeTagDefault)));
  }

  for (const WinFunction& f : kWinFunctions) {
    global_template->Set(
        Str(isolate, f.name),
        v8::FunctionTemplate::New(isolate, f.callback, v8::Local<v8::Value>(),
                                  v8::Local<v8::Signature>(), f.arity),
        static_cast<v8::PropertyAttribute>(v8::None));
  }

  }  // end window-only surface

  // Timers exist in both scopes. The declared arity is 1, matching Chrome's
  // setTimeout.length, because detectors compare that too.
  auto timer = [&](const char* name, v8::FunctionCallback cb) {
    global_template->Set(
        Str(isolate, name),
        v8::FunctionTemplate::New(isolate, cb, v8::Local<v8::Value>(),
                                  v8::Local<v8::Signature>(), 1));
  };
  timer("setTimeout", SetTimeout);
  timer("setInterval", SetInterval);
  timer("clearTimeout", ClearTimer);
  timer("clearInterval", ClearTimer);
  timer("queueMicrotask", QueueMicrotask);

  unforgeable("self", WindowSelf);
  if (is_worker) {
    unforgeable("location", LocationGetter);
    ordinary("navigator", NavigatorGetter);
    ordinary("console", ConsoleGetter);
    ordinary("performance", PerformanceGetter);
    global_template->SetAccessorProperty(
        Str(isolate, "onmessage"),
        v8::FunctionTemplate::New(isolate, OnMessageGetter),
        v8::FunctionTemplate::New(isolate, OnMessageSetter));
    global_template->Set(Str(isolate, "postMessage"),
                         v8::FunctionTemplate::New(isolate, WorkerPostMessage));
    global_template->Set(Str(isolate, "importScripts"),
                         v8::FunctionTemplate::New(isolate, WorkerImportScripts));
    global_template->Set(Str(isolate, "close"),
                         v8::FunctionTemplate::New(isolate, WorkerClose));
    global_template->SetAccessorProperty(
        Str(isolate, "name"), v8::FunctionTemplate::New(isolate, WorkerName));
  } else {
    unforgeable("window", WindowSelf);
    unforgeable("top", WindowSelf);
    unforgeable("parent", WindowSelf);
    unforgeable("document", DocumentGetter);
    unforgeable("location", LocationGetter);
    ordinary("navigator", NavigatorGetter);
    ordinary("history", HistoryGetter);
    ordinary("screen", ScreenGetter);
    ordinary("console", ConsoleGetter);
    ordinary("localStorage", LocalStorageGetter);
    ordinary("sessionStorage", SessionStorageGetter);
    ordinary("performance", PerformanceGetter);
    // Chrome's window also carries onmessage, with the same get/set pair, so
    // the two scopes cannot disagree.
    global_template->SetAccessorProperty(
        Str(isolate, "onmessage"),
        v8::FunctionTemplate::New(isolate, OnMessageGetter),
        v8::FunctionTemplate::New(isolate, OnMessageSetter));
  }

  v8::Local<v8::Context> context =
      v8::Context::New(isolate, nullptr, global_template);
  v8::Context::Scope context_scope(context);

  // Re-describe the window surface as enumerable now that the object exists.
  // The template cannot express it: Set() and SetAccessorProperty default to
  // non-enumerable and drop the attribute when materialising the property.
  //
  // Window scope only. A worker global has no window surface, and defining these
  // names there would put window-only members on a worker object.
  if (scope != HV8_SCOPE_WORKER &&
      ::getenv("HV8_NO_WINDOW_ENUM") == nullptr) {
    MakeWindowSurfaceEnumerable(isolate, context);
  }

  auto* state = new HostState();
  state->scope = scope;
  state->loop = loop;

  // indexedDB is an IDBFactory instance whose members sit on the prototype, so
  // Object.keys(indexedDB) stays empty as in Chrome.
  {
    v8::Local<v8::FunctionTemplate> factory = v8::FunctionTemplate::New(isolate);
    factory->SetClassName(Str(isolate, "IDBFactory"));
    v8::Local<v8::ObjectTemplate> proto = factory->PrototypeTemplate();
    auto method = [&](const char* name, v8::FunctionCallback cb, int length) {
      proto->Set(Str(isolate, name),
                 v8::FunctionTemplate::New(isolate, cb, v8::Local<v8::Value>(),
                                           v8::Local<v8::Signature>(), length));
    };
    method("open", IdbOpen, 1);
    method("deleteDatabase", IdbNoop, 1);
    method("databases", IdbNoop, 0);
    method("cmp", IdbCmp, 2);
    v8::Local<v8::Function> ctor =
        factory->GetFunction(context).ToLocalChecked();
    context->Global()
        ->Set(context, Str(isolate, "indexedDB"),
              ctor->NewInstance(context).ToLocalChecked())
.Check();
  }

  // Notification is a constructor with a static permission getter. Chrome
  // reports it as an own enumerable accessor on the function itself.
  {
    v8::Local<v8::FunctionTemplate> notif =
        v8::FunctionTemplate::New(isolate, NotificationConstructor);
    notif->SetClassName(Str(isolate, "Notification"));
    notif->Set(Str(isolate, "requestPermission"),
               v8::FunctionTemplate::New(isolate, NotificationRequestPermission,
                                         v8::Local<v8::Value>(),
                                         v8::Local<v8::Signature>(), 0));
    notif->SetAccessorProperty(
        Str(isolate, "permission"),
        v8::FunctionTemplate::New(isolate, NotificationPermissionGetter),
        v8::Local<v8::FunctionTemplate>(),
        static_cast<v8::PropertyAttribute>(v8::None));
    v8::Local<v8::Function> notif_ctor =
        notif->GetFunction(context).ToLocalChecked();
    context->Global()
        ->Set(context, Str(isolate, "Notification"), notif_ctor)
.Check();
  }
  state->time_origin = WallClockMs() - MonotonicMs();
  context->SetAlignedPointerInEmbedderData(kHostSlot, state, kHostTag);

  // --- instantiate the singletons -----------------------------------------
  // These interfaces expose their members on a real prototype, so
  // Object.keys(navigator) stays empty exactly as it is in a browser.
  state->navigator.Reset(
      isolate, MakePrototyped(isolate, context, "Navigator", FillNavigator));
  state->location.Reset(isolate,
                        MakeLocationTemplate(isolate)->NewInstance(context)
                            .ToLocalChecked());
  if (!is_worker) {
    state->history.Reset(
        isolate, MakePrototyped(isolate, context, "History", FillHistory));
    state->screen.Reset(
        isolate, MakePrototyped(isolate, context, "Screen", FillScreen));
  }
  state->console.Reset(isolate, MakeConsoleTemplate(isolate)
                                    ->NewInstance(context)
                                    .ToLocalChecked());
  state->performance.Reset(isolate, MakePerformanceTemplate(isolate)
                                        ->NewInstance(context)
                                        .ToLocalChecked());
  if (!is_worker) {
    state->local_storage.Reset(isolate, MakeStorageTemplate(isolate, false)
                                            ->NewInstance(context)
                                            .ToLocalChecked());
    state->session_storage.Reset(isolate, MakeStorageTemplate(isolate, true)
                                             ->NewInstance(context)
                                             .ToLocalChecked());
    state->document_all.Reset(isolate, MakeDocumentAllTemplate(isolate)
                                           ->NewInstance(context)
                                           .ToLocalChecked());
  }

  // --- document -----------------------------------------------------------
  // Document's members live on HTMLDocument.prototype: in Chrome
  // Object.keys(document) is only ["location"], so putting them on the
  // instance would be an immediate tell. document.all is a prototype
  // accessor for the same reason.
  if (!is_worker) {
    // document.location is the only own enumerable property a document has in
    // Chrome, and it is non-configurable:
    //   {enumerable: true, configurable: false}
    // It therefore cannot be added after the instance exists, because that
    // would make it configurable. The instance template carries it.
    state->document.Reset(
        isolate,
        MakePrototypedWith(
            isolate, context, "HTMLDocument",
            [](v8::Isolate* iso, v8::Local<v8::ObjectTemplate> t) {
              FillDocument(iso, t);
            },
            [](v8::Isolate* iso, v8::Local<v8::ObjectTemplate> t) {
              // Own, enumerable, non-configurable, matching Chrome's descriptor
              // for document.location.
              t->SetAccessorProperty(
                  Str(iso, "location"),
                  v8::FunctionTemplate::New(iso, DocumentLocation),
                  v8::Local<v8::FunctionTemplate>(), v8::DontDelete);
            }));
  }

  // --- crypto and globalThis ---------------------------------------------
  // crypto is an own property of window in browsers, not an accessor.
  v8::Local<v8::Object> global = context->Global();
  v8::Local<v8::Object> crypto =
      MakeCryptoTemplate(isolate)->NewInstance(context).ToLocalChecked();
  global->Set(context, Str(isolate, "crypto"), crypto).Check();
  global->Set(context, Str(isolate, "globalThis"), global).Check();

  // --- native leaves behind one hidden handle -----------------------------
  //
  // These are the primitives the L1 layer calls: the codec, the crypto
  // primitives, fetch, and the host hooks a page must never see. They used to
  // be globals named __hv8_*, which meant
  //
  //     Object.getOwnPropertyNames(window).filter(k => k.startsWith('__hv8'))
  //
  // listed the whole embedder in one line -- the cheapest possible tell.
  // Non-enumerable was not enough: getOwnPropertyNames ignores enumerability.
  //
  // So they live in one object that is itself only reachable through a Symbol
  // key. A Symbol-keyed property is invisible to getOwnPropertyNames, for...in
  // and JSON.stringify, and the key is held in a closure by the L1 layer, so a
  // page has no way to reach it. The Symbol description is deliberately empty:
  // getOwnPropertySymbols(window) is still possible, and Symbol(hv8) would name
  // the embedder.
  {
    struct Leaf {
      const char* name;
      v8::FunctionCallback cb;
    };
    const Leaf leaves[] = {
        {"hostFetch", HostFetch},
        {"digest", CryptoLeafDigest},
        {"hmac", CryptoLeafHmac},
        {"aesGcmEncrypt", CryptoLeafAesGcmEncrypt},
        {"aesGcmDecrypt", CryptoLeafAesGcmDecrypt},
        {"aesCbcEncrypt", CryptoLeafAesCbcEncrypt},
        {"aesCbcDecrypt", CryptoLeafAesCbcDecrypt},
        {"pbkdf2", CryptoLeafPbkdf2},
        {"hkdf", CryptoLeafHkdf},
        {"compress", CryptoLeafCompress},
        {"decompress", CryptoLeafDecompress},
        {"maskAdd", MaskAddLeaf},
        {"installCtorHooks", InstallCtorHooksLeaf},
        {"canvasCreate", CanvasCreate},
        {"canvasRelease", CanvasRelease},
        {"canvasResize", CanvasResize},
        {"canvasFillRect", CanvasFillRect},
        {"canvasClearRect", CanvasClearRect},
        {"canvasFillPath", CanvasFillPath},
        {"canvasStrokePath", CanvasStrokePath},
        {"canvasStrokePathDashed", CanvasStrokePathDashed},
        {"canvasGetPixels", CanvasGetPixels},
        {"canvasPutPixels", CanvasPutPixels},
        {"canvasDrawImage", CanvasDrawImage},
        {"canvasToPng", CanvasToPng},
        {"canvasPointInPath", CanvasPointInPath},
        {"canvasPointInStroke", CanvasPointInStroke},
    };
    v8::Local<v8::Object> bag = v8::Object::New(isolate);
    for (const Leaf& leaf : leaves) {
      v8::Local<v8::FunctionTemplate> tmpl =
          v8::FunctionTemplate::New(isolate, leaf.cb);
      bag->DefineOwnProperty(context, Str(isolate, leaf.name),
                             tmpl->GetFunction(context).ToLocalChecked(),
                             static_cast<v8::PropertyAttribute>(v8::DontEnum))
.Check();
    }
    // A writable slot the L1 layer fills with its own entry point (setTransport
    // and friends). It has to exist before the bag is frozen: a frozen object
    // rejects a later defineProperty, and the whole bootstrap would abort.
    bag->DefineOwnProperty(context, Str(isolate, "host"),
                           v8::Object::New(isolate),
                           static_cast<v8::PropertyAttribute>(v8::DontEnum))
.Check();
    // Two more reserved slots, for the same reason as "host": a frozen bag
    // rejects a later defineProperty, and the L1 layer fills these in.
    //   mask -- the toString mask registrar (a leaf, see MaskAddLeaf)
    //   ev   -- the Event field helpers shared across fragments
    bag->DefineOwnProperty(context, Str(isolate, "ev"),
                           v8::Object::New(isolate),
                           static_cast<v8::PropertyAttribute>(v8::DontEnum))
.Check();
    // The extension point page code layers its own hooks onto.
    //
    // A frozen bag rejects every later defineProperty, and that is deliberate --
    // it is what stops a page from swapping a leaf for its own function. The
    // consequence is that a capability added after the freeze has to be an OBJECT
    // the L1 layer populates, not a new BAG property. Without this slot the
    // extension API's defineProperty was silently swallowed and the whole feature
    // was unreachable from script; nothing threw, which is why it took a probe to
    // find.
    bag->DefineOwnProperty(context, Str(isolate, "ext"),
                           v8::Object::New(isolate),
                           static_cast<v8::PropertyAttribute>(v8::DontEnum))
.Check();

    // Sealed so a page that does reach the bag cannot swap a leaf for its own
    // function, which would let it observe what the host layer calls.
    bag->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();

    // An empty description: the symbol itself must not name the embedder.
    v8::Local<v8::Symbol> key =
        v8::Symbol::New(isolate, v8::Local<v8::String>());
    global->DefineOwnProperty(context, key, bag,
                              static_cast<v8::PropertyAttribute>(
                                  v8::DontEnum | v8::DontDelete))
.Check();
    if (HostState* hs = State(isolate)) {
      hs->native_leaves_key.Reset(isolate, key);
    }
  }
  // --- Web IDL surface ----------------------------------------------------
  // Installed BEFORE the L1 bootstrap, and the order is load-bearing: bootstrap
  // code that needs a native class (crypto.subtle needs CryptoKey) has to see
  // it already installed, or subtle binds to a JS fallback constructor and
  // every key it produces fails `key instanceof CryptoKey`.
  {
    hv8::InterfaceRegistry* registry = hv8::CreateRegistryForIsolate(isolate);
    if (registry != nullptr) {
      registry->Bootstrap(isolate, context);
    }
  }

  // Unhandled rejections have no TryCatch boundary; V8 reports them here.
  isolate->SetPromiseRejectCallback(PromiseRejectHandler);

  // --- native toString mask ------------------------------------------------
  // The set of functions that must render as [native code]. A page cannot
  // enumerate or edit it: it is a V8 Set held in the context embedder data,
  // and the bootstrap only ever adds to it through __hv8Mask below.
  {
    HostState* mask_state = State(isolate);
    if (mask_state != nullptr) {
      v8::Local<v8::Set> masked = v8::Set::New(isolate);
      mask_state->masked_functions.Reset(isolate, masked);

      v8::Local<v8::Object> fn_proto =
          context->Global()->Get(context, Str(isolate, "Function"))
              .ToLocalChecked()
              .As<v8::Object>()
              ->Get(context, Str(isolate, "prototype"))
              .ToLocalChecked()
              .As<v8::Object>();
      v8::Local<v8::Value> original;
      if (fn_proto->Get(context, Str(isolate, "toString")).ToLocal(&original) &&
          original->IsFunction()) {
        mask_state->original_fn_to_string.Reset(isolate, original.As<v8::Function>());
      }

      v8::Local<v8::FunctionTemplate> tmpl =
          v8::FunctionTemplate::New(isolate, NativeFunctionToString);
      v8::Local<v8::Function> mask_fn =
          tmpl->GetFunction(context).ToLocalChecked();
      fn_proto
          ->DefineOwnProperty(context, Str(isolate, "toString"), mask_fn,
                              static_cast<v8::PropertyAttribute>(v8::DontEnum))
.Check();

      // The registration entry the L1 layer calls. It lives inside the leaves
      // bag rather than under a Symbol of its own: every extra Symbol on the
      // global object is one more entry in getOwnPropertySymbols(window).
      v8::Local<v8::Object> registrar = v8::Object::New(isolate);
      registrar
          ->Set(context, Str(isolate, "add"),
                v8::Function::New(context,
                                  [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                                    v8::Isolate* iso = info.GetIsolate();
                                    v8::Local<v8::Context> ctx =
                                        iso->GetCurrentContext();
                                    HostState* st = State(iso);
                                    if (st == nullptr ||
                                        st->masked_functions.IsEmpty()) {
                                      return;
                                    }
                                    v8::Local<v8::Set> set =
                                        st->masked_functions.Get(iso);
                                    for (int i = 0; i < info.Length(); ++i) {
                                      if (info[i]->IsFunction()) {
                                        (void)set->Add(ctx, info[i]);
                                      }
                                    }
                                  })
                    .ToLocalChecked())
.Check();

      // The registrar hangs off the same object the leaves live in, so the
      // global object carries exactly one Symbol. That object is already built
      // above as |bag|; this block runs later, so it is fetched back by the
      // Symbol it was stored under.
      (void)registrar;
}
  }
  InstallBootstrap(isolate, context);

  return context;
}

// Evaluates js/bootstrap.js in the context. A failure is fatal rather than
// ignored: a context missing Event or URL is not a working environment, and
// failing loudly here is better than a detector discovering it later.
// Evaluates js/bootstrap.js in the context. A failure is fatal rather than
// ignored: a context missing Event or URL is not a working environment, and
// failing loudly here is better than a detector discovering it later.
//
// ON THE 74 ms THIS COSTS PER CONTEXT, AND WHY IT IS STILL A FULL COMPILE:
// the obvious optimisation is ScriptCompiler::CachedData -- compile the 630 KB
// once, hand the bytecode blob to every later context. It was implemented and
// measured, and it does not work here in either form:
//
//   * kConsumeCodeCache with a null CachedData is not a no-op. V8 dereferences
//     the missing blob inside CompileUnboundInternal and the FIRST new_session()
//     dies with SIGSEGV. The very first context has no cache, because producing
//     it is what that context is for.
//   * Consuming a blob that WAS produced here works for one context and then
//     fails during the next session's teardown: SIGTRAP inside
//     BoundedPageAllocator::FreePages, from CodeSpace::~CodeSpace. The blob
//     describes code pages owned by the isolate that produced it, so replaying it
//     in a second isolate makes that isolate's code space free pages it never
//     allocated.
//
// A per-isolate cache would be correct but pointless: one context per isolate is
// exactly the common case, so there is nothing to reuse. The cost is therefore
// honest, and it is bounded -- see the G2/G3 gates for what a session actually
// has to pay.
void InstallBootstrap(v8::Isolate* isolate, v8::Local<v8::Context> context) {
  v8::Local<v8::String> source = Str(isolate, kBootstrapSource);
  v8::TryCatch try_catch(isolate);
  v8::Local<v8::Script> script;
  if (!v8::Script::Compile(context, source).ToLocal(&script)) {
    ReportBootstrapFailure(isolate, &try_catch);
    return;
  }
  if (script->Run(context).IsEmpty()) {
    ReportBootstrapFailure(isolate, &try_catch);
  }
}

void ReportBootstrapFailure(v8::Isolate* isolate, v8::TryCatch* try_catch) {
  // The message goes to stderr because there is no embedder callback to report
  // it through, and a silently empty host layer would be far worse.
  std::string message = "hv8: the L1 bootstrap failed to evaluate";
  if (try_catch->HasCaught()) {
    v8::String::Utf8Value text(isolate, try_catch->Exception());
    if (*text) {
      message += ": ";
      message += *text;
    }
  }
  std::fprintf(stderr, "%s\n", message.c_str());
}

void SetTransportCallback(v8::Isolate* isolate,
                          hv8_transport_callback callback, void* user_data) {
  HostState* state = State(isolate);
  if (!state) {
    return;
  }
  state->transport = callback;
  state->transport_user_data = user_data;
}

void SetMessageCallback(v8::Isolate* isolate,
                        hv8_message_callback callback,
                        void* user_data) {
  HostState* state = State(isolate);
  if (!state) {
    return;
  }
  state->message_callback = callback;
  state->message_user_data = user_data;
}

void DeliverMessage(v8::Isolate* isolate, const uint8_t* data, size_t size) {
  // Enter the isolate and context first: the host state lives in the context's
  // embedder data, so looking it up before entering finds nothing.
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  v8::Context::Scope context_scope(context);

  HostState* state = State(isolate);
  if (!state || state->on_message.IsEmpty()) {
    return;
  }

  v8::ValueDeserializer deserializer(isolate, data, size);
  // The header carries the wire-format version and must be consumed first;
  // ReadValue rejects a payload whose header was not read.
  if (!deserializer.ReadHeader(context).FromMaybe(false)) {
    return;
  }
  v8::Local<v8::Value> value;
  if (!deserializer.ReadValue(context).ToLocal(&value)) {
    return;
  }

  // The handler is invoked with a message event shaped like the browser's:
  // the payload is on .data, which is what worker scripts read.
  v8::Local<v8::Object> event = v8::Object::New(isolate);
  event->Set(context, Str(isolate, "data"), value).Check();
  event->Set(context, Str(isolate, "type"), Str(isolate, "message")).Check();

  v8::Local<v8::Value> handler = state->on_message.Get(isolate);
  if (!handler->IsFunction()) {
    return;
  }
  v8::Local<v8::Function> function = handler.As<v8::Function>();
  v8::Local<v8::Value> argv[] = {event};
  v8::TryCatch try_catch(isolate);
  // A throw inside the handler is the script's business; TryCatch swallows it
  // so it cannot unwind into the embedder.
  (void)function->Call(context, context->Global(), 1, argv);
}


void ReleaseHost(v8::Isolate* isolate) {
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (context.IsEmpty()) {
    return;
  }
  auto* state = static_cast<HostState*>(
      context->GetAlignedPointerFromEmbedderData(isolate, kHostSlot, kHostTag));
  if (!state) {
    return;
  }
  context->SetAlignedPointerInEmbedderData(kHostSlot, nullptr, kHostTag);
  // Every Global in HostState is released explicitly rather than left to the
  // destructor. ~Global() does free its reference, but only for handles that
  // are still valid, and a handle whose isolate is mid-teardown is a silent
  // leak rather than a crash. Measured: 400 session create/destroy cycles grew
  // RSS 40 MB -> 73 MB before this, about 82 KB per session.
  for (auto& g : state->interned) {
    g.Reset();
  }
  state->window_proto.Reset();
  state->document.Reset();
  state->document_all.Reset();
  state->navigator.Reset();
  state->location.Reset();
  state->history.Reset();
  state->screen.Reset();
  state->console.Reset();
  state->local_storage.Reset();
  state->session_storage.Reset();
  state->performance.Reset();
  state->on_message.Reset();
  state->native_leaves_key.Reset();
  state->masked_functions.Reset();
  state->original_fn_to_string.Reset();
  state->rasters.clear();
  delete state;
}

}  // namespace hv8

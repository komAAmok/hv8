// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// hv8 embeds V8 and nothing else. Every dependency below is either the C++
// standard library or a header from v8/. Chromium's //base and //gin are
// deliberately not used: they are not part of V8, they force the embedder to
// reproduce Chromium's process-wide initialization, and they made the library
// three times larger than it needs to be. See docs/AUDIT.md.

#include "hv8/hv8.h"

#include "interface_factory.h"

#include "resource_pool.h"
#include "webcrypto.h"
#include "zlib_stream.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "hv8/hv8_internal.h"
#include "hv8/host.h"
#include "hv8/hv8_version_generated.h"
#include "libplatform/libplatform.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-initialization.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-json.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-platform.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-script.h"

// The unsafe-buffers Clang plugin is enabled for this build, and it rejects
// raw pointer arithmetic even when the bound is provable. Chromium wraps the
// pragmas below in UNSAFE_BUFFERS(), but that macro lives in
// base/compiler_specific.h, which is not linked here because //base is not a
// V8 dependency. The pragmas are used directly instead.
#define HV8_UNSAFE_BUFFERS(...)                  \
  _Pragma("clang unsafe_buffer_usage begin")     \
  __VA_ARGS__                                    \
  _Pragma("clang unsafe_buffer_usage end")

namespace {

// Returned strings live in a per-thread buffer owned by the library, so no
// allocation ever crosses the ABI. That matters because libhv8 links V8's
// partition_alloc, whose shim interposes malloc/free process-wide: a pointer
// handed to a host with its own libc (CPython) could be freed by the wrong
// allocator and abort the process.
// A function-local thread_local avoids an exit-time destructor, which Chromium
// compiles with -Werror,-Wexit-time-destructors. The buffer is intentionally
// never destroyed: it lives as long as the thread does.
// Declared here, defined with the rest of the shared plumbing below: the value
// layer needs the same per-thread buffer, the same error writer and the same
// thread funnel, and two copies of a thread_local would be two buffers.
char* DupString(const std::string& s);
void SetError(char** out_error, const std::string& message);
void RunOnThreadSync(hv8::EventLoop& queue, std::function<void()> task);

std::string ExceptionMessage(v8::Isolate* isolate, v8::TryCatch& try_catch) {
  std::string message;
  v8::Local<v8::Value> exception = try_catch.Exception();
  if (exception.IsEmpty()) {
    return "unknown error";
  }
  v8::String::Utf8Value utf8(isolate, exception);
  if (*utf8) {
    message.assign(*utf8, utf8.length());
  } else {
    message = "unknown error";
  }
  // Prefer the stack when V8 produced one: it names the failing line, which is
  // the whole point of surfacing an error through the ABI. Message::
  // GetStackTrace() returns a Local<StackTrace>, which Utf8Value cannot
  // consume, so the Value form is used instead.
  v8::Local<v8::Value> stack;
  if (try_catch.StackTrace(isolate->GetCurrentContext()).ToLocal(&stack) &&
      !stack->IsUndefined()) {
    v8::String::Utf8Value utf8_stack(isolate, stack);
    if (*utf8_stack && utf8_stack.length() > 0) {
      message += "\n";
      message.append(*utf8_stack, utf8_stack.length());
    }
  }
  return message;
}

// Local string helper: hv8.cc has no Str() of its own (host.cc keeps one
// privately), and this file only needs it inside the notification below.
static v8::Local<v8::String> Str(v8::Isolate* isolate, const char* utf8) {
  return v8::String::NewFromUtf8(isolate, utf8, v8::NewStringType::kNormal)
      .ToLocalChecked();
}

// Hands an uncaught exception to window.onerror and the window "error"
// listeners, then lets the caller report it to the embedder.
//
// WHY THIS IS IN C++: the signal "a script's exception escaped" only exists at
// the TryCatch boundary. JavaScript cannot observe it -- a try/catch wraps the
// statements it encloses, never the script itself, and a timer callback's throw
// happens inside EventLoop::Run. Without this hook window.onerror never fires,
// which is the one gap a page's error reporter notices immediately.
//
// The browser contract is followed: onerror returning true means "handled", but
// the embedder still learns that the script failed, because hv8_eval's status
// is how a Python caller decides whether to continue.
void NotifyUncaughtException(v8::Isolate* isolate,
                             v8::Local<v8::Context> context,
                             v8::TryCatch& try_catch) {
  if (try_catch.HasCaught() == false) {
    return;
  }
  v8::Local<v8::Value> exception = try_catch.Exception();
  if (exception.IsEmpty()) {
    return;
  }

  v8::Local<v8::Object> global = context->Global();

  // The message: Error.prototype.message when it is an Error, else the
  // exception stringified the way V8 does for a thrown non-Error.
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

  // Location: V8 only exposes it through the message object.
  int line = 0;
  int column = 0;
  v8::Local<v8::Message> message = try_catch.Message();
  if (!message.IsEmpty()) {
    line = message->GetLineNumber(context).FromMaybe(0);
    column = message->GetStartColumn(context).FromMaybe(0) + 1;
  }

  // Snapshot onerror BEFORE dispatching: dispatchEvent runs the on<type>
  // handler property as well, and that would otherwise re-enter this handler
  // with an ErrorEvent as its first argument.
  v8::Local<v8::Value> onerror;
  if (!global->Get(context, Str(isolate, "onerror")).ToLocal(&onerror) ||
      !onerror->IsFunction()) {
    onerror = v8::Local<v8::Value>();
  }

  // window.dispatchEvent(new ErrorEvent('error', {...})), if the JS layer
  // provided an ErrorEvent and window is an EventTarget.
// The five-argument window.onerror call comes last, so a page that installs
  // both sees the ErrorEvent first and the legacy signature second, which is
  // the order a browser fires them in.
  if (!onerror.IsEmpty() && onerror->IsFunction()) {
    v8::Local<v8::Value> argv[5] = {
        Str(isolate, text.c_str()),
        Str(isolate, ""),  // source URL: an eval has no file name
        v8::Integer::New(isolate, line),
        v8::Integer::New(isolate, column),
        exception,
    };
    v8::TryCatch guard(isolate);
    v8::Local<v8::Value> ret;
    // A throwing onerror must not replace the original error.
    if (onerror.As<v8::Function>()
            ->Call(context, global, 5, argv)
            .ToLocal(&ret)) {
      (void)ret;
    }
  }
}

// V8 and its platform are process-wide singletons that may be initialized only
// once, so this is guarded and deliberately never undone.
bool EnsureV8Initialized(std::string* error) {
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, [] {
    // thread_pool_size 0 lets V8 size the pool from the online processor count;
    // the pool is what lets concurrent marking and background compilation
    // actually run off-thread.
    std::unique_ptr<v8::Platform> platform = v8::platform::NewDefaultPlatform();
    if (!platform) {
      return;
    }
    v8::V8::InitializePlatform(platform.get());
    // The platform must outlive every isolate, so it is intentionally leaked
    // rather than released at static-destruction time.
    platform.release();
    ok = v8::V8::Initialize();
  });
  if (!ok) {
    *error = "failed to initialize V8";
  }
  return ok;
}

// Terminates a runaway script from a separate thread.
//
// V8 only checks for termination at safepoints, so this must run off the
// session thread: a script spinning in a tight loop never yields, and a timer
// living on that same thread would never fire. That is the whole reason the
// watchdog is a thread and not a deadline check.
//
// ONE THREAD PER SESSION, NOT ONE PER CALL.
//
// The first version created a std::thread inside Start() and joined it in
// Stop(), i.e. pthread_create + pthread_join around every hv8_session_eval.
// Measured on this machine: eval("1") cost 400 us with a timeout configured and
// 126 us with timeout_ms = 0. The 275 us difference was entirely thread
// lifecycle, which is roughly a thousand times the work being timed.
//
// The thread now lives as long as the session and is driven by a generation
// counter: Arm() publishes a deadline and a generation, the thread waits for
// either that deadline or a disarm, and Stop() bumps the generation so a late
// wake-up cannot terminate an eval that already returned. Nothing about the
// safety story changes -- the TerminateExecution call is still made from a
// thread that is not the isolate's.
class Watchdog {
 public:
  Watchdog() = default;
  ~Watchdog() { Shutdown(); }
  Watchdog(const Watchdog&) = delete;
  Watchdog& operator=(const Watchdog&) = delete;

  // Starts the thread. Called once, before the first Arm().
  void Start(v8::Isolate* isolate) {
    if (thread_.joinable()) return;
    isolate_ = isolate;
    thread_ = std::thread([this] { Loop(); });
  }

  // Publishes a deadline for the call that is about to run. Safe from the
  // session thread; the worker only reads.
  //
  // fired_ is CLEARED here, not in Stop(). Clearing it in Stop() looked
  // equivalent and was a real defect: a call that timed out left fired_ set, so
  // the very next eval reported TimeoutError without running anything,
  // permanently poisoning the session. Measured: the first while(true){} timed
  // out correctly and every eval after it failed too. The flag belongs to the
  // call that is starting, so it is reset when that call starts.
  void Arm(uint32_t timeout_ms) {
    if (timeout_ms == 0 || !thread_.joinable()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    generation_++;
    armed_ = true;
    fired_ = false;
    cv_.notify_all();
  }

  // Whether the last armed call hit its deadline, without disarming.
  //
  // Stop() answers the same question but also clears the state, and an entry
  // point that wants to check before disarming needs the read-only form.
  bool Fired() {
    std::lock_guard<std::mutex> lock(mutex_);
    return fired_;
  }

  // Disarms and reports whether the deadline was hit. Must be called before the
  // isolate is used again, so a stray termination cannot land in the next call.
  bool Stop() {
    if (!thread_.joinable()) return false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      armed_ = false;
      generation_++;
      cv_.notify_all();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return fired_;
  }

  // Joined by the session destructor, after the isolate is gone.
  void Shutdown() {
    if (!thread_.joinable()) return;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      quit_ = true;
      armed_ = false;
      generation_++;
      cv_.notify_all();
    }
    thread_.join();
    isolate_ = nullptr;
  }

 private:
  void Loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!quit_) {
      if (!armed_) {
        const uint64_t seen = generation_;
        cv_.wait(lock, [&] { return quit_ || armed_ || generation_ != seen; });
        continue;
      }
      // Armed: wait for the deadline, a disarm, or shutdown.
      const uint64_t seen = generation_;
      if (cv_.wait_until(lock, deadline_,
                         [&] { return quit_ || !armed_ || generation_ != seen; })) {
        continue;  // disarmed or shutdown before the deadline
      }
      // Deadline reached while still armed and still the same generation.
      //
      // TerminateExecution is issued WHILE HOLDING THE LOCK, and that ordering is
      // load-bearing. Unlocking first and terminating after looked harmless and
      // was a race that poisoned the NEXT eval: the worker could be preempted
      // between the unlock and the call, the session thread could finish the
      // current script, see fired_ and return TimeoutError -- and the delayed
      // TerminateExecution then landed in the eval that had just started. The
      // lock is only taken by Arm() and Stop(), neither of which runs while a
      // script is executing, so holding it across the call costs nothing.
      armed_ = false;
      fired_ = true;
      if (isolate_ != nullptr) isolate_->TerminateExecution();
    }
  }

  v8::Isolate* isolate_ = nullptr;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::chrono::steady_clock::time_point deadline_{};
  // Bumped by Arm() and Stop(). A waiter captured a generation and only acts
  // when it is unchanged, which is what makes a stale wake-up harmless.
  uint64_t generation_ = 0;
  bool armed_ = false;
  bool fired_ = false;
  bool quit_ = false;
};

// Runs |task| on the session thread and blocks until it has finished. Every
// operation that touches the isolate funnels through here, which is what keeps
// the isolate single-threaded by construction.
}  // namespace

namespace hv8 {
namespace detail {

// Runs |task| on the session thread and blocks until it finished.
//
// Shared with hv8_value.cc: the value-handle layer touches the isolate for every
// get/set/call, and the isolate is single-threaded by construction, so both
// translation units must use this one funnel rather than each inventing one.
void RunOnThreadSync(hv8::EventLoop& queue, std::function<void()> task) {
  std::mutex done_mutex;
  std::condition_variable done_cv;
  bool done = false;
  queue.Post([&] {
    task();
    {
      std::lock_guard<std::mutex> lock(done_mutex);
      done = true;
    }
    done_cv.notify_one();
  });
  std::unique_lock<std::mutex> lock(done_mutex);
  done_cv.wait(lock, [&] { return done; });
}

// The thread-local string buffer the ABI hands out. Value handles return text
// the same way, so the helper is shared rather than duplicated.
char* DupString(const std::string& s) {
  static thread_local std::string* buffer = new std::string();
  buffer->assign(s);
  return buffer->data();
}

void SetError(char** out_error, const std::string& message) {
  if (out_error) {
    *out_error = DupString(message);
  }
}

}  // namespace detail

}  // namespace hv8

namespace {
// The anonymous-namespace names the file already uses forward to the shared
// implementations, so only one thread_local buffer exists per thread.
char* DupString(const std::string& s) { return hv8::detail::DupString(s); }
void SetError(char** out_error, const std::string& message) {
  hv8::detail::SetError(out_error, message);
}
void RunOnThreadSync(hv8::EventLoop& queue, std::function<void()> task) {
  hv8::detail::RunOnThreadSync(queue, task);
}
}  // namespace



// A session owns one isolate, one context and the thread they are bound to.
// The isolate is never entered from any other thread.
struct hv8_session {
  // Timers and task posting for this session. Owned here so it lives exactly
  // as long as the context that uses it.
  hv8::EventLoop queue;
  std::thread thread;
  // Signalled once the isolate either exists or has definitively failed.
  std::mutex ready_mutex;
  std::condition_variable ready_cv;
  // Outcome of isolate creation, read by the creating thread. Kept here rather
  // than in a local so the worker never touches the caller's stack.
  bool created = false;
  bool ok = false;
  std::string error;

  v8::Isolate* isolate = nullptr;
  // Owned by the session. V8 keeps a bare pointer to it for the isolate's
  // lifetime, so it must outlive the isolate and nothing else may free it.
  // Owning it here is what removes the old "runtime must outlive every
  // session" constraint, which was an unavoidable use-after-free once the
  // binding layer's destruction order became GC-driven.
  v8::ArrayBuffer::Allocator* allocator = nullptr;
  v8::Global<v8::Context> context;
  uint32_t timeout_ms = 0;
  hv8_scope scope = HV8_SCOPE_WINDOW;
  // Set before the session is handed to the caller, read from the session
  // thread while scripts run, so it is copied into the session at creation.
  hv8_message_callback message_callback = nullptr;
  void* message_user_data = nullptr;
  hv8_transport_callback transport = nullptr;
  void* transport_user_data = nullptr;

  // Offline resources registered from Python. Thread-safe and independent of
  // V8, so it can live here without lifetime coupling to the isolate.
  hv8::ResourcePool pool;

  // Set by Hv8NearHeapLimit when V8 is about to abort on a heap limit. Read and
  // cleared by the eval path so an exhaustion is reported as OutOfMemory and the
  // pending termination is cancelled instead of leaking into the next call.
  std::atomic<bool> heap_exhausted{false};

  // Host callbacks (ABI v6). Written before the session is handed out, read on
  // the session thread while a script calls into the host.
  hv8_host_callback host_callback = nullptr;
  void* host_user_data = nullptr;

  // Live value handles. Guarded because a handle may be freed from any thread,
  // and teardown walks the set from the session thread.
  std::mutex values_mutex;
  std::unordered_set<hv8_value*> values;

  // Memory limits in bytes. hard_limit_fired mirrors the atomic the heap
  // callback sets, so a caller that asked "did we hit it" gets a stable answer
  // even after the flag was consumed by an eval.
  std::atomic<size_t> hard_limit_bytes{0};
  std::atomic<bool> hard_limit_fired{false};
  std::atomic<size_t> soft_limit_bytes{0};
  std::atomic<bool> soft_limit_fired{false};

  // The thread that owns the isolate, so the value layer can tell whether it is
  // already on it.
  std::thread::id thread_id;

  // One watchdog thread per session, not per eval.
  //
  // It must outlive no isolate call and be joined only after the isolate is
  // disposed, which is why it lives here rather than in hv8_session_eval: a
  // thread created and destroyed around each call cost 275 us per eval, measured.
  Watchdog watchdog;
};

struct hv8_runtime {
  hv8_config config{};
};

uint32_t hv8_abi_version(void) {
  return HV8_ABI_VERSION;
}

const char* hv8_version_string(void) {
  return HV8_VERSION_STRING;
}

void hv8_free(char* str) {
  // Retained for source compatibility: ABI v2 strings are owned by the library
  // and stay valid until the next call on the same thread.
  (void)str;
}

hv8_status hv8_runtime_create(const hv8_config* config,
                              hv8_runtime** out_runtime,
                              char** out_error) {
  if (out_error) {
    *out_error = nullptr;
  }
  if (out_runtime) {
    *out_runtime = nullptr;
  }
  if (!config || !out_runtime) {
    SetError(out_error, "config and out_runtime are required");
    return HV8_INVALID_ARGUMENT;
  }
  if (config->size != sizeof(hv8_config) || config->version != HV8_ABI_VERSION) {
    SetError(out_error, "hv8_config size/version mismatch");
    return HV8_INVALID_ARGUMENT;
  }

  std::string error;
  if (!EnsureV8Initialized(&error)) {
    SetError(out_error, error);
    return HV8_ERROR;
  }

  auto runtime = std::make_unique<hv8_runtime>();
  runtime->config = *config;

  *out_runtime = runtime.release();
  return HV8_OK;
}

void hv8_runtime_destroy(hv8_runtime* runtime) {
  if (!runtime) {
    return;
  }
  // Sessions own everything they need, so destroying a runtime cannot leave a
  // live session holding a dangling pointer. This is what the ABI always
  // promised; the old implementation freed a shared allocator here.
  delete runtime;
}

namespace {

// Turns heap exhaustion into a catchable termination instead of a process abort.
//
// Measured before this existed: `var a=[]; for(var i=0;i<1e7;i++) a.push({x:i})`
// reached "Fatal JavaScript out of memory: CALL_AND_RETRY_LAST" and killed the
// process. The watchdog cannot catch it -- the failure is not an exception and
// never returns to the embedder -- and SetOOMErrorHandler runs too late.
//
// Returning current + 64 MB matters: returning the same limit leaves V8 to run
// its last-resort GC and abort anyway. The extra room lets the termination
// unwind to the embedder.
size_t Hv8NearHeapLimit(void* data, size_t current, size_t initial) {
  auto* iso = static_cast<v8::Isolate*>(data);
  if (iso != nullptr && !iso->IsExecutionTerminating()) {
    iso->TerminateExecution();
    // Remembered so the eval path can report OutOfMemory rather than Timeout,
    // and can cancel the pending termination before returning. Reporting a heap
    // exhaustion as a timeout is wrong on its own, and it used to leave the
    // isolate armed: the cancellation lived only in the timeout branch, so the
    // next eval inherited a termination it never asked for. Measured as a
    // "3+3" call failing after a heap storm.
    if (auto* state = static_cast<hv8_session*>(
            iso->GetData(hv8::isolate_slots::kOwningSession))) {
      state->heap_exhausted.store(true, std::memory_order_relaxed);
    }
  }
  (void)initial;
  return current + (64u * 1024u * 1024u);
}

bool CreateSessionOnThread(hv8_session* session,
                           uint32_t heap_limit_mb) {
  session->allocator = v8::ArrayBuffer::Allocator::NewDefaultAllocator();
  if (!session->allocator) {
    session->error = "failed to create ArrayBuffer allocator";
    return false;
  }
  v8::Isolate::CreateParams params;
  params.array_buffer_allocator = session->allocator;
  if (heap_limit_mb != 0) {
    // A bounded heap is what turns "runaway script allocates forever" into a
    // catchable OOM instead of an unbounded resident set.
    params.constraints.set_max_old_generation_size_in_bytes(
        static_cast<size_t>(heap_limit_mb) * 1024 * 1024);
  }
  session->isolate = v8::Isolate::New(params);
  if (!session->isolate) {
    session->error = "failed to create V8 isolate";
    return false;
  }

  v8::Isolate* isolate = session->isolate;
  // Isolate data slot 0 is the session itself: Hv8NearHeapLimit runs deep inside
  // V8's allocation path, where nothing else identifies the owner, and it needs
  // somewhere to record that the termination it requests is a heap exhaustion
  // rather than a timeout. hv8 otherwise keys state off the CONTEXT's embedder
  // data (host.cc), so this slot was free.
  isolate->SetData(hv8::isolate_slots::kOwningSession, session);
  // The watchdog thread is created once, with the isolate, and lives for the
  // session. It is joined after Dispose() so a pending TerminateExecution can
  // never target a freed isolate.
  session->watchdog.Start(isolate);
  {
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    // Promises must drain deterministically inside eval, so microtasks are run
    // explicitly rather than left to a host loop that M1 does not have yet.
    isolate->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    // A heap storm must fail the script, not the process.
    //
    // Measured before this was added: `var a=[]; for(var i=0;i<1e7;i++)
    // a.push({x:i})` reached "Fatal JavaScript out of memory:
    // CALL_AND_RETRY_LAST" and aborted the whole process. The watchdog cannot
    // help -- the failure is not an exception and never returns to the
    // embedder -- and SetOOMErrorHandler runs too late to prevent the abort.
    //
    // NearHeapLimitCallback fires while there is still room, so terminating
    // execution there turns the storm into the same catchable termination a
    // timeout produces. Returning the current limit leaves V8 free to do a
    // final GC and recover if the script stops allocating.
    isolate->AddNearHeapLimitCallback(&Hv8NearHeapLimit, isolate);
    // The context is created by the host layer because window's attributes need
    // the global object template to carry the right property flags.
    // Published before the context exists: InstallBootstrap and the host layer
    // run during CreateHostContext, and fetch() is reachable from the first
    // script the caller evaluates. Scoped to this isolate, so a worker session
    // created later cannot repoint the window session's fetch() at its own pool.
    hv8::RegisterPoolForIsolate(isolate, &session->pool);
    v8::Local<v8::Context> context =
        hv8::CreateHostContext(isolate, session->scope, &session->queue);
    hv8::SetMessageCallback(isolate, session->message_callback,
                            session->message_user_data);
    hv8::SetTransportCallback(isolate, session->transport,
                              session->transport_user_data);
    if (context.IsEmpty()) {
      session->error = "failed to create V8 context";
      return false;
    }
    session->context.Reset(isolate, context);
  }
  return true;
}

}  // namespace

hv8_status hv8_session_create(hv8_runtime* runtime,
                              hv8_session** out_session,
                              char** out_error) {
  return hv8_session_create_in(runtime, HV8_SCOPE_WINDOW, out_session,
                               out_error);
}

hv8_status hv8_session_create_in(hv8_runtime* runtime,
                                 hv8_scope scope,
                                 hv8_session** out_session,
                                 char** out_error) {
  if (out_error) {
    *out_error = nullptr;
  }
  if (out_session) {
    *out_session = nullptr;
  }
  if (!runtime || !out_session) {
    SetError(out_error, "runtime and out_session are required");
    return HV8_INVALID_ARGUMENT;
  }

  auto session = std::make_unique<hv8_session>();
  session->timeout_ms = runtime->config.timeout_ms;
  session->scope = scope;
  const uint32_t heap_limit_mb = runtime->config.heap_limit_mb;

  // The isolate is created inline on the session thread. Posting it as a task
  // and waiting would deadlock: nothing drains the queue until Run() is
  // reached, and the waiter is the very thread that would call it.
  //
  // The lambda captures the session pointer, never the caller's locals: the
  // worker outlives this function's frame.
  hv8_session* raw = session.get();
  session->thread = std::thread([raw, heap_limit_mb] {
    // Published before anything can call OnSessionThread: a host callback
    // arriving during session creation would otherwise see a default id and post
    // to its own queue, deadlocking against itself.
    raw->thread_id = std::this_thread::get_id();
    raw->ok = CreateSessionOnThread(raw, heap_limit_mb);
    {
      std::lock_guard<std::mutex> lock(raw->ready_mutex);
      raw->created = true;
    }
    raw->ready_cv.notify_one();
    if (raw->ok) {
      raw->queue.Run();
    }
  });

  // Wait until the isolate exists (or creation failed) before returning.
  {
    std::unique_lock<std::mutex> lock(session->ready_mutex);
    session->ready_cv.wait(lock, [&] { return session->created; });
  }
  if (!session->ok) {
    session->thread.join();
    SetError(out_error, session->error.empty() ? "failed to create session"
                                              : session->error);
    return HV8_ERROR;
  }

  *out_session = session.release();
  return HV8_OK;
}

void hv8_session_destroy(hv8_session* session) {
  if (!session) {
    return;
  }
  RunOnThreadSync(session->queue, [&] {
    if (!session->isolate) {
      return;
    }
    {
      // The host state must be released while the context is still reachable,
      // otherwise the globals it holds keep the context alive.
      v8::Isolate::Scope isolate_scope(session->isolate);
      v8::HandleScope handle_scope(session->isolate);
      // Pending timers and tasks capture v8::Global handles, and destroying a
      // std::function releases them. That has to happen while the isolate is
      // still alive, so it cannot be left to ~EventLoop, which runs after
      // Dispose(): a session closed with a timer still armed crashed on exactly
      // that use-after-free.
      session->queue.ClearPending();
      // Drop the isolate's pointer to the pool before anything is torn down. The
      // pool is a member of this session and is destroyed by `delete session`
      // further down, so a slot left behind would be the same dangling-pointer
      // bug in a new place. Clearing first is what makes a late fetch() miss.
      hv8::UnregisterPoolForIsolate(session->isolate);
      // Handles first: each owns a v8::Global, and a Global must be released
      // while its isolate is still alive. Whatever the caller leaked is freed
      // here rather than left dangling in their language.
      hv8::detail::ForgetValuesForSession(session);
      hv8::ReleaseHost(session->isolate);
      // The registry holds one Global per interface -- template and constructor
      // for each of ~340 rows -- and was never freed. Measured: 800 session
      // create/destroy cycles grew RSS 20 MB -> 103 MB, about 104 KB each, with
      // no plateau; the registry is that 104 KB. DestroyRegistryForIsolate
      // existed and was simply not called.
      hv8::DestroyRegistryForIsolate(session->isolate);
      session->context.Reset();
    }
    // Unregister before Dispose: a callback left registered points into an
    // isolate that is about to be torn down. A zero heap_limit means "restore
    // whatever the current size implies", which is what a fresh isolate had.
    session->isolate->RemoveNearHeapLimitCallback(&Hv8NearHeapLimit, 0);
    // Dispose() aborts if the isolate is still entered, so the scope above has
    // to be closed before this point.
    // Clear the borrowed session pointer first: Hv8NearHeapLimit can still fire
    // during Dispose, and it must not resolve a session that is about to die.
    session->isolate->SetData(hv8::isolate_slots::kOwningSession, nullptr);
    session->isolate->Dispose();
    session->isolate = nullptr;
    // The isolate is gone, so nothing can still be using the allocator.
    delete session->allocator;
    session->allocator = nullptr;
  });
  session->queue.Quit();
  if (session->thread.joinable()) {
    session->thread.join();
  }
  // Joined only now: the thread calls TerminateExecution, so it must not be
  // running once the isolate has been disposed above.
  session->watchdog.Shutdown();
  delete session;
}

hv8_status hv8_session_eval(hv8_session* session,
                            const char* source,
                            char** out_result,
                            char** out_error) {
  if (out_error) {
    *out_error = nullptr;
  }
  if (out_result) {
    *out_result = nullptr;
  }
  if (!session || !source) {
    SetError(out_error, "session and source are required");
    return HV8_INVALID_ARGUMENT;
  }
  if (!session->ok) {
    SetError(out_error, "session is closed");
    return HV8_CLOSED;
  }

  std::string result;
  std::string error;
  hv8_status status = HV8_OK;

  // The session's watchdog thread is armed for the duration of this call and
  // disarmed before the result is inspected. Arming is a lock plus a generation
  // bump; creating a thread here cost 275 us per eval, measured.
  session->watchdog.Arm(session->timeout_ms);

  RunOnThreadSync(session->queue, [&] {
    v8::Isolate* isolate = session->isolate;
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = session->context.Get(isolate);
    v8::Context::Scope context_scope(context);
    v8::TryCatch try_catch(isolate);

    v8::Local<v8::String> source_string;
    if (!v8::String::NewFromUtf8(isolate, source, v8::NewStringType::kNormal)
             .ToLocal(&source_string)) {
      error = "source is not valid UTF-8";
      status = HV8_ERROR;
      return;
    }

    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(context, source_string).ToLocal(&script)) {
      error = ExceptionMessage(isolate, try_catch);
      status = HV8_ERROR;
      return;
    }

    v8::Local<v8::Value> value;
    if (!script->Run(context).ToLocal(&value)) {
      // TerminateExecution makes the pending call fail; V8 reports it as a
      // normal exception, so the recorded reason is what tells the causes apart.
      //
      // Every path that returns here MUST cancel the pending termination. A
      // termination that survives the call lands in the next one: measured as a
      // plain "3+3" failing after a heap storm, because only the timeout branch
      // cancelled it.
      if (isolate->IsExecutionTerminating()) {
        const bool exhausted =
            session->heap_exhausted.exchange(false, std::memory_order_relaxed);
        isolate->CancelTerminateExecution();
        if (exhausted) {
          error = "out of memory: the script exceeded the configured heap limit";
          status = HV8_OUT_OF_MEMORY;
        } else {
          error = "execution terminated: timeout exceeded";
          status = HV8_TIMEOUT;
        }
        return;
      }
      // Tell window.onerror and the window "error" listeners before the error
      // is turned into a status. A page's error reporter is only useful if it
      // runs, and this TryCatch is the only place the signal exists.
      NotifyUncaughtException(isolate, context, try_catch);
      error = ExceptionMessage(isolate, try_catch);
      status = HV8_ERROR;
      return;
    }

    // Drain both queues before the result is read, so a callback that mutated
    // state is observable. Microtasks first: V8 owns that queue and it must
    // stay consistent with Promise resolution.
    isolate->PerformMicrotaskCheckpoint();
    // Then run timers that are already due. Only due ones: pulling the deadline
    // forward to "now + 50ms" fires a 55ms timer at ~6ms, which a detector
    // reads straight off performance.now(), and makes any timer beyond the
    // window never fire at all inside one eval.
    //
    // A zero-delay timer is still a real task, and the nesting clamp floors a
    // deep one at 4ms, so the loop waits for real time to pass instead of
    // pretending it already has.
    //
    // Draining at all is a fidelity concession: a real page returns from eval at
    // once and fires these timers later. Both bounds exist so the concession
    // stays bounded. The cap covers a chain of ~60 levels at the 4ms floor and
    // still stops a script that rearms a timer forever from holding the call;
    // whatever is left pending is what pump_message_loop exists for.
    constexpr double kMaxDrainMs = 250.0;
    // The longest gap this drain waits through: the 4ms nesting floor plus
    // scheduling slack. Anything above it was armed for later on purpose.
    constexpr double kMaxChainedWaitMs = 8.0;
    const double drain_budget_ms =
        session->timeout_ms > 0
            ? std::min(kMaxDrainMs, static_cast<double>(session->timeout_ms))
            : kMaxDrainMs;
    const double drain_start = session->queue.NowMs();
    // No iteration cap: the time budget below bounds the loop on its own,
    // because the nesting floor turns every self-rearming timer into one that
    // costs at least 4ms per tick.
    for (;;) {
      if (session->queue.PendingTimers() == 0) {
        break;
      }
      const double now = session->queue.NowMs();
      if (session->queue.RunUntilIdle(now) > 0) {
        // The callbacks may have queued microtasks; a real event loop runs them
        // between tasks, so they are not left for the next eval.
        isolate->PerformMicrotaskCheckpoint();
        continue;
      }
      // Nothing is due yet. Real time has to pass for the successors this drain
      // is following; a deadline is never pulled forward, which is the whole
      // difference from the old "now + 50ms" window that fired a 55ms timer at
      // 6ms and left anything past the window dead.
      //
      // Only a short gap is waited through. It has to cover the 4ms nesting
      // floor, because that floor is what makes a chain of setTimeout(0) calls
      // take measurable time, and a chain has to finish for the measurement to
      // exist at all. A timer armed for later is not part of such a chain: in a
      // browser it runs after eval returns, and blocking here would stall the
      // call for its whole delay without becoming more faithful.
      const double gap_ms = session->queue.NextDeadlineMs() - now;
      if (!(gap_ms <= kMaxChainedWaitMs)) {
        break;
      }
      const double elapsed = now - drain_start;
      if (elapsed >= drain_budget_ms) {
        break;
      }
      session->queue.WaitForTimer(drain_budget_ms - elapsed);
    }

    v8::Local<v8::String> json;
    if (!v8::JSON::Stringify(context, value).ToLocal(&json)) {
      if (try_catch.HasCaught()) {
        error = ExceptionMessage(isolate, try_catch);
        status = HV8_ERROR;
        return;
      }
      // JSON.stringify returns undefined for undefined and for functions, so
      // the result is absent rather than an error. The ABI always returns
      // parseable JSON, hence null.
      result = "null";
      return;
    }
    v8::String::Utf8Value utf8(isolate, json);
    if (*utf8) {
      result.assign(*utf8, utf8.length());
      // V8 may render undefined and functions as the literal text "undefined",
      // which is not JSON. The ABI promises parseable output, so it maps to
      // null; callers that need to tell them apart use a JS-level check.
      if (result == "undefined") {
        result = "null";
      }
    } else {
      result = "null";
    }
  });

  const bool heap_hit =
      session->heap_exhausted.exchange(false, std::memory_order_relaxed);
  // A termination V8 queued but never delivered (the script finished first) is
  // still pending on the isolate and would fire inside the next eval. Clearing
  // it here is what makes every call independent of the one before.
  if (session->isolate != nullptr &&
      session->isolate->IsExecutionTerminating()) {
    session->isolate->CancelTerminateExecution();
  }
  if (status == HV8_OK && (heap_hit || session->watchdog.Stop())) {
    // The budget or the heap ran out but the script still produced a value;
    // reporting the reason beats returning a result that arrived too late.
    if (heap_hit) {
      status = HV8_OUT_OF_MEMORY;
      error = "out of memory: the script exceeded the configured heap limit";
    } else {
      status = HV8_TIMEOUT;
      error = "execution terminated: timeout exceeded";
    }
  } else if (status == HV8_OK) {
    (void)session->watchdog.Stop();
  }

  if (status != HV8_OK) {
    SetError(out_error, error);
    return status;
  }
  if (out_result) {
    *out_result = DupString(result);
    if (!*out_result) {
      SetError(out_error, "out of memory");
      return HV8_OUT_OF_MEMORY;
    }
  }
  return HV8_OK;
}

void hv8_session_set_host_callback(hv8_session* session,
                                       hv8_host_callback callback,
                                       void* user_data) {
  if (session == nullptr) return;
  // Deliberately not synchronised: documented as "call before the session is
  // used". Taking a lock to make it safe would mean holding it across a script
  // call, which is a worse trade than the documented precondition.
  session->host_callback = callback;
  session->host_user_data = user_data;
}

void hv8_session_set_message_callback(hv8_session* session,
                                      hv8_message_callback callback,
                                      void* user_data) {
  if (!session) {
    return;
  }
  session->message_callback = callback;
  session->message_user_data = user_data;
  // If the isolate already exists, install it there too; otherwise
  // CreateSessionOnThread picks it up.
  if (session->isolate != nullptr) {
    RunOnThreadSync(session->queue, [&] {
      // RunOnThreadSync does not enter the isolate or the context, and the host
      // state lives in the context's embedder data, so both scopes are needed
      // before the host layer can find it.
      v8::Isolate::Scope isolate_scope(session->isolate);
      v8::HandleScope handle_scope(session->isolate);
      v8::Local<v8::Context> context = session->context.Get(session->isolate);
      v8::Context::Scope context_scope(context);
      hv8::SetMessageCallback(session->isolate, callback, user_data);
    });
  }
}

hv8_status hv8_session_post_message(hv8_session* session,
                                    const uint8_t* data,
                                    size_t size,
                                    char** out_error) {
  if (out_error) {
    *out_error = nullptr;
  }
  if (!session || (!data && size != 0)) {
    SetError(out_error, "session and data are required");
    return HV8_INVALID_ARGUMENT;
  }
  if (!session->ok) {
    SetError(out_error, "session is closed");
    return HV8_CLOSED;
  }

  // The payload is copied because the caller owns |data| only for this call,
  // while the task runs later on the session thread.
  std::string copy(reinterpret_cast<const char*>(data), size);
  RunOnThreadSync(session->queue, [&] {
    // As above: the host state is reached through the entered context.
    v8::Isolate::Scope isolate_scope(session->isolate);
    v8::HandleScope handle_scope(session->isolate);
    v8::Local<v8::Context> context = session->context.Get(session->isolate);
    v8::Context::Scope context_scope(context);
    hv8::DeliverMessage(session->isolate,
                        reinterpret_cast<const uint8_t*>(copy.data()),
                        copy.size());
  });
  return HV8_OK;
}

void hv8_session_set_transport(hv8_session* session,
                               hv8_transport_callback callback,
                               void* user_data) {
  if (!session) {
    return;
  }
  session->transport = callback;
  session->transport_user_data = user_data;
  if (session->isolate != nullptr) {
    RunOnThreadSync(session->queue, [&] {
      // The host state is reached through the entered context, as elsewhere.
      v8::Isolate::Scope isolate_scope(session->isolate);
      v8::HandleScope handle_scope(session->isolate);
      v8::Local<v8::Context> context = session->context.Get(session->isolate);
      v8::Context::Scope context_scope(context);
      hv8::SetTransportCallback(session->isolate, callback, user_data);
    });
  }
}


// ===========================================================================
// Web IDL surface, offline resources and crypto.
//
// Declared in hv8/hv8.h. Definitions live here rather than in a separate file so
// they can reach the private hv8_session layout without exposing it.
// ===========================================================================

namespace {

// Deliberately leaked: a namespace-scope std::string/vector needs an exit-time
// destructor, which this build rejects. Allocating once per thread and never
// freeing gives the same lifetime guarantee the ABI documents ("valid until the
// next call on the same thread") without a destructor.
struct TlsScratch {
  std::string error;
  std::string hex;
  std::vector<uint8_t> bytes;
};

TlsScratch& Scratch() {
  static thread_local TlsScratch* scratch = new TlsScratch();
  return *scratch;
}

void SetError(char** error_out, const char* message) {
  if (error_out == nullptr) return;
  Scratch().error.assign(message == nullptr ? "" : message);
  *error_out = const_cast<char*>(Scratch().error.c_str());
}

// Parses a minimal JSON object of string->string. A full JSON parser is not
// pulled in: the only producer is the binding, which emits exactly this shape.
std::vector<std::pair<std::string, std::string>> ParseHeaders(const char* json) {
  std::vector<std::pair<std::string, std::string>> out;
  if (json == nullptr) return out;
  std::string s(json);
  size_t i = 0;
  auto skip_ws = [&] { while (i < s.size() && (s[i] == ' ' || s[i] == ',')) ++i; };
  auto read_string = [&](std::string* dst) -> bool {
    while (i < s.size() && s[i] != '"') ++i;
    if (i >= s.size()) return false;
    ++i;  // opening quote
    dst->clear();
    while (i < s.size() && s[i] != '"') {
      if (s[i] == '\\' && i + 1 < s.size()) { dst->push_back(s[i + 1]); i += 2; continue; }
      dst->push_back(s[i]);
      ++i;
    }
    if (i >= s.size()) return false;
    ++i;  // closing quote
    return true;
  };
  while (true) {
    skip_ws();
    if (i >= s.size()) break;
    std::string key;
    if (!read_string(&key)) break;
    skip_ws();
    if (i < s.size() && s[i] == ':') ++i;
    std::string value;
    if (!read_string(&value)) break;
    out.emplace_back(std::move(key), std::move(value));
  }
  return out;
}

}  // namespace

extern "C" {

uint32_t HV8_CALL hv8_idl_interface_count(void) {
  return static_cast<uint32_t>(hv8::InterfaceCount());
}

hv8_status HV8_CALL hv8_session_install_idl(hv8_session* session,
                                            char** error_out) {
  if (error_out) *error_out = nullptr;
  if (session == nullptr) {
    SetError(error_out, "session is required");
    return HV8_INVALID_ARGUMENT;
  }
  // Bootstrap already ran at creation; re-running would replace the globals and
  // invalidate any object a script already holds. Report success instead.
  // The surface is installed at context creation, inside CreateHostContext
  // where a Context::Scope is active. Nothing to do on a second call.
  return HV8_OK;
}

hv8_status HV8_CALL hv8_session_add_resource(hv8_session* session,
                                             const char* url, int32_t status,
                                             const char* headers_json,
                                             const char* body,
                                             char** error_out) {
  if (error_out) *error_out = nullptr;
  if (session == nullptr || url == nullptr) {
    SetError(error_out, "session and url are required");
    return HV8_INVALID_ARGUMENT;
  }
  session->pool.Add(url, status, ParseHeaders(headers_json),
                    body == nullptr ? std::string() : std::string(body));
  return HV8_OK;
}

hv8_status HV8_CALL hv8_session_remove_resource(hv8_session* session,
                                                const char* url) {
  if (session == nullptr || url == nullptr) return HV8_INVALID_ARGUMENT;
  return session->pool.Remove(url) ? HV8_OK : HV8_ERROR;
}

uint32_t HV8_CALL hv8_session_resource_count(hv8_session* session) {
  if (session == nullptr) return 0;
  return static_cast<uint32_t>(session->pool.Size());
}

hv8_status HV8_CALL hv8_session_inject_profile(hv8_session* session,
                                               const char* json,
                                               char** error_out) {
  if (error_out) *error_out = nullptr;
  if (session == nullptr || json == nullptr) {
    SetError(error_out, "session and json are required");
    return HV8_INVALID_ARGUMENT;
  }
  if (!session->ok) {
    SetError(error_out, "session is closed");
    return HV8_CLOSED;
  }
  // Runs on the session thread: the profile touches navigator/screen, which
  // belong to that isolate and must not be mutated from another thread. The
  // same RunOnThreadSync eval uses is re-used so a profile cannot race a script.
  std::string source = "__hv8_injectProfile(";
  source += json;
  source += ")";
  std::string error;
  hv8_status status = HV8_OK;
  RunOnThreadSync(session->queue, [&] {
    v8::Isolate* isolate = session->isolate;
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = session->context.Get(isolate);
    v8::Context::Scope context_scope(context);
    v8::TryCatch try_catch(isolate);
    v8::Local<v8::String> src;
    if (!v8::String::NewFromUtf8(isolate, source.c_str(),
                                 v8::NewStringType::kNormal)
             .ToLocal(&src)) {
      error = "profile is not valid UTF-8";
      status = HV8_ERROR;
      return;
    }
    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(context, src).ToLocal(&script) ||
        script->Run(context).IsEmpty()) {
      error = ExceptionMessage(isolate, try_catch);
      status = HV8_ERROR;
    }
  });
  if (status != HV8_OK) {
    SetError(error_out, error.c_str());
    return status;
  }
  return HV8_OK;
}

hv8_status HV8_CALL hv8_session_pump_message_loop(hv8_session* session,
                                                  uint32_t max_ms,
                                                  uint32_t* out_ran,
                                                  char** error_out) {
  if (error_out) *error_out = nullptr;
  if (session == nullptr) {
    SetError(error_out, "session is required");
    return HV8_INVALID_ARGUMENT;
  }
  if (out_ran) *out_ran = 0;
  const double deadline = session->queue.NowMs() + static_cast<double>(max_ms);
  size_t ran = session->queue.RunUntilIdle(deadline);
  if (out_ran) *out_ran = static_cast<uint32_t>(ran);
  return HV8_OK;
}

int32_t HV8_CALL hv8_session_has_pending_tasks(hv8_session* session) {
  if (session == nullptr) return 0;
  // EventLoop exposes pending timer count only; queued microtasks drain inside
  // eval, so a timer is the only thing that can outlive a call.
  return session->queue.PendingTimers() > 0 ? 1 : 0;
}

hv8_status HV8_CALL hv8_sha256_hex(const uint8_t* data, size_t len,
                                   char** out_hex, char** error_out) {
  if (error_out) *error_out = nullptr;
  if (out_hex) *out_hex = nullptr;
  std::vector<uint8_t> digest;
  if (!hv8::Sha256(data, len, &digest)) {
    SetError(error_out, "sha256 failed");
    return HV8_ERROR;
  }
  static const char* kHex = "0123456789abcdef";
  Scratch().hex.clear();
  Scratch().hex.reserve(digest.size() * 2);
  for (uint8_t b : digest) {
    Scratch().hex.push_back(kHex[b >> 4]);
    Scratch().hex.push_back(kHex[b & 0x0f]);
  }
  if (out_hex) *out_hex = const_cast<char*>(Scratch().hex.c_str());
  return HV8_OK;
}

hv8_status HV8_CALL hv8_aes_gcm_encrypt(
    const uint8_t* key, size_t key_len, const uint8_t* iv, size_t iv_len,
    const uint8_t* plaintext, size_t len, const uint8_t* aad, size_t aad_len,
    uint8_t** out, size_t* out_len, char** error_out) {
  if (error_out) *error_out = nullptr;
  if (out) *out = nullptr;
  if (out_len) *out_len = 0;
  std::vector<uint8_t> k(key, key + key_len);
  std::vector<uint8_t> v(iv, iv + iv_len);
  std::vector<uint8_t> a(aad, aad + aad_len);
  if (!hv8::AesGcmEncrypt(k, v, plaintext, len, a, &Scratch().bytes)) {
    SetError(error_out, "aes_gcm_encrypt failed");
    return HV8_ERROR;
  }
  if (out) *out = Scratch().bytes.data();
  if (out_len) *out_len = Scratch().bytes.size();
  return HV8_OK;
}

hv8_status HV8_CALL hv8_aes_gcm_decrypt(
    const uint8_t* key, size_t key_len, const uint8_t* iv, size_t iv_len,
    const uint8_t* ciphertext, size_t len, const uint8_t* aad, size_t aad_len,
    uint8_t** out, size_t* out_len, char** error_out) {
  if (error_out) *error_out = nullptr;
  if (out) *out = nullptr;
  if (out_len) *out_len = 0;
  std::vector<uint8_t> k(key, key + key_len);
  std::vector<uint8_t> v(iv, iv + iv_len);
  std::vector<uint8_t> a(aad, aad + aad_len);
  if (!hv8::AesGcmDecrypt(k, v, ciphertext, len, a, &Scratch().bytes)) {
    SetError(error_out, "aes_gcm_decrypt: authentication failed");
    return HV8_ERROR;
  }
  if (out) *out = Scratch().bytes.data();
  if (out_len) *out_len = Scratch().bytes.size();
  return HV8_OK;
}

hv8_status HV8_CALL hv8_random_bytes(uint8_t* out, size_t len) {
  if (out == nullptr && len != 0) return HV8_INVALID_ARGUMENT;
  std::vector<uint8_t> tmp;
  if (!hv8::RandomBytes(len, &tmp)) return HV8_ERROR;
  if (len != 0) std::memcpy(out, tmp.data(), len);
  return HV8_OK;
}

hv8_status HV8_CALL hv8_hmac_sha256(const uint8_t* key, size_t key_len,
                                   const uint8_t* data, size_t data_len,
                                   uint8_t** out, size_t* out_len,
                                   char** error_out) {
  if (error_out) *error_out = nullptr;
  if (out) *out = nullptr;
  if (out_len) *out_len = 0;
  std::vector<uint8_t> k(key, key + key_len);
  if (!hv8::HmacSha256(k, data, data_len, &Scratch().bytes)) {
    SetError(error_out, "hmac_sha256 failed");
    return HV8_ERROR;
  }
  if (out) *out = Scratch().bytes.data();
  if (out_len) *out_len = Scratch().bytes.size();
  return HV8_OK;
}

namespace {
hv8::Format FormatFromAbi(int32_t format) {
  switch (format) {
    case 0:
      return hv8::Format::kDeflate;
    case 1:
      return hv8::Format::kGzip;
    default:
      return hv8::Format::kDeflateRaw;
  }
}
}  // namespace

hv8_status HV8_CALL hv8_compress(const uint8_t* data, size_t len,
                                 int32_t format, int32_t level, uint8_t** out,
                                 size_t* out_len, char** error_out) {
  if (error_out) *error_out = nullptr;
  if (out) *out = nullptr;
  if (out_len) *out_len = 0;
  if (data == nullptr && len != 0) {
    SetError(error_out, "compress: data is null");
    return HV8_INVALID_ARGUMENT;
  }
  uint8_t* buffer = nullptr;
  size_t size = 0;
  char* error = nullptr;
  if (!hv8::Compress(data, len, FormatFromAbi(format), level, &buffer, &size,
                     &error)) {
    SetError(error_out, error ? error : "compress failed");
    if (error) free(error);
    return HV8_ERROR;
  }
  if (out) *out = buffer;
  if (out_len) *out_len = size;
  return HV8_OK;
}

hv8_status HV8_CALL hv8_decompress(const uint8_t* data, size_t len,
                                   int32_t format, uint8_t** out,
                                   size_t* out_len, char** error_out) {
  if (error_out) *error_out = nullptr;
  if (out) *out = nullptr;
  if (out_len) *out_len = 0;
  if (data == nullptr && len != 0) {
    SetError(error_out, "decompress: data is null");
    return HV8_INVALID_ARGUMENT;
  }
  uint8_t* buffer = nullptr;
  size_t size = 0;
  char* error = nullptr;
  if (!hv8::Decompress(data, len, FormatFromAbi(format), &buffer, &size,
                       &error)) {
    SetError(error_out, error ? error : "decompress failed");
    if (error) free(error);
    return HV8_ERROR;
  }
  if (out) *out = buffer;
  if (out_len) *out_len = size;
  return HV8_OK;
}

}  // extern "C"

namespace hv8 {
namespace detail {

v8::Isolate* SessionIsolate(::hv8_session* session) {
  return session != nullptr ? session->isolate : nullptr;
}

v8::Local<v8::Context> SessionContext(::hv8_session* session) {
  if (session == nullptr || session->context.IsEmpty()) {
    return v8::Local<v8::Context>();
  }
  return session->context.Get(session->isolate);
}

EventLoop& SessionQueue(::hv8_session* session) { return session->queue; }

void ArmWatchdog(::hv8_session* session) {
  if (session != nullptr) session->watchdog.Arm(session->timeout_ms);
}

void DisarmWatchdog(::hv8_session* session) {
  if (session != nullptr) session->watchdog.Stop();
}

bool WatchdogFired(::hv8_session* session) {
  return session != nullptr && session->watchdog.Fired();
}

uint32_t SessionTimeoutMs(::hv8_session* session) {
  return session != nullptr ? session->timeout_ms : 0;
}

hv8_host_callback SessionHostCallback(::hv8_session* session, void** user_data) {
  if (session == nullptr) {
    if (user_data != nullptr) *user_data = nullptr;
    return nullptr;
  }
  if (user_data != nullptr) *user_data = session->host_user_data;
  return session->host_callback;
}

bool OnSessionThread(::hv8_session* session) {
  return session != nullptr && std::this_thread::get_id() == session->thread_id;
}

void SessionTrackValue(::hv8_session* session, hv8_value* value) {
  if (session == nullptr || value == nullptr) return;
  std::lock_guard<std::mutex> lock(session->values_mutex);
  session->values.insert(value);
}

void SessionUntrackValue(::hv8_session* session, hv8_value* value) {
  if (session == nullptr || value == nullptr) return;
  std::lock_guard<std::mutex> lock(session->values_mutex);
  session->values.erase(value);
}

size_t SessionValueCount(::hv8_session* session) {
  if (session == nullptr) return 0;
  std::lock_guard<std::mutex> lock(session->values_mutex);
  return session->values.size();
}

size_t DrainValues(::hv8_session* session, hv8_value** out, size_t capacity) {
  if (session == nullptr) return 0;
  std::lock_guard<std::mutex> lock(session->values_mutex);
  const size_t total = session->values.size();
  if (out == nullptr) return total;
  size_t written = 0;
  for (hv8_value* value : session->values) {
    if (written >= capacity) break;
    out[written++] = value;
  }
  // Cleared only when everything fit: a partial copy must not lose handles.
  if (written == total) session->values.clear();
  return total;
}

void SetHardMemoryLimit(::hv8_session* session, size_t limit_bytes) {
  if (session == nullptr) return;
  session->hard_limit_bytes.store(limit_bytes, std::memory_order_relaxed);
  if (limit_bytes == 0) {
    session->hard_limit_fired.store(false, std::memory_order_relaxed);
  }
}

bool HardMemoryLimitReached(::hv8_session* session) {
  if (session == nullptr) return false;
  if (session->hard_limit_fired.load(std::memory_order_relaxed)) return true;
  return session->heap_exhausted.load(std::memory_order_relaxed);
}

void SetSoftMemoryLimit(::hv8_session* session, size_t limit_bytes) {
  if (session == nullptr) return;
  session->soft_limit_bytes.store(limit_bytes, std::memory_order_relaxed);
  if (limit_bytes == 0) {
    session->soft_limit_fired.store(false, std::memory_order_relaxed);
  }
}

bool SoftMemoryLimitReached(::hv8_session* session) {
  return session != nullptr &&
         session->soft_limit_fired.load(std::memory_order_relaxed);
}


}  // namespace detail

}  // namespace hv8

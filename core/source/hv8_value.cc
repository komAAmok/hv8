// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license in the LICENSE
// file.
//
// Value handles: the layer that lets a host language hold a LIVE JavaScript
// value instead of the JSON text of one.
//
// WHY THIS EXISTS. hv8_session_eval returns JSON, and JSON cannot express a
// function, a cycle, an identity, a Map, or an ArrayBuffer. A binding built only
// on it can run a script and read its result, and nothing more. The operations a
// caller actually wants -- obj["k"], fn(a, b), arr.push(x), await p -- need a
// handle to the VALUE held across calls. That is what PyMiniRacer's mr_* layer
// provides, and it is the biggest structural difference between its binding and
// a JSON-only one.
//
// THREADING, AND THE ONE TRAP IN IT. Every entry point funnels through
// RunOnThreadSync, so the isolate is touched only on the session thread. But a
// host callback registered with hv8_session_set_host_callback ALSO runs on that
// thread, and a callback that calls hv8_value_get would then post a task and
// wait for a thread that is waiting for it: an instant deadlock with no error
// and no stack. CallOnSession therefore checks first and runs inline when it is
// already on the right thread. PyMiniRacer has the same division
// (are_we_running_on_the_mini_racer_event_loop) for the same reason.
//
// OWNERSHIP AND LIFETIME. A handle owns exactly one v8::Global and is freed by
// hv8_value_free. A session tracks its handles so teardown can free any the
// caller leaked, and every use checks the handle against its owning session: a
// stale or foreign handle is REJECTED rather than dereferenced. Dereferencing
// one is a use-after-free on a v8::Global -- a crash inside V8 with no useful
// stack -- and this is the one place a binding produces that easily.

#include "hv8/hv8.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "hv8/hv8_internal.h"
#include <chrono>
#include <mutex>
#include <thread>

#include "hv8/host.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-profiler.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-initialization.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-json.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"

namespace {

using hv8::detail::DupString;
using hv8::detail::RunOnThreadSync;
using hv8::detail::SetError;

v8::Local<v8::String> Str(v8::Isolate* isolate, const char* utf8) {
  return v8::String::NewFromUtf8(isolate, utf8, v8::NewStringType::kInternalized)
      .ToLocalChecked();
}

std::string Utf8Of(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  v8::String::Utf8Value text(isolate, value);
  if (!*text) return std::string();
  return std::string(*text, static_cast<size_t>(text.length()));
}

hv8_status Fail(char** out_error, const char* message) {
  SetError(out_error, message);
  return HV8_ERROR;
}

// Reads the pending exception while it is still pending, i.e. from inside the
// TryCatch that caught it.
std::string DescribePendingException(v8::Isolate* isolate,
                                     v8::TryCatch& try_catch,
                                     v8::Local<v8::Context> context) {
  std::string message;
  v8::Local<v8::Value> exception = try_catch.Exception();
  if (exception.IsEmpty()) return "unknown error";
  if (exception->IsObject()) {
    v8::Local<v8::Object> object = exception.As<v8::Object>();
    v8::Local<v8::Value> name;
    v8::Local<v8::Value> text;
    if (object->Get(context, Str(isolate, "name")).ToLocal(&name) &&
        name->IsString()) {
      message = Utf8Of(isolate, name) + ": ";
    }
    if (object->Get(context, Str(isolate, "message")).ToLocal(&text) &&
        text->IsString()) {
      message += Utf8Of(isolate, text);
    } else if (message.empty()) {
      message = Utf8Of(isolate, exception);
    }
  } else {
    message = Utf8Of(isolate, exception);
  }
  return message.empty() ? std::string("unknown error") : message;
}

// Runs |body| with the isolate and context entered.
//
// If the caller is ALREADY on the session thread -- which is the case for every
// host callback -- the body runs inline. Posting and waiting there would deadlock
// against the very thread that is waiting for the callback to return.
template <typename Body>
hv8_status CallOnSession(hv8_session* session, char** out_error, Body body) {
  if (session == nullptr) return Fail(out_error, "session is required");
  hv8_status status = HV8_OK;
  std::string error;

  auto run = [&] {
    v8::Isolate* isolate = hv8::detail::SessionIsolate(session);
    if (isolate == nullptr) {
      status = HV8_CLOSED;
      error = "session is closed";
      return;
    }
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    // The session's own context, entered explicitly. A posted task has no
    // current context, and entering the empty handle GetCurrentContext() returns
    // there segfaults inside Context::Enter -- measured.
    v8::Local<v8::Context> context = hv8::detail::SessionContext(session);
    if (context.IsEmpty()) {
      status = HV8_CLOSED;
      error = "session has no context";
      return;
    }
    v8::Context::Scope context_scope(context);
    status = body(isolate, context, &error);
  };

  if (hv8::detail::OnSessionThread(session)) {
    run();
  } else {
    RunOnThreadSync(hv8::detail::SessionQueue(session), run);
  }
  if (status != HV8_OK) {
    SetError(out_error, error.empty() ? "unknown error" : error);
  }
  return status;
}

// The status and message a pending termination should produce, and it cancels
// that termination.
//
// A termination is either the watchdog deadline or the heap ceiling, and
// reporting one as the other is wrong on its own. Cancelling unconditionally is
// not optional: a termination left pending fires inside the NEXT call, which is
// measured behaviour on this codebase, not a hypothetical.
struct Termination {
  bool pending = false;
  hv8_status status = HV8_ERROR;
  const char* message = "";
};

Termination TakeTermination(hv8_session* session, v8::Isolate* isolate) {
  Termination out;
  if (isolate == nullptr) return out;
  out.pending = isolate->IsExecutionTerminating();
  if (!out.pending) return out;
  if (hv8_session_hard_memory_limit_reached(session) != 0) {
    out.status = HV8_OUT_OF_MEMORY;
    out.message =
        "out of memory: the script exceeded the configured heap limit";
  } else {
    out.status = HV8_TIMEOUT;
    out.message = "execution terminated: timeout exceeded";
  }
  isolate->CancelTerminateExecution();
  return out;
}

}  // namespace

// The handle itself; declared as an opaque struct in the public header.
struct hv8_value {
  hv8_session* owner = nullptr;
  v8::Global<v8::Value> value;
};

namespace {

hv8_value* MakeValue(hv8_session* session, v8::Isolate* isolate,
                     v8::Local<v8::Value> value) {
  auto* handle = new hv8_value();
  handle->owner = session;
  handle->value.Reset(isolate, value);
  hv8::detail::SessionTrackValue(session, handle);
  return handle;
}

// Resolves a handle to a local, checking that it belongs to |session|.
//
// This is the entire defence against a stale handle: without the owner check, a
// handle left over from a destroyed session would be a v8::Global from a disposed
// isolate, and reading one crashes inside V8.
v8::Local<v8::Value> Resolve(hv8_session* session, hv8_value* handle,
                             v8::Isolate* isolate) {
  if (handle == nullptr || handle->owner != session) {
    return v8::Local<v8::Value>();
  }
  if (handle->value.IsEmpty()) return v8::Local<v8::Value>();
  return handle->value.Get(isolate);
}

hv8_value_type TypeOf(v8::Local<v8::Value> value) {
  if (value.IsEmpty() || value->IsUndefined()) return HV8_VT_UNDEFINED;
  if (value->IsNull()) return HV8_VT_NULL;
  if (value->IsBoolean()) return HV8_VT_BOOL;
  if (value->IsInt32() || value->IsUint32()) return HV8_VT_INT;
  if (value->IsNumber()) return HV8_VT_DOUBLE;
  if (value->IsString()) return HV8_VT_STRING;
  if (value->IsArray()) return HV8_VT_ARRAY;
  if (value->IsFunction()) return HV8_VT_FUNCTION;
  if (value->IsPromise()) return HV8_VT_PROMISE;
  if (value->IsSymbol()) return HV8_VT_SYMBOL;
  if (value->IsDate()) return HV8_VT_DATE;
  if (value->IsArrayBuffer() || value->IsArrayBufferView()) {
    return HV8_VT_ARRAY_BUFFER;
  }
  if (value->IsBigInt()) return HV8_VT_BIGINT;
  if (value->IsNativeError()) return HV8_VT_ERROR;
  if (value->IsObject()) return HV8_VT_OBJECT;
  return HV8_VT_UNDEFINED;
}


}  // namespace


// ---------------------------------------------------------------------------
// Evaluation
// ---------------------------------------------------------------------------

hv8_status hv8_session_eval_value(hv8_session* session, const char* source,
                                  hv8_value** out_value, char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  if (source == nullptr) return Fail(out_error, "source is required");

  // The watchdog belongs to the SESSION, but it is armed per call, and the only
  // caller that used to arm it was hv8_session_eval. Every script run through
  // this entry point -- which is the whole live-proxy path -- was therefore
  // unbounded: measured, MiniRacer.eval("while(true){}") with a 200 ms budget
  // never returned at all.
  hv8::detail::ArmWatchdog(session);
  struct Disarm {
    hv8_session* session;
    ~Disarm() { hv8::detail::DisarmWatchdog(session); }
  } disarm{session};

  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::String> text;
        if (!v8::String::NewFromUtf8(isolate, source,
                                     v8::NewStringType::kNormal)
                 .ToLocal(&text)) {
          *error = "source is not valid UTF-8";
          return HV8_ERROR;
        }
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Script> script;
        if (!v8::Script::Compile(context, text).ToLocal(&script)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        v8::Local<v8::Value> value;
        if (!script->Run(context).ToLocal(&value)) {
          Termination termination = TakeTermination(session, isolate);
          if (termination.pending) {
            *error = termination.message;
            return termination.status;
          }
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        Termination termination = TakeTermination(session, isolate);
        if (termination.pending) {
          *error = termination.message;
          return termination.status;
        }
        isolate->PerformMicrotaskCheckpoint();
        // A deadline that passed without interrupting the script still means the
        // budget was exceeded, and returning a value would hide that.
        if (hv8::detail::WatchdogFired(session)) {
          *error = "execution terminated: timeout exceeded";
          return HV8_TIMEOUT;
        }
        if (out_value == nullptr) {
          *error = "out_value is required";
          return HV8_INVALID_ARGUMENT;
        }
        *out_value = MakeValue(session, isolate, value);
        return HV8_OK;
      });
}

// ---------------------------------------------------------------------------
// Release
// ---------------------------------------------------------------------------

void hv8_value_free(hv8_value* value) {
  if (value == nullptr) return;
  hv8_session* owner = value->owner;
  value->owner = nullptr;
  if (owner != nullptr) {
    // A handle may outlive its session: a host language's GC decides when this
    // runs, and the session can already be destroyed. The isolate check is what
    // makes that safe -- posting to a queue whose thread has stopped is either a
    // hang or a crash, and touching a freed isolate is worse.
    v8::Isolate* isolate = hv8::detail::SessionIsolate(owner);
    if (isolate != nullptr) {
      // The registry entry goes first, so a concurrent teardown cannot reach
      // this handle and free it a second time.
      hv8::detail::SessionUntrackValue(owner, value);
      if (hv8::detail::OnSessionThread(owner)) {
        value->value.Reset();
      } else {
        RunOnThreadSync(hv8::detail::SessionQueue(owner), [&] {
          v8::Isolate* live = hv8::detail::SessionIsolate(owner);
          if (live != nullptr) value->value.Reset();
        });
      }
    }
    // When the isolate is gone the v8::Global died with it; nothing to reset.
  }
  delete value;
}

// ---------------------------------------------------------------------------
// Type and scalar reads
// ---------------------------------------------------------------------------

hv8_value_type hv8_value_type_of(const hv8_value* value) {
  if (value == nullptr || value->owner == nullptr) return HV8_VT_UNDEFINED;
  hv8_session* owner = value->owner;
  hv8_value_type type = HV8_VT_UNDEFINED;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context>,
                  std::string*) -> hv8_status {
    type = TypeOf(Resolve(owner, const_cast<hv8_value*>(value), isolate));
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  return type;
}

int32_t hv8_value_as_bool(const hv8_value* value) {
  if (value == nullptr || value->owner == nullptr) return 0;
  hv8_session* owner = value->owner;
  int32_t out = 0;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context>,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty()) return HV8_OK;
    out = local->BooleanValue(isolate) ? 1 : 0;
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  return out;
}

int64_t hv8_value_as_int(const hv8_value* value) {
  if (value == nullptr || value->owner == nullptr) return 0;
  hv8_session* owner = value->owner;
  int64_t out = 0;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context>,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty() || !local->IsNumber()) return HV8_OK;
    const double as_double = local.As<v8::Number>()->Value();
    // Truncation toward zero, which is what every host binding does: 3.9 is 3.
    if (std::isfinite(as_double) && as_double >= -9.2e18 &&
        as_double <= 9.2e18) {
      out = static_cast<int64_t>(as_double);
    }
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  return out;
}

double hv8_value_as_double(const hv8_value* value) {
  if (value == nullptr || value->owner == nullptr) return 0.0;
  hv8_session* owner = value->owner;
  double out = 0.0;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context>,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty() || !local->IsNumber()) return HV8_OK;
    out = local.As<v8::Number>()->Value();
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  return out;
}

hv8_status hv8_value_as_string(const hv8_value* value, const char** out_text,
                               size_t* out_len) {
  if (out_text != nullptr) *out_text = nullptr;
  if (out_len != nullptr) *out_len = 0;
  if (value == nullptr || value->owner == nullptr) return HV8_INVALID_ARGUMENT;
  hv8_session* owner = value->owner;
  std::string text;
  bool is_string = false;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context>,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty() || !local->IsString()) return HV8_OK;
    is_string = true;
    text = Utf8Of(isolate, local);
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  if (!is_string) return HV8_INVALID_ARGUMENT;
  if (out_text != nullptr) *out_text = DupString(text);
  // The byte length WITHOUT a terminator, so a caller can tell an embedded
  // U+0000 from a shorter string.
  if (out_len != nullptr) *out_len = text.size();
  return HV8_OK;
}

double hv8_value_as_date_ms(const hv8_value* value) {
  if (value == nullptr || value->owner == nullptr) return 0.0;
  hv8_session* owner = value->owner;
  double out = 0.0;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty() || !local->IsDate()) return HV8_OK;
    // Through Date.prototype.getTime, so a subclass override is honoured like
    // any other property read.
    v8::Local<v8::Value> fn;
    if (!local.As<v8::Object>()
             ->Get(context, Str(isolate, "getTime"))
             .ToLocal(&fn) ||
        !fn->IsFunction()) {
      return HV8_OK;
    }
    v8::Local<v8::Value> result;
    if (fn.As<v8::Function>()
            ->Call(context, local, 0, nullptr)
            .ToLocal(&result) &&
        result->IsNumber()) {
      out = result.As<v8::Number>()->Value();
    }
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  return out;
}

hv8_status hv8_value_as_bytes(const hv8_value* value, const uint8_t** out_data,
                              size_t* out_len) {
  if (out_data != nullptr) *out_data = nullptr;
  if (out_len != nullptr) *out_len = 0;
  if (value == nullptr || value->owner == nullptr) return HV8_INVALID_ARGUMENT;
  hv8_session* owner = value->owner;
  const uint8_t* data = nullptr;
  size_t len = 0;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context>,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty()) return HV8_OK;
    if (local->IsArrayBufferView()) {
      v8::Local<v8::ArrayBufferView> view = local.As<v8::ArrayBufferView>();
      data = static_cast<const uint8_t*>(
                 view->Buffer()->GetBackingStore()->Data()) +
             view->ByteOffset();
      len = view->ByteLength();
      return HV8_OK;
    }
    if (local->IsArrayBuffer()) {
      // Borrowed, not copied: the handle keeps the ArrayBuffer alive, so the
      // backing store cannot move or die while the caller holds the handle.
      // Copying here would make reading a 10 MB buffer cost 20 MB.
      std::shared_ptr<v8::BackingStore> store =
          local.As<v8::ArrayBuffer>()->GetBackingStore();
      data = static_cast<const uint8_t*>(store->Data());
      len = store->ByteLength();
    }
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  if (data == nullptr) return HV8_INVALID_ARGUMENT;
  if (out_data != nullptr) *out_data = data;
  if (out_len != nullptr) *out_len = len;
  return HV8_OK;
}

hv8_status hv8_value_as_error(const hv8_value* value, const char** out_message,
                              const char** out_name, size_t* out_len) {
  if (out_message != nullptr) *out_message = nullptr;
  if (out_name != nullptr) *out_name = nullptr;
  if (out_len != nullptr) *out_len = 0;
  if (value == nullptr || value->owner == nullptr) return HV8_INVALID_ARGUMENT;
  hv8_session* owner = value->owner;
  std::string message;
  std::string name;
  bool is_error = false;
  auto read = [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
                  std::string*) -> hv8_status {
    v8::Local<v8::Value> local =
        Resolve(owner, const_cast<hv8_value*>(value), isolate);
    if (local.IsEmpty() || !local->IsNativeError()) return HV8_OK;
    is_error = true;
    v8::Local<v8::Object> object = local.As<v8::Object>();
    v8::Local<v8::Value> field;
    if (object->Get(context, Str(isolate, "name")).ToLocal(&field) &&
        field->IsString()) {
      name = Utf8Of(isolate, field);
    }
    if (object->Get(context, Str(isolate, "message")).ToLocal(&field) &&
        field->IsString()) {
      message = Utf8Of(isolate, field);
    }
    return HV8_OK;
  };
  CallOnSession(owner, nullptr, read);
  if (!is_error) return HV8_INVALID_ARGUMENT;
  if (out_message != nullptr) *out_message = DupString(message);
  if (out_name != nullptr) *out_name = DupString(name);
  if (out_len != nullptr) *out_len = message.size();
  return HV8_OK;
}


// ---------------------------------------------------------------------------
// Object access
// ---------------------------------------------------------------------------

hv8_status hv8_value_get(hv8_session* session, hv8_value* object,
                         hv8_value* key, hv8_value** out_value,
                         char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, object, isolate);
        v8::Local<v8::Value> index = Resolve(session, key, isolate);
        if (target.IsEmpty() || index.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> value;
        // A primitive receiver is valid here: "abc".length and (5).toString go
        // through the same path a browser would take, boxing on demand. ToObject
        // is therefore applied only when the receiver is not already an object.
        v8::Local<v8::Object> receiver;
        if (target->IsObject()) {
          receiver = target.As<v8::Object>();
        } else if (!target->ToObject(context).ToLocal(&receiver)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (!receiver->Get(context, index).ToLocal(&value)) {
          Termination termination = TakeTermination(session, isolate);
          if (termination.pending) {
            *error = termination.message;
            return termination.status;
          }
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        *out_value = MakeValue(session, isolate, value);
        return HV8_OK;
      });
}

hv8_status hv8_value_set(hv8_session* session, hv8_value* object,
                         hv8_value* key, hv8_value* value,
                         hv8_value** out_value, char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, object, isolate);
        v8::Local<v8::Value> index = Resolve(session, key, isolate);
        v8::Local<v8::Value> assigned = Resolve(session, value, isolate);
        if (target.IsEmpty() || index.IsEmpty() || assigned.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (!target->IsObject()) {
          // A non-object receiver makes assignment a silent no-op in sloppy
          // mode and a TypeError in strict mode. Reporting it is the honest
          // answer: the caller asked for a write that will not happen.
          *error = "cannot set a property on a primitive value";
          return HV8_ERROR;
        }
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Object> receiver = target.As<v8::Object>();
        // Set returns Maybe<bool>: IsNothing() means the setter threw, and
        // IsJust(false) means a proxy trap or a non-writable property refused it.
        // Both are reported, because a caller that believes a write succeeded
        // when it did not is the worse outcome.
        v8::Maybe<bool> assigned_ok = receiver->Set(context, index, assigned);
        if (assigned_ok.IsNothing() || !assigned_ok.FromJust()) {
          Termination termination = TakeTermination(session, isolate);
          if (termination.pending) {
            *error = termination.message;
            return termination.status;
          }
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_value == nullptr) return HV8_OK;
        // An assignment expression evaluates to the assigned value, and a
        // setter may have replaced it, so the read-back is what a host language
        // expects to see.
        v8::Local<v8::Value> read_back;
        if (!receiver->Get(context, index).ToLocal(&read_back)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        *out_value = MakeValue(session, isolate, read_back);
        return HV8_OK;
      });
}

hv8_status hv8_value_delete(hv8_session* session, hv8_value* object,
                            hv8_value* key, hv8_value** out_value,
                            char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, object, isolate);
        v8::Local<v8::Value> index = Resolve(session, key, isolate);
        if (target.IsEmpty() || index.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (!target->IsObject()) {
          *error = "cannot delete a property on a primitive value";
          return HV8_ERROR;
        }
        v8::TryCatch try_catch(isolate);
        // A non-configurable property makes delete answer false instead of
        // throwing in sloppy mode, and that false IS the answer: reporting
        // success there would let a caller believe it removed something it did
        // not. IsNothing() is the different case -- a proxy trap threw.
        v8::Maybe<bool> deleted = target.As<v8::Object>()->Delete(context, index);
        if (deleted.IsNothing()) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value =
              MakeValue(session, isolate,
                        v8::Boolean::New(isolate, deleted.FromJust()));
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_own_property_names(hv8_session* session, hv8_value* object,
                                        hv8_value** out_value,
                                        char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, object, isolate);
        if (target.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        v8::Local<v8::Object> receiver;
        if (target->IsObject()) {
          receiver = target.As<v8::Object>();
        } else if (!target->ToObject(context).ToLocal(&receiver)) {
          *error = "value is not object-coercible";
          return HV8_ERROR;
        }
        // OWN names only. A for-in walk over the prototype chain is a different
        // question (PyMiniRacer exposes it as the mapping's iteration order),
        // and conflating the two makes a binding report inherited members as if
        // they were own -- which is exactly the difference a detector checks.
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Array> names;
        if (!receiver->GetOwnPropertyNames(context).ToLocal(&names)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        *out_value = MakeValue(session, isolate, names);
        return HV8_OK;
      });
}

hv8_status hv8_value_identity_hash(hv8_session* session, hv8_value* value,
                                   uint32_t* out_hash, char** out_error) {
  if (out_hash != nullptr) *out_hash = 0;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, value, isolate);
        if (target.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        int hash = 0;
        if (target->IsObject()) {
          hash = target.As<v8::Object>()->GetIdentityHash();
        } else {
          // A primitive must hash by VALUE, not identity: two separately
          // produced 5s have to collide, or a dictionary keyed by them grows
          // without bound.
          v8::Local<v8::String> text;
          if (target->ToString(hv8::detail::SessionContext(session)).ToLocal(&text)) {
            hash = text->GetIdentityHash();
          }
        }
        if (out_hash != nullptr) *out_hash = static_cast<uint32_t>(hash);
        return HV8_OK;
      });
}

// ---------------------------------------------------------------------------
// Arrays
// ---------------------------------------------------------------------------

hv8_status hv8_value_length(hv8_session* session, hv8_value* value,
                            size_t* out_length, char** out_error) {
  if (out_length != nullptr) *out_length = 0;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, value, isolate);
        if (target.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (target->IsArray()) {
          if (out_length != nullptr) {
            *out_length = target.As<v8::Array>()->Length();
          }
          return HV8_OK;
        }
        if (target->IsString()) {
          // Code units, matching String.prototype.length, not bytes and not
          // code points.
          if (out_length != nullptr) {
            *out_length = target.As<v8::String>()->Length();
          }
          return HV8_OK;
        }
        if (target->IsArrayBuffer() || target->IsArrayBufferView()) {
          if (out_length != nullptr) {
            *out_length = target->IsArrayBuffer()
                              ? target.As<v8::ArrayBuffer>()->ByteLength()
                              : target.As<v8::ArrayBufferView>()->ByteLength();
          }
          return HV8_OK;
        }
        *error = "value has no length";
        return HV8_INVALID_ARGUMENT;
      });
}

hv8_status hv8_value_array_push(hv8_session* session, hv8_value* array,
                                hv8_value* value, size_t* out_length,
                                char** out_error) {
  if (out_length != nullptr) *out_length = 0;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, array, isolate);
        v8::Local<v8::Value> item = Resolve(session, value, isolate);
        if (target.IsEmpty() || item.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (!target->IsArray()) {
          *error = "value is not an array";
          return HV8_INVALID_ARGUMENT;
        }
        v8::Local<v8::Array> target_array = target.As<v8::Array>();
        const uint32_t index = target_array->Length();
        v8::TryCatch try_catch(isolate);
        if (target_array->Set(context, index, item).IsNothing()) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_length != nullptr) *out_length = target_array->Length();
        return HV8_OK;
      });
}

hv8_status hv8_value_array_splice(hv8_session* session, hv8_value* array,
                                  int64_t start, int64_t delete_count,
                                  hv8_value** out_removed, char** out_error) {
  if (out_removed != nullptr) *out_removed = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, array, isolate);
        if (target.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (!target->IsArray()) {
          *error = "value is not an array";
          return HV8_INVALID_ARGUMENT;
        }
        v8::Local<v8::Value> splice_fn;
        if (!target.As<v8::Object>()
                 ->Get(context, Str(isolate, "splice"))
                 .ToLocal(&splice_fn) ||
            !splice_fn->IsFunction()) {
          *error = "array has no splice";
          return HV8_ERROR;
        }
        v8::Local<v8::Value> argv[2] = {
            v8::Number::New(isolate, static_cast<double>(start)),
            v8::Number::New(isolate, static_cast<double>(delete_count))};
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> removed;
        if (!splice_fn.As<v8::Function>()
                 ->Call(context, target, 2, argv)
                 .ToLocal(&removed)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_removed != nullptr) {
          *out_removed = MakeValue(session, isolate, removed);
        }
        return HV8_OK;
      });
}


// ---------------------------------------------------------------------------
// Calls and promise settlement
// ---------------------------------------------------------------------------

hv8_status hv8_value_call(hv8_session* session, hv8_value* function,
                          hv8_value* this_value, hv8_value* const* args,
                          uint32_t argc, hv8_value** out_value,
                          char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  if (argc > 0 && args == nullptr) {
    return Fail(out_error, "args is required when argc > 0");
  }
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> callee = Resolve(session, function, isolate);
        if (callee.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (!callee->IsFunction()) {
          // A call on a non-callable is a TypeError in JS; saying so is more
          // useful than a generic failure, and it is what a caller can act on.
          *error = "value is not a function";
          return HV8_ERROR;
        }
        v8::Local<v8::Value> receiver;
        if (this_value != nullptr) {
          receiver = Resolve(session, this_value, isolate);
          if (receiver.IsEmpty()) {
            *error = "this_value handle does not belong to this session";
            return HV8_INVALID_ARGUMENT;
          }
        } else {
          receiver = v8::Undefined(isolate);
        }
        std::vector<v8::Local<v8::Value>> argv;
        argv.reserve(argc);
        for (uint32_t i = 0; i < argc; ++i) {
          v8::Local<v8::Value> arg = Resolve(session, args[i], isolate);
          if (arg.IsEmpty()) {
            *error = "argument handle does not belong to this session";
            return HV8_INVALID_ARGUMENT;
          }
          argv.push_back(arg);
        }
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> result;
        if (!callee.As<v8::Function>()
                 ->Call(context, receiver, argc, argv.data())
                 .ToLocal(&result)) {
          Termination termination = TakeTermination(session, isolate);
          if (termination.pending) {
            *error = termination.message;
            return termination.status;
          }
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, result);
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_await(hv8_session* session, hv8_value* promise,
                           hv8_value** out_value, char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, promise, isolate);
        if (target.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        if (!target->IsPromise()) {
          *error = "value is not a Promise";
          return HV8_INVALID_ARGUMENT;
        }
        v8::Local<v8::Promise> local = target.As<v8::Promise>();

        // Drain microtasks and due timers until the promise settles.
        //
        // The deadline is not optional. A promise that nothing will ever settle
        // (one waiting on a network callback this library does not have) would
        // otherwise spin here forever, and the caller has no way to interrupt a
        // C++ loop. The session's own timeout is the bound, which also matches
        // what the caller configured for a script.
        const uint32_t timeout_ms = hv8::detail::SessionTimeoutMs(session);
        const auto started = std::chrono::steady_clock::now();
        hv8::EventLoop& queue = hv8::detail::SessionQueue(session);
        while (local->State() == v8::Promise::kPending) {
          isolate->PerformMicrotaskCheckpoint();
          if (local->State() != v8::Promise::kPending) break;
          queue.RunUntilIdle(queue.NowMs());
          if (local->State() != v8::Promise::kPending) break;
          if (timeout_ms != 0) {
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count();
            if (elapsed >= static_cast<int64_t>(timeout_ms)) {
              *error = "execution terminated: timeout exceeded";
              return HV8_TIMEOUT;
            }
          }
          // Nothing is due and the promise is still pending: yield rather than
          // spinning hot, so a timer armed from another thread still gets in.
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        v8::Local<v8::Value> settled = local->Result();
        if (local->State() == v8::Promise::kRejected) {
          // The rejection reason is the value, and a host language wants it as
          // an exception carrying that reason rather than a bare "rejected".
          std::string reason;
          if (settled->IsObject()) {
            v8::Local<v8::Context> context = hv8::detail::SessionContext(session);
            v8::Local<v8::Value> message;
            if (settled.As<v8::Object>()
                    ->Get(context, Str(isolate, "message"))
                    .ToLocal(&message) &&
                message->IsString()) {
              reason = Utf8Of(isolate, message);
            }
          }
          if (reason.empty()) reason = Utf8Of(isolate, settled);
          *error = "promise rejected: " + reason;
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, settled);
        }
        return HV8_OK;
      });
}

// ---------------------------------------------------------------------------
// Host values in
// ---------------------------------------------------------------------------

hv8_status hv8_value_new_undefined(hv8_session* session, hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, v8::Undefined(isolate));
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_null(hv8_session* session, hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, v8::Null(isolate));
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_bool(hv8_session* session, int32_t value,
                              hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        if (out_value != nullptr) {
          *out_value =
              MakeValue(session, isolate, v8::Boolean::New(isolate, value != 0));
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_int(hv8_session* session, int64_t value,
                             hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        if (out_value != nullptr) {
          // Beyond the double-exact range a JS number cannot represent the value,
          // and silently returning a different number is the worst option, so
          // BigInt is used. A caller that needs a Number can pass a double.
          v8::Local<v8::Value> made;
          if (value >= -9007199254740992LL && value <= 9007199254740992LL) {
            made = v8::Number::New(isolate, static_cast<double>(value));
          } else {
            made = v8::BigInt::New(isolate, value);
          }
          *out_value = MakeValue(session, isolate, made);
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_double(hv8_session* session, double value,
                                hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, v8::Number::New(isolate, value));
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_string(hv8_session* session, const char* utf8,
                                size_t len, hv8_value** out_value,
                                char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  if (utf8 == nullptr) return Fail(out_error, "utf8 is required");
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string* error) -> hv8_status {
        const int byte_length =
            len > static_cast<size_t>(INT32_MAX) ? -1 : static_cast<int>(len);
        if (byte_length < 0) {
          // V8 caps a single string at ~512 MB; refusing loudly beats a
          // truncated value that would compare unequal to the input.
          *error = "string is too long";
          return HV8_INVALID_ARGUMENT;
        }
        v8::Local<v8::String> made;
        if (!v8::String::NewFromUtf8(isolate, utf8, v8::NewStringType::kNormal,
                                     byte_length)
                 .ToLocal(&made)) {
          *error = "string is not valid UTF-8";
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, made);
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_date(hv8_session* session, double epoch_ms,
                              hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string*) -> hv8_status {
        v8::Local<v8::Value> made;
        // Through the JS constructor rather than v8::Date::New, so a page that
        // replaced the global Date still sees a value of its own class.
        v8::Local<v8::Value> ctor_value;
        if (!context->Global()->Get(context, Str(isolate, "Date"))
                 .ToLocal(&ctor_value) ||
            !ctor_value->IsFunction()) {
          return HV8_ERROR;
        }
        v8::Local<v8::Value> argv[1] = {v8::Number::New(isolate, epoch_ms)};
        if (!ctor_value.As<v8::Function>()
                 ->NewInstance(context, 1, argv)
                 .ToLocal(&made)) {
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, made);
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_new_bytes(hv8_session* session, const uint8_t* data,
                               size_t len, hv8_value** out_value,
                               char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  if (len > 0 && data == nullptr) return Fail(out_error, "data is required");
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string* error) -> hv8_status {
        if (len > static_cast<size_t>(INT32_MAX)) {
          *error = "buffer is too large for one ArrayBuffer";
          return HV8_INVALID_ARGUMENT;
        }
        std::shared_ptr<v8::BackingStore> store =
            v8::ArrayBuffer::NewBackingStore(isolate, len);
        if (len > 0 && store->Data() == nullptr) {
          *error = "out of memory allocating the backing store";
          return HV8_OUT_OF_MEMORY;
        }
        if (len > 0) std::memcpy(store->Data(), data, len);
        v8::Local<v8::ArrayBuffer> buffer =
            v8::ArrayBuffer::New(isolate, std::move(store));
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, buffer);
        }
        return HV8_OK;
      });
}

hv8_status hv8_value_from_json(hv8_session* session, const char* json,
                               hv8_value** out_value, char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  if (json == nullptr) return Fail(out_error, "json is required");
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::String> text;
        if (!v8::String::NewFromUtf8(isolate, json, v8::NewStringType::kNormal)
                 .ToLocal(&text)) {
          *error = "json is not valid UTF-8";
          return HV8_ERROR;
        }
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> parsed;
        if (!v8::JSON::Parse(context, text).ToLocal(&parsed)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, parsed);
        }
        return HV8_OK;
      });
}


// ---------------------------------------------------------------------------
// Callbacks: a host callable visible to script
// ---------------------------------------------------------------------------

namespace {

// Per-callback closure data. V8 keeps it alive for the function's lifetime and
// frees it through the weak callback below.
struct CallbackData {
  hv8_session* session = nullptr;
  uint64_t callback_id = 0;
};

void InvokeHostCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  auto* data = static_cast<CallbackData*>(
      info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
  if (data == nullptr || data->session == nullptr) {
    isolate->ThrowException(
        v8::Exception::Error(Str(isolate, "host callback has no session")));
    return;
  }

  void* user_data = nullptr;
  hv8_host_callback callback =
      hv8::detail::SessionHostCallback(data->session, &user_data);
  if (callback == nullptr) {
    isolate->ThrowException(
        v8::Exception::Error(Str(isolate, "no host callback is installed")));
    return;
  }

  // One handle per argument. The host is given them for the duration of the
  // call and does NOT take ownership: they are released here afterwards,
  // because a host that kept one would hold a value the session believes it can
  // free, and which of the two frees first would decide whether it is a crash.
  std::vector<hv8_value*> handles;
  handles.reserve(static_cast<size_t>(info.Length()));
  for (int i = 0; i < info.Length(); ++i) {
    auto* handle = new hv8_value();
    handle->owner = data->session;
    handle->value.Reset(isolate, info[i]);
    hv8::detail::SessionTrackValue(data->session, handle);
    handles.push_back(handle);
  }

  hv8_value* result = nullptr;
  char* error = nullptr;
  const hv8_status status =
      callback(user_data, data->callback_id, handles.data(),
               static_cast<uint32_t>(handles.size()), &result, &error);

  for (hv8_value* handle : handles) {
    hv8::detail::SessionUntrackValue(data->session, handle);
    if (!handle->value.IsEmpty()) handle->value.Reset();
    delete handle;
  }

  if (status != HV8_OK) {
    const std::string message =
        error != nullptr ? std::string(error) : std::string("host callback failed");
    if (result != nullptr) hv8_value_free(result);
    isolate->ThrowException(
        v8::Exception::Error(v8::String::NewFromUtf8(
                                 isolate, message.c_str(),
                                 v8::NewStringType::kNormal)
                                 .ToLocalChecked()));
    return;
  }

  if (result != nullptr) {
    if (result->owner == data->session && !result->value.IsEmpty()) {
      info.GetReturnValue().Set(result->value.Get(isolate));
    }
    hv8_value_free(result);
  }
}

}  // namespace

hv8_status hv8_value_new_callback(hv8_session* session, uint64_t callback_id,
                                  hv8_value** out_value) {
  if (out_value != nullptr) *out_value = nullptr;
  return CallOnSession(
      session, nullptr,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string*) -> hv8_status {
        auto* data = new CallbackData();
        data->session = session;
        data->callback_id = callback_id;
        v8::Local<v8::External> external =
            v8::External::New(isolate, data, v8::kExternalPointerTypeTagDefault);
        v8::Local<v8::Function> fn;
        if (!v8::Function::New(context, InvokeHostCallback, external)
                 .ToLocal(&fn)) {
          delete data;
          return HV8_ERROR;
        }
        // ONE weak handle owning both the persistent and the closure data.
        //
        // Two SetWeak calls on the same Global was the first shape and is wrong:
        // the second replaces the first callback, so whichever allocation it
        // named leaked -- and the Global itself has no other owner. Pairing them
        // in one struct makes the lifetime a single fact.
        struct Registration {
          v8::Global<v8::Function> fn;
          CallbackData* data;
        };
        auto* registration = new Registration();
        registration->data = data;
        registration->fn.Reset(isolate, fn);
        registration->fn.SetWeak(
            registration,
            [](const v8::WeakCallbackInfo<Registration>& w) {
              Registration* self = w.GetParameter();
              self->fn.Reset();
              delete self->data;
              delete self;
            },
            v8::WeakCallbackType::kParameter);
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, fn);
        }
        return HV8_OK;
      });
}

hv8_status hv8_session_set_global(hv8_session* session, const char* name,
                                     hv8_value* value, char** out_error) {
  if (name == nullptr) return Fail(out_error, "name is required");
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::Local<v8::Value> target = Resolve(session, value, isolate);
        if (target.IsEmpty()) {
          *error = "value handle does not belong to this session";
          return HV8_INVALID_ARGUMENT;
        }
        v8::Local<v8::Object> global = context->Global();
        v8::TryCatch try_catch(isolate);
        v8::Maybe<bool> set =
            global->Set(context, Str(isolate, name), target);
        if (set.IsNothing() || !set.FromJust()) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        return HV8_OK;
      });
}

hv8_status hv8_session_get_global(hv8_session* session, const char* name,
                                  hv8_value** out_value, char** out_error) {
  if (out_value != nullptr) *out_value = nullptr;
  if (name == nullptr) return Fail(out_error, "name is required");
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context> context,
          std::string* error) -> hv8_status {
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> found;
        if (!context->Global()->Get(context, Str(isolate, name)).ToLocal(&found)) {
          *error = DescribePendingException(isolate, try_catch, context);
          return HV8_ERROR;
        }
        if (out_value != nullptr) {
          *out_value = MakeValue(session, isolate, found);
        }
        return HV8_OK;
      });
}

size_t hv8_session_value_count(hv8_session* session) {
  if (session == nullptr) return 0;
  return hv8::detail::SessionValueCount(session);
}

namespace hv8 {
namespace detail {

void ForgetValuesForSession(hv8_session* session) {
  if (session == nullptr) return;
  // Defined HERE, not in hv8.cc, because hv8_value is an opaque type there: the
  // public header only forward-declares it, so hv8.cc cannot delete one. This is
  // the translation unit that knows the layout, and it reaches the registry
  // through DrainValues rather than through hv8_session's fields -- which are
  // equally incomplete here.
  std::vector<hv8_value*> pending(
      hv8::detail::SessionValueCount(session));
  const size_t total =
      hv8::detail::DrainValues(session, pending.data(), pending.size());
  pending.resize(total);
  for (hv8_value* value : pending) {
    // The isolate is gone by now, so no v8::Global::Reset is possible or needed.
    // Freeing the wrappers is what stops a host language's GC from outliving the
    // engine their handles pointed into.
    if (value == nullptr) continue;
    value->owner = nullptr;
    delete value;
  }
}

}  // namespace detail
}  // namespace hv8

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------

const char* hv8_v8_version(void) {
  // V8's own getter, never a hard-coded string: the version a detector reads
  // from navigator must be the one the engine actually is, or the two disagree
  // and the pair is a stronger signal than either alone.
  //
  // A function-local static char buffer has no destructor, so this does not
  // trip -Wexit-time-destructors the way a std::string would.
  static char buffer[64];
  static std::once_flag once;
  std::call_once(once, [] {
    std::snprintf(buffer, sizeof(buffer), "%s", v8::V8::GetVersion());
  });
  return buffer;
}

hv8_status hv8_session_heap_stats(hv8_session* session, const char** out_json,
                                  char** out_error) {
  if (out_json != nullptr) *out_json = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string* error) -> hv8_status {
        if (out_json == nullptr) {
          *error = "out_json is required";
          return HV8_INVALID_ARGUMENT;
        }
        v8::HeapStatistics stats;
        isolate->GetHeapStatistics(&stats);
        char buffer[768];
        std::snprintf(
            buffer, sizeof(buffer),
            "{\"total_heap_size\":%zu,\"total_heap_size_executable\":%zu,"
            "\"total_physical_size\":%zu,\"total_available_size\":%zu,"
            "\"used_heap_size\":%zu,\"heap_size_limit\":%zu,"
            "\"malloced_memory\":%zu,\"external_memory\":%zu,"
            "\"peak_malloced_memory\":%zu,\"number_of_native_contexts\":%zu,"
            "\"number_of_detached_contexts\":%zu,"
            "\"total_allocated_bytes\":%llu}",
            stats.total_heap_size(), stats.total_heap_size_executable(),
            stats.total_physical_size(), stats.total_available_size(),
            stats.used_heap_size(), stats.heap_size_limit(),
            stats.malloced_memory(), stats.external_memory(),
            stats.peak_malloced_memory(), stats.number_of_native_contexts(),
            stats.number_of_detached_contexts(),
            static_cast<unsigned long long>(stats.total_allocated_bytes()));
        *out_json = DupString(std::string(buffer));
        return HV8_OK;
      });
}

hv8_status hv8_session_low_memory_notification(hv8_session* session,
                                               char** out_error) {
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        // A full collection with the lowest latency target available. This is
        // what a binding calls before handing memory back to its host language,
        // and it is why the heap does not simply ratchet to the ceiling.
        isolate->LowMemoryNotification();
        return HV8_OK;
      });
}

hv8_status hv8_session_set_hard_memory_limit(hv8_session* session,
                                             size_t limit_bytes,
                                             char** out_error) {
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate*, v8::Local<v8::Context>, std::string*) -> hv8_status {
        // The near-heap-limit callback armed at session creation is what turns
        // the ceiling into a catchable termination instead of an abort; this
        // only moves the trigger point.
        hv8::detail::SetHardMemoryLimit(session, limit_bytes);
        return HV8_OK;
      });
}

int32_t hv8_session_hard_memory_limit_reached(hv8_session* session) {
  if (session == nullptr) return 0;
  return hv8::detail::HardMemoryLimitReached(session) ? 1 : 0;
}

hv8_status hv8_session_set_soft_memory_limit(hv8_session* session,
                                             size_t limit_bytes,
                                             char** out_error) {
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string*) -> hv8_status {
        // A soft limit only makes the collector work harder; it never
        // terminates. That distinction is the whole reason both exist, and a
        // binding that conflates them turns a slow page into a dead session.
        // This V8 has no Isolate::SetSoftMemoryLimit. The supported way to ask
        // the collector to work harder without terminating is a memory-pressure
        // notification, so the recorded limit is what a later check consults and
        // the pressure level is what actually biases GC.
        hv8::detail::SetSoftMemoryLimit(session, limit_bytes);
        isolate->MemoryPressureNotification(
            limit_bytes == 0 ? v8::MemoryPressureLevel::kNone
                             : v8::MemoryPressureLevel::kModerate);
        return HV8_OK;
      });
}

int32_t hv8_session_soft_memory_limit_reached(hv8_session* session) {
  if (session == nullptr) return 0;
  return hv8::detail::SoftMemoryLimitReached(session) ? 1 : 0;
}

namespace {

// Accumulates a heap snapshot into one string.
//
// V8 pushes the serialisation in chunks of its own choosing, so this has to
// exist rather than a single buffer: the JSON form of a real heap is tens of
// megabytes and its size is not knowable in advance.
class SnapshotStream : public v8::OutputStream {
 public:
  WriteResult WriteAsciiChunk(char* data, int size) override {
    if (size > 0) text.append(data, static_cast<size_t>(size));
    return kContinue;
  }
  void EndOfStream() override {}
  int GetChunkSize() override { return 65536; }
  std::string text;
};

}  // namespace

hv8_status hv8_session_heap_snapshot(hv8_session* session, const char** out_json,
                                     char** out_error) {
  if (out_json != nullptr) *out_json = nullptr;
  return CallOnSession(
      session, out_error,
      [&](v8::Isolate* isolate, v8::Local<v8::Context>,
          std::string* error) -> hv8_status {
        if (out_json == nullptr) {
          *error = "out_json is required";
          return HV8_INVALID_ARGUMENT;
        }
        v8::HeapProfiler* profiler = isolate->GetHeapProfiler();
        if (profiler == nullptr) {
          *error = "this isolate has no heap profiler";
          return HV8_ERROR;
        }
        // A snapshot is taken, serialised, then deleted: leaving it in the
        // profiler's list keeps every node alive and is what makes a repeated
        // call grow the heap rather than observe it.
        const v8::HeapSnapshot* snapshot = profiler->TakeHeapSnapshot();
        if (snapshot == nullptr) {
          *error = "failed to take a heap snapshot";
          return HV8_ERROR;
        }
        SnapshotStream stream;
        snapshot->Serialize(&stream, v8::HeapSnapshot::kJSON);
        const_cast<v8::HeapSnapshot*>(snapshot)->Delete();
        *out_json = DupString(stream.text);
        return HV8_OK;
      });
}

// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Python binding for the hv8 C ABI.
//
// Per AGENTS.md 1, this layer only converts types, arguments, errors and
// lifetimes. It implements no JavaScript semantics and no environment
// behaviour: everything observable comes from libhv8.

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>

#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_set>

#include "extras.h"
#include "hv8/hv8.h"

// NB_MODULE references nanobind::detail::internals, which lives in an
// internal header that the single-translation-unit build must include.
#include "nb_internals.h"

namespace nb = nanobind;

namespace {

// Maps an hv8_status onto a Python exception.
//
// This must throw rather than call PyErr_SetString: setting the error and
// returning would let the caller continue and hand back a value with an
// exception already pending, which CPython reports as "returned a result with
// an exception set". nanobind translates the C++ exception type below.
void Raise(hv8_status status, const char* message) {
  const char* text = (message && *message) ? message : "unknown hv8 error";
  switch (status) {
    case HV8_TIMEOUT: {
      // nanobind's builtin_exception has no timeout type, so the real Python
      // TimeoutError is raised directly. Its own type lets callers tell a
      // runaway script apart from a JS error.
      nb::object timeout = nb::module_::import_("builtins").attr("TimeoutError");
      PyErr_SetString(PyExc_TimeoutError, text);
      throw nb::python_error();
    }
    case HV8_INVALID_ARGUMENT:
      throw nb::value_error(text);
    case HV8_OUT_OF_MEMORY:
      throw std::bad_alloc();
    case HV8_CLOSED:
      throw std::runtime_error(text);
    default:
      throw std::runtime_error(text);
  }
}

class Runtime;
class Value;

// Owns one hv8_session. The C handle is released exactly once, and only after
// the isolate has been disposed, so a Python finalizer can never leave V8 with
// a dangling isolate.
class Session {
 public:
  Session(hv8_session* handle, bool worker) : handle_(handle), worker_(worker) {}

  // True when this session runs in a worker scope (no window, no document).
  bool worker() const { return worker_; }

  ~Session() { Close(); }

  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  void Close() {
    if (handle_ == nullptr) return;
    hv8_session_destroy(handle_);
    handle_ = nullptr;
    // Every Value this session produced now holds a handle the C layer already
    // freed during teardown. They are marked released rather than left pointing
    // at freed memory: a Python object's lifetime is decided by its own GC, which
    // has no idea the engine underneath it is gone.
    ForgetOutstandingValues();
    // Release the Python callbacks BEFORE this object can be finalised.
    //
    // A stored callable usually closes over the Session, which forms a native
    // <-> Python cycle that neither refcounting nor nanobind can break. Clearing
    // it here is the one point where the cycle is definitely breakable, and it is
    // what stopped 3 Sessions leaking per test run (measured by nanobind leak
    // detection).
    ReleaseCallbacks();
  }

  // Drops the Python references this object holds. Safe to call more than once.
  void ReleaseCallbacks() {
    if (on_message_) {
      on_message_ = nb::object();
    }
    if (transport_) {
      transport_ = nb::object();
    }
  }

  // Evaluates |source| and returns the result as a Python object.
  nb::object Eval(const std::string& source) {
    if (handle_ == nullptr) {
      throw std::runtime_error("session is closed");
    }
    char* result = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      // The GIL must not be held while V8 runs: a long eval would otherwise
      // block every other Python thread, and the watchdog could not be
      // observed. See AGENTS.md 2.
      nb::gil_scoped_release release;
      status = hv8_session_eval(handle_, source.c_str(), &result, &error);
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      hv8_free(result);
      hv8_free(error);
      Raise(status, message.c_str());
    }
    std::string text = result ? result : "null";
    hv8_free(result);
    hv8_free(error);
    return DecodeJson(text);
  }

  // Returns the raw JSON text, for callers that prefer to parse themselves.
  std::string EvalJson(const std::string& source) {
    if (handle_ == nullptr) {
      throw std::runtime_error("session is closed");
    }
    char* result = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_eval(handle_, source.c_str(), &result, &error);
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      hv8_free(result);
      hv8_free(error);
      Raise(status, message.c_str());
    }
    std::string text = result ? result : "null";
    hv8_free(result);
    hv8_free(error);
    return text;
  }

  // -------------------------------------------------------------- value handles
  //
  // The live-proxy surface: eval_value returns a handle, and every object
  // operation takes and produces handles rather than JSON text. This is what
  // makes obj["k"], fn(1, 2) and arr.push(x) expressible from Python at all --
  // JSON cannot carry a function, and re-evaluating a string expression for
  // every access would re-run side effects.
  hv8_value* EvalValue(const std::string& source) {
    if (handle_ == nullptr) throw std::runtime_error("session is closed");
    hv8_value* value = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_eval_value(handle_, source.c_str(), &value, &error);
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      Raise(status, message.c_str());
    }
    return value;
  }

  // --- handle operations -------------------------------------------------
  //
  // Every one of these forwards to the C ABI with the GIL released, so a script
  // running under a handle call does not block other Python threads. They take
  // and return raw handles; the Value class below owns them.

  hv8_value* ToValue(nb::object value) {
    RequireOpen();
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      if (value.is_none()) {
        status = hv8_value_new_null(handle_, &out);
      } else if (PyBool_Check(value.ptr())) {
        status = hv8_value_new_bool(handle_, nb::cast<bool>(value) ? 1 : 0, &out);
      } else if (PyLong_Check(value.ptr())) {
        status = hv8_value_new_int(handle_, nb::cast<int64_t>(value), &out);
      } else if (PyFloat_Check(value.ptr())) {
        status = hv8_value_new_double(handle_, nb::cast<double>(value), &out);
      } else if (PyUnicode_Check(value.ptr())) {
        std::string text = nb::cast<std::string>(value);
        status = hv8_value_new_string(handle_, text.data(), text.size(), &out,
                                      &error);
      } else if (PyBytes_Check(value.ptr()) || PyByteArray_Check(value.ptr())) {
        auto buffer = nb::cast<nb::bytes>(value);
        status = hv8_value_new_bytes(
            handle_,
            reinterpret_cast<const uint8_t*>(buffer.c_str()), buffer.size(),
            &out, &error);
      } else if (value.is(nb::none())) {
        status = hv8_value_new_null(handle_, &out);
      } else {
        throw nb::type_error("cannot convert this Python value to JavaScript");
      }
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      Raise(status, message.c_str());
    }
    return out;
  }

  hv8_value* GetProperty(hv8_value* object, hv8_value* key) {
    RequireOpen();
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_get(handle_, object, key, &out, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return out;
  }

  hv8_value* SetProperty(hv8_value* object, hv8_value* key, hv8_value* value) {
    RequireOpen();
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_set(handle_, object, key, value, &out, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return out;
  }

  hv8_value* DeleteProperty(hv8_value* object, hv8_value* key) {
    RequireOpen();
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_delete(handle_, object, key, &out, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return out;
  }

  hv8_value* CallFunction(hv8_value* function, hv8_value* this_value,
                          const std::vector<hv8_value*>& handles) {
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_call(handle_, function, this_value, handles.data(),
                              static_cast<uint32_t>(handles.size()), &out, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return out;
  }

  hv8_value* OwnPropertyNames(hv8_value* object) {
    RequireOpen();
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_own_property_names(handle_, object, &out, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return out;
  }

  size_t LengthOf(hv8_value* value) {
    RequireOpen();
    size_t length = 0;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_length(handle_, value, &length, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return length;
  }

  size_t ArrayPush(hv8_value* array, hv8_value* value) {
    RequireOpen();
    size_t length = 0;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_array_push(handle_, array, value, &length, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return length;
  }

  hv8_value* ArraySplice(hv8_value* array, int64_t start, int64_t count) {
    RequireOpen();
    hv8_value* removed = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_array_splice(handle_, array, start, count, &removed,
                                      &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return removed;
  }

  // --- memory, globals and promises ---------------------------------------

  hv8_value* AwaitPromise(hv8_value* promise) {
    RequireOpen();
    hv8_value* out = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_value_await(handle_, promise, &out, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return out;
  }

  // Assigning a global is not hv8_value_set: the global object is the context's,
  // not a value the caller holds, so it needs its own entry point.
  void SetGlobal(const std::string& name, hv8_value* value) {
    RequireOpen();
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_set_global(handle_, name.c_str(), value, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
  }

  std::string HeapStats() {
    RequireOpen();
    const char* json = nullptr;
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_heap_stats(handle_, &json, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
    return json != nullptr ? std::string(json) : std::string("{}");
  }

  void LowMemoryNotification() {
    RequireOpen();
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_low_memory_notification(handle_, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
  }

  void SetHardMemoryLimit(size_t limit) {
    RequireOpen();
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_set_hard_memory_limit(handle_, limit, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
  }

  void SetSoftMemoryLimit(size_t limit) {
    RequireOpen();
    char* error = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_set_soft_memory_limit(handle_, limit, &error);
    }
    if (status != HV8_OK) Raise(status, (error ? error : ""));
  }

  bool HardMemoryLimitReached() const {
    return handle_ != nullptr &&
           hv8_session_hard_memory_limit_reached(handle_) != 0;
  }

  bool SoftMemoryLimitReached() const {
    return handle_ != nullptr &&
           hv8_session_soft_memory_limit_reached(handle_) != 0;
  }

  size_t ValueCount() const {
    return handle_ == nullptr ? 0 : hv8_session_value_count(handle_);
  }

  void RequireOpen() const {
    if (handle_ == nullptr) throw std::runtime_error("session is closed");
  }

  hv8_session* raw() const { return handle_; }

  // Values this session handed out, so Close() can invalidate them. A raw set of
  // pointers is enough: entries are removed when a Value releases itself.
  void Track(Value* value) { outstanding_.insert(value); }
  void Untrack(Value* value) { outstanding_.erase(value); }

  // Defined after Value, which is declared below this class.
  void ForgetOutstandingValues();

  bool closed() const { return handle_ == nullptr; }

  // Registers an offline response. A matching fetch/XHR resolves here and never
  // reaches the transport callback, which is what lets an embedder serve a page
  // with no network at all.
  void AddResource(const std::string& url, int status,
                   const std::string& headers_json, const std::string& body) {
    if (handle_ == nullptr) throw std::runtime_error("session is closed");
    char* error = nullptr;
    hv8_status st = hv8_session_add_resource(handle_, url.c_str(), status,
                                             headers_json.c_str(), body.c_str(),
                                             &error);
    if (st != HV8_OK) {
      throw std::runtime_error(error ? error : "add_resource failed");
    }
  }

  size_t ResourceCount() const {
    return handle_ == nullptr ? 0 : hv8_session_resource_count(handle_);
  }

  bool RemoveResource(const std::string& url) {
    return handle_ != nullptr &&
           hv8_session_remove_resource(handle_, url.c_str()) == HV8_OK;
  }

  // Applies a fingerprint profile as JSON. Unknown keys are ignored so an older
  // profile still applies to a newer build.
  void InjectProfile(const std::string& json) {
    if (handle_ == nullptr) throw std::runtime_error("session is closed");
    char* error = nullptr;
    if (hv8_session_inject_profile(handle_, json.c_str(), &error) != HV8_OK) {
      throw std::runtime_error(error ? error : "inject_profile failed");
    }
  }

  // Drains queued macrotasks; returns how many ran.
  uint32_t PumpMessageLoop(uint32_t max_ms) {
    if (handle_ == nullptr) throw std::runtime_error("session is closed");
    uint32_t ran = 0;
    char* error = nullptr;
    if (hv8_session_pump_message_loop(handle_, max_ms, &ran, &error) != HV8_OK) {
      throw std::runtime_error(error ? error : "pump_message_loop failed");
    }
    return ran;
  }

  bool HasPendingTasks() const {
    return handle_ != nullptr && hv8_session_has_pending_tasks(handle_) != 0;
  }

  // Registers a Python callable invoked when the script calls postMessage.
  // The callable receives the payload as bytes; pass None to clear.
  void SetOnMessage(nb::object callback) {
    if (handle_ == nullptr) {
      throw std::runtime_error("session is closed");
    }
    if (callback.is_none()) {
      on_message_ = nb::object();
      hv8_session_set_message_callback(handle_, nullptr, nullptr);
      return;
    }
    if (!PyCallable_Check(callback.ptr())) {
      throw nb::type_error("on_message must be callable or None");
    }
    on_message_ = callback;
    // The C callback fires on the session thread, so it must not touch Python
    // state without the GIL; the trampoline acquires it.
    hv8_session_set_message_callback(handle_, &Session::OnMessageTrampoline,
                                     this);
  }

  // Registers the transport the L1 fetch/XHR layer uses for real IO.
  //
  // The library performs no IO on its own: linking a network stack would mean
  // linking Chromium's, which AGENTS.md 1.1 forbids. The transport is a Python
  // callable receiving a dict of {url, method, headers, body} and returning
  // either a body or a dict with body/status/headers.
  void SetTransport(nb::object transport) {
    if (handle_ == nullptr) {
      throw std::runtime_error("session is closed");
    }
    if (transport.is_none()) {
      transport_ = nb::object();
      hv8_session_set_transport(handle_, nullptr, nullptr);
      EvalJson("(function(){var s=Object.getOwnPropertySymbols(globalThis);"
             "for(var i=0;i<s.length;i++){var b=globalThis[s[i]];"
             "if(b&&b.host){b.host.setTransport(null);return;}}})()");
      return;
    }
    if (!PyCallable_Check(transport.ptr())) {
      throw nb::type_error("transport must be callable or None");
    }
    transport_ = transport;
    // The C callback fires on the session thread while JS is running, so it
    // must not touch Python state without the GIL; the trampoline acquires it.
    hv8_session_set_transport(handle_, &Session::TransportTrampoline, this);
    // Tell the L1 layer to route fetch and XHR through the native leaf.
    EvalJson("(function(){var s=Object.getOwnPropertySymbols(globalThis);"
             "for(var i=0;i<s.length;i++){var b=globalThis[s[i]];"
             "if(b&&b.host){b.host.setTransport(function(req){"
             "return b.hostFetch(req.url,req.method,req.body,req.headers);});return;}}})()");
  }

  // Called from C while the session thread is inside JS. The GIL is not held.
  static const char* TransportTrampoline(void* user_data,
                                         const char* request_json) {
    auto* self = static_cast<Session*>(user_data);
    // The reply must outlive the call, so it lives in a per-session buffer.
    self->transport_reply_.clear();
    {
      nb::gil_scoped_acquire acquire;
      try {
        nb::object request = nb::module_::import_("json").attr("loads")(
            nb::str(request_json));
        nb::object result = self->transport_(request);
        nb::object dumped = nb::module_::import_("json").attr("dumps")(result);
        self->transport_reply_ = nb::cast<std::string>(dumped);
      } catch (const std::exception&) {
        // The error must be cleared while the GIL is still held. Catching
        // outside this scope leaves a pending exception that survives into
        // V8's execution, and the next Python API call then aborts the
        // process. Returning NULL is how the leaf reports failure.
        PyErr_Clear();
        return nullptr;
      }
    }
    return self->transport_reply_.c_str();
  }

  // Delivers a payload into this session, where it runs the onmessage handler.
  void PostMessage(nb::bytes payload) {
    if (handle_ == nullptr) {
      throw std::runtime_error("session is closed");
    }
    char* error = nullptr;
    hv8_status status = HV8_OK;
    const char* data = payload.c_str();
    const size_t size = payload.size();
    {
      nb::gil_scoped_release release;
      status = hv8_session_post_message(handle_,
                                        reinterpret_cast<const uint8_t*>(data),
                                        size, &error);
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      Raise(status, message.c_str());
    }
  }

 private:
  // Called on the session thread with the serialized payload.
  static void OnMessageTrampoline(void* user_data,
                                  const uint8_t* data,
                                  size_t size) {
    auto* self = static_cast<Session*>(user_data);
    if (!self->on_message_.is_valid()) {
      return;
    }
    // The callback runs while the session thread holds no GIL.
    nb::gil_scoped_acquire acquire;
    try {
      // nb::bytes has no (pointer, size) constructor; build the buffer first.
      PyObject* payload =
          PyBytes_FromStringAndSize(reinterpret_cast<const char*>(data),
                                    static_cast<Py_ssize_t>(size));
      if (payload == nullptr) {
        PyErr_Clear();
        return;
      }
      self->on_message_(nb::steal<nb::bytes>(payload));
    } catch (const std::exception&) {
      // A Python-side failure must not unwind into V8.
      PyErr_Clear();
    }
  }

  // Parses the JSON the ABI returns into a native Python object.
  static nb::object DecodeJson(const std::string& text) {
    nb::module_ json = nb::module_::import_("json");
    return json.attr("loads")(text);
  }

  // Values this session handed out. Raw pointers are enough: an entry is removed
  // when its Value releases itself, and Close() walks the rest.
  std::unordered_set<Value*> outstanding_;
  hv8_session* handle_ = nullptr;
  bool worker_ = false;
  nb::object on_message_;
  nb::object transport_;
  // Holds the JSON reply for the duration of the C callback.
  std::string transport_reply_;
};

// Owns the hv8_runtime. Sessions hold no reference back to it, so destroying
// the runtime first is safe: this is the property the C ABI now guarantees.
class Runtime {
 public:
  Runtime(uint32_t heap_limit_mb, uint32_t timeout_ms)
      : heap_limit_mb_(heap_limit_mb), timeout_ms_(timeout_ms) {
    hv8_config config;
    std::memset(&config, 0, sizeof(config));
    config.size = sizeof(config);
    config.version = HV8_ABI_VERSION;
    config.heap_limit_mb = heap_limit_mb;
    config.timeout_ms = timeout_ms;

    char* error = nullptr;
    hv8_runtime* handle = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_runtime_create(&config, &handle, &error);
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      hv8_free(error);
      Raise(status, message.c_str());
    }
    handle_ = handle;
  }

  ~Runtime() { Close(); }

  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  void Close() {
    if (handle_ != nullptr) {
      hv8_runtime_destroy(handle_);
      handle_ = nullptr;
    }
  }

  Session* NewSession(bool worker) {
    if (handle_ == nullptr) {
      throw std::runtime_error("runtime is closed");
    }
    char* error = nullptr;
    hv8_session* session = nullptr;
    hv8_status status = HV8_OK;
    {
      nb::gil_scoped_release release;
      status = hv8_session_create_in(handle_, worker ? HV8_SCOPE_WORKER
                                                     : HV8_SCOPE_WINDOW,
                                     &session, &error);
    }
    if (status != HV8_OK) {
      std::string message = error ? error : "";
      hv8_free(error);
      Raise(status, message.c_str());
    }
    return new Session(session, worker);
  }

  // Convenience for a single, self-contained expression. Each call gets a
  // fresh session, so nothing a script assigns survives into the next call;
  // use new_session() when state has to persist.
  nb::object EvalOnce(const std::string& source) {
    nb::object session =
        nb::cast(NewSession(false), nb::rv_policy::take_ownership);
    return session.attr("eval")(source);
  }

  bool closed() const { return handle_ == nullptr; }
  uint32_t heap_limit_mb() const { return heap_limit_mb_; }
  uint32_t timeout_ms() const { return timeout_ms_; }

 private:
  hv8_runtime* handle_ = nullptr;
  uint32_t heap_limit_mb_ = 0;
  uint32_t timeout_ms_ = 0;
};

// The name a probe and a human both use for a handle's type.
const char* TypeName(hv8_value_type type) {
  switch (type) {
    case HV8_VT_UNDEFINED: return "undefined";
    case HV8_VT_NULL: return "null";
    case HV8_VT_BOOL: return "boolean";
    case HV8_VT_INT: return "int";
    case HV8_VT_DOUBLE: return "double";
    case HV8_VT_STRING: return "string";
    case HV8_VT_ARRAY: return "array";
    case HV8_VT_OBJECT: return "object";
    case HV8_VT_FUNCTION: return "function";
    case HV8_VT_PROMISE: return "promise";
    case HV8_VT_SYMBOL: return "symbol";
    case HV8_VT_DATE: return "date";
    case HV8_VT_ARRAY_BUFFER: return "bytes";
    case HV8_VT_BIGINT: return "bigint";
    case HV8_VT_ERROR: return "error";
  }
  return "undefined";
}

// One live JavaScript value.
//
// Conversion happens on ACCESS, not on creation, which is the difference from a
// JSON round trip: a JS object stays an object, so reading it twice reads the
// same object, and a function stays callable. Primitives are converted
// immediately so that arithmetic works without an unwrap step.
class Value {
 public:
  Value(hv8_value* handle, Session* session)
      : handle_(handle), session_(session) {
    if (session_ != nullptr) session_->Track(this);
  }
  ~Value() { Release(); }

  Value(const Value&) = delete;
  Value& operator=(const Value&) = delete;

  void Release() {
    if (handle_ != nullptr) {
      hv8_value_free(handle_);
      handle_ = nullptr;
      if (session_ != nullptr) session_->Untrack(this);
    }
  }

  // Called by Session::Close during teardown: the C layer has already freed every
  // handle the session owned, so this only drops the pointer. Calling
  // hv8_value_free here would be a double free.
  void Forget() {
    handle_ = nullptr;
    session_ = nullptr;
  }

  // The natural Python value for a SCALAR handle.
  //
  // Containers deliberately do not convert here: turning an object into a dict
  // would throw away identity and make a later mutation invisible. The Python
  // layer decides, and it wraps containers in a live proxy instead.
  nb::object ToPython() const {
    if (handle_ == nullptr) throw std::runtime_error("value is released");
    switch (hv8_value_type_of(handle_)) {
      case HV8_VT_UNDEFINED:
        return nb::none();
      case HV8_VT_NULL:
        return nb::none();
      case HV8_VT_BOOL:
        return nb::bool_(hv8_value_as_bool(handle_) != 0);
      case HV8_VT_INT:
        return nb::int_(hv8_value_as_int(handle_));
      case HV8_VT_DOUBLE:
        return nb::float_(hv8_value_as_double(handle_));
      case HV8_VT_STRING: {
        const char* text = nullptr;
        size_t length = 0;
        if (hv8_value_as_string(handle_, &text, &length) != HV8_OK) {
          throw std::runtime_error("value is not a string");
        }
        // The length is used, not strlen: a JS string may contain U+0000.
        return nb::str(text, static_cast<Py_ssize_t>(length));
      }
      case HV8_VT_DATE:
        return nb::float_(hv8_value_as_date_ms(handle_));
      case HV8_VT_ARRAY_BUFFER: {
        const uint8_t* data = nullptr;
        size_t length = 0;
        if (hv8_value_as_bytes(handle_, &data, &length) != HV8_OK) {
          throw std::runtime_error("value has no bytes");
        }
        // A COPY, because the borrowed view dies with the handle and a Python
        // caller reasonably expects bytes to outlive it.
        return nb::bytes(reinterpret_cast<const char*>(data), length);
      }
      case HV8_VT_ERROR: {
        const char* message = nullptr;
        const char* name = nullptr;
        size_t length = 0;
        if (hv8_value_as_error(handle_, &message, &name, &length) != HV8_OK) {
          throw std::runtime_error("value is not an error");
        }
        return nb::module_::import_("builtins")
            .attr("RuntimeError")(nb::str(message, static_cast<Py_ssize_t>(length)));
      }
      default:
        throw std::runtime_error("value is not a scalar");
    }
  }

  hv8_value* raw() const { return handle_; }
  Session* session() const { return session_; }
  hv8_value_type type() const {
    return handle_ == nullptr ? HV8_VT_UNDEFINED : hv8_value_type_of(handle_);
  }

 private:
  hv8_value* handle_ = nullptr;
  Session* session_ = nullptr;
};

// Defined here because it needs the complete Value type, which is declared after
// Session.
void Session::ForgetOutstandingValues() {
  for (Value* value : outstanding_) {
    value->Forget();
  }
  outstanding_.clear();
}

}  // namespace

NB_MODULE(_hv8, m) {
  m.doc() = "Minimal V8 embedder for browser-environment emulation.";

  m.attr("ABI_VERSION") = HV8_ABI_VERSION;
  m.def("v8_version", []() { return std::string(hv8_v8_version()); },
        "The V8 version string, e.g. '15.3.76.10'.");
  m.attr("VERSION") = hv8_version_string();

  // Crypto helpers and the IDL interface count. These forward to libhv8, which
  // is where BoringSSL and the V8 templates live; the extension only links the
  // C ABI.
  hv8::RegisterExtras(m);

  nb::class_<Runtime>(m, "Runtime",
                      "Owns the V8 runtime. Sessions created from it stay valid "
                      "after it is closed, because they own their own resources.")
      .def(nb::init<uint32_t, uint32_t>(), nb::arg("heap_limit_mb") = 64,
           nb::arg("timeout_ms") = 1000,
           "heap_limit_mb bounds the V8 heap; timeout_ms bounds a single "
           "eval, with 0 disabling the watchdog.")
      .def("new_session", &Runtime::NewSession, nb::arg("worker") = false,
           nb::rv_policy::take_ownership,
           "Creates an isolated JavaScript context. With worker=True the "
           "session runs in a worker scope: no window, no document, no "
           "localStorage, and postMessage/importScripts/close instead.")
      .def("eval_once", &Runtime::EvalOnce, nb::arg("source"),
           "Evaluates a self-contained expression in a fresh session and "
           "returns the result. State does not persist between calls; use "
           "new_session() for that.")
      .def("close", &Runtime::Close, "Releases the runtime.")
      .def_prop_ro("closed", &Runtime::closed)
      .def_prop_ro("heap_limit_mb", &Runtime::heap_limit_mb)
      .def_prop_ro("timeout_ms", &Runtime::timeout_ms)
      .def("__enter__", [](Runtime& self) -> Runtime& { return self; },
           nb::rv_policy::reference)
      .def("__exit__",
           [](Runtime& self, nb::object, nb::object, nb::object) {
             self.Close();
           },
           nb::arg("exc_type").none(), nb::arg("exc").none(),
           nb::arg("tb").none());

  nb::class_<Session>(m, "Session",
                      "One isolate and one context, bound to its own thread.")
      .def("eval", &Session::Eval, nb::arg("source"),
           "Evaluates source and returns the decoded result.")
      .def("eval_value", [](Session& self, const std::string& source) {
             hv8_value* handle = self.EvalValue(source);
             return new Value(handle, &self);
           }, nb::arg("source"), nb::rv_policy::take_ownership,
           "Evaluates source and returns a live handle to the value. Unlike "
           "eval(), an object stays an object: it can be indexed, written to and "
           "passed back into JavaScript, which JSON cannot represent.")
      .def("to_value", [](Session& self, nb::object value) {
             return new Value(self.ToValue(value), &self);
           }, nb::arg("value"), nb::rv_policy::take_ownership,
           "Converts a Python value into a JavaScript handle.")
      .def("get_property", [](Session& self, Value& object, Value& key) {
             return new Value(self.GetProperty(object.raw(), key.raw()), &self);
           }, nb::arg("object"), nb::arg("key"), nb::rv_policy::take_ownership)
      .def("set_property", [](Session& self, Value& object, Value& key,
                              Value& value) {
             return new Value(self.SetProperty(object.raw(), key.raw(),
                                               value.raw()), &self);
           }, nb::arg("object"), nb::arg("key"), nb::arg("value"),
           nb::rv_policy::take_ownership)
      .def("delete_property", [](Session& self, Value& object, Value& key) {
             return new Value(self.DeleteProperty(object.raw(), key.raw()), &self);
           }, nb::arg("object"), nb::arg("key"), nb::rv_policy::take_ownership)
      .def("call_function", [](Session& self, Value& function, nb::object this_value,
                               nb::list args) {
             hv8_value* this_raw = this_value.is_none()
                 ? nullptr
                 : nb::cast<Value*>(this_value)->raw();
             // Handles are extracted here, where Value is complete, rather than
             // inside Session: the class has to be declared before it can be
             // used in a member body, and Value wraps Session.
             std::vector<hv8_value*> raw_args;
             raw_args.reserve(nb::len(args));
             for (nb::handle item : args) {
               raw_args.push_back(nb::cast<Value*>(item)->raw());
             }
             return new Value(
                 self.CallFunction(function.raw(), this_raw, raw_args), &self);
           }, nb::arg("function"), nb::arg("this_value").none(), nb::arg("args"),
           nb::rv_policy::take_ownership)
      .def("own_property_names", [](Session& self, Value& object) {
             return new Value(self.OwnPropertyNames(object.raw()), &self);
           }, nb::arg("object"), nb::rv_policy::take_ownership)
      .def("length_of", [](Session& self, Value& value) {
             return self.LengthOf(value.raw());
           }, nb::arg("value"))
      .def("array_push", [](Session& self, Value& array, Value& value) {
             return self.ArrayPush(array.raw(), value.raw());
           }, nb::arg("array"), nb::arg("value"))
      .def("array_splice", [](Session& self, Value& array, int64_t start,
                              int64_t count) {
             return new Value(self.ArraySplice(array.raw(), start, count), &self);
           }, nb::arg("array"), nb::arg("start"), nb::arg("count"),
           nb::rv_policy::take_ownership)
      .def("await_promise", [](Session& self, Value& promise) {
             return new Value(self.AwaitPromise(promise.raw()), &self);
           }, nb::arg("promise"), nb::rv_policy::take_ownership)
      .def("set_global", [](Session& self, const std::string& name, Value& value) {
             self.SetGlobal(name, value.raw());
           }, nb::arg("name"), nb::arg("value"))
      .def("heap_stats", &Session::HeapStats)
      .def("low_memory_notification", &Session::LowMemoryNotification)
      .def("set_hard_memory_limit", &Session::SetHardMemoryLimit,
           nb::arg("limit_bytes"))
      .def("set_soft_memory_limit", &Session::SetSoftMemoryLimit,
           nb::arg("limit_bytes"))
      .def("hard_memory_limit_reached", &Session::HardMemoryLimitReached)
      .def("soft_memory_limit_reached", &Session::SoftMemoryLimitReached)
      .def("value_count", &Session::ValueCount)
      .def("eval_json", &Session::EvalJson, nb::arg("source"),
           "Evaluates source and returns the raw JSON text.")
      .def("set_transport", &Session::SetTransport, nb::arg("transport").none(),
           "Registers the callable fetch and XMLHttpRequest use for real IO. "
           "It receives {url, method, headers, body} and returns a body, or a "
           "dict with body/status/headers. Pass None to clear. The library "
           "performs no IO on its own; see docs/PLAN.md section 5.")
      .def("set_on_message", &Session::SetOnMessage,
           // nb::object refuses None while casting, so the handler branch for
           // clearing could never run and the documented call raised
           // "incompatible function arguments". An optional object accepts
           // None and the existing is_none() branch does the rest.
           nb::arg("callback").none(),
           "Registers the handler invoked when the script calls postMessage. "
           "It receives the payload as bytes; pass None to clear.")
      .def("post_message", &Session::PostMessage, nb::arg("payload"),
           "Delivers a payload into the session as a message event.")
      .def("add_resource", &Session::AddResource, nb::arg("url"),
           nb::arg("status") = 200, nb::arg("headers_json") = "{}",
           nb::arg("body") = "",
           "Registers an offline response served without any network IO.")
      .def("remove_resource", &Session::RemoveResource, nb::arg("url"))
      .def_prop_ro("resource_count", &Session::ResourceCount)
      .def("inject_profile", &Session::InjectProfile, nb::arg("json"),
           nb::call_guard<nb::gil_scoped_release>(),
           "Applies a fingerprint profile (navigator/screen/canvas/audio).")
      .def("pump_message_loop", &Session::PumpMessageLoop, nb::arg("max_ms") = 50,
           nb::call_guard<nb::gil_scoped_release>(),
           "Drains queued macrotasks and returns how many ran.")
      .def("has_pending_tasks", &Session::HasPendingTasks)
      .def("close", &Session::Close, "Disposes the isolate.")
      .def_prop_ro("closed", &Session::closed)
      .def_prop_ro("worker", &Session::worker)
      .def("__enter__", [](Session& self) -> Session& { return self; },
           nb::rv_policy::reference)
      .def("__exit__", [](Session& self, nb::object, nb::object, nb::object) {
        self.Close();
      });

  nb::class_<Value>(m, "Value",
                    "One live JavaScript value. Reading it converts a scalar; "
                    "an object, array or function stays live until released.")
      .def_prop_ro("type", [](const Value& self) { return TypeName(self.type()); })
      .def("to_python", &Value::ToPython,
           "Converts a scalar handle to the natural Python value.")
      .def_prop_ro("session", &Value::session, nb::rv_policy::reference)
      .def("release", &Value::Release,
           "Releases the handle. Safe to call twice; the destructor also does it.")
      .def("__repr__", [](const Value& self) {
        return std::string("<Value ") + TypeName(self.type()) + ">";
      });
}

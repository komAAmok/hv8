// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// hv8 is a minimal V8 embedder for browser-environment emulation ("补环境").
// This header is the single source of truth for the hv8 C ABI.
//
// Rules:
//   - Every config struct starts with size + version; both are validated.
//   - Out-params are set to NULL on every return path before any failure.
//   - Strings returned by hv8 are UTF-8, malloc'd, and freed with hv8_free().

#ifndef HV8_HV8_H_
#define HV8_HV8_H_

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(HV8_IMPLEMENTATION)
#define HV8_EXPORT __declspec(dllexport)
#else
#define HV8_EXPORT __declspec(dllimport)
#endif
#define HV8_CALL __cdecl
#else
// Chromium compiles with -fvisibility=hidden, so an export must be marked
// explicitly; a version script alone cannot resurrect a hidden symbol.
#define HV8_EXPORT __attribute__((visibility("default")))
#define HV8_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Bump on any change to struct layout or function signatures.
// v2: returned strings are owned by the library (see hv8_free).
// v3: added scopes (window vs worker) and cross-scope messaging.
// v4: added the synchronous host callback used by fetch/XHR.
// v5: added scopes... (see above)
// v6: added value handles and the memory/callback surface. A caller can now
//     hold a live handle to a JS object and read it member by member, call a
//     JS function with handles as arguments, and expose a host callable inside
//     the context, instead of being limited to a JSON round trip on the result
//     of a whole script.
#define HV8_ABI_VERSION 6

typedef struct hv8_runtime hv8_runtime;
typedef struct hv8_session hv8_session;

// Which global scope a session runs in.
//
// A worker has no window, no document and no localStorage, and exposes
// postMessage/importScripts/close instead. Everything shared (navigator,
// crypto, performance) is produced by the same native code as the window
// scope, so the two cannot disagree when a detector cross-checks them.
typedef enum hv8_scope {
  HV8_SCOPE_WINDOW = 0,
  HV8_SCOPE_WORKER = 1,
} hv8_scope;

typedef enum hv8_status {
  HV8_OK = 0,
  HV8_ERROR = 1,
  HV8_TIMEOUT = 2,
  HV8_OUT_OF_MEMORY = 3,
  HV8_INVALID_ARGUMENT = 4,
  HV8_CLOSED = 5,
} hv8_status;

typedef struct hv8_config {
  // Must be sizeof(hv8_config) and HV8_ABI_VERSION respectively.
  size_t size;
  uint32_t version;

  // V8 heap limit per isolate in MiB. 0 selects the default (64).
  uint32_t heap_limit_mb;
  // Wall-clock budget for a single eval in ms. 0 disables the watchdog.
  uint32_t timeout_ms;
  // Reserved: worker threads in the isolate pool. 0 selects the default.
  uint32_t workers;
  // "core" (no ICU/Wasm/net) or "compat". NULL selects "core".
  const char* profile;
} hv8_config;

// Returns HV8_ABI_VERSION. Used by bindings to detect a mismatched library.
HV8_EXPORT uint32_t HV8_CALL hv8_abi_version(void);

// Returns the hv8 version string, e.g. "0.0.0-generated".
HV8_EXPORT const char* HV8_CALL hv8_version_string(void);

// Releases a string returned by hv8. NULL is a no-op.
//
// Since ABI v2 this does NOT free memory. Returned strings live in a buffer
// owned by the calling thread inside libhv8 and stay valid until the next call
// on that thread, so this exists only for source compatibility.
//
// Why: libhv8 links V8's partition_alloc, whose allocator shim interposes
// malloc/free process-wide. When libhv8 is loaded into a host that already has
// a libc (CPython), the allocation and the free can end up in different
// allocators, which aborts the process. Keeping ownership inside the library
// removes that failure mode entirely.
HV8_EXPORT void HV8_CALL hv8_free(char* str);

HV8_EXPORT hv8_status HV8_CALL hv8_runtime_create(const hv8_config* config,
                              hv8_runtime** out_runtime,
                              char** out_error);

// Invalidates every session created from this runtime, then releases it.
HV8_EXPORT void HV8_CALL hv8_runtime_destroy(hv8_runtime* runtime);

HV8_EXPORT hv8_status HV8_CALL hv8_session_create(hv8_runtime* runtime,
                              hv8_session** out_session,
                              char** out_error);

// Same as hv8_session_create but selects the global scope. hv8_session_create
// is equivalent to passing HV8_SCOPE_WINDOW.
HV8_EXPORT hv8_status HV8_CALL hv8_session_create_in(hv8_runtime* runtime,
                                                     hv8_scope scope,
                                                     hv8_session** out_session,
                                                     char** out_error);

// Receives a structured-clone payload produced by postMessage in a session.
//
// |data| is owned by the callee for the duration of the call only. The payload
// is V8's own serialization format, so a receiver in another session decodes it
// with hv8_session_post_message and structured clone semantics are preserved
// (Map, Set, Date, ArrayBuffer, cycles), which JSON would not.
typedef void (*hv8_message_callback)(void* user_data,
                                     const uint8_t* data,
                                     size_t size);

// Installs the callback invoked when the session's script calls postMessage.
// Pass NULL to clear. Not thread-safe: call it before the session is used from
// other threads.
HV8_EXPORT void HV8_CALL hv8_session_set_message_callback(
    hv8_session* session,
    hv8_message_callback callback,
    void* user_data);

// Delivers a payload into the session, where it surfaces as a message event.
// Safe to call from any thread; the payload is copied.
HV8_EXPORT hv8_status HV8_CALL hv8_session_post_message(hv8_session* session,
                                                        const uint8_t* data,
                                                        size_t size,
                                                        char** out_error);

// Performs a host-side request on behalf of a script, synchronously.
//
// This is the path fetch and XMLHttpRequest use for real IO. The library
// deliberately has none of its own: linking a network stack would mean linking
// Chromium's, which AGENTS.md 1.1 forbids. The host supplies the behaviour and
// decides what a request actually does.
//
// |request_json| is a JSON object with url, method, headers and body. The
// callback returns a JSON object with body, status, statusText and headers, or
// NULL to signal failure. The returned string is owned by the callback and is
// read only for the duration of the call.
//
// The call is synchronous, so the callback must not block indefinitely: a
// script waiting on fetch would stall the session thread. An asynchronous
// transport is a larger change and is not implemented yet.
typedef const char* (*hv8_transport_callback)(void* user_data,
                                              const char* request_json);

// Installs the transport. Pass NULL to clear, after which fetch rejects with a
// clear error rather than pretending to succeed.
HV8_EXPORT void HV8_CALL hv8_session_set_transport(hv8_session* session,
                                                   hv8_transport_callback callback,
                                                   void* user_data);


HV8_EXPORT void HV8_CALL hv8_session_destroy(hv8_session* session);

// Evaluates |source| and returns its result as a JSON string in |out_result|.
// A JS exception is reported as HV8_ERROR with the message in |out_error|.
//
// Both strings are owned by libhv8 and are invalidated by the next call on the
// same thread. Callers must copy anything they need to keep.
HV8_EXPORT hv8_status HV8_CALL hv8_session_eval(hv8_session* session,
                            const char* source,
                            char** out_result,
                            char** out_error);

// ---------------------------------------------------------------------------
// Web IDL surface and offline resources.
//
// These live in libhv8 rather than in the Python binding because building V8
// templates requires the V8 C++ API, which the library deliberately does not
// export (only the hv8_* symbols above leave the .so). Keeping the factory
// inside the library is also what keeps the binding thin enough to stay well
// under the size goal.
// ---------------------------------------------------------------------------

// Installs the Web IDL constructors (Document, Element, HTMLDivElement, ...)
// into the session global object. Idempotent: calling twice is a no-op.
//
// Each installed interface carries a brand check, so a prototype method invoked
// with a foreign receiver throws TypeError Illegal invocation, exactly as a
// real implementation does.
HV8_EXPORT hv8_status HV8_CALL hv8_session_install_idl(hv8_session* session,
                                                       char** out_error);

// Count of interfaces the library can install. Lets a binding assert that the
// table it advertises matches the library it loaded.
HV8_EXPORT uint32_t HV8_CALL hv8_idl_interface_count(void);

// Registers an offline response for |url|.
//
// The library performs no network IO. A request that matches resolves locally;
// one that does not falls through to the transport callback registered with
// hv8_session_set_transport, and fails with a clear message when none is set.
// |headers_json| is a JSON object of string to string, or null.
HV8_EXPORT hv8_status HV8_CALL hv8_session_add_resource(hv8_session* session,
                                                        const char* url,
                                                        int32_t status,
                                                        const char* headers_json,
                                                        const char* body,
                                                        char** out_error);

// Removes a previously registered resource. HV8_OK when it existed.
HV8_EXPORT hv8_status HV8_CALL hv8_session_remove_resource(hv8_session* session,
                                                           const char* url);

// Number of registered resources.
HV8_EXPORT uint32_t HV8_CALL hv8_session_resource_count(hv8_session* session);

// Applies a fingerprint profile (navigator, screen, canvas, audio) as JSON.
// Unknown keys are ignored rather than rejected, so a profile written for an
// older build still applies.
HV8_EXPORT hv8_status HV8_CALL hv8_session_inject_profile(hv8_session* session,
                                                          const char* json,
                                                          char** out_error);

// Runs queued macrotasks until the loop is idle or |max_ms| elapses.
// Task count is written through |out_ran| when non-null.
HV8_EXPORT hv8_status HV8_CALL hv8_session_pump_message_loop(hv8_session* session,
                                                             uint32_t max_ms,
                                                             uint32_t* out_ran,
                                                             char** out_error);

// 1 while the session has queued tasks or live timers, else 0.
HV8_EXPORT int32_t HV8_CALL hv8_session_has_pending_tasks(hv8_session* session);

// SHA-256 of |data| as lowercase hex in |out_hex| (library owned).
HV8_EXPORT hv8_status HV8_CALL hv8_sha256_hex(const uint8_t* data,
                                              size_t len,
                                              char** out_hex,
                                              char** out_error);

// AES-GCM encrypt. The 16-byte tag is appended to the ciphertext, matching
// crypto.subtle. |out| receives len + 16 bytes.
HV8_EXPORT hv8_status HV8_CALL hv8_aes_gcm_encrypt(
    const uint8_t* key, size_t key_len, const uint8_t* iv, size_t iv_len,
    const uint8_t* plaintext, size_t len, const uint8_t* aad, size_t aad_len,
    uint8_t** out, size_t* out_len, char** out_error);

// AES-GCM decrypt. Fails rather than returning empty when the tag does not
// authenticate, so forged ciphertext cannot look like a valid empty body.
HV8_EXPORT hv8_status HV8_CALL hv8_aes_gcm_decrypt(
    const uint8_t* key, size_t key_len, const uint8_t* iv, size_t iv_len,
    const uint8_t* ciphertext, size_t len, const uint8_t* aad, size_t aad_len,
    uint8_t** out, size_t* out_len, char** out_error);

// Writes |len| cryptographically random bytes into |out|.
HV8_EXPORT hv8_status HV8_CALL hv8_random_bytes(uint8_t* out, size_t len);

// Compression for CompressionStream / DecompressionStream.
//
// |format| is 0 = deflate (zlib wrapper), 1 = gzip, 2 = deflate-raw.
// |level| is -1 for the default. |out| is malloc'd and owned by the caller;
// free it with hv8_free. Bytes are the observable probe here, so the
// implementation links zlib rather than reimplementing DEFLATE in JS.
HV8_EXPORT hv8_status HV8_CALL hv8_compress(const uint8_t* data, size_t len,
                                            int32_t format, int32_t level,
                                            uint8_t** out, size_t* out_len,
                                            char** out_error);

HV8_EXPORT hv8_status HV8_CALL hv8_decompress(const uint8_t* data, size_t len,
                                              int32_t format,
                                              uint8_t** out, size_t* out_len,
                                              char** out_error);

// HMAC-SHA256. |out| receives 32 bytes.
//
// Exposed separately from sha256 because crypto.subtle.sign("HMAC") needs it and
// the binding must not link BoringSSL: every primitive the JS layer uses comes
// through the C ABI.
HV8_EXPORT hv8_status HV8_CALL hv8_hmac_sha256(const uint8_t* key,
                                              size_t key_len,
                                              const uint8_t* data,
                                              size_t data_len,
                                              uint8_t** out,
                                              size_t* out_len,
                                              char** out_error);

// ---------------------------------------------------------------------------
// Value handles (ABI v6).
//
// A handle is an opaque pointer to one JavaScript value held by ONE session.
// The design follows the same split every embedder binding needs, and the one
// PyMiniRacer settled on:
//
//   * A scalar is read out immediately through hv8_value_* and the handle is
//     released. No V8 object survives, so nothing can leak.
//   * An object, array, function, promise or symbol is held open by the handle
//     and driven through the accessors below. That is what makes
//     obj["k"], fn(...) and arr.push(x) expressible from a host language at
//     all: JSON cannot represent a function, a cycle, or identity.
//
// Lifetime rules, which the binding depends on:
//   * A handle belongs to the session that produced it. Using it with another
//     session fails with HV8_INVALID_ARGUMENT rather than corrupting anything.
//   * Every handle must be released exactly once with hv8_value_free. Until
//     then the value is kept alive, so leaking a handle leaks a JS value.
//   * Destroying the session invalidates every handle from it. The binding
//     must release handles first; hv8 frees the remainder during teardown.
// ---------------------------------------------------------------------------

typedef struct hv8_value hv8_value;

typedef enum hv8_value_type {
  HV8_VT_UNDEFINED = 0,
  HV8_VT_NULL = 1,
  HV8_VT_BOOL = 2,
  HV8_VT_INT = 3,
  HV8_VT_DOUBLE = 4,
  HV8_VT_STRING = 5,
  HV8_VT_ARRAY = 6,
  HV8_VT_OBJECT = 7,
  HV8_VT_FUNCTION = 8,
  HV8_VT_PROMISE = 9,
  HV8_VT_SYMBOL = 10,
  HV8_VT_DATE = 11,
  HV8_VT_ARRAY_BUFFER = 12,
  HV8_VT_BIGINT = 13,
  HV8_VT_ERROR = 14,
} hv8_value_type;

// Evaluates |source| and returns a handle to the completion value.
// On a JS exception the status is HV8_ERROR and no handle is produced.
HV8_EXPORT hv8_status HV8_CALL hv8_session_eval_value(hv8_session* session,
                                                      const char* source,
                                                      hv8_value** out_value,
                                                      char** out_error);

// Releases one handle. NULL is a no-op. Safe to call after the session is
// destroyed: the handle is then simply forgotten.
HV8_EXPORT void HV8_CALL hv8_value_free(hv8_value* value);

HV8_EXPORT hv8_value_type HV8_CALL hv8_value_type_of(const hv8_value* value);

// Scalar readers. Each returns a fallback when the handle is not that type,
// so a caller can probe without a status check; use hv8_value_type_of when the
// distinction matters.
HV8_EXPORT int32_t HV8_CALL hv8_value_as_bool(const hv8_value* value);
HV8_EXPORT int64_t HV8_CALL hv8_value_as_int(const hv8_value* value);
HV8_EXPORT double HV8_CALL hv8_value_as_double(const hv8_value* value);

// UTF-8 text of a string value in |out_text| (library owned, invalidated by
// the next call on this thread). |out_len| may be NULL and receives the byte
// length WITHOUT the terminator, so the caller can tell "a\0b" from "ab".
HV8_EXPORT hv8_status HV8_CALL hv8_value_as_string(const hv8_value* value,
                                                   const char** out_text,
                                                   size_t* out_len);

// Milliseconds since the epoch, for HV8_VT_DATE.
HV8_EXPORT double HV8_CALL hv8_value_as_date_ms(const hv8_value* value);

// Borrowed view of an ArrayBuffer / TypedArray payload. The bytes stay valid
// only while the handle is alive, which is what keeps it cheap: no copy is
// made. |out_data| must be copied by the caller if it must outlive the handle.
HV8_EXPORT hv8_status HV8_CALL hv8_value_as_bytes(const hv8_value* value,
                                                  const uint8_t** out_data,
                                                  size_t* out_len);

// The error's message and name, for HV8_VT_ERROR.
HV8_EXPORT hv8_status HV8_CALL hv8_value_as_error(const hv8_value* value,
                                                  const char** out_message,
                                                  const char** out_name,
                                                  size_t* out_len);

// ---------------------------------------------------------------- objects

// Reads obj[key]. |key| is itself a handle, so a numeric index and a string
// key go through one code path. A missing property yields HV8_VT_UNDEFINED.
HV8_EXPORT hv8_status HV8_CALL hv8_value_get(hv8_session* session,
                                             hv8_value* object,
                                             hv8_value* key,
                                             hv8_value** out_value,
                                             char** out_error);

// obj[key] = value. Returns a handle to the assigned value, which is what a
// host language assignment expression evaluates to.
HV8_EXPORT hv8_status HV8_CALL hv8_value_set(hv8_session* session,
                                             hv8_value* object,
                                             hv8_value* key,
                                             hv8_value* value,
                                             hv8_value** out_value,
                                             char** out_error);

// delete obj[key].
HV8_EXPORT hv8_status HV8_CALL hv8_value_delete(hv8_session* session,
                                                hv8_value* object,
                                                hv8_value* key,
                                                hv8_value** out_value,
                                                char** out_error);

// Own property names, as an HV8_VT_ARRAY of strings. Own only: a for-in walk
// over the prototype chain is a separate question, and conflating them is how
// a binding ends up reporting inherited members as if they were own.
HV8_EXPORT hv8_status HV8_CALL hv8_value_own_property_names(
    hv8_session* session, hv8_value* object, hv8_value** out_value,
    char** out_error);

// A stable hash of the value's identity, so a host language can use a JS
// object as a dictionary key without keeping it alive forever.
HV8_EXPORT hv8_status HV8_CALL hv8_value_identity_hash(hv8_session* session,
                                                       hv8_value* value,
                                                       uint32_t* out_hash,
                                                       char** out_error);

// ---------------------------------------------------------------- arrays

// The array's length, or the string length for a string value.
HV8_EXPORT hv8_status HV8_CALL hv8_value_length(hv8_session* session,
                                                hv8_value* value,
                                                size_t* out_length,
                                                char** out_error);

// arr.push(value), returning the new length.
HV8_EXPORT hv8_status HV8_CALL hv8_value_array_push(hv8_session* session,
                                                    hv8_value* array,
                                                    hv8_value* value,
                                                    size_t* out_length,
                                                    char** out_error);

// Array.prototype.splice(start, delete_count). |out_removed| may be NULL;
// otherwise it receives the removed elements as a new array handle.
HV8_EXPORT hv8_status HV8_CALL hv8_value_array_splice(hv8_session* session,
                                                      hv8_value* array,
                                                      int64_t start,
                                                      int64_t delete_count,
                                                      hv8_value** out_removed,
                                                      char** out_error);

// ---------------------------------------------------------------- calls

// Calls |function| with |argc| handles from |args|. |this_value| may be NULL
// for undefined. A thrown JS exception becomes HV8_ERROR with the message, and
// still leaves the caller's handles valid.
HV8_EXPORT hv8_status HV8_CALL hv8_value_call(hv8_session* session,
                                              hv8_value* function,
                                              hv8_value* this_value,
                                              hv8_value* const* args,
                                              uint32_t argc,
                                              hv8_value** out_value,
                                              char** out_error);

// Awaits a promise and returns its fulfilled value. Rejects with the reason.
// Blocks the calling thread until the promise settles or the session timeout
// fires; the microtask queue is drained on the session thread.
HV8_EXPORT hv8_status HV8_CALL hv8_value_await(hv8_session* session,
                                               hv8_value* promise,
                                               hv8_value** out_value,
                                               char** out_error);

// ---------------------------------------------------------------- scalars in

// Allocates a handle for a host value, so it can be passed to JS. Every one of
// these has a matching hv8_value_free obligation.
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_undefined(hv8_session* session,
                                                       hv8_value** out_value);
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_null(hv8_session* session,
                                                  hv8_value** out_value);
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_bool(hv8_session* session,
                                                  int32_t value,
                                                  hv8_value** out_value);
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_int(hv8_session* session,
                                                 int64_t value,
                                                 hv8_value** out_value);
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_double(hv8_session* session,
                                                    double value,
                                                    hv8_value** out_value);
// |len| is the byte length; pass SIZE_MAX to use strlen.
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_string(hv8_session* session,
                                                    const char* utf8,
                                                    size_t len,
                                                    hv8_value** out_value,
                                                    char** out_error);
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_date(hv8_session* session,
                                                  double epoch_ms,
                                                  hv8_value** out_value);
// Copies |len| bytes into a new ArrayBuffer.
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_bytes(hv8_session* session,
                                                   const uint8_t* data,
                                                   size_t len,
                                                   hv8_value** out_value,
                                                   char** out_error);
// Parses JSON into a value. One call replaces a host-side encoder for the
// container shapes JSON can express.
HV8_EXPORT hv8_status HV8_CALL hv8_value_from_json(hv8_session* session,
                                                   const char* json,
                                                   hv8_value** out_value,
                                                   char** out_error);
// Number of live handles, for leak tests.
HV8_EXPORT size_t HV8_CALL hv8_session_value_count(hv8_session* session);

// Assigns a global on the session's global object. The global object belongs to
// the context, not to a handle, so this is not hv8_value_set: a caller that wants
// to install a value the page reads as a bare name needs an entry point that
// reaches the global directly.
HV8_EXPORT hv8_status HV8_CALL hv8_session_set_global(hv8_session* session,
                                                      const char* name,
                                                      hv8_value* value,
                                                      char** out_error);

// Reads a global as a handle. A name that is not defined yields undefined rather
// than an error, which is what a page sees.
HV8_EXPORT hv8_status HV8_CALL hv8_session_get_global(hv8_session* session,
                                                      const char* name,
                                                      hv8_value** out_value,
                                                      char** out_error);

// ---------------------------------------------------------------- callbacks

// Receives a call from script into the host. |callback_id| is what the host
// passed to hv8_value_new_callback; the host returns its result through
// |out_result|, which starts as undefined and is freed by the caller.
//
// The handler runs on the session thread with the context entered, and a
// non-HV8_OK return is thrown into the script as an exception.
typedef hv8_status (*hv8_host_callback)(void* user_data, uint64_t callback_id,
                                        hv8_value* const* args, uint32_t argc,
                                        hv8_value** out_result,
                                        char** out_error);

// Installs the handler used by every callback object created afterwards.
HV8_EXPORT void HV8_CALL hv8_session_set_host_callback(
    hv8_session* session, hv8_host_callback callback, void* user_data);

// Creates a function value that, when called from script, invokes the installed
// host callback with |callback_id|. This is how a Python callable is exposed to
// the page -- and, per FINGERPRINT.md, such a function must NOT be installed on
// a page-visible prototype, only passed as an argument.
HV8_EXPORT hv8_status HV8_CALL hv8_value_new_callback(hv8_session* session,
                                                      uint64_t callback_id,
                                                      hv8_value** out_value);

// ---------------------------------------------------------------- memory

// V8 version string, e.g. "15.3.34".
HV8_EXPORT const char* HV8_CALL hv8_v8_version(void);

// Heap and process statistics as a JSON object: total_heap_size,
// used_heap_size, heap_size_limit, malloced_memory, external_memory,
// peak_malloced_memory, number_of_native_contexts, total_allocated_bytes.
// Library owned; copy if it must outlive the next call on this thread.
HV8_EXPORT hv8_status HV8_CALL hv8_session_heap_stats(hv8_session* session,
                                                      const char** out_json,
                                                      char** out_error);

// Asks V8 to collect aggressively. Returns HV8_OK even when nothing was freed.
HV8_EXPORT hv8_status HV8_CALL hv8_session_low_memory_notification(
    hv8_session* session, char** out_error);

// Changes the heap ceiling at run time. |limit_bytes| of 0 restores the value
// the isolate was created with. Unlike hv8_config.heap_limit_mb this takes
// bytes and applies without recreating the session.
HV8_EXPORT hv8_status HV8_CALL hv8_session_set_hard_memory_limit(
    hv8_session* session, size_t limit_bytes, char** out_error);

// 1 when the last hard limit that fired was reached during the current or a
// previous call and has not been cleared, else 0.
HV8_EXPORT int32_t HV8_CALL hv8_session_hard_memory_limit_reached(
    hv8_session* session);

// Shapes the collector's aggressiveness without terminating execution.
HV8_EXPORT hv8_status HV8_CALL hv8_session_set_soft_memory_limit(
    hv8_session* session, size_t limit_bytes, char** out_error);

HV8_EXPORT int32_t HV8_CALL hv8_session_soft_memory_limit_reached(
    hv8_session* session);

// A heap snapshot in V8's JSON format, for tooling. Expensive: it walks the
// whole heap, so it is not something a page-triggered path may call.
HV8_EXPORT hv8_status HV8_CALL hv8_session_heap_snapshot(hv8_session* session,
                                                         const char** out_json,
                                                         char** out_error);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // HV8_HV8_H_
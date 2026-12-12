// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license in the LICENSE
// file.
//
// Plumbing shared between hv8.cc (sessions, isolates, the event loop) and
// hv8_value.cc (value handles).
//
// WHY A HEADER INSTEAD OF PUTTING THESE IN hv8.h: hv8.h is the C ABI, and
// everything in it is a promise to every caller on every platform. These are
// implementation details of one library -- a raw v8::Isolate*, the event loop,
// the handle registry -- and they must not appear in an installed header or
// they become part of the contract.
//
// The session struct itself deliberately stays in hv8.cc. A pointer to it is
// opaque to both files, and the accessors below are the whole of what the value
// layer needs, which is what keeps "the isolate is only entered on its own
// thread" true for both.

#ifndef HV8_HV8_INTERNAL_H_
#define HV8_HV8_INTERNAL_H_

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string>

#include "hv8/hv8.h"
#include "v8/include/v8-isolate.h"

namespace hv8 {

class EventLoop;

namespace detail {

// The isolate belonging to |session|. NULL once the session is closed.
v8::Isolate* SessionIsolate(hv8_session* session);

// The session's context as a local. Must be called on the session thread.
//
// NOT isolate->GetCurrentContext(): a task posted to the session thread runs
// outside any Context::Scope, so the isolate has NO current context there and
// entering an empty Local crashes inside Context::Enter. The session's own
// v8::Global is the authority.
v8::Local<v8::Context> SessionContext(hv8_session* session);

// The session's task queue. Used to run work on the session thread.
EventLoop& SessionQueue(hv8_session* session);

// The per-eval budget in ms; 0 disables the watchdog.
uint32_t SessionTimeoutMs(hv8_session* session);

// Arms the session watchdog for one call, and disarms it afterwards. Every entry
// point that runs script must bracket itself with these: the watchdog is a
// per-call budget even though the thread lives with the session, and an entry
// point that forgets is unbounded -- which is what happened to
// hv8_session_eval_value until a script with a 200 ms budget ran forever.
void ArmWatchdog(hv8_session* session);
void DisarmWatchdog(hv8_session* session);
bool WatchdogFired(hv8_session* session);

// The host callback installed by hv8_session_set_host_callback.
hv8_host_callback SessionHostCallback(hv8_session* session, void** user_data);

// True when the calling thread is the session's own thread.
//
// The value layer needs this because a host callback already runs there, and
// posting a task to the queue from inside it and waiting for that same thread is
// an instant deadlock: no error, no stack, just a hang.
bool OnSessionThread(hv8_session* session);

// Handle registry. A session owns the set so teardown can free what a caller
// leaked, and so hv8_session_value_count has something to report.
void SessionTrackValue(hv8_session* session, hv8_value* value);
void SessionUntrackValue(hv8_session* session, hv8_value* value);
size_t SessionValueCount(hv8_session* session);

// Copies the handles out and clears the registry, up to |capacity|. Returns the
// number present, so a caller can size its buffer and can detect a partial copy.
//
// The handles come back as opaque pointers on purpose: this translation unit
// must not need the layout of hv8_value, which belongs to hv8_value.cc. Two
// definitions of that struct is how they drift apart.
size_t DrainValues(hv8_session* session, hv8_value** out, size_t capacity);

// Memory limits. The hard limit arms the termination the eval path reports as
// OutOfMemory; the soft one only biases the collector.
void SetHardMemoryLimit(hv8_session* session, size_t limit_bytes);
bool HardMemoryLimitReached(hv8_session* session);
void SetSoftMemoryLimit(hv8_session* session, size_t limit_bytes);
bool SoftMemoryLimitReached(hv8_session* session);

// Frees every handle still outstanding WITHOUT touching the isolate, because by
// then Dispose() has run. Called from session teardown.
void ForgetValuesForSession(hv8_session* session);

// Shared per-thread string buffer and error writer. Two copies of a
// thread_local would be two buffers, and the second would invalidate the first.
char* DupString(const std::string& s);
void SetError(char** out_error, const std::string& message);

// Runs |task| on the session thread and blocks until it finished. The isolate is
// single-threaded by construction, so every entry point funnels through here.
void RunOnThreadSync(EventLoop& queue, std::function<void()> task);

}  // namespace detail
}  // namespace hv8

#endif  // HV8_HV8_INTERNAL_H_

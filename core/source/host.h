// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// The C++ host layer exists ONLY for what JavaScript cannot express:
//
//   * window === self === globalThis, and window.window === window: the global
//     object referencing itself. No script can arrange that.
//   * LegacyUnforgeable attributes (window, document, location, top, parent):
//     own, non-configurable properties of the global object. A script cannot
//     turn an existing property into a non-configurable one.
//   * document.all: the HTML spec requires typeof === "undefined" while the
//     object stays indexable, which needs V8's engine-level undetectable bit.
//   * Native leaves reading real entropy, time and OS identity.
//
// Everything else -- algorithms, parsing, event dispatch, storage semantics --
// belongs in the JS layer. See docs/HOST.md.

#ifndef HV8_HOST_H_
#define HV8_HOST_H_

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <unordered_set>
#include <vector>

#include "hv8/hv8.h"
#include "v8/include/v8-forward.h"
#include "v8/include/v8-local-handle.h"

namespace hv8 {

// Serialises tasks and timers for one session.
//
// Timers cannot be expressed in JavaScript: they need a real clock and a wait
// that does not spin. This is the smallest thing that provides both, and it is
// what makes setTimeout observable to a detector.
//
// Everything runs on the session thread, so no V8 API is touched from another
// thread. Posting a task from elsewhere only appends to a queue.
class EventLoop {
 public:
  EventLoop();
  ~EventLoop();

  // Queues |task| and wakes the loop. Safe from any thread.
  void Post(std::function<void()> task);

  // Runs until Quit() and the queues are drained. Session thread only.
  void Run();

  // Asks Run() to return once the current work is done. Any thread.
  void Quit();

  // Drops every queued task and timer, releasing the callbacks now.
  //
  // Those callbacks capture v8::Global handles, so destroying them touches the
  // isolate. Callers must run this while the isolate is still alive: doing it
  // after v8::Isolate::Dispose() is the use-after-free that crashed the process
  // whenever a session was closed with a timer still armed.
  void ClearPending();

  // Schedules |callback| after |delay_ms| at nesting depth |nesting|. Returns a
  // handle for ClearTimer. Session thread only, because the callback usually
  // captures V8 handles.
  uint64_t ScheduleTimer(double delay_ms,
                         int nesting,
                         std::function<void()> callback);

  // Schedules |callback| every |period_ms| until cancelled. Repeating is
  // handled here rather than by a self-rescheduling callback, which would need
  // a reference cycle to keep itself alive.
  uint64_t ScheduleRepeating(double period_ms,
                             int nesting,
                             std::function<void()> callback);

  // Cancels a pending timer. Safe to call for an already-fired handle.
  void ClearTimer(uint64_t id);

  // Number of timers not yet cancelled or fired.
  size_t PendingTimers();

  // Runs due timers until none remain or |deadline_ms| passes. Returns the
  // number of callbacks invoked. Session thread only.
  size_t RunUntilIdle(double deadline_ms);

  // Blocks until the earliest pending timer is due, |timeout_ms| elapses, or
  // Quit() is called. Returns true when a timer became due. Session thread only.
  //
  // Callers must not pull a future deadline forward instead: firing a timer
  // before its deadline makes performance.now() disagree with the delay the
  // script asked for, which is one of the cheapest detector checks there is.
  bool WaitForTimer(double timeout_ms);

  // Deadline of the earliest pending timer, or +infinity when none is pending.
  double NextDeadlineMs() const;

  // The nesting level a timer scheduled right now would have. The HTML spec
  // floors nested timeouts at 4ms once this exceeds 5, and detectors measure
  // exactly that.
  int NextNestingLevel() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_nesting_ + 1;
  }

  // Monotonic milliseconds since the loop was created.
  double NowMs() const;

 private:
  struct Timer {
    uint64_t id;
    double deadline_ms;
    // Zero for a one-shot timer; otherwise the period to reschedule with.
    double repeat_ms = 0;
    // The depth this task runs at. It travels with the timer because a counter
    // incremented around callback() would be back to zero by the time the
    // callback schedules its successor, so the 4ms floor would never apply.
    int nesting = 0;
    std::function<void()> callback;
    // Lower is later; the priority queue pops the earliest deadline.
    bool operator>(const Timer& other) const {
      return deadline_ms > other.deadline_ms;
    }
  };

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<std::function<void()>> tasks_;
  std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>> timers_;
  // Every timer id that still exists: queued, or running its own repeating
  // callback. Ids are never reused, so membership is the whole notion of
  // "cancellable" and keeps |cancelled_| from growing without bound.
  std::unordered_set<uint64_t> live_;
  std::unordered_set<uint64_t> cancelled_;
  uint64_t next_id_ = 1;
  bool quit_ = false;
  // Nesting depth of the task currently on the stack, zero between tasks.
  int current_nesting_ = 0;
  double start_ms_ = 0;
  bool started_ = false;
};

}  // namespace hv8

namespace hv8 {

// Creates the context with the host environment already installed.
//
// The context is built here rather than in the caller because window's own
// properties (window, self, document, location, navigator, ...) can only be
// given the right attribute flags through the global object template, which
// must be passed to v8::Context::New. Setting them afterwards produces
// configurable properties, which a detector reads immediately.
//
// |scope| selects the global scope. A worker has no window, no document and no
// localStorage, and exposes postMessage/importScripts/close instead; everything
// shared comes from the same native code, so the two scopes cannot disagree.
// Must be called on the thread that owns the isolate.
v8::Local<v8::Context> CreateHostContext(v8::Isolate* isolate,
                                         hv8_scope scope,
                                         EventLoop* loop);

// Installs the postMessage sink for the context's scope. |callback| receives a
// structured-clone payload and must copy it if it outlives the call.
void SetMessageCallback(v8::Isolate* isolate,
                        hv8_message_callback callback,
                        void* user_data);

// Delivers a structured-clone payload into the context as a message event.
void DeliverMessage(v8::Isolate* isolate, const uint8_t* data, size_t size);

// Installs the synchronous host callback used by fetch and XMLHttpRequest.
void SetTransportCallback(v8::Isolate* isolate,
                          hv8_transport_callback callback, void* user_data);

// Drops per-context host state. Called before the isolate is disposed.
void ReleaseHost(v8::Isolate* isolate);

}  // namespace hv8

#endif  // HV8_HOST_H_

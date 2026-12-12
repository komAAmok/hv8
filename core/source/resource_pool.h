// Copyright 2026 The hv8 Authors
#ifndef HV8_RESOURCE_POOL_H_
#define HV8_RESOURCE_POOL_H_

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "v8.h"

namespace hv8 {

// A response the embedder registered ahead of time.
struct Resource {
  int status = 200;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

// Thread-safe: the GIL is released around JS execution, so a Python thread may
// register a resource while another thread is inside the event loop.
//
// A plain map plus a mutex rather than a concurrent container: the workload is
// "register a handful, look up per request", and a sharded map would add
// allocation cost for no measured benefit at this size.
class ResourcePool {
 public:
  // Out-of-line so the mutex and map are not instantiated in every translation
  // unit that includes this header (chromium-style also requires it).
  ResourcePool();
  ~ResourcePool();
  ResourcePool(const ResourcePool&) = delete;
  ResourcePool& operator=(const ResourcePool&) = delete;

  void Add(const std::string& url, int status,
           const std::vector<std::pair<std::string, std::string>>& headers,
           const std::string& body);
  bool Remove(const std::string& url);
  bool Find(const std::string& url, Resource* out) const;
  void Clear();
  size_t Size() const;

  // Shape handed to bootstrap.js: [{url, status, headers:[[k,v]], body}].
  v8::Local<v8::Value> Snapshot(v8::Isolate* isolate,
                                v8::Local<v8::Context> context);

 private:
  mutable std::mutex mu_;
  std::unordered_map<std::string, Resource> resources_;
};

// ------------------------------------------------------- per-isolate lookup
//
// WHY THE POOL IS RESOLVED FROM THE ISOLATE
// -----------------------------------------
// This used to be one process-global "active pool" pointer, rewritten on every
// session creation. Creating a worker session repointed it at the worker's pool,
// so the *window* session's fetch() started consulting the worker's -- empty --
// pool. Every request then fell through to the transport guard and rejected with
// "no transport is registered". Closing the worker left the global pointing at a
// destroyed pool or at nothing, so the window session never recovered.
//
// It is a worse failure than the interface_factory one it mirrors: that one
// aborted the process on the next createElement, while this one silently
// disables every fetch while resource_count still reports the data is there.
// A per-isolate slot cannot express the bug: the lookup has no shared cell that
// a second session could overwrite.
//
// OWNERSHIP: the ResourcePool is a member of hv8_session and outlives this
// registration, so the slot holds a BORROWED pointer. RegisterPoolForIsolate
// stores it, UnregisterPoolForIsolate clears it, and neither creates nor frees a
// pool. Nothing here may delete through the slot.
//
// Returns nullptr when no pool is registered for |isolate| -- a miss, not a
// crash. Callers must treat nullptr as "resource not found" and fall through to
// the transport, which is what a session with no transport reports as a clear
// error instead of a null dereference.
void RegisterPoolForIsolate(v8::Isolate* isolate, ResourcePool* pool);
ResourcePool* PoolForIsolate(v8::Isolate* isolate);
// Clears the slot. Call before the pool is destroyed (i.e. before Isolate
// disposal), so a late lookup fails closed instead of reading freed memory.
void UnregisterPoolForIsolate(v8::Isolate* isolate);

// Exposed so the host can build a Response from a stored resource. Declared here
// rather than only in the .cc because the host binds it into the context.
v8::Local<v8::Object> MakeResponse(v8::Isolate* isolate,
                                   v8::Local<v8::Context> context,
                                   const Resource& r, const std::string& url);

}  // namespace hv8

#endif  // HV8_RESOURCE_POOL_H_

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

// Exposed so the host can build a Response from a stored resource. Declared here
// rather than only in the .cc because the host binds it into the context.
v8::Local<v8::Object> MakeResponse(v8::Isolate* isolate,
                                   v8::Local<v8::Context> context,
                                   const Resource& r, const std::string& url);

}  // namespace hv8

#endif  // HV8_RESOURCE_POOL_H_

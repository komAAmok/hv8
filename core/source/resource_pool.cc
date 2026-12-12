// Copyright 2026 The hv8 Authors
// Offline resource pool + the fetch/XHR bridge.
//
// The library deliberately performs no network IO. A request either matches a
// resource registered from Python and resolves locally, or it fails with a
// message telling the embedder to register one. Real transport -- TLS
// fingerprints, proxies, cookie jars -- belongs to the Python side, which is the
// only place it can be made to look like the client the target expects.
//
// Emulating a request that never happened is worse than failing: a script that
// gets an empty 200 cannot tell it was lied to, and its failure will surface
// somewhere unrelated later.

#include "resource_pool.h"

#include <algorithm>

#include "interface_factory.h"

namespace hv8 {

namespace {
v8::Local<v8::String> S(v8::Isolate* isolate, const std::string& s) {
  return v8::String::NewFromUtf8(isolate, s.data(), v8::NewStringType::kNormal,
                                 static_cast<int>(s.size()))
      .ToLocalChecked();
}

// A URL is matched after normalising the parts a request may legitimately vary:
// trailing slashes and the fragment. Without this, registering
// "https://x/api" would miss a script fetching "https://x/api#v".
std::string Normalize(const std::string& url) {
  std::string out = url;
  auto hash = out.find('#');
  if (hash != std::string::npos) out.erase(hash);
  while (!out.empty() && out.back() == '/') out.pop_back();
  return out;
}
}  // namespace

namespace {
// See isolate_slots in interface_factory.h: the index is allocated there, not
// chosen here, so a second per-isolate feature cannot take the same slot.
constexpr uint32_t kPoolSlot = isolate_slots::kResourcePool;

// GetData is only DCHECK-ed, so an out-of-range slot would be an out-of-bounds
// read in a release build if V8 ever shrank the array.
bool SlotAvailable(v8::Isolate* isolate) {
  return isolate != nullptr && kPoolSlot < isolate->GetNumberOfDataSlots();
}
}  // namespace

void RegisterPoolForIsolate(v8::Isolate* isolate, ResourcePool* pool) {
  if (!SlotAvailable(isolate)) return;
  isolate->SetData(kPoolSlot, pool);
}

ResourcePool* PoolForIsolate(v8::Isolate* isolate) {
  if (!SlotAvailable(isolate)) return nullptr;
  return static_cast<ResourcePool*>(isolate->GetData(kPoolSlot));
}

void UnregisterPoolForIsolate(v8::Isolate* isolate) {
  if (!SlotAvailable(isolate)) return;
  // Clear before the owner frees it: a lookup reached later in shutdown must see
  // "no pool" and miss, rather than follow a dangling pointer.
  isolate->SetData(kPoolSlot, nullptr);
}

ResourcePool::ResourcePool() = default;
ResourcePool::~ResourcePool() = default;

void ResourcePool::Add(const std::string& url, int status,
                       const std::vector<std::pair<std::string, std::string>>& headers,
                       const std::string& body) {
  Resource r;
  r.status = status;
  r.headers = headers;
  r.body = body;
  std::lock_guard<std::mutex> lock(mu_);
  resources_[Normalize(url)] = std::move(r);
}

void ResourcePool::Clear() {
  std::lock_guard<std::mutex> lock(mu_);
  resources_.clear();
}

bool ResourcePool::Remove(const std::string& url) {
  std::lock_guard<std::mutex> lock(mu_);
  return resources_.erase(Normalize(url)) > 0;
}

bool ResourcePool::Find(const std::string& url, Resource* out) const {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = resources_.find(Normalize(url));
  if (it == resources_.end()) return false;
  if (out != nullptr) *out = it->second;
  return true;
}

size_t ResourcePool::Size() const {
  std::lock_guard<std::mutex> lock(mu_);
  return resources_.size();
}

// Builds a Response-shaped object from a stored resource.
//
// The fields are the ones a script actually reads (ok/status/headers/url), plus
// the body itself. Omitting body is not a missing convenience: bootstrap.js
// builds the Response as new Response(raw.body), so a raw object without one
// makes the whole object the body and every r.text() yields "[object Object]".
// The body is copied here rather than aliased because the pool entry outlives
// the isolate's view of it and may be removed at any time from another thread.
v8::Local<v8::Object> MakeResponse(v8::Isolate* isolate,
                                   v8::Local<v8::Context> context,
                                   const Resource& r, const std::string& url) {
  v8::Local<v8::Object> resp = v8::Object::New(isolate);
  v8::Local<v8::Object> headers = v8::Object::New(isolate);

  for (const auto& kv : r.headers) {
    headers
        ->Set(context, S(isolate, kv.first), S(isolate, kv.second))
        .Check();
  }
  auto set = [&](const char* k, v8::Local<v8::Value> v) {
    resp->Set(context, S(isolate, k), v).Check();
  };
  set("status", v8::Integer::New(isolate, r.status));
  set("ok", v8::Boolean::New(isolate, r.status >= 200 && r.status < 300));
  set("statusText", S(isolate, r.status == 200 ? "OK" : ""));
  set("headers", headers);
  set("url", S(isolate, url));
  set("redirected", v8::False(isolate));
  set("type", S(isolate, "basic"));
  set("bodyUsed", v8::False(isolate));
  // S() passes an explicit length, so this side is binary safe. An embedded NUL
  // is still lost upstream: hv8_session_add_resource takes the body as a plain
  // const char*, so the C ABI truncates at the first zero byte before the value
  // ever reaches the pool. Fixing that needs a length parameter on the ABI.
  set("body", S(isolate, r.body));
  return resp;
}

// Serialises the pool into the shape bootstrap.js expects, so the JS layer can
// do the matching and the Response construction where the DOM classes already
// live. Keeping it in JS avoids a second implementation of Headers/Response in
// C++, which is the same argument the interface table makes.
v8::Local<v8::Value> ResourcePool::Snapshot(v8::Isolate* isolate,
                                            v8::Local<v8::Context> context) {
  std::lock_guard<std::mutex> lock(mu_);
  v8::Local<v8::Array> arr = v8::Array::New(isolate);
  uint32_t i = 0;
  for (const auto& kv : resources_) {
    v8::Local<v8::Object> o = v8::Object::New(isolate);
    o->Set(context, S(isolate, "url"), S(isolate, kv.first)).Check();
    o->Set(context, S(isolate, "status"),
           v8::Integer::New(isolate, kv.second.status)).Check();
    o->Set(context, S(isolate, "body"), S(isolate, kv.second.body)).Check();
    v8::Local<v8::Array> hs = v8::Array::New(isolate);
    uint32_t h = 0;
    for (const auto& hkv : kv.second.headers) {
      v8::Local<v8::Array> pair = v8::Array::New(isolate, 2);
      pair->Set(context, 0, S(isolate, hkv.first)).Check();
      pair->Set(context, 1, S(isolate, hkv.second)).Check();
      hs->Set(context, h, pair).Check();
      ++h;
    }
    o->Set(context, S(isolate, "headers"), hs).Check();
    arr->Set(context, i, o).Check();
    ++i;
  }
  return arr;
}

}  // namespace hv8

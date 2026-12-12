// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef HV8_INTERFACE_FACTORY_H_
#define HV8_INTERFACE_FACTORY_H_

// Builds the Web IDL surface from data instead of from code.
//
// WHY METADATA AND NOT CLASSES
// ----------------------------
// The standard surface is roughly 19 categories: 70+ HTML elements, 50+ SVG
// elements, 25+ CSSRule subclasses, the Event family, and so on. Writing one C++
// class or one hand-rolled registration block per interface would mean thousands
// of lines that all do the same three things (create a FunctionTemplate, attach
// accessors, record a brand). That is both unmaintainable and a lot of machine
// code in the shipped library, which matters because a small artifact is the
// point of the project.
//
// So an interface is a row in a table. One generic walker turns the table into
// FunctionTemplates, installs the prototype chain, and gives every interface the
// same brand check. Adding an interface becomes adding a row.
//
// WHAT THE BRAND CHECK BUYS
// -------------------------
// A probe can tell a real DOM object from a plain object by calling a prototype
// method with a foreign receiver:
//
//     document.createElement.call({})             // must throw TypeError
//     Document.prototype.querySelector.call({})   // must throw TypeError
//
// Chromium enforces this with an internal-slot check. The equivalent here is an
// internal field holding a pointer to the interface's descriptor, so the check
// is "does this receiver carry MY tag", not "does it look vaguely like an
// object". Getting this wrong is one of the cheapest tells available to a
// fingerprinting script, so it is centralised rather than repeated per method.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "v8.h"

namespace hv8 {

// Every object created from an interface template carries exactly one internal
// field: an aligned pointer to the owning InterfaceDesc. Nothing else lives
// there, so a check is a pointer comparison and cannot be spoofed from JS.
constexpr int kBrandFieldIndex = 0;
// Field 0 carries the brand. Field 1 is reserved for the host, which stores
// an element tag name there. A single field was not enough: the host wrote the
// tag into slot 0 and destroyed the brand, so every accessor threw.
constexpr int kInterfaceFieldCount = 2;

enum class PropKind : uint8_t {
  kMethod,      // prototype method; receiver is brand-checked
  kGetter,      // prototype accessor, no setter; receiver is brand-checked
  kValue,       // data property copied onto each instance (constants, ids)
  kAttribute,   // prototype accessor WITH a setter, backed by kStored
};

// Constant results the shared generic callbacks can produce. Most of the stub
// surface returns one of these, which is what keeps the table small.
enum class RetKind : uint8_t {
  kUndefined,
  kNull,
  kThis,
  kEmptyArray,
  kEmptyString,
  kZero,
  kTrue,
  kFalse,
  // Per-instance data written by the host into field 1: the element tag
  // name. A constant would make every element report the same tagName, which
  // is wrong for documentElement (HTML) and body (BODY) and observable.
  kTagName,
  // nodeType 1 = ELEMENT_NODE, the only value these interfaces return.
  kNodeTypeElement,
  // A per-instance attribute: stored in a side table keyed by the object, so
  // `svg.width = 100; svg.width` round-trips while
  // Object.getOwnPropertyNames(svg) stays empty as it is in Chrome. A plain
  // own property would be listed there and would also make the accessor
  // pointless.
  kStored,
};

struct PropertyDesc {
  const char* name;
  PropKind kind;
  const char* value;  // literal result; nullptr means "use |ret|"
  RetKind ret;
  int length;         // declared arity; -1 leaves Function.length unset
};

// One Web interface. Parents are referenced by name so the table needs no manual
// topological ordering; resolution happens at bootstrap and a missing parent is a
// hard error rather than a silently broken chain.
struct InterfaceDesc {
  const char* name;
  const char* parent;  // nullptr for a root interface
  const PropertyDesc* props;
  size_t prop_count;
};

// The registry. Owned by the isolate's bootstrap state rather than a global,
// because two isolates must never share templates.
class InterfaceRegistry {
 public:
  InterfaceRegistry();
  ~InterfaceRegistry();
  InterfaceRegistry(const InterfaceRegistry&) = delete;
  InterfaceRegistry& operator=(const InterfaceRegistry&) = delete;

  // Installs every interface into |context|'s global object as a constructor and
  // wires the prototype chains. Safe to call once per context.
  void Bootstrap(v8::Isolate* isolate, v8::Local<v8::Context> context);

  // Constructor for |name|, or an empty handle when absent.
  v8::Local<v8::Function> Ctor(v8::Isolate* isolate, const char* name);

  // Creates an instance of |name| with the brand field set.
  v8::Local<v8::Object> NewInstance(v8::Isolate* isolate, const char* name);

  // The descriptor when |holder| carries a valid brand, else nullptr.
  static const InterfaceDesc* Brand(v8::Isolate* isolate,
                                    v8::Local<v8::Object> holder);

  // True when |holder|'s brand is |desc| or one of its ancestors, mirroring how
  // a real implementation accepts a subclass instance where a base is expected.
  static bool BrandIsA(v8::Isolate* isolate, v8::Local<v8::Object> holder,
                       const InterfaceDesc* desc);

  const std::vector<InterfaceDesc>& All() const { return descs_; }

 private:
  struct Slot;  // per-interface v8 state, defined in the .cc
  std::vector<InterfaceDesc> descs_;
  std::vector<std::unique_ptr<Slot>> slots_;
};

// ---------------------------------------------------------------- the table
// A flat immutable array plus a count. Not a std::vector: a function-local
// container needs an exit-time destructor, which Chromium's build rejects.
const InterfaceDesc* InterfacesData(size_t* count);
size_t InterfaceCount();

// ------------------------------------------------------- isolate data slots
// V8 gives every isolate a small fixed array of embedder pointers
// (Isolate::SetData / GetData, 4 slots today). hv8 uses it as the per-isolate
// root pointer for state that must never be shared between sessions, and this
// namespace is the only place that hands out the indices: two features each
// picking "a free slot" independently is exactly how one silently overwrites
// the other, and the overwrite only shows up once both are in use.
//
// A shared constant here rather than a dedicated header: this file is where the
// convention started, and a new header would mean editing the GN source list
// for four integers. The rule is one line per feature -- add the constant here,
// never index GetData() with a bare literal.
namespace isolate_slots {
// InterfaceRegistry*; see RegistryForIsolate below.
constexpr uint32_t kInterfaceRegistry = 0;
// ResourcePool*; see PoolForIsolate in resource_pool.h. The pool is owned by
// hv8_session, not by the isolate, so this slot is a BORROWED pointer and
// clearing it must never free anything.
constexpr uint32_t kResourcePool = 1;
// hv8_session*; a BORROWED pointer, read by Hv8NearHeapLimit. That callback runs
// deep inside V8's allocation path, where the context's embedder data is not
// reachable, and it has to record WHY it is terminating so the eval path can
// report OutOfMemory instead of Timeout.
//
// This took slot 2 rather than reusing 0: slot 0 already holds the interface
// registry, and writing a session pointer over it made the very next
// GetData(kInterfaceRegistry) return a session as if it were a registry. The
// bootstrap died with "CanvasRenderingContext2D is not defined" and then a
// SIGTRAP, which is what a plausible-looking slot reuse costs.
constexpr uint32_t kOwningSession = 2;
}  // namespace isolate_slots

// Per-isolate registry storage.
//
// A registry owns v8::Global handles, so it must be destroyed with the isolate
// that created it. The pointer lives in an isolate data slot, which is what
// makes the lookup both lock-free and impossible to confuse with another
// session's registry. There is deliberately no process-global "active" registry:
// the previous design had one, and creating a worker session repointed it, after
// which the window session built elements from another isolate's templates and
// the process died in SetInternalField with "Internal field out of bounds".
InterfaceRegistry* RegistryForIsolate(v8::Isolate* isolate);
// Creates the registry when absent, otherwise returns the existing one.
InterfaceRegistry* CreateRegistryForIsolate(v8::Isolate* isolate);
// Clears the slot, then frees. Call before Isolate::Dispose.
void DestroyRegistryForIsolate(v8::Isolate* isolate);

// Creates an instance of |interface_name| on the current context.
// Returns an empty handle when the interface is unknown. Used by the host
// layer so createElement lands on the real prototype chain. The registry is
// resolved from |isolate|, never from shared state.
v8::Local<v8::Object> IdlNewInstance(v8::Isolate* isolate,
                                   v8::Local<v8::Context> context,
                                   const char* interface_name);

// Name of the interface |holder| was created from, or "" when unbranded.
std::string BrandName(v8::Isolate* isolate, v8::Local<v8::Object> holder);

}  // namespace hv8

#endif  // HV8_INTERFACE_FACTORY_H_

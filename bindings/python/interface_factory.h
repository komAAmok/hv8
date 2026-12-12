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
constexpr int kInterfaceFieldCount = 1;

enum class PropKind : uint8_t {
  kMethod,  // prototype method; receiver is brand-checked
  kGetter,  // prototype accessor, no setter; receiver is brand-checked
  kValue,   // data property copied onto each instance (constants, ids)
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
// Built on first use so there is no static initialisation order dependency.
const std::vector<InterfaceDesc>& Interfaces();

// Name of the interface |holder| was created from, or "" when unbranded.
std::string BrandName(v8::Isolate* isolate, v8::Local<v8::Object> holder);

}  // namespace hv8

#endif  // HV8_INTERFACE_FACTORY_H_

// Copyright 2026 The hv8 Authors
#include "interface_factory.h"

#include <cstdlib>
#include <string_view>

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <span>
#include <string_view>


namespace hv8 {
namespace {

v8::Local<v8::String> S(v8::Isolate* isolate, const char* text) {
  return v8::String::NewFromUtf8(isolate, text, v8::NewStringType::kInternalized)
      .ToLocalChecked();
}

// The brand of an object: the InterfaceDesc whose template created it.
// The internal field is read only AFTER the count is checked. Reading first is
// a hard crash on a foreign object, and a probe passing a plain object as
// receiver is exactly the case this must survive rather than die on.
const InterfaceDesc* BrandOf(v8::Isolate* isolate, v8::Local<v8::Object> obj) {
  if (obj.IsEmpty() || obj->InternalFieldCount() != kInterfaceFieldCount) {
    return nullptr;
  }
  // The field is written as an External. Any other object (one built by the JS
  // layer, or a foreign receiver) has no brand and must not be dereferenced:
  // casting a non-External here crashes rather than returning null.
  v8::Local<v8::Data> field = obj->GetInternalField(kBrandFieldIndex);
  if (field.IsEmpty()) return nullptr;
  v8::Local<v8::Value> as_value = v8::Local<v8::Value>::Cast(field);
  if (!as_value->IsExternal()) return nullptr;
  return static_cast<const InterfaceDesc*>(
      as_value.As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
}

// Walks the parent chain looking for want. A subclass instance must be accepted
// where a base interface is expected, and that chain is the only authority.
// Compares by NAME, not by pointer.
//
// The registry copies the table into its own descs_, so a brand pointer refers to
// an element of that copy while the table used to resolve parents is the static
// one. Comparing addresses would therefore never match, and every brand check
// would throw "Illegal invocation" -- which is exactly what happened, including
// for objects the factory itself created.
bool DescIsA(const InterfaceDesc* desc, const InterfaceDesc* want) {
  if (desc == nullptr || want == nullptr) return false;
  if (std::string_view(desc->name) == want->name) return true;
  size_t count = 0;
  const InterfaceDesc* raw = InterfacesData(&count);
  const std::span<const InterfaceDesc> all(raw, count);
  for (const InterfaceDesc* d = desc; d->parent != nullptr;) {
    const InterfaceDesc* next = nullptr;
    for (const InterfaceDesc& cand : all) {
      if (std::string_view(cand.name) == d->parent) {
        next = &cand;
        break;
      }
    }
    if (next == nullptr) return false;
    if (std::string_view(next->name) == want->name) return true;
    d = next;
  }
  return false;
}

// The wording Chromium uses for a foreign receiver. The exception text is
// itself observable, so it is matched rather than approximated.
void ThrowIllegalInvocation(v8::Isolate* isolate) {
  isolate->ThrowException(
      v8::Exception::TypeError(S(isolate, "Illegal invocation")));
}

// Resolves the receiver for a brand-checked callback: the holder when the brand
// matches, otherwise throws and returns empty.
v8::Local<v8::Object> CheckedReceiver(
    const v8::FunctionCallbackInfo<v8::Value>& info, const InterfaceDesc* self) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Object> obj;
  if (!info.This()->ToObject(isolate->GetCurrentContext()).ToLocal(&obj)) {
    ThrowIllegalInvocation(isolate);
    return v8::Local<v8::Object>();
  }
  const InterfaceDesc* brand = BrandOf(isolate, obj);

  if (brand == nullptr || !DescIsA(brand, self)) {
    ThrowIllegalInvocation(isolate);
    return v8::Local<v8::Object>();
  }
  return obj;
}

v8::Local<v8::Value> Constant(v8::Isolate* isolate, const PropertyDesc& p) {
  switch (p.ret) {
    case RetKind::kNull: return v8::Null(isolate);
    case RetKind::kEmptyArray: return v8::Array::New(isolate, 0);
    case RetKind::kEmptyString: return S(isolate, "");
    case RetKind::kZero: return v8::Number::New(isolate, 0);
    case RetKind::kTrue: return v8::True(isolate);
    case RetKind::kFalse: return v8::False(isolate);
    case RetKind::kThis:
    case RetKind::kUndefined:
    default: return v8::Undefined(isolate);
  }
}

struct CallbackData {
  const InterfaceDesc* desc;
  const PropertyDesc* prop;
};

v8::Local<v8::Value> Apply(v8::Isolate* isolate, const CallbackData* cd,
                           v8::Local<v8::Object> self) {
  if (cd->prop->value != nullptr) return S(isolate, cd->prop->value);
  if (cd->prop->ret == RetKind::kThis) return self;
  // Per-instance data: the host stores the element tag name in field 1.
  if (cd->prop->ret == RetKind::kTagName) {
    if (self->InternalFieldCount() > 1) {
      v8::Local<v8::Data> field = self->GetInternalField(1);
      v8::Local<v8::Value> as_value = v8::Local<v8::Value>::Cast(field);
      if (as_value->IsString()) return as_value;
    }
    return S(isolate, "");
  }
  if (cd->prop->ret == RetKind::kNodeTypeElement) {
    return v8::Integer::New(isolate, 1);
  }
  return Constant(isolate, *cd->prop);
}

v8::Local<v8::External> DataOf(v8::Isolate* isolate, const CallbackData* raw) {
  return v8::External::New(isolate, const_cast<CallbackData*>(raw), v8::kExternalPointerTypeTagDefault);
}

const CallbackData* Unpack(const v8::FunctionCallbackInfo<v8::Value>& info) {
  return static_cast<const CallbackData*>(
      info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
}

}  // namespace

struct InterfaceRegistry::Slot {
  v8::Global<v8::FunctionTemplate> tmpl;
  v8::Global<v8::Function> ctor;
  // Callback payloads are per-isolate and must outlive the templates, so they
  // are owned here rather than leaked.
  std::vector<std::unique_ptr<CallbackData>> data;
};

namespace {
// Where the isolate keeps its own registry.
//
// WHY EMBEDDER DATA AND NOT A PROCESS-GLOBAL POINTER
// -------------------------------------------------
// The factory used to publish the registry through one process-global
// `g_active`, rewritten every time a context was created. Creating a second
// session (a worker) repointed it at the worker's registry, so the *window*
// session's next createElement built its element from a FunctionTemplate owned
// by a DIFFERENT isolate. SetInternalField() then aborted the whole process with
// "Internal field out of bounds" -- fatal, not catchable. Resolving the registry
// from the isolate is the only form that cannot express that bug.
//
// An isolate data slot rather than a map keyed by isolate address:
//  - it needs no lock. AGENTS.md 2 forbids two threads inside one isolate, so a
//    per-isolate slot is race-free by construction, while a shared map would
//    need a mutex on every accessor call;
//  - its lifetime IS the isolate's. An address-keyed map can hand a new isolate
//    the entry left by a disposed one that happened to be allocated at the same
//    address -- a use-after-free, not merely a leak.
//
// Slot 0 is free: hv8 stores host state in the *context's* embedder data, not
// the isolate's. The index itself comes from isolate_slots so that a second
// per-isolate feature cannot pick the same slot by accident; see
// interface_factory.h for the full allocation.
constexpr uint32_t kRegistrySlot = isolate_slots::kInterfaceRegistry;
}  // namespace

InterfaceRegistry* RegistryForIsolate(v8::Isolate* isolate) {
  if (isolate == nullptr) return nullptr;
  // Guard the read: GetData is only DCHECK-ed, so an out-of-range slot would be
  // an out-of-bounds read in a release build if V8 ever shrank the array.
  if (kRegistrySlot >= isolate->GetNumberOfDataSlots()) return nullptr;
  return static_cast<InterfaceRegistry*>(isolate->GetData(kRegistrySlot));
}

InterfaceRegistry* CreateRegistryForIsolate(v8::Isolate* isolate) {
  if (isolate == nullptr) return nullptr;
  // Idempotent: Bootstrap is the only caller and a second context on the same
  // isolate must reuse the registry, whose FunctionTemplates are already owned
  // by that isolate.
  if (InterfaceRegistry* existing = RegistryForIsolate(isolate)) return existing;
  if (kRegistrySlot >= isolate->GetNumberOfDataSlots()) return nullptr;
  auto* registry = new InterfaceRegistry();
  isolate->SetData(kRegistrySlot, registry);
  return registry;
}

void DestroyRegistryForIsolate(v8::Isolate* isolate) {
  if (isolate == nullptr) return;
  InterfaceRegistry* registry = RegistryForIsolate(isolate);
  if (registry == nullptr) return;
  // Clear the slot BEFORE freeing: an accessor reached later in shutdown must
  // see "no registry" and fail closed instead of dereferencing freed memory.
  isolate->SetData(kRegistrySlot, nullptr);
  delete registry;
}

InterfaceRegistry::InterfaceRegistry() {
  size_t count = 0;
  const InterfaceDesc* table = InterfacesData(&count);
  descs_.reserve(count);
  for (size_t i = 0; i < count; ++i) descs_.push_back(table[i]);
  slots_.resize(descs_.size());
  for (auto& s : slots_) s = std::make_unique<Slot>();
}

InterfaceRegistry::~InterfaceRegistry() = default;

// The brand is self-describing: field 0 carries a pointer to the descriptor that
// created the object, so a check needs no registry lookup and cannot be pointed
// at the wrong isolate's templates. That is deliberate -- a brand check that
// had to resolve a registry would have been a second path with the same
// cross-isolate failure mode as IdlNewInstance.
const InterfaceDesc* InterfaceRegistry::Brand(v8::Isolate* isolate,
                                             v8::Local<v8::Object> holder) {
  return BrandOf(isolate, holder);
}

bool InterfaceRegistry::BrandIsA(v8::Isolate* isolate,
                                 v8::Local<v8::Object> holder,
                                 const InterfaceDesc* desc) {
  const InterfaceDesc* brand = BrandOf(isolate, holder);
  return brand != nullptr && DescIsA(brand, desc);
}

v8::Local<v8::Object> IdlNewInstance(v8::Isolate* isolate,
                                   v8::Local<v8::Context> context,
                                   const char* interface_name) {
  (void)context;
  // The registry MUST come from this isolate. Taking it from shared state is
  // what produced the crash: a worker session's bootstrap repointed the global,
  // and the window session then instantiated from a FunctionTemplate whose
  // InstanceTemplate declared another isolate's field count. SetInternalField
  // aborted the process.
  InterfaceRegistry* reg = RegistryForIsolate(isolate);
  if (reg == nullptr) return v8::Local<v8::Object>();
  return reg->NewInstance(isolate, interface_name);
}

// Per-instance attribute storage for kStored / kAttribute members.
//
// A v8::Global map keyed by the object would leak (the key keeps the object
// alive). V8's own Private symbols are the supported way to hang state on an
// object without it being enumerable: a Private property is invisible to
// getOwnPropertyNames, for...in and JSON.stringify.
namespace {
v8::Local<v8::Private> AttrStoreKey(v8::Isolate* isolate) {
  static const char kKey[] = "hv8.attrs";
  return v8::Private::ForApi(
      isolate, v8::String::NewFromUtf8(isolate, kKey).ToLocalChecked());
}

v8::Local<v8::Object> AttrStore(v8::Isolate* isolate,
                                v8::Local<v8::Context> context,
                                v8::Local<v8::Object> self) {
  v8::Local<v8::Private> key = AttrStoreKey(isolate);
  v8::Local<v8::Value> existing;
  if (self->GetPrivate(context, key).ToLocal(&existing) && existing->IsObject()) {
    return existing.As<v8::Object>();
  }
  v8::Local<v8::Object> store = v8::Object::New(isolate);
  self->SetPrivate(context, key, store).Check();
  return store;
}
}  // namespace

std::string BrandName(v8::Isolate* isolate, v8::Local<v8::Object> holder) {
  const InterfaceDesc* d = BrandOf(isolate, holder);
  return d == nullptr ? std::string() : std::string(d->name);
}

void InterfaceRegistry::Bootstrap(v8::Isolate* isolate,
                                  v8::Local<v8::Context> context) {
  v8::HandleScope scope(isolate);
  // CreateHostContext enters a Context::Scope internally and exits it before
  // returning, so at this point the isolate has NO current context. Both
  // FunctionTemplate::GetFunction(context) and Object::Set(context, ...) need
  // one, and without it V8 dereferences a null current-context pointer -- which
  // is a SIGSEGV with no diagnostic, not a catchable error. Measured: the crash
  // happened on the first GetFunction call, while binding "EventTarget".
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Object> global = context->Global();

  // Pass 1: a template per interface. Parents are resolved by name in pass 2,
  // so the table needs no manual ordering.
  for (size_t i = 0; i < descs_.size(); ++i) {
    InterfaceDesc& d = descs_[i];
    CallbackData* ctor_data = new CallbackData{&d, nullptr};
    slots_[i]->data.emplace_back(ctor_data);
    // Brand inside the constructor so every path that creates an instance --
    // `new HTMLDivElement()`, the factory, and anything the host builds -- ends
    // up with the same internal field. Branding only in NewInstance() left
    // constructor-made objects unbranded and every accessor on them threw
    // Illegal invocation, which is trivially observable.
    v8::Local<v8::FunctionTemplate> tmpl = v8::FunctionTemplate::New(
        isolate,
        [](const v8::FunctionCallbackInfo<v8::Value>& info) {
          const CallbackData* cd = Unpack(info);
          v8::Isolate* iso = info.GetIsolate();
          v8::Local<v8::Object> self = info.This();
          if (self->InternalFieldCount() < kInterfaceFieldCount) return;
          self->SetInternalField(
              kBrandFieldIndex, v8::External::New(iso,
                                   const_cast<InterfaceDesc*>(cd->desc),
                                   v8::kExternalPointerTypeTagDefault));
          // A behaviour hook. A table row can express a shape but not a state
          // machine, so the L1 layer registers a per-interface initialiser and
          // the native constructor calls it with the raw arguments. The
          // constructor itself stays native, so Function.prototype.toString
          // still renders [native code] -- which is the whole reason the
          // stream classes are table rows rather than JS functions.
          v8::Local<v8::Context> ctx = iso->GetCurrentContext();
          if (ctx.IsEmpty()) return;
          // A Private, not a global name: getOwnPropertyNames(window) must not
          // list it, and a string-keyed property always would.
          static const char kHooksKey[] = "hv8.ctorHooks";
          v8::Local<v8::Private> hooks_key = v8::Private::ForApi(
              iso, v8::String::NewFromUtf8(iso, kHooksKey).ToLocalChecked());
          v8::Local<v8::Value> registry;
          if (!ctx->Global()
                  ->GetPrivate(ctx, hooks_key)
                  .ToLocal(&registry) ||
              !registry->IsObject()) {
            return;
          }
          v8::Local<v8::Value> hook;
          if (!registry.As<v8::Object>()
                  ->Get(ctx, S(iso, cd->desc->name))
                  .ToLocal(&hook) ||
              !hook->IsFunction()) {
            return;
          }
          v8::Local<v8::Value> argv[4];
          int argc = 0;
          argv[argc++] = self;
          for (int i = 0; i < info.Length() && argc < 4; ++i) {
            argv[argc++] = info[i];
          }
          v8::TryCatch guard(iso);
          v8::Local<v8::Value> ignored;
          (void)hook.As<v8::Function>()
              ->Call(ctx, self, argc, argv)
              .ToLocal(&ignored);
        },
        DataOf(isolate, ctor_data));
    tmpl->SetClassName(S(isolate, d.name));
    // One internal field: the brand. Without it every brand check would have
    // to fail closed and the surface would look nothing like Chromium is.
    tmpl->InstanceTemplate()->SetInternalFieldCount(kInterfaceFieldCount);
    slots_[i]->tmpl.Reset(isolate, tmpl);
  }

  // Pass 2: prototype chain, then members, then the global binding.
  for (size_t i = 0; i < descs_.size(); ++i) {
    InterfaceDesc& d = descs_[i];
    Slot& slot = *slots_[i];
    v8::Local<v8::FunctionTemplate> tmpl = slot.tmpl.Get(isolate);

    if (d.parent != nullptr) {
      for (size_t j = 0; j < descs_.size(); ++j) {
        if (std::string_view(descs_[j].name) == d.parent) {
          // Inheriting the parent template is what makes
          // `created instanceof Element` true, and it is why the table can
          // express the DOM hierarchy instead of flattening it.
          tmpl->Inherit(slots_[j]->tmpl.Get(isolate));
          break;
        }
      }
    }

    v8::Local<v8::ObjectTemplate> proto = tmpl->PrototypeTemplate();
    for (size_t p = 0; p < d.prop_count; ++p) {
      const std::span<const PropertyDesc> props(d.props, d.prop_count);
      const PropertyDesc& prop = props[p];
      slot.data.push_back(std::make_unique<CallbackData>(CallbackData{&d, &prop}));
      const CallbackData* raw = slot.data.back().get();

      if (prop.kind == PropKind::kValue) {
        // A constant written as a decimal integer is a NUMBER, not a string.
        // Measured: typeof Node.ELEMENT_NODE is "number" in Chrome, and the
        // table macros take their values as text, so the conversion happens
        // here rather than in 40 call sites.
        v8::Local<v8::Value> v = Constant(isolate, prop);
        if (prop.value != nullptr) {
          const std::string_view text(prop.value);
          bool numeric = !text.empty();
          bool negative = text.front() == '-';
          for (size_t k = negative ? 1 : 0; k < text.size(); ++k) {
            if (text[k] < '0' || text[k] > '9') { numeric = false; break; }
          }
          v = numeric ? v8::Local<v8::Value>(v8::Integer::New(
                            isolate, std::atoi(prop.value)))
                      : v8::Local<v8::Value>(S(isolate, prop.value));
        }
        // Web IDL constants are NOT own properties of an instance. Measured on
        // Chrome 151:
        //   Object.getOwnPropertyDescriptor(Node, 'ELEMENT_NODE')
        //     -> {value: 1, writable: false, enumerable: true, configurable: false}
        // and the same descriptor answers on Node.prototype, while
        // Object.getOwnPropertyNames(new Node()) is []. Putting them on the
        // InstanceTemplate put a dozen constants on every instance and left the
        // constructor without any, which is exactly backwards.
        const v8::PropertyAttribute kConstant =
            static_cast<v8::PropertyAttribute>(v8::ReadOnly | v8::DontDelete);
        proto->Set(S(isolate, prop.name), v, kConstant);
        tmpl->Set(S(isolate, prop.name), v, kConstant);
      } else if (prop.kind == PropKind::kAttribute) {
        // Getter: the stored value, or the constant default on first read.
        proto->SetAccessorProperty(
            S(isolate, prop.name),
            v8::FunctionTemplate::New(
                isolate,
                [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                  const CallbackData* cd = Unpack(info);
                  v8::Isolate* iso = info.GetIsolate();
                  v8::Local<v8::Context> ctx = iso->GetCurrentContext();
                  v8::Local<v8::Object> self = CheckedReceiver(info, cd->desc);
                  if (self.IsEmpty()) return;
                  v8::Local<v8::Object> store = AttrStore(iso, ctx, self);
                  v8::Local<v8::Value> held;
                  if (store->Get(ctx, S(iso, cd->prop->name)).ToLocal(&held) &&
                      !held->IsUndefined()) {
                    info.GetReturnValue().Set(held);
                    return;
                  }
                  info.GetReturnValue().Set(Apply(iso, cd, self));
                },
                DataOf(isolate, raw)),
            v8::FunctionTemplate::New(
                isolate,
                [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                  const CallbackData* cd = Unpack(info);
                  v8::Isolate* iso = info.GetIsolate();
                  v8::Local<v8::Context> ctx = iso->GetCurrentContext();
                  v8::Local<v8::Object> self = CheckedReceiver(info, cd->desc);
                  if (self.IsEmpty() || info.Length() < 1) return;
                  AttrStore(iso, ctx, self)
                      ->Set(ctx, S(iso, cd->prop->name), info[0])
                      .Check();
                },
                DataOf(isolate, raw)),
            static_cast<v8::PropertyAttribute>(v8::None));
      } else if (prop.kind == PropKind::kGetter) {
        proto->SetAccessorProperty(
            S(isolate, prop.name),
            v8::FunctionTemplate::New(
                isolate,
                [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                  const CallbackData* cd = Unpack(info);
                  v8::Local<v8::Object> self = CheckedReceiver(info, cd->desc);
                  if (self.IsEmpty()) return;
                  info.GetReturnValue().Set(Apply(info.GetIsolate(), cd, self));
                },
                DataOf(isolate, raw)),
            v8::Local<v8::FunctionTemplate>(),  // no setter: an IDL readonly
            // Measured: an IDL attribute is enumerable and configurable on the
            // prototype (Object.keys(Navigator.prototype) lists 79 names in
            // Chrome). DontEnum here made every one of the 117 IDL prototypes
            // report an empty Object.keys, which is a one-line probe.
            static_cast<v8::PropertyAttribute>(v8::None));
      } else {
        v8::Local<v8::FunctionTemplate> fn = v8::FunctionTemplate::New(
            isolate,
            [](const v8::FunctionCallbackInfo<v8::Value>& info) {
              const CallbackData* cd = Unpack(info);
              v8::Local<v8::Object> self = CheckedReceiver(info, cd->desc);
              if (self.IsEmpty()) return;
              info.GetReturnValue().Set(Apply(info.GetIsolate(), cd, self));
            },
            DataOf(isolate, raw));
        fn->SetClassName(S(isolate, prop.name));
        if (prop.length >= 0) fn->SetLength(prop.length);
        // Inherit the prototype attributes a JS function has, so that
        // name/length/toString look like real builtins.
        proto->Set(S(isolate, prop.name), fn,
                   static_cast<v8::PropertyAttribute>(v8::None));
      }
    }

    // Web IDL interfaces inherit statically as well as by prototype:
    //   Object.getPrototypeOf(Element) === Node
    //   Node.ELEMENT_NODE === 1            (a constant is visible on every
    //                                       descendant constructor)
    //   Node.__proto__ === EventTarget
    // FunctionTemplate::Inherit() only links the instance prototype chain, so
    // the constructor chain is set here. Without it, Node.ELEMENT_NODE is
    // undefined and Element.ELEMENT_NODE with it, which is one probe.
    if (d.parent != nullptr) {
      for (size_t j = 0; j < descs_.size(); ++j) {
        if (std::string_view(descs_[j].name) == d.parent) {
          v8::Local<v8::Function> parent_ctor = slots_[j]->ctor.Get(isolate);
          if (!parent_ctor.IsEmpty()) {
            v8::Local<v8::Function> child =
                tmpl->GetFunction(context).ToLocalChecked();
            (void)child->SetPrototype(context, parent_ctor).FromMaybe(false);
          }
          break;
        }
      }
    }

    v8::Local<v8::Function> ctor = tmpl->GetFunction(context).ToLocalChecked();
    slot.ctor.Reset(isolate, ctor);

    // Do not overwrite a global that already exists.
    //
    // js/bootstrap.js implements URL, Blob, File, FormData and friends with real
    // behaviour. Installing an empty IDL stub over one of them replaces a working
    // class with a shell: URL.prototype.href disappears, Request.url becomes
    // undefined, and fetch() then looks up the wrong URL. That regression was
    // measured, not theorised, so an existing global always wins.
    v8::Local<v8::Value> existing;
    if (global->Get(context, S(isolate, d.name)).ToLocal(&existing) &&
        !existing->IsUndefined()) {
      continue;
    }
    // DontEnum, because Chrome's interface constructors are not enumerable.
    // Set() defaults to enumerable, which put every one of the ~340 names into
    // `for (var k in window)`: measured 344 entries against Chrome's 245, and
    // the difference was exactly the interface table.
    global
        ->DefineOwnProperty(context, S(isolate, d.name), ctor,
                            static_cast<v8::PropertyAttribute>(
                                v8::DontEnum))
        .Check();
  }

  // Pass 3: the constructor [[Prototype]] chain.
  //
  // Web IDL interfaces inherit statically as well as by prototype:
  //   Object.getPrototypeOf(Element) === Node
  //   Node.ELEMENT_NODE === 1            (every descendant constructor sees it)
  //   Object.getPrototypeOf(Node) === EventTarget
  // FunctionTemplate::Inherit() only links the INSTANCE prototype chain, so this
  // has to be set explicitly. It runs as its own pass because the table is not
  // topologically ordered: a child row can be processed before its parent's
  // Function has been materialised, and a lookup at that point finds nothing.
  //
  // A global that js/bootstrap.js already replaced is skipped, for the same
  // reason pass 2 skips it: re-parenting a live class the L1 layer built would
  // detach its members.
  for (size_t i = 0; i < descs_.size(); ++i) {
    const InterfaceDesc& d = descs_[i];
    if (d.parent == nullptr) continue;
    for (size_t j = 0; j < descs_.size(); ++j) {
      if (std::string_view(descs_[j].name) != d.parent) continue;
      v8::Local<v8::Function> child = slots_[i]->ctor.Get(isolate);
      v8::Local<v8::Function> parent = slots_[j]->ctor.Get(isolate);
      if (child.IsEmpty() || parent.IsEmpty()) break;
      v8::Local<v8::Value> live;
      if (global->Get(context, S(isolate, d.name)).ToLocal(&live) &&
          live->IsFunction() && !live.As<v8::Function>()->SameValue(child)) {
        break;
      }
      if (child->GetPrototype() == parent) break;
      (void)child->SetPrototype(context, parent).FromMaybe(false);
      break;
    }
  }
}

v8::Local<v8::Function> InterfaceRegistry::Ctor(v8::Isolate* isolate,
                                                const char* name) {
  for (size_t i = 0; i < descs_.size(); ++i) {
    if (std::string_view(descs_[i].name) == name) {
      return slots_[i]->ctor.Get(isolate);
    }
  }
  return v8::Local<v8::Function>();
}

v8::Local<v8::Object> InterfaceRegistry::NewInstance(v8::Isolate* isolate,
                                                     const char* name) {
  for (size_t i = 0; i < descs_.size(); ++i) {
    if (std::string_view(descs_[i].name) != name) continue;
    // Build from the instance template, not by calling the constructor.
    // Calling the constructor runs the JS-visible function, which is right for
    // `new HTMLDivElement()` but wrong here: this path exists to hand the host a
    // correctly-branded object, and going through InstanceTemplate guarantees the
    // internal field is present even if a script has since replaced the global.
    v8::Local<v8::FunctionTemplate> tmpl = slots_[i]->tmpl.Get(isolate);
    if (tmpl.IsEmpty()) return v8::Local<v8::Object>();
    v8::Local<v8::Object> obj;
    if (!tmpl->InstanceTemplate()
             ->NewInstance(isolate->GetCurrentContext())
             .ToLocal(&obj)) {
      return v8::Local<v8::Object>();
    }
    // Fail closed instead of aborting. SetInternalField on an object whose
    // template declared fewer fields is a FATAL error, not an exception, so a
    // mismatch between the template and the object must never reach it. This is
    // the check whose absence turned a wrong-registry lookup into a process
    // kill; keeping it makes any future routing mistake a null element (which
    // the host already handles) rather than a crash.
    if (obj->InternalFieldCount() < kInterfaceFieldCount) {
      return v8::Local<v8::Object>();
    }
    // The brand is written here rather than in a constructor callback, which
    // is what lets an interface need no per-interface C++ at all.
    obj->SetInternalField(
        kBrandFieldIndex, v8::External::New(isolate, const_cast<InterfaceDesc*>(&descs_[i]),
                             v8::kExternalPointerTypeTagDefault));

    return obj;
  }
  return v8::Local<v8::Object>();
}

}  // namespace hv8

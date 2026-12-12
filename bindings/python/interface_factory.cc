// Copyright 2026 The hv8 Authors
#include "interface_factory.h"

#include <algorithm>
#include <cstring>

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
  return static_cast<const InterfaceDesc*>(
      obj->GetAlignedPointerFromInternalField(0, v8::kEmbedderDataTypeTagDefault));
}

// Walks the parent chain looking for want. A subclass instance must be accepted
// where a base interface is expected, and that chain is the only authority.
bool DescIsA(const InterfaceDesc* desc, const InterfaceDesc* want) {
  const auto& all = Interfaces();
  for (const InterfaceDesc* d = desc; d != nullptr;) {
    if (d == want) return true;
    if (d->parent == nullptr) return false;
    auto it = std::find_if(all.begin(), all.end(), [&](const InterfaceDesc& c) {
      return std::strcmp(c.name, d->parent) == 0;
    });
    d = (it == all.end()) ? nullptr : &*it;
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

InterfaceRegistry::InterfaceRegistry() {
  const auto& table = Interfaces();
  descs_.assign(table.begin(), table.end());
  slots_.resize(descs_.size());
  for (auto& s : slots_) s = std::make_unique<Slot>();
}

InterfaceRegistry::~InterfaceRegistry() = default;

const InterfaceDesc* InterfaceRegistry::Brand(v8::Isolate* isolate,
                                             v8::Local<v8::Object> holder) {
  (void)isolate;
  return BrandOf(isolate, holder);
}

bool InterfaceRegistry::BrandIsA(v8::Isolate* isolate,
                                 v8::Local<v8::Object> holder,
                                 const InterfaceDesc* desc) {
  (void)isolate;
  const InterfaceDesc* brand = BrandOf(isolate, holder);
  return brand != nullptr && DescIsA(brand, desc);
}

std::string BrandName(v8::Isolate* isolate, v8::Local<v8::Object> holder) {
  (void)isolate;
  const InterfaceDesc* d = BrandOf(isolate, holder);
  return d == nullptr ? std::string() : std::string(d->name);
}

void InterfaceRegistry::Bootstrap(v8::Isolate* isolate,
                                  v8::Local<v8::Context> context) {
  v8::HandleScope scope(isolate);
  v8::Local<v8::Object> global = context->Global();

  // Pass 1: a template per interface. Parents are resolved by name in pass 2,
  // so the table needs no manual ordering.
  for (size_t i = 0; i < descs_.size(); ++i) {
    InterfaceDesc& d = descs_[i];
    v8::Local<v8::FunctionTemplate> tmpl = v8::FunctionTemplate::New(isolate);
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
        if (std::strcmp(descs_[j].name, d.parent) == 0) {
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
      const PropertyDesc& prop = d.props[p];
      slot.data.push_back(std::make_unique<CallbackData>(CallbackData{&d, &prop}));
      const CallbackData* raw = slot.data.back().get();

      if (prop.kind == PropKind::kValue) {
        v8::Local<v8::Value> v =
            prop.value ? S(isolate, prop.value) : Constant(isolate, prop);
        tmpl->InstanceTemplate()->Set(S(isolate, prop.name), v);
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
            static_cast<v8::PropertyAttribute>(v8::DontEnum | v8::DontDelete));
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
                   static_cast<v8::PropertyAttribute>(v8::DontEnum));
      }
    }

    v8::Local<v8::Function> ctor = tmpl->GetFunction(context).ToLocalChecked();
    global->Set(context, S(isolate, d.name), ctor).Check();
    slot.ctor.Reset(isolate, ctor);
  }
}

v8::Local<v8::Function> InterfaceRegistry::Ctor(v8::Isolate* isolate,
                                                const char* name) {
  for (size_t i = 0; i < descs_.size(); ++i) {
    if (std::strcmp(descs_[i].name, name) == 0) {
      return slots_[i]->ctor.Get(isolate);
    }
  }
  return v8::Local<v8::Function>();
}

v8::Local<v8::Object> InterfaceRegistry::NewInstance(v8::Isolate* isolate,
                                                     const char* name) {
  for (size_t i = 0; i < descs_.size(); ++i) {
    if (std::strcmp(descs_[i].name, name) != 0) continue;
    v8::Local<v8::Function> ctor = slots_[i]->ctor.Get(isolate);
    if (ctor.IsEmpty()) return v8::Local<v8::Object>();
    v8::Local<v8::Object> obj;
    if (!ctor->NewInstance(isolate->GetCurrentContext()).ToLocal(&obj)) {
      return v8::Local<v8::Object>();
    }
    // The brand is written here rather than in a constructor callback, which
    // is what lets an interface need no per-interface C++ at all.
    obj->SetAlignedPointerInInternalField(
        0, const_cast<InterfaceDesc*>(&descs_[i]),
        v8::kEmbedderDataTypeTagDefault);
    return obj;
  }
  return v8::Local<v8::Object>();
}

}  // namespace hv8

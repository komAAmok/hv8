// Copyright 2026 The hv8 Authors
#ifndef HV8_EXTRAS_H_
#define HV8_EXTRAS_H_

#include <nanobind/nanobind.h>

namespace hv8 {

// Declared in extras.cc. Kept in a header so module.cpp stays readable.
void RegisterExtras(nanobind::module_& m);

// Thin wrapper so the crypto helpers can be bound as a class.
struct Crypto {
  Crypto() = default;
};

}  // namespace hv8

#endif  // HV8_EXTRAS_H_

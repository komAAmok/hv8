// Copyright 2026 The hv8 Authors
// Incremental surface on top of the existing Runtime/Session binding:
// an offline ResourcePool, profile injection, and the message-loop pump.
//
// Nothing here re-implements what libhv8 already provides. The transport
// callback (Session.set_transport) remains the single path for real IO; a
// ResourcePool is a local cache consulted first, which is why it lives in the
// binding rather than in the core.

#include "extras.h"

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <sstream>

#include "hv8/hv8.h"
#include <stdexcept>

namespace nb = nanobind;

namespace hv8 {

namespace {

// Hex encoding for the Python-facing digest helpers. SubtleCrypto returns an
// ArrayBuffer; exposing hex on the Python side avoids forcing every caller to
// reimplement it.
std::string ToHex(const std::vector<uint8_t>& bytes) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0x0f]);
  }
  return out;
}

}  // namespace

void RegisterExtras(nb::module_& m) {
  // Everything here forwards to libhv8. The binding deliberately does not link
  // V8 or BoringSSL: those symbols are hidden behind the C ABI, so calling them
  // directly would fail at import time with an undefined symbol rather than at
  // build time. See docs/CROSS_COMPILE.md for the measurement.
  m.attr("IDL_INTERFACE_COUNT") = hv8_idl_interface_count();

  // SHA-256 as lowercase hex, matching crypto.subtle.digest("SHA-256").
  m.def("sha256_hex",
        [](const std::string& data) {
          char* hex = nullptr;
          char* err = nullptr;
          hv8_status st = hv8_sha256_hex(
              reinterpret_cast<const uint8_t*>(data.data()), data.size(), &hex,
              &err);
          if (st != HV8_OK) {
            std::string msg = err ? err : "sha256 failed";
            throw std::runtime_error(msg);
          }
          return std::string(hex ? hex : "");
        },
        nb::arg("data"), "SHA-256 as lowercase hex.");

  // Compression for CompressionStream / DecompressionStream. The bytes are the
  // observable probe, so these forward to libhv8's zlib rather than to a JS
  // reimplementation.
  m.def("compress",
        [](const nb::bytes& data, int format, int level) {
          uint8_t* out = nullptr;
          size_t out_len = 0;
          char* err = nullptr;
          hv8_status st = hv8_compress(
              reinterpret_cast<const uint8_t*>(data.c_str()), data.size(),
              format, level, &out, &out_len, &err);
          if (st != HV8_OK) {
            std::string msg = err ? err : "compress failed";
            if (err) hv8_free(err);
            throw std::runtime_error(msg);
          }
          nb::bytes result(reinterpret_cast<const char*>(out), out_len);
          if (out) hv8_free(reinterpret_cast<char*>(out));
          return result;
        },
        nb::arg("data"), nb::arg("format") = 0, nb::arg("level") = -1);

  m.def("decompress",
        [](const nb::bytes& data, int format) {
          uint8_t* out = nullptr;
          size_t out_len = 0;
          char* err = nullptr;
          hv8_status st = hv8_decompress(
              reinterpret_cast<const uint8_t*>(data.c_str()), data.size(),
              format, &out, &out_len, &err);
          if (st != HV8_OK) {
            std::string msg = err ? err : "decompress failed";
            if (err) hv8_free(err);
            throw std::runtime_error(msg);
          }
          nb::bytes result(reinterpret_cast<const char*>(out), out_len);
          if (out) hv8_free(reinterpret_cast<char*>(out));
          return result;
        },
        nb::arg("data"), nb::arg("format") = 0);

  m.def("random_bytes",
        [](size_t n) {
          std::string out(n, '\0');
          if (hv8_random_bytes(reinterpret_cast<uint8_t*>(out.data()), n) !=
              HV8_OK) {
            throw std::runtime_error("random_bytes failed");
          }
          return nb::bytes(out.data(), out.size());
        },
        nb::arg("n"));

  m.def("aes_gcm_encrypt",
        [](const nb::bytes& key, const nb::bytes& iv, const std::string& plain,
           const nb::bytes& aad) {
          uint8_t* out = nullptr;
          size_t out_len = 0;
          char* err = nullptr;
          hv8_status st = hv8_aes_gcm_encrypt(
              reinterpret_cast<const uint8_t*>(key.c_str()), key.size(),
              reinterpret_cast<const uint8_t*>(iv.c_str()), iv.size(),
              reinterpret_cast<const uint8_t*>(plain.data()), plain.size(),
              reinterpret_cast<const uint8_t*>(aad.c_str()), aad.size(), &out,
              &out_len, &err);
          if (st != HV8_OK) {
            throw std::runtime_error(err ? err : "aes_gcm_encrypt failed");
          }
          return nb::bytes(reinterpret_cast<const char*>(out), out_len);
        },
        nb::arg("key"), nb::arg("iv"), nb::arg("plaintext"),
        nb::arg("aad") = nb::bytes("", 0));

  m.def("aes_gcm_decrypt",
        [](const nb::bytes& key, const nb::bytes& iv, const nb::bytes& ct,
           const nb::bytes& aad) {
          uint8_t* out = nullptr;
          size_t out_len = 0;
          char* err = nullptr;
          hv8_status st = hv8_aes_gcm_decrypt(
              reinterpret_cast<const uint8_t*>(key.c_str()), key.size(),
              reinterpret_cast<const uint8_t*>(iv.c_str()), iv.size(),
              reinterpret_cast<const uint8_t*>(ct.c_str()), ct.size(),
              reinterpret_cast<const uint8_t*>(aad.c_str()), aad.size(), &out,
              &out_len, &err);
          if (st != HV8_OK) {
            // An authentication failure is an exception, not empty output, so
            // forged ciphertext cannot be mistaken for a valid empty plaintext.
            throw std::runtime_error(err ? err : "aes_gcm_decrypt failed");
          }
          return nb::bytes(reinterpret_cast<const char*>(out), out_len);
        },
        nb::arg("key"), nb::arg("iv"), nb::arg("ciphertext"),
        nb::arg("aad") = nb::bytes("", 0));
}

}  // namespace hv8
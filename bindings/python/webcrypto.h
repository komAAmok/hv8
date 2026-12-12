// Copyright 2026 The hv8 Authors
#ifndef HV8_WEBCRYPTO_H_
#define HV8_WEBCRYPTO_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hv8 {

bool Sha256(const uint8_t* data, size_t len, std::vector<uint8_t>* out);
bool HmacSha256(const std::vector<uint8_t>& key, const uint8_t* data, size_t len,
                std::vector<uint8_t>* out);
bool RandomBytes(size_t len, std::vector<uint8_t>* out);
bool AesGcmEncrypt(const std::vector<uint8_t>& key,
                   const std::vector<uint8_t>& iv,
                   const uint8_t* plaintext, size_t len,
                   const std::vector<uint8_t>& aad,
                   std::vector<uint8_t>* out);
bool AesGcmDecrypt(const std::vector<uint8_t>& key,
                   const std::vector<uint8_t>& iv,
                   const uint8_t* ciphertext, size_t len,
                   const std::vector<uint8_t>& aad,
                   std::vector<uint8_t>* out);

}  // namespace hv8

#endif  // HV8_WEBCRYPTO_H_

// Copyright 2026 The hv8 Authors
#ifndef HV8_WEBCRYPTO_H_
#define HV8_WEBCRYPTO_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hv8 {

// Hash identifiers, in the order crypto.subtle names them.
//
// One enum rather than a function per algorithm: SHA-1/224/256/384/512 all run
// through the same EVP_Digest path, and spelling that out five times would be
// five chances to differ.
enum class HashAlgorithm {
  kSha1,
  kSha256,
  kSha384,
  kSha512,
};

// Digest of |data| under |algorithm|. Output length follows the algorithm
// (20/32/48/64 bytes), matching what crypto.subtle.digest returns.
bool Digest(HashAlgorithm algorithm, const uint8_t* data, size_t len,
            std::vector<uint8_t>* out);

// HMAC over the same digest set, so HMAC-SHA-384 and friends work too.
bool Hmac(HashAlgorithm algorithm, const std::vector<uint8_t>& key,
          const uint8_t* data, size_t len, std::vector<uint8_t>* out);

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

// Block modes. Unlike GCM these are not authenticated, so no tag is appended and
// the caller must supply an IV of exactly the block size.
enum class BlockCipher {
  kAesCbc,
  kAesCtr,
};

// AES-CBC/CTR with PKCS#7 padding for CBC (WebCrypto default). |out| length
// equals the padded plaintext length for CBC and the exact length for CTR.
bool AesBlockEncrypt(BlockCipher cipher, const std::vector<uint8_t>& key,
                     const std::vector<uint8_t>& iv, const uint8_t* plaintext,
                     size_t len, std::vector<uint8_t>* out);
bool AesBlockDecrypt(BlockCipher cipher, const std::vector<uint8_t>& key,
                     const std::vector<uint8_t>& iv, const uint8_t* ciphertext,
                     size_t len, std::vector<uint8_t>* out);

// Key derivation.
bool Pbkdf2(HashAlgorithm prf, const std::vector<uint8_t>& password,
            const std::vector<uint8_t>& salt, uint32_t iterations,
            size_t out_len, std::vector<uint8_t>* out);

// HKDF (RFC 5869). |info| may be empty; |salt| may be empty, which is the
// spec-defined "no salt" case and not an error.
bool Hkdf(HashAlgorithm algorithm, const std::vector<uint8_t>& ikm,
          const std::vector<uint8_t>& salt, const std::vector<uint8_t>& info,
          size_t out_len, std::vector<uint8_t>* out);

}  // namespace hv8

#endif  // HV8_WEBCRYPTO_H_

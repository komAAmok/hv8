// Copyright 2026 The hv8 Authors
// crypto.subtle backed by BoringSSL.
//
// BoringSSL is used rather than a hand-rolled implementation because SubtleCrypto
// output is directly observable: a wrong SHA-256 or a non-standard AES-GCM tag
// is a fingerprint. The algorithms must match a real browser byte for byte, and
// the only way to be sure is to use the same library Chromium itself ships.
//
// This is a deliberate, reviewed exception to the "V8 targets only" rule in
// AGENTS.md 1.1; see the note added there.

#include "webcrypto.h"

#include <openssl/aes.h>
#include <openssl/digest.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <cstring>

namespace hv8 {
namespace {

constexpr size_t kSha256Len = 32;
constexpr size_t kGcmTagLen = 16;
constexpr size_t kGcmIvLen = 12;

}  // namespace

bool Sha256(const uint8_t* data, size_t len, std::vector<uint8_t>* out) {
  out->resize(kSha256Len);
  unsigned int written = 0;
  if (EVP_Digest(data, len, out->data(), &written, EVP_sha256(), nullptr) != 1) {
    out->clear();
    return false;
  }
  out->resize(written);
  return written == kSha256Len;
}

bool HmacSha256(const std::vector<uint8_t>& key, const uint8_t* data, size_t len,
                std::vector<uint8_t>* out) {
  out->resize(kSha256Len);
  unsigned int written = 0;
  if (HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data, len,
           out->data(), &written) == nullptr) {
    out->clear();
    return false;
  }
  out->resize(written);
  return true;
}

bool RandomBytes(size_t len, std::vector<uint8_t>* out) {
  out->resize(len);
  if (RAND_bytes(out->data(), static_cast<int>(len)) != 1) {
    out->clear();
    return false;
  }
  return true;
}

// AES-GCM with a 12-byte IV, matching the WebCrypto default. The tag is
// appended to the ciphertext, which is what crypto.subtle returns.
bool AesGcmEncrypt(const std::vector<uint8_t>& key,
                   const std::vector<uint8_t>& iv,
                   const uint8_t* plaintext, size_t len,
                   const std::vector<uint8_t>& aad,
                   std::vector<uint8_t>* out) {
  if (iv.size() != kGcmIvLen) return false;
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (ctx == nullptr) return false;
  bool ok = false;
  const EVP_CIPHER* cipher =
      key.size() == 32 ? EVP_aes_256_gcm()
                       : (key.size() == 16 ? EVP_aes_128_gcm() : nullptr);
  do {
    if (cipher == nullptr) break;
    if (EVP_EncryptInit_ex(ctx, cipher, nullptr, nullptr, nullptr) != 1) break;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                            static_cast<int>(iv.size()), nullptr) != 1) {
      break;
    }
    if (EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), iv.data()) != 1) break;
    int written = 0;
    if (!aad.empty()) {
      if (EVP_EncryptUpdate(ctx, nullptr, &written, aad.data(),
                            static_cast<int>(aad.size())) != 1) {
        break;
      }
    }
    out->resize(len + kGcmTagLen);
    if (EVP_EncryptUpdate(ctx, out->data(), &written, plaintext,
                          static_cast<int>(len)) != 1) {
      break;
    }
    int total = written;
    if (EVP_EncryptFinal_ex(ctx, out->data() + total, &written) != 1) break;
    total += written;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG,
                            static_cast<int>(kGcmTagLen),
                            out->data() + total) != 1) {
      break;
    }
    out->resize(static_cast<size_t>(total) + kGcmTagLen);
    ok = true;
  } while (false);
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) out->clear();
  return ok;
}

bool AesGcmDecrypt(const std::vector<uint8_t>& key,
                   const std::vector<uint8_t>& iv,
                   const uint8_t* ciphertext, size_t len,
                   const std::vector<uint8_t>& aad,
                   std::vector<uint8_t>* out) {
  if (iv.size() != kGcmIvLen || len < kGcmTagLen) return false;
  const size_t body = len - kGcmTagLen;
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (ctx == nullptr) return false;
  bool ok = false;
  const EVP_CIPHER* cipher =
      key.size() == 32 ? EVP_aes_256_gcm()
                       : (key.size() == 16 ? EVP_aes_128_gcm() : nullptr);
  do {
    if (cipher == nullptr) break;
    if (EVP_DecryptInit_ex(ctx, cipher, nullptr, nullptr, nullptr) != 1) break;
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                            static_cast<int>(iv.size()), nullptr) != 1) {
      break;
    }
    if (EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), iv.data()) != 1) break;
    int written = 0;
    if (!aad.empty()) {
      if (EVP_DecryptUpdate(ctx, nullptr, &written, aad.data(),
                            static_cast<int>(aad.size())) != 1) {
        break;
      }
    }
    out->resize(body);
    if (EVP_DecryptUpdate(ctx, out->data(), &written, ciphertext,
                          static_cast<int>(body)) != 1) {
      break;
    }
    int total = written;
    // The tag is set after the body is fed in; doing it earlier fails.
    if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG,
                            static_cast<int>(kGcmTagLen),
                            const_cast<uint8_t*>(ciphertext + body)) != 1) {
      break;
    }
    if (EVP_DecryptFinal_ex(ctx, out->data() + total, &written) != 1) {
      // Authentication failure: return empty rather than partial plaintext, so a
      // caller cannot mistake forged data for a valid result.
      out->clear();
      break;
    }
    total += written;
    out->resize(static_cast<size_t>(total));
    ok = true;
  } while (false);
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) out->clear();
  return ok;
}


namespace {

// Maps a hash enum onto the BoringSSL digest. Centralised so a new algorithm is
// one row rather than a new code path.
const EVP_MD* Md(HashAlgorithm algorithm) {
  switch (algorithm) {
    case HashAlgorithm::kSha1: return EVP_sha1();
    case HashAlgorithm::kSha256: return EVP_sha256();
    case HashAlgorithm::kSha384: return EVP_sha384();
    case HashAlgorithm::kSha512: return EVP_sha512();
  }
  return nullptr;
}

const EVP_CIPHER* BlockCipherFor(BlockCipher cipher, size_t key_len) {
  if (cipher == BlockCipher::kAesCbc) {
    if (key_len == 16) return EVP_aes_128_cbc();
    if (key_len == 24) return EVP_aes_192_cbc();
    if (key_len == 32) return EVP_aes_256_cbc();
    return nullptr;
  }
  if (cipher == BlockCipher::kAesCtr) {
    if (key_len == 16) return EVP_aes_128_ctr();
    if (key_len == 24) return EVP_aes_192_ctr();
    if (key_len == 32) return EVP_aes_256_ctr();
    return nullptr;
  }
  return nullptr;
}

}  // namespace

bool Digest(HashAlgorithm algorithm, const uint8_t* data, size_t len,
            std::vector<uint8_t>* out) {
  const EVP_MD* md = Md(algorithm);
  if (md == nullptr) return false;
  out->resize(static_cast<size_t>(EVP_MD_size(md)));
  unsigned int written = 0;
  if (EVP_Digest(data, len, out->data(), &written, md, nullptr) != 1) {
    out->clear();
    return false;
  }
  out->resize(written);
  return true;
}

bool Hmac(HashAlgorithm algorithm, const std::vector<uint8_t>& key,
          const uint8_t* data, size_t len, std::vector<uint8_t>* out) {
  const EVP_MD* md = Md(algorithm);
  if (md == nullptr) return false;
  out->resize(static_cast<size_t>(EVP_MD_size(md)));
  unsigned int written = 0;
  if (HMAC(md, key.data(), static_cast<int>(key.size()), data, len, out->data(),
           &written) == nullptr) {
    out->clear();
    return false;
  }
  out->resize(written);
  return true;
}

bool AesBlockEncrypt(BlockCipher cipher, const std::vector<uint8_t>& key,
                     const std::vector<uint8_t>& iv, const uint8_t* plaintext,
                     size_t len, std::vector<uint8_t>* out) {
  const EVP_CIPHER* evp = BlockCipherFor(cipher, key.size());
  // CBC needs a 16-byte IV; CTR uses the same width as a counter block.
  if (evp == nullptr || iv.size() != 16) return false;
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (ctx == nullptr) return false;
  bool ok = false;
  do {
    if (EVP_EncryptInit_ex(ctx, evp, nullptr, key.data(), iv.data()) != 1) break;
    // CBC pads to the block size (PKCS#7), so the buffer needs one extra block.
    out->resize(len + 16);
    int written = 0;
    if (EVP_EncryptUpdate(ctx, out->data(), &written, plaintext,
                          static_cast<int>(len)) != 1) {
      break;
    }
    int total = written;
    if (EVP_EncryptFinal_ex(ctx, out->data() + total, &written) != 1) break;
    total += written;
    out->resize(static_cast<size_t>(total));
    ok = true;
  } while (false);
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) out->clear();
  return ok;
}

bool AesBlockDecrypt(BlockCipher cipher, const std::vector<uint8_t>& key,
                     const std::vector<uint8_t>& iv, const uint8_t* ciphertext,
                     size_t len, std::vector<uint8_t>* out) {
  const EVP_CIPHER* evp = BlockCipherFor(cipher, key.size());
  if (evp == nullptr || iv.size() != 16) return false;
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (ctx == nullptr) return false;
  bool ok = false;
  do {
    if (EVP_DecryptInit_ex(ctx, evp, nullptr, key.data(), iv.data()) != 1) break;
    out->resize(len);
    int written = 0;
    if (EVP_DecryptUpdate(ctx, out->data(), &written, ciphertext,
                          static_cast<int>(len)) != 1) {
      break;
    }
    int total = written;
    // A bad padding byte fails here. That must be an error, not partial output:
    // returning a truncated plaintext would look like a valid decrypt.
    if (EVP_DecryptFinal_ex(ctx, out->data() + total, &written) != 1) break;
    total += written;
    out->resize(static_cast<size_t>(total));
    ok = true;
  } while (false);
  EVP_CIPHER_CTX_free(ctx);
  if (!ok) out->clear();
  return ok;
}

bool Pbkdf2(HashAlgorithm prf, const std::vector<uint8_t>& password,
            const std::vector<uint8_t>& salt, uint32_t iterations,
            size_t out_len, std::vector<uint8_t>* out) {
  const EVP_MD* md = Md(prf);
  if (md == nullptr || iterations == 0 || out_len == 0) return false;
  out->resize(out_len);
  if (PKCS5_PBKDF2_HMAC(reinterpret_cast<const char*>(password.data()),
                        static_cast<int>(password.size()), salt.data(),
                        static_cast<int>(salt.size()),
                        static_cast<int>(iterations), md,
                        static_cast<int>(out_len), out->data()) != 1) {
    out->clear();
    return false;
  }
  return true;
}

// HKDF built from HMAC rather than BoringSSL is HKDF().
//
// BoringSSL exports HKDF, but it lives in the EVP provider layer and does not
// survive --gc-sections when only the low-level API is referenced: the symbol
// resolved at link time yet the call returned zero, which is why this is spelled
// out. RFC 5869 defines HKDF as Extract then Expand, both over HMAC, so the
// construction below is the specification, not an approximation.
bool Hkdf(HashAlgorithm algorithm, const std::vector<uint8_t>& ikm,
          const std::vector<uint8_t>& salt, const std::vector<uint8_t>& info,
          size_t out_len, std::vector<uint8_t>* out) {
  const EVP_MD* md = Md(algorithm);
  if (md == nullptr || out_len == 0) return false;
  const size_t hash_len = static_cast<size_t>(EVP_MD_size(md));
  // RFC 5869 caps the output at 255 * HashLen.
  if (out_len > 255 * hash_len) return false;

  // Extract: PRK = HMAC(salt, IKM). An empty salt means a zero-filled one.
  std::vector<uint8_t> effective_salt = salt.empty()
      ? std::vector<uint8_t>(hash_len, 0)
      : salt;
  std::vector<uint8_t> prk;
  if (!Hmac(algorithm, effective_salt, ikm.data(), ikm.size(), &prk)) {
    return false;
  }

  // Expand: T(i) = HMAC(PRK, T(i-1) || info || i).
  out->clear();
  out->reserve(out_len);
  std::vector<uint8_t> previous;
  for (uint8_t counter = 1; out->size() < out_len; ++counter) {
    std::vector<uint8_t> input;
    input.reserve(previous.size() + info.size() + 1);
    input.insert(input.end(), previous.begin(), previous.end());
    input.insert(input.end(), info.begin(), info.end());
    input.push_back(counter);
    std::vector<uint8_t> block;
    if (!Hmac(algorithm, prk, input.data(), input.size(), &block)) {
      out->clear();
      return false;
    }
    previous = block;
    const size_t take = std::min(block.size(), out_len - out->size());
    out->insert(out->end(), block.begin(), block.begin() + take);
  }
  return true;
}
}  // namespace hv8

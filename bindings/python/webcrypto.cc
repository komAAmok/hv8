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

}  // namespace hv8

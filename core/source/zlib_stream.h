// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef HV8_ZLIB_STREAM_H_
#define HV8_ZLIB_STREAM_H_

// Compression for CompressionStream / DecompressionStream.
//
// WHY ZLIB AND NOT JAVASCRIPT
// ---------------------------
// A gzip member is a DEFLATE stream plus a header and a CRC32 trailer, and the
// bytes are a directly observable probe: a page compresses a known string and
// compares against a value Chrome produced. Reimplementing DEFLATE in JS would
// have to match zlib's block splitting, window handling and level mapping
// byte-for-byte to survive that comparison, which is the same argument
// AGENTS.md 1.1 makes for BoringSSL. Linking //third_party/zlib is the smaller
// risk. It is Chromium's own zlib target, not //base, so it does not cross the
// purity boundary.
//
// WHAT THIS IS NOT
// ----------------
// It is not a stream. The JS layer buffers writes and calls this once on
// close(); the ABI would otherwise have to carry a z_stream across calls for a
// case a page almost never exercises.

#include <cstddef>
#include <cstdint>
#include <string>

namespace hv8 {

enum class Format {
  kDeflate,      // zlib wrapper, RFC 1950 (CompressionStream("deflate"))
  kGzip,         // gzip wrapper, RFC 1952
  kDeflateRaw,   // bare DEFLATE, RFC 1951
};

// Compresses |len| bytes at |data|. |level| is -1 for the default.
// |out| is malloc'd and owned by the caller. Returns false and fills
// |out_error| (also malloc'd) on failure.
bool Compress(const uint8_t* data, size_t len, Format format, int level,
              uint8_t** out, size_t* out_len, char** out_error);

bool Decompress(const uint8_t* data, size_t len, Format format,
                uint8_t** out, size_t* out_len, char** out_error);

}  // namespace hv8

#endif  // HV8_ZLIB_STREAM_H_

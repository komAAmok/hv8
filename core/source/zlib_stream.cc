// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "hv8/zlib_stream.h"

#include <cstdlib>
#include <cstring>
#include <vector>

#include "third_party/zlib/zlib.h"

namespace hv8 {
namespace {

// Chrome's CompressionStream defaults, as CompressionStream(format) applies
// them: the "deflate" format is a ZLIB wrapper (RFC 1950), "gzip" is the gzip
// wrapper (RFC 1952), and "deflate-raw" is the bare stream (RFC 1951). The
// window bits select the wrapper, which is why they are not a constant.
int WindowBitsFor(Format format) {
  switch (format) {
    case Format::kDeflate:
      return 15;  // zlib wrapper
    case Format::kGzip:
      return 15 + 16;  // gzip wrapper
    case Format::kDeflateRaw:
      return -15;  // raw
  }
  return 15;
}

// Runs deflate over the whole input in one shot.
//
// One-shot rather than streaming because the JS layer hands over the complete
// chunk: a CompressionStream in a page that writes once and closes is the
// common case, and a streaming API here would add state the ABI has to carry
// across calls for no observable benefit. If a page writes in several chunks
// the JS layer concatenates them before calling this.
bool Deflate(const uint8_t* data, size_t len, Format format, int level,
             std::vector<uint8_t>* out, std::string* error) {
  z_stream stream;
  std::memset(&stream, 0, sizeof(stream));

  // level -1 is Z_DEFAULT_COMPRESSION, which is what CompressionStream uses.
  const int effective_level = (level < 0) ? Z_DEFAULT_COMPRESSION : level;
  int rc = deflateInit2(&stream, effective_level, Z_DEFLATED,
                        WindowBitsFor(format), 8, Z_DEFAULT_STRATEGY);
  if (rc != Z_OK) {
    if (error) *error = "zlib: deflateInit2 failed";
    return false;
  }

  // The output can exceed the input for incompressible data, so grow rather
  // than guessing: deflateBound is an upper bound for the whole buffer.
  const uLong bound = deflateBound(&stream, static_cast<uLong>(len));
  out->resize(bound);

  stream.next_in = const_cast<Bytef*>(data);
  stream.avail_in = static_cast<uInt>(len);
  stream.next_out = out->data();
  stream.avail_out = static_cast<uInt>(out->size());

  rc = deflate(&stream, Z_FINISH);
  if (rc != Z_STREAM_END) {
    deflateEnd(&stream);
    if (error) *error = "zlib: deflate did not finish";
    return false;
  }
  out->resize(stream.total_out);
  deflateEnd(&stream);
  return true;
}

bool Inflate(const uint8_t* data, size_t len, Format format,
             std::vector<uint8_t>* out, std::string* error) {
  z_stream stream;
  std::memset(&stream, 0, sizeof(stream));

  int rc = inflateInit2(&stream, WindowBitsFor(format));
  if (rc != Z_OK) {
    if (error) *error = "zlib: inflateInit2 failed";
    return false;
  }

  stream.next_in = const_cast<Bytef*>(data);
  stream.avail_in = static_cast<uInt>(len);

  // Unknown output size: grow in chunks until the stream ends.
  constexpr size_t kChunk = 64 * 1024;
  out->clear();
  for (;;) {
    const size_t offset = out->size();
    out->resize(offset + kChunk);
    stream.next_out = out->data() + offset;
    stream.avail_out = static_cast<uInt>(kChunk);
    rc = inflate(&stream, Z_NO_FLUSH);
    const size_t produced = kChunk - stream.avail_out;
    out->resize(offset + produced);
    if (rc == Z_STREAM_END) {
      break;
    }
    if (rc == Z_OK) {
      // Output buffer was full; the loop allocates another chunk.
      continue;
    }
    if (rc == Z_BUF_ERROR && produced == 0) {
      // Truncated input: a partial stream is an error, not a short result.
      inflateEnd(&stream);
      if (error) *error = "zlib: input ended before the stream did";
      return false;
    }
    inflateEnd(&stream);
    if (error) {
      *error = std::string("zlib: inflate failed (") +
               (stream.msg ? stream.msg : "no message") + ")";
    }
    return false;
  }
  inflateEnd(&stream);
  return true;
}

}  // namespace

bool Compress(const uint8_t* data, size_t len, Format format, int level,
              uint8_t** out, size_t* out_len, char** out_error) {
  std::vector<uint8_t> result;
  std::string error;
  if (!Deflate(data, len, format, level, &result, &error)) {
    if (out_error) *out_error = strdup(error.c_str());
    return false;
  }
  auto* buffer = static_cast<uint8_t*>(malloc(result.size()));
  if (buffer == nullptr && !result.empty()) {
    if (out_error) *out_error = strdup("out of memory");
    return false;
  }
  if (!result.empty()) std::memcpy(buffer, result.data(), result.size());
  *out = buffer;
  *out_len = result.size();
  return true;
}

bool Decompress(const uint8_t* data, size_t len, Format format,
                uint8_t** out, size_t* out_len, char** out_error) {
  std::vector<uint8_t> result;
  std::string error;
  if (!Inflate(data, len, format, &result, &error)) {
    if (out_error) *out_error = strdup(error.c_str());
    return false;
  }
  auto* buffer = static_cast<uint8_t*>(malloc(result.size()));
  if (buffer == nullptr && !result.empty()) {
    if (out_error) *out_error = strdup("out of memory");
    return false;
  }
  if (!result.empty()) std::memcpy(buffer, result.data(), result.size());
  *out = buffer;
  *out_len = result.size();
  return true;
}

}  // namespace hv8
// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef HV8_RASTER_H_
#define HV8_RASTER_H_

// A real 2D raster surface.
//
// WHY THIS EXISTS
// ---------------
// The previous canvas was a surface stub: getImageData returned transparent
// black no matter what was drawn, and toDataURL emitted a fixed all-zero PNG
// built with a hand-rolled deflate. Every one of those values is a computation
// a page can check, and nothing about them was computed. A stub that answers
// with the right SHAPE and the wrong NUMBERS is worse than an absent API: it
// invites a comparison it always loses.
//
// So the graphics surface is one of the real compute backends (with BoringSSL
// for crypto and zlib for compression): pixels are actually rasterised from the
// path the page built, and the PNG is actually compressed.
//
// WHAT IS IMPLEMENTED
// -------------------
// Straight-alpha RGBA8, source-over / copy / destination-out / lighter.
//   * fillRect / strokeRect / clearRect, analytically antialiased
//   * paths: moveTo lineTo rect arc ellipse closePath, nonzero and evenodd
//   * fill / stroke with round, square and butt caps, miter/round/bevel joins
//   * flat colour and linear/radial gradients
//   * drawImage with scaling, getImageData / putImageData
//   * PNG output through zlib (RFC 1950/1951), the same codec Chrome links
//
// WHAT IS NOT IMPLEMENTED (and therefore absent from the JS surface rather
// than answered with a fake): text layout and glyph rasterisation, image
// decoding, image smoothing, clipping, shadow and filter effects, and every
// WebGL entry point. Each of those needs a font rasteriser or a driver, and a
// wrong answer is more detectable than no member at all.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace hv8 {

// Straight (non-premultiplied) colour, components in 0..1.
struct Rgba {
  double r = 0;
  double g = 0;
  double b = 0;
  double a = 1;
};

enum class FillRule : int { kNonZero = 0, kEvenOdd = 1 };
enum class LineCap : int { kButt = 0, kRound = 1, kSquare = 2 };
enum class LineJoin : int { kMiter = 0, kRound = 1, kBevel = 2 };
enum class BlendOp : int {
  kSourceOver = 0,
  kCopy = 1,
  kDestinationOut = 2,
  kLighter = 3,
};

struct GradientStop {
  double offset;
  double r;
  double g;
  double b;
  double a;
};

// A paint source. Flat colour is the degenerate case: |gradient| false.
struct Paint {
  bool gradient = false;
  int kind = 0;  // 0 linear, 1 radial
  double x0 = 0;
  double y0 = 0;
  double x1 = 0;
  double y1 = 0;
  double r0 = 0;
  double r1 = 0;
  std::vector<GradientStop> stops;
};

// Path command encoding, matching what js/ builds:
//   0 moveTo(x, y)
//   1 lineTo(x, y)
//   2 rect(x, y, w, h)
//   3 close()
//   4 arc(cx, cy, r, start, end, counterclockwise)
//   5 ellipse(cx, cy, rx, ry, rotation, start, end, counterclockwise)
class Raster {
 public:
  Raster(int width, int height);
  ~Raster();
  Raster(const Raster&) = delete;
  Raster& operator=(const Raster&) = delete;

  // Resizing clears the surface, which is what the HTML spec requires for
  // canvas.width = n.
  void Resize(int width, int height);

  int width() const { return width_; }
  int height() const { return height_; }
  int stride() const { return width_ * 4; }
  const uint8_t* pixels() const { return pixels_.data(); }

  void FillRect(double x, double y, double w, double h, const Rgba& colour,
                BlendOp op);
  // clearRect: same rectangle, destination-out, opaque source.
  void ClearRect(double x, double y, double w, double h);

  void FillPath(const double* cmds, size_t count, const Rgba& colour,
                const Paint* paint, FillRule rule, BlendOp op);
  // |paint| is optional: when non-null the stroke is shaded with the gradient
  // instead of the flat colour, which is what strokeStyle accepts.
  void StrokePath(const double* cmds, size_t count, const Rgba& colour,
                  const Paint* paint, double line_width, LineCap cap,
                  LineJoin join, double miter_limit, BlendOp op);

  // Dashed stroke. The pattern is walked along the flattened polyline by arc
  // length, which is the definition of the dash algorithm; accepting a dash
  // array and then drawing a solid line would be a wrong answer, not a
  // simplification.
  void StrokePathDashed(const double* cmds, size_t count, const Rgba& colour,
                        const Paint* paint, double line_width, LineCap cap,
                        LineJoin join, double miter_limit,
                        const double* pattern, size_t pattern_len,
                        double pattern_offset, BlendOp op);

  // The nine-argument form crops the source through |sx|,|sy|,|sw|,|sh|; the
  // five-argument form passes the whole source.
  void DrawImage(const uint8_t* src, int src_w, int src_h, double sx, double sy,
                 double sw, double sh, double dx, double dy, double dw,
                 double dh, BlendOp op);

  // Real hit testing: the path is rasterised around |x|,|y| and the coverage
  // of that single pixel decides. Answering from a bounding box instead would
  // disagree with the pixels a fill produced, which is worse than no method.
  bool PointInPath(const double* cmds, size_t count, double x, double y,
                   FillRule rule) const;
  bool PointInStroke(const double* cmds, size_t count, double x, double y,
                     double line_width, LineCap cap, LineJoin join,
                     double miter_limit, const double* pattern,
                     size_t pattern_len, double pattern_offset) const;

  void GetPixels(int x, int y, int w, int h, uint8_t* out) const;
  void PutPixels(int x, int y, int w, int h, const uint8_t* src, bool blend);
  // Writes |src| straight into the surface with no blending, clipped.
  void Reset(int width, int height);

  // Used by the stroke paths, which build their own edge set. Public because
  // raster.cc's helpers are free functions, not members.
  void BlendCoverage(const std::vector<uint8_t>& coverage, const Rgba& colour,
                     const Paint* paint, BlendOp op);

 private:
  friend struct RasterAccess;
  int width_ = 0;
  int height_ = 0;
  std::vector<uint8_t> pixels_;
};

// PNG encoder: filter 0 per row, zlib deflate, real CRC32 and Adler-32.
bool EncodePng(const uint8_t* rgba, int width, int height,
               std::vector<uint8_t>* out);

}  // namespace hv8

#endif  // HV8_RASTER_H_

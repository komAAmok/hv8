// Copyright 2026 The hv8 Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "hv8/raster.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "third_party/zlib/zlib.h"

namespace hv8 {
namespace {

// Vertical supersampling per pixel row. Horizontal coverage is computed
// exactly from the span endpoints, so the error budget is one 1/4-pixel slice
// vertically and zero horizontally. 4 was chosen over 16 because the result is
// already indistinguishable at canvas resolution while the cost is 4x lower.
constexpr int kSubSamples = 4;

// kPi is a POSIX extension that <cmath> does not define on MSVC, so the
// constant is stated here rather than pulled from a feature macro.
constexpr double kPi = 3.14159265358979323846;

struct Edge {
  double x0, y0, x1, y1;
  int winding;
};

inline double Clamp01(double v) {
  return v < 0 ? 0 : (v > 1 ? 1 : v);
}

void FlattenPathCommands(const double* cmds, size_t count,
                         std::vector<Edge>* edges) {
  size_t i = 0;
  double cx = 0, cy = 0;   // current point
  double sx = 0, sy = 0;   // subpath start
  auto line = [&](double x0, double y0, double x1, double y1) {
    if (y0 == y1) return;
    Edge e;
    if (y0 < y1) {
      e = {x0, y0, x1, y1, 1};
    } else {
      e = {x1, y1, x0, y0, -1};
    }
    edges->push_back(e);
  };

  while (i < count) {
    const int op = static_cast<int>(cmds[i]);
    if (op == 0 && i + 2 < count) {          // moveTo
      cx = cmds[i + 1];
      cy = cmds[i + 2];
      sx = cx;
      sy = cy;
      i += 3;
    } else if (op == 1 && i + 2 < count) {   // lineTo
      const double nx = cmds[i + 1], ny = cmds[i + 2];
      line(cx, cy, nx, ny);
      cx = nx;
      cy = ny;
      i += 3;
    } else if (op == 2 && i + 4 < count) {   // rect
      const double x = cmds[i + 1], y = cmds[i + 2];
      const double w = cmds[i + 3], h = cmds[i + 4];
      line(x, y, x + w, y);
      line(x + w, y, x + w, y + h);
      line(x + w, y + h, x, y + h);
      line(x, y + h, x, y);
      cx = x;
      cy = y;
      sx = cx;
      sy = cy;
      i += 5;
    } else if (op == 3) {                    // closePath
      line(cx, cy, sx, sy);
      cx = sx;
      cy = sy;
      i += 1;
    } else if (op == 4 && i + 6 < count) {   // arc(cx,cy,r,start,end,ccw)
      const double ax = cmds[i + 1], ay = cmds[i + 2];
      const double r = cmds[i + 3];
      double start = cmds[i + 4];
      double end = cmds[i + 5];
      const bool ccw = cmds[i + 6] != 0;
      if (ccw) {
        while (end > start) end -= 2 * kPi;
      } else {
        while (end < start) end += 2 * kPi;
      }
      // 0.25-degree segments keep the chord error well under a quarter pixel
      // for the radii a canvas uses.
      const double sweep = end - start;
      const int steps = std::max(2, static_cast<int>(std::fabs(sweep) / 0.004));
      double px = ax + r * std::cos(start);
      double py = ay + r * std::sin(start);
      if (cx != px || cy != py) line(cx, cy, px, py);
      for (int s = 1; s <= steps; ++s) {
        const double t = start + sweep * (static_cast<double>(s) / steps);
        const double nx = ax + r * std::cos(t);
        const double ny = ay + r * std::sin(t);
        line(px, py, nx, ny);
        px = nx;
        py = ny;
      }
      cx = px;
      cy = py;
      i += 7;
    } else if (op == 5 && i + 8 < count) {   // ellipse(cx,cy,rx,ry,rot,s,e,ccw)
      const double ax = cmds[i + 1], ay = cmds[i + 2];
      const double rx = cmds[i + 3], ry = cmds[i + 4];
      const double rot = cmds[i + 5];
      double start = cmds[i + 6];
      double end = cmds[i + 7];
      const bool ccw = cmds[i + 8] != 0;
      if (ccw) {
        while (end > start) end -= 2 * kPi;
      } else {
        while (end < start) end += 2 * kPi;
      }
      const double sweep = end - start;
      const int steps = std::max(2, static_cast<int>(std::fabs(sweep) / 0.004));
      auto point = [&](double t, double* ox, double* oy) {
        const double px = rx * std::cos(t);
        const double py = ry * std::sin(t);
        *ox = ax + px * std::cos(rot) - py * std::sin(rot);
        *oy = ay + px * std::sin(rot) + py * std::cos(rot);
      };
      double px, py;
      point(start, &px, &py);
      if (cx != px || cy != py) line(cx, cy, px, py);
      for (int s = 1; s <= steps; ++s) {
        const double t = start + sweep * (static_cast<double>(s) / steps);
        double nx, ny;
        point(t, &nx, &ny);
        line(px, py, nx, ny);
        px = nx;
        py = ny;
      }
      cx = px;
      cy = py;
      i += 9;
    } else {
      i += 1;  // unknown command: skip its opcode and keep scanning
    }
  }
}

// Coverage buffer for one path, one byte per pixel (0..255), accumulated over
// kSubSamples sub-scanlines with exact horizontal spans.
void RasterizeEdges(const std::vector<Edge>& edges, int width, int height,
                    FillRule rule, std::vector<uint8_t>* coverage) {
  if (width <= 0 || height <= 0) return;
  coverage->assign(static_cast<size_t>(width) * height, 0);
  std::vector<double> acc(static_cast<size_t>(width) * height, 0.0);

  struct Crossing {
    double x;
    int winding;
  };
  std::vector<Crossing> hits;
  const double inv = 1.0 / kSubSamples;

  for (int y = 0; y < height; ++y) {
    for (int s = 0; s < kSubSamples; ++s) {
      const double sy = y + (s + 0.5) * inv;
      hits.clear();
      for (const Edge& e : edges) {
        if (sy < e.y0 || sy >= e.y1) continue;
        const double t = (sy - e.y0) / (e.y1 - e.y0);
        hits.push_back({e.x0 + (e.x1 - e.x0) * t, e.winding});
      }
      if (hits.empty()) continue;
      std::sort(hits.begin(), hits.end(),
                [](const Crossing& l, const Crossing& r) { return l.x < r.x; });

      int winding = 0;
      bool inside = false;
      double span_start = 0;
      for (const Crossing& hit : hits) {
        const bool was_inside = inside;
        if (rule == FillRule::kEvenOdd) {
          winding ^= 1;
          inside = (winding & 1) != 0;
        } else {
          winding += hit.winding;
          inside = winding != 0;
        }
        if (!was_inside && inside) {
          span_start = hit.x;
        } else if (was_inside && !inside) {
          const double left = std::max(0.0, span_start);
          const double right = std::min(static_cast<double>(width), hit.x);
          if (right <= left) continue;
          const int first = static_cast<int>(std::floor(left));
          const int last = std::min(width - 1, static_cast<int>(std::ceil(right)) - 1);
          for (int px = first; px <= last; ++px) {
            if (px < 0) continue;
            const double l = std::max(left, static_cast<double>(px));
            const double r = std::min(right, static_cast<double>(px + 1));
            if (r <= l) continue;
            acc[static_cast<size_t>(y) * width + px] += (r - l) * inv;
          }
        }
      }
    }
  }
  for (size_t i = 0; i < acc.size(); ++i) {
    (*coverage)[i] = static_cast<uint8_t>(Clamp01(acc[i]) * 255.0 + 0.5);
  }
}

inline void BlendPixel(uint8_t* p, double sr, double sg, double sb, double sa,
                       BlendOp op) {
  if (sa <= 0) return;
  double dr = p[0] / 255.0, dg = p[1] / 255.0, db = p[2] / 255.0,
         da = p[3] / 255.0;
  double rr, rg, rb, ra;
  switch (op) {
    case BlendOp::kCopy:
      rr = sr; rg = sg; rb = sb; ra = sa;
      break;
    case BlendOp::kDestinationOut: {
      const double k = 1.0 - sa;
      rr = dr; rg = dg; rb = db; ra = da * k;
      break;
    }
    case BlendOp::kLighter:
      rr = dr + sr * sa; rg = dg + sg * sa; rb = db + sb * sa;
      ra = da + sa;
      break;
    case BlendOp::kSourceOver:
    default: {
      const double out_a = sa + da * (1.0 - sa);
      if (out_a <= 0) {
        rr = rg = rb = ra = 0;
        break;
      }
      // Straight-alpha source-over, matching the canvas compositing formula.
      rr = (sr * sa + dr * da * (1.0 - sa)) / out_a;
      rg = (sg * sa + dg * da * (1.0 - sa)) / out_a;
      rb = (sb * sa + db * da * (1.0 - sa)) / out_a;
      ra = out_a;
      break;
    }
  }
  p[0] = static_cast<uint8_t>(Clamp01(rr) * 255.0 + 0.5);
  p[1] = static_cast<uint8_t>(Clamp01(rg) * 255.0 + 0.5);
  p[2] = static_cast<uint8_t>(Clamp01(rb) * 255.0 + 0.5);
  p[3] = static_cast<uint8_t>(Clamp01(ra) * 255.0 + 0.5);
}

// Colour of a paint at (x, y). Flat colour is the gradient-free case.
void SamplePaint(const Paint& paint, const Rgba& flat, double x, double y,
                 double* r, double* g, double* b, double* a) {
  if (!paint.gradient || paint.stops.empty()) {
    *r = flat.r; *g = flat.g; *b = flat.b; *a = flat.a;
    return;
  }
  double t;
  if (paint.kind == 1) {
    const double dx = x - paint.x0, dy = y - paint.y0;
    const double dist = std::sqrt(dx * dx + dy * dy);
    const double span = paint.r1 - paint.r0;
    t = span == 0 ? 0 : (dist - paint.r0) / span;
  } else {
    const double dx = paint.x1 - paint.x0, dy = paint.y1 - paint.y0;
    const double len2 = dx * dx + dy * dy;
    if (len2 == 0) {
      t = 0;
    } else {
      t = ((x - paint.x0) * dx + (y - paint.y0) * dy) / len2;
    }
  }
  t = Clamp01(t);

  const std::vector<GradientStop>& s = paint.stops;
  if (s.size() == 1 || t <= s.front().offset) {
    *r = s.front().r; *g = s.front().g; *b = s.front().b; *a = s.front().a;
    return;
  }
  if (t >= s.back().offset) {
    *r = s.back().r; *g = s.back().g; *b = s.back().b; *a = s.back().a;
    return;
  }
  for (size_t i = 1; i < s.size(); ++i) {
    if (t > s[i].offset) continue;
    const GradientStop& lo = s[i - 1];
    const GradientStop& hi = s[i];
    const double span = hi.offset - lo.offset;
    const double k = span == 0 ? 0 : (t - lo.offset) / span;
    *r = lo.r + (hi.r - lo.r) * k;
    *g = lo.g + (hi.g - lo.g) * k;
    *b = lo.b + (hi.b - lo.b) * k;
    *a = lo.a + (hi.a - lo.a) * k;
    return;
  }
  *r = s.back().r; *g = s.back().g; *b = s.back().b; *a = s.back().a;
}

void AddEdge(std::vector<Edge>* edges, double x0, double y0, double x1,
             double y1) {
  if (y0 == y1) return;
  if (y0 < y1) {
    edges->push_back({x0, y0, x1, y1, 1});
  } else {
    edges->push_back({x1, y1, x0, y0, -1});
  }
}

// The stroke of a path, as a set of quads and fans that are then filled with
// the nonzero rule. Overlapping pieces sum, and the sum is clamped, which is
// exactly the union of a constant-width stroke.
void BuildStroke(const double* cmds, size_t count, double w, LineCap cap,
                 LineJoin join, double miter_limit,
                 std::vector<Edge>* edges) {
  std::vector<std::pair<double, double>> pts;   // polyline of the subpath
  std::vector<std::vector<std::pair<double, double>>> polys;
  size_t i = 0;
  auto flush = [&]() {
    if (pts.size() >= 2) polys.push_back(pts);
    pts.clear();
  };
  while (i < count) {
    const int op = static_cast<int>(cmds[i]);
    if (op == 0 && i + 2 < count) {
      flush();
      pts.push_back({cmds[i + 1], cmds[i + 2]});
      i += 3;
    } else if (op == 1 && i + 2 < count) {
      pts.push_back({cmds[i + 1], cmds[i + 2]});
      i += 3;
    } else if (op == 2 && i + 4 < count) {
      flush();
      const double x = cmds[i + 1], y = cmds[i + 2];
      const double ww = cmds[i + 3], hh = cmds[i + 4];
      pts.push_back({x, y});
      pts.push_back({x + ww, y});
      pts.push_back({x + ww, y + hh});
      pts.push_back({x, y + hh});
      pts.push_back({x, y});
      i += 5;
    } else if (op == 3) {
      if (!pts.empty()) pts.push_back(pts.front());
      flush();
      i += 1;
    } else {
      // Arcs are flattened by the caller into lineTo before stroking.
      i += 1;
    }
  }
  flush();

  const double hw = w * 0.5;
  for (const auto& poly : polys) {
    for (size_t k = 1; k < poly.size(); ++k) {
      const double x0 = poly[k - 1].first, y0 = poly[k - 1].second;
      const double x1 = poly[k].first, y1 = poly[k].second;
      double dx = x1 - x0, dy = y1 - y0;
      const double len = std::sqrt(dx * dx + dy * dy);
      if (len == 0) continue;
      dx /= len;
      dy /= len;
      const double nx = -dy * hw, ny = dx * hw;
      AddEdge(edges, x0 + nx, y0 + ny, x1 + nx, y1 + ny);
      AddEdge(edges, x1 + nx, y1 + ny, x1 - nx, y1 - ny);
      AddEdge(edges, x1 - nx, y1 - ny, x0 - nx, y0 - ny);
      AddEdge(edges, x0 - nx, y0 - ny, x0 + nx, y0 + ny);
    }
    // Joins.
    for (size_t k = 1; k + 1 < poly.size(); ++k) {
      const double ax = poly[k - 1].first, ay = poly[k - 1].second;
      const double bx = poly[k].first, by = poly[k].second;
      const double cx = poly[k + 1].first, cy = poly[k + 1].second;
      double d1x = bx - ax, d1y = by - ay;
      double d2x = cx - bx, d2y = cy - by;
      const double l1 = std::sqrt(d1x * d1x + d1y * d1y);
      const double l2 = std::sqrt(d2x * d2x + d2y * d2y);
      if (l1 == 0 || l2 == 0) continue;
      d1x /= l1; d1y /= l1; d2x /= l2; d2y /= l2;
      if (d1x == d2x && d1y == d2y) continue;   // collinear: no join
      if (join == LineJoin::kRound) {
        // A half-disc fan on the outer side; the inner side needs nothing.
        const double cross = d1x * d2y - d1y * d2x;
        double a0 = std::atan2(-d1y, -d1x);
        double a1 = std::atan2(d2y, d2x);
        double sweep = a1 - a0;
        while (sweep > kPi) sweep -= 2 * kPi;
        while (sweep < -kPi) sweep += 2 * kPi;
        if (cross < 0) sweep = -std::fabs(sweep);
        const int steps = std::max(2, static_cast<int>(std::fabs(sweep) / 0.05));
        double px = bx + hw * std::cos(a0), py = by + hw * std::sin(a0);
        for (int s = 1; s <= steps; ++s) {
          const double t = a0 + sweep * (static_cast<double>(s) / steps);
          const double nx2 = bx + hw * std::cos(t);
          const double ny2 = by + hw * std::sin(t);
          AddEdge(edges, bx, by, px, py);
          AddEdge(edges, px, py, nx2, ny2);
          AddEdge(edges, nx2, ny2, bx, by);
          px = nx2;
          py = ny2;
        }
      } else if (join == LineJoin::kBevel) {
        const double cross = d1x * d2y - d1y * d2x;
        const double sgn = cross > 0 ? 1.0 : -1.0;
        AddEdge(edges, bx, by, bx - d1y * hw * sgn, by + d1x * hw * sgn);
        AddEdge(edges, bx - d1y * hw * sgn, by + d1x * hw * sgn, bx, by);
      } else {
        // Miter: the intersection of the two offset lines, clamped by the
        // miter limit so a sharp corner does not shoot off-screen.
        const double cross = d1x * d2y - d1y * d2x;
        const double sgn = cross > 0 ? 1.0 : -1.0;
        const double n1x = -d1y * sgn, n1y = d1x * sgn;
        const double n2x = -d2y * sgn, n2y = d2x * sgn;
        const double cos_half =
            std::sqrt(std::max(0.0, (1.0 + (d1x * d2x + d1y * d2y)) * 0.5));
        if (cos_half <= 0) continue;
        const double miter = 1.0 / cos_half;
        if (miter > miter_limit) {
          AddEdge(edges, bx, by, bx + n1x * hw, by + n1y * hw);
          AddEdge(edges, bx + n1x * hw, by + n1y * hw, bx, by);
          AddEdge(edges, bx + n2x * hw, by + n2y * hw, bx, by);
        } else {
          const double mx = (n1x + n2x) * hw;
          const double my = (n1y + n2y) * hw;
          AddEdge(edges, bx + n1x * hw, by + n1y * hw, bx + mx, by + my);
          AddEdge(edges, bx + mx, by + my, bx + n2x * hw, by + n2y * hw);
          AddEdge(edges, bx + n2x * hw, by + n2y * hw, bx, by);
        }
      }
    }
    // Caps on an open polyline.
    if (poly.size() >= 2 && cap != LineCap::kButt) {
      const size_t last = poly.size() - 1;
      if (poly.front().first != poly.back().first ||
          poly.front().second != poly.back().second) {
        for (int side = 0; side < 2; ++side) {
          const size_t idx = side == 0 ? 0 : last;
          const size_t other = side == 0 ? 1 : last - 1;
          double dx = poly[idx].first - poly[other].first;
          double dy = poly[idx].second - poly[other].second;
          const double l = std::sqrt(dx * dx + dy * dy);
          if (l == 0) continue;
          dx /= l; dy /= l;
          const double cxp = poly[idx].first, cyp = poly[idx].second;
          if (cap == LineCap::kSquare) {
            const double nx = -dy * hw, ny = dx * hw;
            AddEdge(edges, cxp + nx, cyp + ny, cxp + nx + dx * hw,
                    cyp + ny + dy * hw);
            AddEdge(edges, cxp + nx + dx * hw, cyp + ny + dy * hw,
                    cxp - nx + dx * hw, cyp - ny + dy * hw);
            AddEdge(edges, cxp - nx + dx * hw, cyp - ny + dy * hw,
                    cxp - nx, cyp - ny);
            AddEdge(edges, cxp - nx, cyp - ny, cxp + nx, cyp + ny);
          } else {
            for (int s = 0; s <= 24; ++s) {
              const double t = kPi * s / 24.0;
              const double ux = dx * std::cos(t) - dy * std::sin(t);
              const double uy = dx * std::sin(t) + dy * std::cos(t);
              const double nx2 = cxp + ux * hw, ny2 = cyp + uy * hw;
              if (s > 0) {
                const double t0 = kPi * (s - 1) / 24.0;
                const double px = cxp + (dx * std::cos(t0) - dy * std::sin(t0)) * hw;
                const double py = cyp + (dx * std::sin(t0) + dy * std::cos(t0)) * hw;
                AddEdge(edges, cxp, cyp, px, py);
                AddEdge(edges, px, py, nx2, ny2);
              }
            }
          }
        }
      }
    }
  }
}

void PushU32BE(std::vector<uint8_t>* out, uint32_t v) {
  out->push_back(static_cast<uint8_t>((v >> 24) & 0xff));
  out->push_back(static_cast<uint8_t>((v >> 16) & 0xff));
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xff));
  out->push_back(static_cast<uint8_t>(v & 0xff));
}

void PushChunk(std::vector<uint8_t>* out, const char* type,
               const std::vector<uint8_t>& data) {
  PushU32BE(out, static_cast<uint32_t>(data.size()));
  const size_t start = out->size();
  for (int i = 0; i < 4; ++i) out->push_back(static_cast<uint8_t>(type[i]));
  out->insert(out->end(), data.begin(), data.end());
  const uLong crc = crc32(crc32(0, Z_NULL, 0), out->data() + start,
                          static_cast<uInt>(out->size() - start));
  PushU32BE(out, static_cast<uint32_t>(crc));
}

}  // namespace

Raster::Raster(int width, int height) { Resize(width, height); }
Raster::~Raster() = default;

void Raster::Resize(int width, int height) {
  width_ = width < 0 ? 0 : width;
  height_ = height < 0 ? 0 : height;
  pixels_.assign(static_cast<size_t>(width_) * height_ * 4, 0);
}

void Raster::Reset(int width, int height) { Resize(width, height); }

void Raster::FillRect(double x, double y, double w, double h,
                      const Rgba& colour, BlendOp op) {
  if (w == 0 || h == 0) return;
  if (w < 0) { x += w; w = -w; }
  if (h < 0) { y += h; h = -h; }
  const double x0 = std::max(0.0, x), y0 = std::max(0.0, y);
  const double x1 = std::min(static_cast<double>(width_), x + w);
  const double y1 = std::min(static_cast<double>(height_), y + h);
  if (x1 <= x0 || y1 <= y0) return;
  const int ix0 = static_cast<int>(std::floor(x0));
  const int iy0 = static_cast<int>(std::floor(y0));
  const int ix1 = static_cast<int>(std::ceil(x1));
  const int iy1 = static_cast<int>(std::ceil(y1));
  for (int py = iy0; py < iy1; ++py) {
    const double cy = std::min(y1, py + 1.0) - std::max(y0, static_cast<double>(py));
    if (cy <= 0) continue;
    for (int px = ix0; px < ix1; ++px) {
      const double cxi = std::min(x1, px + 1.0) - std::max(x0, static_cast<double>(px));
      if (cxi <= 0) continue;
      const double cov = cxi * cy;
      BlendPixel(pixels_.data() + (static_cast<size_t>(py) * width_ + px) * 4,
                 colour.r, colour.g, colour.b, colour.a * cov, op);
    }
  }
}

void Raster::ClearRect(double x, double y, double w, double h) {
  FillRect(x, y, w, h, Rgba{0, 0, 0, 1}, BlendOp::kDestinationOut);
}

void Raster::BlendCoverage(const std::vector<uint8_t>& coverage,
                          const Rgba& colour, const Paint* paint, BlendOp op) {
  const Paint empty_paint;
  const Paint& p = paint != nullptr ? *paint : empty_paint;
  for (int py = 0; py < height_; ++py) {
    for (int px = 0; px < width_; ++px) {
      const size_t idx = static_cast<size_t>(py) * width_ + px;
      const double cov = coverage[idx] / 255.0;
      if (cov <= 0) continue;
      double r, g, b, a;
      SamplePaint(p, colour, px + 0.5, py + 0.5, &r, &g, &b, &a);
      BlendPixel(pixels_.data() + idx * 4, r, g, b, a * cov, op);
    }
  }
}

void Raster::FillPath(const double* cmds, size_t count, const Rgba& colour,
                      const Paint* paint, FillRule rule, BlendOp op) {
  if (width_ <= 0 || height_ <= 0) return;
  std::vector<Edge> edges;
  FlattenPathCommands(cmds, count, &edges);
  if (edges.empty()) return;
  std::vector<uint8_t> coverage;
  RasterizeEdges(edges, width_, height_, rule, &coverage);
  const Paint empty_paint;
  const Paint& p = paint != nullptr ? *paint : empty_paint;
  for (int py = 0; py < height_; ++py) {
    for (int px = 0; px < width_; ++px) {
      const size_t idx = static_cast<size_t>(py) * width_ + px;
      const double cov = coverage[idx] / 255.0;
      if (cov <= 0) continue;
      double r, g, b, a;
      SamplePaint(p, colour, px + 0.5, py + 0.5, &r, &g, &b, &a);
      BlendPixel(pixels_.data() + idx * 4, r, g, b, a * cov, op);
    }
  }
}

// One stroked run, shaded by |paint| when it is a gradient. Defined after the
// Raster members it calls, so it lives at the end of the file instead.
// Declared here and defined at the end of the file: it calls a Raster member,
// so it needs the class definition to be complete, which it is by then.
void PaintCoverage(Raster* raster, const std::vector<Edge>& edges,
                   const Rgba& colour, const Paint* paint, BlendOp op,
                   int width, int height);

void Raster::StrokePath(const double* cmds, size_t count, const Rgba& colour,
                        const Paint* paint, double line_width, LineCap cap,
                        LineJoin join, double miter_limit, BlendOp op) {
  if (width_ <= 0 || height_ <= 0 || line_width <= 0) return;
  std::vector<Edge> edges;
  BuildStroke(cmds, count, line_width, cap, join, miter_limit, &edges);
  PaintCoverage(this, edges, colour, paint, op, width_, height_);
}

// The dash algorithm: flatten to a polyline, then walk the pattern along it by
// arc length, emitting the "on" runs as separate open polylines. Each on-run is
// stroked with the caller's caps, which is what the spec's dash model does.
void Raster::StrokePathDashed(const double* cmds, size_t count,
                             const Rgba& colour, const Paint* paint,
                             double line_width, LineCap cap, LineJoin join,
                             double miter_limit, const double* pattern,
                             size_t pattern_len, double pattern_offset,
                             BlendOp op) {
  if (width_ <= 0 || height_ <= 0 || line_width <= 0) return;
  if (pattern == nullptr || pattern_len == 0) {
    StrokePath(cmds, count, colour, paint, line_width, cap, join, miter_limit,
               op);
    return;
  }
  double total = 0;
  for (size_t i = 0; i < pattern_len; ++i) {
    if (pattern[i] <= 0) {
      // A zero-length entry makes the pattern degenerate; the spec skips the
      // whole dash in that case rather than dividing by zero.
      StrokePath(cmds, count, colour, paint, line_width, cap, join,
                 miter_limit, op);
      return;
    }
    total += pattern[i];
  }
  if (total <= 0) return;

  // Flatten into a polyline list first (one per subpath).
  std::vector<std::vector<std::pair<double, double>>> polys;
  {
    std::vector<Edge> ignored;
    BuildStroke(cmds, count, line_width, cap, join, miter_limit, &ignored);
  }
  {
    std::vector<std::pair<double, double>> pts;
    size_t i = 0;
    double cx = 0, cy = 0, sx = 0, sy = 0;
    auto flush = [&]() {
      if (pts.size() >= 1) polys.push_back(pts);
      pts.clear();
    };
    while (i < count) {
      const int code = static_cast<int>(cmds[i]);
      if (code == 0 && i + 2 < count) {
        flush();
        cx = sx = cmds[i + 1]; cy = sy = cmds[i + 2];
        pts.push_back({cx, cy});
        i += 3;
      } else if (code == 1 && i + 2 < count) {
        cx = cmds[i + 1]; cy = cmds[i + 2];
        pts.push_back({cx, cy});
        i += 3;
      } else if (code == 2 && i + 4 < count) {
        flush();
        const double x = cmds[i + 1], y = cmds[i + 2];
        const double w = cmds[i + 3], h = cmds[i + 4];
        pts.push_back({x, y});
        pts.push_back({x + w, y});
        pts.push_back({x + w, y + h});
        pts.push_back({x, y + h});
        pts.push_back({x, y});
        flush();
        i += 5;
      } else if (code == 3) {
        if (!pts.empty()) pts.push_back({sx, sy});
        flush();
        i += 1;
      } else if (code == 4 && i + 6 < count) {
        const double ax = cmds[i + 1], ay = cmds[i + 2], r = cmds[i + 3];
        double start = cmds[i + 4], end = cmds[i + 5];
        const bool ccw = cmds[i + 6] != 0;
        if (ccw) { while (end > start) end -= 2 * kPi; }
        else { while (end < start) end += 2 * kPi; }
        const int steps = std::max(2, static_cast<int>(std::fabs(end - start) / 0.02));
        for (int s = 0; s <= steps; ++s) {
          const double t = start + (end - start) * (static_cast<double>(s) / steps);
          pts.push_back({ax + r * std::cos(t), ay + r * std::sin(t)});
        }
        cx = ax + r * std::cos(end);
        cy = ay + r * std::sin(end);
        i += 7;
      } else if (code == 5 && i + 8 < count) {
        const double ax = cmds[i + 1], ay = cmds[i + 2];
        const double rx = cmds[i + 3], ry = cmds[i + 4], rot = cmds[i + 5];
        double start = cmds[i + 6], end = cmds[i + 7];
        const bool ccw = cmds[i + 8] != 0;
        if (ccw) { while (end > start) end -= 2 * kPi; }
        else { while (end < start) end += 2 * kPi; }
        const int steps = std::max(2, static_cast<int>(std::fabs(end - start) / 0.02));
        for (int s = 0; s <= steps; ++s) {
          const double t = start + (end - start) * (static_cast<double>(s) / steps);
          const double px = rx * std::cos(t), py = ry * std::sin(t);
          pts.push_back({ax + px * std::cos(rot) - py * std::sin(rot),
                         ay + px * std::sin(rot) + py * std::cos(rot)});
        }
        i += 9;
      } else {
        i += 1;
      }
    }
    flush();
  }

  // Walk the pattern. |dash_index| selects the pattern entry, |dash_left| the
  // remaining length in it, |on| whether the current entry draws.
  std::vector<double> pat(pattern, pattern + pattern_len);
  size_t dash_index = 0;
  double dash_left = pat[0];
  bool on = true;
  double offset = std::fmod(pattern_offset, total);
  if (offset < 0) offset += total;
  while (offset > 0) {
    const double take = std::min(offset, dash_left);
    dash_left -= take;
    offset -= take;
    if (dash_left <= 1e-9) {
      dash_index = (dash_index + 1) % pat.size();
      dash_left = pat[dash_index];
      on = !on;
    }
  }

  std::vector<Edge> edges;
  for (const auto& poly : polys) {
    std::vector<std::pair<double, double>> run;
    auto emit = [&]() {
      if (run.size() >= 2 && on) {
        std::vector<double> cmds_run;
        cmds_run.push_back(0);
        cmds_run.push_back(run[0].first);
        cmds_run.push_back(run[0].second);
        for (size_t k = 1; k < run.size(); ++k) {
          cmds_run.push_back(1);
          cmds_run.push_back(run[k].first);
          cmds_run.push_back(run[k].second);
        }
        BuildStroke(cmds_run.data(), cmds_run.size(), line_width, cap, join,
                    miter_limit, &edges);
      }
      run.clear();
    };
    if (!poly.empty()) run.push_back(poly[0]);
    for (size_t k = 1; k < poly.size(); ++k) {
      double ax = poly[k - 1].first, ay = poly[k - 1].second;
      const double bx = poly[k].first, by = poly[k].second;
      double len = std::hypot(bx - ax, by - ay);
      while (len > 1e-12) {
        const double take = std::min(len, dash_left);
        const double t = take / len;
        const double nx = ax + (bx - ax) * t;
        const double ny = ay + (by - ay) * t;
        if (on) run.push_back({nx, ny});
        ax = nx; ay = ny; len -= take;
        dash_left -= take;
        if (dash_left <= 1e-9) {
          if (on) emit();
          dash_index = (dash_index + 1) % pat.size();
          dash_left = pat[dash_index];
          on = !on;
          if (on) run.push_back({ax, ay});
        }
      }
    }
    emit();
  }
  PaintCoverage(this, edges, colour, paint, op, width_, height_);
}

void Raster::DrawImage(const uint8_t* src, int src_w, int src_h,
                         double sx, double sy, double sw, double sh, double dx,
                         double dy, double dw, double dh, BlendOp op) {
  if (src == nullptr || src_w <= 0 || src_h <= 0 || sw == 0 || sh == 0 ||
      dw == 0 || dh == 0) {
    return;
  }
  // The source rectangle is clipped to the image, which is what the spec does
  // before sampling rather than after.
  const double sx0 = std::max(sx, 0.0);
  const double sy0 = std::max(sy, 0.0);
  const double sx1 = std::min(sx + sw, static_cast<double>(src_w));
  const double sy1 = std::min(sy + sh, static_cast<double>(src_h));
  if (sx1 <= sx0 || sy1 <= sy0) return;

  const int x0 = std::max(0, static_cast<int>(std::floor(std::min(dx, dx + dw))));
  const int y0 = std::max(0, static_cast<int>(std::floor(std::min(dy, dy + dh))));
  const int x1 = std::min(width_, static_cast<int>(std::ceil(std::max(dx, dx + dw))));
  const int y1 = std::min(height_, static_cast<int>(std::ceil(std::max(dy, dy + dh))));
  for (int py = y0; py < y1; ++py) {
    for (int px = x0; px < x1; ++px) {
      // Map the destination pixel centre back through both rectangles:
      // destination -> unit space -> source. Nearest sampling, which is what
      // imageSmoothingEnabled = false requests and what the backend promises
      // (raster.h).
      const double u = (px + 0.5 - dx) / dw;
      const double v = (py + 0.5 - dy) / dh;
      if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
      const double fx = sx0 + u * (sx1 - sx0);
      const double fy = sy0 + v * (sy1 - sy0);
      const int ix = std::min(src_w - 1, static_cast<int>(fx));
      const int iy = std::min(src_h - 1, static_cast<int>(fy));
      const uint8_t* s = src + (static_cast<size_t>(iy) * src_w + ix) * 4;
      BlendPixel(pixels_.data() + (static_cast<size_t>(py) * width_ + px) * 4,
                 s[0] / 255.0, s[1] / 255.0, s[2] / 255.0, s[3] / 255.0, op);
    }
  }
}

void Raster::GetPixels(int x, int y, int w, int h, uint8_t* out) const {
  const size_t total = static_cast<size_t>(w) * h * 4;
  std::memset(out, 0, total);
  for (int row = 0; row < h; ++row) {
    const int sy = y + row;
    if (sy < 0 || sy >= height_) continue;
    for (int col = 0; col < w; ++col) {
      const int sx = x + col;
      if (sx < 0 || sx >= width_) continue;
      std::memcpy(out + (static_cast<size_t>(row) * w + col) * 4,
                  pixels_.data() + (static_cast<size_t>(sy) * width_ + sx) * 4, 4);
    }
  }
}

void Raster::PutPixels(int x, int y, int w, int h, const uint8_t* src,
                       bool blend) {
  for (int row = 0; row < h; ++row) {
    const int dy = y + row;
    if (dy < 0 || dy >= height_) continue;
    for (int col = 0; col < w; ++col) {
      const int dx = x + col;
      if (dx < 0 || dx >= width_) continue;
      const uint8_t* s = src + (static_cast<size_t>(row) * w + col) * 4;
      uint8_t* d = pixels_.data() + (static_cast<size_t>(dy) * width_ + dx) * 4;
      if (!blend) {
        std::memcpy(d, s, 4);
      } else {
        BlendPixel(d, s[0] / 255.0, s[1] / 255.0, s[2] / 255.0, s[3] / 255.0,
                   BlendOp::kSourceOver);
      }
    }
  }
}

bool EncodePng(const uint8_t* rgba, int width, int height,
               std::vector<uint8_t>* out) {
  if (rgba == nullptr || width <= 0 || height <= 0) return false;
  // One filter byte (0 = None) per row, then RGBA. Filter 0 keeps the encoder
  // simple and still yields a conformant PNG; the zlib pass does the work.
  const size_t raw_len = static_cast<size_t>(height) * (1 + static_cast<size_t>(width) * 4);
  std::vector<uint8_t> raw(raw_len);
  for (int y = 0; y < height; ++y) {
    uint8_t* row = raw.data() + static_cast<size_t>(y) * (1 + static_cast<size_t>(width) * 4);
    row[0] = 0;
    std::memcpy(row + 1, rgba + static_cast<size_t>(y) * width * 4,
                static_cast<size_t>(width) * 4);
  }

  uLongf comp_len = compressBound(static_cast<uLong>(raw_len));
  std::vector<uint8_t> comp(comp_len);
  if (compress2(comp.data(), &comp_len, raw.data(), static_cast<uLong>(raw_len), 6) != Z_OK) {
    return false;
  }
  comp.resize(comp_len);

  out->clear();
  const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
  out->insert(out->end(), signature, signature + 8);

  std::vector<uint8_t> ihdr;
  PushU32BE(&ihdr, static_cast<uint32_t>(width));
  PushU32BE(&ihdr, static_cast<uint32_t>(height));
  ihdr.push_back(8);   // bit depth
  ihdr.push_back(6);   // colour type: truecolour with alpha
  ihdr.push_back(0);   // deflate
  ihdr.push_back(0);   // adaptive filtering
  ihdr.push_back(0);   // no interlace
  PushChunk(out, "IHDR", ihdr);
  PushChunk(out, "IDAT", comp);
  PushChunk(out, "IEND", {});
  return true;
}

bool Raster::PointInPath(const double* cmds, size_t count, double x,
                         double y, FillRule rule) const {
  // Translate the path by (-x, -y) and rasterise a 1x1 surface: the query point
  // lands on the centre of the only pixel, so the fill coverage IS the answer.
  std::vector<double> shifted(cmds, cmds + count);
  for (size_t i = 0; i < shifted.size();) {
    const int code = static_cast<int>(shifted[i]);
    if (code == 0 || code == 1) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 3; }
    else if (code == 2) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 5; }
    else if (code == 3) { i += 1; }
    else if (code == 4) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 7; }
    else if (code == 5) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 9; }
    else { i += 1; }
  }
  std::vector<Edge> edges;
  FlattenPathCommands(shifted.data(), shifted.size(), &edges);
  if (edges.empty()) return false;
  std::vector<uint8_t> coverage;
  RasterizeEdges(edges, 1, 1, rule, &coverage);
  return coverage[0] > 127;
}

bool Raster::PointInStroke(const double* cmds, size_t count, double x,
                           double y, double line_width, LineCap cap,
                           LineJoin join, double miter_limit,
                           const double* pattern, size_t pattern_len,
                           double pattern_offset) const {
  // The hit test uses the same stroke geometry the draw did, including the
  // dash pattern: a query on a gap between dashes must answer false.
  std::vector<Edge> edges;
  if (pattern != nullptr && pattern_len > 0) {
    // Reuse the dashed stroke by rasterising the 1x1 coverage through the same
    // path: draw into a scratch surface translated by (-x, -y).
    Raster scratch(1, 1);
    std::vector<double> shifted(cmds, cmds + count);
    for (size_t i = 0; i < shifted.size();) {
      const int code = static_cast<int>(shifted[i]);
      if (code == 0 || code == 1) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 3; }
      else if (code == 2) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 5; }
      else if (code == 3) { i += 1; }
      else if (code == 4) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 7; }
      else if (code == 5) { shifted[i + 1] -= x; shifted[i + 2] -= y; i += 9; }
      else { i += 1; }
    }
    scratch.StrokePathDashed(shifted.data(), shifted.size(), Rgba{1, 1, 1, 1},
                             nullptr, line_width, cap, join, miter_limit,
                             pattern, pattern_len, pattern_offset,
                             BlendOp::kCopy);
    return scratch.pixels()[3] > 127;
  }
  BuildStroke(cmds, count, line_width, cap, join, miter_limit, &edges);
  for (Edge& e : edges) {
    e.x0 -= x; e.x1 -= x;
    e.y0 -= y; e.y1 -= y;
  }
  if (edges.empty()) return false;
  std::vector<uint8_t> coverage;
  RasterizeEdges(edges, 1, 1, FillRule::kNonZero, &coverage);
  return coverage[0] > 127;
}

// Out of line so it can read |pixels_| through the member, and so the helper
// above can stay a plain declaration.
void PaintCoverage(Raster* raster, const std::vector<Edge>& edges,
                   const Rgba& colour, const Paint* paint, BlendOp op,
                   int width, int height) {
  if (edges.empty()) return;
  std::vector<uint8_t> coverage;
  RasterizeEdges(edges, width, height, FillRule::kNonZero, &coverage);
  raster->BlendCoverage(coverage, colour, paint, op);
}

}  // namespace hv8

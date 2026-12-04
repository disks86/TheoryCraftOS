/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "Hardware/VideoCodec/Software/MotionEstimator.hpp"
#include "Hardware/VideoCodec/Software/EdgeRows.hpp"

namespace hardware {

namespace {

constexpr int kMaxBlock = 16;

inline uint8_t clip_pixel(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }
inline int iabs(int v) { return v < 0 ? -v : v; }
inline int six_tap(int a, int b, int c, int d, int e, int f) { return a - 5 * b + 20 * c + 20 * d - 5 * e + f; }

// The prediction of a block up to W samples wide, as whole rows of W (a fixed count, which the compiler makes vector code of).
template <int W>
class LumaFilter {
 public:
  using Rows = uint8_t[kMaxBlock][W];

  LumaFilter(const LumaPlane& plane, int x, int y, int h) : h_(h) {
    for (int row = 0; row < h + 5; ++row) read_row_with_edges<uint8_t>(plane.samples, plane.width, plane.height, plane.pitch, x - 2, y - 2 + row, s_[row]);
  }

  // Table 8-12: the samples at (fx / 4, fy / 4). Quarter samples are the rounded average of two of the whole and half samples around them.
  void predict(int fx, int fy, Rows& out) const {
    Rows other;
    switch (fy * 4 + fx) {
      case 0: whole(0, 0, out); return;
      case 1: whole(0, 0, out); horizontal(0, other); break;       // a
      case 2: horizontal(0, out); return;                          // b
      case 3: whole(1, 0, out); horizontal(0, other); break;       // c
      case 4: whole(0, 0, out); vertical(0, other); break;         // d
      case 5: horizontal(0, out); vertical(0, other); break;       // e
      case 6: horizontal(0, out); centre(other); break;            // f
      case 7: horizontal(0, out); vertical(1, other); break;       // g
      case 8: vertical(0, out); return;                            // h
      case 9: vertical(0, out); centre(other); break;              // i
      case 10: centre(out); return;                                // j
      case 11: vertical(1, out); centre(other); break;             // k
      case 12: whole(0, 1, out); vertical(0, other); break;        // n
      case 13: horizontal(1, out); vertical(0, other); break;      // p
      case 14: horizontal(1, out); centre(other); break;           // q
      default: horizontal(1, out); vertical(1, other); break;      // r
    }
    for (int y = 0; y < h_; ++y)
      for (int x = 0; x < W; ++x) out[y][x] = static_cast<uint8_t>((out[y][x] + other[y][x] + 1) >> 1);
  }

 private:
  void whole(int dx, int dy, Rows& out) const {
    for (int y = 0; y < h_; ++y)
      for (int x = 0; x < W; ++x) out[y][x] = s_[y + 2 + dy][x + 2 + dx];
  }
  // The half samples between (x, y + dy) and (x + 1, y + dy).
  void horizontal(int dy, Rows& out) const {
    for (int y = 0; y < h_; ++y) {
      const auto& r = s_[y + 2 + dy];
      for (int x = 0; x < W; ++x) out[y][x] = clip_pixel((six_tap(r[x], r[x + 1], r[x + 2], r[x + 3], r[x + 4], r[x + 5]) + 16) >> 5);
    }
  }
  // The half samples between (x + dx, y) and (x + dx, y + 1).
  void vertical(int dx, Rows& out) const {
    for (int y = 0; y < h_; ++y)
      for (int x = 0; x < W; ++x) {
        const int c = x + 2 + dx;
        out[y][x] = clip_pixel((six_tap(s_[y][c], s_[y + 1][c], s_[y + 2][c], s_[y + 3][c], s_[y + 4][c], s_[y + 5][c]) + 16) >> 5);
      }
  }
  // The half samples in the middle of four whole ones, from the unrounded horizontal ones (which fit 16 bits: -2550 .. 10710).
  void centre(Rows& out) const {
    int16_t sums[kMaxBlock + 5][W];
    for (int y = 0; y < h_ + 5; ++y) {
      const auto& r = s_[y];
      for (int x = 0; x < W; ++x) sums[y][x] = static_cast<int16_t>(six_tap(r[x], r[x + 1], r[x + 2], r[x + 3], r[x + 4], r[x + 5]));
    }
    for (int y = 0; y < h_; ++y)
      for (int x = 0; x < W; ++x)
        out[y][x] = clip_pixel((six_tap(sums[y][x], sums[y + 1][x], sums[y + 2][x], sums[y + 3][x], sums[y + 4][x], sums[y + 5][x]) + 512) >> 10);
  }

  uint8_t s_[kMaxBlock + 5][W + 5];   // the samples the filters reach: the block's first one is s_[2][2]
  int h_;
};

template <int W>
void predict_block(const LumaPlane& plane, int x, int y, int fx, int fy, int w, int h, ByteView out) {
  uint8_t rows[kMaxBlock][W];
  LumaFilter<W>(plane, x, y, h).predict(fx, fy, rows);
  for (int row = 0; row < h; ++row)
    out.subview(static_cast<uint64_t>(row) * static_cast<uint64_t>(w), static_cast<uint64_t>(w)).copy_from(ArrayView<uint8_t>(rows[row]).first(static_cast<uint64_t>(w)));
}

}  // namespace

void h264_luma_prediction(const LumaPlane& plane, int x, int y, int fx, int fy, int w, int h, ByteView out) {
  if (w < 0 || w > kMaxBlock || h < 0 || h > kMaxBlock) [[unlikely]] bounds_violation("h264_luma_prediction", static_cast<uint64_t>(w > h ? w : h), kMaxBlock);
  if (w <= 8) predict_block<8>(plane, x, y, fx, fy, w, h, out);
  else predict_block<16>(plane, x, y, fx, fy, w, h, out);
}

namespace {

// The search of one block of at most B x B samples.
template <int B>
class BlockSearch {
 public:
  BlockSearch(const LumaPlane& cur, const LumaPlane& ref, int bx, int by, int bw, int bh) : ref_(ref), bx_(bx), by_(by), bw_(bw), bh_(bh) {
    for (int row = 0; row < bh; ++row) read_row_with_edges<uint8_t>(cur.samples, cur.width, cur.height, cur.pitch, bx, by + row, cur_[row]);
  }

  // Tries v (quarter samples); keeps it if it is strictly better.
  void consider(MotionVector v) {
    if (!allowed(v)) return;
    uint8_t pred[kMaxBlock][B];
    LumaFilter<B>(ref_, bx_ + (v.x >> 2), by_ + (v.y >> 2), bh_).predict(v.x & 3, v.y & 3, pred);
    keep(v, sad(pred, 0, 0));
  }
  // Tries every whole-sample vector within kWholeSearchRange of c, row by row.
  void consider_around(MotionVector c) {
    constexpr int kSide = B + 2 * kWholeSearchRange;
    uint8_t window[kSide][kSide];
    for (int row = 0; row < bh_ + 2 * kWholeSearchRange; ++row)
      read_row_with_edges<uint8_t>(ref_.samples, ref_.width, ref_.height, ref_.pitch, bx_ + (c.x >> 2) - kWholeSearchRange, by_ + (c.y >> 2) - kWholeSearchRange + row, window[row]);
    for (int dy = 0; dy <= 2 * kWholeSearchRange; ++dy)
      for (int dx = 0; dx <= 2 * kWholeSearchRange; ++dx) {
        const MotionVector v{static_cast<int16_t>(c.x + 4 * (dx - kWholeSearchRange)), static_cast<int16_t>(c.y + 4 * (dy - kWholeSearchRange))};
        if (allowed(v)) keep(v, sad(window, dx, dy));
      }
  }
  const MotionBlockResult& best() const { return best_; }

 private:
  static bool allowed(MotionVector v) { return v.x >= -8192 && v.x <= 8188 && v.y >= -2048 && v.y <= 2044; }
  void keep(MotionVector v, uint32_t s) {
    if (have_ && s >= best_.sad) return;
    best_.vector = v;
    best_.sad = s;
    have_ = true;
  }
  // The sum of absolute differences of the block and the samples from (dx, dy) on.
  template <int H, int W>
  uint32_t sad(const uint8_t (&other)[H][W], int dx, int dy) const {
    uint32_t sum = 0;
    if (bw_ == B) {
      for (int y = 0; y < bh_; ++y)
        for (int x = 0; x < B; ++x) sum += static_cast<uint32_t>(iabs(cur_[y][x] - other[y + dy][x + dx]));
    } else {   // (a block at the picture's right edge)
      for (int y = 0; y < bh_; ++y)
        for (int x = 0; x < bw_; ++x) sum += static_cast<uint32_t>(iabs(cur_[y][x] - other[y + dy][x + dx]));
    }
    return sum;
  }

  const LumaPlane& ref_;
  int bx_, by_, bw_, bh_;
  uint8_t cur_[B][B];
  MotionBlockResult best_;
  bool have_ = false;
};

MotionVector whole(MotionVector v) { return {static_cast<int16_t>(v.x & ~3), static_cast<int16_t>(v.y & ~3)}; }

template <int B>
void search_picture(const LumaPlane& current, const LumaPlane& reference, int cols, int rows, ArrayView<const MotionVector> hints, ArrayView<MotionBlockResult> out) {
  for (int by = 0; by < rows; ++by) {
    for (int bx = 0; bx < cols; ++bx) {
      const uint64_t index = static_cast<uint64_t>(by) * static_cast<uint64_t>(cols) + static_cast<uint64_t>(bx);
      const int x = bx * B, y = by * B;
      const int w = x + B <= current.width ? B : current.width - x, h = y + B <= current.height ? B : current.height - y;
      BlockSearch<B> s(current, reference, x, y, w, h);
      // 1. the candidates
      s.consider({0, 0});
      if (!hints.empty()) s.consider(whole(hints[index]));
      if (bx > 0) s.consider(whole(out[index - 1].vector));
      if (by > 0) s.consider(whole(out[index - static_cast<uint64_t>(cols)].vector));
      if (by > 0 && bx + 1 < cols) s.consider(whole(out[index - static_cast<uint64_t>(cols) + 1].vector));
      // 2. whole samples around the best candidate and around (0, 0)
      const MotionVector centre = s.best().vector;
      for (int pass = 0; pass < 2; ++pass) {
        const MotionVector c = pass == 0 ? centre : MotionVector{};
        if (pass == 1 && centre.x == 0 && centre.y == 0) break;
        s.consider_around(c);
      }
      // 3. half, then quarter samples
      for (int step = 2; step >= 1; --step) {
        const MotionVector c = s.best().vector;
        static const int kAround[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
        for (const auto& d : kAround) s.consider({static_cast<int16_t>(c.x + step * d[0]), static_cast<int16_t>(c.y + step * d[1])});
      }
      out[index] = s.best();
    }
  }
}

}  // namespace

bool estimate_motion(const LumaPlane& current, const LumaPlane& reference, int block, ArrayView<const MotionVector> hints, ArrayView<MotionBlockResult> out) {
  if ((block != 8 && block != 16) || current.width <= 0 || current.height <= 0 || current.width != reference.width || current.height != reference.height) return false;
  if (current.pitch < current.width || reference.pitch < reference.width) return false;
  if (current.samples.size() < static_cast<uint64_t>(current.pitch) * static_cast<uint64_t>(current.height - 1) + static_cast<uint64_t>(current.width)) [[unlikely]] return false;
  if (reference.samples.size() < static_cast<uint64_t>(reference.pitch) * static_cast<uint64_t>(reference.height - 1) + static_cast<uint64_t>(reference.width)) [[unlikely]] return false;
  const int cols = (current.width + block - 1) / block, rows = (current.height + block - 1) / block;
  const uint64_t count = static_cast<uint64_t>(cols) * static_cast<uint64_t>(rows);
  if (out.size() < count || (!hints.empty() && hints.size() < count)) [[unlikely]] return false;
  if (block == 8) search_picture<8>(current, reference, cols, rows, hints, out);
  else search_picture<16>(current, reference, cols, rows, hints, out);
  return true;
}

}  // namespace hardware

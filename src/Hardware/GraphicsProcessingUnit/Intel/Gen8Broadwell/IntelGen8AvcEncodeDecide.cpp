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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcEncodeDecide.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint32_t kMaxMbs = 256;   // kGen8MfxMaxMbs: the picture commands' widest field
// The bits an Intra16x16 macroblock spends on its type and chroma mode beyond a P_L0_16x16 one (mb_type 5 + n against 0 in a P
// slice), charged to the intra cost.
constexpr uint32_t kIntraModeBits = 6;

constexpr int iabs(int v) { return v < 0 ? -v : v; }
constexpr uint8_t clip_pixel(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

// The neighbouring samples of an N x N block of one plane (N 16 for luma, 8 for chroma).
template <uint32_t N>
struct Edges {
  uint8_t top[N] = {}, left[N] = {};
  uint8_t top_left = 0;
  bool has_top = false, has_left = false, has_top_left = false;
};

template <uint32_t N>
Edges<N> load_edges(ConstByteView plane, uint32_t pitch, uint32_t x, uint32_t y) {
  Edges<N> e;
  e.has_top = y > 0;
  e.has_left = x > 0;
  e.has_top_left = e.has_top && e.has_left;
  if (e.has_top) {
    const uint64_t above = uint64_t{y - 1} * pitch + x;
    for (uint32_t i = 0; i < N; ++i) e.top[i] = plane[above + i];
  }
  if (e.has_left)
    for (uint32_t i = 0; i < N; ++i) e.left[i] = plane[uint64_t{y + i} * pitch + x - 1];
  if (e.has_top_left) e.top_left = plane[uint64_t{y - 1} * pitch + x - 1];
  return e;
}

// The block's samples, rows of N.
template <uint32_t N>
void load_block(ConstByteView plane, uint32_t pitch, uint32_t x, uint32_t y, uint8_t (&out)[N * N]) {
  for (uint32_t r = 0; r < N; ++r) {
    const uint64_t row = uint64_t{y + r} * pitch + x;
    for (uint32_t c = 0; c < N; ++c) out[r * N + c] = plane[row + c];
  }
}

template <uint32_t N>
uint32_t sad(const uint8_t (&a)[N * N], const uint8_t (&b)[N * N]) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < N * N; ++i) sum += static_cast<uint32_t>(iabs(int{a[i]} - int{b[i]}));
  return sum;
}

// 8.3.3: the Intra16x16 prediction of `mode` (its neighbours exist).
void predict_luma(const Edges<16>& e, Gen8AvcIntra16Mode mode, uint8_t (&out)[256]) {
  switch (mode) {
    case Gen8AvcIntra16Mode::Vertical:
      for (uint32_t r = 0; r < 16; ++r)
        for (uint32_t c = 0; c < 16; ++c) out[r * 16 + c] = e.top[c];
      return;
    case Gen8AvcIntra16Mode::Horizontal:
      for (uint32_t r = 0; r < 16; ++r)
        for (uint32_t c = 0; c < 16; ++c) out[r * 16 + c] = e.left[r];
      return;
    case Gen8AvcIntra16Mode::Dc: {
      uint32_t top = 0, left = 0;
      for (uint32_t i = 0; i < 16; ++i) {
        top += e.top[i];
        left += e.left[i];
      }
      uint32_t dc = 128;
      if (e.has_top && e.has_left) dc = (top + left + 16) >> 5;
      else if (e.has_left) dc = (left + 8) >> 4;
      else if (e.has_top) dc = (top + 8) >> 4;
      for (uint8_t& v : out) v = static_cast<uint8_t>(dc);
      return;
    }
    case Gen8AvcIntra16Mode::Plane: {
      // p[x, -1] for x = -1 is the top-left sample, as p[-1, y] for y = -1.
      const auto top = [&](int x) { return x < 0 ? int{e.top_left} : int{e.top[x]}; };
      const auto left = [&](int y) { return y < 0 ? int{e.top_left} : int{e.left[y]}; };
      int h = 0, v = 0;
      for (int i = 0; i < 8; ++i) {
        h += (i + 1) * (top(8 + i) - top(6 - i));
        v += (i + 1) * (left(8 + i) - left(6 - i));
      }
      const int a = 16 * (left(15) + top(15));
      const int b = (5 * h + 32) >> 6, c = (5 * v + 32) >> 6;
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) out[y * 16 + x] = clip_pixel((a + b * (x - 7) + c * (y - 7) + 16) >> 5);
      return;
    }
  }
}

// 8.3.4 for 4:2:0: the 8x8 chroma prediction of `mode` (its neighbours exist); DC per 4x4 block.
void predict_chroma(const Edges<8>& e, Gen8AvcChromaMode mode, uint8_t (&out)[64]) {
  switch (mode) {
    case Gen8AvcChromaMode::Dc:
      for (uint32_t by = 0; by < 2; ++by)
        for (uint32_t bx = 0; bx < 2; ++bx) {
          uint32_t top = 0, left = 0;
          for (uint32_t i = 0; i < 4; ++i) {
            top += e.top[bx * 4 + i];
            left += e.left[by * 4 + i];
          }
          const uint32_t both = (top + left + 4) >> 3, t = (top + 2) >> 2, l = (left + 2) >> 2;
          uint32_t dc = 128;
          if (bx == by) dc = e.has_top && e.has_left ? both : e.has_top ? t : e.has_left ? l : 128u;   // blocks 0 and 3
          else if (bx == 1) dc = e.has_top ? t : e.has_left ? l : 128u;                                // the top-right block
          else dc = e.has_left ? l : e.has_top ? t : 128u;                                              // the bottom-left block
          for (uint32_t r = 0; r < 4; ++r)
            for (uint32_t c = 0; c < 4; ++c) out[(by * 4 + r) * 8 + bx * 4 + c] = static_cast<uint8_t>(dc);
        }
      return;
    case Gen8AvcChromaMode::Horizontal:
      for (uint32_t r = 0; r < 8; ++r)
        for (uint32_t c = 0; c < 8; ++c) out[r * 8 + c] = e.left[r];
      return;
    case Gen8AvcChromaMode::Vertical:
      for (uint32_t r = 0; r < 8; ++r)
        for (uint32_t c = 0; c < 8; ++c) out[r * 8 + c] = e.top[c];
      return;
    case Gen8AvcChromaMode::Plane: {
      const auto top = [&](int x) { return x < 0 ? int{e.top_left} : int{e.top[x]}; };
      const auto left = [&](int y) { return y < 0 ? int{e.top_left} : int{e.left[y]}; };
      int h = 0, v = 0;
      for (int i = 0; i < 4; ++i) {
        h += (i + 1) * (top(4 + i) - top(2 - i));
        v += (i + 1) * (left(4 + i) - left(2 - i));
      }
      const int a = 16 * (left(7) + top(7));
      const int b = (34 * h + 32) >> 6, c = (34 * v + 32) >> 6;
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) out[y * 8 + x] = clip_pixel((a + b * (x - 3) + c * (y - 3) + 16) >> 5);
      return;
    }
  }
}

// The bits of se(v) (9.1.1).
uint32_t se_bits(int v) {
  const uint32_t code = v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * v);
  return 2 * (31 - static_cast<uint32_t>(__builtin_clz(code + 1))) + 1;
}

uint32_t pack_mv(MotionVector mv) { return static_cast<uint16_t>(mv.x) | (uint32_t{static_cast<uint16_t>(mv.y)} << 16); }

}  // namespace

bool gen8_avc_planes_ok(const Gen8AvcEncPlanes& p) {
  if (p.width_mbs - 1 >= kMaxMbs || p.height_mbs - 1 >= kMaxMbs) [[unlikely]] return false;
  const uint64_t width = uint64_t{p.width_mbs} * 16, height = uint64_t{p.height_mbs} * 16;
  if (p.y_pitch < width || p.c_pitch < width / 2) [[unlikely]] return false;
  return p.y.size() >= uint64_t{p.y_pitch} * (height - 1) + width && p.u.size() >= uint64_t{p.c_pitch} * (height / 2 - 1) + width / 2 &&
         p.v.size() >= uint64_t{p.c_pitch} * (height / 2 - 1) + width / 2;
}

uint8_t gen8_avc_neighbours(uint32_t column, uint32_t row, uint32_t width_mbs) {
  uint8_t flags = 0;
  if (column > 0) flags |= kGen8AvcNeighbourLeft;
  if (row > 0) {
    flags |= kGen8AvcNeighbourTop;
    if (column + 1 < width_mbs) flags |= kGen8AvcNeighbourTopRight;
    if (column > 0) flags |= kGen8AvcNeighbourTopLeft;
  }
  return flags;
}

bool gen8_avc_decide_intra(const Gen8AvcEncPlanes& source, uint32_t column, uint32_t row, Gen8AvcMbDecision* out) {
  if (out == nullptr || !gen8_avc_planes_ok(source) || column >= source.width_mbs || row >= source.height_mbs) [[unlikely]] return false;
  Gen8AvcMbDecision d;
  d.intra = true;
  d.neighbours = gen8_avc_neighbours(column, row, source.width_mbs);

  const Edges<16> luma = load_edges<16>(source.y, source.y_pitch, column * 16, row * 16);
  uint8_t block[256], prediction[256];
  load_block<16>(source.y, source.y_pitch, column * 16, row * 16, block);
  // DC first (always possible), then the modes whose neighbours exist; a mode replaces the best only when strictly better.
  predict_luma(luma, Gen8AvcIntra16Mode::Dc, prediction);
  uint32_t best = sad<16>(block, prediction);
  d.luma = Gen8AvcIntra16Mode::Dc;
  const Gen8AvcIntra16Mode luma_modes[3] = {Gen8AvcIntra16Mode::Vertical, Gen8AvcIntra16Mode::Horizontal, Gen8AvcIntra16Mode::Plane};
  for (Gen8AvcIntra16Mode mode : luma_modes) {
    const bool usable = mode == Gen8AvcIntra16Mode::Vertical ? luma.has_top : mode == Gen8AvcIntra16Mode::Horizontal ? luma.has_left : luma.has_top_left;
    if (!usable) continue;
    predict_luma(luma, mode, prediction);
    const uint32_t cost = sad<16>(block, prediction);
    if (cost < best) {
      best = cost;
      d.luma = mode;
    }
  }
  d.intra_sad = best;

  // Chroma: U and V share the mode, chosen by their summed SAD.
  const Edges<8> u = load_edges<8>(source.u, source.c_pitch, column * 8, row * 8);
  const Edges<8> v = load_edges<8>(source.v, source.c_pitch, column * 8, row * 8);
  uint8_t ub[64], vb[64], up[64], vp[64];
  load_block<8>(source.u, source.c_pitch, column * 8, row * 8, ub);
  load_block<8>(source.v, source.c_pitch, column * 8, row * 8, vb);
  const auto chroma_cost = [&](Gen8AvcChromaMode mode) {
    predict_chroma(u, mode, up);
    predict_chroma(v, mode, vp);
    return sad<8>(ub, up) + sad<8>(vb, vp);
  };
  uint32_t best_chroma = chroma_cost(Gen8AvcChromaMode::Dc);
  d.chroma = Gen8AvcChromaMode::Dc;
  const Gen8AvcChromaMode chroma_modes[3] = {Gen8AvcChromaMode::Horizontal, Gen8AvcChromaMode::Vertical, Gen8AvcChromaMode::Plane};
  for (Gen8AvcChromaMode mode : chroma_modes) {
    const bool usable = mode == Gen8AvcChromaMode::Vertical ? u.has_top : mode == Gen8AvcChromaMode::Horizontal ? u.has_left : u.has_top_left;
    if (!usable) continue;
    const uint32_t cost = chroma_cost(mode);
    if (cost < best_chroma) {
      best_chroma = cost;
      d.chroma = mode;
    }
  }
  *out = d;
  return true;
}

uint32_t gen8_avc_lambda(uint32_t qp) {
  if (qp <= 12) return 1;   // sqrt(0.85) x 2^((qp - 12) / 6) is below 1 there
  // 2^(k / 6) x 256 for k = 0 to 5, and sqrt(0.85) x 256 = 236.
  constexpr uint32_t kSixth[6] = {256, 287, 323, 362, 406, 456};
  const uint32_t n = (qp > 51 ? 51 : qp) - 12;
  const uint64_t value = ((uint64_t{1} << (n / 6)) * kSixth[n % 6] * 236 + 32768) >> 16;
  return value < 1 ? 1u : static_cast<uint32_t>(value);
}

MemStatus gen8_avc_decide_picture(const Gen8AvcEncPlanes& source, const Gen8AvcEncPlanes* reference, uint32_t qp,
                                  ArrayView<MotionBlockResult> motion, ArrayView<Gen8AvcMbDecision> out) {
  if (!gen8_avc_planes_ok(source) || qp > 51) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t count = uint64_t{source.width_mbs} * source.height_mbs;
  if (out.size() < count) [[unlikely]] return MemStatus::BadArgument;
  if (reference != nullptr) {
    if (!gen8_avc_planes_ok(*reference) || reference->width_mbs != source.width_mbs || reference->height_mbs != source.height_mbs ||
        motion.size() < count) [[unlikely]]
      return MemStatus::BadArgument;
    const int width = static_cast<int>(source.width_mbs * 16), height = static_cast<int>(source.height_mbs * 16);
    const LumaPlane current{source.y, width, height, static_cast<int>(source.y_pitch)};
    const LumaPlane previous{reference->y, width, height, static_cast<int>(reference->y_pitch)};
    if (!estimate_motion(current, previous, 16, ArrayView<const MotionVector>(), motion)) [[unlikely]] return MemStatus::BadArgument;
  }
  const uint32_t lambda = gen8_avc_lambda(qp);
  for (uint32_t row = 0; row < source.height_mbs; ++row)
    for (uint32_t column = 0; column < source.width_mbs; ++column) {
      const uint64_t index = uint64_t{row} * source.width_mbs + column;
      Gen8AvcMbDecision d;
      if (!gen8_avc_decide_intra(source, column, row, &d)) [[unlikely]] return MemStatus::BadArgument;
      if (reference != nullptr) {
        const MotionBlockResult& m = motion[index];
        d.mv = m.vector;
        d.inter_sad = m.sad;
        const uint64_t inter_cost = uint64_t{m.sad} + uint64_t{lambda} * (se_bits(m.vector.x) + se_bits(m.vector.y));
        const uint64_t intra_cost = uint64_t{d.intra_sad} + uint64_t{lambda} * kIntraModeBits;
        d.intra = intra_cost < inter_cost;
      }
      out[index] = d;
    }
  return MemStatus::Ok;
}

bool gen8_avc_pak_from_decision(const Gen8AvcMbDecision& d, uint32_t column, uint32_t row, uint32_t qp, uint32_t mv_offset,
                                ArrayView<uint32_t> mv_block, Gen8AvcPakMacroblock* out) {
  if (out == nullptr || column >= kMaxMbs || row >= kMaxMbs || qp > 51 || mv_offset >= (1u << 29)) [[unlikely]] return false;
  Gen8AvcPakMacroblock m;
  m.intra = d.intra;
  m.column = column;
  m.row = row;
  m.qp = static_cast<uint8_t>(qp);
  if (d.intra) {
    // Intra16x16 (DW3 bits 5:4 = 0) with the I-slice macroblock type I_16x16_<mode>_0_0; the PAK works out the coded block pattern.
    const uint32_t luma = static_cast<uint32_t>(d.luma);
    m.vme_type = (1u + luma) << kGen8AvcVmeMbTypeShift;
    m.modes[0] = m.modes[1] = luma * 0x11111111u;
    m.modes[2] = static_cast<uint32_t>(d.chroma) | d.neighbours;
    *out = m;
    return true;
  }
  if (mv_block.size() < kGen8AvcMvBlockDwords) [[unlikely]] return false;
  // P_L0_16x16 as the B-slice type B_L0_16x16 (1), partition 16x16 (DW3 bits 1:0 = 0); the PAK turns it into P_Skip where it can.
  const ArrayView<uint32_t> block = mv_block.first(kGen8AvcMvBlockDwords);
  for (uint32_t k = 0; k < 16; ++k) {
    block[2 * k] = pack_mv(d.mv);
    block[2 * k + 1] = 0;
  }
  m.mv_count = gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P16x16, block);
  m.mv_offset = mv_offset;
  m.vme_type = 1u << kGen8AvcVmeMbTypeShift;
  m.modes[0] = 0;   // no sub-macroblock shapes
  m.modes[1] = 0;   // list 0 reference index 0 for each 8x8 block
  m.modes[2] = 0;   // list 1 not used
  *out = m;
  return true;
}

}  // namespace hardware::intel_gen8

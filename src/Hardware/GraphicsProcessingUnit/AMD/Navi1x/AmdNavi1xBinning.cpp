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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xBinning.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace bm = st::en::BinningMode;
static_assert(st::kPaScBinnerCntl0 == 0x028C44 && bm::kBinningAllowed == 0 && bm::kDisableBinningUseNewSc == 2, "11.13 binner");

// The tag budgets of rule 3: tags and tag sizes in bytes.
constexpr uint32_t kColourTags = 31, kColourTagBytes = 1024;
constexpr uint32_t kFmaskTags = 44, kFmaskTagBytes = 256;
constexpr uint32_t kDepthTags = 312, kDepthTagBytes = 64;
constexpr uint32_t kDepthCostPerSample = 5, kStencilCostPerSample = 1;
// The FMASK cost per target, by log2(fragments) and log2(samples) (radeonsi's table; the document names it without its values, see
// the status file).
constexpr uint8_t kFmaskCost[4][5] = {
    {0, 1, 1, 1, 2},
    {0, 1, 1, 2, 4},
    {0, 1, 1, 4, 8},
    {0, 1, 2, 4, 8},
};
// Rule 1: 128 wide, 64 high when the smallest bytes per pixel among the bound targets exceeds 4.
constexpr uint32_t kOffBinSize = 128, kOffBinHeightWide = 64, kOffWideBytesPerPixel = 4;

bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
uint32_t log2_floor(uint64_t v) { return v == 0 ? 0u : 63u - static_cast<uint32_t>(__builtin_clzll(v)); }

bool samples_valid(const BinningState& s) {
  const bool fragments = power_of_two(s.fragments) & (s.fragments <= 8);
  const bool samples = power_of_two(s.samples) & (s.samples <= 16);
  const bool depth = power_of_two(s.depth_samples) & (s.depth_samples <= 16);
  return fragments & samples & depth & (s.fragments <= s.samples) & (s.render_backends != 0);
}

// (tags x n / p) x (tag size x p) with n render backends and p = max(n, GL2 channels), in integer arithmetic.
uint64_t budget(const BinningState& s, uint32_t tags, uint32_t tag_bytes) {
  const uint64_t n = s.render_backends;
  const uint64_t p = s.render_backends > s.tcc_blocks ? s.render_backends : s.tcc_blocks;
  return (tags * n / p) * (tag_bytes * p);
}

// 2^ceil(l/2) x 2^floor(l/2) for l = log2(budget / cost), at least the minimum and at most the field's 512.
BinSize size_from(uint64_t budget_bytes, uint64_t cost) {
  const uint32_t l = log2_floor(budget_bytes / (cost == 0 ? 1 : cost));
  const uint32_t wl = (l + 1) / 2 < 9 ? (l + 1) / 2 : 9u;
  const uint32_t hl = l / 2 < 9 ? l / 2 : 9u;
  BinSize b;
  b.width = 1u << wl;
  b.height = 1u << hl;
  b.width = b.width < kMinBinWidth ? kMinBinWidth : b.width;
  b.height = b.height < kMinBinHeight ? kMinBinHeight : b.height;
  return b;
}

}  // namespace

Optional<uint32_t> bin_size_fields(BinSize size) {
  auto axis = [](uint32_t v, driver::RegisterField small, driver::RegisterField extend, uint32_t* out) {
    if (v == 16) {
      *out |= small.place(1);
      return true;
    }
    if (!power_of_two(v) || v < 32 || v > kMaxBinSize) [[unlikely]] return false;
    *out |= extend.place(log2_floor(v) - 5);
    return true;
  };
  uint32_t fields = 0;
  if (!axis(size.width, st::kPaScBinnerCntl0_BinSizeX, st::kPaScBinnerCntl0_BinSizeXExtend, &fields) ||
      !axis(size.height, st::kPaScBinnerCntl0_BinSizeY, st::kPaScBinnerCntl0_BinSizeYExtend, &fields)) [[unlikely]] {
    return {};
  }
  return fields;
}

Optional<BinSize> colour_bin_size(const BinningState& s) {
  if (!samples_valid(s)) [[unlikely]] return {};
  const uint32_t mmrt = s.fragments == 1 ? 1 : (s.sample_shading ? s.fragments : 2);
  const uint32_t fragments_log2 = log2_floor(s.fragments), samples_log2 = log2_floor(s.samples);
  uint64_t colour = 0, fmask = 0;
  bool has_fmask = false;
  for (uint32_t i = 0; i < kMaxColourTargets; ++i) {
    const uint32_t bpp = s.colour_bytes_per_pixel[i];
    if (bpp == 0) continue;
    colour += uint64_t{bpp} * mmrt;
    const bool with_fmask = s.samples >= 2 && s.colour_fmask[i];
    fmask += with_fmask ? kFmaskCost[fragments_log2][samples_log2] : 0u;
    has_fmask |= with_fmask;
  }
  const BinSize c = size_from(budget(s, kColourTags, kColourTagBytes), colour);
  if (!has_fmask) return c;
  const BinSize f = size_from(budget(s, kFmaskTags, kFmaskTagBytes), fmask);
  return f.area() < c.area() ? f : c;
}

Optional<BinSize> depth_bin_size(const BinningState& s) {
  if (!samples_valid(s)) [[unlikely]] return {};
  if (!s.depth_bound) return BinSize{kMaxBinSize, kMaxBinSize};
  const uint64_t cost = uint64_t{(s.depth_test ? kDepthCostPerSample : 0u) + (s.stencil_test ? kStencilCostPerSample : 0u)} * s.depth_samples;
  return size_from(budget(s, kDepthTags, kDepthTagBytes), cost);
}

bool binning_forced_off(const BinningState& s) {
  return (s.render_backends > 4) & s.ps_can_kill & s.early_depth & s.depth_bound & s.depth_write;
}

Optional<uint32_t> binner_cntl_0(const BinningState& s) {
  if (!samples_valid(s)) [[unlikely]] return {};
  const uint32_t common = st::kPaScBinnerCntl0_DisableStartOfPrim.place(1) | st::kPaScBinnerCntl0_FpovsPerBatch.place(kBinningFpovsPerBatch) |
                          st::kPaScBinnerCntl0_OptimalBinSelection.place(!s.bottom_edge_rule) |
                          st::kPaScBinnerCntl0_FlushOnBinningTransition.place(1);
  if (!s.binning || binning_forced_off(s)) {
    uint32_t smallest = 0;
    for (uint8_t bpp : s.colour_bytes_per_pixel) {
      if (bpp != 0 && (smallest == 0 || bpp < smallest)) smallest = bpp;
    }
    const BinSize off{kOffBinSize, smallest > kOffWideBytesPerPixel ? kOffBinHeightWide : kOffBinSize};
    return st::kPaScBinnerCntl0_BinningMode.place(bm::kDisableBinningUseNewSc) | *bin_size_fields(off) | common;
  }
  const BinSize c = *colour_bin_size(s), d = *depth_bin_size(s);
  const BinSize size = c.area() < d.area() ? c : d;
  const Optional<uint32_t> fields = bin_size_fields(size);
  if (!fields) [[unlikely]] return {};
  // One context state and one persistent state per bin (count - 1 = 0): more caused hangs.
  return st::kPaScBinnerCntl0_BinningMode.place(bm::kBinningAllowed) | *fields | st::kPaScBinnerCntl0_ContextStatesPerBin.place(0) |
         st::kPaScBinnerCntl0_PersistentStatesPerBin.place(0) | common;
}

}  // namespace hardware::amd_navi1x

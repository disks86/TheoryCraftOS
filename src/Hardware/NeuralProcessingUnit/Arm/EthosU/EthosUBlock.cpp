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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUBlock.hpp"

namespace hardware::ethos_u {

namespace {

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
constexpr uint64_t ceil_div(uint64_t v, uint64_t d) { return (v + d - 1) / d; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

// U55.md 1: per MAC configuration of the U55 (the U65 is the 256 row, per core). Sizes are W x H x D.
struct ShramConfig {
  uint32_t macs;
  uint32_t ublock_w, ublock_h, ublock_d;     // OFM micro-block = minimum OFM block
  uint32_t ifm_ublock_w, ifm_ublock_h;       // IFM micro-block
  uint8_t ifm8, ifm16, ifm_ew8, ifm_ew16, ifm32, acc16, acc32, acc40;   // granules in banks
};
constexpr ShramConfig kShramConfigs[4] = {
    {32, 1, 1, 4, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4},
    {64, 1, 1, 8, 1, 1, 2, 2, 2, 2, 4, 4, 4, 8},
    {128, 2, 1, 8, 2, 1, 4, 4, 4, 4, 8, 4, 8, 12},
    {256, 2, 2, 8, 2, 2, 8, 8, 8, 8, 16, 8, 16, 20},
};
inline constexpr uint32_t kU65BlockMaxW = 64, kU65BlockMaxH = 32, kU65BlockMaxD = 128;   // 11.2, U55.md 1
inline constexpr uint32_t kBankBytes = 1024;
inline constexpr uint32_t kKernelSplit = 8;                                               // 11.2: sub-kernels of at most 8x8

// 11.3, 11.8: the U85 configurations this file drives (one weight decoder).
struct U85MicroBlock {
  uint32_t h, w, d;
  uint8_t value;   // ACC_FORMAT.microblock: height and width (11.3)
  // IFM allocation-unit depths of 11.8 for IFM block depth x bits <= 128, 129-256, > 256 (before the 128 / bits factor).
  uint32_t au_depth[3];
};
struct U85Config {
  uint32_t macs;
  uint32_t ifm_ram, acc_ram;
  U85MicroBlock blocks[3];
  uint32_t count;
};
constexpr U85Config kU85Configs[2] = {
    {128, 8192, 8192, {{1, 2, 8, 1, {1, 2, 2}}, {1, 1, 16, 0, {1, 2, 2}}, {}}, 2},
    {256, 16384, 16384, {{1, 2, 16, 1, {1, 2, 4}}, {1, 4, 8, 2, {1, 2, 4}}, {2, 2, 8, 3, {1, 2, 4}}}, 3},
};
inline constexpr uint32_t kU85BlockMaxW = 128, kU85BlockMaxH = 128, kU85BlockMaxD = 1024;   // 11.2 (Vela)
inline constexpr uint32_t kU85BlocksInRam = 2;
inline constexpr uint32_t kU85SplitDepth = 16;

// Candidate block sizes: multiples of `unit` up to the dimension (rounded up to the unit) and `most`; a subset when there are many.
uint32_t candidates(uint32_t dimension, uint32_t unit, uint32_t most, uint32_t* out) {
  static constexpr uint32_t kMultiples[] = {1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 112, 128};
  const uint32_t limit = min_u32(static_cast<uint32_t>(align_up(dimension, unit)), most / unit * unit);
  const uint32_t count = limit / unit;
  uint32_t n = 0;
  for (uint32_t m : kMultiples) {
    if (m > count) break;
    out[n++] = m * unit;
  }
  if (n == 0 || out[n - 1] != count * unit) out[n++] = count * unit;
  return n;
}

const ShramConfig* shram_config(const Identity& identity) {
  const uint32_t macs = identity.product == Product::U65 ? 256 : identity.macs();
  for (const ShramConfig& c : kShramConfigs) {
    if (c.macs == macs) return &c;
  }
  return nullptr;
}

const U85Config* u85_config(const Identity& identity) {
  if (identity.weight_decoders > 1) return nullptr;
  for (const U85Config& c : kU85Configs) {
    if (c.macs == identity.macs()) return &c;
  }
  return nullptr;
}

bool equal_depth(OperationKind kind) { return kind != OperationKind::Convolution; }

// The IFM block for an OFM block (U55.md 2): rows needed with at most one sub-kernel, bounded by what the whole OFM needs, aligned to `unit`.
uint32_t ifm_extent(uint32_t block, uint32_t whole, uint32_t stride, uint32_t kernel, uint32_t pads, bool upscale, uint32_t unit) {
  const uint32_t for_block = ifm_rows_needed(block, stride, min_u32(kKernelSplit, kernel), upscale);
  const uint32_t needed_whole = ifm_rows_needed(whole, stride, kernel, upscale);
  const uint32_t for_whole = needed_whole > pads ? needed_whole - pads : 1;
  return static_cast<uint32_t>(align_up(min_u32(for_block, for_whole), unit));
}

uint32_t u65_ifm_depth(const BlockProblem& p, uint32_t ofm_block_depth) {
  if (equal_depth(p.kind)) return ofm_block_depth;
  if (element_bytes(p.ifm_type) == 2) return static_cast<uint32_t>(align_up(min_u32(16, p.ifm_depth), 4));
  return static_cast<uint32_t>(align_up(min_u32(p.part_kernel ? 16 : 32, p.ifm_depth), 8));
}

uint32_t accumulator_bits(const BlockProblem& p) {
  const bool wide = element_bytes(p.ifm_type) == 2 && p.scaled && (p.kind != OperationKind::Pooling || p.reduce_sum);
  return wide ? 40 : 32;
}

uint64_t fetch_cost(const BlockProblem& p, const BlockConfig& c) {
  const uint64_t blocks_hw = ceil_div(p.ofm_height, c.ofm_height) * ceil_div(p.ofm_width, c.ofm_width);
  const uint64_t blocks_d = ceil_div(p.ofm_depth, c.ofm_depth);
  if (p.kind == OperationKind::Elementwise) return blocks_hw * blocks_d;
  const uint64_t ifm_depth = p.kind == OperationKind::Convolution ? p.ifm_depth : c.ofm_depth;
  const uint64_t ifm_fetch = blocks_hw * blocks_d * c.ifm_width * c.ifm_height * ifm_depth;
  uint64_t weights = 0;
  if (p.kind == OperationKind::Convolution) weights = uint64_t{p.kernel_height} * p.kernel_width * p.ifm_depth * p.ofm_depth;
  if (p.kind == OperationKind::Depthwise) weights = uint64_t{p.kernel_height} * p.kernel_width * p.ofm_depth;
  return ifm_fetch + blocks_hw * weights;
}

bool problem_valid(const BlockProblem& p) {
  return p.ofm_height - 1 < kMaxMapDimension && p.ofm_width - 1 < kMaxMapDimension && p.ofm_depth - 1 < kMaxMapDimension &&
         p.ifm_depth - 1 < kMaxMapDimension && p.kernel_height - 1 < 65536 && p.kernel_width - 1 < 65536 && p.stride_x - 1 < 3 && p.stride_y - 1 < 3;
}

BlockError choose_u65(const Identity& identity, const BlockProblem& p, BlockConfig* out) {
  const ShramConfig* sc = shram_config(identity);
  if (!sc) [[unlikely]] return BlockError::Unsupported;
  uint32_t ws[32], hs[32], ds[32];
  const uint32_t nw = candidates(p.ofm_width, sc->ublock_w, kU65BlockMaxW, ws);
  const uint32_t nh = candidates(p.ofm_height, sc->ublock_h, kU65BlockMaxH, hs);
  const uint32_t nd = candidates(p.ofm_depth, sc->ublock_d, kU65BlockMaxD, ds);
  uint64_t best = UINT64_MAX;
  for (uint32_t id = nd; id-- > 0;) {
    const uint32_t d = ds[id];
    // 11.2: a depth that is not a multiple of 16 only when the whole OFM depth fits in one block.
    if (d % 16 != 0 && d < p.ofm_depth) continue;
    for (uint32_t iw = nw; iw-- > 0;) {
      for (uint32_t ih = nh; ih-- > 0;) {
        BlockConfig c;
        c.ofm_width = ws[iw];
        c.ofm_height = hs[ih];
        c.ofm_depth = d;
        c.weight_ublock_depth = sc->ublock_d;
        if (!shram_layout(identity, p, &c)) continue;
        const uint64_t cost = fetch_cost(p, c);
        if (cost < best) {
          best = cost;
          *out = c;
        }
      }
    }
  }
  return best == UINT64_MAX ? BlockError::NoFit : BlockError::None;
}

// 11.3: the micro-block Mesa picks on U85.
const U85MicroBlock* pick_microblock(const U85Config& cfg, const BlockProblem& p) {
  const bool eight_bit = element_bytes(p.ifm_type) == 1;
  const bool one_by_one = p.kernel_height == 1 && p.kernel_width == 1;
  const U85MicroBlock* best = nullptr;
  uint64_t best_waste = UINT64_MAX;
  for (uint32_t k = 0; k < cfg.count; ++k) {
    const U85MicroBlock& u = cfg.blocks[k];
    const bool deep = u.d == 16;
    bool allowed = true;
    if (p.kind == OperationKind::Pooling && one_by_one && !p.reduce_sum) allowed = deep;
    else if (p.reduce_sum) allowed = !deep;
    else if (eight_bit && (p.kind == OperationKind::Depthwise || p.kind == OperationKind::Pooling)) allowed = deep;
    else if (p.kind == OperationKind::Convolution && ((one_by_one && p.part_kernel) || eight_bit)) allowed = !deep;
    if (!allowed) continue;
    const uint64_t rounded = align_up(p.ofm_height, u.h) * align_up(p.ofm_width, u.w) * align_up(p.ofm_depth, u.d);
    const uint64_t waste = rounded - uint64_t{p.ofm_height} * p.ofm_width * p.ofm_depth;
    const bool tie_smaller = waste == best_waste && best && p.kind == OperationKind::Convolution && one_by_one && u.d < best->d;
    if (waste < best_waste || tie_smaller) {
      best_waste = waste;
      best = &u;
    }
  }
  return best;
}

BlockError choose_u85(const Identity& identity, const BlockProblem& p, BlockConfig* out) {
  const U85Config* cfg = u85_config(identity);
  if (!cfg) [[unlikely]] return BlockError::Unsupported;
  const U85MicroBlock* u = pick_microblock(*cfg, p);
  if (!u) [[unlikely]] return BlockError::NoFit;
  const uint32_t ifm_bits = 8 * element_bytes(p.ifm_type);
  // Formats 2.2 / Mesa: the IFM block depth of a convolution's weight order.
  uint32_t conv_ifm_block_depth = 64;
  if (p.part_kernel) conv_ifm_block_depth = 16;
  else if (ifm_bits == 32 || (cfg->macs <= 256 && u->d == 16)) conv_ifm_block_depth = 32;
  uint32_t ws[32], hs[32], ds[32];
  const uint32_t nw = candidates(p.ofm_width, u->w, kU85BlockMaxW, ws);
  const uint32_t nh = candidates(p.ofm_height, u->h, kU85BlockMaxH, hs);
  const uint32_t nd = candidates(p.ofm_depth, u->d, kU85BlockMaxD, ds);
  uint64_t best = UINT64_MAX;
  for (uint32_t id = nd; id-- > 0;) {
    const uint32_t d = ds[id];
    if (d < p.ofm_depth && d % kU85SplitDepth != 0) continue;
    for (uint32_t iw = nw; iw-- > 0;) {
      for (uint32_t ih = nh; ih-- > 0;) {
        BlockConfig c;
        c.ofm_width = ws[iw];
        c.ofm_height = hs[ih];
        c.ofm_depth = d;
        c.microblock = u->value;
        c.ublock_width = u->w;
        c.ublock_height = u->h;
        c.ublock_depth = u->d;
        c.weight_ublock_depth = u->d;
        c.ifm_width = ifm_extent(c.ofm_width, p.ofm_width, p.stride_x, p.kernel_width, p.pad_left + p.pad_right, p.upscale, 1);
        c.ifm_height = ifm_extent(c.ofm_height, p.ofm_height, p.stride_y, p.kernel_height, p.pad_top + p.pad_bottom, p.upscale, 1);
        c.ifm_block_depth = equal_depth(p.kind) ? d : conv_ifm_block_depth;
        c.ifm_depth = equal_depth(p.kind) ? d : min_u32(conv_ifm_block_depth, p.ifm_depth);
        if (p.kind != OperationKind::Elementwise) {
          const uint32_t column = c.ifm_depth * ifm_bits <= 128 ? 0 : c.ifm_depth * ifm_bits <= 256 ? 1 : 2;
          const uint64_t au_depth = uint64_t{u->au_depth[column]} * 128 / ifm_bits;
          const uint64_t ifm_bytes = uint64_t{c.ifm_width} * c.ifm_height * align_up(c.ifm_depth, au_depth) * element_bytes(p.ifm_type) * kU85BlocksInRam;
          const uint64_t acc_bytes = uint64_t{c.ofm_width} * c.ofm_height * align_up(c.ofm_depth, 16) * 4 * kU85BlocksInRam;
          if (ifm_bytes > cfg->ifm_ram || acc_bytes > cfg->acc_ram) continue;
        }
        const uint64_t cost = fetch_cost(p, c);
        if (cost < best) {
          best = cost;
          *out = c;
        }
      }
    }
  }
  return best == UINT64_MAX ? BlockError::NoFit : BlockError::None;
}

}  // namespace

const char* block_error_name(BlockError error) {
  switch (error) {
    case BlockError::None: return "none";
    case BlockError::Unsupported: return "unsupported configuration";
    case BlockError::BadProblem: return "bad operation";
    case BlockError::NoFit: return "no block fits";
  }
  return "?";
}

bool choose_part_kernel(uint32_t ifm_depth, uint32_t kernel_elements) {
  if (ifm_depth <= 8) return true;
  // (ifm_depth / align(ifm_depth, 8)) * (kernel_elements / align(kernel_elements, 4)) >= ifm_depth / align(ifm_depth, 32), as exact fractions.
  const uint64_t a8 = align_up(ifm_depth, 8), k4 = align_up(kernel_elements, 4), a32 = align_up(ifm_depth, 32);
  // ifm * k / (a8 * k4) >= ifm / a32  <=>  k * a32 >= a8 * k4
  return uint64_t{kernel_elements} * a32 >= a8 * k4;
}

uint32_t ifm_rows_needed(uint32_t outputs, uint32_t stride, uint32_t kernel, bool upscale) {
  const uint64_t rows = (uint64_t{outputs} - 1) * stride + kernel;
  const uint64_t needed = upscale ? ceil_div(rows, 2) : rows;
  return needed > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(needed);
}

bool shram_layout(const Identity& identity, const BlockProblem& p, BlockConfig* c) {
  const ShramConfig* sc = shram_config(identity);
  if (!sc || identity.cores == 0) [[unlikely]] return false;
  const uint32_t banks = identity.shram_kib / identity.cores;
  c->ifm_width = ifm_extent(c->ofm_width, p.ofm_width, p.stride_x, p.kernel_width, p.pad_left + p.pad_right, p.upscale, sc->ifm_ublock_w);
  c->ifm_height = ifm_extent(c->ofm_height, p.ofm_height, p.stride_y, p.kernel_height, p.pad_top + p.pad_bottom, p.upscale, sc->ifm_ublock_h);
  c->ifm_depth = u65_ifm_depth(p, c->ofm_depth);
  const uint32_t es = element_bytes(p.ifm_type);
  const bool ew = p.kind == OperationKind::Elementwise;
  const uint32_t ifm_granule = es == 4 ? sc->ifm32 : ew ? (es == 2 ? sc->ifm_ew16 : sc->ifm_ew8) : (es == 2 ? sc->ifm16 : sc->ifm8);
  const uint64_t ifm_bytes = uint64_t{c->ifm_width} * c->ifm_height * align_up(uint64_t{c->ifm_depth} * es, 8);
  const uint64_t ifm_banks = align_up(2 * ceil_div(ifm_bytes, kBankBytes), ifm_granule);
  const uint32_t reserved = banks > 16 ? 2 : 0;
  const uint64_t lut_needed = p.lut_bytes ? (ceil_div(p.lut_bytes, kBankBytes) > 2 ? ceil_div(p.lut_bytes, kBankBytes) : 2) : 0;
  const uint64_t lut_banks = lut_needed > reserved ? lut_needed : reserved;
  if (lut_banks + 2 > banks) [[unlikely]] return false;
  if (ew) {
    const uint64_t top = banks - lut_banks;
    const uint64_t ifm2_banks = p.ifm2_tensor ? ifm_banks : 0;
    if (2 + ifm_banks + ifm2_banks > top) return false;
    c->ifm2_ib_start = static_cast<uint32_t>(2 + ifm_banks);
    c->ib_end = c->ab_start = static_cast<uint32_t>(top);
    c->acc_format = 0;
    return true;
  }
  const uint32_t bits = accumulator_bits(p);
  const uint32_t acc_granule = bits == 40 ? sc->acc40 : sc->acc32;
  const uint64_t acc_bytes = uint64_t{min_u32(p.ofm_height, c->ofm_height)} * min_u32(p.ofm_width, c->ofm_width) * align_up(c->ofm_depth, 8) * bits / 8;
  const uint64_t acc_banks = align_up(2 * ceil_div(acc_bytes, kBankBytes), acc_granule);
  const uint64_t ib_end = 2 + ifm_banks;
  if (acc_banks + lut_banks > banks) return false;
  const uint64_t ab_start = banks - lut_banks - acc_banks;
  if (ib_end > ab_start) return false;
  c->ib_end = static_cast<uint32_t>(ib_end);
  c->ab_start = static_cast<uint32_t>(ab_start);
  c->ifm2_ib_start = 0;
  c->acc_format = bits == 40 ? 1 : 0;
  return true;
}

BlockError choose_block(const Identity& identity, const BlockProblem& problem, BlockConfig* out) {
  if (!problem_valid(problem)) [[unlikely]] return BlockError::BadProblem;
  if (problem.ifm_type == ElementType::S32) [[unlikely]] return BlockError::Unsupported;   // 11.1: no 32-bit IFMs
  *out = BlockConfig{};
  return identity.product == Product::U85 ? choose_u85(identity, problem, out) : choose_u65(identity, problem, out);
}

}  // namespace hardware::ethos_u

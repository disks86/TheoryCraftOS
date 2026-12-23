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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Swizzle.hpp"

namespace hardware::amd_gfx9 {

namespace swizzle_bits {

uint64_t morton2d(uint64_t a, uint64_t b, uint32_t n) {
  uint64_t out = 0;
  for (uint32_t i = 0; i < n && i < 32; ++i) {
    out |= ((b >> i) & 1) << (2 * i);
    out |= ((a >> i) & 1) << (2 * i + 1);
  }
  return out;
}

uint64_t morton3d(uint64_t a, uint64_t b, uint64_t c, uint32_t n) {
  uint64_t out = 0;
  for (uint32_t i = 0; i < n && i < 21; ++i) {
    out |= ((c >> i) & 1) << (3 * i);
    out |= ((b >> i) & 1) << (3 * i + 1);
    out |= ((a >> i) & 1) << (3 * i + 2);
  }
  return out;
}

uint64_t reverse(uint64_t v, uint32_t n) {
  uint64_t out = 0;
  for (uint32_t i = 0; i < n && i < 64; ++i) out |= ((v >> i) & 1) << (n - 1 - i);
  return out;
}

static uint64_t low_bits(uint64_t v, uint32_t n) { return n >= 64 ? v : v & ((uint64_t{1} << n) - 1); }

uint64_t fold_xor_2d(uint64_t v, uint32_t n) { return low_bits(v, n) ^ reverse(v >> n, n); }

uint64_t de_mort(uint64_t v, uint32_t n) {
  uint64_t out = 0;
  for (uint32_t i = 0; i < n && 2 * i < 64; ++i) out |= ((v >> (2 * i)) & 1) << i;
  return out;
}

uint64_t fold_xor_3d(uint64_t v, uint32_t n) {
  return low_bits(v, n) ^ reverse(de_mort(v >> n, n), n) ^ reverse(de_mort(v >> (n + 1), n), n);
}

}  // namespace swizzle_bits

using namespace swizzle_bits;

namespace {

// Indexed by the mode value 0..32: kind, log2 block, XOR, PRT; `valid` false for the reserved values.
struct ModeRow {
  bool valid;
  SwizzleKind kind;
  uint8_t log2_block;
  bool xor_mode;
  bool prt;
};
constexpr ModeRow kModes[33] = {
    {true, SwizzleKind::kLinear, 0, false, false},
    {true, SwizzleKind::kS, 8, false, false},   {true, SwizzleKind::kD, 8, false, false},   {true, SwizzleKind::kR, 8, false, false},
    {true, SwizzleKind::kZ, 12, false, false},  {true, SwizzleKind::kS, 12, false, false},  {true, SwizzleKind::kD, 12, false, false},
    {true, SwizzleKind::kR, 12, false, false},  {true, SwizzleKind::kZ, 16, false, false},  {true, SwizzleKind::kS, 16, false, false},
    {true, SwizzleKind::kD, 16, false, false},  {true, SwizzleKind::kR, 16, false, false},
    {false, SwizzleKind::kLinear, 0, false, false}, {false, SwizzleKind::kLinear, 0, false, false},
    {false, SwizzleKind::kLinear, 0, false, false}, {false, SwizzleKind::kLinear, 0, false, false},
    {true, SwizzleKind::kZ, 16, true, true},    {true, SwizzleKind::kS, 16, true, true},    {true, SwizzleKind::kD, 16, true, true},
    {true, SwizzleKind::kR, 16, true, true},
    {true, SwizzleKind::kZ, 12, true, false},   {true, SwizzleKind::kS, 12, true, false},   {true, SwizzleKind::kD, 12, true, false},
    {true, SwizzleKind::kR, 12, true, false},   {true, SwizzleKind::kZ, 16, true, false},   {true, SwizzleKind::kS, 16, true, false},
    {true, SwizzleKind::kD, 16, true, false},   {true, SwizzleKind::kR, 16, true, false},
    {false, SwizzleKind::kLinear, 0, false, false}, {false, SwizzleKind::kLinear, 0, false, false},
    {false, SwizzleKind::kLinear, 0, false, false}, {false, SwizzleKind::kLinear, 0, false, false},
    {true, SwizzleKind::kLinear, 0, false, false},
};

constexpr uint8_t kMicro2dW[5] = {16, 16, 8, 8, 4};
constexpr uint8_t kMicro2dH[5] = {16, 8, 8, 4, 4};
constexpr uint8_t kMicro3dW[5] = {16, 8, 8, 8, 4};
constexpr uint8_t kMicro3dH[5] = {8, 8, 8, 4, 4};
constexpr uint8_t kMicro3dD[5] = {8, 8, 4, 4, 4};
constexpr uint8_t kBlock3dS[5][3] = {{16, 4, 4}, {8, 4, 4}, {4, 4, 4}, {2, 4, 4}, {1, 4, 4}};
constexpr uint8_t kBlock3dZ[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
// 11.5 step 5.
constexpr uint16_t kMipTailOffset256B[16] = {2048, 1024, 512, 256, 128, 64, 32, 16, 8, 6, 5, 4, 3, 2, 1, 0};
// 11.6, the bank XOR of a 4-bit bank field: elements of 32 bits or less, and larger ones.
constexpr uint8_t kBankXorSmall[16] = {0, 7, 4, 3, 8, 15, 12, 11, 1, 6, 5, 2, 9, 14, 13, 10};
constexpr uint8_t kBankXorLarge[16] = {0, 7, 8, 15, 4, 3, 12, 11, 1, 6, 9, 14, 5, 2, 13, 10};

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint32_t ceil_div(uint32_t value, uint32_t divisor) { return (value + divisor - 1) / divisor; }
constexpr uint32_t round_half(uint32_t x) { return (x >> 1) + (x & 1); }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint64_t bit_mask(uint32_t n) { return n >= 64 ? ~uint64_t{0} : (uint64_t{1} << n) - 1; }

uint32_t floor_log2(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

// "bits i-j of v at position p": the field v[i..j] shifted so that bit i lands on bit p.
constexpr uint64_t field_at(uint64_t v, uint32_t i, uint32_t j, uint32_t p) {
  return ((v >> i) & bit_mask(j - i + 1)) << p;
}
constexpr uint64_t bit(uint64_t v, uint32_t i) { return (v >> i) & 1; }

// 11.6, the micro-block offsets inside 256 bytes of the S, D and R kinds.
uint64_t micro_offset(SwizzleKind kind, uint32_t b, uint64_t x, uint64_t y) {
  const uint64_t xb = x << b;
  if (kind == SwizzleKind::kS) {
    uint64_t o = (xb & 0xF) | (y & 3) << 4;
    if (b < 3) {
      o |= (y & 4) << 4;
      o |= b == 0 ? (y & 8) << 4 : (xb & 0x10) << 3;
    } else {
      o |= (xb & 0x30) << 2;
    }
    return o;
  }
  if (kind == SwizzleKind::kD) {
    if (b == 4) return bit(x, 0) << 4 | bit(y, 0) << 5 | bit(x, 1) << 6 | bit(y, 1) << 7;
    const uint64_t t = field_at(x, 0, 2, b) | field_at(y, 1, 2, 3 + b) | field_at(x, 3, 3, 5 + b) | field_at(y, 3, 3, 6 + b);
    return (t & 0xF) | bit(y, 0) << 4 | ((t >> 4) & 7) << 5;
  }
  // R (b = 4 is refused by compute_layout).
  const uint64_t t = field_at(y, 0, 2, b) | field_at(x, 1, 2, 3 + b) | field_at(x, 3, 3, 5 + b) | field_at(y, 3, 3, 6 + b);
  uint64_t o = (t & 0xF) | bit(x, 0) << 4 | ((t >> 4) & 7) << 5;
  if (b == 3) o = (o & 0x3F) | field_at(x, 1, 2, 6);
  return o;
}

// 11.6 thick steps 2 and 3: the 1 KiB 3D micro offset.
uint64_t micro_offset_3d(SwizzleKind kind, uint32_t b, uint64_t x, uint64_t y, uint64_t z) {
  if (kind == SwizzleKind::kS) {
    uint64_t high;
    if (b <= 1) high = (z & 4) >> 2 | (y & 4) >> 1;
    else if (b == 2) high = (y & 4) >> 2 | (x & 4) >> 1;
    else if (b == 3) high = (x & 6) >> 1;
    else high = x & 3;
    const uint64_t xb = x << b;
    return high << 8 | (xb & 0xF) | (y & 3) << 4 | (z & 3) << 6;
  }
  uint64_t t, xh, yh, zh;
  const uint64_t x0 = bit(x, 0), x1 = bit(x, 1), x2 = bit(x, 2), y0 = bit(y, 0), y1 = bit(y, 1), z0 = bit(z, 0);
  switch (b) {
    case 0:
      t = x0 | y0 << 1 | x1 << 2 | y1 << 3 | (z & 3) << 4 | x2 << 6;
      xh = x >> 3, yh = y >> 2, zh = z >> 2;
      break;
    case 1:
      t = (x0 | y0 << 1 | x1 << 2 | y1 << 3) << 1 | (z & 3) << 5;
      xh = x >> 2, yh = y >> 2, zh = z >> 2;
      break;
    case 2:
      t = (x0 | y0 << 1 | x1 << 2 | z0 << 3) << 2 | y1 << 6;
      xh = x >> 2, yh = y >> 2, zh = z >> 1;
      break;
    case 3:
      t = (x0 | y0 << 1 | z0 << 2 | x1 << 3) << 3;
      xh = x >> 2, yh = y >> 1, zh = z >> 1;
      break;
    default:
      t = (x0 | y0 << 1 | z0 << 2) << 4;
      xh = x >> 1, yh = y >> 1, zh = z >> 1;
      break;
  }
  return t | ((morton3d(xh, yh, zh, 1) << 7) & 0x380);
}

// 11.5 step 9: whether the mip after one of (w, h, d) blocks is in the tail.
bool next_in_tail(bool thick, uint32_t n, uint32_t w, uint32_t h, uint32_t d) {
  if (!thick) return (n & 1) ? (w <= 2 && h == 1) : (w == 1 && h <= 2);
  switch (n % 3) {
    case 0: return w <= 2 && h == 1 && d <= 2;
    case 1: return w == 1 && h <= 2 && d <= 2;
    default: return w <= 2 && h <= 2 && d == 1;
  }
}

// Steps 2 and 4 of 11.6: replace the pipe and bank fields (from bit 8) with their folds.
template <uint64_t (*Fold)(uint64_t, uint32_t)>
uint64_t fold_pipe_bank(uint64_t o, uint32_t pipe_bits, uint32_t bank_bits) {
  const uint64_t v = o >> 8;
  const uint64_t pipe = Fold(v, pipe_bits);
  const uint64_t bank = Fold(v >> pipe_bits, bank_bits);
  const uint64_t field = bit_mask(pipe_bits + bank_bits) << 8;
  return (o & ~field) | pipe << 8 | bank << (8 + pipe_bits);
}

}  // namespace

SwizzleModeInfo swizzle_mode_info(uint32_t mode) {
  if (mode >= 33 || !kModes[mode].valid) [[unlikely]] {
    return {false, SwizzleKind::kLinear, 0, false, false};
  }
  const ModeRow& r = kModes[mode];
  return {true, r.kind, r.log2_block, r.xor_mode, r.prt};
}

AddrConfig addr_config(uint32_t gb_addr_config) {
  const GbAddrConfigFields f = decode_gb_addr_config(gb_addr_config);
  AddrConfig c;
  c.log2_pipes = static_cast<uint8_t>(f.log2_pipes);
  c.log2_shader_engines = static_cast<uint8_t>(f.log2_shader_engines);
  c.log2_banks = static_cast<uint8_t>(f.log2_banks);
  c.log2_rbs_per_se = static_cast<uint8_t>(f.log2_rbs_per_se);
  c.log2_max_compressed_frags = static_cast<uint8_t>(f.log2_max_compressed_frags);
  return c;
}

uint32_t pipe_xor_bits(const AddrConfig& config, uint32_t log2_block) {
  if (log2_block < 8) return 0;
  return min_u32(log2_block - 8, uint32_t{config.log2_pipes} + config.log2_shader_engines);
}

uint32_t bank_xor_bits(const AddrConfig& config, uint32_t log2_block) {
  if (log2_block < 8) return 0;
  return min_u32(log2_block - 8 - pipe_xor_bits(config, log2_block), config.log2_banks);
}

Optional<BlockDim> micro_block_2d(uint32_t log2_bpe) {
  if (log2_bpe > 4) [[unlikely]] {
    return {};
  }
  return BlockDim{kMicro2dW[log2_bpe], kMicro2dH[log2_bpe], 1};
}

Optional<BlockDim> micro_block_3d(uint32_t log2_bpe) {
  if (log2_bpe > 4) [[unlikely]] {
    return {};
  }
  return BlockDim{kMicro3dW[log2_bpe], kMicro3dH[log2_bpe], kMicro3dD[log2_bpe]};
}

Optional<BlockDim> block_256b_3d(SwizzleKind kind, uint32_t log2_bpe) {
  if (log2_bpe > 4 || (kind != SwizzleKind::kS && kind != SwizzleKind::kZ)) [[unlikely]] {
    return {};
  }
  const uint8_t* d = kind == SwizzleKind::kS ? kBlock3dS[log2_bpe] : kBlock3dZ[log2_bpe];
  return BlockDim{d[0], d[1], d[2]};
}

Optional<BlockDim> macro_block(SwizzleMode mode, uint32_t log2_bpe, uint32_t log2_samples, bool thick) {
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(mode));
  if (!info.valid || info.kind == SwizzleKind::kLinear || log2_bpe > 4 || log2_samples > 3) [[unlikely]] {
    return {};
  }
  const uint32_t n = info.log2_block;
  if (thick) {
    // 11.3: only the S and Z kinds of the 4 KiB and 64 KiB modes are thick, and thick surfaces are single-sample.
    if ((info.kind != SwizzleKind::kS && info.kind != SwizzleKind::kZ) || n < 12 || log2_samples != 0) [[unlikely]] {
      return {};
    }
    const uint32_t a = (n - 10) / 3, c = (n - 10) % 3;
    return BlockDim{uint32_t{kMicro3dW[log2_bpe]} << a, uint32_t{kMicro3dH[log2_bpe]} << (a + c / 2),
                    uint32_t{kMicro3dD[log2_bpe]} << (a + (c != 0 ? 1 : 0))};
  }
  const uint32_t k = n - 8;
  uint32_t width = uint32_t{kMicro2dW[log2_bpe]} << (k / 2);
  uint32_t height = uint32_t{kMicro2dH[log2_bpe]} << (k - k / 2);
  const uint32_t q = log2_samples / 2, r = log2_samples & 1;
  if (n & 1) {
    width >>= q;
    height >>= q + r;
  } else {
    width >>= q + r;
    height >>= q;
  }
  return BlockDim{width, height, 1};
}

SurfaceStatus compute_layout(const AddrConfig& config, const SurfaceInput& input, SurfaceLayout* out) {
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(input.mode));
  if (!info.valid) [[unlikely]] {
    return SurfaceStatus::kBadMode;
  }
  const uint32_t b = input.log2_bpe, s = input.log2_samples;
  if (b > 4 || s > 3 || input.width == 0 || input.height == 0 || input.depth == 0 || input.width > kMaxDimension ||
      input.height > kMaxDimension || input.depth > kMaxDimension || input.mip_levels == 0 ||
      input.mip_levels > kMaxMipLevels) [[unlikely]] {
    return SurfaceStatus::kBadArgument;
  }
  uint32_t largest = max_u32(input.width, input.height);
  if (input.volume) largest = max_u32(largest, input.depth);
  if (input.mip_levels > floor_log2(largest) + 1) [[unlikely]] {
    return SurfaceStatus::kBadArgument;
  }
  SurfaceLayout l;
  l.input = input;
  l.info = info;
  const uint32_t levels = input.mip_levels;
  for (uint32_t m = 0; m < levels; ++m) {
    MipInfo& mip = l.mips[m];
    mip.width = max_u32(1, input.width >> m);
    mip.height = max_u32(1, input.height >> m);
    mip.depth = input.volume ? max_u32(1, input.depth >> m) : 1;
  }

  if (info.kind == SwizzleKind::kLinear) {
    if (s != 0) [[unlikely]] {
      return SurfaceStatus::kUnsupported;   // linear surfaces are single-sample
    }
    // 11.5 step 4: the pitch is aligned to 256 bytes (LINEAR_GENERAL: 1 element); the mips are stacked vertically.
    const uint32_t pitch_align = input.mode == SwizzleMode::kLinearGeneral ? 1 : (256u >> b);
    l.pitch = align_up(input.width, pitch_align);
    l.height = input.height;
    l.depth = input.depth;
    uint32_t row = 0;
    for (uint32_t m = 0; m < levels; ++m) {
      l.mips[m].linear_row = row;
      row += l.mips[m].height;
    }
    l.chain_pitch = l.pitch;
    l.chain_height = row;
    l.chain_depth = input.depth;
    l.first_tail_mip = levels;
    l.epitch = (levels > 1 ? l.chain_height : l.pitch) - 1;
    l.pitch_blocks = 1;
    l.height_blocks = 1;
    l.depth_blocks = input.depth;
    l.slice_bytes = (uint64_t{l.chain_pitch} * l.chain_height) << b;
    l.total_bytes = l.slice_bytes * input.depth;
    l.base_alignment = 256;
    *out = l;
    return SurfaceStatus::kOk;
  }

  const uint32_t n = info.log2_block;
  // 11.3: R modes and 256-byte modes cannot be thick and have no 3D form; 3D and thick surfaces are single-sample. The R micro
  // block of 11.6 is not defined for 16-byte elements. A 256-byte block cannot hold the mip tail of 11.5 step 5 (gap G-256BMIP).
  if (input.volume && (info.kind == SwizzleKind::kR || n == 8 || s != 0)) [[unlikely]] {
    return SurfaceStatus::kUnsupported;
  }
  if ((info.kind == SwizzleKind::kR && b == 4) || (n == 8 && levels > 1)) [[unlikely]] {
    return SurfaceStatus::kUnsupported;
  }
  const bool thick = input.volume && (info.kind == SwizzleKind::kS || info.kind == SwizzleKind::kZ);
  const Optional<BlockDim> block = macro_block(input.mode, b, s, thick);
  if (!block.has_value()) [[unlikely]] {
    return SurfaceStatus::kUnsupported;
  }
  l.thick = thick;
  l.block = *block;
  const uint32_t bw = l.block.width, bh = l.block.height, bd = l.block.depth;

  // Steps 1 and 2.
  l.pitch = align_up(input.width, bw);
  if ((info.kind == SwizzleKind::kD || info.kind == SwizzleKind::kR) && levels == 1 && s == 0 && !input.volume) {
    l.pitch = align_up(input.width, max_u32(bw, 32));
  }
  l.height = align_up(input.height, bh);
  l.depth = thick ? align_up(input.depth, bd) : input.depth;
  const uint32_t w0 = l.pitch / bw, h0 = l.height / bh, d0 = thick ? l.depth / bd : 1;

  // Step 6.
  if (thick) {
    if (w0 < h0 && h0 >= d0) l.major = MipMajor::kY;
    else if (w0 >= h0 && w0 >= d0) l.major = MipMajor::kX;
    else l.major = MipMajor::kZ;
  } else {
    l.major = w0 < h0 ? MipMajor::kY : MipMajor::kX;
  }

  // Step 5: the tail block's dimensions.
  uint32_t tail_w = bw, tail_h = bh, tail_d = bd;
  if (thick) {
    const uint32_t which = n % 3;
    if (which == 0) tail_h >>= 1;
    else if (which == 1) tail_w >>= 1;
    else tail_d >>= 1;
  } else if (n & 1) {
    tail_h >>= 1;
  } else {
    tail_w >>= 1;
  }

  // Step 9, keeping each mip's extent in blocks (the halved block counts the walk uses) for the chain size.
  uint32_t extent_x = w0, extent_y = h0, extent_z = d0;
  l.first_tail_mip = levels;
  const MipInfo& top = l.mips[0];
  const bool mip0_in_tail = levels > 1 && top.width <= tail_w && top.height <= tail_h && (!thick || top.depth <= tail_d);
  if (mip0_in_tail) {
    l.first_tail_mip = 0;
  } else {
    uint32_t x = 0, y = 0, z = 0, w = w0, h = h0, d = d0;
    for (uint32_t i = 1; i < levels; ++i) {
      if (i == 1 || i == 3) {
        if (l.major == MipMajor::kY) x += w;
        else y += h;
      } else if (l.major == MipMajor::kX) {
        x += w;
      } else if (l.major == MipMajor::kY) {
        y += h;
      } else {
        z += d;
      }
      const bool tail = next_in_tail(thick, n, w, h, d);
      w = round_half(w);
      h = round_half(h);
      d = thick ? round_half(d) : 1;
      if (tail) {
        l.first_tail_mip = i;
        for (uint32_t j = i; j < levels; ++j) {
          l.mips[j].x = x;
          l.mips[j].y = y;
          l.mips[j].z = z;
        }
        extent_x = max_u32(extent_x, x + 1);
        extent_y = max_u32(extent_y, y + 1);
        extent_z = max_u32(extent_z, z + 1);
        break;
      }
      l.mips[i].x = x;
      l.mips[i].y = y;
      l.mips[i].z = z;
      extent_x = max_u32(extent_x, x + w);
      extent_y = max_u32(extent_y, y + h);
      extent_z = max_u32(extent_z, z + d);
    }
  }
  for (uint32_t j = l.first_tail_mip; j < levels; ++j) {
    const uint32_t index = j - l.first_tail_mip + 20 - n;
    if (index >= 16) [[unlikely]] {
      return SurfaceStatus::kUnsupported;   // more mips in the tail than step 5's table places
    }
    l.mips[j].in_tail = true;
    l.mips[j].tail_offset = uint32_t{kMipTailOffset256B[index]} * 256;
  }

  // Steps 7 and 8. The padding of step 7 is applied as written (it can reserve room for a mip 3 the surface does not have); the
  // extents of the step 9 positions are a floor, so that every mip lies inside the chain whatever the shape (and they are the only
  // rule for a Z-major chain, whose padding step 7 does not give).
  if (l.first_tail_mip == 0) {
    l.chain_pitch = tail_w;
    l.chain_height = tail_h;
    l.chain_depth = thick ? tail_d : input.depth;
  } else {
    uint32_t chain_w = w0, chain_h = h0;
    if (levels > 1 && l.major != MipMajor::kZ) {
      uint32_t pad = round_half(l.major == MipMajor::kY ? w0 : h0);
      if (pad == 1 && l.first_tail_mip > 2) ++pad;
      if (l.major == MipMajor::kY) chain_w += pad;
      else chain_h += pad;
    }
    l.chain_pitch = max_u32(chain_w, extent_x) * bw;
    l.chain_height = max_u32(chain_h, extent_y) * bh;
    l.chain_depth = thick ? extent_z * bd : input.depth;
  }
  const bool height_form = l.major == MipMajor::kX || l.first_tail_mip == 0;
  l.epitch = (height_form ? l.chain_height : l.chain_pitch) - 1;

  // Step 10, in whole blocks.
  l.pitch_blocks = ceil_div(l.chain_pitch, bw);
  l.height_blocks = ceil_div(l.chain_height, bh);
  l.depth_blocks = thick ? ceil_div(l.chain_depth, bd) : input.depth;
  l.slice_bytes = (uint64_t{l.pitch_blocks} * l.height_blocks) << n;
  l.total_bytes = l.slice_bytes * l.depth_blocks;

  // Step 3.
  l.base_alignment = info.xor_mode ? (1u << n) : 256u;
  if (input.with_metadata) {
    l.base_alignment = max_u32(l.base_alignment, 256u << (uint32_t{config.log2_pipes} + config.log2_shader_engines));
  }
  if (info.prt) l.base_alignment = max_u32(l.base_alignment, 65536);
  *out = l;
  return SurfaceStatus::kOk;
}

SurfaceStatus element_address(const AddrConfig& config, const SurfaceLayout& layout, const ElementCoord& coord,
                              uint32_t pipe_bank_xor, uint64_t* address) {
  const SurfaceInput& in = layout.input;
  if (coord.mip >= in.mip_levels || coord.mip >= kMaxMipLevels) [[unlikely]] {
    return SurfaceStatus::kBadArgument;
  }
  const MipInfo& mip = layout.mips[coord.mip];
  const uint32_t z_limit = in.volume ? mip.depth : in.depth;
  if (coord.x >= mip.width || coord.y >= mip.height || coord.z >= z_limit || coord.sample >= (1u << in.log2_samples)) [[unlikely]] {
    return SurfaceStatus::kBadArgument;
  }
  const uint32_t b = in.log2_bpe;
  const uint64_t x = coord.x, y = coord.y, z = coord.z, sample = coord.sample;
  if (layout.info.kind == SwizzleKind::kLinear) {
    *address = z * layout.slice_bytes + (((uint64_t{mip.linear_row} + y) * layout.chain_pitch + x) << b);
    return SurfaceStatus::kOk;
  }

  const uint32_t n = layout.info.log2_block;
  const uint32_t pipe_bits = layout.info.xor_mode ? pipe_xor_bits(config, n) : 0;
  const uint32_t bank_bits = layout.info.xor_mode ? bank_xor_bits(config, n) : 0;
  const uint32_t s = in.log2_samples;
  uint64_t o;
  if (layout.thick) {
    const BlockDim micro = BlockDim{kMicro3dW[b], kMicro3dH[b], kMicro3dD[b]};
    o = morton3d(x / micro.width, y / micro.height, z / micro.depth, 8) << 10 | micro_offset_3d(layout.info.kind, b, x, y, z);
    if (layout.info.xor_mode) {
      if (layout.info.prt) o &= bit_mask(n);
      o = fold_pipe_bank<fold_xor_3d>(o, pipe_bits, bank_bits);
    }
  } else {
    if (layout.info.kind == SwizzleKind::kZ) {
      if (b == 0 || b == 2) {
        const uint32_t level = 6 - b, m = level / 2;
        o = morton2d(y, x, m) | morton2d(x >> m, y >> m, 9) << level;
      } else {
        o = morton2d(y, x, 13);
      }
      o = (o << s) | sample;
      o <<= b;
    } else {
      o = micro_offset(layout.info.kind, b, x, y) | morton2d(x / kMicro2dW[b], y / kMicro2dH[b], 12) << 8;
      const uint32_t sample_shift = n - s;
      if (layout.info.xor_mode && !layout.info.prt) o ^= sample << sample_shift;
      else o = (o & bit_mask(sample_shift)) | sample << sample_shift;
    }
    if (layout.info.xor_mode) {
      if (layout.info.prt) o &= bit_mask(n);
      o = fold_pipe_bank<fold_xor_2d>(o, pipe_bits, bank_bits);
    }
  }
  o |= mip.tail_offset;
  if (!layout.thick && layout.info.xor_mode && !layout.info.prt && s == 0) {
    o ^= reverse(z, pipe_bits) << 8;
    o ^= reverse(z >> pipe_bits, bank_bits) << (8 + pipe_bits);
  }
  if (layout.info.xor_mode) {
    o ^= (uint64_t{pipe_bank_xor} & bit_mask(pipe_bits)) << 8;
    o ^= (uint64_t{pipe_bank_xor} >> pipe_bits) << (8 + pipe_bits);
  }
  o &= bit_mask(n);

  const uint64_t pitch_blocks = layout.pitch_blocks, slice_blocks = pitch_blocks * layout.height_blocks;
  const uint64_t zb = layout.thick ? z / layout.block.depth + mip.z : z;
  const uint64_t block_index = zb * slice_blocks + (y / layout.block.height + mip.y) * pitch_blocks + (x / layout.block.width + mip.x);
  *address = o | block_index << n;
  return SurfaceStatus::kOk;
}

uint32_t pipe_bank_xor(const AddrConfig& config, SwizzleMode mode, uint32_t log2_bpe, uint32_t surface_index) {
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(mode));
  if (!info.valid || !info.xor_mode) return 0;
  const uint32_t pipe_bits = pipe_xor_bits(config, info.log2_block);
  const uint32_t bank_bits = bank_xor_bits(config, info.log2_block);
  if (bank_bits == 0) return 0;
  const uint32_t index = surface_index & ((1u << bank_bits) - 1);
  uint32_t bank;
  if (bank_bits == 4) {
    bank = log2_bpe <= 2 ? kBankXorSmall[index] : kBankXorLarge[index];
  } else {
    bank = (index * max_u32(1, (1u << (bank_bits - 1)) - 1)) & ((1u << bank_bits) - 1);
  }
  return bank << pipe_bits;
}

uint32_t slice_pipe_bank_xor(const AddrConfig& config, SwizzleMode mode, uint32_t pipe_bank_xor, uint32_t slice) {
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(mode));
  if (!info.valid || !info.xor_mode) return 0;
  const uint32_t pipe_bits = pipe_xor_bits(config, info.log2_block);
  const uint32_t bank_bits = bank_xor_bits(config, info.log2_block);
  const uint64_t slice_xor = reverse(slice, pipe_bits) | reverse(uint64_t{slice} >> pipe_bits, bank_bits) << pipe_bits;
  return pipe_bank_xor ^ static_cast<uint32_t>(slice_xor);
}

}  // namespace hardware::amd_gfx9

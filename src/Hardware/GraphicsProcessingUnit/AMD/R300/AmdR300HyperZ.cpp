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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300HyperZ.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FloatBits.hpp"

namespace hardware::amd_r300 {

namespace h = hyperz_reg;

namespace {

// Indexed by pipes - 1 (11.16).
constexpr uint8_t kZmaskBlockWidthTiles[4] = {4, 8, 12, 8};
constexpr uint8_t kZmaskBlockHeightTiles[4] = {4, 4, 4, 8};
constexpr uint8_t kHizAlignWidth[4] = {8, 32, 48, 32};
constexpr uint8_t kHizAlignHeight[4] = {8, 8, 8, 32};
constexpr uint8_t kCmaskBlockWidth[4] = {16, 32, 48, 32};
constexpr uint8_t kCmaskBlockHeight[4] = {16, 16, 16, 32};

constexpr bool pipes_ok(uint32_t pipes) { return pipes >= 1 && pipes <= 4; }
// Rounded up to a multiple of `unit` (not necessarily a power of two); the inputs are at most 16 bits wide.
constexpr uint32_t align_up(uint32_t value, uint32_t unit) { return (value + unit - 1) / unit * unit; }

}  // namespace

bool zmask_layout(const AmdR300Chip& chip, const HyperZTarget& target, ZmaskLayout* out) {
  const Capabilities& caps = chip.capabilities();
  if (caps.zmask_ram_dwords == 0 || !pipes_ok(target.pipes) || target.format != DepthFormat::Z24S8 ||
      target.micro == MicroTile::Linear || target.width == 0 || target.height == 0 || target.width > 0xFFFF || target.height > 0xFFFF)
      [[unlikely]] {
    return false;
  }
  ZmaskLayout layout;
  layout.compression_8x8 = caps.zcomp_8x8 && target.macro && target.samples <= 1;
  layout.tile = layout.compression_8x8 ? 8u : 4u;
  layout.block_width = kZmaskBlockWidthTiles[target.pipes - 1] * layout.tile;
  layout.block_height = kZmaskBlockHeightTiles[target.pipes - 1] * layout.tile;
  layout.aligned_width = align_up(target.width, layout.block_width);
  layout.aligned_height = align_up(target.height, layout.block_height);
  layout.dwords = (layout.aligned_width / layout.block_width) * (layout.aligned_height / layout.block_height);
  if (layout.dwords > uint32_t{caps.zmask_ram_dwords} * target.pipes) return false;
  *out = layout;
  return true;
}

bool hiz_layout(const AmdR300Chip& chip, const HyperZTarget& target, HizLayout* out) {
  const Capabilities& caps = chip.capabilities();
  const uint32_t stride = target.pitch_pixels != 0 ? target.pitch_pixels : target.width;
  if (caps.hiz_ram_dwords == 0 || !pipes_ok(target.pipes) || stride == 0 || target.height == 0 || stride > 0xFFFF ||
      target.height > 0xFFFF) [[unlikely]] {
    return false;
  }
  HizLayout layout;
  layout.aligned_stride = align_up(stride, kHizAlignWidth[target.pipes - 1]);
  layout.aligned_height = align_up(target.height, kHizAlignHeight[target.pipes - 1]);
  layout.dwords = layout.aligned_stride * layout.aligned_height / (64 * target.pipes);
  if (layout.dwords > caps.hiz_ram_dwords) return false;
  *out = layout;
  return true;
}

uint32_t cmask_dword_limit(uint32_t pipes) { return pipes <= 1 ? 5120u : 4096u * pipes; }

bool cmask_layout(const AmdR300Chip& chip, const CmaskTarget& target, CmaskLayout* out) {
  if (!chip.capabilities().cmask || !pipes_ok(target.pipes) || target.samples <= 1 || target.levels != 1 || target.width == 0 ||
      target.height == 0 || target.width > 0xFFFF || target.height > 0xFFFF) [[unlikely]] {
    return false;
  }
  CmaskLayout layout;
  layout.block_width = kCmaskBlockWidth[target.pipes - 1];
  layout.block_height = kCmaskBlockHeight[target.pipes - 1];
  layout.aligned_width = align_up(target.width, layout.block_width);
  layout.aligned_height = align_up(target.height, layout.block_height);
  layout.dwords = (layout.aligned_width / layout.block_width) * (layout.aligned_height / layout.block_height);
  if (layout.dwords > cmask_dword_limit(target.pipes)) return false;
  *out = layout;
  return true;
}

StateStatus encode_hyperz(const AmdR300Chip& chip, const HyperZState& state, HyperZRegisters* out) {
  const Capabilities& caps = chip.capabilities();
  const bool r500 = chip.r500_group();
  if ((state.zmask && caps.zmask_ram_dwords == 0) || (state.hiz && caps.hiz_ram_dwords == 0) ||
      (state.compression_8x8 && (!caps.zcomp_8x8 || !state.zmask)) || (state.hiz_reject_equal && !r500) ||
      state.zmask_pitch > 0x3FFF || state.hiz_pitch > 0x3FFF || static_cast<uint32_t>(state.hiz_mode) > 2) [[unlikely]] {
    return StateStatus::BadValue;
  }
  HyperZRegisters regs;
  regs.has_peq = chip.at_least(Family::RV350);
  if (state.zmask) {
    regs.zb_bw_cntl |= h::kFastFill | h::kReadCompression | h::kWriteCompression;
    if (r500) regs.zb_bw_cntl |= h::kPeqPacking | h::kCoveredPointerMask;
    regs.zmask_pitch = state.zmask_pitch;
    regs.gb_z_peq_config = state.compression_8x8 ? 1u : 0u;
  }
  regs.zb_bw_cntl |= state.clear_whole_lines ? h::kClearWholeLines : 0u;
  regs.sc_hyperz = h::kScHyperzAdjust2;
  if (state.hiz) {
    regs.hiz_pitch = state.hiz_pitch;
    if (state.hiz_mode != HizMode::Off) {
      const bool min = state.hiz_mode == HizMode::Min;
      regs.zb_bw_cntl |= h::kHizEnable | (min ? h::kHizMin : 0u) | (state.hiz_reject_equal ? h::kHizRejectEqual : 0u);
      regs.sc_hyperz |= h::kScHyperzEnable | (min ? 0u : h::kScHyperzMax);
    }
  }
  *out = regs;
  return StateStatus::Ok;
}

void append_hyperz(AmdR300CommandWriter& writer, const HyperZRegisters& regs) {
  writer.reg(h::kZbBwCntl, regs.zb_bw_cntl);
  writer.reg(h::kScHyperz, regs.sc_hyperz);
  if (regs.has_peq) writer.reg(h::kGbZPeqConfig, regs.gb_z_peq_config);
  const uint32_t zmask[] = {0, regs.zmask_pitch};
  writer.regs(h::kZbZmaskOffset, ArrayView<const uint32_t>(zmask, 2));
  writer.reg(h::kZbHizOffset, 0);
  writer.reg(h::kZbHizPitch, regs.hiz_pitch);
}

void append_zmask_decompress(AmdR300CommandWriter& writer) { writer.reg(h::kZbBwCntl, h::kFastFill | h::kReadCompression); }

bool depth_clear_value(DepthFormat format, uint32_t depth_f32, uint8_t stencil, uint32_t* out) {
  const uint32_t z = fbits::clamp01(depth_f32);
  switch (format) {
    case DepthFormat::Z24S8: {
      constexpr uint32_t k24 = 0x4B7FFFFF;   // 16777215.0
      const uint32_t depth = z == f32::kOne ? 0xFFFFFFu : fbits::to_unsigned_round(fbits::mul(z, k24), 24);
      *out = depth << 8 | stencil;
      return true;
    }
    case DepthFormat::Z16: {
      constexpr uint32_t k16 = 0x477FFF00;   // 65535.0
      *out = fbits::to_unsigned_round(fbits::mul(z, k16), 16);
      return true;
    }
    case DepthFormat::Z16Float13E3: break;
  }
  return false;
}

uint32_t combined_clear_value(uint32_t color, uint32_t bytes_per_pixel) {
  if (bytes_per_pixel == 2) return (color & 0xFFFFu) | (color & 0xFFFFu) << 16;
  return color;
}

uint32_t hiz_clear_value(uint32_t depth_f32) {
  constexpr uint32_t k255_5 = 0x437F8000;   // 255.5
  const uint32_t byte = fbits::to_unsigned_truncate(fbits::mul(fbits::clamp01(depth_f32), k255_5), 8);
  return byte * 0x01010101u;
}

StateStatus append_zmask_clear(AmdR300CommandWriter& writer, const ZmaskLayout& layout, uint32_t clear_value) {
  if (layout.dwords == 0) [[unlikely]] return StateStatus::BadValue;
  writer.reg(h::kZbDepthClearValue, clear_value);
  const uint32_t params[] = {0, layout.dwords, 0};
  writer.packet3(packet::kClearZmask, ArrayView<const uint32_t>(params, 3));
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

StateStatus append_hiz_clear(AmdR300CommandWriter& writer, const HizLayout& layout, uint32_t depth_f32) {
  if (layout.dwords == 0) [[unlikely]] return StateStatus::BadValue;
  const uint32_t value = hiz_clear_value(depth_f32);
  constexpr uint32_t kMaxPerPacket = 0x3FFF;
  for (uint32_t start = 0; start < layout.dwords; start += kMaxPerPacket) {
    const uint32_t left = layout.dwords - start;
    const uint32_t params[] = {start, left < kMaxPerPacket ? left : kMaxPerPacket, value};
    writer.packet3(packet::kClearHiz, ArrayView<const uint32_t>(params, 3));
  }
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

StateStatus append_cmask_clear(AmdR300CommandWriter& writer, const CmaskLayout& layout, uint32_t argb8888) {
  if (layout.dwords == 0) [[unlikely]] return StateStatus::BadValue;
  writer.reg(h::kRb3dColorClearValue, argb8888);
  const uint32_t params[] = {0, layout.dwords, 0};
  writer.packet3(packet::kClearCmask, ArrayView<const uint32_t>(params, 3));
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

StateStatus append_cmask_clear_fp16(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const CmaskLayout& layout,
                                    const uint32_t rgba_f32[4]) {
  if (layout.dwords == 0 || !chip.r500_group()) [[unlikely]] return StateStatus::BadValue;
  const uint32_t r = fbits::to_half(rgba_f32[0]), g = fbits::to_half(rgba_f32[1]), b = fbits::to_half(rgba_f32[2]);
  const uint32_t a = fbits::to_half(rgba_f32[3]);
  const uint32_t values[] = {r | a << 16, b | g << 16};
  writer.regs(h::kUsColorClearAr, ArrayView<const uint32_t>(values, 2));
  const uint32_t params[] = {0, layout.dwords, 0};
  writer.packet3(packet::kClearCmask, ArrayView<const uint32_t>(params, 3));
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

void append_cmask(AmdR300CommandWriter& writer, const CmaskLayout& layout) {
  writer.reg(h::kRb3dCmaskOffset0, 0);
  writer.reg(h::kRb3dCmaskPitch0, layout.aligned_width);
}

HizMode AmdR300HizTracker::evaluate(const HizInputs& inputs) {
  if (!inputs.depth_test) return HizMode::Off;
  const bool writes = inputs.depth_write;
  const CompareFunc f = inputs.func;
  // Conditions that disable HiZ for the draw; with depth writes the RAM no longer matches the buffer until the next clear.
  const bool disable = inputs.shader_writes_depth || inputs.stencil_may_change || inputs.exact_query ||
                       ((f == CompareFunc::NotEqual || f == CompareFunc::Always) && writes) || (f == CompareFunc::Equal && !r500_);
  if (disable) {
    if (writes) usable_ = false;
    return HizMode::Off;
  }
  if (!usable_) return HizMode::Off;
  HizMode wanted = HizMode::Off;
  switch (f) {
    case CompareFunc::Less:
    case CompareFunc::LessEqual: wanted = HizMode::Max; break;
    case CompareFunc::Greater:
    case CompareFunc::GreaterEqual: wanted = HizMode::Min; break;
    case CompareFunc::Equal: wanted = direction_ == HizMode::Off ? HizMode::Max : direction_; break;   // R500: either direction holds
    default: return HizMode::Off;                                                                       // never, or no writes
  }
  if (direction_ != HizMode::Off && wanted != direction_) {
    usable_ = false;
    return HizMode::Off;
  }
  direction_ = wanted;
  return wanted;
}

}  // namespace hardware::amd_r300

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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }
constexpr uint16_t lo16(uint32_t v) { return static_cast<uint16_t>(v & 0xffffu); }
constexpr uint16_t hi16(uint32_t v) { return static_cast<uint16_t>(v >> 16); }

uint32_t max_heads(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return evo1::kMaxHeads;
    case NvEvoFamily::Evo2: return evo2::kMaxHeads;
    case NvEvoFamily::NvDisplay: return nvd::kMaxHeads;
    default: return 0;
  }
}

}  // namespace

NvEvoStatus nv_evo_super_heads(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t stage, uint32_t head_mask, NvEvoSuperHeads& out) {
  out = NvEvoSuperHeads{};
  if (stage < 1 || stage > 3) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t heads = max_heads(chip);
  if (heads == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  if (chip.family == NvEvoFamily::Evo1) {
    const uint32_t flags = bar0.read32(evo1::kSupervisor);
    if (all_ones(flags)) [[unlikely]] return NvEvoStatus::DeviceLost;
    for (uint32_t h = 0; h < heads; ++h) {
      if (!(head_mask & (1u << h))) continue;
      // 0x20 << h counts only in stage 1; 0x80 << h in every stage; 0x200 << h is the clock change.
      const uint32_t affected = (0x80u << h) | (stage == 1 ? 0x20u << h : 0u);
      out.affected |= uint32_t{(flags & affected) != 0} << h;
      out.clock_change |= uint32_t{(flags & (0x200u << h)) != 0} << h;
    }
    return NvEvoStatus::Ok;
  }
  for (uint32_t h = 0; h < heads; ++h) {
    if (!(head_mask & (1u << h))) continue;
    const uint32_t reg = chip.family == NvEvoFamily::Evo2 ? evo2::super_head(h) : nvd::super_head(h);
    const uint32_t flags = bar0.read32(reg);
    if (all_ones(flags)) [[unlikely]] return NvEvoStatus::DeviceLost;
    out.affected |= ((flags >> 12) & 1u) << h;
    out.clock_change |= ((flags >> 16) & 1u) << h;
    bar0.write32(reg, 0);
  }
  return NvEvoStatus::Ok;
}

void nv_evo_super_release(driver::IRegisterSpace& bar0, const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: bar0.write32(evo1::kSupervisor, bits::kSuperRelease); break;
    case NvEvoFamily::Evo2: bar0.write32(evo2::kSupervisor, bits::kSuperRelease); break;
    case NvEvoFamily::NvDisplay: bar0.write32(nvd::kSupervisor, bits::kSuperRelease); break;
    default: break;
  }
}

NvEvoStatus nv_evo_read_head_state(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t head, bool armed, NvEvoHeadState& out) {
  out = NvEvoHeadState{};
  if (head >= max_heads(chip)) [[unlikely]] return chip.family == NvEvoFamily::Nv04 || chip.family == NvEvoFamily::None ? NvEvoStatus::Unsupported : NvEvoStatus::BadArgument;
  uint32_t blank_end, blank_start, total, sync_end, clock, depth_word = 0;
  switch (chip.family) {
    case NvEvoFamily::Evo1: {
      const uint32_t base = 0x610ae8u + head * 0x540u + (armed ? 4u : 0u);
      blank_end = bar0.read32(base + 0x00);
      blank_start = bar0.read32(base + 0x08);
      total = bar0.read32(base + 0x10);
      sync_end = bar0.read32(base + 0x18);
      clock = bar0.read32(0x610ad0u + head * 0x540u + (armed ? 4u : 0u));
      if (all_ones(clock)) [[unlikely]] return NvEvoStatus::DeviceLost;
      out.pixel_clock_hz = (clock & 0x3fffffu) * 1000u;   // kHz
      break;
    }
    case NvEvoFamily::Evo2: {
      const uint32_t base = (armed ? 0x640000u : 0x660000u) + head * 0x300u;
      depth_word = bar0.read32(base + 0x404);
      total = bar0.read32(base + 0x414);
      sync_end = bar0.read32(base + 0x418);
      blank_end = bar0.read32(base + 0x41c);
      blank_start = bar0.read32(base + 0x420);
      clock = bar0.read32(base + 0x450);
      if (all_ones(clock)) [[unlikely]] return NvEvoStatus::DeviceLost;
      out.pixel_clock_hz = clock;
      out.depth = static_cast<uint8_t>((depth_word >> 6) & 0xfu);
      out.hsync_negative = (depth_word >> 3 & 1u) != 0;
      out.vsync_negative = (depth_word >> 4 & 1u) != 0;
      out.crc_mode = static_cast<uint8_t>(depth_word & 3u);
      break;
    }
    case NvEvoFamily::NvDisplay: {
      const bool gb202 = chip.display == NvEvoDisplayImpl::Gb202;
      const uint32_t base = 0x682000u + head * (gb202 ? 0x800u : 0x400u) + (armed ? 0x8000u : 0u);
      depth_word = bar0.read32(base + 0x004);
      clock = bar0.read32(base + 0x00c);
      total = bar0.read32(base + 0x064);
      sync_end = bar0.read32(base + 0x068);
      blank_end = bar0.read32(base + 0x06c);
      blank_start = bar0.read32(base + 0x070);
      if (all_ones(clock)) [[unlikely]] return NvEvoStatus::DeviceLost;
      out.pixel_clock_hz = gb202 ? clock & 0x7fffffffu : clock;
      out.clock_1000_1001 = gb202 && (clock >> 31);
      out.depth = static_cast<uint8_t>((depth_word >> 4) & 0xfu);
      out.hsync_negative = (depth_word >> 2 & 1u) != 0;
      out.vsync_negative = (depth_word >> 3 & 1u) != 0;
      out.crc_mode = static_cast<uint8_t>(depth_word & 3u);
      break;
    }
    default: return NvEvoStatus::Unsupported;
  }
  // Each raster word holds the vertical value in bits 31:16 and the horizontal one in 15:0.
  out.h_total = lo16(total), out.v_total = hi16(total);
  out.h_sync_end = lo16(sync_end), out.v_sync_end = hi16(sync_end);
  out.h_blank_end = lo16(blank_end), out.v_blank_end = hi16(blank_end);
  out.h_blank_start = lo16(blank_start), out.v_blank_start = hi16(blank_start);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_read_or_state(driver::IRegisterSpace& bar0, const NvEvoChip& chip, NvEvoOrType type, uint32_t index, bool armed, NvEvoOrState& out) {
  out = NvEvoOrState{};
  uint32_t reg = 0, head_bits = 0;
  switch (chip.family) {
    case NvEvoFamily::Evo1: {
      const bool g94 = nv_evo_evo1_sors(chip) == 4;   // 5.4: NV50 to GT200 at 0x610b70, G94 and later at 0x610794
      switch (type) {
        case NvEvoOrType::Dac:
          if (index >= evo1::kMaxDacs) [[unlikely]] return NvEvoStatus::BadArgument;
          reg = 0x610b58u + index * 8u;
          break;
        case NvEvoOrType::Sor:
          if (index >= (g94 ? 4u : 2u)) [[unlikely]] return NvEvoStatus::BadArgument;
          reg = (g94 ? 0x610794u : 0x610b70u) + index * 8u;
          break;
        case NvEvoOrType::Pior:
          if (index >= evo1::kMaxPiors) [[unlikely]] return NvEvoStatus::BadArgument;
          reg = 0x610b80u + index * 8u;
          break;
      }
      reg += armed ? 4u : 0u;
      head_bits = 0x3u;
      break;
    }
    case NvEvoFamily::Evo2:
      if (type == NvEvoOrType::Pior) [[unlikely]] return NvEvoStatus::BadArgument;
      if (index >= (type == NvEvoOrType::Dac ? evo2::kMaxDacs : evo2::kMaxSors)) [[unlikely]] return NvEvoStatus::BadArgument;
      reg = (type == NvEvoOrType::Dac ? 0x640180u : 0x640200u) + index * 0x20u + (armed ? 0u : 0x20000u);
      head_bits = 0xfu;
      break;
    case NvEvoFamily::NvDisplay:
      if (type != NvEvoOrType::Sor || index >= nvd::kMaxSors) [[unlikely]] return NvEvoStatus::BadArgument;
      reg = 0x680300u + index * 0x20u + (armed ? 0x8000u : 0u);
      head_bits = 0xffu;
      break;
    default: return NvEvoStatus::Unsupported;
  }
  const uint32_t value = bar0.read32(reg);
  if (all_ones(value)) [[unlikely]] return NvEvoStatus::DeviceLost;
  out.head_mask = value & head_bits;
  out.protocol = static_cast<uint8_t>((value >> 8) & 0xfu);
  if (chip.family == NvEvoFamily::Evo1 && type != NvEvoOrType::Dac) {
    out.depth = static_cast<uint8_t>((value >> 16) & 0xfu);
    out.hsync_negative = (value >> 12 & 1u) != 0;
    out.vsync_negative = (value >> 13 & 1u) != 0;
    out.de_sync_negative = (value >> 14 & 1u) != 0;
  }
  out.link_mask = type == NvEvoOrType::Sor ? nv_evo_sor_link_mask(out.protocol) : 1u;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo

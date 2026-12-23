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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiZbc.hpp"

namespace hardware::nv_fermi {
namespace {

// PGRAPH side (11.8).
constexpr uint32_t kDsColor = 0x405804;      // ..0x405810: ds[0..3]
constexpr uint32_t kDsColorFormat = 0x405814;
constexpr uint32_t kDsDepth = 0x405818;
constexpr uint32_t kDsDepthFormat = 0x40581c;
constexpr uint32_t kDsIndex = 0x405820;
constexpr uint32_t kDsTrigger = 0x405824;    // 4: load the colour entry, 5: the depth entry
// L2 side (9.7, 11.8).
constexpr uint32_t kL2Index = 0x17ea44;      // bits 3:0
constexpr uint32_t kL2Color = 0x17ea48;      // ..0x17ea54
constexpr uint32_t kL2Depth = 0x17ea58;

constexpr uint32_t kOneFloat = 0x3f800000u;

// The colour formats of 11.8 as a bitmap over 0x00-0x40 (bit n set: format n valid).
constexpr uint64_t kColorFormatsLow = (1ull << 0x01) | (1ull << 0x02) | (1ull << 0x04) | (1ull << 0x08) | (1ull << 0x0c) |
                                      (1ull << 0x10) | (1ull << 0x14) | (1ull << 0x16) | (1ull << 0x18) | (1ull << 0x1c) |
                                      (1ull << 0x20) | (1ull << 0x24) | (1ull << 0x28) | (1ull << 0x2c) | (1ull << 0x30) |
                                      (1ull << 0x34) | (1ull << 0x38) | (1ull << 0x3c);

bool same4(const uint32_t (&a)[4], const uint32_t (&b)[4]) {
  return ((a[0] ^ b[0]) | (a[1] ^ b[1]) | (a[2] ^ b[2]) | (a[3] ^ b[3])) == 0;
}

}  // namespace

bool nvf_zbc_color_format_valid(uint8_t format) {
  if (format == 0x40) return true;
  return format < 64 && ((kColorFormatsLow >> format) & 1u) != 0;
}

void NvFermiZbc::set_defaults() {
  for (NvFermiZbcColor& c : colors_) c = NvFermiZbcColor{};
  for (NvFermiZbcDepth& d : depths_) d = NvFermiZbcDepth{};
  colors_[1].format = static_cast<uint8_t>(NvFermiZbcColorFormat::Zero);
  colors_[2].format = static_cast<uint8_t>(NvFermiZbcColorFormat::UnormOne);
  colors_[3].format = static_cast<uint8_t>(NvFermiZbcColorFormat::Rf32Gf32Bf32Af32);
  colors_[4].format = static_cast<uint8_t>(NvFermiZbcColorFormat::Rf32Gf32Bf32Af32);
  for (uint32_t i = 0; i < 4; ++i) {
    colors_[2].ds[i] = kOneFloat;
    colors_[2].l2[i] = 0xffffffffu;
    // "all 1.0f": the L2 holds the float bit pattern too, as for the 0.0 entry.
    colors_[4].ds[i] = kOneFloat;
    colors_[4].l2[i] = kOneFloat;
  }
  depths_[1].format = kNvfZbcDepthFp32;
  depths_[2].format = kNvfZbcDepthFp32;
  depths_[2].ds = kOneFloat;
  depths_[2].l2 = kOneFloat;
}

NvFermiStatus NvFermiZbc::add_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index) {
  if (!nvf_zbc_color_format_valid(format)) [[unlikely]] return NvFermiStatus::BadArgument;
  uint8_t free_slot = 0;
  for (uint8_t i = 1; i < kNvfZbcEntries; ++i) {
    const NvFermiZbcColor& c = colors_[i];
    if (c.format == 0) {
      free_slot = free_slot == 0 ? i : free_slot;
      continue;
    }
    if (c.format != format || !same4(c.ds, ds)) continue;
    if (!same4(c.l2, l2)) [[unlikely]] return NvFermiStatus::BadArgument;
    *index = i;
    return NvFermiStatus::Ok;
  }
  if (free_slot == 0) [[unlikely]] return NvFermiStatus::NoSpace;
  NvFermiZbcColor& c = colors_[free_slot];
  c.format = format;
  for (uint32_t i = 0; i < 4; ++i) {
    c.ds[i] = ds[i];
    c.l2[i] = l2[i];
  }
  *index = free_slot;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiZbc::add_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index) {
  if (format != kNvfZbcDepthFp32) [[unlikely]] return NvFermiStatus::BadArgument;
  uint8_t free_slot = 0;
  for (uint8_t i = 1; i < kNvfZbcEntries; ++i) {
    const NvFermiZbcDepth& d = depths_[i];
    if (d.format == 0) {
      free_slot = free_slot == 0 ? i : free_slot;
      continue;
    }
    if (d.format != format || d.ds != ds) continue;
    if (d.l2 != l2) [[unlikely]] return NvFermiStatus::BadArgument;
    *index = i;
    return NvFermiStatus::Ok;
  }
  if (free_slot == 0) [[unlikely]] return NvFermiStatus::NoSpace;
  depths_[free_slot] = NvFermiZbcDepth{format, ds, l2};
  *index = free_slot;
  return NvFermiStatus::Ok;
}

void NvFermiZbc::write_color(driver::IRegisterSpace& bar0, uint8_t index, const NvFermiZbcColor& entry) {
  for (uint32_t i = 0; i < 4; ++i) bar0.write32(kDsColor + i * 4, entry.ds[i]);
  bar0.write32(kDsColorFormat, entry.format);
  bar0.write32(kDsIndex, index);
  bar0.write32(kDsTrigger, 4);
  bar0.update32(kL2Index, 0xfu, index & 0xfu);
  for (uint32_t i = 0; i < 4; ++i) bar0.write32(kL2Color + i * 4, entry.l2[i]);
}

void NvFermiZbc::write_depth(driver::IRegisterSpace& bar0, uint8_t index, const NvFermiZbcDepth& entry) {
  bar0.write32(kDsDepth, entry.ds);
  bar0.write32(kDsDepthFormat, entry.format);
  bar0.write32(kDsIndex, index);
  bar0.write32(kDsTrigger, 5);
  bar0.update32(kL2Index, 0xfu, index & 0xfu);
  bar0.write32(kL2Depth, entry.l2);
}

void NvFermiZbc::write_all(driver::IRegisterSpace& bar0) const {
  for (uint8_t i = 1; i < kNvfZbcEntries; ++i) {
    if (colors_[i].format != 0) write_color(bar0, i, colors_[i]);
  }
  for (uint8_t i = 1; i < kNvfZbcEntries; ++i) {
    if (depths_[i].format != 0) write_depth(bar0, i, depths_[i]);
  }
}

}  // namespace hardware::nv_fermi

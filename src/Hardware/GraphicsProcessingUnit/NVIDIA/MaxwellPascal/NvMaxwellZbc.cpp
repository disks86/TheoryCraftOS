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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellZbc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

// Pascal and later keep the GR tables in GPC broadcast space (11.5); the earlier chips have the write port.
bool direct_tables(const NvMaxwellChip& chip) { return chip.is_pascal(); }

NvMaxwellStatus check_entry(uint32_t index, uint32_t format) {
  if (index < kZbcFirstIndex || index > kZbcLastIndex || format > kZbcFormatMax) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

// The 7-bit format field of slot z = index - 1 in a table of format words starting at `base`.
NvMaxwellStatus write_format_field(driver::IRegisterSpace& bar0, uint32_t base, uint32_t index, uint32_t format) {
  const uint32_t z = index - 1, shift = (z % 4) * 7;
  return nvmaxwell_update(bar0, base + 4 * (z / 4), 0x7fu << shift, format << shift);
}

constexpr uint32_t kOneF = 0x3f800000;   // 1.0f

}  // namespace

bool nvmaxwell_zbc_color_format_valid(uint32_t format) {
  static constexpr uint8_t kFormats[] = {0x01, 0x02, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x16, 0x18, 0x1c,
                                         0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40};
  bool found = false;
  for (const uint8_t f : kFormats) found |= f == format;
  return found;
}

NvMaxwellStatus nvmaxwell_gr_zbc_color(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t format,
                                       const uint32_t (&ds)[4]) {
  if (const NvMaxwellStatus s = check_entry(index, format); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (direct_tables(chip)) {
    const uint32_t z = index - 1;
    if (format != 0) {
      for (uint32_t w = 0; w < 4; ++w) bar0.write32(reg::kGrZbcColorWord[w] + 4 * z, ds[w]);
    }
    return write_format_field(bar0, reg::kGrZbcColorFormatPascal, index, format);
  }
  if (format != 0) {
    for (uint32_t w = 0; w < 4; ++w) bar0.write32(reg::kGrZbcColorDs + 4 * w, ds[w]);
  }
  bar0.write32(reg::kGrZbcColorFormat, format);
  bar0.write32(reg::kGrZbcIndex, index);
  bar0.write32(reg::kGrZbcTrigger, reg::kGrZbcTriggerColor);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_zbc_depth(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t format, uint32_t ds) {
  if (const NvMaxwellStatus s = check_entry(index, format); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (direct_tables(chip)) {
    if (format != 0) bar0.write32(reg::kGrZbcDepthPascal + 4 * (index - 1), ds);
    return write_format_field(bar0, reg::kGrZbcDepthFormatPascal, index, format);
  }
  if (format != 0) bar0.write32(reg::kGrZbcDepthDs, ds);
  bar0.write32(reg::kGrZbcDepthFormat, format);
  bar0.write32(reg::kGrZbcIndex, index);
  bar0.write32(reg::kGrZbcTrigger, reg::kGrZbcTriggerDepth);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_zbc_stencil(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t format, uint32_t ds) {
  if (!nvmaxwell_has_zbc_stencil(chip)) return NvMaxwellStatus::Unsupported;
  if (const NvMaxwellStatus s = check_entry(index, format); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (format != 0) bar0.write32(reg::kGrZbcStencilPascal + 4 * (index - 1), ds);
  return write_format_field(bar0, reg::kGrZbcStencilFormatPascal, index, format);
}

NvMaxwellStatus NvMaxwellZbc::write_color(driver::IRegisterSpace& bar0, uint32_t index, const NvMaxwellZbcColor& color) {
  NvMaxwellStatus status = nvmaxwell_gr_zbc_color(chip_, bar0, index, color.format, color.ds);
  if (status == NvMaxwellStatus::Ok) status = nvmaxwell_ltc_zbc_color(bar0, index, color.l2);
  return status;
}

NvMaxwellStatus NvMaxwellZbc::write_value(driver::IRegisterSpace& bar0, NvMaxwellZbcKind kind, uint32_t index, const NvMaxwellZbcValue& value) {
  if (kind == NvMaxwellZbcKind::Depth) {
    NvMaxwellStatus status = nvmaxwell_gr_zbc_depth(chip_, bar0, index, value.format, value.ds);
    if (status == NvMaxwellStatus::Ok) status = nvmaxwell_ltc_zbc_depth(bar0, index, value.l2);
    return status;
  }
  NvMaxwellStatus status = nvmaxwell_gr_zbc_stencil(chip_, bar0, index, value.format, value.ds);
  if (status == NvMaxwellStatus::Ok) status = nvmaxwell_ltc_zbc_stencil(chip_, bar0, index, value.l2);
  return status;
}

NvMaxwellStatus NvMaxwellZbc::add_color(driver::IRegisterSpace& bar0, const NvMaxwellZbcColor& color, uint32_t* index) {
  if (!index || !nvmaxwell_zbc_color_format_valid(color.format)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  uint32_t free_slot = 0;
  for (uint32_t i = kZbcFirstIndex; i <= kZbcLastIndex; ++i) {
    const NvMaxwellZbcColor& slot = colors_[i];
    if (slot.format == 0) {
      if (free_slot == 0) free_slot = i;
      continue;
    }
    bool same = slot.format == color.format;
    for (uint32_t w = 0; w < 4; ++w) same &= slot.ds[w] == color.ds[w] && slot.l2[w] == color.l2[w];
    if (same) {
      *index = i;
      return NvMaxwellStatus::Ok;
    }
  }
  if (free_slot == 0) return NvMaxwellStatus::OutOfMemory;   // the table is full: an ordinary outcome for the caller
  const NvMaxwellStatus status = write_color(bar0, free_slot, color);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  colors_[free_slot] = color;
  *index = free_slot;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellZbc::add_value(driver::IRegisterSpace& bar0, NvMaxwellZbcKind kind, const NvMaxwellZbcValue& value, uint32_t* index) {
  NvMaxwellZbcValue* table = values(kind);
  uint32_t free_slot = 0;
  for (uint32_t i = kZbcFirstIndex; i <= kZbcLastIndex; ++i) {
    const NvMaxwellZbcValue& slot = table[i];
    if (slot.format == 0) {
      if (free_slot == 0) free_slot = i;
      continue;
    }
    if (slot.format == value.format && slot.ds == value.ds && slot.l2 == value.l2) {
      *index = i;
      return NvMaxwellStatus::Ok;
    }
  }
  if (free_slot == 0) return NvMaxwellStatus::OutOfMemory;
  const NvMaxwellStatus status = write_value(bar0, kind, free_slot, value);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  table[free_slot] = value;
  *index = free_slot;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellZbc::add_depth(driver::IRegisterSpace& bar0, const NvMaxwellZbcValue& depth, uint32_t* index) {
  if (!index || depth.format != kZbcDepthFp32) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return add_value(bar0, NvMaxwellZbcKind::Depth, depth, index);
}

NvMaxwellStatus NvMaxwellZbc::add_stencil(driver::IRegisterSpace& bar0, const NvMaxwellZbcValue& stencil, uint32_t* index) {
  if (!nvmaxwell_has_zbc_stencil(chip_)) return NvMaxwellStatus::Unsupported;
  if (!index || stencil.format == 0 || stencil.format > kZbcFormatMax) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return add_value(bar0, NvMaxwellZbcKind::Stencil, stencil, index);
}

NvMaxwellStatus NvMaxwellZbc::add_defaults(driver::IRegisterSpace& bar0) {
  const NvMaxwellZbcColor colors[] = {
      {kZbcColorZero, {0, 0, 0, 0}, {0, 0, 0, 0}},
      {kZbcColorUnormOne, {kOneF, kOneF, kOneF, kOneF}, {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu}},
      {kZbcColorRf32Gf32Bf32Af32, {0, 0, 0, 0}, {0, 0, 0, 0}},
      {kZbcColorRf32Gf32Bf32Af32, {kOneF, kOneF, kOneF, kOneF}, {kOneF, kOneF, kOneF, kOneF}},
  };
  uint32_t index = 0;
  for (const NvMaxwellZbcColor& color : colors) {
    const NvMaxwellStatus status = add_color(bar0, color, &index);
    if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  }
  const NvMaxwellZbcValue depths[] = {{kZbcDepthFp32, 0, 0}, {kZbcDepthFp32, kOneF, kOneF}};
  for (const NvMaxwellZbcValue& depth : depths) {
    const NvMaxwellStatus status = add_depth(bar0, depth, &index);
    if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellZbc::reload(driver::IRegisterSpace& bar0) {
  for (uint32_t i = kZbcFirstIndex; i <= kZbcLastIndex; ++i) {
    NvMaxwellStatus status = write_color(bar0, i, colors_[i]);
    if (status == NvMaxwellStatus::Ok) status = write_value(bar0, NvMaxwellZbcKind::Depth, i, depths_[i]);
    if (status == NvMaxwellStatus::Ok && nvmaxwell_has_zbc_stencil(chip_)) status = write_value(bar0, NvMaxwellZbcKind::Stencil, i, stencils_[i]);
    if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  }
  return NvMaxwellStatus::Ok;
}

uint32_t NvMaxwellZbc::used(NvMaxwellZbcKind kind) const {
  uint32_t n = 0;
  for (uint32_t i = kZbcFirstIndex; i <= kZbcLastIndex; ++i) {
    const uint32_t format = kind == NvMaxwellZbcKind::Color ? colors_[i].format
                            : kind == NvMaxwellZbcKind::Depth ? depths_[i].format
                                                              : stencils_[i].format;
    n += format != 0;
  }
  return n;
}

}  // namespace hardware::nv_maxwell

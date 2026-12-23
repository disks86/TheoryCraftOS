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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kPageBytes = 0x1000;
constexpr uint32_t kTagsPerUnit = 64;           // lines per 0x6000 bytes of comptag RAM
constexpr uint32_t kBytesPerUnit = 0x6000;
constexpr uint32_t kClearCommand = 4;
constexpr uint32_t kRopStationCount = 0x121c74;

NvFermiStatus kick_and_wait(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t address) {
  bar0.write32(address, 1);
  if (!bar0.poll32(address, 0x3u, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  return NvFermiStatus::Ok;
}

}  // namespace

NvFermiStatus nvf_ltc_read_layout(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiLtcLayout* out) {
  const uint32_t fbps = bar0.read32(reg::kFbpCount);
  const uint32_t disabled = bar0.read32(reg::kFbpDisable);
  const uint32_t slices = bar0.read32(reg::kLtcSlicesPerLtc);
  if (fbps == 0xffffffffu && disabled == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  if (fbps == 0 || fbps > kNvfMaxFbps || (slices >> 28) == 0) [[unlikely]] return NvFermiStatus::DeviceError;
  NvFermiLtcLayout layout;
  layout.fbp_count = static_cast<uint8_t>(fbps);
  layout.lts_per_ltc = static_cast<uint8_t>(slices >> 28);
  if (chip.id == NvFermiChipId::Gf108) {
    // 9.6: the disable bits are per FBPA; a partition has memory when any of its FBPAs is enabled, and counts as one LTC.
    const uint32_t fbpas = bar0.read32(reg::kFbpaCount);
    if (fbpas == 0 || fbpas % fbps != 0 || fbpas / fbps > 8 || fbpas > 32) [[unlikely]] return NvFermiStatus::DeviceError;
    const uint32_t per = fbpas / fbps;
    layout.fbpas_per_fbp = static_cast<uint8_t>(per);
    const uint32_t group = (1u << per) - 1u;
    for (uint32_t p = 0; p < fbps; ++p) {
      if (((~disabled >> (p * per)) & group) != 0) layout.fbp_enabled |= 1u << p;
    }
  } else {
    layout.fbp_enabled = ~disabled & ((1u << fbps) - 1u);
  }
  layout.ltc_count = static_cast<uint8_t>(__builtin_popcount(layout.fbp_enabled));
  if (layout.ltc_count == 0) [[unlikely]] return NvFermiStatus::DeviceError;
  *out = layout;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_comptag_plan(uint64_t vram_bytes, bool narrow_lines, uint8_t ltc_count, NvFermiComptagPlan* out) {
  if (ltc_count == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint64_t cap = narrow_lines ? (uint64_t{1} << 16) : (uint64_t{1} << 17);
  uint64_t tags = (vram_bytes >> 17) / 4;
  tags = tags < cap ? tags : cap;
  tags = (tags + kTagsPerUnit - 1) & ~uint64_t{kTagsPerUnit - 1};
  NvFermiComptagPlan plan;
  plan.tags = static_cast<uint32_t>(tags);
  plan.align = uint32_t{ltc_count} * 0x800u;
  plan.margin = plan.align > kBytesPerUnit ? plan.align : kBytesPerUnit;
  plan.bytes = tags / kTagsPerUnit * kBytesPerUnit + plan.margin + plan.align;
  *out = plan;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_comptag_base(const NvFermiComptagPlan& plan, uint64_t address, uint32_t* tag_base) {
  if (plan.align == 0 || (address % kPageBytes) != 0 || address >= (uint64_t{1} << 40)) [[unlikely]] return NvFermiStatus::BadArgument;
  *tag_base = static_cast<uint32_t>((address + plan.margin + plan.align - 1) / plan.align);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_ltc_init(driver::IRegisterSpace& bar0, const NvFermiLtcLayout& layout, uint32_t tag_base, bool big_page_128k) {
  if (layout.ltc_count == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.update32(reg::kLtcIntrEnable, 0x00100000u, 0);
  bar0.write32(reg::kLtcCount, layout.ltc_count);
  bar0.write32(reg::kLtcTagBase, tag_base);
  bar0.update32(reg::kLtcCbcControl, 0x2u, big_page_128k ? 0x2u : 0u);
  if (bar0.read32(kRopStationCount) == 1) bar0.update32(reg::kLtcEviction, 0x001f0000u, 0x00090000u);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_ltc_clear_comptags(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiLtcLayout& layout,
                                     const NvFermiComptagPlan& plan, uint32_t first, uint32_t last) {
  if (first > last || last >= plan.tags || layout.ltc_count == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.write32(reg::kLtcCbcClearStart, first);
  bar0.write32(reg::kLtcCbcClearEnd, last);
  bar0.write32(reg::kLtcCbcCommand, kClearCommand);
  // "Every LTC c": the LTC registers are numbered by enabled partition (0 .. ltc_count - 1).
  for (uint32_t c = 0; c < layout.ltc_count; ++c) {
    for (uint32_t s = 0; s < layout.lts_per_ltc; ++s) {
      const uint32_t status = reg::kLtcSliceCbcStatus + c * reg::kLtcStride + s * reg::kLtcSliceStride;
      if (!bar0.poll32(status, 0xffffffffu, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
    }
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_l2_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  return kick_and_wait(bar0, time, reg::kL2Invalidate);
}

NvFermiStatus nvf_l2_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) { return kick_and_wait(bar0, time, reg::kL2Flush); }

}  // namespace hardware::nv_fermi

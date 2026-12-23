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

// The register windows of one A8xx GPU for the register-level tests: the banked GPU block (FakeAdrenoA8xxGpu), the GMU region and `cx_mem` as
// plain register models, a virtual clock, the unit's aperture over the GPU block and the AdrenoGmu register map over all three. The GMU window
// starts at GPU dword 0x1a000 (the GMU registers are numbered from the GPU base) and holds every GMU register the unit touches.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAdrenoA8xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

inline const hardware::adreno_a8xx::ChipInfo& a8xx_chip(hardware::adreno_a8xx::Chip which) {
  for (const hardware::adreno_a8xx::ChipInfo& chip : hardware::adreno_a8xx::chip_catalog())
    if (chip.chip == which) return chip;
  return hardware::adreno_a8xx::chip_catalog()[0];
}

struct FakeAdrenoA8xxRig {
  static constexpr uint64_t kGmuOffset = 0x1a000 * 4, kGmuBytes = 0x30000, kCxMiscBytes = 0x2000;

  explicit FakeAdrenoA8xxRig(const hardware::adreno_a8xx::ChipInfo& chip_info, bool with_cx_misc = true) : chip(chip_info) {
    hardware::adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces;
    spaces.gpu = &gpu;
    spaces.gmu = &gmu;
    spaces.gmu_offset = kGmuOffset;
    spaces.cx_misc = with_cx_misc ? &cx_misc : nullptr;
    bound = map.bind(*hardware::adreno_a8xx::gmu_chip(chip), hardware::adreno_gmu::PowerControl::Gmu, spaces) ==
            hardware::adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
  }

  static uint64_t gmu_byte(uint32_t reg) { return uint64_t{reg} * 4 - kGmuOffset; }
  uint32_t gmu_peek(uint32_t reg) const { return static_cast<uint32_t>(gmu.peek(gmu_byte(reg))); }
  void gmu_poke(uint32_t reg, uint32_t value) { gmu.poke(gmu_byte(reg), value); }
  std::vector<uint64_t> gmu_writes(uint32_t reg) const { return gmu.writes_to(gmu_byte(reg)); }
  RegisterModel::Register& gmu_define(uint32_t reg) { return gmu.define(gmu_byte(reg)); }
  // Every GPU-block write landed in the global copy (pipe NONE).
  bool all_writes_global() const {
    for (const FakeAdrenoA8xxGpu::Access& a : gpu.register_writes())
      if (((a.aperture >> 12) & 0xf) != 0) return false;
    return true;
  }
  // The GPU-block writes (other than the aperture) as (register, value) pairs, in order.
  std::vector<std::pair<uint32_t, uint32_t>> gpu_writes() const {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const FakeAdrenoA8xxGpu::Access& a : gpu.register_writes()) out.push_back({a.reg, a.value});
    return out;
  }

  const hardware::adreno_a8xx::ChipInfo& chip;
  FakeAdrenoA8xxGpu gpu;
  RegisterModel gmu{"gmu", kGmuBytes};
  RegisterModel cx_misc{"cx_misc", kCxMiscBytes};
  FakeDriverTime time;
  hardware::adreno_a8xx::AdrenoA8xxAperture aperture{gpu};
  hardware::adreno_gmu::AdrenoGmuRegisterMap map;
  bool bound = false;
};

}  // namespace drivertest

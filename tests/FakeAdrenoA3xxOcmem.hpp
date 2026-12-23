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

// Host tests only: a model of the OCMEM control block of MSM8974 / MSM8226 (docs/Hardware/Qualcomm/AdrenoA3xx.md 9.5): HW_VERSION and HW_PROFILE
// read the values a test sets, REGION_MODE_CTL, PSGSC_CTL[i] (at 0x3c + 4 i) and the GFX_MPU window store what is written. `gpu_reaches(bytes)`
// says whether the graphics client may use [0, bytes): every macro covering it CORE_ON, its region wide, the MPU window covering it. And the
// controller's devicetree node (`ctrl` and `mem` windows, `core` and `iface` clocks) with the GMEM child the GPU node's `sram` names.
#pragma once
#include <stdint.h>
#include "FakePlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxOcmem.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

inline constexpr uint64_t kOcmemCtrlBase = 0xfdd00000, kOcmemMemBase = 0xfec00000;
inline constexpr uint32_t kOcmemPhandle = 0x40, kOcmemGmemPhandle = 0x41;

// HW_PROFILE values: MSM8974 8 ports (4 macros per region) and 12 macros; MSM8226 2 ports (1 macro) and 1 macro.
inline constexpr uint32_t profile_value(uint32_t ports, uint32_t macros, bool half = false, bool interleaved = false) {
  return (ports & 0xf) | (macros & 0x3f) << 8 | uint32_t{half} << 16 | uint32_t{interleaved} << 17;
}

class FakeAdrenoA3xxOcmem {
 public:
  RegisterModel regs;
  uint32_t regions;

  FakeAdrenoA3xxOcmem(bool msm8974, EventLog* log = nullptr) : regs("ocmem", hardware::adreno_a3xx::ocmem::kCtrlBytes, log), regions(msm8974 ? 3 : 1) {
    namespace o = hardware::adreno_a3xx::ocmem;
    regs.define(o::kHwVersion).reset_value(0x10000000 | (2u << 16) | 1).read_only();   // major 1, minor 2, step 1
    regs.define(o::kHwProfile).reset_value(msm8974 ? profile_value(8, 12) : profile_value(2, 1)).read_only();
    regs.define(o::kGenStatus).read_only();
    regs.define(o::kPsgscStatus).read_only();
    for (uint32_t i = 0; i < 3; ++i) regs.define(o::kPsgscCtl0 + 4 * i).reset_value(0x4444);   // CLK_OFF
    regs.define(o::kRegionModeCtl);
    regs.define(o::kGfxMpuStart);
    regs.define(o::kGfxMpuEnd);
  }
  void set_profile(uint32_t value) { regs.poke(hardware::adreno_a3xx::ocmem::kHwProfile, value); }

  uint32_t psgsc(uint32_t region) const { return static_cast<uint32_t>(regs.peek(hardware::adreno_a3xx::ocmem::kPsgscCtl0 + 4 * region)); }
  uint32_t region_mode() const { return static_cast<uint32_t>(regs.peek(hardware::adreno_a3xx::ocmem::kRegionModeCtl)); }
  uint32_t mpu_start() const { return static_cast<uint32_t>(regs.peek(hardware::adreno_a3xx::ocmem::kGfxMpuStart)); }
  uint32_t mpu_end() const { return static_cast<uint32_t>(regs.peek(hardware::adreno_a3xx::ocmem::kGfxMpuEnd)); }

  // Whether [0, bytes) is usable by the GPU (macros of 128 KB, the last region's 64 KB when HW_PROFILE says half size).
  bool gpu_reaches(uint64_t bytes) const {
    const uint32_t profile = static_cast<uint32_t>(regs.peek(hardware::adreno_a3xx::ocmem::kHwProfile));
    const uint32_t per_region = (profile & 0xf) / 2;
    const bool half = (profile >> 16) & 1;
    if (mpu_start() != 0 || mpu_end() < bytes) return false;
    uint64_t offset = 0;
    for (uint32_t r = 0; r < regions; ++r) {
      const uint64_t macro = (half && r + 1 == regions) ? 64 * 1024 : 128 * 1024;
      for (uint32_t m = 0; m < per_region; ++m, offset += macro) {
        if (offset >= bytes) continue;
        if (((psgsc(r) >> (4 * m)) & 7) != hardware::adreno_a3xx::ocmem::kCoreOn) return false;
        if ((region_mode() >> r) & 1) return false;   // thin
      }
    }
    return offset >= bytes;
  }
  // Every macro CLK_OFF and the window closed.
  bool all_off() const {
    for (uint32_t r = 0; r < regions; ++r) {
      const uint32_t per_region = (static_cast<uint32_t>(regs.peek(hardware::adreno_a3xx::ocmem::kHwProfile)) & 0xf) / 2;
      for (uint32_t m = 0; m < per_region; ++m)
        if (((psgsc(r) >> (4 * m)) & 7) != hardware::adreno_a3xx::ocmem::kClockOff) return false;
    }
    return mpu_start() == 0 && mpu_end() == 0;
  }
};

// The controller node (qcom,msm8974-ocmem: mem 0x180000; qcom,msm8226-ocmem: mem 0x20000).
inline hardware::driver::PlatformDevice ocmem_node(bool msm8974) {
  using hardware::driver::PlatformReferenceKind;
  hardware::driver::PlatformDevice d = FakePlatformBus::make("sram@fdd00000", msm8974 ? "qcom,msm8974-ocmem" : "qcom,msm8226-ocmem");
  FakePlatformBus::add_range(d, "ctrl", kOcmemCtrlBase, 0x2000);
  FakePlatformBus::add_range(d, "mem", kOcmemMemBase, msm8974 ? 0x180000 : 0x20000);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "core", 7, {1});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "iface", 7, {2});
  d.phandle = kOcmemPhandle;
  return d;
}

}  // namespace drivertest

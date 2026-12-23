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

// GMEM from the SoC's OCMEM on A330 (MSM8974) and A305B (MSM8226) (docs/Hardware/Qualcomm/AdrenoA3xx.md 9.5, 7 step 2): the OCMEM control block's
// registers, the region and macro layout from HW_PROFILE, and the allocation of [0, size) for the graphics client: the core clock at its minimum
// rate, core and iface on, every macro covering the range CORE_ON, its region in wide mode, REGION_MODE_CTL and every PSGSC_CTL written, then the
// GFX_MPU window. Freeing puts every macro back to CLK_OFF in wide mode and closes the window.
//
// The secure-monitor paths of 9.5 (restoring the OCMEM security configuration, locking the range for the graphics client) are not used: the
// document names no call for them. The register path the document gives for "no secure monitor" is always taken (status file, open gaps).
// PSGSC_CTL[i] is taken at byte 0x3c + 4 * i (the document's reading of the uncertain stride; only region 0 is certain).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a3xx {

namespace ocmem {
// Byte offsets in the `ctrl` window (9.5).
inline constexpr uint32_t kHwVersion = 0x0000;
inline constexpr uint32_t kHwProfile = 0x0004;
inline constexpr uint32_t kGenStatus = 0x000c;
inline constexpr uint32_t kPsgscStatus = 0x0038;
inline constexpr uint32_t kPsgscCtl0 = 0x003c;
inline constexpr uint32_t kPsgscCtlStride = 4;   // unverified for regions 1 and 2 (9.5, 19)
inline constexpr uint32_t kRegionModeCtl = 0x1000;
inline constexpr uint32_t kGfxMpuStart = 0x1004;
inline constexpr uint32_t kGfxMpuEnd = 0x1008;
inline constexpr uint64_t kCtrlBytes = 0x2000;

// Macro states (PSGSC_CTL MACROn_MODE).
inline constexpr uint32_t kPassThrough = 0, kPeriOn = 1, kCoreOn = 2, kClockOff = 4;

inline constexpr uint32_t kMaxRegions = 3;          // MSM8974
inline constexpr uint32_t kMaxMacrosPerRegion = 4;  // PSGSC_CTL has four 3-bit macro fields
inline constexpr uint64_t kMacroBytes = 128 * 1024;
inline constexpr uint64_t kGranuleBytes = 64 * 1024;   // the GPU's size must be a multiple of this

// The SoCs whose OCMEM the document describes, by the controller's compatible.
inline constexpr StringView kMsm8974 = "qcom,msm8974-ocmem";
inline constexpr StringView kMsm8226 = "qcom,msm8226-ocmem";
}  // namespace ocmem

struct OcmemVersion {
  uint32_t major = 0, minor = 0, step = 0;   // 31:28, 27:16, 15:0
};
OcmemVersion decode_ocmem_version(uint32_t value);

struct OcmemProfile {
  uint32_t ports = 0;        // NUM_PORTS 3:0
  uint32_t macros = 0;       // NUM_MACROS 13:8
  bool last_region_half = false;   // LAST_REGN_HALFSIZE 16
  bool interleaved = false;        // INTERLEAVING 17
};
OcmemProfile decode_ocmem_profile(uint32_t value);

// One region: ports / 2 macros of 128 KB (64 KB in the last region when it is half size).
struct OcmemRegion {
  uint64_t offset = 0;
  uint64_t macro_bytes = 0;
  uint32_t macro_count = 0;
  uint32_t macro_state[ocmem::kMaxMacrosPerRegion] = {};
  bool thin = false;
  uint64_t bytes() const { return macro_bytes * macro_count; }
  // PSGSC_CTL: MACROn_MODE at bits 4n+2:4n.
  uint32_t psgsc_ctl() const;
};

struct OcmemLayout {
  OcmemRegion regions[ocmem::kMaxRegions];
  uint32_t region_count = 0;
  uint64_t bytes() const;
  // REGION_MODE_CTL: REGn_THIN at bit n.
  uint32_t region_mode_ctl() const;
};
// The layout of `region_count` regions (3 on MSM8974, 1 on MSM8226) for `profile`, every macro CLK_OFF in wide mode (the state at probe). False when
// the region count is 0 or above 3, or the port count gives no macros or more than four per region.
[[nodiscard]] bool ocmem_layout(const OcmemProfile& profile, uint32_t region_count, OcmemLayout* out);
// Macros covering [0, bytes) to CORE_ON and their regions to wide mode; the rest keep their state. False when `bytes` is 0, not a multiple of 64 KB,
// or larger than the layout.
[[nodiscard]] bool ocmem_claim(OcmemLayout& layout, uint64_t bytes);
// Every macro to CLK_OFF, every region to wide mode.
void ocmem_release(OcmemLayout& layout);
// The region count of an OCMEM controller node by its compatible (3 for qcom,msm8974-ocmem, 1 for qcom,msm8226-ocmem), 0 for another.
uint32_t ocmem_region_count(const driver::PlatformDevice& controller);

class AdrenoA3xxOcmem {
 public:
  enum class Error : uint8_t { None, NotOpen, Clock, BadProfile, BadSize, TooLarge, Busy };

  // `ctrl` the control window, `mem_bytes` the size of the `mem` window, `resources` (may be null: clocks left to the firmware) switches the
  // controller's `core` and `iface` clocks.
  AdrenoA3xxOcmem(driver::IRegisterSpace& ctrl, driver::IResourceControl* resources, const driver::PlatformDevice& controller, uint64_t mem_bytes)
      : ctrl_(ctrl), resources_(resources), controller_(controller), mem_bytes_(mem_bytes) {}
  ~AdrenoA3xxOcmem() { free_gpu(); }
  AdrenoA3xxOcmem(const AdrenoA3xxOcmem&) = delete;
  AdrenoA3xxOcmem& operator=(const AdrenoA3xxOcmem&) = delete;

  // 9.5 steps 1-4 for `bytes` from offset 0. On failure nothing stays claimed and the clocks are off again. Busy when already allocated.
  [[nodiscard]] Error allocate_gpu(uint64_t bytes);
  // The free sequence, then the clocks off. Nothing when not allocated.
  void free_gpu();

  bool allocated() const { return allocated_; }
  uint64_t gpu_bytes() const { return gpu_bytes_; }
  // GMEM's offset in OCMEM: always 0 (9.5); RB_GMEM_BASE_ADDR = offset >> 14.
  uint32_t gpu_offset() const { return 0; }
  const OcmemLayout& layout() const { return layout_; }
  OcmemVersion version() const { return version_; }
  OcmemProfile profile() const { return profile_; }
  // How many clock calls were answered Unsupported (left as the firmware set them).
  uint32_t assumed() const { return assumed_; }
  driver::ResourceStatus clock_status() const { return clock_status_; }

 private:
  [[nodiscard]] bool clocks_on();
  void clocks_off();
  void write_layout(bool region_mode);

  driver::IRegisterSpace& ctrl_;
  driver::IResourceControl* resources_;
  const driver::PlatformDevice& controller_;
  uint64_t mem_bytes_;
  OcmemLayout layout_;
  OcmemVersion version_;
  OcmemProfile profile_;
  uint64_t gpu_bytes_ = 0;
  uint32_t assumed_ = 0;
  driver::ResourceStatus clock_status_ = driver::ResourceStatus::Ok;
  bool allocated_ = false;
};
const char* ocmem_error_name(AdrenoA3xxOcmem::Error error);

}  // namespace hardware::adreno_a3xx

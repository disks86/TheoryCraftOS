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

// Secure init, fuses, speed bins, the A8xx slice mask and the user-space parameters that depend on them (docs/Hardware/Qualcomm/AdrenoGmu.md
// sections 15.9, 16 and 17):
//
// - the secure world's GPU init-registers call, once per system boot on the A750 and A8xx, and the ray-tracing fuse;
// - the speed bin from the `speed_bin` nvmem cell or the X285 soft fuse, mapped to an OPP supported-hardware mask through the family document's
//   (fuse, bin) list;
// - the A8xx slice mask and the chip id with the slice count;
// - MSM_PARAM_CHIP_ID, MSM_PARAM_MAX_FREQ, MSM_PARAM_RAYTRACING, MSM_PARAM_AQE values.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

// The request bits of the GPU init-registers call (section 15.9).
enum GpuInitRequest : uint32_t {
  kGpuInitAlwaysEnable = 1u << 0,
  kGpuInitBclEnable = 1u << 1,
  kGpuInitClxEnable = 1u << 2,
  kGpuInitTsenseEnable = 1u << 3,
  kGpuInitTsenseMeasureDefaultDisable = 1u << 4,
};
// ALWAYS_EN | TSENSE_EN, plus CLX_EN when the chip has a CLX table (Linux's request; BCL is not requested).
uint32_t gpu_init_request(const ChipInfo& chip);
// SW_FUSE_VALUE written by the host when there is no secure world: ray tracing, fast blend and LPAC.
inline constexpr uint32_t kSoftwareFuseAll = 0x7;

struct SecureInitReport {
  enum class Result : uint8_t { Ok, NotNeeded, CallFailed, NoCxMisc } result = Result::Ok;
  SecureStatus call = SecureStatus::Ok;
  bool called = false;          // the secure world was asked
  bool wrote_fuse = false;      // no secure world: SW_FUSE_VALUE = 7 was written
  uint32_t fuse_value = 0;      // SW_FUSE_VALUE as read (or written)
  bool ray_tracing = false;
  bool ok() const { return result == Result::Ok || result == Result::NotNeeded; }
};
// KGSL's request (section 15.9, AdrenoGmu.Hfi.md section 8): Linux's bits plus BCL_EN when the chip runs BCL.
uint32_t gpu_init_request_kgsl(const ChipInfo& chip, bool bcl);
// Section 15.9, once per system boot (section 7.2 step 3). Chips without the secure-init flag only get their ray-tracing answer (A740 always,
// others never). A failed call is fatal to the boot (CallFailed). `secure` may be null (no secure world). `request` 0 sends
// gpu_init_request(chip); a caller that follows KGSL passes gpu_init_request_kgsl().
[[nodiscard]] SecureInitReport secure_init(AdrenoGmuRegisterMap& map, const ChipInfo& chip, IAdrenoGmuSecureWorld* secure, uint32_t request = 0);

// --------------------------------------------------------------------------------------------------------------------------------- speed bin

// One (fuse, speed bin) pair of the chip's list (AdrenoA6xx.md, AdrenoA7xx.md, AdrenoA8xx.md).
struct SpeedBinEntry {
  uint32_t fuse;
  uint32_t speed_bin;
};

struct SpeedBin {
  enum class Source : uint8_t { None, Nvmem, SoftFuse } source = Source::None;
  uint32_t fuse = 0;            // the raw value
  bool known = false;           // found in the list
  uint32_t speed_bin = 0;
  uint32_t supported_hw = 1;    // the OPP mask: 1 << speed_bin, 1 << 0 for an unknown value or no list
  uint16_t reported = 0xffff;   // for MSM_PARAM_CHIP_ID bits 47:32: the raw fuse in 16 bits, 0xffff when none or 0
};
enum class SpeedBinStatus : uint8_t { Ok, BadCell };
// Section 15.9 "speed bin". `cell`: the `speed_bin` nvmem cell's bytes (null: the device tree has no such cell). A cell of 0 or more than 4 bytes is
// a read error (BadCell, which fails the probe). Without a cell, chips with the soft-fuse flag read CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS bits 8:0;
// otherwise there is no speed bin and every OPP is allowed (supported_hw 1, as for bin 0, and OPPs without the property match anyway).
[[nodiscard]] SpeedBinStatus read_speed_bin(AdrenoGmuRegisterMap& map, const ChipInfo& chip, const ConstByteView* cell,
                                            ArrayView<const SpeedBinEntry> list, SpeedBin* out);

// --------------------------------------------------------------------------------------------------------------------------------- A8xx slices

// Section 16: (1 << max_slices) - 1, ANDed with CX_MISC_SLICE_ENABLE_FINAL except on 8XX_GEN1 (and without `cx_mem`). 0 on other generations.
uint32_t read_slice_mask(AdrenoGmuRegisterMap& map, const ChipInfo& chip);
// The chip id with the number of enabled slices in bits 7:4 (A8xx); other chips unchanged.
uint32_t chip_id_with_slices(const ChipInfo& chip, uint32_t chip_id, uint32_t slice_mask);

// --------------------------------------------------------------------------------------------------------------------------------- section 17

// MSM_PARAM ids (section 17).
enum MsmParam : uint32_t {
  kMsmParamChipId = 0x03, kMsmParamMaxFreq = 0x04, kMsmParamTimestamp = 0x05, kMsmParamSuspends = 0x0a, kMsmParamSysprof = 0x0b,
  kMsmParamRaytracing = 0x11, kMsmParamAqe = 0x17,
};
// MSM_PARAM_CHIP_ID: the chip id (with slices on A8xx); for catalog entries without a `revn`, the speed-bin value in bits 47:32.
constexpr uint64_t msm_chip_id(uint32_t chip_id, bool catalog_has_revn, uint16_t speed_bin_reported) {
  return catalog_has_revn ? uint64_t{chip_id} : (uint64_t{speed_bin_reported} << 32) | chip_id;
}

// MSM_PARAM_SYSPROF bookkeeping: 1 keeps perf counters across context switches, 2 also keeps the GPU from suspending. While any context has 1 or
// 2 set, GMU chips hold the PERFCOUNTER OOB. Not locked: the GPU instance updates it under its own lock.
class SystemProfiling {
 public:
  // A context changes its value (0, 1 or 2). False for any other value. `transition` tells the caller to acquire (+1) or release (-1) the
  // perf-counter OOB, or nothing (0); `keep_awake` likewise for the runtime-PM reference that value 2 holds.
  [[nodiscard]] bool change(uint32_t old_value, uint32_t new_value, int* transition, int* keep_awake);
  bool active() const { return holders_ != 0; }
  uint32_t holders() const { return holders_; }
  uint32_t awake_holders() const { return awake_; }

 private:
  uint32_t holders_ = 0, awake_ = 0;
};

}  // namespace hardware::adreno_gmu

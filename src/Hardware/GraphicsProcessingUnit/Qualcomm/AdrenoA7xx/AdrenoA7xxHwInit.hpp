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

// The register part of the A7xx GPU hardware init (docs/Hardware/Qualcomm/AdrenoA7xx.md section 7.3 steps 1 to 31, every resume): bus
// halts released, secure TSB cleared, clock gating (section 15.3, through the AdrenoGmu unit), bus QoS, UCHE apertures, counters, UBWC
// (9.4), hang detection, the protect table (7.4), APRIV, the debug-ECO bits, the interrupt mask (14.1) and the secure monitor's SMMU aperture.
// The A702 takes the A6xx-family path the section describes. The CP part (steps 32 to 42: SQE, ring, ME_INIT, zap, preemption) follows it.
//
// The caller holds the GMU OOB GPU_SET vote (section 7.3, first line) and releases it after the CP part; the A702 has no OOB.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"

namespace hardware::adreno_a7xx {

// Step 10: the UCHE trap base, never mapped in any GPU address space (section 9.1).
inline constexpr uint64_t kUcheTrapAddress = 0x0001fffffffff000ull;
// A702 (A6xx): UCHE_WRITE_RANGE_MAX = trap base + 0xfc0.
inline constexpr uint64_t kA6xxUcheWriteRangeMax = kUcheTrapAddress + 0xfc0;
// Step 24: CP_PROTECT_CNTL = ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE.
inline constexpr uint32_t kCpProtectCntlValue = 0x0b;
inline constexpr uint32_t kCpProtectSlots = 48;
// Steps 27-28 and the A702's single value.
inline constexpr uint32_t kCpAprivA7xx = 0x6f, kCpAprivBvLpac = 0x0f, kCpAprivA6xx = 0x6e;
// Step 18.
inline constexpr uint32_t kHangIntA7xx = (1u << 30) | 0xcfffff, kHangIntA702 = (1u << 30) | 0x3ffff;
// Step 20 (X1-85).
inline constexpr uint32_t kBicubicWeights[5] = {0, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0};
// Step 7.
inline constexpr uint32_t kGbifQosA7xx = 0x02120212, kGbifQosA702 = 0x3, kGbifQsbSide = 0x00071620;

struct HwInitInput {
  const ChipConfig* chip = nullptr;
  const adreno_gmu::ChipInfo* gmu_chip = nullptr;   // the AdrenoGmu catalog entry (clock-gating list, CGC triple)
  UbwcValues ubwc;                                  // ubwc_values() for the SoC
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr;   // step 31; null or not present(): no request
};

enum class HwInitStatus : uint8_t { Ok, BadInput };
const char* hw_init_status_name(HwInitStatus status);

struct HwInitReport {
  HwInitStatus status = HwInitStatus::BadInput;
  adreno_gmu::ClockGatingResult clock_gating = adreno_gmu::ClockGatingResult::Skipped;
  bool aperture_requested = false;
  adreno_gmu::SecureStatus aperture = adreno_gmu::SecureStatus::NotSupported;   // only logged on failure (section 7.3 step 31)
  uint32_t protect_slots = 0;
  [[nodiscard]] bool ok() const { return status == HwInitStatus::Ok; }
};

// Steps 1 to 31 in the document's order for the chip (A702: the A6xx-family path). A clock-gating handshake timeout is reported, not fatal (the
// load still completed, AdrenoGmu section 15.4).
[[nodiscard]] HwInitReport run_hw_init(adreno_gmu::AdrenoGmuRegisterMap& map, const HwInitInput& input, driver::ITimeSource& time);

// Step 24 alone: CP_PROTECT_CNTL and the chip's protect table. Returns the slots written (46 on A7xx, 39 on the A702).
uint32_t program_protect(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip);

// Step 11: the UCHE GMEM aperture [min, max] the chip programs, false where it is not written (A730, A702).
[[nodiscard]] bool uche_gmem_range(const ChipConfig& chip, uint64_t* min, uint64_t* max);

}  // namespace hardware::adreno_a7xx

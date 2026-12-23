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

// The Adreno A6xx hardware init sequence (docs/Hardware/Qualcomm/AdrenoA6xx.md section 7.2, steps 1 to 38, with 7.4 and 15.4), and the idle test
// of section 10.5.
//
// The GMU-side steps come from the AdrenoGmu unit (adreno_gmu::begin_gpu_init for steps 1-4, set_clock_gating for step 6, setup_busy_counter for
// step 23, end_gpu_init for step 38); the CP start (steps 29-37) from the AdrenoCommandStream unit (adreno_cs::bring_up_cp). This file holds what
// is particular to A6xx: the per-chip values of steps 5 to 28 and the CP protect table with 32 or 48 slots.
//
// Not locked: the device instance runs init from its start, resume and recovery paths, which it serialises.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a6xx {

// Section 7.4. CP_PROTECT_CNTL = ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE.
inline constexpr uint32_t kProtectCntl = 0xb;
// Section 5: 48 CP_PROTECT registers on A650-class parts (the Registers companion's array row says 32, the A630-class count).
inline constexpr uint32_t kProtectSlotsMax = 48;
// Writes CP_PROTECT_CNTL, then entries 0 .. n-2 that are not zero to CP_PROTECT[i] and the last entry to CP_PROTECT[slots - 1]. False (nothing
// written) for a table that does not fit its slots or the 48 CP_PROTECT registers.
[[nodiscard]] bool program_protect_table(driver::IRegisterSpace& gpu, const tables::ProtectTable& table);

// Section 10.5 for the CP idle wait: RBBM_STATUS has no busy bit but CP_AHB_BUSY_CX_MASTER, RBBM_INT_0_STATUS has no HANG_DETECT, and on GMU parts
// the GMU reports the GPU idle (GPU_GMU_AO_GPU_CX_BUSY_STATUS bit 23 clear). The ring-drained half is adreno_cs::wait_idle's.
class AdrenoA6xxIdle final : public adreno_cs::ICpIdleTest {
 public:
  AdrenoA6xxIdle(adreno_gmu::AdrenoGmuRegisterMap& map, bool gmu) : map_(map), gmu_(gmu) {}
  bool idle() override;

 private:
  adreno_gmu::AdrenoGmuRegisterMap& map_;
  bool gmu_;
};

// Everything hw_init uses. The ring and memptrs are attached; the SQE image is loaded (adreno_gmu::AdrenoGmuSqe::load).
struct HwInitInputs {
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;
  ChipInfo chip;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;   // from the device tree: an A619 with a wrapper node is "holi"
  adreno_gmu::AdrenoGmuOob* oob = nullptr;                          // null on wrapper parts
  bool boot_slumber_held = false;                                    // legacy GMU: firmware start left BOOT_SLUMBER set
  const UbwcProgram* ubwc = nullptr;
  adreno_cs::Ring* ring = nullptr;
  adreno_cs::Memptrs* memptrs = nullptr;
  uint64_t sqe_address = 0;
  bool firmware_where_am_i = false;                                  // the SQE image supports CP_WHERE_AM_I (section 8.1)
  uint32_t last_fence_issued = 0, last_fence_completed = 0;
  adreno_cs::ZapResult zap = adreno_cs::ZapResult::NoNode;           // from adreno_gmu::AdrenoGmuZap::prepare (see zap_result())
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr;               // the aperture call of step 29; may be null
  adreno_cs::WptrDoorbell* doorbell = nullptr;
  adreno_cs::IRptrReader* rptr = nullptr;
  adreno_cs::ICpIdleTest* idle = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
};

enum class HwInitError : uint8_t {
  None,
  BadInputs,       // a required input is missing
  Oob,             // step 1: the GMU did not take the GPU_SET vote
  Protect,         // step 24: the table does not fit
  Cp,              // steps 29-37: `cp` says which part
  OobRelease,      // step 38: the vote could not be released (init itself succeeded)
};
const char* hw_init_error_name(HwInitError error);

struct HwInitReport {
  HwInitError error = HwInitError::None;
  adreno_cs::BringUpError cp = adreno_cs::BringUpError::None;
  adreno_gmu::OobStatus oob = adreno_gmu::OobStatus::Ok;
  adreno_gmu::ClockGatingResult clock_gating = adreno_gmu::ClockGatingResult::Skipped;
  bool sptprac_failed = false;      // A619-holi SPTPRAC did not report on (logged; init goes on)
  bool aperture_failed = false;     // the aperture call failed (logged; init goes on)
  bool ok() const { return error == HwInitError::None; }
};

// The power control the host drives the chip with: the A610 family (A610, A612 with its RGMU, A702) runs the GMU-wrapper paths of section 1.2
// whatever its GMU node says, so it takes no OOB vote, no keep-alive and no AHB fence; every other chip keeps the probe's control (an A619 with a
// wrapper node is the "holi").
adreno_gmu::PowerControl host_power(const ChipInfo& chip, adreno_gmu::PowerControl power);
inline bool host_has_gmu(const ChipInfo& chip, adreno_gmu::PowerControl power) { return host_power(chip, power) != adreno_gmu::PowerControl::Wrapper; }

// The CP read-pointer policy of steps 32-33 for this chip and firmware.
adreno_cs::RptrPolicy rptr_policy(const ChipEntry& chip, bool firmware_where_am_i);

// The zap decision of AdrenoGmuZap::prepare as the CP bring-up takes it (Loaded, None -> NoNode, Unknown -> PasUnavailable, Failed).
adreno_cs::ZapResult zap_result(adreno_gmu::AdrenoGmuZap::State state);

// Section 7.2, steps 1 to 38. On a failure after step 1 the GPU_SET vote is still released; a failure after step 35 leaves the SQE halted.
[[nodiscard]] HwInitReport hw_init(const HwInitInputs& in);

}  // namespace hardware::adreno_a6xx

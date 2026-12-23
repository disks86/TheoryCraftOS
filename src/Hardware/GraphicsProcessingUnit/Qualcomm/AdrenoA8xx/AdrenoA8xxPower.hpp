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

// The A8xx register-level power steps (docs/Hardware/Qualcomm/AdrenoA8xx.md sections 6, 7 and 15):
//
//   set_hwcg()            section 7 "Hardware clock gating", the mainline (Linux) form: RBBM_CGC_0_PC = 0x702 on the A830 and the x285 family when
//                         enabling, the GMU AO CGC triple, the global load, the P2S handshake, and clearing GBIF_CX_CONFIG bit 0 when disabling
//   halt_bus()            section 15 "Bus halt": every poll a spin of up to 1 s whose timeout is noted and ignored
//   flush_perfcounters()  section 15 "Performance counter flush"
//   AdrenoA8xxIdleTest    section 15 "GPU idle test" as the adreno_cs::ICpIdleTest of the CP's idle wait
//   gx_is_on()            section 15 "GX power status" (CX_MISC on the A850 family)
//   read_always_on() / read_cp_always_on()    section 6 "GMU register access" and section 5 (the 19.2 MHz counters)
//   fenced_write()        section 6 "Fenced writes" with the aperture held on the global view
//
// The HWCG form follows mainline throughout (as the UBWC values do): the KGSL differences of section 7 (other GMU AO values, the bits 18:16 disable
// step, no RBBM_CLOCK_CNTL_GLOBAL = 0 after a failed handshake) are recorded in the status file. AdrenoGmu's set_clock_gating() is KGSL's form and is
// therefore not used on A8xx.
//
// GPU registers are reached through an open aperture scope on the global view, so that no pipe selection of another thread can redirect them; GMU
// registers through the GMU register map. Nothing here locks beyond the aperture scope.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a8xx {

// --- Hardware clock gating (section 7) ---
inline constexpr uint32_t kCgc0PcValue = 0x702;
inline constexpr uint32_t kGmuCgcDelayOn = 0x00110111, kGmuCgcHystOn = 0x00055555;
inline constexpr uint32_t kP2sTxDone = 1u << 0;   // RBBM_CGC_P2S_STATUS.TXDONE
inline constexpr uint64_t kP2sTimeoutUs = 10, kP2sIntervalUs = 1;
inline constexpr uint32_t kGbifCxConfigHwcgBit = 1u << 0;   // Linux's disable step
// The GMU CGC mode of the chip: no A8xx entry of the Linux table sets one, so 0 on every chip.
inline constexpr uint32_t kGmuCgcModeA8xx = 0;

enum class HwcgResult : uint8_t {
  Done,
  P2sTimeout,   // TXDONE did not set within 10 us: an error (Linux logs it and leaves RBBM_CLOCK_CNTL_GLOBAL at 1; init is not failed)
};
[[nodiscard]] HwcgResult set_hwcg(AdrenoA8xxAperture::Scope& scope, adreno_gmu::AdrenoGmuRegisterMap& gmu, const ChipInfo& chip,
                                  driver::ITimeSource& time, bool on);

// --- Bus halt (section 15) ---
inline constexpr uint64_t kHaltSpinUs = 1'000'000, kHaltIntervalUs = 10;
struct BusHaltReport {
  bool gx_timeout = false;        // RBBM_GBIF_HALT_ACK bit 0
  bool client_timeout = false;    // GBIF_HALT_ACK bit 0
  bool arbiter_timeout = false;   // GBIF_HALT_ACK bit 1
  bool any_timeout() const { return gx_timeout || client_timeout || arbiter_timeout; }
};
// `include_gx`: the forced power-off, or the graceful shutdown of a GPU marked hung. Every step runs whatever the polls found.
BusHaltReport halt_bus(AdrenoA8xxAperture::Scope& scope, driver::ITimeSource& time, bool include_gx);

// --- Performance counter flush (section 15) ---
inline constexpr uint64_t kPerfFlushTimeoutUs = 100'000, kPerfFlushIntervalUs = 100;
// Writes 1 to RBBM_PERFCTR_FLUSH_HOST_CMD and RBBM_SLICE_PERFCTR_FLUSH_HOST_CMD, then polls RBBM_PERFCTR_FLUSH_HOST_STATUS bit 0. False on timeout.
[[nodiscard]] bool flush_perfcounters(AdrenoA8xxAperture::Scope& scope, driver::ITimeSource& time);

// --- Idle (section 15) ---
inline constexpr uint32_t kRbbmIntHangDetect = 1u << 23;
inline constexpr uint32_t kRbbmStatusCpAhbBusyCxMaster = 1u << 0;
// The busy test once the ring has drained: the GMU reports idle (GPU_GMU_AO_GPU_CX_BUSY_STATUS bit 23 clear), RBBM_STATUS without
// CP_AHB_BUSY_CX_MASTER reads 0, and RBBM_INT_0_STATUS has no RBBM_HANG_DETECT. Takes the aperture itself: never call it with a scope open.
class AdrenoA8xxIdleTest final : public adreno_cs::ICpIdleTest {
 public:
  AdrenoA8xxIdleTest(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu) : aperture_(aperture), gmu_(gmu) {}
  bool idle() override;
  // The values the last test read (the timeout log of section 15).
  uint32_t last_rbbm_status() const { return status_; }
  uint32_t last_interrupt_status() const { return interrupts_; }
  bool last_gmu_busy() const { return gmu_busy_; }

 private:
  AdrenoA8xxAperture& aperture_;
  adreno_gmu::AdrenoGmuRegisterMap& gmu_;
  uint32_t status_ = 0, interrupts_ = 0;
  bool gmu_busy_ = false;
};

// Section 15 "GX power status": the A850 family from CX_MISC_GFX_PWR_CLK_STATUS (bits 3 and 4), the others from GMU_PWR_CLK_STATUS (bits 0 and 1).
bool gx_is_on(adreno_gmu::AdrenoGmuRegisterMap& gmu, const ChipInfo& chip);

// --- Counters ---
// GMU_ALWAYS_ON_COUNTER (19.2 MHz): _H, _L, _H again until the high reads agree (section 6).
uint64_t read_always_on(adreno_gmu::AdrenoGmuRegisterMap& gmu);
// CP_ALWAYS_ON_COUNTER (GX domain: GX must be on), read the same way through the global view.
uint64_t read_cp_always_on(AdrenoA8xxAperture::Scope& scope);
// GMU_CX_GMU_POWER_COUNTER_XOCLK_0 (busy cycles at 19.2 MHz, selected in hw_init step 17) and _XOCLK_1 (IFPC entries, step 9).
uint64_t read_busy_cycles(adreno_gmu::AdrenoGmuRegisterMap& gmu);
uint64_t read_ifpc_count(adreno_gmu::AdrenoGmuRegisterMap& gmu);

// --- Fenced writes (section 6) ---
// The CP_RB_WPTR drop bit and the context-switch range's (the preemption registers).
inline constexpr uint32_t kFenceMaskWptr = adreno_gmu::kFenceDroppedWrite, kFenceMaskPreemption = adreno_gmu::kFenceDroppedContextSwitch;
// GMU_AHB_FENCE_RANGE_0 as section 6 gives it: BIT31 | 0x32 << 18 | 0x8c0 (written by the GMU start, AdrenoGmu).
inline constexpr uint32_t kAhbFenceRange = 0x80c808c0;
// A fenced write of GPU register `reg` with the aperture on the global view (the scope is taken here: never call it with one open).
[[nodiscard]] adreno_gmu::FencedWrite fenced_write(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, driver::ITimeSource& time,
                                                   uint32_t reg, uint32_t value, uint32_t mask);
[[nodiscard]] adreno_gmu::FencedWrite fenced_write64(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, driver::ITimeSource& time,
                                                     uint32_t reg, uint64_t value, uint32_t mask);

}  // namespace hardware::adreno_a8xx

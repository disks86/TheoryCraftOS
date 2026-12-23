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

// The register-level power steps of the Adreno GMU unit (docs/Hardware/Qualcomm/AdrenoGmu.md sections 15.4, 15.5, 15.7 and 15.10):
//
// - power configuration at firmware start, the legacy GX rail vote, host-controlled SPTPRAC (A630 family);
// - the GX-on, GPU-idle and idle-level checks;
// - hardware clock gating on and off, through the chip's register list or the global CGC load of the A750 and A8xx;
// - bus halt (VBIF, GBIF, the A619 "holi" GX reset) and the GPU software reset;
// - the 64-bit always-on and busy counters.
//
// Each function is one documented sequence on the register map. None locks: the GMU instance serializes them with its other steps. Every
// wait goes through the ITimeSource the caller passes, so none may run in an interrupt routine except the pure reads (gx_is_on, gpu_idle,
// read_timestamp, read_busy_counter).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_gmu {

// The idle levels of section 15.5 (the values RPMH_POWER_STATE reports).
enum class IdleLevel : uint8_t { Active = 0, Sptp = 2, Ifpc = 3 };
// IFPC on chips with the IFPC flag, ACTIVE elsewhere (section 7.1 step 8).
IdleLevel default_idle_level(const ChipInfo& chip);

// ------------------------------------------------------------------------------------------------------------------- power configuration

// Section 15.5 "power config": the GMU bus and cache configuration, and on A6xx the inter-frame power collapse, SPTP hysteresis and RPMh vote
// enables for `idle`.
void power_config(AdrenoGmuRegisterMap& map, const ChipInfo& chip, IdleLevel idle);

// Section 15.5 "legacy GX rail on" (A630 family): BOOT_SLUMBER_OPTION = 0, GX_VOTE_IDX and MX_VOTE_IDX from `top_gx_vote` (the GX ARC vote of
// the highest GPU level, section 15.1), then the BOOT_SLUMBER OOB request, which the caller clears after GPU init.
[[nodiscard]] OobStatus legacy_gx_rail_on(AdrenoGmuRegisterMap& map, AdrenoGmuOob& oob, uint32_t top_gx_vote);

// SPTPRAC, host-controlled on legacy chips at idle level ACTIVE (section 15.5).
inline constexpr uint32_t kSptpracPowerOn = 0x778000, kSptpracPowerOff = 0x778001;
// Enable: POWER_CONTROL = 0x778000, then SPTPRAC_PWR_CLK_STATUS & 0x38 == 0x28 within 100 us (1 us interval).
[[nodiscard]] bool sptprac_enable(AdrenoGmuRegisterMap& map, driver::ITimeSource& time);
// Disable: GPU_CC_GX_GDSCR bit 11 (the GX GDSC follows SPTPRAC), POWER_CONTROL = 0x778001, then status bit 2 within 10 ms (100 us interval).
[[nodiscard]] bool sptprac_disable(AdrenoGmuRegisterMap& map, driver::ITimeSource& time);
// On when neither status bit 2 (power off) nor 4 (SP clock off) is set.
bool sptprac_is_on(AdrenoGmuRegisterMap& map);

// ------------------------------------------------------------------------------------------------------------------- state checks

// GX is powered (section 15.5 "GX on?"): always on wrapper chips; A6xx and the RGMU from SPTPRAC_PWR_CLK_STATUS bits 6 and 7, A7xx bits 0 and 1,
// A8xx GMU_PWR_CLK_STATUS bits 0 and 1, the A850 family CX_MISC_GFX_PWR_CLK_STATUS bits 3 and 4 (no `cx_mem`: taken as on).
bool gx_is_on(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power);
// The GMU sees the GPU idle: GPU_CX_BUSY_STATUS bit 23 clear.
bool gpu_idle(AdrenoGmuRegisterMap& map);
// The GMU reached `idle` after a collapse request: RPMH_POWER_STATE equals the level (SPTP counts as IFPC), and for IFPC GX is also off.
bool idle_level_reached(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, IdleLevel idle);

// ------------------------------------------------------------------------------------------------------------------- clock gating

enum class ClockGatingResult : uint8_t {
  Done,
  Unchanged,   // RBBM_CLOCK_CNTL already held the target (chips with a list)
  Skipped,     // an A6xx catalog entry without a list (the generic A618): nothing is touched
  Timeout,     // the P2S handshake of the global CGC load did not report TXDONE (the load was still completed)
};
// GMU_CX_GMU_WFI_CONFIG (GMU dword 0x1f802, KGSL gen7_reg.h; not in the Registers companion), written 3 with the A750's KGSL triple.
inline constexpr uint32_t kGmuCxGmuWfiConfig = 0x1f802;
// Section 15.4: enable writes the listed values, disable writes 0 everywhere a value is listed.
[[nodiscard]] ClockGatingResult set_clock_gating(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, bool enable);

// ------------------------------------------------------------------------------------------------------------------- bus halt and reset

// KGSL's poll of every halt acknowledgement (section 15.7).
inline constexpr uint64_t kHaltPollUs = 100;
inline constexpr uint64_t kHaltTimeoutUs = 100'000;

enum class HaltResult : uint8_t { Ok, Timeout };
struct HaltReport {
  HaltResult result = HaltResult::Ok;
  uint32_t register_offset = 0;   // on a timeout: the GPU register whose acknowledgement did not come
  uint32_t last_value = 0;        // and its last value
};
// Section 15.7 bus halt. `include_gx`: also halt the GX side (forced off, a detected hang). The A619 "holi" (power Wrapper on an A619) first
// resets the GX VBIF. On a timeout the sequence stops there and says where (the halt stays requested: the caller goes to the forced-off path).
[[nodiscard]] HaltReport halt_bus(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time, bool include_gx);

// Section 15.7 GPU software reset: RBBM_SW_RESET_CMD = 1 (assert) or 0, read back, 1 us; after asserting a further 100 us. Nothing on the A610
// and A8xx (no usable reset line); false then.
[[nodiscard]] bool software_reset(AdrenoGmuRegisterMap& map, const ChipInfo& chip, driver::ITimeSource& time, bool assert_reset);

// ------------------------------------------------------------------------------------------------------------------- counters

// CP_ALWAYS_ON_COUNTER (GPU register 0x980, 64-bit), the timestamp of GMU-wrapper chips.
inline constexpr uint32_t kCpAlwaysOnCounter = 0x980;
// The 19.2 MHz always-on counter (section 15.10): CP_ALWAYS_ON_COUNTER on wrapper chips, else the GMU counter of the chip (CX_AO_COUNTER on the
// A750 family, the A8xx offsets on A8xx), read high / low / high until the high word is stable.
uint64_t read_timestamp(AdrenoGmuRegisterMap& map, PowerControl power);
// The busy counter XOCLK_0 (section 7.5 step 5, 15.3), read the same way.
uint64_t read_busy_counter(AdrenoGmuRegisterMap& map);

}  // namespace hardware::adreno_gmu

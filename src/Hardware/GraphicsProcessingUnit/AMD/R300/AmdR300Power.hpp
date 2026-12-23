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

// Power management of an R300-R500 Radeon and the RS4xx-RS7xx cores (docs/Hardware/AMD/R300.PowerAgp.md sections 1 to 6, R300.md 15.1):
// which callbacks a chip uses, the dynamic-mode state choice, the display request gating around a clock change, the legacy and AVIVO
// "misc" steps (voltage GPIO or AtomBIOS SetVoltage, the reduced-speed, dynamic-voltage, HDP and back-bias PLL bits, the PCIE lane
// count), the PCIE lane count itself, the optional dynamic clock gating (the legacy routine or the AtomBIOS DynamicClockGating
// command), and the engine and memory clock change (the legacy SPLL code of RadeonKmsCore, or the AtomBIOS SetEngineClock and
// SetMemoryClock commands).
//
// The order of a power-state change (prepare, misc, engine clock, memory clock, finish, misc after the clocks when the engine clock goes
// down, then the watermarks) and the profile tables are RadeonKmsCore's (AmdRadeonPmChange, AmdRadeonPmProfile); this file is the family
// half those call. Everything runs in thread context under the caller's power-management lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmChange.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace power_reg {
// PLL registers (PowerAgp 4 and 6).
inline constexpr uint32_t kPllVclkEcpCntl = 0x08, kPllDynPwrmgtSclkLength = 0x0C, kPllSclkCntl = 0x0D, kPllDynSclkVolCntl = 0x0E;
inline constexpr uint32_t kPllHdpDynCntl = 0x10, kPllMclkCntl = 0x12, kPllSclkCntl2 = 0x1E, kPllMclkMisc = 0x1F;
inline constexpr uint32_t kPllDynBackbiasCntl = 0x29, kPllPixclksCntl = 0x2D, kPllSclkMoreCntl = 0x35;
// MMIO (PowerAgp 3, 6).
inline constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtc2GenCntl = 0x03F8, kDispReqEnB = 1u << 26;
inline constexpr uint32_t kD1CrtcControl = 0x6080, kAvivoCrtc2Offset = 0x0800, kDispReadRequestDisable = 1u << 24;
inline constexpr uint32_t kMemCntl = 0x0140, kUseCdChOnly = 1u << 2;
inline constexpr uint32_t kPcieLcLinkWidthCntl = 0xA2;
// SCLK_CNTL fields.
inline constexpr uint32_t kSclkDynStopLat = 0x7FF8;
inline constexpr uint32_t kForceDisp2 = 1u << 15, kForceCp = 1u << 16, kForceHdp = 1u << 17, kForceDisp1 = 1u << 18;
inline constexpr uint32_t kForceTop = 1u << 19, kForceE2 = 1u << 20, kForceVap = 1u << 21, kForceIdct = 1u << 22, kForceVip = 1u << 23;
inline constexpr uint32_t kForceSr = 1u << 25, kForcePx = 1u << 26, kForceTx = 1u << 27, kForceUs = 1u << 28, kForceTvSclk = 1u << 29;
inline constexpr uint32_t kForceSu = 1u << 30, kForceOv0 = 1u << 31;
// Bits 15-23 and 25-31.
inline constexpr uint32_t kSclkForceAll = 0xFEFF8000u;
// SCLK_CNTL2.
inline constexpr uint32_t kReducedSpeedSclkMode = 1u << 16, kReducedSpeedSclkSelMask = 3u << 17, kReducedSpeedSclkSelShift = 17;
inline constexpr uint32_t kTclMaxDynStopLat = 1u << 10, kGaMaxDynStopLat = 1u << 11, kCbaMaxDynStopLat = 1u << 12;
inline constexpr uint32_t kForceTcl = 1u << 13, kForceCba = 1u << 14, kForceGa = 1u << 15;
// SCLK_MORE_CNTL.
inline constexpr uint32_t kSclkMoreMaxDynStopLat = 0x7, kSclkMoreForceOn = 0x700;
inline constexpr uint32_t kReducedSpeedSclkEn = 1u << 16, kIoCgVoltageDrop = 1u << 17, kVoltageDropSync = 1u << 19;
inline constexpr uint32_t kVoltageDelaySelMask = 3u << 20, kVoltageDelaySelShift = 20;
// VCLK_ECP_CNTL and PIXCLKS_CNTL.
inline constexpr uint32_t kPixclkAlwaysOnB = 1u << 6, kPixclkDacAlwaysOnB = 1u << 7, kVclkDacBlankOff = 1u << 23;
inline constexpr uint32_t kPixclksGateAll = (1u << 6) | (1u << 7) | 0x000FFE00u;   // bits 6, 7 and 9-19
inline constexpr uint32_t kPixclksDac2BlankOff = 1u << 23;
// MCLK_MISC and MCLK_CNTL.
inline constexpr uint32_t kMcMclkDynEnable = 1u << 14, kIoMclkDynEnable = 1u << 15;
inline constexpr uint32_t kForceMclka = 1u << 16, kForceMclkb = 1u << 17, kForceYclka = 1u << 18, kForceYclkb = 1u << 19, kForceMc = 1u << 20;
inline constexpr uint32_t kDisableMcMclk = 1u << 21;   // DISABLE_MC_MCLKA and DISABLE_MC_MCLKB both mean bit 21 (PowerAgp 6)
// AVIVO misc registers.
inline constexpr uint32_t kReducedPowerLengthMask = 0xFF00u;   // DYN_PWRMGT_SCLK_LENGTH reduced-power high/low (11:8, 15:12)
inline constexpr uint32_t kVolIoCgVoltageDrop = 1u << 0, kVolVoltageDropSync = 1u << 2, kVolDelayShift = 3;
inline constexpr uint32_t kHdpForceOn = 1u << 0, kIoCgBackbiasEn = 1u << 0;
}  // namespace power_reg

// The ATOM PM_MISCINFO bits the misc step reads (PowerAgp 2).
namespace pm_misc_bits {
inline constexpr uint32_t kVoltageDropSupport = 0x00000004, kVoltageDropActiveHigh = 0x00000008;
inline constexpr uint32_t kReducedSpeedSclkEn = 0x00000100, kDynamicVoltageEn = 0x00000200;
inline constexpr uint32_t kDynClk3dIdle = 0x00400000, kDividerBy2 = 0x00800000, kDividerBy4 = 0x01000000;
inline constexpr uint32_t kDynamicHdpBlockEn = 0x02000000;
inline constexpr uint32_t kMisc2DynamicBackBiasEn = 0x00000004;
}  // namespace pm_misc_bits

// A power state's voltage description (PowerAgp 2, 4).
enum class PmVoltageKind : uint8_t { None, Gpio, Vddc };
struct PmVoltage {
  PmVoltageKind kind = PmVoltageKind::None;
  bool gpio_valid = false;
  uint32_t gpio_reg = 0;          // MMIO byte offset
  uint32_t gpio_mask = 0;
  bool active_high = false;
  uint32_t delay_us = 0;          // 0: no delay
  uint16_t vddc_id = 0;           // the AtomBIOS voltage id (VDDC)
};

// One power state with its (single) clock mode.
struct PmState {
  uint32_t engine_clock = 0, memory_clock = 0;   // 10 kHz
  PmVoltage voltage;
  uint32_t misc = 0, misc2 = 0;
  uint32_t pcie_lanes = 16;
  bool single_display_only = false;
  bool no_display = false;        // the clock mode's NO_DISPLAY flag
};

// Section 1: which callbacks a chip uses.
enum class PmMiscForm : uint8_t { Legacy, Avivo };
enum class PmClockPath : uint8_t { Legacy, Atom };
enum class ClockGatingPath : uint8_t { Legacy, Atom, None };
struct PmCallbacks {
  PmMiscForm misc = PmMiscForm::Legacy;
  PmClockPath clocks = PmClockPath::Legacy;
  bool memory_clock_settable = false;
  bool pcie_lanes = false;        // the rv370 lane callback (and the card is PCIE, not an IGP)
  ClockGatingPath clock_gating = ClockGatingPath::None;
};
// `atom_bios`: the board has an AtomBIOS image (the R420 group falls back to the legacy clocks without one).
PmCallbacks pm_callbacks(const AmdR300Chip& chip, bool atom_bios);

// Section 2, dynamic mode: the state to switch to for `action` (current state `current`, `active_crtcs` CRTCs running).
uint32_t pm_dynpm_state(ArrayView<const PmState> states, uint32_t current, uint32_t default_state, amd_radeon::DynpmAction action,
                        uint32_t active_crtcs);

// Section 3: display request gating of the enabled CRTCs (bit n: CRTC n).
void pm_prepare(AmdR300Access& access, uint32_t enabled_crtcs);
void pm_finish(AmdR300Access& access, uint32_t enabled_crtcs);

// Section 5: the lane count (anything but 0, 1, 2, 4, 8, 12 and 16 is x16). False on IGPs and non-PCIE cards (nothing done) or when the
// link did not come back from retraining within the standard poll (`wait` Timeout). Nothing is written when the width already matches.
[[nodiscard]] bool pm_set_pcie_lanes(AmdR300Access& access, uint32_t lanes, Wait* wait);
// 0 on IGPs and non-PCIE cards; otherwise the current width (codes 0-4 as 0, 1, 2, 4, 8; anything else reports 16).
uint32_t pm_get_pcie_lanes(AmdR300Access& access);

// Section 4.
struct PmMiscResult {
  bool voltage_written = false;           // a GPIO write or a SetVoltage run
  amd_radeon::AtomCall voltage_call = amd_radeon::AtomCall::NotApplicable;
  bool lanes_changed = false;
  Wait lanes_wait = Wait::Ok;
};
// The misc step for a change from `current` to `next`. `atom` runs SetVoltage for a VDDC voltage (may be null on legacy boards). Every
// step is done; false if a VDDC voltage could not be set (no runner, no table, a failed run) or the lane change failed.
[[nodiscard]] bool pm_misc(AmdR300Access& access, const PmState& next, const PmState& current, amd_radeon::IAmdRadeonAtomRunner* atom,
                           PmMiscResult* result);

// Section 6. Whether the `dynclks` option asks for dynamic clock gating at start-up (non-zero and not -1).
constexpr bool pm_dynclks_requested(int32_t option) { return option != 0 && option != -1; }
// The legacy routine (R300, R350, RV350, RV380, RS400, RS480; false for any other family, nothing written). `memory_bus_bits` is the
// memory bus width (the RV350/RV380 MCLK_CNTL rule).
[[nodiscard]] bool pm_legacy_clock_gating(AmdR300Access& access, bool enable, uint32_t memory_bus_bits);
// The AtomBIOS DynamicClockGating command (ucEnable).
[[nodiscard]] amd_radeon::AtomCall pm_atom_clock_gating(amd_radeon::IAmdRadeonAtomRunner& atom, bool enable);
// The start-up step: the chip's path when `option` asks for it, nothing otherwise (Ok).
[[nodiscard]] amd_radeon::AtomCall pm_clock_gating_startup(AmdR300Access& access, amd_radeon::IAmdRadeonAtomRunner* atom, bool atom_bios,
                                                           int32_t option, uint32_t memory_bus_bits);

// Engine and memory clock changes (R300.md 15.1, RadeonKmsCore 15.1). Clocks in 10 kHz.
class AmdR300PmClocks {
 public:
  // `reference`: the SPLL reference frequency from the BIOS (10 kHz). `atom` may be null on boards without an AtomBIOS image.
  AmdR300PmClocks(AmdR300Access& access, amd_radeon::IAmdRadeonAtomRunner* atom, bool atom_bios, uint32_t reference)
      : access_(access), atom_(atom), callbacks_(pm_callbacks(access.chip(), atom_bios)), reference_(reference) {}
  const PmCallbacks& callbacks() const { return callbacks_; }
  [[nodiscard]] bool set_engine_clock(uint32_t clock);
  // False on chips whose memory clock is fixed (the legacy path), nothing written.
  [[nodiscard]] bool set_memory_clock(uint32_t clock);

 private:
  AmdR300Access& access_;
  amd_radeon::IAmdRadeonAtomRunner* atom_;
  PmCallbacks callbacks_;
  uint32_t reference_;
};

}  // namespace hardware::amd_r300

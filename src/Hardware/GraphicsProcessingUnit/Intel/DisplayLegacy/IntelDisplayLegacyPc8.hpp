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

// LCPLL off and package C8 (docs/Hardware/Intel/DisplayLegacy.md section 15.5, Haswell and Broadwell). The conditions are checked from
// the registers (every pipe, DDI port, WRPLL and the SPLL off, power well 2 off, panel power, both backlight PWMs and the utility pin
// off, the PCH GTC off, no audio output enabled); the display interrupts are parked (all masked but the PCH hotplug of ports B to D,
// DDI A hotplug off, the PCH interrupt line clear: DisplayInterrupts::park_for_package_c8); then the Lynx Point part (LPT-LP partition
// level bit, CLKOUT_DP off) and the LCPLL disable of section 12.9 run. Leaving restores the LCPLL, the PCH reference clock (section 7.4)
// and the clock gating (section 7.2), and programs the hotplug detection again with the interrupt masks.
//
// The audio controller and the GT are not the display's: the family unit puts them into their low-power state itself. Used under the
// mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

// PCH_GTC_CTL (section 15.5): bit 31 enables the PCH global time code.
inline constexpr reg::Reg kPchGtcCtl{0xE7000, reg::Base::Absolute, 0, 0, 0, {}};
inline constexpr uint32_t kPchGtcEnable = 1u << 31;

// What keeps the package out of C8 (bits; 0 = nothing).
enum Pc8Blocker : uint32_t {
  kPc8PipeRunning = 1u << 0,      // TRANSCONF enable on transcoder A, B, C or eDP
  kPc8PortEnabled = 1u << 1,      // DDI_BUF_CTL enable on DDI A to E
  kPc8PllRunning = 1u << 2,       // SPLL or a WRPLL enabled
  kPc8PowerWell = 1u << 3,        // power well 2 on
  kPc8PanelPower = 1u << 4,       // PP_STATUS on, or PP_CONTROL power on
  kPc8CpuBacklight = 1u << 5,     // BLC_PWM_CPU_CTL2 enable
  kPc8PchBacklight = 1u << 6,     // BLC_PWM_PCH_CTL1 enable
  kPc8UtilityPin = 1u << 7,       // UTIL_PIN_CTL enable
  kPc8Gtc = 1u << 8,              // PCH_GTC_CTL enable
  kPc8AudioOutput = 1u << 9,      // an audio output enable (presence detect) in HSW_AUD_PIN_ELD_CP_VLD
};

// The Pc8Blocker bits read from the hardware. Haswell/Broadwell only (0 elsewhere).
[[nodiscard]] uint32_t pc8_blockers(const DisplayIo& io);

struct Pc8LeaveInputs {
  bool vga_present = false;            // a VGA output exists (LPT-H): CLKOUT_DP comes back with spread and FDI (section 7.4)
  ClockGatingInputs clock_gating{};
};

struct Pc8LeaveResult {
  bool lcpll_restored = false;         // the LCPLL was brought back: read the CDCLK again (section 7.5)
};

// Enters the LCPLL-off state. WrongPlatform except on Haswell/Broadwell with a Lynx Point PCH; WrongState with `blockers` set when a
// condition does not hold (nothing written), or when a hotplug interrupt is pending (masks restored); a failure of the Lynx Point
// sideband or of the LCPLL sequence is undone by the leave sequence with `inputs` (the same the caller would leave with) and returned.
// Ok also when already in the state (LCPLL_CTL power-down allowed).
[[nodiscard]] DisplayStatus pc8_enter(const DisplayIo& io, DisplayInterrupts& interrupts, const Pc8LeaveInputs& inputs,
                                      uint32_t* blockers = nullptr);
// Leaves it. Every step runs; the first failure is returned.
[[nodiscard]] DisplayStatus pc8_leave(const DisplayIo& io, DisplayInterrupts& interrupts, const Pc8LeaveInputs& inputs,
                                      Pc8LeaveResult* result = nullptr);

}  // namespace hardware::intel_display_legacy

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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPc8.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRefClock.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint8_t kDdiPorts = 5;          // DDI A to E
constexpr uint8_t kWrplls = 2;
constexpr uint8_t kAudioTranscoders = 3;  // A to C
constexpr uint32_t kAudioOutputEnable = 1u << 2;   // HSW_AUD_PIN_ELD_CP_VLD +2 per transcoder (section 12.25)

bool pc8_platform(const DisplayIo& io) {
  const Pch pch = io.chip().pch;
  return is_ddi(io.platform()) && (pch == Pch::LynxPointH || pch == Pch::LynxPointLp);
}

constexpr uint32_t bit_if(bool condition, uint32_t value) { return value & (0u - static_cast<uint32_t>(condition)); }

}  // namespace

uint32_t pc8_blockers(const DisplayIo& io) {
  if (!is_ddi(io.platform())) [[unlikely]] return 0;
  uint32_t blockers = 0;
  bool pipe_on = (io.read(reg::kTransconf, kTranscoderEdp) & reg::kTransconfEnable) != 0;
  for (uint8_t pipe = 0; pipe < io.map().pipes(); ++pipe) pipe_on |= (io.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0;
  blockers |= bit_if(pipe_on, kPc8PipeRunning);
  bool port_on = false;
  for (uint8_t port = 0; port < kDdiPorts; ++port) port_on |= (io.read(reg::kDdiBufCtl, port) & reg::kDdiBufCtlEnable) != 0;
  blockers |= bit_if(port_on, kPc8PortEnabled);
  bool pll_on = (io.read(reg::kSpllCtl) & reg::kSpllPllEnable) != 0;
  for (uint8_t pll = 0; pll < kWrplls; ++pll) pll_on |= (io.read(reg::kWrpllCtl, pll) & reg::kWrpllPllEnable) != 0;
  blockers |= bit_if(pll_on, kPc8PllRunning);
  blockers |= bit_if(hsw_power_well_enabled(io), kPc8PowerWell);
  const bool panel = (io.read(reg::kPpStatus) & reg::kPpOn) != 0 || (io.read(reg::kPpControl) & reg::kPanelPowerOn) != 0;
  blockers |= bit_if(panel, kPc8PanelPower);
  blockers |= bit_if((io.read(reg::kBlcPwmCpuCtl2) & reg::kBlmPwmEnable) != 0, kPc8CpuBacklight);
  blockers |= bit_if((io.read(reg::kBlcPwmPchCtl1) & reg::kBlmPwmEnable) != 0, kPc8PchBacklight);
  blockers |= bit_if((io.read(reg::kUtilPinCtl) & reg::kUtilPinEnable) != 0, kPc8UtilityPin);
  blockers |= bit_if((io.read(kPchGtcCtl) & kPchGtcEnable) != 0, kPc8Gtc);
  const uint32_t audio = io.read(reg::kHswAudPinEldCpVld);
  bool audio_on = false;
  for (uint8_t t = 0; t < kAudioTranscoders; ++t) audio_on |= (audio & (kAudioOutputEnable << (4 * t))) != 0;
  blockers |= bit_if(audio_on, kPc8AudioOutput);
  return blockers;
}

DisplayStatus pc8_enter(const DisplayIo& io, DisplayInterrupts& interrupts, const Pc8LeaveInputs& inputs, uint32_t* blockers) {
  if (blockers) *blockers = 0;
  if (!pc8_platform(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if ((io.read(reg::kLcpllCtl) & reg::kLcpllPowerDownAllow) != 0) return DisplayStatus::Ok;   // already there
  const uint32_t found = pc8_blockers(io);
  if (blockers) *blockers = found;
  if (found != 0) [[unlikely]] return DisplayStatus::WrongState;
  const DisplayStatus parked = interrupts.park_for_package_c8();
  if (parked != DisplayStatus::Ok) [[unlikely]] return parked;
  DisplayStatus status = lpt_lcpll_prepare(io);
  if (status == DisplayStatus::Ok) status = lcpll_disable(io);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    // Back to where it was: the LCPLL, CLKOUT_DP, the partition bit, the masks.
    (void)pc8_leave(io, interrupts, inputs);
    return status;
  }
  return DisplayStatus::Ok;
}

DisplayStatus pc8_leave(const DisplayIo& io, DisplayInterrupts& interrupts, const Pc8LeaveInputs& inputs, Pc8LeaveResult* result) {
  if (result) *result = {};
  if (!pc8_platform(io)) [[unlikely]] return DisplayStatus::WrongPlatform;
  bool restored = false;
  DisplayStatus first = lcpll_restore(io, &restored);
  if (result) result->lcpll_restored = restored;
  const DisplayStatus refclk = lpt_update_pch_refclk(io, inputs.vga_present);
  if (first == DisplayStatus::Ok) first = refclk;
  const DisplayStatus gating = apply_clock_gating(io, inputs.clock_gating);
  if (first == DisplayStatus::Ok) first = gating;
  interrupts.unpark_after_package_c8();
  return first;
}

}  // namespace hardware::intel_display_legacy

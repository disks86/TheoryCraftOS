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

// Display clock requests to the SMU, per version (docs/Hardware/AMD/DisplayCore.md section 15.1, the message sets of DisplayCore.Tables.md
// section 4, the DCN 6.0 DALSMC interface of DisplayCore.Dcn60.md sections 5.1 and 5.5): which mailbox and message set a version uses,
// the APU display messages (MHz arguments), the dGPU SetHardMinByFreq family with each version's PPCLK clock ids, the DCN 6.0 Set-then-Get
// confirmation polls, and the DCN 3.2 DISPCLK change in which the SMU owns DENTIST (the DID-126 step of the FIFO correction).
//
// Not here: DCN 2.0/2.0.1, whose display clocks go through the SMU driver's own messages (FirmwarePspSmu.md), DCE, whose DISPCLK goes
// through the VBIOS SetDCEClock table (AtomBios), and DCN 4.2/4.2.1, whose mailbox registers the document does not give (status file).
// Those versions report NotSupported. One requester per mailbox: the SMU takes one message at a time, the caller serialises.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplaySmuMessages.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_display {

// Where a version's display clock requests go.
struct AmdDisplaySmuRoute {
  SmuMailboxKind mailbox;
  AmdSmuMessageSet set;
};
[[nodiscard]] Optional<AmdDisplaySmuRoute> amd_display_smu_route(AmdDisplayVersion version);

// The PPCLK clock domains of the dGPU SetHardMinByFreq / SetHardMaxByFreq / GetDpmFreqByIndex / GetDcModeMaxDpmFreq messages.
enum class AmdPpClock : uint8_t { Gfxclk, Socclk, Uclk, Fclk, Dclk0, Vclk0, Dclk1, Vclk1, Dcfclk, Dispclk, Dppclk, Dprefclk, Pixclk, Phyclk, Dtbclk };
// The id of `clock` in the version's PPCLK list (15.1: DCN 3.0, 3.2, 4.0.1; DCN 3.0's DCEFCLK is Dcfclk); -1 when it has none.
[[nodiscard]] int32_t amd_display_pp_clock_id(AmdDisplayVersion version, AmdPpClock clock);

// kHz to MHz, rounded up (a clock request must be met) or down.
[[nodiscard]] constexpr uint32_t amd_display_khz_to_mhz_ceil(uint32_t khz) { return uint32_t((uint64_t(khz) + 999) / 1000); }

class AmdDisplayClockRequests {
 public:
  AmdDisplayClockRequests(driver::IRegisterSpace& mmio, driver::ITimeSource& time, AmdDisplayVersion version);

  // Whether the version sends display clock requests through a mailbox this class drives.
  bool available() const { return route_.has_value(); }
  // The message id of `message` in this version's set (0: none).
  [[nodiscard]] uint32_t message_id(AmdSmuMsg message) const;
  // One message: NotSupported when the version's set lacks it (or the version has no mailbox here).
  [[nodiscard]] ClockStatus send(AmdSmuMsg message, uint32_t argument, uint32_t* value = nullptr);
  [[nodiscard]] ClockStatus send4(AmdSmuMsg message, const uint32_t (&arguments)[4], uint32_t* value = nullptr);

  // DISPCLK at least `khz`. APU: SetDispclkFreq (MHz, rounded up; the SMU returns the clock it set, in MHz). dGPU: SetHardMinByFreq with
  // the version's DISPCLK id. DCN 6.0 (Dcn60.md 5.5): SetDispclkFreq rounded down, again rounded up if the returned clock (kHz) is below
  // the request, then GetDispclkFreq every 500 us for up to 1 s until it (rounded up to MHz) reaches the request. `actual_khz`, if
  // given, gets the clock the SMU reported (0 when the message returns none).
  [[nodiscard]] ClockStatus set_dispclk(uint32_t khz, uint32_t* actual_khz = nullptr);
  // DPPCLK at least `khz`: APU SetDppclkFreq, dGPU SetHardMinByFreq(DPPCLK), DCN 6.0 SetDppclkFreq then GetDppclkFreq as above.
  [[nodiscard]] ClockStatus set_dppclk(uint32_t khz, uint32_t* actual_khz = nullptr);
  // DPREFCLK (APU SetDprefclkFreq, MHz).
  [[nodiscard]] ClockStatus set_dprefclk(uint32_t khz, uint32_t* actual_khz = nullptr);
  // Hard minimum DCFCLK: APU SetHardMinDcfclkByFreq, dGPU SetHardMinByFreq(DCFCLK/DCEFCLK); DCN 6.0 then polls ReturnHardMinStatus
  // every 500 us for up to 1 s until it reports the minimum took effect (non-zero).
  [[nodiscard]] ClockStatus set_hard_min_dcfclk(uint32_t khz);
  // Deep-sleep DCFCLK minimum (SetMinDeepSleepDcfclk, DCN 3.0's SetMinDeepSleepDcefclk), MHz rounded up.
  [[nodiscard]] ClockStatus set_deep_sleep_dcfclk(uint32_t khz);
  // DTBCLK. APU: SetDtbClk (DCN 3.1.6: SetDtbclkFreq) takes on/off, so any non-zero `khz` turns it on and 0 off. dGPU: SetHardMinByFreq
  // (DTBCLK) in MHz. DCN 6.0: SetDtbClk in MHz, then GetDtbclkFreq every 500 us for up to 1 s.
  [[nodiscard]] ClockStatus set_dtbclk(uint32_t khz);
  // The number of active displays (SetDisplayCount; NumOfDisplays on the dGPU).
  [[nodiscard]] ClockStatus set_display_count(uint32_t displays);
  // SetDisplayIdleOptimizations: the bits of the version (DCN 6.0: bit 0 DF requests off, bit 1 PHY reference clock off, bit 2 S0i2).
  [[nodiscard]] ClockStatus set_idle_optimizations(uint32_t bits);
  // The SMU's firmware version (GetSmuVersion / GetPmfwVersion).
  [[nodiscard]] ClockStatus firmware_version(uint32_t* version);

  // dGPU (DCN 3.0, 3.2, 4.0.1): clock id << 16 | MHz, level, or id << 16. NotSupported for a clock the version's list lacks.
  [[nodiscard]] ClockStatus set_hard_min(AmdPpClock clock, uint32_t mhz);
  [[nodiscard]] ClockStatus set_hard_max(AmdPpClock clock, uint32_t mhz);
  [[nodiscard]] ClockStatus dpm_frequency(AmdPpClock clock, uint32_t level, uint32_t* mhz);
  [[nodiscard]] ClockStatus dc_mode_max_frequency(AmdPpClock clock, uint32_t* mhz);
  // DCN 3.0 SetDisplayRefreshFromMall: timer scale << 7 | delay << 1 | enable (delay 6 bits, scale up to 25 bits).
  [[nodiscard]] ClockStatus set_display_refresh_from_mall(bool enable, uint32_t delay, uint32_t timer_scale);

  // DCN 3.2: DISPCLK through the SMU with the FIFO correction around DID 127 (15.1). The current DID is read from DENTIST (the SMU wrote
  // it); leaving 127 drops pixels before the request; entering 127 first asks for the DID-126 clock (SetHardMinByFreq(DISPCLK,
  // 4 x VCO / q(126) in MHz, rounded down)) and adds pixels; then the target clock is requested.
  [[nodiscard]] ClockStatus set_dispclk_with_fifo_correction(AmdDisplayClocks& clocks, uint32_t khz, uint32_t vco_khz,
                                                             ArrayView<const AmdDisplayActiveStream> streams);

 private:
  [[nodiscard]] ClockStatus set_through_hard_min(AmdPpClock clock, uint32_t khz);
  [[nodiscard]] ClockStatus dalsmc_set_and_confirm(AmdSmuMsg set, AmdSmuMsg get, uint32_t mhz, uint32_t khz, uint32_t* actual_khz);
  [[nodiscard]] ClockStatus dalsmc_poll(AmdSmuMsg get, uint32_t khz);

  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
  Optional<AmdDisplaySmuRoute> route_;
  AmdDisplaySmuMailbox mailbox_;
};

}  // namespace hardware::amd_display

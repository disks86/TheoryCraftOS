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

// Display power wells (docs/Hardware/Intel/DisplayLegacy.md sections 7.7 and 15.1):
//   - Haswell/Broadwell power well 2 through HSW_PWR_WELL_CTL2, with the takeover of a BIOS request.
//   - Valleyview Punit wells (display, DPIO common lane, TX and RX lanes) over the IOSF sideband, the display well initialisation and
//     de-initialisation, and the DPIO common lane reset.
//   - Cherryview: the pipe A well (PUNIT_REG_DSPSSPM), the two DPIO PHYs' common lane wells, and the software copy of the write-mostly
//     DISPLAY_PHY_CONTROL with its lane power-down overrides.
//
// What happens in other parts of the driver when a well changes (interrupt registers re-initialised, hotplug set up, PPS state reset)
// is reached through IDisplayPowerHooks, which the display engine object implements.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

class IDisplayPowerHooks {
 public:
  // Haswell/Broadwell power well 2 came on: Broadwell re-initialises GEN8_DE_PIPE_IMR/IER of pipes B and C (section 14.4).
  virtual void power_well_2_enabled() = 0;
  // Before power well 2 goes off: Broadwell masks and clears the pipe B/C interrupt registers.
  virtual void power_well_2_disabling() = 0;
  // Valleyview/Cherryview display well initialised (steps 1 and 2 done, VGA off, PPS unlocked): enable the display interrupts, set up
  // hotplug and reset the CRT hotplug block (section 7.7 step 3).
  virtual void display_well_enabled() = 0;
  // Before the display well goes off: disable the display interrupts and reset the software state of both panel power sequencers.
  virtual void display_well_disabling() = 0;

 protected:
  constexpr IDisplayPowerHooks() = default;
  ~IDisplayPowerHooks() = default;
};

// --- Haswell / Broadwell power well 2

inline constexpr uint32_t kPowerWellRequest = 1u << 31;
inline constexpr uint32_t kPowerWellState = 1u << 30;
inline constexpr uint64_t kPowerWellTimeoutUs = 1000;

// Requests the well in HSW_PWR_WELL_CTL2 and waits for its state; then the hooks and the VGA control rewrite (section 7.3). On a
// timeout the request is withdrawn again. `hooks` may be null.
[[nodiscard]] DisplayStatus hsw_power_well_enable(const DisplayIo& io, IDisplayPowerHooks* hooks);
// Withdraws the driver's request. The well stays on while the BIOS, KVMR or debug register still requests it: then nothing is waited
// for and `still_on` (if given) is set; otherwise the state bit must clear within 1 ms.
[[nodiscard]] DisplayStatus hsw_power_well_disable(const DisplayIo& io, IDisplayPowerHooks* hooks, bool* still_on = nullptr);
// At takeover: a BIOS request (HSW_PWR_WELL_CTL1 bit 31) becomes the driver's, and the BIOS bit is cleared.
[[nodiscard]] DisplayStatus hsw_power_well_takeover(const DisplayIo& io, IDisplayPowerHooks* hooks);
[[nodiscard]] bool hsw_power_well_enabled(const DisplayIo& io);

// --- Valleyview / Cherryview Punit wells

// Indices of section 7.7 (PUNIT_PWGT_IDX_*).
enum class PunitWell : uint8_t {
  Display = 3,
  DpioCommonBc = 5,
  DpioTxBLanes01 = 6,
  DpioTxBLanes23 = 7,
  DpioTxCLanes01 = 8,
  DpioTxCLanes23 = 9,
  DpioRx0 = 0x0A,
  DpioRx1 = 0x0B,
  DpioCommonD = 0x0C,   // Cherryview
};

// The two-bit states of a well (0 on, 1 clock gated, 2 reset, 3 power gated).
enum class WellState : uint8_t { On = 0, ClockGated = 1, Reset = 2, PowerGated = 3 };

inline constexpr uint64_t kPunitPollUs = 500;
inline constexpr uint64_t kPunitTimeoutUs = 100000;

// Sets a Punit well: nothing if the status already matches, otherwise the control field, then the status polled every 500 us up to
// 100 ms.
[[nodiscard]] DisplayStatus punit_set_well(const DisplayIo& io, PunitWell well, WellState state);
[[nodiscard]] DisplayStatus punit_well_state(const DisplayIo& io, PunitWell well, WellState* state);
// Cherryview pipe wells in PUNIT_REG_DSPSSPM (pipe A is the one the document uses).
[[nodiscard]] DisplayStatus chv_set_pipe_well(const DisplayIo& io, uint8_t pipe, WellState state);

// Valleyview display well (Cherryview: the pipe A well) on, then the initialisation of section 7.7 steps 1 to 3. `rawclk_mhz` is the
// raw clock of section 7.6. A failure after power-on powers the well down again.
[[nodiscard]] DisplayStatus vlv_display_well_enable(const DisplayIo& io, IDisplayPowerHooks* hooks, IVgaPorts* ports, uint32_t rawclk_mhz);
// De-initialisation (hooks), then power gate.
[[nodiscard]] DisplayStatus vlv_display_well_disable(const DisplayIo& io, IDisplayPowerHooks* hooks);
// The initialisation alone (steps 1 to 3), for a well the firmware left on.
void vlv_display_well_init(const DisplayIo& io, IDisplayPowerHooks* hooks, IVgaPorts* ports, uint32_t rawclk_mhz);

// Valleyview DPIO common lane well: on, then DPIO_CMNRST set. Off: every pipe PLL must be off (WrongState), DPIO_CMNRST cleared,
// power gated.
[[nodiscard]] DisplayStatus vlv_dpio_common_enable(const DisplayIo& io);
[[nodiscard]] DisplayStatus vlv_dpio_common_disable(const DisplayIo& io);

// --- Cherryview DPIO PHYs

// The software copy of DISPLAY_PHY_CONTROL (section 7.7: the register is write-mostly). One per display.
class ChvPhyControl {
 public:
  [[nodiscard]] uint32_t value() const { return value_; }
  void set_value(uint32_t value) { value_ = value; }
  void set_common_lane_reset_deasserted(uint8_t phy, bool deasserted);
  // Keeps the lanes of `off_mask` (4 bits) of a channel powered down: the mask into PHY_CH_POWER_DOWN_OVRD and OVRD_EN set.
  void override_lanes(uint8_t phy, uint8_t channel, uint8_t off_mask);
  // Hands the channel's lane power back to the hardware (OVRD_EN cleared).
  void release_lanes(uint8_t phy, uint8_t channel);
  // PHY_LDO_SEQ_DELAY: 0 = 0 ns, 1 = 200 ns, 2 = 600 ns.
  void set_ldo_delay(uint8_t phy, uint8_t delay);
  // PHY_CH_POWER_MODE: 1 = SU_PSR, 7 = DEEP_PSR.
  void set_power_mode(uint8_t phy, uint8_t channel, uint8_t mode);
  // Writes the copy to the register.
  void write(const DisplayIo& io) const;

 private:
  uint32_t value_ = 0;
};

// Section 7.7 Cherryview PHY common lane enable (steps 1 to 5) for PHY 0 (ports B, C) or 1 (port D). A failure gates the well again.
[[nodiscard]] DisplayStatus chv_phy_common_enable(const DisplayIo& io, uint8_t phy, ChvPhyControl& control);
// Every PLL of that PHY must be off (WrongState); clears PHY_COM_LANE_RESET_DEASSERT; power gates the well.
[[nodiscard]] DisplayStatus chv_phy_common_disable(const DisplayIo& io, uint8_t phy, ChvPhyControl& control);

}  // namespace hardware::intel_display_legacy

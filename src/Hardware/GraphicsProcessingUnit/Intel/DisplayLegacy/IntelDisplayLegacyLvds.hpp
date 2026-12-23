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

// The LVDS panel port of the mobile parts (docs/Hardware/Intel/DisplayLegacy.md section 12.14): the GMCH and PCH registers, the single
// or dual channel choice, the colour depth the firmware wired, the pre-enable value (firmware value with the port and the A0-A2 pairs on,
// pipe select, the Gen2/Gen3 border, the B channel, the A3 pair, the sync polarities, Gen4 dithering), and the enable and disable
// sequences around the panel power sequencer (IntelDisplayLegacyPps) and the backlight (IntelDisplayLegacyBacklight).
//
// The panel's fixed mode is the only mode the port runs (other modes go through the panel fitter, section 5.5); where it comes from (VBT,
// EDID over the panel DDC pin, the running pipe) is the caller's. The channel choice also selects the PLL limits (section 12.5).
// Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// Above this fixed-mode clock a panel is always dual channel (section 12.14).
inline constexpr uint32_t kLvdsSingleChannelMaxKhz = 112999;

// The LVDS register of a chip that has the port (a mobile part whose platform lists LVDS); empty otherwise.
[[nodiscard]] Optional<reg::Reg> lvds_register(const Chip& chip);

struct LvdsSettings {
  uint8_t pipe = 1;
  bool dual_channel = false;
  uint32_t bpp = 0;             // 18 or 24; 0: as the firmware wired the A3 pair
  bool panel_fitter = false;    // the fitter scales to the panel (Gen2/Gen3: no border then)
  bool hsync_high = false;
  bool vsync_high = false;
};

class IntelDisplayLegacyLvds {
 public:
  // Keeps the register value the firmware left (the base of every value written later).
  explicit IntelDisplayLegacyLvds(const DisplayIo& io);
  IntelDisplayLegacyLvds(const IntelDisplayLegacyLvds&) = delete;
  IntelDisplayLegacyLvds& operator=(const IntelDisplayLegacyLvds&) = delete;

  [[nodiscard]] bool exists() const { return exists_; }
  [[nodiscard]] uint32_t firmware_value() const { return firmware_; }
  // The firmware lit the panel (LVDS_PORT_EN in the value it left).
  [[nodiscard]] bool firmware_lit() const { return (firmware_ & reg::kLvdsPortEn) != 0; }
  // LVDS_DETECTED (PCH: the strap says a panel is wired).
  [[nodiscard]] bool detected() const;
  // 24 when the firmware powered the A3 pair, else 18.
  [[nodiscard]] uint32_t firmware_bpp() const;
  // Dual channel above 112999 kHz; else the VBT setting (`vbt_dual`: -1 none, 0 single, 1 dual), else the B-channel bits of the
  // firmware value when the firmware lit the panel, else single.
  [[nodiscard]] bool dual_channel(uint32_t fixed_clock_khz, int8_t vbt_dual) const;

  // The pre-enable value; empty for a pipe the port cannot use (Gen2/Gen3: pipe B only; GMCH/IBX: A or B; CPT: A to C) or a bpp other
  // than 0, 18, 24.
  [[nodiscard]] Optional<uint32_t> value(const LvdsSettings& settings) const;
  // Pre-enable (before the PLL, which needs the LVDS pins powered to lock): the PPS setup with the firmware's delays (when `pps` is
  // given), then the value, posting read. WrongPlatform without the port; InvalidArgument when value() refuses the settings.
  [[nodiscard]] DisplayStatus pre_enable(const LvdsSettings& settings, IntelDisplayLegacyPps* pps);
  // Enable: LVDS_PORT_EN, posting read; panel power on (Timeout when PP_STATUS does not report it: the port is turned off again);
  // the backlight at `level` (when given). WrongState before pre_enable().
  [[nodiscard]] DisplayStatus enable(IntelDisplayLegacyPps& pps, IntelDisplayLegacyBacklight* backlight, uint32_t level);
  // Disable: backlight off, panel power off, LVDS_PORT_EN off (posting read; also after a panel that did not report off, whose Timeout
  // is returned).
  [[nodiscard]] DisplayStatus disable(IntelDisplayLegacyPps& pps, IntelDisplayLegacyBacklight* backlight);

 private:
  DisplayIo io_;
  bool exists_ = false;
  reg::Reg reg_{};
  uint32_t firmware_ = 0;
  uint32_t value_ = 0;
  bool prepared_ = false;
};

}  // namespace hardware::intel_display_legacy

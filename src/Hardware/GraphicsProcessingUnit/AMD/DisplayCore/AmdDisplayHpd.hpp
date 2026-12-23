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

// Hot plug detect pins (docs/Hardware/AMD/DisplayCore.md 12.15 and 14): enabling a pin with the debounce filter of its connector, the
// debounced and raw sense, the connect/disconnect interrupt (enable, acknowledge and re-arm on the opposite polarity) and the HPD RX
// (short pulse) interrupt. No state is kept; each pin has one caller at a time (the interrupt handler or the connector's worker).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"

namespace hardware::amd_display {

// The connector kinds whose debounce 12.15 gives (eDP and LVDS: the filter is left unprogrammed).
enum class AmdDisplayHpdConnector : uint8_t { Dvi, Hdmi, HdmiFrl, DisplayPort, DisplayPortMst, Edp, Lvds };

// DC_HPD_TOGGLE_FILT_CNTL values in 10 ms units; `program` false for eDP/LVDS.
struct AmdDisplayHpdFilter {
  bool program;
  uint32_t connect_delay, disconnect_delay;
};
[[nodiscard]] AmdDisplayHpdFilter amd_display_hpd_filter(AmdDisplayHpdConnector connector);

class AmdDisplayHpd {
 public:
  explicit AmdDisplayHpd(AmdDisplayRegisterMap& registers) : registers_(registers) {}

  // DC_HPD_EN = 1 and the connector's debounce.
  [[nodiscard]] AmdDisplayStatus enable(uint32_t hpd, AmdDisplayHpdConnector connector);
  [[nodiscard]] AmdDisplayStatus disable(uint32_t hpd);
  // DC_HPD_SENSE_DELAYED (debounced) and DC_HPD_SENSE (raw).
  [[nodiscard]] AmdDisplayStatus connected(uint32_t hpd, bool* is_connected);
  [[nodiscard]] AmdDisplayStatus raw_sense(uint32_t hpd, bool* sense);
  // Arm the connect/disconnect interrupt: polarity opposite to the current debounced sense, then DC_HPD_INT_EN.
  [[nodiscard]] AmdDisplayStatus set_interrupt(uint32_t hpd, bool enable);
  // After a connect/disconnect interrupt: acknowledge, then re-arm on the opposite of the current sense. Returns the sense.
  [[nodiscard]] AmdDisplayStatus handle_interrupt(uint32_t hpd, bool* is_connected);
  // HPD RX (DP short pulse).
  [[nodiscard]] AmdDisplayStatus set_rx_interrupt(uint32_t hpd, bool enable);
  [[nodiscard]] AmdDisplayStatus acknowledge_rx_interrupt(uint32_t hpd);

 private:
  AmdDisplayRegisterMap& registers_;
};

}  // namespace hardware::amd_display

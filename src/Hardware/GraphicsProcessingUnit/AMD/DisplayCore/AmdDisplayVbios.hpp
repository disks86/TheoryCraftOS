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

// The VBIOS command tables the display engine's sequences call (docs/Hardware/AMD/DisplayCore.md 7.1, 7.2 steps 3 and 5, 7.3 step 5,
// 12.7, 12.8, 15.1, written against docs/Hardware/AMD/AtomBios.md 12.9 to 12.11): EnableDispPowerGating, the UNIPHY/DIG transmitter
// control, SetPixelClock and SetDCEClock, and the "accelerated mode" scratch flag. The AtomBios unit (or the GPU family unit that owns
// the interpreter) implements this interface: it builds the parameter structure of the table revision the VBIOS carries and runs it.
// Each call returns false when the table is missing or reports a failure.
#pragma once
#include <stdint.h>

namespace hardware::amd_display {

// EnableDispPowerGating actions (ATOM_INIT, ATOM_ENABLE, ATOM_DISABLE).
enum class AmdVbiosPipeGating : uint8_t { Init, Enable, Disable };

// Transmitter control actions of AtomBios.md 12.10 (INIT, ENABLE, DISABLE, POWER_ON, POWER_OFF).
enum class AmdVbiosTransmitterAction : uint8_t { Init, Enable, Disable, PanelPowerOn, PanelPowerOff };

// The encoder mode of the transmitter and pixel clock tables (ATOM_ENCODER_MODE_*, as AtomBios.md 12.10 picks it).
enum class AmdVbiosEncoderMode : uint8_t { DisplayPort, Dvi, Hdmi, Lvds };

// What a transmitter call needs; the AtomBios side maps it onto the table revision (PHY id, link, clock source, HPD id = hpd + 1).
struct AmdVbiosTransmitter {
  uint8_t transmitter = 0;           // the PHY (UNIPHY A..G = 0..6)
  uint8_t dig = 0;                   // the DIG encoder driving it (0-based)
  uint8_t hpd = 0;                   // 0-based HPD pin
  uint8_t lanes = 4;
  uint16_t connector_object_id = 0;  // INIT: the connector of the display object table
  AmdVbiosEncoderMode mode = AmdVbiosEncoderMode::DisplayPort;
  uint32_t symbol_clock_khz = 0;     // ENABLE: DP link rate (symbol clock) or TMDS character clock
};

// SetPixelClock for one OTG (crev 7: the clock in 100 Hz units, the deep-colour ratio from the depth).
struct AmdVbiosPixelClock {
  uint8_t otg = 0;
  uint8_t pll = 0;                   // the PHY PLL or DP DTO the table programs
  uint8_t transmitter = 0;
  uint32_t clock_100hz = 0;
  uint8_t bpc = 8;                   // 8, 10, 12, 16: the HDMI deep-colour ratio
  AmdVbiosEncoderMode mode = AmdVbiosEncoderMode::Hdmi;
  bool dvi_dual_link = false;
};

enum class AmdVbiosDceClock : uint8_t { Dispclk, Dprefclk };

class IAmdDisplayVbios {
 public:
  // The VBIOS scratch flag "accelerated mode" (7.2 step 2 skips the VGA release when it is set).
  virtual bool accelerated_mode() = 0;
  // EnableDispPowerGating for `controller` (1-based: controller 1 = pipe 0).
  virtual bool enable_disp_power_gating(uint32_t controller, AmdVbiosPipeGating action) = 0;
  virtual bool transmitter_control(const AmdVbiosTransmitter& transmitter, AmdVbiosTransmitterAction action) = 0;
  virtual bool set_pixel_clock(const AmdVbiosPixelClock& clock) = 0;
  // SetDCEClock (DCE 8+) or SetPixelClock with the DCPLL (DCE 6); `actual_khz` gets what the table reports.
  virtual bool set_dce_clock(AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) = 0;

 protected:
  IAmdDisplayVbios() = default;
  ~IAmdDisplayVbios() = default;
};

}  // namespace hardware::amd_display

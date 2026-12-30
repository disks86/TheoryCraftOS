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

// The video BIOS side of the GC 10.3 display (docs/Hardware/AMD/Navi2x.md 12, DisplayCore.md 7.2 steps 2, 3 and 5, 7.3 step 5, 12.1,
// 12.8, 15.1; written against AtomBios.md 7.5, 12.5, 12.16 and 12.17, the DC protocols of the atomfirmware command tables):
//
//   - the command tables DisplayCore's DCN sequences call (amd_display::IAmdDisplayVbios), run by the AtomBios unit's interpreter on the
//     board's image: enabledisppowergating (controller n = pipe n - 1), dig1transmittercontrol (PHY A..F; on DCN 3.0 DIG n drives PHY n,
//     DisplayCore.md 12.1; the HPD select is pin + 1; DC's digfe_sel 0), setpixelclock (the clock in kHz the AtomBios unit converts for
//     its revision, the deep-colour depth, PLL ids COMBOPHY_PLL0-5 / DP_DTO), setdceclock 2.1 from GCK_DFS for DISPCLK and DPREFCLK, and
//     the ATOM_S6_ACC_MODE bit of BIOS_SCRATCH_6 (accelerated mode);
//   - the display clocks of 12.16: the crystal (dce_info dce_refclk, 27 MHz if 0) that feeds the DCCG reference of 7.2 step 4, and the
//     DENTIST VCO of 15.1 (dce_info 4.4 / 4.5 dispclk_pll_vco_freq, else DisplayCore.md's default of 3.6 GHz);
//   - the board's links (7.2 step 5, 12.15): one per counting display path of displayobjectinfo 1.4 / 1.5 (12.5), the PHY from the path's
//     UNIPHY encoder object, the HPD pin from the path's HPD record through gpio_pin_lut (DC_GPIO_HPD_A, DisplayCore's DCN 3.0 / 3.1
//     register companions: segment 2 dword 0x28F5, HPD1..6 at bits 0, 8, 16, 24, 26, 28), the encoder mode and debounce from the connector.
//
// Threads: the tables run under the interpreter's own context lock; the calls come from the display engine's start / stop path, one at a
// time (last_error() is that thread's).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVbios.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

// DCN 3.0 has six DIG link encoders and PHYs (UNIPHY A..F); the chips with fewer pipes have fewer (DisplayCore.md 1.2).
inline constexpr uint32_t kDisplayPhys = 6;
inline constexpr uint32_t kDisplayHpdPins = 6;
inline constexpr uint32_t kDefaultDentistVcoKhz = 3'600'000;   // DisplayCore.md 15.1
inline constexpr uint32_t kDefaultCrystalKhz = 27'000;         // AtomBios.md 12.16
// DC_GPIO_HPD_A: segment 2 of the display IP, dword 0x28F5 (DisplayCore.RegistersDcn30.md and RegistersDcn31.md), and each pin's bit.
inline constexpr uint32_t kDcGpioHpdASegment = 2, kDcGpioHpdADword = 0x28F5;
inline constexpr uint8_t kDcGpioHpdShift[kDisplayHpdPins] = {0, 8, 16, 24, 26, 28};
// ATOM_S6_ACC_MODE in BIOS_SCRATCH_6 (AtomBios.md 7.5).
inline constexpr uint32_t kScratch6AcceleratedMode = 0x10;

enum class VcoSource : uint8_t { kDceInfo, kDefault };
struct DisplayVbiosClocks {
  uint32_t crystal_khz = 0;
  uint32_t dentist_vco_khz = 0;
  VcoSource vco_source = VcoSource::kDefault;
  uint32_t dpphy_refclk_khz = 0;
};
// The clocks of 12.16 (AtomBios read_display_clocks: BadRevision / TableMissing passed on).
[[nodiscard]] amd_atom::AtomError display_vbios_clocks(const amd_atom::AmdAtomImage& image, DisplayVbiosClocks* out);

// One link of the board (7.2 step 5) with what the hot-plug setup needs.
struct DisplayLink {
  amd_display::AmdVbiosTransmitter transmitter;
  amd_atom::AtomConnectorType connector = amd_atom::AtomConnectorType::Unknown;
  bool has_hpd = false;           // the HPD record named a pin of DC_GPIO_HPD_A
  bool internal = false;          // the connector caps record marks an internal (eDP) display
};
inline constexpr uint32_t kMaxDisplayLinks = kDisplayPhys;
struct DisplayLinks {
  uint32_t count = 0;
  DisplayLink links[kMaxDisplayLinks];
  uint32_t skipped = 0;           // counting paths whose encoder is not one of the chip's UNIPHYs, a second path on one PHY, or no mode
  [[nodiscard]] uint32_t hpd_pins() const;   // the HPD pins of the links, a bit each
  // The transmitters in link order, copied into `storage`.
  [[nodiscard]] ArrayView<const amd_display::AmdVbiosTransmitter> transmitters(amd_display::AmdVbiosTransmitter (&storage)[kMaxDisplayLinks]) const;
};

// The PHY (0 = A .. 5 = F) of an encoder object (type 2 in bits 15:12, enum in 11:8, id in 7:0): the ObjectID.h ids 0x1E / 0x20 / 0x21
// (UNIPHY, UNIPHY1, UNIPHY2) or the atomfirmware ids 1 / 2 / 3, enum 1 = link A, 2 = link B. False for anything else.
[[nodiscard]] bool display_phy_of_encoder(uint16_t encoder_object, uint8_t* phy);
// DisplayCore's encoder mode for a connector (DP / eDP: DisplayPort; HDMI: Hdmi; DVI-D / DVI-I: Dvi; LVDS: Lvds); false for VGA, TV and
// unknown connectors (DCN has no DAC).
[[nodiscard]] bool display_encoder_mode(amd_atom::AtomConnectorType type, amd_display::AmdVbiosEncoderMode* mode);
// The debounce class of 12.15 for a connector.
[[nodiscard]] amd_display::AmdDisplayHpdConnector display_hpd_connector(amd_atom::AtomConnectorType type);
// The 0-based HPD pin of a gpio_pin_lut entry: its register must be DC_GPIO_HPD_A (`hpd_a_dword`, absolute) and its shift one of six.
[[nodiscard]] bool display_hpd_pin_of_gpio(const amd_atom::AtomFwGpioPin& pin, uint32_t hpd_a_dword, uint8_t* hpd);
// The links of the board's displayobjectinfo. `phys` limits the PHYs to the chip's link encoders; `hpd_a_dword` is DC_GPIO_HPD_A's
// absolute dword. `info` is the reader's scratch (about 4 KB: allocate it). TableMissing / BadRevision / TableMalformed from the reader.
[[nodiscard]] amd_atom::AtomError display_links(const amd_atom::AmdAtomImage& image, uint32_t phys, uint32_t hpd_a_dword,
                                                amd_atom::AtomFwDisplayInfo& info, DisplayLinks* out);

class AmdNavi2xDisplayVbios final : public amd_display::IAmdDisplayVbios {
 public:
  // `scratch_base` is BIOS_SCRATCH_0's dword (the scratch plan of the engines); 0 when unknown (accelerated mode then reads false).
  AmdNavi2xDisplayVbios(amd_atom::AmdAtomInterpreter& interpreter, amd_atom::IAmdAtomHost& host, const amd_atom::AmdAtomImage& image,
                        uint32_t scratch_base)
      : interpreter_(interpreter), host_(host), image_(image), scratch_base_(scratch_base) {}

  bool accelerated_mode() override;
  bool enable_disp_power_gating(uint32_t controller, amd_display::AmdVbiosPipeGating action) override;
  bool transmitter_control(const amd_display::AmdVbiosTransmitter& transmitter, amd_display::AmdVbiosTransmitterAction action) override;
  bool set_pixel_clock(const amd_display::AmdVbiosPixelClock& clock) override;
  bool set_dce_clock(amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) override;

  // The error of the last call that failed (None after a success).
  amd_atom::AtomError last_error() const { return last_error_; }

 private:
  bool done(amd_atom::AtomError error);

  amd_atom::AmdAtomInterpreter& interpreter_;
  amd_atom::IAmdAtomHost& host_;
  const amd_atom::AmdAtomImage& image_;
  uint32_t scratch_base_;
  amd_atom::AtomError last_error_ = amd_atom::AtomError::None;
};

}  // namespace hardware::amd_navi2x

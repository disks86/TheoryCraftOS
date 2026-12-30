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

// The video BIOS side of the Navi 1x display (docs/Hardware/AMD/Navi1x.md 12, DisplayCore.md 7.2 steps 2, 3 and 5, 7.3 step 5, 15.1;
// written against AtomBios.md 12.5, 12.16 and 12.17, the DC protocols of the atomfirmware command tables):
//
//   - the command tables DisplayCore's DCN sequences call (amd_display::IAmdDisplayVbios), run by the AtomBios unit's interpreter on this
//     board's image through the unit's AmdNavi1xAtomHost: enabledisppowergating 1 (pipe = controller - 1, ATOM_CRTC1 = 0),
//     dig1transmittercontrol 6 (PHY A..F, the DIG of the link, HPD select = pin + 1, digfe_sel 0 as DC passes it), setpixelclock 7 (the
//     clock in 100 Hz, the deep-colour ratio, DVI dual link above 165 MHz; PLL ids COMBOPHY_PLL0-5, PPLL0, GCK_DFS and DP_DTO), setdceclock
//     2.1 for DISPCLK from GCK_DFS, and the "accelerated mode" flag of BIOS_SCRATCH_6;
//   - the display clocks of 12.16: the crystal (dce_info, 27 MHz if 0) that feeds the DCCG reference of 7.2 step 4, and the DENTIST VCO of
//     15.1 (dce_info 4.4/4.5 dispclk_pll_vco_freq, else getsmuclockinfo's PLL VCO of SMU 11 SYSPLL0 on firmware_info 3.1 to 3.3, else
//     DisplayCore.md's default of 3.6 GHz);
//   - the link encoders the board has (7.2 step 5): one per counting display path of displayobjectinfo (12.5), the PHY from the path's
//     encoder object (UNIPHY enum 1/2 = A/B, UNIPHY1 = C/D, UNIPHY2 = E/F; DCN 2.0 drives PHY n with DIG n), the HPD pin from the path's HPD
//     record through gpio_pin_lut (the entry's register is DC_GPIO_HPD_A and its bit shift names HPD1..6, DisplayCore's DCN 2.0 register
//     companion), the encoder mode from the connector type, and the DDC/AUX line from the path's I2C record through gpio_pin_lut (the
//     entry's register is DC_GPIO_DDC<n>_A, n = 1..6, which names AUX and DDC engine n - 1; the translation is the reference driver's,
//     an open gap in the status file);
//   - for the screen (IAmdNavi1xDisplayLinkControl): the DDC transfers of HDMI and DVI sinks through ProcessI2cChannelTransaction
//     (AtomBios.md 12.7) on the path's I2C line, and the DP drive settings through dig1transmittercontrol's SETUP_VSEMPH action.
//
// Threads: the tables run under the interpreter's own context lock; the last error is kept under the object's mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {

// DCN 2.0 has six DIG link encoders and PHYs (UNIPHY A..F); Navi 14 and Cyan Skillfish have fewer (the resource table of 12).
inline constexpr uint32_t kDisplayTransmitters = 6;
inline constexpr uint32_t kDisplayHpdPins = 6;
// DisplayCore.md 15.1: the DENTIST VCO when the VBIOS gives none.
inline constexpr uint32_t kDefaultDentistVcoKhz = 3'600'000;
// AtomBios.md 12.16: the crystal when dce_info's dce_refclk_10khz is 0.
inline constexpr uint32_t kDefaultCrystalKhz = 27'000;
// DC_GPIO_HPD_A (DisplayCore.RegistersDcn10Dcn20.md: segment 2, dword 0x28F5) and the bit of each HPD pin in it.
inline constexpr uint32_t kDcGpioHpdASegment = 2, kDcGpioHpdADword = 0x28F5;
inline constexpr uint8_t kDcGpioHpdShift[kDisplayHpdPins] = {0, 8, 16, 24, 26, 28};
// DC_GPIO_DDC1_A (the same segment, dword 0x28D1) and the stride of DC_GPIO_DDC<n>_A; six lines on DCN 2.0.
inline constexpr uint32_t kDcGpioDdc1ADword = 0x28D1, kDcGpioDdcStride = 4, kDisplayDdcLines = 6;

// Where the display clocks came from (15.1, 12.16).
enum class VcoSource : uint8_t { kDceInfo, kSmuClockInfo, kDefault };
struct DisplayVbiosClocks {
  uint32_t crystal_khz = 0;
  uint32_t dentist_vco_khz = 0;
  VcoSource vco_source = VcoSource::kDefault;
  uint32_t dpphy_refclk_khz = 0;
  uint32_t bootup_dispclk_khz = 0;   // dce_info's boot display clock (0 when not given)
};

// One link encoder of the board (7.2 step 5) with the path it came from.
struct DisplayLink {
  amd_display::AmdVbiosTransmitter transmitter;
  amd_atom::AtomConnectorType connector = amd_atom::AtomConnectorType::Unknown;
  bool has_hpd = false;           // the HPD record named a pin of DC_GPIO_HPD_A
  bool has_ddc = false;
  uint8_t ddc_id = 0;             // the I2C record's id
  bool internal = false;          // the connector caps record marks an internal (eDP) display
  bool has_aux = false;           // the I2C record's gpio_pin_lut entry is DC_GPIO_DDC<n>_A
  uint8_t aux = 0;                // its 0-based AUX/DDC engine (n - 1)
};
inline constexpr uint32_t kMaxDisplayLinks = kDisplayTransmitters;
struct DisplayLinks {
  uint32_t count = 0;
  DisplayLink links[kMaxDisplayLinks];
  uint32_t skipped = 0;           // counting paths whose encoder is not a UNIPHY A..F of this chip, or a second path on the same PHY
  uint32_t hpd_pins() const;      // the HPD pins of the links, a bit each
  ArrayView<const amd_display::AmdVbiosTransmitter> transmitters(amd_display::AmdVbiosTransmitter (&storage)[kMaxDisplayLinks]) const;
};

// The PHY (0 = A .. 5 = F) of an encoder object id (type 2, enum, id) on DCN 2.0: the ObjectID.h ids 0x1E/0x20/0x21 or the SoC15
// displayobject.h ids 1/2/3 of UNIPHY, UNIPHY1 and UNIPHY2, with enum 1 (link A) or 2 (link B). False for anything else.
[[nodiscard]] bool display_transmitter_of_encoder(uint16_t encoder_object, uint8_t* transmitter);
// The DisplayCore encoder mode of a connector type (DP and eDP: DisplayPort; HDMI: Hdmi; DVI: Dvi; LVDS: Lvds). False for VGA, TV and
// unknown connectors (DCN 2.0 has no DAC).
[[nodiscard]] bool display_encoder_mode(amd_atom::AtomConnectorType type, amd_display::AmdVbiosEncoderMode* mode);
// The 0-based HPD pin of a gpio_pin_lut entry: its register must be DC_GPIO_HPD_A at `hpd_a_dword` and its bit shift one of the six.
[[nodiscard]] bool display_hpd_pin_of_gpio(const amd_atom::AtomFwGpioPin& pin, uint32_t hpd_a_dword, uint8_t* hpd);
// The 0-based DDC/AUX line of a gpio_pin_lut entry: its register must be DC_GPIO_DDC<n>_A (n = 1..6) of the segment whose DC_GPIO_HPD_A
// is at `hpd_a_dword`.
[[nodiscard]] bool display_ddc_line_of_gpio(const amd_atom::AtomFwGpioPin& pin, uint32_t hpd_a_dword, uint8_t* line);
// The links of the board's displayobjectinfo (12.5). `transmitters` limits the PHYs to the chip's count; `hpd_a_dword` is DC_GPIO_HPD_A's
// absolute dword index. TableMissing/BadRevision/TableMalformed from the AtomBios reader; `info` is the reader's (large) scratch.
[[nodiscard]] amd_atom::AtomError display_links(const amd_atom::AmdAtomImage& image, uint32_t transmitters, uint32_t hpd_a_dword,
                                                amd_atom::AtomFwDisplayInfo& info, DisplayLinks* out);

// What the screen needs from the video BIOS besides the DisplayCore tables (implemented by AmdNavi1xDisplayVbios).
class IAmdNavi1xDisplayLinkControl {
 public:
  // The messages on the I2C line `ddc_id` (the path's I2C record id), each its own START ... STOP (ProcessI2cChannelTransaction runs one
  // transaction per call; a repeated start is not possible, which the EDID protocol does not need). False at the first that fails.
  [[nodiscard]] virtual bool ddc_transfer(uint8_t ddc_id, ArrayView<II2cBus::Message> messages) = 0;
  // DP: the voltage swing and pre-emphasis of every lane of `transmitter` (a DP_TRAINING_LANEx_SET value), SETUP_VSEMPH.
  [[nodiscard]] virtual bool set_drive(const amd_display::AmdVbiosTransmitter& transmitter, uint8_t lane_set) = 0;

 protected:
  IAmdNavi1xDisplayLinkControl() = default;
  ~IAmdNavi1xDisplayLinkControl() = default;
};

class AmdNavi1xDisplayVbios final : public amd_display::IAmdDisplayVbios, public IAmdNavi1xDisplayLinkControl {
 public:
  // `image` (open), `host` and `time` must outlive the object. `controllers` is the chip's OTG count (12: 6, 5 or 2), `transmitters` its
  // link-encoder count.
  AmdNavi1xDisplayVbios(const amd_atom::AmdAtomImage& image, amd_atom::IAmdAtomHost& host, driver::ITimeSource& time,
                        allocators::IAllocator& allocator, uint32_t controllers, uint32_t transmitters)
      : image_(image), host_(host), time_(time), allocator_(allocator), controllers_(controllers), transmitters_(transmitters) {}
  AmdNavi1xDisplayVbios(const AmdNavi1xDisplayVbios&) = delete;
  AmdNavi1xDisplayVbios& operator=(const AmdNavi1xDisplayVbios&) = delete;

  // The scratch plan of AtomBios.md 7.5 (the BIOS_SCRATCH base), the interpreter with its FB scratch, and the display clocks. A failure
  // leaves the object closed: every table call then fails NotOpen.
  [[nodiscard]] amd_atom::AtomError open();
  bool opened() const { return interpreter_ ? true : false; }
  const DisplayVbiosClocks& clocks() const { return clocks_; }
  uint32_t scratch_base() const { return scratch_base_; }

  // --- IAmdDisplayVbios
  // BIOS_SCRATCH_6.ATOM_S6_ACC_MODE (false when closed).
  bool accelerated_mode() override;
  bool enable_disp_power_gating(uint32_t controller, amd_display::AmdVbiosPipeGating action) override;
  bool transmitter_control(const amd_display::AmdVbiosTransmitter& transmitter, amd_display::AmdVbiosTransmitterAction action) override;
  bool set_pixel_clock(const amd_display::AmdVbiosPixelClock& clock) override;
  // DISPCLK only: DCN 2.0 takes DPREFCLK from DENTIST's DFS slice (15.1), and 12.17 names no source the driver would ask the table for.
  bool set_dce_clock(amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) override;

  // --- IAmdNavi1xDisplayLinkControl
  // At most kMaxDdcMessages messages; a write is at most 3 bytes per transaction (the table's limit, split by the AtomBios unit).
  bool ddc_transfer(uint8_t ddc_id, ArrayView<II2cBus::Message> messages) override;
  bool set_drive(const amd_display::AmdVbiosTransmitter& transmitter, uint8_t lane_set) override;
  static constexpr uint32_t kMaxDdcMessages = 4;

  // The parameters transmitter_control() builds (for the tests and the output path).
  [[nodiscard]] bool transmitter_args(const amd_display::AmdVbiosTransmitter& transmitter, amd_display::AmdVbiosTransmitterAction action,
                                      amd_atom::AtomTransmitterArgs* out) const;
  amd_atom::AtomError last_error() const;

 private:
  bool record(amd_atom::AtomError error);
  [[nodiscard]] amd_atom::AtomError read_clocks();

  const amd_atom::AmdAtomImage& image_;
  amd_atom::IAmdAtomHost& host_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  uint32_t controllers_;
  uint32_t transmitters_;
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter_;
  uint32_t scratch_base_ = 0;
  DisplayVbiosClocks clocks_;
  mutable kernel::Mutex mutex_;   // guards last_error_
  amd_atom::AtomError last_error_ = amd_atom::AtomError::None;
};

}  // namespace hardware::amd_navi1x

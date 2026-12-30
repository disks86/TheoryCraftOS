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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPixelClock.hpp"

namespace hardware::amd_navi4x {

using amd_atom::AtomConnectorType;
using amd_atom::AtomError;
namespace legacy = amd_atom::legacy;

namespace {

constexpr uint16_t kObjectTypeShift = 12, kEnumShift = 8;
constexpr uint16_t kObjectTypeEncoder = 2;
constexpr uint32_t kUniphyBlocks = kDisplayPhys / 2;   // UNIPHY (A, B) and UNIPHY1 (C, D)

uint8_t atom_encoder_mode(amd_display::AmdVbiosEncoderMode mode) {
  using M = amd_display::AmdVbiosEncoderMode;
  switch (mode) {
    case M::DisplayPort: return uint8_t(legacy::ATOM_ENCODER_MODE_DP);
    case M::Dvi: return uint8_t(legacy::ATOM_ENCODER_MODE_DVI);
    case M::Hdmi: return uint8_t(legacy::ATOM_ENCODER_MODE_HDMI);
    case M::Lvds: return uint8_t(legacy::ATOM_ENCODER_MODE_LVDS);
  }
  return uint8_t(legacy::ATOM_ENCODER_MODE_DP);
}

// The ObjectID.h encoder id of the UNIPHY block that holds a PHY (A/B: UNIPHY, C/D: UNIPHY1), the id setpixelclock's encoderobjid takes
// (AtomBios.md 12.17), and the same blocks under their atomfirmware (displayobject.h) ids.
constexpr uint8_t kUniphyObject[kUniphyBlocks] = {uint8_t(legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY), uint8_t(legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1)};
constexpr uint8_t kFwUniphyObject[kUniphyBlocks] = {uint8_t(amd_atom::fw::ENCODER_OBJECT_ID_INTERNAL_UNIPHY),
                                                    uint8_t(amd_atom::fw::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1)};

}  // namespace

uint32_t DisplayLinks::hpd_pins() const {
  uint32_t pins = 0;
  const uint32_t n = count < kMaxDisplayLinks ? count : kMaxDisplayLinks;
  for (uint32_t i = 0; i < n; ++i) pins |= links[i].has_hpd ? 1u << links[i].transmitter.hpd : 0u;
  return pins;
}

ArrayView<const amd_display::AmdVbiosTransmitter> DisplayLinks::transmitters(amd_display::AmdVbiosTransmitter (&storage)[kMaxDisplayLinks]) const {
  const uint32_t n = count < kMaxDisplayLinks ? count : kMaxDisplayLinks;
  for (uint32_t i = 0; i < n; ++i) storage[i] = links[i].transmitter;
  return ArrayView<const amd_display::AmdVbiosTransmitter>(storage, n);
}

AtomError display_vbios_clocks(const amd_atom::AmdAtomImage& image, DisplayVbiosClocks* out) {
  *out = DisplayVbiosClocks{};
  amd_atom::AtomDisplayClocks clocks;
  const AtomError error = amd_atom::read_display_clocks(image, &clocks);
  if (error != AtomError::None) [[unlikely]] return error;
  DisplayVbiosClocks c;
  c.crystal_khz = clocks.crystal_10khz != 0 ? uint32_t(clocks.crystal_10khz) * 10 : kDefaultCrystalKhz;
  c.dpphy_refclk_khz = uint32_t(clocks.dpphy_refclk_10khz) * 10;
  // 15.1: the VCO from the VBIOS, 3.6 GHz when it gives none. A value that would not fit kHz in 32 bits is not a clock.
  const bool listed = clocks.dispclk_pll_vco_10khz != 0 && clocks.dispclk_pll_vco_10khz <= UINT32_MAX / 10;
  c.dentist_vco_khz = listed ? clocks.dispclk_pll_vco_10khz * 10 : kDefaultDentistVcoKhz;
  c.vco_source = listed ? VcoSource::kDceInfo : VcoSource::kDefault;
  *out = c;
  return AtomError::None;
}

bool display_phy_of_encoder(uint16_t encoder_object, uint8_t* phy) {
  if ((encoder_object >> kObjectTypeShift) != kObjectTypeEncoder) [[unlikely]] return false;
  const uint8_t id = uint8_t(encoder_object & 0xFF);
  const uint8_t link_enum = uint8_t((encoder_object >> kEnumShift) & 0xF);
  if (link_enum != 1 && link_enum != 2) [[unlikely]] return false;
  int32_t block = -1;
  for (uint32_t b = 0; b < kUniphyBlocks; ++b) block = ((id == kUniphyObject[b]) | (id == kFwUniphyObject[b])) ? int32_t(b) : block;
  if (block < 0) [[unlikely]] return false;
  *phy = uint8_t(block * 2 + (link_enum - 1));
  return true;
}

bool display_encoder_mode(AtomConnectorType type, amd_display::AmdVbiosEncoderMode* mode) {
  using M = amd_display::AmdVbiosEncoderMode;
  switch (type) {
    case AtomConnectorType::DisplayPort: case AtomConnectorType::Edp: *mode = M::DisplayPort; return true;
    case AtomConnectorType::HdmiA: case AtomConnectorType::HdmiB: *mode = M::Hdmi; return true;
    case AtomConnectorType::DviD: case AtomConnectorType::DviI: *mode = M::Dvi; return true;
    case AtomConnectorType::Lvds: *mode = M::Lvds; return true;
    default: return false;
  }
}

amd_display::AmdDisplayHpdConnector display_hpd_connector(AtomConnectorType type) {
  using H = amd_display::AmdDisplayHpdConnector;
  switch (type) {
    case AtomConnectorType::HdmiA: case AtomConnectorType::HdmiB: return H::Hdmi;
    case AtomConnectorType::DviD: case AtomConnectorType::DviI: return H::Dvi;
    case AtomConnectorType::Edp: return H::Edp;
    case AtomConnectorType::Lvds: return H::Lvds;
    default: return H::DisplayPort;
  }
}

bool display_hpd_pin_of_gpio(const amd_atom::AtomFwGpioPin& pin, uint32_t hpd_a_dword, uint8_t* hpd) {
  if (pin.register_index != hpd_a_dword) [[unlikely]] return false;
  for (uint32_t i = 0; i < kDisplayHpdPins; ++i) {
    if (pin.bit_shift == kDcGpioHpdShift[i]) {
      *hpd = uint8_t(i);
      return true;
    }
  }
  return false;
}

AtomError display_links(const amd_atom::AmdAtomImage& image, uint32_t hpd_a_dword, amd_atom::AtomFwDisplayInfo& info, DisplayLinks* out) {
  *out = DisplayLinks{};
  const AtomError error = amd_atom::read_display_object_info(image, &info);
  if (error != AtomError::None) [[unlikely]] return error;
  DisplayLinks links;
  uint32_t used = 0;
  const uint32_t paths = info.count < amd_atom::kMaxFwDisplayPaths ? info.count : amd_atom::kMaxFwDisplayPaths;
  for (uint32_t i = 0; i < paths; ++i) {
    const amd_atom::AtomFwDisplayPath& path = info.paths[i];
    if (!path.counts()) continue;   // AtomBios.md 12.5 step 2
    uint8_t phy = 0;
    amd_display::AmdVbiosEncoderMode mode = amd_display::AmdVbiosEncoderMode::DisplayPort;
    const AtomConnectorType connector = amd_atom::connector_type_of(uint8_t(path.display_object & 0xFF));
    const bool usable = display_phy_of_encoder(path.encoder_object, &phy) && phy < kDisplayPhys && (used & (1u << phy)) == 0 &&
                        display_encoder_mode(connector, &mode) && links.count < kMaxDisplayLinks;
    if (!usable) {
      ++links.skipped;
      continue;
    }
    used |= 1u << phy;
    DisplayLink& link = links.links[links.count++];
    link.connector = connector;
    link.transmitter.transmitter = phy;
    link.transmitter.dig = phy;   // DisplayCore.md 12.1: a physical connector keeps its fixed DIG
    link.transmitter.lanes = 4;
    link.transmitter.connector_object_id = path.display_object;
    link.transmitter.mode = mode;
    link.internal = connector == AtomConnectorType::Edp || connector == AtomConnectorType::Lvds ||
                    (path.has_connector_caps && (path.connector_caps & amd_atom::kConnectorCapInternalDisplay) != 0);
    if (path.has_hpd) {
      amd_atom::AtomFwGpioPin pin;
      uint8_t hpd = 0;
      // A path whose HPD record names no pin of DC_GPIO_HPD_A keeps its link and goes without hot-plug (an internal panel).
      if (amd_atom::fw_i2c_pin(image, path.hpd_pin_id, &pin) == AtomError::None && display_hpd_pin_of_gpio(pin, hpd_a_dword, &hpd)) {
        link.has_hpd = true;
        link.transmitter.hpd = hpd;
      }
    }
  }
  *out = links;
  return AtomError::None;
}

bool AmdNavi4xDisplayVbios::done(AtomError error) {
  last_error_ = error;
  return error == AtomError::None;
}

bool AmdNavi4xDisplayVbios::accelerated_mode() {
  if (scratch_base_ == 0) [[unlikely]] return false;
  return (host_.read_register(scratch_base_ + 6) & kScratch6AcceleratedMode) != 0;
}

bool AmdNavi4xDisplayVbios::enable_disp_power_gating(uint32_t controller, amd_display::AmdVbiosPipeGating action) {
  using G = amd_display::AmdVbiosPipeGating;
  // Controller 1 is pipe 0 (ATOM_CRTC1 = 0); DCN 4.0.1 has four pipes.
  if (controller == 0 || controller > kDisplayPhys) [[unlikely]] return done(AtomError::BadArgument);
  const amd_atom::AtomPowerGate gate = action == G::Init     ? amd_atom::AtomPowerGate::Init
                                       : action == G::Enable ? amd_atom::AtomPowerGate::Enable
                                                             : amd_atom::AtomPowerGate::Disable;
  return done(amd_atom::display_power_gating(interpreter_, image_, uint8_t(controller - 1), gate));
}

bool AmdNavi4xDisplayVbios::transmitter_control(const amd_display::AmdVbiosTransmitter& t, amd_display::AmdVbiosTransmitterAction action) {
  using A = amd_display::AmdVbiosTransmitterAction;
  if (t.transmitter >= kDisplayPhys || t.dig >= kDisplayPhys || t.hpd >= kDisplayHpdPins) [[unlikely]] return done(AtomError::BadArgument);
  amd_atom::AtomTransmitterArgs args;
  switch (action) {
    case A::Init: args.action = uint8_t(legacy::ATOM_TRANSMITTER_ACTION_INIT); break;
    case A::Enable: args.action = uint8_t(legacy::ATOM_TRANSMITTER_ACTION_ENABLE); break;
    case A::Disable: args.action = uint8_t(legacy::ATOM_TRANSMITTER_ACTION_DISABLE); break;
    case A::PanelPowerOn: args.action = uint8_t(legacy::ATOM_TRANSMITTER_ACTION_POWER_ON); break;
    case A::PanelPowerOff: args.action = uint8_t(legacy::ATOM_TRANSMITTER_ACTION_POWER_OFF); break;
  }
  args.phy.phy = amd_atom::AtomPhy(t.transmitter / 2);
  args.phy.link_b = (t.transmitter & 1) != 0;
  args.dig = t.dig;
  args.encoder_mode = atom_encoder_mode(t.mode);
  const bool dp = t.mode == amd_display::AmdVbiosEncoderMode::DisplayPort;
  args.dp_link_rate_khz = dp ? t.symbol_clock_khz : 0;
  args.pixel_clock_khz = dp ? 0 : t.symbol_clock_khz;
  args.dp_lanes = t.lanes;
  args.dual_link = t.lanes == 8;
  args.coherent = !dp;
  args.hpd_pin = t.hpd;
  args.connector_id = uint8_t(t.connector_object_id & 0xFF);
  args.dc_convention = true;   // AtomBios.md 12.17: DC passes digfe_sel 0
  return done(amd_atom::transmitter_control(interpreter_, image_, args));
}

bool AmdNavi4xDisplayVbios::set_pixel_clock(const amd_display::AmdVbiosPixelClock& clock) {
  // The AtomBios unit takes the clock in kHz; a request finer than that cannot be passed without changing it.
  if (clock.otg >= kDisplayPhys || clock.transmitter >= kDisplayPhys || clock.clock_100hz % 10 != 0) [[unlikely]] {
    return done(AtomError::BadArgument);
  }
  amd_atom::AtomPixelClockArgs args;
  args.crtc = clock.otg;   // ATOM_CRTC1 = 0
  args.pll = clock.pll;
  args.pixel_clock_khz = clock.clock_100hz / 10;
  args.adjusted_clock_khz = args.pixel_clock_khz;
  args.encoder_object_id = kUniphyObject[clock.transmitter / 2];
  args.encoder_mode = atom_encoder_mode(clock.mode);
  args.bpc = clock.bpc;
  return done(amd_atom::set_pixel_clock(interpreter_, image_, args));
}

bool AmdNavi4xDisplayVbios::set_dce_clock(amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) {
  // DISPCLK from the DFS (AtomBios.md 12.17: dceclksrc GCK_DFS). DPREFCLK needs a reference-source flag that neither Navi4x.md nor
  // DisplayCore.md gives for DCN 4.0.1 (where the SMU owns the display clocks, 15.1), so it is refused rather than guessed.
  if (clock != amd_display::AmdVbiosDceClock::Dispclk || khz == 0) [[unlikely]] return done(AtomError::BadArgument);
  amd_atom::AtomDceClockArgs args;
  args.clock_khz = khz;
  args.type = uint8_t(legacy::DCE_CLOCK_TYPE_DISPCLK);
  args.source = uint8_t(legacy::ATOM_GCK_DFS);
  uint32_t actual = 0;
  const bool ok = done(amd_atom::set_dce_clock(interpreter_, image_, args, &actual));
  if (ok && actual_khz != nullptr) *actual_khz = actual;
  return ok;
}

}  // namespace hardware::amd_navi4x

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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"

namespace hardware::amd_navi1x {

namespace legacy = amd_atom::legacy;
namespace fw = amd_atom::fw;
using amd_atom::AtomError;
using amd_display::AmdVbiosEncoderMode;
using amd_display::AmdVbiosPipeGating;
using amd_display::AmdVbiosTransmitterAction;

namespace {

constexpr uint32_t kObjectTypeEncoder = 2;

uint8_t atom_encoder_mode(AmdVbiosEncoderMode mode) {
  switch (mode) {
    case AmdVbiosEncoderMode::DisplayPort: return uint8_t{fw::ATOM_ENCODER_MODE_DP};
    case AmdVbiosEncoderMode::Dvi: return uint8_t{fw::ATOM_ENCODER_MODE_DVI};
    case AmdVbiosEncoderMode::Hdmi: return uint8_t{fw::ATOM_ENCODER_MODE_HDMI};
    case AmdVbiosEncoderMode::Lvds: return uint8_t{fw::ATOM_ENCODER_MODE_LVDS};
  }
  return uint8_t{fw::ATOM_ENCODER_MODE_DP};
}

uint8_t atom_transmitter_action(AmdVbiosTransmitterAction action) {
  switch (action) {
    case AmdVbiosTransmitterAction::Init: return uint8_t{fw::ATOM_TRANSMITTER_ACTION_INIT};
    case AmdVbiosTransmitterAction::Enable: return uint8_t{fw::ATOM_TRANSMITTER_ACTION_ENABLE};
    case AmdVbiosTransmitterAction::Disable: return uint8_t{fw::ATOM_TRANSMITTER_ACTION_DISABLE};
    case AmdVbiosTransmitterAction::PanelPowerOn: return uint8_t{fw::ATOM_TRANSMITTER_ACTION_POWER_ON};
    case AmdVbiosTransmitterAction::PanelPowerOff: return uint8_t{fw::ATOM_TRANSMITTER_ACTION_POWER_OFF};
  }
  return uint8_t{fw::ATOM_TRANSMITTER_ACTION_DISABLE};
}

// 12.17: the PLL ids the DC tables take: COMBOPHY_PLL0-5, PPLL0, GCK_DFS and DP_DTO.
bool pixel_pll_valid(uint8_t pll) {
  return pll == fw::ATOM_PPLL0 || pll == fw::ATOM_GCK_DFS || pll == fw::ATOM_DP_DTO ||
         uint32_t(pll - fw::ATOM_COMBOPHY_PLL0) <= fw::ATOM_COMBOPHY_PLL5 - fw::ATOM_COMBOPHY_PLL0;
}

// The ObjectID.h encoder id of PHY A..F (the ids the command tables take, AtomBios.md 12.1).
constexpr uint8_t kUniphyObject[kDisplayTransmitters] = {
    legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY,  legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY,  legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1,
    legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1, legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2, legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2};

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------ board links

bool display_transmitter_of_encoder(uint16_t encoder_object, uint8_t* transmitter) {
  const amd_atom::AtomObjectId id = amd_atom::decode_object_id(encoder_object);
  if (!id.valid || id.type != kObjectTypeEncoder || id.enum_id < 1 || id.enum_id > 2) [[unlikely]] return false;
  uint8_t pair = 0;
  // ObjectID.h ids (what DC decodes against); the SoC15 displayobject.h enum (UNIPHY = 1, UNIPHY1 = 2, UNIPHY2 = 3) is taken too: those
  // values are the legacy internal LVDS/TMDS encoders, which DCN 2.0 does not have, so the two cannot be confused.
  switch (id.id) {
    case legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY: case fw::ENCODER_OBJECT_ID_INTERNAL_UNIPHY: pair = 0; break;
    case legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1: case fw::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1: pair = 1; break;
    case legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2: case fw::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2: pair = 2; break;
    default: return false;   // UNIPHY3 (G) and the DAC/DVO encoders do not exist on DCN 2.0
  }
  *transmitter = static_cast<uint8_t>(pair * 2 + (id.enum_id - 1));
  return true;
}

bool display_encoder_mode(amd_atom::AtomConnectorType type, AmdVbiosEncoderMode* mode) {
  using C = amd_atom::AtomConnectorType;
  switch (type) {
    case C::DisplayPort: case C::Edp: *mode = AmdVbiosEncoderMode::DisplayPort; return true;
    case C::HdmiA: case C::HdmiB: *mode = AmdVbiosEncoderMode::Hdmi; return true;
    case C::DviD: case C::DviI: *mode = AmdVbiosEncoderMode::Dvi; return true;
    case C::Lvds: *mode = AmdVbiosEncoderMode::Lvds; return true;
    default: return false;
  }
}

bool display_hpd_pin_of_gpio(const amd_atom::AtomFwGpioPin& pin, uint32_t hpd_a_dword, uint8_t* hpd) {
  if (pin.register_index != hpd_a_dword) [[unlikely]] return false;
  for (uint8_t i = 0; i < kDisplayHpdPins; ++i) {
    if (kDcGpioHpdShift[i] == pin.bit_shift) {
      *hpd = i;
      return true;
    }
  }
  return false;
}

bool display_ddc_line_of_gpio(const amd_atom::AtomFwGpioPin& pin, uint32_t hpd_a_dword, uint8_t* line) {
  if (hpd_a_dword < kDcGpioHpdADword) [[unlikely]] return false;
  const uint32_t ddc1 = hpd_a_dword - kDcGpioHpdADword + kDcGpioDdc1ADword;
  const uint32_t delta = pin.register_index - ddc1;   // wraps for a register below DDC1_A: rejected by the range check
  if (delta % kDcGpioDdcStride != 0 || delta / kDcGpioDdcStride >= kDisplayDdcLines) [[unlikely]] return false;
  *line = static_cast<uint8_t>(delta / kDcGpioDdcStride);
  return true;
}

uint32_t DisplayLinks::hpd_pins() const {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const DisplayLink& l = links[i];
    mask |= uint32_t(l.has_hpd) << (l.transmitter.hpd & 31u);
  }
  return mask;
}

ArrayView<const amd_display::AmdVbiosTransmitter> DisplayLinks::transmitters(amd_display::AmdVbiosTransmitter (&storage)[kMaxDisplayLinks]) const {
  for (uint32_t i = 0; i < count; ++i) storage[i] = links[i].transmitter;
  return ArrayView<const amd_display::AmdVbiosTransmitter>(storage, count);
}

AtomError display_links(const amd_atom::AmdAtomImage& image, uint32_t transmitters, uint32_t hpd_a_dword, amd_atom::AtomFwDisplayInfo& info,
                        DisplayLinks* out) {
  *out = DisplayLinks{};
  if (transmitters > kDisplayTransmitters) [[unlikely]] return AtomError::BadArgument;
  const AtomError read = amd_atom::read_display_object_info(image, &info);
  if (read != AtomError::None) [[unlikely]] return read;
  uint32_t used = 0;   // PHYs already given a link
  for (uint32_t p = 0; p < info.count; ++p) {
    const amd_atom::AtomFwDisplayPath& path = info.paths[p];
    if (!path.counts() || !info.device_supported(path.device_tag)) continue;   // 12.5 step 2
    uint8_t phy = 0;
    amd_display::AmdVbiosEncoderMode mode = AmdVbiosEncoderMode::DisplayPort;
    const amd_atom::AtomObjectId connector = amd_atom::decode_object_id(path.display_object);
    const amd_atom::AtomConnectorType type = amd_atom::connector_type_of(connector.id);
    if (!display_transmitter_of_encoder(path.encoder_object, &phy) || phy >= transmitters || (used & (1u << phy)) != 0 ||
        !display_encoder_mode(type, &mode) || out->count >= kMaxDisplayLinks) [[unlikely]] {
      ++out->skipped;
      continue;
    }
    used |= 1u << phy;
    DisplayLink& link = out->links[out->count++];
    link.connector = type;
    link.transmitter.transmitter = phy;
    link.transmitter.dig = phy;   // DCN 2.0: DIG n drives PHY n
    link.transmitter.mode = mode;
    link.transmitter.connector_object_id = path.display_object;
    link.transmitter.lanes = 4;
    link.transmitter.hpd = 0;
    link.internal = path.has_connector_caps && (path.connector_caps & amd_atom::kConnectorCapInternalDisplay) != 0;
    link.has_ddc = path.has_i2c;
    link.ddc_id = path.i2c_id;
    if (path.has_i2c) {
      amd_atom::AtomFwGpioPin pin;
      uint8_t line = 0;
      if (amd_atom::fw_i2c_pin(image, path.i2c_id, &pin) == AtomError::None && display_ddc_line_of_gpio(pin, hpd_a_dword, &line)) {
        link.aux = line;
        link.has_aux = true;
      }
    }
    if (path.has_hpd) {
      amd_atom::AtomFwGpioPin pin;
      uint8_t hpd = 0;
      if (amd_atom::fw_i2c_pin(image, path.hpd_pin_id, &pin) == AtomError::None && display_hpd_pin_of_gpio(pin, hpd_a_dword, &hpd)) {
        link.transmitter.hpd = hpd;
        link.has_hpd = true;
      }
    }
  }
  return AtomError::None;
}

// ------------------------------------------------------------------------------------------------------------------------ the tables

bool AmdNavi1xDisplayVbios::record(AtomError error) {
  kernel::ScopedMutex guard(mutex_);
  last_error_ = error;
  return error == AtomError::None;
}

AtomError AmdNavi1xDisplayVbios::last_error() const {
  kernel::ScopedMutex guard(mutex_);
  return last_error_;
}

AtomError AmdNavi1xDisplayVbios::open() {
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
  if (controllers_ == 0 || controllers_ > kDisplayTransmitters || transmitters_ == 0 || transmitters_ > kDisplayTransmitters) [[unlikely]] {
    record(AtomError::BadArgument);
    return AtomError::BadArgument;
  }
  amd_atom::AtomScratchPlan plan;
  AtomError error = amd_atom::plan_scratch(image_, amd_atom::kAmdgpuLegacyScratchBase, false, &plan);
  if (error != AtomError::None) [[unlikely]] {
    record(error);
    return error;
  }
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter =
      UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator_, image_, host_, time_, allocator_);
  if (!interpreter) [[unlikely]] {
    record(AtomError::OutOfMemory);
    return AtomError::OutOfMemory;
  }
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = plan.scratch_bytes;
  error = interpreter->initialize(config);
  if (error != AtomError::None) [[unlikely]] {
    record(error);
    return error;
  }
  scratch_base_ = plan.scratch_base;
  interpreter_ = static_cast<UniquePointer<amd_atom::AmdAtomInterpreter>&&>(interpreter);
  error = read_clocks();
  if (error != AtomError::None) [[unlikely]] {
    interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
    record(error);
    return error;
  }
  record(AtomError::None);
  return AtomError::None;
}

AtomError AmdNavi1xDisplayVbios::read_clocks() {
  amd_atom::AtomDisplayClocks atom;
  const AtomError error = amd_atom::read_display_clocks(image_, &atom);
  if (error != AtomError::None) [[unlikely]] return error;
  DisplayVbiosClocks c;
  c.crystal_khz = uint32_t{atom.crystal_10khz} * 10;
  c.dpphy_refclk_khz = uint32_t{atom.dpphy_refclk_10khz} * 10;
  amd_atom::AtomDceInfo dce;
  if (amd_atom::read_dce_info(image_, &dce) == AtomError::None) c.bootup_dispclk_khz = dce.bootup_dispclk_10khz * 10;
  if (atom.dispclk_pll_vco_10khz != 0) {
    c.dentist_vco_khz = atom.dispclk_pll_vco_10khz * 10;
    c.vco_source = VcoSource::kDceInfo;
  } else if (atom.firmware_info_crev <= 3) {
    // 12.16, firmware_info 3.1 to 3.3: the SMU PLL VCO through getsmuclockinfo on SYSPLL0.
    amd_atom::AtomSmuClockResult vco;
    const AtomError query = amd_atom::smu_clock_info(*interpreter_, image_, uint8_t{fw::SMU11_SYSPLL0_ID}, 0,
                                                     amd_atom::AtomSmuClockQuery::PllVcoFrequency, 0, &vco);
    if (query == AtomError::None && vco.to_10khz() != 0) {
      c.dentist_vco_khz = vco.to_10khz() * 10;
      c.vco_source = VcoSource::kSmuClockInfo;
    }
  }
  if (c.dentist_vco_khz == 0) {
    c.dentist_vco_khz = kDefaultDentistVcoKhz;
    c.vco_source = VcoSource::kDefault;
  }
  clocks_ = c;
  return AtomError::None;
}

bool AmdNavi1xDisplayVbios::accelerated_mode() {
  if (!interpreter_) [[unlikely]] return false;
  return (host_.read_register(scratch_base_ + 6) & legacy::ATOM_S6_ACC_MODE) != 0;
}

bool AmdNavi1xDisplayVbios::enable_disp_power_gating(uint32_t controller, AmdVbiosPipeGating action) {
  if (!interpreter_) [[unlikely]] return record(AtomError::NotOpen);
  if (controller == 0 || controller > controllers_) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomPowerGate gate = amd_atom::AtomPowerGate::Disable;
  switch (action) {
    case AmdVbiosPipeGating::Init: gate = amd_atom::AtomPowerGate::Init; break;
    case AmdVbiosPipeGating::Enable: gate = amd_atom::AtomPowerGate::Enable; break;
    case AmdVbiosPipeGating::Disable: gate = amd_atom::AtomPowerGate::Disable; break;
  }
  // 12.17: CRTC D0-D5 are ATOM_CRTC1-6 = 0..5, the 1-based controller less one.
  return record(amd_atom::display_power_gating(*interpreter_, image_, static_cast<uint8_t>(controller - 1), gate));
}

bool AmdNavi1xDisplayVbios::transmitter_args(const amd_display::AmdVbiosTransmitter& t, AmdVbiosTransmitterAction action,
                                             amd_atom::AtomTransmitterArgs* out) const {
  if (t.transmitter >= transmitters_ || t.dig >= transmitters_ || (t.hpd >= kDisplayHpdPins && t.hpd != amd_atom::kNoHpd)) [[unlikely]] {
    return false;
  }
  const bool dp = t.mode == AmdVbiosEncoderMode::DisplayPort;
  if (dp && t.lanes != 1 && t.lanes != 2 && t.lanes != 4) [[unlikely]] return false;
  amd_atom::AtomTransmitterArgs a;
  a.action = atom_transmitter_action(action);
  a.phy.phy = t.transmitter < 2 ? amd_atom::AtomPhy::Uniphy0 : t.transmitter < 4 ? amd_atom::AtomPhy::Uniphy1 : amd_atom::AtomPhy::Uniphy2;
  a.phy.link_b = (t.transmitter & 1u) != 0;
  a.dig = t.dig;
  a.encoder_mode = atom_encoder_mode(t.mode);
  // DP: the link's symbol clock; TMDS: the character clock, the table halving it for a dual link (eight DVI lanes).
  a.dual_link = t.mode == AmdVbiosEncoderMode::Dvi && t.lanes == 8;
  a.pixel_clock_khz = dp ? 0 : t.symbol_clock_khz;
  a.dp_link_rate_khz = dp ? t.symbol_clock_khz : 0;
  a.dp_lanes = dp ? t.lanes : 0;
  a.coherent = true;
  a.pll = static_cast<uint8_t>(fw::ATOM_COMBOPHY_PLL0 + t.transmitter);   // crev 6 takes the PHY's own PLL as its clock source
  a.dp_external_clock = false;   // atomfirmware images have no DP external clock (12.16)
  a.hpd_pin = t.hpd;
  a.connector_id = static_cast<uint8_t>(t.connector_object_id & 0xFF);
  a.dc_convention = true;        // 12.17: digfe_sel 0
  *out = a;
  return true;
}

bool AmdNavi1xDisplayVbios::transmitter_control(const amd_display::AmdVbiosTransmitter& t, AmdVbiosTransmitterAction action) {
  if (!interpreter_) [[unlikely]] return record(AtomError::NotOpen);
  amd_atom::AtomTransmitterArgs a;
  if (!transmitter_args(t, action, &a)) [[unlikely]] return record(AtomError::BadArgument);
  return record(amd_atom::transmitter_control(*interpreter_, image_, a));
}

bool AmdNavi1xDisplayVbios::set_pixel_clock(const amd_display::AmdVbiosPixelClock& clock) {
  if (!interpreter_) [[unlikely]] return record(AtomError::NotOpen);
  const amd_atom::AtomTable table = image_.command_table(amd_atom::command::kSetPixelClock);
  if (!table.present()) [[unlikely]] return record(table.error);
  if (table.frev != 1 || table.crev != 7) [[unlikely]] return record(AtomError::BadRevision);   // 12.17: DC's revision
  if (clock.otg >= controllers_ || !pixel_pll_valid(clock.pll) || clock.transmitter >= transmitters_) [[unlikely]] {
    return record(AtomError::BadArgument);
  }
  if (clock.bpc != 6 && clock.bpc != 8 && clock.bpc != 10 && clock.bpc != 12 && clock.bpc != 16) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomPixelClockArgs a;
  a.crtc = clock.otg;
  a.pll = clock.pll;
  a.encoder_object_id = kUniphyObject[clock.transmitter];
  // The AtomBios unit takes kHz and writes the 100 Hz units of crev 7: the nearest kHz.
  a.pixel_clock_khz = static_cast<uint32_t>((uint64_t{clock.clock_100hz} + 5) / 10);
  a.encoder_mode = atom_encoder_mode(clock.mode);
  a.bpc = clock.bpc;
  // crev 7 sets DVI dual link above 165 MHz itself; DisplayCore's request must agree with that rule.
  const bool table_dual = clock.mode == AmdVbiosEncoderMode::Dvi && a.pixel_clock_khz > amd_atom::kSingleLinkTmdsMaxKhz;
  if (table_dual != clock.dvi_dual_link) [[unlikely]] return record(AtomError::BadArgument);
  return record(amd_atom::set_pixel_clock(*interpreter_, image_, a));
}

bool AmdNavi1xDisplayVbios::set_dce_clock(amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) {
  *actual_khz = 0;
  if (!interpreter_) [[unlikely]] return record(AtomError::NotOpen);
  if (clock != amd_display::AmdVbiosDceClock::Dispclk || khz == 0) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomDceClockArgs a;
  a.clock_khz = khz;
  a.type = uint8_t{fw::DCE_CLOCK_TYPE_DISPCLK};
  a.source = uint8_t{fw::ATOM_GCK_DFS};
  return record(amd_atom::set_dce_clock(*interpreter_, image_, a, actual_khz));
}

// ------------------------------------------------------------------------------------------------------------------------ the screen's

bool AmdNavi1xDisplayVbios::ddc_transfer(uint8_t ddc_id, ArrayView<II2cBus::Message> messages) {
  if (!interpreter_) [[unlikely]] return record(AtomError::NotOpen);
  if (messages.empty() || messages.size() > kMaxDdcMessages) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomI2cMessage atom[kMaxDdcMessages];
  uint32_t n = 0;
  for (const II2cBus::Message& m : messages) {
    amd_atom::AtomI2cMessage& a = atom[n++];
    a.address = m.address;
    a.read = m.read;
    if (m.read) a.read_data = m.data;
    else a.write_data = ConstByteView(m.data);
  }
  return record(amd_atom::hw_i2c_transfer(*interpreter_, image_, ddc_id, ArrayView<const amd_atom::AtomI2cMessage>(atom, n)));
}

bool AmdNavi1xDisplayVbios::set_drive(const amd_display::AmdVbiosTransmitter& t, uint8_t lane_set) {
  if (!interpreter_) [[unlikely]] return record(AtomError::NotOpen);
  if (t.mode != AmdVbiosEncoderMode::DisplayPort) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomTransmitterArgs a;
  if (!transmitter_args(t, AmdVbiosTransmitterAction::Enable, &a)) [[unlikely]] return record(AtomError::BadArgument);
  a.action = uint8_t{legacy::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH};
  a.lane_set = lane_set;   // crev 6 takes one lane-set byte for every lane
  return record(amd_atom::transmitter_control(*interpreter_, image_, a));
}

}  // namespace hardware::amd_navi1x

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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPixelClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

namespace hardware::amd_polaris {

namespace atomc = amd_atom::legacy;
using amd_atom::AtomError;
using amd_display::AmdVbiosEncoderMode;
using amd_display::AmdVbiosPipeGating;
using amd_display::AmdVbiosTransmitterAction;

const char* display_interrupt_kind_name(DisplayInterruptKind kind) {
  switch (kind) {
    case DisplayInterruptKind::VUpdate: return "V-update";
    case DisplayInterruptKind::PageFlip: return "page flip";
    case DisplayInterruptKind::Vertical0: return "vertical interrupt 0";
    case DisplayInterruptKind::Vertical1: return "vertical interrupt 1";
    case DisplayInterruptKind::Vertical2: return "vertical interrupt 2";
    case DisplayInterruptKind::ExtTimingSyncLoss: return "external timing sync loss";
    case DisplayInterruptKind::ExtTimingSync: return "external timing sync";
    case DisplayInterruptKind::ExtTimingSignal: return "external timing signal";
    case DisplayInterruptKind::Hotplug: return "hot-plug";
    case DisplayInterruptKind::HpdRx: return "HPD RX";
  }
  return "unknown";
}

// The source-data values of the vertical sources 19 to 24 (data 7 to 12), in kind order.
constexpr DisplayInterruptKind kVerticalKinds[] = {DisplayInterruptKind::Vertical0,         DisplayInterruptKind::Vertical1,
                                                   DisplayInterruptKind::Vertical2,         DisplayInterruptKind::ExtTimingSyncLoss,
                                                   DisplayInterruptKind::ExtTimingSync,     DisplayInterruptKind::ExtTimingSignal};
constexpr uint32_t kVerticalFirstData = 7;
// Controller 6 (source 24) lists only the three vertical interrupts.
constexpr uint32_t kVerticalLastSource = reg::kSrcD6VerticalInterrupt0;
constexpr uint32_t kD6VerticalKinds = 3;
constexpr uint32_t kHpdPins = 6;

bool decode_display_interrupt(const IhEntry& entry, DisplayInterrupt* out) {
  const uint32_t source = entry.source;
  // Sources 7 to 18: V-update (odd) and page flip (even) of controller (source - 7) / 2; the source data is 0.
  if (uint32_t(source - reg::kSrcD1VUpdateInt) <= reg::kSrcD6GrphPflip - reg::kSrcD1VUpdateInt) {
    if (entry.data != 0) [[unlikely]] return false;
    const uint32_t offset = source - reg::kSrcD1VUpdateInt;
    out->kind = (offset & 1u) != 0 ? DisplayInterruptKind::PageFlip : DisplayInterruptKind::VUpdate;
    out->index = static_cast<uint8_t>(offset / 2);
    return true;
  }
  // Sources 19 to 24: controller source - 19, the event from the source data.
  if (uint32_t(source - reg::kSrcD1VerticalInterrupt0) <= kVerticalLastSource - reg::kSrcD1VerticalInterrupt0) {
    const uint32_t event = entry.data - kVerticalFirstData;
    const uint32_t limit = source == kVerticalLastSource ? kD6VerticalKinds : uint32_t(sizeof(kVerticalKinds) / sizeof(kVerticalKinds[0]));
    if (event >= limit) [[unlikely]] return false;
    out->kind = kVerticalKinds[event];
    out->index = static_cast<uint8_t>(source - reg::kSrcD1VerticalInterrupt0);
    return true;
  }
  // Source 42: hot-plug A..F (data 0 to 5), HPD RX A..F (data 6 to 11).
  if (source == reg::kSrcHotplugDetectA) {
    if (entry.data >= 2 * kHpdPins) [[unlikely]] return false;
    out->kind = entry.data < kHpdPins ? DisplayInterruptKind::Hotplug : DisplayInterruptKind::HpdRx;
    out->index = static_cast<uint8_t>(entry.data % kHpdPins);
    return true;
  }
  return false;
}

bool uniphy_encoder_object(uint32_t transmitter, uint8_t* object_id) {
  constexpr uint8_t kObjects[AmdPolarisDisplayVbios::kTransmitters] = {
      atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY,  atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY,  atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1,
      atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1, atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2, atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2,
      atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY3};
  if (transmitter >= AmdPolarisDisplayVbios::kTransmitters) [[unlikely]] return false;
  *object_id = kObjects[transmitter];
  return true;
}

namespace {

// ATOM_ENCODER_MODE_* of DisplayCore's modes (AtomBios.md 12.10).
uint8_t atom_encoder_mode(AmdVbiosEncoderMode mode) {
  switch (mode) {
    case AmdVbiosEncoderMode::DisplayPort: return uint8_t{atomc::ATOM_ENCODER_MODE_DP};
    case AmdVbiosEncoderMode::Dvi: return uint8_t{atomc::ATOM_ENCODER_MODE_DVI};
    case AmdVbiosEncoderMode::Hdmi: return uint8_t{atomc::ATOM_ENCODER_MODE_HDMI};
    case AmdVbiosEncoderMode::Lvds: return uint8_t{atomc::ATOM_ENCODER_MODE_LVDS};
  }
  return uint8_t{atomc::ATOM_ENCODER_MODE_DP};
}

// UNIPHY A..G as the PHY and link of AtomBios.md 12.10 (A/B UNIPHY0, C/D UNIPHY1, E/F UNIPHY2, G UNIPHY3 link A).
amd_atom::AtomPhyLink phy_link(uint32_t transmitter) {
  constexpr amd_atom::AtomPhy kPhys[] = {amd_atom::AtomPhy::Uniphy0, amd_atom::AtomPhy::Uniphy1, amd_atom::AtomPhy::Uniphy2,
                                         amd_atom::AtomPhy::Uniphy3};
  amd_atom::AtomPhyLink link;
  link.phy = kPhys[transmitter / 2];
  link.link_b = (transmitter % 2) != 0;
  return link;
}

// The ATOM_TRANSMITTER_ACTION_* of DisplayCore's actions.
uint8_t atom_transmitter_action(AmdVbiosTransmitterAction action) {
  switch (action) {
    case AmdVbiosTransmitterAction::Init: return uint8_t{atomc::ATOM_TRANSMITTER_ACTION_INIT};
    case AmdVbiosTransmitterAction::Enable: return uint8_t{atomc::ATOM_TRANSMITTER_ACTION_ENABLE};
    case AmdVbiosTransmitterAction::Disable: return uint8_t{atomc::ATOM_TRANSMITTER_ACTION_DISABLE};
    case AmdVbiosTransmitterAction::PanelPowerOn: return uint8_t{atomc::ATOM_TRANSMITTER_ACTION_POWER_ON};
    case AmdVbiosTransmitterAction::PanelPowerOff: return uint8_t{atomc::ATOM_TRANSMITTER_ACTION_POWER_OFF};
  }
  return uint8_t{atomc::ATOM_TRANSMITTER_ACTION_DISABLE};
}

constexpr uint32_t kControllers = 6;
constexpr uint8_t kUnsetPll = 0xFF;

// The PLL ids SetPixelClock is given on these chips (AtomBios.md 12.11 and 12.17): PPLL1, PPLL2, PPLL0 / DCPLL, PPLL3, the DP DTO and
// the combo PHY PLLs 0 to 5.
bool pixel_pll_valid(uint8_t pll) {
  return pll <= atomc::ATOM_PPLL3 || pll == atomc::ATOM_DP_DTO ||
         uint32_t(pll - atomc::ATOM_COMBOPHY_PLL0) <= atomc::ATOM_COMBOPHY_PLL5 - atomc::ATOM_COMBOPHY_PLL0;
}

}  // namespace

amd_atom::AmdAtomInterpreter* AmdPolarisDisplayVbios::interpreter() {
  if (!prepared_) [[unlikely]] return nullptr;
  return bios_.interpreter();
}

bool AmdPolarisDisplayVbios::record(AtomError error) {
  kernel::ScopedMutex guard(mutex_);
  last_error_ = error;
  return error == AtomError::None;
}

AtomError AmdPolarisDisplayVbios::last_error() const {
  kernel::ScopedMutex guard(mutex_);
  return last_error_;
}

bool AmdPolarisDisplayVbios::prepare() {
  prepared_ = false;
  if (!bios_.ready()) [[unlikely]] return record(AtomError::NotOpen);
  amd_atom::AtomFirmwareInfo info;
  if (const AtomError e = amd_atom::read_firmware_info(bios_.image(), &info); e != AtomError::None) [[unlikely]] return record(e);
  // 12.11: usUniphyDPModeExtClkFreq (2.1+, 10 kHz; 0: no DP external clock). An atomfirmware image has no such field.
  dp_external_clock_khz_ = info.atomfirmware ? 0 : uint32_t{info.legacy.dp_external_clock} * 10;
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint8_t& pll : transmitter_pll_) pll = kUnsetPll;
  }
  prepared_ = true;
  return record(AtomError::None);
}

bool AmdPolarisDisplayVbios::accelerated_mode() {
  if (!prepared_) [[unlikely]] return false;
  return (access_.read(bios_.plan().scratch_base + 6) & atomc::ATOM_S6_ACC_MODE) != 0;
}

bool AmdPolarisDisplayVbios::enable_disp_power_gating(uint32_t controller, AmdVbiosPipeGating action) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] return record(AtomError::NotOpen);
  if (controller == 0 || controller > kControllers) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomPowerGate gate = amd_atom::AtomPowerGate::Disable;
  switch (action) {
    case AmdVbiosPipeGating::Init: gate = amd_atom::AtomPowerGate::Init; break;
    case AmdVbiosPipeGating::Enable: gate = amd_atom::AtomPowerGate::Enable; break;
    case AmdVbiosPipeGating::Disable: gate = amd_atom::AtomPowerGate::Disable; break;
  }
  // ATOM_CRTC1 is 0: the 1-based controller less one.
  return record(amd_atom::display_power_gating(*atom, bios_.image(), static_cast<uint8_t>(controller - 1), gate));
}

bool AmdPolarisDisplayVbios::transmitter_args(const amd_display::AmdVbiosTransmitter& t, AmdVbiosTransmitterAction action,
                                              amd_atom::AtomTransmitterArgs* out) {
  if (t.transmitter >= kTransmitters) [[unlikely]] return false;
  amd_atom::AtomTransmitterArgs a;
  a.action = atom_transmitter_action(action);
  a.phy = phy_link(t.transmitter);
  a.dig = t.dig;
  a.encoder_mode = atom_encoder_mode(t.mode);
  const bool dp = t.mode == AmdVbiosEncoderMode::DisplayPort;
  // DP: the link's symbol clock; TMDS: the character clock, which the table halves itself for a dual link (8 DVI lanes).
  a.dual_link = t.mode == AmdVbiosEncoderMode::Dvi && t.lanes == 8;
  a.pixel_clock_khz = dp ? 0 : t.symbol_clock_khz;
  a.dp_link_rate_khz = dp ? t.symbol_clock_khz : 0;
  a.dp_lanes = dp ? t.lanes : 0;
  // AtomBios.md 12.10: coherent mode always for DP; for TMDS the documents give no rule, the unit keeps the PHY coherent as amdgpu's
  // default does (status file).
  a.coherent = true;
  {
    kernel::ScopedMutex guard(mutex_);
    const uint8_t pll = transmitter_pll_[t.transmitter];
    a.pll = pll == kUnsetPll ? static_cast<uint8_t>(atomc::ATOM_PPLL1) : pll;
  }
  a.dp_external_clock = dp_external_clock_khz_ != 0;
  a.hpd_pin = t.hpd;
  // The 8-bit object id of the connector (the low byte of ObjectID.h's 16-bit form: type, enum, id).
  a.connector_id = static_cast<uint8_t>(t.connector_object_id & 0xFF);
  // 12.17: DC passes digfe_sel 0 on crev 6.
  a.dc_convention = true;
  *out = a;
  return true;
}

bool AmdPolarisDisplayVbios::transmitter_control(const amd_display::AmdVbiosTransmitter& t, AmdVbiosTransmitterAction action) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] return record(AtomError::NotOpen);
  amd_atom::AtomTransmitterArgs a;
  if (!transmitter_args(t, action, &a)) [[unlikely]] return record(AtomError::BadArgument);
  return record(amd_atom::transmitter_control(*atom, bios_.image(), a));
}

bool AmdPolarisDisplayVbios::set_pixel_clock(const amd_display::AmdVbiosPixelClock& clock) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] return record(AtomError::NotOpen);
  const amd_atom::AtomTable table = bios_.image().command_table(amd_atom::command::kSetPixelClock);
  if (!table.present()) [[unlikely]] return record(table.error);
  // crev 7 computes the dividers itself; 5 and 6 need a divider search no document describes.
  if (table.frev != 1 || table.crev != 7) [[unlikely]] return record(AtomError::BadRevision);
  if (clock.otg >= kControllers || !pixel_pll_valid(clock.pll)) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomPixelClockArgs a;
  if (!uniphy_encoder_object(clock.transmitter, &a.encoder_object_id)) [[unlikely]] return record(AtomError::BadArgument);
  a.crtc = clock.otg;
  a.pll = clock.pll;
  // The AtomBios unit takes kHz and writes 100 Hz units: the nearest kHz (status file).
  a.pixel_clock_khz = static_cast<uint32_t>((uint64_t{clock.clock_100hz} + 5) / 10);
  a.encoder_mode = atom_encoder_mode(clock.mode);
  a.bpc = clock.bpc;
  // crev 7 sets the DVI dual-link bit for DVI above 165 MHz; DisplayCore's flag must agree with that rule.
  const bool table_dual = clock.mode == AmdVbiosEncoderMode::Dvi && a.pixel_clock_khz > amd_atom::kSingleLinkTmdsMaxKhz;
  if (table_dual != clock.dvi_dual_link) [[unlikely]] return record(AtomError::BadArgument);
  if (!record(amd_atom::set_pixel_clock(*atom, bios_.image(), a))) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (clock.transmitter < kTransmitters) transmitter_pll_[clock.transmitter] = clock.pll;
  return true;
}

bool AmdPolarisDisplayVbios::set_dce_clock(amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) {
  *actual_khz = 0;
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] return record(AtomError::NotOpen);
  if (clock != amd_display::AmdVbiosDceClock::Dispclk) [[unlikely]] return record(AtomError::BadArgument);
  amd_atom::AtomDceClockArgs a;
  a.clock_khz = khz;
  a.type = uint8_t{atomc::DCE_CLOCK_TYPE_DISPCLK};
  a.source = uint8_t{atomc::ATOM_GCK_DFS};
  return record(amd_atom::set_dce_clock(*atom, bios_.image(), a, actual_khz));
}

bool AmdPolarisDisplayVbios::set_crtc_using_dtd_timing(const amd_display::AmdVbiosDtdTiming& t) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] return record(AtomError::NotOpen);
  // The legacy table carries one border per direction (ucH_Border, ucV_Border): both sides must match.
  if (t.crtc >= kControllers || t.h_border_left != t.h_border_right || t.v_border_top != t.v_border_bottom) [[unlikely]] {
    return record(AtomError::BadArgument);
  }
  const uint64_t hb = t.h_border_left, vb = t.v_border_top;
  const uint64_t hdisplay = t.h_addressable + 2 * hb, vdisplay = t.v_addressable + 2 * vb;
  const uint64_t hsync_start = uint64_t{t.h_sync_start} + hb, vsync_start = uint64_t{t.v_sync_start} + vb;
  const uint64_t hsync_end = hsync_start + t.h_sync_width, vsync_end = vsync_start + t.v_sync_width;
  if (hb > 0xFF || vb > 0xFF || t.h_total > 0xFFFF || t.v_total > 0xFFFF || hdisplay > 0xFFFF || vdisplay > 0xFFFF || hsync_end > 0xFFFF ||
      vsync_end > 0xFFFF) [[unlikely]] {
    return record(AtomError::BadArgument);
  }
  // AtomBios.md 12.9's DTD form: H size = hdisplay - 2 x border, blanking = blank end - hdisplay + 2 x border, sync offset = sync start -
  // hdisplay + border. With hdisplay = addressable + both borders and the blank ending at the total, that is the addressable size, the
  // total less it, and DisplayCore's sync start (active + right border + front porch) less the addressable size.
  amd_atom::AtomCrtcTiming timing;
  timing.hdisplay = static_cast<uint16_t>(hdisplay);
  timing.hblank_end = static_cast<uint16_t>(t.h_total);
  timing.hsync_start = static_cast<uint16_t>(hsync_start);
  timing.hsync_end = static_cast<uint16_t>(hsync_end);
  timing.htotal = static_cast<uint16_t>(t.h_total);
  timing.vdisplay = static_cast<uint16_t>(vdisplay);
  timing.vblank_end = static_cast<uint16_t>(t.v_total);
  timing.vsync_start = static_cast<uint16_t>(vsync_start);
  timing.vsync_end = static_cast<uint16_t>(vsync_end);
  timing.vtotal = static_cast<uint16_t>(t.v_total);
  timing.h_border = static_cast<uint8_t>(hb);
  timing.v_border = static_cast<uint8_t>(vb);
  timing.nhsync = t.h_sync_negative;
  timing.nvsync = t.v_sync_negative;
  timing.interlace = t.interlaced;
  timing.doublescan = t.h_count_by_two;   // ATOM_DOUBLE_CLOCK_MODE: the horizontal count by two
  return record(amd_atom::set_crtc_dtd_timing(*atom, bios_.image(), t.crtc, timing));
}

bool AmdPolarisDisplayVbios::enable_crtc(uint32_t crtc, bool enable) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] return record(AtomError::NotOpen);
  if (crtc >= kControllers) [[unlikely]] return record(AtomError::BadArgument);
  return record(amd_atom::enable_crtc(*atom, bios_.image(), static_cast<uint8_t>(crtc), enable));
}

AtomError AmdPolarisDisplayVbios::select_crtc_source(uint32_t crtc, uint8_t dig, uint8_t encoder_mode, uint8_t bpc) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] {
    (void)record(AtomError::NotOpen);
    return AtomError::NotOpen;
  }
  const uint8_t encoder = amd_atom::asic_dig_encoder_id(dig);
  if (crtc >= kControllers || encoder == 0xFF) [[unlikely]] {
    (void)record(AtomError::BadArgument);
    return AtomError::BadArgument;
  }
  amd_atom::AtomCrtcSourceArgs a;
  a.crtc = static_cast<uint8_t>(crtc);
  a.encoder_id = encoder;
  a.encoder_mode = encoder_mode;
  a.bpc = bpc;
  const AtomError e = amd_atom::select_crtc_source(*atom, bios_.image(), a);
  (void)record(e);
  return e;
}

AtomError AmdPolarisDisplayVbios::enable_dig_output(const amd_atom::AtomDigOutput& output, amd_atom::IAtomDigOutputHooks& hooks,
                                                    amd_atom::IAtomHpdSense& hpd, driver::ITimeSource& time) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] {
    (void)record(AtomError::NotOpen);
    return AtomError::NotOpen;
  }
  const AtomError e = amd_atom::enable_dig_output(*atom, bios_.image(), output, hooks, hpd, time);
  (void)record(e);
  return e;
}

AtomError AmdPolarisDisplayVbios::disable_dig_output(const amd_atom::AtomDigOutput& output, amd_atom::IAtomDigOutputHooks& hooks) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] {
    (void)record(AtomError::NotOpen);
    return AtomError::NotOpen;
  }
  const AtomError e = amd_atom::disable_dig_output(*atom, bios_.image(), output, hooks);
  (void)record(e);
  return e;
}

AtomError AmdPolarisDisplayVbios::train_dp_link(const amd_atom::AtomDigOutput& output, amd_atom::IAtomDpcd& dpcd, driver::ITimeSource& time,
                                                const amd_atom::AtomDpLinkConfig& link, amd_atom::AtomDpTrainingResult* result) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] {
    (void)record(AtomError::NotOpen);
    return AtomError::NotOpen;
  }
  amd_atom::AtomDigTrainingHw hw(*atom, bios_.image(), output.encoder, output.transmitter);
  const AtomError e = amd_atom::dp_link_train(dpcd, hw, time, link, result);
  (void)record(e);
  return e;
}

AtomError AmdPolarisDisplayVbios::edp_panel_power(const amd_atom::AtomTransmitterArgs& transmitter, bool on, amd_atom::IAtomHpdSense& hpd,
                                                  driver::ITimeSource& time) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] {
    (void)record(AtomError::NotOpen);
    return AtomError::NotOpen;
  }
  const AtomError e = on ? amd_atom::edp_panel_power_on(*atom, bios_.image(), transmitter, hpd, time)
                         : amd_atom::edp_panel_power_off(*atom, bios_.image(), transmitter);
  (void)record(e);
  return e;
}

AtomError AmdPolarisDisplayVbios::spread_spectrum_off(uint8_t pll, bool pll_shared) {
  amd_atom::AmdAtomInterpreter* atom = interpreter();
  if (atom == nullptr) [[unlikely]] {
    (void)record(AtomError::NotOpen);
    return AtomError::NotOpen;
  }
  // 15.3: P1PLL = PPLL1 (0), P2PLL = PPLL2 (1), DCPLL (2); disabling needs no amount or step.
  if (pll > atomc::ATOM_DCPLL) [[unlikely]] {
    (void)record(AtomError::BadArgument);
    return AtomError::BadArgument;
  }
  amd_atom::AtomSsPll target;
  target.pll = pll;
  const AtomError e = amd_atom::program_ss(*atom, bios_.host(), amd_atom::AtomSsGeneration::Dce5, false, amd_atom::AtomSpreadSpectrum{}, target,
                                           pll_shared);
  (void)record(e);
  return e;
}

bool AmdPolarisDisplayVbios::set_device_state(uint8_t device_index, bool connected, bool active) {
  if (!prepared_ || !bios_.ready()) [[unlikely]] return record(AtomError::NotOpen);
  if (device_index > atomc::ATOM_DEVICE_DFP5_INDEX) [[unlikely]] return record(AtomError::BadArgument);
  return record(amd_atom::set_device_scratch(bios_.host(), bios_.plan().scratch_base, device_index, connected, active) ? AtomError::None
                                                                                                                       : AtomError::BadArgument);
}

}  // namespace hardware::amd_polaris

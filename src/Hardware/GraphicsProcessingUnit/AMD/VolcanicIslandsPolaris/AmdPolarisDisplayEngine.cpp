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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_polaris {

using amd_atom::AtomConnectorType;
using amd_atom::AtomError;
using amd_display::AmdDisplayHpdConnector;
using amd_display::AmdDisplayStatus;
using amd_display::AmdDisplayVersion;
using amd_display::AmdVbiosEncoderMode;

namespace {

// AtomBios.md 12.1 (ObjectID.h): encoder object type 2; the UNIPHY encoder ids and the transmitter pair each drives.
constexpr uint8_t kEncoderObjectType = 2;
struct UniphyId {
  uint8_t id;
  uint8_t first_transmitter;   // link A; link B (enum 2) is the next one
  bool has_link_b;
};
constexpr UniphyId kUniphyIds[] = {{0x1E, 0, true}, {0x20, 2, true}, {0x21, 4, true}, {0x25, 6, false}};

// The four-lane main link of DP, eDP, HDMI and single-link DVI (the link's lane count is settled by DP link training, 12.12).
constexpr uint8_t kMainLinkLanes = 4;

// Section 1 of this unit's document against DisplayCore's version list.
AmdDisplayVersion expected_version(DisplayVersion version) {
  switch (version) {
    case DisplayVersion::Dce10_0: return AmdDisplayVersion::Dce100;
    case DisplayVersion::Dce11_0: return AmdDisplayVersion::Dce110;
    case DisplayVersion::Dce11_2: return AmdDisplayVersion::Dce112;
    case DisplayVersion::Dce11_22: return AmdDisplayVersion::Dce1122;
    case DisplayVersion::None: break;
  }
  return AmdDisplayVersion::Unknown;
}

}  // namespace

const char* display_engine_status_name(DisplayEngineStatus status) {
  switch (status) {
    case DisplayEngineStatus::Done: return "done";
    case DisplayEngineStatus::NoDisplay: return "no display engine";
    case DisplayEngineStatus::NotStarted: return "not started";
    case DisplayEngineStatus::BiosNotReady: return "video BIOS not ready";
    case DisplayEngineStatus::UnknownDisplay: return "unknown display version";
    case DisplayEngineStatus::NoFirmwareInfo: return "no firmware information";
    case DisplayEngineStatus::NoDisplayPaths: return "no display object table";
    case DisplayEngineStatus::TooManyConnectors: return "too many connectors";
    case DisplayEngineStatus::BadArgument: return "bad argument";
    case DisplayEngineStatus::NotSupported: return "not supported";
    case DisplayEngineStatus::Failed: return "VBIOS table failed";
    case DisplayEngineStatus::MissingRegister: return "missing register";
    case DisplayEngineStatus::Timeout: return "timeout";
    case DisplayEngineStatus::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

DisplayEngineStatus from_display_status(AmdDisplayStatus status) {
  switch (status) {
    case AmdDisplayStatus::Ok: return DisplayEngineStatus::Done;
    case AmdDisplayStatus::NotSupported: return DisplayEngineStatus::NotSupported;
    case AmdDisplayStatus::MissingRegister: return DisplayEngineStatus::MissingRegister;
    case AmdDisplayStatus::BadArgument: return DisplayEngineStatus::BadArgument;
    case AmdDisplayStatus::Timeout: return DisplayEngineStatus::Timeout;
    case AmdDisplayStatus::Failed: return DisplayEngineStatus::Failed;
  }
  return DisplayEngineStatus::Failed;
}

bool connector_modes(AtomConnectorType type, AmdVbiosEncoderMode* mode, AmdDisplayHpdConnector* hpd_kind) {
  switch (type) {
    case AtomConnectorType::DisplayPort:
      *mode = AmdVbiosEncoderMode::DisplayPort;
      *hpd_kind = AmdDisplayHpdConnector::DisplayPort;
      return true;
    case AtomConnectorType::Edp:
      *mode = AmdVbiosEncoderMode::DisplayPort;
      *hpd_kind = AmdDisplayHpdConnector::Edp;
      return true;
    case AtomConnectorType::HdmiA:
    case AtomConnectorType::HdmiB:
      *mode = AmdVbiosEncoderMode::Hdmi;
      *hpd_kind = AmdDisplayHpdConnector::Hdmi;
      return true;
    case AtomConnectorType::DviI:
    case AtomConnectorType::DviD:
      *mode = AmdVbiosEncoderMode::Dvi;
      *hpd_kind = AmdDisplayHpdConnector::Dvi;
      return true;
    case AtomConnectorType::Lvds:
      *mode = AmdVbiosEncoderMode::Lvds;
      *hpd_kind = AmdDisplayHpdConnector::Lvds;
      return true;
    case AtomConnectorType::Unknown: case AtomConnectorType::Vga: case AtomConnectorType::Composite: case AtomConnectorType::Svideo:
    case AtomConnectorType::Din9: case AtomConnectorType::DviA:
      break;
  }
  return false;
}

bool uniphy_transmitter_of(uint16_t encoder_object, uint8_t* transmitter) {
  const amd_atom::AtomObjectId object = amd_atom::decode_object_id(encoder_object);
  if (!object.valid || object.type != kEncoderObjectType) return false;
  const bool link_b = object.enum_id == 2;
  if (object.enum_id != 1 && !link_b) return false;
  for (const UniphyId& u : kUniphyIds) {
    if (u.id != object.id) continue;
    if (link_b && !u.has_link_b) return false;
    *transmitter = static_cast<uint8_t>(u.first_transmitter + (link_b ? 1 : 0));
    return true;
  }
  return false;
}

bool AmdPolarisDisplayEngine::started() const {
  kernel::ScopedMutex guard(mutex_);
  return started_;
}

DisplayEngineReport AmdPolarisDisplayEngine::report() const {
  kernel::ScopedMutex guard(mutex_);
  return report_;
}

uint32_t AmdPolarisDisplayEngine::connectors(ArrayView<DisplayConnector> out) const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t i = 0;
  for (DisplayConnector& slot : out) {
    if (i == connector_count_) break;
    slot = connectors_[i++];
  }
  return connector_count_;
}

uint32_t AmdPolarisDisplayEngine::active_crtcs() const {
  kernel::ScopedMutex guard(mutex_);
  return active_crtcs_;
}

DisplayEngineStatus AmdPolarisDisplayEngine::start(bool virtual_function) {
  kernel::ScopedMutex outputs(output_mutex_);
  disable_all_outputs();
  kernel::ScopedMutex guard(mutex_);
  stop_locked();
  const DisplayEngineStatus status = start_locked(virtual_function);
  if (status != DisplayEngineStatus::Done) [[unlikely]] {
    stop_locked();
    return status;
  }
  started_ = true;
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::start_locked(bool virtual_function) {
  report_ = DisplayEngineReport{};
  connector_count_ = 0;
  // Section 12: Topaz has no display engine; under SR-IOV the host drives the display (13.5).
  if (!chip_has_display(chip_.display) || virtual_function) return DisplayEngineStatus::NoDisplay;
  // DisplayCore.md 1.1 by family and external revision; it must agree with section 1.
  identity_ = amd_display::amd_display_identify_by_family(static_cast<uint16_t>(family(chip_)), static_cast<uint8_t>(external_revision_),
                                                          pci_device_);
  if (identity_.version == AmdDisplayVersion::Unknown || identity_.version != expected_version(chip_.display)) [[unlikely]] {
    return DisplayEngineStatus::UnknownDisplay;
  }
  report_.version = identity_.version;
  map_.emplace(mmio_, amd_display::amd_display_register_table(identity_.version), amd_display::amd_display_default_segments(identity_));
  hpd_.emplace(map_.value());
  scanout_.emplace(map_.value(), identity_.version);
  if (!bios_.ready() || !vbios_.prepare()) [[unlikely]] return DisplayEngineStatus::BiosNotReady;

  // 7.1 step 1.
  DisplayEngineStatus status = read_board();
  if (status != DisplayEngineStatus::Done) [[unlikely]] return status;
  status = read_connectors();
  if (status != DisplayEngineStatus::Done) [[unlikely]] return status;

  // The transmitters of step 4 and the panels of step 7.
  amd_display::AmdVbiosTransmitter transmitters[kMaxDisplayConnectors];
  amd_display::AmdDisplayPanel* panels[kMaxDisplayConnectors] = {};
  uint32_t transmitter_count = 0, panel_count = 0;
  for (uint32_t i = 0; i < connector_count_; ++i) {
    const DisplayConnector& c = connectors_[i];
    transmitters[transmitter_count++] = c.transmitter;
    if (!c.panel) continue;
    // DCE has one panel power sequencer and one ABM instance; a second eDP/LVDS panel would share them.
    if (panel_count != 0) [[unlikely]] return DisplayEngineStatus::NotSupported;
    amd_display::AmdPanelConfig config;
    config.pwrseq = 0;
    config.abm = 0;
    config.has_bios_scratch2 = true;
    config.bios_scratch2_offset = uint64_t{kBiosScratch0 + 2} * 4;
    panels_[panel_count].emplace(map_.value(), time_, identity_, config);
    panels[panel_count] = &panels_[panel_count].value();
    ++panel_count;
  }
  report_.panels = panel_count;

  // 8.3: the DMCU's firmware comes with the VBIOS on DCE; only a loaded one (state 1 or 2) is initialised and used for ABM.
  amd_display::AmdDisplayDceInitOptions options;
  options.crystal_khz = report_.crystal_khz;
  options.dispclk_khz = report_.default_dispclk_khz;
  options.transmitters = ArrayView<const amd_display::AmdVbiosTransmitter>(transmitters, transmitter_count);
  options.panels.panels = ArrayView<amd_display::AmdDisplayPanel* const>(panels, panel_count);
  if (amd_display::amd_display_microcontroller(identity_) == amd_display::AmdDisplayMicrocontroller::Dmcu) {
    dmcu_.emplace(map_.value(), time_, identity_);
    amd_display::AmdDmcuState state = amd_display::AmdDmcuState::Unloaded;
    if (dmcu_.value().check_supported() == AmdDisplayStatus::Ok && dmcu_.value().state(&state) == AmdDisplayStatus::Ok &&
        (state == amd_display::AmdDmcuState::LoadedNotInitialised || state == amd_display::AmdDmcuState::Running)) {
      options.dmcu.dmcu = &dmcu_.value();
      // No UNIPHY of a GFX8 board is wired to USB-C (no such connector type in the object table of these boards).
      options.dmcu.usb_c_uniphy_mask = 0;
      options.dmcu.fractional_pwm = false;
      options.panels.abm = panel_count != 0;
    }
  }
  if (options.panels.abm) {
    // 12.10.3: the current and target ABM levels start at the level the PWM is at (full scale when the VBIOS left it unset).
    uint32_t level = 0;
    const AmdDisplayStatus read = panels[0]->level(&level);
    if (read != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(read);
    if (level == 0 || level > amd_display::kAmdBacklightFull) level = amd_display::kAmdBacklightFull;
    options.panels.abm_current_backlight = level;
    options.panels.abm_user_level = level;
  }

  // 7.1 steps 2 to 9, step by step through AmdDisplayDceInit's per-step calls rather than its init(): that walks every CRTC instance of
  // the register table, and DCE 10's table lists a seventh (0x479C) that Tonga and Fiji do not drive, while Carrizo and Stoney have
  // fewer pipes than their table; the pipe count here is the part's own (DisplayCore.md 1.2, amd_display_resources). Integration
  // request R6 asks DisplayCore to do the same in init().
  amd_display::AmdDisplayResources resources;
  if (!amd_display::amd_display_resources(identity_, &resources) || resources.pipes == 0 || resources.pipes > kMaxDisplayCrtcs) [[unlikely]] {
    return DisplayEngineStatus::UnknownDisplay;
  }
  const uint32_t pipes = resources.pipes;
  amd_display::AmdDisplayDceInit init(map_.value(), time_, identity_, vbios_);
  // 2.
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    const AmdDisplayStatus s = init.init_pipe(pipe);
    if (s != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(s);
  }
  // 3.
  AmdDisplayStatus step = init.power_memories();
  if (step != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(step);
  // 4.
  for (const amd_display::AmdVbiosTransmitter& t : options.transmitters) {
    if (!vbios_.transmitter_control(t, amd_display::AmdVbiosTransmitterAction::Init)) [[unlikely]] return DisplayEngineStatus::Failed;
  }
  // 5.
  uint32_t blanked_crtcs = 0;
  for (uint32_t crtc = 0; crtc < pipes; ++crtc) {
    bool blanked = false;
    step = init.disable_vga_and_blank(crtc, &blanked);
    if (step != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(step);
    blanked_crtcs |= uint32_t(blanked) << crtc;
  }
  // 6 to 8.
  step = init_audio();
  if (step == AmdDisplayStatus::Ok) step = amd_display::amd_display_init_panels(options.panels);
  if (step == AmdDisplayStatus::Ok && options.dmcu.dmcu != nullptr) {
    step = options.dmcu.dmcu->init(options.dmcu.usb_c_uniphy_mask, options.dmcu.fractional_pwm);
  }
  if (step != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(step);
  // 9.
  uint32_t dispclk = 0;
  if (options.dispclk_khz != 0 && !vbios_.set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, options.dispclk_khz, &dispclk)) [[unlikely]] {
    return DisplayEngineStatus::Failed;
  }
  report_.pipes = pipes;
  report_.blanked_crtcs = blanked_crtcs;
  report_.dispclk_khz = dispclk;
  report_.dmcu_running = options.dmcu.dmcu != nullptr && options.dmcu.dmcu->running();
  return enable_hpd();
}

DisplayEngineStatus AmdPolarisDisplayEngine::read_board() {
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(bios_.image(), &info) != AtomError::None || info.atomfirmware) [[unlikely]] {
    return DisplayEngineStatus::NoFirmwareInfo;
  }
  amd_atom::AtomLegacyClocks clocks;
  if (amd_atom::legacy_clocks(info, &clocks) != AtomError::None || clocks.pixel.reference == 0) [[unlikely]] {
    return DisplayEngineStatus::NoFirmwareInfo;
  }
  // 10 kHz units in the table.
  report_.crystal_khz = clocks.pixel.reference * 10;
  report_.default_dispclk_khz = clocks.default_display_clock * 10;
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::read_connectors() {
  // About 6 KB: not on the kernel stack.
  UniquePointer<amd_atom::AtomDisplayPaths> paths = UniquePointer<amd_atom::AtomDisplayPaths>::make(allocator_);
  if (!paths) [[unlikely]] return DisplayEngineStatus::OutOfMemory;
  if (amd_atom::read_display_paths(bios_.image(), paths.get()) != AtomError::None) [[unlikely]] return DisplayEngineStatus::NoDisplayPaths;
  report_.skipped_paths = paths->skipped;
  for (uint32_t p = 0; p < paths->count; ++p) {
    const amd_atom::AtomDisplayPath& path = paths->paths[p];
    DisplayConnector c;
    c.type = path.connector_type;
    c.connector_object = path.connector_object;
    c.device_tag = path.device_tag;
    AmdVbiosEncoderMode mode = AmdVbiosEncoderMode::DisplayPort;
    AmdDisplayHpdConnector hpd_kind = AmdDisplayHpdConnector::Dvi;
    if (!connector_modes(path.connector_type, &mode, &hpd_kind)) {
      ++report_.skipped_paths;   // analog and TV connectors are not driven by this unit
      continue;
    }
    for (uint32_t e = 0; e < path.encoder_count && e < amd_atom::kMaxPathObjects; ++e) {
      uint8_t transmitter = 0;
      if (!uniphy_transmitter_of(path.encoders[e].object, &transmitter)) continue;
      c.uniphy = true;
      c.encoder_object = path.encoders[e].object;
      c.transmitter.transmitter = transmitter;
      break;
    }
    if (!c.uniphy) {
      ++report_.skipped_paths;   // an external encoder (DP bridge) or a DAC drives it
      continue;
    }
    c.hpd_kind = hpd_kind;
    c.panel = path.connector_type == AtomConnectorType::Edp || path.connector_type == AtomConnectorType::Lvds;
    // AtomBios.md 12.1: the connector's object id (bits 7:0) names the dual-link DVI connectors.
    const uint32_t connector_id = path.connector_object & 0xFFu;
    c.dual_link = connector_id == amd_atom::legacy::CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_I ||
                  connector_id == amd_atom::legacy::CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_D;
    c.has_ddc = path.has_ddc;
    c.ddc_line = path.ddc_line;
    if (path.has_hpd) {
      uint8_t pin = 0;
      if (amd_atom::hpd_pin_of(bios_.image(), path.hpd_gpio_id, kDcGpioHpdA, &pin) != AtomError::None) [[unlikely]] {
        return DisplayEngineStatus::NoDisplayPaths;
      }
      if (pin != 0 && pin <= kDisplayHpdPins) {
        c.has_hpd = true;
        c.hpd = static_cast<uint8_t>(pin - 1);
      }
    }
    // DisplayCore.md 12.1: each DIG is fixed to the same-numbered PHY.
    c.transmitter.dig = c.transmitter.transmitter;
    c.transmitter.hpd = c.hpd;
    c.transmitter.lanes = kMainLinkLanes;
    // AmdPolarisDisplayVbios passes the low byte (the connector object id of the INIT parameters).
    c.transmitter.connector_object_id = path.connector_object;
    c.transmitter.mode = mode;
    c.transmitter.symbol_clock_khz = 0;
    if (connector_count_ == kMaxDisplayConnectors) [[unlikely]] return DisplayEngineStatus::TooManyConnectors;
    connectors_[connector_count_++] = c;
  }
  report_.connectors = connector_count_;
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::enable_hpd() {
  amd_display::AmdDisplayHpd& hpd = hpd_.value();
  for (uint32_t i = 0; i < connector_count_; ++i) {
    const DisplayConnector& c = connectors_[i];
    if (!c.has_hpd) continue;
    const uint32_t bit = 1u << c.hpd;
    // Two connectors on one pin (DVI-I shares with its analog half, which is not listed here): enabled once, with the first's debounce.
    if ((enabled_pins_ & bit) != 0) continue;
    AmdDisplayStatus status = hpd.enable(c.hpd, c.hpd_kind);
    if (status != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(status);
    enabled_pins_ |= bit;
    // An eDP / LVDS panel's HPD follows its power sequence (12.10.1), not a plug: no connect / disconnect interrupt.
    if (!c.panel) {
      status = hpd.set_interrupt(c.hpd, true);
      if (status != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(status);
      armed_pins_ |= bit;
    }
    if (c.transmitter.mode == AmdVbiosEncoderMode::DisplayPort) {
      status = hpd.set_rx_interrupt(c.hpd, true);
      if (status != AmdDisplayStatus::Ok) [[unlikely]] return from_display_status(status);
      rx_pins_ |= bit;
    }
  }
  report_.hpd_pins = enabled_pins_;
  return DisplayEngineStatus::Done;
}

void AmdPolarisDisplayEngine::stop() {
  // The lit outputs first: their disable sequence talks to the sinks over AUX, which takes mutex_ itself.
  kernel::ScopedMutex outputs(output_mutex_);
  disable_all_outputs();
  kernel::ScopedMutex guard(mutex_);
  stop_locked();
}

void AmdPolarisDisplayEngine::stop_locked() {
  // Best effort on every path: a failing write must not keep the rest from being turned off.
  if (scanout_.has_value()) {
    for (uint32_t crtc = 0; crtc < kMaxDisplayCrtcs; ++crtc) {
      if ((active_crtcs_ & (1u << crtc)) == 0) continue;
      (void)scanout_.value().disable_surface(crtc);
      (void)scanout_.value().enable_crtc(vbios_, crtc, false);
    }
  }
  active_crtcs_ = 0;
  for (DisplayOutputState& output : outputs_) output = DisplayOutputState{};
  for (uint32_t& level : saved_backlight_) level = 0;
  if (hpd_.has_value()) {
    for (uint32_t pin = 0; pin < kDisplayHpdPins; ++pin) {
      const uint32_t bit = 1u << pin;
      if ((rx_pins_ & bit) != 0) (void)hpd_.value().set_rx_interrupt(pin, false);
      if ((armed_pins_ & bit) != 0) (void)hpd_.value().set_interrupt(pin, false);
      if ((enabled_pins_ & bit) != 0) (void)hpd_.value().disable(pin);
    }
  }
  rx_pins_ = armed_pins_ = enabled_pins_ = 0;
  started_ = false;
  for (Optional<amd_display::AmdDisplayPanel>& panel : panels_) panel.reset();
  dmcu_.reset();
  scanout_.reset();
  hpd_.reset();
  map_.reset();
}

const DisplayConnector* AmdPolarisDisplayEngine::connector_on_pin(uint32_t pin) const {
  for (uint32_t i = 0; i < connector_count_; ++i) {
    if (connectors_[i].has_hpd && connectors_[i].hpd == pin) return &connectors_[i];
  }
  return nullptr;
}

bool AmdPolarisDisplayEngine::crtc_exists(uint32_t crtc) const {
  return crtc < kMaxDisplayCrtcs && crtc < report_.pipes;
}

DisplayEngineStatus AmdPolarisDisplayEngine::connected(uint32_t connector, bool* is_connected) {
  kernel::ScopedMutex guard(mutex_);
  *is_connected = false;
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (connector >= connector_count_ || !connectors_[connector].has_hpd) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return from_display_status(hpd_.value().connected(connectors_[connector].hpd, is_connected));
}

DisplayEngineStatus AmdPolarisDisplayEngine::handle_hotplug(uint32_t pin, bool* is_connected) {
  kernel::ScopedMutex guard(mutex_);
  *is_connected = false;
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (pin >= kDisplayHpdPins || (armed_pins_ & (1u << pin)) == 0) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return from_display_status(hpd_.value().handle_interrupt(pin, is_connected));
}

DisplayEngineStatus AmdPolarisDisplayEngine::handle_hpd_rx(uint32_t pin) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (pin >= kDisplayHpdPins || (rx_pins_ & (1u << pin)) == 0) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return from_display_status(hpd_.value().acknowledge_rx_interrupt(pin));
}

DisplayEngineStatus AmdPolarisDisplayEngine::handle_interrupt(const DisplayInterrupt& interrupt, bool* is_connected) {
  *is_connected = false;
  switch (interrupt.kind) {
    case DisplayInterruptKind::Hotplug: return handle_hotplug(interrupt.index, is_connected);
    case DisplayInterruptKind::HpdRx: return handle_hpd_rx(interrupt.index);
    case DisplayInterruptKind::VUpdate: case DisplayInterruptKind::PageFlip: case DisplayInterruptKind::Vertical0:
    case DisplayInterruptKind::Vertical1: case DisplayInterruptKind::Vertical2: case DisplayInterruptKind::ExtTimingSyncLoss:
    case DisplayInterruptKind::ExtTimingSync: case DisplayInterruptKind::ExtTimingSignal:
      break;
  }
  return DisplayEngineStatus::BadArgument;
}

DisplayEngineStatus AmdPolarisDisplayEngine::program_scanout(uint32_t crtc, const amd_display::AmdDceTiming& timing,
                                                             const amd_display::AmdDceSurface& surface) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (!crtc_exists(crtc)) [[unlikely]] return DisplayEngineStatus::BadArgument;
  amd_display::AmdDisplayDceScanout& scanout = scanout_.value();
  AmdDisplayStatus status = scanout.program_timing(vbios_, crtc, timing);
  if (status == AmdDisplayStatus::Ok) status = scanout.program_surface(crtc, surface);
  if (status == AmdDisplayStatus::Ok) status = scanout.enable_crtc(vbios_, crtc, true);
  if (status != AmdDisplayStatus::Ok) [[unlikely]] {
    // Leave nothing half-lit: the surface off and the CRTC disabled (both ignore their own failure).
    (void)scanout.disable_surface(crtc);
    (void)scanout.enable_crtc(vbios_, crtc, false);
    active_crtcs_ &= ~(1u << crtc);
    return from_display_status(status);
  }
  active_crtcs_ |= 1u << crtc;
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::flip(uint32_t crtc, uint64_t address, bool immediate) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (!crtc_exists(crtc) || (active_crtcs_ & (1u << crtc)) == 0) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return from_display_status(scanout_.value().flip(crtc, address, 0, immediate));
}

DisplayEngineStatus AmdPolarisDisplayEngine::flip_pending(uint32_t crtc, bool* pending) {
  kernel::ScopedMutex guard(mutex_);
  *pending = false;
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (!crtc_exists(crtc)) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return from_display_status(scanout_.value().flip_pending(crtc, pending));
}

DisplayEngineStatus AmdPolarisDisplayEngine::disable_scanout(uint32_t crtc) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (!crtc_exists(crtc)) [[unlikely]] return DisplayEngineStatus::BadArgument;
  amd_display::AmdDisplayDceScanout& scanout = scanout_.value();
  AmdDisplayStatus status = scanout.disable_surface(crtc);
  const AmdDisplayStatus crtc_status = scanout.enable_crtc(vbios_, crtc, false);
  active_crtcs_ &= ~(1u << crtc);
  if (status == AmdDisplayStatus::Ok) status = crtc_status;
  return from_display_status(status);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.15 on connect: EDID and DPCD

void AmdPolarisDisplayEngine::set_channel_tables(IPolarisChannelTables* tables) {
  kernel::ScopedMutex guard(mutex_);
  tables_ = tables != nullptr ? tables : &bios_channels_;
}

AuxFailure AmdPolarisDisplayEngine::aux_failure() const {
  kernel::ScopedMutex guard(mutex_);
  return aux_failure_;
}

DisplayEngineStatus AmdPolarisDisplayEngine::connector_copy(uint32_t connector, DisplayConnector* out, IPolarisChannelTables** tables) const {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (connector >= connector_count_) [[unlikely]] return DisplayEngineStatus::BadArgument;
  *out = connectors_[connector];
  *tables = tables_;
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::read_edid(uint32_t connector, ByteBuffer* out) {
  DisplayConnector c;
  IPolarisChannelTables* tables = nullptr;
  if (const DisplayEngineStatus s = connector_copy(connector, &c, &tables); s != DisplayEngineStatus::Done) [[unlikely]] return s;
  if (!c.has_ddc) [[unlikely]] return DisplayEngineStatus::NotSupported;
  const bool dp = c.transmitter.mode == AmdVbiosEncoderMode::DisplayPort;
  // AtomBios.md 12.5 / 12.7: bit 7 of the line id says the hardware I2C engine can drive the line; the AUX table takes any line id.
  if (!dp && (c.ddc_line & 0x80) == 0) [[unlikely]] return DisplayEngineStatus::NotSupported;

  bool ok = false;
  AuxFailure failure = AuxFailure::None;
  {
    kernel::ScopedMutex channel(channel_mutex_[connector]);
    if (dp) {
      AmdPolarisAuxChannel aux(*tables, time_, c.ddc_line, c.has_hpd ? c.hpd : amd_atom::kAuxNoHpdId);
      ok = i2c_edid::read(aux, out);
      failure = ok ? AuxFailure::None : aux.last_failure();
    } else {
      AmdPolarisDdcBus ddc(*tables, c.ddc_line);
      ok = i2c_edid::read(ddc, out);
    }
  }
  {
    kernel::ScopedMutex guard(mutex_);
    aux_failure_ = failure;
  }
  return ok ? DisplayEngineStatus::Done : DisplayEngineStatus::Failed;
}

DisplayEngineStatus AmdPolarisDisplayEngine::dpcd_access(uint32_t connector, uint32_t address, ByteView read, ConstByteView write) {
  DisplayConnector c;
  IPolarisChannelTables* tables = nullptr;
  if (const DisplayEngineStatus s = connector_copy(connector, &c, &tables); s != DisplayEngineStatus::Done) [[unlikely]] return s;
  if (c.transmitter.mode != AmdVbiosEncoderMode::DisplayPort || !c.has_ddc) [[unlikely]] return DisplayEngineStatus::BadArgument;
  bool ok = false;
  AuxFailure failure = AuxFailure::None;
  {
    kernel::ScopedMutex channel(channel_mutex_[connector]);
    AmdPolarisAuxChannel aux(*tables, time_, c.ddc_line, c.has_hpd ? c.hpd : amd_atom::kAuxNoHpdId);
    ok = write.empty() ? aux.dpcd_read(address, read) : aux.dpcd_write(address, write);
    failure = aux.last_failure();
  }
  {
    kernel::ScopedMutex guard(mutex_);
    aux_failure_ = failure;
  }
  if (failure == AuxFailure::BadArgument) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return ok ? DisplayEngineStatus::Done : DisplayEngineStatus::Failed;
}

DisplayEngineStatus AmdPolarisDisplayEngine::read_dpcd(uint32_t connector, uint32_t address, ByteView out) {
  if (out.empty()) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return dpcd_access(connector, address, out, ConstByteView());
}

DisplayEngineStatus AmdPolarisDisplayEngine::write_dpcd(uint32_t connector, uint32_t address, ConstByteView data) {
  if (data.empty()) [[unlikely]] return DisplayEngineStatus::BadArgument;
  return dpcd_access(connector, address, ByteView(), data);
}

}  // namespace hardware::amd_polaris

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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Connectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_r300 {

namespace ar = hardware::amd_radeon;
namespace aa = hardware::amd_atom;
namespace d = hardware::amd_radeon::atom::def;

namespace {

constexpr uint8_t kNone = DetectConnector::kNone;
constexpr uint8_t kLegacyPrimaryDac = 0, kLegacyTvDac = 1;   // the two DACs of the legacy engine (load detection, the conflict)

uint32_t lowest_bit(uint32_t bits) { return bits & (0u - bits); }

bool is_tv(DetectKind kind) { return detect_kind_is_tv(kind); }

// The ATOM connector of a detection kind (the encoder mode choice of RadeonKmsCore 12.10).
ar::AtomConnector atom_connector_of(DetectKind kind) {
  switch (kind) {
    case DetectKind::Vga: return ar::AtomConnector::Vga;
    case DetectKind::DviA: return ar::AtomConnector::DviA;
    case DetectKind::DviI: return ar::AtomConnector::DviI;
    case DetectKind::DviD: return ar::AtomConnector::DviD;
    case DetectKind::HdmiA: return ar::AtomConnector::HdmiA;
    case DetectKind::HdmiB: return ar::AtomConnector::HdmiB;
    case DetectKind::Lvds: return ar::AtomConnector::Lvds;
    case DetectKind::Svideo: return ar::AtomConnector::SVideo;
    case DetectKind::Composite: return ar::AtomConnector::Composite;
    case DetectKind::Component: return ar::AtomConnector::Component;
    case DetectKind::NinePinDin: return ar::AtomConnector::NinePinDin;
  }
  return ar::AtomConnector::Vga;
}

[[nodiscard]] bool kind_of_combios(ar::ConnectorKind kind, DetectKind* out) {
  switch (kind) {
    case ar::ConnectorKind::Vga: *out = DetectKind::Vga; return true;
    case ar::ConnectorKind::DviI: *out = DetectKind::DviI; return true;
    case ar::ConnectorKind::DviD: *out = DetectKind::DviD; return true;
    case ar::ConnectorKind::Lvds: *out = DetectKind::Lvds; return true;
    case ar::ConnectorKind::SVideo: *out = DetectKind::Svideo; return true;
    case ar::ConnectorKind::Composite: *out = DetectKind::Composite; return true;
    case ar::ConnectorKind::None: return false;
  }
  return false;
}

// DisplayPort and eDP do not exist on these chips (R300.md 12): such a path is skipped.
[[nodiscard]] bool kind_of_atom(aa::AtomConnectorType type, DetectKind* out) {
  switch (type) {
    case aa::AtomConnectorType::DviI: *out = DetectKind::DviI; return true;
    case aa::AtomConnectorType::DviD: *out = DetectKind::DviD; return true;
    case aa::AtomConnectorType::Vga: *out = DetectKind::Vga; return true;
    case aa::AtomConnectorType::Composite: *out = DetectKind::Composite; return true;
    case aa::AtomConnectorType::Svideo: *out = DetectKind::Svideo; return true;
    case aa::AtomConnectorType::Din9: *out = DetectKind::NinePinDin; return true;
    case aa::AtomConnectorType::HdmiA: *out = DetectKind::HdmiA; return true;
    case aa::AtomConnectorType::HdmiB: *out = DetectKind::HdmiB; return true;
    case aa::AtomConnectorType::Lvds: *out = DetectKind::Lvds; return true;
    case aa::AtomConnectorType::DviA: *out = DetectKind::DviA; return true;
    case aa::AtomConnectorType::DisplayPort:
    case aa::AtomConnectorType::Edp:
    case aa::AtomConnectorType::Unknown: return false;
  }
  return false;
}

bool dac_encoder(uint8_t id) {
  return id == d::kEncoderObjectIdInternalDac1 || id == d::kEncoderObjectIdInternalDac2 || id == d::kEncoderObjectIdInternalKldscpDac1 ||
         id == d::kEncoderObjectIdInternalKldscpDac2;
}

// The halves of a connector's devices: the TV devices for a TV connector, the CRTs otherwise.
void split_devices(DetectKind kind, uint32_t devices, ScreenConnector* c) {
  c->analog_devices = devices & (is_tv(kind) ? kTvDevices : (kAnalogDevices & ~kTvDevices));
  c->digital_devices = is_tv(kind) ? 0 : devices & kDigitalDevices;
}

// The legacy encoders of the two halves (the lowest device bit of each that has one).
void legacy_outputs(ScreenConnector* c) {
  for (uint32_t bits = c->analog_devices; bits != 0 && !c->legacy_analog_valid; bits &= bits - 1)
    c->legacy_analog_valid = legacy_output_for_device(lowest_bit(bits), &c->legacy_analog);
  for (uint32_t bits = c->digital_devices; bits != 0 && !c->legacy_digital_valid; bits &= bits - 1)
    c->legacy_digital_valid = legacy_output_for_device(lowest_bit(bits), &c->legacy_digital);
  if (c->legacy_analog_valid) {
    c->detect.analog_encoder = c->legacy_analog == LegacyOutput::PrimaryDac ? kLegacyPrimaryDac : kLegacyTvDac;
  }
  c->detect.tmds_encoder = c->legacy_digital_valid &&
                           (c->legacy_digital == LegacyOutput::InternalTmds || c->legacy_digital == LegacyOutput::ExternalTmds);
}

// A DDC line the driver makes a bus for: bit-banged (no hardware method with hardware I2C off, RadeonKmsCore.md 12.11).
[[nodiscard]] bool usable_line(const AmdR300Chip& chip, const ar::RadeonI2cLines& lines) {
  if (!lines.valid) [[unlikely]] return false;
  bool exists = false;
  const ar::I2cMethod method = ar::choose_i2c_method(chip.radeon(), lines, false, &exists);
  return exists && method == ar::I2cMethod::BitBang;
}

void set_ddc(const AmdR300Chip& chip, const ar::RadeonI2cLines& lines, ScreenConnector* c) {
  if (!usable_line(chip, lines)) return;
  c->ddc = lines;
  c->detect.ddc = lines.id;
}

void set_panel(uint32_t width, uint32_t height, ScreenConnector* c) {
  if (c->detect.kind != DetectKind::Lvds) return;
  c->detect.native_width = static_cast<uint16_t>(width > 0xFFFFu ? 0xFFFFu : width);
  c->detect.native_height = static_cast<uint16_t>(height > 0xFFFFu ? 0xFFFFu : height);
}

// An AVIVO connector: the digital encoder of DFP devices is a TMDS-capable one (HDMI audio, 12.10).
void avivo_finish(ScreenConnector* c) {
  if (c->analog_encoder != 0) c->detect.analog_encoder = c->analog_encoder;
  c->detect.tmds_encoder = c->digital_encoder != 0 && (c->digital_devices & ~(ar::device::kLcd1 | ar::device::kLcd2)) != 0;
}

// Whether a built connector can be driven: an encoder for at least one half, in the chip's display engine.
bool drivable(const AmdR300Chip& chip, const ScreenConnector& c) {
  if (chip.avivo()) return c.analog_encoder != 0 || c.digital_encoder != 0;
  return c.legacy_analog_valid || c.legacy_digital_valid;
}

// The legacy HPD pins (12.3: FP_GEN_CNTL for DFP1, FP2_GEN_CNTL for DFP2).
uint8_t legacy_hpd(uint32_t digital_devices) {
  if (digital_devices & ar::device::kDfp1) return 0;
  if (digital_devices & ar::device::kDfp2) return 1;
  return kNone;
}

// The AVIVO pins these chips have: HPD1 and HPD2 (12.3); ATOM numbers them from 1.
uint8_t avivo_hpd(uint8_t atom_pin) { return atom_pin == 1 || atom_pin == 2 ? static_cast<uint8_t>(atom_pin - 1) : kNone; }

}  // namespace

const char* connector_source_name(ConnectorSource source) {
  switch (source) {
    case ConnectorSource::None: return "none";
    case ConnectorSource::Combios: return "COMBIOS connector table";
    case ConnectorSource::ObjectTable: return "ATOM object table";
    case ConnectorSource::SupportedDevices: return "ATOM SupportedDevicesInfo";
  }
  return "?";
}

aa::AtomI2cFixup atom_i2c_fixup(const AmdR300Chip& chip) {
  return chip.group() == Group::R400 ? aa::AtomI2cFixup::R4xx : aa::AtomI2cFixup::None;
}

ar::RadeonI2cLines i2c_lines_of_atom(const aa::AtomI2cLine& line) {
  ar::RadeonI2cLines l;
  if (line.clk_mask_reg == 0) [[unlikely]] return l;
  l.valid = true;
  l.hw_capable = line.hw_capable;
  l.mm_i2c = line.mm_engine;
  l.id = line.id;
  l.mask_clk_reg = uint32_t{line.clk_mask_reg} * 4, l.mask_data_reg = uint32_t{line.data_mask_reg} * 4;
  l.a_clk_reg = uint32_t{line.clk_a_reg} * 4, l.a_data_reg = uint32_t{line.data_a_reg} * 4;
  l.en_clk_reg = uint32_t{line.clk_en_reg} * 4, l.en_data_reg = uint32_t{line.data_en_reg} * 4;
  l.y_clk_reg = uint32_t{line.clk_y_reg} * 4, l.y_data_reg = uint32_t{line.data_y_reg} * 4;
  const auto mask = [](uint8_t shift) { return shift < 32 ? 1u << shift : 0u; };
  l.mask_clk = mask(line.clk_mask_shift), l.mask_data = mask(line.data_mask_shift);
  l.a_clk = mask(line.clk_a_shift), l.a_data = mask(line.data_a_shift);
  l.en_clk = mask(line.clk_en_shift), l.en_data = mask(line.data_en_shift);
  l.y_clk = mask(line.clk_y_shift), l.y_data = mask(line.data_y_shift);
  return l;
}

ConnectorType monitor_connector_type(DetectKind kind) {
  switch (kind) {
    case DetectKind::Vga:
    case DetectKind::DviA: return ConnectorType::Vga;
    case DetectKind::DviI:
    case DetectKind::DviD: return ConnectorType::Dvi;
    case DetectKind::HdmiA:
    case DetectKind::HdmiB: return ConnectorType::Hdmi;
    case DetectKind::Lvds: return ConnectorType::Internal;
    case DetectKind::Svideo:
    case DetectKind::Composite:
    case DetectKind::NinePinDin: return ConnectorType::Composite;
    case DetectKind::Component: return ConnectorType::Component;
  }
  return ConnectorType::Unknown;
}

bool build_combios_connectors(const AmdR300Chip& chip, const ar::CombiosConnectors& table, uint32_t native_width, uint32_t native_height,
                              ScreenConnectors* out) {
  *out = ScreenConnectors();
  if (chip.avivo()) [[unlikely]] return false;   // COMBIOS boards are legacy parts (R300.Combios.md 1)
  const uint32_t n = table.count < ar::CombiosConnectors::kMax ? table.count : ar::CombiosConnectors::kMax;
  for (uint32_t i = 0; i < n; ++i) {
    const ar::CombiosConnector& item = table.items[i];
    ScreenConnector c;
    if (!kind_of_combios(item.kind, &c.detect.kind)) {
      ++out->skipped;
      continue;
    }
    split_devices(c.detect.kind, item.devices, &c);
    legacy_outputs(&c);
    if (!drivable(chip, c) || out->count == ScreenConnectors::kMax) [[unlikely]] {
      ++out->skipped;
      continue;
    }
    c.detect.hpd = item.hpd == ar::HpdPin::Hpd1 ? 0 : (item.hpd == ar::HpdPin::Hpd2 ? 1 : kNone);
    if (item.ddc.kind == ar::CombiosI2cBus::Kind::Gpio) {
      set_ddc(chip, ar::i2c_lines_of(item.ddc, ar::legacy_hw_capable(chip.radeon(), item.ddc.mask_reg)), &c);
    }
    // The MM engine's bus needs hardware I2C, which is off: no DDC for such a connector (RadeonKmsCore.md 12.11).
    c.atom_connector = atom_connector_of(c.detect.kind);
    set_panel(native_width, native_height, &c);
    out->items[out->count++] = c;
  }
  mark_shared_ddc(out);
  return out->count != 0;
}

bool build_atom_path_connectors(const AmdR300Chip& chip, const aa::AmdAtomImage& image, const aa::AtomDisplayPaths& paths,
                                uint32_t native_width, uint32_t native_height, ScreenConnectors* out) {
  *out = ScreenConnectors();
  uint16_t objects[ScreenConnectors::kMax] = {};
  const aa::AtomI2cFixup fixup = atom_i2c_fixup(chip);
  const uint32_t n = paths.count < aa::kMaxDisplayPaths ? paths.count : aa::kMaxDisplayPaths;
  for (uint32_t p = 0; p < n; ++p) {
    const aa::AtomDisplayPath& path = paths.paths[p];
    DetectKind kind;
    if (!kind_of_atom(path.connector_type, &kind)) {
      ++out->skipped;
      continue;
    }
    // Paths of the same connector object are one connector (a DVI-I's CRT and DFP paths).
    uint32_t index = out->count;
    for (uint32_t i = 0; i < out->count; ++i) {
      if (objects[i] == path.connector_object) index = i;
    }
    if (index == ScreenConnectors::kMax) [[unlikely]] {
      ++out->skipped;
      continue;
    }
    ScreenConnector c = index < out->count ? out->items[index] : ScreenConnector();
    if (index == out->count) {
      c.detect.kind = kind;
      c.atom_connector = atom_connector_of(kind);
      c.connector_object_id = static_cast<uint8_t>(path.connector_object & 0xFFu);
    }
    uint32_t analog = 0, digital = 0;
    ScreenConnector halves;
    split_devices(c.detect.kind, path.device_tag, &halves);
    analog = halves.analog_devices, digital = halves.digital_devices;
    c.analog_devices |= analog;
    c.digital_devices |= digital;
    for (uint32_t e = 0; e < path.encoder_count && e < aa::kMaxPathObjects; ++e) {
      const uint8_t id = static_cast<uint8_t>(path.encoders[e].object & 0xFFu);
      if (analog != 0 && c.analog_encoder == 0) c.analog_encoder = id;
      if (digital != 0 && c.digital_encoder == 0) c.digital_encoder = id;
    }
    // 12.2 step 6 / 12.3: the connector's DDC line.
    aa::AtomI2cLine line;
    if (path.has_ddc && c.detect.ddc == kNone && aa::find_i2c_line(image, path.ddc_line, fixup, &line) == aa::AtomError::None) {
      set_ddc(chip, i2c_lines_of_atom(line), &c);
    }
    // 12.4: the HPD pin through GPIO_Pin_LUT (AVIVO parts); the legacy pins follow the DFP devices.
    if (c.detect.hpd == kNone) {
      if (chip.avivo()) {
        uint8_t pin = 0;
        if (path.has_hpd && aa::hpd_pin_of(image, path.hpd_gpio_id, kAvivoGpioHpdDword, &pin) == aa::AtomError::None) c.detect.hpd = avivo_hpd(pin);
      } else {
        c.detect.hpd = legacy_hpd(c.digital_devices);
      }
    }
    // 12.2 step 5: a router in front of the line.
    for (uint32_t r = 0; r < path.router_count && r < aa::kMaxPathObjects && !c.router.valid; ++r) {
      const aa::AtomPathRouter& router = path.routers[r];
      if (!router.found || !router.has_i2c || router.position == 0xFF) continue;
      aa::AtomI2cLine router_line;
      if (aa::find_i2c_line(image, router.i2c_line, fixup, &router_line) != aa::AtomError::None) [[unlikely]] continue;
      const ar::RadeonI2cLines lines = i2c_lines_of_atom(router_line);
      if (!usable_line(chip, lines)) [[unlikely]] continue;
      c.router.valid = true;
      c.router.address = router.i2c_address;
      c.router.ddc_valid = router.has_ddc_mux, c.router.ddc_mux_pins = router.ddc_mux_pin, c.router.ddc_mux_state = router.ddc_mux_state;
      c.router.cd_valid = router.has_cd_mux, c.router.cd_mux_pins = router.cd_mux_pin, c.router.cd_mux_state = router.cd_mux_state;
      c.router_lines = lines;
    }
    if (chip.avivo()) {
      avivo_finish(&c);
    } else {
      c.legacy_analog_valid = c.legacy_digital_valid = false;
      legacy_outputs(&c);
    }
    set_panel(native_width, native_height, &c);
    if (index == out->count) {
      objects[out->count] = path.connector_object;
      out->items[out->count++] = c;
    } else {
      out->items[index] = c;
    }
  }
  // A connector with no encoder of this chip cannot be driven.
  uint32_t kept = 0;
  for (uint32_t i = 0; i < out->count; ++i) {
    if (drivable(chip, out->items[i])) {
      out->items[kept++] = out->items[i];
    } else {
      ++out->skipped;
    }
  }
  out->count = kept;
  mark_shared_ddc(out);
  return out->count != 0;
}

bool build_atom_device_connectors(const AmdR300Chip& chip, const aa::AmdAtomImage& image, const aa::AtomBoardConnectors& board,
                                  uint32_t native_width, uint32_t native_height, ScreenConnectors* out) {
  *out = ScreenConnectors();
  const aa::AtomI2cFixup fixup = atom_i2c_fixup(chip);
  const uint32_t n = board.count < aa::kMaxBoardDevices ? board.count : aa::kMaxBoardDevices;
  for (uint32_t i = 0; i < n; ++i) {
    const aa::AtomBoardConnector& item = board.connectors[i];
    ScreenConnector c;
    if (!kind_of_atom(item.type, &c.detect.kind)) {
      ++out->skipped;
      continue;
    }
    c.atom_connector = atom_connector_of(c.detect.kind);
    c.connector_object_id = static_cast<uint8_t>(item.connector_object & 0xFFu);
    split_devices(c.detect.kind, item.devices, &c);
    // 12.2.1 step 7 gives one encoder per device: DACs drive the analogue half; on a connector with one half, every encoder is its own.
    for (uint32_t e = 0; e < item.encoder_count && e < aa::kMaxBoardDevices; ++e) {
      const uint8_t id = static_cast<uint8_t>(item.encoders[e] & 0xFFu);
      const bool analog = c.digital_devices == 0 || (c.analog_devices != 0 && dac_encoder(id));
      uint8_t& slot = analog ? c.analog_encoder : c.digital_encoder;
      if (slot == 0) slot = id;
    }
    if (chip.avivo()) {
      avivo_finish(&c);
      c.detect.hpd = avivo_hpd(item.hpd_pin);
    } else {
      legacy_outputs(&c);
      c.detect.hpd = legacy_hpd(c.digital_devices);
    }
    if (!drivable(chip, c) || out->count == ScreenConnectors::kMax) [[unlikely]] {
      ++out->skipped;
      continue;
    }
    aa::AtomI2cLine line;
    if (item.has_ddc && aa::find_i2c_line(image, item.ddc_line, fixup, &line) == aa::AtomError::None) set_ddc(chip, i2c_lines_of_atom(line), &c);
    set_panel(native_width, native_height, &c);
    out->items[out->count++] = c;
  }
  mark_shared_ddc(out);
  return out->count != 0;
}

void mark_shared_ddc(ScreenConnectors* connectors) {
  for (uint32_t i = 0; i < connectors->count; ++i) {
    ScreenConnector& a = connectors->items[i];
    for (uint32_t j = i + 1; j < connectors->count; ++j) {
      ScreenConnector& b = connectors->items[j];
      if (a.detect.ddc != kNone && a.detect.ddc == b.detect.ddc) a.detect.shared_ddc = b.detect.shared_ddc = true;
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AmdR300DdcBuses::AmdR300DdcBuses(ar::AmdRadeonI2cDevice& device, const ScreenConnectors& connectors) {
  for (uint32_t i = 0; i < connectors.count && i < ScreenConnectors::kMax; ++i) {
    const ScreenConnector& c = connectors.items[i];
    if (c.detect.ddc != kNone) buses_[i].emplace(device, c.ddc);
    if (c.router.valid) {
      routers_[i].emplace(device, c.router_lines);
      router_[i] = c.router;
    }
  }
}

II2cBus* AmdR300DdcBuses::select(uint32_t index) {
  if (index >= ScreenConnectors::kMax || !buses_[index].has_value()) [[unlikely]] return nullptr;
  // RadeonKmsCore.md 12.11: the router's DDC path switched to this connector before the line is used.
  if (routers_[index].has_value() && router_[index].ddc_valid) {
    if (!ar::ddc_router_select(routers_[index].value(), router_[index], false)) [[unlikely]] {
      ++router_failures_;
      return nullptr;
    }
  }
  return &buses_[index].value();
}

bool AmdR300DdcBuses::select_clock_data(uint32_t index) {
  if (index >= ScreenConnectors::kMax) [[unlikely]] return false;
  if (!routers_[index].has_value() || !router_[index].cd_valid) return true;   // no clock/data mux in front of this connector
  if (!ar::ddc_router_select(routers_[index].value(), router_[index], true)) [[unlikely]] {
    ++router_failures_;
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AmdR300DetectHardware::AmdR300DetectHardware(AmdR300Irq& irq, ar::AmdRadeonRegisterAccess& radeon, bool atom, const ScreenConnectors& connectors,
                                             IAmdR300DdcBuses& buses, IAmdR300LoadDetect& load, allocators::IAllocator& allocator,
                                             driver::ITimeSource& time)
    : irq_(irq), scratch_(radeon, atom), connectors_(connectors), buses_(buses), load_(load), allocator_(allocator), time_(time) {}

bool AmdR300DetectHardware::hpd_sense(uint8_t pin) {
  bool connected = false;
  return irq_.hpd_sense(pin, &connected) && connected;
}

bool AmdR300DetectHardware::ddc_probe(uint32_t connector) {
  II2cBus* bus = buses_.select(connector);
  if (bus == nullptr) [[unlikely]] return false;
  uint8_t offset = 0;
  uint8_t header[8] = {};
  II2cBus::Message messages[2];
  messages[0].address = kEdidAddress, messages[0].read = false, messages[0].data = ByteView(&offset, 1);
  messages[1].address = kEdidAddress, messages[1].read = true, messages[1].data = ByteView(header, sizeof(header));
  return bus->transfer(ArrayView<II2cBus::Message>(messages, 2));
}

uint32_t AmdR300DetectHardware::read_edid(uint32_t connector, ByteView out) {
  II2cBus* bus = buses_.select(connector);
  if (bus == nullptr) [[unlikely]] return 0;
  ByteBuffer edid(allocator_);
  if (!i2c_edid::read(*bus, &edid)) {
    // Block 0 never checked. The raw block still goes to the detection rules, which tell an all-zero block (the floating RS690/RS740
    // bus, RadeonKmsCore.Platform.md 5) from a broken one; nothing answering is a normal outcome of a probe.
    if (out.size() < i2c_edid::kBlockBytes) [[unlikely]] return 0;
    uint8_t offset = 0;
    II2cBus::Message messages[2];
    messages[0].address = kEdidAddress, messages[0].read = false, messages[0].data = ByteView(&offset, 1);
    messages[1].address = kEdidAddress, messages[1].read = true, messages[1].data = out.first(i2c_edid::kBlockBytes);
    return bus->transfer(ArrayView<II2cBus::Message>(messages, 2)) ? i2c_edid::kBlockBytes : 0;
  }
  const uint64_t n = edid.size() < out.size() ? edid.size() : out.size();
  if (!out.first(n).copy_from(edid.view().first(n))) [[unlikely]] return 0;
  return static_cast<uint32_t>(n);
}

DetectStatus AmdR300DetectHardware::load_detect(uint32_t connector, uint8_t) {
  if (connector >= connectors_.count) [[unlikely]] return DetectStatus::Unknown;
  return load_.load_detect(connectors_.items[connector]);
}

void AmdR300DetectHardware::schedule_reprobe(uint32_t delay_ms) {
  const uint64_t at = time_.now_us() + uint64_t{delay_ms} * 1000u;
  reprobe_at_us_ = at == 0 ? 1 : at;
}

bool AmdR300DetectHardware::take_reprobe() {
  if (reprobe_at_us_ == 0 || time_.now_us() < reprobe_at_us_) return false;
  reprobe_at_us_ = 0;
  return true;
}

void AmdR300DetectHardware::report_status(uint32_t connector, DetectStatus status, bool digital) {
  if (connector >= connectors_.count) [[unlikely]] return;
  const ScreenConnector& c = connectors_.items[connector];
  const uint32_t devices = digital ? c.digital_devices : c.analog_devices;
  if (devices == 0) return;
  const ar::TvKind tv = c.detect.kind == DetectKind::Composite ? ar::TvKind::Composite : ar::TvKind::SVideo;
  scratch_.set_connected(devices, status == DetectStatus::Connected, tv);
}

}  // namespace hardware::amd_r300

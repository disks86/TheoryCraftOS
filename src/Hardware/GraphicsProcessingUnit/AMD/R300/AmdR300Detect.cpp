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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Detect.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonConnector.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r300 {

namespace ar = hardware::amd_radeon;

namespace {

constexpr ar::ConnectorKind kKinds[] = {
    ar::ConnectorKind::Vga,   ar::ConnectorKind::DviA,   ar::ConnectorKind::DviI,      ar::ConnectorKind::DviD,
    ar::ConnectorKind::HdmiA, ar::ConnectorKind::HdmiB,  ar::ConnectorKind::Lvds,      ar::ConnectorKind::Svideo,
    ar::ConnectorKind::Composite, ar::ConnectorKind::Component, ar::ConnectorKind::NinePinDin,
};
constexpr const char* kKindNames[] = {"VGA", "DVI-A", "DVI-I", "DVI-D", "HDMI-A", "HDMI-B", "LVDS", "S-video", "Composite", "Component",
                                      "9-pin DIN"};
static_assert(sizeof(kKinds) / sizeof(kKinds[0]) == static_cast<uint32_t>(DetectKind::NinePinDin) + 1);
static_assert(sizeof(kKindNames) / sizeof(kKindNames[0]) == static_cast<uint32_t>(DetectKind::NinePinDin) + 1);

ar::ConnectorKind radeon_kind(DetectKind kind) { return kKinds[static_cast<uint32_t>(kind)]; }

DetectStatus status_of(ar::ConnectorStatus status) {
  switch (status) {
    case ar::ConnectorStatus::Connected: return DetectStatus::Connected;
    case ar::ConnectorStatus::Disconnected: return DetectStatus::Disconnected;
    case ar::ConnectorStatus::Unknown: return DetectStatus::Unknown;
  }
  return DetectStatus::Unknown;
}
ar::ConnectorStatus radeon_status(DetectStatus status) {
  switch (status) {
    case DetectStatus::Connected: return ar::ConnectorStatus::Connected;
    case DetectStatus::Disconnected: return ar::ConnectorStatus::Disconnected;
    case DetectStatus::Unknown: return ar::ConnectorStatus::Unknown;
  }
  return ar::ConnectorStatus::Unknown;
}

}  // namespace

const char* detect_kind_name(DetectKind kind) {
  const uint32_t i = static_cast<uint32_t>(kind);
  return i < sizeof(kKindNames) / sizeof(kKindNames[0]) ? kKindNames[i] : "?";
}
bool detect_kind_is_tv(DetectKind kind) { return ar::connector_is_tv(radeon_kind(kind)); }
const char* detect_status_name(DetectStatus status) { return ar::connector_status_name(radeon_status(status)); }

// The hardware steps of RadeonKmsCore's probe interface, passed on to the unit's. The DisplayPort steps are never reached: no DisplayPort
// or eDP connector is ever added (DetectKind has none), and AmdRadeonConnectors calls them only for those kinds.
struct AmdR300Detection::Impl final : public ar::IAmdRadeonConnectorProbe {
  Impl(allocators::IAllocator& allocator, const AmdR300Chip& chip, IAmdR300DetectHardware& hardware)
      : hardware_(hardware), bios_edid_(allocator), chip_(chip.radeon()) {}

  bool hpd_sense(uint8_t pin) override { return hardware_.hpd_sense(pin); }
  bool ddc_probe(uint32_t connector, bool aux) override { return !aux && hardware_.ddc_probe(connector); }
  uint32_t read_edid(uint32_t connector, ar::EdidBus bus, ByteView out) override {
    return bus == ar::EdidBus::Ddc ? hardware_.read_edid(connector, out) : 0;
  }
  ar::ConnectorStatus load_detect(uint32_t connector, uint8_t encoder) override {
    return radeon_status(hardware_.load_detect(connector, encoder));
  }
  bool read_dpcd(uint32_t) override { return false; }
  ar::DpSinkType dp_sink_type(uint32_t) override { return ar::DpSinkType::None; }
  void edp_panel_power(uint32_t, bool) override {}
  void bridge_ddc_setup(uint32_t) override {}
  void schedule_reprobe(uint32_t delay_ms) override { hardware_.schedule_reprobe(delay_ms); }
  void report_status(uint32_t connector, ar::ConnectorStatus status, bool digital) override {
    hardware_.report_status(connector, status_of(status), digital);
  }

  IAmdR300DetectHardware& hardware_;
  ByteBuffer bios_edid_;
  ar::AmdRadeonChip chip_;
  Optional<ar::AmdRadeonConnectors> connectors_;
  bool load_detect_[kMaxConnectors] = {};
};

AmdR300Detection::AmdR300Detection(allocators::IAllocator& allocator, const AmdR300Chip& chip, bool atom, ConstByteView bios_edid,
                                   IAmdR300DetectHardware& hardware) {
  impl_ = UniquePointer<Impl>::make(allocator, allocator, chip, hardware);
  if (!impl_) [[unlikely]] return;
  if (!impl_->bios_edid_.append(bios_edid)) [[unlikely]] {
    impl_ = UniquePointer<Impl>();
    return;
  }
  ar::ConnectorPlatform platform;
  platform.atom = atom;
  platform.px_runtime_pm = false;   // these chips are never the discrete half of a PowerXpress pair
  platform.deep_color = false;      // radeon's deep_color option is off by default
  platform.bios_edid = impl_->bios_edid_.view();
  impl_->connectors_.emplace(impl_->chip_, platform, *impl_);
}

AmdR300Detection::~AmdR300Detection() = default;

bool AmdR300Detection::add(const DetectConnector& c) {
  if (!impl_) [[unlikely]] return false;
  ar::ConnectorDescription d;
  d.kind = radeon_kind(c.kind);
  d.hpd = c.hpd;
  d.ddc = c.ddc;
  d.analog_encoder = c.analog_encoder;
  d.tmds_encoder = c.tmds_encoder;
  d.native_width = c.native_width;
  d.native_height = c.native_height;
  d.load_detect = ar::connector_default_load_detect(impl_->chip_, d.kind);
  d.shared_ddc = c.shared_ddc;
  uint32_t index = 0;
  if (impl_->connectors_.value().add(d, &index) != ar::ConnectorError::Ok) [[unlikely]] return false;
  if (index < kMaxConnectors) impl_->load_detect_[index] = d.load_detect;
  return true;
}

uint32_t AmdR300Detection::count() const { return impl_ ? impl_->connectors_.value().count() : 0; }

DetectStatus AmdR300Detection::detect(uint32_t index, bool force) {
  if (!impl_ || index >= count()) [[unlikely]] return DetectStatus::Unknown;
  return status_of(impl_->connectors_.value().detect(index, force));
}

DetectStatus AmdR300Detection::status(uint32_t index) const {
  if (!impl_ || index >= count()) [[unlikely]] return DetectStatus::Unknown;
  return status_of(impl_->connectors_.value().status(index));
}

bool AmdR300Detection::use_digital(uint32_t index) const { return impl_ && index < count() && impl_->connectors_.value().use_digital(index); }

DetectSink AmdR300Detection::sink(uint32_t index) const {
  DetectSink s;
  if (!impl_ || index >= count()) [[unlikely]] return s;
  const ar::ConnectorSink c = impl_->connectors_.value().sink(index);
  s.present = c.present, s.digital = c.digital, s.hdmi = c.hdmi, s.audio = c.audio, s.deep_color_30 = c.deep_color_30;
  s.bpc = c.bpc, s.max_tmds_khz = c.max_tmds_khz;
  return s;
}

bool AmdR300Detection::audio_sink(uint32_t index) const { return impl_ && index < count() && impl_->connectors_.value().audio_sink(index); }
bool AmdR300Detection::ddc_ignored(uint32_t index) const { return impl_ && index < count() && impl_->connectors_.value().ddc_ignored(index); }
bool AmdR300Detection::detected_by_load(uint32_t index) const {
  return impl_ && index < count() && impl_->connectors_.value().detected_by_load(index);
}
bool AmdR300Detection::load_detect_enabled(uint32_t index) const {
  // The default the connector was added with (Platform 5); AmdRadeonConnectors keeps it in the description.
  return impl_ && index < count() && index < kMaxConnectors && impl_->load_detect_[index];
}
uint32_t AmdR300Detection::monitor_bpc(uint32_t index, uint32_t clock_khz) const {
  return impl_ && index < count() ? impl_->connectors_.value().monitor_bpc(index, clock_khz) : 8;
}

}  // namespace hardware::amd_r300

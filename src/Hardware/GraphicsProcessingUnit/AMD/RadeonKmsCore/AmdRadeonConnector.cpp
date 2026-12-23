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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonConnector.hpp"

namespace hardware::amd_radeon {

namespace {

constexpr uint32_t kEdidBlock = 128;
constexpr uint8_t kEdidHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
constexpr uint32_t kHeaderFixupScore = 6;     // the DRM core accepts a header with 6 of its 8 bytes right
constexpr uint8_t kCtaExtension = 0x02;
constexpr uint8_t kCtaBasicAudio = 0x40;
constexpr uint8_t kTagAudio = 1, kTagVendor = 3, kTagExtended = 7;
constexpr uint8_t kExtendedHfScdb = 0x79;
constexpr uint32_t kOuiHdmi = 0x000c03, kOuiHdmiForum = 0xc45dd8;
constexpr uint8_t kDc30 = 0x10, kDc36 = 0x20, kDc48 = 0x40;   // HDMI VSDB byte 6
constexpr uint32_t kHdmi14MaxTmds = 340000;
constexpr uint16_t kPanelMinWidth = 320, kPanelMinHeight = 240;

// EDID 1.4 digital input colour depth (byte 20 bits 6:4).
constexpr uint8_t kDepthBpc[8] = {0, 6, 8, 10, 12, 14, 16, 0};

bool block_checksum_ok(ConstByteView block) {
  uint8_t sum = 0;
  for (uint8_t b : block) sum = static_cast<uint8_t>(sum + b);
  return sum == 0;
}

// One CTA data block (header byte at db[0]).
void parse_cta_data_block(ConstByteView db, ConnectorSink& out) {
  const uint8_t tag = db[0] >> 5;
  const uint32_t len = db[0] & 0x1f;
  if (tag == kTagAudio) {
    out.audio = true;
    return;
  }
  if (tag == kTagVendor && len >= 3) {
    const uint32_t oui = uint32_t{db[1]} | uint32_t{db[2]} << 8 | uint32_t{db[3]} << 16;
    if (oui == kOuiHdmi && len >= 5) {
      out.hdmi = true;
      if (len >= 7) out.max_tmds_khz = uint32_t{db[7]} * 5000;
      // Deep colour: HDMI means at least 8 bits; the DC flags raise it.
      out.bpc = 8;
      if (len >= 6) {
        const uint8_t flags = db[6];
        uint8_t dc = 0;
        if (flags & kDc30) dc = 10, out.deep_color_30 = true;
        if (flags & kDc36) dc = 12;
        if (flags & kDc48) dc = 16;
        if (dc != 0) out.bpc = dc;
      }
      return;
    }
    if (oui == kOuiHdmiForum && len >= 7) {
      const uint32_t tmds = uint32_t{db[5]} * 5000;
      if (tmds > kHdmi14MaxTmds) out.max_tmds_khz = tmds;
    }
    return;
  }
  if (tag == kTagExtended && len >= 7 && db[1] == kExtendedHfScdb) {
    const uint32_t tmds = uint32_t{db[5]} * 5000;
    if (tmds > kHdmi14MaxTmds) out.max_tmds_khz = tmds;
  }
}

void parse_cta_extension(ConstByteView ext, ConnectorSink& out) {
  if (ext[3] & kCtaBasicAudio) out.audio = true;
  if (ext[1] < 3) return;   // data blocks start with CTA revision 3
  const uint32_t end = ext[2];
  if (end < 4 || end >= kEdidBlock) return;   // no data blocks (0) or an offset outside the block
  uint32_t at = 4;
  while (at < end) {
    const uint32_t len = ext[at] & 0x1f;
    if (len >= end - at) [[unlikely]] break;   // a block running past the data-block area ends the walk
    parse_cta_data_block(ext.subview(at, len + 1), out);
    at += len + 1;
  }
}

}  // namespace

const char* connector_kind_name(ConnectorKind kind) {
  switch (kind) {
    case ConnectorKind::Vga: return "VGA";
    case ConnectorKind::DviA: return "DVI-A";
    case ConnectorKind::DviI: return "DVI-I";
    case ConnectorKind::DviD: return "DVI-D";
    case ConnectorKind::HdmiA: return "HDMI-A";
    case ConnectorKind::HdmiB: return "HDMI-B";
    case ConnectorKind::Lvds: return "LVDS";
    case ConnectorKind::Edp: return "eDP";
    case ConnectorKind::DisplayPort: return "DisplayPort";
    case ConnectorKind::Svideo: return "S-video";
    case ConnectorKind::Composite: return "Composite";
    case ConnectorKind::Component: return "Component";
    case ConnectorKind::NinePinDin: return "9-pin DIN";
  }
  return "?";
}

bool connector_is_tv(ConnectorKind kind) {
  return kind == ConnectorKind::Svideo || kind == ConnectorKind::Composite || kind == ConnectorKind::Component ||
         kind == ConnectorKind::NinePinDin;
}

const char* connector_status_name(ConnectorStatus status) {
  switch (status) {
    case ConnectorStatus::Disconnected: return "disconnected";
    case ConnectorStatus::Connected: return "connected";
    case ConnectorStatus::Unknown: return "unknown";
  }
  return "?";
}

bool connector_default_load_detect(const AmdRadeonChip& chip, ConnectorKind kind) {
  if (connector_is_tv(kind)) return !chip.is(Family::RS400) && !chip.is(Family::RS480);
  return kind == ConnectorKind::Vga || kind == ConnectorKind::DviA || kind == ConnectorKind::DviI;
}

EdidRead parse_connector_edid(ConstByteView edid, ConnectorSink& out) {
  out = ConnectorSink{};
  if (edid.size() < kEdidBlock) [[unlikely]] return EdidRead::Invalid;
  const ConstByteView base = edid.first(kEdidBlock);
  bool all_zero = true;
  for (uint8_t b : base) all_zero &= b == 0;
  if (all_zero) return EdidRead::Zero;
  uint32_t score = 0;
  for (uint32_t i = 0; i < 8; ++i) score += base[i] == kEdidHeader[i];
  if (score < kHeaderFixupScore) [[unlikely]] return EdidRead::Invalid;
  if (!block_checksum_ok(base)) [[unlikely]] return EdidRead::Invalid;
  if (base[18] != 1) [[unlikely]] return EdidRead::Invalid;
  out.present = true;
  out.digital = (base[20] & 0x80) != 0;
  const uint8_t revision = base[19];
  // The DRM core reads the sink's capabilities only from digital EDIDs of revision 3 and later.
  if (revision < 3 || !out.digital) return EdidRead::Valid;
  const uint32_t blocks = edid.size() / kEdidBlock;
  const uint32_t extensions = base[126] < blocks - 1 ? base[126] : blocks - 1;
  for (uint32_t k = 1; k <= extensions; ++k) {
    const ConstByteView ext = edid.subview(k * kEdidBlock, kEdidBlock);
    if (ext[0] != kCtaExtension || !block_checksum_ok(ext)) continue;
    parse_cta_extension(ext, out);
  }
  // DFP 1.x sinks of EDID 1.3 are 8 bits per colour unless an extension said otherwise.
  if (out.bpc == 0 && revision == 3 && (base[20] & 0x01)) out.bpc = 8;
  // EDID 1.4 states the depth itself (and "undefined" clears it).
  if (revision >= 4) out.bpc = kDepthBpc[(base[20] >> 4) & 0x7];
  return EdidRead::Valid;
}

AmdRadeonConnectors::AmdRadeonConnectors(const AmdRadeonChip& chip, const ConnectorPlatform& platform, IAmdRadeonConnectorProbe& probe)
    : chip_(chip), platform_(platform), probe_(probe) {}

ConnectorError AmdRadeonConnectors::add(const ConnectorDescription& description, uint32_t* index) {
  const bool tv = connector_is_tv(description.kind);
  // A TV connector has no DDC line or HPD pin, and only DisplayPort-family connectors carry a bridge.
  const bool dp_family = description.kind == ConnectorKind::DisplayPort || description.kind == ConnectorKind::Edp ||
                         description.kind == ConnectorKind::Lvds;
  if ((tv && (description.ddc != ConnectorDescription::kNoDdc || description.hpd != ConnectorDescription::kNoHpd)) ||
      (description.bridge != DpBridge::None && !dp_family)) [[unlikely]] {
    return ConnectorError::BadDescription;
  }
  kernel::ScopedMutex guard(lock_);
  if (count_ >= kMaxConnectors) [[unlikely]] return ConnectorError::Full;
  connectors_[count_] = Connector{};
  connectors_[count_].description = description;
  if (index != nullptr) *index = count_;
  ++count_;
  return ConnectorError::Ok;
}

uint32_t AmdRadeonConnectors::count() const {
  kernel::ScopedMutex guard(lock_);
  return count_;
}

bool AmdRadeonConnectors::hpd_sense(const Connector& c) {
  // A connector without a pin never senses a sink.
  if (c.description.hpd == ConnectorDescription::kNoHpd) return false;
  return probe_.hpd_sense(c.description.hpd);
}

bool AmdRadeonConnectors::hpd_unchanged(const Connector& c) {
  // 5: the pin is trusted only from R600 on.
  if (!chip_.at_least(Family::R600) || c.description.hpd == ConnectorDescription::kNoHpd) return false;
  const ConnectorStatus pin = probe_.hpd_sense(c.description.hpd) ? ConnectorStatus::Connected : ConnectorStatus::Disconnected;
  return pin == c.status;
}

void AmdRadeonConnectors::drop_edid(Connector& c) {
  c.sink = ConnectorSink{};
  c.edid_cached = false;
}

void AmdRadeonConnectors::get_edid(uint32_t index) {
  Connector& c = connectors_[index];
  if (c.edid_cached) return;
  const ConnectorKind kind = c.description.kind;
  uint8_t buffer[kEdidBufferBytes];
  uint32_t got = 0;
  const bool dp_kind = kind == ConnectorKind::DisplayPort || kind == ConnectorKind::Edp;
  if (c.description.bridge != DpBridge::None && c.description.aux) {
    got = probe_.read_edid(index, EdidBus::Aux, ByteView(buffer, sizeof(buffer)));
  } else if (dp_kind) {
    const bool native = c.dp_sink == DpSinkType::DisplayPort || c.dp_sink == DpSinkType::Edp;
    if (native && c.description.aux) got = probe_.read_edid(index, EdidBus::Aux, ByteView(buffer, sizeof(buffer)));
    else if (has_ddc(c)) got = probe_.read_edid(index, EdidBus::Ddc, ByteView(buffer, sizeof(buffer)));
  } else if (has_ddc(c)) {
    got = probe_.read_edid(index, EdidBus::Ddc, ByteView(buffer, sizeof(buffer)));
  }
  got = got < sizeof(buffer) ? got : static_cast<uint32_t>(sizeof(buffer));
  if (got != 0) {
    const EdidRead read = parse_connector_edid(ConstByteView(buffer, got), c.sink);
    c.zero_edid_seen |= read == EdidRead::Zero;
    c.edid_cached = read == EdidRead::Valid;
    if (c.edid_cached) return;
  }
  c.sink = ConnectorSink{};
  // No EDID from the sink: the BIOS's hard-coded one, except on PowerXpress with runtime power management (reported disconnected);
  // ATOM boards have one only for panels, COMBIOS boards for any connector (KVM ports on servers).
  if (platform_.px_runtime_pm || platform_.bios_edid.size() == 0) return;
  const bool panel = kind == ConnectorKind::Lvds || kind == ConnectorKind::Edp;
  if (platform_.atom && !panel) return;
  c.edid_cached = parse_connector_edid(platform_.bios_edid, c.sink) == EdidRead::Valid;
  if (!c.edid_cached) c.sink = ConnectorSink{};
}

ConnectorStatus AmdRadeonConnectors::conflict(uint32_t index, ConnectorStatus current, bool priority) {
  const uint8_t encoder = connectors_[index].description.analog_encoder;
  if (encoder == ConnectorDescription::kNoEncoder) return current;
  for (uint32_t other = 0; other < count_; ++other) {
    if (other == index) continue;
    Connector& o = connectors_[other];
    if (o.description.analog_encoder != encoder || o.status != ConnectorStatus::Connected || o.use_digital) continue;
    if (priority) {
      o.status = ConnectorStatus::Disconnected;
      probe_.report_status(other, ConnectorStatus::Disconnected, o.use_digital);
    } else {
      current = ConnectorStatus::Disconnected;
    }
  }
  return current;
}

ConnectorStatus AmdRadeonConnectors::hardcoded_fallback(Connector& c, ConnectorStatus status, bool set_digital) const {
  if (platform_.atom || status != ConnectorStatus::Disconnected || platform_.bios_edid.size() == 0) return status;
  if (set_digital) c.use_digital = true;
  return ConnectorStatus::Connected;
}

ConnectorStatus AmdRadeonConnectors::detect_vga(uint32_t index, bool force) {
  Connector& c = connectors_[index];
  ConnectorStatus ret = ConnectorStatus::Disconnected;
  const bool answered = has_ddc(c) && probe_.ddc_probe(index, false);
  if (answered) {
    c.detected_by_load = false;
    drop_edid(c);
    get_edid(index);
    if (!c.sink.present) {
      ret = ConnectorStatus::Connected;   // something answered on DDC
    } else {
      c.use_digital = c.sink.digital;
      // A digital EDID on a line shared with a digital connector belongs to that connector.
      if (c.use_digital && c.description.shared_ddc) {
        drop_edid(c);
      } else {
        ret = ConnectorStatus::Connected;
      }
    }
  } else {
    if (!force) {
      // No destructive probe: keep a status that load detection found.
      return c.detected_by_load ? c.status : ConnectorStatus::Disconnected;
    }
    if (c.description.load_detect && c.description.analog_encoder != ConnectorDescription::kNoEncoder) {
      ret = probe_.load_detect(index, c.description.analog_encoder);
      if (ret != ConnectorStatus::Disconnected) c.detected_by_load = true;
    }
  }
  if (ret == ConnectorStatus::Connected) ret = conflict(index, ret, true);
  ret = hardcoded_fallback(c, ret, false);
  probe_.report_status(index, ret, c.use_digital);
  return ret;
}

ConnectorStatus AmdRadeonConnectors::detect_dvi(uint32_t index, bool force) {
  Connector& c = connectors_[index];
  ConnectorStatus ret = ConnectorStatus::Disconnected;
  bool broken_edid = false;
  bool load_ran = false;
  if (c.hpd_without_ddc) {
    force = true;
    c.hpd_without_ddc = false;
  }
  if (!force && hpd_unchanged(c)) return c.status;
  bool answered = false;
  if (has_ddc(c)) {
    answered = probe_.ddc_probe(index, false);
    // HPD may rise before the DDC pins make contact: try again in a second.
    if (!answered && !force && c.status != ConnectorStatus::Connected) {
      c.hpd_without_ddc = true;
      probe_.schedule_reprobe(kReprobeDelayMs);
      return ConnectorStatus::Disconnected;
    }
  }
  if (answered) {
    c.detected_by_load = false;
    drop_edid(c);
    get_edid(index);
    if (!c.sink.present) {
      if ((chip_.is(Family::RS690) || chip_.is(Family::RS740)) && c.zero_edid_seen) {
        // The floating-bus bug: all-zero EDIDs from a connector that is not there; stop using its DDC line.
        c.ddc_ignored = true;
      } else {
        ret = ConnectorStatus::Connected;
        broken_edid = true;   // digital or analogue is decided below
      }
    } else {
      c.use_digital = c.sink.digital;
      // Boards with separate digital and analogue connectors on one DDC line (often VGA and HDMI).
      if (!c.use_digital && c.description.shared_ddc) {
        drop_edid(c);
      } else {
        ret = ConnectorStatus::Connected;
      }
      // Two digital connectors on one line: HPD alone decides which one the sink is on.
      if (c.description.shared_ddc && ret == ConnectorStatus::Connected) {
        for (uint32_t other = 0; other < count_; ++other) {
          const Connector& o = connectors_[other];
          if (other == index || !o.description.shared_ddc || o.description.ddc != c.description.ddc) continue;
          if (o.description.kind == ConnectorKind::Vga) continue;
          if (!hpd_sense(c)) {
            drop_edid(c);
            ret = ConnectorStatus::Disconnected;
          }
        }
      }
    }
  }
  const ConnectorKind kind = c.description.kind;
  const bool digital_only = kind == ConnectorKind::DviD || kind == ConnectorKind::HdmiA;
  if (!(ret == ConnectorStatus::Connected && c.use_digital) && !digital_only) {
    if (!force) {
      if (c.detected_by_load) ret = c.status;
    } else {
      const uint8_t encoder = c.description.analog_encoder;
      if (c.description.load_detect && encoder != ConnectorDescription::kNoEncoder) {
        load_ran = true;
        if (!broken_edid) {
          if (ret != ConnectorStatus::Connected) {
            // An analogue monitor without DDC.
            ret = probe_.load_detect(index, encoder);
            if (ret == ConnectorStatus::Connected) c.use_digital = false;
            if (ret != ConnectorStatus::Disconnected) c.detected_by_load = true;
          }
        } else {
          // A broken EDID is digital unless load is found.
          c.use_digital = true;
          if (probe_.load_detect(index, encoder) == ConnectorStatus::Connected) c.use_digital = false;
        }
      }
      if (ret == ConnectorStatus::Connected && !c.use_digital && load_ran) ret = conflict(index, ret, true);
    }
  }
  ret = hardcoded_fallback(c, ret, true);
  probe_.report_status(index, ret, c.use_digital);
  return ret;
}

ConnectorStatus AmdRadeonConnectors::detect_panel(uint32_t index) {
  Connector& c = connectors_[index];
  ConnectorStatus ret = ConnectorStatus::Disconnected;
  if (c.description.native_width >= kPanelMinWidth && c.description.native_height >= kPanelMinHeight) ret = ConnectorStatus::Connected;
  if (platform_.px_runtime_pm) ret = ConnectorStatus::Disconnected;
  get_edid(index);
  if (c.sink.present) ret = ConnectorStatus::Connected;
  probe_.report_status(index, ret, true);
  return ret;
}

ConnectorStatus AmdRadeonConnectors::detect_dp(uint32_t index, bool force) {
  Connector& c = connectors_[index];
  if (!force && hpd_unchanged(c)) return c.status;
  ConnectorStatus ret = ConnectorStatus::Disconnected;
  drop_edid(c);
  const ConnectorKind kind = c.description.kind;
  if (kind == ConnectorKind::Edp || kind == ConnectorKind::Lvds) {
    if (c.description.native_width >= kPanelMinWidth && c.description.native_height >= kPanelMinHeight) {
      ret = ConnectorStatus::Connected;
    }
    if (platform_.px_runtime_pm) ret = ConnectorStatus::Disconnected;
    c.dp_sink = DpSinkType::DisplayPort;
    // The panel must be powered for the DPCD read.
    if (!c.edp_on) probe_.edp_panel_power(index, true);
    if (probe_.read_dpcd(index)) ret = ConnectorStatus::Connected;
    if (!c.edp_on) probe_.edp_panel_power(index, false);
  } else if (c.description.bridge != DpBridge::None) {
    // Bridges are always DisplayPort, and their DDC goes over AUX.
    c.dp_sink = DpSinkType::DisplayPort;
    (void)probe_.read_dpcd(index);
    probe_.bridge_ddc_setup(index);
    if (probe_.ddc_probe(index, true)) {
      ret = ConnectorStatus::Connected;
    } else if (c.description.load_detect && c.description.analog_encoder != ConnectorDescription::kNoEncoder) {
      ret = probe_.load_detect(index, c.description.analog_encoder);
    }
  } else {
    c.dp_sink = probe_.dp_sink_type(index);
    if (hpd_sense(c)) {
      ret = ConnectorStatus::Connected;
      if (c.dp_sink == DpSinkType::DisplayPort) (void)probe_.read_dpcd(index);
    } else if (c.dp_sink == DpSinkType::DisplayPort) {
      if (probe_.read_dpcd(index)) ret = ConnectorStatus::Connected;
    } else if (probe_.ddc_probe(index, false)) {
      // A passive (DVI or HDMI) adapter.
      ret = ConnectorStatus::Connected;
    }
  }
  probe_.report_status(index, ret, true);
  // The EDID is read for the audio decision.
  get_edid(index);
  return ret;
}

ConnectorStatus AmdRadeonConnectors::detect_tv(uint32_t index) {
  Connector& c = connectors_[index];
  if (!c.description.load_detect) return ConnectorStatus::Disconnected;
  ConnectorStatus ret = ConnectorStatus::Disconnected;
  if (c.description.analog_encoder != ConnectorDescription::kNoEncoder) ret = probe_.load_detect(index, c.description.analog_encoder);
  if (ret == ConnectorStatus::Connected) ret = conflict(index, ret, false);
  probe_.report_status(index, ret, false);
  return ret;
}

ConnectorStatus AmdRadeonConnectors::detect(uint32_t index, bool force) {
  kernel::ScopedMutex guard(lock_);
  if (index >= count_) [[unlikely]] return ConnectorStatus::Disconnected;
  Connector& c = connectors_[index];
  ConnectorStatus ret = ConnectorStatus::Disconnected;
  switch (c.description.kind) {
    case ConnectorKind::Vga:
    case ConnectorKind::DviA:
      ret = detect_vga(index, force);
      break;
    case ConnectorKind::DviI:
    case ConnectorKind::DviD:
    case ConnectorKind::HdmiA:
    case ConnectorKind::HdmiB:
      ret = detect_dvi(index, force);
      break;
    case ConnectorKind::Lvds:
      ret = c.description.bridge != DpBridge::None ? detect_dp(index, force) : detect_panel(index);
      break;
    case ConnectorKind::Edp:
    case ConnectorKind::DisplayPort:
      ret = detect_dp(index, force);
      break;
    case ConnectorKind::Svideo:
    case ConnectorKind::Composite:
    case ConnectorKind::Component:
    case ConnectorKind::NinePinDin:
      ret = detect_tv(index);
      break;
  }
  c.status = ret;
  return ret;
}

ConnectorStatus AmdRadeonConnectors::status(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < count_ ? connectors_[index].status : ConnectorStatus::Disconnected;
}

bool AmdRadeonConnectors::use_digital(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < count_ && connectors_[index].use_digital;
}

ConnectorSink AmdRadeonConnectors::sink(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < count_ ? connectors_[index].sink : ConnectorSink{};
}

DpSinkType AmdRadeonConnectors::dp_sink(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < count_ ? connectors_[index].dp_sink : DpSinkType::None;
}

PollMode AmdRadeonConnectors::poll_mode(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= count_) [[unlikely]] return PollMode::None;
  const ConnectorDescription& d = connectors_[index].description;
  if (d.hpd != ConnectorDescription::kNoHpd) return PollMode::Hpd;
  return d.ddc != ConnectorDescription::kNoDdc ? PollMode::ConnectDisconnect : PollMode::None;
}

bool AmdRadeonConnectors::ddc_ignored(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < count_ && connectors_[index].ddc_ignored;
}

bool AmdRadeonConnectors::detected_by_load(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < count_ && connectors_[index].detected_by_load;
}

bool AmdRadeonConnectors::audio_sink(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= count_) [[unlikely]] return false;
  const Connector& c = connectors_[index];
  if (c.status != ConnectorStatus::Connected || !c.sink.audio) return false;
  const ConnectorKind kind = c.description.kind;
  if (kind == ConnectorKind::DisplayPort || kind == ConnectorKind::Edp) return true;
  // DVI and HDMI: only a digital sink on a TMDS encoder.
  return c.use_digital && c.description.tmds_encoder;
}

bool AmdRadeonConnectors::audio_over_dp(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= count_) [[unlikely]] return false;
  const Connector& c = connectors_[index];
  return c.description.kind == ConnectorKind::DisplayPort && c.dp_sink == DpSinkType::DisplayPort;
}

void AmdRadeonConnectors::set_edp_powered(uint32_t index, bool on) {
  kernel::ScopedMutex guard(lock_);
  if (index >= count_) [[unlikely]] return;
  connectors_[index].edp_on = on;
}

uint32_t AmdRadeonConnectors::monitor_bpc(uint32_t index, uint32_t mode_clock_khz) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= count_) [[unlikely]] return 8;
  const Connector& c = connectors_[index];
  const ConnectorSink& s = c.sink;
  uint32_t bpc = 8;
  switch (c.description.kind) {
    case ConnectorKind::DviI:
    case ConnectorKind::HdmiB:
      if (c.use_digital && s.hdmi && s.bpc != 0) bpc = s.bpc;
      break;
    case ConnectorKind::DviD:
    case ConnectorKind::HdmiA:
      if (s.hdmi && s.bpc != 0) bpc = s.bpc;
      break;
    case ConnectorKind::DisplayPort:
      if ((c.dp_sink == DpSinkType::DisplayPort || c.dp_sink == DpSinkType::Edp || s.hdmi) && s.bpc != 0) bpc = s.bpc;
      break;
    case ConnectorKind::Edp:
    case ConnectorKind::Lvds:
      if (s.bpc != 0) {
        bpc = s.bpc;
      } else if (chip_.dce41() || chip_.dce5()) {
        if (c.description.lcd_6bit) bpc = 6;
        else if (c.description.lcd_8bit) bpc = 8;
      }
      break;
    default:
      break;
  }
  if (s.hdmi) {
    if (bpc > 8 && !chip_.dce4()) bpc = 8;
    if (bpc > 12) bpc = 12;
    if (s.max_tmds_khz > 0) {
      const uint64_t clock = mode_clock_khz;
      if (bpc == 12 && clock * 3 / 2 > s.max_tmds_khz) {
        bpc = s.deep_color_30 && clock * 5 / 4 <= s.max_tmds_khz ? 10 : 8;
      }
      if (bpc == 10 && clock * 5 / 4 > s.max_tmds_khz) bpc = 8;
    } else if (bpc > 8) {
      bpc = 8;   // deep colour needs the sink's maximum TMDS clock
    }
  }
  if (!platform_.deep_color && bpc > 8) bpc = 8;
  return bpc;
}

}  // namespace hardware::amd_radeon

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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"

namespace hardware::amd_polaris {

using amd_atom::AtomConnectorType;

namespace {

constexpr uint8_t kMaxLaneCountMask = 0x1F;   // DPCD 0x002 bits 4:0
constexpr uint32_t kDpcdCapBytes = 3;         // 0x000 revision, 0x001 maximum link rate, 0x002 maximum lane count

// The name prefix of a connector ("DP-1", "eDP-1", "HDMI-2", ...).
const char* name_prefix(AtomConnectorType type) {
  switch (type) {
    case AtomConnectorType::DisplayPort: return "DP";
    case AtomConnectorType::Edp: return "eDP";
    case AtomConnectorType::HdmiA:
    case AtomConnectorType::HdmiB: return "HDMI";
    case AtomConnectorType::DviI:
    case AtomConnectorType::DviD:
    case AtomConnectorType::DviA: return "DVI";
    case AtomConnectorType::Vga: return "VGA";
    case AtomConnectorType::Lvds: return "LVDS";
    default: return "Unknown";
  }
}

// Writes "<prefix>-<number>" into `out` (always terminated).
void format_name(const char* prefix, uint32_t number, ArrayView<char> out) {
  uint32_t at = 0;
  const uint32_t room = static_cast<uint32_t>(out.size()) - 1;   // out is a char[16]
  for (const char* p = prefix; *p != '\0' && at < room; ++p) out[at++] = *p;
  if (at < room) out[at++] = '-';
  char digits[10];
  uint32_t n = 0;
  do {
    digits[n++] = static_cast<char>('0' + number % 10);
    number /= 10;
  } while (number != 0 && n < sizeof(digits));
  while (n > 0 && at < room) out[at++] = digits[--n];
  out[at] = '\0';
}

}  // namespace

uint64_t scanout_area_bytes(uint64_t kernel_offset, const amd_atom::AtomScratchPlan* plan) {
  uint64_t end = kernel_offset;
  if (plan != nullptr) {
    for (uint32_t i = 0; i < plan->reservation_count && i < 2; ++i) {
      const amd_atom::AtomVramReservation& r = plan->reservations[i];
      if (r.bytes != 0 && r.offset < end) end = r.offset;
    }
  }
  return end;
}

uint32_t scanout_pitch(uint32_t width) {
  if (width > UINT32_MAX - (kScreenPitchAlignPixels - 1)) [[unlikely]] return 0;
  return (width + kScreenPitchAlignPixels - 1) & ~(kScreenPitchAlignPixels - 1);
}

ConnectorType screen_connector_type(AtomConnectorType type) {
  switch (type) {
    case AtomConnectorType::DisplayPort: return ConnectorType::DisplayPort;
    case AtomConnectorType::Edp:
    case AtomConnectorType::Lvds: return ConnectorType::Internal;
    case AtomConnectorType::HdmiA:
    case AtomConnectorType::HdmiB: return ConnectorType::Hdmi;
    case AtomConnectorType::DviI:
    case AtomConnectorType::DviD:
    case AtomConnectorType::DviA: return ConnectorType::Dvi;
    case AtomConnectorType::Vga: return ConnectorType::Vga;
    case AtomConnectorType::Composite: return ConnectorType::Composite;
    default: return ConnectorType::Unknown;
  }
}

AmdPolarisScreen::AmdPolarisScreen(allocators::IAllocator& allocator, AmdPolarisDisplayEngine& engine, driver::IRegisterSpace& vram,
                                   const ScreenMemory& memory, const char* name)
    : allocator_(allocator), engine_(engine), vram_(vram), memory_(memory), name_(name), shadow_(allocator) {
  // The area must lie inside the VRAM window: what does not is not used.
  const uint64_t window = vram_.length();
  if (memory_.vram_offset > window) memory_.vram_offset = window;
  if (memory_.bytes > window - memory_.vram_offset) memory_.bytes = window - memory_.vram_offset;
  set_video_memory_total(memory_.vram_bytes);
}

// ------------------------------------------------------------------------------------------------------------------- connectors

bool AmdPolarisScreen::refresh_locked() {
  bool changed = false;
  const uint32_t count = engine_.connectors(ArrayView<DisplayConnector>(connectors_, kMaxDisplayConnectors));
  if (count != connector_count_) changed = true;
  connector_count_ = count < kMaxDisplayConnectors ? count : kMaxDisplayConnectors;
  for (uint32_t c = 0; c < connector_count_; ++c) {
    Sink& sink = sinks_[c];
    const DisplayConnector& connector = connectors_[c];
    sink.panel = connector.panel;
    bool sense = false;
    if (connector.panel) {
      sense = true;   // a built-in panel is always there (its HPD rises only once it is powered)
    } else if (connector.has_hpd) {
      if (engine_.connected(c, &sense) != DisplayEngineStatus::Done) [[unlikely]] sense = false;
    } else {
      // No HPD pin: the sink is there when its EDID answers (read once).
      if (!sink.probed) probe_sink(c);
      sense = sink.edid_bytes != 0;
    }
    if (sense != sink.connected) {
      changed = true;
      sink.connected = sense;
      if (connector.has_hpd || connector.panel) sink.probed = false;
      if (!sense && !(lit_ && primary_ == c)) {
        // Gone: what it said is forgotten (the lit connector keeps its list, so the current mode stays valid).
        sink.edid_bytes = 0;
        sink.hdmi = HdmiSinkInfo{};
        sink.mode_count = 0;
        sink.dp_caps = false;
      }
    }
    if (sense && !sink.probed) {
      probe_sink(c);
      changed = true;
    }
  }
  return changed;
}

void AmdPolarisScreen::probe_sink(uint32_t c) {
  Sink& sink = sinks_[c];
  const DisplayConnector& connector = connectors_[c];
  sink.probed = true;
  sink.edid_bytes = 0;
  sink.dp_caps = false;
  ByteBuffer edid(allocator_);
  if (connector.has_ddc && engine_.read_sink_edid(c, &edid) == DisplayEngineStatus::Done) {
    const ConstByteView bytes = edid.view().at_most(kScreenEdidBytes);
    (void)ByteView(sink.edid, kScreenEdidBytes).first(bytes.size()).copy_from(bytes);
    sink.edid_bytes = static_cast<uint32_t>(bytes.size());
  }
  // HDMI mode (with audio when the sink has it) for an HDMI sink; DVI mode otherwise.
  (void)parse_hdmi_sink(ConstByteView(sink.edid, sink.edid_bytes), &sink.hdmi);
  // An external DP sink's link limits (a panel's DPCD answers only while it is powered: enable_output reads it then).
  if (connector.type == AtomConnectorType::DisplayPort && connector.has_ddc) {
    uint8_t caps[kDpcdCapBytes] = {};
    if (engine_.read_dpcd(c, amd_atom::dpcd::kRevision, ByteView(caps, kDpcdCapBytes)) == DisplayEngineStatus::Done) {
      sink.max_rate_khz = amd_atom::dp_link_rate_khz(caps[amd_atom::dpcd::kMaxLinkRate]);
      sink.max_lanes = static_cast<uint8_t>(caps[amd_atom::dpcd::kMaxLaneCount] & kMaxLaneCountMask);
      sink.dp_caps = true;
    }
  }
  // The lit connector keeps its current mode in its list (replugged with another monitor, it still shows that timing).
  DisplayOutputMode current;
  const bool keep = lit_ && primary_ == c && current_ < sink.mode_count;
  if (keep) current = sink.modes[current_];
  build_modes(c);
  if (keep) {
    const int32_t at = find_mode(c, current.timing.h_active, current.timing.v_active);
    if (at >= 0) {
      current_ = static_cast<uint32_t>(at);
    } else {
      const uint32_t slot = sink.mode_count < kMaxScreenModes ? sink.mode_count++ : kMaxScreenModes - 1;
      sink.modes[slot] = current;
      current_ = slot;
    }
  }
}

bool AmdPolarisScreen::mode_usable(uint32_t c, const DisplayOutputMode& mode) const {
  const Sink& sink = sinks_[c];
  OutputSignal signal = OutputSignal::Dvi;
  if (output_signal(connectors_[c], mode.pixel_clock_khz, &sink.hdmi, kOutputBpc, &signal) != DisplayEngineStatus::Done) return false;
  if (signal == OutputSignal::DisplayPort && sink.dp_caps) {
    amd_atom::AtomDpLinkConfig links[kDpLinkSettings];
    if (dp_link_candidates(mode.pixel_clock_khz, kOutputBpc, sink.max_rate_khz, sink.max_lanes,
                           ArrayView<amd_atom::AtomDpLinkConfig>(links, kDpLinkSettings)) == 0) {
      return false;
    }
  }
  const uint32_t pitch = scanout_pitch(mode.timing.h_active);
  if (pitch == 0 || uint64_t{pitch} * kScreenBytesPerPixel * mode.timing.v_active > memory_.bytes) return false;
  amd_display::AmdVbiosDtdTiming dtd;
  return amd_display::amd_dce_dtd_timing(kScreenCrtc, mode.timing, &dtd) == amd_display::AmdDisplayStatus::Ok;
}

void AmdPolarisScreen::build_modes(uint32_t c) {
  Sink& sink = sinks_[c];
  DisplayOutputMode candidates[kMaxScreenModes];
  bool preferred = false;
  const uint32_t n = edid_modes(ConstByteView(sink.edid, sink.edid_bytes), ArrayView<DisplayOutputMode>(candidates, kMaxScreenModes), &preferred);
  sink.mode_count = 0;
  sink.preferred = false;
  for (uint32_t i = 0; i < n; ++i) {
    if (!mode_usable(c, candidates[i])) continue;
    if (i == 0 && preferred) sink.preferred = true;
    sink.modes[sink.mode_count++] = candidates[i];
  }
  if (sink.mode_count != 0) return;
  // No EDID, or none of its modes can be driven: the DMT modes every digital sink takes (largest first).
  constexpr DmtMode kFallback[] = {DmtMode::Xga1024x768At60, DmtMode::Svga800x600At60, DmtMode::Vga640x480At60};
  for (const DmtMode m : kFallback) {
    const DisplayOutputMode mode = dmt_mode(m);
    if (mode_usable(c, mode)) sink.modes[sink.mode_count++] = mode;
  }
}

int32_t AmdPolarisScreen::find_mode(uint32_t c, uint32_t width, uint32_t height) const {
  const Sink& sink = sinks_[c];
  for (uint32_t i = 0; i < sink.mode_count; ++i) {
    if (sink.modes[i].timing.h_active == width && sink.modes[i].timing.v_active == height) return static_cast<int32_t>(i);
  }
  return -1;
}

uint32_t AmdPolarisScreen::choose_primary() const {
  for (uint32_t c = 0; c < connector_count_; ++c) {
    if (sinks_[c].connected && sinks_[c].panel && sinks_[c].mode_count != 0) return c;
  }
  for (uint32_t c = 0; c < connector_count_; ++c) {
    if (sinks_[c].connected && sinks_[c].mode_count != 0) return c;
  }
  return kMaxDisplayConnectors;
}

// ------------------------------------------------------------------------------------------------------------------- lighting

amd_display::AmdDceSurface AmdPolarisScreen::surface_for(const DisplayOutputMode& mode) const {
  amd_display::AmdDceSurface surface;
  surface.format = amd_display::AmdDceGrphFormat::Argb8888;   // memory order B, G, R, x
  surface.order = amd_display::AmdDceComponentOrder::Argb;
  surface.tiling.array_mode = static_cast<uint8_t>(gfx3d::ArrayMode::ARRAY_LINEAR_ALIGNED);
  surface.width = mode.timing.h_active;
  surface.height = mode.timing.v_active;
  surface.pitch_pixels = scanout_pitch(mode.timing.h_active);
  surface.address = memory_.mc_address;
  return surface;
}

bool AmdPolarisScreen::light_once(uint32_t c, uint32_t m) {
  const DisplayOutputMode& mode = sinks_[c].modes[m];
  const uint32_t width = mode.timing.h_active, height = mode.timing.v_active;
  const uint32_t pitch = scanout_pitch(width);
  const uint64_t bytes = uint64_t{pitch} * kScreenBytesPerPixel * height;
  // The shadow copy for the new size, black. Its storage may move: the framebuffer view is replaced before anything draws.
  set_framebuffer(ByteView(), 0, 0, 0, true);
  shadow_.clear();
  if (!shadow_.put_zeros(bytes)) [[unlikely]] {
    last_ = DisplayEngineStatus::OutOfMemory;
    return false;
  }
  last_ = engine_.enable_output(c, kScreenCrtc, mode, surface_for(mode), &sinks_[c].hdmi);
  if (last_ != DisplayEngineStatus::Done) [[unlikely]] return false;
  primary_ = c;
  current_ = m;
  lit_ = true;
  set_framebuffer(shadow_.writable_view(), width, height, pitch * kScreenBytesPerPixel, true);
  mark_all_dirty();
  present_locked();
  return true;
}

bool AmdPolarisScreen::light(uint32_t c, uint32_t m) {
  const bool was_lit = lit_;
  const uint32_t old_connector = primary_, old_mode = current_;
  if (lit_) {
    (void)engine_.disable_output(primary_);   // every step runs; a failure there does not keep the new mode from lighting
    lit_ = false;
  }
  if (light_once(c, m)) return true;
  const DisplayEngineStatus failure = last_;
  if (was_lit && light_once(old_connector, old_mode)) {
    last_ = failure;
    return false;
  }
  last_ = failure;
  primary_ = kMaxDisplayConnectors;
  current_ = 0;
  return false;
}

bool AmdPolarisScreen::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (lit_) return true;
  if (!engine_.started()) [[unlikely]] {
    last_ = DisplayEngineStatus::NotStarted;
    return false;
  }
  (void)refresh_locked();
  const uint32_t c = choose_primary();
  if (c >= kMaxDisplayConnectors) [[unlikely]] {
    last_ = DisplayEngineStatus::NoDisplay;
    return false;
  }
  // The sink's preferred mode first, then the others in order, until one lights.
  for (uint32_t m = 0; m < sinks_[c].mode_count; ++m) {
    if (light(c, m)) return true;
  }
  return false;
}

void AmdPolarisScreen::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (lit_ && !suspended_) (void)engine_.disable_output(primary_);
  lit_ = false;
}

void AmdPolarisScreen::suspend() {
  kernel::ScopedMutex guard(mutex_);
  suspended_ = true;
}

bool AmdPolarisScreen::resume() {
  kernel::ScopedMutex guard(mutex_);
  suspended_ = false;
  if (!lit_) return true;
  // The engine came back with every output dark: the same connector and mode, the shadow copy shown again.
  const DisplayOutputMode& mode = sinks_[primary_].modes[current_];
  last_ = engine_.enable_output(primary_, kScreenCrtc, mode, surface_for(mode), &sinks_[primary_].hdmi);
  if (last_ != DisplayEngineStatus::Done) [[unlikely]] {
    lit_ = false;
    return false;
  }
  mark_all_dirty();
  present_locked();
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- drawing

void AmdPolarisScreen::present_locked() {
  if (!lit_ || suspended_) return;
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (!take_dirty(&x, &y, &w, &h)) return;
  const uint64_t pitch = pitch_bytes();
  const ConstByteView source = shadow_.view();
  for (uint32_t row = y; row < y + h; ++row) {
    const uint64_t offset = uint64_t{row} * pitch + uint64_t{x} * kScreenBytesPerPixel;
    ConstByteView line;
    if (!source.try_subview(offset, uint64_t{w} * kScreenBytesPerPixel, &line) || offset + line.size() > memory_.bytes) [[unlikely]] break;
    const ArrayView<const uint32_t> pixels = line.cast<const uint32_t>();
    uint64_t at = memory_.vram_offset + offset;
    uint64_t i = 0;
    // Dword writes up to an 8-byte boundary, then qwords (the window is uncached: fewer, wider writes are faster), the tail as a dword.
    if ((at & 7) != 0 && i < pixels.size()) {
      vram_.write(at, 4, pixels[i++]);
      at += 4;
    }
    for (; i + 1 < pixels.size(); i += 2, at += 8) vram_.write(at, 8, uint64_t{pixels[i]} | (uint64_t{pixels[i + 1]} << 32));
    if (i < pixels.size()) vram_.write(at, 4, pixels[i]);
  }
}

void AmdPolarisScreen::present() {
  if (__atomic_load_n(&panic_, __ATOMIC_ACQUIRE)) {
    present_locked();   // the other cores may hold the mutex for ever
    return;
  }
  kernel::ScopedMutex guard(mutex_);
  present_locked();
}

uint32_t AmdPolarisScreen::mode_count() const {
  kernel::ScopedMutex guard(mutex_);
  return primary_ < connector_count_ ? sinks_[primary_].mode_count : 0;
}

bool AmdPolarisScreen::mode_info(uint32_t index, DisplayMode* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (out == nullptr || primary_ >= connector_count_ || index >= sinks_[primary_].mode_count) [[unlikely]] return false;
  out->width = sinks_[primary_].modes[index].timing.h_active;
  out->height = sinks_[primary_].modes[index].timing.v_active;
  return true;
}

uint32_t AmdPolarisScreen::current_mode() const {
  kernel::ScopedMutex guard(mutex_);
  return current_;
}

bool AmdPolarisScreen::set_mode(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  if (!lit_ || suspended_ || primary_ >= connector_count_ || index >= sinks_[primary_].mode_count) [[unlikely]] return false;
  return light(primary_, index);
}

bool AmdPolarisScreen::pci_location(PciAddress* out) const {
  if (!memory_.has_pci || out == nullptr) return false;
  *out = memory_.pci;
  return true;
}

bool AmdPolarisScreen::framebuffer_range(uint64_t* base, uint64_t* bytes) const {
  kernel::ScopedMutex guard(mutex_);
  if (!lit_ || memory_.bus_address == 0 || base == nullptr || bytes == nullptr) return false;
  *base = memory_.bus_address;
  *bytes = memory_.bytes;
  return true;
}

bool AmdPolarisScreen::video_memory(uint64_t* total_bytes, uint64_t* used_bytes) const {
  kernel::ScopedMutex guard(mutex_);
  if (memory_.vram_bytes == 0) [[unlikely]] return false;
  if (total_bytes != nullptr) *total_bytes = memory_.vram_bytes;
  if (used_bytes != nullptr) *used_bytes = lit_ ? uint64_t{pitch_bytes()} * height() : 0;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- IMonitorSource

uint32_t AmdPolarisScreen::connector_count() const {
  kernel::ScopedMutex guard(mutex_);
  return connector_count_ < kMaxConnectors ? connector_count_ : kMaxConnectors;
}

bool AmdPolarisScreen::connector_info(uint32_t connector, ConnectorInfo* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (out == nullptr || connector >= connector_count_) [[unlikely]] return false;
  const AtomConnectorType type = connectors_[connector].type;
  const ConnectorType kind = screen_connector_type(type);
  uint32_t number = 1;
  for (uint32_t c = 0; c < connector; ++c) number += screen_connector_type(connectors_[c].type) == kind;
  *out = ConnectorInfo();
  out->connected = sinks_[connector].connected;
  out->type = kind;
  format_name(name_prefix(type), number, ArrayView<char>(out->name, sizeof(out->name)));
  if (sinks_[connector].preferred && sinks_[connector].mode_count != 0) {
    out->preferred_width = sinks_[connector].modes[0].timing.h_active;
    out->preferred_height = sinks_[connector].modes[0].timing.v_active;
  }
  return true;
}

uint32_t AmdPolarisScreen::read_edid(uint32_t connector, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (connector >= connector_count_ || !sinks_[connector].connected) [[unlikely]] return 0;
  const ConstByteView edid = ConstByteView(sinks_[connector].edid, sinks_[connector].edid_bytes).at_most(out.size());
  if (edid.empty()) return 0;
  (void)out.first(edid.size()).copy_from(edid);
  return static_cast<uint32_t>(edid.size());
}

bool AmdPolarisScreen::refresh_connectors() {
  kernel::ScopedMutex guard(mutex_);
  if (!engine_.started()) [[unlikely]] return false;
  return refresh_locked();
}

bool AmdPolarisScreen::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  kernel::ScopedMutex guard(mutex_);
  return connector < connector_count_ && find_mode(connector, width, height) >= 0;
}

uint32_t AmdPolarisScreen::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  kernel::ScopedMutex guard(mutex_);
  if (out == nullptr || connector >= connector_count_) [[unlikely]] return 0;
  const Sink& sink = sinks_[connector];
  const ArrayView<MonitorMode> modes(out, capacity);
  uint32_t n = 0;
  for (uint32_t i = 0; i < sink.mode_count && n < modes.size(); ++i) {
    MonitorMode m;
    m.width = sink.modes[i].timing.h_active;
    m.height = sink.modes[i].timing.v_active;
    m.refresh_millihz = mode_refresh_millihz(sink.modes[i]);
    m.preferred = i == 0 && sink.preferred;
    modes[n++] = m;
  }
  return n;
}

bool AmdPolarisScreen::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (suspended_ || connector >= connector_count_ || !sinks_[connector].connected) [[unlikely]] return false;
  const int32_t m = find_mode(connector, width, height);
  if (m < 0) [[unlikely]] return false;
  if (lit_ && primary_ == connector && current_ == static_cast<uint32_t>(m)) return true;
  return light(connector, static_cast<uint32_t>(m));
}

bool AmdPolarisScreen::lit() const {
  kernel::ScopedMutex guard(mutex_);
  return lit_;
}

uint32_t AmdPolarisScreen::primary_connector() const {
  kernel::ScopedMutex guard(mutex_);
  return lit_ ? primary_ : kMaxDisplayConnectors;
}

DisplayEngineStatus AmdPolarisScreen::last_status() const {
  kernel::ScopedMutex guard(mutex_);
  return last_;
}

}  // namespace hardware::amd_polaris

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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayDevice.hpp"

namespace hardware::nv_nv30 {

namespace {
constexpr uint32_t kEdidBytes = 512;   // the base block and the three extensions the reader takes
}

Nv30DisplayDevice::Nv30DisplayDevice(Nv30Display& display, ByteView framebuffer, uint64_t vram_bytes, const char* name)
    : display_(display), framebuffer_(framebuffer), vram_bytes_(vram_bytes), name_(name) {}

uint32_t Nv30DisplayDevice::pitch_for(uint32_t width) {
  const uint64_t pitch = (uint64_t{width} * 4u + (kNv30ScanoutPitchAlign - 1u)) & ~uint64_t{kNv30ScanoutPitchAlign - 1u};
  return pitch == 0 || pitch > kNv30MaxPitchBytes ? 0u : static_cast<uint32_t>(pitch);
}

bool Nv30DisplayDevice::fits(const Nv30Mode& m) const {
  const uint32_t pitch = pitch_for(m.timing.hdisplay);
  return pitch != 0 && uint64_t{pitch} * m.timing.vdisplay <= framebuffer_.size() && framebuffer_.size() <= vram_bytes_;
}

void Nv30DisplayDevice::scan(uint32_t index, Connector& c) {
  c = Connector{};
  bool connected = false;
  uint32_t output = 0;
  if (display_.detect(index, &connected, &output) != Nv30Status::Ok || !connected) return;
  c.connected = true;
  c.output = output;
  uint8_t edid[kEdidBytes];
  const uint32_t n = display_.read_edid(index, ByteView(edid, sizeof edid));
  Nv30Mode found[kMaxModes];
  uint32_t count = 0;
  if (n != 0) {
    c.has_edid = true;
    count = nv30_edid_modes(ConstByteView(edid, n), ArrayView<Nv30Mode>(found, kMaxModes));
  }
  const Nv30Output* o = display_.outputs().output(output);
  // A monitor without EDID (an analog one found by its load) is offered the VESA modes; a panel only what its EDID describes.
  if (count == 0 && o != nullptr && o->kind == Nv30OutputKind::Analog) count = nv30_fallback_modes(ArrayView<Nv30Mode>(found, kMaxModes));
  // A TV shows the modes of the selected standard (or CH7006 norm).
  if (o != nullptr && o->kind == Nv30OutputKind::Tv) count = display_.tv_modes(output, ArrayView<Nv30Mode>(found, kMaxModes));
  for (uint32_t i = 0; i < count; ++i) {
    if (!found[i].timing.interlaced && fits(found[i])) c.modes[c.mode_count++] = found[i];
  }
}

bool Nv30DisplayDevice::initialize() {
  if (!display_.initialized() || framebuffer_.empty()) [[unlikely]] return false;
  set_video_memory_total(vram_bytes_);
  (void)refresh_connectors();
  const uint32_t count = connector_count();
  for (uint32_t i = 0; i < count; ++i) {
    const Connector& c = connectors_[i];
    if (!c.connected || c.mode_count == 0) continue;
    // The preferred mode, else the one with the most pixels.
    uint32_t best = 0;
    for (uint32_t m = 0; m < c.mode_count; ++m) {
      const uint64_t area = uint64_t{c.modes[m].timing.hdisplay} * c.modes[m].timing.vdisplay;
      const uint64_t best_area = uint64_t{c.modes[best].timing.hdisplay} * c.modes[best].timing.vdisplay;
      if (c.modes[m].preferred) {
        best = m;
        break;
      }
      if (area > best_area) best = m;
    }
    if (apply(i, best)) return true;
  }
  return false;
}

void Nv30DisplayDevice::shutdown() {
  if (lit_) (void)display_.disable(head_);
  lit_ = false;
  set_framebuffer(ByteView(), 0, 0, 0, true);
}

bool Nv30DisplayDevice::restore() {
  if (!lit_) return true;
  lit_ = false;
  return apply(primary_, current_);
}

bool Nv30DisplayDevice::apply(uint32_t connector, uint32_t mode) {
  if (connector >= connector_count()) [[unlikely]] return false;
  const Connector& c = connectors_[connector];
  if (!c.connected || mode >= c.mode_count) [[unlikely]] return false;
  const Nv30Output* o = display_.outputs().output(c.output);
  if (o == nullptr) [[unlikely]] return false;
  const uint32_t heads = o->dcb.heads & ((1u << display_.heads()) - 1u);
  if (heads == 0) [[unlikely]] return false;
  // Keep the head this output is already on, else the lowest it may use.
  uint32_t head = static_cast<uint32_t>(__builtin_ctz(heads));
  for (uint32_t h = 0; h < display_.heads(); ++h) {
    if ((heads & (1u << h)) != 0 && display_.head_active(h) && display_.head_output(h) == c.output) head = h;
  }
  const Nv30Mode& m = c.modes[mode];
  Nv30Surface surface;
  surface.offset = 0;
  surface.pitch = pitch_for(m.timing.hdisplay);
  surface.depth = 24;
  surface.width = m.timing.hdisplay;
  surface.height = m.timing.vdisplay;
  if (surface.pitch == 0) [[unlikely]] return false;
  if (display_.set_mode(head, c.output, m.timing, surface) != Nv30Status::Ok) [[unlikely]] {
    lit_ = false;
    set_framebuffer(ByteView(), 0, 0, 0, true);
    return false;
  }
  // One monitor at a time: a head that showed something else goes dark.
  for (uint32_t h = 0; h < display_.heads(); ++h) {
    if (h != head && display_.head_active(h)) (void)display_.disable(h);
  }
  primary_ = connector;
  current_ = mode;
  head_ = head;
  lit_ = true;
  set_framebuffer(framebuffer_, surface.width, surface.height, surface.pitch, true);   // XRGB8888: B, G, R, x in memory
  clear(0);
  return true;
}

uint32_t Nv30DisplayDevice::mode_count() const { return primary_ < connector_count() ? connectors_[primary_].mode_count : 0; }

bool Nv30DisplayDevice::mode_info(uint32_t index, DisplayMode* out) const {
  if (out == nullptr || index >= mode_count()) [[unlikely]] return false;
  const Nv30Mode& m = connectors_[primary_].modes[index];
  out->width = m.timing.hdisplay;
  out->height = m.timing.vdisplay;
  return true;
}

bool Nv30DisplayDevice::set_mode(uint32_t index) { return apply(primary_, index); }

uint32_t Nv30DisplayDevice::connector_count() const { return display_.outputs().connector_count(); }

bool Nv30DisplayDevice::connector_info(uint32_t connector, ConnectorInfo* out) const {
  const Nv30Connector* nc = display_.outputs().connector(connector);
  if (nc == nullptr || out == nullptr) [[unlikely]] return false;
  *out = ConnectorInfo{};
  const Connector& c = connectors_[connector];
  out->connected = c.connected;
  out->type = nc->type;
  for (uint32_t i = 0; i < sizeof out->name && nc->name[i] != '\0'; ++i) out->name[i] = nc->name[i];
  out->name[sizeof out->name - 1] = '\0';
  for (uint32_t m = 0; m < c.mode_count; ++m) {
    if (c.modes[m].preferred) {
      out->preferred_width = c.modes[m].timing.hdisplay;
      out->preferred_height = c.modes[m].timing.vdisplay;
    }
  }
  return true;
}

uint32_t Nv30DisplayDevice::read_edid(uint32_t connector, ByteView out) {
  if (connector >= connector_count() || !connectors_[connector].connected) return 0;
  return display_.read_edid(connector, out);
}

bool Nv30DisplayDevice::refresh_connectors() {
  bool changed = false;
  const uint32_t count = connector_count();
  for (uint32_t i = 0; i < count && i < Nv30OutputList::kMaxConnectors; ++i) {
    const Connector before = connectors_[i];
    scan(i, connectors_[i]);
    const Connector& now = connectors_[i];
    bool same = before.connected == now.connected && before.output == now.output && before.mode_count == now.mode_count;
    for (uint32_t m = 0; same && m < now.mode_count; ++m) {
      same = before.modes[m].timing.hdisplay == now.modes[m].timing.hdisplay && before.modes[m].timing.vdisplay == now.modes[m].timing.vdisplay &&
             before.modes[m].timing.clock_khz == now.modes[m].timing.clock_khz;
    }
    changed |= !same;
  }
  return changed;
}

bool Nv30DisplayDevice::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  if (connector >= connector_count()) return false;
  const Connector& c = connectors_[connector];
  for (uint32_t m = 0; m < c.mode_count; ++m) {
    if (c.modes[m].timing.hdisplay == width && c.modes[m].timing.vdisplay == height) return true;
  }
  return false;
}

uint32_t Nv30DisplayDevice::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  if (connector >= connector_count() || out == nullptr) return 0;
  const Connector& c = connectors_[connector];
  if (c.has_edid) return 0;   // the monitor's EDID says what it shows
  uint32_t n = 0;
  for (uint32_t m = 0; m < c.mode_count && n < capacity; ++m) {
    out[n].width = c.modes[m].timing.hdisplay;
    out[n].height = c.modes[m].timing.vdisplay;
    out[n].refresh_millihz = c.modes[m].refresh_millihz;
    out[n].interlaced = false;
    out[n].preferred = c.modes[m].preferred;
    ++n;
  }
  return n;
}

bool Nv30DisplayDevice::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  if (connector >= connector_count()) return false;
  const Connector& c = connectors_[connector];
  // The size at the highest refresh rate the monitor offers for it.
  int32_t pick = -1;
  for (uint32_t m = 0; m < c.mode_count; ++m) {
    if (c.modes[m].timing.hdisplay != width || c.modes[m].timing.vdisplay != height) continue;
    if (pick < 0 || c.modes[m].refresh_millihz > c.modes[pick].refresh_millihz) pick = static_cast<int32_t>(m);
  }
  if (pick < 0) return false;
  return apply(connector, static_cast<uint32_t>(pick));
}

}  // namespace hardware::nv_nv30

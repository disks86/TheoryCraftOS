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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenScreen.hpp"

namespace hardware::amd_evergreen {
namespace {

// Of two modes of one size: the preferred one, else the higher refresh rate.
bool better(const DisplayTiming& a, const DisplayTiming& b) {
  if (a.preferred != b.preferred) return a.preferred;
  return a.refresh_millihz() > b.refresh_millihz();
}

// The preferred mode first, the others by area, largest first.
bool before(const DisplayTiming& a, const DisplayTiming& b) {
  if (a.preferred != b.preferred) return a.preferred;
  return uint64_t{a.hdisplay} * a.vdisplay > uint64_t{b.hdisplay} * b.vdisplay;
}

}  // namespace

AmdEvergreenScreen::AmdEvergreenScreen(AmdEvergreenKms& kms, IAmdEvergreenDisplayClocks& clocks, const AmdEvergreenScreenMemory& memory,
                                       const char* name)
    : kms_(kms), clocks_(clocks), memory_(memory), name_(name) {
  set_video_memory_total(memory.vram_bytes);
}

bool AmdEvergreenScreen::fits(const DisplayTiming& mode) const {
  return uint64_t{pitch_of(mode.hdisplay)} * 4 * mode.vdisplay <= memory_.cpu.size();
}

uint32_t AmdEvergreenScreen::sized_modes(uint32_t connector, DisplayTiming* out, uint32_t capacity) const {
  DisplayTiming all[kMaxScreenModes];
  const uint32_t n = kms_.modes(connector, ArrayView<DisplayTiming>(all, kMaxScreenModes));
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (!fits(all[i])) continue;
    bool merged = false;
    for (uint32_t k = 0; k < kept && !merged; ++k) {
      if (out[k].hdisplay == all[i].hdisplay && out[k].vdisplay == all[i].vdisplay) {
        if (better(all[i], out[k])) out[k] = all[i];
        merged = true;
      }
    }
    if (!merged && kept < capacity) out[kept++] = all[i];
  }
  for (uint32_t i = 1; i < kept; ++i) {   // a short list: insertion sort
    const DisplayTiming m = out[i];
    uint32_t j = i;
    while (j > 0 && before(m, out[j - 1])) {
      out[j] = out[j - 1];
      --j;
    }
    out[j] = m;
  }
  return kept;
}

void AmdEvergreenScreen::rebuild_modes() {
  mode_count_ = primary_ < kms_.output_count() ? sized_modes(primary_, modes_, kMaxScreenModes) : 0;
  if (current_ >= mode_count_) current_ = 0;
}

bool AmdEvergreenScreen::refresh_connectors() {
  const uint32_t before_primary = primary_;
  bool changed = false;
  uint32_t found = kMaxOutputs;
  // A connected panel first (a laptop shows its own screen), then the outputs in BIOS order.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t i = 0; i < kms_.output_count(); ++i) {
      if ((pass == 0) != kms_.output(i).panel()) continue;
      const bool was = kms_.connected(i);
      const bool now = kms_.detect(i, false);
      changed |= was != now;
      DisplayTiming probe[kMaxScreenModes];
      if (now && found == kMaxOutputs && kms_.output(i).drivable() && sized_modes(i, probe, kMaxScreenModes) != 0) found = i;
    }
  }
  // The output that shows the picture keeps it while it stays connected.
  if (primary_ < kms_.output_count() && kms_.connected(primary_)) found = primary_;
  primary_ = found;
  rebuild_modes();
  return changed || before_primary != primary_;
}

bool AmdEvergreenScreen::initialize() {
  kms_.initialize();
  for (uint32_t i = 0; i < kms_.output_count(); ++i) (void)kms_.detect(i, true);
  primary_ = kMaxOutputs;
  (void)refresh_connectors();
  if (primary_ == kMaxOutputs || mode_count_ == 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < mode_count_; ++i) {   // modes_[0]: the preferred mode when the monitor names one, else the largest
    if (set_mode(i)) {
      kms_.release_firmware_crtcs();
      return true;
    }
  }
  return false;
}

void AmdEvergreenScreen::shutdown() {
  kms_.shutdown();
  set_framebuffer(ByteView(), 0, 0, 0, true);
}

bool AmdEvergreenScreen::mode_info(uint32_t index, DisplayMode* out) const {
  if (index >= mode_count_) [[unlikely]] return false;
  out->width = modes_[index].hdisplay;
  out->height = modes_[index].vdisplay;
  return true;
}

bool AmdEvergreenScreen::program(uint32_t connector, const DisplayTiming& mode) {
  if (!fits(mode)) [[unlikely]] {
    last_ = KmsStatus::BadSurface;
    return false;
  }
  const uint32_t pitch = pitch_of(mode.hdisplay);
  const uint64_t bytes = uint64_t{pitch} * 4 * mode.vdisplay;
  // Black before the CRTC scans the surface out, so that the switch shows no stale picture.
  memory_.cpu.first(bytes).fill(0);
  ScanoutBuffer fb;
  fb.address = memory_.mc_address;
  fb.width = mode.hdisplay;
  fb.height = mode.vdisplay;
  fb.pitch_pixels = pitch;
  WatermarkClocks high, low;
  clocks_.display_clocks(&high, &low);
  kms_.set_clocks(high, low);
  last_ = kms_.set_mode(connector, crtc_, mode, fb);
  if (last_ != KmsStatus::Ok) [[unlikely]] return false;
  set_framebuffer(memory_.cpu.first(bytes), mode.hdisplay, mode.vdisplay, pitch * 4, true);
  return true;
}

bool AmdEvergreenScreen::set_mode(uint32_t index) {
  if (index >= mode_count_ || primary_ >= kms_.output_count()) [[unlikely]] return false;
  if (!program(primary_, modes_[index])) [[unlikely]] return false;
  current_ = index;
  return true;
}

bool AmdEvergreenScreen::resume() {
  WatermarkClocks high, low;
  clocks_.display_clocks(&high, &low);
  kms_.set_clocks(high, low);
  last_ = kms_.resume();
  return last_ == KmsStatus::Ok;
}

bool AmdEvergreenScreen::framebuffer_range(uint64_t* base, uint64_t* bytes) const {
  if (memory_.bus_address == 0 || width() == 0 || !base || !bytes) return false;
  *base = memory_.bus_address;
  *bytes = uint64_t{pitch_bytes()} * height();
  return true;
}

bool AmdEvergreenScreen::connector_info(uint32_t connector, ConnectorInfo* out) const {
  if (connector >= kms_.output_count()) [[unlikely]] return false;
  const AmdEvergreenOutput& o = kms_.output(connector);
  ConnectorInfo info;
  info.connected = kms_.connected(connector);
  info.type = o.kind;
  for (uint32_t i = 0; i < sizeof(info.name) - 1 && i < sizeof(o.name) && o.name[i] != 0; ++i) info.name[i] = o.name[i];
  DisplayTiming modes[kMaxScreenModes];
  const uint32_t n = info.connected ? sized_modes(connector, modes, kMaxScreenModes) : 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (modes[i].preferred) {
      info.preferred_width = modes[i].hdisplay;
      info.preferred_height = modes[i].vdisplay;
      break;
    }
  }
  *out = info;
  return true;
}

bool AmdEvergreenScreen::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  DisplayTiming modes[kMaxScreenModes];
  const uint32_t n = connector < kms_.output_count() ? sized_modes(connector, modes, kMaxScreenModes) : 0;
  for (uint32_t i = 0; i < n; ++i)
    if (modes[i].hdisplay == width && modes[i].vdisplay == height) return true;
  return false;
}

uint32_t AmdEvergreenScreen::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  if (out == nullptr) [[unlikely]] return 0;
  DisplayTiming modes[kMaxScreenModes];
  const uint32_t n = connector < kms_.output_count() ? sized_modes(connector, modes, kMaxScreenModes) : 0;
  const uint32_t count = n < capacity ? n : capacity;
  const ArrayView<MonitorMode> view(out, count);
  for (uint32_t i = 0; i < count; ++i) {
    MonitorMode m;
    m.width = modes[i].hdisplay;
    m.height = modes[i].vdisplay;
    m.refresh_millihz = modes[i].refresh_millihz();
    m.preferred = modes[i].preferred;
    view[i] = m;
  }
  return count;
}

bool AmdEvergreenScreen::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  if (connector >= kms_.output_count()) [[unlikely]] return false;
  DisplayTiming modes[kMaxScreenModes];
  const uint32_t n = sized_modes(connector, modes, kMaxScreenModes);
  for (uint32_t i = 0; i < n; ++i) {
    if (modes[i].hdisplay != width || modes[i].vdisplay != height) continue;
    if (!program(connector, modes[i])) [[unlikely]] return false;
    // The chosen output becomes the primary one (it took CRTC 0 from the previous one: one picture).
    primary_ = connector;
    rebuild_modes();
    for (uint32_t k = 0; k < mode_count_; ++k)
      if (modes_[k].hdisplay == width && modes_[k].vdisplay == height) current_ = k;
    return true;
  }
  return false;
}

}  // namespace hardware::amd_evergreen

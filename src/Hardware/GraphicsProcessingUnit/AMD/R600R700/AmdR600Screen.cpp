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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Screen.hpp"

namespace hardware::amd_r600 {
namespace {

uint32_t pitch_for(uint32_t width) { return (width + kScanoutPitchAlign - 1) & ~(kScanoutPitchAlign - 1); }

// The better of two modes of one size: the preferred one, else the higher refresh rate.
bool better(const AmdR600Mode& a, const AmdR600Mode& b) {
  if (a.preferred != b.preferred) return a.preferred;
  return a.refresh_millihz() > b.refresh_millihz();
}

}  // namespace

AmdR600Screen::AmdR600Screen(AmdR600Kms& kms, const AmdR600ScreenMemory& memory, const char* name)
    : kms_(kms), memory_(memory), name_(name) {
  set_video_memory_total(memory.vram_bytes);
}

bool AmdR600Screen::fits(const AmdR600Mode& mode) const {
  return uint64_t{pitch_for(mode.hdisplay)} * 4 * mode.vdisplay <= memory_.cpu.size();
}

uint32_t AmdR600Screen::sized_modes(uint32_t connector, AmdR600Mode* out, uint32_t capacity) const {
  AmdR600Mode all[kMaxScreenModes];
  const uint32_t n = kms_.modes(connector, ArrayView<AmdR600Mode>(all, kMaxScreenModes));
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (!fits(all[i])) continue;
    bool merged = false;
    for (uint32_t k = 0; k < kept; ++k) {
      if (out[k].hdisplay == all[i].hdisplay && out[k].vdisplay == all[i].vdisplay) {
        if (better(all[i], out[k])) out[k] = all[i];
        merged = true;
        break;
      }
    }
    if (!merged && kept < capacity) out[kept++] = all[i];
  }
  // The preferred mode first, the others by size, largest first (a short list: insertion sort).
  for (uint32_t i = 1; i < kept; ++i) {
    const AmdR600Mode m = out[i];
    uint32_t j = i;
    auto before = [](const AmdR600Mode& a, const AmdR600Mode& b) {
      if (a.preferred != b.preferred) return a.preferred;
      return uint64_t{a.hdisplay} * a.vdisplay > uint64_t{b.hdisplay} * b.vdisplay;
    };
    while (j > 0 && before(m, out[j - 1])) {
      out[j] = out[j - 1];
      --j;
    }
    out[j] = m;
  }
  return kept;
}

void AmdR600Screen::rebuild_modes() {
  mode_count_ = primary_ < kms_.output_count() ? sized_modes(primary_, modes_, kMaxScreenModes) : 0;
}

bool AmdR600Screen::refresh_connectors() {
  const uint32_t before = primary_;
  primary_ = kMaxOutputs;
  // The panel first (a laptop shows its own screen), then the outputs in BIOS order.
  for (uint32_t pass = 0; pass < 2 && primary_ == kMaxOutputs; ++pass) {
    for (uint32_t i = 0; i < kms_.output_count(); ++i) {
      if (pass == 0 && !kms_.output(i).panel()) continue;
      if (kms_.detect(i) && primary_ == kMaxOutputs && sized_modes(i, modes_, kMaxScreenModes) != 0) primary_ = i;
    }
  }
  rebuild_modes();
  return before != primary_;
}

bool AmdR600Screen::initialize() {
  kms_.initialize();
  (void)refresh_connectors();
  if (primary_ == kMaxOutputs || mode_count_ == 0) [[unlikely]] return false;
  // modes_[0] is the preferred mode when the monitor names one, else the largest.
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (set_mode(i)) return true;
  }
  return false;
}

void AmdR600Screen::shutdown() {
  for (uint32_t c = 0; c < kCrtcCount; ++c) (void)kms_.disable(c);
  set_framebuffer(ByteView(), 0, 0, 0, true);
}

bool AmdR600Screen::mode_info(uint32_t index, DisplayMode* out) const {
  if (index >= mode_count_) [[unlikely]] return false;
  out->width = modes_[index].hdisplay;
  out->height = modes_[index].vdisplay;
  return true;
}

bool AmdR600Screen::program(uint32_t connector, const AmdR600Mode& mode) {
  if (!fits(mode)) [[unlikely]] {
    last_ = AmdR600KmsStatus::BadSurface;
    return false;
  }
  const uint32_t pitch = pitch_for(mode.hdisplay);
  const uint64_t bytes = uint64_t{pitch} * 4 * mode.vdisplay;
  // Black before the CRTC scans the surface out, so the switch shows no stale picture.
  memory_.cpu.first(bytes).fill(0);
  AmdR600Framebuffer fb;
  fb.address = memory_.mc_address;
  fb.width = mode.hdisplay;
  fb.height = mode.vdisplay;
  fb.pitch_pixels = pitch;
  last_ = kms_.set_mode(connector, 0, mode, fb);
  if (last_ != AmdR600KmsStatus::Ok) [[unlikely]] return false;
  set_framebuffer(memory_.cpu.first(bytes), mode.hdisplay, mode.vdisplay, pitch * 4, true);
  return true;
}

bool AmdR600Screen::set_mode(uint32_t index) {
  if (index >= mode_count_ || primary_ >= kms_.output_count()) [[unlikely]] return false;
  if (!program(primary_, modes_[index])) [[unlikely]] return false;
  current_ = index;
  return true;
}

bool AmdR600Screen::framebuffer_range(uint64_t* base, uint64_t* bytes) const {
  if (memory_.bus_address == 0 || width() == 0) return false;
  *base = memory_.bus_address;
  *bytes = uint64_t{pitch_bytes()} * height();
  return true;
}

bool AmdR600Screen::connector_info(uint32_t connector, ConnectorInfo* out) const {
  if (connector >= kms_.output_count()) [[unlikely]] return false;
  const AmdR600Output& o = kms_.output(connector);
  ConnectorInfo info;
  info.connected = kms_.connected(connector);
  info.type = o.kind;
  for (uint32_t i = 0; i < sizeof(info.name) - 1 && o.name[i] != 0; ++i) info.name[i] = o.name[i];
  AmdR600Mode modes[kMaxScreenModes];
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

bool AmdR600Screen::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  AmdR600Mode modes[kMaxScreenModes];
  const uint32_t n = connector < kms_.output_count() ? sized_modes(connector, modes, kMaxScreenModes) : 0;
  for (uint32_t i = 0; i < n; ++i)
    if (modes[i].hdisplay == width && modes[i].vdisplay == height) return true;
  return false;
}

uint32_t AmdR600Screen::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  AmdR600Mode modes[kMaxScreenModes];
  const uint32_t n = connector < kms_.output_count() ? sized_modes(connector, modes, kMaxScreenModes) : 0;
  const uint32_t count = n < capacity ? n : capacity;
  for (uint32_t i = 0; i < count; ++i) {
    MonitorMode m;
    m.width = modes[i].hdisplay;
    m.height = modes[i].vdisplay;
    m.refresh_millihz = modes[i].refresh_millihz();
    m.preferred = modes[i].preferred;
    out[i] = m;
  }
  return count;
}

bool AmdR600Screen::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  if (connector >= kms_.output_count()) [[unlikely]] return false;
  AmdR600Mode modes[kMaxScreenModes];
  const uint32_t n = sized_modes(connector, modes, kMaxScreenModes);
  for (uint32_t i = 0; i < n; ++i) {
    if (modes[i].hdisplay != width || modes[i].vdisplay != height) continue;
    if (!program(connector, modes[i])) [[unlikely]] return false;
    // The chosen output becomes the primary one (the other CRTC is off: one picture).
    primary_ = connector;
    rebuild_modes();
    for (uint32_t k = 0; k < mode_count_; ++k)
      if (modes_[k].hdisplay == width && modes_[k].vdisplay == height) current_ = k;
    for (uint32_t c = 1; c < kCrtcCount; ++c) (void)kms_.disable(c);
    return true;
  }
  return false;
}

}  // namespace hardware::amd_r600

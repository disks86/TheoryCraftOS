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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"

namespace hardware::vc4_display {

namespace {

constexpr uint32_t kBytesPerPixel = 4;
constexpr uint32_t kFramebufferAlignment = 4096;
constexpr uint32_t kRefreshToleranceMillihz = 500;

uint32_t distance(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

}  // namespace

const char* device_error_name(DeviceError error) {
  switch (error) {
    case DeviceError::None: return "none";
    case DeviceError::NoOutputs: return "no display output";
    case DeviceError::NoMode: return "no such mode on the output";
    case DeviceError::ModeRefused: return "the outputs refused the configuration";
    case DeviceError::OutOfMemory: return "out of memory for the framebuffer";
    case DeviceError::OutsideDmaWindow: return "framebuffer outside the scanout engine's reach";
    case DeviceError::BadLayout: return "bad monitor layout";
    case DeviceError::BadPlane: return "framebuffer plane refused";
  }
  return "?";
}

uint32_t framebuffer_pitch(uint32_t width) {
  const uint64_t bytes = uint64_t{width} * kBytesPerPixel;
  return static_cast<uint32_t>(cache_line_round_up(bytes));
}

Vc4DisplayDevice::Vc4DisplayDevice(allocators::IAllocator& allocator, IOutputBackend& backend, driver::ITimeSource& time, const char* name)
    : allocator_(allocator), backend_(backend), time_(time), name_(name) {}

Vc4DisplayDevice::~Vc4DisplayDevice() { shutdown(); }

bool Vc4DisplayDevice::initialize() {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t outputs = backend_.output_count();
  output_count_ = outputs < kMaxOutputs ? outputs : kMaxOutputs;
  if (output_count_ == 0) [[unlikely]] return fail(DeviceError::NoOutputs);
  for (uint32_t i = 0; i < output_count_; ++i) (void)detect_output(i);
  (void)backend_.take_hotplug();   // what the first detection already saw
  (void)backend_.take_retrain();
  primary_ = 0;
  for (uint32_t i = 0; i < output_count_; ++i) {
    if (outputs_[i].connected && outputs_[i].mode_count != 0) {
      primary_ = i;
      const Placement placement{i, outputs_[i].preferred, 0, 0};
      const DisplayMode& mode = outputs_[i].modes[placement.mode];
      return show(&placement, 1, mode.hdisplay, mode.vdisplay);
    }
  }
  return true;   // nothing connected yet: refresh_connectors() shows the first monitor that appears
}

void Vc4DisplayDevice::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  if (active_count_ != 0) backend_.disable_all();
  active_count_ = 0;
  set_framebuffer(ByteView(), 0, 0, 0, true);   // (before the memory goes: nothing may draw into it any more)
  framebuffer_.release();
  framebuffer_bus_ = 0;
  fb_width_ = fb_height_ = fb_pitch_ = 0;
}

bool Vc4DisplayDevice::mode_info(uint32_t index, hardware::DisplayMode* out) const {
  if (!out || primary_ >= output_count_ || index >= outputs_[primary_].mode_count) [[unlikely]] return false;
  out->width = outputs_[primary_].modes[index].hdisplay;
  out->height = outputs_[primary_].modes[index].vdisplay;
  return true;
}

bool Vc4DisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex lock(mutex_);
  if (primary_ >= output_count_ || index >= outputs_[primary_].mode_count) [[unlikely]] return fail(DeviceError::NoMode);
  const Placement placement{primary_, index, 0, 0};
  const DisplayMode& mode = outputs_[primary_].modes[index];
  return show(&placement, 1, mode.hdisplay, mode.vdisplay);
}

void Vc4DisplayDevice::present() {
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (take_dirty(&x, &y, &w, &h) && fb_pitch_ != 0) {
    // The scanout engine does not see the CPU's caches: write the drawn rows back (from the first changed pixel to the last).
    const uint64_t start = uint64_t{y} * fb_pitch_ + uint64_t{x} * kBytesPerPixel;
    const uint64_t end = uint64_t{y + h - 1} * fb_pitch_ + uint64_t{x + w} * kBytesPerPixel;
    const ConstByteView memory = framebuffer_.view();
    if (end <= memory.size() && start < end) driver::dma_clean(memory.subview(start, end - start));
  }
  if (__atomic_load_n(&panicked_, __ATOMIC_ACQUIRE)) return;   // a panic: no locks, no waits
  const uint64_t now = time_.now_us();
  if (now - last_housekeeping_us_ < kHousekeepingIntervalUs) return;
  if (!mutex_.try_lock()) return;   // a mode change is running: its own calls do the work
  last_housekeeping_us_ = now;
  if (!suspended_) {
    backend_.housekeeping();
    if (backend_.take_hotplug()) (void)refresh_locked();
  }
  mutex_.unlock();
}

bool Vc4DisplayDevice::connector_info(uint32_t connector, ConnectorInfo* out) const {
  if (!out || connector >= output_count_) [[unlikely]] return false;
  *out = ConnectorInfo{};
  const Output& o = outputs_[connector];
  out->connected = o.connected;
  out->type = backend_.output_type(connector);
  const char* name = backend_.output_name(connector);
  for (uint32_t i = 0; name && name[i] && i + 1 < sizeof(out->name); ++i) out->name[i] = name[i];
  if (o.mode_count != 0) {
    out->preferred_width = o.modes[o.preferred].hdisplay;
    out->preferred_height = o.modes[o.preferred].vdisplay;
  }
  return true;
}

uint32_t Vc4DisplayDevice::read_edid(uint32_t connector, ByteView out) {
  kernel::ScopedMutex lock(mutex_);
  if (connector >= output_count_ || !outputs_[connector].connected) return 0;
  const ConstByteView edid = backend_.edid(connector);
  const uint64_t bytes = edid.size() < out.size() ? edid.size() : out.size();
  out.first(bytes).copy_from(edid.first(bytes));
  return static_cast<uint32_t>(bytes);
}

bool Vc4DisplayDevice::refresh_connectors() {
  kernel::ScopedMutex lock(mutex_);
  return refresh_locked();
}

bool Vc4DisplayDevice::refresh_locked() {
  if (suspended_) return false;
  (void)backend_.take_hotplug();
  bool changed = false;
  for (uint32_t i = 0; i < output_count_; ++i) changed |= detect_output(i);
  const bool retrain = backend_.take_retrain();
  if (changed) {
    follow_connectors();
  } else if (retrain && active_count_ != 0) {
    // The sink forgot that the output is scrambled: set it up again (12.7 Hotplug).
    (void)apply_current();
  }
  return changed;
}

void Vc4DisplayDevice::follow_connectors() {
  Placement kept[kMaxOutputs];
  uint32_t count = 0;
  for (uint32_t i = 0; i < active_count_; ++i) {
    const Placement& p = active_[i];
    if (outputs_[p.output].connected && p.mode < outputs_[p.output].mode_count) kept[count++] = p;
  }
  if (count == active_count_ && count != 0) return;   // nothing shown was lost
  if (count != 0) {
    // Show what is left: the same picture (the framebuffer keeps its size), without the monitors that went away.
    (void)show(kept, count, fb_width_, fb_height_);
    return;
  }
  if (active_count_ != 0) {
    backend_.disable_all();
    active_count_ = 0;
  }
  for (uint32_t i = 0; i < output_count_; ++i) {
    if (!outputs_[i].connected || outputs_[i].mode_count == 0) continue;
    primary_ = i;
    const Placement placement{i, outputs_[i].preferred, 0, 0};
    const DisplayMode& mode = outputs_[i].modes[placement.mode];
    (void)show(&placement, 1, mode.hdisplay, mode.vdisplay);
    return;
  }
}

bool Vc4DisplayDevice::detect_output(uint32_t output) {
  Output& o = outputs_[output];
  const bool connected = backend_.detect(output);
  DisplayMode found[kMaxOutputModes];
  uint32_t count = 0;
  uint32_t preferred = 0;
  if (connected) {
    DisplayMode listed[kMaxOutputModes];
    const uint32_t listed_count = edid_detailed_modes(backend_.edid(output), ArrayView<DisplayMode>(listed, kMaxOutputModes));
    for (uint32_t i = 0; i < listed_count; ++i) {
      DisplayMode mode = listed[i];
      if (backend_.check_mode(output, mode)) found[count++] = mode;
    }
    if (count == 0) {
      // No usable detailed timing: the output's own modes; the largest the output takes is the preferred one (the tables run small to large).
      for (const DisplayMode& fallback : backend_.fallback_modes(output)) {
        if (count == kMaxOutputModes) break;
        DisplayMode mode = fallback;
        if (backend_.check_mode(output, mode)) found[count++] = mode;
      }
      preferred = count != 0 ? count - 1 : 0;
    }
  }
  bool changed = connected != o.connected || count != o.mode_count;
  for (uint32_t i = 0; !changed && i < count; ++i) changed = !same_timing(found[i], o.modes[i]);
  if (!changed) return false;
  // The current mode stays current if it is still offered.
  uint32_t current = preferred;
  if (o.current < o.mode_count) {
    for (uint32_t i = 0; i < count; ++i)
      if (same_timing(found[i], o.modes[o.current])) current = i;
  }
  // The active configuration names modes by index: move its index along, or mark it lost (past the count).
  for (uint32_t i = 0; i < active_count_; ++i) {
    Placement& p = active_[i];
    if (p.output != output) continue;
    uint32_t moved = kMaxOutputModes;
    for (uint32_t m = 0; p.mode < o.mode_count && m < count; ++m)
      if (same_timing(found[m], o.modes[p.mode])) moved = m;
    p.mode = moved;
  }
  for (uint32_t i = 0; i < count; ++i) o.modes[i] = found[i];
  o.mode_count = count;
  o.preferred = preferred;
  o.current = current;
  o.connected = connected;
  return true;
}

int32_t Vc4DisplayDevice::find_mode(uint32_t output, uint32_t width, uint32_t height, uint32_t refresh_millihz) const {
  if (output >= output_count_) return -1;
  const Output& o = outputs_[output];
  int32_t best = -1;
  uint32_t best_score = 0;
  for (uint32_t i = 0; i < o.mode_count; ++i) {
    const DisplayMode& m = o.modes[i];
    if (m.hdisplay != width || m.vdisplay != height) continue;
    const uint32_t rate = mode_refresh_millihz(m);
    // Without a rate: the preferred mode, else the fastest progressive one. With one: the closest.
    uint32_t score = 0;
    if (refresh_millihz == 0) score = (i == o.preferred ? 0x80000000u : 0) | (m.interlaced ? 0 : 0x40000000u) | (rate & 0x3fffffffu);
    else score = 0xffffffffu - distance(rate, refresh_millihz);
    if (best < 0 || score > best_score) {
      best = static_cast<int32_t>(i);
      best_score = score;
    }
  }
  if (best >= 0 && refresh_millihz != 0 && distance(mode_refresh_millihz(o.modes[best]), refresh_millihz) > kRefreshToleranceMillihz) return -1;
  return best;
}

bool Vc4DisplayDevice::mode_available(uint32_t connector, uint32_t width, uint32_t height) const { return find_mode(connector, width, height, 0) >= 0; }

uint32_t Vc4DisplayDevice::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  if (connector >= output_count_ || !out) return 0;
  const Output& o = outputs_[connector];
  uint32_t n = 0;
  for (uint32_t i = 0; i < o.mode_count && n < capacity; ++i, ++n) {
    out[n].width = o.modes[i].hdisplay;
    out[n].height = o.modes[i].vdisplay;
    out[n].refresh_millihz = mode_refresh_millihz(o.modes[i]);
    out[n].interlaced = o.modes[i].interlaced;
    out[n].preferred = i == o.preferred;
  }
  return n;
}

bool Vc4DisplayDevice::set_refresh(uint32_t connector, uint32_t refresh_millihz) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < active_count_; ++i) {
    if (active_[i].output != connector) continue;
    const DisplayMode& now = outputs_[connector].modes[active_[i].mode];
    const int32_t mode = find_mode(connector, now.hdisplay, now.vdisplay, refresh_millihz);
    if (mode < 0) [[unlikely]] return fail(DeviceError::NoMode);
    Placement changed[kMaxOutputs];
    for (uint32_t j = 0; j < active_count_; ++j) changed[j] = active_[j];
    changed[i].mode = static_cast<uint32_t>(mode);
    return show(changed, active_count_, fb_width_, fb_height_);
  }
  return fail(DeviceError::NoMode);
}

bool Vc4DisplayDevice::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex lock(mutex_);
  const int32_t mode = find_mode(connector, width, height, 0);
  if (mode < 0) [[unlikely]] return fail(DeviceError::NoMode);
  const Placement placement{connector, static_cast<uint32_t>(mode), 0, 0};
  if (!show(&placement, 1, width, height)) [[unlikely]] return false;
  primary_ = connector;
  return true;
}

bool Vc4DisplayDevice::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) {
  kernel::ScopedMutex lock(mutex_);
  if (!placements || count == 0 || count > output_count_ || desktop_width == 0 || desktop_height == 0) [[unlikely]] return fail(DeviceError::BadLayout);
  Placement wanted[kMaxOutputs];
  uint32_t used = 0;   // bit n: connector n placed
  for (uint32_t i = 0; i < count; ++i) {
    const ScanoutPlacement& p = placements[i];
    if (p.connector >= output_count_ || (used & (1u << p.connector))) [[unlikely]] return fail(DeviceError::BadLayout);
    if (p.width > desktop_width || p.height > desktop_height || p.x > desktop_width - p.width || p.y > desktop_height - p.height) [[unlikely]]
      return fail(DeviceError::BadLayout);
    const int32_t mode = find_mode(p.connector, p.width, p.height, 0);
    if (mode < 0) [[unlikely]] return fail(DeviceError::NoMode);
    used |= 1u << p.connector;
    wanted[i] = Placement{p.connector, static_cast<uint32_t>(mode), p.x, p.y};
  }
  if (!show(wanted, count, desktop_width, desktop_height)) [[unlikely]] return false;
  primary_ = wanted[0].output;
  return true;
}

bool Vc4DisplayDevice::build_scanouts(const Placement* placements, uint32_t count, uint64_t bus, uint32_t pitch, uint32_t width, uint32_t height,
                                      Scanout* out) {
  for (uint32_t i = 0; i < count; ++i) {
    const Placement& p = placements[i];
    if (p.output >= output_count_ || p.mode >= outputs_[p.output].mode_count) [[unlikely]] return fail(DeviceError::NoMode);
    const DisplayMode& mode = outputs_[p.output].modes[p.mode];
    if (mode.hdisplay > width || mode.vdisplay > height || p.x > width - mode.hdisplay || p.y > height - mode.vdisplay) [[unlikely]]
      return fail(DeviceError::BadLayout);
    Scanout& s = out[i];
    s.output = p.output;
    s.mode = mode;
    s.plane = PlaneState{};
    s.plane.format = table::Format::Xrgb8888;
    s.plane.layout = Layout::Linear;
    s.plane.fb_width = width;
    s.plane.fb_height = height;
    s.plane.address[0] = bus;
    s.plane.pitch[0] = pitch;
    s.plane.src_x = p.x << 16;
    s.plane.src_y = p.y << 16;
    s.plane.src_w = mode.hdisplay << 16;
    s.plane.src_h = mode.vdisplay << 16;
    s.plane.crtc_x = 0;
    s.plane.crtc_y = 0;
    s.plane.crtc_w = mode.hdisplay;
    s.plane.crtc_h = mode.vdisplay;
    s.plane.blend = BlendMode::None;   // the bottom plane: nothing below it to blend with
  }
  return true;
}

bool Vc4DisplayDevice::show(const Placement* placements, uint32_t count, uint32_t width, uint32_t height) {
  if (count == 0 || count > kMaxOutputs || width == 0 || height == 0 || width > 0xffff || height > 0xffff) [[unlikely]] return fail(DeviceError::BadLayout);
  const uint32_t pitch = framebuffer_pitch(width);
  const bool reuse = framebuffer_.size() != 0 && width == fb_width_ && height == fb_height_;
  driver::DmaBuffer fresh;
  uint64_t bus = framebuffer_bus_;
  if (!reuse) {
    const uint64_t bytes = uint64_t{pitch} * height;
    if (!fresh.allocate(allocator_, bytes, kFramebufferAlignment, driver::DmaZone::Below4G)) [[unlikely]] return fail(DeviceError::OutOfMemory);
    const Optional<uint64_t> address = backend_.scanout_address(fresh.bus(), bytes);
    if (!address) [[unlikely]] return fail(DeviceError::OutsideDmaWindow);
    bus = *address;
    fresh.clean();   // zeroed by allocate(): make the black picture visible
  }
  Scanout scanouts[kMaxOutputs];
  if (!build_scanouts(placements, count, bus, pitch, width, height, scanouts)) [[unlikely]] return false;
  if (!backend_.apply(ArrayView<const Scanout>(scanouts, count))) [[unlikely]] {
    // Everything is off now: show what was shown before, if anything was (the old framebuffer is still there).
    if (active_count_ != 0 && !apply_current()) active_count_ = 0;
    return fail(DeviceError::ModeRefused);
  }
  if (!reuse) {
    set_framebuffer(ByteView(), 0, 0, 0, true);
    framebuffer_ = static_cast<driver::DmaBuffer&&>(fresh);   // the old buffer is freed now: no output reads it any more
    framebuffer_bus_ = bus;
    fb_width_ = width;
    fb_height_ = height;
    fb_pitch_ = pitch;
    set_framebuffer(framebuffer_.view().first(uint64_t{pitch} * height), width, height, pitch, true);
  }
  for (uint32_t i = 0; i < count; ++i) {
    active_[i] = placements[i];
    outputs_[placements[i].output].current = placements[i].mode;
  }
  active_count_ = count;
  error_ = DeviceError::None;
  return true;
}

bool Vc4DisplayDevice::apply_current() {
  if (active_count_ == 0 || framebuffer_.size() == 0) return true;
  Scanout scanouts[kMaxOutputs];
  if (!build_scanouts(active_, active_count_, framebuffer_bus_, fb_pitch_, fb_width_, fb_height_, scanouts)) [[unlikely]] return false;
  if (!backend_.apply(ArrayView<const Scanout>(scanouts, active_count_))) [[unlikely]] return fail(DeviceError::ModeRefused);
  return true;
}

bool Vc4DisplayDevice::output_active(uint32_t output) const {
  for (uint32_t i = 0; i < active_count_; ++i)
    if (active_[i].output == output) return true;
  return false;
}

const DisplayMode* Vc4DisplayDevice::output_mode(uint32_t output) const {
  for (uint32_t i = 0; i < active_count_; ++i)
    if (active_[i].output == output && active_[i].mode < outputs_[output].mode_count) return &outputs_[output].modes[active_[i].mode];
  return nullptr;
}

bool Vc4DisplayDevice::suspend() {
  kernel::ScopedMutex lock(mutex_);
  if (suspended_) return true;
  if (!backend_.suspend()) [[unlikely]] return false;
  suspended_ = true;
  return true;
}

bool Vc4DisplayDevice::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (!suspended_) return true;
  if (!backend_.resume()) [[unlikely]] return false;
  suspended_ = false;
  if (!apply_current()) [[unlikely]] {
    active_count_ = 0;
    return false;
  }
  return true;
}

}  // namespace hardware::vc4_display

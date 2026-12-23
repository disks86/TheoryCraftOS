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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::qcom_display {

namespace {

// INTF PANEL_FORMAT bpc code (5.9): 2 = 6 bits, 3 = 8 bits.
uint8_t panel_bpc_code(uint8_t bpc) { return bpc <= 6 ? 2 : 3; }

}  // namespace

const char* device_error_name(DeviceError error) {
  switch (error) {
    case DeviceError::None: return "none";
    case DeviceError::NotStarted: return "connector not started";
    case DeviceError::NotConnected: return "nothing connected";
    case DeviceError::NoMode: return "no such mode";
    case DeviceError::OutOfMemory: return "framebuffer allocation failed";
    case DeviceError::Output: return "link failed";
    case DeviceError::Scanout: return "display path failed";
  }
  return "unknown";
}

uint32_t qcom_framebuffer_pitch(uint32_t width) {
  return static_cast<uint32_t>(cache_line_round_up(uint64_t{width} * QcomDisplayDevice::kBytesPerPixel));
}

QcomDisplayDevice::QcomDisplayDevice(allocators::IAllocator& allocator, IDisplayOutput& output, IScanout& scanout, driver::ITimeSource& time,
                                     uint8_t controller, const char* name)
    : allocator_(allocator), output_(output), scanout_(scanout), time_(time), controller_(controller), name_(name) {}

QcomDisplayDevice::~QcomDisplayDevice() { shutdown(); }

bool QcomDisplayDevice::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return true;
  output_error_ = output_.start();
  if (output_error_ != DpOutputError::None) [[unlikely]] return fail(DeviceError::NotStarted);
  started_ = true;
  (void)refresh_locked();
  // Nothing connected is not a failure: the monitor is shown when it appears. A connected monitor whose every mode failed is.
  return showing_ || !output_.connected();
}

void QcomDisplayDevice::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  take_down();
  output_.stop();
  started_ = false;
  mode_count_ = 0;
}

bool QcomDisplayDevice::mode_info(uint32_t index, hardware::DisplayMode* out) const {
  if (!out || index >= mode_count_) [[unlikely]] return false;
  out->width = modes_[index].timing.hdisplay;
  out->height = modes_[index].timing.vdisplay;
  return true;
}

bool QcomDisplayDevice::fits(const OutputMode& mode) const {
  return output_.mode_fits(mode) && scanout_.mode_fits(mode.timing, mode.pixel_khz);
}

void QcomDisplayDevice::rebuild_modes() {
  mode_count_ = 0;
  if (!output_.connected()) return;
  OutputMode found[kMaxModes];
  const uint32_t count = edid_detailed_modes(output_.edid(), ArrayView<OutputMode>(found, kMaxModes));
  for (uint32_t i = 0; i < count; ++i)
    if (fits(found[i])) modes_[mode_count_++] = found[i];
  // The fail-safe mode is always offered (every DisplayPort sink and, as CTA-861 format 1, every HDMI sink takes it), also when the
  // EDID is missing or unreadable; not on eDP, whose panel has its own timing.
  const OutputMode failsafe = dp_failsafe_mode();
  bool have_failsafe = false;
  for (uint32_t i = 0; i < mode_count_; ++i)
    have_failsafe |= modes_[i].timing.hdisplay == failsafe.timing.hdisplay && modes_[i].timing.vdisplay == failsafe.timing.vdisplay;
  if (!have_failsafe && mode_count_ < kMaxModes && output_.connector() != OutputConnector::Edp && fits(failsafe)) modes_[mode_count_++] = failsafe;
}

int32_t QcomDisplayDevice::find_mode(uint32_t width, uint32_t height, uint32_t refresh_millihz) const {
  int32_t best = -1;
  uint64_t best_distance = ~uint64_t{0};
  for (uint32_t i = 0; i < mode_count_; ++i) {
    const DisplayMode& t = modes_[i].timing;
    if (t.hdisplay != width || t.vdisplay != height) continue;
    if (refresh_millihz == 0) return static_cast<int32_t>(i);   // the first of that size: the preferred one when it is that size
    const uint64_t rate = uint64_t{t.refresh_hz} * 1000;
    const uint64_t distance = rate > refresh_millihz ? rate - refresh_millihz : refresh_millihz - rate;
    if (distance < best_distance) {
      best_distance = distance;
      best = static_cast<int32_t>(i);
    }
  }
  return best;
}

bool QcomDisplayDevice::bring_up(const OutputMode& mode, driver::DmaBuffer& buffer, uint32_t pitch) {
  output_error_ = output_.enable(mode);
  if (output_error_ != DpOutputError::None) [[unlikely]] return fail(DeviceError::Output);
  ScanoutRequest request;
  request.mode = mode.timing;
  request.pixel_khz = mode.pixel_khz;
  request.type = output_.intf_type();
  request.controller = controller_;
  request.options.wide_bus = output_.wide_bus();
  const uint8_t code = panel_bpc_code(output_.bpc());
  request.panel = PanelFormat{code, code, code, false};
  request.periph_flush = output_.needs_periph_flush();
  request.surface = ScanoutSurface{buffer.bus(), pitch, mode.timing.hdisplay, mode.timing.vdisplay};
  buffer.clean();   // what the CPU wrote (zeros, or the old picture) is in memory before the first fetch
  scanout_error_ = scanout_.enable(request);
  if (scanout_error_ != ScanoutError::None) [[unlikely]] {
    output_.begin_disable();
    output_.end_disable();
    return fail(DeviceError::Scanout);
  }
  return true;
}

void QcomDisplayDevice::take_down() {
  if (!showing_) return;
  // 12.7.5 in reverse (DP: PUSH_IDLE, the DPU INTF off, then the main link off and the sink to D3; HDMI 12.5: the INTF off, then the
  // controller out of HDMI mode and the PHY cut 20 ms later).
  output_.begin_disable();
  scanout_.disable();
  output_.end_disable();
  showing_ = false;
}

bool QcomDisplayDevice::show(uint32_t index) {
  if (index >= mode_count_) [[unlikely]] return fail(DeviceError::NoMode);
  const OutputMode mode = modes_[index];
  const uint32_t width = mode.timing.hdisplay, height = mode.timing.vdisplay;
  const uint32_t pitch = qcom_framebuffer_pitch(width);
  const bool same_size = framebuffer_.valid() && width == fb_width_ && height == fb_height_;
  driver::DmaBuffer fresh;
  // The new buffer before the old one goes: a refused mode leaves the screen as it was. The DPU fetches through 32-bit addresses (9.2).
  if (!same_size && !fresh.allocate(allocator_, uint64_t{pitch} * height, 4096, driver::DmaZone::Below4G)) [[unlikely]]
    return fail(DeviceError::OutOfMemory);
  const bool was_showing = showing_;
  const OutputMode previous = shown_;
  take_down();
  if (bring_up(mode, same_size ? framebuffer_ : fresh, pitch)) {
    if (!same_size) {
      framebuffer_ = static_cast<driver::DmaBuffer&&>(fresh);
      fb_width_ = width, fb_height_ = height, fb_pitch_ = pitch;
      set_framebuffer(framebuffer_.view(), width, height, pitch, true);
    }
    shown_ = mode;
    current_ = index;
    showing_ = true;
    error_ = DeviceError::None;
    return true;
  }
  const DeviceError error = error_;
  const DpOutputError output_error = output_error_;
  const ScanoutError scanout_error = scanout_error_;
  // The previous mode again, on the buffer it had. What is reported stays the refused mode's failure.
  if (was_showing && framebuffer_.valid() && bring_up(previous, framebuffer_, fb_pitch_)) showing_ = true;
  output_error_ = output_error;
  scanout_error_ = scanout_error;
  return fail(error);
}

bool QcomDisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) [[unlikely]] return fail(DeviceError::NotStarted);
  if (showing_ && index == current_) return true;
  return show(index);
}

bool QcomDisplayDevice::refresh_locked() {
  const bool changed = output_.detect();
  if (!changed && (showing_ || !output_.connected())) return false;
  rebuild_modes();
  if (!output_.connected() || mode_count_ == 0) {
    take_down();
    return changed;
  }
  // The mode shown stays when the new list still has it; otherwise the preferred mode (the first) is shown.
  int32_t keep = -1;
  if (showing_) {
    for (uint32_t i = 0; i < mode_count_ && keep < 0; ++i)
      if (modes_[i].pixel_khz == shown_.pixel_khz && modes_[i].timing.hdisplay == shown_.timing.hdisplay &&
          modes_[i].timing.vdisplay == shown_.timing.vdisplay && modes_[i].timing.htotal == shown_.timing.htotal &&
          modes_[i].timing.vtotal == shown_.timing.vtotal)
        keep = static_cast<int32_t>(i);
  }
  if (keep >= 0) {
    current_ = static_cast<uint32_t>(keep);
    return changed;
  }
  (void)show(0);
  return true;
}

bool QcomDisplayDevice::refresh_connectors() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) return false;
  return refresh_locked();
}

void QcomDisplayDevice::service_locked() {
  if (!started_ || suspended_) return;
  const DpServiceResult result = output_.service();
  if (result.connector_changed) {
    if (!output_.connected()) {
      take_down();
      rebuild_modes();
      return;
    }
    // A plug or replug: the sink lost its link state whether or not it is the same monitor. Plan the modes again and show.
    take_down();
    rebuild_modes();
    if (mode_count_ == 0) return;
    const int32_t again = find_mode(shown_.timing.hdisplay, shown_.timing.vdisplay, shown_.timing.refresh_hz * 1000);
    (void)show(again >= 0 && shown_.pixel_khz != 0 ? static_cast<uint32_t>(again) : 0);
    return;
  }
  if (result.link_lost && showing_) (void)show(current_ == 0 ? 0 : current_);   // retraining failed: a full modeset
}

void QcomDisplayDevice::service() {
  kernel::ScopedMutex guard(mutex_);
  service_locked();
}

void QcomDisplayDevice::present() {
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (take_dirty(&x, &y, &w, &h) && fb_pitch_ != 0) {
    // The DPU does not see the CPU's caches: the drawn rows go to memory (from the first changed pixel to the last).
    const uint64_t start = uint64_t{y} * fb_pitch_ + uint64_t{x} * kBytesPerPixel;
    const uint64_t end = uint64_t{y + h - 1} * fb_pitch_ + uint64_t{x + w} * kBytesPerPixel;
    const ConstByteView memory = framebuffer_.view();
    if (end <= memory.size() && start < end) driver::dma_clean(memory.subview(start, end - start));
  }
  if (__atomic_load_n(&panicked_, __ATOMIC_ACQUIRE)) return;   // a panic: no locks, no waits
  const uint64_t now = time_.now_us();
  if (now - last_service_us_ < kServiceIntervalUs) return;
  if (!mutex_.try_lock()) return;   // a mode change is running
  last_service_us_ = now;
  service_locked();
  mutex_.unlock();
}

bool QcomDisplayDevice::connector_info(uint32_t connector, ConnectorInfo* out) const {
  if (!out || connector != 0) [[unlikely]] return false;
  *out = ConnectorInfo{};
  out->connected = output_.connected();
  const OutputConnector kind = output_.connector();
  out->type = kind == OutputConnector::Edp ? ConnectorType::Internal : kind == OutputConnector::Hdmi ? ConnectorType::Hdmi : ConnectorType::DisplayPort;
  const char* label = kind == OutputConnector::Edp ? "eDP-" : kind == OutputConnector::Hdmi ? "HDMI-" : "DP-";
  uint32_t n = 0;
  for (; label[n] != 0 && n + 2 < sizeof(out->name); ++n) out->name[n] = label[n];
  out->name[n] = static_cast<char>('1' + (kind == OutputConnector::DisplayPort ? controller_ % 9 : 0));
  if (mode_count_ != 0) {
    out->preferred_width = modes_[0].timing.hdisplay;
    out->preferred_height = modes_[0].timing.vdisplay;
  }
  return true;
}

uint32_t QcomDisplayDevice::read_edid(uint32_t connector, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (connector != 0) [[unlikely]] return 0;
  const ConstByteView edid = output_.edid();
  const uint64_t bytes = edid.size() < out.size() ? edid.size() : out.size();
  if (bytes == 0) return 0;
  (void)out.first(bytes).copy_from(edid.first(bytes));
  return static_cast<uint32_t>(bytes);
}

bool QcomDisplayDevice::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  return connector == 0 && find_mode(width, height, 0) >= 0;
}

uint32_t QcomDisplayDevice::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  if (connector != 0 || !out) [[unlikely]] return 0;
  uint32_t n = 0;
  for (; n < mode_count_ && n < capacity; ++n) {
    out[n] = MonitorMode{};
    out[n].width = modes_[n].timing.hdisplay;
    out[n].height = modes_[n].timing.vdisplay;
    out[n].refresh_millihz = static_cast<uint32_t>((uint64_t{modes_[n].pixel_khz} * 1'000'000) /
                                                   (uint64_t{modes_[n].timing.htotal} * modes_[n].timing.vtotal));
    out[n].preferred = modes_[n].preferred;
  }
  return n;
}

bool QcomDisplayDevice::set_refresh(uint32_t connector, uint32_t refresh_millihz) {
  kernel::ScopedMutex guard(mutex_);
  if (connector != 0 || !showing_) [[unlikely]] return false;
  const int32_t index = find_mode(shown_.timing.hdisplay, shown_.timing.vdisplay, refresh_millihz);
  if (index < 0) [[unlikely]] return false;
  if (static_cast<uint32_t>(index) == current_) return true;
  return show(static_cast<uint32_t>(index));
}

bool QcomDisplayDevice::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (connector != 0 || !started_ || suspended_) [[unlikely]] return false;
  const int32_t index = find_mode(width, height, 0);
  if (index < 0) [[unlikely]] return fail(DeviceError::NoMode);
  if (showing_ && static_cast<uint32_t>(index) == current_) return true;
  return show(static_cast<uint32_t>(index));
}

bool QcomDisplayDevice::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) return true;
  const bool was_showing = showing_;
  take_down();
  output_.stop();
  showing_ = was_showing;   // remembered for resume(); nothing runs
  suspended_ = true;
  return true;
}

bool QcomDisplayDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !suspended_) return true;
  const bool want = showing_;
  showing_ = false;
  suspended_ = false;
  output_error_ = output_.start();
  if (output_error_ != DpOutputError::None) [[unlikely]] {
    started_ = false;
    return fail(DeviceError::NotStarted);
  }
  (void)output_.detect();
  rebuild_modes();
  if (!want || mode_count_ == 0) return true;   // the monitor went away while asleep: shown when it comes back
  const int32_t again = find_mode(shown_.timing.hdisplay, shown_.timing.vdisplay, shown_.timing.refresh_hz * 1000);
  (void)show(again >= 0 ? static_cast<uint32_t>(again) : 0);
  return true;
}

}  // namespace hardware::qcom_display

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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr uint32_t kRefreshToleranceMillihz = 500;   // 59.94 and 60 Hz are told apart, 60.00 and 60.02 are not

bool same_size(const NvTegraMode& a, const NvTegraMode& b) { return a.hdisplay == b.hdisplay && a.vdisplay == b.vdisplay; }

}  // namespace

const char* display_error_name(NvTegraDisplayError error) {
  switch (error) {
    case NvTegraDisplayError::None: return "none";
    case NvTegraDisplayError::NotConnected: return "nothing connected";
    case NvTegraDisplayError::NoMode: return "no such mode";
    case NvTegraDisplayError::OutOfMemory: return "framebuffer allocation failed";
    case NvTegraDisplayError::Head: return "the head could not be enabled";
    case NvTegraDisplayError::Output: return "the output could not be enabled";
    case NvTegraDisplayError::Window: return "the window could not be set up";
  }
  return "unknown";
}

uint32_t nv_tegra_framebuffer_pitch(uint32_t width) {
  return static_cast<uint32_t>(cache_line_round_up(uint64_t{width} * NvTegraDisplayDevice::kBytesPerPixel));
}

NvTegraDisplayDevice::NvTegraDisplayDevice(allocators::IAllocator& allocator, driver::ITimeSource& time, NvTegraDc& head, const char* name)
    : allocator_(allocator), time_(time), head_(head), name_(name) {}

NvTegraDisplayDevice::~NvTegraDisplayDevice() { shutdown(); }

bool NvTegraDisplayDevice::add_output(INvTegraDisplayOutput& output) {
  kernel::ScopedMutex guard(mutex_);
  if (started_ || output_count_ >= kMaxOutputs) [[unlikely]] return false;
  UniquePointer<Connector> c = UniquePointer<Connector>::make(allocator_, allocator_);
  if (!c) [[unlikely]] return false;
  c->output = &output;
  connectors_[output_count_++] = static_cast<UniquePointer<Connector>&&>(c);
  return true;
}

void NvTegraDisplayDevice::use_shared_domain(NvTegraIovaSpace* space) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) shared_ = space && space->ready() ? space : nullptr;
}

bool NvTegraDisplayDevice::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return true;
  if (output_count_ == 0) [[unlikely]] return fail(NvTegraDisplayError::NotConnected);
  if (head_.nvdisplay()) {
    // 12.4: the head's output LUT, 1025 entries of (v << 32) | (v << 16) | v, in memory the DC reads.
    NvTegraIovaRange* carveout = shared_ ? &shared_->region(NvTegraIovaSpace::Region::Carveout) : nullptr;
    const uint64_t alignment = carveout && carveout->page_bytes() > 4096 ? carveout->page_bytes() : 4096;
    if (!lut_.allocate(allocator_, uint64_t{kLutEntries} * 8, alignment, driver::DmaZone::Below4G)) [[unlikely]] return fail(NvTegraDisplayError::OutOfMemory);
    // In the shared domain the LUT is a kernel allocation: the carveout (9.1).
    if (carveout && !lut_map_.map(*carveout, lut_.bus(), lut_.size(), kIommuRead)) [[unlikely]] {
      lut_.release();
      return fail(NvTegraDisplayError::OutOfMemory);
    }
    ArrayView<uint64_t> entries = lut_.view().first(uint64_t{kLutEntries} * 8).cast<uint64_t>();
    uint32_t i = 0;
    for (uint64_t& entry : entries) {
      const uint64_t v = tables::kDefaultOutputLut[i++];
      entry = v << 32 | v << 16 | v;
    }
    driver::dma_clean(lut_.view());
  }
  started_ = true;
  last_service_us_ = time_.now_us();
  (void)refresh_locked();
  bool any = false;
  for (uint32_t i = 0; i < output_count_; ++i) any |= connectors_[i]->connected;
  // Nothing connected is not a failure: the monitor is shown when it appears. A connected monitor whose every mode failed is.
  return showing() || !any;
}

void NvTegraDisplayDevice::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  take_down();
  set_framebuffer(ByteView(), 0, 0, 0, true);
  framebuffer_map_.reset();
  lut_map_.reset();
  framebuffer_.release();
  lut_.release();
  fb_width_ = fb_height_ = fb_pitch_ = 0;
  for (uint32_t i = 0; i < output_count_; ++i) {
    connectors_[i]->connected = false;
    connectors_[i]->mode_count = 0;
    connectors_[i]->edid.clear();
  }
  started_ = false;
}

bool NvTegraDisplayDevice::mode_info(uint32_t index, hardware::DisplayMode* out) const {
  if (!out || shown_ == kNone || index >= connectors_[shown_]->mode_count) [[unlikely]] return false;
  out->width = connectors_[shown_]->modes[index].mode.hdisplay;
  out->height = connectors_[shown_]->modes[index].mode.vdisplay;
  return true;
}

const NvTegraSinkMode* NvTegraDisplayDevice::mode(uint32_t connector, uint32_t index) const {
  if (connector >= output_count_ || index >= connectors_[connector]->mode_count) [[unlikely]] return nullptr;
  return &connectors_[connector]->modes[index];
}

bool NvTegraDisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_ || shown_ == kNone) [[unlikely]] return fail(NvTegraDisplayError::NotConnected);
  if (index >= connectors_[shown_]->mode_count) [[unlikely]] return fail(NvTegraDisplayError::NoMode);
  if (index == current_) return true;
  return show(shown_, index);
}

void NvTegraDisplayDevice::present() {
  if (__atomic_load_n(&panicked_, __ATOMIC_ACQUIRE)) {
    // Nothing else runs: no lock, no connector work; the whole visible buffer goes out of the caches.
    driver::dma_clean(framebuffer_.view());
    return;
  }
  kernel::ScopedMutex guard(mutex_);
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (fb_pitch_ != 0 && take_dirty(&x, &y, &w, &h)) {
    ByteView rows;
    if (framebuffer_.view().try_subview(uint64_t{y} * fb_pitch_, uint64_t{h} * fb_pitch_, &rows)) driver::dma_clean(rows);
  }
  if (time_.now_us() - last_service_us_ >= kServiceIntervalUs) service_locked();
}

void NvTegraDisplayDevice::service() {
  kernel::ScopedMutex guard(mutex_);
  service_locked();
}

void NvTegraDisplayDevice::service_locked() {
  last_service_us_ = time_.now_us();
  if (!started_ || suspended_) return;
  for (uint32_t i = 0; i < output_count_; ++i) connectors_[i]->output->poll();
  (void)refresh_locked();
}

bool NvTegraDisplayDevice::refresh_locked() {
  bool changed = false;
  for (uint32_t i = 0; i < output_count_; ++i) {
    Connector& c = *connectors_[i];
    const bool connected = c.output->detect();
    if (!connected) {
      if (c.connected) {
        changed = true;
        if (shown_ == i) take_down();
        c.connected = false;
        c.edid.clear();
        c.mode_count = 0;
      }
      continue;
    }
    if (c.connected) continue;   // the same monitor: the EDID is read once per plug
    changed = true;
    c.connected = true;
    const bool dp = c.output->connector_type() != ConnectorType::Hdmi;
    if (!c.output->read_edid(&c.edid) || !parse_sink(c.edid.view(), dp, &c.sink)) {
      // No usable EDID: the sink is driven as the lowest common denominator (8 bpc, DVI on HDMI), in the fail-safe mode where the protocol has one.
      c.edid.clear();
      c.sink = NvTegraSinkInfo();
    }
    rebuild_modes(c);
  }
  if (!showing()) show_first_connected();
  return changed;
}

void NvTegraDisplayDevice::rebuild_modes(Connector& c) {
  c.mode_count = 0;
  for (uint32_t i = 0; i < c.sink.mode_count && c.mode_count < kMaxModes; ++i) {
    if (c.output->supports(c.sink.modes[i].mode, c.sink)) c.modes[c.mode_count++] = c.sink.modes[i];
  }
  if (c.output->offers_failsafe() && c.mode_count < kMaxModes) {
    const NvTegraMode safe = failsafe_mode();
    bool have = false;
    for (uint32_t i = 0; i < c.mode_count; ++i) have |= same_size(c.modes[i].mode, safe);
    if (!have && c.output->supports(safe, c.sink)) {
      NvTegraSinkMode& m = c.modes[c.mode_count++];
      m.mode = safe;
      m.refresh_millihz = mode_refresh_millihz(safe);
      m.preferred = false;
    }
  }
}

void NvTegraDisplayDevice::show_first_connected() {
  for (uint32_t i = 0; i < output_count_; ++i) {
    const Connector& c = *connectors_[i];
    if (!c.connected || c.mode_count == 0) continue;
    // The preferred mode, else the first; then each other mode in turn until one comes up.
    uint32_t first = 0;
    for (uint32_t m = 0; m < c.mode_count; ++m) {
      if (c.modes[m].preferred) {
        first = m;
        break;
      }
    }
    if (show(i, first)) return;
    for (uint32_t m = 0; m < c.mode_count; ++m) {
      if (m != first && show(i, m)) return;
    }
  }
}

int32_t NvTegraDisplayDevice::find_mode(const Connector& c, uint32_t width, uint32_t height, uint32_t refresh_millihz) const {
  int32_t best = -1;
  for (uint32_t i = 0; i < c.mode_count; ++i) {
    const NvTegraSinkMode& m = c.modes[i];
    if (m.mode.hdisplay != width || m.mode.vdisplay != height) continue;
    if (refresh_millihz != 0) {
      const uint32_t r = m.refresh_millihz;
      const uint32_t difference = r > refresh_millihz ? r - refresh_millihz : refresh_millihz - r;
      if (difference <= kRefreshToleranceMillihz) return static_cast<int32_t>(i);
      continue;
    }
    if (m.preferred) return static_cast<int32_t>(i);
    if (best < 0 || m.refresh_millihz > c.modes[best].refresh_millihz) best = static_cast<int32_t>(i);
  }
  return best;
}

bool NvTegraDisplayDevice::show(uint32_t connector, uint32_t index) {
  Connector& c = *connectors_[connector];
  if (!c.connected) [[unlikely]] return fail(NvTegraDisplayError::NotConnected);
  if (index >= c.mode_count) [[unlikely]] return fail(NvTegraDisplayError::NoMode);
  const NvTegraMode mode = c.modes[index].mode;
  const uint32_t pitch = nv_tegra_framebuffer_pitch(mode.hdisplay);
  // The DC fetches 32-bit addresses on Tegra20-114 (9.3): the framebuffer lies below 4 GiB on every chip.
  // In the shared domain it is mapped where the GEM objects go (it is a scanout buffer, as theirs are; 9.1), on an IOMMU page.
  NvTegraIovaRange* buffers = shared_ ? &shared_->region(NvTegraIovaSpace::Region::Buffers) : nullptr;
  const uint64_t alignment = buffers && buffers->page_bytes() > 4096 ? buffers->page_bytes() : 4096;
  driver::DmaBuffer fresh;
  if (!fresh.allocate(allocator_, uint64_t{pitch} * mode.vdisplay, alignment, driver::DmaZone::Below4G)) [[unlikely]] return fail(NvTegraDisplayError::OutOfMemory);
  NvTegraIovaMapping fresh_map;
  if (buffers && !fresh_map.map(*buffers, fresh.bus(), fresh.size(), kIommuRead)) [[unlikely]] return fail(NvTegraDisplayError::OutOfMemory);
  const uint64_t fresh_address = fresh_map.mapped() ? fresh_map.iova() : fresh.bus();
  const uint32_t previous = shown_, previous_index = current_;
  take_down();
  if (bring_up(c, mode, fresh_address, pitch)) {
    framebuffer_map_.reset();   // (the head reads the new one now; the old mapping goes before its memory)
    framebuffer_ = static_cast<driver::DmaBuffer&&>(fresh);
    framebuffer_map_ = static_cast<NvTegraIovaMapping&&>(fresh_map);
    fb_width_ = mode.hdisplay;
    fb_height_ = mode.vdisplay;
    fb_pitch_ = pitch;
    set_framebuffer(framebuffer_.view(), fb_width_, fb_height_, fb_pitch_, true);
    driver::dma_clean(framebuffer_.view());
    shown_ = connector;
    current_ = index;
    error_ = NvTegraDisplayError::None;
    errno_ = 0;
    return true;
  }
  // Undo: the previous mode on the previous connector, over the framebuffer that is still there.
  const NvTegraDisplayError error = error_;
  const int code = errno_;
  if (previous != kNone && framebuffer_.view().size() != 0) {
    Connector& p = *connectors_[previous];
    if (p.connected && previous_index < p.mode_count && bring_up(p, p.modes[previous_index].mode, framebuffer_address(), fb_pitch_)) {
      shown_ = previous;
      current_ = previous_index;
    }
  }
  return fail(error, code);
}

bool NvTegraDisplayDevice::bring_up(Connector& c, const NvTegraMode& mode, uint64_t address, uint32_t pitch) {
  INvTegraDisplayOutput& output = *c.output;
  int e = head_.enable(mode, output.dc_clock(mode), output.dc_output());
  if (e != 0) [[unlikely]] return fail(NvTegraDisplayError::Head, e);
  e = output.enable(head_, mode, c.sink, head_.nvdisplay() ? lut_address() : 0);
  if (e != 0) [[unlikely]] {
    (void)head_.disable();
    failed_output_ = &output;
    return fail(NvTegraDisplayError::Output, e);
  }
  NvTegraPlane plane;
  plane.fourcc = tables::fourcc::kXrgb8888;
  plane.modifier = kModifierLinear;
  plane.address[0] = address;
  plane.pitch[0] = pitch;
  plane.src_w = plane.dst_w = mode.hdisplay;
  plane.src_h = plane.dst_h = mode.vdisplay;
  e = head_.set_window(0, plane);
  if (e != 0) [[unlikely]] {
    (void)output.disable();
    (void)head_.disable();
    return fail(NvTegraDisplayError::Window, e);
  }
  shown_mode_ = mode;
  return true;
}

void NvTegraDisplayDevice::take_down() {
  if (shown_ == kNone) return;
  if (head_.window_enabled(0)) (void)head_.disable_window(0);
  (void)connectors_[shown_]->output->disable();
  (void)head_.disable();
  shown_ = kNone;
  current_ = 0;
}

bool NvTegraDisplayDevice::connector_info(uint32_t connector, ConnectorInfo* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (!out || connector >= output_count_) [[unlikely]] return false;
  const Connector& c = *connectors_[connector];
  *out = ConnectorInfo{};
  out->connected = c.connected;
  out->type = c.output->connector_type();
  const char* label = c.output->connector_name();
  for (uint32_t n = 0; label && label[n] != 0 && n + 1 < sizeof(out->name); ++n) out->name[n] = label[n];
  for (uint32_t m = 0; m < c.mode_count; ++m) {
    if (c.modes[m].preferred || m == 0) {
      out->preferred_width = c.modes[m].mode.hdisplay;
      out->preferred_height = c.modes[m].mode.vdisplay;
      if (c.modes[m].preferred) break;
    }
  }
  return true;
}

uint32_t NvTegraDisplayDevice::read_edid(uint32_t connector, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (connector >= output_count_) [[unlikely]] return 0;
  const Connector& c = *connectors_[connector];
  if (!c.connected) return 0;
  const uint64_t n = c.edid.size() < out.size() ? c.edid.size() : out.size();
  (void)out.first(n).copy_from(c.edid.view().first(n));
  return static_cast<uint32_t>(n);
}

bool NvTegraDisplayDevice::refresh_connectors() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) return false;
  return refresh_locked();
}

bool NvTegraDisplayDevice::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  kernel::ScopedMutex guard(mutex_);
  if (connector >= output_count_) [[unlikely]] return false;
  const Connector& c = *connectors_[connector];
  for (uint32_t i = 0; i < c.mode_count; ++i) {
    if (c.modes[i].mode.hdisplay == width && c.modes[i].mode.vdisplay == height) return true;
  }
  return false;
}

uint32_t NvTegraDisplayDevice::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  kernel::ScopedMutex guard(mutex_);
  if (connector >= output_count_ || !out) return 0;
  const Connector& c = *connectors_[connector];
  uint32_t n = 0;
  for (uint32_t i = 0; i < c.mode_count && n < capacity; ++i, ++n) {
    out[n] = MonitorMode{};
    out[n].width = c.modes[i].mode.hdisplay;
    out[n].height = c.modes[i].mode.vdisplay;
    out[n].refresh_millihz = c.modes[i].refresh_millihz;
    out[n].preferred = c.modes[i].preferred;
  }
  return n;
}

bool NvTegraDisplayDevice::set_refresh(uint32_t connector, uint32_t refresh_millihz) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_ || connector != shown_) [[unlikely]] return fail(NvTegraDisplayError::NotConnected);
  const int32_t index = find_mode(*connectors_[connector], shown_mode_.hdisplay, shown_mode_.vdisplay, refresh_millihz);
  if (index < 0) [[unlikely]] return fail(NvTegraDisplayError::NoMode);
  if (static_cast<uint32_t>(index) == current_) return true;
  return show(connector, static_cast<uint32_t>(index));
}

bool NvTegraDisplayDevice::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_ || connector >= output_count_) [[unlikely]] return fail(NvTegraDisplayError::NotConnected);
  const int32_t index = find_mode(*connectors_[connector], width, height, 0);
  if (index < 0) [[unlikely]] return fail(NvTegraDisplayError::NoMode);
  if (connector == shown_ && static_cast<uint32_t>(index) == current_) return true;
  return show(connector, static_cast<uint32_t>(index));
}

void NvTegraDisplayDevice::suspend() {
  kernel::ScopedMutex guard(mutex_);
  suspended_ = true;
}

void NvTegraDisplayDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  suspended_ = false;
  last_service_us_ = time_.now_us();
}

}  // namespace hardware::nv_tegra

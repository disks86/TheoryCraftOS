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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

namespace {
constexpr uint64_t kPage = 4096;
constexpr bool span_ok(uint32_t start, uint32_t length, uint32_t limit) { return start <= limit && length <= limit - start; }
// "Virtual-<n>", n from 1, as the connectors of a virtual display are usually named.
void connector_name(uint32_t index, char (&out)[16]) {
  constexpr char kPrefix[] = "Virtual-";
  uint32_t at = 0;
  for (char c : kPrefix) {
    if (c == 0) break;
    out[at++] = c;
  }
  const uint32_t n = index + 1;   // at most 16: two digits
  if (n >= 10) out[at++] = static_cast<char>('0' + n / 10);
  out[at++] = static_cast<char>('0' + n % 10);
  out[at] = 0;
}
}  // namespace

// ---------------------------------------------------------------- modes

uint32_t VgpuDisplay::primary_locked() const {
  const uint32_t count = device_.scanout_count();
  for (uint32_t s = 0; s < count; ++s) {
    VgpuScanout record;
    if (device_.scanout(s, &record) && record.enabled) return s;
  }
  return 0;
}

void VgpuDisplay::rebuild_modes_locked() {
  VgpuScanout record;
  mode_count_ = device_.scanout(primary_locked(), &record) ? vgpu_build_modes(record, ArrayView<MonitorMode>(modes_)) : 0;
}

uint32_t VgpuDisplay::mode_count() const {
  kernel::ScopedMutex guard(lock_);
  return mode_count_;
}

bool VgpuDisplay::mode_info(uint32_t index, DisplayMode* out) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= mode_count_) return false;
  out->width = modes_[index].width;
  out->height = modes_[index].height;
  return true;
}

uint32_t VgpuDisplay::current_mode() const {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < mode_count_; ++i)
    if (modes_[i].width == fb_width_ && modes_[i].height == fb_height_) return i;
  return 0;
}

// ---------------------------------------------------------------- showing a picture

VgpuStatus VgpuDisplay::send_layout_locked(uint32_t id) {
  const uint32_t count = device_.scanout_count();
  VgpuStatus status = VgpuStatus::Ok;
  for (uint32_t s = 0; s < count; ++s) {
    VgpuStatus one = VgpuStatus::Ok;
    if (layout_[s].active && id != 0) one = resources_.set_scanout(s, id, layout_[s].rect);
    else if (resources_.shown(s) != 0) one = resources_.disable_scanout(s);
    if (one != VgpuStatus::Ok) [[unlikely]] status = one;
  }
  return status;
}

bool VgpuDisplay::show_locked(uint32_t desktop_width, uint32_t desktop_height, const Placement (&layout)[kMaxScanouts]) {
  if (!device_.running() || suspended_ || !vgpu_mode_size_ok(desktop_width, desktop_height)) [[unlikely]] return false;
  const uint32_t count = device_.scanout_count();
  uint32_t active = 0;
  for (uint32_t s = 0; s < kMaxScanouts; ++s) {
    if (!layout[s].active) continue;
    const VgpuRect& r = layout[s].rect;
    const bool ok = s < count && r.width >= VgpuResources::kMinScanout && r.height >= VgpuResources::kMinScanout &&
                    span_ok(r.x, r.width, desktop_width) && span_ok(r.y, r.height, desktop_height);
    if (!ok) [[unlikely]] return false;
    ++active;
  }
  if (active == 0) [[unlikely]] return false;
  // Room to keep both buffers if the device stops answering in the middle (they may not be freed under it).
  if (!resources_.can_retire(2)) [[unlikely]] return false;

  const uint64_t pitch = uint64_t{desktop_width} * VgpuResources::kBytesPerPixel;
  const uint64_t bytes = (pitch * desktop_height + kPage - 1) & ~(kPage - 1);   // (at most 8192 x 8192 x 4: no wrap)
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, bytes, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  const uint32_t id = resources_.allocate_id();
  if (id == 0) [[unlikely]] return false;
  const VgpuMemoryEntry entry{memory.bus(), static_cast<uint32_t>(bytes)};
  const VgpuStatus created =
      resources_.create_2d_backed(id, kFormatB8g8r8x8Unorm, desktop_width, desktop_height, ArrayView<const VgpuMemoryEntry>(&entry, 1));
  if (created != VgpuStatus::Ok) [[unlikely]] {
    if (created == VgpuStatus::Timeout) (void)resources_.retire(static_cast<driver::DmaBuffer&&>(memory));
    return false;
  }
  // Point the scanouts at the new picture; a scanout left out is disabled.
  Placement previous[kMaxScanouts];
  for (uint32_t s = 0; s < kMaxScanouts; ++s) {
    previous[s] = layout_[s];
    layout_[s] = layout[s];
  }
  if (send_layout_locked(id) != VgpuStatus::Ok) [[unlikely]] {
    // Back to the old picture, and the new resource away again (its UNREF disables whatever already shows it).
    for (uint32_t s = 0; s < kMaxScanouts; ++s) layout_[s] = previous[s];
    (void)send_layout_locked(fb_id_);
    if (resources_.unref(id) == VgpuStatus::Timeout) [[unlikely]] (void)resources_.retire(static_cast<driver::DmaBuffer&&>(memory));
    return false;
  }
  // The old picture goes only now that no scanout shows it; its memory once UNREF was answered.
  if (fb_id_ != 0) {
    const VgpuStatus dropped = resources_.unref(fb_id_);
    if (dropped == VgpuStatus::Timeout || dropped == VgpuStatus::NotRunning) [[unlikely]]
      (void)resources_.retire(static_cast<driver::DmaBuffer&&>(framebuffer_));
  }
  framebuffer_ = static_cast<driver::DmaBuffer&&>(memory);
  fb_id_ = id;
  fb_width_ = desktop_width;
  fb_height_ = desktop_height;
  set_framebuffer(framebuffer_.view().first(pitch * desktop_height), desktop_width, desktop_height, static_cast<uint32_t>(pitch), true);
  mark_all_dirty();
  present_locked();
  return true;
}

bool VgpuDisplay::show_one_locked(uint32_t connector, uint32_t width, uint32_t height) {
  if (connector >= device_.scanout_count()) [[unlikely]] return false;
  Placement layout[kMaxScanouts];
  layout[connector].active = true;
  layout[connector].rect = VgpuRect{0, 0, width, height};
  return show_locked(width, height, layout);
}

bool VgpuDisplay::initialize() {
  kernel::ScopedMutex guard(lock_);
  if (fb_id_ != 0) return true;
  if (!device_.running() || device_.scanout_count() == 0) [[unlikely]] return false;
  seen_generation_ = device_.display_generation();
  rebuild_modes_locked();
  const uint32_t primary = primary_locked();
  for (uint32_t i = 0; i < mode_count_; ++i)   // preferred first; a mode whose memory cannot be had gives way to the next (smaller) ones
    if (show_one_locked(primary, modes_[i].width, modes_[i].height)) return true;
  return false;
}

bool VgpuDisplay::set_mode(uint32_t index) {
  kernel::ScopedMutex guard(lock_);
  if (index >= mode_count_) [[unlikely]] return false;
  return show_one_locked(primary_locked(), modes_[index].width, modes_[index].height);
}

void VgpuDisplay::present_locked() {
  if (fb_id_ == 0 || suspended_) return;
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (!take_dirty(&x, &y, &w, &h)) return;
  framebuffer_.clean();   // the CPU drew, the device reads (a no-op on coherent machines)
  const VgpuStatus status = resources_.present(fb_id_, fb_width_, VgpuRect{x, y, w, h});
  if (status != VgpuStatus::Ok) [[unlikely]] {
    __atomic_fetch_add(&present_errors_, 1u, __ATOMIC_RELAXED);
    mark_all_dirty();   // nothing is lost: the next present sends everything
  }
}

void VgpuDisplay::present() {
  kernel::ScopedMutex guard(lock_);
  present_locked();
}

void VgpuDisplay::shutdown() {
  kernel::ScopedMutex guard(lock_);
  cursor_.release();
  if (device_.running()) {
    for (Placement& p : layout_) p.active = false;
    (void)send_layout_locked(0);
  }
  if (fb_id_ != 0) {
    const VgpuStatus dropped = device_.running() ? resources_.unref(fb_id_) : VgpuStatus::NotRunning;
    if (dropped == VgpuStatus::Timeout) [[unlikely]] (void)resources_.retire(static_cast<driver::DmaBuffer&&>(framebuffer_));
  }
  fb_id_ = 0;
  fb_width_ = fb_height_ = 0;
  set_framebuffer(ByteView(), 0, 0, 0, true);
  // Answered (or the device was reset): the device holds none of this memory. After a timeout it was retired above.
  framebuffer_.release();
}

// ---------------------------------------------------------------- connectors

bool VgpuDisplay::connector_info(uint32_t connector, ConnectorInfo* out) const {
  VgpuScanout record;
  if (!device_.scanout(connector, &record)) return false;
  *out = ConnectorInfo();
  out->connected = record.enabled;
  out->type = ConnectorType::Virtual;
  connector_name(connector, out->name);
  out->preferred_width = record.enabled ? record.width : 0;
  out->preferred_height = record.enabled ? record.height : 0;
  return true;
}

uint32_t VgpuDisplay::read_edid(uint32_t connector, ByteView out) {
  VgpuScanout record;
  if (!device_.scanout(connector, &record) || !record.enabled || record.edid_bytes == 0) return 0;
  const uint32_t bytes = record.edid_bytes < out.size() ? record.edid_bytes : static_cast<uint32_t>(out.size());
  out.first(bytes).copy_from(ConstByteView(record.edid, bytes));
  return bytes;
}

bool VgpuDisplay::refresh_connectors() {
  device_.poll();   // where no line and no thread deliver the configuration interrupt, look now
  kernel::ScopedMutex guard(lock_);
  const uint32_t generation = device_.display_generation();
  if (generation == seen_generation_) return false;
  seen_generation_ = generation;
  rebuild_modes_locked();
  return true;
}

bool VgpuDisplay::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  return connector < device_.scanout_count() && vgpu_mode_size_ok(width, height);
}

uint32_t VgpuDisplay::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  VgpuScanout record;
  if (!out || capacity == 0 || !device_.scanout(connector, &record)) return 0;
  return vgpu_build_modes(record, ArrayView<MonitorMode>(out, capacity));
}

bool VgpuDisplay::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(lock_);
  return show_one_locked(connector, width, height);
}

bool VgpuDisplay::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) {
  if (!placements || count == 0 || count > kMaxScanouts) [[unlikely]] return false;
  Placement layout[kMaxScanouts];
  for (const ScanoutPlacement& p : ArrayView<const ScanoutPlacement>(placements, count)) {
    if (p.connector >= kMaxScanouts || layout[p.connector].active) [[unlikely]] return false;   // out of range, or named twice
    layout[p.connector].active = true;
    layout[p.connector].rect = VgpuRect{p.x, p.y, p.width, p.height};
  }
  kernel::ScopedMutex guard(lock_);
  return show_locked(desktop_width, desktop_height, layout);
}

// ---------------------------------------------------------------- cursor

VgpuStatus VgpuDisplay::set_cursor(ArrayView<const uint32_t> pixels, uint32_t hot_x, uint32_t hot_y, uint32_t connector, int32_t x, int32_t y) {
  kernel::ScopedMutex guard(lock_);
  if (suspended_) [[unlikely]] return VgpuStatus::NotRunning;
  return cursor_.set_image(pixels, hot_x, hot_y, connector, x, y);
}

VgpuStatus VgpuDisplay::move_cursor(uint32_t connector, int32_t x, int32_t y) {
  kernel::ScopedMutex guard(lock_);
  if (suspended_) [[unlikely]] return VgpuStatus::NotRunning;
  return cursor_.move(connector, x, y);
}

VgpuStatus VgpuDisplay::hide_cursor() {
  kernel::ScopedMutex guard(lock_);
  if (suspended_) [[unlikely]] return VgpuStatus::NotRunning;
  return cursor_.hide();
}

// ---------------------------------------------------------------- power

void VgpuDisplay::suspend_display() {
  kernel::ScopedMutex guard(lock_);
  if (suspended_) return;
  // Section 15: planes and CRTCs off first (the cursor plane, then every scanout).
  cursor_was_visible_ = cursor_.visible();
  if (cursor_was_visible_) (void)cursor_.hide();
  const uint32_t count = device_.scanout_count();
  for (uint32_t s = 0; s < count; ++s)
    if (resources_.shown(s) != 0) (void)resources_.disable_scanout(s);
  suspended_ = true;
}

void VgpuDisplay::restore_display() {
  kernel::ScopedMutex guard(lock_);
  if (!suspended_) return;
  suspended_ = false;
  (void)send_layout_locked(fb_id_);
  if (cursor_was_visible_) (void)cursor_.show();
  mark_all_dirty();
  present_locked();
}

void VgpuDisplay::device_reset() {
  kernel::ScopedMutex guard(lock_);
  resources_.device_reset();   // the held tables and backings are free to go now; nothing is shown
  cursor_.device_reset();
}

bool VgpuDisplay::resume_display() {
  kernel::ScopedMutex guard(lock_);
  if (!device_.running()) [[unlikely]] return false;
  suspended_ = false;
  seen_generation_ = device_.display_generation();
  rebuild_modes_locked();
  bool ok = true;
  if (fb_id_ != 0) {
    // Section 15: the same resource ID, from the unit's own record; the memory still holds the picture.
    const VgpuMemoryEntry entry{framebuffer_.bus(), static_cast<uint32_t>(framebuffer_.size())};
    const VgpuStatus created =
        resources_.create_2d_backed(fb_id_, kFormatB8g8r8x8Unorm, fb_width_, fb_height_, ArrayView<const VgpuMemoryEntry>(&entry, 1));
    if (created == VgpuStatus::Ok) {
      // A scanout the resumed device no longer has is left out.
      for (uint32_t s = device_.scanout_count(); s < kMaxScanouts; ++s) layout_[s].active = false;
      ok = send_layout_locked(fb_id_) == VgpuStatus::Ok;
      mark_all_dirty();
      present_locked();
    } else {
      ok = false;
    }
  }
  if (cursor_.has_image()) {
    if (cursor_.restore() != VgpuStatus::Ok) [[unlikely]] ok = false;
    else if (cursor_was_visible_ && cursor_.show() != VgpuStatus::Ok) [[unlikely]] ok = false;
  }
  cursor_was_visible_ = false;
  return ok;
}

}  // namespace hardware::virtio_gpu

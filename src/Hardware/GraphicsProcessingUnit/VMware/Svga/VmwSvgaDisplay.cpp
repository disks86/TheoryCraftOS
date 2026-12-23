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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t page_round(uint64_t bytes) { return (bytes + kScreenPageBytes - 1) & ~uint64_t{kScreenPageBytes - 1}; }

struct Span {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
// The part of desktop rectangle `r` on screen `s`, in desktop coordinates; false if they do not meet.
bool intersect(const VmwSvgaScreen& s, const Span& r, Span* out) {
  const uint64_t sx = uint32_t(s.x), sy = uint32_t(s.y);
  const uint64_t x0 = r.x > sx ? r.x : sx, y0 = r.y > sy ? r.y : sy;
  const uint64_t rx1 = uint64_t{r.x} + r.width, ry1 = uint64_t{r.y} + r.height, sx1 = sx + s.width, sy1 = sy + s.height;
  const uint64_t x1 = rx1 < sx1 ? rx1 : sx1, y1 = ry1 < sy1 ? ry1 : sy1;
  if (x0 >= x1 || y0 >= y1) return false;
  out->x = static_cast<uint32_t>(x0);
  out->y = static_cast<uint32_t>(y0);
  out->width = static_cast<uint32_t>(x1 - x0);
  out->height = static_cast<uint32_t>(y1 - y0);
  return true;
}
}  // namespace

VmwSvgaDisplay::VmwSvgaDisplay(allocators::IAllocator& allocator, const VmwSvgaDisplayParts& parts)
    : parts_(parts), backend_(parts.info != nullptr ? parts.info->backend : DisplayBackend::LegacyUnit), picture_(allocator) {
  if (parts_.info != nullptr) {
    limits_ = display_limits(*parts_.info);
    units_ = limits_.units;
    // The VRAM view is never larger than the device's VRAM (the BAR may be larger, 4).
    if (parts_.vram.size() > parts_.info->vram_bytes) parts_.vram = parts_.vram.first(parts_.info->vram_bytes);
    limits_.vram_bytes = parts_.vram.size();
    set_video_memory_total(parts_.info->vram_bytes);
  }
}

bool VmwSvgaDisplay::shown() const {
  kernel::ScopedMutex guard(lock_);
  return shown_;
}

bool VmwSvgaDisplay::suspended() const {
  kernel::ScopedMutex guard(lock_);
  return suspended_;
}

ByteView VmwSvgaDisplay::picture() const {
  kernel::ScopedMutex guard(lock_);
  return shown_ ? picture_view_ : ByteView();
}

VmwSvgaScreen VmwSvgaDisplay::screen(uint32_t unit) const {
  kernel::ScopedMutex guard(lock_);
  return unit < kMaxDisplayUnits ? layout_[unit] : VmwSvgaScreen{};
}

void VmwSvgaDisplay::rebuild_modes_locked() {
  const VmwSvgaDeviceInfo& info = *parts_.info;
  uint32_t w = info.initial_width, h = info.initial_height;
  mode_count_ = list_modes(limits_, w, h, modes_, kMaxModes);
  // Without memory for a mode on the back end it is not offered.
  uint32_t kept = 0;
  for (uint32_t i = 0; i < mode_count_; ++i) {
    Layout one = {};
    one[0].active = true;
    one[0].width = modes_[i].width;
    one[0].height = modes_[i].height;
    if (memory_fits(one, modes_[i].width, modes_[i].height)) modes_[kept++] = modes_[i];
  }
  mode_count_ = kept;
}

bool VmwSvgaDisplay::memory_fits(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height) const {
  const uint64_t picture = uint64_t{desktop_width} * kDisplayBytesPerPixel * desktop_height;
  switch (backend_) {
    case DisplayBackend::LegacyUnit:
      // Linux's rule (12.2): pitch * height < VRAM.
      return picture < limits_.vram_bytes;
    case DisplayBackend::ScreenObjects: {
      uint64_t need = page_round(picture);
      for (const VmwSvgaScreen& s : layout)
        if (s.active) need += page_round(uint64_t{s.width} * kDisplayBytesPerPixel * s.height);
      return need <= limits_.vram_bytes;
    }
    case DisplayBackend::ScreenTargets: return picture <= UINT32_MAX;   // guest memory; the allocation itself decides
  }
  return false;
}

bool VmwSvgaDisplay::layout_ok(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height) const {
  if (desktop_width == 0 || desktop_height == 0 || desktop_width > UINT32_MAX / kDisplayBytesPerPixel) [[unlikely]] return false;
  if (check_layout(limits_, ArrayView<const VmwSvgaScreen>(layout, kMaxDisplayUnits)) != LayoutStatus::Ok) [[unlikely]] return false;
  for (const VmwSvgaScreen& s : layout) {
    if (!s.active) continue;
    if (uint64_t(uint32_t(s.x)) + s.width > desktop_width || uint64_t(uint32_t(s.y)) + s.height > desktop_height) [[unlikely]] return false;
  }
  return memory_fits(layout, desktop_width, desktop_height);
}

bool VmwSvgaDisplay::take_down_locked() {
  bool all = true;
  for (uint32_t unit = 0; unit < kMaxDisplayUnits; ++unit) {
    if (backend_ == DisplayBackend::ScreenObjects && parts_.screen_objects->defined(unit))
      all &= parts_.screen_objects->destroy(unit) == ScreenStatus::Ok;
    if (backend_ == DisplayBackend::ScreenTargets && parts_.screen_targets->defined(unit))
      all &= parts_.screen_targets->destroy(unit) == TargetStatus::Ok;
  }
  return all;
}

bool VmwSvgaDisplay::show_backend_locked(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height) {
  const uint32_t pitch = desktop_width * kDisplayBytesPerPixel;
  const uint64_t picture_bytes = uint64_t{pitch} * desktop_height;
  switch (backend_) {
    case DisplayBackend::LegacyUnit: {
      LegacyFramebuffer fb;
      const LegacyStatus st =
          parts_.legacy->set_mode(desktop_width, desktop_height, pitch, ArrayView<const VmwSvgaScreen>(layout, units_), &fb);
      if (st != LegacyStatus::Ok || !fb.written) [[unlikely]] return false;
      ByteView memory = parts_.vram.subview(fb.offset, uint64_t{fb.pitch} * fb.height);
      if (memory.size() != uint64_t{fb.pitch} * fb.height) [[unlikely]] return false;
      memory.fill(0);
      set_framebuffer(memory, fb.width, fb.height, fb.pitch, fb.bgr);
      picture_view_ = memory;
      picture_pitch_ = fb.pitch;
      return true;
    }
    case DisplayBackend::ScreenObjects: {
      // The device owns the old backing stores until the screens are gone: without the sync, VRAM is not touched.
      if (!take_down_locked()) [[unlikely]] return false;
      ByteView memory = parts_.vram.first(picture_bytes);
      if (memory.size() != picture_bytes) [[unlikely]] return false;
      memory.fill(0);
      if (parts_.screen_objects->define_gmrfb(reg::kGmrFramebuffer, 0, picture_bytes, pitch, 32, 24) != ScreenStatus::Ok) [[unlikely]] return false;
      uint64_t offset = page_round(picture_bytes);
      for (uint32_t unit = 0; unit < units_; ++unit) {
        const VmwSvgaScreen& s = layout[unit];
        if (!s.active) continue;
        ScreenObjectParams p;
        p.id = unit;
        p.x = s.x;
        p.y = s.y;
        p.width = s.width;
        p.height = s.height;
        p.backing_offset = static_cast<uint32_t>(offset);
        p.backing_pitch = s.width * kDisplayBytesPerPixel;
        if (parts_.screen_objects->define(p) != ScreenStatus::Ok) [[unlikely]] {
          (void)take_down_locked();
          return false;
        }
        screen_offset_[unit] = p.backing_offset;
        offset += page_round(uint64_t{p.backing_pitch} * s.height);
      }
      set_framebuffer(memory, desktop_width, desktop_height, pitch, true);
      picture_view_ = memory;
      picture_pitch_ = pitch;
      return true;
    }
    case DisplayBackend::ScreenTargets: {
      if (!take_down_locked()) [[unlikely]] return false;
      set_framebuffer(ByteView(), 0, 0, 0, true);   // the picture's memory is about to move
      picture_view_ = ByteView();
      picture_.clear();
      if (!picture_.put_zeros(picture_bytes)) [[unlikely]] return false;
      for (uint32_t unit = 0; unit < units_; ++unit) {
        const VmwSvgaScreen& s = layout[unit];
        if (!s.active) continue;
        if (parts_.screen_targets->create(unit, s.x, s.y, s.width, s.height) != TargetStatus::Ok) [[unlikely]] {
          (void)take_down_locked();
          return false;
        }
      }
      picture_view_ = picture_.writable_view();
      set_framebuffer(picture_view_, desktop_width, desktop_height, pitch, true);
      picture_pitch_ = pitch;
      return true;
    }
  }
  return false;
}

bool VmwSvgaDisplay::show_locked(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height) {
  if (suspended_) [[unlikely]] return false;   // the device is asleep: modes change after resume
  if (!layout_ok(layout, desktop_width, desktop_height)) [[unlikely]] return false;
  Layout previous;
  for (uint32_t i = 0; i < kMaxDisplayUnits; ++i) previous[i] = layout_[i];
  const uint32_t previous_width = desktop_width_, previous_height = desktop_height_;
  const bool had = shown_;
  if (!show_backend_locked(layout, desktop_width, desktop_height)) [[unlikely]] {
    // Put the previous layout back (its contents are lost); with none, nothing is shown.
    shown_ = had && show_backend_locked(previous, previous_width, previous_height);
    if (shown_) {
      present_locked(0, 0, previous_width, previous_height);
    } else {
      set_framebuffer(ByteView(), 0, 0, 0, true);
      picture_view_ = ByteView();
    }
    return false;
  }
  for (uint32_t i = 0; i < kMaxDisplayUnits; ++i) layout_[i] = layout[i];
  desktop_width_ = desktop_width;
  desktop_height_ = desktop_height;
  shown_ = true;
  present_locked(0, 0, desktop_width, desktop_height);
  return true;
}

bool VmwSvgaDisplay::single_locked(uint32_t connector, uint32_t width, uint32_t height) {
  if (connector >= units_) [[unlikely]] return false;
  Layout one = {};
  one[connector].active = true;
  one[connector].width = width;
  one[connector].height = height;
  return show_locked(one, width, height);
}

bool VmwSvgaDisplay::initialize() {
  if (parts_.info == nullptr || parts_.registers == nullptr) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  if (shown_) return true;
  const bool parts_ok = (backend_ == DisplayBackend::LegacyUnit && parts_.legacy != nullptr && !parts_.vram.empty()) ||
                        (backend_ == DisplayBackend::ScreenObjects && parts_.screen_objects != nullptr && !parts_.vram.empty()) ||
                        (backend_ == DisplayBackend::ScreenTargets && parts_.screen_targets != nullptr);
  if (!parts_ok) [[unlikely]] return false;
  __atomic_store_n(&num_displays_, parts_.registers->read(reg::kRegNumDisplays), __ATOMIC_RELAXED);
  rebuild_modes_locked();
  for (uint32_t i = 0; i < mode_count_; ++i)
    if (single_locked(0, modes_[i].width, modes_[i].height)) return true;
  return false;
}

void VmwSvgaDisplay::shutdown() {
  kernel::ScopedMutex guard(lock_);
  suspended_ = false;
  if (!shown_) return;
  (void)take_down_locked();   // a screen whose sync failed is gone on the unit's side all the same
  set_framebuffer(ByteView(), 0, 0, 0, true);
  picture_view_ = ByteView();
  picture_.clear();
  shown_ = false;
}

bool VmwSvgaDisplay::suspend_display() {
  kernel::ScopedMutex guard(lock_);
  if (!shown_) return true;
  suspended_ = true;   // nothing is presented until restore_layout()
  return take_down_locked();
}

void VmwSvgaDisplay::device_reset() {
  kernel::ScopedMutex guard(lock_);
  if (backend_ == DisplayBackend::ScreenObjects && parts_.screen_objects != nullptr) parts_.screen_objects->forget_all();
  if (backend_ == DisplayBackend::ScreenTargets && parts_.screen_targets != nullptr) parts_.screen_targets->forget_all();
}

bool VmwSvgaDisplay::restore_layout() {
  kernel::ScopedMutex guard(lock_);
  suspended_ = false;
  if (!shown_) return false;
  Layout keep;
  for (uint32_t i = 0; i < kMaxDisplayUnits; ++i) keep[i] = layout_[i];
  if (backend_ == DisplayBackend::ScreenTargets) {
    // The picture survives: create the targets again over it.
    for (uint32_t unit = 0; unit < units_; ++unit) {
      const VmwSvgaScreen& s = keep[unit];
      if (!s.active) continue;
      if (parts_.screen_targets->create(unit, s.x, s.y, s.width, s.height) != TargetStatus::Ok) [[unlikely]] {
        (void)take_down_locked();
        shown_ = false;
        set_framebuffer(ByteView(), 0, 0, 0, true);
        picture_view_ = ByteView();
        return false;
      }
    }
    present_locked(0, 0, desktop_width_, desktop_height_);
    return true;
  }
  shown_ = false;
  return show_locked(keep, desktop_width_, desktop_height_);
}

uint32_t VmwSvgaDisplay::mode_count() const {
  kernel::ScopedMutex guard(lock_);
  return mode_count_;
}

bool VmwSvgaDisplay::mode_info(uint32_t index, DisplayMode* out) const {
  kernel::ScopedMutex guard(lock_);
  if (out == nullptr || index >= mode_count_) [[unlikely]] return false;
  out->width = modes_[index].width;
  out->height = modes_[index].height;
  return true;
}

uint32_t VmwSvgaDisplay::current_mode() const {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < mode_count_; ++i)
    if (modes_[i].width == desktop_width_ && modes_[i].height == desktop_height_) return i;
  return 0;
}

bool VmwSvgaDisplay::set_mode(uint32_t index) {
  kernel::ScopedMutex guard(lock_);
  if (index >= mode_count_) [[unlikely]] return false;
  return single_locked(0, modes_[index].width, modes_[index].height);
}

void VmwSvgaDisplay::present() {
  kernel::ScopedMutex guard(lock_);
  if (!shown_ || suspended_) return;   // (while suspended the dirty rectangle grows; restore_layout() presents everything)
  uint32_t x, y, w, h;
  if (take_dirty(&x, &y, &w, &h)) present_locked(x, y, w, h);
}

void VmwSvgaDisplay::present_locked(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  const Span dirty{x, y, width, height};
  uint32_t errors = 0;
  switch (backend_) {
    case DisplayBackend::LegacyUnit:
      errors += parts_.legacy->update(x, y, width, height) != LegacyStatus::Ok;
      break;
    case DisplayBackend::ScreenObjects:
      for (uint32_t unit = 0; unit < units_; ++unit) {
        const VmwSvgaScreen& s = layout_[unit];
        Span part;
        if (!s.active || !intersect(s, dirty, &part)) continue;
        ScreenRect dest;
        dest.left = int32_t(part.x - uint32_t(s.x));
        dest.top = int32_t(part.y - uint32_t(s.y));
        dest.right = dest.left + int32_t(part.width);
        dest.bottom = dest.top + int32_t(part.height);
        errors += parts_.screen_objects->blit_to_screen(unit, part.x, part.y, dest) != ScreenStatus::Ok;
      }
      break;
    case DisplayBackend::ScreenTargets: {
      ConstByteView picture = picture_view_;
      for (uint32_t unit = 0; unit < units_; ++unit) {
        const VmwSvgaScreen& s = layout_[unit];
        Span part;
        if (!s.active || !intersect(s, dirty, &part)) continue;
        ByteView target = parts_.screen_targets->pixels(unit);
        const uint32_t target_pitch = parts_.screen_targets->pitch(unit);
        const uint32_t tx = part.x - uint32_t(s.x), ty = part.y - uint32_t(s.y);
        const uint64_t row_bytes = uint64_t{part.width} * kDisplayBytesPerPixel;
        bool copied = true;
        for (uint32_t row = 0; row < part.height && copied; ++row) {
          ConstByteView from = picture.subview(uint64_t{part.y + row} * picture_pitch_ + uint64_t{part.x} * kDisplayBytesPerPixel, row_bytes);
          ByteView to = target.subview(uint64_t{ty + row} * target_pitch + uint64_t{tx} * kDisplayBytesPerPixel, row_bytes);
          copied = from.size() == row_bytes && to.size() == row_bytes;
          if (copied) to.copy_from(from);
        }
        errors += !copied || parts_.screen_targets->present(unit, tx, ty, part.width, part.height) != TargetStatus::Ok;
      }
      break;
    }
  }
  if (errors != 0) [[unlikely]] __atomic_fetch_add(&present_errors_, errors, __ATOMIC_RELAXED);
}

bool VmwSvgaDisplay::connector_info(uint32_t connector, ConnectorInfo* out) const {
  if (out == nullptr || connector >= units_) [[unlikely]] return false;
  *out = ConnectorInfo{};
  out->connected = unit_connected(connector, __atomic_load_n(&num_displays_, __ATOMIC_RELAXED));
  out->type = ConnectorType::Virtual;
  // "Virtual-N", N from 1 (the unit's name for display unit N - 1).
  const char prefix[] = "Virtual-";
  uint32_t n = 0;
  for (; prefix[n] != '\0'; ++n) out->name[n] = prefix[n];
  out->name[n++] = static_cast<char>('1' + connector);   // at most 8 units: one digit
  out->name[n] = '\0';
  if (connector == 0 && parts_.info != nullptr) {
    out->preferred_width = parts_.info->initial_width;
    out->preferred_height = parts_.info->initial_height;
  }
  return true;
}

uint32_t VmwSvgaDisplay::read_edid(uint32_t connector, ByteView out) {
  (void)connector;
  (void)out;
  return 0;   // the device has no EDID (Svga.md 12.1: the modes are virtual)
}

bool VmwSvgaDisplay::refresh_connectors() {
  if (parts_.registers == nullptr) [[unlikely]] return false;
  const uint32_t now = parts_.registers->read(reg::kRegNumDisplays);
  return __atomic_exchange_n(&num_displays_, now, __ATOMIC_RELAXED) != now;
}

bool VmwSvgaDisplay::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  if (connector >= units_) return false;
  Layout one = {};
  one[connector].active = true;
  one[connector].width = width;
  one[connector].height = height;
  kernel::ScopedMutex guard(lock_);
  return layout_ok(one, width, height);
}

uint32_t VmwSvgaDisplay::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  if (connector >= units_ || out == nullptr) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  const uint32_t n = mode_count_ < capacity ? mode_count_ : capacity;
  for (uint32_t i = 0; i < n; ++i) out[i] = modes_[i];
  return n;
}

bool VmwSvgaDisplay::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(lock_);
  return single_locked(connector, width, height);
}

bool VmwSvgaDisplay::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) {
  if ((placements == nullptr && count != 0) || count == 0 || count > units_) [[unlikely]] return false;
  Layout layout = {};
  for (const ScanoutPlacement& p : ArrayView<const ScanoutPlacement>(placements, count)) {
    if (p.connector >= units_ || layout[p.connector].active || p.x > INT32_MAX || p.y > INT32_MAX) [[unlikely]] return false;
    VmwSvgaScreen& s = layout[p.connector];
    s.active = true;
    s.x = int32_t(p.x);
    s.y = int32_t(p.y);
    s.width = p.width;
    s.height = p.height;
  }
  kernel::ScopedMutex guard(lock_);
  return show_locked(layout, desktop_width, desktop_height);
}

}  // namespace hardware::vmw_svga

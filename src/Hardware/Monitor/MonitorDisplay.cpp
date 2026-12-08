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

#include "Hardware/Monitor/MonitorDisplay.hpp"
#include "Graphics/DeviceScale.hpp"

namespace hardware {

MonitorDisplay::~MonitorDisplay() { release(); }

void MonitorDisplay::release() {
  if (maps_) allocator_.deallocate(maps_);
  if (row_) allocator_.deallocate(row_);
  maps_ = row_ = nullptr;
  row_capacity_ = 0;
  count_ = 0;
  device_count_ = 0;
}

bool MonitorDisplay::update(const MonitorLayout& layout, const ScanoutPlacement* physical, uint32_t count, uint32_t render_percent,
                            ArrayView<const MonitorTarget> targets) {
  const uint32_t k = graphics::clamp_scale_percent(render_percent);
  Entry fresh[MonitorLayout::kMaxMonitors];
  Device devices[MonitorLayout::kMaxMonitors];
  uint32_t device_count = 0;
  uint32_t n = 0;
  uint64_t map_words = 0;
  uint32_t widest = 0;
  bool scaling = false;
  int32_t right = 0, bottom = 0;
  for (uint32_t i = 0; i < layout.count(); ++i) {
    const MonitorSlot& s = layout.at(i);
    if (!s.enabled) continue;
    const ScanoutPlacement* place = nullptr;
    for (uint32_t k = 0; k < count; ++k)
      if (physical[k].connector == s.id) place = &physical[k];
    if (!place || n >= MonitorLayout::kMaxMonitors || place->width == 0 || place->height == 0) return false;
    Entry& e = fresh[n++];
    e.lx = graphics::units_to_device(s.rect.x, k);      // (in the desktop's pictures: the layout at the render scale, mapped by its edges)
    e.ly = graphics::units_to_device(s.rect.y, k);
    e.lw = graphics::units_span_to_device(s.rect.x, s.rect.width, k);
    e.lh = graphics::units_span_to_device(s.rect.y, s.rect.height, k);
    e.unit = k;
    e.px = place->x;
    e.py = place->y;
    e.pw = place->width;
    e.ph = place->height;
    e.scale = s.scale_percent ? s.scale_percent : 100;
    e.rotation = s.rotation;
    const MonitorSize turned = rotated_size(e.rotation, MonitorSize{e.pw, e.ph});
    e.ow = turned.width;
    e.oh = turned.height;
    for (const MonitorTarget& t : targets) {   // (a monitor of another GPU: its pixels are on that GPU's surface)
      if (t.id != s.id) continue;
      if (!t.gpu) return false;
      if (t.gpu == &gpu_) break;
      uint32_t d = 0;
      while (d < device_count && devices[d].gpu != t.gpu) ++d;
      if (d == device_count) {
        devices[d].gpu = t.gpu;
        devices[d].guard = t.guard;
        ++device_count;
      }
      e.device = d + 1;
      break;
    }
    const bool turned_entry = e.rotation != MonitorRotation::Rotate0;
    if (e.scale != e.unit || turned_entry || e.lx != static_cast<int32_t>(e.px) || e.ly != static_cast<int32_t>(e.py) || e.lw != e.pw || e.lh != e.ph || e.device)
      scaling = true;
    if (e.scale != e.unit || turned_entry) map_words += uint64_t{e.ow} + e.oh;
    const uint32_t buffer = turned_entry ? e.pw * kRotateBlock : e.pw;   // (a turned monitor is copied in strips of kRotateBlock rows)
    if (buffer > widest) widest = buffer;
    if (e.lx + static_cast<int32_t>(e.lw) > right) right = e.lx + static_cast<int32_t>(e.lw);
    if (e.ly + static_cast<int32_t>(e.lh) > bottom) bottom = e.ly + static_cast<int32_t>(e.lh);
  }
  if (n == 0) return false;
  uint32_t* maps = map_words ? static_cast<uint32_t*>(allocator_.allocate(map_words * sizeof(uint32_t))) : nullptr;
  uint32_t* row = static_cast<uint32_t*>(allocator_.allocate(uint64_t{widest} * sizeof(uint32_t)));
  if ((map_words && !maps) || !row) [[unlikely]] {
    if (maps) allocator_.deallocate(maps);
    if (row) allocator_.deallocate(row);
    return false;
  }
  uint32_t* next = maps;
  for (uint32_t i = 0; i < n; ++i) {
    Entry& e = fresh[i];
    if (e.scale == e.unit && e.rotation == MonitorRotation::Rotate0) continue;
    e.xmap = next;
    next += e.ow;
    e.ymap = next;
    next += e.oh;
    // (in the orientation the user sees: the column the pixel shows; identity at the render scale, for a monitor that is only turned)
    for (uint32_t x = 0; x < e.ow; ++x) e.xmap[x] = static_cast<uint32_t>(uint64_t{x} * e.unit / e.scale);
    for (uint32_t y = 0; y < e.oh; ++y) e.ymap[y] = static_cast<uint32_t>(uint64_t{y} * e.unit / e.scale);
    for (uint32_t x = 0; x < e.ow; ++x) e.xmap[x] = e.xmap[x] < e.lw ? e.xmap[x] : e.lw - 1;      // (never past the monitor's part of the picture)
    for (uint32_t y = 0; y < e.oh; ++y) e.ymap[y] = e.ymap[y] < e.lh ? e.ymap[y] : e.lh - 1;
  }
  release();
  maps_ = maps;
  row_ = row;
  row_capacity_ = widest;
  count_ = n;
  for (uint32_t i = 0; i < n; ++i) entries_[i] = fresh[i];
  for (uint32_t i = 0; i < device_count; ++i) devices_[i] = devices[i];
  device_count_ = device_count;
  width_ = static_cast<uint32_t>(right);
  height_ = static_cast<uint32_t>(bottom);
  scaling_ = scaling;
  render_percent_ = k;
  return true;
}

void MonitorDisplay::blit(uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh, const uint32_t* pixels, uint32_t pitch) {
  if (bw == 0 || bh == 0 || !pixels) [[unlikely]] return;
  const int64_t x0 = bx, y0 = by, x1 = int64_t{bx} + bw, y1 = int64_t{by} + bh;
  // (the blit interface hands a pointer and a pitch, as the display devices take them: the rectangle's extent, for the turned copy's checks)
  const ArrayView<const uint32_t> source(pixels, uint64_t{bh - 1} * pitch + bw);
  for (uint32_t i = 0; i < count_; ++i) {
    const Entry& e = entries_[i];
    // The part of the rectangle that is on this monitor (desktop coordinates).
    const int64_t ix0 = x0 > e.lx ? x0 : e.lx, iy0 = y0 > e.ly ? y0 : e.ly;
    const int64_t ix1 = x1 < int64_t{e.lx} + e.lw ? x1 : int64_t{e.lx} + e.lw, iy1 = y1 < int64_t{e.ly} + e.lh ? y1 : int64_t{e.ly} + e.lh;
    if (ix1 <= ix0 || iy1 <= iy0) continue;
    if (e.device == 0) {
      copy(e, gpu_, x0, y0, ix0, iy0, ix1, iy1, pixels, pitch, source);
      continue;
    }
    Device& d = devices_[e.device - 1];   // (another GPU: its screen, under its guard)
    if (d.guard) d.guard->acquire();
    copy(e, *d.gpu, x0, y0, ix0, iy0, ix1, iy1, pixels, pitch, source);
    d.dirty = true;
    if (d.guard) d.guard->release();
  }
}

// Copies the part (ix0, iy0)-(ix1, iy1) of the rectangle whose top left is (x0, y0) to the monitor's pixels on `to`.
void MonitorDisplay::copy(const Entry& e, IGraphicsProcessingUnit& to, int64_t x0, int64_t y0, int64_t ix0, int64_t iy0, int64_t ix1, int64_t iy1,
                          const uint32_t* pixels, uint32_t pitch, ArrayView<const uint32_t> source) {
  if (e.scale == e.unit && e.rotation == MonitorRotation::Rotate0) {   // one copy
    to.blit(e.px + static_cast<uint32_t>(ix0 - e.lx), e.py + static_cast<uint32_t>(iy0 - e.ly), static_cast<uint32_t>(ix1 - ix0), static_cast<uint32_t>(iy1 - iy0),
            pixels + (iy0 - y0) * pitch + (ix0 - x0), pitch);
    return;
  }
  // Resampled: the monitor's pixel columns / rows that show the desktop columns / rows of the rectangle (see update(): pixel p shows floor(p * unit / scale)).
  const int64_t rx0 = ix0 - e.lx, rx1 = ix1 - e.lx, ry0 = iy0 - e.ly, ry1 = iy1 - e.ly;
  const int64_t u = e.unit;
  // (in the orientation the user sees, which is the pixels' own for a monitor that is not turned)
  int64_t pxa = (rx0 * e.scale + u - 1) / u, pxb = (rx1 * e.scale + u - 1) / u;
  int64_t pya = (ry0 * e.scale + u - 1) / u, pyb = (ry1 * e.scale + u - 1) / u;
  if (rx1 == int64_t{e.lw}) pxb = e.ow;      // (the last columns and rows, which update() points at the edge of the picture)
  if (ry1 == int64_t{e.lh}) pyb = e.oh;
  if (pxb > e.ow) pxb = e.ow;
  if (pyb > e.oh) pyb = e.oh;
  if (pxb <= pxa || pyb <= pya) return;
  if (e.rotation != MonitorRotation::Rotate0) {   // turned: the pixels that show this part, a strip of rows at a time
    const MonitorSize oriented{e.ow, e.oh};
    const MonitorPixels area = rotate_rect_to_physical(e.rotation, oriented,
        MonitorPixels{uint32_t(pxa), uint32_t(pya), uint32_t(pxb - pxa), uint32_t(pyb - pya)});
    RotatedSource from;
    from.pixels = source;
    from.pitch = pitch;
    from.column_base = e.lx - x0;
    from.row_base = e.ly - y0;
    from.columns = ArrayView<const uint32_t>(e.xmap, e.ow);
    from.rows = ArrayView<const uint32_t>(e.ymap, e.oh);
    const ArrayView<uint32_t> strip(row_, row_capacity_);
    for (uint32_t y = 0; y < area.height; y += kRotateBlock) {
      const uint32_t rows = area.height - y < kRotateBlock ? area.height - y : kRotateBlock;
      if (!rotate_gather(e.rotation, oriented, MonitorPixels{area.x, area.y + y, area.width, rows}, from, strip, area.width)) [[unlikely]] return;
      to.blit(e.px + area.x, e.py + area.y + y, area.width, rows, row_, area.width);
    }
    return;
  }
  const uint32_t columns = static_cast<uint32_t>(pxb - pxa);
  for (int64_t py = pya; py < pyb; ++py) {
    const uint32_t* source = pixels + (e.ly + static_cast<int64_t>(e.ymap[py]) - y0) * pitch + (e.lx - x0);
    for (int64_t px = pxa; px < pxb; ++px) row_[px - pxa] = source[e.xmap[px]];
    to.blit(e.px + static_cast<uint32_t>(pxa), e.py + static_cast<uint32_t>(py), columns, 1, row_, columns);
  }
}

void MonitorDisplay::present() {
  gpu_.present();
  for (uint32_t i = 0; i < device_count_; ++i) {   // (the other GPUs that got something)
    Device& d = devices_[i];
    if (!d.dirty) continue;
    if (d.guard) d.guard->acquire();
    d.gpu->present();
    d.dirty = false;
    if (d.guard) d.guard->release();
  }
}

}  // namespace hardware

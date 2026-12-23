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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSelFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr int32_t max_i(int32_t a, int32_t b) { return a > b ? a : b; }
constexpr int32_t min_i(int32_t a, int32_t b) { return a < b ? a : b; }

bool adlp_or_14(const DisplayInfo& info) { return info.platform == Platform::AlderLakeP || info.version >= 14; }

// A vertical span [y1, y2) accumulated over rectangles.
struct Span {
  int32_t y1 = 0, y2 = 0;
  bool any = false;
  void add(const SfRect& r) {
    if (r.empty()) return;
    y1 = any ? min_i(y1, r.y1) : r.y1;
    y2 = any ? max_i(y2, r.y2) : r.y2;
    any = true;
  }
};

SfRect intersect(const SfRect& a, const SfRect& b) {
  return SfRect{max_i(a.x1, b.x1), max_i(a.y1, b.y1), min_i(a.x2, b.x2), min_i(a.y2, b.y2)};
}

// y1 down and y2 up to a multiple of `g`, y2 at most `height`.
void align(uint32_t g, uint32_t height, uint32_t* y1, uint32_t* y2) {
  *y1 -= *y1 % g;
  const uint32_t up = *y2 % g == 0 ? *y2 : *y2 + (g - *y2 % g);
  *y2 = up > height ? height : up;
}
}  // namespace

const char* sf_status_name(SfStatus status) {
  switch (status) {
    case SfStatus::Ok: return "ok";
    case SfStatus::NoSelectiveFetch: return "no selective fetch before version 12";
    case SfStatus::NoSuchPipe: return "no such pipe";
    case SfStatus::BadInput: return "bad selective fetch input";
  }
  return "?";
}

SfStatus compute_su_area(const DisplayInfo& info, const SfContext& ctx, ArrayView<const SfPlane> planes, const SfCursor& cursor,
                         SuArea* out) {
  if (info.version < 12) [[unlikely]] return SfStatus::NoSelectiveFetch;
  if (!info.has_pipe(ctx.pipe)) [[unlikely]] return SfStatus::NoSuchPipe;
  const bool slice_granularity = ctx.dsc_slice_height != 0 && adlp_or_14(info);
  const uint32_t g = slice_granularity ? ctx.dsc_slice_height : ctx.y_granularity;
  if (g == 0 || ctx.width == 0 || ctx.height == 0 || ctx.height % g != 0 || ctx.height > 0x7FFFFFFFu) [[unlikely]] return SfStatus::BadInput;
  SuArea a;
  // Full update: a scaled or rotated plane, a plane at a negative position, the pipe scaler, an asynchronous flip.
  bool full = ctx.pipe_scaler || ctx.async_flip;
  Span span;
  for (const SfPlane& p : planes) {
    if (p.plane >= kSelFetchPlanes) [[unlikely]] return SfStatus::BadInput;
    if (!p.visible && !(p.was_visible && p.changed)) continue;
    if (p.visible && (p.scaled || p.rotated || p.dst.x1 < 0 || p.dst.y1 < 0)) full = true;
    if (p.changed) {
      if (p.was_visible) span.add(p.old_dst);
      if (p.visible) span.add(p.dst);
    } else if (p.visible) {
      span.add(intersect(p.damage, p.dst));
    }
  }
  if (cursor.changed) {
    span.add(cursor.old_dst);
    if (cursor.visible) span.add(cursor.dst);
  }
  if (full) {
    a.full_update = true;
    a.y1 = 0, a.y2 = ctx.height;
    *out = a;
    return SfStatus::Ok;
  }
  const int32_t h = int32_t(ctx.height);
  uint32_t y1 = 0, y2 = 0;
  if (span.any) {
    const int32_t c1 = max_i(span.y1, 0), c2 = min_i(span.y2, h);
    if (c2 > c1) y1 = uint32_t(c1), y2 = uint32_t(c2);
  }
  if (y2 > y1 && ctx.start_at_line0) y1 = 0;
  if (y2 <= y1 && ctx.pr_external_v30) {
    // Version 30 Panel Replay SU on external DP: an empty area becomes one line on wide modes.
    const uint32_t threshold = ctx.uhbr ? (ctx.ycbcr420 ? 1230u : 615u) : (ctx.ycbcr420 ? 546u : 273u);
    if (ctx.width >= threshold) y1 = 0, y2 = 1;
  }
  if (y2 > y1) {
    align(g, ctx.height, &y1, &y2);
    // Early transport: the area also holds the whole cursor when they meet; align again while it grows.
    if (ctx.early_transport && cursor.visible && !cursor.dst.empty()) {
      for (uint32_t round = 0; round < 8; ++round) {
        const int32_t cy1 = max_i(cursor.dst.y1, 0), cy2 = min_i(cursor.dst.y2, h);
        if (cy2 <= cy1 || cy2 <= int32_t(y1) || cy1 >= int32_t(y2)) break;
        const uint32_t n1 = uint32_t(min_i(cy1, int32_t(y1))), n2 = uint32_t(max_i(cy2, int32_t(y2)));
        if (n1 == y1 && n2 == y2) break;
        y1 = n1, y2 = n2;
        align(g, ctx.height, &y1, &y2);
      }
    }
  }
  a.y1 = y1, a.y2 = y2;
  *out = a;
  return SfStatus::Ok;
}

SfPlaneRegs sel_fetch_plane_regs(const SfPlane& p, const SfPlane& area_plane, const SuArea& area, bool early_transport) {
  SfPlaneRegs regs;
  if (!p.visible || area.empty() || p.src_width == 0) return regs;
  const SfRect& d = area_plane.dst;
  const int32_t a1 = area.full_update ? d.y1 : int32_t(area.y1), a2 = area.full_update ? d.y2 : int32_t(area.y2);
  const int32_t i1 = max_i(a1, d.y1), i2 = min_i(a2, d.y2);
  if (i2 <= i1) return regs;
  const uint32_t clip_y1 = uint32_t(i1 - d.y1), clip_h = uint32_t(i2 - i1);
  const int32_t y = early_transport ? max_i(p.dst.y1 - a1, 0) : i1;
  regs.enable = true;
  regs.pos = (uint32_t(y) & 0xFFFFu) << 16 | (uint32_t(p.dst.x1) & 0xFFFFu);
  const uint32_t off_y = p.surface_y + (p.uv_plane ? (clip_y1 + 1u) / 2u : clip_y1);
  regs.offset = (off_y & 0xFFFFu) << 16 | (p.surface_x & 0xFFFFu);
  regs.size = ((clip_h - 1u) & 0xFFFFu) << 16 | ((p.src_width - 1u) & 0xFFFFu);
  return regs;
}

uint32_t man_trk_value(const DisplayInfo& info, const SuArea& area) {
  if (adlp_or_14(info)) {
    uint32_t v = 1u << 31;
    if (area.full_update) return v | 1u << 13;
    if (area.y2 > area.y1) v |= (area.y1 & 0x1FFFu) << 16 | ((area.y2 - 1u) & 0x1FFFu);
    return v;
  }
  uint32_t v = 1u << 31 | 1u << 1;
  if (area.full_update) return v | 1u << 2;
  if (area.y2 > area.y1) v |= ((area.y1 / 4u + 1u) & 0x3FFu) << 21 | ((area.y2 / 4u + 1u) & 0x3FFu) << 11;
  return v;
}

SfStatus IntelDisplaySklSelFetch::program(const SfContext& ctx, ArrayView<const SfPlane> planes, const SfCursor& cursor,
                                          const SuArea& area, bool cff_active) {
  if (info_.version < 12) [[unlikely]] return SfStatus::NoSelectiveFetch;
  if (!info_.has_pipe(ctx.pipe) || !info_.has_transcoder(ctx.transcoder)) [[unlikely]] return SfStatus::NoSuchPipe;
  for (const SfPlane& p : planes) {
    if (p.plane >= kSelFetchPlanes || (p.linked_uv >= 0 && uint32_t(p.linked_uv) >= planes.size())) [[unlikely]] return SfStatus::BadInput;
  }
  if (!(cff_active && info_.version < 20)) r_.write32(reg::Psr2ManTrkCtl(ctx.transcoder), man_trk_value(info_, area));
  if (ctx.early_transport && info_.version >= 20) {
    const uint32_t h = area.y2 - area.y1;
    const bool partial = !area.full_update && h != 0;
    r_.write32(reg::PipeSrcszErlyTpt(ctx.pipe), partial ? ((ctx.width - 1u) & 0xFFFFu) << 16 | ((h - 1u) & 0xFFFFu) : 0u);
    if (ctx.dsc_slice_height != 0) {
      const uint32_t v = partial ? ((h / ctx.dsc_slice_height) & 0xFFFu) << 20 | (h & 0xFFFFu) : 0u;
      r_.write32(reg::LnlDsc0SuParameterSet0(ctx.pipe), v);
      if (ctx.dsc_engines > 1) r_.write32(reg::LnlDsc1SuParameterSet0(ctx.pipe), v);
    }
    r_.write32(reg::CurposErlyTpt(ctx.pipe), cursor.pos);   // also for a cursor outside the area (Wa_16021440873)
  }
  for (const SfPlane& p : planes) {
    const SfPlane& area_plane = p.linked_uv >= 0 ? planes[uint32_t(p.linked_uv)] : p;
    const SfPlaneRegs regs = sel_fetch_plane_regs(p, area_plane, area, ctx.early_transport);
    const uint32_t ctl = reg::SelFetchPlaneCtl(ctx.pipe, p.plane);
    if (!regs.enable) {
      r_.write32(ctl, 0);
      continue;
    }
    r_.write32(reg::SelFetchPlanePos(ctx.pipe, p.plane), regs.pos);
    r_.write32(reg::SelFetchPlaneOffset(ctx.pipe, p.plane), regs.offset);
    r_.write32(reg::SelFetchPlaneSize(ctx.pipe, p.plane), regs.size);
    r_.write32(ctl, kPlaneCtlEnable);   // arms the plane's values
  }
  bool cursor_in = false;
  if (cursor.visible && !area.empty()) {
    cursor_in = area.full_update || (cursor.dst.y2 > int32_t(area.y1) && cursor.dst.y1 < int32_t(area.y2));
  }
  r_.write32(reg::SelFetchCurCtl(ctx.pipe), cursor_in ? cursor.ctl : 0u);
  return SfStatus::Ok;
}

SfStatus IntelDisplaySklSelFetch::disable(uint8_t pipe) {
  if (info_.version < 12) [[unlikely]] return SfStatus::NoSelectiveFetch;
  if (!info_.has_pipe(pipe)) [[unlikely]] return SfStatus::NoSuchPipe;
  const uint8_t count = info_.planes_per_pipe[pipe] < kSelFetchPlanes ? info_.planes_per_pipe[pipe] : kSelFetchPlanes;
  for (uint8_t plane = 0; plane < count; ++plane) r_.write32(reg::SelFetchPlaneCtl(pipe, plane), 0);
  r_.write32(reg::SelFetchCurCtl(pipe), 0);
  return SfStatus::Ok;
}

}  // namespace hardware::intel_display_skl

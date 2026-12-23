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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWatermark.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1u) / b; }
constexpr uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }
constexpr uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
// a / b as 16.16, rounded up (the division of 12.9.3's fixed-point formulas).
constexpr Fixed16 div_fixed(uint64_t a, uint64_t b) { return ceil_div(a << 16, b); }
constexpr uint64_t fixed_ceil(Fixed16 v) { return ceil_div(v, kFixedOne); }
// value x a 16.16 factor, rounded up, as 16.16.
constexpr Fixed16 adjust(Fixed16 value, Fixed16 factor) { return ceil_div(value * factor, kFixedOne); }

bool kaby_class(const DisplayInfo& info) {
  return info.platform == Platform::KabyLake || info.platform == Platform::CoffeeLake || info.platform == Platform::CometLake;
}
// The memory-bandwidth workaround of 12.9.2 / 12.9.3 (Skylake family: display version 9).
bool memory_bw_wa(const DisplayInfo& info) { return info.version == 9; }

WmStatus compute_plane(const WmContext& ctx, uint32_t htotal, const WmPlaneDesc& desc, const WmPlaneDesc* uv, bool cursor, WmPlane* out);

constexpr bool overlaps(const DdbRange& a, const DdbRange& b) { return a.size() && b.size() && a.start < b.end && b.start < a.end; }

}  // namespace

const char* wm_status_name(WmStatus status) {
  switch (status) {
    case WmStatus::Ok: return "ok";
    case WmStatus::InvalidPlane: return "plane parameters cannot be computed";
    case WmStatus::VblankTooShort: return "vblank too short for the prefill";
    case WmStatus::DdbTooSmall: return "DBUF range too small for level 0";
    case WmStatus::OrderImpossible: return "no DBUF update order without overlap";
  }
  return "?";
}

uint64_t wm_adjusted_rate(uint64_t rate, uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h) {
  if (dst_w && src_w > dst_w) rate = ceil_div(rate * src_w, dst_w);
  if (dst_h && src_h > dst_h) rate = ceil_div(rate * src_h, dst_h);
  return rate;
}

WmStatus wm_plane_params(const WmContext& ctx, uint32_t htotal, const WmPlaneDesc& desc, WmParams* out) {
  const DisplayInfo& info = ctx.info;
  WmParams p;
  if (desc.width == 0 || desc.pixel_rate_khz == 0 || desc.cpp == 0 || desc.cpp > 8 || htotal == 0) [[unlikely]]
    return WmStatus::InvalidPlane;
  p.cpp = desc.cpp;
  p.pixel_rate_khz = desc.pixel_rate_khz;
  p.y_tiled = desc.tiling == WmTiling::Y || desc.tiling == WmTiling::Yf || desc.tiling == WmTiling::Tile4;
  p.x_tiled = desc.tiling == WmTiling::X;
  p.render_compressed = desc.render_compressed;
  p.async_minimal = desc.async_flip && info.version >= 13 && info.version <= 20;
  p.block_bytes = (desc.tiling == WmTiling::Yf && desc.cpp == 1 && info.version >= 11) ? 256 : 512;
  if (desc.rotated_90) {
    switch (desc.cpp) {
      case 1: p.y_min_scanlines = 16; break;
      case 2: p.y_min_scanlines = 8; break;
      case 4: p.y_min_scanlines = 4; break;
      default: return WmStatus::InvalidPlane;
    }
  }
  if (memory_bw_wa(info)) p.y_min_scanlines = uint8_t(p.y_min_scanlines * 2u);
  p.bytes_per_line = desc.width * desc.cpp;
  if (p.y_tiled) {
    const uint32_t k = info.version == 9 ? 0u : info.version <= 20 ? 1u : (desc.x_pan ? 1u : 0u);
    const uint64_t blocks = ceil_div(uint64_t(p.bytes_per_line) * p.y_min_scanlines, p.block_bytes) + k;
    p.blocks_per_line = div_fixed(blocks, p.y_min_scanlines);
  } else {
    const uint64_t blocks = ceil_div(p.bytes_per_line, p.block_bytes) + ((p.x_tiled && info.version == 9) ? 0u : 1u);
    p.blocks_per_line = blocks << 16;
  }
  p.y_tile_minimum = p.blocks_per_line * p.y_min_scanlines;
  p.linetime_us = uint32_t(ceil_div(uint64_t(htotal) * 1000u, desc.pixel_rate_khz));
  *out = p;
  return WmStatus::Ok;
}

uint32_t wm_level_latency(const WmContext& ctx, uint8_t level, const WmParams& params) {
  if (level >= ctx.latency.levels || level >= 8) return 0;
  uint32_t latency = ctx.latency.us[level];
  if (latency == 0) return 0;
  if (ctx.ipc && kaby_class(ctx.info)) latency += 4;
  if (memory_bw_wa(ctx.info) && params.x_tiled) latency += 15;
  return latency;
}

WmLevel wm_compute_level(const WmContext& ctx, uint32_t htotal, const WmParams& p, uint8_t level, uint32_t latency,
                         const WmLevel& previous) {
  const DisplayInfo& info = ctx.info;
  WmLevel r;
  r.latency_us = uint16_t(latency > 0xFFFFu ? 0xFFFFu : latency);
  if (latency == 0 || (p.async_minimal && level > 0) || p.blocks_per_line == 0) {
    r.min_ddb = kWmUnusable;
    return r;
  }
  Fixed16 method1 = div_fixed(uint64_t(latency) * p.pixel_rate_khz * p.cpp, 1000u * p.block_bytes);
  if (info.version >= 10) method1 += kFixedOne;
  const Fixed16 method2 = ceil_div(uint64_t(latency) * p.pixel_rate_khz, uint64_t(htotal) * 1000u) * p.blocks_per_line;

  Fixed16 selected;
  if (p.y_tiled) {
    selected = max64(method2, p.y_tile_minimum);
  } else if (info.version >= 35) {
    selected = method2;
  } else if (uint64_t(p.cpp) * htotal < p.block_bytes && p.bytes_per_line < p.block_bytes) {
    selected = method2;
  } else if (latency >= p.linetime_us) {
    selected = info.version == 9 ? min64(method1, method2) : method2;
  } else {
    selected = method1;
  }

  const bool has_lines = info.version >= 10 || level != 0;
  uint64_t blocks = fixed_ceil(selected) + (info.version < 30 ? 1u : 0u);
  if (has_lines) blocks = max64(blocks, fixed_ceil(p.blocks_per_line));
  uint64_t lines = ceil_div(selected, p.blocks_per_line);

  if (info.version == 9) {
    const uint64_t y_min_blocks = fixed_ceil(p.y_tile_minimum);
    if (level == 0 && p.render_compressed) blocks += y_min_blocks;   // Display WA #1125
    if (level >= 1 && level <= 7) {                                    // Display WA #1126
      if (p.y_tiled) blocks += y_min_blocks, lines += p.y_min_scanlines;
      else blocks += 1;
      blocks = max64(blocks, previous.blocks);
      lines = max64(lines, previous.lines);
    }
  }

  uint64_t min_alloc = 0;
  if (info.version >= 11) {
    if (p.y_tiled) {
      const uint64_t rest = lines % p.y_min_scanlines;
      const uint64_t extra = rest == 0 ? p.y_min_scanlines : 2u * p.y_min_scanlines - rest;
      min_alloc = fixed_ceil((lines + extra) * p.blocks_per_line);
    } else {
      min_alloc = blocks + ceil_div(blocks, 10);
    }
  }
  if (!has_lines) lines = 0;
  const uint64_t max_lines = info.version >= 13 ? 255u : 31u;
  const uint64_t needed = max64(min_alloc, blocks) + 1u;
  if (lines > max_lines || blocks > reg::kPlaneWmBlocksMask.mask() || needed >= kWmUnusable) {
    r.min_ddb = kWmUnusable;
    return r;
  }
  r.blocks = uint16_t(blocks);
  r.lines = uint16_t(lines);
  r.min_ddb = uint16_t(needed);
  r.enable = true;
  return r;
}

WmLevel wm_compute_transition(const WmContext& ctx, const WmParams& p, const WmLevel& level0) {
  WmLevel t;
  if (!ctx.ipc || ctx.info.version == 9 || !level0.enable || level0.blocks == 0) return t;
  const uint32_t trans_min = ctx.info.version >= 11 ? 4u : 14u;
  const uint32_t trans_amount = ctx.info.version == 10 ? 0u : 10u;
  const uint64_t offset = trans_min + trans_amount;
  const uint64_t wm0 = level0.blocks - 1u;   // the "selected result" of level 0 (blocks is its ceiling + 1)
  uint64_t blocks = p.y_tiled ? max64(wm0, fixed_ceil(2u * p.y_tile_minimum)) + offset : wm0 + offset;
  blocks += 1u;
  const uint64_t needed = max64(level0.min_ddb, blocks + 1u);
  if (blocks > reg::kPlaneWmBlocksMask.mask() || needed >= kWmUnusable) return t;
  t.blocks = uint16_t(blocks);
  t.min_ddb = uint16_t(needed);
  t.enable = true;
  return t;
}

namespace {

WmStatus compute_plane(const WmContext& ctx, uint32_t htotal, const WmPlaneDesc& desc, const WmPlaneDesc* uv, bool cursor, WmPlane* out) {
  WmPlane plane;
  WmParams p;
  const WmStatus status = wm_plane_params(ctx, htotal, desc, &p);
  if (status != WmStatus::Ok) [[unlikely]] return status;
  const uint8_t levels = ctx.latency.levels < wm_levels(ctx.info) ? ctx.latency.levels : wm_levels(ctx.info);
  for (uint8_t level = 0; level < levels; ++level) {
    const WmLevel& previous = level ? plane.wm[level - 1] : plane.wm[0];
    plane.wm[level] = wm_compute_level(ctx, htotal, p, level, wm_level_latency(ctx, level, p), previous);
    if (!plane.wm[level].enable) plane.wm[level].min_ddb = kWmUnusable;
  }
  for (uint8_t level = levels; level < 8; ++level) plane.wm[level].min_ddb = kWmUnusable;
  // Version 30+: level 0 of a universal plane uses the automatic minimum allocation.
  if (ctx.info.version >= 30 && !cursor) plane.wm[0].auto_min_alloc = plane.wm[0].enable;
  plane.trans = wm_compute_transition(ctx, p, plane.wm[0]);
  if (wm_has_sagv_wm(ctx.info)) {
    const uint32_t latency = ctx.sagv_block_us ? ctx.sagv_block_us + wm_level_latency(ctx, 0, p) : 0u;
    plane.sagv0 = wm_compute_level(ctx, htotal, p, 0, latency, plane.wm[0]);
    plane.sagv0.auto_min_alloc = plane.wm[0].auto_min_alloc && plane.sagv0.enable;
    plane.sagv_trans = wm_compute_transition(ctx, p, plane.sagv0);
  }
  if (uv && ctx.info.version < 11) {
    WmParams q;
    const WmStatus uv_status = wm_plane_params(ctx, htotal, *uv, &q);
    if (uv_status != WmStatus::Ok) [[unlikely]] return uv_status;
    WmLevel previous;
    for (uint8_t level = 0; level < 8; ++level) {
      const WmLevel l = level < levels ? wm_compute_level(ctx, htotal, q, level, wm_level_latency(ctx, level, q), previous)
                                       : WmLevel{};
      plane.uv_min_ddb[level] = l.enable ? l.min_ddb : kWmUnusable;
      previous = l;
    }
    plane.planar = true;
  }
  plane.enabled = true;
  *out = plane;
  return WmStatus::Ok;
}

// Clears a level that does not fit its final allocation (12.9.5 step 4).
void check_level(WmLevel* level, uint16_t size, bool also_blocks) {
  if (level->min_ddb > size || (also_blocks && level->blocks > size)) *level = WmLevel{};
}

void allocate(uint32_t* size, uint64_t* rate_left, uint16_t* start, uint16_t min_ddb, uint64_t rate, DdbRange* out) {
  uint32_t extra = 0;
  if (rate && *rate_left) {
    extra = uint32_t(min64(*size, ceil_div(uint64_t(*size) * rate, *rate_left)));
    *size -= extra;
    *rate_left -= rate;
  }
  const uint32_t total = uint32_t(min_ddb) + extra;
  *out = DdbRange{};
  if (total == 0) return;
  out->start = *start;
  out->end = uint16_t(*start + total);
  *start = out->end;
}

}  // namespace

WmStatus wm_compute_plane(const WmContext& ctx, uint32_t htotal, const WmPlaneDesc& desc, const WmPlaneDesc* uv, WmPlane* out) {
  return compute_plane(ctx, htotal, desc, uv, false, out);
}

uint16_t wm_cursor_allocation(const WmContext& ctx, uint32_t htotal, uint32_t pixel_rate_khz, uint32_t max_width, uint8_t active_pipes) {
  const uint16_t floor = active_pipes == 1 ? 32 : 8;
  WmPlaneDesc desc;
  desc.width = max_width;
  desc.pixel_rate_khz = pixel_rate_khz;
  desc.cpp = 4;
  WmParams p;
  if (wm_plane_params(ctx, htotal, desc, &p) != WmStatus::Ok) [[unlikely]] return floor;
  uint16_t min = 0;
  WmLevel previous;
  for (uint8_t level = 0; level < ctx.latency.levels && level < 8; ++level) {
    const WmLevel l = wm_compute_level(ctx, htotal, p, level, wm_level_latency(ctx, level, p), previous);
    if (!l.enable) break;
    min = l.min_ddb;
    previous = l;
  }
  return min > floor ? min : floor;
}

Fixed16 wm_prefill_lines(const WmPrefill& pf, uint32_t mode_clock_khz, uint32_t htotal, uint16_t wm0_lines, uint32_t latency_us) {
  auto usecs_to_lines = [&](uint32_t us) -> Fixed16 {
    return htotal ? ceil_div(uint64_t(mode_clock_khz) * (uint64_t(us) << 16), uint64_t(htotal) * 1000u) : 0u;
  };
  const Fixed16 fixed = (Fixed16(pf.framestart_delay) << 16) + usecs_to_lines(20);   // 20 µs for translation walks
  const Fixed16 dsc = pf.dsc ? 0x18000u : 0u;                                         // 1.5 lines
  const Fixed16 scaler1 = pf.scalers > 0 ? Fixed16(4) << 16 : 0u;
  const Fixed16 scaler2 = (pf.scalers > 1 && pf.panel_fitter) ? Fixed16(4) << 16 : 0u;
  Fixed16 prefill = adjust(dsc, pf.scaler2_adjust ? pf.scaler2_adjust : kFixedOne) + scaler2;
  prefill = adjust(prefill, pf.scaler1_adjust ? pf.scaler1_adjust : kFixedOne) + scaler1;
  prefill += Fixed16(wm0_lines) << 16;
  prefill = adjust(prefill, pf.cdclk_adjust ? pf.cdclk_adjust : kFixedOne);
  return fixed + prefill + usecs_to_lines(latency_us);
}

bool wm_pipe_tolerates_sagv(const WmContext& ctx, const WmPipeInput& in, const WmPipeResult& result) {
  if (in.interlaced || in.inherited || ctx.sagv_block_us == 0) return false;
  const uint8_t levels = ctx.latency.levels < wm_levels(ctx.info) ? ctx.latency.levels : wm_levels(ctx.info);
  auto each_plane = [&](auto&& fn) {
    for (uint32_t i = 0; i < in.planes && i < kWmMaxPlanes; ++i)
      if (!fn(result.plane[i])) return false;
    return fn(result.cursor);
  };
  if (wm_has_sagv_wm(ctx.info)) return each_plane([](const WmPlane& p) { return !p.wm[0].enable || p.sagv0.enable; });
  int max_level = 0x7FFF;
  each_plane([&](const WmPlane& p) {
    if (!p.wm[0].enable) return true;
    int level = levels - 1;
    while (level > 0 && !p.wm[level].enable) --level;
    max_level = level < max_level ? level : max_level;
    return true;
  });
  if (max_level == 0x7FFF) return true;   // no enabled plane
  return each_plane([&](const WmPlane& p) { return !p.wm[0].enable || p.wm[max_level].latency_us >= ctx.sagv_block_us; });
}

WmStatus wm_compute_pipe(const WmContext& ctx, const WmPipeInput& in, WmPipeResult* out) {
  const DisplayInfo& info = ctx.info;
  WmPipeResult r;
  const uint8_t levels = ctx.latency.levels < wm_levels(ctx.info) ? ctx.latency.levels : wm_levels(ctx.info);
  const uint32_t planes = in.planes > kWmMaxPlanes ? kWmMaxPlanes : in.planes;
  const bool split_planar = info.version < 11;

  for (uint32_t i = 0; i < planes; ++i) {
    const WmPlaneInput& pi = in.plane[i];
    if (!pi.enabled) continue;
    const WmStatus status = compute_plane(ctx, in.htotal, pi.desc, (pi.planar && split_planar) ? &pi.uv : nullptr, false, &r.plane[i]);
    if (status != WmStatus::Ok) [[unlikely]] return status;
  }
  if (in.cursor_enabled) {
    WmPlaneDesc cursor;
    cursor.width = in.cursor_width;
    cursor.pixel_rate_khz = in.pixel_rate_khz;
    cursor.cpp = 4;
    const WmStatus status = compute_plane(ctx, in.htotal, cursor, nullptr, true, &r.cursor);
    if (status != WmStatus::Ok) [[unlikely]] return status;
  }

  // Vblank check: the highest level whose latency (level 0: none) plus the prefill fits into the vblank.
  if (in.prefill.vblank_lines) {
    uint16_t wm0_lines = r.cursor.wm[0].lines;
    for (uint32_t i = 0; i < planes; ++i) wm0_lines = r.plane[i].wm[0].lines > wm0_lines ? r.plane[i].wm[0].lines : wm0_lines;
    const Fixed16 vblank = Fixed16(in.prefill.vblank_lines) << 16;
    auto too_short = [&](uint32_t latency) {
      return vblank < wm_prefill_lines(in.prefill, in.mode_clock_khz, in.htotal, wm0_lines, latency);
    };
    int fit = -1;
    for (int level = levels - 1; level >= 0; --level) {
      const uint32_t latency = ctx.latency.us[level];
      if (latency == 0) continue;
      if (!too_short(level == 0 ? 0u : latency)) {
        fit = level;
        break;
      }
    }
    if (fit < 0) [[unlikely]] return WmStatus::VblankTooShort;
    auto drop_above = [&](WmPlane& p) {
      for (int level = fit + 1; level < levels; ++level) p.wm[level] = WmLevel{0, 0, kWmUnusable, p.wm[level].latency_us, false, false, false};
    };
    for (int level = fit + 1; level < levels; ++level) r.level_limited_by_vblank |= ctx.latency.us[level] != 0;
    for (uint32_t i = 0; i < planes; ++i) drop_above(r.plane[i]);
    drop_above(r.cursor);
    if (wm_has_sagv_wm(info) && ctx.sagv_block_us && too_short(ctx.sagv_block_us)) {
      for (uint32_t i = 0; i < planes; ++i) r.plane[i].sagv0 = WmLevel{}, r.plane[i].sagv_trans = WmLevel{};
      r.cursor.sagv0 = WmLevel{}, r.cursor.sagv_trans = WmLevel{};
    }
  }

  // The cursor's fixed allocation at the end of the range.
  uint32_t size = in.range.size();
  const uint16_t cursor_alloc = wm_cursor_allocation(ctx, in.htotal, in.pixel_rate_khz, in.cursor_max_width, in.active_pipes);
  if (cursor_alloc > size) [[unlikely]] return WmStatus::DdbTooSmall;
  r.cursor_ddb = DdbRange{uint16_t(in.range.end - cursor_alloc), in.range.end};
  size -= cursor_alloc;

  uint64_t rate_total = 0;
  for (uint32_t i = 0; i < planes; ++i) {
    const WmPlaneInput& pi = in.plane[i];
    if (!pi.enabled || (pi.desc.async_flip && info.version >= 13 && info.version <= 20)) continue;   // level-0-only planes get no share
    rate_total += pi.data_rate + (r.plane[i].planar ? pi.uv_data_rate : 0u);
  }

  // The highest level whose minimums fit.
  int level = levels - 1;
  for (; level >= 0; --level) {
    uint64_t blocks = 0;
    if (in.cursor_enabled && r.cursor.wm[level].min_ddb > cursor_alloc) continue;
    for (uint32_t i = 0; i < planes; ++i) {
      if (!r.plane[i].enabled) continue;
      blocks += r.plane[i].wm[level].min_ddb;
      if (r.plane[i].planar) blocks += r.plane[i].uv_min_ddb[level];
    }
    if (blocks <= size) {
      size -= uint32_t(blocks);
      break;
    }
  }
  if (level < 0) [[unlikely]] return WmStatus::DdbTooSmall;
  r.level = uint8_t(level);
  if (rate_total == 0) size = 0;

  uint16_t start = in.range.start;
  uint64_t rate_left = rate_total;
  for (uint32_t i = 0; i < planes; ++i) {
    const WmPlaneInput& pi = in.plane[i];
    WmPlane& p = r.plane[i];
    if (!p.enabled) continue;
    const bool minimal = pi.desc.async_flip && info.version >= 13 && info.version <= 20;
    const uint64_t rate = minimal ? 0u : pi.data_rate;
    if (p.planar) {
      allocate(&size, &rate_left, &start, p.wm[level].min_ddb, rate, &r.ddb_y[i]);
      allocate(&size, &rate_left, &start, p.uv_min_ddb[level], minimal ? 0u : pi.uv_data_rate, &r.ddb[i]);
    } else {
      allocate(&size, &rate_left, &start, p.wm[level].min_ddb, rate, &r.ddb[i]);
    }
    if (info.version >= 30) r.min_ddb[i] = p.wm[0].enable ? p.wm[0].min_ddb : 0;
  }

  // Levels above the reached one that do not fit the final sizes are disabled; a disabled level keeps the values of the one below
  // (the disabled-level workarounds of 16.2), with its enable bit clear.
  const bool also_blocks = info.version <= 10;
  auto finish = [&](WmPlane& p, const DdbRange& main, const DdbRange& y) {
    for (int l = level + 1; l < levels; ++l) {
      if (p.planar) {
        if (p.wm[l].min_ddb > y.size() || p.uv_min_ddb[l] > main.size() || (also_blocks && p.wm[l].blocks > y.size())) p.wm[l] = WmLevel{};
      } else {
        check_level(&p.wm[l], main.size(), also_blocks);
      }
      if (!p.wm[l].enable) {
        p.wm[l].blocks = p.wm[l - 1].blocks;
        p.wm[l].lines = p.wm[l - 1].lines;
        p.wm[l].ignore_lines = p.wm[l - 1].ignore_lines;
      }
    }
    for (int l = levels; l < 8; ++l) p.wm[l] = WmLevel{};
    check_level(&p.trans, p.planar ? y.size() : main.size(), false);
    check_level(&p.sagv0, main.size(), false);
    check_level(&p.sagv_trans, main.size(), false);
  };
  for (uint32_t i = 0; i < planes; ++i)
    if (r.plane[i].enabled) finish(r.plane[i], r.ddb[i], r.ddb_y[i]);
  if (r.cursor.enabled) finish(r.cursor, r.cursor_ddb, DdbRange{});

  r.sagv_ok = wm_pipe_tolerates_sagv(ctx, in, r);
  *out = r;
  return WmStatus::Ok;
}

// ------------------------------------------------------------------ registers

uint32_t wm_level_value(const WmLevel& level) {
  return reg::kPlaneWmEn.place(level.enable) | reg::kPlaneWmIgnoreLines.place(level.ignore_lines) |
         reg::kPlaneWmAutoMinAllocEn.place(level.auto_min_alloc) | reg::kPlaneWmLinesMask.place(level.lines) |
         reg::kPlaneWmBlocksMask.place(level.blocks);
}

uint32_t wm_ddb_value(const DdbRange& range) {
  if (range.size() == 0) return 0;
  return reg::PlaneBufEnd(uint32_t(range.end) - 1u) | reg::PlaneBufStart(range.start);
}

uint32_t wm_min_buf_value(uint16_t min_blocks) {
  return min_blocks ? reg::kPlaneAutoMinDbufEn.place(1) | reg::kPlaneMinDbufBlocksMask.place(min_blocks) : 0u;
}

void wm_write_plane(driver::IRegisterSpace& r, const WmContext& ctx, uint8_t pipe, uint8_t plane, const WmPipeResult& result, bool sagv_on) {
  if (plane >= kWmMaxPlanes) [[unlikely]] return;
  const WmPlane& p = result.plane[plane];
  const uint8_t levels = wm_levels(ctx.info);
  const bool sagv = sagv_on && wm_has_sagv_wm(ctx.info);
  const bool hw = wm_has_hw_sagv_wm(ctx.info);
  for (uint8_t level = 0; level < levels; ++level)
    r.write32(reg::PlaneWm(pipe, plane, level), wm_level_value(level == 0 && sagv && !hw ? p.sagv0 : p.wm[level]));
  r.write32(reg::PlaneWmTrans(pipe, plane), wm_level_value(sagv && !hw ? p.sagv_trans : p.trans));
  if (hw) {
    r.write32(reg::PlaneWmSagv(pipe, plane), wm_level_value(sagv ? p.sagv0 : p.wm[0]));
    r.write32(reg::PlaneWmSagvTrans(pipe, plane), wm_level_value(sagv ? p.sagv_trans : p.trans));
  }
  r.write32(reg::PlaneBufCfg(pipe, plane), wm_ddb_value(result.ddb[plane]));
  if (ctx.info.version < 11) r.write32(reg::PlaneNv12BufCfg(pipe, plane), wm_ddb_value(result.ddb_y[plane]));
  if (ctx.info.version >= 30) r.write32(reg::PlaneMinBufCfg(pipe, plane), wm_min_buf_value(result.min_ddb[plane]));
}

void wm_write_cursor(driver::IRegisterSpace& r, const WmContext& ctx, uint8_t pipe, const WmPipeResult& result, bool sagv_on) {
  const WmPlane& p = result.cursor;
  const uint8_t levels = wm_levels(ctx.info);
  const bool sagv = sagv_on && wm_has_sagv_wm(ctx.info);
  const bool hw = wm_has_hw_sagv_wm(ctx.info);
  for (uint8_t level = 0; level < levels; ++level)
    r.write32(reg::CurWm(pipe, level), wm_level_value(level == 0 && sagv && !hw ? p.sagv0 : p.wm[level]));
  r.write32(reg::CurWmTrans(pipe), wm_level_value(sagv && !hw ? p.sagv_trans : p.trans));
  if (hw) {
    r.write32(reg::CurWmSagv(pipe), wm_level_value(sagv ? p.sagv0 : p.wm[0]));
    r.write32(reg::CurWmSagvTrans(pipe), wm_level_value(sagv ? p.sagv_trans : p.trans));
  }
  r.write32(reg::CurBufCfg(pipe), wm_ddb_value(result.cursor_ddb));
}

uint32_t wm_linetime_value(const WmContext& ctx, uint32_t htotal, uint32_t pixel_rate_khz) {
  if (pixel_rate_khz == 0) [[unlikely]] return 0;
  uint64_t v = ceil_div(uint64_t(htotal) * 8000u, pixel_rate_khz);
  if (ctx.ipc && (ctx.info.platform == Platform::Broxton || ctx.info.platform == Platform::GeminiLake)) v /= 2;   // Display WA #1135
  return uint32_t(min64(v, 0x1FFu));
}

uint32_t wm_pkgc_latency_value(const WmContext& ctx, uint32_t max_linetime_us, bool any_vrr, uint32_t flipq_exec_us) {
  uint64_t latency = ctx.latency.max_from(1);
  uint64_t wake = flipq_exec_us;
  // Wa_22020432604: the added wake time field does not work on 20-30; fold it into the latency.
  if (latency && ctx.info.version >= 20 && ctx.info.version <= 30) latency += wake, wake = 0;
  const uint64_t all_ones = reg::kLnlPkgCLatencyMask.mask();
  if (any_vrr || max_linetime_us == 0 || latency == 0) {
    latency = all_ones;
    wake = 0;
  } else {
    latency = ceil_div(latency, max_linetime_us) * max_linetime_us;   // Wa_22020299601: a multiple of the line time
    latency = min64(latency, all_ones);
    wake = min64(wake, reg::kLnlAddedWakeTimeMask.mask() >> 16);
  }
  return reg::kLnlAddedWakeTimeMask.place(uint32_t(wake)) | reg::kLnlPkgCLatencyMask.place(uint32_t(latency));
}

bool wm_ipc_allowed(const DisplayInfo& info, const DramInfo& dram) {
  if (info.platform == Platform::Skylake) return false;
  if (kaby_class(info)) return dram.symmetric;
  return true;
}

void wm_set_ipc(driver::IRegisterSpace& r, bool enable) {
  r.update32(reg::kDispArbCtl2, reg::kDispIpcEnable.mask(), enable ? reg::kDispIpcEnable.mask() : 0u);
}

WmStatus ddb_update_order(const DdbRange (&old_ranges)[4], const DdbRange (&new_ranges)[4], uint8_t pipes, uint8_t (&order)[4],
                          bool (&wait_after)[4], uint8_t* count) {
  DdbRange current[4] = {old_ranges[0], old_ranges[1], old_ranges[2], old_ranges[3]};
  uint8_t remaining = pipes & 0xFu, n = 0;
  while (remaining) {
    bool progress = false;
    for (uint8_t p = 0; p < 4; ++p) {
      if (!((remaining >> p) & 1u)) continue;
      bool clash = false;
      for (uint8_t q = 0; q < 4; ++q) clash |= q != p && overlaps(new_ranges[p], current[q]);
      if (clash) continue;
      const DdbRange& o = old_ranges[p];
      const DdbRange& w = new_ranges[p];
      remaining = uint8_t(remaining & ~(1u << p));
      const bool moved_or_shrunk = o.size() && (o.start != w.start || w.end < o.end);
      order[n] = p;
      wait_after[n] = moved_or_shrunk && remaining != 0;
      current[p] = w;
      ++n;
      progress = true;
    }
    if (!progress) [[unlikely]] {
      *count = n;
      return WmStatus::OrderImpossible;
    }
  }
  *count = n;
  return WmStatus::Ok;
}

}  // namespace hardware::intel_display_skl

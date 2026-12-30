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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Scanout.hpp"

namespace hardware::intel_xe2 {

namespace {

using F = intel_display_skl::PixelFormat;
using M = intel_display_skl::Modifier;

// Bytes per pixel of the formats a scanout of this family may use (the display unit's FormatInfo lives in its .cpp, which this
// unit does not link). 0 for the semi-planar and indexed formats, whose layout this file does not check.
uint32_t format_cpp(F f) {
  switch (f) {
    case F::Rgb565: return 2;
    case F::Xrgb8888: case F::Xbgr8888: case F::Argb8888: case F::Abgr8888:
    case F::Xrgb2101010: case F::Xbgr2101010: case F::Argb2101010: case F::Abgr2101010:
    case F::Xyuv8888: case F::Xvyu2101010:
    case F::Yuyv: case F::Yvyu: case F::Uyvy: case F::Vyuy: return 4;   // packed 4:2:2: 2 pixels in 4 bytes, checked per pixel pair below
    case F::Xrgb16161616F: case F::Xbgr16161616F: case F::Argb16161616F: case F::Abgr16161616F:
    case F::Y210: case F::Y212: case F::Y216: case F::Xvyu12_16161616: case F::Xvyu16161616: return 8;
    default: return 0;
  }
}

constexpr bool packed_422(F f) { return f == F::Yuyv || f == F::Yvyu || f == F::Uyvy || f == F::Vyuy || f == F::Y210 || f == F::Y212 || f == F::Y216; }

uint16_t display_major(const Xe2Identity& identity) { return uint16_t(identity.display_version / 100u); }

}  // namespace

const char* scanout_status_name(Xe2ScanoutStatus status) {
  switch (status) {
    case Xe2ScanoutStatus::Ok: return "ok";
    case Xe2ScanoutStatus::NoDisplay: return "no display engine";
    case Xe2ScanoutStatus::BadModifier: return "modifier not supported on this part";
    case Xe2ScanoutStatus::BadFormat: return "format not supported with this modifier";
    case Xe2ScanoutStatus::BadTiling: return "tiling not allowed for scanout";
    case Xe2ScanoutStatus::BadSize: return "framebuffer size invalid";
    case Xe2ScanoutStatus::BadStride: return "framebuffer pitch invalid";
    case Xe2ScanoutStatus::BadAlignment: return "framebuffer address not aligned";
    case Xe2ScanoutStatus::NotMappable: return "framebuffer above 4 GiB of GGTT";
    case Xe2ScanoutStatus::BadPlacement: return "framebuffer memory not usable for compressed scanout";
    case Xe2ScanoutStatus::BadPatIndex: return "render PAT index does not match the modifier";
  }
  return "unknown";
}

bool scanout_display_present(const Xe2Identity& identity) {
  return identity.platform < Xe2Platform::Count && identity.properties().has_display && identity.display_version != 0;
}

bool scanout_modifier_compressed(uint64_t drm_modifier) { return drm_modifier == kModTile4LnlCcs || drm_modifier == kModTile4BmgCcs; }

Xe2ScanoutStatus scanout_modifier(const Xe2Identity& identity, uint64_t drm_modifier, M* out) {
  if (!scanout_display_present(identity)) [[unlikely]] return Xe2ScanoutStatus::NoDisplay;
  const uint16_t major = display_major(identity);
  const bool discrete = identity.properties().discrete;
  M m = M::Count;
  switch (drm_modifier) {
    case kModLinear: m = M::Linear; break;
    case kModXTiled: m = major < 30 ? M::XTiled : M::Count; break;   // X tiling ends with display version 30 (9.2)
    case kModTile4: m = M::Tile4; break;
    case kModTile4LnlCcs: m = !discrete && major >= 20 ? M::Tile4LnlCcs : M::Count; break;
    case kModTile4BmgCcs: m = discrete && major >= 14 ? M::Tile4BmgCcs : M::Count; break;
    default: break;
  }
  if (m == M::Count) [[unlikely]] return Xe2ScanoutStatus::BadModifier;
  *out = m;
  return Xe2ScanoutStatus::Ok;
}

bool scanout_compressed_format(F format) {
  switch (format) {
    case F::Xrgb8888: case F::Xbgr8888: case F::Argb8888: case F::Abgr8888:
    case F::Xrgb2101010: case F::Xbgr2101010: case F::Argb2101010: case F::Abgr2101010:
    case F::Xrgb16161616F: case F::Xbgr16161616F: case F::Argb16161616F: case F::Abgr16161616F: return true;
    default: return false;
  }
}

bool scanout_tiling_allowed(const Xe2Identity& identity, Tiling tiling) {
  switch (tiling) {
    case Tiling::Linear: case Tiling::Tile4: return true;
    case Tiling::X: return display_major(identity) < 30;
    case Tiling::Tile64: case Tiling::HiZ: return false;
  }
  return false;
}

Tiling scanout_modifier_tiling(uint64_t drm_modifier) {
  if (drm_modifier == kModLinear) return Tiling::Linear;
  if (drm_modifier == kModXTiled) return Tiling::X;
  return Tiling::Tile4;
}

uint8_t scanout_pat_index(const Xe2Identity& identity, bool compressed) {
  if (!scanout_display_present(identity) || identity.graphics == nullptr) [[unlikely]] return kNoPatIndex;
  Xe2PatTable table;
  if (!pat_table(identity.graphics_version(), &table)) [[unlikely]] return kNoPatIndex;
  const uint8_t index = compressed ? kPatCompressedScanout : kPatScanout;
  if (index >= table.count || !table.listed[index] || pat_compressed(table.value[index]) != compressed) [[unlikely]] return kNoPatIndex;
  return index;
}

Xe2ScanoutStatus check_scanout(const Xe2Identity& identity, const Xe2PatTable& pat, const Xe2ScanoutFb& fb) {
  M m = M::Count;
  const Xe2ScanoutStatus ms = scanout_modifier(identity, fb.modifier, &m);
  if (ms != Xe2ScanoutStatus::Ok) [[unlikely]] return ms;
  const bool compressed = scanout_modifier_compressed(fb.modifier);
  if (uint32_t(fb.format) >= uint32_t(F::Count)) [[unlikely]] return Xe2ScanoutStatus::BadFormat;
  if (compressed && !scanout_compressed_format(fb.format)) [[unlikely]] return Xe2ScanoutStatus::BadFormat;
  const uint32_t cpp = format_cpp(fb.format);
  if (cpp == 0) [[unlikely]] return Xe2ScanoutStatus::BadFormat;   // semi-planar and indexed layouts are not checked here
  if (!scanout_tiling_allowed(identity, scanout_modifier_tiling(fb.modifier))) [[unlikely]] return Xe2ScanoutStatus::BadTiling;

  // Sizes and pitch.
  if (fb.width == 0 || fb.height == 0 || fb.pitch == 0) [[unlikely]] return Xe2ScanoutStatus::BadSize;
  const uint64_t width = packed_422(fb.format) ? (uint64_t(fb.width) + 1u) / 2u : fb.width;   // 4:2:2: cpp per pixel pair
  if (uint64_t(fb.pitch) < width * cpp) [[unlikely]] return Xe2ScanoutStatus::BadStride;
  uint32_t tile_bytes = 64, tile_rows = 1;   // linear: the stride unit
  if (m == M::XTiled) {
    tile_bytes = kScanoutXTileBytes;
    tile_rows = kScanoutXTileRows;
  } else if (m != M::Linear) {
    tile_bytes = kScanoutTile4Bytes;
    tile_rows = kScanoutTile4Rows;
  }
  if (fb.pitch % tile_bytes) [[unlikely]] return Xe2ScanoutStatus::BadStride;
  if (compressed && fb.pitch % (kCompressedPitchTiles * kScanoutTile4Bytes)) [[unlikely]] return Xe2ScanoutStatus::BadStride;
  const uint64_t rows = (uint64_t(fb.height) + tile_rows - 1u) / tile_rows * tile_rows;
  const uint64_t needed = rows * fb.pitch;   // at most 2^32 * 2^32: no wrap in 64 bits
  if (fb.buffer_bytes < needed) [[unlikely]] return Xe2ScanoutStatus::BadSize;

  // GGTT placement.
  const uint64_t alignment = compressed ? kCompressedSurfaceAlignment : kScanoutPageAlignment;
  if (fb.ggtt_address & (alignment - 1u)) [[unlikely]] return Xe2ScanoutStatus::BadAlignment;
  if (fb.ggtt_address >= kScanoutAddressLimit || needed > kScanoutAddressLimit - fb.ggtt_address) [[unlikely]]
    return Xe2ScanoutStatus::NotMappable;

  // Battlemage's compressed scanout: local memory in contiguous 64 KiB units, a size that is a multiple of 64 KiB.
  if (fb.modifier == kModTile4BmgCcs) {
    if (fb.memory != Xe2ScanoutMemory::Local || fb.buffer_bytes % kBmgCcsUnit || fb.extents.empty()) [[unlikely]]
      return Xe2ScanoutStatus::BadPlacement;
    uint64_t covered = 0;
    for (const Xe2PhysExtent& extent : fb.extents) {
      if (extent.bytes == 0 || (extent.address | extent.bytes) % kBmgCcsUnit) [[unlikely]] return Xe2ScanoutStatus::BadPlacement;
      if (extent.bytes > fb.buffer_bytes - covered) [[unlikely]] return Xe2ScanoutStatus::BadPlacement;
      covered += extent.bytes;
    }
    if (covered != fb.buffer_bytes) [[unlikely]] return Xe2ScanoutStatus::BadPlacement;
  }

  // The render PAT index: compressed data under an uncompressed modifier (or the reverse) would be shown raw.
  if (fb.render_pat_index != kNoPatIndex) {
    const uint32_t index = fb.render_pat_index;
    if (index >= pat.count || index >= kPatEntries || !pat.listed[index]) [[unlikely]] return Xe2ScanoutStatus::BadPatIndex;
    if (pat_compressed(pat.value[index]) != compressed) [[unlikely]] return Xe2ScanoutStatus::BadPatIndex;
  }
  return Xe2ScanoutStatus::Ok;
}

Xe2ScanoutStatus scanout_plane_state(const Xe2Identity& identity, const Xe2PatTable& pat, const Xe2ScanoutFb& fb,
                                     intel_display_skl::PlaneState* state) {
  const Xe2ScanoutStatus status = check_scanout(identity, pat, fb);
  if (status != Xe2ScanoutStatus::Ok) [[unlikely]] return status;
  M m = M::Count;
  if (scanout_modifier(identity, fb.modifier, &m) != Xe2ScanoutStatus::Ok) [[unlikely]] return Xe2ScanoutStatus::BadModifier;
  state->format = fb.format;
  state->modifier = m;
  state->fb_width = fb.width;
  state->fb_height = fb.height;
  state->pitch = fb.pitch;
  state->surface = fb.ggtt_address;
  if (state->src_w == 0 || state->src_h == 0) {
    state->src_x = 0;
    state->src_y = 0;
    state->src_w = fb.width;
    state->src_h = fb.height;
  }
  state->aux_distance = 0;   // flat CCS: no auxiliary surface (12.1)
  state->aux_stride = 0;
  state->clear_color = 0;    // no clear colour with modifiers 16 and 17
  state->uv_surface = 0;
  state->uv_pitch = 0;
  return Xe2ScanoutStatus::Ok;
}

bool scanout_needs_display_flush(const Xe2PatTable& pat, uint8_t render_pat_index) {
  const uint32_t index = render_pat_index;
  if (index >= pat.count || index >= kPatEntries || !pat.listed[index]) return true;   // unknown: flush (a flush is always safe)
  return pat_l3_policy(pat.value[index]) == L3Policy::TransientDisplay;
}

FlushStatus flush_before_flip(IntelXe2Flush& flush, const Xe2PatTable& pat, uint8_t render_pat_index) {
  if (!scanout_needs_display_flush(pat, render_pat_index)) return FlushStatus::Ok;
  return flush.flush_for_display();
}

Xe2ConsolePlacement console_framebuffer_placement(const Xe2Identity& identity, uint64_t bytes, uint64_t stolen_free_bytes) {
  if (!scanout_display_present(identity)) [[unlikely]] return Xe2ConsolePlacement::None;
  if (device_workarounds(identity).display_ggtt_22019338487) return Xe2ConsolePlacement::SystemWriteCombined;
  if (bytes != 0 && bytes <= stolen_free_bytes) return Xe2ConsolePlacement::Stolen;
  return identity.properties().discrete ? Xe2ConsolePlacement::Local : Xe2ConsolePlacement::SystemWriteCombined;
}

}  // namespace hardware::intel_xe2

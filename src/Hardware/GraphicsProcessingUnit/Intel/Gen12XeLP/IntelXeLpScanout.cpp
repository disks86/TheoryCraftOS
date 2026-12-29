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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"

namespace hardware::intel_xelp {

using intel_display_skl::Modifier;
using intel_display_skl::PixelFormat;
using intel_display_skl::PlaneState;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kGgttSurfaceLimit = uint64_t{1} << 32;   // PLANE_SURF and AUX_DIST hold 32-bit addresses

// The layout of each display format, in PixelFormat order: Packed with its bits per pixel, or a two-plane YUV kind.
constexpr XeLpScanoutFormat kFormats[] = {
    {XeLpFbFormat::Packed, 8},  {XeLpFbFormat::Packed, 16},                              // C8, Rgb565
    {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32},   // 8888
    {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32},   // 2101010
    {XeLpFbFormat::Packed, 64}, {XeLpFbFormat::Packed, 64}, {XeLpFbFormat::Packed, 64}, {XeLpFbFormat::Packed, 64},   // 16161616F
    {XeLpFbFormat::Packed, 16}, {XeLpFbFormat::Packed, 16}, {XeLpFbFormat::Packed, 16}, {XeLpFbFormat::Packed, 16},   // YUYV .. VYUY
    {XeLpFbFormat::Packed, 32},                                                          // XYUV8888
    {XeLpFbFormat::Nv12, 0},    {XeLpFbFormat::P01x, 0},    {XeLpFbFormat::P01x, 0},    {XeLpFbFormat::P01x, 0},      // NV12, P01x
    {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32}, {XeLpFbFormat::Packed, 32},                               // Y21x
    {XeLpFbFormat::Packed, 32},                                                          // XVYU2101010
    {XeLpFbFormat::Packed, 64}, {XeLpFbFormat::Packed, 64},                              // XVYU12_16161616, XVYU16161616
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == static_cast<size_t>(PixelFormat::Count),
              "one entry per display pixel format");

}  // namespace

XeLpScanoutCaching scanout_caching(const XeLpFeatures& features, bool mesa_mapping) {
  XeLpScanoutCaching c;
  c.mocs = mocs_usage(features.mocs).displayable;
  c.pat = static_cast<uint8_t>(mesa_mapping ? mesa_pat_index(true) : pat_index(intel_mem::CacheLevel::DisplayWriteThrough));
  return c;
}

bool scanout_format(PixelFormat format, XeLpScanoutFormat* out) {
  const auto index = static_cast<size_t>(format);
  if (out == nullptr || index >= static_cast<size_t>(PixelFormat::Count)) [[unlikely]] return false;
  *out = kFormats[index];
  return true;
}

MemStatus scanout_modifier(uint64_t drm_modifier, Modifier* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  switch (drm_modifier) {
    case kModYTiledGen12RcCcs: *out = Modifier::YTiledGen12RcCcs; return MemStatus::Ok;
    case kModYTiledGen12McCcs: *out = Modifier::YTiledGen12McCcs; return MemStatus::Ok;
    case kModYTiledGen12RcCcsCc: *out = Modifier::YTiledGen12RcCcsCc; return MemStatus::Ok;
    default: return MemStatus::Unsupported;
  }
}

MemStatus scanout_plane_state(const XeLpScanoutFb& fb, PlaneState* state) {
  if (state == nullptr) [[unlikely]] return MemStatus::BadArgument;
  Modifier modifier = Modifier::Linear;
  if (MemStatus s = scanout_modifier(fb.modifier, &modifier); s != MemStatus::Ok) [[unlikely]] return s;
  XeLpScanoutFormat format;
  if (!scanout_format(fb.format, &format)) [[unlikely]] return MemStatus::BadArgument;

  XeLpFbRequest request;
  request.modifier = fb.modifier;
  request.format = format.format;
  request.bits_per_pixel = format.format == XeLpFbFormat::Packed ? format.bits_per_pixel : 32;
  request.width = fb.width;
  request.height = fb.height;
  if (MemStatus s = check_framebuffer(request, fb.layout, fb.buffer_bytes); s != MemStatus::Ok) [[unlikely]] return s;
  // Two-plane YUV is only laid out with modifier 7 (check_framebuffer refuses it with 6 and 8): the display's plane state cannot carry
  // the Y plane's CCS distance next to the UV plane's (R10).
  if (format.format != XeLpFbFormat::Packed) [[unlikely]] return MemStatus::Unsupported;

  // The planes' ends are inside the buffer (check_framebuffer), so the buffer's end bounds them all.
  if ((fb.ggtt_address & (kCcsMainAlign - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (fb.ggtt_address >= kGgttSurfaceLimit || fb.buffer_bytes > kGgttSurfaceLimit - fb.ggtt_address) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  const XeLpFbPlane& main = fb.layout.plane[0];
  const XeLpFbPlane& ccs = fb.layout.plane[1];
  if (ccs.offset <= main.offset) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t aux_distance = ccs.offset - main.offset;
  if ((aux_distance & (kPage - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;

  uint64_t clear_color = 0;
  if (fb.modifier == kModYTiledGen12RcCcsCc) {
    XeLpClearColor color;
    if (!read_clear_color(fb.clear_color_block, &color)) [[unlikely]] return MemStatus::BadArgument;
    clear_color = color.converted;
  }

  PlaneState s = *state;
  s.format = fb.format;
  s.modifier = modifier;
  s.fb_width = fb.width;
  s.fb_height = fb.height;
  s.pitch = main.pitch;
  s.surface = fb.ggtt_address + main.offset;
  s.uv_surface = 0;
  s.uv_pitch = 0;
  s.aux_distance = static_cast<uint32_t>(aux_distance);   // below 4 GiB: both planes end inside a buffer below 4 GiB
  s.aux_stride = 0;                                       // Gen12: no AUX stride (the CCS pitch follows from the main pitch)
  s.clear_color = clear_color;
  if (s.src_w == 0 || s.src_h == 0) {
    s.src_x = 0, s.src_y = 0, s.src_w = fb.width, s.src_h = fb.height;
  }
  *state = s;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp

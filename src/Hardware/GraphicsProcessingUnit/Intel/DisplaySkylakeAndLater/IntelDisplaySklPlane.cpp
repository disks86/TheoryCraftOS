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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
using F = PixelFormat;
using M = Modifier;

// cpp, alpha, yuv, semi-planar, HDR planes only (11+), first version.
constexpr FormatInfo kFormats[] = {
    {1, false, false, false, false, 9},  {2, false, false, false, false, 9},                                         // C8, RGB565
    {4, false, false, false, false, 9},  {4, false, false, false, false, 9},  {4, true, false, false, false, 9},  {4, true, false, false, false, 9},
    {4, false, false, false, false, 9},  {4, false, false, false, false, 9},  {4, true, false, false, false, 11}, {4, true, false, false, false, 11},
    {8, false, false, false, true, 9},   {8, false, false, false, true, 9},   {8, true, false, false, true, 11},  {8, true, false, false, true, 11},
    {2, false, true, false, false, 9},   {2, false, true, false, false, 9},   {2, false, true, false, false, 9},  {2, false, true, false, false, 9},
    {4, false, true, false, false, 9},                                                                            // XYUV8888
    {1, false, true, true, false, 9},    {2, false, true, true, false, 10},   {2, false, true, true, false, 10},  {2, false, true, true, false, 10},
    {4, false, true, false, false, 11},  {4, false, true, false, false, 11},  {4, false, true, false, false, 11}, {4, false, true, false, false, 11},
    {8, false, true, false, true, 11},   {8, false, true, false, true, 11},
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == uint32_t(F::Count), "one entry per format");

// PLANE_CTL format field values (absolute), the RGBX order bit and the YUV 4:2:2 order.
constexpr uint32_t kFmt422 = 0, kFmtNv12 = 1u << 24, kFmt2101010 = 2u << 24, kFmtP010 = 3u << 24, kFmt8888 = 4u << 24, kFmtP012 = 5u << 24,
                   kFmtF16 = 6u << 24, kFmtP016 = 7u << 24, kFmtXyuv = 8u << 24, kFmtIndexed = 12u << 24, kFmt565 = 14u << 24, kFmtY210 = 1u << 23,
                   kFmtY212 = 3u << 23, kFmtY216 = 5u << 23, kFmtY410 = 7u << 23, kFmtY412 = 9u << 23, kFmtY416 = 11u << 23;
constexpr uint32_t kFormatMaskSkl = 0xFu << 24, kFormatMaskIcl = 0x1Fu << 23;
constexpr uint32_t kOrderRgbx = 1u << 20, kOrderUyvy = 1u << 16, kOrderYvyu = 2u << 16, kOrderVyuy = 3u << 16;
constexpr uint32_t kTiledX = 1u << 10, kTiledY = 4u << 10, kTiledYf = 5u << 10, kTiled4 = 5u << 10, kTiledMask = 7u << 10;
constexpr uint32_t kRenderDecompression = 1u << 15, kClearColorDisable = 1u << 13, kMediaDecompression = 1u << 4;
constexpr uint32_t kPlaneGammaDisable9 = 1u << 13, kPipeGamma = 1u << 30, kPipeCsc = 1u << 23, kBt709 = 1u << 18, kRangeCorrectionOff = 1u << 28;
constexpr uint32_t kFlipHorizontal = 1u << 8;
constexpr uint32_t kAlphaSw = 2u << 4, kAlphaHw = 3u << 4, kAlphaMask = 3u << 4;
constexpr uint32_t kKeySource = 1u << 21, kKeyDestination = 2u << 21;
// PLANE_COLOR_CTL
constexpr uint32_t kColorPlaneGammaDisable = 1u << 13, kColorInputCsc = 1u << 20, kColorPlaneCsc = 1u << 21, kColorPreCscGamma = 1u << 14,
                   kColorCsc601 = 1u << 17, kColorCsc709 = 2u << 17, kColorCsc2020 = 3u << 17, kColorPostCscMultseg = 1u << 15;

uint32_t format_bits(F f) {
  switch (f) {
    case F::C8: return kFmtIndexed;
    case F::Rgb565: return kFmt565;
    case F::Xrgb8888: case F::Argb8888: return kFmt8888;
    case F::Xbgr8888: case F::Abgr8888: return kFmt8888 | kOrderRgbx;
    case F::Xrgb2101010: case F::Argb2101010: return kFmt2101010;
    case F::Xbgr2101010: case F::Abgr2101010: return kFmt2101010 | kOrderRgbx;
    case F::Xrgb16161616F: case F::Argb16161616F: return kFmtF16;
    case F::Xbgr16161616F: case F::Abgr16161616F: return kFmtF16 | kOrderRgbx;
    case F::Yuyv: return kFmt422;
    case F::Uyvy: return kFmt422 | kOrderUyvy;
    case F::Yvyu: return kFmt422 | kOrderYvyu;
    case F::Vyuy: return kFmt422 | kOrderVyuy;
    case F::Xyuv8888: return kFmtXyuv;
    case F::Nv12: return kFmtNv12;
    case F::P010: return kFmtP010;
    case F::P012: return kFmtP012;
    case F::P016: return kFmtP016;
    case F::Y210: return kFmtY210;
    case F::Y212: return kFmtY212;
    case F::Y216: return kFmtY216;
    case F::Xvyu2101010: return kFmtY410;
    case F::Xvyu12_16161616: return kFmtY412;
    case F::Xvyu16161616: return kFmtY416;
    case F::Count: break;
  }
  return 0;
}

constexpr bool is_rgb8888(F f) { return f == F::Xrgb8888 || f == F::Xbgr8888 || f == F::Argb8888 || f == F::Abgr8888; }
constexpr bool is_p01x(F f) { return f == F::P010 || f == F::P012 || f == F::P016; }
constexpr bool rc_ccs(M m) {
  return m == M::YTiledCcs || m == M::YfTiledCcs || m == M::YTiledGen12RcCcs || m == M::YTiledGen12RcCcsCc || m == M::Tile4Dg2RcCcs ||
         m == M::Tile4Dg2RcCcsCc || m == M::Tile4MtlRcCcs || m == M::Tile4MtlRcCcsCc || m == M::Tile4LnlCcs || m == M::Tile4BmgCcs;
}
constexpr bool mc_ccs(M m) { return m == M::YTiledGen12McCcs || m == M::Tile4Dg2McCcs || m == M::Tile4MtlMcCcs; }
constexpr bool cc_modifier(M m) { return m == M::YTiledGen12RcCcsCc || m == M::Tile4Dg2RcCcsCc || m == M::Tile4MtlRcCcsCc; }
constexpr bool is_y_family(M m) {
  return m == M::YTiled || m == M::YTiledCcs || m == M::YTiledGen12RcCcs || m == M::YTiledGen12McCcs || m == M::YTiledGen12RcCcsCc;
}
constexpr bool is_yf_family(M m) { return m == M::YfTiled || m == M::YfTiledCcs; }
constexpr bool is_tile4_family(M m) { return uint8_t(m) >= uint8_t(M::Tile4) && m != M::Count; }
bool has_tile4(const DisplayInfo& info) { return info.platform == Platform::Dg2 || info.version >= 14; }
bool y_tiling(const DisplayInfo& info) { return info.version <= 12 || (info.version == 13 && info.platform != Platform::Dg2); }
bool wa_14010477008(const DisplayInfo& info) {
  return info.platform == Platform::Dg1 || info.platform == Platform::RocketLake ||
         (info.platform == Platform::TigerLake && info.stepping.known() && !info.stepping.future && info.stepping.code() < step('D', 0).code());
}
uint32_t ctl_rotation(Rotation r) {
  // The hardware's 90 and 270 are DRM's 270 and 90.
  switch (r) {
    case Rotation::R0: return 0;
    case Rotation::R90: return 3;
    case Rotation::R180: return 2;
    case Rotation::R270: return 1;
  }
  return 0;
}
}  // namespace

const char* plane_status_name(PlaneStatus status) {
  switch (status) {
    case PlaneStatus::Ok: return "ok";
    case PlaneStatus::NoSuchPlane: return "no such plane";
    case PlaneStatus::BadFormat: return "pixel format not supported on this plane";
    case PlaneStatus::BadModifier: return "tiling modifier not supported on this plane";
    case PlaneStatus::BadSize: return "plane size out of range";
    case PlaneStatus::BadStride: return "plane stride out of range";
    case PlaneStatus::BadRotation: return "rotation not supported";
    case PlaneStatus::EdgeRestriction: return "plane too close to the pipe edge";
    case PlaneStatus::OddSourceX: return "odd source position with semi-planar YUV";
    case PlaneStatus::KeyNotAllowed: return "colour key not allowed with this format";
    case PlaneStatus::BadAlignment: return "surface address misaligned";
    case PlaneStatus::NoAsyncFlip: return "asynchronous flip not possible";
    case PlaneStatus::NoYPlane: return "no Y plane for a semi-planar format";
    case PlaneStatus::BadCursor: return "cursor size or format not supported";
    case PlaneStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

FormatInfo format_info(PixelFormat format) { return uint8_t(format) < uint8_t(F::Count) ? kFormats[uint8_t(format)] : FormatInfo{}; }

bool plane_is_hdr(const DisplayInfo& info, uint8_t plane) { return info.version >= 11 && plane < 3; }

bool plane_is_nv12_y(const DisplayInfo& info, uint8_t plane) {
  if (info.version < 11) return false;
  const bool low = info.platform == Platform::RocketLake || info.version >= 13;
  return low ? plane == 3 || plane == 4 : plane == 5 || plane == 6;
}

uint8_t nv12_y_plane(const DisplayInfo& info, uint8_t pipe, uint8_t which) {
  if (info.version < 11 || which > 1 || !info.has_pipe(pipe)) [[unlikely]] return 0xFF;
  const bool low = info.platform == Platform::RocketLake || info.version >= 13;
  const uint8_t plane = uint8_t((low ? 3 : 5) + which);
  return plane < info.planes_per_pipe[pipe] ? plane : uint8_t(0xFF);
}

bool format_supported(const DisplayInfo& info, uint8_t pipe, uint8_t plane, PixelFormat format) {
  if (!info.has_pipe(pipe) || plane >= info.planes_per_pipe[pipe] || uint8_t(format) >= uint8_t(F::Count)) [[unlikely]] return false;
  const FormatInfo fi = kFormats[uint8_t(format)];
  if (fi.min_version > info.version) return false;
  if (info.version >= 11) {
    if (fi.hdr_only && !plane_is_hdr(info, plane)) return false;
    if (fi.semi_planar && plane_is_nv12_y(info, plane)) return false;
    return true;
  }
  if (fi.semi_planar) {
    if (workaround_applies(info, PchType::None, Workaround::Wa0870)) return false;
    if (plane > 1) return false;                         // planes 1-2
    if (info.version == 9 && pipe > kPipeB) return false;   // of pipes A/B on version 9
  }
  return true;
}

bool modifier_is_ccs(Modifier m) { return rc_ccs(m) || mc_ccs(m); }

bool modifier_supported(const DisplayInfo& info, uint8_t pipe, uint8_t plane, Modifier m) {
  if (!info.has_pipe(pipe) || plane >= info.planes_per_pipe[pipe]) [[unlikely]] return false;
  const uint8_t v = info.version;
  switch (m) {
    case M::Linear: return true;
    case M::XTiled: return v < 30;
    case M::YTiled: return y_tiling(info);
    case M::YfTiled: return v <= 11;
    case M::YTiledCcs:
    case M::YfTiledCcs:
      if (v > 11) return false;
      if (v == 11) return true;
      if (pipe > kPipeB) return false;
      return v == 10 || plane < 2;   // Skylake class: planes 1-2 of pipes A/B; Gemini Lake: every plane of A/B
    case M::YTiledGen12RcCcs:
    case M::YTiledGen12RcCcsCc: return (v == 12 || v == 13) && info.platform != Platform::Dg2;
    case M::YTiledGen12McCcs: return (v == 12 || v == 13) && info.platform != Platform::Dg2 && plane < 5 && !wa_14010477008(info);
    case M::Tile4: return has_tile4(info);
    case M::Tile4Dg2RcCcs:
    case M::Tile4Dg2RcCcsCc: return info.platform == Platform::Dg2;
    case M::Tile4Dg2McCcs: return info.platform == Platform::Dg2 && plane < 5;
    case M::Tile4MtlRcCcs:
    case M::Tile4MtlRcCcsCc: return v == 14 && !info.discrete;
    case M::Tile4MtlMcCcs: return v == 14 && !info.discrete && plane < 5;
    case M::Tile4LnlCcs: return v >= 20 && !info.discrete;
    case M::Tile4BmgCcs: return v >= 14 && info.discrete && info.platform != Platform::Dg2;
    case M::Count: break;
  }
  return false;
}

TileShape tile_shape(Modifier m, uint8_t cpp) {
  if (m == M::Linear) return {64, 1};
  if (m == M::XTiled) return {512, 8};
  if (is_yf_family(m)) {
    const uint32_t width = cpp == 1 ? 64u : cpp <= 4 ? 128u : 256u;
    return {width, 4096u / width};
  }
  return {128, 32};   // Y and Tile 4
}

uint32_t surface_alignment(const DisplayInfo& info, Modifier m, bool async, bool iommu, bool dpt) {
  if (info.version <= 11) {
    const uint32_t a = m == M::Linear || m == M::XTiled ? 256u * 1024u : 1024u * 1024u;
    return iommu && a < 64u * 1024u ? 64u * 1024u : a;
  }
  uint32_t a = modifier_is_ccs(m) && info.platform != Platform::Dg2 && info.version < 20 ? 16u * 1024u : 4096u;
  if (info.platform == Platform::AlderLakeP && async && a < 16u * 1024u) a = 16u * 1024u;
  return dpt && m != M::Linear ? a * 512u : a;
}

uint32_t cursor_alignment(const DisplayInfo& info, bool iommu) { return info.version <= 11 && iommu ? 64u * 1024u : 4096u; }

uint32_t plane_max_width(const DisplayInfo& info, uint8_t plane, Modifier m, PixelFormat format) {
  const FormatInfo fi = format_info(format);
  if (info.version == 9 || info.version == 10) {
    const bool yish = is_y_family(m) || is_yf_family(m);
    if (info.version == 9) return yish ? (fi.cpp == 8 ? 2048u : 4096u) : (fi.cpp == 8 ? 4096u : 5120u);
    return yish ? (fi.cpp == 8 ? 2048u : 5120u) : (fi.cpp == 8 ? 4096u : 5120u);
  }
  if (info.version >= 30) return fi.semi_planar ? 4096u : 6144u;
  return plane_is_hdr(info, plane) && fi.semi_planar ? 4096u : 5120u;
}

uint32_t plane_max_height(const DisplayInfo& info) { return info.version <= 10 ? 4096u : 4320u; }

uint32_t plane_min_width(const DisplayInfo& info, PixelFormat format) {
  const uint32_t cpp = format_info(format).cpp;
  if (info.version < 11 || cpp == 0) return 1;
  const uint32_t base = 16u / cpp;
  return info.platform == Platform::AlderLakeP || info.version >= 14 ? base : base + 2u;
}

uint32_t plane_max_stride_bytes(const DisplayInfo& info, PixelFormat format, Rotation rotation) {
  (void)rotation;   // the pixel limit counts bytes / bpp in both orientations
  const uint64_t cpp = format_info(format).cpp;
  const uint64_t pixels = info.version >= 13 ? 65536u : 8192u, bytes = info.version >= 13 ? 128u * 1024u : 32u * 1024u;
  const uint64_t by_pixels = pixels * cpp;
  return uint32_t(by_pixels < bytes ? by_pixels : bytes);
}

bool async_flip_allowed(const DisplayInfo& info, Modifier m) {
  if (info.version <= 11) {
    if (m == M::XTiled || m == M::YTiled) return true;
    if (info.version == 11) return m == M::YfTiled || m == M::YTiledCcs || m == M::YfTiledCcs;
    return false;
  }
  return m == M::Linear || m == M::XTiled || m == M::YTiled || m == M::Tile4 || m == M::YTiledGen12RcCcs || m == M::Tile4Dg2RcCcs ||
         m == M::Tile4MtlRcCcs;
}

RotatedView rotated_view(uint32_t height_tiles, uint32_t tile_height, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  RotatedView v;
  v.stride = height_tiles;
  v.width = h;
  v.height = w;
  const uint64_t total = uint64_t(height_tiles) * tile_height;
  v.offset_x = total >= uint64_t(y) + h ? uint32_t(total - y - h) : 0u;
  v.offset_y = x;
  return v;
}

PlaneStatus check_plane(const DisplayInfo& info, PchType pch, uint8_t pipe, uint8_t plane, const PlaneState& s) {
  if (!info.has_pipe(pipe) || plane >= info.planes_per_pipe[pipe]) [[unlikely]] return PlaneStatus::NoSuchPlane;
  if (!format_supported(info, pipe, plane, s.format)) [[unlikely]] return PlaneStatus::BadFormat;
  if (!modifier_supported(info, pipe, plane, s.modifier)) [[unlikely]] return PlaneStatus::BadModifier;
  const FormatInfo fi = format_info(s.format);
  // CCS: 8:8:8:8 RGB for render compression on 9-11 (the document gives no wider list for later versions), YUV for media compression.
  if (rc_ccs(s.modifier) && !is_rgb8888(s.format)) [[unlikely]] return PlaneStatus::BadModifier;
  if (mc_ccs(s.modifier) && !fi.yuv) [[unlikely]] return PlaneStatus::BadModifier;
  // Sizes.
  if (s.src_w == 0 || s.src_h == 0 || s.fb_width == 0 || s.fb_height == 0) [[unlikely]] return PlaneStatus::BadSize;
  if (s.src_x > s.fb_width || s.src_w > s.fb_width - s.src_x || s.src_y > s.fb_height || s.src_h > s.fb_height - s.src_y) [[unlikely]]
    return PlaneStatus::BadSize;
  const bool sideways = s.rotation == Rotation::R90 || s.rotation == Rotation::R270;
  const uint32_t w = sideways ? s.src_h : s.src_w, h = sideways ? s.src_w : s.src_h;
  if (w > plane_max_width(info, plane, s.modifier, s.format) || h > plane_max_height(info)) [[unlikely]] return PlaneStatus::BadSize;
  if (w < plane_min_width(info, s.format)) [[unlikely]] return PlaneStatus::BadSize;
  if (fi.semi_planar && (s.src_w < 2 || s.src_h < 2)) [[unlikely]] return PlaneStatus::BadSize;
  // Rotation.
  if (sideways) {
    const bool rgb16 = !fi.yuv && fi.cpp == 2;
    if (info.version >= 13 || !(s.modifier == M::YTiled || s.modifier == M::YfTiled) || rgb16 || s.rotated_height_tiles == 0) [[unlikely]]
      return PlaneStatus::BadRotation;
  }
  if (s.reflect_x && (info.version < 11 || sideways)) [[unlikely]] return PlaneStatus::BadRotation;
  // Stride.
  const TileShape tile = tile_shape(s.modifier, fi.cpp);
  if (s.pitch == 0 || s.pitch % tile.width_bytes || s.pitch > plane_max_stride_bytes(info, s.format, s.rotation)) [[unlikely]]
    return PlaneStatus::BadStride;
  if (s.pitch / fi.cpp < s.fb_width) [[unlikely]] return PlaneStatus::BadStride;
  if (info.version >= 12 && rc_ccs(s.modifier) && (s.pitch / tile.width_bytes) % 4u) [[unlikely]] return PlaneStatus::BadStride;
  if (fi.semi_planar && (s.uv_pitch == 0 || s.uv_pitch % tile.width_bytes || s.uv_pitch > plane_max_stride_bytes(info, s.format, s.rotation)))
      [[unlikely]]
    return PlaneStatus::BadStride;
  // Workarounds.
  if (workaround_applies(info, pch, Workaround::Wa1175) && s.pipe_width >= 4 &&
      (s.crtc_x > int32_t(s.pipe_width) - 4 || s.crtc_x + int64_t(s.src_w) < 4)) [[unlikely]]
    return PlaneStatus::EdgeRestriction;
  if (fi.semi_planar && workaround_applies(info, pch, Workaround::Wa16023981245) && (s.src_x & 1u)) [[unlikely]] return PlaneStatus::OddSourceX;
  if (fi.semi_planar && info.version >= 35 && ((s.src_x | s.src_y) & 1u)) [[unlikely]] return PlaneStatus::OddSourceX;
  if (s.key == ColorKey::Source && is_p01x(s.format) && workaround_applies(info, pch, Workaround::Wa1606054188)) [[unlikely]]
    return PlaneStatus::KeyNotAllowed;
  // Surface alignment (4 KB at least: PLANE_SURF [31:12]).
  if ((s.surface & 0xFFFu) || s.surface > 0xFFFFFFFFull || (fi.semi_planar && ((s.uv_surface & 0xFFFu) || s.uv_surface > 0xFFFFFFFFull))) [[unlikely]]
    return PlaneStatus::BadAlignment;
  if (s.async_flip && !async_flip_allowed(info, s.modifier)) [[unlikely]] return PlaneStatus::NoAsyncFlip;
  if (s.async_flip && rc_ccs(s.modifier) && (workaround_applies(info, pch, Workaround::Wa0731) || workaround_applies(info, pch, Workaround::Wa1159)))
      [[unlikely]]
    return PlaneStatus::NoAsyncFlip;
  return PlaneStatus::Ok;
}

PlaneStatus plane_regs(const DisplayInfo& info, PchType pch, uint8_t pipe, uint8_t plane, const PlaneState& s, uint8_t y_plane, bool fbc,
                       PlaneRegisters* out) {
  const PlaneStatus status = check_plane(info, pch, pipe, plane, s);
  if (status != PlaneStatus::Ok) [[unlikely]] return status;
  const FormatInfo fi = format_info(s.format);
  PlaneRegisters r;
  uint32_t ctl = IntelDisplaySklPlane::kEnable | format_bits(s.format);
  // Tiling and compression.
  switch (s.modifier) {
    case M::Linear: break;
    case M::XTiled: ctl |= kTiledX; break;
    case M::YTiled: ctl |= kTiledY; break;
    case M::YfTiled: ctl |= kTiledYf; break;
    case M::YTiledCcs: ctl |= kTiledY | kRenderDecompression; break;
    case M::YfTiledCcs: ctl |= kTiledYf | kRenderDecompression; break;
    case M::YTiledGen12RcCcs: ctl |= kTiledY | kRenderDecompression | kClearColorDisable; break;
    case M::YTiledGen12McCcs: ctl |= kTiledY | kMediaDecompression; break;
    case M::YTiledGen12RcCcsCc: ctl |= kTiledY | kRenderDecompression; break;
    case M::Tile4: ctl |= kTiled4; break;
    case M::Tile4Dg2RcCcs: case M::Tile4MtlRcCcs: ctl |= kTiled4 | kRenderDecompression | kClearColorDisable; break;
    case M::Tile4Dg2McCcs: ctl |= kTiled4 | kMediaDecompression | kClearColorDisable; break;
    case M::Tile4MtlMcCcs: ctl |= kTiled4 | kMediaDecompression; break;
    case M::Tile4Dg2RcCcsCc: case M::Tile4MtlRcCcsCc: case M::Tile4LnlCcs: case M::Tile4BmgCcs: ctl |= kTiled4 | kRenderDecompression; break;
    case M::Count: break;
  }
  ctl |= ctl_rotation(s.rotation);
  if (s.reflect_x) ctl |= kFlipHorizontal;
  ctl |= s.key == ColorKey::Destination ? kKeyDestination : s.key == ColorKey::Source ? kKeySource : 0u;
  if (info.platform == Platform::AlderLakeP) {   // Wa_22012358565: arbitration slots
    const uint32_t slots = fi.semi_planar ? (is_p01x(s.format) ? 1u : 0u) : fi.cpp == 8 ? 3u : fi.cpp == 4 ? 1u : 0u;
    ctl |= slots << 28;
  }
  if (s.async_flip && info.version < 30) ctl |= IntelDisplaySklPlane::kAsyncFlip;
  const uint32_t alpha = !fi.alpha || s.blend == BlendMode::None ? 0u : s.blend == BlendMode::Premultiplied ? kAlphaSw : kAlphaHw;
  if (info.version < 10) {
    ctl |= alpha | kPlaneGammaDisable9;
    if (fi.yuv && s.encoding == YuvEncoding::Bt709) ctl |= kBt709;
    if (fi.yuv && s.yuv_full_range) ctl |= kRangeCorrectionOff;
    if (s.pipe_gamma) ctl |= kPipeGamma;
    if (s.pipe_csc) ctl |= kPipeCsc;
  } else {
    uint32_t cc = kColorPlaneGammaDisable | alpha;
    if (fi.yuv) {
      if (plane_is_hdr(info, plane)) {
        cc |= kColorInputCsc;   // the plane input CSC (IntelDisplaySklColor) converts
      } else {
        cc |= s.encoding == YuvEncoding::Bt709 ? kColorCsc709 : s.encoding == YuvEncoding::Bt2020 ? kColorCsc2020 : kColorCsc601;
        if (s.yuv_full_range) cc |= kRangeCorrectionOff;
      }
    }
    if (s.plane_degamma_lut) cc |= kColorPreCscGamma;
    if (s.plane_ctm) cc |= kColorPlaneCsc;
    if (s.plane_gamma_lut) cc = (cc & ~kColorPlaneGammaDisable) | kColorPostCscMultseg;
    if (info.version < 11) {
      if (s.pipe_gamma) cc |= kPipeGamma;
      if (s.pipe_csc) cc |= kPipeCsc;
    }
    r.color_ctl = cc;
    r.write_color_ctl = true;
  }
  r.ctl = ctl;
  // Geometry.
  const bool sideways = s.rotation == Rotation::R90 || s.rotation == Rotation::R270;
  const TileShape tile = tile_shape(s.modifier, fi.cpp);
  if (sideways) {
    const RotatedView v = rotated_view(s.rotated_height_tiles, tile.height_rows, s.src_x, s.src_y, s.src_w, s.src_h);
    r.stride = v.stride;
    r.size = (v.height - 1u) << 16 | (v.width - 1u);
    r.offset = v.offset_y << 16 | v.offset_x;
  } else {
    r.stride = s.pitch / tile.width_bytes;
    r.size = (s.src_h - 1u) << 16 | (s.src_w - 1u);
    r.offset = s.src_y << 16 | s.src_x;
  }
  r.pos = s.scaled ? 0u : (uint32_t(s.crtc_y) & 0xFFFFu) << 16 | (uint32_t(s.crtc_x) & 0xFFFFu);
  if (s.key != ColorKey::None) {
    r.keyval = s.key_value, r.keymsk = s.key_mask, r.keymax = s.key_max;
  }
  r.surf = uint32_t(s.surface) & 0xFFFFF000u;
  // Semi-planar: on 9-10 the UV surface is the AUX surface of the same plane; on 11+ this (UV) plane fetches the UV surface and the
  // linked Y plane the Y surface.
  if (fi.semi_planar) {
    const uint32_t uv_stride = s.uv_pitch / tile.width_bytes;
    if (info.version < 11) {
      r.aux_dist = (uint32_t(s.uv_surface - s.surface) & 0xFFFFF000u) | (uv_stride & 0xFFFu);
      r.aux_offset = (s.src_y / 2u) << 16 | (s.src_x / 2u);
      r.write_aux = r.write_aux_offset = true;
    } else {
      r.surf = uint32_t(s.uv_surface) & 0xFFFFF000u;
      r.stride = uv_stride;
      r.offset = (s.src_y / 2u) << 16 | (s.src_x / 2u);
      if (plane_is_hdr(info, plane) && y_plane != 0xFF) {
        const bool low = info.platform == Platform::RocketLake || info.version >= 13;
        const uint8_t first = low ? 3 : 5;
        r.cus_ctl = IntelDisplaySklPlane::kCusEnable | (y_plane == first + 1 ? IntelDisplaySklPlane::kCusYPlaneSecond : 0u);
        r.write_cus_ctl = true;
      }
    }
  } else if (modifier_is_ccs(s.modifier) && (info.version <= 11 || s.aux_distance)) {
    r.aux_dist = (s.aux_distance & 0xFFFFF000u) | (info.version <= 11 ? s.aux_stride & 0xFFFu : 0u);
    r.write_aux = true;
  }
  if (cc_modifier(s.modifier)) {
    r.cc_val = s.clear_color;
    r.write_cc = true;
  }
  r.pixel_normalize = fbc && plane_is_hdr(info, plane) && fi.cpp == 8 && !fi.yuv;
  *out = r;
  return PlaneStatus::Ok;
}

// ------------------------------------------------------------------ registers

PlaneStatus IntelDisplaySklPlane::update(uint8_t pipe, uint8_t plane, const PlaneState& s, uint8_t y_plane, bool fbc) {
  if (!exists(pipe, plane)) [[unlikely]] return PlaneStatus::NoSuchPlane;
  const FormatInfo fi = format_info(s.format);
  const bool linked = fi.semi_planar && info_.version >= 11;
  if (linked && (y_plane == 0xFF || !exists(pipe, y_plane) || !plane_is_nv12_y(info_, y_plane))) [[unlikely]] return PlaneStatus::NoYPlane;
  PlaneRegisters v;
  const PlaneStatus status = plane_regs(info_, pch_, pipe, plane, s, y_plane, fbc, &v);
  if (status != PlaneStatus::Ok) [[unlikely]] return status;
  // The linked Y plane: the Y surface, full size, bit 19, armed first.
  if (linked) {
    const TileShape tile = tile_shape(s.modifier, fi.cpp);
    r_.write32(reg(kStride, pipe, y_plane), s.pitch / tile.width_bytes);
    r_.write32(reg(kPos, pipe, y_plane), v.pos);
    r_.write32(reg(kSize, pipe, y_plane), v.size);
    r_.write32(reg(kOffset, pipe, y_plane), s.src_y << 16 | s.src_x);
    r_.write32(reg(kColorCtl, pipe, y_plane), v.color_ctl);
    r_.write32(reg(kCtl, pipe, y_plane), v.ctl | kYuv420YPlane);
    r_.write32(reg(kSurf, pipe, y_plane), uint32_t(s.surface) & 0xFFFFF000u);
  }
  r_.write32(reg(kStride, pipe, plane), v.stride);
  r_.write32(reg(kPos, pipe, plane), v.pos);
  r_.write32(reg(kSize, pipe, plane), v.size);
  r_.write32(reg(kKeyVal, pipe, plane), v.keyval);
  r_.write32(reg(kKeyMsk, pipe, plane), v.keymsk);
  r_.write32(reg(kKeyMax, pipe, plane), v.keymax);
  r_.write32(reg(kOffset, pipe, plane), v.offset);
  if (v.write_cc) {
    r_.write32(reg(kCcVal, pipe, plane), uint32_t(v.cc_val));
    r_.write32(reg(kCcVal, pipe, plane) + 4, uint32_t(v.cc_val >> 32));
  }
  if (v.write_aux) r_.write32(reg(kAuxDist, pipe, plane), v.aux_dist);
  if (v.write_aux_offset) r_.write32(reg(kAuxOffset, pipe, plane), v.aux_offset);
  if (plane_is_hdr(info_, plane)) r_.write32(reg(kCusCtl, pipe, plane), v.cus_ctl);
  if (v.write_color_ctl) r_.write32(reg(kColorCtl, pipe, plane), v.color_ctl);
  if (plane_is_hdr(info_, plane) && info_.version >= 11) r_.write32(reg(kPixelNormalize, pipe, plane), v.pixel_normalize ? kNormalizeEnable | kNormalizeOne : 0u);
  r_.write32(reg(kCtl, pipe, plane), v.ctl);
  r_.write32(reg(kSurf, pipe, plane), v.surf | (s.async_flip && info_.version >= 30 ? kSurfAsync : 0u));
  return PlaneStatus::Ok;
}

void IntelDisplaySklPlane::disable(uint8_t pipe, uint8_t plane) {
  if (!exists(pipe, plane)) [[unlikely]] return;
  if (plane_is_hdr(info_, plane)) r_.write32(reg(kCusCtl, pipe, plane), 0);
  r_.write32(reg(kCtl, pipe, plane), 0);
  r_.write32(reg(kSurf, pipe, plane), 0);
}

PlaneStatus IntelDisplaySklPlane::async_flip(uint8_t pipe, uint8_t plane, const PlaneState& s) {
  if (!exists(pipe, plane)) [[unlikely]] return PlaneStatus::NoSuchPlane;
  if (!async_flip_allowed(info_, s.modifier)) [[unlikely]] return PlaneStatus::NoAsyncFlip;
  if (s.surface & 0xFFFu || s.surface > 0xFFFFFFFFull) [[unlikely]] return PlaneStatus::BadAlignment;
  const uint32_t surf = uint32_t(s.surface) & 0xFFFFF000u;
  if (info_.version >= 30) {
    r_.write32(reg(kSurf, pipe, plane), surf | kSurfAsync);
    return PlaneStatus::Ok;
  }
  const uint32_t ctl = r_.read32(reg(kCtl, pipe, plane));
  if (ctl == kAllOnes) [[unlikely]] return PlaneStatus::DeviceNotAnswering;
  r_.write32(reg(kCtl, pipe, plane), ctl | kAsyncFlip);
  r_.write32(reg(kSurf, pipe, plane), surf);
  return PlaneStatus::Ok;
}

FirmwarePlane IntelDisplaySklPlane::read_firmware(uint8_t pipe, uint8_t plane) {
  FirmwarePlane f;
  if (!exists(pipe, plane)) [[unlikely]] return f;
  const uint32_t ctl = r_.read32(reg(kCtl, pipe, plane));
  if (ctl == kAllOnes || !(ctl & kEnable)) return f;
  f.enabled = true;
  f.format_bits = ctl & (info_.version >= 11 ? kFormatMaskIcl : kFormatMaskSkl);
  f.rgbx = (ctl & kOrderRgbx) != 0;
  f.tiling = (ctl & kTiledMask) >> 10;
  f.rotation = ctl & 3u;
  f.surface = r_.read32(reg(kSurf, pipe, plane)) & 0xFFFFF000u;
  f.stride = r_.read32(reg(kStride, pipe, plane)) & (info_.version >= 13 ? 0xFFFFu : 0xFFFu);
  const uint32_t size = r_.read32(reg(kSize, pipe, plane)), offset = r_.read32(reg(kOffset, pipe, plane));
  f.width = (size & 0xFFFFu) + 1u, f.height = (size >> 16) + 1u;
  f.x = offset & 0xFFFFu, f.y = offset >> 16;
  // The RGB formats firmware scans out.
  const uint32_t alpha = info_.version < 10 ? ctl & kAlphaMask : r_.read32(reg(kColorCtl, pipe, plane)) & kAlphaMask;
  f.format_known = true;
  switch (f.format_bits) {
    case kFmt8888: f.format = alpha ? (f.rgbx ? F::Abgr8888 : F::Argb8888) : (f.rgbx ? F::Xbgr8888 : F::Xrgb8888); break;
    case kFmt2101010: f.format = f.rgbx ? F::Xbgr2101010 : F::Xrgb2101010; break;
    case kFmt565: f.format = F::Rgb565; break;
    case kFmtF16: f.format = f.rgbx ? F::Xbgr16161616F : F::Xrgb16161616F; break;
    case kFmtIndexed: f.format = F::C8; break;
    default: f.format_known = false; break;
  }
  switch (f.tiling) {
    case 0: f.modifier = M::Linear; break;
    case 1: f.modifier = M::XTiled; break;
    case 4: f.modifier = M::YTiled; break;
    case 5: f.modifier = has_tile4(info_) ? M::Tile4 : M::YfTiled; break;
    default: f.format_known = false; break;
  }
  const uint8_t cpp = format_info(f.format).cpp;
  f.pitch_bytes = f.stride * tile_shape(f.modifier, cpp).width_bytes;
  return f;
}

bool IntelDisplaySklPlane::cursor_ok(const DisplayInfo& info, const CursorState& c) {
  if (c.width != 64 && c.width != 128 && c.width != 256) return false;
  if (c.height == c.width) return true;
  // Non-square: versions 9-13, unrotated, height 8 to the width.
  return info.version <= 13 && !c.rotate_180 && c.height >= 8 && c.height <= c.width;
}

uint32_t IntelDisplaySklPlane::cursor_ctl(const CursorState& c) const {
  uint32_t v = c.width == 64 ? kCursor64 : c.width == 128 ? kCursor128 : kCursor256;
  if (c.rotate_180) v |= kCursorRotate180;
  if (info_.version < 11) {
    if (c.pipe_gamma) v |= kCursorPipeGamma;
    if (c.pipe_csc) v |= kCursorPipeCsc;
  }
  if (info_.platform == Platform::AlderLakeP) v |= 1u << kCursorArbShift;   // Wa_22012358565
  return v;
}

uint32_t IntelDisplaySklPlane::cursor_pos(int32_t x, int32_t y) {
  const uint32_t ax = x < 0 ? (uint32_t(-int64_t(x)) & 0x7FFFu) | 1u << 15 : uint32_t(x) & 0x7FFFu;
  const uint32_t ay = y < 0 ? (uint32_t(-int64_t(y)) & 0x7FFFu) | 1u << 15 : uint32_t(y) & 0x7FFFu;
  return ay << 16 | ax;
}

PlaneStatus IntelDisplaySklPlane::cursor_update(uint8_t pipe, const CursorState& c) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return PlaneStatus::NoSuchPlane;
  if (!cursor_ok(info_, c)) [[unlikely]] return PlaneStatus::BadCursor;
  if (c.surface & 0xFFFu) [[unlikely]] return PlaneStatus::BadAlignment;
  const uint32_t base = kPipeStride * pipe;
  if (info_.version <= 13) r_.write32(kCurFbcCtl + base, c.height != c.width ? kCurFbcEnable | (c.height - 1u) : 0u);
  r_.write32(kCurCntr + base, cursor_ctl(c));
  r_.write32(kCurPos + base, cursor_pos(c.x, c.y));
  r_.write32(kCurBase + base, c.surface);
  return PlaneStatus::Ok;
}

PlaneStatus IntelDisplaySklPlane::cursor_move(uint8_t pipe, const CursorState& c) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return PlaneStatus::NoSuchPlane;
  if (c.surface & 0xFFFu) [[unlikely]] return PlaneStatus::BadAlignment;
  const uint32_t base = kPipeStride * pipe;
  r_.write32(kCurPos + base, cursor_pos(c.x, c.y));
  r_.write32(kCurBase + base, c.surface);
  return PlaneStatus::Ok;
}

void IntelDisplaySklPlane::cursor_disable(uint8_t pipe) {
  if (!info_.has_pipe(pipe)) [[unlikely]] return;
  const uint32_t base = kPipeStride * pipe;
  if (info_.version <= 13) r_.write32(kCurFbcCtl + base, 0);
  r_.write32(kCurCntr + base, 0);
  r_.write32(kCurPos + base, 0);
  r_.write32(kCurBase + base, 0);
}

}  // namespace hardware::intel_display_skl

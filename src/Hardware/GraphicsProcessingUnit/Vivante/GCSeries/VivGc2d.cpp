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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc2d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg2d;
using reg::Field;

constexpr uint32_t kField16 = 0xFFFF;
constexpr uint32_t kMaxRotationModeValue = 0x6;
constexpr uint32_t kMaxBlendMode = 0x7;
constexpr uint32_t kMaxGlobalAlphaMode = 0x2;
constexpr uint32_t kMaxGlobalPremultiply = 0x2;
constexpr uint32_t kMaxByteMask = 0xFF;
constexpr uint32_t kZeroWritesAfterDraw = 3;      // section 13 step 9
constexpr uint32_t kPatternOriginMax = 7;

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

constexpr bool fits(Field f, uint32_t value) { return value <= (f.mask() >> f.shift); }

// DE_FORMAT codes 0x00..0x13: bits per pixel of the first plane, planes, YUV, written by the DE, beyond the PE 1.0 field.
struct FormatRow {
  bool present;
  VivGc2dFormatInfo info;
};
constexpr FormatRow kFormatRows[] = {
    {true, {16, 1, false, true, false}},    // 0x00 X4R4G4B4
    {true, {16, 1, false, true, false}},    // 0x01 A4R4G4B4
    {true, {16, 1, false, true, false}},    // 0x02 X1R5G5B5
    {true, {16, 1, false, true, false}},    // 0x03 A1R5G5B5
    {true, {16, 1, false, true, false}},    // 0x04 R5G6B5
    {true, {32, 1, false, true, false}},    // 0x05 X8R8G8B8
    {true, {32, 1, false, true, false}},    // 0x06 A8R8G8B8
    {true, {16, 1, true, false, false}},    // 0x07 YUY2
    {true, {16, 1, true, false, false}},    // 0x08 UYVY
    {true, {8, 1, false, false, false}},    // 0x09 INDEX8
    {true, {1, 1, false, false, false}},    // 0x0A MONOCHROME
    {false, {}},                            // 0x0B
    {false, {}},                            // 0x0C
    {false, {}},                            // 0x0D
    {false, {}},                            // 0x0E
    {true, {8, 3, true, false, false}},     // 0x0F YV12
    {true, {8, 1, false, true, true}},      // 0x10 A8
    {true, {8, 2, true, false, true}},      // 0x11 NV12
    {true, {8, 2, true, false, true}},      // 0x12 NV16
    {true, {16, 1, false, true, true}},     // 0x13 RG16
};
static_assert(sizeof(kFormatRows) / sizeof(kFormatRows[0]) == kDeFormat_Rg16 + 1);

constexpr bool rotation_valid(VivGc2dRotation r) {
  const uint32_t v = uint32_t(r);
  return v <= kMaxRotationModeValue && v != 0x3;
}
constexpr bool swaps_axes(VivGc2dRotation r) { return r == VivGc2dRotation::Rot90 || r == VivGc2dRotation::Rot270; }

// The surface's size in the coordinates rectangles are given in.
uint32_t logical_width(const VivGc2dSurface& s) { return swaps_axes(s.rotation) ? s.height : s.width; }
uint32_t logical_height(const VivGc2dSurface& s) { return swaps_axes(s.rotation) ? s.width : s.height; }

constexpr bool rect_nonempty(const VivGcRect& r) { return r.right > r.left && r.bottom > r.top; }
bool rect_inside(const VivGcRect& r, uint32_t width, uint32_t height) {
  return rect_nonempty(r) && r.right <= width && r.bottom <= height;
}

// A plane of `rows` rows of `row_bytes` at `address` with `stride`: the stride covers a row, fits its field, and the plane ends below 4 GiB.
bool plane_ok(uint32_t address, uint32_t stride, uint64_t row_bytes, uint32_t rows) {
  if (stride == 0 || stride > kDeStrideMax || row_bytes > stride) [[unlikely]] return false;
  const uint64_t end = uint64_t{address} + uint64_t{stride} * (rows - 1) + row_bytes;
  return end <= (uint64_t{1} << 32);
}

// Checks a surface for use as a source or destination on this core.
bool surface_ok(const VivGc2dCaps& caps, const VivGc2dSurface& s, bool dest) {
  const Optional<VivGc2dFormatInfo> found = de_format_info(s.format);
  if (!found.has_value()) [[unlikely]] return false;
  const VivGc2dFormatInfo info = found.value();
  if (s.width == 0 || s.height == 0 || s.width > kField16 || s.height > kField16) [[unlikely]] return false;
  if (dest) {
    if (!info.rgb) [[unlikely]] return false;
    if (s.format == kDeFormat_A8 ? !caps.a8_target : (info.pe20_only && !caps.pe20)) [[unlikely]] return false;
    // The clip rectangle (15 bits, exclusive) must be able to cover the surface.
    if (logical_width(s) > kDeClipMax || logical_height(s) > kDeClipMax) [[unlikely]] return false;
  } else if (info.pe20_only && !caps.pe20) [[unlikely]] {
    return false;
  }
  if (s.swizzle > kDeSwizzle_Bgra) [[unlikely]] return false;
  if (s.tiled && !caps.tiling) [[unlikely]] return false;
  if (!rotation_valid(s.rotation)) [[unlikely]] return false;
  if (s.rotation != VivGc2dRotation::Rot0 && s.rotation != VivGc2dRotation::Rot90 && !caps.pe20) [[unlikely]] return false;
  if (s.mirror > kDeMirrorMode_MirrorXy) [[unlikely]] return false;
  if (s.mirror != kDeMirrorMode_None && !caps.mirror_extension) [[unlikely]] return false;
  const uint64_t row_bytes = (uint64_t{s.width} * info.bits_per_pixel + 7) / 8;
  if (!plane_ok(s.address, s.stride, row_bytes, s.height)) [[unlikely]] return false;
  if (info.planes == 3) {   // YV12: U and V at half width and half height
    const uint32_t chroma_rows = (s.height + 1) / 2, chroma_bytes = (s.width + 1) / 2;
    if (!plane_ok(s.u_address, s.u_stride, chroma_bytes, chroma_rows) || !plane_ok(s.v_address, s.v_stride, chroma_bytes, chroma_rows))
        [[unlikely]] {
      return false;
    }
  } else if (info.planes == 2) {   // NV12 (half height) and NV16 (full height): interleaved UV, two bytes per two pixels
    const uint32_t chroma_rows = s.format == kDeFormat_Nv12 ? (s.height + 1) / 2 : s.height;
    const uint64_t chroma_bytes = (uint64_t{s.width} + 1) & ~uint64_t{1};
    if (!plane_ok(s.u_address, s.u_stride, chroma_bytes, chroma_rows)) [[unlikely]] return false;
  }
  return true;
}

bool rop_valid(const VivGc2dRop& rop) { return rop.type <= kDeRop_Type_Rop4; }
// Whether a ternary raster-operation code reads its pattern operand P (bit index P << 2 | S << 1 | D).
constexpr bool rop_uses_pattern(uint8_t code) { return ((code >> 4) ^ code) & 0x0F; }
constexpr bool rop_uses_source(uint8_t code) { return ((code >> 2) ^ code) & 0x33; }

uint32_t rop_word(const VivGc2dRop& rop) {
  return kDeRop_RopFg.place(rop.foreground) | kDeRop_RopBg.place(rop.background) | kDeRop_Type.place(rop.type);
}

uint32_t point_word(uint32_t x, uint32_t y) { return kDeSrcOrigin_X.place(x) | kDeSrcOrigin_Y.place(y); }

// The clip of an operation: the given rectangle (inside the surface) or the whole surface.
bool clip_words(const VivGc2dSurface& dest, const Optional<VivGcRect>& clip, uint32_t& top_left, uint32_t& bottom_right) {
  VivGcRect c{0, 0, static_cast<uint16_t>(logical_width(dest)), static_cast<uint16_t>(logical_height(dest))};
  if (clip.has_value()) {
    c = clip.value();
    if (!rect_inside(c, logical_width(dest), logical_height(dest))) [[unlikely]] return false;
  }
  top_left = kDeClipTopLeft_X.place(c.left) | kDeClipTopLeft_Y.place(c.top);
  bottom_right = kDeClipBottomRight_X.place(c.right) | kDeClipBottomRight_Y.place(c.bottom);
  return true;
}

uint32_t rotation_config(const VivGc2dSurface& s) {
  if (s.rotation == VivGc2dRotation::Rot0) return 0;
  return kDeSrcRotationConfig_Width.place(s.width) | kDeSrcRotationConfig_Rotation.place(kDeSrcRotationConfig_Rotation_Enable);
}
uint32_t rotation_height(const VivGc2dSurface& s) { return s.rotation == VivGc2dRotation::Rot0 ? 0 : kDeSrcRotationHeight_Height.place(s.height); }

uint32_t dest_config(const VivGc2dSurface& d, uint32_t command) {
  return kDeDestConfig_Format.place(d.format) | kDeDestConfig_Command.place(command) | kDeDestConfig_Swizzle.place(d.swizzle) |
         kDeDestConfig_Tiled.place(d.tiled ? kDeDestConfig_Tiled_Enable : kDeDestConfig_Tiled_Disable);
}

uint32_t source_config(const VivGc2dCaps& caps, const VivGc2dSurface& s, uint32_t extra) {
  uint32_t word = kDeSrcConfig_SourceFormat.place(s.format) | kDeSrcConfig_Swizzle.place(s.swizzle) |
                  kDeSrcConfig_Location.place(kDeSrcConfig_Location_Memory) |
                  kDeSrcConfig_Tiled.place(s.tiled ? kDeSrcConfig_Tiled_Enable : kDeSrcConfig_Tiled_Disable) | extra;
  // PE 1.0 cores read the 4-bit code; surface_ok refused the codes beyond it there.
  if (!caps.pe20) word |= kDeSrcConfig_Pe10SourceFormat.place(s.format);
  return word;
}

// Every state the DE reads, grouped by the consecutive runs written with one LOAD_STATE each.
struct DeStates {
  bool source_address = false;   // write DE_SRC_ADDRESS (the clear and the fill leave it as it is, like the tested sequence)
  uint32_t source[10] = {};      // 0x1200 .. 0x1224
  uint32_t dest[4] = {};         // 0x1228 .. 0x1234
  bool pattern = false;
  uint32_t pattern_states[8] = {};   // 0x1238 .. 0x1254
  uint32_t control[10] = {};     // 0x125C .. 0x1280: ROP, clip, byte mask, DE_CONFIG, clear low/high, origin fraction, alpha
  bool planes = false;
  uint32_t plane_states[4] = {}; // 0x1284 .. 0x1290
  uint32_t pe[12] = {};          // 0x12B4 .. 0x12E0
  uint32_t dither[2] = {kDeNoDither, kDeNoDither};   // 0x12E8, 0x12EC
};
constexpr uint32_t kControlRop = 0, kControlClipTopLeft = 1, kControlClipBottomRight = 2, kControlByteMask = 3, kControlConfig = 4,
                   kControlClearLow = 5, kControlClearHigh = 6, kControlAlphaControl = 8, kControlAlphaModes = 9;
constexpr uint32_t kPeDestRotationHeight = 0, kPeSrcRotationHeight = 1, kPeRotAngle = 2, kPeClear32 = 3, kPeDestColorKey = 4,
                   kPeGlobalSrcColor = 5, kPeGlobalDestColor = 6, kPeColorMultiply = 7, kPeTransparency = 8, kPeControl = 9,
                   kPeSrcColorKeyHigh = 10, kPeDestColorKeyHigh = 11;
constexpr uint32_t kSourceAddress = 0, kSourceStride = 1, kSourceRotationConfig = 2, kSourceConfig = 3, kSourceOrigin = 4,
                   kSourceSize = 5, kSourceColorBg = 6, kSourceColorFg = 7, kSourceStretchLow = 8, kSourceStretchHigh = 9;
static_assert(kDeClipTopLeft == kDeRop + 4 * kControlClipTopLeft && kDeAlphaModes == kDeRop + 4 * kControlAlphaModes);
static_assert(kDeConfig == kDeRop + 4 * kControlConfig && kDeClearPixelValueHigh == kDeRop + 4 * kControlClearHigh);
static_assert(kDeDestColorKeyHigh == kDeDestRotationHeight + 4 * kPeDestColorKeyHigh && kDeClearPixelValue32 == kDeDestRotationHeight + 4 * kPeClear32);
static_assert(kDePeTransparency == kDeDestRotationHeight + 4 * kPeTransparency && kDeRotAngle == kDeDestRotationHeight + 4 * kPeRotAngle);
static_assert(kDeStretchFactorHigh == kDeSrcAddress + 4 * kSourceStretchHigh && kDeDestConfig == kDeDestAddress + 12);
static_assert(kDePatternFgColor == kDePatternAddress + 28 && kDeVplaneStride == kDeUplaneAddress + 12 && kDePeDitherHigh == kDePeDitherLow + 4);

void emit_states(VivGcCommandWriter& w, const DeStates& s) {
  if (s.source_address) {
    w.load_states(kDeSrcAddress, ArrayView<const uint32_t>(s.source, 10));
  } else {
    w.load_states(kDeSrcStride, ArrayView<const uint32_t>(s.source + 1, 9));
  }
  w.load_states(kDeDestAddress, ArrayView<const uint32_t>(s.dest, 4));
  if (s.pattern) w.load_states(kDePatternAddress, ArrayView<const uint32_t>(s.pattern_states, 8));
  w.load_states(kDeRop, ArrayView<const uint32_t>(s.control, 10));
  if (s.planes) w.load_states(kDeUplaneAddress, ArrayView<const uint32_t>(s.plane_states, 4));
  w.load_states(kDeDestRotationHeight, ArrayView<const uint32_t>(s.pe, 12));
  w.load_states(kDePeDitherLow, ArrayView<const uint32_t>(s.dither, 2));
}

// DRAW_2D in runs of at most 256 rectangles, each followed by the three zero writes to state 0.
void emit_draws(VivGcCommandWriter& w, ArrayView<const VivGcRect> rectangles) {
  size_t done = 0;
  while (done < rectangles.size()) {
    const size_t left = rectangles.size() - done;
    const size_t run = left < kDeMaxRectanglesPerDraw ? left : kDeMaxRectanglesPerDraw;
    w.draw_2d(rectangles.subview(done, run));
    for (uint32_t i = 0; i < kZeroWritesAfterDraw; ++i) w.load_state(0x0000, 0);
    done += run;
  }
}

// The destination states and its checks, common to every operation.
bool prepare_dest(const VivGc2dCaps& caps, const VivGc2dSurface& dest, uint32_t command, const Optional<VivGcRect>& clip,
                  ArrayView<const VivGcRect> rectangles, DeStates& s) {
  if (!caps.pipe_2d || !surface_ok(caps, dest, true)) [[unlikely]] return false;
  if (rectangles.empty()) [[unlikely]] return false;
  for (const VivGcRect& r : rectangles) {
    if (!rect_inside(r, logical_width(dest), logical_height(dest))) [[unlikely]] return false;
  }
  if (!clip_words(dest, clip, s.control[kControlClipTopLeft], s.control[kControlClipBottomRight])) [[unlikely]] return false;
  s.dest[0] = dest.address;
  s.dest[1] = kDeDestStride_Stride.place(dest.stride);
  s.dest[2] = rotation_config(dest);
  s.dest[3] = dest_config(dest, command);
  s.pe[kPeDestRotationHeight] = rotation_height(dest);
  s.pe[kPeRotAngle] = kDeRotAngle_Dst.place(uint32_t(dest.rotation)) | kDeRotAngle_DstMirror.place(dest.mirror);
  return true;
}

bool prepare_pattern(const VivGc2dCaps& caps, const VivGc2dPattern& p, DeStates& s) {
  if (p.kind == VivGc2dPattern::Kind::None) return true;
  if (p.origin_x > kPatternOriginMax || p.origin_y > kPatternOriginMax) [[unlikely]] return false;
  uint32_t type = kDePatternConfig_Type_Pattern, format = kDeFormat_A8r8g8b8;
  switch (p.kind) {
    case VivGc2dPattern::Kind::Solid:
      type = kDePatternConfig_Type_SolidColor;
      break;
    case VivGc2dPattern::Kind::Mono8x8:
      format = kDeFormat_Monochrome;
      break;
    case VivGc2dPattern::Kind::Memory: {
      const Optional<VivGc2dFormatInfo> info = de_format_info(p.format);
      // A memory pattern is one plane of 8x8 pixels in a format of the 4-bit field.
      if (!info.has_value() || info.value().planes != 1 || p.format == kDeFormat_Monochrome || !fits(kDePatternConfig_Format, p.format))
          [[unlikely]] {
        return false;
      }
      if (p.format == kDeFormat_Index8 && caps.no_index8_brush) [[unlikely]] return false;
      format = p.format;
      break;
    }
    case VivGc2dPattern::Kind::None:
      break;
  }
  s.pattern = true;
  s.pattern_states[0] = p.kind == VivGc2dPattern::Kind::Memory ? p.address : 0;
  s.pattern_states[1] = kDePatternConfig_Format.place(format) | kDePatternConfig_Type.place(type) |
                        kDePatternConfig_ColorConvert.place(p.color_convert ? kDePatternConfig_ColorConvert_Enable : 0) |
                        kDePatternConfig_OriginX.place(p.origin_x) | kDePatternConfig_OriginY.place(p.origin_y);
  s.pattern_states[2] = static_cast<uint32_t>(p.bits);
  s.pattern_states[3] = static_cast<uint32_t>(p.bits >> 32);
  s.pattern_states[4] = static_cast<uint32_t>(p.mask);
  s.pattern_states[5] = static_cast<uint32_t>(p.mask >> 32);
  s.pattern_states[6] = p.background;
  s.pattern_states[7] = p.foreground;
  return true;
}

bool prepare_blend(const VivGc2dCaps& caps, const VivGc2dBlend& b, DeStates& s) {
  if (!b.enable) return true;
  if (b.source_mode > kMaxBlendMode || b.dest_mode > kMaxBlendMode || b.global_source_alpha_mode > kMaxGlobalAlphaMode ||
      b.global_dest_alpha_mode > kMaxGlobalAlphaMode || b.source_global_premultiply > kMaxGlobalPremultiply) [[unlikely]] {
    return false;
  }
  // PE 1.0 cores have no DE_COLOR_MULTIPLY_MODES: only the two premultiply flags of DE_ALPHA_MODES.
  if (!caps.pe20 && (b.dest_demultiply || b.source_global_premultiply != 0)) [[unlikely]] return false;
  uint32_t control = kDeAlphaControl_Enable.place(kDeAlphaControl_Enable_On);
  uint32_t modes = kDeAlphaModes_SrcAlphaMode.place(b.source_alpha_inversed) | kDeAlphaModes_DstAlphaMode.place(b.dest_alpha_inversed) |
                   kDeAlphaModes_GlobalSrcAlphaMode.place(b.global_source_alpha_mode) |
                   kDeAlphaModes_GlobalDstAlphaMode.place(b.global_dest_alpha_mode) | kDeAlphaModes_SrcBlendingMode.place(b.source_mode) |
                   kDeAlphaModes_SrcAlphaFactor.place(b.source_alpha_factor) | kDeAlphaModes_DstBlendingMode.place(b.dest_mode) |
                   kDeAlphaModes_DstAlphaFactor.place(b.dest_alpha_factor);
  if (caps.pe20) {
    s.pe[kPeGlobalSrcColor] = b.global_source_color;
    s.pe[kPeGlobalDestColor] = b.global_dest_color;
    s.pe[kPeColorMultiply] = kDeColorMultiplyModes_SrcPremultiply.place(b.source_premultiply) |
                             kDeColorMultiplyModes_DstPremultiply.place(b.dest_premultiply) |
                             kDeColorMultiplyModes_SrcGlobalPremultiply.place(b.source_global_premultiply) |
                             kDeColorMultiplyModes_DstDemultiply.place(b.dest_demultiply);
  } else {
    control |= kDeAlphaControl_Pe10GlobalSrcAlpha.place(kDeColor_Alpha.take(b.global_source_color)) |
               kDeAlphaControl_Pe10GlobalDstAlpha.place(kDeColor_Alpha.take(b.global_dest_color));
    modes |= kDeAlphaModes_Pe10SrcColorMultiply.place(b.source_premultiply) | kDeAlphaModes_Pe10DstColorMultiply.place(b.dest_premultiply);
  }
  s.control[kControlAlphaControl] = control;
  s.control[kControlAlphaModes] = modes;
  return true;
}

// The neutral source states of the clear and the fill (section 13 step 2): all zero, DE_SRC_ADDRESS not written.
void neutral_source(DeStates& s) {
  for (uint32_t& v : s.source) v = 0;
  s.source_address = false;
}

}  // namespace

VivGc2dCaps gc2d_caps(const VivGcIdentity& identity) {
  VivGc2dCaps caps;
  caps.pipe_2d = identity.has(kFeatures_Pipe2d);
  caps.pe20 = identity.has(kMinor0_2dpe20);
  caps.a8_target = identity.has(kMinor0_2dA8Target);
  caps.tiling = identity.has(kMinor2_2dTiling);
  caps.dither = identity.has(kMinor1_2dDither);
  caps.mirror_extension = identity.has(kMinor4_2dMirrorExtension);
  caps.no_index8_brush = identity.has(kMinor2_2dNoIndex8Brush);
  return caps;
}

Optional<VivGc2dFormatInfo> de_format_info(uint32_t format) {
  if (format >= sizeof(kFormatRows) / sizeof(kFormatRows[0]) || !kFormatRows[format].present) [[unlikely]] return {};
  return kFormatRows[format].info;
}

uint32_t de_stretch_factor(uint32_t source_size, uint32_t dest_size) {
  if (dest_size <= 1 || source_size == 0) return 0;
  const uint64_t factor = (uint64_t{source_size - 1} << 16) / (dest_size - 1);
  const uint64_t limit = kDeStretchFactorLow_X.mask() >> kDeStretchFactorLow_X.shift;
  return static_cast<uint32_t>(factor < limit ? factor : limit);
}

bool blit_needs_reverse(const VivGc2dBlit& b) {
  const VivGc2dSurface &s = b.source, &d = b.dest;
  if (s.address != d.address || s.stride != d.stride) return false;
  const VivGcRect &a = b.source_rect, &c = b.dest_rect;
  const bool overlap = a.left < c.right && c.left < a.right && a.top < c.bottom && c.top < a.bottom;
  const bool after = c.top > a.top || (c.top == a.top && c.left > a.left);
  return overlap && after;
}

bool emit_2d_clear(VivGcCommandWriter& w, const VivGc2dCaps& caps, const VivGc2dClear& clear) {
  DeStates s;
  if (!rop_valid(clear.rop) || clear.byte_mask > kMaxByteMask) [[unlikely]] return refuse(w);
  if (!prepare_dest(caps, clear.dest, kDeDestConfig_Command_Clear, clear.clip, clear.rectangles, s)) [[unlikely]] return refuse(w);
  neutral_source(s);
  s.control[kControlRop] = rop_word(clear.rop);
  s.control[kControlByteMask] = clear.byte_mask;
  s.control[kControlClearLow] = clear.color;
  s.control[kControlClearHigh] = clear.color;
  s.pe[kPeClear32] = clear.color;
  emit_states(w, s);
  emit_draws(w, clear.rectangles);
  return w.ok();
}

bool emit_2d_fill(VivGcCommandWriter& w, const VivGc2dCaps& caps, const VivGc2dFill& fill) {
  DeStates s;
  if (!rop_valid(fill.rop) || fill.pattern.kind == VivGc2dPattern::Kind::None) [[unlikely]] return refuse(w);
  // No source is programmed: a ROP that reads one would read stale state.
  if (rop_uses_source(fill.rop.foreground) || rop_uses_source(fill.rop.background)) [[unlikely]] return refuse(w);
  if (!prepare_dest(caps, fill.dest, kDeDestConfig_Command_BitBlt, fill.clip, fill.rectangles, s)) [[unlikely]] return refuse(w);
  if (!prepare_pattern(caps, fill.pattern, s)) [[unlikely]] return refuse(w);
  neutral_source(s);
  s.control[kControlRop] = rop_word(fill.rop);
  s.control[kControlByteMask] = kMaxByteMask;
  emit_states(w, s);
  emit_draws(w, fill.rectangles);
  return w.ok();
}

bool emit_2d_blit(VivGcCommandWriter& w, const VivGc2dCaps& caps, const VivGc2dBlit& b) {
  if (!rop_valid(b.rop) || b.yuv_standard > 1 || b.mono_pack > kDeSrcConfig_Pack_Unpacked || b.mirror_blt > kDeConfig_MirrorBltMode_FullMirror)
      [[unlikely]] {
    return refuse(w);
  }
  if (b.pattern.kind == VivGc2dPattern::Kind::None && (rop_uses_pattern(b.rop.foreground) || rop_uses_pattern(b.rop.background)))
      [[unlikely]] {
    return refuse(w);
  }
  const bool stretch = b.source_rect.right - b.source_rect.left != b.dest_rect.right - b.dest_rect.left ||
                       b.source_rect.bottom - b.source_rect.top != b.dest_rect.bottom - b.dest_rect.top;
  const bool reverse = blit_needs_reverse(b);
  // A stretch that reads what it writes has no defined order.
  if (stretch && b.source.address == b.dest.address) [[unlikely]] return refuse(w);
  const uint32_t command = stretch ? kDeDestConfig_Command_StretchBlt
                                   : (reverse ? kDeDestConfig_Command_BitBltReversed : kDeDestConfig_Command_BitBlt);
  DeStates s;
  if (!prepare_dest(caps, b.dest, command, b.clip, ArrayView<const VivGcRect>(&b.dest_rect, 1), s)) [[unlikely]] return refuse(w);
  if (!surface_ok(caps, b.source, false) || !rect_inside(b.source_rect, logical_width(b.source), logical_height(b.source))) [[unlikely]] {
    return refuse(w);
  }
  if (!prepare_pattern(caps, b.pattern, s) || !prepare_blend(caps, b.blend, s)) [[unlikely]] return refuse(w);
  const VivGc2dFormatInfo info = de_format_info(b.source.format).value();
  const bool mono = b.source.format == kDeFormat_Monochrome;
  // The PE 2.0 states: colour keys, mono transparency, YUV control beyond the defaults.
  const bool needs_pe20 = b.key.source || b.key.dest || (mono && b.mono_transparent_background) || b.yuv_standard != 0 || b.uv_swap;
  if (needs_pe20 && !caps.pe20) [[unlikely]] return refuse(w);
  if (b.key.source && mono) [[unlikely]] return refuse(w);   // DE_SRC_COLOR_BG holds the monochrome background then
  if (b.dither && !caps.dither) [[unlikely]] return refuse(w);
  if ((b.yuv_standard != 0 || b.uv_swap) && !info.yuv) [[unlikely]] return refuse(w);

  // Source.
  uint32_t extra = 0;
  if (mono) {
    extra |= kDeSrcConfig_Pack.place(b.mono_pack) |
             kDeSrcConfig_MonoTransparency.place(b.mono_transparent_background ? kDeSrcConfig_MonoTransparency_Background
                                                                                : kDeSrcConfig_MonoTransparency_Foreground);
  }
  s.source_address = true;
  s.source[kSourceAddress] = b.source.address;
  s.source[kSourceStride] = kDeSrcStride_Stride.place(b.source.stride);
  s.source[kSourceRotationConfig] = rotation_config(b.source);
  s.source[kSourceConfig] = source_config(caps, b.source, extra);
  s.source[kSourceOrigin] = point_word(b.source_rect.left, b.source_rect.top);
  const uint32_t source_width = b.source_rect.right - b.source_rect.left, source_height = b.source_rect.bottom - b.source_rect.top;
  s.source[kSourceSize] = kDeSrcSize_X.place(source_width) | kDeSrcSize_Y.place(source_height);
  s.source[kSourceColorBg] = mono ? b.mono_background : (b.key.source ? b.key.source_low : 0);
  s.source[kSourceColorFg] = mono ? b.mono_foreground : 0;
  if (stretch) {
    s.source[kSourceStretchLow] = kDeStretchFactorLow_X.place(de_stretch_factor(source_width, b.dest_rect.right - b.dest_rect.left));
    s.source[kSourceStretchHigh] = kDeStretchFactorHigh_Y.place(de_stretch_factor(source_height, b.dest_rect.bottom - b.dest_rect.top));
  }
  s.pe[kPeSrcRotationHeight] = rotation_height(b.source);
  s.pe[kPeRotAngle] |= kDeRotAngle_Src.place(uint32_t(b.source.rotation)) | kDeRotAngle_SrcMirror.place(b.source.mirror);
  if (info.planes > 1) {
    s.planes = true;
    s.plane_states[0] = b.source.u_address;
    s.plane_states[1] = kDeUplaneStride_Stride.place(b.source.u_stride);
    s.plane_states[2] = info.planes == 3 ? b.source.v_address : 0;
    s.plane_states[3] = info.planes == 3 ? kDeVplaneStride_Stride.place(b.source.v_stride) : 0;
  }

  // ROP, DE_CONFIG, transparency, YUV, dithering.
  s.control[kControlRop] = rop_word(b.rop);
  s.control[kControlByteMask] = kMaxByteMask;
  s.control[kControlConfig] = kDeConfig_MirrorBltEnable.place(b.mirror_blt_enable) | kDeConfig_MirrorBltMode.place(b.mirror_blt);
  uint32_t transparency = 0;
  if (b.key.source) transparency |= kDePeTransparency_Source.place(kDePeTransparency_Source_Key);
  if (mono && b.mono_transparent_background) transparency |= kDePeTransparency_Source.place(kDePeTransparency_Source_Mask);
  if (b.key.dest) transparency |= kDePeTransparency_Destination.place(kDePeTransparency_Destination_Key);
  s.pe[kPeTransparency] = transparency;
  s.pe[kPeSrcColorKeyHigh] = b.key.source ? b.key.source_high : 0;
  s.pe[kPeDestColorKey] = b.key.dest ? b.key.dest_low : 0;
  s.pe[kPeDestColorKeyHigh] = b.key.dest ? b.key.dest_high : 0;
  if (info.yuv) s.pe[kPeControl] = kDePeControl_Yuv.place(b.yuv_standard) | kDePeControl_UvSwizzle.place(b.uv_swap);
  if (b.dither) {
    s.dither[0] = static_cast<uint32_t>(b.dither_matrix);
    s.dither[1] = static_cast<uint32_t>(b.dither_matrix >> 32);
  }
  emit_states(w, s);
  emit_draws(w, ArrayView<const VivGcRect>(&b.dest_rect, 1));
  return w.ok();
}

bool emit_2d_palette(VivGcCommandWriter& w, const VivGc2dCaps& caps, ArrayView<const uint32_t> colors) {
  if (!caps.pipe_2d || colors.empty() || colors.size() > kDePaletteEntries) [[unlikely]] return refuse(w);
  w.load_states(caps.pe20 ? kDeIndexColorTable32.at(0) : kDeIndexColorTable.at(0), colors);
  return w.ok();
}

bool pack_filter_kernel(ArrayView<const int16_t> coefficients, ArrayView<uint32_t> words) {
  if (coefficients.size() != kDeFilterCoefficients || words.size() != kDeFilterKernelWords) [[unlikely]] return false;
  for (size_t i = 0; i < kDeFilterKernelWords; ++i) {
    const uint32_t low = static_cast<uint16_t>(coefficients[2 * i]);
    const uint32_t high = 2 * i + 1 < kDeFilterCoefficients ? static_cast<uint16_t>(coefficients[2 * i + 1]) : 0;
    words[i] = kDeFilterKernel_Coefficient0.place(low) | kDeFilterKernel_Coefficient1.place(high);
  }
  return true;
}

bool emit_2d_finish(VivGcCommandWriter& w, const VivGc2dCaps& caps) {
  if (!caps.pipe_2d) [[unlikely]] return refuse(w);
  w.load_state(reg::kGlFlushCache, reg::kGlFlushCache_Pe2d.mask());
  return w.ok();
}

}  // namespace hardware::viv_gc

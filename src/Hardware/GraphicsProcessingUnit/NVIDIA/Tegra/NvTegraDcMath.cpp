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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"

namespace hardware::nv_tegra {

namespace {

namespace f = tables::fourcc;
namespace cd = dc_reg::DC_WIN_COLOR_DEPTH_;
namespace bs = dc_reg::DC_WIN_BYTE_SWAP_;
namespace bl = dc_reg::DC_WIN_BLEND_1WIN_;

struct FormatEntry {
  uint32_t fourcc;
  uint8_t color_depth;
  uint8_t byte_swap;
  uint8_t planes;
  uint8_t bpp;
  bool yuv;
  bool alpha;
};

// 12.1. RGBX8888 and BGRX8888 are in the Tegra124 lists but not in the 12.1 table; their depths follow the table's naming (the hardware names the
// bytes in memory order, as ABGR8888 -> R8G8B8A8 shows): RGBX8888 -> X8B8G8R8, BGRX8888 -> X8R8G8B8 (status file).
constexpr FormatEntry kFormats[] = {
    {f::kArgb4444, cd::WIN_COLOR_DEPTH_B4G4R4A4, 0, 1, 2, false, true},
    {f::kArgb1555, cd::WIN_COLOR_DEPTH_B5G5R5A1, 0, 1, 2, false, true},
    {f::kRgb565, cd::WIN_COLOR_DEPTH_B5G6R5, 0, 1, 2, false, false},
    {f::kRgba5551, cd::WIN_COLOR_DEPTH_A1B5G5R5, 0, 1, 2, false, true},
    {f::kArgb8888, cd::WIN_COLOR_DEPTH_B8G8R8A8, 0, 1, 4, false, true},
    {f::kAbgr8888, cd::WIN_COLOR_DEPTH_R8G8B8A8, 0, 1, 4, false, true},
    {f::kAbgr4444, cd::WIN_COLOR_DEPTH_R4G4B4A4, 0, 1, 2, false, true},
    {f::kAbgr1555, cd::WIN_COLOR_DEPTH_R5G5B5A, 0, 1, 2, false, true},
    {f::kBgra5551, cd::WIN_COLOR_DEPTH_AR5G5B5, 0, 1, 2, false, true},
    {f::kXrgb1555, cd::WIN_COLOR_DEPTH_B5G5R5X1, 0, 1, 2, false, false},
    {f::kRgbx5551, cd::WIN_COLOR_DEPTH_X1B5G5R5, 0, 1, 2, false, false},
    {f::kXbgr1555, cd::WIN_COLOR_DEPTH_R5G5B5X1, 0, 1, 2, false, false},
    {f::kBgrx5551, cd::WIN_COLOR_DEPTH_X1R5G5B5, 0, 1, 2, false, false},
    {f::kBgr565, cd::WIN_COLOR_DEPTH_R5G6B5, 0, 1, 2, false, false},
    {f::kBgra8888, cd::WIN_COLOR_DEPTH_A8R8G8B8, 0, 1, 4, false, true},
    {f::kRgba8888, cd::WIN_COLOR_DEPTH_A8B8G8R8, 0, 1, 4, false, true},
    {f::kXrgb8888, cd::WIN_COLOR_DEPTH_B8G8R8X8, 0, 1, 4, false, false},
    {f::kXbgr8888, cd::WIN_COLOR_DEPTH_R8G8B8X8, 0, 1, 4, false, false},
    {f::kRgbx8888, cd::WIN_COLOR_DEPTH_X8B8G8R8, 0, 1, 4, false, false},
    {f::kBgrx8888, cd::WIN_COLOR_DEPTH_X8R8G8B8, 0, 1, 4, false, false},
    {f::kUyvy, cd::WIN_COLOR_DEPTH_YCbCr422, bs::BYTE_SWAP_NOSWAP, 1, 2, true, false},
    {f::kYuyv, cd::WIN_COLOR_DEPTH_YCbCr422, bs::BYTE_SWAP_SWAP2, 1, 2, true, false},
    {f::kYvyu, cd::WIN_COLOR_DEPTH_YCbCr422, bs::BYTE_SWAP_SWAP4, 1, 2, true, false},
    {f::kVyuy, cd::WIN_COLOR_DEPTH_YCbCr422, bs::BYTE_SWAP_SWAP4HW, 1, 2, true, false},
    {f::kYuv420, cd::WIN_COLOR_DEPTH_YCbCr420P, 0, 3, 1, true, false},
    {f::kYuv422, cd::WIN_COLOR_DEPTH_YCbCr422P, 0, 3, 1, true, false},
    {f::kYuv444, cd::WIN_COLOR_DEPTH_YCbCr444P, 0, 3, 1, true, false},
    {f::kNv12, cd::WIN_COLOR_DEPTH_YCbCr420SP, 0, 2, 1, true, false},
    {f::kNv21, cd::WIN_COLOR_DEPTH_YCrCb420SP, 0, 2, 1, true, false},
    {f::kNv16, cd::WIN_COLOR_DEPTH_YCbCr422SP, 0, 2, 1, true, false},
    {f::kNv61, cd::WIN_COLOR_DEPTH_YCrCb422SP, 0, 2, 1, true, false},
    {f::kNv24, cd::WIN_COLOR_DEPTH_YCbCr444SP, 0, 2, 1, true, false},
    {f::kNv42, cd::WIN_COLOR_DEPTH_YCrCb444SP, 0, 2, 1, true, false},
};

// The alpha twins of the opaque formats on chips with legacy blending (12.1).
struct Twin {
  uint8_t opaque, alpha;
};
constexpr Twin kTwins[] = {
    {cd::WIN_COLOR_DEPTH_B5G5R5X1, cd::WIN_COLOR_DEPTH_B5G5R5A1},
    {cd::WIN_COLOR_DEPTH_X1B5G5R5, cd::WIN_COLOR_DEPTH_A1B5G5R5},
    {cd::WIN_COLOR_DEPTH_R8G8B8X8, cd::WIN_COLOR_DEPTH_R8G8B8A8},
    {cd::WIN_COLOR_DEPTH_B8G8R8X8, cd::WIN_COLOR_DEPTH_B8G8R8A8},
};

constexpr uint32_t kFeatureIndex[] = {
    0,   // Tegra20
    1,   // Tegra30
    2,   // Tegra114
    3,   // Tegra124
    3,   // Tegra132: Tegra124's display
    4,   // Tegra210
    5,   // Tegra186
    6,   // Tegra194
};

template <class T>
bool contains(ArrayView<const T> list, T value) {
  for (const T& item : list) {
    if (item == value) return true;
  }
  return false;
}

uint32_t blend_weights(uint32_t weight1, uint32_t weight0) {
  return dc_reg::DC_WIN_BLEND_NOKEY_::BLEND_WEIGHT1(weight1) | dc_reg::DC_WIN_BLEND_NOKEY_::BLEND_WEIGHT0(weight0);
}

}  // namespace

const tables::DcFeatures* dc_features(NvTegraSoc soc) {
  const uint32_t index = static_cast<uint32_t>(soc);
  return index < sizeof(kFeatureIndex) / sizeof(kFeatureIndex[0]) ? &tables::kDcFeatures[kFeatureIndex[index]] : nullptr;
}

ArrayView<const uint32_t> dc_primary_formats(const tables::DcFeatures& features) {
  if (features.has_nvdisplay) return ArrayView<const uint32_t>(tables::kTegraSharedPlaneFormats);
  return ArrayView<const uint32_t>(features.primary_formats, features.primary_format_count);
}

ArrayView<const uint32_t> dc_overlay_formats(const tables::DcFeatures& features) {
  if (features.has_nvdisplay) return ArrayView<const uint32_t>(tables::kTegraSharedPlaneFormats);
  return ArrayView<const uint32_t>(features.overlay_formats, features.overlay_format_count);
}

ArrayView<const uint64_t> dc_modifiers(const tables::DcFeatures& features) {
  if (features.has_nvdisplay) {
    // The shared list carries the sector-layout variants; only Tegra194 takes them (17.4).
    const ArrayView<const uint64_t> all(tables::kTegraSharedPlaneModifiers);
    return features.supports_sector_layout ? all : all.first(7);
  }
  return ArrayView<const uint64_t>(features.modifiers, features.modifier_count);
}

bool dc_window_takes(const tables::DcFeatures& features, uint32_t fourcc) { return contains(dc_overlay_formats(features), fourcc); }

bool dc_window_takes_modifier(const tables::DcFeatures& features, uint64_t modifier) { return contains(dc_modifiers(features), modifier); }

Optional<NvTegraWindowFormat> window_format(uint32_t fourcc, const tables::DcFeatures& features) {
  for (const FormatEntry& entry : kFormats) {
    if (entry.fourcc != fourcc) continue;
    NvTegraWindowFormat format;
    format.fourcc = fourcc;
    format.color_depth = entry.color_depth;
    format.byte_swap = entry.byte_swap;
    format.planes = entry.planes;
    format.bpp = entry.bpp;
    format.dda_bpp = entry.planes > 1 ? 2 : entry.bpp;
    format.yuv = entry.yuv;
    format.alpha = entry.alpha;
    if (features.has_legacy_blending && !entry.alpha && !entry.yuv) {
      for (const Twin& twin : kTwins) {
        if (twin.opaque == entry.color_depth) {
          format.color_depth = twin.alpha;
          break;
        }
      }
    }
    return format;
  }
  return Optional<NvTegraWindowFormat>();
}

Optional<NvTegraTimings> mode_timings(const NvTegraMode& m) {
  const bool ordered = m.hdisplay != 0 && m.vdisplay != 0 && m.hdisplay <= m.hsync_start && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal &&
                       m.vdisplay <= m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal;
  if (!ordered || m.htotal > 0xFFFF || m.vtotal > 0xFFFF) [[unlikely]] return Optional<NvTegraTimings>();
  NvTegraTimings t;
  t.sync_width = (m.vsync_end - m.vsync_start) << 16 | (m.hsync_end - m.hsync_start);
  t.back_porch = (m.vtotal - m.vsync_end) << 16 | (m.htotal - m.hsync_end);
  t.front_porch = (m.vsync_start - m.vdisplay) << 16 | (m.hsync_start - m.hdisplay);
  t.active = m.vdisplay << 16 | m.hdisplay;
  return t;
}

uint32_t dda_increment(uint32_t in, uint32_t out, uint32_t bpp, bool vertical) {
  const uint32_t max_whole = vertical ? 15 : bpp == 2 ? 8 : 4;
  const uint64_t numerator = uint64_t{in > 0 ? in - 1 : 0} << 12;
  const uint64_t denominator = out > 1 ? out - 1 : 1;
  const uint64_t increment = numerator / denominator;
  const uint64_t limit = uint64_t{max_whole} << 12;
  return static_cast<uint32_t>(increment < limit ? increment : limit);
}

void normalize_legacy_zpos(const uint32_t (&requested)[3], uint32_t (&ranks)[3]) {
  for (uint32_t i = 0; i < 3; ++i) {
    uint32_t rank = 0;
    for (uint32_t j = 0; j < 3; ++j) {
      // j is below i when its zpos is lower, or equal with a lower window index.
      rank += (requested[j] < requested[i]) | ((requested[j] == requested[i]) & (j < i));
    }
    ranks[i] = rank;
  }
}

NvTegraLegacyBlend legacy_blend(uint32_t index, const NvTegraLegacyBlendInput (&windows)[3]) {
  const NvTegraLegacyBlendInput& self = windows[index % 3];
  const NvTegraLegacyBlendInput& x = windows[(index + 1) % 3];
  const NvTegraLegacyBlendInput& y = windows[(index + 2) % 3];
  const NvTegraLegacyBlendInput* others[2] = {&x, &y};

  const uint32_t foreground = blend_weights(255, 255) | bl::BLEND_COLOR_KEY_NONE | (self.alpha ? bl::BLEND_CONTROL_ALPHA : 0);
  const uint32_t background_base = blend_weights(0, 0) | bl::BLEND_COLOR_KEY_NONE;
  const uint32_t dependent = dc_reg::DC_WIN_BLEND_2WIN_X_::BLEND_CONTROL_DEPENDENT;
  uint32_t background[2] = {background_base, background_base};
  uint32_t background3 = background_base;
  const bool both_others_alpha = x.alpha && y.alpha;

  if (!self.alpha) {
    background[0] |= dependent;
    background[1] |= dependent;
    if (self.zpos == 0 && both_others_alpha) background3 |= dependent;
    if (self.zpos == 1) background3 |= dependent;
  } else {
    for (uint32_t i = 0; i < 2; ++i) {
      if (others[i]->alpha && others[i]->zpos > self.zpos) background[i] |= dependent;
    }
    if (self.zpos == 0 && both_others_alpha) background3 |= dependent;
    if (self.zpos == 1) {
      const bool upper_with_alpha = (x.alpha && x.zpos > self.zpos) || (y.alpha && y.zpos > self.zpos);
      if (upper_with_alpha) background3 |= bl::BLEND_CONTROL_ALPHA;
    }
  }

  NvTegraLegacyBlend out;
  out.nokey = blend_weights(255, 255);
  out.one_window = foreground;
  switch (self.zpos) {
    case 0:
      out.two_window_x = background[0];
      out.two_window_y = background[1];
      out.three_window = background3;
      break;
    case 1:
      out.two_window_x = self.zpos > x.zpos ? foreground : background[0];
      out.two_window_y = self.zpos > y.zpos ? foreground : background[1];
      out.three_window = background3;
      break;
    default:
      out.two_window_x = foreground;
      out.two_window_y = foreground;
      out.three_window = foreground;
      break;
  }
  return out;
}

NvTegraBlend new_blend(uint32_t zpos) {
  namespace ms = dc_reg::DC_WIN_BLEND_MATCH_SELECT_;
  namespace lc = dc_reg::DC_WIN_BLEND_LAYER_CONTROL_;
  NvTegraBlend blend;
  blend.match_select = ms::BLEND_FACTOR_DST_ALPHA_ZERO | ms::BLEND_FACTOR_SRC_ALPHA_K2 | ms::BLEND_FACTOR_DST_COLOR_NEG_K1_TIMES_SRC |
                       ms::BLEND_FACTOR_SRC_COLOR_K1_TIMES_SRC;
  blend.nomatch_select = blend.match_select;
  const uint32_t depth = zpos < 255 ? 255 - zpos : 0;
  blend.layer_control = lc::K2(255) | lc::K1(255) | lc::WINDOW_LAYER_DEPTH(depth);
  return blend;
}

Optional<NvTegraScalerTaps> scaler_taps(uint32_t min_width, uint32_t capc, uint32_t cape) {
  const uint32_t max5 = capc & dc_reg::DC_WINC_PRECOMP_WGRP_PIPE_CAPC_::MAX_PIXELS_5TAP444_FIELD;
  const uint32_t max2 = cape & dc_reg::DC_WINC_PRECOMP_WGRP_PIPE_CAPE_::MAX_PIXELS_2TAP444_FIELD;
  if (min_width < max5) return NvTegraScalerTaps::Five;
  if (min_width < max2) return NvTegraScalerTaps::Two;
  return Optional<NvTegraScalerTaps>();
}

uint32_t scaler_taps_value(NvTegraScalerTaps taps) {
  namespace s = dc_reg::DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER_;
  return taps == NvTegraScalerTaps::Five ? s::HORIZONTAL_TAPS_5 | s::VERTICAL_TAPS_5 : s::HORIZONTAL_TAPS_2 | s::VERTICAL_TAPS_2;
}

uint32_t scaler_phase_increment(uint32_t src, uint32_t dst) {
  if (dst == 0) [[unlikely]] return 0;
  const uint64_t increment = ((uint64_t{src} << 24) + dst / 2) / dst;
  return static_cast<uint32_t>(increment) & ~1u;
}

uint32_t scaler_start_phase(uint32_t increment) { return (1u << 23) + increment / 2; }

Optional<uint32_t> cursor_size_code(uint32_t width, uint32_t height) {
  if (width != height) [[unlikely]] return Optional<uint32_t>();
  switch (width) {
    case 32: return dc_reg::DC_DISP_CURSOR_START_ADDR_::CURSOR_SIZE_32x32;
    case 64: return dc_reg::DC_DISP_CURSOR_START_ADDR_::CURSOR_SIZE_64x64;
    case 128: return dc_reg::DC_DISP_CURSOR_START_ADDR_::CURSOR_SIZE_128x128;
    case 256: return dc_reg::DC_DISP_CURSOR_START_ADDR_::CURSOR_SIZE_256x256;
    default: return Optional<uint32_t>();
  }
}

uint32_t cursor_position(int32_t x, int32_t y, bool nvdisplay) {
  const uint32_t mask = nvdisplay ? 16383 : 4095;
  return (static_cast<uint32_t>(y) & mask) << 16 | (static_cast<uint32_t>(x) & mask);
}

Optional<uint32_t> shift_divider_for(uint64_t dc_hz, uint64_t pixel_hz) {
  if (pixel_hz == 0 || dc_hz < pixel_hz) [[unlikely]] return Optional<uint32_t>();
  const uint64_t divider = dc_hz * 2 / pixel_hz - 2;
  if (divider > 0xFF) [[unlikely]] return Optional<uint32_t>();
  return static_cast<uint32_t>(divider);
}

NvTegraHdaFormat decode_hda_format(uint32_t format) {
  // The HDA stream format word: TYPE bit 15, BASE bit 14 (1 = 44.1 kHz), MULT bits 13:11, DIV bits 10:8, BITS bits 6:4, CHAN bits 3:0.
  static constexpr uint8_t kBits[8] = {8, 16, 20, 24, 32, 8, 8, 8};
  NvTegraHdaFormat out;
  out.non_pcm = (format >> 15) & 1;
  const uint32_t base = (format >> 14) & 1 ? 44100 : 48000;
  const uint32_t mult = (format >> 11) & 7;
  const uint32_t div = (format >> 8) & 7;
  out.rate_hz = base * (mult + 1) / (div + 1);
  const uint32_t bits = (format >> 4) & 7;
  out.bits = kBits[bits];
  out.bits_known = bits <= 4;
  out.channels = (format & 0xF) + 1;
  return out;
}

}  // namespace hardware::nv_tegra

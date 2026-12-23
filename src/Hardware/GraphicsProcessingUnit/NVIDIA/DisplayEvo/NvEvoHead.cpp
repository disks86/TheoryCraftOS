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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHead.hpp"

namespace hardware::nv_evo {
namespace {

constexpr uint32_t kField16 = 0xffff;

// A dimension times a 19-bit fixed-point ratio, rounded (12.2.3: (x * r + r / 2) >> 19).
constexpr uint32_t scale19(uint64_t x, uint64_t r) { return static_cast<uint32_t>((x * r + r / 2) >> 19); }
constexpr uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }

}  // namespace

NvEvoStatus nv_evo_raster(const NvEvoMode& m, NvEvoRaster& out) {
  out = NvEvoRaster{};
  // Interlaced modes are halved vertically before the translation (as DRM's CRTC values are).
  const uint32_t div = m.interlaced ? 2u : 1u;
  const uint32_t vdisplay = m.vdisplay / div, vsync_start = m.vsync_start / div, vsync_end = m.vsync_end / div, vtotal = m.vtotal / div;
  const uint32_t vblank_end = (m.vblank_end != 0 ? m.vblank_end : m.vtotal) / div;
  const uint32_t hblank_end = m.hblank_end != 0 ? m.hblank_end : m.htotal;
  const bool bad = m.clock_khz == 0 || m.hdisplay == 0 || vdisplay == 0 || m.hsync_start < m.hdisplay || m.hsync_end <= m.hsync_start ||
                   m.htotal < m.hsync_end || hblank_end <= m.hsync_start || vsync_start < vdisplay || vsync_end <= vsync_start ||
                   vtotal < vsync_end || vblank_end <= vsync_start || m.htotal > kField16 || m.vtotal > kField16 || hblank_end > kField16;
  if (bad) [[unlikely]] return NvEvoStatus::BadArgument;
  out.clock_khz = m.clock_khz;
  out.interlaced = m.interlaced;
  out.h_active = m.htotal;
  out.h_synce = m.hsync_end - m.hsync_start - 1u;
  out.h_blanke = hblank_end - m.hsync_start - 1u;
  out.h_blanks = out.h_blanke + m.hdisplay;
  out.v_active = vtotal;
  out.v_synce = vsync_end - vsync_start - 1u;
  out.v_blanke = vblank_end - vsync_start - 1u;
  out.v_blanks = out.v_blanke + vdisplay;
  if (m.interlaced) {
    out.v_blank2e = out.v_active + out.v_blanke;
    out.v_blank2s = out.v_blank2e + vdisplay;
    out.v_active = out.v_active * 2u + 1u;
  }
  if (out.v_active > kField16 || out.v_blank2s > kField16) [[unlikely]] return NvEvoStatus::BadArgument;
  // VERT_BLANK_DMI: an underestimate is safe and 0 works, so a mode with fewer than two blank lines gets 0.
  if (vtotal >= vdisplay + 2u) out.blank_dmi_us = static_cast<uint32_t>(uint64_t{vtotal - vdisplay - 2u} * m.htotal * 1000u / m.clock_khz);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_pixel_clock(NvEvoHeadLayout layout, uint32_t clock_khz, NvEvoPixelClock& out) {
  out = NvEvoPixelClock{};
  if (layout == NvEvoHeadLayout::None || clock_khz == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  if (layout == NvEvoHeadLayout::L507d || layout == NvEvoHeadLayout::L827d) {
    if (clock_khz > 0x3fffffu) [[unlikely]] return NvEvoStatus::BadArgument;
    out.value = clock_khz;
    return NvEvoStatus::Ok;
  }
  if (clock_khz > 0xffffffffu / 1000u) [[unlikely]] return NvEvoStatus::BadArgument;
  out.value = clock_khz * 1000u;
  out.hertz = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_viewport(const NvEvoViewportRequest& q, NvEvoViewport& out) {
  out = NvEvoViewport{};
  if (q.input_width == 0 || q.input_height == 0 || q.mode_width == 0 || q.mode_height == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t ow = q.mode_width, oh = q.mode_height;
  const uint32_t iw = q.input_width;
  const uint32_t ih = q.input_height + (q.frame_packed ? q.mode_vtotal : 0u);
  NvEvoScaling scaling = q.panel_without_edid ? NvEvoScaling::Full : q.scaling;
  if (scaling == NvEvoScaling::None) {
    out = NvEvoViewport{iw, ih, iw, ih};   // the user mode directly, no scaling
    return NvEvoStatus::Ok;
  }
  // 1. Underscan.
  const bool underscan = q.underscan == NvEvoUnderscan::On || (q.underscan == NvEvoUnderscan::Auto && q.hdmi_sink);
  if (underscan) {
    const uint64_t r = (uint64_t{oh} << 19) / ow;
    if (q.border_x != 0) {
      if (uint64_t{q.border_x} * 2u >= ow) [[unlikely]] return NvEvoStatus::BadArgument;
      ow -= 2u * q.border_x;
      if (q.border_y != 0) {
        if (uint64_t{q.border_y} * 2u >= oh) [[unlikely]] return NvEvoStatus::BadArgument;
        oh -= 2u * q.border_y;
      } else {
        oh = scale19(ow, r);
      }
    } else {
      const uint32_t cut = ow / 16u + 32u;
      if (cut >= ow) [[unlikely]] return NvEvoStatus::BadArgument;
      ow -= cut;
      oh = scale19(ow, r);
    }
  }
  // 2 and 3. Center and aspect.
  if (scaling == NvEvoScaling::Center) {
    ow = min32(iw, ow);
    oh = min32(ih, oh);
  } else if (scaling == NvEvoScaling::Aspect) {
    if (uint64_t{ow} * ih > uint64_t{iw} * oh) {
      const uint64_t r = (uint64_t{iw} << 19) / ih;
      ow = scale19(oh, r);
    } else {
      const uint64_t r = (uint64_t{ih} << 19) / iw;
      oh = scale19(ow, r);
    }
  }
  if (ow == 0 || oh == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  out = NvEvoViewport{iw, ih, ow, oh};
  return NvEvoStatus::Ok;
}

NvEvoDither nv_evo_dither_auto(uint32_t framebuffer_depth_bits, uint32_t output_bpc) {
  NvEvoDither d;
  d.enable = framebuffer_depth_bits > 3u * output_bpc;
  d.mode = dither_mode::kDynamic2x2;
  d.bits = output_bpc >= 8 ? dither_bits::k8 : dither_bits::k6;
  return d;
}

NvEvoStatus nv_evo_dither_word(NvEvoHeadLayout layout, const NvEvoDither& d, uint32_t& word) {
  word = 0;
  if (layout == NvEvoHeadLayout::None || d.bits > dither_bits::k12 || d.mode > dither_mode::kTemporal || d.phase > 3) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  const bool nvd = layout >= NvEvoHeadLayout::Lc37d;
  const bool evo_907 = layout >= NvEvoHeadLayout::L907d;
  if (!nvd && (d.bits > dither_bits::k8 || d.offset_enable)) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!evo_907 && d.mode == dither_mode::kTemporal) [[unlikely]] return NvEvoStatus::BadArgument;
  if (nvd) {
    word = uint32_t{d.enable} | uint32_t{d.offset_enable} << 2 | uint32_t{d.bits} << 4 | uint32_t{d.mode} << 8 | uint32_t{d.phase} << 12;
  } else {
    word = uint32_t{d.enable} | uint32_t{d.bits} << 1 | uint32_t{d.mode} << 3 | uint32_t{d.phase} << 7;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_saturation(uint32_t vibrance, uint32_t hue, NvEvoSaturation& out) {
  out = NvEvoSaturation{};
  if (vibrance > 200 || hue > 180) [[unlikely]] return NvEvoStatus::BadArgument;
  const int32_t v = static_cast<int32_t>(vibrance), h = static_cast<int32_t>(hue);
  // C division truncates toward zero, as the document's formula is meant.
  const int32_t sat_cos = ((v - 100) * 2047 + (v > 100 ? 50 : 0)) / 100;
  const int32_t sat_sine = ((h - 90) * 2047) / 100;
  out.sat_cos = static_cast<uint32_t>(sat_cos) & 0xfffu;
  out.sat_sine = static_cast<uint32_t>(sat_sine) & 0xfffu;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo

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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyClocks.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t pack(uint32_t low, uint32_t high) {
  return ((low - 1) & 0xFFFF) | ((high - 1) & 0xFFFF) << 16;
}
constexpr uint16_t low_half(uint32_t value) {
  return static_cast<uint16_t>((value & 0xFFFF) + 1);
}
constexpr uint16_t high_half(uint32_t value) {
  return static_cast<uint16_t>((value >> 16) + 1);
}

uint16_t or_default(uint16_t value, uint16_t fallback) {
  return value ? value : fallback;
}

}  // namespace

ModeLimits mode_limits(Platform platform, bool over_fdi) {
  if (is_gen2(platform)) return {2048, 2048, 4096, 4096};
  if (is_ddi(platform)) return {over_fdi ? 4096u : 8192u, 4096, 8192, 8192};
  return {4096, 4096, 8192, 8192};
}

ModeStatus validate_mode(Platform platform, const DisplayMode& m, bool over_fdi) {
  const uint16_t hblank_start = or_default(m.hblank_start, m.hdisplay), hblank_end = or_default(m.hblank_end, m.htotal);
  const uint16_t vblank_start = or_default(m.vblank_start, m.vdisplay), vblank_end = or_default(m.vblank_end, m.vtotal);
  const bool ordered = m.hdisplay != 0 && m.vdisplay != 0 && m.hdisplay <= m.hsync_start && m.hsync_start < m.hsync_end &&
                       m.hsync_end <= m.htotal && m.vdisplay <= m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal &&
                       hblank_start < hblank_end && hblank_end <= m.htotal && vblank_start < vblank_end && vblank_end <= m.vtotal &&
                       hblank_start >= 1 && vblank_start >= 1;
  if (!ordered) [[unlikely]] return ModeStatus::Malformed;
  if (m.clock_khz == 0) [[unlikely]] return ModeStatus::ClockZero;
  const ModeLimits limits = mode_limits(platform, over_fdi);
  if (m.hdisplay > limits.hdisplay || m.hsync_start > limits.htotal || m.hsync_end > limits.htotal || m.htotal > limits.htotal) [[unlikely]]
    return ModeStatus::HorizontalTooBig;
  if (m.vdisplay > limits.vdisplay || m.vsync_start > limits.vtotal || m.vsync_end > limits.vtotal || m.vtotal > limits.vtotal) [[unlikely]]
    return ModeStatus::VerticalTooBig;
  if (uint64_t{m.htotal} * 1000 > uint64_t{m.clock_khz} * 64) [[unlikely]] return ModeStatus::LineTimeTooLong;
  const bool ilk_or_later = display_generation(platform) >= 5;
  if (m.htotal - m.hdisplay < 32) [[unlikely]] return ModeStatus::HBlankTooSmall;
  if (m.vtotal - m.vdisplay < (ilk_or_later ? 5 : 3)) [[unlikely]] return ModeStatus::VBlankTooSmall;
  if (ilk_or_later && m.hdisplay < 64) [[unlikely]] return ModeStatus::HDisplayTooSmall;
  if ((ilk_or_later || is_g4x(platform)) && m.hsync_start == m.hdisplay) [[unlikely]] return ModeStatus::NoFrontPorch;
  return ModeStatus::Ok;
}

PipeClock pipe_clock_limit(Platform platform, uint8_t pipe, uint32_t cdclk_khz, uint32_t clock_khz) {
  PipeClock result;
  if (is_gen2(platform) || is_gen3(platform)) {
    const uint32_t single = static_cast<uint32_t>(uint64_t{cdclk_khz} * 9 / 10);
    const bool can_double = pipe == 0 || platform == Platform::I915G;
    result.double_wide = can_double && clock_khz > single;
    result.max_khz = can_double ? single * 2 : single;
    return result;
  }
  result.max_khz = static_cast<uint32_t>(uint64_t{cdclk_khz} * cdclk_guardband(platform) / 100);
  return result;
}

TimingRegisters encode_timings(Platform platform, const DisplayMode& m, bool sdvo, uint16_t source_width, uint16_t source_height) {
  TimingRegisters r;
  const uint32_t hblank_start = or_default(m.hblank_start, m.hdisplay), hblank_end = or_default(m.hblank_end, m.htotal);
  const uint32_t vblank_start = or_default(m.vblank_start, m.vdisplay);
  uint32_t vblank_end = or_default(m.vblank_end, m.vtotal);
  uint32_t vtotal = m.vtotal;
  if (m.interlace) {
    // The hardware adds the half lines itself: one less again for the total and the blank end.
    vtotal -= 1;
    vblank_end -= 1;
  }
  r.htotal = pack(m.hdisplay, m.htotal);
  r.hblank = pack(hblank_start, hblank_end);
  r.hsync = pack(m.hsync_start, m.hsync_end);
  r.vtotal = pack(m.vdisplay, vtotal);
  r.vblank = pack(vblank_start, vblank_end);
  r.vsync = pack(m.vsync_start, m.vsync_end);
  r.has_vsyncshift = display_generation(platform) >= 4;
  if (m.interlace) {
    int32_t shift = sdvo ? (static_cast<int32_t>(m.htotal) - 1) / 2 : static_cast<int32_t>(m.hsync_start) - static_cast<int32_t>(m.htotal) / 2;
    if (shift < 0) shift += m.htotal;
    r.vsyncshift = static_cast<uint32_t>(shift);
  }
  const uint32_t width = source_width ? source_width : m.hdisplay;
  const uint32_t height = source_height ? source_height : m.vdisplay;
  r.pipesrc = ((width - 1) & 0xFFFF) << 16 | ((height - 1) & 0xFFFF);
  return r;
}

DisplayMode decode_timings(const TimingRegisters& r, bool interlace) {
  DisplayMode m;
  m.hdisplay = low_half(r.htotal);
  m.htotal = high_half(r.htotal);
  m.hblank_start = low_half(r.hblank);
  m.hblank_end = high_half(r.hblank);
  m.hsync_start = low_half(r.hsync);
  m.hsync_end = high_half(r.hsync);
  m.vdisplay = low_half(r.vtotal);
  m.vtotal = high_half(r.vtotal);
  m.vblank_start = low_half(r.vblank);
  m.vblank_end = high_half(r.vblank);
  m.vsync_start = low_half(r.vsync);
  m.vsync_end = high_half(r.vsync);
  m.interlace = interlace;
  if (interlace) {
    m.vtotal += 1;
    m.vblank_end += 1;
  }
  return m;
}

Optional<LinkMN> compute_link_mn(uint32_t bits_per_pixel, uint32_t lanes, uint32_t pixel_clock_khz, uint32_t link_clock_khz) {
  if (bits_per_pixel == 0 || lanes == 0 || pixel_clock_khz == 0 || link_clock_khz == 0) [[unlikely]] return {};
  LinkMN mn;
  const uint64_t data_rate = (uint64_t{pixel_clock_khz} * bits_per_pixel + 7) / 8;   // kByte/s
  uint64_t data_m = data_rate * 0x8000000 / (uint64_t{link_clock_khz} * lanes);
  uint64_t data_n = 0x8000000;
  uint64_t link_m = uint64_t{pixel_clock_khz} * 0x80000 / link_clock_khz;
  uint64_t link_n = 0x80000;
  while (data_m > 0xFFFFFF || data_n > 0xFFFFFF) data_m >>= 1, data_n >>= 1;
  while (link_m > 0xFFFFFF || link_n > 0xFFFFFF) link_m >>= 1, link_n >>= 1;
  mn.data_m = static_cast<uint32_t>(data_m);
  mn.data_n = static_cast<uint32_t>(data_n);
  mn.link_m = static_cast<uint32_t>(link_m);
  mn.link_n = static_cast<uint32_t>(link_n);
  return mn;
}

uint32_t data_m_register(const LinkMN& mn) {
  return ((mn.tu - 1) & 0x3F) << 25 | (mn.data_m & 0xFFFFFF);
}

uint32_t fdi_link_khz(Platform platform, uint32_t fdi_pll_bios_0) {
  if (platform == Platform::Ironlake) return ((fdi_pll_bios_0 & 0xFF) + 2) * 10000;
  return 270000;
}

Optional<uint32_t> fdi_lanes(uint32_t pixel_clock_khz, uint32_t bits_per_pixel, uint32_t link_khz) {
  if (link_khz == 0) [[unlikely]] return {};
  const uint64_t bits = uint64_t{pixel_clock_khz} * bits_per_pixel * 21 / 20;
  const uint64_t per_lane = uint64_t{link_khz} * 8;
  const uint64_t lanes = (bits + per_lane - 1) / per_lane;
  if (lanes == 0 || lanes > 4) [[unlikely]] return {};
  return static_cast<uint32_t>(lanes);
}

bool fdi_lanes_fit(Platform platform, uint8_t pipe, uint32_t lanes, uint32_t bits_per_pixel, uint32_t lanes_b, uint32_t lanes_c) {
  if (lanes == 0 || lanes > 4) [[unlikely]] return false;
  if (is_ddi(platform)) return lanes <= 2 && bits_per_pixel <= 24;
  if (platform != Platform::IvyBridge) return true;
  if (pipe == 1) return lanes <= 2 || lanes_c == 0;
  if (pipe == 2) return lanes <= 2 && lanes_b <= 2;
  return true;
}

bool ivb_fdi_bifurcation(uint32_t lanes_b, uint32_t lanes_c) {
  return lanes_c != 0 || (lanes_b != 0 && lanes_b <= 2);
}

}  // namespace hardware::intel_display_legacy

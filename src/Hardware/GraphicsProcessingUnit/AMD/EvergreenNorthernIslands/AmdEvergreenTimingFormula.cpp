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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTimingFormula.hpp"

namespace hardware::amd_evergreen {
namespace {

constexpr uint32_t kCellGranularity = 8;
constexpr uint32_t kMaxRefreshHz = 240;
constexpr uint32_t kMaxLines = 8192;     // the largest a CVT 3-byte code names ((0xFFF + 1) x 2)
constexpr uint32_t kMaxWidth = 16384;
constexpr uint64_t kMicrosPerSecond = 1000000;

// CVT 1.2 standard blanking constants.
constexpr uint64_t kCvtMinVsyncBpUs = 550;
constexpr uint32_t kCvtMinVPorch = 3;
constexpr uint32_t kCvtMinVBackPorch = 6;
// CVT 1.2 reduced blanking constants.
constexpr uint64_t kCvtRbMinVBlankUs = 460;
constexpr uint32_t kCvtRbHBlank = 160, kCvtRbHSync = 32, kCvtRbHBackPorch = 80;
constexpr uint32_t kCvtRbVFrontPorch = 3;
// GTF 1.1 constants.
constexpr uint64_t kGtfMinVsyncBpUs = 550;
constexpr uint32_t kGtfMinPorch = 1, kGtfVSync = 3;

bool inputs_valid(uint32_t width, uint32_t height, uint32_t refresh_hz) {
  return width >= kCellGranularity && width <= kMaxWidth && height != 0 && height <= kMaxLines && refresh_hz != 0 &&
         refresh_hz <= kMaxRefreshHz;
}

// The timing with every value checked against the 16-bit fields and the CRTC's ordering rules.
bool store(uint64_t clock_khz, uint64_t h, uint64_t hss, uint64_t hse, uint64_t ht, uint64_t v, uint64_t vss, uint64_t vse, uint64_t vt,
           bool nhsync, bool nvsync, DisplayTiming* out) {
  if (ht > 0xFFFF || vt > 0xFFFF || clock_khz == 0 || clock_khz > 0xFFFFFFFFu) [[unlikely]] return false;
  DisplayTiming t;
  t.clock_khz = static_cast<uint32_t>(clock_khz);
  t.hdisplay = static_cast<uint16_t>(h), t.hsync_start = static_cast<uint16_t>(hss), t.hsync_end = static_cast<uint16_t>(hse);
  t.htotal = static_cast<uint16_t>(ht);
  t.vdisplay = static_cast<uint16_t>(v), t.vsync_start = static_cast<uint16_t>(vss), t.vsync_end = static_cast<uint16_t>(vse);
  t.vtotal = static_cast<uint16_t>(vt);
  t.nhsync = nhsync, t.nvsync = nvsync;
  if (!t.sane()) [[unlikely]] return false;
  *out = t;
  return true;
}

bool cvt_standard(uint32_t width, uint32_t height, uint32_t rate, uint32_t vsync, DisplayTiming* out) {
  // H_PERIOD_EST = (1 / rate - 550 us) / (lines + 3) = N / D microseconds.
  const uint64_t n = kMicrosPerSecond - kCvtMinVsyncBpUs * rate;
  const uint64_t d = uint64_t{rate} * (height + kCvtMinVPorch);
  // V_SYNC_BP = ROUNDDOWN(550 / H_PERIOD_EST) + 1, at least the sync plus the 6-line back porch.
  uint64_t vsync_bp = kCvtMinVsyncBpUs * d / n + 1;
  vsync_bp = vsync_bp < vsync + kCvtMinVBackPorch ? vsync + kCvtMinVBackPorch : vsync_bp;
  const uint64_t vtotal = height + vsync_bp + kCvtMinVPorch;
  // IDEAL_DUTY_CYCLE = 30 - 300 x H_PERIOD_EST / 1000 = (300 D - 3 N) / (10 D) percent; below 20 % the blank is 20 / 80 of the width.
  // H_BLANK = ROUNDDOWN(width x duty / (100 - duty) / 16) x 16.
  uint64_t hblank;
  if (100 * d < 3 * n) {
    hblank = width / (4 * 2 * kCellGranularity) * (2 * kCellGranularity);
  } else {
    const uint64_t num = uint64_t{width} * (300 * d - 3 * n);
    const uint64_t den = (700 * d + 3 * n) * (2 * kCellGranularity);
    hblank = num / den * (2 * kCellGranularity);
  }
  const uint64_t htotal = width + hblank;
  // ACT_PIXEL_FREQ = 0.25 MHz x ROUNDDOWN(htotal / H_PERIOD_EST / 0.25 MHz) = 250 kHz x ROUNDDOWN(4 x htotal x D / N).
  const uint64_t clock_khz = htotal * d * 4 / n * 250;
  // H_SYNC = ROUNDDOWN(8 % x htotal / 8) x 8; the back porch is half the blank.
  const uint64_t hsync = htotal / 100 * kCellGranularity;
  const uint64_t hsync_end = htotal - hblank / 2;
  return store(clock_khz, width, hsync_end - hsync, hsync_end, htotal, height, height + kCvtMinVPorch, height + kCvtMinVPorch + vsync,
               vtotal, true, false, out);
}

bool cvt_reduced(uint32_t width, uint32_t height, uint32_t rate, uint32_t vsync, DisplayTiming* out) {
  // H_PERIOD_EST = (1 / rate - 460 us) / lines = N / D microseconds; VBI_LINES = ROUNDDOWN(460 / H_PERIOD_EST) + 1, at least the front
  // porch, the sync and the 6-line back porch.
  const uint64_t n = kMicrosPerSecond - kCvtRbMinVBlankUs * rate;
  const uint64_t d = uint64_t{rate} * height;
  uint64_t vbi = kCvtRbMinVBlankUs * d / n + 1;
  const uint64_t min_vbi = kCvtRbVFrontPorch + vsync + kCvtMinVBackPorch;
  vbi = vbi < min_vbi ? min_vbi : vbi;
  const uint64_t vtotal = height + vbi;
  const uint64_t htotal = width + kCvtRbHBlank;
  // ACT_PIXEL_FREQ = 0.25 MHz x ROUNDDOWN(rate x vtotal x htotal / 1e6 / 0.25).
  const uint64_t clock_khz = uint64_t{rate} * vtotal * htotal / 250000 * 250;
  const uint64_t hsync_end = htotal - kCvtRbHBackPorch;
  return store(clock_khz, width, hsync_end - kCvtRbHSync, hsync_end, htotal, height, height + kCvtRbVFrontPorch,
               height + kCvtRbVFrontPorch + vsync, vtotal, false, true, out);
}

// GTF's total lines: lines + ROUND(550 / H_PERIOD_EST) + 1, with H_PERIOD_EST = (1 / rate - 550 us) / (lines + 1). 0 when the sync and
// back porch would be shorter than the 3-line sync.
uint64_t gtf_vtotal(uint32_t height, uint32_t rate) {
  const uint64_t n = kMicrosPerSecond - kGtfMinVsyncBpUs * rate;
  const uint64_t d = uint64_t{rate} * (height + kGtfMinPorch);
  const uint64_t vsync_bp = (2 * kGtfMinVsyncBpUs * d + n) / (2 * n);
  if (vsync_bp <= kGtfVSync) [[unlikely]] return 0;
  return height + vsync_bp + kGtfMinPorch;
}

}  // namespace

uint32_t cvt_vsync_lines(CvtAspect aspect) {
  constexpr uint8_t kLines[] = {4, 5, 6, 7, 7, 10};
  const uint32_t i = static_cast<uint32_t>(aspect);
  return i < sizeof(kLines) ? kLines[i] : 10;
}

bool cvt_timing(uint32_t width, uint32_t height, uint32_t refresh_hz, CvtAspect aspect, CvtBlanking blanking, DisplayTiming* out) {
  if (!inputs_valid(width, height, refresh_hz)) [[unlikely]] return false;
  const uint32_t w = width / kCellGranularity * kCellGranularity;
  const uint32_t vsync = cvt_vsync_lines(aspect);
  return blanking == CvtBlanking::Reduced ? cvt_reduced(w, height, refresh_hz, vsync, out)
                                          : cvt_standard(w, height, refresh_hz, vsync, out);
}

uint32_t gtf_line_rate_hz(uint32_t height, uint32_t refresh_hz) {
  if (!inputs_valid(kCellGranularity, height, refresh_hz)) [[unlikely]] return 0;
  return static_cast<uint32_t>(gtf_vtotal(height, refresh_hz) * refresh_hz);
}

bool gtf_timing(uint32_t width, uint32_t height, uint32_t refresh_hz, const GtfParameters& curve, DisplayTiming* out) {
  if (!inputs_valid(width, height, refresh_hz)) [[unlikely]] return false;
  const uint64_t w = (width + kCellGranularity / 2) / kCellGranularity * kCellGranularity;
  const uint64_t vtotal = gtf_vtotal(height, refresh_hz);
  if (vtotal == 0) [[unlikely]] return false;
  // The line period after the rate correction is exactly 1e6 / (rate x vtotal) us, so with R = rate x vtotal (lines per second):
  // duty = C' - M' x 1000 / R, C' = ((C - J) x K / 256) + J, M' = K / 256 x M. With C and J given doubled:
  // duty = (A x R - 2000 x K x M) / (512 x R), A = (2C - 2J) x K + 256 x 2J.
  const int64_t r = static_cast<int64_t>(vtotal * refresh_hz);
  const int64_t a = (int64_t{curve.c_x2} - int64_t{curve.j_x2}) * curve.k + 256 * int64_t{curve.j_x2};
  const int64_t km = 2000 * int64_t{curve.k} * curve.m;
  const int64_t duty_num = a * r - km;              // duty x 512 R
  const int64_t rest_num = 51200 * r - duty_num;    // (100 - duty) x 512 R
  if (duty_num <= 0 || rest_num <= 0) [[unlikely]] return false;
  // H_BLANK = ROUND(width x duty / (100 - duty) / 16) x 16.
  const int64_t num = static_cast<int64_t>(w) * duty_num;
  const int64_t den = rest_num * (2 * kCellGranularity);
  const uint64_t hblank = static_cast<uint64_t>((2 * num + den) / (2 * den)) * (2 * kCellGranularity);
  const uint64_t htotal = w + hblank;
  // PIXEL_FREQ = htotal / H_PERIOD = htotal x R Hz, to the nearest kHz. H_SYNC = ROUND(8 % x htotal / 8) x 8, ending at the blank's
  // middle.
  const uint64_t clock_khz = (htotal * static_cast<uint64_t>(r) + 500) / 1000;
  const uint64_t hsync = (htotal + 50) / 100 * kCellGranularity;
  const uint64_t hsync_end = w + hblank / 2;
  if (hsync >= hsync_end) [[unlikely]] return false;
  return store(clock_khz, w, hsync_end - hsync, hsync_end, htotal, height, height + kGtfMinPorch, height + kGtfMinPorch + kGtfVSync,
               vtotal, true, false, out);
}

}  // namespace hardware::amd_evergreen

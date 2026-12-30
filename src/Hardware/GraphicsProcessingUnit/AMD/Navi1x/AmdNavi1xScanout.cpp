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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xScanout.hpp"

namespace hardware::amd_navi1x {

namespace {

using amd_display::AmdDisplaySignal;
using P = dml::IpParam;

constexpr uint64_t kPsPerKhzCycle = 1'000'000'000;   // one cycle at 1 kHz in picoseconds

// The DCN 2.0 field widths (DisplayCore.RegistersDcn10Dcn20.md, HUBPREQ and HUBP of DCN 2.0).
constexpr uint32_t kBitsRefcycHBlankEnd = 13, kBitsDlgVBlankEnd = 15, kBitsMinDstYNextStart = 18, kBitsRefcycPerHtotal = 21;
constexpr uint32_t kBitsRefcycXAfterScaler = 13, kBitsDstYAfterScaler = 3, kBitsDstYPrefetch = 8, kBitsVratioPrefetch = 22;
constexpr uint32_t kBitsLineDelivery = 13, kBitsRefFreqToPixFreq = 21, kBitsQosWm = 14, kBitsMinTtuVblank = 24, kBitsReqDelivery = 23;

constexpr bool fits(uint64_t value, uint32_t bits) { return value < (uint64_t{1} << bits); }

uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1) / b; }

// Cycles of a clock as picoseconds.
uint64_t cycles_ps(uint64_t cycles, uint32_t khz) { return cycles * kPsPerKhzCycle / khz; }
// Picoseconds as pixels at the pixel clock, rounded up.
uint64_t ps_to_pixels(uint64_t ps, uint32_t pixel_khz) { return ceil_div(ps * pixel_khz, kPsPerKhzCycle); }

// The IP parameter (x 1000) as a whole number of cycles or units.
uint64_t ip_units(const DisplayBoundingBox& box, P p) {
  const int64_t v = box.ip_value(p);
  return v <= 0 ? 0 : static_cast<uint64_t>(v) / 1000;
}

// log2 of a power of two (0 for anything else below 2).
uint32_t log2_floor(uint64_t v) { return v < 2 ? 0 : 63u - static_cast<uint32_t>(__builtin_clzll(v)); }

}  // namespace

const char* scanout_status_name(ScanoutStatus status) {
  switch (status) {
    case ScanoutStatus::kOk: return "ok";
    case ScanoutStatus::kBadMode: return "bad mode";
    case ScanoutStatus::kBadClocks: return "bad clocks";
    case ScanoutStatus::kClockRatio: return "reference/pixel ratio of 4 or more";
    case ScanoutStatus::kTiming: return "timing refused";
    case ScanoutStatus::kNoPrefetchTime: return "no prefetch time";
    case ScanoutStatus::kSyncWindow: return "global sync does not fit";
    case ScanoutStatus::kField: return "value wider than its field";
  }
  return "unknown";
}

bool scanout_timing(const CrtcMode& mode, AmdDisplaySignal signal, amd_display::AmdDisplayTiming* out) {
  if (mode.interlaced || mode.double_scan || mode.pixel_clock_khz == 0) [[unlikely]] return false;
  if (mode.h_display == 0 || mode.v_display == 0 || mode.h_display > kScanoutMaxWidth || mode.v_display > kScanoutMaxHeight) [[unlikely]] {
    return false;
  }
  const bool h_ok = mode.h_display <= mode.h_sync_start && mode.h_sync_start < mode.h_sync_end && mode.h_sync_end <= mode.h_total;
  const bool v_ok = mode.v_display <= mode.v_sync_start && mode.v_sync_start < mode.v_sync_end && mode.v_sync_end <= mode.v_total;
  if (!h_ok || !v_ok) [[unlikely]] return false;
  amd_display::AmdDisplayTiming t;
  t.h_total = mode.h_total;
  t.h_active = mode.h_display;
  t.h_front_porch = uint32_t{mode.h_sync_start} - mode.h_display;
  t.h_sync_width = uint32_t{mode.h_sync_end} - mode.h_sync_start;
  t.v_total = mode.v_total;
  t.v_active = mode.v_display;
  t.v_front_porch = uint32_t{mode.v_sync_start} - mode.v_display;
  t.v_sync_width = uint32_t{mode.v_sync_end} - mode.v_sync_start;
  t.h_sync_negative = mode.h_sync_negative;
  t.v_sync_negative = mode.v_sync_negative;
  t.signal = signal;
  *out = t;
  return true;
}

uint32_t scanout_refresh_millihz(const CrtcMode& mode) {
  const uint64_t frame = uint64_t{mode.h_total} * mode.v_total;
  if (frame == 0) return 0;
  return static_cast<uint32_t>((uint64_t{mode.pixel_clock_khz} * 1'000'000 + frame / 2) / frame);
}

ScanoutStatus scanout_plan(amd_display::AmdDisplayVersion version, const DisplayBoundingBox& box, const CrtcMode& mode,
                           AmdDisplaySignal signal, const ScanoutClocks& clocks, ScanoutPlan* out) {
  *out = ScanoutPlan{};
  ScanoutPlan plan;
  if (!scanout_timing(mode, signal, &plan.timing)) [[unlikely]] return ScanoutStatus::kBadMode;
  const amd_display::AmdDisplayTiming& t = plan.timing;
  const uint32_t pix = clocks.pixel_khz, ref = clocks.refclk_khz;
  if (pix == 0 || ref == 0 || clocks.dispclk_khz < pix || clocks.dppclk_khz < pix || clocks.dcfclk_deep_sleep_khz == 0) [[unlikely]] {
    return ScanoutStatus::kBadClocks;
  }
  // REF_FREQ_TO_PIX_FREQ is a 2.19 number below 4.0.
  if (uint64_t{ref} >= uint64_t{pix} * 4) [[unlikely]] return ScanoutStatus::kClockRatio;
  plan.pitch = scanout_pitch(t.h_active);

  // Global sync: VSTARTUP as early as the blank allows (the line after the active area plus one), VUPDATE a quarter line in, its width
  // and VREADY from the DCFCLK deep-sleep, DPPCLK, DISPCLK and the tile repeaters.
  const uint32_t v_blank = t.v_total - t.v_active;
  if (v_blank < 2) [[unlikely]] return ScanoutStatus::kNoPrefetchTime;
  const uint32_t vstartup = v_blank - 1;
  const uint64_t repeaters = ip_units(box, P::kMaxInterDcnTileRepeaters);
  const uint64_t repeater_ps = repeaters * (cycles_ps(2, clocks.dppclk_khz) + cycles_ps(3, clocks.dispclk_khz));
  const uint64_t update_ps = cycles_ps(14, clocks.dcfclk_deep_sleep_khz) + cycles_ps(12, clocks.dppclk_khz) + repeater_ps;
  const uint64_t ready_a = cycles_ps(150, clocks.dppclk_khz);
  const uint64_t ready_b = repeater_ps + cycles_ps(20, clocks.dcfclk_deep_sleep_khz) + cycles_ps(10, clocks.dppclk_khz);
  const uint64_t update_offset = ceil_div(t.h_total, 4);
  const uint64_t update_width = ps_to_pixels(update_ps, pix);
  const uint64_t ready_offset = ps_to_pixels(ready_a > ready_b ? ready_a : ready_b, pix);
  if (update_offset + update_width + ready_offset >= uint64_t{vstartup} * t.h_total) [[unlikely]] return ScanoutStatus::kSyncWindow;
  plan.sync.vstartup_start = vstartup;
  plan.sync.vupdate_offset = static_cast<uint32_t>(update_offset);
  plan.sync.vupdate_width = static_cast<uint32_t>(update_width);
  plan.sync.vready_offset = static_cast<uint32_t>(ready_offset);

  amd_display::AmdDisplayOtgTimingValues otg;
  if (amd_display::amd_display_otg_timing_values(version, t, plan.sync, &otg) != amd_display::AmdDisplayStatus::Ok) [[unlikely]] {
    return ScanoutStatus::kTiming;
  }

  amd_display::AmdDisplayDlgTtu& d = plan.dlg;
  // DLG: the blank positions in reference cycles and lines.
  d.ref_freq_to_pix_freq = static_cast<uint32_t>((uint64_t{ref} << 19) / pix);
  d.refcyc_per_htotal = static_cast<uint32_t>((uint64_t{ref} * t.h_total << 8) / pix);
  d.refcyc_h_blank_end = static_cast<uint32_t>(uint64_t{otg.h_blank_end} * ref / pix);
  d.dlg_v_blank_end = otg.v_blank_end;
  d.min_dst_y_next_start = otg.v_blank_start << 2;

  // The pipeline delay after the scaler: the DPP cycles (subtotal, the line-buffer-only scaler bypass, the format converter) and the
  // DISPCLK cycles, in pixels; whole lines in DST_Y_AFTER_SCALER, the rest in reference cycles.
  const uint64_t dpp_cycles = ip_units(box, P::kDppclkDelaySubtotal) + ip_units(box, P::kDppclkDelaySclLbOnly) +
                              ip_units(box, P::kDppclkDelayCnvcFormatter);
  const uint64_t disp_cycles = ip_units(box, P::kDispclkDelaySubtotal);
  const uint64_t delay_pixels = ps_to_pixels(cycles_ps(dpp_cycles, clocks.dppclk_khz) + cycles_ps(disp_cycles, clocks.dispclk_khz), pix);
  const uint64_t y_after = delay_pixels / t.h_total;
  const uint64_t x_after = delay_pixels % t.h_total;
  d.dst_y_after_scaler = static_cast<uint32_t>(y_after);
  d.refcyc_x_after_scaler = static_cast<uint32_t>(x_after * ref / pix);

  // Prefetch: the lines from VSTARTUP to the active area less the pipeline delay and one line of margin, in quarter lines (at most
  // 63.75); the two source lines arrive at one source line per destination line or faster, so VRATIO_PREFETCH is 1.0.
  if (uint64_t{vstartup} < y_after + 1 + kScanoutPrefetchLines) [[unlikely]] return ScanoutStatus::kNoPrefetchTime;
  const uint64_t prefetch_quarters = (uint64_t{vstartup} - y_after - 1) * 4;
  d.dst_y_prefetch = static_cast<uint32_t>(prefetch_quarters > 255 ? 255 : prefetch_quarters);
  d.vratio_prefetch = 1u << 19;

  // Delivery: one pixel per pixel clock (no scaling); a 256-byte request carries kScanoutPitchAlignPixels pixels.
  const uint64_t line_delivery = uint64_t{t.h_active} * ref / pix;
  d.refcyc_per_line_delivery_l = static_cast<uint32_t>(line_delivery);
  d.refcyc_per_line_delivery_pre_l = static_cast<uint32_t>(line_delivery);
  const uint64_t req_delivery = (uint64_t{kScanoutPitchAlignPixels} * ref << 10) / pix;
  d.surface[0].refcyc_per_req_delivery = static_cast<uint32_t>(req_delivery);
  d.surface[0].refcyc_per_req_delivery_pre = static_cast<uint32_t>(req_delivery);
  d.surface[0].qos_level_fixed = 8;
  d.cursor[0].qos_level_fixed = 8;
  d.dst_y_delta_drq_limit = 0x7FFF;   // off

  // TTU: urgency from four lines before the deadline; the vertical-blank prefetch due by the end of the blank.
  const uint64_t high_wm = (uint64_t{t.h_total} * 4 * ref) / pix;
  const uint64_t min_ttu = uint64_t{v_blank} * t.h_total * ref / pix;
  d.qos_level_low_wm = 0;
  d.qos_level_high_wm = static_cast<uint32_t>(high_wm);
  d.min_ttu_vblank = static_cast<uint32_t>(fits(min_ttu, kBitsMinTtuVblank) ? min_ttu : (uint64_t{1} << kBitsMinTtuVblank) - 1);
  d.qos_level_flip = 14;

  // Request sizes: the chip's pixel and meta chunks (the code is log2 of the size in bytes less 10), a linear surface's one-line swath.
  const uint64_t pixel_chunk = ip_units(box, P::kPixelChunkSizeKbytes), meta_chunk = ip_units(box, P::kMetaChunkSizeKbytes);
  if (pixel_chunk == 0 || meta_chunk == 0) [[unlikely]] return ScanoutStatus::kField;
  d.luma.swath_height = 0;
  d.luma.chunk_size = log2_floor(pixel_chunk * 1024) - 10;
  d.luma.meta_chunk_size = log2_floor(meta_chunk * 1024) - 10;

  const bool ok = fits(d.refcyc_h_blank_end, kBitsRefcycHBlankEnd) && fits(d.dlg_v_blank_end, kBitsDlgVBlankEnd) &&
                  fits(d.min_dst_y_next_start, kBitsMinDstYNextStart) && fits(d.refcyc_per_htotal, kBitsRefcycPerHtotal) &&
                  fits(d.refcyc_x_after_scaler, kBitsRefcycXAfterScaler) && fits(y_after, kBitsDstYAfterScaler) &&
                  fits(d.dst_y_prefetch, kBitsDstYPrefetch) && fits(d.vratio_prefetch, kBitsVratioPrefetch) &&
                  fits(line_delivery, kBitsLineDelivery) && fits(d.ref_freq_to_pix_freq, kBitsRefFreqToPixFreq) &&
                  fits(high_wm, kBitsQosWm) && fits(req_delivery, kBitsReqDelivery);
  if (!ok) [[unlikely]] return ScanoutStatus::kField;
  *out = plan;
  return ScanoutStatus::kOk;
}

}  // namespace hardware::amd_navi1x

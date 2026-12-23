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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPerf.hpp"

namespace hardware::qcom_display {

namespace {
// a * b, false on overflow.
[[nodiscard]] bool mul(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }
[[nodiscard]] bool add(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_add_overflow(a, b, out); }
// value * numerator / denominator for a ratio >= 1 that 15.1 applies as max(1, src_h / dst_h).
[[nodiscard]] bool scale_by_ratio(uint64_t value, uint32_t src_h, uint32_t dst_h, uint64_t* out) {
  if (src_h <= dst_h) {
    *out = value;
    return true;
  }
  uint64_t product;
  if (!mul(value, src_h, &product)) [[unlikely]] return false;
  *out = product / dst_h;
  return true;
}
}  // namespace

uint32_t prefill_lines_divisor(const PerfMode& mode, uint32_t min_prefill_lines) {
  const uint64_t sync_back = uint64_t{mode.vbp} + mode.vpw;
  const uint64_t blank = sync_back + mode.vfp;
  if (sync_back > min_prefill_lines) return static_cast<uint32_t>(sync_back > 0xffffffffu ? 0xffffffffu : sync_back);
  if (blank < min_prefill_lines) return static_cast<uint32_t>(blank);
  return min_prefill_lines;
}

PerfError compute_crtc_perf(const Catalog& catalog, const PerfMode& mode, ArrayView<const PerfFetch> fetches, bool real_time, CrtcPerf* out) {
  *out = CrtcPerf{0, 0, real_time};
  if (mode.hdisplay == 0 || mode.vtotal == 0 || mode.refresh_hz == 0) [[unlikely]] return PerfError::BadArgument;
  const PerfConfig& perf = *catalog.perf;
  const uint32_t divisor = prefill_lines_divisor(mode, perf.min_prefill_lines);
  uint64_t line_rate;   // vtotal * refresh: lines per second
  if (!mul(mode.vtotal, mode.refresh_hz, &line_rate)) [[unlikely]] return PerfError::Overflow;

  uint64_t max_plane_clk = 0, bw_sum = 0;
  for (const PerfFetch& fetch : fetches) {
    if (fetch.format == nullptr || fetch.src_w == 0 || fetch.src_h == 0 || fetch.dst_w == 0 || fetch.dst_h == 0) [[unlikely]]
      return PerfError::BadArgument;
    uint64_t clk, bw, prefill;
    // plane_clk = dst_w * vtotal * refresh * max(1, src_h / dst_h)
    if (!mul(fetch.dst_w, line_rate, &clk) || !scale_by_ratio(clk, fetch.src_h, fetch.dst_h, &clk)) [[unlikely]] return PerfError::Overflow;
    // plane_bw = src_w * vtotal * refresh * bytes_per_pixel * max(1, src_h / dst_h)
    if (!mul(fetch.src_w, line_rate, &bw) || !mul(bw, fetch.format->bytes_per_pixel, &bw) || !scale_by_ratio(bw, fetch.src_h, fetch.dst_h, &bw))
      [[unlikely]] return PerfError::Overflow;
    // prefill = plane_bw * min_prefill_lines / L; a mode without blanking cannot prefill and fetches at the plane rate.
    prefill = 0;
    if (divisor != 0) {
      if (!mul(bw, perf.min_prefill_lines, &prefill)) [[unlikely]] return PerfError::Overflow;
      prefill /= divisor;
    }
    const uint64_t fetch_bw = bw > prefill ? bw : prefill;
    if (!add(bw_sum, fetch_bw, &bw_sum)) [[unlikely]] return PerfError::Overflow;
    max_plane_clk = clk > max_plane_clk ? clk : max_plane_clk;
  }
  uint64_t mode_clk;
  if (!mul(line_rate, mode.hdisplay, &mode_clk)) [[unlikely]] return PerfError::Overflow;
  uint64_t core_clk = mode_clk > max_plane_clk ? mode_clk : max_plane_clk;
  uint64_t crtc_bw;
  if (!mul(core_clk, perf.clk_inefficiency_factor, &core_clk) || !mul(bw_sum, perf.bw_inefficiency_factor, &crtc_bw)) [[unlikely]]
    return PerfError::Overflow;
  out->core_clk_hz = core_clk / 100;
  out->bw_bytes_per_s = crtc_bw / 100;
  return PerfError::None;
}

PerfError compute_vote(const Catalog& catalog, ArrayView<const CrtcPerf> crtcs, uint64_t max_core_clk_hz, uint32_t paths, PerfVote* out) {
  *out = PerfVote{0, 0, 0, false};
  if (paths == 0 || max_core_clk_hz == 0) [[unlikely]] return PerfError::BadArgument;
  const PerfConfig& perf = *catalog.perf;
  uint64_t real_time_kbps = 0, total_bw = 0, clk = 0;
  for (const CrtcPerf& crtc : crtcs) {
    if (crtc.real_time && !add(real_time_kbps, crtc.bw_bytes_per_s / 1000, &real_time_kbps)) [[unlikely]] return PerfError::Overflow;
    if (!add(total_bw, crtc.bw_bytes_per_s, &total_bw)) [[unlikely]] return PerfError::Overflow;
    clk = crtc.core_clk_hz > clk ? crtc.core_clk_hz : clk;
  }
  if (real_time_kbps > perf.max_bw_high) [[unlikely]] return PerfError::BandwidthExceeded;
  out->clock_capped = clk > max_core_clk_hz;
  out->core_clk_hz = out->clock_capped ? max_core_clk_hz : clk;
  out->avg_kbps_per_path = total_bw / 1000 / paths;
  out->peak_kbps = perf.min_dram_ib;
  return PerfError::None;
}

}  // namespace hardware::qcom_display

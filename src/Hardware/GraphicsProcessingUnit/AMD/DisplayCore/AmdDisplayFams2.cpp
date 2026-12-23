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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFams2.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using Method = AmdFams2Method;
using Gen = AmdFams2Generation;

constexpr uint64_t kPsPerSecondPerKhz = 1'000'000'000;
constexpr uint32_t kCommandPayload = 60;           // dmub_rb_cmd_fams2: 64 bytes
constexpr uint32_t kIbCommandPayload = 10;         // dmub_rb_cmd_ib: 14 bytes
constexpr uint32_t kGlobalBytes = 28;              // dmub_cmd_fams2_global_config
constexpr uint32_t kStreamV1Bytes = 520;           // dmub_fams2_stream_static_state_v1
constexpr uint32_t kBaseBytes = 48;                // dmub_fams2_cmd_stream_static_base_state
constexpr uint64_t kSvpCopyAlign = 256u * 1024u;
constexpr uint64_t kAddressLimit = 1ull << 48;

AmdDmlPs us_ps(uint32_t us) { return AmdDmlPs(us) * kAmdDmlPsPerUs; }
AmdDmlPs lines_ps(int64_t lines, AmdDmlPs line_time) { return lines * line_time; }
uint32_t clamp_lines(int64_t lines) { return lines < 0 ? 0 : lines > 0xFFFF'FFFF ? 0xFFFF'FFFFu : uint32_t(lines); }

// The window's times from its (signed) start and end.
void finish(const AmdFams2StreamBase& base, int64_t start, int64_t end, AmdFams2Window* w) {
  w->start = clamp_lines(start);
  w->end = clamp_lines(end);
  w->allow_time = lines_ps(end - start, base.line_time);
  w->period = base.frame_time;
  w->disallow_time = w->allow_time >= w->period ? 0 : w->period - w->allow_time;
}

void put16(ByteView out, uint64_t offset, uint32_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
}
void put32(ByteView out, uint64_t offset, uint32_t value) {
  put16(out, offset, value & 0xFFFF);
  put16(out, offset + 2, value >> 16);
}

void write_global(ByteView out, const AmdFams2GlobalConfig& g) {
  put32(out, 0x00, g.max_allow_delay_us);
  put32(out, 0x04, g.lock_wait_time_us);
  put32(out, 0x08, g.num_streams);
  put32(out, 0x0C, g.features);
  put32(out, 0x10, g.recovery_timeout_us);
  put32(out, 0x14, g.hwfq_flip_programming_delay_us);
  put32(out, 0x18, g.max_allow_to_target_delta_us);
}

void write_base(ByteView out, const AmdFams2StreamConfig& s) {
  put32(out, 0x00, uint32_t(s.type));
  put32(out, 0x04, s.vline_time_ns);
  put32(out, 0x08, 0);   // otg_vline_time_ticks: the DML path leaves it 0 (Dml.md 12)
  put16(out, 0x0C, s.htotal);
  put16(out, 0x0E, s.vtotal);
  put16(out, 0x10, s.vblank_start);
  put16(out, 0x12, s.vblank_end);
  put16(out, 0x14, s.max_vtotal);
  put16(out, 0x16, s.allow_start);
  put16(out, 0x18, s.allow_end);
  put16(out, 0x1A, s.drr_keepout);
  put16(out, 0x1C, s.scheduling_lines);
  put16(out, 0x1E, s.contention_lines);
  put16(out, 0x20, s.ack_lines);
  put16(out, 0x22, s.allow_to_target_lines);
  out[0x24] = uint8_t(uint32_t(s.is_drr) | uint32_t(s.clamp_vtotal_min) << 1 | uint32_t(s.min_ttu_vblank_usable) << 2 |
                      uint32_t(s.imm_restore_drr) << 3);
  out[0x25] = s.otg_inst;
  out[0x26] = s.pipe_mask;
  out[0x27] = s.num_planes;
  for (uint32_t i = 0; i < 6; ++i) out[0x28 + i] = s.plane_pipe_masks[i];
}

// The command form of the sub-state (dmub_fams2_cmd_*_stream_static_state). False for a type without one here.
bool write_sub_state(ByteView out, const AmdFams2StreamConfig& s) {
  switch (s.type) {
    case Method::VBlank:
    case Method::VActive:
      put16(out, 0x00, s.det_fill_delay_lines);
      put16(out, 0x02, s.programming_delay_lines);
      put32(out, 0x04, s.disallow_time_us);
      return true;
    case Method::Drr:
      put16(out, 0x00, s.nom_stretched_vtotal);
      put16(out, 0x02, s.programming_delay_lines);
      out[0x04] = s.only_stretch_if_required ? 1 : 0;
      return true;
    case Method::SubVp:
      put16(out, 0x00, s.vratio_numerator);
      put16(out, 0x02, s.vratio_denominator);
      put16(out, 0x04, s.phantom_vtotal);
      put16(out, 0x06, s.phantom_vactive);
      put16(out, 0x08, s.programming_delay_lines);
      put16(out, 0x0A, s.prefetch_to_mall_lines);
      out[0x0C] = uint8_t(uint32_t(s.multi_planar) | uint32_t(s.yuv420) << 1);
      out[0x0D] = s.phantom_otg_inst;
      out[0x0E] = s.phantom_pipe_mask;
      return true;
    case Method::None:
    case Method::Alternate:
      return false;
  }
  return false;
}

bool fits16(int64_t value) { return value >= 0 && value <= 0xFFFF; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------- 9.2

bool amd_fams2_stream_base(const AmdFams2Ip& ip, AmdFams2Generation generation, const AmdFams2Timing& t, uint32_t streams, AmdDmlPs blackout,
                           AmdFams2StreamBase* out) {
  if (t.h_total == 0 || t.v_total == 0 || t.pixel_clock_khz == 0 || streams == 0 || streams > kAmdFams2MaxStreams) [[unlikely]] return false;
  const bool dcn6 = generation == Gen::Dcn6;
  const uint32_t nominal = dcn6 ? t.vblank_nom + t.v_active : t.v_total;
  if (t.v_active > nominal) [[unlikely]] return false;
  AmdFams2StreamBase b;
  b.line_time = amd_dml_line_time(t.h_total, t.pixel_clock_khz);
  b.nominal_vtotal = nominal;
  // nominal v_total x h_total / pixel clock, without the rounding of the line time
  b.frame_time = AmdDmlPs(uint64_t(nominal) * t.h_total * kPsPerSecondPerKhz / t.pixel_clock_khz);
  b.vblank_start = t.v_blank_end + t.v_active;
  if (t.drr) {
    const uint64_t refresh = t.min_refresh_uhz != 0 ? t.min_refresh_uhz : kAmdFams2DefaultMinRefreshUhz;
    // pixel clock / (minimum refresh x h_total) x 10^9, with the clock in kHz and the refresh in uHz
    const uint64_t vtotal = uint64_t(t.pixel_clock_khz) * kPsPerSecondPerKhz / (refresh * t.h_total);
    b.max_vtotal = vtotal > 0xFFFF'FFFF ? 0xFFFF'FFFFu : uint32_t(vtotal);
  } else {
    b.max_vtotal = nominal;
  }
  const uint32_t largest = dcn6 ? (ip.drr_programming_delay_us > ip.allow_programming_delay_us ? ip.drr_programming_delay_us
                                                                                                  : ip.allow_programming_delay_us)
                                : [&ip] {
                                    uint32_t m = ip.subvp_programming_delay_us;
                                    m = ip.drr_programming_delay_us > m ? ip.drr_programming_delay_us : m;
                                    return ip.allow_programming_delay_us > m ? ip.allow_programming_delay_us : m;
                                  }();
  b.contention_delay = us_ps(ip.vertical_interrupt_ack_delay_us + largest) * (streams - 1);
  const uint32_t h = t.h_total, k = t.pixel_clock_khz;
  b.scheduling_lines = amd_dml_lines_ceil(us_ps(ip.scheduling_delay_us), h, k);
  b.ack_lines = amd_dml_lines_ceil(us_ps(ip.vertical_interrupt_ack_delay_us), h, k);
  b.contention_lines = amd_dml_lines_ceil(b.contention_delay, h, k);
  b.allow_to_target_lines =
      amd_dml_lines_ceil(us_ps(ip.vertical_interrupt_ack_delay_us + ip.allow_programming_delay_us) + b.contention_delay, h, k) + 1;
  b.min_allow_width_lines = amd_dml_lines_ceil(us_ps(ip.min_allow_width_us), h, k);
  b.blackout_lines = amd_dml_lines_ceil(blackout, h, k);
  b.max_allow_delay_lines = amd_dml_lines_floor(us_ps(ip.max_allow_delay_us), h, k);
  b.drr_programming_lines = amd_dml_lines_ceil(us_ps(ip.drr_programming_delay_us), h, k);
  *out = b;
  return true;
}

AmdFams2Window amd_fams2_vactive(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, const AmdFams2Timing& t, uint32_t streams) {
  AmdFams2Window w;
  w.method = Method::VActive;
  int64_t fill = 0;
  if (streams <= 1) {
    const int64_t width = base.min_allow_width_lines > 1 ? base.min_allow_width_lines : 1;
    fill = int64_t(t.v_active) - width - int64_t(base.blackout_lines);
    fill = fill < 0 ? 0 : fill;
  } else {
    fill = amd_dml_lines_floor(us_ps(ip.max_vactive_det_fill_delay_us), t.h_total, t.pixel_clock_khz);
  }
  w.det_fill_delay_lines = uint32_t(fill);
  if (fill > 0) finish(base, int64_t(t.v_blank_end) + fill, int64_t(base.vblank_start) - base.blackout_lines, &w);
  else finish(base, 0, 0, &w);
  return w;
}

AmdFams2Window amd_fams2_vblank(const AmdFams2StreamBase& base) {
  AmdFams2Window w;
  w.method = Method::VBlank;
  finish(base, base.vblank_start, int64_t(base.vblank_start) + 1, &w);
  return w;
}

AmdFams2Window amd_fams2_subvp(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, const AmdFams2Timing& t, uint32_t phantom_vstartup,
                               uint32_t min_phantom_vactive) {
  AmdFams2Window w;
  w.method = Method::SubVp;
  const uint32_t h = t.h_total, k = t.pixel_clock_khz;
  w.programming_delay_lines = amd_dml_lines_ceil(us_ps(ip.subvp_programming_delay_us), h, k);
  w.df_throttle_lines = amd_dml_lines_ceil(us_ps(ip.subvp_df_throttle_delay_us), h, k);
  w.prefetch_to_mall_lines = amd_dml_lines_ceil(us_ps(ip.subvp_prefetch_to_mall_delay_us), h, k);
  w.phantom_vactive = base.allow_to_target_lines + base.min_allow_width_lines + min_phantom_vactive;
  // phantom v_front = the DF throttle lines, which the total then counts once more (Dml.md 11 quirk 6)
  w.phantom_vtotal = phantom_vstartup + w.df_throttle_lines + 1 + w.df_throttle_lines + w.phantom_vactive;
  const int64_t start = int64_t(t.v_blank_end) + base.contention_lines + w.programming_delay_lines + w.phantom_vtotal + w.prefetch_to_mall_lines +
                        base.allow_to_target_lines;
  finish(base, start, int64_t(base.vblank_start) - base.blackout_lines, &w);
  return w;
}

AmdFams2Window amd_fams2_drr(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, uint32_t streams) {
  (void)ip;
  AmdFams2Window w;
  w.method = Method::Drr;
  w.programming_delay_lines = base.drr_programming_lines;
  w.stretched_vtotal = base.nominal_vtotal * (streams > 1 ? 2u : 1u) + base.allow_to_target_lines + base.min_allow_width_lines + base.blackout_lines;
  finish(base, int64_t(base.vblank_start) + base.allow_to_target_lines, int64_t(w.stretched_vtotal) - base.blackout_lines, &w);
  return w;
}

AmdFams2Window amd_fams2_dcn6_vactive(const AmdFams2Ip& ip, const AmdFams2StreamBase& base, const AmdFams2Timing& t, uint32_t streams,
                                      const AmdFams2Dcn6VActive& in) {
  AmdFams2Window w;
  w.method = Method::VActive;
  int64_t reserved = in.min_reserved_lines;
  if (in.hiding < in.watermark) {
    const int64_t needed = amd_dml_lines_ceil(in.blackout - in.hiding, t.h_total, t.pixel_clock_khz);
    reserved = needed > reserved ? needed : reserved;
  }
  int64_t fill = 0;
  if (streams <= 1) {
    const int64_t width = base.min_allow_width_lines > 1 ? base.min_allow_width_lines : 1;
    fill = int64_t(t.v_active) - width - (int64_t(base.blackout_lines) - reserved);
    fill = fill < 0 ? 0 : fill;
  } else {
    fill = amd_dml_lines_floor(us_ps(ip.max_vactive_det_fill_delay_us), t.h_total, t.pixel_clock_khz);
  }
  if (in.required_fill_delay_lines != 0 && fill > in.required_fill_delay_lines) fill = in.required_fill_delay_lines;
  int64_t limit = int64_t(base.max_allow_delay_lines) + reserved - int64_t(t.vblank_nom) - int64_t(base.blackout_lines);
  limit = limit < 0 ? 0 : limit;
  fill = fill > limit ? limit : fill;
  w.det_fill_delay_lines = uint32_t(fill);
  w.reserved_lines = uint32_t(reserved);
  finish(base, int64_t(t.v_blank_end) + fill, int64_t(base.vblank_start) - base.blackout_lines + reserved, &w);
  return w;
}

AmdFams2Window amd_fams2_alternate(const AmdFams2Ip& ip, const AmdFams2StreamBase& base) {
  AmdFams2Window w;
  w.method = Method::Alternate;
  // the line time is the base's; ceil(delay / line time)
  const auto lines = [&base](uint32_t us) {
    if (base.line_time <= 0) return 0u;
    const AmdDmlPs t = us_ps(us);
    return uint32_t((t + base.line_time - 1) / base.line_time);
  };
  w.programming_delay_lines = lines(ip.subvp_programming_delay_us);
  w.df_throttle_lines = lines(ip.subvp_df_throttle_delay_us);
  w.fw_delays = w.df_throttle_lines + w.programming_delay_lines + base.scheduling_lines + base.contention_lines;
  finish(base, 0, base.nominal_vtotal, &w);
  return w;
}

// ---------------------------------------------------------------------------------------------------------------- 9.3

bool amd_fams2_group(ArrayView<const AmdFams2Window> members, AmdDmlPs line_time, AmdFams2Group* out) {
  if (members.size() == 0) [[unlikely]] return false;
  int64_t start = 0, end = 0x7FFF'FFFF'FFFF'FFFF;
  AmdFams2Group g;
  g.hardware_only = true;
  for (const AmdFams2Window& m : members) {
    start = int64_t(m.start) > start ? int64_t(m.start) : start;
    end = int64_t(m.end) < end ? int64_t(m.end) : end;
    g.drr |= m.method == Method::Drr;
    g.hardware_only &= m.method == Method::VActive || m.method == Method::VBlank;
  }
  g.window_valid = end > start;
  g.allow_time = (end - start) * line_time;
  g.period = members[0].period;
  g.disallow_time = g.allow_time >= g.period ? 0 : g.period - g.allow_time;
  *out = g;
  return true;
}

bool amd_fams2_schedulable(ArrayView<const AmdFams2Group> groups, AmdDmlPs max_allow_delay) {
  const uint64_t n = groups.size();
  if (n == 0 || n > kAmdFams2MaxStreams) [[unlikely]] return false;
  AmdDmlPs disallow_sum = 0;
  for (const AmdFams2Group& g : groups) {
    if (!g.window_valid || g.allow_time <= 0 || g.disallow_time >= max_allow_delay) return false;
    disallow_sum += g.disallow_time;
  }
  if (n == 1) return true;
  // 2. by disallow time, largest first
  AmdFams2Group sorted[kAmdFams2MaxStreams];
  for (uint64_t i = 0; i < n; ++i) sorted[i] = groups[i];
  for (uint64_t i = 1; i < n; ++i)
    for (uint64_t j = i; j > 0 && sorted[j].disallow_time > sorted[j - 1].disallow_time; --j) {
      const AmdFams2Group swap = sorted[j];
      sorted[j] = sorted[j - 1];
      sorted[j - 1] = swap;
    }
  bool fits = true;
  for (uint64_t i = 0; i < n; ++i) {
    if (sorted[i].disallow_time == 0) continue;
    AmdDmlPs current = sorted[i].allow_time;
    for (uint64_t j = 0; j < n; ++j) {
      if (j == i || sorted[j].disallow_time == 0) continue;
      const AmdDmlPs halved = (current - sorted[j].disallow_time) / 2;
      current = sorted[j].allow_time < halved ? sorted[j].allow_time : halved;
    }
    fits &= current > 0;
  }
  if (fits && disallow_sum < max_allow_delay) return true;
  // 3. by period, largest first: each allow time covers the next period, which must not run DRR
  for (uint64_t i = 1; i < n; ++i)
    for (uint64_t j = i; j > 0 && sorted[j].period > sorted[j - 1].period; --j) {
      const AmdFams2Group swap = sorted[j];
      sorted[j] = sorted[j - 1];
      sorted[j - 1] = swap;
    }
  bool nested = true;
  for (uint64_t i = 0; i + 1 < n; ++i) nested &= sorted[i].allow_time >= sorted[i + 1].period && !sorted[i + 1].drr;
  if (nested && disallow_sum < max_allow_delay) return true;
  // 4. two free-running hardware-only groups drifting into alignment
  if (n != 2 || !sorted[0].hardware_only || !sorted[1].hardware_only) return false;
  const AmdFams2Group& large = sorted[0];
  const AmdFams2Group& small = sorted[1];
  if (small.period <= 0) [[unlikely]] return false;
  const AmdDmlPs shift_per_period = large.period % small.period;   // smaller period x fractional part of the ratio
  const AmdDmlPs larger_disallow = large.disallow_time > small.disallow_time ? large.disallow_time : small.disallow_time;
  const AmdDmlPs smaller_allow = large.allow_time < small.allow_time ? large.allow_time : small.allow_time;
  if (shift_per_period <= 0 || shift_per_period >= large.allow_time + small.allow_time) return false;
  const AmdDmlPs max_shift = larger_disallow - smaller_allow;
  // max shift / shift per period x larger period (a negative shift is already aligned)
  const AmdDmlPs delay = amd_dml_scale(max_shift, uint64_t(large.period), uint64_t(shift_per_period));
  return delay < max_allow_delay;
}

uint32_t amd_fams2_alt_chan_fw_delay_us(const AmdFams2Ip& ip, uint32_t otgs) {
  const uint32_t per_otg = ip.vertical_interrupt_ack_delay_us + ip.drr_programming_delay_us > ip.allow_programming_delay_us
                               ? ip.drr_programming_delay_us
                               : ip.allow_programming_delay_us;
  return ip.scheduling_delay_us + ip.subvp_programming_delay_us + ip.subvp_df_throttle_delay_us + per_otg * (otgs > 0 ? otgs - 1 : 0);
}

bool amd_fams2_min_ttu_vblank_usable(ArrayView<const AmdDmlPs> min_ttu_vblank, AmdDmlPs dram_watermark) {
  bool usable = true;
  for (const AmdDmlPs value : min_ttu_vblank) usable &= value > dram_watermark;
  return usable;
}

// ---------------------------------------------------------------------------------------------------------------- 9.4

AmdDisplayStatus amd_fams2_stream_config(AmdFams2Generation generation, const AmdFams2StreamBase& base, const AmdFams2Window& window,
                                         const AmdFams2Timing& t, uint32_t streams, const AmdFams2PlaneFlags& plane, const AmdFams2Pipes& pipes,
                                         bool min_ttu_vblank_usable, AmdFams2StreamConfig* out) {
  if (window.method == Method::None) [[unlikely]] return S::BadArgument;
  if (window.method == Method::Alternate && pipes.alternate == nullptr) [[unlikely]] return S::BadArgument;
  const uint32_t allow_to_target = window.method == Method::Alternate ? amd_fams2_alternate_allow_to_target(*pipes.alternate)
                                                                      : base.allow_to_target_lines;
  const int64_t vblank_start = int64_t(base.nominal_vtotal) - t.v_front_porch;
  const int64_t vblank_end = vblank_start - t.v_active;
  const int64_t keepout = vblank_start - base.drr_programming_lines;
  const int64_t sixteen[] = {t.h_total, base.nominal_vtotal, vblank_start, vblank_end, base.max_vtotal, window.start, window.end, keepout,
                             base.scheduling_lines, base.contention_lines, base.ack_lines, allow_to_target, window.fw_delays,
                             window.det_fill_delay_lines, window.programming_delay_lines, window.stretched_vtotal, window.phantom_vtotal,
                             window.phantom_vactive, window.prefetch_to_mall_lines, plane.v_ratio_milli};
  for (const int64_t value : sixteen)
    if (!fits16(value)) [[unlikely]] return S::BadArgument;
  AmdFams2StreamConfig s;
  s.type = window.method;
  s.vline_time_ns = base.line_time <= 0 ? 0 : uint32_t(base.line_time / kAmdDmlPsPerNs);
  s.htotal = uint16_t(t.h_total);
  s.vtotal = uint16_t(base.nominal_vtotal);
  s.vblank_start = uint16_t(vblank_start);
  s.vblank_end = uint16_t(vblank_end);
  s.max_vtotal = uint16_t(base.max_vtotal);
  s.allow_start = uint16_t(window.start);
  s.allow_end = uint16_t(window.end);
  s.drr_keepout = uint16_t(keepout);
  s.scheduling_lines = uint16_t(base.scheduling_lines);
  s.contention_lines = uint16_t(base.contention_lines);
  s.ack_lines = uint16_t(base.ack_lines);
  s.allow_to_target_lines = uint16_t(allow_to_target);
  s.is_drr = t.drr;
  s.clamp_vtotal_min = window.method != Method::Drr || streams == 1;
  s.min_ttu_vblank_usable = min_ttu_vblank_usable;
  s.imm_restore_drr = pipes.imm_restore_drr;
  s.otg_inst = pipes.otg_inst;
  s.pipe_mask = pipes.pipe_mask;
  s.num_planes = pipes.num_planes;
  for (uint32_t i = 0; i < 6; ++i) s.plane_pipe_masks[i] = pipes.plane_pipe_masks[i];
  const bool dcn6 = generation == Gen::Dcn6;
  switch (window.method) {
    case Method::VActive:
      s.det_fill_delay_lines = uint16_t(window.det_fill_delay_lines);
      s.disallow_time_us = dcn6 ? uint32_t(window.disallow_time / kAmdDmlPsPerUs) : 0;
      break;
    case Method::VBlank:
      s.disallow_time_us = dcn6 ? uint32_t(window.disallow_time / kAmdDmlPsPerUs) : 0;
      break;
    case Method::Drr:
      s.programming_delay_lines = uint16_t(window.programming_delay_lines);
      s.nom_stretched_vtotal = uint16_t(window.stretched_vtotal);
      s.only_stretch_if_required = true;
      break;
    case Method::SubVp:
      s.vratio_numerator = uint16_t(plane.v_ratio_milli);
      s.vratio_denominator = uint16_t(kAmdDmlUnity);
      s.programming_delay_lines = uint16_t(window.programming_delay_lines);
      s.prefetch_to_mall_lines = uint16_t(window.prefetch_to_mall_lines);
      s.phantom_vtotal = uint16_t(window.phantom_vtotal);
      s.phantom_vactive = uint16_t(window.phantom_vactive);
      s.multi_planar = plane.multi_planar;
      s.yuv420 = plane.yuv420;
      s.phantom_otg_inst = pipes.phantom_otg_inst;
      s.phantom_pipe_mask = pipes.phantom_pipe_mask;
      break;
    case Method::Alternate:
      s.programming_delay_lines = uint16_t(window.programming_delay_lines);
      s.fw_delays = uint16_t(window.fw_delays);
      s.alternate = pipes.alternate;
      break;
    case Method::None:
      break;
  }
  *out = s;
  return S::Ok;
}

AmdFams2GlobalConfig amd_fams2_global_config(const AmdFams2Ip& ip, AmdFams2Generation generation, const AmdFams2GlobalChoices& c) {
  const bool dcn6 = generation == Gen::Dcn6;
  AmdFams2GlobalConfig g;
  g.num_streams = c.num_streams;
  uint32_t features = c.fams2_required ? kFams2FeatureEnable : 0;
  features |= c.ppt_check ? kFams2FeaturePptCheck : 0;
  features |= c.debug ? kFams2FeatureDebug : 0;
  features |= c.offload_flip ? kFams2FeatureOffloadFlip : 0;
  features |= c.visual_confirm ? kFams2FeatureVisualConfirm : 0;
  features |= (dcn6 && c.alternate_channel_workaround) ? kFams2FeatureAlternateChannelWorkaround : 0;
  if (c.fams2_required || (dcn6 && c.legacy_pstate_for_dmub)) {
    features |= kFams2FeatureStallRecovery | kFams2AllowDelayCheckFromStart << kFams2AllowDelayCheckShift;
    g.max_allow_delay_us = ip.max_allow_delay_us;
    g.lock_wait_time_us = ip.lock_timeout_us;
    g.recovery_timeout_us = ip.recovery_timeout_us;
    g.hwfq_flip_programming_delay_us = ip.flip_programming_delay_us;
  }
  g.features = features;
  g.max_allow_to_target_delta_us = dcn6 ? c.max_allow_to_target_delta_us : 0;
  return g;
}

uint32_t amd_fams2_allow_to_target_delta_us(uint32_t svp_request_limit_lines, AmdDmlPs line_time) {
  if (line_time <= 0) return 0;
  const AmdDmlPs total = AmdDmlPs(svp_request_limit_lines) * line_time;
  return uint32_t((total + kAmdDmlPsPerUs - 1) / kAmdDmlPsPerUs);
}

bool dmub_build_fams2_global(ByteView command64, const AmdFams2GlobalConfig& global, bool multi_cmd_pending) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFams2Config, kCommandPayload, multi_cmd_pending));
  write_global(command64.subview(4, kGlobalBytes), global);
  return true;
}

bool dmub_build_fams2_stream_base(ByteView command64, const AmdFams2StreamConfig& stream, bool multi_cmd_pending) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFams2Config, kCommandPayload, multi_cmd_pending));
  write_base(command64.subview(4, kBaseBytes), stream);
  return true;
}

bool dmub_build_fams2_stream_sub_state(ByteView command64, const AmdFams2StreamConfig& stream, bool multi_cmd_pending) {
  if (command64.size() < kDmubCommandBytes) [[unlikely]] return false;
  command64.fill(0);
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFams2Config, kCommandPayload, multi_cmd_pending));
  if (!write_sub_state(command64.subview(4, 20), stream)) [[unlikely]] {
    command64.fill(0);
    return false;
  }
  return true;
}

AmdDisplayStatus dmub_write_fams2_config_v2(ByteView ib, const AmdFams2GlobalConfig& global, ArrayView<const AmdFams2StreamConfig> streams) {
  if (ib.size() < kDmubFams2ConfigBytes || streams.size() > kAmdFams2MaxStreams) [[unlikely]] return S::BadArgument;
  for (const AmdFams2StreamConfig& s : streams)
    if (s.type == Method::None || (s.type == Method::Alternate && s.alternate == nullptr)) [[unlikely]] return S::BadArgument;
  ib.first(kDmubFams2ConfigBytes).fill(0);
  write_global(ib.subview(0, kGlobalBytes), global);
  uint64_t offset = kGlobalBytes;
  for (const AmdFams2StreamConfig& s : streams) {
    write_base(ib.subview(offset, kBaseBytes), s);
    const ByteView sub = ib.subview(offset + kBaseBytes, kStreamV1Bytes - kBaseBytes);
    if (s.type == Method::Alternate) {
      const S status = amd_fams2_write_alternate(sub, s.fw_delays, *s.alternate);
      if (status != S::Ok) [[unlikely]] {
        ib.first(kDmubFams2ConfigBytes).fill(0);
        return status;
      }
    } else {
      (void)write_sub_state(sub, s);   // every other type has its form (checked above)
    }
    offset += kStreamV1Bytes;
  }
  return S::Ok;
}

bool dmub_build_fams2_ib_config(ByteView command64, uint64_t gpu_address, uint32_t size) {
  if (command64.size() < kDmubCommandBytes || size > 0xFFFF) [[unlikely]] return false;
  command64.fill(0);
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFams2IbConfig, kIbCommandPayload));
  put32(command64, 4, uint32_t(gpu_address));
  put32(command64, 8, uint32_t(gpu_address >> 32));
  put16(command64, 12, size);
  return true;
}

bool dmub_build_fams2_drr_update(ByteView command64, const AmdFams2DrrUpdate& u) {
  if (command64.size() < kDmubCommandBytes || u.otg > 5 || u.v_total_min > u.v_total_max) [[unlikely]] return false;
  command64.fill(0);
  constexpr uint32_t kPayload = 20;   // dmub_optc_state_v2
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFams2DrrUpdate, kPayload));
  put32(command64, 4, u.v_total_min);
  put32(command64, 8, u.v_total_max);
  put32(command64, 12, u.v_total_mid);
  put32(command64, 16, u.v_total_mid_frame_num);
  command64[20] = u.program_manual_trigger ? 1 : 0;
  command64[21] = u.otg;
  return true;
}

bool dmub_build_fams2_flip(ByteView command64, const AmdFams2Flip& f) {
  constexpr uint8_t kPipes = 0x3F;   // six pipes
  const bool addresses_ok = ((f.surface | f.surface_c | f.meta | f.meta_c) >> 48) == 0;
  if (command64.size() < kDmubCommandBytes || f.otg > 5 || f.pipe_mask == 0 || (f.pipe_mask & ~kPipes) != 0 || !addresses_ok) [[unlikely]]
    return false;
  command64.fill(0);
  constexpr uint32_t kPayload = 28;   // dmub_fams2_flip_info
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFams2Flip, kPayload));
  command64[4] = f.immediate ? 1 : 0;
  command64[5] = f.otg;
  command64[6] = f.pipe_mask;
  // dmub_flip_addr_info: the four low words, then the four high halves.
  put32(command64, 8, uint32_t(f.surface));
  put32(command64, 12, uint32_t(f.surface_c));
  put32(command64, 16, uint32_t(f.meta));
  put32(command64, 20, uint32_t(f.meta_c));
  put16(command64, 24, uint32_t(f.surface >> 32));
  put16(command64, 26, uint32_t(f.surface_c >> 32));
  put16(command64, 28, uint32_t(f.meta >> 32));
  put16(command64, 30, uint32_t(f.meta_c >> 32));
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- 9.5

uint8_t amd_fams2_swizzle_code(AmdFams2DmlTiling tiling) {
  using T = AmdFams2DmlTiling;
  switch (tiling) {
    case T::Linear: case T::Sw256B2D: return 3;   // SW_256B_R_2D (linear too: quirk 7)
    case T::Sw4KB2D: return 7;                     // SW_4KB_R_2D
    case T::Sw64KB2D: return 11;                   // SW_64KB_R_2D
    case T::Sw256KB2D: case T::Gfx11Sw256KBDX: case T::Gfx11Sw256KBRX: return 15;   // SW_256KB_R_2D
    case T::Gfx11Sw64KBDT: return 18;              // SW_64KB_D_T
    case T::Gfx11Sw64KBRX: case T::Gfx11Sw64KBDX: return 26;   // SW_64KB_D_X (R_X too: quirk 7)
    case T::Gfx11Sw64KBD: return 10;               // SW_64KB_D
  }
  return 3;
}

uint32_t amd_fams2_vready_offset_lines(const AmdFams2Alternate& a) {
  if (a.h_total == 0) [[unlikely]] return 0;
  uint32_t largest = 0;
  for (const AmdFams2AltPlane& p : a.planes) {
    const uint64_t pixels = uint64_t(p.vupdate_offset) + p.vupdate_width + p.vready_offset + 1;
    const uint32_t lines = uint32_t((pixels + a.h_total - 1) / a.h_total) + 1;
    largest = lines > largest ? lines : largest;
  }
  return largest;
}

uint32_t amd_fams2_alternate_allow_to_target(const AmdFams2Alternate& a) {
  uint32_t lines = a.svp_request_limit;
  for (const AmdFams2AltPlane& p : a.planes) {
    const uint32_t prefetch = (p.dst_y_prefetch_milli + kAmdDmlUnity - 1) / kAmdDmlUnity;
    lines = prefetch > lines ? prefetch : lines;
  }
  return lines;
}

namespace {

// log2 of a power-of-two element size up to 128 bytes (0 stays 0: a plane without chroma).
bool element_size(uint32_t bytes, uint8_t* out) {
  if (bytes == 0) {
    *out = 0;
    return true;
  }
  if ((bytes & (bytes - 1)) != 0 || bytes > 128) [[unlikely]] return false;
  *out = uint8_t(__builtin_ctz(bytes));
  return true;
}

}  // namespace

AmdDisplayStatus amd_fams2_write_alternate(ByteView out, uint32_t fw_delays, const AmdFams2Alternate& a) {
  if (out.size() < kAmdFams2AltStateBytes || a.planes.size() > kAmdFams2AltPlanes || a.pipes.size() > kAmdFams2AltPipes) [[unlikely]]
    return S::BadArgument;
  // Every 16-bit value first, so that nothing is written for a refused description.
  const uint32_t vready = amd_fams2_vready_offset_lines(a);
  if (!fits16(a.svp0_dst_lines) || !fits16(a.svp1_dst_lines) || !fits16(a.min_lead_dst_lines) || !fits16(a.svp_request_limit) ||
      !fits16(fw_delays) || !fits16(a.vstartup_start) || vready > 0xFF) [[unlikely]]
    return S::BadArgument;
  for (const AmdFams2AltPlane& p : a.planes) {
    const bool rotated = p.rotation == AmdFams2Rotation::R90 || p.rotation == AmdFams2Rotation::R270;
    const uint32_t values16[] = {p.recout_height, rotated ? p.viewport_x : p.viewport_y, rotated ? p.viewport_width : p.viewport_height,
                                 rotated ? p.viewport_x_c : p.viewport_y_c, rotated ? p.viewport_width_c : p.viewport_height_c, p.pitch, p.pitch_c,
                                 p.surface_height, p.surface_height_c, p.dst_y_prefetch_milli, p.total_swaths, p.total_swaths_c,
                                 p.block_256b_width, p.block_256b_height, p.block_256b_width_c, p.block_256b_height_c, p.macro_tile_width,
                                 p.macro_tile_width_c, p.pre_hdl_delta_milli, p.pre_hdl_delta_c_milli, p.rec_hdl_delta_milli,
                                 p.rec_hdl_delta_c_milli, p.dst_y_per_vm_vblank_milli, p.dst_y_per_row_vblank_milli, p.dst_y_after_scaler,
                                 p.vinit_prefill, p.vinit_prefill_c, p.v_ratio_milli, p.v_ratio_c_milli};
    for (const uint32_t v : values16)
      if (v > 0xFFFF) [[unlikely]] return S::BadArgument;
    const uint32_t values8[] = {p.prefetch_swaths, p.prefetch_swaths_c, p.swath_height, p.swath_height_c};
    for (const uint32_t v : values8)
      if (v > 0xFF) [[unlikely]] return S::BadArgument;
    uint8_t unused = 0;
    if (!element_size(p.bytes_per_pixel, &unused) || p.bytes_per_pixel == 0 || !element_size(p.bytes_per_pixel_c, &unused)) [[unlikely]]
      return S::BadArgument;
  }
  for (const AmdFams2AltPipe& pipe : a.pipes) {
    const uint32_t values16[] = {pipe.viewport.x, pipe.viewport.y, pipe.viewport.width, pipe.viewport.height,
                                 pipe.viewport_c.x, pipe.viewport_c.y, pipe.viewport_c.width, pipe.viewport_c.height};
    for (const uint32_t v : values16)
      if (v > 0xFFFF) [[unlikely]] return S::BadArgument;
  }

  out.first(kAmdFams2AltStateBytes).fill(0);
  put32(out, 0x000, a.total_bytes_to_copy);
  put16(out, 0x004, a.svp0_dst_lines);
  put16(out, 0x006, a.svp1_dst_lines);
  put16(out, 0x008, a.min_lead_dst_lines);
  put16(out, 0x00A, a.svp_request_limit);
  put16(out, 0x00C, fw_delays);
  put16(out, 0x00E, a.vstartup_start);
  out[0x04F] = uint8_t(vready);
  out[0x095] = kAmdFams2MaxCursorSize;
  for (uint32_t i = 0; i < a.planes.size(); ++i) {
    const AmdFams2AltPlane& p = a.planes[i];
    const bool rotated = p.rotation == AmdFams2Rotation::R90 || p.rotation == AmdFams2Rotation::R270;
    const uint64_t w = 2 * i;   // offset of entry i in a uint16_t[3]
    put16(out, 0x010 + w, p.recout_height);
    put16(out, 0x016 + w, rotated ? p.viewport_x : p.viewport_y);
    put16(out, 0x01C + w, rotated ? p.viewport_width : p.viewport_height);
    put16(out, 0x022 + w, rotated ? p.viewport_x_c : p.viewport_y_c);
    put16(out, 0x028 + w, rotated ? p.viewport_width_c : p.viewport_height_c);
    put16(out, 0x02E + w, p.pitch);
    put16(out, 0x034 + w, p.pitch_c);
    put16(out, 0x03A + w, p.surface_height);
    put16(out, 0x040 + w, p.surface_height_c);
    uint8_t size = 0, size_c = 0;
    (void)element_size(p.bytes_per_pixel, &size);     // checked above
    (void)element_size(p.bytes_per_pixel_c, &size_c);
    out[0x046 + i] = size;
    out[0x049 + i] = size_c;
    out[0x04C + i] = amd_fams2_swizzle_code(p.tiling);
    put16(out, 0x050 + w, p.dst_y_prefetch_milli);
    put16(out, 0x056 + w, p.total_swaths);
    put16(out, 0x05C + w, p.total_swaths_c);
    out[0x062 + i] = uint8_t(p.prefetch_swaths);
    out[0x065 + i] = uint8_t(p.prefetch_swaths_c);
    out[0x068 + i] = uint8_t(p.swath_height);
    out[0x06B + i] = uint8_t(p.swath_height_c);
    put16(out, 0x06E + w, p.block_256b_width);
    put16(out, 0x074 + w, p.block_256b_height);
    put16(out, 0x07A + w, p.block_256b_width_c);
    put16(out, 0x080 + w, p.block_256b_height_c);
    put16(out, 0x086 + w, p.macro_tile_width);
    put16(out, 0x08C + w, p.macro_tile_width_c);
    // access direction 1: 90 degrees unmirrored, 270 degrees mirrored, or 180 degrees
    const bool direction = (p.rotation == AmdFams2Rotation::R90 && !p.mirror) || (p.rotation == AmdFams2Rotation::R270 && p.mirror) ||
                           p.rotation == AmdFams2Rotation::R180;
    out[0x092 + i] = uint8_t(uint32_t(p.multi_planar) | uint32_t(p.yuv420) << 1 | uint32_t(p.prefetch_relative_vblank) << 2 |
                             uint32_t(rotated) << 3 | uint32_t(direction) << 4 | uint32_t(p.dcc) << 5 | uint32_t(p.tmz) << 6);
    put16(out, 0x096 + w, p.pre_hdl_delta_milli);
    put16(out, 0x09C + w, p.pre_hdl_delta_c_milli);
    put16(out, 0x0A2 + w, p.rec_hdl_delta_milli);
    put16(out, 0x0A8 + w, p.rec_hdl_delta_c_milli);
    put16(out, 0x0AE + w, p.dst_y_per_vm_vblank_milli);
    put16(out, 0x0B4 + w, p.dst_y_per_row_vblank_milli);
    put16(out, 0x0BA + w, p.dst_y_after_scaler);
    put16(out, 0x0C0 + w, p.vinit_prefill);
    put16(out, 0x0C6 + w, p.vinit_prefill_c);
    put16(out, 0x0CC + w, p.v_ratio_milli);
    put16(out, 0x0D2 + w, p.v_ratio_c_milli);
  }
  for (uint32_t k = 0; k < a.pipes.size(); ++k) {
    const AmdFams2AltPipe& pipe = a.pipes[k];
    const uint64_t rect = 0x0D8 + 16u * k;   // plane_pipe_rect: luma then chroma dmub_rect16
    put16(out, rect + 0, pipe.viewport.x);
    put16(out, rect + 2, pipe.viewport.y);
    put16(out, rect + 4, pipe.viewport.width);
    put16(out, rect + 6, pipe.viewport.height);
    put16(out, rect + 8, pipe.viewport_c.x);
    put16(out, rect + 10, pipe.viewport_c.y);
    put16(out, rect + 12, pipe.viewport_c.width);
    put16(out, rect + 14, pipe.viewport_c.height);
    for (uint32_t region = 0; region < 2; ++region) {
      const uint64_t slot = 4u * (region * kAmdFams2AltPipes + k);   // uint32_t [2][4]
      put32(out, 0x118 + slot, pipe.copy_offset[region]);
      put32(out, 0x138 + slot, pipe.copy_offset_c[region]);
      put32(out, 0x158 + slot, pipe.copy_address_47_16[region]);
      put32(out, 0x178 + slot, pipe.copy_address_47_16_c[region]);
      put32(out, 0x198 + slot, pipe.copy_max_size[region]);
      put32(out, 0x1B8 + slot, pipe.copy_max_size_c[region]);
    }
  }
  return S::Ok;
}

bool amd_fams2_svp_copy_addresses(uint64_t region_base, ArrayView<const uint32_t> copy_sizes, ArrayView<uint32_t> addresses_47_16) {
  if (copy_sizes.size() > addresses_47_16.size()) [[unlikely]] return false;
  uint64_t address = region_base;
  for (uint64_t i = 0; i < copy_sizes.size(); ++i) {
    if (address >= kAddressLimit) [[unlikely]] return false;
    addresses_47_16[i] = uint32_t(address >> 16);
    address += (uint64_t(copy_sizes[i]) + kSvpCopyAlign - 1) & ~(kSvpCopyAlign - 1);
  }
  return true;
}

}  // namespace hardware::amd_display

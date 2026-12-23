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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFams2.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using Mode = AmdMclkSwitchMode;

constexpr uint32_t kFamsPayload = 52;          // dmub_rb_cmd_fw_assisted_mclk_switch: 56 bytes
constexpr uint32_t kFamsPipeData = 8;          // config_data.pipe_data[0]: header 4 + flags and margin 4
constexpr uint32_t kFamsPipeDataBytes = 12;
constexpr uint32_t kSubvpPayload = 60;         // dmub_rb_cmd_fw_assisted_mclk_switch_v2: 64 bytes
constexpr uint32_t kSubvpPipeData = 8;         // 4 (header) + 4 (global fields)
constexpr uint32_t kSubvpPipeDataBytes = 28;
constexpr uint32_t kSubvpModeOffset = 0x1B;
constexpr uint64_t kUsPerSecond = 1'000'000;
constexpr uint64_t kHzPer100Hz = 100;

void put16(ByteView out, uint64_t offset, uint32_t value) {
  out[offset] = uint8_t(value);
  out[offset + 1] = uint8_t(value >> 8);
}
void put32(ByteView out, uint64_t offset, uint32_t value) {
  put16(out, offset, value & 0xFFFF);
  put16(out, offset + 2, value >> 16);
}

uint64_t pixel_hz(const AmdSubvpTiming& t) { return uint64_t(t.pixel_clock_100hz) * kHzPer100Hz; }

uint64_t gcd(uint64_t a, uint64_t b) {
  while (b != 0) {
    const uint64_t r = a % b;
    a = b;
    b = r;
  }
  return a;
}

// A timing the SubVP formulas can use: a clock, an h_total, a front porch inside v_total and the active region before the blank start,
// every value inside its 16-bit field.
bool timing_ok(const AmdSubvpTiming& t) {
  if (t.pixel_clock_100hz == 0 || t.h_total == 0 || t.h_total > 0xFFFF || t.v_total > 0xFFFF) [[unlikely]] return false;
  if (t.v_front_porch >= t.v_total || t.v_active > t.v_total - t.v_front_porch) [[unlikely]] return false;
  return true;
}

int64_t clamp0(int64_t v) { return v < 0 ? 0 : v; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------- 6.1

AmdDisplayStatus dmub_build_fams_setup(ByteView command64, const AmdFamsSetup& setup) {
  if (command64.size() < kDmubCommandBytes || setup.pipes.size() > 256) [[unlikely]] return S::BadArgument;
  // Check everything before the slot is written.
  uint32_t streams = 0;
  bool non_fpo_stream = false;
  for (const AmdFamsPipe& pipe : setup.pipes) {
    if (!pipe.has_stream) continue;
    non_fpo_stream |= !pipe.fpo;
    if (!pipe.otg_master || !pipe.fpo) continue;
    if (++streams > kAmdFamsMaxStreams) [[unlikely]] return S::BadArgument;
    if (pipe.min_refresh_uhz > uint64_t(0xFF) * 1'000'000) [[unlikely]] return S::BadArgument;   // rounded up above 255 Hz (wrap-safe)
    uint32_t members = 0;
    for (const AmdFamsPipe& other : setup.pipes) members += other.has_stream && other.stream == pipe.stream;
    if (members > kAmdFamsMaxPipesPerStream) [[unlikely]] return S::BadArgument;
  }

  command64.fill(0);
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubFamsSetupFwCtrl, kFamsPayload));
  command64[4] = setup.fams_enabled ? 1 : 0;
  command64[5] = setup.visual_confirm ? 1 : 0;
  // FPO together with a stream that switches in VActive: the firmware keeps a 2 ms stretch margin.
  put16(command64, 6, setup.fams_enabled && non_fpo_stream ? kAmdFamsVactiveStretchMarginUs : 0);
  uint32_t entry = 0;
  for (const AmdFamsPipe& head : setup.pipes) {
    if (!head.has_stream || !head.otg_master || !head.fpo) continue;
    const uint64_t at = kFamsPipeData + uint64_t(entry) * kFamsPipeDataBytes;
    put32(command64, at, head.pixel_clock_100hz);
    command64[at + 4] = kAmdFamsMaxRampStep;
    command64[at + 6] = uint8_t((head.min_refresh_uhz + 999'999) / 1'000'000);
    // The HUBPs of the stream: the master first, then its splits in pipe order; `pipes` the last pipe index of the stream.
    uint32_t count = 0, index = 0, last = 0;
    command64[at + 8 + count++] = head.hubp;
    for (const AmdFamsPipe& split : setup.pipes) {
      const bool member = split.has_stream && split.stream == head.stream;
      last = member ? index : last;
      if (member && !split.otg_master) command64[at + 8 + count++] = split.hubp;
      ++index;
    }
    command64[at + 5] = uint8_t(last);
    command64[at + 7] = uint8_t(count);
    ++entry;
  }
  return S::Ok;
}

// ---------------------------------------------------------------------------------------------------------------- 6.2

uint64_t amd_subvp_prefetch_us(const AmdSubvpTiming& p) {
  if (p.v_front_porch > p.v_total) [[unlikely]] return 0;
  return uint64_t(p.v_total - p.v_front_porch) * p.h_total * kUsPerSecond / (pixel_hz(p) + kAmdSubvpPrefetchToMallUs);
}

uint64_t amd_subvp_lines_us(uint64_t lines, const AmdSubvpTiming& t) {
  const uint64_t hz = pixel_hz(t);
  if (hz == 0) [[unlikely]] return 0;
  return lines * t.h_total * kUsPerSecond / hz;
}

uint64_t amd_subvp_us_to_lines_ceil(uint64_t us, const AmdSubvpTiming& t) {
  const uint64_t divisor = uint64_t(t.h_total) * kUsPerSecond;
  if (divisor == 0) [[unlikely]] return 0;
  return (us * pixel_hz(t) + divisor - 1) / divisor;
}

bool amd_subvp_scale_factor(const AmdSubvpMainPipe& p, uint8_t* numerator, uint8_t* denominator) {
  if (p.stream_src_height == 0 || p.stream_dst_height == 0 || p.plane_src_height == 0 || p.plane_dst_height == 0) [[unlikely]] return false;
  uint64_t num = uint64_t(p.stream_src_height) * p.plane_src_height;
  uint64_t den = uint64_t(p.stream_dst_height) * p.plane_dst_height;
  const uint64_t g = gcd(num, den);
  num /= g;
  den /= g;
  if (num > 0xFF || den > 0xFF) [[unlikely]] return false;
  *numerator = uint8_t(num);
  *denominator = uint8_t(den);
  return true;
}

bool amd_subvp_drr_range(const AmdSubvpMainPipe& subvp, const AmdSubvpTiming& drr, AmdSubvpDrrRange* range) {
  if (pixel_hz(drr) == 0 || drr.h_total == 0 || pixel_hz(subvp.main) == 0 || pixel_hz(subvp.phantom) == 0) [[unlikely]] return false;
  const uint64_t drr_frame_us = amd_subvp_lines_us(drr.v_total, drr);
  const uint64_t mall_region_us = amd_subvp_lines_us(subvp.phantom.v_active, subvp.phantom);
  const uint64_t line_divisor = uint64_t(drr.h_total) * kUsPerSecond;
  // The products below wrap only for timings far outside any display (a 100 Hz clock with 16-bit totals); refuse them.
  uint64_t min_product = 0;
  if (__builtin_mul_overflow(pixel_hz(drr), drr_frame_us + mall_region_us + kAmdSubvpDrrMarginUs, &min_product)) [[unlikely]] return false;
  range->min_vtotal = min_product / line_divisor;

  const int64_t prefetch_us = int64_t(amd_subvp_prefetch_us(subvp.phantom));
  const int64_t subvp_active_us = int64_t(amd_subvp_lines_us(subvp.main.v_active, subvp.main));
  const int64_t drr_active_us = int64_t(amd_subvp_lines_us(drr.v_active, drr));
  const int64_t vblank_us = clamp0(subvp_active_us - prefetch_us - int64_t(kAmdSubvpProcessingDelayUs) - drr_active_us) / 2 + drr_active_us;
  const int64_t mall_us = clamp0(subvp_active_us - prefetch_us - int64_t(mall_region_us) - int64_t(kAmdSubvpProcessingDelayUs));
  const uint64_t max_us = uint64_t(vblank_us > mall_us ? vblank_us : mall_us);
  uint64_t max_product = 0;
  if (__builtin_mul_overflow(pixel_hz(drr), max_us, &max_product)) [[unlikely]] return false;
  const uint64_t max_lines = max_product / line_divisor;
  // 7.4: the margin named in microseconds is taken off the line count.
  range->max_vtotal = max_lines > kAmdSubvpDrrMaxVblankMargin ? max_lines - kAmdSubvpDrrMaxVblankMargin : 0;
  return true;
}

uint16_t amd_subvp_watermark_a(uint32_t pstate_change_ns, uint32_t dchub_ref_khz) {
  const uint64_t clocks = uint64_t(pstate_change_ns) * dchub_ref_khz / kUsPerSecond;
  return uint16_t(clocks < 0xFFFF ? clocks : 0xFFFF);
}

namespace {

struct SubvpMainValues {
  uint16_t vblank_start, vblank_end, mall_lines, prefetch_lines, prefetch_to_mall, processing_delay;
  uint8_t num, den;
};

bool main_values(const AmdSubvpMainPipe& p, SubvpMainValues* v) {
  if (!timing_ok(p.main) || !timing_ok(p.phantom)) [[unlikely]] return false;
  if (!amd_subvp_scale_factor(p, &v->num, &v->den)) [[unlikely]] return false;
  const uint32_t start = p.main.v_total - p.main.v_front_porch;
  v->vblank_start = uint16_t(start);
  v->vblank_end = uint16_t(start - p.main.v_active);
  v->mall_lines = uint16_t(p.phantom.v_active);   // within v_total, so within 16 bits (timing_ok)
  v->prefetch_lines = uint16_t(p.phantom.v_total - p.phantom.v_front_porch);
  const uint64_t to_mall = amd_subvp_us_to_lines_ceil(kAmdSubvpPrefetchToMallUs, p.phantom);
  const uint64_t delay = amd_subvp_us_to_lines_ceil(kAmdSubvpProcessingDelayUs, p.phantom);
  if (to_mall > 0xFFFF || delay > 0xFFFF) [[unlikely]] return false;
  v->prefetch_to_mall = uint16_t(to_mall);
  v->processing_delay = uint16_t(delay);
  return true;
}

}  // namespace

AmdDisplayStatus dmub_build_subvp(ByteView command64, const AmdSubvpConfig& config) {
  if (command64.size() < kDmubCommandBytes || config.pipes.size() > kAmdSubvpMaxPipes) [[unlikely]] return S::BadArgument;
  // The SubVP main pipe a VBLANK pipe's DRR range is measured against, and the check of every pipe before anything is written.
  const AmdSubvpMainPipe* subvp = nullptr;
  uint32_t subvp_count = 0;
  for (const AmdSubvpPipe& pipe : config.pipes) {
    if (pipe.mode == Mode::Subvp) {
      subvp = &pipe.main;
      ++subvp_count;
    } else if (pipe.mode != Mode::Vblank) [[unlikely]] {
      return S::BadArgument;
    }
  }
  if (!config.pipes.empty() && subvp == nullptr) [[unlikely]] return S::BadArgument;
  SubvpMainValues values[kAmdSubvpMaxPipes] = {};
  AmdSubvpDrrRange ranges[kAmdSubvpMaxPipes] = {};
  for (uint32_t i = 0; i < config.pipes.size(); ++i) {
    const AmdSubvpPipe& pipe = config.pipes[i];
    if (pipe.mode == Mode::Subvp) {
      if (!main_values(pipe.main, &values[i])) [[unlikely]] return S::BadArgument;
      continue;
    }
    const AmdSubvpVblankPipe& vb = pipe.vblank;
    if (!timing_ok(vb.timing) || vb.vstartup_start > 0xFFFF) [[unlikely]] return S::BadArgument;
    if (vb.drr) {
      if (!amd_subvp_drr_range(*subvp, vb.timing, &ranges[i]) || ranges[i].min_vtotal > 0xFFFF || ranges[i].max_vtotal > 0xFFFF) [[unlikely]]
        return S::BadArgument;
    }
  }
  // Two SubVP pipes: the shorter prefetch waits for the longer one.
  if (subvp_count == kAmdSubvpMaxPipes) {
    const AmdSubvpTiming& p0 = config.pipes[0].main.phantom;
    const AmdSubvpTiming& p1 = config.pipes[1].main.phantom;
    const uint64_t t0 = amd_subvp_prefetch_us(p0), t1 = amd_subvp_prefetch_us(p1);
    if (t0 != t1) {
      const uint32_t shorter = t0 > t1 ? 1 : 0;
      const AmdSubvpTiming& phantom = shorter == 1 ? p1 : p0;
      const uint64_t delta = t0 > t1 ? t0 - t1 : t1 - t0;
      const uint64_t lines = amd_subvp_us_to_lines_ceil(kAmdSubvpPrefetchToMallUs + delta, phantom);
      if (lines > 0xFFFF) [[unlikely]] return S::BadArgument;
      values[shorter].prefetch_to_mall = uint16_t(lines);
    }
  }

  command64.fill(0);
  put32(command64, 0, dmub_command_header(kDmubCmdFwAssistedMclkSwitch, kDmubHandleSubvpCmd, kSubvpPayload));
  if (config.pipes.empty()) return S::Ok;   // no pipe: SubVP off
  for (uint32_t i = 0; i < config.pipes.size(); ++i) {
    const AmdSubvpPipe& pipe = config.pipes[i];
    const ByteView d = command64.subview(kSubvpPipeData + uint64_t(i) * kSubvpPipeDataBytes, kSubvpPipeDataBytes);
    d[kSubvpModeOffset] = uint8_t(pipe.mode);
    if (pipe.mode == Mode::Subvp) {
      const AmdSubvpMainPipe& m = pipe.main;
      const SubvpMainValues& v = values[i];
      put32(d, 0x00, m.main.pixel_clock_100hz);
      put16(d, 0x04, v.vblank_start);
      put16(d, 0x06, v.vblank_end);
      put16(d, 0x08, v.mall_lines);
      put16(d, 0x0A, v.prefetch_lines);
      put16(d, 0x0C, v.prefetch_to_mall);
      put16(d, 0x0E, v.processing_delay);
      put16(d, 0x10, m.main.h_total);
      put16(d, 0x12, m.main.v_total);
      d[0x14] = m.otg_inst;
      d[0x15] = m.phantom_otg_inst;
      d[0x16] = v.num;
      d[0x17] = v.den;
      d[0x18] = m.drr ? 1 : 0;
      d[0x19] = m.split_pipe;
      d[0x1A] = m.phantom_split_hubp;
      continue;
    }
    const AmdSubvpVblankPipe& vb = pipe.vblank;
    const uint32_t start = vb.timing.v_total - vb.timing.v_front_porch;
    put32(d, 0x00, vb.timing.pixel_clock_100hz);
    put16(d, 0x04, start);
    put16(d, 0x06, start - vb.timing.v_active);
    put16(d, 0x08, vb.vstartup_start);
    put16(d, 0x0A, vb.timing.v_total);
    put16(d, 0x0C, vb.timing.h_total);
    d[0x0E] = vb.pipe_index;
    if (vb.drr) {
      d[0x10] = 1;                        // drr_in_use
      d[0x11] = kAmdSubvpDrrWindowMs;
      put16(d, 0x12, uint32_t(ranges[i].min_vtotal));
      put16(d, 0x14, uint32_t(ranges[i].max_vtotal));
      d[0x16] = 0;                        // no ramping
      d[0x17] = uint8_t(kAmdSubvpDrrMarginUs);
    }
  }
  put16(command64, 4, amd_subvp_watermark_a(config.pstate_change_ns, config.dchub_ref_khz));
  command64[6] = kAmdSubvpVerticalIntMarginUs;
  command64[7] = kAmdSubvpPstateAllowWidthUs;
  return S::Ok;
}

}  // namespace hardware::amd_display

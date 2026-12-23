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

// FAMS2 (DisplayCore.Dml.md 9 and 10, DisplayCore.Sequences.md 6.3; AmdDisplayFams2): the per-stream values and allow windows of every
// method for a 1080p60 stream worked out by hand, DCN 6.0's VActive and ALTERNATE, the four schedulability steps, alt_chan_fw_delay
// (the 955 us the document gives for four OTGs), the mapping into the DMUB structures and their byte layout, the IB form, and the
// failure paths.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFams2.hpp"

using namespace hardware;
using namespace hardware::amd_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Method = AmdFams2Method;
using Gen = AmdFams2Generation;
using S = AmdDisplayStatus;

constexpr AmdDmlPs us(int64_t v) { return v * kAmdDmlPsPerUs; }
constexpr AmdDmlPs kLine = 14'814'814;           // 2200 / 148.5 MHz
constexpr AmdDmlPs kFrame = 16'666'666'666;      // 1125 lines
constexpr AmdDmlPs kBlackout = us(400);          // DCN 4.0.1 DRAM clock-change blackout: exactly 27 lines

AmdFams2Timing hd() {
  AmdFams2Timing t;
  t.h_total = 2200;
  t.v_total = 1125;
  t.pixel_clock_khz = 148'500;
  t.v_active = 1080;
  t.v_front_porch = 4;
  t.v_blank_end = 41;   // sync 5 + back porch 36, counted from the start of vertical sync
  t.vblank_nom = 45;
  return t;
}

uint32_t le16(ConstByteView b, uint64_t at) { return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8; }
uint32_t le32(ConstByteView b, uint64_t at) { return le16(b, at) | le16(b, at + 2) << 16; }

void test_base() {
  AmdFams2StreamBase b;
  const AmdFams2Timing t = hd();
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 1, kBlackout, &b));
  CHECK(b.line_time == kLine && b.frame_time == kFrame && b.nominal_vtotal == 1125 && b.vblank_start == 1121 && b.max_vtotal == 1125);
  CHECK(b.contention_delay == 0 && b.contention_lines == 0);
  CHECK(b.scheduling_lines == 38 && b.ack_lines == 3 && b.allow_to_target_lines == 5 && b.min_allow_width_lines == 2);
  CHECK(b.blackout_lines == 27 && b.max_allow_delay_lines == 6750 && b.drr_programming_lines == 3);
  // two streams: (40 + 200) us of contention, 17 lines; allow-to-target ceil(298 / 14.81) + 1
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 2, kBlackout, &b));
  CHECK(b.contention_delay == us(240) && b.contention_lines == 17 && b.allow_to_target_lines == 22);
  // DCN 6.0: no SubVP in the contention (40 + 35 us), nominal v_total from vblank_nom
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn6, t, 2, kBlackout, &b));
  CHECK(b.contention_delay == us(75) && b.contention_lines == 6 && b.allow_to_target_lines == 10 && b.nominal_vtotal == 1125);
  AmdFams2Timing short_nom = t;
  short_nom.vblank_nom = 30;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn6, short_nom, 1, kBlackout, &b) && b.nominal_vtotal == 1110);
  // DRR: the maximum v_total of the minimum refresh (48 Hz by default)
  AmdFams2Timing drr = t;
  drr.drr = true;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, drr, 1, kBlackout, &b) && b.max_vtotal == 1406);
  drr.min_refresh_uhz = 40'000'000;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, drr, 1, kBlackout, &b) && b.max_vtotal == 1687);
  // failures
  CHECK(!amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 0, kBlackout, &b));
  CHECK(!amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 7, kBlackout, &b));
  AmdFams2Timing bad = t;
  bad.pixel_clock_khz = 0;
  CHECK(!amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, bad, 1, kBlackout, &b));
  bad = t;
  bad.v_active = 1200;
  CHECK(!amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, bad, 1, kBlackout, &b));
}

void test_windows() {
  const AmdFams2Timing t = hd();
  AmdFams2StreamBase b;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 1, kBlackout, &b));
  // VActive, one stream: fill = 1080 - 2 - 27
  AmdFams2Window w = amd_fams2_vactive(kAmdFams2Dcn4Ip, b, t, 1);
  CHECK(w.method == Method::VActive && w.det_fill_delay_lines == 1051 && w.start == 1092 && w.end == 1094);
  CHECK(w.allow_time == 2 * kLine && w.period == kFrame && w.disallow_time == kFrame - 2 * kLine);
  // a blackout longer than the active area: no window
  AmdFams2StreamBase long_blackout;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 1, us(20'000), &long_blackout));
  w = amd_fams2_vactive(kAmdFams2Dcn4Ip, long_blackout, t, 1);
  CHECK(w.det_fill_delay_lines == 0 && w.start == 0 && w.end == 0 && w.allow_time == 0 && w.disallow_time == kFrame);
  // VBlank
  w = amd_fams2_vblank(b);
  CHECK(w.method == Method::VBlank && w.start == 1121 && w.end == 1122 && w.allow_time == kLine);
  // DRR, one stream: stretched 1125 + 5 + 2 + 27
  w = amd_fams2_drr(kAmdFams2Dcn4Ip, b, 1);
  CHECK(w.method == Method::Drr && w.programming_delay_lines == 3 && w.stretched_vtotal == 1159 && w.start == 1126 && w.end == 1132);
  // SubVP: 14 programming, 7 throttle, 2 prefetch-to-MALL lines; phantom v_active 5 + 2; v_total 10 + 7 + 1 + 7 + 7 (quirk 6)
  w = amd_fams2_subvp(kAmdFams2Dcn4Ip, b, t, 10, 0);
  CHECK(w.method == Method::SubVp && w.programming_delay_lines == 14 && w.df_throttle_lines == 7 && w.prefetch_to_mall_lines == 2);
  CHECK(w.phantom_vactive == 7 && w.phantom_vtotal == 32 && w.start == 41 + 0 + 14 + 32 + 2 + 5 && w.end == 1094);
  // two streams
  AmdFams2StreamBase two;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 2, kBlackout, &two));
  w = amd_fams2_vactive(kAmdFams2Dcn4Ip, two, t, 2);
  CHECK(w.det_fill_delay_lines == 27 && w.start == 68 && w.end == 1094);   // floor(400 us / line)
  w = amd_fams2_drr(kAmdFams2Dcn4Ip, two, 2);
  CHECK(w.stretched_vtotal == 2250 + 22 + 2 + 27 && w.start == 1121 + 22);
}

void test_dcn6() {
  const AmdFams2Timing t = hd();
  AmdFams2StreamBase b;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn6, t, 1, kBlackout, &b));
  AmdFams2Dcn6VActive in;
  in.hiding = us(300);
  in.watermark = us(413);
  in.blackout = kBlackout;
  in.min_reserved_lines = 3;
  // hiding short of the watermark: reserve ceil(100 us / line) = 7 lines; fill 1080 - 2 - (27 - 7)
  AmdFams2Window w = amd_fams2_dcn6_vactive(kAmdFams2Dcn4Ip, b, t, 1, in);
  CHECK(w.reserved_lines == 7 && w.det_fill_delay_lines == 1058 && w.start == 1099 && w.end == 1121 - 27 + 7);
  in.hiding = us(500);   // enough: the planes' minimum
  w = amd_fams2_dcn6_vactive(kAmdFams2Dcn4Ip, b, t, 1, in);
  CHECK(w.reserved_lines == 3 && w.det_fill_delay_lines == 1054 && w.start == 1095 && w.end == 1097);
  in.required_fill_delay_lines = 500;   // the core's own limit
  w = amd_fams2_dcn6_vactive(kAmdFams2Dcn4Ip, b, t, 1, in);
  CHECK(w.det_fill_delay_lines == 500 && w.start == 541);
  // the maximum-allow-delay limit: 100 lines of delay, 3 reserved, 45 vblank_nom, 27 blackout -> 31
  AmdFams2Ip ip = kAmdFams2Dcn4Ip;
  ip.max_allow_delay_us = 1482;   // floor(1482 / 14.81) = 100 lines
  AmdFams2StreamBase limited;
  CHECK(amd_fams2_stream_base(ip, Gen::Dcn6, t, 1, kBlackout, &limited) && limited.max_allow_delay_lines == 100);
  w = amd_fams2_dcn6_vactive(ip, limited, t, 1, in);
  CHECK(w.det_fill_delay_lines == 31);

  // ALTERNATE: 14 programming and 7 throttle lines; fw_delays = 7 + 14 + 38 + 0; window 0 .. nominal v_total
  w = amd_fams2_alternate(kAmdFams2Dcn4Ip, b);
  CHECK(w.method == Method::Alternate && w.programming_delay_lines == 14 && w.df_throttle_lines == 7 && w.fw_delays == 59);
  CHECK(w.start == 0 && w.end == 1125 && w.allow_time == 1125 * kLine);

  CHECK(amd_fams2_alt_chan_fw_delay_us(kAmdFams2Dcn4Ip, 4) == 955);   // the value Dml.md 10 lists
  CHECK(amd_fams2_alt_chan_fw_delay_us(kAmdFams2Dcn4Ip, 1) == 850);
  AmdFams2Ip slow = kAmdFams2Dcn4Ip;
  slow.allow_programming_delay_us = 100;   // ack + DRR (75) below it: the allow delay
  CHECK(amd_fams2_alt_chan_fw_delay_us(slow, 2) == 950);
  CHECK(amd_fams2_allow_to_target_delta_us(10, kLine) == 149);   // 148.15 us rounded up
}

AmdFams2Group group(int64_t allow_ms, int64_t period_us, bool hardware_only = true, bool drr = false) {
  AmdFams2Group g;
  g.window_valid = true;
  g.allow_time = allow_ms * 1'000'000'000;
  g.period = period_us * kAmdDmlPsPerUs;
  g.disallow_time = g.period - g.allow_time;
  g.hardware_only = hardware_only;
  g.drr = drr;
  return g;
}

void test_schedulability() {
  const AmdDmlPs max_delay = us(100'000);
  // groups from windows
  AmdFams2Window a, b;
  a.method = Method::VActive;
  a.start = 100;
  a.end = 1000;
  a.period = kFrame;
  b.method = Method::VBlank;
  b.start = 200;
  b.end = 1100;
  b.period = kFrame;
  const AmdFams2Window both[] = {a, b};
  AmdFams2Group g;
  CHECK(amd_fams2_group(ArrayView<const AmdFams2Window>(both, 2), kLine, &g));
  CHECK(g.window_valid && g.allow_time == 800 * kLine && g.disallow_time == kFrame - 800 * kLine && g.hardware_only && !g.drr);
  b.method = Method::Drr;
  b.start = 1000;
  const AmdFams2Window apart[] = {a, b};
  CHECK(amd_fams2_group(ArrayView<const AmdFams2Window>(apart, 2), kLine, &g) && !g.window_valid && g.drr && !g.hardware_only);
  CHECK(!amd_fams2_group(ArrayView<const AmdFams2Window>(), kLine, &g));

  // step 1
  const AmdFams2Group one[] = {group(10, 16'667)};
  CHECK(amd_fams2_schedulable(ArrayView<const AmdFams2Group>(one, 1), max_delay));
  AmdFams2Group invalid = group(10, 16'667);
  invalid.window_valid = false;
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(&invalid, 1), max_delay));
  const AmdFams2Group long_disallow[] = {group(1, 200'000)};
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(long_disallow, 1), max_delay));
  // step 2: two groups whose allow windows overlap after the other's disallow
  const AmdFams2Group overlap[] = {group(10, 16'667), group(10, 16'667)};
  CHECK(amd_fams2_schedulable(ArrayView<const AmdFams2Group>(overlap, 2), max_delay));
  // step 3: a 30 Hz group whose allow time covers a 60 Hz period
  const AmdFams2Group nested[] = {group(4, 16'667), group(20, 33'333)};
  CHECK(amd_fams2_schedulable(ArrayView<const AmdFams2Group>(nested, 2), max_delay));
  const AmdFams2Group nested_drr[] = {group(4, 16'667, false, true), group(20, 33'333)};
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(nested_drr, 2), max_delay));
  // step 4: 50 Hz and 60 Hz drifting: shift 3.33 ms per period, delay 15 / 3.33 x 20 ms = 90 ms
  const AmdFams2Group drift[] = {group(3, 20'000), group(2, 16'667)};
  CHECK(amd_fams2_schedulable(ArrayView<const AmdFams2Group>(drift, 2), max_delay));
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(drift, 2), us(80'000)));
  const AmdFams2Group drift_sw[] = {group(3, 20'000, false), group(2, 16'667)};
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(drift_sw, 2), max_delay));
  const AmdFams2Group slow_drift[] = {group(1, 20'000), group(1, 16'667)};   // shift 3.33 ms is not below 2 ms of allow
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(slow_drift, 2), max_delay));
  // more than six groups
  AmdFams2Group seven[7];
  for (AmdFams2Group& x : seven) x = group(10, 16'667);
  CHECK(!amd_fams2_schedulable(ArrayView<const AmdFams2Group>(seven, 7), max_delay));

  const AmdDmlPs ttu_low[] = {us(5), us(20)};
  const AmdDmlPs ttu_high[] = {us(14)};
  CHECK(!amd_fams2_min_ttu_vblank_usable(ArrayView<const AmdDmlPs>(ttu_low, 2), us(13)));
  CHECK(amd_fams2_min_ttu_vblank_usable(ArrayView<const AmdDmlPs>(ttu_high, 1), us(13)));
  CHECK(!amd_fams2_min_ttu_vblank_usable(ArrayView<const AmdDmlPs>(ttu_high, 1), us(14)));
}

void test_config_and_encoding() {
  const AmdFams2Timing t = hd();
  AmdFams2StreamBase b;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, t, 1, kBlackout, &b));
  AmdFams2Pipes pipes;
  pipes.otg_inst = 1;
  pipes.pipe_mask = 0x3;
  pipes.num_planes = 1;
  pipes.plane_pipe_masks[0] = 0x3;
  AmdFams2StreamConfig s;
  const AmdFams2Window vactive = amd_fams2_vactive(kAmdFams2Dcn4Ip, b, t, 1);
  CHECK(amd_fams2_stream_config(Gen::Dcn4, b, vactive, t, 1, {}, pipes, true, &s) == S::Ok);
  CHECK(s.type == Method::VActive && s.vline_time_ns == 14'814 && s.htotal == 2200 && s.vtotal == 1125);
  CHECK(s.vblank_start == 1121 && s.vblank_end == 41 && s.max_vtotal == 1125 && s.allow_start == 1092 && s.allow_end == 1094);
  CHECK(s.drr_keepout == 1118 && s.scheduling_lines == 38 && s.contention_lines == 0 && s.ack_lines == 3 && s.allow_to_target_lines == 5);
  CHECK(s.clamp_vtotal_min && s.min_ttu_vblank_usable && !s.is_drr && s.det_fill_delay_lines == 1051 && s.disallow_time_us == 0);

  uint8_t cmd[64];
  CHECK(dmub_build_fams2_stream_base(ByteView(cmd, 64), s, true));
  CHECK(cmd[0] == 76 && cmd[1] == 4 && cmd[2] == 0x02 && cmd[3] == 60);   // multi_cmd_pending, 60-byte payload
  CHECK(le32(ConstByteView(cmd, 64), 4) == 2 && le32(ConstByteView(cmd, 64), 8) == 14'814 && le32(ConstByteView(cmd, 64), 12) == 0);
  CHECK(le16(ConstByteView(cmd, 64), 16) == 2200 && le16(ConstByteView(cmd, 64), 18) == 1125 && le16(ConstByteView(cmd, 64), 26) == 1092);
  CHECK(le16(ConstByteView(cmd, 64), 30) == 1118 && le16(ConstByteView(cmd, 64), 32) == 38 && le16(ConstByteView(cmd, 64), 38) == 5);
  CHECK(cmd[40] == 0x06 && cmd[41] == 1 && cmd[42] == 0x3 && cmd[43] == 1 && cmd[44] == 0x3);
  CHECK(dmub_build_fams2_stream_sub_state(ByteView(cmd, 64), s, false));
  CHECK(cmd[2] == 0 && le16(ConstByteView(cmd, 64), 4) == 1051 && le32(ConstByteView(cmd, 64), 8) == 0);

  // DRR: not clamped with one stream? clamped (one stream); with two streams not
  AmdFams2Timing drr_t = t;
  drr_t.drr = true;
  AmdFams2StreamBase drr_b;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn4, drr_t, 2, kBlackout, &drr_b));
  const AmdFams2Window drr = amd_fams2_drr(kAmdFams2Dcn4Ip, drr_b, 2);
  CHECK(amd_fams2_stream_config(Gen::Dcn4, drr_b, drr, drr_t, 2, {}, pipes, false, &s) == S::Ok);
  CHECK(s.type == Method::Drr && s.is_drr && !s.clamp_vtotal_min && s.nom_stretched_vtotal == 2301 && s.only_stretch_if_required &&
        s.max_vtotal == 1406);
  CHECK(dmub_build_fams2_stream_sub_state(ByteView(cmd, 64), s, false));
  CHECK(le16(ConstByteView(cmd, 64), 4) == 2301 && le16(ConstByteView(cmd, 64), 6) == 3 && cmd[8] == 1);
  CHECK(dmub_build_fams2_stream_base(ByteView(cmd, 64), s, false) && cmd[40] == 0x01);   // is_drr only

  // SubVP with a 4:2:0 plane
  const AmdFams2Window subvp = amd_fams2_subvp(kAmdFams2Dcn4Ip, b, t, 10, 0);
  AmdFams2PlaneFlags plane{1500, true, true};
  pipes.phantom_otg_inst = 3;
  pipes.phantom_pipe_mask = 0x8;
  CHECK(amd_fams2_stream_config(Gen::Dcn4, b, subvp, t, 1, plane, pipes, true, &s) == S::Ok);
  CHECK(dmub_build_fams2_stream_sub_state(ByteView(cmd, 64), s, true));
  CHECK(le16(ConstByteView(cmd, 64), 4) == 1500 && le16(ConstByteView(cmd, 64), 6) == 1000 && le16(ConstByteView(cmd, 64), 8) == 32);
  CHECK(le16(ConstByteView(cmd, 64), 10) == 7 && le16(ConstByteView(cmd, 64), 12) == 14 && le16(ConstByteView(cmd, 64), 14) == 2);
  CHECK(cmd[16] == 0x3 && cmd[17] == 3 && cmd[18] == 0x8);

  // DCN 6.0 VActive carries the disallow time
  AmdFams2StreamBase b6;
  CHECK(amd_fams2_stream_base(kAmdFams2Dcn4Ip, Gen::Dcn6, t, 1, kBlackout, &b6));
  AmdFams2Dcn6VActive in;
  in.hiding = us(500);
  in.watermark = us(413);
  in.blackout = kBlackout;
  const AmdFams2Window v6 = amd_fams2_dcn6_vactive(kAmdFams2Dcn4Ip, b6, t, 1, in);
  AmdFams2StreamConfig s6;
  CHECK(amd_fams2_stream_config(Gen::Dcn6, b6, v6, t, 1, {}, pipes, true, &s6) == S::Ok);
  CHECK(s6.disallow_time_us == uint32_t(v6.disallow_time / kAmdDmlPsPerUs) && s6.disallow_time_us > 16'000);

  // ALTERNATE needs its copy description, and has no ring form
  const AmdFams2Window alt = amd_fams2_alternate(kAmdFams2Dcn4Ip, b6);
  AmdFams2StreamConfig sa;
  CHECK(amd_fams2_stream_config(Gen::Dcn6, b6, alt, t, 1, {}, pipes, true, &sa) == S::BadArgument);
  AmdFams2AltPlane alt_plane;
  alt_plane.dst_y_prefetch_milli = 12'500;   // 13 lines
  AmdFams2Alternate description;
  description.h_total = 2200;
  description.svp_request_limit = 10;
  description.planes = ArrayView<const AmdFams2AltPlane>(&alt_plane, 1);
  AmdFams2Pipes alt_pipes = pipes;
  alt_pipes.alternate = &description;
  CHECK(amd_fams2_stream_config(Gen::Dcn6, b6, alt, t, 1, {}, alt_pipes, true, &sa) == S::Ok && sa.type == Method::Alternate);
  CHECK(sa.allow_to_target_lines == 13 && sa.fw_delays == 59 && sa.alternate == &description && sa.programming_delay_lines == 14);
  CHECK(!dmub_build_fams2_stream_sub_state(ByteView(cmd, 64), sa, false) && cmd[0] == 0);

  // failures
  AmdFams2Window none;
  CHECK(amd_fams2_stream_config(Gen::Dcn4, b, none, t, 1, {}, pipes, true, &s) == S::BadArgument);
  AmdFams2Timing bad = t;
  bad.v_front_porch = 2000;
  CHECK(amd_fams2_stream_config(Gen::Dcn4, b, vactive, bad, 1, {}, pipes, true, &s) == S::BadArgument);
  CHECK(!dmub_build_fams2_stream_base(ByteView(cmd, 32), s, false));

  // global configuration
  AmdFams2GlobalChoices choices;
  choices.fams2_required = true;
  choices.num_streams = 1;
  choices.visual_confirm = true;
  choices.alternate_channel_workaround = true;   // DCN 6.0 only
  AmdFams2GlobalConfig g = amd_fams2_global_config(kAmdFams2Dcn4Ip, Gen::Dcn4, choices);
  CHECK(g.features == (kFams2FeatureEnable | kFams2FeatureStallRecovery | kFams2FeatureVisualConfirm | 1u << 6));
  CHECK(g.max_allow_delay_us == 100'000 && g.lock_wait_time_us == 5000 && g.recovery_timeout_us == 5000 && g.hwfq_flip_programming_delay_us == 300);
  CHECK(g.num_streams == 1 && g.max_allow_to_target_delta_us == 0);
  CHECK(dmub_build_fams2_global(ByteView(cmd, 64), g, true));
  CHECK(cmd[0] == 76 && cmd[1] == 4 && cmd[2] == 0x02 && le32(ConstByteView(cmd, 64), 4) == 100'000 && le32(ConstByteView(cmd, 64), 12) == 1);
  CHECK(le32(ConstByteView(cmd, 64), 16) == g.features && le32(ConstByteView(cmd, 64), 24) == 300);
  choices.fams2_required = false;
  g = amd_fams2_global_config(kAmdFams2Dcn4Ip, Gen::Dcn4, choices);
  CHECK(g.features == kFams2FeatureVisualConfirm && g.max_allow_delay_us == 0 && g.lock_wait_time_us == 0);
  choices.legacy_pstate_for_dmub = true;
  choices.max_allow_to_target_delta_us = 149;
  g = amd_fams2_global_config(kAmdFams2Dcn4Ip, Gen::Dcn6, choices);
  CHECK(g.features == (kFams2FeatureVisualConfirm | kFams2FeatureStallRecovery | 1u << 6 | kFams2FeatureAlternateChannelWorkaround));
  CHECK(g.max_allow_delay_us == 100'000 && g.max_allow_to_target_delta_us == 149);

  // FAMS version 3: the indirect buffer and its command
  static uint8_t ib[kDmubFams2ConfigBytes + 4];
  const AmdFams2StreamConfig streams[] = {s6};
  CHECK(dmub_write_fams2_config_v2(ByteView(ib, sizeof(ib)), g, ArrayView<const AmdFams2StreamConfig>(streams, 1)) == S::Ok);
  CHECK(le32(ConstByteView(ib, sizeof(ib)), 0) == 100'000 && le32(ConstByteView(ib, sizeof(ib)), 24) == 149);
  CHECK(le32(ConstByteView(ib, sizeof(ib)), 28) == 2 && le16(ConstByteView(ib, sizeof(ib)), 28 + 12) == 2200);
  CHECK(le16(ConstByteView(ib, sizeof(ib)), 28 + 48) == s6.det_fill_delay_lines && le32(ConstByteView(ib, sizeof(ib)), 28 + 48 + 4) == s6.disallow_time_us);
  CHECK(le32(ConstByteView(ib, sizeof(ib)), 28 + 520) == 0);   // the second stream slot stays empty
  const AmdFams2StreamConfig with_alt[] = {s6, sa};
  CHECK(dmub_write_fams2_config_v2(ByteView(ib, sizeof(ib)), g, ArrayView<const AmdFams2StreamConfig>(with_alt, 2)) == S::Ok);
  CHECK(le32(ConstByteView(ib, sizeof(ib)), 28 + 520) == 5 && le16(ConstByteView(ib, sizeof(ib)), 28 + 520 + 48 + 0x0C) == 59);
  CHECK(ib[28 + 520 + 48 + 0x95] == 128);
  AmdFams2StreamConfig orphan = sa;
  orphan.alternate = nullptr;
  const AmdFams2StreamConfig with_orphan[] = {s6, orphan};
  CHECK(dmub_write_fams2_config_v2(ByteView(ib, sizeof(ib)), g, ArrayView<const AmdFams2StreamConfig>(with_orphan, 2)) == S::BadArgument);
  CHECK(dmub_write_fams2_config_v2(ByteView(ib, 100), g, ArrayView<const AmdFams2StreamConfig>(streams, 1)) == S::BadArgument);
  CHECK(dmub_build_fams2_ib_config(ByteView(cmd, 64), 0x12'3456'789A, kDmubFams2ConfigBytes));
  CHECK(cmd[0] == 76 && cmd[1] == 7 && cmd[3] == 10 && le32(ConstByteView(cmd, 64), 4) == 0x3456'789A && le32(ConstByteView(cmd, 64), 8) == 0x12);
  CHECK(le16(ConstByteView(cmd, 64), 12) == kDmubFams2ConfigBytes);
  CHECK(!dmub_build_fams2_ib_config(ByteView(cmd, 64), 0, 0x10000));

  // FAMS2_DRR_UPDATE (Sequences 6.3): header 76/5 with 20 payload bytes, then dmub_optc_state_v2.
  AmdFams2DrrUpdate upd;
  upd.v_total_min = 1125, upd.v_total_max = 2250, upd.v_total_mid = 1500, upd.v_total_mid_frame_num = 3, upd.program_manual_trigger = true;
  upd.otg = 2;
  CHECK(dmub_build_fams2_drr_update(ByteView(cmd, 64), upd));
  CHECK(cmd[0] == 76 && cmd[1] == 5 && cmd[3] == 20);
  CHECK(le32(ConstByteView(cmd, 64), 4) == 1125 && le32(ConstByteView(cmd, 64), 8) == 2250 && le32(ConstByteView(cmd, 64), 12) == 1500);
  CHECK(le32(ConstByteView(cmd, 64), 16) == 3 && cmd[20] == 1 && cmd[21] == 2 && cmd[22] == 0 && cmd[23] == 0 && cmd[24] == 0);
  AmdFams2DrrUpdate bad_upd = upd;
  bad_upd.otg = 6;
  CHECK(!dmub_build_fams2_drr_update(ByteView(cmd, 64), bad_upd));
  bad_upd = upd;
  bad_upd.v_total_min = 2251;
  CHECK(!dmub_build_fams2_drr_update(ByteView(cmd, 64), bad_upd));
  CHECK(!dmub_build_fams2_drr_update(ByteView(cmd, 32), upd));
}

void test_alternate_state() {
  AmdFams2AltPlane p[2];
  p[0].recout_height = 1080;
  p[0].viewport_x = 10;
  p[0].viewport_y = 20;
  p[0].viewport_width = 1920;
  p[0].viewport_height = 1080;
  p[0].pitch = 1920;
  p[0].surface_height = 1088;
  p[0].bytes_per_pixel = 4;
  p[0].tiling = AmdFams2DmlTiling::Sw64KB2D;
  p[0].swath_height = 16;
  p[0].block_256b_width = 16;
  p[0].block_256b_height = 4;
  p[0].macro_tile_width = 128;
  p[0].dst_y_prefetch_milli = 24'250;
  p[0].total_swaths = 68;
  p[0].prefetch_swaths = 2;
  p[0].v_ratio_milli = 1000;
  p[0].dcc = true;
  p[0].vupdate_offset = 100;
  p[0].vupdate_width = 60;
  p[0].vready_offset = 200;   // (100 + 60 + 200 + 1) / 2200 -> 1, + 1
  // a rotated 4:2:0 plane: the viewport along X, both element sizes
  p[1].rotation = AmdFams2Rotation::R270;
  p[1].mirror = true;
  p[1].viewport_x = 30;
  p[1].viewport_y = 40;
  p[1].viewport_width = 640;
  p[1].viewport_height = 480;
  p[1].viewport_x_c = 15;
  p[1].viewport_width_c = 320;
  p[1].bytes_per_pixel = 1;
  p[1].bytes_per_pixel_c = 2;
  p[1].multi_planar = p[1].yuv420 = true;
  p[1].prefetch_relative_vblank = false;
  p[1].tiling = AmdFams2DmlTiling::Linear;
  p[1].vupdate_offset = 2200;
  p[1].vupdate_width = 2200;   // (4400 + 1) / 2200 -> 3, + 1
  AmdFams2AltPipe pipe;
  pipe.viewport = {1, 2, 3, 4};
  pipe.viewport_c = {5, 6, 7, 8};
  pipe.copy_offset[1] = 0x1111;
  pipe.copy_address_47_16_c[0] = 0x2222;
  pipe.copy_max_size[1] = 0x3333;
  AmdFams2AltPipe pipes[2] = {AmdFams2AltPipe{}, pipe};
  AmdFams2Alternate a;
  a.total_bytes_to_copy = 0x123456;
  a.svp0_dst_lines = 100;
  a.svp1_dst_lines = 200;
  a.min_lead_dst_lines = 5;
  a.svp_request_limit = 20;
  a.vstartup_start = 30;
  a.h_total = 2200;
  a.planes = ArrayView<const AmdFams2AltPlane>(p, 2);
  a.pipes = ArrayView<const AmdFams2AltPipe>(pipes, 2);
  CHECK(amd_fams2_vready_offset_lines(a) == 4);
  CHECK(amd_fams2_alternate_allow_to_target(a) == 25);   // ceil(24.25) above the request limit 20
  uint8_t state[kAmdFams2AltStateBytes];
  const ConstByteView v(state, sizeof(state));
  CHECK(amd_fams2_write_alternate(ByteView(state, sizeof(state)), 59, a) == S::Ok);
  CHECK(le32(v, 0) == 0x123456 && le16(v, 4) == 100 && le16(v, 6) == 200 && le16(v, 8) == 5 && le16(v, 10) == 20 && le16(v, 12) == 59);
  CHECK(le16(v, 14) == 30 && state[0x4F] == 4 && state[0x95] == 128);
  CHECK(le16(v, 0x10) == 1080 && le16(v, 0x16) == 20 && le16(v, 0x1C) == 1080);   // unrotated: Y
  CHECK(le16(v, 0x18) == 30 && le16(v, 0x1E) == 640 && le16(v, 0x24) == 15 && le16(v, 0x2A) == 320);   // 270 degrees: X
  CHECK(le16(v, 0x2E) == 1920 && le16(v, 0x3A) == 1088);
  CHECK(state[0x46] == 2 && state[0x47] == 0 && state[0x49] == 0 && state[0x4A] == 1);   // log2 element sizes
  CHECK(state[0x4C] == 11 && state[0x4D] == 3);
  CHECK(le16(v, 0x50) == 24'250 && le16(v, 0x56) == 68 && state[0x62] == 2 && state[0x68] == 16);
  CHECK(le16(v, 0x6E) == 16 && le16(v, 0x74) == 4 && le16(v, 0x86) == 128 && le16(v, 0xCC) == 1000);
  CHECK(state[0x92] == (0x04 | 0x20));                          // prefetch relative to vblank, DCC
  CHECK(state[0x93] == (0x01 | 0x02 | 0x08 | 0x10));            // multi-planar, 4:2:0, vertical, 270 mirrored
  CHECK(le16(v, 0xD8 + 16) == 1 && le16(v, 0xD8 + 22) == 4 && le16(v, 0xD8 + 24) == 5 && le16(v, 0xD8 + 30) == 8);
  CHECK(le32(v, 0x118 + 4 * (4 + 1)) == 0x1111 && le32(v, 0x178 + 4 * 1) == 0x2222 && le32(v, 0x198 + 4 * (4 + 1)) == 0x3333);
  // refusals leave the buffer alone
  state[0] = 0xAA;
  p[1].bytes_per_pixel_c = 3;
  CHECK(amd_fams2_write_alternate(ByteView(state, sizeof(state)), 59, a) == S::BadArgument && state[0] == 0xAA);
  p[1].bytes_per_pixel_c = 2;
  p[0].dst_y_prefetch_milli = 70'000;
  CHECK(amd_fams2_write_alternate(ByteView(state, sizeof(state)), 59, a) == S::BadArgument);
  p[0].dst_y_prefetch_milli = 24'250;
  CHECK(amd_fams2_write_alternate(ByteView(state, sizeof(state)), 0x10000, a) == S::BadArgument);
  CHECK(amd_fams2_write_alternate(ByteView(state, 100), 59, a) == S::BadArgument);
  AmdFams2AltPlane four[4];
  a.planes = ArrayView<const AmdFams2AltPlane>(four, 4);
  CHECK(amd_fams2_write_alternate(ByteView(state, sizeof(state)), 59, a) == S::BadArgument);
  a.planes = {};
  a.h_total = 0;
  CHECK(amd_fams2_vready_offset_lines(a) == 0);
}

void test_alternate_helpers() {
  using T = AmdFams2DmlTiling;
  CHECK(amd_fams2_swizzle_code(T::Linear) == 3 && amd_fams2_swizzle_code(T::Sw256B2D) == 3);
  CHECK(amd_fams2_swizzle_code(T::Sw4KB2D) == 7 && amd_fams2_swizzle_code(T::Sw64KB2D) == 11 && amd_fams2_swizzle_code(T::Sw256KB2D) == 15);
  CHECK(amd_fams2_swizzle_code(T::Gfx11Sw256KBDX) == 15 && amd_fams2_swizzle_code(T::Gfx11Sw256KBRX) == 15);
  CHECK(amd_fams2_swizzle_code(T::Gfx11Sw64KBDT) == 18 && amd_fams2_swizzle_code(T::Gfx11Sw64KBRX) == 26);
  CHECK(amd_fams2_swizzle_code(T::Gfx11Sw64KBDX) == 26 && amd_fams2_swizzle_code(T::Gfx11Sw64KBD) == 10);
  const uint32_t sizes[] = {1, 262'144, 262'145};
  uint32_t addresses[3] = {};
  CHECK(amd_fams2_svp_copy_addresses(0x10000, ArrayView<const uint32_t>(sizes, 3), ArrayView<uint32_t>(addresses, 3)));
  CHECK(addresses[0] == 0x1 && addresses[1] == 0x5 && addresses[2] == 0x9);
  CHECK(!amd_fams2_svp_copy_addresses(0x10000, ArrayView<const uint32_t>(sizes, 3), ArrayView<uint32_t>(addresses, 2)));
  CHECK(!amd_fams2_svp_copy_addresses(1ull << 48, ArrayView<const uint32_t>(sizes, 1), ArrayView<uint32_t>(addresses, 3)));
}

void test_flip() {
  uint8_t cmd[64];
  for (uint8_t& b : cmd) b = 0xCC;
  AmdFams2Flip f;
  f.immediate = true;
  f.otg = 3;
  f.pipe_mask = 0x0C;
  f.surface = 0x0000'BEEF'1234'5000ull;
  f.surface_c = 0x0000'0001'0000'0100ull;
  f.meta = 0x0000'FFFF'FFFF'FF00ull;
  f.meta_c = 0x0000'0000'8000'0000ull;
  CHECK(dmub_build_fams2_flip(ByteView(cmd, 64), f));
  const ConstByteView c(cmd, 64);
  CHECK(cmd[0] == 76 && cmd[1] == 6 && cmd[2] == 0 && cmd[3] == 28);
  CHECK(cmd[4] == 1 && cmd[5] == 3 && cmd[6] == 0x0C && cmd[7] == 0);
  CHECK(le32(c, 8) == 0x12345000 && le32(c, 12) == 0x00000100 && le32(c, 16) == 0xFFFFFF00 && le32(c, 20) == 0x80000000);
  CHECK(le16(c, 24) == 0xBEEF && le16(c, 26) == 0x0001 && le16(c, 28) == 0xFFFF && le16(c, 30) == 0x0000);
  bool rest_zero = true;
  for (int i = 32; i < 64; ++i) rest_zero &= cmd[i] == 0;
  CHECK(rest_zero);
  f.immediate = false;
  CHECK(dmub_build_fams2_flip(ByteView(cmd, 64), f) && cmd[4] == 0);
  // refusals: the slot keeps what it had
  for (uint8_t& b : cmd) b = 0xCC;
  AmdFams2Flip bad = f;
  bad.otg = 6;
  CHECK(!dmub_build_fams2_flip(ByteView(cmd, 64), bad));
  bad = f;
  bad.pipe_mask = 0;
  CHECK(!dmub_build_fams2_flip(ByteView(cmd, 64), bad));
  bad.pipe_mask = 0x40;
  CHECK(!dmub_build_fams2_flip(ByteView(cmd, 64), bad));
  bad = f;
  bad.meta_c = 1ull << 48;
  CHECK(!dmub_build_fams2_flip(ByteView(cmd, 64), bad));
  CHECK(!dmub_build_fams2_flip(ByteView(cmd, 31), f));
  CHECK(cmd[0] == 0xCC && cmd[63] == 0xCC);
}

}  // namespace

int main() {
  test_base();
  test_windows();
  test_dcn6();
  test_schedulability();
  test_config_and_encoding();
  test_alternate_state();
  test_alternate_helpers();
  test_flip();
  if (g_failed != 0) {
    printf("AmdDisplayFams2Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayFams2Test: passed\n");
  return 0;
}

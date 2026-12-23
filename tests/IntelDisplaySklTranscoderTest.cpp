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

// Pipes and transcoders (document 12.1): the transcoder offset rule, the timing encoding per version (interlace, set context latency,
// the 13+ delayed vblank, Nova Lake A, minimum hblank, multiplier, frame start delay) and its inverse, PIPE_MISC, DP M/N against
// hand-computed values, the joiner plan, and the register sequences of the transcoder (write order, LINK_N1 last, the enable
// workarounds, the PIPEDSL waits and their time-outs) and of the mode-set order with roll-back at every failing step.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x7F;
  return info;
}

// CEA 1920x1080 at 60 Hz.
ModeTiming mode_1080p() {
  ModeTiming m;
  m.clock_khz = 148500;
  m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
  return m;
}

void test_offsets() {
  CHECK(trans_reg(treg::kHtotal, kTranscoderA) == 0x60000 && trans_reg(treg::kHtotal, kTranscoderEdp) == 0x6F000);
  CHECK(trans_reg(treg::kTransconf, kTranscoderB) == 0x71008 && trans_reg(treg::kTransconf, kTranscoderEdp) == 0x7F008);
  CHECK(trans_reg(treg::kTransconf, kTranscoderDsi0) == 0x7B008 && trans_reg(treg::kTransconf, kTranscoderDsi1) == 0x7B808);
  CHECK(trans_reg(treg::kDdiFuncCtl, kTranscoderD) == 0x63400 && trans_reg(treg::kLinkN1, kTranscoderC) == 0x62044);
  CHECK(trans_reg(treg::kHtotal, 7) == 0xFFFFFFFFu);
  const DisplayInfo skl = info_of(Platform::Skylake, 9), mtl = info_of(Platform::MeteorLake, 14);
  CHECK(chicken_trans(skl, kTranscoderA) == 0x420C0 && chicken_trans(skl, kTranscoderB) == 0x420C4 && chicken_trans(skl, kTranscoderC) == 0x420C8);
  CHECK(chicken_trans(skl, kTranscoderEdp) == 0x420CC && chicken_trans(skl, kTranscoderD) == 0x420D8);
  CHECK(chicken_trans(skl, kTranscoderDsi0) == 0xFFFFFFFFu);
  CHECK(chicken_trans(mtl, kTranscoderA) == 0x604E0 && chicken_trans(mtl, kTranscoderB) == 0x614E0 && chicken_trans(mtl, kTranscoderD) == 0x634E0);
  DisplayInfo few = skl;
  few.transcoder_mask = 0x1;
  CHECK(chicken_trans(few, kTranscoderB) == 0xFFFFFFFFu);
}

void test_timings() {
  const ModeTiming m = mode_1080p();
  TimingRegisters r;
  TimingOptions o;
  // Version 9: values minus one, frame start delay in CHICKEN_TRANS, no SCL.
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, m, o, &r) == TimingStatus::Ok);
  CHECK(r.htotal == (2199u << 16 | 1919u) && r.hblank == (2199u << 16 | 1919u) && r.hsync == (2051u << 16 | 2007u));
  CHECK(r.vtotal == (1124u << 16 | 1079u) && r.vblank == (1124u << 16 | 1079u) && r.vsync == (1088u << 16 | 1083u));
  CHECK(r.write_vsyncshift && r.vsyncshift == 0 && r.write_mult && r.mult == 0 && !r.write_scl && !r.write_min_hblank);
  CHECK(r.write_frame_start_delay && r.frame_start_delay_field == 0 && r.transconf_interlace == 0);
  o.frame_start_delay = 3;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, m, o, &r) == TimingStatus::Ok && r.frame_start_delay_field == 2);
  o.frame_start_delay = 0;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, m, o, &r) == TimingStatus::BadFrameStartDelay);
  o.frame_start_delay = 5;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, m, o, &r) == TimingStatus::BadFrameStartDelay);
  // Version 12 ignores the frame start delay; vblank start delayed by SCL.
  o.set_context_latency = 3;
  CHECK(encode_timings(info_of(Platform::TigerLake, 12), kTranscoderA, m, o, &r) == TimingStatus::Ok);
  CHECK(r.vblank == (1124u << 16 | (1080u + 3u - 1u)) && !r.write_scl && !r.write_frame_start_delay);
  // Version 13: SCL register, vblank start = 1.
  CHECK(encode_timings(info_of(Platform::AlderLakeP, 13), kTranscoderA, m, o, &r) == TimingStatus::Ok);
  CHECK(r.vblank == (1124u << 16) && r.write_scl && r.set_context_latency == 3);
  // Wa_14015401596: versions 13-14 with VRR possible: SCL >= 1; version 30+: always >= 1.
  TimingOptions zero;
  CHECK(effective_set_context_latency(info_of(Platform::AlderLakeP, 13), zero) == 0);
  zero.vrr_possible = true;
  CHECK(effective_set_context_latency(info_of(Platform::AlderLakeP, 13), zero) == 1);
  CHECK(effective_set_context_latency(info_of(Platform::MeteorLake, 14), zero) == 1);
  CHECK(effective_set_context_latency(info_of(Platform::LunarLake, 20), zero) == 0);
  zero.vrr_possible = false;
  CHECK(effective_set_context_latency(info_of(Platform::PantherLake, 30), zero) == 1);
  CHECK(effective_set_context_latency(info_of(Platform::Skylake, 9), o) == 0);
  // Version 30: minimum hblank.
  TimingOptions h;
  h.min_hblank_symbols = 10;
  CHECK(encode_timings(info_of(Platform::PantherLake, 30), kTranscoderA, m, h, &r) == TimingStatus::Ok);
  CHECK(r.write_min_hblank && r.min_hblank == 10 && r.set_context_latency == 1 && r.write_vsyncshift);
  // Version 35: no interlace, no VSYNCSHIFT; Nova Lake A stepping: vtotal programmed as 1.
  DisplayInfo nvl = info_of(Platform::NovaLake, 35);
  nvl.stepping = step('A', 0);
  CHECK(encode_timings(nvl, kTranscoderA, m, h, &r) == TimingStatus::Ok && r.vtotal == 1079u && !r.write_vsyncshift);
  nvl.stepping = step('B', 0);
  CHECK(encode_timings(nvl, kTranscoderA, m, h, &r) == TimingStatus::Ok && r.vtotal == (1124u << 16 | 1079u));
  ModeTiming i = m;
  i.interlace = true;
  CHECK(encode_timings(nvl, kTranscoderA, i, h, &r) == TimingStatus::NoInterlace);
  // Interlaced 1080i field timings: vtotal and vblank end one less; VSYNCSHIFT = hsync start - htotal / 2.
  i.vdisplay = 540, i.vsync_start = 542, i.vsync_end = 547, i.vtotal = 562;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, i, o = TimingOptions{}, &r) == TimingStatus::Ok);
  CHECK(r.vtotal == (560u << 16 | 539u) && r.vblank == (560u << 16 | 539u) && r.vsyncshift == 2008u - 1100u);
  CHECK(r.transconf_interlace == kTransconfInterlaced);
  // A negative shift wraps by htotal.
  ModeTiming n = i;
  n.hdisplay = 640, n.hsync_start = 656, n.hsync_end = 752, n.htotal = 1400;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, n, o, &r) == TimingStatus::Ok && r.vsyncshift == 656u - 700u + 1400u);
  // Explicit blanking (borders).
  ModeTiming b = m;
  b.hblank_start = 1930, b.hblank_end = 2190, b.vblank_start = 1082, b.vblank_end = 1120;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, b, o, &r) == TimingStatus::Ok);
  CHECK(r.hblank == (2189u << 16 | 1929u) && r.vblank == (1119u << 16 | 1081u));
  // Refusals.
  ModeTiming bad = m;
  bad.htotal = 1920;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMode);
  bad = m, bad.hsync_end = 2300;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMode);
  bad = m, bad.vsync_start = 1000;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMode);
  bad = m, bad.vdisplay = 0;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMode);
  bad = m, bad.htotal = 0x10001, bad.hsync_end = 0x10000;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMode);
  bad = m, bad.vblank_start = 1124, bad.vblank_end = 1125;
  TimingOptions late;
  late.set_context_latency = 5;
  CHECK(encode_timings(info_of(Platform::TigerLake, 12), kTranscoderA, bad, late, &r) == TimingStatus::BadMode);
  bad = m, bad.pixel_multiplier = 2;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderEdp, bad, o, &r) == TimingStatus::BadMultiplier);
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::Ok && r.mult == 1);
  bad.pixel_multiplier = 0;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMultiplier);
  bad.pixel_multiplier = 17;
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderA, bad, o, &r) == TimingStatus::BadMultiplier);
  CHECK(encode_timings(info_of(Platform::Skylake, 9), kTranscoderEdp, m, o, &r) == TimingStatus::Ok && !r.write_mult);
  CHECK(encode_timings(info_of(Platform::Skylake, 9), 7, m, o, &r) == TimingStatus::NoSuchTranscoder);
  for (TimingStatus s : {TimingStatus::Ok, TimingStatus::BadMode, TimingStatus::NoInterlace, TimingStatus::BadMultiplier,
                         TimingStatus::BadFrameStartDelay, TimingStatus::NoSuchTranscoder})
    CHECK(std::string(timing_status_name(s)) != "?");
}

void test_decode() {
  struct Case {
    DisplayInfo info;
    ModeTiming mode;
    TimingOptions options;
  };
  ModeTiming i = mode_1080p();
  i.interlace = true, i.vdisplay = 540, i.vsync_start = 542, i.vsync_end = 547, i.vtotal = 562;
  ModeTiming b = mode_1080p();
  b.hblank_start = 1930, b.hblank_end = 2190, b.pixel_multiplier = 2;
  TimingOptions scl;
  scl.set_context_latency = 4;
  const Case cases[] = {
      {info_of(Platform::Skylake, 9), mode_1080p(), {}},
      {info_of(Platform::Skylake, 9), i, {}},
      {info_of(Platform::IceLake, 11), b, {}},
      {info_of(Platform::TigerLake, 12), mode_1080p(), scl},
      {info_of(Platform::AlderLakeP, 13), mode_1080p(), scl},
      {info_of(Platform::LunarLake, 20), i, {}},
  };
  for (const Case& c : cases) {
    TimingRegisters r;
    CHECK(encode_timings(c.info, kTranscoderA, c.mode, c.options, &r) == TimingStatus::Ok);
    ModeTiming back = decode_timings(c.info, r);
    ModeTiming want = c.mode;
    want.clock_khz = 0;
    if (!want.hblank_start) want.hblank_start = want.hdisplay;
    if (!want.hblank_end) want.hblank_end = want.htotal;
    if (!want.vblank_start) want.vblank_start = want.vdisplay;
    if (!want.vblank_end) want.vblank_end = want.vtotal;
    CHECK(back == want);
  }
}

void test_pipe_misc() {
  uint32_t v = 0;
  PipeMiscRequest q;
  CHECK(pipe_misc(info_of(Platform::Skylake, 9), q, &v) && v == 0);
  q.pipe_bpp = 30, q.dither = true;
  CHECK(pipe_misc(info_of(Platform::Skylake, 9), q, &v) && v == (1u << 5 | 1u << 4));
  q.pipe_bpp = 18, q.dither = false;
  CHECK(pipe_misc(info_of(Platform::Skylake, 9), q, &v) && v == 2u << 5);
  q.pipe_bpp = 36;
  CHECK(!pipe_misc(info_of(Platform::TigerLake, 12), q, &v));
  CHECK(pipe_misc(info_of(Platform::AlderLakeP, 13), q, &v) && v == (4u << 5 | 1u << 8));
  q.pipe_bpp = 27;
  CHECK(!pipe_misc(info_of(Platform::AlderLakeP, 13), q, &v));
  q.pipe_bpp = 24, q.format = PipeColorFormat::Ycbcr444;
  CHECK(pipe_misc(info_of(Platform::IceLake, 11), q, &v) && v == 1u << 11);
  q.format = PipeColorFormat::Ycbcr420, q.hdr_planes_only = true;
  CHECK(pipe_misc(info_of(Platform::IceLake, 11), q, &v) && v == (1u << 11 | 1u << 27 | 1u << 26 | 1u << 23));
  CHECK(pipe_misc(info_of(Platform::PantherLake, 30), q, &v) && v == (1u << 11 | 1u << 27 | 1u << 23 | 1u << 8));
  CHECK(pipe_misc(info_of(Platform::Skylake, 9), q, &v) && v == (1u << 11 | 1u << 27 | 1u << 26));   // no HDR precision below 11
}

void test_m_n() {
  DpMn mn;
  // 1080p, 24 bpp over HBR2 x4, no overheads: 445500 / 2160000 of 2^27, halved 4 times; link 148500 / 540000 of 2^19.
  CHECK(compute_dp_m_n(148500, 24 * 16, 1'000'000, 540000, 4, false, &mn));
  CHECK(mn.data_m == 0x1A6666 && mn.data_n == 0x800000 && mn.link_m == 144179 && mn.link_n == 0x80000);
  CHECK(mn.data_m_reg() == (63u << 25 | 0x1A6666u));
  // UHBR10 x4: symbol clock 312500 kHz; the link carries 1000000 x 4 x 160 / 132 kB/s.
  CHECK(compute_dp_m_n(594000, 30 * 16, 1'000'000, 1'000'000, 4, true, &mn));
  {
    uint64_t data_rate = (594000ull * 480 * 1'000'000 + 128'000'000 - 1) / 128'000'000;
    uint64_t link = 1'000'000ull * 4 * 160 / 132;
    uint64_t m = data_rate * 0x8000000 / link, n = 0x8000000;
    while (m > 0xFFFFFF || n > 0xFFFFFF) m >>= 1, n >>= 1;
    CHECK(mn.data_m == m && mn.data_n == n);
    uint64_t lm = 594000ull * 0x80000 / 312500, ln = 0x80000;
    while (lm > 0xFFFFFF || ln > 0xFFFFFF) lm >>= 1, ln >>= 1;
    CHECK(mn.link_m == lm && mn.link_n == ln);
  }
  // Overheads: SSC 0.5 %, FEC 2.4 % on 8b/10b only.
  CHECK(dp_bw_overhead_ppm(false, false, false) == 1'000'000);
  CHECK(dp_bw_overhead_ppm(true, false, false) == 1'005'000);
  CHECK(dp_bw_overhead_ppm(false, true, false) == 1'024'000);
  CHECK(dp_bw_overhead_ppm(false, true, true) == 1'000'000);
  CHECK(dp_bw_overhead_ppm(true, true, false) == 1'029'120);
  CHECK(dp_bw_overhead_ppm(false, false, false, 1'010'000) == 1'010'000);
  CHECK(dp_bw_overhead_ppm(true, true, false, 0xFFFFFFFFu) == 0xFFFFFFFFu);
  DpMn with;
  CHECK(compute_dp_m_n(148500, 24 * 16, dp_bw_overhead_ppm(true, false, false), 540000, 4, false, &with) && with.data_m > 0x1A6666 &&
        with.link_m == 144179);
  // Too much for the link, and zero inputs.
  CHECK(!compute_dp_m_n(594000, 30 * 16, 1'000'000, 162000, 1, false, &mn));
  CHECK(!compute_dp_m_n(0, 384, 1'000'000, 540000, 4, false, &mn));
  CHECK(!compute_dp_m_n(148500, 0, 1'000'000, 540000, 4, false, &mn));
  CHECK(!compute_dp_m_n(148500, 384, 0, 540000, 4, false, &mn));
  CHECK(!compute_dp_m_n(148500, 384, 1'000'000, 0, 4, false, &mn));
  CHECK(!compute_dp_m_n(148500, 384, 1'000'000, 540000, 0, false, &mn));
  CHECK(!compute_dp_m_n(148500, 384, 1'000'000, 540000, 5, false, &mn));
  CHECK(!compute_dp_m_n(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 540000, 4, false, &mn));   // no overflow
  CHECK(link_symbol_clock_khz(270000, false) == 270000 && link_symbol_clock_khz(1'350'000, true) == 421875);
}

void test_joiner() {
  JoinerRequest q;
  q.hdisplay = 3840, q.clock_khz = 594000, q.max_cdclk_khz = 652800;
  const DisplayInfo skl = info_of(Platform::Skylake, 9), icl = info_of(Platform::IceLake, 11), tgl = info_of(Platform::TigerLake, 12),
                    adl = info_of(Platform::AlderLakeP, 13), ptl = info_of(Platform::PantherLake, 30);
  CHECK(plan_joiner(tgl, q).pipes == 1);
  CHECK(max_pipe_width(tgl) == 5120 && max_pipe_width(ptl) == 6144);
  CHECK(max_pipe_dotclock_khz(skl, 675000, false) == 675000 && max_pipe_dotclock_khz(tgl, 652800, false) == 1305600);
  DisplayInfo wcl = info_of(Platform::PantherLake, 30, 2);
  CHECK(max_pipe_dotclock_khz(ptl, 691200, false) == 1350000 && max_pipe_dotclock_khz(wcl, 480000, false) == 937500);
  CHECK(max_pipe_dotclock_khz(ptl, 691200, true) == 1382400);
  // 7680 wide: two pipes; uncompressed only from 13.
  q.hdisplay = 7680, q.clock_khz = 1'200'000;
  CHECK(plan_joiner(skl, q).pipes == 0);
  CHECK(plan_joiner(tgl, q).pipes == 0);
  JoinerPlan p = plan_joiner(adl, q);
  CHECK(p.pipes == 2 && p.uncompressed && !p.ultra && p.dss_ctl1[0] == 1u << 21 && p.dss_ctl1[1] == 1u << 20);
  q.dsc = true;
  p = plan_joiner(tgl, q);
  CHECK(p.pipes == 2 && !p.uncompressed && p.dss_ctl1[0] == (1u << 29 | 1u << 28) && p.dss_ctl1[1] == 1u << 29);
  q.port = kPortA;
  CHECK(plan_joiner(icl, q).pipes == 0);   // not on port A on version 11
  CHECK(plan_joiner(tgl, q).pipes == 2);
  q.port = kPortB;
  CHECK(plan_joiner(icl, q).pipes == 2);
  CHECK(plan_joiner(wcl, q).pipes == 0);   // no joiner on 30.02
  q.edp = true, q.vbt_allows_joiner = false;
  CHECK(plan_joiner(tgl, q).pipes == 0);
  q.vbt_allows_joiner = true;
  CHECK(plan_joiner(tgl, q).pipes == 2);
  q.edp_mso = true;
  CHECK(plan_joiner(tgl, q).pipes == 0);
  q.edp = false, q.edp_mso = false;
  // Consecutive pipes: pipe D has no partner.
  q.pipe = kPipeD;
  CHECK(plan_joiner(tgl, q).pipes == 0);
  q.pipe = kPipeB;
  CHECK(plan_joiner(tgl, q).pipes == 2);
  DisplayInfo three = tgl;
  three.pipe_mask = 0x7;
  q.pipe = kPipeC;
  CHECK(plan_joiner(three, q).pipes == 0);
  q.pipe = kPipeA;
  // Four pipes: the Battlemage ultra joiner, compressed only.
  q.hdisplay = 15360, q.clock_khz = 2'400'000;
  DisplayInfo bmg = info_of(Platform::Battlemage, 14, 1);
  bmg.discrete = true;
  p = plan_joiner(bmg, q);
  CHECK(p.pipes == 4 && p.ultra);
  CHECK(p.dss_ctl1[0] == (1u << 29 | 1u << 28 | 1u << 23 | 1u << 22) && p.dss_ctl1[1] == (1u << 29 | 1u << 23));
  CHECK(p.dss_ctl1[2] == (1u << 29 | 1u << 28 | 1u << 23) && p.dss_ctl1[3] == (1u << 29 | 1u << 23));
  CHECK(plan_joiner(info_of(Platform::MeteorLake, 14), q).pipes == 0);   // not integrated parts
  q.dsc = false;
  CHECK(plan_joiner(bmg, q).pipes == 0);
  q.dsc = true, q.pipe = kPipeB;
  CHECK(plan_joiner(bmg, q).pipes == 0);
  // Bad requests.
  JoinerRequest none;
  CHECK(plan_joiner(tgl, none).pipes == 0);
  none.hdisplay = 100, none.clock_khz = 1000, none.pipe = 5;
  CHECK(plan_joiner(tgl, none).pipes == 0);
}

// A transcoder register model: PIPEDSL moves while TRANSCONF A (or the transcoder of `conf`) is enabled.
struct Pipe {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  uint32_t conf = trans_reg(treg::kTransconf, kTranscoderA);
  bool frozen = false;      // PIPEDSL never moves
  bool never_stops = false; // PIPEDSL keeps moving after the disable
  uint32_t line = 0;
  explicit Pipe(uint8_t pipe = 0) {
    r.define(treg::kPipeDsl + treg::kPipeStride * pipe).on_read([this](uint64_t) -> uint64_t {
      const bool on = (r.peek(conf) & kTransconfEnable) != 0;
      if (!frozen && (on || never_stops)) ++line;
      return line;
    });
  }
};

void test_transcoder_writes() {
  Pipe p;
  const DisplayInfo info = info_of(Platform::Skylake, 9);
  IntelDisplaySklTranscoder t(p.r, p.time, info);
  CHECK(t.write_pipe(kPipeA, 1920, 1080, 0x20) == TranscoderStatus::Ok);
  CHECK(p.r.peek(0x6001C) == (1919u << 16 | 1079u) && p.r.peek(0x70030) == 0x20);
  CHECK(t.write_pipe(kPipeA, 0, 1080, 0) == TranscoderStatus::BadTiming);
  CHECK(t.write_pipe(4, 1920, 1080, 0) == TranscoderStatus::NoSuchPipe);
  // M/N order, LINK_N1 last; TRANSCONF keeps its other bits, interlace field set, enable left clear.
  p.r.poke(0x420C0, 0x18000000u | 0x1u);
  p.r.poke(0x70008, 0x40000000u | 0x00600000u | 0x20u);
  DpMn mn;
  CHECK(compute_dp_m_n(148500, 384, 1'000'000, 540000, 4, false, &mn));
  p.r.clear_log();
  CHECK(t.write_transcoder(kTranscoderA, mode_1080p(), TimingOptions{}, &mn, nullptr) == TranscoderStatus::Ok);
  CHECK(p.r.wrote_in_order({{0x60030, mn.data_m_reg()}, {0x60034, mn.data_n}, {0x60040, mn.link_m}, {0x60044, mn.link_n},
                            {0x60000, 2199u << 16 | 1919u}, {0x6000C, 1124u << 16 | 1079u}, {0x60028, 0}, {0x6002C, 0}}));
  CHECK(p.r.writes_to(0x60038).empty() && p.r.writes_to(0x6007C).empty() && p.r.writes_to(0x600AC).empty());
  CHECK(p.r.peek(0x420C0) == 0x1u);   // frame start delay 1 -> field 0, other bits kept
  CHECK(p.r.peek(0x70008) == (0x40000000u | 0x20u));
  // The second set and read-back.
  DpMn mn2 = mn;
  mn2.data_m = 0x1234, mn2.link_m = 0x5678;
  t.write_m_n(kTranscoderA, mn2, true);
  CHECK(p.r.peek(0x60038) == (kTuSize64 | 0x1234u) && p.r.peek(0x60048) == 0x5678);
  CHECK(t.read_m_n(kTranscoderA, false) == mn && t.read_m_n(kTranscoderA, true) == mn2 && t.read_m_n(kTranscoderA, false).tu == 64);
  // Timings read back decode to the mode.
  TimingRegisters back;
  CHECK(t.read_timings(kTranscoderA, &back) == TranscoderStatus::Ok);
  ModeTiming want = mode_1080p();
  want.clock_khz = 0, want.hblank_start = 1920, want.hblank_end = 2200, want.vblank_start = 1080, want.vblank_end = 1125;
  CHECK(decode_timings(info, back) == want);
  // A refused mode writes nothing.
  ModeTiming bad = mode_1080p();
  bad.htotal = 10;
  const uint64_t before = p.r.write_count();
  CHECK(t.write_transcoder(kTranscoderA, bad, TimingOptions{}, &mn, nullptr) == TranscoderStatus::BadTiming);
  CHECK(t.timing_status() == TimingStatus::BadMode && p.r.write_count() == before);
  CHECK(t.write_transcoder(7, mode_1080p(), TimingOptions{}, nullptr, nullptr) == TranscoderStatus::NoSuchTranscoder);
  // Version 13 EDP transcoder: SCL, no multiplier, no M/N without DP.
  Pipe q;
  IntelDisplaySklTranscoder t13(q.r, q.time, info_of(Platform::AlderLakeP, 13));
  TimingOptions o;
  o.set_context_latency = 2;
  CHECK(t13.write_transcoder(kTranscoderEdp, mode_1080p(), o, nullptr, nullptr) == TranscoderStatus::Ok);
  CHECK(q.r.peek(0x6F07C) == 2 && q.r.writes_to(0x6F02C).empty() && q.r.writes_to(0x6F030).empty() && q.r.peek(0x6F010) == 1124u << 16);
  CHECK(q.r.writes_to(0x420CC).empty());
  TimingRegisters b13;
  CHECK(t13.read_timings(kTranscoderEdp, &b13) == TranscoderStatus::Ok && b13.set_context_latency == 2 && !b13.write_mult);
  // Version 30: minimum hblank.
  Pipe w;
  IntelDisplaySklTranscoder t30(w.r, w.time, info_of(Platform::PantherLake, 30));
  TimingOptions h;
  h.min_hblank_symbols = 7;
  CHECK(t30.write_transcoder(kTranscoderB, mode_1080p(), h, nullptr, nullptr) == TranscoderStatus::Ok && w.r.peek(0x610AC) == 7 && w.r.peek(0x6107C) == 1);
  // Dead device.
  Pipe d;
  IntelDisplaySklTranscoder td(d.r, d.time, info);
  d.r.set_dead(true);
  CHECK(td.read_timings(kTranscoderA, &back) == TranscoderStatus::DeviceNotAnswering);
  CHECK(!td.enabled(kTranscoderA));
  CHECK(td.enable(kPipeA, kTranscoderA, TranscoderEnable{}) == TranscoderStatus::DeviceNotAnswering);
  CHECK(td.disable(kPipeA, kTranscoderA) == TranscoderStatus::DeviceNotAnswering);
}

void test_transcoder_enable() {
  // Version 9: TRANS_DDI_FUNC_CTL then TRANSCONF.ENABLE, then PIPEDSL moves.
  {
    Pipe p;
    IntelDisplaySklTranscoder t(p.r, p.time, info_of(Platform::Skylake, 9));
    TranscoderEnable e;
    e.ddi_func_ctl = 0x02000000;
    CHECK(t.enable(kPipeA, kTranscoderA, e) == TranscoderStatus::Ok);
    CHECK(p.r.wrote_in_order({{0x60400, 0x82000000u}, {0x70008, kTransconfEnable}}));
    CHECK(t.enabled(kTranscoderA) && p.r.writes_to(0x420C0).empty() && p.r.writes_to(0x70028).empty());
    // Disable: TRANSCONF cleared, wait for the stop, TRANS_DDI_FUNC_CTL cleared; no FECSTALL below 12.
    CHECK(t.disable(kPipeA, kTranscoderA) == TranscoderStatus::Ok);
    CHECK(p.r.peek(0x70008) == 0 && p.r.peek(0x60400) == 0 && p.r.writes_to(0x420C0).empty());
    CHECK(!t.enabled(kTranscoderA));
  }
  // Version 13 ADL-P with DSC: arbitration slots, pixel count x4.
  {
    Pipe p(kPipeB);
    p.conf = trans_reg(treg::kTransconf, kTranscoderB);
    IntelDisplaySklTranscoder t(p.r, p.time, info_of(Platform::AlderLakeP, 13));
    TranscoderEnable e;
    e.dsc = true;
    CHECK(t.enable(kPipeB, kTranscoderB, e) == TranscoderStatus::Ok);
    CHECK(p.r.peek(0x71028) == kPipeArbUseProgSlots && p.r.peek(0x71008) == (kTransconfEnable | kTransconfPixelCountX4));
    p.r.poke(0x420C4, kChickenFecStall | 1u);
    CHECK(t.disable(kPipeB, kTranscoderB) == TranscoderStatus::Ok);
    CHECK(p.r.peek(0x420C4) == 1u && p.r.peek(0x71008) == 0);
  }
  // Version 14: DSC insert cleared and FEC jitter set before the enable; version 20: jitter cleared too.
  {
    Pipe p;
    IntelDisplaySklTranscoder t(p.r, p.time, info_of(Platform::MeteorLake, 14));
    p.r.poke(0x604E0, kChickenDscInsertSfAtEol | 1u);
    CHECK(t.enable(kPipeA, kTranscoderA, TranscoderEnable{}) == TranscoderStatus::Ok);
    CHECK(p.r.peek(0x604E0) == (kChickenFecBsJitter | 1u));
    CHECK(p.r.wrote_in_order({{0x604E0, kChickenFecBsJitter | 1u}, {0x60400, kTransDdiFuncEnable}, {0x70008, kTransconfEnable}}));
    Pipe q;
    IntelDisplaySklTranscoder t20(q.r, q.time, info_of(Platform::LunarLake, 20));
    q.r.poke(0x604E0, kChickenDscInsertSfAtEol | kChickenFecBsJitter);
    CHECK(t20.enable(kPipeA, kTranscoderA, TranscoderEnable{}) == TranscoderStatus::Ok && q.r.peek(0x604E0) == 0);
  }
  // A pipe that never runs: 100 ms, then the status.
  {
    Pipe p;
    p.frozen = true;
    IntelDisplaySklTranscoder t(p.r, p.time, info_of(Platform::Skylake, 9));
    const uint64_t start = p.time.now_us();
    CHECK(t.enable(kPipeA, kTranscoderA, TranscoderEnable{}) == TranscoderStatus::PipeNotRunning);
    CHECK(p.time.now_us() - start >= IntelDisplaySklTranscoder::kPipeDslTimeoutUs);
  }
  // A pipe that never stops: the registers are cleared anyway.
  {
    Pipe p;
    p.never_stops = true;
    IntelDisplaySklTranscoder t(p.r, p.time, info_of(Platform::TigerLake, 12));
    CHECK(t.enable(kPipeA, kTranscoderA, TranscoderEnable{}) == TranscoderStatus::Ok);
    p.r.poke(0x420C0, kChickenFecStall);
    CHECK(t.disable(kPipeA, kTranscoderA) == TranscoderStatus::PipeNotStopping);
    CHECK(p.r.peek(0x60400) == 0 && p.r.peek(0x420C0) == 0 && p.r.peek(0x70008) == 0);
  }
  // Bad arguments.
  {
    Pipe p;
    DisplayInfo info = info_of(Platform::Skylake, 9);
    info.pipe_mask = 0x1;
    info.transcoder_mask = 0x1;
    IntelDisplaySklTranscoder t(p.r, p.time, info);
    CHECK(t.enable(kPipeB, kTranscoderA, TranscoderEnable{}) == TranscoderStatus::NoSuchPipe);
    CHECK(t.enable(kPipeA, kTranscoderB, TranscoderEnable{}) == TranscoderStatus::NoSuchTranscoder);
    CHECK(t.disable(kPipeB, kTranscoderA) == TranscoderStatus::NoSuchPipe);
    CHECK(t.disable(kPipeA, kTranscoderB) == TranscoderStatus::NoSuchTranscoder);
    TimingRegisters r;
    CHECK(t.read_timings(kTranscoderB, &r) == TranscoderStatus::NoSuchTranscoder && !t.enabled(kTranscoderB));
    JoinerPlan plan;
    plan.pipes = 2;
    CHECK(t.write_joiner(kPipeA, plan) == TranscoderStatus::NoSuchPipe);
    CHECK(p.r.write_count() == 0);
  }
  for (TranscoderStatus s : {TranscoderStatus::Ok, TranscoderStatus::NoSuchPipe, TranscoderStatus::NoSuchTranscoder, TranscoderStatus::BadTiming,
                             TranscoderStatus::PipeNotRunning, TranscoderStatus::PipeNotStopping, TranscoderStatus::DeviceNotAnswering})
    CHECK(std::string(transcoder_status_name(s)) != "?");
}

void test_joiner_registers() {
  Pipe p;
  const DisplayInfo info = info_of(Platform::TigerLake, 12);
  IntelDisplaySklTranscoder t(p.r, p.time, info);
  JoinerRequest q;
  q.pipe = kPipeB, q.hdisplay = 7680, q.clock_khz = 1'000'000, q.max_cdclk_khz = 652800, q.dsc = true;
  const JoinerPlan plan = plan_joiner(info, q);
  CHECK(plan.pipes == 2);
  p.r.poke(0x78200, 0x40000000u);   // the small-joiner bit of DSC stays
  CHECK(t.write_joiner(kPipeB, plan) == TranscoderStatus::Ok);
  CHECK(p.r.peek(0x78200) == (0x40000000u | 1u << 29 | 1u << 28) && p.r.peek(0x78400) == 1u << 29);
  t.clear_joiner(kPipeB, plan);
  CHECK(p.r.peek(0x78200) == 0 && p.r.peek(0x78400) == 0 && p.r.writes_to(0x78204).size() == 1 && p.r.writes_to(0x78404).size() == 1);
  // A single pipe writes nothing.
  JoinerPlan one;
  one.pipes = 1;
  const uint64_t n = p.r.write_count();
  CHECK(t.write_joiner(kPipeA, one) == TranscoderStatus::Ok);
  t.clear_joiner(kPipeA, one);
  CHECK(p.r.write_count() == n);
}

// The mode-set steps, recording the order; `fail` names the step that fails.
struct Steps final : IModesetSteps {
  std::vector<std::string> log;
  std::string fail;
  IntelDisplaySklTranscoder* transcoder = nullptr;
  uint8_t pipe = 0, trans = 0;
  bool ok(const std::string& name) {
    log.push_back(name);
    return fail != name;
  }
  bool pipe_dmc_enable(uint8_t p) override { return ok("dmc+" + std::to_string(p)); }
  void pipe_dmc_disable(uint8_t p) override { log.push_back("dmc-" + std::to_string(p)); }
  bool port_pre_pll() override { return ok("prepll"); }
  void port_post_pll_disable() override { log.push_back("postpll"); }
  bool pll_enable() override { return ok("pll+"); }
  void pll_disable() override { log.push_back("pll-"); }
  bool port_pre_enable() override { return ok("preenable"); }
  void port_post_disable() override { log.push_back("postdisable"); }
  bool dsc_enable() override { return ok("dsc+"); }
  void dsc_disable() override { log.push_back("dsc-"); }
  bool pipe_setup(uint8_t p) override { return ok("setup+" + std::to_string(p)); }
  void pipe_teardown(uint8_t p) override { log.push_back("setup-" + std::to_string(p)); }
  bool port_enable() override {
    if (!ok("port+")) return false;
    return transcoder->enable(pipe, trans, TranscoderEnable{}) == TranscoderStatus::Ok;
  }
  void port_disable() override {
    log.push_back("port-");
    (void)transcoder->disable(pipe, trans);
  }
  void planes_disable(uint8_t p) override { log.push_back("planes-" + std::to_string(p)); }
};

std::string joined(const std::vector<std::string>& v) {
  std::string s;
  for (const std::string& x : v) s += (s.empty() ? "" : " ") + x;
  return s;
}

void test_modeset() {
  const DisplayInfo info = info_of(Platform::AlderLakeP, 13);
  ModesetConfig c;
  c.pipe = kPipeA, c.transcoder = kTranscoderA;
  c.joiner.pipes = 2;
  c.joiner.uncompressed = true;
  c.joiner.dss_ctl1[0] = 1u << 21, c.joiner.dss_ctl1[1] = 1u << 20;
  c.src_width = 3840, c.src_height = 2160;
  c.mode = mode_1080p();
  c.mode.hdisplay = 7680, c.mode.hsync_start = 7800, c.mode.hsync_end = 7900, c.mode.htotal = 8000;
  c.dp = true;
  CHECK(compute_dp_m_n(1'000'000, 384, 1'000'000, 1'350'000, 4, true, &c.m_n));
  {
    Pipe p;
    IntelDisplaySklTranscoder t(p.r, p.time, info);
    Steps s;
    s.transcoder = &t;
    IntelDisplaySklModeset m(t, s);
    CHECK(m.enable(c) == ModesetStatus::Ok);
    CHECK(joined(s.log) == "dmc+0 dmc+1 prepll pll+ preenable dsc+ setup+0 setup+1 port+");
    // The joiner before PIPESRC before the timings; the transcoder enabled by the port step.
    CHECK(p.r.wrote_in_order({{0x78000, 1u << 21}, {0x78200, 1u << 20}, {0x6001C, 3839u << 16 | 2159u}, {0x6101C, 3839u << 16 | 2159u},
                              {0x60044, c.m_n.link_n}, {0x60000, 7999u << 16 | 7679u}, {0x70008, kTransconfEnable}}));
    s.log.clear();
    m.disable(c);
    CHECK(joined(s.log) == "planes-1 planes-0 port- setup-1 setup-0 dsc- postdisable pll- postpll dmc-1 dmc-0");
    CHECK(p.r.peek(0x78000) == 0 && p.r.peek(0x78200) == 0 && p.r.peek(0x70008) == 0);
  }
  // A failure at each step undoes what came before, in reverse.
  struct FailCase {
    const char* step;
    ModesetStatus status;
    const char* log;
  };
  const FailCase cases[] = {
      {"dmc+0", ModesetStatus::PipeDmc, "dmc+0"},
      {"dmc+1", ModesetStatus::PipeDmc, "dmc+0 dmc+1 dmc-0"},
      {"prepll", ModesetStatus::PrePll, "dmc+0 dmc+1 prepll dmc-1 dmc-0"},
      {"pll+", ModesetStatus::Pll, "dmc+0 dmc+1 prepll pll+ postpll dmc-1 dmc-0"},
      {"preenable", ModesetStatus::PortPreEnable, "dmc+0 dmc+1 prepll pll+ preenable pll- postpll dmc-1 dmc-0"},
      {"dsc+", ModesetStatus::Dsc, "dmc+0 dmc+1 prepll pll+ preenable dsc+ postdisable pll- postpll dmc-1 dmc-0"},
      {"setup+1", ModesetStatus::PipeSetup, "dmc+0 dmc+1 prepll pll+ preenable dsc+ setup+0 setup+1 setup-0 dsc- postdisable pll- postpll dmc-1 dmc-0"},
      {"port+", ModesetStatus::PortEnable,
       "dmc+0 dmc+1 prepll pll+ preenable dsc+ setup+0 setup+1 port+ setup-1 setup-0 dsc- postdisable pll- postpll dmc-1 dmc-0"},
  };
  for (const FailCase& f : cases) {
    Pipe p;
    IntelDisplaySklTranscoder t(p.r, p.time, info);
    Steps s;
    s.transcoder = &t;
    s.fail = f.step;
    IntelDisplaySklModeset m(t, s);
    CHECK(m.enable(c) == f.status);
    CHECK(joined(s.log) == f.log);
    if (joined(s.log) != f.log) printf("  got: %s\n", joined(s.log).c_str());
    CHECK(p.r.peek(0x78000) == 0 && p.r.peek(0x78200) == 0);
  }
  // A refused timing and a joiner over a missing pipe stop before the transcoder or the pipe steps.
  {
    Pipe p;
    IntelDisplaySklTranscoder t(p.r, p.time, info);
    Steps s;
    s.transcoder = &t;
    IntelDisplaySklModeset m(t, s);
    ModesetConfig bad = c;
    bad.mode.htotal = 100;
    CHECK(m.enable(bad) == ModesetStatus::Transcoder);
    CHECK(joined(s.log) == "dmc+0 dmc+1 prepll pll+ preenable dsc+ dsc- postdisable pll- postpll dmc-1 dmc-0");
    s.log.clear();
    bad = c;
    bad.pipe = kPipeD;
    CHECK(m.enable(bad) == ModesetStatus::Joiner);
    s.log.clear();
    bad = c;
    bad.src_width = 0;
    CHECK(m.enable(bad) == ModesetStatus::Pipe);
    CHECK(p.r.peek(0x78000) == 0);
  }
  for (ModesetStatus st : {ModesetStatus::Ok, ModesetStatus::PipeDmc, ModesetStatus::PrePll, ModesetStatus::Pll, ModesetStatus::PortPreEnable,
                           ModesetStatus::Dsc, ModesetStatus::Joiner, ModesetStatus::Pipe, ModesetStatus::Transcoder, ModesetStatus::PipeSetup,
                           ModesetStatus::PortEnable})
    CHECK(std::string(modeset_status_name(st)) != "?");
}

}  // namespace

int main() {
  test_offsets();
  test_timings();
  test_decode();
  test_pipe_misc();
  test_m_n();
  test_joiner();
  test_transcoder_writes();
  test_transcoder_enable();
  test_joiner_registers();
  test_modeset();
  if (g_failed) {
    printf("IntelDisplaySklTranscoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklTranscoderTest: all passed\n");
  return 0;
}

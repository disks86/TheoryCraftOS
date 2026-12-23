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

// FAMS (FPO) and SubVP of DCN 3.2 and 4.0.1 (DisplayCore.Sequences.md 6.1, 6.2; AmdDisplayFams): the FAMS_SETUP_FW_CTRL and
// HANDLE_SUBVP_CMD v2 slots byte by byte for a 4K60 SubVP stream beside a 1080p60 DRR stream (values worked out by hand from the
// document's formulas, including the 7.4 quirks), the two-SubVP prefetch balancing, the empty command that disables SubVP, and every
// refusal (each leaves the slot untouched).
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFams.hpp"

using namespace hardware;
using namespace hardware::amd_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using S = AmdDisplayStatus;
using Mode = AmdMclkSwitchMode;

uint32_t le16(const uint8_t* b, uint32_t at) { return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8; }
uint32_t le32(const uint8_t* b, uint32_t at) { return le16(b, at) | le16(b, at + 2) << 16; }
void poison(uint8_t* c) { for (int i = 0; i < 64; ++i) c[i] = 0xCC; }
bool untouched(const uint8_t* c) {
  bool same = true;
  for (int i = 0; i < 64; ++i) same &= c[i] == 0xCC;
  return same;
}

// --- 6.1 -----------------------------------------------------------------------------------------------------------------------------

void test_fams_setup() {
  // Pipes 0 and 1: stream 7 (FPO), ODM split, HUBPs 0 and 1; pipe 2 empty; pipe 3: stream 9 (FPO) alone on HUBP 3; pipe 4 stream 7's MPC
  // split on HUBP 2; pipe 5: stream 4 without FPO.
  AmdFamsPipe p[6];
  p[0] = {true, 7, true, 0, true, 5'940'000, 47'950'000};   // 47.95 Hz -> 48
  p[1] = {true, 7, false, 1, true, 5'940'000, 47'950'000};
  p[3] = {true, 9, true, 3, true, 1'485'000, 40'000'000};   // exactly 40 Hz stays 40
  p[4] = {true, 7, false, 2, true, 5'940'000, 47'950'000};
  p[5] = {true, 4, true, 5, false, 2'700'000, 0};
  AmdFamsSetup setup;
  setup.fams_enabled = true;
  setup.visual_confirm = true;
  setup.pipes = ArrayView<const AmdFamsPipe>(p, 6);
  uint8_t c[64];
  poison(c);
  CHECK(dmub_build_fams_setup(ByteView(c, 64), setup) == S::Ok);
  CHECK(le32(c, 0) == (76u | 0u << 8 | 52u << 24));
  CHECK(c[4] == 1 && c[5] == 1 && le16(c, 6) == 2000);
  // stream 7: master HUBP 0 first, then the splits in pipe order (HUBP 1, then 2); the last pipe of the stream is pipe 4
  CHECK(le32(c, 8) == 5'940'000 && c[12] == 1 && c[13] == 4 && c[14] == 48 && c[15] == 3);
  CHECK(c[16] == 0 && c[17] == 1 && c[18] == 2 && c[19] == 0);
  // stream 9
  CHECK(le32(c, 20) == 1'485'000 && c[24] == 1 && c[25] == 3 && c[26] == 40 && c[27] == 1 && c[28] == 3);
  // the non-FPO stream gets no entry; the rest stays zero
  bool rest = true;
  for (int i = 32; i < 64; ++i) rest &= c[i] == 0;
  CHECK(rest);

  // every stream uses FPO: no stretch margin; disabled: no margin either, the pipe data still describes the FPO streams
  p[5].fpo = false;
  p[5].has_stream = false;
  CHECK(dmub_build_fams_setup(ByteView(c, 64), setup) == S::Ok && le16(c, 6) == 0 && c[4] == 1);
  p[5] = {true, 4, true, 5, false, 2'700'000, 0};
  setup.fams_enabled = false;
  setup.visual_confirm = false;
  CHECK(dmub_build_fams_setup(ByteView(c, 64), setup) == S::Ok && c[4] == 0 && c[5] == 0 && le16(c, 6) == 0 && c[15] == 3);
  setup.fams_enabled = true;

  // no pipes at all: only the flags
  AmdFamsSetup none;
  none.fams_enabled = true;
  CHECK(dmub_build_fams_setup(ByteView(c, 64), none) == S::Ok && c[4] == 1 && le16(c, 6) == 0 && le32(c, 8) == 0);

  // refusals
  poison(c);
  CHECK(dmub_build_fams_setup(ByteView(c, 63), setup) == S::BadArgument);
  AmdFamsPipe hot[1] = {{true, 1, true, 0, true, 1'000'000, 255'000'001}};   // rounds up to 256 Hz
  AmdFamsSetup bad = setup;
  bad.pipes = ArrayView<const AmdFamsPipe>(hot, 1);
  CHECK(dmub_build_fams_setup(ByteView(c, 64), bad) == S::BadArgument);
  hot[0].min_refresh_uhz = 255'000'000;
  CHECK(dmub_build_fams_setup(ByteView(c, 64), bad) == S::Ok && c[14] == 255);
  hot[0].min_refresh_uhz = ~uint64_t(0);   // would wrap if rounded up first
  CHECK(dmub_build_fams_setup(ByteView(c, 64), bad) == S::BadArgument);
  poison(c);
  AmdFamsPipe five[5];
  for (uint8_t i = 0; i < 5; ++i) five[i] = {true, i, true, i, true, 1'000'000, 60'000'000};
  bad.pipes = ArrayView<const AmdFamsPipe>(five, 5);
  CHECK(dmub_build_fams_setup(ByteView(c, 64), bad) == S::BadArgument);
  for (uint8_t i = 0; i < 5; ++i) five[i] = {true, 2, i == 0, i, true, 1'000'000, 60'000'000};   // one stream on five pipes
  CHECK(dmub_build_fams_setup(ByteView(c, 64), bad) == S::BadArgument);
  CHECK(untouched(c));
}

// --- 6.2 -----------------------------------------------------------------------------------------------------------------------------

AmdSubvpPipe uhd_subvp() {
  AmdSubvpPipe p;
  p.mode = Mode::Subvp;
  p.main.main = {5'940'000, 4400, 2250, 2160, 8};
  p.main.phantom = {5'940'000, 4400, 260, 200, 3};
  p.main.stream_src_height = 2160;
  p.main.stream_dst_height = 2160;
  p.main.plane_src_height = 1080;
  p.main.plane_dst_height = 2160;
  p.main.otg_inst = 2;
  p.main.split_pipe = 3;
  p.main.phantom_otg_inst = 4;
  p.main.phantom_split_hubp = 5;
  return p;
}

AmdSubvpPipe hd_vblank(bool drr, uint32_t v_active = 1080) {
  AmdSubvpPipe p;
  p.mode = Mode::Vblank;
  p.vblank.timing = {1'485'000, 2200, 1125, v_active, 4};
  p.vblank.pipe_index = 1;
  p.vblank.vstartup_start = 50;
  p.vblank.drr = drr;
  return p;
}

void test_subvp_values() {
  const AmdSubvpPipe s = uhd_subvp();
  // prefetch (260 - 3) x 4400 x 10^6 / (594 MHz + 15): 1903 us; the MALL region 200 lines: 1481 us
  CHECK(amd_subvp_prefetch_us(s.main.phantom) == 1903);
  CHECK(amd_subvp_lines_us(200, s.main.phantom) == 1481);
  // ceil(15 us x 594 MHz / 4400) = ceil(2.025) = 3
  CHECK(amd_subvp_us_to_lines_ceil(15, s.main.phantom) == 3);
  CHECK(amd_subvp_us_to_lines_ceil(0, s.main.phantom) == 0);
  uint8_t num = 0, den = 0;
  CHECK(amd_subvp_scale_factor(s.main, &num, &den) && num == 1 && den == 2);
  AmdSubvpMainPipe odd = s.main;
  odd.stream_src_height = 1440;   // 1440/2160 x 1080/2160 = 1/3
  CHECK(amd_subvp_scale_factor(odd, &num, &den) && num == 1 && den == 3);
  odd.stream_src_height = 2161;   // 2161/4320 does not reduce into 8 bits
  CHECK(!amd_subvp_scale_factor(odd, &num, &den));
  odd.plane_dst_height = 0;
  CHECK(!amd_subvp_scale_factor(odd, &num, &den));

  // DRR beside it: frame 16666 us, min = (16666 + 1481 + 100) x 148.5 MHz / 2200 = 1231 lines;
  // max: SubVP active 16000, DRR active 16000 -> (16000-1903-15-16000 < 0 -> 0)/2 + 16000 = 16000 against 16000-1903-1481-15 = 12601:
  // 16000 us = 1080 lines, minus 40 = 1040
  AmdSubvpDrrRange r;
  CHECK(amd_subvp_drr_range(s.main, hd_vblank(true).vblank.timing, &r) && r.min_vtotal == 1231 && r.max_vtotal == 1040);
  // a 720-line DRR active: (16000-1903-15-10666)/2 + 10666 = 12374 loses to 12601 us = 850 lines, minus 40 = 810
  CHECK(amd_subvp_drr_range(s.main, hd_vblank(true, 720).vblank.timing, &r) && r.max_vtotal == 810);
  AmdSubvpTiming broken = hd_vblank(true).vblank.timing;
  broken.h_total = 0;
  CHECK(!amd_subvp_drr_range(s.main, broken, &r));
  // products that would wrap 64 bits: a 100 Hz phantom with 16-bit totals beside a 429 GHz DRR clock
  AmdSubvpMainPipe slow = s.main;
  slow.phantom = {1, 0xFFFF, 0xFFFF, 0xFFFF, 0};
  AmdSubvpTiming fast = hd_vblank(true).vblank.timing;
  fast.pixel_clock_100hz = 0xFFFFFFFF;
  CHECK(!amd_subvp_drr_range(slow, fast, &r));

  CHECK(amd_subvp_watermark_a(400'000, 100'000) == 40'000);
  CHECK(amd_subvp_watermark_a(1'000'000, 100'000) == 0xFFFF);
  CHECK(amd_subvp_watermark_a(655'350, 100'000) == 0xFFFF && amd_subvp_watermark_a(655'340, 100'000) == 0xFFFE);
}

void test_subvp_command() {
  const AmdSubvpPipe pipes[2] = {uhd_subvp(), hd_vblank(true)};
  AmdSubvpConfig cfg;
  cfg.pipes = ArrayView<const AmdSubvpPipe>(pipes, 2);
  cfg.pstate_change_ns = 400'000;
  cfg.dchub_ref_khz = 100'000;
  uint8_t c[64];
  poison(c);
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::Ok);
  CHECK(le32(c, 0) == (76u | 2u << 8 | 60u << 24));
  CHECK(le16(c, 4) == 40'000 && c[6] == 30 && c[7] == 20);
  const uint8_t* m = c + 8;
  CHECK(le32(m, 0) == 5'940'000 && le16(m, 4) == 2242 && le16(m, 6) == 82 && le16(m, 8) == 200 && le16(m, 0xA) == 257);
  CHECK(le16(m, 0xC) == 3 && le16(m, 0xE) == 3 && le16(m, 0x10) == 4400 && le16(m, 0x12) == 2250);
  CHECK(m[0x14] == 2 && m[0x15] == 4 && m[0x16] == 1 && m[0x17] == 2 && m[0x18] == 0 && m[0x19] == 3 && m[0x1A] == 5);
  CHECK(m[0x1B] == 2);   // SUBVP
  const uint8_t* v = c + 36;
  CHECK(le32(v, 0) == 1'485'000 && le16(v, 4) == 1121 && le16(v, 6) == 41 && le16(v, 8) == 50 && le16(v, 0xA) == 1125);
  CHECK(le16(v, 0xC) == 2200 && v[0xE] == 1 && v[0xF] == 0);
  CHECK(v[0x10] == 1 && v[0x11] == 4 && le16(v, 0x12) == 1231 && le16(v, 0x14) == 1040 && v[0x16] == 0 && v[0x17] == 100);
  CHECK(v[0x1B] == 3);   // VBLANK

  // without DRR the DRR fields stay zero
  const AmdSubvpPipe plain[2] = {uhd_subvp(), hd_vblank(false)};
  cfg.pipes = ArrayView<const AmdSubvpPipe>(plain, 2);
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::Ok);
  CHECK(c[36 + 0x10] == 0 && c[36 + 0x11] == 0 && le16(c + 36, 0x12) == 0 && le16(c + 36, 0x14) == 0 && c[36 + 0x17] == 0);

  // two SubVP pipes: the second's prefetch (300 - 3 lines: 2199 us) is longer, so the first gets ceil((15 + 296) us) = 42 lines
  AmdSubvpPipe two[2] = {uhd_subvp(), uhd_subvp()};
  two[1].main.phantom.v_total = 300;
  two[1].main.otg_inst = 0;
  two[1].main.split_pipe = kAmdSubvpNoPipe;
  two[1].main.phantom_split_hubp = kAmdSubvpNoPipe;
  cfg.pipes = ArrayView<const AmdSubvpPipe>(two, 2);
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::Ok);
  CHECK(le16(c + 8, 0xC) == 42 && le16(c + 36, 0xC) == 3 && le16(c + 36, 0xA) == 297);
  CHECK(c[36 + 0x19] == 0xF && c[36 + 0x1A] == 0xF && c[36 + 0x1B] == 2);
  // the other way round: the second pipe is the shorter one
  two[0].main.phantom.v_total = 300;
  two[1].main.phantom.v_total = 260;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::Ok && le16(c + 8, 0xC) == 3 && le16(c + 36, 0xC) == 42);
  // equal prefetch: both keep the 15 us lines
  two[0].main.phantom.v_total = 260;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::Ok && le16(c + 8, 0xC) == 3 && le16(c + 36, 0xC) == 3);

  // a single SubVP pipe
  cfg.pipes = ArrayView<const AmdSubvpPipe>(two, 1);
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::Ok && c[8 + 0x1B] == 2 && le32(c, 36) == 0 && c[36 + 0x1B] == 0);

  // no pipes: header only, SubVP off
  poison(c);
  AmdSubvpConfig off;
  off.pstate_change_ns = 400'000;
  off.dchub_ref_khz = 100'000;
  CHECK(dmub_build_subvp(ByteView(c, 64), off) == S::Ok);
  bool zero = le32(c, 0) == (76u | 2u << 8 | 60u << 24);
  for (int i = 4; i < 64; ++i) zero &= c[i] == 0;
  CHECK(zero);
}

void test_subvp_refusals() {
  uint8_t c[64];
  AmdSubvpConfig cfg;
  const AmdSubvpPipe three[3] = {uhd_subvp(), hd_vblank(false), hd_vblank(false)};
  poison(c);
  cfg.pipes = ArrayView<const AmdSubvpPipe>(three, 3);
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  cfg.pipes = ArrayView<const AmdSubvpPipe>(three, 2);
  CHECK(dmub_build_subvp(ByteView(c, 32), cfg) == S::BadArgument);
  // a VBLANK pipe alone
  cfg.pipes = ArrayView<const AmdSubvpPipe>(three + 1, 1);
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  // bad modes and timings
  AmdSubvpPipe p[2] = {uhd_subvp(), hd_vblank(true)};
  cfg.pipes = ArrayView<const AmdSubvpPipe>(p, 2);
  p[1].mode = Mode::Fpo;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[1] = hd_vblank(true);
  p[0].main.main.pixel_clock_100hz = 0;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[0] = uhd_subvp();
  p[0].main.phantom.v_front_porch = 260;   // at v_total
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[0] = uhd_subvp();
  p[0].main.main.v_active = 2243;          // past the blank start 2242
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[0] = uhd_subvp();
  p[0].main.main.v_total = 0x10000;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[0] = uhd_subvp();
  p[0].main.plane_dst_height = 2161;       // a scale factor that does not reduce into 8 bits
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[0] = uhd_subvp();
  p[1].vblank.vstartup_start = 0x10000;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  p[1] = hd_vblank(true);
  p[1].vblank.timing.h_total = 0;
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  // a DRR range beyond 16 bits: a very slow DRR line rate at a long frame
  p[1] = hd_vblank(true);
  p[1].vblank.timing = {100'000'000, 100, 60000, 50000, 4};   // 10 GHz pixel clock, 1 us = 100 lines
  CHECK(dmub_build_subvp(ByteView(c, 64), cfg) == S::BadArgument);
  CHECK(untouched(c));
}

}  // namespace

int main() {
  test_fams_setup();
  test_subvp_values();
  test_subvp_command();
  test_subvp_refusals();
  if (g_failed != 0) {
    printf("AmdDisplayFamsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayFamsTest: passed\n");
  return 0;
}

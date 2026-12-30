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

// The display timings of AmdEvergreenModes: the EDID detailed timing descriptor decode (sizes, sync positions, polarities, the refused
// kinds), the timing list of a whole EDID (base DTDs with the preferred mark, CTA extension DTDs, the established DMT modes, duplicates),
// the sink facts (digital input depth, HDMI vendor block, deep colour, maximum TMDS clock, audio), the DMT fallback and the BIOS panel
// mode; the standard timings (DMT, CVT on EDID 1.4, GTF and its secondary curve before, the aspect codes, the unused codes), the 0xFA
// and 0xF8 descriptors, the CVT 3-byte codes; and, for the untrusted EDID bytes, every truncation and every single-bit flip of a
// two-block EDID with all of these.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdEvergreenBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenModes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTimingFormula.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using amdevgtest::EdidBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

// 1920x1080 at 60 Hz (CTA-861 VIC 16): 148.5 MHz, front porch 88, sync 44, blanking 280; 4, 5, 45; both polarities positive.
EdidBuilder monitor() {
  EdidBuilder e;
  e.base_dtd(0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);
  e.base_dtd(1, 65000, 1024, 24, 136, 320, 768, 3, 6, 38, false, false);   // DMT 1024x768 at 60 Hz
  e.bytes[35] = 0x21;   // established: 640x480 at 60 Hz (bit 2) and 800x600 at 60 Hz (bit 7)
  e.bytes[36] = 0x08;   // 1024x768 at 60 Hz (bit 12): a duplicate of the second DTD
  return e;
}

// A monitor that also names modes by size: standard timings 1280x1024 at 60 Hz (DMT), 1680x1050 at 60 Hz (DMT by CVT), 1600x1000 at
// 60 Hz (CVT on EDID 1.4) and two unused codes; an 0xFA descriptor with 1920x1080 at 60 Hz and 1280x1024 again; an 0xF8 descriptor
// with 1080 lines at 16:9, 60 Hz standard and reduced blanking.
EdidBuilder rich_monitor() {
  EdidBuilder e = monitor();
  const uint8_t standard[16] = {0x81, 0x80, 0xB3, 0x00, 0xA9, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x20, 0x20};
  for (uint32_t i = 0; i < 16; ++i) e.bytes[38 + i] = standard[i];
  uint8_t* fa = &e.bytes[0x36 + 2 * 18];
  for (uint32_t i = 0; i < 18; ++i) fa[i] = 0;
  fa[3] = 0xFA;
  const uint8_t ids[12] = {0xD1, 0xC0, 0x81, 0x80, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
  for (uint32_t i = 0; i < 12; ++i) fa[5 + i] = ids[i];
  fa[17] = 0x0A;
  uint8_t* f8 = &e.bytes[0x36 + 3 * 18];
  for (uint32_t i = 0; i < 18; ++i) f8[i] = 0;
  f8[3] = 0xF8;
  f8[5] = 0x01;
  f8[6] = 0x1B, f8[7] = 0x24, f8[8] = 0x29;   // (539 + 1) x 2 = 1080 lines, 16:9; preferred 60 Hz; 60 Hz standard and reduced
  return e;
}

void test_dtd() {
  std::vector<uint8_t> d(18, 0);
  EdidBuilder::dtd(d, 0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, false);
  DisplayTiming t;
  CHECK(edid_dtd_timing(view(d), &t));
  CHECK(t.clock_khz == 148500 && t.hdisplay == 1920 && t.hsync_start == 2008 && t.hsync_end == 2052 && t.htotal == 2200);
  CHECK(t.vdisplay == 1080 && t.vsync_start == 1084 && t.vsync_end == 1089 && t.vtotal == 1125);
  CHECK(!t.nhsync && t.nvsync && t.sane());
  CHECK(t.refresh_millihz() == 60000);
  const amd_radeon::AtomCrtcTiming c = t.crtc_timing();
  CHECK(c.hblank_end == 2200 && c.vblank_end == 1125 && c.nvsync && !c.nhsync && !c.interlace);
  // The 12-bit and 10-bit fields: a 3840-wide mode with large porches.
  EdidBuilder::dtd(d, 0, 556740, 3840, 300, 400, 1000, 2160, 20, 30, 100, false, false);
  CHECK(edid_dtd_timing(view(d), &t) && t.hdisplay == 3840 && t.hsync_start == 4140 && t.hsync_end == 4540 && t.htotal == 4840);
  CHECK(t.vsync_start == 2180 && t.vsync_end == 2210 && t.vtotal == 2260);
  // Refused: a display descriptor, interlaced, stereo, analog composite, a short slot, a sync past the total.
  std::vector<uint8_t> desc(18, 0);
  desc[3] = 0xFC;
  CHECK(!edid_dtd_timing(view(desc), &t));
  EdidBuilder::dtd(d, 0, 74250, 1920, 88, 44, 280, 540, 2, 5, 22, true, true, 0x80);
  CHECK(!edid_dtd_timing(view(d), &t));
  EdidBuilder::dtd(d, 0, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true, 0x20);
  CHECK(!edid_dtd_timing(view(d), &t));
  EdidBuilder::dtd(d, 0, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  d[17] = 0x00;   // analog composite
  CHECK(!edid_dtd_timing(view(d), &t));
  d[17] = 0x10 | 0x02;   // digital composite: the H polarity only (the V sync is serrated into it)
  CHECK(edid_dtd_timing(view(d), &t) && !t.nhsync && !t.nvsync);
  CHECK(!edid_dtd_timing(ConstByteView(d.data(), 17), &t));
  EdidBuilder::dtd(d, 0, 74250, 1280, 300, 100, 370, 720, 5, 5, 30, true, true);   // sync ends past the total
  CHECK(!edid_dtd_timing(view(d), &t));
  // Sanity limits.
  DisplayTiming bad = fallback_timings()[0];
  bad.hsync_start = bad.hdisplay;
  CHECK(!bad.sane());
  CHECK(DisplayTiming().refresh_millihz() == 0 && !DisplayTiming().sane());
}

void test_edid_list() {
  std::vector<uint8_t> e = monitor().build();
  DisplayTiming list[16];
  uint32_t n = edid_timings(view(e), ArrayView<DisplayTiming>(list, 16));
  CHECK(n == 4);
  CHECK(list[0].hdisplay == 1920 && list[0].preferred);
  CHECK(list[1].hdisplay == 1024 && !list[1].preferred && list[1].nhsync && list[1].nvsync);
  CHECK(list[2].hdisplay == 640 && list[2].clock_khz == 25175 && list[3].hdisplay == 800 && list[3].clock_khz == 40000);
  // A short output list is filled and stops.
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 2)) == 2);
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>()) == 0);
  // A CTA extension's DTDs follow the base block's; one with a bad checksum is skipped.
  EdidBuilder m = monitor();
  m.add_cta(true);
  m.cta_dtd(74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  m.cta_dtd(148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);   // the same as the preferred one: left out
  e = m.build();
  n = edid_timings(view(e), ArrayView<DisplayTiming>(list, 16));
  CHECK(n == 5 && list[2].hdisplay == 1280 && list[2].vdisplay == 720);
  e[200] ^= 1;
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 16)) == 4);
  // Only the base block given: the extension count is not trusted past the bytes there are.
  e = m.build();
  CHECK(edid_timings(ConstByteView(e.data(), 128), ArrayView<DisplayTiming>(list, 16)) == 4);
  // A base block with a bad header or checksum is no EDID.
  e = monitor().build();
  e[1] = 0;
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 16)) == 0);
  e = monitor().build();
  e[60] ^= 0x40;
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 16)) == 0);
  // Established bits without a DMT mode (720x400, 640x480 at 67 Hz, 832x624, 1024x768 interlaced).
  DisplayTiming t;
  CHECK(!established_timing(0, &t) && !established_timing(1, &t) && !established_timing(3, &t) && !established_timing(10, &t) &&
        !established_timing(11, &t) && !established_timing(16, &t));
  for (uint32_t bit : {2u, 4u, 5u, 6u, 7u, 8u, 9u, 12u, 13u, 14u, 15u}) CHECK(established_timing(bit, &t) && t.sane());
  CHECK(established_timing(15, &t) && t.hdisplay == 1280 && t.vdisplay == 1024 && t.refresh_millihz() / 1000 == 75);
}

void test_standard_timings() {
  EdidFormulaRules v14;
  v14.revision = 4;
  DisplayTiming t;
  // DMT first: 1280x1024 (5:4), 1920x1080 (16:9), 1024x768 (4:3) at 60 Hz, 800x600 at 85 Hz.
  CHECK(edid_standard_timing(0x81, 0x80, v14, &t) && t.hdisplay == 1280 && t.vdisplay == 1024 && t.clock_khz == 108000);
  CHECK(edid_standard_timing(0xD1, 0xC0, v14, &t) && t.vdisplay == 1080 && t.clock_khz == 148500);
  CHECK(edid_standard_timing(0x61, 0x40, v14, &t) && t.hdisplay == 1024 && t.vdisplay == 768 && t.clock_khz == 65000);
  CHECK(edid_standard_timing(0x45, 0x59, v14, &t) && t.hdisplay == 800 && t.clock_khz == 56250);
  // 16:10 from EDID 1.3 on: 1680x1050 is a CVT-defined DMT mode.
  CHECK(edid_standard_timing(0xB3, 0x00, v14, &t) && t.vdisplay == 1050 && t.clock_khz == 146250);
  // Not DMT: CVT on EDID 1.4.
  DisplayTiming c;
  CHECK(edid_standard_timing(0xA9, 0x00, v14, &t) && t.hdisplay == 1600 && t.vdisplay == 1000);
  CHECK(cvt_timing(1600, 1000, 60, CvtAspect::R16x10, CvtBlanking::Standard, &c) && t.same(c));
  CHECK(edid_standard_timing(0x61, 0x45, v14, &t) && t.vdisplay == 768 && t.refresh_millihz() / 1000 == 64);   // 65 Hz: CVT
  // EDID 1.3 without "default GTF": DMT only.
  EdidFormulaRules v13;
  v13.revision = 3;
  CHECK(edid_standard_timing(0x81, 0x80, v13, &t) && t.clock_khz == 108000);
  CHECK(!edid_standard_timing(0xA9, 0x00, v13, &t));
  // With it: GTF, on the default curve or, at and above its start frequency, the secondary one.
  v13.gtf = true;
  DisplayTiming g;
  CHECK(edid_standard_timing(0xA9, 0x00, v13, &t) && gtf_timing(1600, 1000, 60, GtfParameters(), &g) && t.same(g));
  v13.secondary_gtf = true;
  v13.secondary.c_x2 = 100, v13.secondary.m = 800, v13.secondary.k = 100, v13.secondary.j_x2 = 50;
  v13.secondary_start_hz = gtf_line_rate_hz(1000, 60);
  DisplayTiming g2;
  CHECK(edid_standard_timing(0xA9, 0x00, v13, &t) && gtf_timing(1600, 1000, 60, v13.secondary, &g2) && t.same(g2) && !t.same(g));
  v13.secondary_start_hz += 1;   // just above: the default curve
  CHECK(edid_standard_timing(0xA9, 0x00, v13, &t) && t.same(g));
  // Before EDID 1.3 the aspect code 00 is 1:1.
  EdidFormulaRules v12;
  v12.revision = 2;
  v12.gtf = true;
  CHECK(edid_standard_timing(0x61, 0x00, v12, &t) && t.hdisplay == 1024 && t.vdisplay == 1024);
  // Unused codes.
  CHECK(!edid_standard_timing(0x01, 0x01, v14, &t) && !edid_standard_timing(0x00, 0x00, v14, &t) &&
        !edid_standard_timing(0x20, 0x20, v14, &t) && !edid_standard_timing(0x00, 0x40, v14, &t));
  // The largest code: 2288 wide at 123 Hz, 16:9.
  CHECK(edid_standard_timing(0xFF, 0xFF, v14, &t) && t.hdisplay == 2288 && t.vdisplay == 1287 && t.sane());
}

void test_formula_rules() {
  EdidBuilder e = rich_monitor();
  std::vector<uint8_t> b = e.build();
  EdidFormulaRules r = edid_formula_rules(view(b));
  CHECK(r.revision == 4 && !r.gtf && !r.secondary_gtf);
  // EDID 1.3 with "default GTF" and a range-limits descriptor carrying a secondary curve (start 2 x 40 kHz).
  e.bytes[19] = 3;
  e.bytes[24] |= 1;
  uint8_t* fd = &e.bytes[0x36 + 2 * 18];
  for (uint32_t i = 0; i < 18; ++i) fd[i] = 0;
  fd[3] = 0xFD;
  fd[5] = 50, fd[6] = 75, fd[7] = 30, fd[8] = 80, fd[9] = 17;
  fd[10] = 0x02, fd[12] = 40, fd[13] = 100, fd[14] = 0x20, fd[15] = 0x03, fd[16] = 100, fd[17] = 50;
  b = e.build();
  r = edid_formula_rules(view(b));
  CHECK(r.revision == 3 && r.gtf && r.secondary_gtf && r.secondary_start_hz == 80000);
  CHECK(r.secondary.c_x2 == 100 && r.secondary.m == 800 && r.secondary.k == 100 && r.secondary.j_x2 == 50);
  // Range limits only (byte 10 = 0x01): no secondary curve. EDID 1.4 ignores the GTF bit.
  e.bytes[0x36 + 2 * 18 + 10] = 0x01;
  b = e.build();
  CHECK(!edid_formula_rules(view(b)).secondary_gtf);
  e.bytes[19] = 4;
  b = e.build();
  CHECK(!edid_formula_rules(view(b)).gtf);
  // A version other than 1, or a short view: the defaults.
  b[18] = 2;
  CHECK(edid_formula_rules(view(b)).revision == 0);
  CHECK(edid_formula_rules(ConstByteView(b.data(), 127)).revision == 0);
}

void test_cvt_codes() {
  DisplayTiming modes[5];
  const ArrayView<DisplayTiming> out(modes, 5);
  // 1080 lines at 16:9 (1920), 60 Hz standard and reduced.
  const uint8_t code[3] = {0x1B, 0x24, 0x29};
  CHECK(edid_cvt_code_timings(ConstByteView(code, 3), out) == 2);
  CHECK(modes[0].hdisplay == 1920 && modes[0].vdisplay == 1080 && modes[0].clock_khz == 173000 && modes[0].nhsync);
  CHECK(modes[1].hdisplay == 1920 && modes[1].clock_khz == 138500 && !modes[1].nhsync && modes[1].nvsync);
  // Every rate, 768 lines at 4:3 (1024), 16:10 (1228 rounded to 1224 by CVT) and 15:9 (1280).
  const uint8_t all[3] = {0x7F, 0x10, 0x5F};   // (0x17F + 1) x 2 = 768
  CHECK(edid_cvt_code_timings(ConstByteView(all, 3), out) == 5);
  CHECK(modes[0].hdisplay == 1024 && modes[0].refresh_millihz() / 1000 == 49 && modes[1].refresh_millihz() / 1000 == 59);
  CHECK(modes[2].refresh_millihz() / 1000 == 74 && modes[3].refresh_millihz() / 1000 == 84 && modes[4].htotal == 1024 + 160);
  const uint8_t wide[3] = {0x7F, 0x18, 0x08};
  CHECK(edid_cvt_code_timings(ConstByteView(wide, 3), out) == 1 && modes[0].hdisplay == 1224);
  const uint8_t r15x9[3] = {0x7F, 0x1C, 0x08};
  CHECK(edid_cvt_code_timings(ConstByteView(r15x9, 3), out) == 1 && modes[0].hdisplay == 1280 &&
        modes[0].vsync_end - modes[0].vsync_start == 7);
  // A short output list stops; unused, reserved bits, short views.
  CHECK(edid_cvt_code_timings(ConstByteView(all, 3), ArrayView<DisplayTiming>(modes, 2)) == 2);
  const uint8_t unused[3] = {0, 0, 0}, reserved1[3] = {0x7F, 0x11, 0x08}, reserved2[3] = {0x7F, 0x10, 0x88};
  CHECK(edid_cvt_code_timings(ConstByteView(unused, 3), out) == 0);
  CHECK(edid_cvt_code_timings(ConstByteView(reserved1, 3), out) == 0 && edid_cvt_code_timings(ConstByteView(reserved2, 3), out) == 0);
  CHECK(edid_cvt_code_timings(ConstByteView(code, 2), out) == 0);
  // No rate bit: no mode. The largest code (8192 lines at 16:9) either fits or is refused, never wraps.
  const uint8_t none[3] = {0x1B, 0x24, 0x20}, big[3] = {0xFF, 0xF4, 0x1F};
  CHECK(edid_cvt_code_timings(ConstByteView(none, 3), out) == 0);
  const uint32_t n = edid_cvt_code_timings(ConstByteView(big, 3), out);
  for (uint32_t i = 0; i < n; ++i) CHECK(modes[i].sane() && modes[i].vdisplay == 8192);
}

void test_rich_list() {
  const std::vector<uint8_t> e = rich_monitor().build();
  DisplayTiming list[24];
  const uint32_t n = edid_timings(view(e), ArrayView<DisplayTiming>(list, 24));
  // DTDs 1920x1080 (preferred), 1024x768; established 640x480, 800x600 (1024x768 a duplicate); standard 1280x1024, 1680x1050,
  // 1600x1000; descriptor 1920x1080 at 148.5 MHz is the preferred DTD's duplicate, 1280x1024 again; CVT 1920x1080 standard and reduced.
  CHECK(n == 9);
  CHECK(list[0].preferred && list[0].hdisplay == 1920 && list[0].clock_khz == 148500);
  CHECK(list[4].hdisplay == 1280 && list[4].vdisplay == 1024 && list[5].hdisplay == 1680 && list[6].hdisplay == 1600);
  CHECK(list[7].hdisplay == 1920 && list[7].clock_khz == 173000 && list[8].clock_khz == 138500);
  for (uint32_t i = 1; i < n; ++i) CHECK(!list[i].preferred && list[i].sane());
  // A CVT descriptor of another version is not read; nor one with a nonzero byte 0-2.
  EdidBuilder m = rich_monitor();
  m.bytes[0x36 + 3 * 18 + 5] = 2;
  std::vector<uint8_t> b = m.build();
  CHECK(edid_timings(view(b), ArrayView<DisplayTiming>(list, 24)) == 7);
  m = rich_monitor();
  m.bytes[0x36 + 2 * 18 + 2] = 1;   // the 0xFA slot is now neither a descriptor nor a DTD (clock 0)
  b = m.build();
  CHECK(edid_timings(view(b), ArrayView<DisplayTiming>(list, 24)) == 9);   // its modes were duplicates anyway
  // The list stops when full, in the middle of the formula modes.
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 6)) == 6);
  CHECK(edid_timings(view(e), ArrayView<DisplayTiming>(list, 8)) == 8);
}

void test_sink_facts() {
  EdidSinkFacts f;
  std::vector<uint8_t> e = monitor().build();
  CHECK(edid_sink_facts(view(e), &f) && f.digital && f.bpc == 8 && !f.hdmi && !f.audio && f.max_tmds_khz == 0);
  EdidBuilder m = monitor();
  m.bytes[20] = 0xB5;   // 10 bits per colour
  m.add_cta(true, true, 300);
  e = m.build();
  CHECK(edid_sink_facts(view(e), &f) && f.bpc == 10 && f.hdmi && f.audio && f.deep_colour_30 && f.max_tmds_khz == 300000);
  // An analog EDID 1.3: no depth.
  EdidBuilder a(false);
  a.bytes[19] = 3;
  e = a.build();
  CHECK(edid_sink_facts(view(e), &f) && !f.digital && f.bpc == 0);
  // A vendor block running past the collection ends the walk; a bad extension checksum hides the HDMI block.
  m = monitor();
  m.add_cta(true);
  m.cta[4] = 0x7F;   // length 31 past byte 2
  e = m.build();
  CHECK(edid_sink_facts(view(e), &f) && !f.hdmi);
  m = monitor();
  m.add_cta(true);
  e = m.build();
  e[130] ^= 0x10;
  CHECK(edid_sink_facts(view(e), &f) && !f.hdmi);
  CHECK(!edid_sink_facts(ConstByteView(e.data(), 127), &f));
}

void test_fallback_and_panel() {
  const ArrayView<const DisplayTiming> f = fallback_timings();
  CHECK(f.size() == 3 && f[0].hdisplay == 640 && f[1].hdisplay == 800 && f[2].hdisplay == 1024);
  for (const DisplayTiming& t : f) CHECK(t.sane() && t.refresh_millihz() > 59000 && t.refresh_millihz() < 61000);
  amd_atom::AtomMode m;
  m.clock_khz = 71000;
  m.hdisplay = 1280, m.hsync_start = 1328, m.hsync_end = 1360, m.htotal = 1440;
  m.vdisplay = 800, m.vsync_start = 803, m.vsync_end = 809, m.vtotal = 823;
  m.nvsync = true;
  DisplayTiming t = timing_of(m);
  CHECK(t.sane() && t.preferred && t.nvsync && !t.nhsync && t.htotal == 1440);
  m.interlace = true;
  CHECK(!timing_of(m).sane());
}

// Untrusted input: every prefix and every single-bit flip of a two-block EDID gives only sane timings and never reads out of bounds
// (ASan watches the reads).
void test_truncation_and_flips() {
  EdidBuilder m = rich_monitor();
  m.add_cta(true, true, 340);
  m.cta_dtd(74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  const std::vector<uint8_t> e = m.build();
  DisplayTiming list[24];
  EdidSinkFacts f;
  for (size_t len = 0; len <= e.size(); ++len) {
    std::vector<uint8_t> cut(e.begin(), e.begin() + static_cast<long>(len));   // its own allocation: ASan sees an overrun
    const uint32_t n = edid_timings(view(cut), ArrayView<DisplayTiming>(list, 24));
    CHECK(len >= 128 || n == 0);
    for (uint32_t i = 0; i < n; ++i) CHECK(list[i].sane());
    (void)edid_sink_facts(view(cut), &f);
  }
  uint32_t still_valid = 0;
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = e;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const uint32_t n = edid_timings(view(flipped), ArrayView<DisplayTiming>(list, 24));
      for (uint32_t i = 0; i < n; ++i) CHECK(list[i].sane());
      if (edid_sink_facts(view(flipped), &f)) ++still_valid;
      // A flip in the base block breaks its checksum: nothing is taken from it.
      if (byte < 128) CHECK(n == 0);
    }
  }
  CHECK(still_valid == 128 * 8);   // flips in the extension leave the base block's facts
}

}  // namespace

int main() {
  test_dtd();
  test_edid_list();
  test_standard_timings();
  test_formula_rules();
  test_cvt_codes();
  test_rich_list();
  test_sink_facts();
  test_fallback_and_panel();
  test_truncation_and_flips();
  if (g_failed) {
    printf("AmdEvergreenModesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenModesTest: all passed\n");
  return 0;
}

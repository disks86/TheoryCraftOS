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

// The timing formulas of AmdEvergreenTimingFormula against the published results of the VESA formulas (the CVT and GTF modes of the
// common sizes, as the VESA spreadsheets and the cvt/gtf tools print them), the CVT-defined DMT modes, the explicit DMT table, and the
// inputs the formulas refuse; plus a sweep over sizes and rates checking that every mode is sane and runs at the requested rate.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTimingFormula.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool is(const DisplayTiming& t, uint32_t clock, uint16_t h, uint16_t hss, uint16_t hse, uint16_t ht, uint16_t v, uint16_t vss,
        uint16_t vse, uint16_t vt) {
  const bool ok = t.clock_khz == clock && t.hdisplay == h && t.hsync_start == hss && t.hsync_end == hse && t.htotal == ht &&
                  t.vdisplay == v && t.vsync_start == vss && t.vsync_end == vse && t.vtotal == vt;
  if (!ok) {
    printf("  got %u  %u %u %u %u  %u %u %u %u\n", t.clock_khz, t.hdisplay, t.hsync_start, t.hsync_end, t.htotal, t.vdisplay,
           t.vsync_start, t.vsync_end, t.vtotal);
  }
  return ok;
}

DisplayTiming cvt(uint32_t w, uint32_t h, uint32_t hz, CvtAspect a, CvtBlanking b = CvtBlanking::Standard) {
  DisplayTiming t;
  CHECK(cvt_timing(w, h, hz, a, b, &t));
  return t;
}

void test_cvt_standard() {
  // 8 % of 800 is 64 exactly; floating-point tools that round 0.08 x 800 down print a 56-pixel sync (664) instead.
  CHECK(is(cvt(640, 480, 60, CvtAspect::R4x3), 23750, 640, 656, 720, 800, 480, 483, 487, 500));
  CHECK(is(cvt(1024, 768, 60, CvtAspect::R4x3), 63500, 1024, 1072, 1176, 1328, 768, 771, 775, 798));
  CHECK(is(cvt(1280, 768, 60, CvtAspect::R15x9), 79500, 1280, 1344, 1472, 1664, 768, 771, 778, 798));
  CHECK(is(cvt(1280, 800, 60, CvtAspect::R16x10), 83500, 1280, 1352, 1480, 1680, 800, 803, 809, 831));
  CHECK(is(cvt(1400, 1050, 60, CvtAspect::R4x3), 121750, 1400, 1488, 1632, 1864, 1050, 1053, 1057, 1089));
  CHECK(is(cvt(1440, 900, 60, CvtAspect::R16x10), 106500, 1440, 1520, 1672, 1904, 900, 903, 909, 934));
  CHECK(is(cvt(1680, 1050, 60, CvtAspect::R16x10), 146250, 1680, 1784, 1960, 2240, 1050, 1053, 1059, 1089));
  CHECK(is(cvt(1920, 1080, 60, CvtAspect::R16x9), 173000, 1920, 2048, 2248, 2576, 1080, 1083, 1088, 1120));
  CHECK(is(cvt(1920, 1200, 60, CvtAspect::R16x10), 193250, 1920, 2056, 2256, 2592, 1200, 1203, 1209, 1245));
  CHECK(is(cvt(2560, 1600, 60, CvtAspect::R16x10), 348500, 2560, 2752, 3032, 3504, 1600, 1603, 1609, 1658));
  const DisplayTiming t = cvt(1680, 1050, 60, CvtAspect::R16x10);
  CHECK(t.nhsync && !t.nvsync && !t.preferred);
  // The width is rounded down to the 8-pixel cell; the aspect gives the sync width (5:4 7 lines, any other 10).
  CHECK(cvt(1366, 768, 60, CvtAspect::R16x9).hdisplay == 1360);
  CHECK(cvt(1280, 1024, 60, CvtAspect::R5x4).vsync_end - cvt(1280, 1024, 60, CvtAspect::R5x4).vsync_start == 7);
  CHECK(cvt(1000, 1000, 60, CvtAspect::Other).vsync_end - cvt(1000, 1000, 60, CvtAspect::Other).vsync_start == 10);
  CHECK(cvt_vsync_lines(CvtAspect::R16x9) == 5 && cvt_vsync_lines(static_cast<CvtAspect>(9)) == 10);
  // The 20 % duty-cycle floor: 640x480 at 60 Hz has an ideal duty cycle of 19.99 %, so its blank is a quarter of the width (160, not
  // the 144 the ideal cycle gives); at 240 Hz the cycle is 27.7 % and the blank follows it.
  CHECK(cvt(640, 480, 60, CvtAspect::R4x3).htotal == 800);
  CHECK(cvt(640, 480, 240, CvtAspect::R4x3).htotal == 880);
}

void test_cvt_reduced() {
  const CvtBlanking rb = CvtBlanking::Reduced;
  CHECK(is(cvt(1920, 1200, 60, CvtAspect::R16x10, rb), 154000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1235));
  CHECK(is(cvt(1680, 1050, 60, CvtAspect::R16x10, rb), 119000, 1680, 1728, 1760, 1840, 1050, 1053, 1059, 1080));
  CHECK(is(cvt(1920, 1080, 60, CvtAspect::R16x9, rb), 138500, 1920, 1968, 2000, 2080, 1080, 1083, 1088, 1111));
  CHECK(is(cvt(2560, 1600, 60, CvtAspect::R16x10, rb), 268500, 2560, 2608, 2640, 2720, 1600, 1603, 1609, 1646));
  const DisplayTiming t = cvt(1920, 1200, 60, CvtAspect::R16x10, rb);
  CHECK(!t.nhsync && t.nvsync);
  // A short mode gets at least front porch + sync + 6 lines of blank.
  const DisplayTiming small = cvt(640, 60, 24, CvtAspect::R4x3, rb);
  CHECK(small.vtotal - small.vdisplay == 3 + 4 + 6 && small.vsync_start == 63 && small.vsync_end == 67);
  // A mode so small that its clock rounds down to 0 is refused.
  DisplayTiming t0;
  CHECK(!cvt_timing(64, 8, 30, CvtAspect::R4x3, rb, &t0));
}

DisplayTiming gtf(uint32_t w, uint32_t h, uint32_t hz, const GtfParameters& p = GtfParameters()) {
  DisplayTiming t;
  CHECK(gtf_timing(w, h, hz, p, &t));
  return t;
}

void test_gtf() {
  CHECK(is(gtf(640, 480, 60), 23856, 640, 656, 720, 800, 480, 481, 484, 497));
  CHECK(is(gtf(1024, 768, 60), 64109, 1024, 1080, 1184, 1344, 768, 769, 772, 795));
  CHECK(is(gtf(1920, 1080, 60), 172798, 1920, 2040, 2248, 2576, 1080, 1081, 1084, 1118));
  CHECK(gtf(1024, 768, 60).nhsync && !gtf(1024, 768, 60).nvsync);
  CHECK(gtf_line_rate_hz(768, 60) == 47700 && gtf_line_rate_hz(0, 60) == 0);
  // The width is rounded to the nearest cell.
  CHECK(gtf(1020, 768, 60).hdisplay == 1024 && gtf(1019, 768, 60).hdisplay == 1016);
  // A secondary curve (C 50 %, M 800, K 100, J 25 %) gives a wider blank at the same line rate.
  GtfParameters p;
  p.c_x2 = 100, p.m = 800, p.k = 100, p.j_x2 = 50;
  const DisplayTiming s = gtf(1920, 1080, 60, p);
  CHECK(s.vtotal == 1118 && s.htotal > 2576 && s.sane());
  // Curves whose duty cycle is not between 0 and 100 % are refused.
  DisplayTiming t;
  GtfParameters zero;
  zero.c_x2 = 0, zero.j_x2 = 0;
  CHECK(!gtf_timing(1024, 768, 60, zero, &t));
  GtfParameters full;
  full.c_x2 = 255, full.j_x2 = 255, full.k = 255, full.m = 0;
  CHECK(!gtf_timing(1024, 768, 60, full, &t));
}

void test_refused() {
  DisplayTiming t;
  for (CvtBlanking b : {CvtBlanking::Standard, CvtBlanking::Reduced}) {
    CHECK(!cvt_timing(0, 480, 60, CvtAspect::R4x3, b, &t));
    CHECK(!cvt_timing(7, 480, 60, CvtAspect::R4x3, b, &t));
    CHECK(!cvt_timing(640, 0, 60, CvtAspect::R4x3, b, &t));
    CHECK(!cvt_timing(640, 480, 0, CvtAspect::R4x3, b, &t));
    CHECK(!cvt_timing(640, 480, 241, CvtAspect::R4x3, b, &t));
    CHECK(!cvt_timing(640, 8193, 60, CvtAspect::R4x3, b, &t));
    CHECK(!cvt_timing(16385, 480, 60, CvtAspect::R4x3, b, &t));
  }
  // The largest a CVT code names, 8192 lines at 16:9, does not fit the 16-bit totals at 85 Hz... but it does at 50: either way, no
  // overflow and a sane result or a refusal.
  if (cvt_timing(14563, 8192, 85, CvtAspect::R16x9, CvtBlanking::Standard, &t)) CHECK(t.sane());
  CHECK(!gtf_timing(0, 768, 60, GtfParameters(), &t));
  CHECK(!gtf_timing(1024, 768, 0, GtfParameters(), &t));
  CHECK(!gtf_timing(1024, 0, 60, GtfParameters(), &t));
  // Too few lines for GTF's 3-line sync after its back porch.
  CHECK(!gtf_timing(64, 8192, 1, GtfParameters(), &t) || t.sane());
}

void test_dmt() {
  DisplayTiming t;
  // Explicit DMT timings.
  CHECK(dmt_timing(1280, 1024, 60, &t) && is(t, 108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066) && !t.nhsync && !t.nvsync);
  CHECK(dmt_timing(1920, 1080, 60, &t) && is(t, 148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125));
  CHECK(dmt_timing(1792, 1344, 60, &t) && t.nhsync && !t.nvsync);
  CHECK(dmt_timing(1600, 900, 60, &t) && t.htotal == 1800 && t.vtotal == 1000);
  // DMT modes defined by CVT.
  CHECK(dmt_timing(1680, 1050, 60, &t) && is(t, 146250, 1680, 1784, 1960, 2240, 1050, 1053, 1059, 1089));
  CHECK(dmt_timing(1440, 900, 75, &t) && t.sane() && t.refresh_millihz() / 1000 == 74);   // CVT's 75 Hz runs at 74.98 Hz
  CHECK(dmt_timing(2560, 1600, 85, &t) && t.sane());
  // Not DMT modes.
  CHECK(!dmt_timing(1680, 1050, 70, &t) && !dmt_timing(1000, 1000, 60, &t) && !dmt_timing(1024, 768, 59, &t));
  // Every DMT mode runs within 1 Hz of its nominal rate and is sane; and every size at a rate the table has is found.
  struct Probe {
    uint16_t w, h;
    uint8_t hz;
  };
  const Probe probes[] = {{640, 480, 60}, {640, 480, 72}, {640, 480, 75}, {640, 480, 85}, {800, 600, 56}, {800, 600, 60},
                          {800, 600, 72}, {800, 600, 75}, {800, 600, 85}, {1024, 768, 60}, {1024, 768, 70}, {1024, 768, 75},
                          {1024, 768, 85}, {1152, 864, 75}, {1280, 720, 60}, {1280, 960, 60}, {1280, 960, 85}, {1280, 1024, 60},
                          {1280, 1024, 75}, {1280, 1024, 85}, {1360, 768, 60}, {1600, 900, 60}, {1600, 1200, 60}, {1600, 1200, 65},
                          {1600, 1200, 70}, {1600, 1200, 75}, {1600, 1200, 85}, {1792, 1344, 60}, {1792, 1344, 75}, {1856, 1392, 60},
                          {1856, 1392, 75}, {1920, 1080, 60}, {1920, 1440, 60}, {1920, 1440, 75}, {1280, 768, 60}, {1280, 768, 75},
                          {1280, 768, 85}, {1280, 800, 60}, {1280, 800, 75}, {1280, 800, 85}, {1400, 1050, 60}, {1400, 1050, 75},
                          {1400, 1050, 85}, {1440, 900, 60}, {1440, 900, 85}, {1680, 1050, 75}, {1680, 1050, 85}, {1920, 1200, 60},
                          {1920, 1200, 75}, {1920, 1200, 85}, {2560, 1600, 60}, {2560, 1600, 75}};
  for (const Probe& p : probes) {
    DisplayTiming m;
    CHECK(dmt_timing(p.w, p.h, p.hz, &m));
    CHECK(m.sane() && m.hdisplay == p.w && m.vdisplay == p.h);
    const int32_t delta = static_cast<int32_t>(m.refresh_millihz()) - static_cast<int32_t>(p.hz) * 1000;
    CHECK(delta > -1000 && delta < 1000);
  }
}

// Sizes from 480 to 4096 lines (in steps) at rates from 24 to 240 Hz: both formulas give sane timings at the requested rate (CVT
// below it by at most the 250 kHz clock step, under 2.5 % at these sizes; GTF to within its 1 kHz clock rounding).
void test_sweep() {
  uint32_t checked = 0;
  for (uint32_t h = 480; h <= 4096; h += 52) {
    for (uint32_t hz = 24; hz <= 240; hz += 7) {
      const uint32_t w = h * 16 / 9;
      DisplayTiming t;
      for (CvtBlanking b : {CvtBlanking::Standard, CvtBlanking::Reduced}) {
        if (!cvt_timing(w, h, hz, CvtAspect::R16x9, b, &t)) continue;
        CHECK(t.sane());
        // The clock step makes the rate fall up to 250 kHz short of the request.
        const uint64_t want = uint64_t{hz} * 1000;
        const uint64_t got = t.refresh_millihz();
        CHECK(got <= want + 1 && got + want / 40 >= want);
        ++checked;
      }
      if (gtf_timing(w, h, hz, GtfParameters(), &t)) {
        CHECK(t.sane());
        const int64_t delta = static_cast<int64_t>(t.refresh_millihz()) - int64_t{hz} * 1000;
        CHECK(delta > -100 && delta < 100);
        ++checked;
      }
    }
  }
  CHECK(checked > 5000);
}

}  // namespace

int main() {
  test_cvt_standard();
  test_cvt_reduced();
  test_gtf();
  test_refused();
  test_dmt();
  test_sweep();
  if (g_failed) {
    printf("AmdEvergreenTimingFormulaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenTimingFormulaTest: all passed\n");
  return 0;
}

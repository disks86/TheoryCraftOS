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

// The DisplayPort transfer-unit computation (DisplayMdpDpu.Algorithms.md section 4) against an independent long double evaluation of
// the same section written here from the text (not from the unit), over common modes, every link rate and lane count; plus the
// register packing, the 4:2:0 / 4:2:2 / FEC inputs and the rejected inputs.
#include <math.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpTu.hpp"

using namespace hardware::qcom_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Model {
  bool ok = false;
  uint32_t tu = 0, valid = 0, delay = 0, upper = 0, lower = 0;
  bool bme = false;
};

using F = long double;
F cl(F x) { return ceill(x); }
// The document's arithmetic is 32.32 fixed point: every quotient and every product of fractions is cut to a multiple of 2^-32.
F q(F x) { return floorl(x * 4294967296.0L) / 4294967296.0L; }
long long cnt(F x) { const long long i = static_cast<long long>(floorl(x)); return i + ((x - i) > 0.99998L ? 1 : 0); }

Model model(uint32_t rate_khz, uint32_t pixel_khz, uint32_t hactive_in, uint32_t htotal, uint32_t lanes, uint32_t bpp_in, int enc, bool fec) {
  Model m;
  F lclk = q(rate_khz / 1000.0L), pclk = q(pixel_khz / 1000.0L);
  long long hactive = hactive_in, hporch = htotal - hactive_in, bpp = bpp_in;
  if (enc == 1) bpp = bpp * 2 / 3;
  if (enc == 2) { pclk = q(pclk / 2); hactive /= 2; hporch /= 2; }
  if (fec) lclk = q(lclk * q(0.976L));
  const long long margin0 = static_cast<long long>(cl(q(4 * lclk / pclk)));
  F ratio = q(q(q(pclk * bpp / 8) / lanes) / lclk);
  const F orig = ratio;
  if (orig > 1) return m;
  if (hactive % lanes != 0 && floorl(ratio) == 0) ratio = q(ratio * q(1.001L));
  if (floorl(ratio) >= 1) ratio = 1;
  F best = 1000; uint32_t tud = 32;
  for (uint32_t tu = 32; tu <= 64; ++tu) { F e = cl(ratio * tu) - ratio * tu; if (e < best - 1e-12L) { best = e; tud = tu; } }
  long long valid = static_cast<long long>(cl(ratio * tud));
  const F bytes = q(static_cast<F>(hactive * bpp) / 8);
  const long long ntus = cnt(q(bytes / valid));
  const bool even_legacy = ntus % lanes == 0;
  F ex = (valid - orig * tud) * (ntus + 1);
  long long eb = ex > 0 ? static_cast<long long>(cl(ex)) : 0;
  long long ep = static_cast<long long>(cl(q(eb * 8.0L / bpp)));
  long long el = static_cast<long long>(cl(q(ep * lclk / pclk)));
  long long delay = el + (tud - valid) + margin0;
  const F hbp = q((hporch - 4) / pclk), dt = q(delay / lclk);
  const bool viol = hbp < dt || q(hactive / pclk) < dt;
  F diff = fabsl(valid - ratio * tud);
  if (diff < 0xffff / 4294967296.0L) diff = 0;
  bool bme = false, even_bf = false; uint32_t up = 0, lo = 0;
  if (diff != 0 || viol) {
    const long long nsym = static_cast<long long>(cl(bytes));
    for (int x = 4; x >= 1; --x) {
      bool seen = false; F err = 1000;
      const long long margin = static_cast<long long>(cl(q(x * lclk / pclk)));
      for (uint32_t tu = 32; tu <= 64; ++tu) {
        const long long nvb = static_cast<long long>(cl(ratio * tu));
        for (uint32_t u = 1; u <= 15; ++u) for (uint32_t l = 1; l <= 15; ++l) {
          const F avg = q(static_cast<F>(u * nvb + l * (nvb - 1)) / (u + l));
          const long long nt = cnt(q(bytes / avg));
          const F rpl = q((nsym - nt * avg) / lanes), lp = q(rpl / tu);
          const long long tpl = nt / lanes, paired = tpl / (u + l), rem = tpl - paired * (u + l);
          const long long ru = rem < u ? rem : u, rl = rem - ru;
          const long long tv = paired * (u * nvb + l * (nvb - 1)) + ru * nvb + rl * (nvb - 1);
          const F den = rpl != 0 ? tpl + lp : static_cast<F>(tpl);
          if (den <= 0) continue;
          const F eff = q((tv + rpl) / den);
          const F nn = eff - ratio * tu, n = avg - ratio * tu;
          const bool even = nt % lanes == 0;
          const long long nti = static_cast<long long>(cl(q(bytes / avg)));
          const F e1 = (avg - orig * tu) * nti, e2 = static_cast<F>(u) * lanes * (nvb - orig * tu);
          const long long b = (e1 > 0 ? static_cast<long long>(cl(e1)) : 0) + (e2 > 0 ? static_cast<long long>(cl(e2)) : 0);
          const long long pc = static_cast<long long>(cl(q(b * 8.0L / bpp))), lc = static_cast<long long>(cl(q(pc * lclk / pclk)));
          const long long d = lc + (tu - nvb + 1) + margin;
          if ((even || (!even_bf && !even_legacy)) && n >= 0 && nn >= 0 && nn < err && (nn < diff || viol) && nvb - 1 > 0 && hbp >= q(d / lclk) && d <= 1023) {
            err = nn; up = u; lo = l; tud = tu; valid = nvb; delay = d; bme = true; even_bf = true;
          } else if (!seen && nn < diff) {
            seen = true;
          }
        }
      }
      if (bme || !seen) break;
    }
  }
  m.ok = true; m.tu = tud; m.valid = static_cast<uint32_t>(valid); m.delay = static_cast<uint32_t>(delay); m.bme = bme; m.upper = up; m.lower = lo;
  return m;
}

struct ModeLine { uint32_t pixel_khz, hactive, htotal; };
constexpr ModeLine kModes[] = {
    {25'175, 640, 800}, {74'250, 1280, 1650}, {148'500, 1920, 2200}, {138'500, 1920, 2080}, {241'500, 2560, 2720},
    {297'000, 3840, 4400}, {533'250, 3840, 4000}, {594'000, 3840, 4400}, {65'000, 1024, 1344}, {108'000, 1280, 1688},
    {162'000, 1600, 2160}, {85'500, 1366, 1792}, {312'250, 2560, 2720}, {170'000, 2256, 2416}};

}  // namespace

static void test_against_model() {
  uint32_t compared = 0, moderated = 0, mismatched = 0;
  for (const ModeLine& md : kModes) {
    for (uint32_t rate : {162'000u, 270'000u, 540'000u, 810'000u}) {
      for (uint32_t lanes : {1u, 2u, 4u}) {
        for (uint32_t bpp : {18u, 24u, 30u}) {
          DpTuInput in;
          in.link_rate_khz = rate, in.pixel_khz = md.pixel_khz, in.hactive = md.hactive, in.htotal = md.htotal, in.lanes = lanes, in.bpp = bpp;
          DpTuParams p;
          const bool ok = compute_dp_tu(in, &p);
          const Model m = model(rate, md.pixel_khz, md.hactive, md.htotal, lanes, bpp, 0, false);
          CHECK(ok == m.ok);
          if (!ok || !m.ok) continue;
          ++compared;
          moderated += p.boundary_moderation;
          const bool same = p.tu_size == m.tu && p.valid_boundary_link == m.valid && p.delay_start_link == m.delay &&
                            p.boundary_moderation == m.bme && p.upper_boundary_count == m.upper && p.lower_boundary_count == m.lower;
          if (!same) {
            ++mismatched;
            printf("  mismatch %u kHz %ux%u rate %u lanes %u bpp %u: unit tu %u v %u d %u bme %d %u/%u, model tu %u v %u d %u bme %d %u/%u\n",
                   md.pixel_khz, md.hactive, md.htotal, rate, lanes, bpp, p.tu_size, p.valid_boundary_link, p.delay_start_link,
                   p.boundary_moderation, p.upper_boundary_count, p.lower_boundary_count, m.tu, m.valid, m.delay, m.bme, m.upper, m.lower);
          }
          CHECK(p.tu_size >= 32 && p.tu_size <= 64 && p.valid_boundary_link >= 1 && p.valid_boundary_link <= p.tu_size);
          CHECK(p.delay_start_link <= 0xffff);
          if (p.boundary_moderation) CHECK(p.valid_lower_boundary_link == p.valid_boundary_link - 1 && p.delay_start_link <= 1023);
        }
      }
    }
  }
  CHECK(mismatched == 0);
  CHECK(compared > 300 && moderated > 0);
  printf("  %u configurations compared, %u with boundary moderation\n", compared, moderated);
}

static void test_encodings() {
  for (int enc : {1, 2}) {
    for (bool fec : {false, true}) {
      DpTuInput in;
      in.link_rate_khz = 540'000, in.pixel_khz = 594'000, in.hactive = 3840, in.htotal = 4400, in.lanes = 4, in.bpp = 24;
      in.encoding = enc == 1 ? DpPixelEncoding::Yuv422 : DpPixelEncoding::Yuv420;
      in.fec = fec;
      DpTuParams p;
      const Model m = model(in.link_rate_khz, in.pixel_khz, in.hactive, in.htotal, in.lanes, in.bpp, enc, fec);
      CHECK(compute_dp_tu(in, &p) == m.ok);
      CHECK(p.tu_size == m.tu && p.valid_boundary_link == m.valid && p.delay_start_link == m.delay && p.boundary_moderation == m.bme);
    }
  }
}

static void test_packing() {
  DpTuParams p;
  p.tu_size = 64, p.valid_boundary_link = 21, p.delay_start_link = 0x3ff, p.boundary_moderation = true;
  p.valid_lower_boundary_link = 20, p.upper_boundary_count = 15, p.lower_boundary_count = 9;
  CHECK(p.dp_tu() == 63);
  CHECK(p.valid_boundary() == (21u | 0x3ffu << 16));
  CHECK(p.valid_boundary_2() == (1u | 20u << 1 | 15u << 16 | 9u << 20));
  DpTuParams q;
  q.tu_size = 32;
  CHECK(q.valid_boundary_2() == 0 && q.dp_tu() == 31);
}

static void test_rejects() {
  DpTuInput in;
  in.link_rate_khz = 162'000, in.pixel_khz = 148'500, in.hactive = 1920, in.htotal = 2200, in.lanes = 1, in.bpp = 24;
  DpTuParams p;
  CHECK(!compute_dp_tu(in, &p));                   // 445 MB/s on a 162 MB/s lane
  in.lanes = 4;
  CHECK(compute_dp_tu(in, &p));
  CHECK(!compute_dp_tu(in, nullptr));
  DpTuInput bad = in; bad.lanes = 3; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.pixel_khz = 0; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.link_rate_khz = 0; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.htotal = bad.hactive; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.hactive = 0; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.bpp = 0; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.bpp = 20; bad.encoding = DpPixelEncoding::Yuv422; CHECK(!compute_dp_tu(bad, &p));
  bad = in; bad.async = true; CHECK(compute_dp_tu(bad, &p));
  DpTuParams sync;
  CHECK(compute_dp_tu(in, &sync) && p.delay_start_link > sync.delay_start_link);
}

int main() {
  test_against_model();
  test_encodings();
  test_packing();
  test_rejects();
  if (g_failed) { printf("QcomDisplayDpTuTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayDpTuTest: all passed\n");
  return 0;
}

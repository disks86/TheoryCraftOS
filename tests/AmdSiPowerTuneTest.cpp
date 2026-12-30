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

// Host test of GFX6 PowerTune (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.1 to 4.8, SouthernSeaIslands.PowerTune.md sections 2 to 4):
//   - the 4.1 table row by row (every device id list, the "others" rows, PL2, the DTE switches, max_cu), GFX7 refused;
//   - the generated tables against the companion (entry counts, first and last rows, data and DTE fields);
//   - the 32.32 fixed point against long double (exp over its whole range, mul / div rounding, to_int, overflow refused);
//   - the leakage formula and the whole CAC table against a long double reference for every chip's data, 20000 random inputs, every
//     refusal of the voltage range, the header fields by hand;
//   - the DTE table (stage cut with temperature entries, the clamps, k = 0), the PL2 rescale by hand and its refusals;
//   - the adjusted TDP limits (both forms, every refusal), the DPM2 parameters, the containment values and SQ ramping by hand, their
//     refusals, the level encoding;
//   - AmdSiPowerTune on a board with the SMC image loaded: the CAC table, ticks_per_us, the CAC manager's read-modify-writes in the SMC
//     space, the DTE table and the TDP limits read back from SMC RAM; a missing table address turning its features off; the enable and
//     disable messages in order with the SMC refusing each; GFX7 refused; several threads at once.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPowerTune.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Bytes = std::vector<uint8_t>;
namespace t = hardware::amd_si::tables;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Message numbers of the Smc companion, written out again.
constexpr uint32_t kMsgEnableCac = 0x53, kMsgDisableCac = 0x54, kMsgClampOn = 0x59, kMsgClampOff = 0x5A, kMsgLtaOn = 0x6E, kMsgLtaOff = 0x6F;
constexpr uint32_t kMsgDteOn = 0x87, kMsgDteOff = 0x88;
constexpr uint32_t kCgCacCtrl = 0x8B8;

uint32_t be32(const Bytes& b, uint32_t at) {
  return uint32_t{b[at]} << 24 | uint32_t{b[at + 1]} << 16 | uint32_t{b[at + 2]} << 8 | b[at + 3];
}
uint32_t be16(const Bytes& b, uint32_t at) { return uint32_t{b[at]} << 8 | b[at + 1]; }

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.1

struct Expect {
  Chip chip;
  uint16_t id;
  const t::SiCacEntry* weights;
  const t::SiCacEntry* lcac;
  const t::SiPowerTuneData* data;
  uint32_t dte_t0, dte_k;   // identifies the DTE set
  bool pl2, dte_on;
  uint32_t max_cu;
};

void test_selection() {
  const Expect rows[] = {
      {Chip::Tahiti, 0x6798, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteTahiti.t0, 2, false, true, 0},
      {Chip::Tahiti, 0x6799, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteNewZealand.t0, t::kSiDteNewZealand.k, false, true, 0},
      {Chip::Tahiti, 0x6790, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteArubaPro.t0, t::kSiDteArubaPro.k, true, true, 0},
      {Chip::Tahiti, 0x679E, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteArubaPro.t0, t::kSiDteArubaPro.k, true, true, 0},
      {Chip::Tahiti, 0x679B, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteMalta.t0, t::kSiDteMalta.k, true, true, 0},
      {Chip::Tahiti, 0x679A, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteTahitiPro.t0, 5, true, true, 0},
      {Chip::Tahiti, 0x679F, t::kSiCacWeightsTahiti.data(), t::kSiLcacTahiti.data(), &t::kSiPowerTuneTahiti, t::kSiDteTahiti.t0, 2, false, false, 0},
      {Chip::Pitcairn, 0x6818, t::kSiCacWeightsPitcairn.data(), t::kSiLcacPitcairn.data(), &t::kSiPowerTunePitcairn, t::kSiDteCuracaoXt.t0, t::kSiDteCuracaoXt.k, true, true, 0},
      {Chip::Pitcairn, 0x6811, t::kSiCacWeightsPitcairn.data(), t::kSiLcacPitcairn.data(), &t::kSiPowerTunePitcairn, t::kSiDteCuracaoPro.t0, t::kSiDteCuracaoPro.k, true, true, 0},
      {Chip::Pitcairn, 0x6806, t::kSiCacWeightsPitcairn.data(), t::kSiLcacPitcairn.data(), &t::kSiPowerTunePitcairn, t::kSiDteNeptuneXt.t0, t::kSiDteNeptuneXt.k, true, true, 0},
      {Chip::Pitcairn, 0x6808, t::kSiCacWeightsPitcairn.data(), t::kSiLcacPitcairn.data(), &t::kSiPowerTunePitcairn, t::kSiDtePitcairn.t0, t::kSiDtePitcairn.k, false, false, 0},
      {Chip::CapeVerde, 0x683B, t::kSiCacWeightsCapeVerdePro.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 8},
      {Chip::CapeVerde, 0x6835, t::kSiCacWeightsCapeVerdePro.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 0},
      {Chip::CapeVerde, 0x682C, t::kSiCacWeightsCapeVerdePro.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteSunXt.t0, t::kSiDteSunXt.k, true, true, 0},
      {Chip::CapeVerde, 0x6825, t::kSiCacWeightsHeathrow.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 10},
      {Chip::CapeVerde, 0x682D, t::kSiCacWeightsChelseaXt.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 8},
      {Chip::CapeVerde, 0x682F, t::kSiCacWeightsChelseaPro.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 8},
      {Chip::CapeVerde, 0x6820, t::kSiCacWeightsHeathrow.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteVenusXtx.t0, t::kSiDteVenusXtx.k, false, true, 10},
      {Chip::CapeVerde, 0x6821, t::kSiCacWeightsHeathrow.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteVenusXt.t0, t::kSiDteVenusXt.k, false, true, 10},
      {Chip::CapeVerde, 0x682A, t::kSiCacWeightsChelseaPro.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteVenusPro.t0, t::kSiDteVenusPro.k, false, true, 0},
      {Chip::CapeVerde, 0x6823, t::kSiCacWeightsChelseaPro.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteVenusPro.t0, t::kSiDteVenusPro.k, false, true, 10},
      {Chip::CapeVerde, 0x6828, t::kSiCacWeightsCapeVerde.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 10},
      {Chip::CapeVerde, 0x6826, t::kSiCacWeightsCapeVerde.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 8},
      {Chip::CapeVerde, 0x6837, t::kSiCacWeightsCapeVerde.data(), t::kSiLcacCapeVerde.data(), &t::kSiPowerTuneCapeVerde, t::kSiDteCapeVerde.t0, t::kSiDteCapeVerde.k, false, false, 0},
      {Chip::Oland, 0x6621, t::kSiCacWeightsMarsPro.data(), t::kSiLcacMarsPro.data(), &t::kSiPowerTuneMarsPro, t::kSiDteMarsPro.t0, t::kSiDteMarsPro.k, true, true, 0},
      {Chip::Oland, 0x6604, t::kSiCacWeightsMarsXt.data(), t::kSiLcacMarsPro.data(), &t::kSiPowerTuneMarsPro, t::kSiDteMarsPro.t0, t::kSiDteMarsPro.k, true, true, 0},
      {Chip::Oland, 0x6608, t::kSiCacWeightsOlandPro.data(), t::kSiLcacMarsPro.data(), &t::kSiPowerTuneMarsPro, t::kSiDteMarsPro.t0, t::kSiDteMarsPro.k, true, true, 0},
      {Chip::Oland, 0x6610, t::kSiCacWeightsOlandXt.data(), t::kSiLcacMarsPro.data(), &t::kSiPowerTuneMarsPro, t::kSiDteMarsPro.t0, t::kSiDteMarsPro.k, true, true, 0},
      {Chip::Oland, 0x6607, t::kSiCacWeightsOland.data(), t::kSiLcacOland.data(), &t::kSiPowerTuneOland, t::kSiDteOland.t0, t::kSiDteOland.k, false, false, 0},
      {Chip::Hainan, 0x6660, t::kSiCacWeightsHainan.data(), t::kSiLcacOland.data(), &t::kSiPowerTuneHainan, t::kSiDteSunXt.t0, t::kSiDteSunXt.k, true, true, 0},
  };
  for (const Expect& e : rows) {
    SiPowerTuneSelection s;
    if (!si_select_powertune(e.chip, e.id, &s)) {
      CHECK(false);
      continue;
    }
    CHECK(s.weights.data() == e.weights);
    CHECK(s.lcac.data() == e.lcac);
    CHECK(s.overrides.size() == 0);
    CHECK(s.data == e.data);
    CHECK_EQ(s.dte.t0, e.dte_t0);
    CHECK_EQ(s.dte.k, e.dte_k);
    CHECK(s.pl2 == e.pl2);
    if (s.enable_dte != e.dte_on) printf("  device 0x%04X\n", e.id);
    CHECK(s.enable_dte == e.dte_on);
    CHECK(s.enable_powertune);
    CHECK_EQ(s.max_cu, e.max_cu);
    CHECK_EQ(si_max_cu(e.chip, e.id), e.max_cu);
  }
  // The 0x6798 copy is tahiti's data with DTE forced on; the plain tahiti set keeps DTE off.
  SiPowerTuneSelection a, b;
  CHECK(si_select_powertune(Chip::Tahiti, 0x6798, &a) && si_select_powertune(Chip::Tahiti, 0x6780, &b));
  CHECK(a.dte.enable_dte_by_default && !b.dte.enable_dte_by_default && !t::kSiDteTahiti.enable_dte_by_default);
  CHECK_EQ(a.dte.tau[0], b.dte.tau[0]);
  // max_cu only on Cape Verde.
  CHECK_EQ(si_max_cu(Chip::Tahiti, 0x6820), 0);
  for (uint16_t id : {0x6820, 0x6825, 0x6821, 0x6823, 0x6827, 0x6828, 0x6830, 0x6831, 0x6838, 0x6839, 0x683D}) CHECK_EQ(si_max_cu(Chip::CapeVerde, id), 10);
  for (uint16_t id : {0x682D, 0x6824, 0x682F, 0x6826, 0x683B, 0x683F, 0x6829}) CHECK_EQ(si_max_cu(Chip::CapeVerde, id), 8);
  // GFX7 and the APUs have no row.
  for (Chip c : {Chip::Bonaire, Chip::Hawaii, Chip::Kaveri, Chip::Kabini, Chip::Mullins}) {
    SiPowerTuneSelection s;
    s.max_cu = 77;
    CHECK(!si_select_powertune(c, 0x6649, &s) && s.max_cu == 77);
  }
  // Every DTE set with its own enable flag, as 4.1 lists them.
  const t::SiDteData* on[] = {&t::kSiDteTahitiPro, &t::kSiDteNewZealand, &t::kSiDteArubaPro, &t::kSiDteMalta, &t::kSiDteCuracaoXt,
                              &t::kSiDteCuracaoPro, &t::kSiDteNeptuneXt, &t::kSiDteVenusXtx, &t::kSiDteVenusXt, &t::kSiDteVenusPro,
                              &t::kSiDteMarsPro, &t::kSiDteSunXt};
  for (const t::SiDteData* d : on) CHECK(d->enable_dte_by_default);
  for (const t::SiDteData* d : {&t::kSiDteTahiti, &t::kSiDtePitcairn, &t::kSiDteCapeVerde, &t::kSiDteOland}) CHECK(!d->enable_dte_by_default);
}

void test_generated_tables() {
  CHECK_EQ(t::kSiCacWeightsTahiti.size(), 60);
  CHECK_EQ(t::kSiLcacTahiti.size(), 86);
  CHECK_EQ(t::kSiLcacPitcairn.size(), 86);
  CHECK_EQ(t::kSiLcacCapeVerde.size(), 54);
  CHECK_EQ(t::kSiLcacOland.size(), 42);
  CHECK_EQ(t::kSiLcacMarsPro.size(), 42);
  CHECK_EQ(t::kSiCacWeightsHainan.size(), 60);
  CHECK_EQ(t::kSiCacOverrideTahiti.size(), 0);
  // The first rows of cac_weights_tahiti (companion section 2).
  const t::SiCacEntry& e0 = t::kSiCacWeightsTahiti[0];
  CHECK(e0.offset == 0 && e0.mask == 0xFFFF && e0.shift == 0 && e0.value == 0xC && e0.space == t::SiCacSpace::Cgind);
  const t::SiCacEntry& e3 = t::kSiCacWeightsTahiti[3];
  CHECK(e3.offset == 1 && e3.mask == 0xFFFF0000u && e3.shift == 16 && e3.value == 0xC);
  const t::SiCacEntry& last = t::kSiCacWeightsTahiti[59];
  CHECK(last.offset == 0x6D && last.value == 0x18E);
  // Section 3 and 4 spot values.
  CHECK(t::kSiPowerTuneTahiti.cac_window == 0x16993 && t::kSiPowerTuneTahiti.shift_n_default == 4 && t::kSiPowerTuneTahiti.operating_temp == 95);
  CHECK(t::kSiPowerTuneTahiti.av == 4521550 && t::kSiPowerTuneTahiti.t_slope == -1270850 && t::kSiPowerTuneTahiti.t_ref == 40);
  CHECK(t::kSiPowerTunePitcairn.at == 51600000 && t::kSiPowerTunePitcairn.fixed_kt == 117830498 && t::kSiPowerTuneHainan.shift_n_default == 9);
  CHECK(t::kSiDteTahiti.tau[0] == 1159409 && t::kSiDteTahiti.r[0] == 777 && t::kSiDteTahiti.tdep_count == 13 && t::kSiDteTahiti.t_threshold == 85);
  CHECK(t::kSiDteTahiti.t_limits[12] == 95 && t::kSiDteTahiti.tdep_tau[12] == 58301890 && t::kSiDteTahiti.tdep_r[12] == 2890);
  CHECK(t::kSiDteTahitiPro.k == 5 && t::kSiDteTahitiPro.max_t == 100 && t::kSiDteTahitiPro.t_limits[15] == 255 && t::kSiDteTahitiPro.window_size == 10);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Fixed point

constexpr long double kTwo32 = 4294967296.0L;

void test_fixed_point() {
  namespace f = fixed32;
  int64_t v = 0;
  // exp over the representable range, compared with long double.
  for (long double x = -24.0L; x < 21.4L; x += 0.0137L) {
    const int64_t fx = static_cast<int64_t>(llroundl(x * kTwo32));
    if (!f::exp(fx, &v)) {
      CHECK(false);
      continue;
    }
    const long double want = expl(static_cast<long double>(fx) / kTwo32);
    const long double got = static_cast<long double>(v) / kTwo32;
    const long double tolerance = want * 2e-9L + 3.0L / kTwo32;
    if (fabsl(got - want) > tolerance) printf("  exp(%Lf) = %.12Lf, expected %.12Lf\n", x, got, want);
    CHECK(fabsl(got - want) <= tolerance);
  }
  CHECK(f::exp(0, &v) && v == f::kOne);
  CHECK(!f::exp(static_cast<int64_t>(21.5L * kTwo32), &v));
  CHECK(!f::exp(INT64_MAX, &v));
  CHECK(f::exp(INT64_MIN, &v) && v == 0);
  CHECK(f::exp(static_cast<int64_t>(-30 * kTwo32), &v) && v == 0);
  // mul / div rounding.
  CHECK(f::mul(f::kOne / 2, f::kOne / 2, &v) && v == f::kOne / 4);
  CHECK(f::mul(3, 1LL << 31, &v) && v == 2);           // 1.5 ulp rounds to 2
  CHECK(f::mul(-3, 1LL << 31, &v) && v == -1);         // -1.5 ulp rounds half up to -1
  CHECK(!f::mul(INT64_MAX, 4 * f::kOne, &v));
  CHECK(f::div(f::kOne, 3 * f::kOne, &v) && v == 1431655765);   // 1/3 = 0x55555555.4 -> 0x55555555
  CHECK(f::div(2 * f::kOne, 3 * f::kOne, &v) && v == 2863311531);   // 0xAAAAAAAA.8 -> away from zero
  CHECK(f::div(-2 * f::kOne, 3 * f::kOne, &v) && v == -2863311531);
  CHECK(!f::div(f::kOne, 0, &v));
  CHECK(!f::div(INT64_MAX, 1, &v));
  CHECK(f::from_fraction(1, 4, &v) && v == f::kOne / 4);
  CHECK(f::from_fraction(-1270850, 100000000, &v) && v == llroundl(-1270850.0L / 1e8L * kTwo32));
  CHECK(!f::from_fraction(1, 0, &v));
  CHECK(!f::from_fraction(INT64_MAX, 1, &v));
  CHECK_EQ(f::to_int(5 * f::kOne + 7), 5);
  CHECK(f::to_int(-5 * f::kOne - 7) == -5);
  CHECK(f::to_int(-1) == 0);
  CHECK(f::to_int(INT64_MIN) == -2147483648LL);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.3

long double reference_leakage(const t::SiPowerTuneData& d, uint32_t ileak, uint32_t v_mv, uint32_t t_mc) {
  const long double v = v_mv / 1000.0L, temp = t_mc / 1000.0L;
  const long double s = d.t_slope / 1e8L * v + d.t_intercept / 1e8L;
  const long double kt = expl(s * temp) / expl(s * d.t_ref);
  const long double kv = d.av / 1e8L * expl(d.bv / 1e8L * v);
  return ileak / 100.0L * kt * kv * v * 1000.0L;
}

// The table of 4.3 steps 2-7 written again in long double.
bool reference_cac(const SiCacInputs& in, Bytes* out) {
  const t::SiPowerTuneData& d = *in.data;
  if (in.leakage_vddc.size() == 0 || d.lkge_lut_v0_percent > 100) return false;
  uint32_t vmax = 0, vmin = 0xFFFFFFFF;
  for (uint16_t v : in.leakage_vddc) {
    if (v > vmax) vmax = v;
    if (v < vmin) vmin = v;
  }
  vmin = vmin * (100 - d.lkge_lut_v0_percent) / 100;
  if (vmin > 0xFFFF || vmin > vmax || vmin == 0 || vmax == 0) return false;
  const uint32_t vstep = (vmax - vmin + 31) / 32;
  if (31ull * vstep >= vmax) return false;
  vmin = vmax - 31 * vstep;
  out->assign(1064, 0);
  for (uint32_t i = 0; i < 16; ++i) {
    for (uint32_t j = 0; j < 32; ++j) {
      const long double leak = reference_leakage(d, in.cac_leakage, vmax - vstep * j, 1000 * (60 + 4 * i));
      long double q = floorl(leak) / 4;
      uint32_t s = q < 0 ? 0 : q > 0xFFFF ? 0xFFFF : static_cast<uint32_t>(q);
      const uint32_t at = 2 * (i * 32 + 31 - j);
      (*out)[at] = static_cast<uint8_t>(s >> 8);
      (*out)[at + 1] = static_cast<uint8_t>(s);
    }
  }
  auto put = [&](uint32_t at, uint32_t v) {
    for (int k = 0; k < 4; ++k) (*out)[at + k] = static_cast<uint8_t>(v >> (24 - 8 * k));
  };
  put(0x400, vmin);
  put(0x404, vstep);
  put(0x408, in.xclk_10khz ? static_cast<uint32_t>(uint64_t{(in.cac_window >> 16) & 0xFF} * (in.cac_window & 0xFFFF) * 100 / in.xclk_10khz) : 0);
  put(0x40C, (uint32_t{in.load_line_slope} << 12) / 100);
  put(0x410, 2);
  put(0x414, d.l2_lta_window_size_default);
  put(0x418, 0);
  (*out)[0x41C] = d.lts_truncate_default;
  (*out)[0x41D] = d.shift_n_default;
  (*out)[0x41E] = 12;
  (*out)[0x41F] = d.operating_temp;
  put(0x420, 60);
  put(0x424, 4);
  return true;
}

// Compares a built table with the reference: the header exactly, the leakage cells within one count (the last bit of the fixed point).
bool same_cac(const Bytes& got, const Bytes& want) {
  bool ok = got.size() == want.size();
  for (uint32_t at = 0; ok && at < 1024; at += 2) {
    const int64_t a = be16(got, at), b = be16(want, at);
    if (a - b > 1 || b - a > 1) {
      printf("  cell %u: %lld, expected %lld\n", at / 2, (long long)a, (long long)b);
      ok = false;
    }
  }
  for (uint32_t at = 1024; ok && at < 1064; ++at) ok = got[at] == want[at];
  return ok;
}

void test_leakage() {
  const t::SiPowerTuneData* sets[] = {&t::kSiPowerTuneTahiti, &t::kSiPowerTunePitcairn, &t::kSiPowerTuneCapeVerde,
                                      &t::kSiPowerTuneOland, &t::kSiPowerTuneMarsPro, &t::kSiPowerTuneHainan};
  for (const t::SiPowerTuneData* d : sets) {
    for (uint32_t ileak : {1u, 250u, 5000u, 100000u}) {
      for (uint32_t v = 700; v <= 1300; v += 37) {
        for (uint32_t temp = 60000; temp <= 120000; temp += 4000) {
          int64_t got = 0;
          if (!si_leakage(*d, ileak, v, temp, &got)) {
            CHECK(false);
            continue;
          }
          const long double want = reference_leakage(*d, ileak, v, temp);
          const long double tolerance = want * 1e-7L + 1.0L;
          if (fabsl(static_cast<long double>(got) - want) > tolerance) printf("  leakage(%u, %u, %u) = %lld, expected %.3Lf\n", ileak, v, temp, (long long)got, want);
          CHECK(fabsl(static_cast<long double>(got) - want) <= tolerance);
        }
      }
    }
  }
  // An ileak so large that the product leaves 32.32.
  int64_t big = 0;
  CHECK(!si_leakage(t::kSiPowerTuneTahiti, 0xFFFFFFFFu, 1300, 120000, &big));
}

void test_cac_table() {
  const uint16_t vddc[] = {1100, 1250, 1175, 1050};
  SiCacInputs in;
  in.data = &t::kSiPowerTunePitcairn;
  in.leakage_vddc = ArrayView<const uint16_t>(vddc);
  in.cac_leakage = 1800;
  in.load_line_slope = 175;
  in.xclk_10khz = 2700;
  in.cac_window = 0x16993;
  Bytes got(1064, 0xEE), want;
  CHECK(si_build_cac_table(in, ByteView(got.data(), got.size())) == SiPowerTuneStatus::Ok);
  CHECK(reference_cac(in, &want) && same_cac(got, want));
  // By hand: vmin 1050 * 88 / 100 = 924, vstep (1250 - 924 + 31) / 32 = 11, V0 = 1250 - 341 = 909.
  CHECK_EQ(be32(got, 0x400), 909);
  CHECK_EQ(be32(got, 0x404), 11);
  CHECK_EQ(be32(got, 0x408), 27027u * 100 / 2700);
  CHECK_EQ(be32(got, 0x40C), (175u << 12) / 100);
  CHECK_EQ(be32(got, 0x410), 2);
  CHECK_EQ(be32(got, 0x414), 5);
  CHECK_EQ(be32(got, 0x418), 0);
  CHECK(got[0x41C] == 0 && got[0x41D] == 6 && got[0x41E] == 12 && got[0x41F] == 100);
  CHECK(be32(got, 0x420) == 60 && be32(got, 0x424) == 4);
  // Column 31 is vmax, column 0 vmin: the leakage grows with the voltage and the temperature.
  CHECK(be16(got, 2 * 31) > be16(got, 0));
  CHECK(be16(got, 2 * (15 * 32 + 31)) >= be16(got, 2 * 31));
  // An xclk of 0 gives WinTime 0.
  in.xclk_10khz = 0;
  CHECK(si_build_cac_table(in, ByteView(got.data(), got.size())) == SiPowerTuneStatus::Ok && be32(got, 0x408) == 0);
  in.xclk_10khz = 2700;
  CHECK_EQ(si_cac_win_time(0x16993, 2700), 1001);
  CHECK_EQ(si_cac_win_time(0xFFFFFF, 1), 255u * 65535u * 100u);

  // Refusals leave the output alone.
  const Bytes before = got;
  auto refused = [&](const SiCacInputs& bad, SiPowerTuneStatus status) {
    Bytes out = before;
    const bool ok = si_build_cac_table(bad, ByteView(out.data(), out.size())) == status && out == before;
    return ok;
  };
  SiCacInputs bad = in;
  bad.leakage_vddc = ArrayView<const uint16_t>();
  CHECK(refused(bad, SiPowerTuneStatus::BadLeakageRange));
  bad = in;
  bad.data = nullptr;
  CHECK(refused(bad, SiPowerTuneStatus::BadLeakageRange));
  t::SiPowerTuneData percent = t::kSiPowerTunePitcairn;
  percent.lkge_lut_v0_percent = 101;
  bad = in;
  bad.data = &percent;
  CHECK(refused(bad, SiPowerTuneStatus::BadLeakageRange));
  percent.lkge_lut_v0_percent = 100;   // vmin becomes 0
  CHECK(refused(bad, SiPowerTuneStatus::BadLeakageRange));
  const uint16_t zero[] = {0, 1200};
  bad = in;
  bad.leakage_vddc = ArrayView<const uint16_t>(zero);
  CHECK(refused(bad, SiPowerTuneStatus::BadLeakageRange));
  const uint16_t tiny[] = {5, 900};   // vstep (900 - 4 + 31) / 32 = 28: 31 * 28 = 868 < 900, fine; {5, 40} reaches 0 V
  bad.leakage_vddc = ArrayView<const uint16_t>(tiny);
  Bytes out(1064);
  CHECK(si_build_cac_table(bad, ByteView(out.data(), out.size())) == SiPowerTuneStatus::Ok);
  const uint16_t reaches_zero[] = {5, 40};
  bad.leakage_vddc = ArrayView<const uint16_t>(reaches_zero);
  CHECK(refused(bad, SiPowerTuneStatus::BadLeakageRange));
  bad = in;
  bad.cac_leakage = 0xFFFFFFFFu;
  CHECK(refused(bad, SiPowerTuneStatus::LeakageOverflow));
  Bytes small(1063);
  CHECK(si_build_cac_table(in, ByteView(small.data(), small.size())) == SiPowerTuneStatus::BadBuffer);

  // 20000 random inputs over every data set against the reference.
  std::mt19937 rng(77);
  const t::SiPowerTuneData* sets[] = {&t::kSiPowerTuneTahiti, &t::kSiPowerTunePitcairn, &t::kSiPowerTuneCapeVerde,
                                      &t::kSiPowerTuneOland, &t::kSiPowerTuneMarsPro, &t::kSiPowerTuneHainan};
  uint32_t built = 0;
  for (int round = 0; round < 20000; ++round) {
    uint16_t values[8];
    const uint32_t count = 1 + rng() % 8;
    const bool wild = rng() % 8 == 0;
    for (uint32_t i = 0; i < count; ++i) values[i] = static_cast<uint16_t>(wild ? rng() : 800 + rng() % 500);
    SiCacInputs r;
    r.data = sets[rng() % 6];
    r.leakage_vddc = ArrayView<const uint16_t>(values, count);
    r.cac_leakage = rng() % 8 == 0 ? rng() : rng() % 20000;
    r.load_line_slope = static_cast<uint16_t>(rng());
    r.xclk_10khz = rng() % 4 == 0 ? 0 : 1 + rng() % 10000;
    r.cac_window = rng() & 0xFFFFFF;
    Bytes a(1064, 0x5A), b;
    const SiPowerTuneStatus s = si_build_cac_table(r, ByteView(a.data(), a.size()));
    const bool expect = reference_cac(r, &b);
    if (s == SiPowerTuneStatus::Ok) {
      ++built;
      CHECK(expect && same_cac(a, b));
    } else {
      CHECK(a == Bytes(1064, 0x5A));
      // A refusal is either the range rules of the reference, or a leakage outside 32.32 (only for huge ileak or voltages).
      CHECK((!expect && s == SiPowerTuneStatus::BadLeakageRange) || (expect && s == SiPowerTuneStatus::LeakageOverflow));
    }
  }
  CHECK(built > 15000);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.4

void test_dte() {
  Bytes out(204, 0xEE);
  // tahiti: k = 2 with 13 temperature entries: only one stage copied, K stays 2.
  CHECK(si_build_dte_table(t::kSiDteTahiti, ByteView(out.data(), out.size())) == SiPowerTuneStatus::Ok);
  CHECK_EQ(be32(out, 0x00), 1159409);
  CHECK_EQ(be32(out, 0x04), 0);
  CHECK_EQ(be32(out, 0x14), 777);
  CHECK_EQ(be32(out, 0x28), 2);
  CHECK_EQ(be32(out, 0x2C), 54000);
  CHECK_EQ(be32(out, 0x30), 127000);
  CHECK(out[0x34] == 25 && out[0x35] == 13 && out[0x36] == 2 && out[0x37] == 10);
  for (uint32_t i = 0; i < 16; ++i) {
    CHECK_EQ(out[0x38 + i], i < 13 ? t::kSiDteTahiti.t_limits[i] : 0);
    CHECK_EQ(be32(out, 0x48 + 4 * i), i < 13 ? t::kSiDteTahiti.tdep_tau[i] : 0);
    CHECK_EQ(be32(out, 0x88 + 4 * i), i < 13 ? t::kSiDteTahiti.tdep_r[i] : 0);
  }
  CHECK_EQ(be32(out, 0xC8), 85);
  // No temperature entries: all k stages; k above 5 clamped, tdep_count above 16 clamped.
  t::SiDteData d = t::kSiDteTahitiPro;
  d.tdep_count = 0;
  d.k = 9;
  CHECK(si_build_dte_table(d, ByteView(out.data(), out.size())) == SiPowerTuneStatus::Ok);
  CHECK_EQ(be32(out, 0x28), 5);
  for (uint32_t i = 0; i < 5; ++i) CHECK_EQ(be32(out, 4 * i), d.tau[i]);
  CHECK_EQ(out[0x35], 0);
  CHECK_EQ(out[0x38], 0);
  d.tdep_count = 40;
  CHECK(si_build_dte_table(d, ByteView(out.data(), out.size())) == SiPowerTuneStatus::Ok);
  CHECK_EQ(out[0x35], 16);
  CHECK_EQ(be32(out, 4 * 4), 0);   // four stages with temperature entries
  CHECK_EQ(out[0x38 + 15], d.t_limits[15]);
  // k = 0 refused, nothing written.
  d.k = 0;
  const Bytes before = out;
  CHECK(si_build_dte_table(d, ByteView(out.data(), out.size())) == SiPowerTuneStatus::BadDte && out == before);
  Bytes small(200);
  CHECK(si_build_dte_table(t::kSiDteTahiti, ByteView(small.data(), small.size())) == SiPowerTuneStatus::BadBuffer);

  // PL2 by hand: aruba_pro.
  t::SiDteData p = t::kSiDteArubaPro;
  const t::SiDteData original = p;
  CHECK(si_update_dte_from_pl2(&p, 250, 200));
  const uint64_t span = int64_t{original.max_t} - original.t0 / 1000;
  const uint32_t split[] = {10, 15, 20, 25, 30};
  for (uint32_t i = 0; i < 5; ++i) {
    const uint32_t want = i < original.k ? static_cast<uint32_t>(split[i] * span * 16384 / (200 * 100)) : original.r[i];
    CHECK_EQ(p.r[i], want);
  }
  CHECK_EQ(p.tdep_count, 3);
  CHECK_EQ(p.tdep_r[0], original.tdep_r[0]);
  CHECK_EQ(p.tdep_r[1], 2 * p.r[4]);
  for (uint32_t i = 2; i < 16; ++i) CHECK_EQ(p.tdep_r[i], p.r[4]);
  // Refusals leave the data as it was.
  for (auto [p1, p2] : {std::pair<uint32_t, uint32_t>{250, 0}, {200, 250}}) {
    t::SiDteData q = t::kSiDteArubaPro;
    CHECK(!si_update_dte_from_pl2(&q, p1, p2));
    CHECK(memcmp(&q, &t::kSiDteArubaPro, sizeof(q)) == 0);
  }
  t::SiDteData q = t::kSiDteArubaPro;
  q.max_t = 1;
  q.t0 = 90000;
  CHECK(!si_update_dte_from_pl2(&q, 250, 200) && q.r[0] == t::kSiDteArubaPro.r[0]);
  q = t::kSiDteArubaPro;
  q.max_t = 0xFFFFFFFFu;
  q.t0 = 0;
  CHECK(!si_update_dte_from_pl2(&q, 250, 1));   // beyond 32 bits
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.5 - 4.7

void test_tdp() {
  SiTdpLimits l;
  CHECK(si_adjusted_tdp_limits(false, 0, 100, 90, 20, &l) == SiPowerTuneStatus::Ok && l.tdp == 100 && l.near_tdp == 90);
  CHECK(si_adjusted_tdp_limits(false, 10, 100, 90, 20, &l) == SiPowerTuneStatus::Ok && l.tdp == 90 && l.near_tdp == 80);
  CHECK(si_adjusted_tdp_limits(true, 10, 100, 90, 20, &l) == SiPowerTuneStatus::Ok && l.tdp == 110 && l.near_tdp == 100);
  // d >= near: near' = 0, refused.
  CHECK(si_adjusted_tdp_limits(false, 20, 100, 15, 20, &l) == SiPowerTuneStatus::BadTdp);
  CHECK(si_adjusted_tdp_limits(false, 21, 100, 90, 20, &l) == SiPowerTuneStatus::BadTdp);   // above the OD limit
  CHECK(si_adjusted_tdp_limits(false, 0, 0, 0, 20, &l) == SiPowerTuneStatus::BadTdp);
  CHECK(si_adjusted_tdp_limits(false, 0, 100, 101, 20, &l) == SiPowerTuneStatus::BadTdp);   // near above tdp
  CHECK(si_adjusted_tdp_limits(false, 100, 100, 90, 200, &l) == SiPowerTuneStatus::BadTdp);  // tdp' = 0
  CHECK(si_adjusted_tdp_limits(false, 150, 100, 90, 200, &l) == SiPowerTuneStatus::BadTdp);
  CHECK(si_adjusted_tdp_limits(true, 150, 100, 90, 200, &l) == SiPowerTuneStatus::BadTdp);   // above 2 * tdp
  CHECK(si_adjusted_tdp_limits(true, 50, 0xF0000000u, 10, 200, &l) == SiPowerTuneStatus::BadTdp);   // beyond 32 bits
  SiDpm2Parameters p;
  CHECK(si_dpm2_parameters(SiTdpLimits{150, 125}, &p) == SiPowerTuneStatus::Ok);
  CHECK(p.tdp_limit == 150000 && p.near_tdp_limit == 125000 && p.safe_power_limit == 100000);
  CHECK(si_dpm2_parameters(SiTdpLimits{4294968, 1}, &p) == SiPowerTuneStatus::BadTdp);
}

void test_containment() {
  const SiLevelClocks levels[] = {{30000, 900}, {50000, 1000}, {80000, 1100}, {80000, 1150}, {100000, 1200}};
  SiDpm2Level out[5];
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(levels), false, ArrayView<SiDpm2Level>(out)) == SiPowerTuneStatus::Ok);
  CHECK(out[0].max_ps == 0 && out[0].near_tdp_dec == 0 && out[0].power_efficiency_ratio == 0);
  // Level 1: min = prev = 30000: 256 * 20000 / 50000 = 102.
  CHECK_EQ(out[1].max_ps, 102);
  CHECK(out[1].near_tdp_dec == 10 && out[1].above_safe_inc == 5 && out[1].below_safe_inc == 20);
  CHECK_EQ(out[1].power_efficiency_ratio, 1024ull * 1000 * 1000 * 1010 / 1000 / (900 * 900));
  // Level 2: min = 50000 * 99 / 100 = 49500: 256 * 30500 / 80000 = 97.
  CHECK_EQ(out[2].max_ps, 97);
  // Level 3: same clock as level 2: MaxPS 0.
  CHECK_EQ(out[3].max_ps, 0);
  // Level 4: min = 79200: 256 * 20800 / 100000 = 53.
  CHECK_EQ(out[4].max_ps, 53);
  // UVD PowerTune disabled: min = max everywhere.
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(levels), true, ArrayView<SiDpm2Level>(out)) == SiPowerTuneStatus::Ok);
  for (const SiDpm2Level& l : out) CHECK_EQ(l.max_ps, 0);
  // Level 0 raises the minimum.
  const SiLevelClocks raised[] = {{60000, 900}, {60000, 900}, {70000, 950}};
  SiDpm2Level three[3];
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(raised), false, ArrayView<SiDpm2Level>(three)) == SiPowerTuneStatus::Ok);
  CHECK_EQ(three[2].max_ps, 256 * 10000 / 70000);   // 59400 raised to 60000
  // Refusals: a clock that goes down, level 0 above a later level, a zero clock, no level, too many, a short output.
  SiDpm2Level keep[3] = {{1, 1, 1, 1, 1}, {1, 1, 1, 1, 1}, {1, 1, 1, 1, 1}};
  const SiLevelClocks down[] = {{30000, 900}, {50000, 900}, {40000, 900}};
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(down), false, ArrayView<SiDpm2Level>(keep)) == SiPowerTuneStatus::BadLevels);
  CHECK(keep[2].max_ps == 1);
  const SiLevelClocks zero[] = {{0, 900}, {0, 900}};
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(zero), false, ArrayView<SiDpm2Level>(keep, 2)) == SiPowerTuneStatus::BadLevels);
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(), false, ArrayView<SiDpm2Level>()) == SiPowerTuneStatus::BadLevels);
  const SiLevelClocks six[6] = {};
  SiDpm2Level six_out[6];
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(six), false, ArrayView<SiDpm2Level>(six_out)) == SiPowerTuneStatus::BadLevels);
  CHECK(si_power_containment_values(ArrayView<const SiLevelClocks>(levels), false, ArrayView<SiDpm2Level>(out, 4)) == SiPowerTuneStatus::BadLevels);
  // The efficiency ratio's edges.
  CHECK_EQ(si_power_efficiency_ratio(0, 900), 0);
  CHECK_EQ(si_power_efficiency_ratio(900, 0), 0);
  CHECK_EQ(si_power_efficiency_ratio(1000, 1000), 1034);
  CHECK_EQ(si_power_efficiency_ratio(8000, 1000), 0);   // 1024 * 64 * 1.01 > 0xFFFF
  CHECK_EQ(si_power_efficiency_ratio(7900, 1000), 1024ull * 7900 * 7900 * 1010 / 1000 / 1000000);
  // Encoding.
  Bytes enc(16, 0xEE);
  CHECK(si_encode_dpm2_level(SiDpm2Level{102, 10, 5, 20, 0x1234}, ByteView(enc.data(), enc.size())) == SiPowerTuneStatus::Ok);
  CHECK(enc == (Bytes{102, 0, 0, 0, 0, 10, 5, 20, 0, 0, 0x12, 0x34, 0, 0, 0, 0}));
  Bytes short_enc(15);
  CHECK(si_encode_dpm2_level(SiDpm2Level{}, ByteView(short_enc.data(), short_enc.size())) == SiPowerTuneStatus::BadBuffer);
}

void test_sq_ramping() {
  const SiLevelClocks levels[] = {{30000, 900}, {50000, 1000}, {80000, 1100}};
  SiSqThrottle out[3];
  CHECK(si_sq_ramping_values(true, 50000, ArrayView<const SiLevelClocks>(levels), ArrayView<SiSqThrottle>(out)));
  CHECK(out[0].throttle == 0x3FFF3FFFu && out[0].throttle2 == 0x7BFF3FFFu);
  // MIN_POWER 0x12, MAX_POWER 0x3FFF << 16; MAX_POWER_DELTA 0x15, STI 0x1E << 16, LTI 0xF << 27.
  CHECK_EQ(out[1].throttle, 0x3FFF0012u);
  CHECK_EQ(out[1].throttle2, (0xFu << 27) | (0x1Eu << 16) | 0x15u);
  CHECK(out[2].throttle == out[1].throttle && out[2].throttle2 == out[1].throttle2);
  CHECK(!si_sq_ramping_values(true, 0, ArrayView<const SiLevelClocks>(levels), ArrayView<SiSqThrottle>(out)));
  for (const SiSqThrottle& s : out) CHECK(s.throttle == kSiSqThrottleOff && s.throttle2 == kSiSqThrottle2Off);
  CHECK(!si_sq_ramping_values(false, 1, ArrayView<const SiLevelClocks>(levels), ArrayView<SiSqThrottle>(out)));
  for (const SiSqThrottle& s : out) CHECK(s.throttle == kSiSqThrottleOff);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// AmdSiPowerTune on a board

constexpr uint32_t kSmcReset = 0x80000000, kSmcClock = 0x80000004, kSmcPc = 0x80000370, kRcu = 0xC0000004;
constexpr uint32_t kStateTable = 0x18000, kCacTable = 0x19000, kDteTable = 0x1A000, kPapmTable = 0x1A800, kSoft = 0x1E000;

void put_be(Bytes& b, uint32_t at, uint32_t v) {
  for (int k = 0; k < 4; ++k) b[at + k] = static_cast<uint8_t>(v >> (24 - 8 * k));
}

struct Board {
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access;
  AmdSiSmc smc;
  AmdSiFirmwareImage image{allocator};
  Bytes file;

  Board(Chip chip, uint32_t cac = kCacTable, uint32_t dte = kDteTable, uint32_t state = kStateTable, uint32_t soft = kSoft)
      : gpu(Gen::Gfx6), access(gpu.bar, Generation::Gfx6, time), smc(access, chip) {
    file.assign(legacy_smc_bytes(chip), 0);
    for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 3 + 1);
    put_be(file, 0x0C, soft);
    put_be(file, 0x10, state);
    put_be(file, 0x18, cac);
    put_be(file, 0x40, dte);
    put_be(file, 0x48, kPapmTable);
    if (image.parse(chip, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) != FirmwareError::None ||
        smc.load(image) != SmcStatus::Ok) {
      printf("SMC image refused\n");
      ++g_failed;
    }
    gpu.smc_poke(kSmcReset, 0);
    gpu.smc_poke(kSmcClock, 0);
    gpu.smc_reply = 1;
  }
  Bytes ram(uint32_t at, uint32_t bytes) {
    Bytes b;
    for (uint32_t i = 0; i < bytes; i += 4) {
      const uint32_t w = gpu.smc_peek(at + i);
      for (int k = 3; k >= 0; --k) b.push_back(static_cast<uint8_t>(w >> (8 * k)));
    }
    b.resize(bytes);
    return b;
  }
};

const uint16_t kVddc[] = {1050, 1100, 1175, 1250};

SiPowerTunePowerPlay powerplay() {
  SiPowerTunePowerPlay p;
  p.tdp_limit = 150;
  p.near_tdp_limit = 125;
  p.tdp_od_limit = 20;
  p.sq_ramping_threshold = 60000;
  p.cac_leakage = 1800;
  p.load_line_slope = 175;
  p.leakage_vddc = ArrayView<const uint16_t>(kVddc);
  return p;
}

// The CAC manager's expected SMC-space values: every list entry applied in order to the registers' starting values.
std::map<uint32_t, uint32_t> expected_cac_registers(const SiPowerTuneSelection& s, std::map<uint32_t, uint32_t> regs) {
  for (const ArrayView<const t::SiCacEntry>& list : {s.lcac, s.overrides, s.weights}) {
    for (const t::SiCacEntry& e : list) {
      const uint32_t address = 0xC0030000u + e.offset;
      if (address >= 0xC0040000u) continue;
      regs[address] = (regs[address] & ~e.mask) | ((e.value << e.shift) & e.mask);
    }
  }
  return regs;
}

void test_initialize() {
  Board b(Chip::Pitcairn);
  // Values the CAC manager must keep outside its fields.
  SiPowerTuneSelection s;
  CHECK(si_select_powertune(Chip::Pitcairn, 0x6818, &s));
  std::map<uint32_t, uint32_t> start;
  for (const ArrayView<const t::SiCacEntry>& list : {s.lcac, s.overrides, s.weights}) {
    for (const t::SiCacEntry& e : list) {
      const uint32_t address = 0xC0030000u + e.offset;
      if (!start.count(address)) {
        start[address] = 0xA5A5A5A5u ^ address;
        b.gpu.smc_poke(address, start[address]);
      }
    }
  }
  b.gpu.bar.poke(kCgCacCtrl, 0xAB000000u);
  AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
  AmdSiPowerTune::Features f = pt.features();
  CHECK(f.containment && f.cac && f.dte && f.sq_ramping && f.long_term_average && !f.cac_enabled);
  CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::Ok);
  // CG_CAC_CTRL: the window, the bits above kept.
  CHECK_EQ(b.gpu.bar.peek(kCgCacCtrl), 0xAB016993u);
  // The CAC table as built from the same inputs.
  SiCacInputs in;
  in.data = &t::kSiPowerTunePitcairn;
  in.leakage_vddc = ArrayView<const uint16_t>(kVddc);
  in.cac_leakage = 1800;
  in.load_line_slope = 175;
  in.xclk_10khz = 2700;
  in.cac_window = 0x16993;
  Bytes want(1064);
  CHECK(si_build_cac_table(in, ByteView(want.data(), want.size())) == SiPowerTuneStatus::Ok);
  CHECK(b.ram(kCacTable, 1064) == want);
  CHECK_EQ(b.gpu.smc_peek(kSoft + 0xA8), 27);
  // The CAC manager.
  const std::map<uint32_t, uint32_t> regs = expected_cac_registers(s, start);
  for (const auto& [address, value] : regs) CHECK_EQ(b.gpu.smc_peek(address), value);
  // The DTE table after the PL2 rescale of curacao_xt.
  t::SiDteData dte = t::kSiDteCuracaoXt;
  CHECK(si_update_dte_from_pl2(&dte, 150, 125));
  Bytes dte_want(204);
  CHECK(si_build_dte_table(dte, ByteView(dte_want.data(), dte_want.size())) == SiPowerTuneStatus::Ok);
  CHECK(b.ram(kDteTable, 204) == dte_want);
  CHECK(pt.selection().dte.tdep_count == 3);
  // The TDP limits at the state table's dpm2Params: 150 W, 125 W, 100 W.
  CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xA4), 150000);
  CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xA8), 125000);
  CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xAC), 100000);
  // No PAPM table without enable_ppm.
  const Bytes image_papm(b.file.begin() + (kPapmTable - 0x10000), b.file.begin() + (kPapmTable - 0x10000) + 24);
  CHECK(b.ram(kPapmTable, 24) == image_papm);
  // A new adjustment: 10 % lower -> 135 W, near 110 W; the `_2` words from the unadjusted 125 W.
  CHECK(pt.write_tdp_limits(10) == SiPowerTuneStatus::Ok);
  CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xA4), 135000);
  CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xA8), 125000);
  CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xAC), 100000);
  CHECK(pt.write_tdp_limits(21) == SiPowerTuneStatus::BadTdp);

  // Level values: containment and ramping on.
  const SiLevelClocks levels[] = {{30000, 900}, {50000, 1000}, {80000, 1100}};
  SiDpm2Level dpm2[3];
  SiSqThrottle sq[3];
  pt.level_values(ArrayView<const SiLevelClocks>(levels), false, ArrayView<SiDpm2Level>(dpm2), ArrayView<SiSqThrottle>(sq));
  CHECK(dpm2[1].max_ps == 102 && sq[0].throttle == kSiSqThrottleOff && sq[2].throttle == 0x3FFF0012u);
  // A bad state turns containment off.
  const SiLevelClocks bad[] = {{30000, 900}, {20000, 900}};
  SiDpm2Level dpm2b[2];
  SiSqThrottle sqb[2];
  pt.level_values(ArrayView<const SiLevelClocks>(bad), false, ArrayView<SiDpm2Level>(dpm2b), ArrayView<SiSqThrottle>(sqb));
  CHECK(!pt.features().containment && dpm2b[1].max_ps == 0);
  CHECK(pt.write_tdp_limits(0) == SiPowerTuneStatus::Ok);   // nothing to do with containment off
}

void test_initialize_with_ppm() {
  Board b(Chip::Tahiti);
  AmdSiPowerTune pt(b.access, b.smc, Chip::Tahiti, 0x6780);
  SiPowerTunePowerPlay p = powerplay();
  p.enable_ppm = true;
  p.ppm_dgpu_tdp = 120;
  p.ppm_tj_max = 105;
  CHECK(!pt.features().dte);
  CHECK(pt.initialize(p, 2700) == SiPowerTuneStatus::Ok);
  const Bytes papm = b.ram(kPapmTable, 24);
  CHECK(be32(papm, 0) == 120 && be32(papm, 4) == 0xFFFFFFFFu && be32(papm, 8) == 0xFFFFFFFFu && be32(papm, 12) == 105 &&
        be32(papm, 16) == 95 && be32(papm, 20) == 5);
  // DTE off: the DTE table is the image's.
  const Bytes image_dte(b.file.begin() + (kDteTable - 0x10000), b.file.begin() + (kDteTable - 0x10000) + 204);
  CHECK(b.ram(kDteTable, 204) == image_dte);
}

void test_initialize_failures() {
  // No CAC table address: CAC and containment off, the CAC manager untouched, DTE still written, TDP not written.
  {
    Board b(Chip::Pitcairn, 0);
    const uint32_t reg = 0xC0030000u + t::kSiLcacPitcairn[0].offset;
    b.gpu.smc_poke(reg, 0x12345678u);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    const uint32_t tdp_before = b.gpu.smc_peek(kStateTable + 0xA4);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::NoFirmwareTable);
    const AmdSiPowerTune::Features f = pt.features();
    CHECK(!f.cac && !f.containment && f.dte);
    CHECK_EQ(b.gpu.smc_peek(reg), 0x12345678u);
    CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xA4), tdp_before);
    CHECK(b.ram(kDteTable, 4) != Bytes(b.file.begin() + (kDteTable - 0x10000), b.file.begin() + (kDteTable - 0x10000) + 4));
    // With CAC off nothing is sent.
    b.gpu.messages.clear();
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::Ok && pt.enable_containment(false) == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages.empty());
  }
  // A leakage table that gives no range: the same.
  {
    Board b(Chip::Pitcairn);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    SiPowerTunePowerPlay p = powerplay();
    p.leakage_vddc = ArrayView<const uint16_t>();
    CHECK(pt.initialize(p, 2700) == SiPowerTuneStatus::BadLeakageRange);
    CHECK(!pt.features().cac && !pt.features().containment);
  }
  // No DTE table address: DTE off, the rest done.
  {
    Board b(Chip::Pitcairn, kCacTable, 0);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::NoFirmwareTable);
    CHECK(!pt.features().dte && pt.features().cac && pt.features().containment);
    CHECK_EQ(b.gpu.smc_peek(kStateTable + 0xA4), 150000);
  }
  // A DTE table address at the end of SMC RAM (it does not fit): DTE off.
  {
    Board b(Chip::Pitcairn, kCacTable, 0x10000 + legacy_smc_bytes(Chip::Pitcairn) - 200);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::NoFirmwareTable && !pt.features().dte);
  }
  // Unusable TDP limits: containment off, CAC on.
  {
    Board b(Chip::Pitcairn);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    SiPowerTunePowerPlay p = powerplay();
    p.near_tdp_limit = 0;
    CHECK(pt.initialize(p, 2700) == SiPowerTuneStatus::BadTdp);
    CHECK(!pt.features().containment && pt.features().cac);
  }
  // No soft registers: the CAC table fails before anything is written to SMC RAM.
  {
    Board b(Chip::Pitcairn, kCacTable, kDteTable, kStateTable, 0);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    const Bytes before = b.ram(kCacTable, 1064);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::NoFirmwareTable);
    CHECK(b.ram(kCacTable, 1064) == before && !pt.features().cac);
  }
  // GFX7: refused, nothing written.
  {
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    AmdSiSmc smc(access, Chip::Bonaire);
    AmdSiPowerTune pt(access, smc, Chip::Bonaire, 0x6649);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::NotGfx6);
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::NotGfx6 && pt.disable_cac() == SiPowerTuneStatus::NotGfx6);
    CHECK(pt.enable_containment(false) == SiPowerTuneStatus::NotGfx6 && pt.disable_containment() == SiPowerTuneStatus::NotGfx6);
    CHECK(pt.write_tdp_limits(0) == SiPowerTuneStatus::NotGfx6);
    CHECK(gpu.smc_writes().empty());
    CHECK(gpu.messages.empty());
  }
}

void test_messages() {
  using V = std::vector<uint32_t>;
  // Pitcairn 0x6818 has DTE on: LTA, CAC, DTE; disable in reverse.
  {
    Board b(Chip::Pitcairn);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::Ok);
    b.gpu.messages.clear();
    CHECK(pt.disable_cac() == SiPowerTuneStatus::Ok && pt.disable_containment() == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages.empty());   // nothing was enabled
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::Ok);
    CHECK(pt.enable_containment(false) == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages == (V{kMsgLtaOn, kMsgEnableCac, kMsgDteOn, kMsgClampOn}));
    CHECK(pt.features().cac_enabled && pt.features().containment_enabled);
    b.gpu.messages.clear();
    CHECK(pt.disable_containment() == SiPowerTuneStatus::Ok);
    CHECK(pt.disable_cac() == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages == (V{kMsgClampOff, kMsgDteOff, kMsgDisableCac, kMsgLtaOff}));
    CHECK(!pt.features().cac_enabled && !pt.features().containment_enabled);
    // A state with video clocks: still enabled (disable_uvd_powertune is false in radeon).
    b.gpu.messages.clear();
    CHECK(pt.enable_cac(true) == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages == (V{kMsgLtaOn, kMsgEnableCac, kMsgDteOn}));
  }
  // Tahiti 0x6780: DTE off.
  {
    Board b(Chip::Tahiti);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Tahiti, 0x6780);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::Ok);
    b.gpu.messages.clear();
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages == (V{kMsgLtaOn, kMsgEnableCac}));
    b.gpu.messages.clear();
    CHECK(pt.disable_cac() == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages == (V{kMsgDisableCac, kMsgLtaOff}));
  }
  // The SMC refusing: LTA dropped (and not disabled later), CAC refused, containment refused.
  {
    Board b(Chip::Pitcairn);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::Ok);
    b.gpu.smc_reply = 0xFF;
    b.gpu.messages.clear();
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::SmcFailed);
    CHECK(b.gpu.messages == (V{kMsgLtaOn, kMsgEnableCac}));
    CHECK(!pt.features().long_term_average && !pt.features().cac_enabled);
    CHECK(pt.enable_containment(false) == SiPowerTuneStatus::SmcFailed && !pt.features().containment_enabled);
    b.gpu.smc_reply = 1;
    b.gpu.messages.clear();
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::Ok);
    CHECK(b.gpu.messages == (V{kMsgEnableCac, kMsgDteOn}));
    b.gpu.messages.clear();
    b.gpu.smc_reply = 0xFF;
    CHECK(pt.disable_cac() == SiPowerTuneStatus::SmcFailed);
    CHECK(b.gpu.messages == (V{kMsgDteOff, kMsgDisableCac}));
    CHECK(!pt.features().cac_enabled);
  }
  // An SMC that is not running: nothing is sent and the enable fails.
  {
    Board b(Chip::Pitcairn);
    AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
    CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::Ok);
    b.gpu.smc_poke(kSmcReset, 1);
    b.gpu.messages.clear();
    CHECK(pt.enable_cac(false) == SiPowerTuneStatus::SmcFailed);
    CHECK(b.gpu.messages.empty());
  }
}

void test_threads() {
  Board b(Chip::Pitcairn);
  AmdSiPowerTune pt(b.access, b.smc, Chip::Pitcairn, 0x6818);
  CHECK(pt.initialize(powerplay(), 2700) == SiPowerTuneStatus::Ok);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int k = 0; k < 4; ++k) {
    threads.emplace_back([&, k] {
      const SiLevelClocks levels[] = {{30000, 900}, {50000, 1000}, {80000, 1100}};
      for (int i = 0; i < 300; ++i) {
        SiDpm2Level d[3];
        SiSqThrottle s[3];
        pt.level_values(ArrayView<const SiLevelClocks>(levels), false, ArrayView<SiDpm2Level>(d), ArrayView<SiSqThrottle>(s));
        if (d[1].max_ps != 102 || s[2].throttle != 0x3FFF0012u) failures.fetch_add(1);
        if (k == 0 && pt.write_tdp_limits(static_cast<uint32_t>(i % 20)) != SiPowerTuneStatus::Ok) failures.fetch_add(1);
        if (k == 1 && (pt.enable_cac(false) != SiPowerTuneStatus::Ok || pt.disable_cac() != SiPowerTuneStatus::Ok)) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK_EQ(failures.load(), 0);
  CHECK(!pt.features().cac_enabled);
}

}  // namespace

int main() {
  test_selection();
  test_generated_tables();
  test_fixed_point();
  test_leakage();
  test_cac_table();
  test_dte();
  test_tdp();
  test_containment();
  test_sq_ramping();
  test_initialize();
  test_initialize_with_ppm();
  test_initialize_failures();
  test_messages();
  test_threads();
  if (g_failed) {
    printf("AmdSiPowerTuneTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiPowerTuneTest: all passed\n");
  return 0;
}

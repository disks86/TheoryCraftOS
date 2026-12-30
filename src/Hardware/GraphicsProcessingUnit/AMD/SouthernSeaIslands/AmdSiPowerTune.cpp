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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPowerTune.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;
namespace t = tables;
namespace sic = smc::si::PP_SIslands_CacConfig;
namespace sid = smc::si::Smc_SIslands_DTE_Configuration;
namespace sip = smc::si::PP_SIslands_DPM2Parameters;
namespace sipapm = smc::si::PP_SIslands_PAPMParameters;
namespace sit = smc::si::SISLANDS_SMC_STATETABLE;
namespace sil = smc::si::PP_SIslands_Dpm2PerfLevel;
namespace msg = smc::msg;

const char* si_powertune_status_name(SiPowerTuneStatus status) {
  switch (status) {
    case SiPowerTuneStatus::Ok: return "ok";
    case SiPowerTuneStatus::NotGfx6: return "not a GFX6 chip";
    case SiPowerTuneStatus::BadLeakageRange: return "unusable CAC leakage voltage range";
    case SiPowerTuneStatus::LeakageOverflow: return "leakage outside the fixed-point range";
    case SiPowerTuneStatus::BadDte: return "DTE data with k = 0";
    case SiPowerTuneStatus::BadTdp: return "unusable TDP limits";
    case SiPowerTuneStatus::BadLevels: return "unusable performance levels";
    case SiPowerTuneStatus::BadBuffer: return "output of the wrong size";
    case SiPowerTuneStatus::NoFirmwareTable: return "no firmware table";
    case SiPowerTuneStatus::SmcFailed: return "SMC refused";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.1

namespace {

bool listed(uint16_t id, ArrayView<const uint16_t> ids) {
  for (uint16_t candidate : ids) {
    if (candidate == id) return true;
  }
  return false;
}

// One row of the 4.1 table: the device ids (empty: "others" / "all"), the five sets, PL2, and whether the DTE set is forced on (the 0x6798
// copy of tahiti).
struct SelectionRow {
  Chip chip;
  ArrayView<const uint16_t> ids;
  ArrayView<const t::SiCacEntry> weights, lcac, overrides;
  const t::SiPowerTuneData* data;
  const t::SiDteData* dte;
  bool pl2;
  bool force_dte;
};

constexpr uint16_t kT6798[] = {0x6798}, kT6799[] = {0x6799}, kTAruba[] = {0x6790, 0x6791, 0x6792, 0x679E}, kT679B[] = {0x679B},
                   kT679A[] = {0x679A};
constexpr uint16_t kPCuracaoXt[] = {0x6810, 0x6818}, kPCuracaoPro[] = {0x6819, 0x6811}, kPNeptune[] = {0x6800, 0x6806};
constexpr uint16_t kCvPro[] = {0x683B, 0x683F, 0x6829, 0x6835}, kCv682C[] = {0x682C}, kCvHeathrow[] = {0x6825, 0x6827},
                   kCvChelseaXt[] = {0x6824, 0x682D}, kCv682F[] = {0x682F}, kCv6820[] = {0x6820}, kCv6821[] = {0x6821},
                   kCvVenusPro[] = {0x6823, 0x682B, 0x6822, 0x682A};
constexpr uint16_t kOMarsPro[] = {0x6601, 0x6621, 0x6603, 0x6605}, kOMarsXt[] = {0x6600, 0x6606, 0x6620, 0x6604},
                   kOOlandPro[] = {0x6611, 0x6613, 0x6608}, kOOlandXt[] = {0x6610};
constexpr ArrayView<const uint16_t> kOthers{};

constexpr SelectionRow kSelection[] = {
    {Chip::Tahiti, kT6798, t::kSiCacWeightsTahiti, t::kSiLcacTahiti, t::kSiCacOverrideTahiti, &t::kSiPowerTuneTahiti, &t::kSiDteTahiti, false, true},
    {Chip::Tahiti, kT6799, t::kSiCacWeightsTahiti, t::kSiLcacTahiti, t::kSiCacOverrideTahiti, &t::kSiPowerTuneTahiti, &t::kSiDteNewZealand, false, false},
    {Chip::Tahiti, kTAruba, t::kSiCacWeightsTahiti, t::kSiLcacTahiti, t::kSiCacOverrideTahiti, &t::kSiPowerTuneTahiti, &t::kSiDteArubaPro, true, false},
    {Chip::Tahiti, kT679B, t::kSiCacWeightsTahiti, t::kSiLcacTahiti, t::kSiCacOverrideTahiti, &t::kSiPowerTuneTahiti, &t::kSiDteMalta, true, false},
    {Chip::Tahiti, kT679A, t::kSiCacWeightsTahiti, t::kSiLcacTahiti, t::kSiCacOverrideTahiti, &t::kSiPowerTuneTahiti, &t::kSiDteTahitiPro, true, false},
    {Chip::Tahiti, kOthers, t::kSiCacWeightsTahiti, t::kSiLcacTahiti, t::kSiCacOverrideTahiti, &t::kSiPowerTuneTahiti, &t::kSiDteTahiti, false, false},
    {Chip::Pitcairn, kPCuracaoXt, t::kSiCacWeightsPitcairn, t::kSiLcacPitcairn, t::kSiCacOverridePitcairn, &t::kSiPowerTunePitcairn, &t::kSiDteCuracaoXt, true, false},
    {Chip::Pitcairn, kPCuracaoPro, t::kSiCacWeightsPitcairn, t::kSiLcacPitcairn, t::kSiCacOverridePitcairn, &t::kSiPowerTunePitcairn, &t::kSiDteCuracaoPro, true, false},
    {Chip::Pitcairn, kPNeptune, t::kSiCacWeightsPitcairn, t::kSiLcacPitcairn, t::kSiCacOverridePitcairn, &t::kSiPowerTunePitcairn, &t::kSiDteNeptuneXt, true, false},
    {Chip::Pitcairn, kOthers, t::kSiCacWeightsPitcairn, t::kSiLcacPitcairn, t::kSiCacOverridePitcairn, &t::kSiPowerTunePitcairn, &t::kSiDtePitcairn, false, false},
    {Chip::CapeVerde, kCvPro, t::kSiCacWeightsCapeVerdePro, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteCapeVerde, false, false},
    {Chip::CapeVerde, kCv682C, t::kSiCacWeightsCapeVerdePro, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteSunXt, true, false},
    {Chip::CapeVerde, kCvHeathrow, t::kSiCacWeightsHeathrow, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteCapeVerde, false, false},
    {Chip::CapeVerde, kCvChelseaXt, t::kSiCacWeightsChelseaXt, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteCapeVerde, false, false},
    {Chip::CapeVerde, kCv682F, t::kSiCacWeightsChelseaPro, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteCapeVerde, false, false},
    {Chip::CapeVerde, kCv6820, t::kSiCacWeightsHeathrow, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteVenusXtx, false, false},
    {Chip::CapeVerde, kCv6821, t::kSiCacWeightsHeathrow, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteVenusXt, false, false},
    {Chip::CapeVerde, kCvVenusPro, t::kSiCacWeightsChelseaPro, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteVenusPro, false, false},
    {Chip::CapeVerde, kOthers, t::kSiCacWeightsCapeVerde, t::kSiLcacCapeVerde, t::kSiCacOverrideCapeVerde, &t::kSiPowerTuneCapeVerde, &t::kSiDteCapeVerde, false, false},
    {Chip::Oland, kOMarsPro, t::kSiCacWeightsMarsPro, t::kSiLcacMarsPro, t::kSiCacOverrideOland, &t::kSiPowerTuneMarsPro, &t::kSiDteMarsPro, true, false},
    {Chip::Oland, kOMarsXt, t::kSiCacWeightsMarsXt, t::kSiLcacMarsPro, t::kSiCacOverrideOland, &t::kSiPowerTuneMarsPro, &t::kSiDteMarsPro, true, false},
    {Chip::Oland, kOOlandPro, t::kSiCacWeightsOlandPro, t::kSiLcacMarsPro, t::kSiCacOverrideOland, &t::kSiPowerTuneMarsPro, &t::kSiDteMarsPro, true, false},
    {Chip::Oland, kOOlandXt, t::kSiCacWeightsOlandXt, t::kSiLcacMarsPro, t::kSiCacOverrideOland, &t::kSiPowerTuneMarsPro, &t::kSiDteMarsPro, true, false},
    {Chip::Oland, kOthers, t::kSiCacWeightsOland, t::kSiLcacOland, t::kSiCacOverrideOland, &t::kSiPowerTuneOland, &t::kSiDteOland, false, false},
    {Chip::Hainan, kOthers, t::kSiCacWeightsHainan, t::kSiLcacOland, t::kSiCacOverrideOland, &t::kSiPowerTuneHainan, &t::kSiDteSunXt, true, false},
};

constexpr uint16_t kMaxCu10[] = {0x6820, 0x6825, 0x6821, 0x6823, 0x6827, 0x6828, 0x6830, 0x6831, 0x6838, 0x6839, 0x683D};
constexpr uint16_t kMaxCu8[] = {0x682D, 0x6824, 0x682F, 0x6826, 0x683B, 0x683F, 0x6829};

}  // namespace

uint32_t si_max_cu(Chip chip, uint16_t device_id) {
  if (chip != Chip::CapeVerde) return 0;
  if (listed(device_id, kMaxCu10)) return 10;
  if (listed(device_id, kMaxCu8)) return 8;
  return 0;
}

bool si_select_powertune(Chip chip, uint16_t device_id, SiPowerTuneSelection* out) {
  // The rows of a chip are in table order with "others" last, so the first row that names the id (or has no ids) is the one.
  for (const SelectionRow& row : kSelection) {
    if (row.chip != chip) continue;
    if (row.ids.size() != 0 && !listed(device_id, row.ids)) continue;
    out->weights = row.weights;
    out->lcac = row.lcac;
    out->overrides = row.overrides;
    out->data = row.data;
    out->dte = *row.dte;
    out->pl2 = row.pl2;
    out->enable_powertune = row.data->enable_powertune_by_default;
    out->enable_dte = row.force_dte || row.dte->enable_dte_by_default;
    out->dte.enable_dte_by_default = out->enable_dte;
    out->max_cu = si_max_cu(chip, device_id);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 32.32 fixed point. Products and quotients are formed in 128 bits and rounded to nearest; a result outside int64 is refused.

namespace fixed32 {
namespace {

constexpr __int128 kInt64Min = static_cast<__int128>(INT64_MIN);
constexpr __int128 kInt64Max = static_cast<__int128>(INT64_MAX);

bool narrow(__int128 value, int64_t* out) {
  if (value < kInt64Min || value > kInt64Max) [[unlikely]] return false;
  *out = static_cast<int64_t>(value);
  return true;
}

// n / d rounded to nearest (halves away from zero), d != 0.
__int128 divide_rounded(__int128 n, __int128 d) {
  // Half the divisor moved onto the numerator away from zero, then the truncating division.
  const __int128 half = (d < 0 ? -d : d) / 2;
  return (n < 0 ? n - half : n + half) / d;
}

// ln 2 with 62 fraction bits.
constexpr __int128 kLn2Q62 = static_cast<__int128>(0x2C5C85FDF473DE6Bull);
constexpr int kQ = 62;

}  // namespace

bool from_fraction(int64_t numerator, int64_t denominator, int64_t* out) {
  if (denominator == 0) [[unlikely]] return false;
  return narrow(divide_rounded(static_cast<__int128>(numerator) * kOne, denominator), out);
}

bool mul(int64_t a, int64_t b, int64_t* out) {
  const __int128 product = static_cast<__int128>(a) * b;
  return narrow((product + (static_cast<__int128>(1) << 31)) >> 32, out);   // arithmetic shift: rounds half up
}

bool div(int64_t a, int64_t b, int64_t* out) {
  if (b == 0) [[unlikely]] return false;
  return narrow(divide_rounded(static_cast<__int128>(a) * kOne, b), out);
}

bool exp(int64_t x, int64_t* out) {
  // e^x = 2^k * e^r with k = round(x / ln 2), |r| <= ln 2 / 2; e^r from its series in Q62.
  const __int128 x_q62 = static_cast<__int128>(x) * (static_cast<__int128>(1) << (kQ - 32));
  const __int128 k = divide_rounded(x_q62, kLn2Q62);
  if (k > 31) [[unlikely]] return false;   // e^x >= 2^31: no 32.32 value
  if (k < -40) {                           // below 2^-33: rounds to 0
    *out = 0;
    return true;
  }
  const __int128 r = x_q62 - k * kLn2Q62;
  __int128 sum = static_cast<__int128>(1) << kQ;
  __int128 term = sum;
  for (int n = 1; n < 40; ++n) {
    term = ((term * r) >> kQ) / n;   // |r| < 0.35, so the product stays below 2^125
    if (term == 0) break;
    sum += term;
  }
  // sum is e^r in Q62 (between 0.7 and 1.42); scale by 2^k into Q32 with rounding.
  const int shift = kQ - 32 - static_cast<int>(k);   // 30 - k, between -1 and 70
  __int128 result;
  if (shift <= 0) {
    result = sum << -shift;
  } else if (shift >= 126) {
    result = 0;
  } else {
    result = (sum + (static_cast<__int128>(1) << (shift - 1))) >> shift;
  }
  return narrow(result, out);
}

int64_t to_int(int64_t a) {
  // The integer part toward zero; a branch-free form of a < 0 ? -((-a) >> 32) : a >> 32.
  const int64_t sign = a >> 63;   // 0 or -1
  const uint64_t magnitude = (static_cast<uint64_t>(a) ^ static_cast<uint64_t>(sign)) - static_cast<uint64_t>(sign);
  const int64_t whole = static_cast<int64_t>(magnitude >> 32);
  return (whole ^ sign) - sign;
}

}  // namespace fixed32

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.3

bool si_leakage(const t::SiPowerTuneData& data, uint32_t ileak, uint32_t vddc_mv, uint32_t temperature_mc, int64_t* leakage) {
  namespace f = fixed32;
  constexpr int64_t kCoefficientScale = 100000000;
  int64_t i_leakage, av, bv, t_slope, t_intercept, vddc, temperature, t_ref;
  if (!f::from_fraction(ileak, 100, &i_leakage) || !f::from_fraction(data.av, kCoefficientScale, &av) ||
      !f::from_fraction(data.bv, kCoefficientScale, &bv) || !f::from_fraction(data.t_slope, kCoefficientScale, &t_slope) ||
      !f::from_fraction(data.t_intercept, kCoefficientScale, &t_intercept) || !f::from_fraction(vddc_mv, 1000, &vddc) ||
      !f::from_fraction(temperature_mc, 1000, &temperature) || !f::from_fraction(data.t_ref, 1, &t_ref)) [[unlikely]] {
    return false;
  }
  // s = t_slope * V + t_intercept; kt = e^(s * T) / e^(s * t_ref); kv = av * e^(bv * V); leakage = ileak * kt * kv * V * 1000.
  int64_t s, sv, st, sref, e_t, e_ref, kt, bvv, e_v, kv, product;
  if (!f::mul(t_slope, vddc, &sv) || __builtin_add_overflow(sv, t_intercept, &s)) [[unlikely]] return false;
  if (!f::mul(s, temperature, &st) || !f::mul(s, t_ref, &sref) || !f::exp(st, &e_t) || !f::exp(sref, &e_ref)) [[unlikely]] return false;
  if (!f::div(e_t, e_ref, &kt)) [[unlikely]] return false;
  if (!f::mul(bv, vddc, &bvv) || !f::exp(bvv, &e_v) || !f::mul(av, e_v, &kv)) [[unlikely]] return false;
  if (!f::mul(i_leakage, kt, &product) || !f::mul(product, kv, &product) || !f::mul(product, vddc, &product)) [[unlikely]] return false;
  if (__builtin_mul_overflow(product, int64_t{1000}, &product)) [[unlikely]] return false;
  *leakage = f::to_int(product);
  return true;
}

namespace {

void put_be16(ByteView out, uint32_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value >> 8);
  out[at + 1] = static_cast<uint8_t>(value);
}
void put_be32(ByteView out, uint32_t at, uint32_t value) {
  put_be16(out, at, value >> 16);
  put_be16(out, at + 2, value);
}

}  // namespace

uint32_t si_cac_win_time(uint32_t cac_window, uint32_t xclk_10khz) {
  if (xclk_10khz == 0) return 0;
  const uint64_t window = uint64_t{(cac_window >> 16) & 0xFFu} * (cac_window & 0xFFFFu);
  return static_cast<uint32_t>(window * 100 / xclk_10khz);   // at most 255 * 65535 * 100: below 2^31
}

SiPowerTuneStatus si_build_cac_table(const SiCacInputs& in, ByteView out) {
  if (out.size() != sic::kSize) [[unlikely]] return SiPowerTuneStatus::BadBuffer;
  if (in.data == nullptr || in.leakage_vddc.size() == 0) [[unlikely]] return SiPowerTuneStatus::BadLeakageRange;
  const t::SiPowerTuneData& data = *in.data;
  // Step 2: the voltage range.
  uint32_t vmax = 0, vmin = 0xFFFFFFFFu;
  for (uint16_t v : in.leakage_vddc) {
    vmax = v > vmax ? v : vmax;
    vmin = v < vmin ? v : vmin;
  }
  if (data.lkge_lut_v0_percent > 100) [[unlikely]] return SiPowerTuneStatus::BadLeakageRange;
  vmin = static_cast<uint32_t>(uint64_t{vmin} * (100 - data.lkge_lut_v0_percent) / 100);
  if (vmin > 0xFFFF || vmin > vmax || vmin == 0 || vmax == 0) [[unlikely]] return SiPowerTuneStatus::BadLeakageRange;
  const uint32_t vstep = (vmax - vmin + 31) / 32;
  // vmin re-derived from vmax; a step so wide that it reaches 0 V leaves no usable table (the document does not say: refused).
  if (uint64_t{31} * vstep >= vmax) [[unlikely]] return SiPowerTuneStatus::BadLeakageRange;
  vmin = vmax - 31 * vstep;

  uint8_t bytes[sic::kSize] = {};
  const ByteView table(bytes, sizeof(bytes));
  // Steps 3 to 6: row i at 60 + 4 i degrees, column j at vmax - j * vstep stored at [i][31 - j] (column 0 is vmin).
  for (uint32_t i = 0; i < kSiLeakageRows; ++i) {
    const uint32_t temperature_mc = 1000 * (kSiLeakageT0 + kSiLeakageTstep * i);
    for (uint32_t j = 0; j < kSiLeakageColumns; ++j) {
      const uint32_t v = vmax - vstep * j;
      int64_t leakage = 0;
      if (!si_leakage(data, in.cac_leakage, v, temperature_mc, &leakage)) [[unlikely]] return SiPowerTuneStatus::LeakageOverflow;
      // A negative leakage cannot come from these formulas with the tables' positive coefficients; it is stored as 0.
      const int64_t quarter = leakage / 4;
      const uint32_t smc = quarter < 0 ? 0u : quarter > 0xFFFF ? 0xFFFFu : static_cast<uint32_t>(quarter);
      put_be16(table, sic::kCac_lkge_lut + sic::kCac_lkge_lutStride * (i * kSiLeakageColumns + (kSiLeakageColumns - 1 - j)), smc);
    }
  }
  // Step 7: the header.
  put_be32(table, sic::kR_LL, static_cast<uint32_t>((uint32_t{in.load_line_slope} << 12) / 100));
  put_be32(table, sic::kL2numWin_TDP, data.l2_lta_window_size_default);
  table[sic::kLts_truncate_n] = data.lts_truncate_default;
  table[sic::kSHIFT_N] = data.shift_n_default;
  put_be32(table, sic::kLkge_lut_V0, vmin);
  put_be32(table, sic::kLkge_lut_Vstep, vstep);
  put_be32(table, sic::kWinTime, si_cac_win_time(in.cac_window, in.xclk_10khz));
  put_be32(table, sic::kCalculation_repeats, kSiCalculationRepeats);
  put_be32(table, sic::kDc_cac, 0);
  table[sic::kLog2_PG_LKG_SCALE] = kSiLog2PgLkgScale;
  table[sic::kCac_temp] = data.operating_temp;
  put_be32(table, sic::kLkge_lut_T0, kSiLeakageT0);
  put_be32(table, sic::kLkge_lut_Tstep, kSiLeakageTstep);
  if (!out.copy_from(ConstByteView(bytes, sizeof(bytes)))) [[unlikely]] return SiPowerTuneStatus::BadBuffer;
  return SiPowerTuneStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.4

SiPowerTuneStatus si_build_dte_table(const t::SiDteData& dte, ByteView out) {
  if (out.size() != sid::kSize) [[unlikely]] return SiPowerTuneStatus::BadBuffer;
  if (dte.k == 0) [[unlikely]] return SiPowerTuneStatus::BadDte;
  uint8_t bytes[sid::kSize] = {};
  const ByteView table(bytes, sizeof(bytes));
  const uint32_t k = dte.k < sid::kTauElements ? dte.k : sid::kTauElements;
  const uint32_t tdep_count = dte.tdep_count < sid::kTdep_tauElements ? dte.tdep_count : sid::kTdep_tauElements;
  // With temperature-dependent entries only k - 1 stages are copied; K keeps the uncut value.
  const uint32_t stages = tdep_count != 0 ? k - 1 : k;
  for (uint32_t i = 0; i < stages; ++i) {
    put_be32(table, sid::kTau + sid::kTauStride * i, dte.tau[i]);
    put_be32(table, sid::kR + sid::kRStride * i, dte.r[i]);
  }
  put_be32(table, sid::kK, k);
  put_be32(table, sid::kT0, dte.t0);
  put_be32(table, sid::kMaxT, dte.max_t);
  table[sid::kWindowSize] = dte.window_size;
  table[sid::kTdep_count] = static_cast<uint8_t>(tdep_count);
  table[sid::kTemp_select] = dte.temp_select;
  table[sid::kDTE_mode] = dte.dte_mode;
  for (uint32_t i = 0; i < tdep_count; ++i) {
    table[sid::kT_limits + sid::kT_limitsStride * i] = dte.t_limits[i];
    put_be32(table, sid::kTdep_tau + sid::kTdep_tauStride * i, dte.tdep_tau[i]);
    put_be32(table, sid::kTdep_R + sid::kTdep_RStride * i, dte.tdep_r[i]);
  }
  put_be32(table, sid::kTthreshold, dte.t_threshold);
  if (!out.copy_from(ConstByteView(bytes, sizeof(bytes)))) [[unlikely]] return SiPowerTuneStatus::BadBuffer;
  return SiPowerTuneStatus::Ok;
}

bool si_update_dte_from_pl2(t::SiDteData* dte, uint32_t tdp_limit, uint32_t near_tdp_limit) {
  if (near_tdp_limit == 0 || near_tdp_limit > tdp_limit) [[unlikely]] return false;
  constexpr uint32_t kTSplit[] = {10, 15, 20, 25, 30};
  const int64_t span = int64_t{dte->max_t} - dte->t0 / 1000;
  if (span < 0) [[unlikely]] return false;
  const uint32_t k = dte->k < 5 ? dte->k : 5;
  uint32_t r[5];
  for (uint32_t i = 0; i < 5; ++i) r[i] = dte->r[i];
  for (uint32_t i = 0; i < k; ++i) {
    const uint64_t value = uint64_t{kTSplit[i]} * static_cast<uint64_t>(span) * 16384 / (uint64_t{near_tdp_limit} * 100);
    if (value > 0xFFFFFFFFu) [[unlikely]] return false;
    r[i] = static_cast<uint32_t>(value);
  }
  if (uint64_t{r[4]} * 2 > 0xFFFFFFFFu) [[unlikely]] return false;
  for (uint32_t i = 0; i < 5; ++i) dte->r[i] = r[i];
  dte->tdep_count = 3;
  dte->tdep_r[1] = r[4] * 2;
  for (uint32_t i = 2; i < 16; ++i) dte->tdep_r[i] = r[4];
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.5

SiPowerTuneStatus si_adjusted_tdp_limits(bool raise, uint32_t adjustment, uint32_t tdp, uint32_t near_tdp_adjusted, uint32_t tdp_od_limit,
                                         SiTdpLimits* out) {
  if (adjustment > tdp_od_limit) [[unlikely]] return SiPowerTuneStatus::BadTdp;
  const uint64_t max = uint64_t{tdp} * 2;
  uint64_t tdp_new, near_new;
  if (raise) {
    tdp_new = (100 + uint64_t{adjustment}) * tdp / 100;
    near_new = uint64_t{near_tdp_adjusted} + (tdp_new - tdp);
  } else {
    // The adjustment may exceed 100 only through an OD limit above 100: the limit would go negative (refused as 0).
    tdp_new = adjustment >= 100 ? 0 : (100 - uint64_t{adjustment}) * tdp / 100;
    const uint64_t d = tdp - tdp_new;
    near_new = d < near_tdp_adjusted ? near_tdp_adjusted - d : 0;
  }
  if (tdp_new == 0 || tdp_new > max || near_new == 0 || near_new > tdp_new) [[unlikely]] return SiPowerTuneStatus::BadTdp;
  if (tdp_new > 0xFFFFFFFFu) [[unlikely]] return SiPowerTuneStatus::BadTdp;   // a raise of a limit near 2^32
  out->tdp = static_cast<uint32_t>(tdp_new);
  out->near_tdp = static_cast<uint32_t>(near_new);   // at most tdp_new
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus si_dpm2_parameters(const SiTdpLimits& limits, SiDpm2Parameters* out) {
  const uint64_t tdp = uint64_t{limits.tdp} * 1000;
  const uint64_t near_tdp = uint64_t{limits.near_tdp} * 1000;
  const uint64_t safe = (uint64_t{limits.near_tdp} * 80 / 100) * 1000;
  if (tdp > 0xFFFFFFFFu || near_tdp > 0xFFFFFFFFu) [[unlikely]] return SiPowerTuneStatus::BadTdp;
  out->tdp_limit = static_cast<uint32_t>(tdp);
  out->near_tdp_limit = static_cast<uint32_t>(near_tdp);
  out->safe_power_limit = static_cast<uint32_t>(safe);
  return SiPowerTuneStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.6 / 4.7

uint16_t si_power_efficiency_ratio(uint16_t vcur_mv, uint16_t vprev_mv) {
  if (vcur_mv == 0 || vprev_mv == 0) return 0;
  const uint64_t vcur2 = uint64_t{vcur_mv} * vcur_mv, vprev2 = uint64_t{vprev_mv} * vprev_mv;
  const uint64_t ratio = 1024 * vcur2 * (1000 + kSiEfficiencyMarginPermille) / 1000 / vprev2;   // at most 2^10 * 2^32 * 1010: fits 64 bits
  return ratio > 0xFFFF ? 0 : static_cast<uint16_t>(ratio);
}

SiPowerTuneStatus si_power_containment_values(ArrayView<const SiLevelClocks> levels, bool uvd_powertune_disabled, ArrayView<SiDpm2Level> out) {
  const uint64_t n = levels.size();
  if (n == 0 || n > kSiMaxPerformanceLevels || out.size() != n) [[unlikely]] return SiPowerTuneStatus::BadLevels;
  SiDpm2Level values[kSiMaxPerformanceLevels] = {};
  const uint32_t level0 = levels[0].sclk_10khz;
  for (uint32_t i = 1; i < n; ++i) {
    const SiLevelClocks& prev = levels[i - 1];
    const uint32_t max_sclk = levels[i].sclk_10khz;
    uint64_t min_sclk;
    if (kSiPulseSkipPercent == 0 || prev.sclk_10khz == max_sclk || uvd_powertune_disabled) {
      min_sclk = max_sclk;
    } else {
      min_sclk = i == 1 ? prev.sclk_10khz : uint64_t{prev.sclk_10khz} * kSiPulseSkipPercent / 100;
    }
    min_sclk = min_sclk < level0 ? level0 : min_sclk;
    // A minimum above the level's own clock (level 0 above a later one) would make MaxPS negative: refused like the other errors.
    if (prev.sclk_10khz > max_sclk || min_sclk == 0 || min_sclk > max_sclk) [[unlikely]] return SiPowerTuneStatus::BadLevels;
    SiDpm2Level& v = values[i];
    v.max_ps = static_cast<uint8_t>(256 * (max_sclk - min_sclk) / max_sclk);   // below 256 since min_sclk > 0
    v.near_tdp_dec = kSiNearTdpDec;
    v.above_safe_inc = kSiAboveSafeInc;
    v.below_safe_inc = kSiBelowSafeInc;
    v.power_efficiency_ratio = si_power_efficiency_ratio(levels[i].std_vddc_mv, prev.std_vddc_mv);
  }
  for (uint32_t i = 0; i < n; ++i) out[i] = values[i];
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus si_encode_dpm2_level(const SiDpm2Level& level, ByteView out) {
  if (out.size() != sil::kSize) [[unlikely]] return SiPowerTuneStatus::BadBuffer;
  out.fill(0);
  out[sil::kMaxPS] = level.max_ps;
  out[sil::kNearTDPDec] = level.near_tdp_dec;
  out[sil::kAboveSafeInc] = level.above_safe_inc;
  out[sil::kBelowSafeInc] = level.below_safe_inc;
  put_be16(out, sil::kPwrEfficiencyRatio, level.power_efficiency_ratio);
  return SiPowerTuneStatus::Ok;
}

namespace {

// The ramping constants must fit their fields (4.7: otherwise ramping is off); checked once here at compile time.
constexpr bool fits(driver::RegisterField field, uint32_t value) { return (value << field.shift & field.mask()) >> field.shift == value; }
static_assert(fits(g6::kSqPowerThrottle_MinPower, kSiSqMinPower) && fits(g6::kSqPowerThrottle_MaxPower, kSiSqMaxPower) &&
              fits(g6::kSqPowerThrottle2_MaxPowerDelta, kSiSqMaxPowerDelta) && fits(g6::kSqPowerThrottle2_StiSize, kSiSqStiSize) &&
              fits(g6::kSqPowerThrottle2_LtiRatio, kSiSqLtiRatio));
static_assert(kSiSqThrottleOff == (g6::kSqPowerThrottle_MinPower.mask() | g6::kSqPowerThrottle_MaxPower.mask()));
static_assert(kSiSqThrottle2Off ==
              (g6::kSqPowerThrottle2_MaxPowerDelta.mask() | g6::kSqPowerThrottle2_StiSize.mask() | g6::kSqPowerThrottle2_LtiRatio.mask()));

constexpr uint32_t kRampThrottle = g6::kSqPowerThrottle_MinPower.place(kSiSqMinPower) | g6::kSqPowerThrottle_MaxPower.place(kSiSqMaxPower);
constexpr uint32_t kRampThrottle2 = g6::kSqPowerThrottle2_MaxPowerDelta.place(kSiSqMaxPowerDelta) |
                                    g6::kSqPowerThrottle2_StiSize.place(kSiSqStiSize) | g6::kSqPowerThrottle2_LtiRatio.place(kSiSqLtiRatio);

}  // namespace

bool si_sq_ramping_values(bool enabled, uint32_t sq_ramping_threshold, ArrayView<const SiLevelClocks> levels, ArrayView<SiSqThrottle> out) {
  const bool ramping = enabled && sq_ramping_threshold != 0;
  const uint64_t n = levels.size() < out.size() ? levels.size() : out.size();
  for (uint64_t i = 0; i < n; ++i) {
    const bool throttle = ramping && levels[i].sclk_10khz >= sq_ramping_threshold;
    out[i].throttle = throttle ? kRampThrottle : kSiSqThrottleOff;
    out[i].throttle2 = throttle ? kRampThrottle2 : kSiSqThrottle2Off;
  }
  return ramping;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.8

AmdSiPowerTune::AmdSiPowerTune(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, uint16_t device_id) : access_(access), smc_(smc) {
  gfx6_ = chip_info(chip).generation == Generation::Gfx6 && si_select_powertune(chip, device_id, &selection_);
  if (!gfx6_) return;
  // 4.1: "PowerTune by default" turns containment, CAC and SQ ramping on; DTE comes from the DTE set; the long-term average is supported.
  features_.containment = selection_.enable_powertune;
  features_.cac = selection_.enable_powertune;
  features_.sq_ramping = selection_.enable_powertune;
  features_.dte = selection_.enable_dte;
  features_.long_term_average = true;
}

AmdSiPowerTune::Features AmdSiPowerTune::features() {
  kernel::ScopedMutex lock(mutex_);
  return features_;
}

SiPowerTuneStatus AmdSiPowerTune::table_address(SmcHeaderField field, uint32_t bytes, uint32_t* address) {
  uint32_t a = 0;
  if (smc_.header_address(field, &a) != SmcStatus::Ok) [[unlikely]] return SiPowerTuneStatus::NoFirmwareTable;
  const uint32_t limit = smc_.ram_limit();
  if (a == 0 || (a & 3) != 0 || a > limit || limit - a < bytes) [[unlikely]] return SiPowerTuneStatus::NoFirmwareTable;
  *address = a;
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::program_cac_lists() {
  // 4.2: LCAC, then the override list, then the weights; every entry one read-modify-write of its own.
  const ArrayView<const t::SiCacEntry> lists[] = {selection_.lcac, selection_.overrides, selection_.weights};
  for (const ArrayView<const t::SiCacEntry>& list : lists) {
    for (const t::SiCacEntry& entry : list) {
      const uint32_t bits = (entry.value << entry.shift) & entry.mask;
      if (entry.space == t::SiCacSpace::Cgind) {
        // Unscaled offset in the SMC space; addresses from 0xC0040000 up are neither read nor written.
        if (entry.offset >= kSiCgindEnd - kSiCgindBase) continue;
        const uint32_t address = kSiCgindBase + entry.offset;
        access_.smc_write(address, (access_.smc_read(address) & ~entry.mask) | bits);
      } else {
        if (entry.offset > 0xFFFFFFFFu / 4) [[unlikely]] continue;   // no register at such an index
        const uint32_t address = entry.offset * 4;
        access_.write(address, (access_.read(address) & ~entry.mask) | bits);
      }
    }
  }
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::upload_cac_table(const SiPowerTunePowerPlay& powerplay, uint32_t xclk_10khz) {
  // Step 1: the window, then read back.
  access_.update(g6::kCgCacCtrl, g6::kCgCacCtrl_CacWindowMask, selection_.data->cac_window);
  const uint32_t window = (access_.read(g6::kCgCacCtrl) & g6::kCgCacCtrl_CacWindowMask) >> g6::kCgCacCtrl_CacWindowShift;
  SiCacInputs in;
  in.data = selection_.data;
  in.leakage_vddc = powerplay.leakage_vddc;
  in.cac_leakage = powerplay.cac_leakage;
  in.load_line_slope = powerplay.load_line_slope;
  in.xclk_10khz = xclk_10khz;
  in.cac_window = window;
  uint8_t bytes[sic::kSize];
  if (const SiPowerTuneStatus s = si_build_cac_table(in, ByteView(bytes, sizeof(bytes))); s != SiPowerTuneStatus::Ok) [[unlikely]] return s;
  // Step 8: the table, then ticks_per_us.
  uint32_t table = 0, soft = 0;
  if (const SiPowerTuneStatus s = table_address(SmcHeaderField::CacConfig, sic::kSize, &table); s != SiPowerTuneStatus::Ok) [[unlikely]] return s;
  if (const SiPowerTuneStatus s = table_address(SmcHeaderField::SoftRegisters, kSiSoftRegisterTicksPerUs + 4, &soft);
      s != SiPowerTuneStatus::Ok) [[unlikely]] {
    return s;
  }
  if (smc_.write_ram(table, ConstByteView(bytes, sizeof(bytes))) != SmcStatus::Ok) [[unlikely]] return SiPowerTuneStatus::NoFirmwareTable;
  if (smc_.write_ram_word(soft + kSiSoftRegisterTicksPerUs, xclk_10khz / 100) != SmcStatus::Ok) [[unlikely]] {
    return SiPowerTuneStatus::NoFirmwareTable;
  }
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::upload_dte_table() {
  uint8_t bytes[sid::kSize];
  if (const SiPowerTuneStatus s = si_build_dte_table(selection_.dte, ByteView(bytes, sizeof(bytes))); s != SiPowerTuneStatus::Ok) [[unlikely]] {
    return s;
  }
  uint32_t table = 0;
  if (const SiPowerTuneStatus s = table_address(SmcHeaderField::DteConfig, sid::kSize, &table); s != SiPowerTuneStatus::Ok) [[unlikely]] return s;
  if (smc_.write_ram(table, ConstByteView(bytes, sizeof(bytes))) != SmcStatus::Ok) [[unlikely]] return SiPowerTuneStatus::NoFirmwareTable;
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::upload_tdp_limits_locked(uint32_t adjustment) {
  SiTdpLimits limits;
  if (const SiPowerTuneStatus s = si_adjusted_tdp_limits(false, adjustment, tdp_limit_, near_tdp_limit_adjusted_, tdp_od_limit_, &limits);
      s != SiPowerTuneStatus::Ok) [[unlikely]] {
    return s;
  }
  SiDpm2Parameters params;
  if (const SiPowerTuneStatus s = si_dpm2_parameters(limits, &params); s != SiPowerTuneStatus::Ok) [[unlikely]] return s;
  // The `_2` variant: NearTDPLimit and SafePowerLimit from near_tdp_limit_adjusted itself.
  SiDpm2Parameters second;
  if (const SiPowerTuneStatus s = si_dpm2_parameters(SiTdpLimits{limits.tdp, near_tdp_limit_adjusted_}, &second);
      s != SiPowerTuneStatus::Ok) [[unlikely]] {
    return s;
  }
  uint32_t state = 0;
  if (const SiPowerTuneStatus s = table_address(SmcHeaderField::StateTable, sit::kDpm2Params + sip::kSize, &state);
      s != SiPowerTuneStatus::Ok) [[unlikely]] {
    return s;
  }
  uint8_t three[12];
  const ByteView first(three, sizeof(three));
  put_be32(first, 0, params.tdp_limit);
  put_be32(first, 4, params.near_tdp_limit);
  put_be32(first, 8, params.safe_power_limit);
  if (smc_.write_ram(state + sit::kDpm2Params + sip::kTDPLimit, ConstByteView(three, sizeof(three))) != SmcStatus::Ok) [[unlikely]] {
    return SiPowerTuneStatus::NoFirmwareTable;
  }
  if (enable_ppm_) {
    uint8_t papm[sipapm::kSize];
    const ByteView p(papm, sizeof(papm));
    put_be32(p, sipapm::kNearTDPLimitTherm, ppm_dgpu_tdp_);
    put_be32(p, sipapm::kDGPU_T_Limit, ppm_tj_max_);
    put_be32(p, sipapm::kDGPU_T_Warning, kSiPapmTWarning);
    put_be32(p, sipapm::kDGPU_T_Hysteresis, kSiPapmTHysteresis);
    put_be32(p, sipapm::kPlatformPowerLimit, 0xFFFFFFFFu);
    put_be32(p, sipapm::kNearTDPLimitPAPM, 0xFFFFFFFFu);
    uint32_t table = 0;
    if (const SiPowerTuneStatus s = table_address(SmcHeaderField::PapmParameters, sipapm::kSize, &table); s != SiPowerTuneStatus::Ok) [[unlikely]] {
      return s;
    }
    if (smc_.write_ram(table, ConstByteView(papm, sizeof(papm))) != SmcStatus::Ok) [[unlikely]] return SiPowerTuneStatus::NoFirmwareTable;
  }
  uint8_t two[8];
  const ByteView pair(two, sizeof(two));
  put_be32(pair, 0, second.near_tdp_limit);
  put_be32(pair, 4, second.safe_power_limit);
  if (smc_.write_ram(state + sit::kDpm2Params + sip::kNearTDPLimit, ConstByteView(two, sizeof(two))) != SmcStatus::Ok) [[unlikely]] {
    return SiPowerTuneStatus::NoFirmwareTable;
  }
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::initialize(const SiPowerTunePowerPlay& powerplay, uint32_t xclk_10khz) {
  if (!gfx6_) [[unlikely]] return SiPowerTuneStatus::NotGfx6;
  kernel::ScopedMutex lock(mutex_);
  tdp_limit_ = powerplay.tdp_limit;
  near_tdp_limit_ = powerplay.near_tdp_limit;
  near_tdp_limit_adjusted_ = powerplay.near_tdp_limit;
  tdp_od_limit_ = powerplay.tdp_od_limit;
  sq_ramping_threshold_ = powerplay.sq_ramping_threshold;
  enable_ppm_ = powerplay.enable_ppm;
  ppm_dgpu_tdp_ = powerplay.ppm_dgpu_tdp;
  ppm_tj_max_ = powerplay.ppm_tj_max;
  SiPowerTuneStatus first = SiPowerTuneStatus::Ok;
  const auto note = [&first](SiPowerTuneStatus s) {
    if (first == SiPowerTuneStatus::Ok) first = s;
  };
  // 4.4: the PL2 rescale at init (the data stays as it is when the limits do not allow it, as the drivers leave it).
  if (features_.dte && selection_.pl2) (void)si_update_dte_from_pl2(&selection_.dte, powerplay.tdp_limit, powerplay.near_tdp_limit);
  // 4.8 step 2: the CAC table; a failure turns CAC and containment off.
  if (features_.cac) {
    if (const SiPowerTuneStatus s = upload_cac_table(powerplay, xclk_10khz); s != SiPowerTuneStatus::Ok) [[unlikely]] {
      features_.cac = false;
      features_.containment = false;
      note(s);
    }
  }
  // Step 3: the hardware CAC manager.
  if (features_.cac) note(program_cac_lists());
  // Step 4: the DTE table.
  if (features_.dte) {
    if (const SiPowerTuneStatus s = upload_dte_table(); s != SiPowerTuneStatus::Ok) [[unlikely]] {
      features_.dte = false;
      note(s);
    }
  }
  // Step 5: the TDP limits and the `_2` variant.
  if (features_.containment) {
    if (const SiPowerTuneStatus s = upload_tdp_limits_locked(0); s != SiPowerTuneStatus::Ok) [[unlikely]] {
      features_.containment = false;
      note(s);
    }
  }
  return first;
}

SiPowerTuneStatus AmdSiPowerTune::write_tdp_limits(uint32_t adjustment) {
  if (!gfx6_) [[unlikely]] return SiPowerTuneStatus::NotGfx6;
  kernel::ScopedMutex lock(mutex_);
  if (!features_.containment) return SiPowerTuneStatus::Ok;   // only with power containment on (4.5)
  return upload_tdp_limits_locked(adjustment);
}

SiPowerTuneStatus AmdSiPowerTune::enable_cac(bool state_has_video) {
  if (!gfx6_) [[unlikely]] return SiPowerTuneStatus::NotGfx6;
  kernel::ScopedMutex lock(mutex_);
  if (!features_.cac || video_blocks_powertune(state_has_video)) return SiPowerTuneStatus::Ok;
  if (features_.long_term_average && smc_.send(msg::kPPSMC_CACLongTermAvgEnable) != SmcStatus::Ok) features_.long_term_average = false;
  if (smc_.send(msg::kEnableCac) != SmcStatus::Ok) [[unlikely]] {
    features_.cac_enabled = false;
    return SiPowerTuneStatus::SmcFailed;
  }
  features_.cac_enabled = true;
  if (features_.dte && smc_.send(msg::kEnableDTE) != SmcStatus::Ok) [[unlikely]] return SiPowerTuneStatus::SmcFailed;
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::disable_cac() {
  if (!gfx6_) [[unlikely]] return SiPowerTuneStatus::NotGfx6;
  kernel::ScopedMutex lock(mutex_);
  if (!features_.cac_enabled) return SiPowerTuneStatus::Ok;
  bool ok = true;
  if (features_.dte) ok &= smc_.send(msg::kDisableDTE) == SmcStatus::Ok;
  ok &= smc_.send(msg::kDisableCac) == SmcStatus::Ok;
  if (features_.long_term_average) ok &= smc_.send(msg::kPPSMC_CACLongTermAvgDisable) == SmcStatus::Ok;
  features_.cac_enabled = false;
  return ok ? SiPowerTuneStatus::Ok : SiPowerTuneStatus::SmcFailed;
}

SiPowerTuneStatus AmdSiPowerTune::enable_containment(bool state_has_video) {
  if (!gfx6_) [[unlikely]] return SiPowerTuneStatus::NotGfx6;
  kernel::ScopedMutex lock(mutex_);
  if (!features_.containment || video_blocks_powertune(state_has_video)) return SiPowerTuneStatus::Ok;
  if (smc_.send(msg::kPPSMC_TDPClampingActive) != SmcStatus::Ok) [[unlikely]] {
    features_.containment_enabled = false;
    return SiPowerTuneStatus::SmcFailed;
  }
  features_.containment_enabled = true;
  return SiPowerTuneStatus::Ok;
}

SiPowerTuneStatus AmdSiPowerTune::disable_containment() {
  if (!gfx6_) [[unlikely]] return SiPowerTuneStatus::NotGfx6;
  kernel::ScopedMutex lock(mutex_);
  if (!features_.containment_enabled) return SiPowerTuneStatus::Ok;
  features_.containment_enabled = false;
  if (smc_.send(msg::kPPSMC_TDPClampingInactive) != SmcStatus::Ok) [[unlikely]] return SiPowerTuneStatus::SmcFailed;
  return SiPowerTuneStatus::Ok;
}

void AmdSiPowerTune::level_values(ArrayView<const SiLevelClocks> levels, bool state_has_video, ArrayView<SiDpm2Level> dpm2,
                                  ArrayView<SiSqThrottle> sq) {
  kernel::ScopedMutex lock(mutex_);
  dpm2.fill(SiDpm2Level{});
  if (gfx6_ && features_.containment) {
    if (si_power_containment_values(levels, video_blocks_powertune(state_has_video), dpm2) != SiPowerTuneStatus::Ok) [[unlikely]] {
      features_.containment = false;   // 1.5: the feature is turned off and the conversion goes on
      dpm2.fill(SiDpm2Level{});
    }
  }
  if (!si_sq_ramping_values(gfx6_ && features_.sq_ramping, sq_ramping_threshold_, levels, sq)) features_.sq_ramping = false;
}

}  // namespace hardware::amd_si

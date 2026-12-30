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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCaymanDpm.hpp"
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;
namespace r7 = reg::r7;
namespace sl = smc_layout;
namespace pt = power_tables;
using amd_radeon::IndexSpace;
using driver::RegisterField;

constexpr uint32_t kGapVblankOrWm = 0, kGapVblank = 1, kGapIgnore = 3;   // R600R700.Dpm.md section 4: the display gap kinds
constexpr uint32_t kMrdckPdnb = 0xFFu << 8, kMrdckReset = 0xFFu << 16, kMrdckBypass = 0xFFu << 24;
constexpr uint32_t kThermalRangeLowC = 90, kThermalRangeHighC = 120;
constexpr uint32_t kDpmEventSourceDigital = 2;

uint32_t place(RegisterField f, uint32_t reg, uint32_t value) { return (reg & ~f.mask()) | f.place(value); }

// A big-endian writer over a fixed-size image; every put is bounds-checked against the view.
class BeWriter {
 public:
  explicit BeWriter(ByteView out) : out_(out) {}
  bool ok() const { return ok_; }
  void u8(uint32_t offset, uint32_t value) { put(offset, 1, value); }
  void u16(uint32_t offset, uint32_t value) { put(offset, 2, value); }
  void u32(uint32_t offset, uint32_t value) { put(offset, 4, value); }

 private:
  void put(uint32_t offset, uint32_t bytes, uint32_t value) {
    if (offset > out_.size() || bytes > out_.size() - offset) [[unlikely]] {
      ok_ = false;
      return;
    }
    for (uint32_t i = 0; i < bytes; ++i) out_[offset + i] = static_cast<uint8_t>(value >> (8 * (bytes - 1 - i)));
  }
  ByteView out_;
  bool ok_ = true;
};

void put_voltage(BeWriter& w, uint32_t base, const CySmcVoltage& v) {
  namespace vv = sl::nislands_smc_voltage_value;
  w.u16(base + vv::kValue, v.value);
  w.u8(base + vv::kIndex, v.index);
}

void put_level(BeWriter& w, uint32_t base, const NiSmcLevel& l) {
  namespace pl = sl::nislands_smc_hw_performance_level;
  namespace sc = sl::nislands_smc_sclk_value;
  namespace mc = sl::nislands_smc_mclk_value;
  namespace d2 = sl::pp_nislands_dpm2perflevel;
  w.u8(base + pl::kArbValue, l.arb);
  w.u8(base + pl::kAcIndex, l.ac_index);
  w.u8(base + pl::kDisplayWatermark, l.display_watermark);
  w.u8(base + pl::kGen2Pcie, l.gen2_pcie);
  w.u8(base + pl::kStrobeMode, l.strobe_mode);
  w.u8(base + pl::kMcFlags, l.mc_flags);
  w.u32(base + pl::kAT, l.at);
  w.u32(base + pl::kBSp, l.bsp);
  const uint32_t s = base + pl::kSclk;
  w.u32(s + sc::kVCgSpllFuncCntl, l.spll_func_cntl);
  w.u32(s + sc::kVCgSpllFuncCntl2, l.spll_func_cntl_2);
  w.u32(s + sc::kVCgSpllFuncCntl3, l.spll_func_cntl_3);
  w.u32(s + sc::kVCgSpllFuncCntl4, l.spll_func_cntl_4);
  w.u32(s + sc::kVCgSpllSpreadSpectrum, l.spll_ss);
  w.u32(s + sc::kVCgSpllSpreadSpectrum2, l.spll_ss_2);
  w.u32(s + sc::kSclkValue, l.sclk);
  const uint32_t m = base + pl::kMclk;
  w.u32(m + mc::kVMpllAdFuncCntl, l.mpll_ad);
  w.u32(m + mc::kVMpllAdFuncCntl2, l.mpll_ad_2);
  w.u32(m + mc::kVMpllDqFuncCntl, l.mpll_dq);
  w.u32(m + mc::kVMpllDqFuncCntl2, l.mpll_dq_2);
  w.u32(m + mc::kVMclkPwrmgtCntl, l.mclk_pwrmgt);
  w.u32(m + mc::kVDllCntl, l.dll_cntl);
  w.u32(m + mc::kVMpllSs, l.mpll_ss1);
  w.u32(m + mc::kVMpllSs2, l.mpll_ss2);
  w.u32(m + mc::kMclkValue, l.mclk);
  put_voltage(w, base + pl::kVddc, l.vddc);
  put_voltage(w, base + pl::kMvdd, l.mvdd);
  put_voltage(w, base + pl::kVddci, l.vddci);
  put_voltage(w, base + pl::kStdVddc, l.std_vddc);
  w.u8(base + pl::kStateFlags, l.state_flags);
  w.u8(base + pl::kArbRefreshState, l.arb_refresh);
  w.u32(base + pl::kSqPowerThrottle, l.sq_power_throttle);
  w.u32(base + pl::kSqPowerThrottle2, l.sq_power_throttle_2);
  const uint32_t d = base + pl::kDpm2;
  w.u8(d + d2::kMaxPs, l.dpm2.max_ps);
  w.u8(d + d2::kNearTdpDec, l.dpm2.near_tdp_dec);
  w.u8(d + d2::kAboveSafeInc, l.dpm2.above_safe_inc);
  w.u8(d + d2::kBelowSafeInc, l.dpm2.below_safe_inc);
}

void put_single(BeWriter& w, uint32_t base, uint8_t flags, const NiSmcLevel& level) {
  namespace ss = sl::nislands_smc_swstate_single;
  w.u8(base + ss::kFlags, flags);
  w.u8(base + ss::kLevelCount, 1);
  put_level(w, base + ss::kLevel, level);
}

void put_dpm2(BeWriter& w, uint32_t base, const NiDpm2Params& p) {
  namespace dp = sl::pp_nislands_dpm2parameters;
  w.u32(base + dp::kTdpLimit, p.tdp);
  w.u32(base + dp::kNearTdpLimit, p.near_tdp);
  w.u32(base + dp::kSafePowerLimit, p.safe);
  w.u32(base + dp::kPowerBoostLimit, p.boost);
}

void put_driver(BeWriter& w, uint32_t base, const NiSmcSwState& state) {
  namespace sw = sl::nislands_smc_swstate;
  w.u8(base + sw::kFlags, state.flags);
  w.u8(base + sw::kLevelCount, state.count);
  for (uint32_t i = 0; i < ni_dpm::kMaxLevels; ++i) {
    put_level(w, base + sw::kSize + i * sl::nislands_smc_hw_performance_level::kSize, state.levels[i]);
  }
}

constexpr uint32_t kDriverStateBytes = sl::nislands_smc_swstate::kSize + ni_dpm::kMaxLevels * sl::nislands_smc_hw_performance_level::kSize;
static_assert(sl::nislands_smc_statetable::kDpmLevels == sl::nislands_smc_statetable::kDriverState + sl::nislands_smc_swstate::kSize);
static_assert(sl::nislands_smc_statetable::kDpmLevelsBytes == ni_dpm::kMaxLevels * sl::nislands_smc_hw_performance_level::kSize);
static_assert(sl::nislands_smc_statetable::kSize == sl::nislands_smc_statetable::kDriverState + kDriverStateBytes);
static_assert(sl::smc_nislands_mcregisterset::kSize == ni_dpm::kMcRegisters * 4);
static_assert(sl::smc_nislands_mcregisters::kDataBytes == ni_dpm::kMcSets * sl::smc_nislands_mcregisterset::kSize);
static_assert(sl::smc_nislands_mcarbdramtimingregisters::kDataBytes ==
              ni_dpm::kArbSets * sl::smc_nislands_mcarbdramtimingregisterset::kSize);
static_assert(sl::smc_nislands_spll_div_table::kFreqBytes == ni_dpm::kSpllEntries * 4);
static_assert(sl::pp_nislands_cactables::kCacLkgeLutSmcNislandsLkgeLutNumOfTempEntriesSmcNislandsLkgeLutNumOfVoltEntriesBytes ==
              ni_dpm::kLeakageTemperatures * ni_dpm::kLeakageVoltages * 4);

// 32.32 fixed-point helpers. The products go through a 128-bit intermediate (a multiply only: no 128-bit division, so no runtime
// library call); false when the result leaves int64.
constexpr int64_t kOneQ32 = int64_t{1} << 32;
bool mul_q32(int64_t a, int64_t b, int64_t* out) {
  const __int128 p = static_cast<__int128>(a) * b;
  const __int128 r = p >> 32;
  if (r > INT64_MAX || r < INT64_MIN) [[unlikely]] return false;
  *out = static_cast<int64_t>(r);
  return true;
}
int64_t milli_to_q32(int64_t milli) { return milli * kOneQ32 / 1000; }   // |milli| < 2^31 by the callers

bool internal_sensor(uint8_t thermal) {
  return thermal == ni_dpm::kThermalNislands || thermal == power_state::kThermalEvergreen ||
         thermal == power_state::kThermalEmc2103WithInternal;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// Byte images.

bool ni_serialize_level(const NiSmcLevel& level, ByteView out) {
  if (out.size() != sl::nislands_smc_hw_performance_level::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  put_level(w, 0, level);
  return w.ok();
}

bool ni_serialize_driver_state(const NiSmcSwState& state, ByteView out) {
  if (out.size() != kDriverStateBytes) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  put_driver(w, 0, state);
  return w.ok();
}

bool ni_serialize_dpm2_params(const NiDpm2Params& params, ByteView out) {
  if (out.size() != sl::pp_nislands_dpm2parameters::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  put_dpm2(w, 0, params);
  return w.ok();
}

bool ni_serialize_table(const NiSmcStateTable& table, ByteView out) {
  namespace st = sl::nislands_smc_statetable;
  namespace vm = sl::nislands_smc_voltagemasktable;
  if (out.size() != st::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  w.u8(st::kThermalProtectType, table.thermal_protect_type);
  w.u8(st::kSystemFlags, table.system_flags);
  w.u8(st::kMaxVddcIndexInPpTable, table.max_vddc_index);
  w.u8(st::kExtraFlags, table.extra_flags);
  for (uint32_t i = 0; i < cy_dpm::kMaxVoltageSteps; ++i) {
    w.u8(st::kHighSmio + i, table.high_smio[i]);
    w.u32(st::kLowSmio + 4 * i, table.low_smio[i]);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    w.u8(st::kVoltageMaskTable + vm::kHighMask + i, table.high_mask[i]);
    w.u32(st::kVoltageMaskTable + vm::kLowMask + 4 * i, table.low_mask[i]);
  }
  put_dpm2(w, st::kDpm2Params, table.dpm2);
  put_single(w, st::kInitialState, table.initial_flags, table.initial);
  put_single(w, st::kAcpiState, table.acpi_flags, table.acpi);
  put_single(w, st::kUlvState, table.ulv_flags, table.ulv);
  put_driver(w, st::kDriverState, table.driver);
  return w.ok();
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The rules.

const pt::CacWeights& ni_cac_weights(uint16_t device_id) {
  switch (device_id) {
    case 0x6700: case 0x6701: case 0x6702: case 0x6703: case 0x6718: return pt::kCaymanCacWeightsXt;
    case 0x6704: case 0x6706: case 0x6707: case 0x6708: case 0x6709: return pt::kCaymanCacWeightsLe;
    default: return pt::kCaymanCacWeightsPro;
  }
}

uint32_t ni_edc_threshold(uint16_t device_id) {
  return device_id == ni_dpm::kEdcThresholdDevice ? ni_dpm::kEdcThreshold6707 : ni_dpm::kEdcThreshold;
}

uint8_t ni_strobe_mode(uint32_t mclk, uint32_t threshold) {
  const bool strobe = mclk <= threshold;
  const uint8_t ratio = cy_mclk_frequency_ratio(true, mclk, strobe);
  return static_cast<uint8_t>(ratio | (strobe ? sl::kNislandsSmcStrobeEnable : 0));
}

uint32_t ni_spll_feedback_divider(uint32_t sclk, uint32_t reference_divider, uint32_t post_divider, uint32_t reference) {
  if (reference == 0) [[unlikely]] return 0;
  const uint64_t v = uint64_t{sclk} * reference_divider * post_divider * ni_dpm::kSpllFeedbackScale / reference;
  return static_cast<uint32_t>(v);
}

bool ni_spll_entry(uint32_t spll_func_cntl, uint32_t spll_func_cntl_3, uint32_t spll_ss, uint32_t spll_ss_2, uint32_t* freq,
                   uint32_t* ss) {
  const uint32_t p_div = eg::kCgSpllFuncCntl_SpllPdivA.take(spll_func_cntl);
  const uint32_t fb_div = (eg::kCgSpllFuncCntl3_SpllFbDiv.take(spll_func_cntl_3) & ~0x1FFFu) >> 1;
  const uint32_t clk_s = ni::kCgSpllSpreadSpectrum_ClkS.take(spll_ss);
  const uint32_t clk_v = ni::kCgSpllSpreadSpectrum2_ClkV.take(spll_ss_2) >> 6;
  const bool fits = (p_div & ~(sl::kSmcNislandsSpllDivTablePdivMask >> sl::kSmcNislandsSpllDivTablePdivShift)) == 0 &&
                    (clk_s & ~(sl::kSmcNislandsSpllDivTableClksMask >> sl::kSmcNislandsSpllDivTableClksShift)) == 0 &&
                    (fb_div & ~(sl::kSmcNislandsSpllDivTableFbdivMask >> sl::kSmcNislandsSpllDivTableFbdivShift)) == 0 &&
                    (clk_v & ~(sl::kSmcNislandsSpllDivTableClkvMask >> sl::kSmcNislandsSpllDivTableClkvShift)) == 0;
  if (!fits) [[unlikely]] return false;
  *freq = (fb_div << sl::kSmcNislandsSpllDivTableFbdivShift) | (p_div << sl::kSmcNislandsSpllDivTablePdivShift);
  *ss = (clk_v << sl::kSmcNislandsSpllDivTableClkvShift) | (clk_s << sl::kSmcNislandsSpllDivTableClksShift);
  return true;
}

bool ni_calculate_at(uint32_t t, uint32_t h, uint32_t fh, uint32_t fl, uint32_t* tl, uint32_t* th) {
  if (fl == 0 || fh == 0 || fl > fh) [[unlikely]] return false;
  // 64-bit arithmetic (the reference's 32-bit form wraps for clock ratios above about 15; the formula is the same).
  const uint64_t k = uint64_t{100} * fh / fl;
  const uint64_t t1 = uint64_t{t} * (k - 100);
  uint64_t a = 1000 * (uint64_t{100} * h + t1) / (10000 + t1 / 100);
  a = (a + 5) / 10;
  const uint64_t ah = (a * t + 5000) / 10000;
  const uint64_t al = a - ah;
  *th = static_cast<uint32_t>(t - ah);
  *tl = static_cast<uint32_t>(t + al);
  return true;
}

bool ni_thresholds(const NiState& state, uint32_t bsp, uint32_t high_bsp, bool uvd, bool uvd_high_speed, uint32_t at[ni_dpm::kMaxLevels]) {
  const uint32_t count = state.count;
  if (count > ni_dpm::kMaxThresholdLevels) [[unlikely]] return false;
  for (uint32_t i = 0; i < ni_dpm::kMaxLevels; ++i) at[i] = 0;
  if (count < 2) {
    at[0] = eg::kCgAt_CgR.place(0xFFFF) | eg::kCgAt_CgL.place(0);
    return true;
  }
  constexpr uint32_t ah = ni_dpm::kActivityHysteresis;
  for (uint32_t i = 0; i + 1 < count; ++i) {
    const uint32_t spacing = uvd_high_speed ? ni_dpm::kUvdActivityHighSpeed : ni_dpm::kUvdActivityLowSpeed;
    const uint32_t target = uvd ? 1000 * (i * spacing + 2) : 1000 * (i + 1);
    uint32_t tl = 0, th = 0;
    if (!ni_calculate_at(target, 100 * ah, state.levels[i + 1].sclk_10khz, state.levels[i].sclk_10khz, &tl, &th)) {
      th = (i + 1) * 1000 - 50 * ah;
      tl = (i + 1) * 1000 + 50 * ah;
    }
    at[i] = place(eg::kCgAt_CgR, at[i], static_cast<uint32_t>(uint64_t{tl} * bsp / 20000));
    const uint64_t period = i + 2 == count ? high_bsp : bsp;
    at[i + 1] = eg::kCgAt_CgR.place(0xFFFF) | eg::kCgAt_CgL.place(static_cast<uint32_t>(uint64_t{th} * period / 20000));
  }
  return true;
}

bool ni_adjusted_tdp_limits(uint32_t tdp, uint32_t near_tdp, uint16_t od_limit, uint32_t adjustment, bool up, uint32_t* tdp_out,
                            uint32_t* near_out) {
  if (adjustment > od_limit) [[unlikely]] return false;
  if (up) {
    *tdp_out = static_cast<uint32_t>((uint64_t{100} + adjustment) * tdp / 100);
    *near_out = near_tdp + (*tdp_out - tdp);
  } else {
    *tdp_out = static_cast<uint32_t>((uint64_t{100} - adjustment) * tdp / 100);
    *near_out = near_tdp - (tdp - *tdp_out);
  }
  return true;
}

uint32_t ni_power_boost_limit(uint32_t near_tdp, uint16_t medium, uint16_t high) {
  if (high == 0) [[unlikely]] return 0;
  const unsigned __int128 n = static_cast<unsigned __int128>(near_tdp) * (uint64_t{medium} * medium) * ni_dpm::kBoostNumerator;
  const uint64_t d = uint64_t{high} * high * ni_dpm::kBoostDenominator;
  // The quotient must fit 32 bits: n < d x 2^32. It is then found without a 128-bit division (no runtime library call in the kernel):
  // the high part n >> 32 is below d < 2^39, and 32 steps of binary long division bring in the low 32 bits.
  if (n >= static_cast<unsigned __int128>(d) << 32) return 0;
  uint64_t remainder = static_cast<uint64_t>(n >> 32);
  const uint64_t low = static_cast<uint64_t>(n) & 0xFFFFFFFFu;
  uint32_t quotient = 0;
  for (int bit = 31; bit >= 0; --bit) {
    remainder = (remainder << 1) | ((low >> bit) & 1);   // remainder < 2d < 2^40
    const bool take = remainder >= d;
    remainder -= take ? d : 0;
    quotient |= static_cast<uint32_t>(take) << bit;
  }
  return quotient;
}

uint32_t ni_power_scaling_factor(uint32_t cg_cac_ctrl, uint32_t xclk) {
  if (xclk == 0) [[unlikely]] return 0;
  const uint32_t period = 1000000000u / xclk / 10000u;
  return ni::kCgCacCtrl_TidCnt.take(cg_cac_ctrl) * period;
}

bool ni_dpm2_levels(const NiState& state, bool uvd_active, bool boost, NiSmcSwState* out) {
  const uint32_t count = state.count;
  if (count == 0 || count > ni_dpm::kMaxLevels) [[unlikely]] return false;
  out->levels[0].dpm2 = NiDpm2Level();
  out->levels[0].state_flags |= boost ? sl::kPpsmcStateflagPowerboost : 0;
  const uint32_t floor = state.levels[0].sclk_10khz;
  for (uint32_t i = 1; i < count; ++i) {
    const uint32_t previous = state.levels[i - 1].sclk_10khz;
    const uint32_t max_sclk = state.levels[i].sclk_10khz;
    const bool top = i + 1 == count;
    const uint32_t percent = top ? ni_dpm::kMaxPsPercentTop : ni_dpm::kMaxPsPercentOther;
    if (max_sclk < previous) [[unlikely]] return false;
    uint32_t min_sclk;
    if (percent == 0 || previous == max_sclk || uvd_active) min_sclk = max_sclk;
    else if (i == 1) min_sclk = previous;
    else min_sclk = static_cast<uint32_t>(uint64_t{previous} * percent / 100);
    min_sclk = min_sclk < floor ? floor : min_sclk;
    if (min_sclk == 0) [[unlikely]] return false;
    NiDpm2Level& d = out->levels[i].dpm2;
    d.max_ps = static_cast<uint8_t>(uint64_t{ni_dpm::kMaxPulseSkip} * (max_sclk - min_sclk) / max_sclk);
    d.near_tdp_dec = ni_dpm::kNearTdpDec;
    d.above_safe_inc = ni_dpm::kAboveSafeInc;
    d.below_safe_inc = ni_dpm::kBelowSafeInc;
    out->levels[i].state_flags |= !top && boost ? sl::kPpsmcStateflagPowerboost : 0;
  }
  return true;
}

void ni_sq_ramping(const NiState& state, uint32_t threshold, bool enabled, NiSmcSwState* out) {
  const uint32_t on = ni::kSqPowerThrottle_MaxPower.place(ni_dpm::kSqMaxPower) | ni::kSqPowerThrottle_MinPower.place(ni_dpm::kSqMinPower);
  const uint32_t on2 = ni::kSqPowerThrottle2_MaxPowerDelta.place(ni_dpm::kSqMaxPowerDelta) |
                       ni::kSqPowerThrottle2_StiSize.place(ni_dpm::kSqStiSize) | ni::kSqPowerThrottle2_LtiRatio.place(ni_dpm::kSqLtiRatio);
  const uint32_t off = ni::kSqPowerThrottle_MaxPower.mask() | ni::kSqPowerThrottle_MinPower.mask();
  const uint32_t off2 =
      ni::kSqPowerThrottle2_MaxPowerDelta.mask() | ni::kSqPowerThrottle2_StiSize.mask() | ni::kSqPowerThrottle2_LtiRatio.mask();
  const uint32_t count = state.count < ni_dpm::kMaxLevels ? state.count : ni_dpm::kMaxLevels;
  for (uint32_t i = 0; i < count; ++i) {
    const bool ramp = enabled && threshold != 0 && state.levels[i].sclk_10khz >= threshold;
    out->levels[i].sq_power_throttle = ramp ? on : off;
    out->levels[i].sq_power_throttle_2 = ramp ? on2 : off2;
  }
}

uint16_t ni_std_vddc(const NiLeakageTable& leakage, const CySmcVoltage& vddc) {
  const uint32_t count = leakage.count < ni_dpm::kMaxLeakageEntries ? leakage.count : ni_dpm::kMaxLeakageEntries;
  return vddc.index < count ? leakage.entries[vddc.index].vddc : vddc.value;
}

bool ni_fixed_exp(int64_t x, int64_t* out) {
  constexpr int64_t kLimit = int64_t{20} << 32;
  if (x > kLimit || x < -kLimit) [[unlikely]] return false;
  // e^x = e^n x e^f with n = floor(x) and f in [0, 1): the Taylor series of e^f converges in a few dozen terms.
  const int64_t n = x >> 32;   // arithmetic shift: floor
  const int64_t f = x - (n << 32);
  int64_t sum = kOneQ32, term = kOneQ32;
  for (int64_t k = 1; k < 40 && term != 0; ++k) {
    if (!mul_q32(term, f, &term)) [[unlikely]] return false;
    term /= k;
    sum += term;
  }
  constexpr int64_t kEQ32 = 11674931555;   // e x 2^32
  constexpr int64_t kInvEQ32 = 1580030169; // 2^32 / e
  const int64_t factor = n >= 0 ? kEQ32 : kInvEQ32;
  const int64_t steps = n >= 0 ? n : -n;
  for (int64_t i = 0; i < steps; ++i) {
    if (!mul_q32(sum, factor, &sum)) [[unlikely]] return false;
  }
  *out = sum;
  return true;
}

bool ni_leakage_formula(uint16_t vddc_mv, int32_t temperature_millic, uint32_t i_leakage, uint32_t* out) {
  if (i_leakage > 0x7FFFFFFFu) [[unlikely]] return false;
  const int64_t current = milli_to_q32(i_leakage);
  const int64_t v = milli_to_q32(vddc_mv);
  const int64_t t = milli_to_q32(temperature_millic);
  int64_t bt_t = 0, bv_v = 0, et = 0, ev = 0, kt = 0, kv = 0, w = 0;
  if (!mul_q32(milli_to_q32(ni_dpm::kLeakageBt), t, &bt_t) || !ni_fixed_exp(bt_t, &et) ||
      !mul_q32(milli_to_q32(ni_dpm::kLeakageAt), et, &kt)) [[unlikely]] {
    return false;
  }
  if (!mul_q32(milli_to_q32(ni_dpm::kLeakageBv), v, &bv_v) || !ni_fixed_exp(bv_v, &ev) ||
      !mul_q32(milli_to_q32(ni_dpm::kLeakageAv), ev, &kv)) [[unlikely]] {
    return false;
  }
  if (!mul_q32(current, kt, &w) || !mul_q32(w, kv, &w) || !mul_q32(w, v, &w)) [[unlikely]] return false;
  const __int128 scaled = (static_cast<__int128>(w) * 1000) >> 32;
  if (scaled < 0 || scaled > UINT32_MAX) [[unlikely]] return false;
  *out = static_cast<uint32_t>(scaled);
  return true;
}

bool ni_leakage_lut(const NiBoard& board, const CyVoltageTable& vddc, uint32_t factor, NiCacTable* table) {
  constexpr uint32_t kVolts = ni_dpm::kLeakageVoltages, kTemps = ni_dpm::kLeakageTemperatures;
  const uint32_t steps = vddc.count < cy_dpm::kMaxVoltageSteps ? vddc.count : cy_dpm::kMaxVoltageSteps;
  uint32_t max_leakage = 0;
  if (board.driver_calculated_leakage) {
    const uint32_t size = steps < kVolts ? steps : kVolts;
    for (uint32_t i = 0; i < kTemps; ++i) {
      int32_t t = static_cast<int32_t>((i + 1) * ni_dpm::kLeakageStepMilliC);
      t = t < board.leakage_min_temperature_millic ? board.leakage_min_temperature_millic : t;
      for (uint32_t j = 0; j < size; ++j) {
        uint32_t leakage = 0;
        if (!ni_leakage_formula(vddc.entries[j].mv, t, board.cac_leakage, &leakage)) [[unlikely]] return false;
        const uint32_t smc = ni_scale_power(leakage, factor) / 1000;
        max_leakage = smc > max_leakage ? smc : max_leakage;
        table->leakage_lut[i][j] = smc;
      }
    }
    for (uint32_t j = size; j < kVolts; ++j) {
      for (uint32_t i = 0; i < kTemps; ++i) table->leakage_lut[i][j] = max_leakage;
    }
    return true;
  }
  const uint32_t entries = board.leakage.count < ni_dpm::kMaxLeakageEntries ? board.leakage.count : ni_dpm::kMaxLeakageEntries;
  uint32_t size = entries < steps ? entries : steps;
  size = size < kVolts ? size : kVolts;
  if (size == 0) [[unlikely]] return false;
  for (uint32_t j = 0; j < size; ++j) {
    const uint32_t leakage = board.leakage.entries[j].leakage;
    max_leakage = leakage > max_leakage ? leakage : max_leakage;
    for (uint32_t i = 0; i < kTemps; ++i) table->leakage_lut[i][j] = ni_scale_power(leakage, factor);
  }
  for (uint32_t j = size; j < kVolts; ++j) {
    for (uint32_t i = 0; i < kTemps; ++i) table->leakage_lut[i][j] = ni_scale_power(max_leakage, factor);
  }
  return true;
}

bool ni_serialize_cac_table(const NiCacTable& table, ByteView out) {
  namespace ct = sl::pp_nislands_cactables;
  if (out.size() != ct::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  for (uint32_t i = 0; i < ni_dpm::kBifEntries; ++i) w.u32(ct::kCacBifLut + 4 * i, table.bif_lut[i]);
  constexpr uint32_t kLut = ct::kCacLkgeLutSmcNislandsLkgeLutNumOfTempEntriesSmcNislandsLkgeLutNumOfVoltEntries;
  for (uint32_t i = 0; i < ni_dpm::kLeakageTemperatures; ++i) {
    for (uint32_t j = 0; j < ni_dpm::kLeakageVoltages; ++j) w.u32(kLut + 4 * (i * ni_dpm::kLeakageVoltages + j), table.leakage_lut[i][j]);
  }
  w.u32(ct::kPwrConst, table.pwr_const);
  w.u32(ct::kDcCacValue, table.dc_cac);
  w.u32(ct::kBifCacValue, table.bif_cac);
  w.u8(ct::kAllowOvrflw, table.allow_overflow);
  w.u8(ct::kMcWrWeight, table.mc_write_weight);
  w.u8(ct::kMcRdWeight, table.mc_read_weight);
  w.u8(ct::kNumWinTdp, table.num_win_tdp);
  w.u8(ct::kL2NumWinTdp, table.l2_num_win_tdp);
  w.u8(ct::kLtsTruncateN, table.lts_truncate_n);
  return w.ok();
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The MC register table.

const char* ni_mc_status_name(NiMcStatus status) {
  switch (status) {
    case NiMcStatus::Ok: return "ok";
    case NiMcStatus::NoRanges: return "no VBIOS memory-clock ranges";
    case NiMcStatus::TooManyRanges: return "more ranges than the SMC table holds";
    case NiMcStatus::TooManyRegisters: return "more than 32 registers";
  }
  return "?";
}

uint16_t ni_lp_shadow(uint16_t index) {
  struct Pair {
    uint32_t reg, lp;
  };
  static constexpr Pair kShadows[] = {
      {ni::kMcSeqRasTiming, ni::kMcSeqRasTimingLp},   {ni::kMcSeqCasTiming, ni::kMcSeqCasTimingLp},
      {ni::kMcSeqMiscTiming, ni::kMcSeqMiscTimingLp}, {ni::kMcSeqMiscTiming2, ni::kMcSeqMiscTiming2Lp},
      {ni::kMcSeqRdCtlD0, ni::kMcSeqRdCtlD0Lp},       {ni::kMcSeqRdCtlD1, ni::kMcSeqRdCtlD1Lp},
      {ni::kMcSeqWrCtlD0, ni::kMcSeqWrCtlD0Lp},       {ni::kMcSeqWrCtlD1, ni::kMcSeqWrCtlD1Lp},
      {ni::kMcPmgCmdEmrs, ni::kMcSeqPmgCmdEmrsLp},    {ni::kMcPmgCmdMrs, ni::kMcSeqPmgCmdMrsLp},
      {ni::kMcPmgCmdMrs1, ni::kMcSeqPmgCmdMrs1Lp},    {ni::kMcSeqPmgTiming, ni::kMcSeqPmgTimingLp},
      {ni::kMcPmgCmdMrs2, ni::kMcSeqPmgCmdMrs2Lp},
  };
  for (const Pair& p : kShadows) {
    if (index == (p.reg >> 2)) return static_cast<uint16_t>(p.lp >> 2);
  }
  return index;
}

NiMcStatus ni_mc_table(const amd_atom::AtomMcRegisterTable& vbios, uint32_t emrs, uint32_t mrs, uint32_t mrs1, bool gddr5,
                       NiMcRegisterTable* out) {
  *out = NiMcRegisterTable();
  const uint32_t ranges = vbios.range_count;
  if (ranges == 0) [[unlikely]] return NiMcStatus::NoRanges;
  if (ranges > amd_atom::kMaxMcRanges) [[unlikely]] return NiMcStatus::TooManyRanges;
  const uint32_t registers = vbios.register_count;
  if (registers > ni_dpm::kMcRegisters) [[unlikely]] return NiMcStatus::TooManyRegisters;
  for (uint32_t r = 0; r < registers; ++r) {
    out->addresses[r].s1 = vbios.registers[r].index;
    out->addresses[r].s0 = ni_lp_shadow(vbios.registers[r].index);
  }
  for (uint32_t e = 0; e < ranges; ++e) {
    out->entries[e].mclk_max = vbios.ranges[e].max_mclk_10khz;
    for (uint32_t r = 0; r < registers; ++r) out->entries[e].data[r] = vbios.ranges[e].values[r];
  }
  // The derived registers after the list: EMRS and MRS from MC_SEQ_MISC1, MRS1 from MC_SEQ_RESERVE_M (current upper halves).
  uint32_t j = registers;
  auto add = [&](uint32_t reg, uint32_t lp, uint32_t source, auto value) -> bool {
    if (j >= ni_dpm::kMcRegisters) [[unlikely]] return false;
    out->addresses[j].s1 = static_cast<uint16_t>(reg >> 2);
    out->addresses[j].s0 = static_cast<uint16_t>(lp >> 2);
    for (uint32_t e = 0; e < ranges; ++e) out->entries[e].data[j] = value(out->entries[e].data[source]);
    ++j;
    return true;
  };
  for (uint32_t r = 0; r < registers; ++r) {
    const uint32_t reg = uint32_t{vbios.registers[r].index} << 2;
    bool ok = true;
    if (reg == ni::kMcSeqMisc1) {
      ok = add(ni::kMcPmgCmdEmrs, ni::kMcSeqPmgCmdEmrsLp, r, [&](uint32_t v) { return (emrs & 0xFFFF0000u) | (v >> 16); }) &&
           add(ni::kMcPmgCmdMrs, ni::kMcSeqPmgCmdMrsLp, r,
               [&](uint32_t v) { return (mrs & 0xFFFF0000u) | (v & 0xFFFFu) | (gddr5 ? 0 : btc_dpm::kMrsNotGddr5); });
    } else if (reg == ni::kMcSeqReserveM) {
      ok = add(ni::kMcPmgCmdMrs1, ni::kMcSeqPmgCmdMrs1Lp, r, [&](uint32_t v) { return (mrs1 & 0xFFFF0000u) | (v & 0xFFFFu); });
    }
    if (!ok) [[unlikely]] {
      *out = NiMcRegisterTable();
      return NiMcStatus::TooManyRegisters;
    }
  }
  out->last = j;
  out->entry_count = ranges;
  for (uint32_t r = 0; r < j; ++r) {
    bool changes = false;
    for (uint32_t e = 1; e < ranges; ++e) changes |= out->entries[e - 1].data[r] != out->entries[e].data[r];
    out->valid |= changes ? 1u << r : 0;
  }
  return NiMcStatus::Ok;
}

uint32_t ni_mc_entry_for(const NiMcRegisterTable& table, uint32_t mclk) {
  const uint32_t count = table.entry_count < amd_atom::kMaxMcRanges ? table.entry_count : amd_atom::kMaxMcRanges;
  for (uint32_t i = 0; i < count; ++i) {
    if (mclk <= table.entries[i].mclk_max) return i;
  }
  return count > 0 ? count - 1 : 0;
}

bool ni_serialize_mc_set(const NiMcRegisterTable& table, uint32_t entry, ByteView out) {
  if (out.size() != sl::smc_nislands_mcregisterset::kSize || entry >= amd_atom::kMaxMcRanges) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  uint32_t packed = 0;
  const uint32_t last = table.last < ni_dpm::kMcRegisters ? table.last : ni_dpm::kMcRegisters;
  for (uint32_t r = 0; r < last; ++r) {
    if ((table.valid & (1u << r)) == 0) continue;
    w.u32(4 * packed++, table.entries[entry].data[r]);
  }
  return w.ok();
}

bool ni_serialize_mc_table(const NiMcRegisterTable& table, const NiState& boot, ByteView out) {
  namespace mr = sl::smc_nislands_mcregisters;
  constexpr uint32_t kSet = sl::smc_nislands_mcregisterset::kSize;
  if (out.size() != mr::kSize || boot.count == 0 || boot.count + ni_dpm::kMcFirstDriverSlot > ni_dpm::kMcSets) [[unlikely]] {
    return false;
  }
  out.fill(0);
  BeWriter w(out);
  uint32_t packed = 0;
  const uint32_t last = table.last < ni_dpm::kMcRegisters ? table.last : ni_dpm::kMcRegisters;
  for (uint32_t r = 0; r < last; ++r) {
    if ((table.valid & (1u << r)) == 0) continue;
    w.u16(mr::kAddress + 4 * packed + sl::smc_nislands_mcregisteraddress::kS0, table.addresses[r].s0);
    w.u16(mr::kAddress + 4 * packed + sl::smc_nislands_mcregisteraddress::kS1, table.addresses[r].s1);
    ++packed;
  }
  w.u8(mr::kLast, packed);
  bool ok = w.ok();
  ok = ok && ni_serialize_mc_set(table, ni_mc_entry_for(table, boot.levels[0].mclk_10khz), out.subview(mr::kData, kSet));
  ok = ok && ni_serialize_mc_set(table, 0, out.subview(mr::kData + kSet, kSet));
  for (uint32_t i = 0; ok && i < boot.count; ++i) {
    const uint32_t at = mr::kData + (ni_dpm::kMcFirstDriverSlot + i) * kSet;
    ok = ni_serialize_mc_set(table, ni_mc_entry_for(table, boot.levels[i].mclk_10khz), out.subview(at, kSet));
  }
  return ok;
}

const char* ni_dpm_status_name(NiDpmStatus status) {
  switch (status) {
    case NiDpmStatus::Ok: return "ok";
    case NiDpmStatus::NotSetUp: return "not set up";
    case NiDpmStatus::NotCayman: return "not a Cayman";
    case NiDpmStatus::AlreadyEnabled: return "DPM already enabled";
    case NiDpmStatus::NotEnabled: return "DPM not enabled";
    case NiDpmStatus::BadVoltageTable: return "no usable voltage table";
    case NiDpmStatus::BadState: return "state not representable";
    case NiDpmStatus::NoDivider: return "no PLL dividers";
    case NiDpmStatus::SmcFirmware: return "SMC firmware not loaded";
    case NiDpmStatus::NoTables: return "SMC firmware header without tables";
    case NiDpmStatus::SramFailed: return "SMC SRAM write failed";
    case NiDpmStatus::SmcFailed: return "SMC message failed";
    case NiDpmStatus::SmcBusy: return "SMC did not stop";
    case NiDpmStatus::SpllTable: return "SPLL table entry out of range";
    case NiDpmStatus::NoScalingFactor: return "no power scaling factor";
    case NiDpmStatus::BadTdp: return "TDP adjustment above the overdrive limit";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Register and SMC helpers.

uint32_t AmdEvergreenCaymanDpm::read(uint32_t reg) { return hw_.mmio.read32(reg); }
void AmdEvergreenCaymanDpm::write(uint32_t reg, uint32_t value) { hw_.mmio.write32(reg, value); }
void AmdEvergreenCaymanDpm::update(uint32_t reg, uint32_t mask, uint32_t value) {
  const uint32_t old = hw_.mmio.read32(reg);
  hw_.mmio.write32(reg, (old & ~mask) | (value & mask));
}
bool AmdEvergreenCaymanDpm::message(uint8_t id) { return smc_.send(id).ok(); }
bool AmdEvergreenCaymanDpm::message(uint8_t id, uint32_t parameter) {
  write(ni::kSmcScratch0, parameter);
  return smc_.send(id).ok();
}
bool AmdEvergreenCaymanDpm::soft_register(uint32_t offset, uint32_t value) { return sram_.write(uint32_t{soft_registers_} + offset, value); }

bool AmdEvergreenCaymanDpm::restrict_levels() {
  return message(sl::kPpsmcMsgNoForcedLevel) && message(sl::kPpsmcMsgSetEnabledLevels, 1);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Set-up.

void AmdEvergreenCaymanDpm::setup(const NiBoard& board, amd_radeon::IAmdRadeonUvdClocks* uvd) {
  kernel::ScopedMutex guard(lock_);
  board_ = board;
  uvd_ = uvd;
  clocks_.spll_func_cntl = read(eg::kCgSpllFuncCntl);
  clocks_.spll_func_cntl_2 = read(eg::kCgSpllFuncCntl2);
  clocks_.spll_func_cntl_3 = read(eg::kCgSpllFuncCntl3);
  clocks_.spll_func_cntl_4 = read(ni::kCgSpllFuncCntl4);
  clocks_.spll_ss = read(eg::kCgSpllSpreadSpectrum);
  clocks_.spll_ss_2 = read(eg::kCgSpllSpreadSpectrum2);
  clocks_.mpll_ad = read(eg::kMpllAdFuncCntl);
  clocks_.mpll_ad_2 = read(eg::kMpllAdFuncCntl2);
  clocks_.mpll_dq = read(eg::kMpllDqFuncCntl);
  clocks_.mpll_dq_2 = read(eg::kMpllDqFuncCntl2);
  clocks_.mclk_pwrmgt = read(eg::kMclkPwrmgtCntl);
  clocks_.dll_cntl = read(eg::kDllCntl);
  clocks_.mpll_ss1 = read(eg::kMpllSs1);
  clocks_.mpll_ss2 = read(eg::kMpllSs2);
  gddr5_ = r7::kMcSeqMisc0_McSeqMisc0Gddr5Mask.take(read(r7::kMcSeqMisc0)) == r7::kMcSeqMisc0_McSeqMisc0Gddr5Value;
  const uint32_t speed = hw_.windows.indexed_read(IndexSpace::PciePort, eg::kPcieLcSpeedCntl);
  pcie_gen2_ = eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.take(speed) && eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.take(speed);
  boot_in_gen2_ = pcie_gen2_ && eg::kPcieLcSpeedCntl_LcCurrentDataRate.take(speed);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_StaticPmEn.mask(), eg::kGeneralPwrmgt_StaticPmEn.mask());
  xclk_ = cy_xclk(read(r7::kCgClkpinCntl), board.base.spll_reference_10khz);
  edc_threshold_ = ni_edc_threshold(hw_.chip.device_id());
  weights_ = &ni_cac_weights(hw_.chip.device_id());
  const bool by_default = weights_->enable_power_containment_by_default && board.allow_power_containment;
  power_containment_ = cac_ = sq_ramping_ = by_default;
  long_term_average_ = true;   // cac_configuration_required: the long-term average is used until the SMC refuses it
  set_up_ = true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The clock values of a level.

NiDpmStatus AmdEvergreenCaymanDpm::sclk_value(uint32_t sclk, NiSmcLevel* level) {
  CyDividers d;
  if (!atom_.engine_dividers(sclk, &d)) [[unlikely]] return NiDpmStatus::NoDivider;
  const uint32_t reference = board_.base.spll_reference_10khz;
  if (reference == 0) [[unlikely]] return NiDpmStatus::NoDivider;
  const uint32_t reference_divider = 1 + d.ref_div;
  const uint32_t fbdiv = ni_spll_feedback_divider(sclk, reference_divider, d.post_div, reference);
  uint32_t spll = clocks_.spll_func_cntl, spll2 = clocks_.spll_func_cntl_2, spll3 = clocks_.spll_func_cntl_3;
  uint32_t ss = clocks_.spll_ss, ss2 = clocks_.spll_ss_2;
  spll = place(eg::kCgSpllFuncCntl_SpllRefDiv, spll, d.ref_div);
  spll = place(eg::kCgSpllFuncCntl_SpllPdivA, spll, d.post_div);
  spll2 = place(eg::kCgSpllFuncCntl2_SclkMuxSel, spll2, 2);
  spll3 = place(eg::kCgSpllFuncCntl3_SpllFbDiv, spll3, fbdiv);
  spll3 |= eg::kCgSpllFuncCntl3_SpllDithen.mask();
  CySpread spread;
  if (board_.base.engine_ss && atom_.engine_spread(sclk * d.post_div, &spread) && spread.rate != 0) {
    const uint32_t clk_s = reference * 5 / (reference_divider * spread.rate);
    if (clk_s != 0) {
      const uint32_t clk_v = static_cast<uint32_t>(uint64_t{4} * spread.percentage * fbdiv / (uint64_t{clk_s} * 10000));
      ss = place(ni::kCgSpllSpreadSpectrum_ClkS, ss, clk_s) | ni::kCgSpllSpreadSpectrum_Ssen.mask();
      ss2 = place(ni::kCgSpllSpreadSpectrum2_ClkV, ss2, clk_v);
    }
  }
  level->spll_func_cntl = spll;
  level->spll_func_cntl_2 = spll2;
  level->spll_func_cntl_3 = spll3;
  level->spll_func_cntl_4 = clocks_.spll_func_cntl_4;
  level->spll_ss = ss;
  level->spll_ss_2 = ss2;
  level->sclk = sclk;
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::mclk_value(uint32_t mclk, bool strobe, bool dll_on, NiSmcLevel* level) {
  CyDividers d;
  if (!atom_.memory_dividers(mclk, strobe, &d)) [[unlikely]] return NiDpmStatus::NoDivider;
  if (!strobe && (read(eg::kMcSeqMisc7) & 0x08000000) != 0) d.post_div = 1;
  const uint32_t ibias = cy_ibias(board_.base.mpll_reference_10khz, d.whole_fb_div);
  auto dividers = [&](uint32_t reg) {
    reg = place(eg::kMpllAdFuncCntl_Clkr, reg, d.ref_div);
    reg = place(eg::kMpllAdFuncCntl_YclkPostDiv, reg, d.post_div);
    reg = place(eg::kMpllAdFuncCntl_Clkf, reg, d.whole_fb_div);
    reg = place(eg::kMpllAdFuncCntl_Clkfrac, reg, d.frac_fb_div);
    return place(eg::kMpllAdFuncCntl_Ibias, reg, ibias);
  };
  const uint32_t vco = eg::kMpllAdFuncCntl2_VcoMode.mask();
  const uint32_t ad = dividers(clocks_.mpll_ad);
  const uint32_t ad2 = d.vco_mode ? clocks_.mpll_ad_2 | vco : clocks_.mpll_ad_2 & ~vco;
  uint32_t dq = clocks_.mpll_dq, dq2 = clocks_.mpll_dq_2;
  if (gddr5_) {
    dq = dividers(dq);
    const uint32_t pdnb = eg::kMpllAdFuncCntl_Pdnb.mask();
    dq = strobe ? dq & ~pdnb : dq | pdnb;
    dq2 = d.vco_mode ? dq2 | vco : dq2 & ~vco;
  }
  uint32_t ss1 = clocks_.mpll_ss1, ss2 = clocks_.mpll_ss2;
  CySpread spread;
  if (board_.base.memory_ss && atom_.memory_spread(mclk * d.post_div, &spread)) {
    const uint32_t decoded = cy_decoded_reference_divider(d.ref_div);
    if (decoded == 0 || spread.rate == 0) [[unlikely]] return NiDpmStatus::NoDivider;
    const uint32_t clk_s = board_.base.mpll_reference_10khz * 5 / (decoded * spread.rate);
    if (clk_s == 0) [[unlikely]] return NiDpmStatus::NoDivider;
    const uint64_t feedback = uint64_t{0x4000} * d.whole_fb_div + uint64_t{0x800} * d.frac_fb_div;
    const uint32_t clk_v = static_cast<uint32_t>(uint64_t{spread.percentage} * feedback / (uint64_t{clk_s} * 625));
    ss1 = place(eg::kMpllSs1_Clkv, ss1, clk_v);
    ss2 = place(eg::kMpllSs2_Clks, ss2, clk_s);
  }
  uint32_t pwrmgt = place(eg::kMclkPwrmgtCntl_DllSpeed, clocks_.mclk_pwrmgt, cy_dll_speed(gddr5_, mclk));
  pwrmgt = dll_on ? pwrmgt | kMrdckPdnb : pwrmgt & ~kMrdckPdnb;
  level->mclk = mclk;
  level->mpll_ad = ad;
  level->mpll_ad_2 = ad2;
  level->mpll_dq = dq;
  level->mpll_dq_2 = dq2;
  level->mclk_pwrmgt = pwrmgt;
  level->dll_cntl = clocks_.dll_cntl;
  level->mpll_ss1 = ss1;
  level->mpll_ss2 = ss2;
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::level_value(const CyLevel& in, bool uvd, NiSmcLevel* out) {
  if (in.sclk_10khz == 0 || in.mclk_10khz == 0 || in.sclk_10khz > 0xFFFFFF || in.mclk_10khz > 0xFFFFFF) [[unlikely]] {
    return NiDpmStatus::BadState;
  }
  *out = NiSmcLevel();
  out->gen2_pcie = pcie_gen2_ && (in.flags & power_state::kFlagPcieGen2) != 0 ? 1 : 0;
  NiDpmStatus status = sclk_value(in.sclk_10khz, out);
  if (status != NiDpmStatus::Ok) [[unlikely]] return status;
  const uint32_t stutter = board_.stutter_threshold_10khz;
  if (stutter != 0 && in.mclk_10khz <= stutter && !uvd) {
    const uint32_t dc = read(ni::kDcStutterCntl);
    if (ni::kDcStutterCntl_DcStutterEnableA.take(dc) && ni::kDcStutterCntl_DcStutterEnableB.take(dc)) out->mc_flags |= sl::kNislandsSmcMcStutterEn;
  }
  if (gddr5_) {
    out->mc_flags |= in.mclk_10khz > edc_threshold_ ? sl::kNislandsSmcMcEdcRdFlag | sl::kNislandsSmcMcEdcWrFlag : 0;
    out->strobe_mode = ni_strobe_mode(in.mclk_10khz, edc_threshold_);
    bool dll_on = false;
    const bool strobe = (out->strobe_mode & sl::kNislandsSmcStrobeEnable) != 0;
    if (strobe) {
      const uint32_t limit = (read(eg::kMcSeqMisc7) >> 16) & 0xF;
      const uint32_t source = cy_mclk_frequency_ratio(true, in.mclk_10khz, true) >= limit ? eg::kMcSeqMisc5 : eg::kMcSeqMisc6;
      dll_on = ((read(source) >> 1) & 1) != 0;
    } else if (in.mclk_10khz > edc_threshold_) {
      out->mc_flags |= sl::kNislandsSmcMcRttEnable;
    }
    status = mclk_value(in.mclk_10khz, strobe, dll_on, out);
  } else {
    status = mclk_value(in.mclk_10khz, true, true, out);
  }
  if (status != NiDpmStatus::Ok) [[unlikely]] return status;
  if (!cy_voltage_lookup(board_.base.vddc, in.vddc, &out->vddc)) [[unlikely]] return NiDpmStatus::BadState;
  out->std_vddc.index = out->vddc.index;
  out->std_vddc.value = ni_std_vddc(board_.leakage, out->vddc);
  if (vddci_control_ && !cy_voltage_lookup(board_.base.vddci, in.vddci, &out->vddci)) [[unlikely]] return NiDpmStatus::BadState;
  // Cayman has no MVDD split (no MVDD configuration step): index 0 and the high value for every level with a memory clock.
  out->mvdd.index = 0;
  out->mvdd.value = cy_dpm::kMvddHigh;
  return NiDpmStatus::Ok;
}

uint32_t AmdEvergreenCaymanDpm::boost_limit(const NiState& state, uint32_t near_tdp) const {
  if (!power_containment_ || state.count < 3) return 0;
  CySmcVoltage medium, high;
  if (!cy_voltage_lookup(board_.base.vddc, state.levels[state.count - 2].vddc, &medium) ||
      !cy_voltage_lookup(board_.base.vddc, state.levels[state.count - 1].vddc, &high)) {
    return 0;
  }
  return ni_power_boost_limit(near_tdp, ni_std_vddc(board_.leakage, medium), ni_std_vddc(board_.leakage, high));
}

NiDpmStatus AmdEvergreenCaymanDpm::state_value(const NiState& state, NiSmcSwState* out, uint32_t* boost) {
  const uint32_t count = state.count;
  if (count == 0 || count > ni_dpm::kMaxLevels) [[unlikely]] return NiDpmStatus::BadState;
  *out = NiSmcSwState();
  out->flags = state.disallow_on_dc ? 0 : sl::kPpsmcSwstateFlagDc;
  const uint32_t threshold = state.levels[count - 1].sclk_10khz;
  for (uint32_t i = 0; i < count; ++i) {
    NiSmcLevel& level = out->levels[i];
    const NiDpmStatus status = level_value(state.levels[i], state.uvd, &level);
    if (status != NiDpmStatus::Ok) [[unlikely]] return status;
    level.arb_refresh = static_cast<uint8_t>(ni_dpm::kArbDriver + i);
    if (power_containment_) {
      level.display_watermark = state.levels[i].sclk_10khz < threshold ? sl::kPpsmcDisplayWatermarkLow : sl::kPpsmcDisplayWatermarkHigh;
    } else {
      level.display_watermark = i < 2 ? sl::kPpsmcDisplayWatermarkLow : sl::kPpsmcDisplayWatermarkHigh;
    }
    level.ac_index = dynamic_ac_timing_ ? static_cast<uint8_t>(ni_dpm::kMcFirstDriverSlot + i) : 0;
    level.bsp = i + 1 < count ? dsp_ : psp_;
  }
  out->count = static_cast<uint8_t>(count);
  *boost = 0;
  if (power_containment_) {
    uint32_t tdp = 0, near_tdp = 0;
    if (ni_adjusted_tdp_limits(board_.tdp_limit, board_.near_tdp_limit, board_.tdp_od_limit, board_.tdp_adjustment,
                               board_.tdp_adjust_up, &tdp, &near_tdp)) {
      *boost = boost_limit(state, near_tdp);
      if (!ni_dpm2_levels(state, state.uvd, *boost != 0, out)) power_containment_ = false;   // the reference turns it off for good
    } else {
      power_containment_ = false;
    }
  }
  // SQ ramping needs the PowerPlay threshold; without it every level gets the "off" values.
  if (sq_ramping_ && board_.sq_ramping_threshold == 0) sq_ramping_ = false;
  ni_sq_ramping(state, board_.sq_ramping_threshold, sq_ramping_, out);
  uint32_t at[ni_dpm::kMaxLevels];
  if (!ni_thresholds(state, bsp_, high_bsp_, state.uvd, board_.uvd_high_speed, at)) [[unlikely]] return NiDpmStatus::BadState;
  for (uint32_t i = 0; i < count; ++i) out->levels[i].at = at[i];
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::initial_state(const NiState& boot) {
  NiSmcLevel& l = table_.initial;
  l = NiSmcLevel();
  l.mpll_ad = clocks_.mpll_ad;
  l.mpll_ad_2 = clocks_.mpll_ad_2;
  l.mpll_dq = clocks_.mpll_dq;
  l.mpll_dq_2 = clocks_.mpll_dq_2;
  l.mclk_pwrmgt = clocks_.mclk_pwrmgt;
  l.dll_cntl = clocks_.dll_cntl;
  l.mpll_ss1 = clocks_.mpll_ss1;
  l.mpll_ss2 = clocks_.mpll_ss2;
  l.mclk = boot.levels[0].mclk_10khz;
  l.spll_func_cntl = clocks_.spll_func_cntl;
  l.spll_func_cntl_2 = clocks_.spll_func_cntl_2;
  l.spll_func_cntl_3 = clocks_.spll_func_cntl_3;
  l.spll_func_cntl_4 = clocks_.spll_func_cntl_4;
  l.spll_ss = clocks_.spll_ss;
  l.spll_ss_2 = clocks_.spll_ss_2;
  l.sclk = boot.levels[0].sclk_10khz;
  l.arb_refresh = ni_dpm::kArbInitial;
  l.ac_index = 0;
  // The boot voltages must be in the tables (the reference leaves index and value 0 on a miss, which programs the first entry).
  if (!cy_voltage_lookup(board_.base.vddc, boot.levels[0].vddc, &l.vddc)) [[unlikely]] return NiDpmStatus::BadState;
  l.std_vddc.index = l.vddc.index;
  l.std_vddc.value = ni_std_vddc(board_.leakage, l.vddc);
  if (vddci_control_ && !cy_voltage_lookup(board_.base.vddci, boot.levels[0].vddci, &l.vddci)) [[unlikely]] return NiDpmStatus::BadState;
  l.mvdd.index = 0;
  l.mvdd.value = cy_dpm::kMvddHigh;
  l.at = eg::kCgAt_CgR.place(0xFFFF) | eg::kCgAt_CgL.place(0);
  l.bsp = dsp_;
  l.gen2_pcie = boot_in_gen2_ ? 1 : 0;
  if (gddr5_) {
    l.strobe_mode = ni_strobe_mode(l.mclk, edc_threshold_);
    l.mc_flags = l.mclk > edc_threshold_ ? sl::kNislandsSmcMcEdcRdFlag | sl::kNislandsSmcMcEdcWrFlag : 0;
  }
  l.sq_power_throttle = ni::kSqPowerThrottle_MaxPower.mask() | ni::kSqPowerThrottle_MinPower.mask();
  l.sq_power_throttle_2 =
      ni::kSqPowerThrottle2_MaxPowerDelta.mask() | ni::kSqPowerThrottle2_StiSize.mask() | ni::kSqPowerThrottle2_LtiRatio.mask();
  table_.initial_flags = sl::kPpsmcSwstateFlagDc;
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::acpi_state() {
  table_.acpi = table_.initial;
  table_.acpi_flags = static_cast<uint8_t>(table_.initial_flags & ~sl::kPpsmcSwstateFlagDc);
  NiSmcLevel& l = table_.acpi;
  const uint16_t vddc = board_.base.acpi_vddc != 0 ? board_.base.acpi_vddc : board_.base.min_vddc;
  if (!cy_voltage_lookup(board_.base.vddc, vddc, &l.vddc)) [[unlikely]] return NiDpmStatus::BadState;
  l.std_vddc.index = l.vddc.index;
  l.std_vddc.value = ni_std_vddc(board_.leakage, l.vddc);
  l.gen2_pcie = board_.base.acpi_vddc != 0 && pcie_gen2_ && board_.base.acpi_pcie_gen2 ? 1 : 0;
  if (board_.base.acpi_vddci != 0 && vddci_control_ && !cy_voltage_lookup(board_.base.vddci, board_.base.acpi_vddci, &l.vddci))
      [[unlikely]] {
    return NiDpmStatus::BadState;
  }
  l.mpll_ad = clocks_.mpll_ad & ~eg::kMpllAdFuncCntl_Pdnb.mask();
  l.mpll_ad_2 = clocks_.mpll_ad_2 | eg::kMpllAdFuncCntl2_BiasGenPdnb.mask() | eg::kMpllAdFuncCntl2_ResetEn.mask();
  l.mpll_dq = gddr5_ ? clocks_.mpll_dq & ~eg::kMpllAdFuncCntl_Pdnb.mask() : clocks_.mpll_dq;
  l.mpll_dq_2 = clocks_.mpll_dq_2 | eg::kMpllAdFuncCntl2_BiasGenPdnb.mask() | eg::kMpllAdFuncCntl2_ResetEn.mask() |
                eg::kMpllAdFuncCntl2_Bypass.mask();
  l.mclk_pwrmgt = (clocks_.mclk_pwrmgt | kMrdckReset) & ~kMrdckPdnb;
  l.dll_cntl = clocks_.dll_cntl | kMrdckBypass;
  l.mclk = 0;
  l.spll_func_cntl = clocks_.spll_func_cntl;
  l.spll_func_cntl_2 = place(eg::kCgSpllFuncCntl2_SclkMuxSel, clocks_.spll_func_cntl_2, 4);
  l.spll_func_cntl_3 = clocks_.spll_func_cntl_3;
  l.spll_func_cntl_4 = clocks_.spll_func_cntl_4;
  l.sclk = 0;
  // ni_populate_mvdd_value for a memory clock of 0: with MVDD under GPIO control the low value (split 0 on Cayman), else the high one.
  l.mvdd.index = 0;
  l.mvdd.value = board_.base.mvdd_control ? cy_dpm::kMvddLow : cy_dpm::kMvddHigh;
  if (dynamic_ac_timing_) l.ac_index = 1;
  l.dpm2 = NiDpm2Level();
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::spll_table() {
  namespace sp = sl::smc_nislands_spll_div_table;
  static_assert(sizeof(image_) >= sp::kSize);
  ByteView out(image_, sp::kSize);
  out.fill(0);
  BeWriter w(out);
  for (uint32_t i = 0; i < ni_dpm::kSpllEntries; ++i) {
    NiSmcLevel params;
    if (sclk_value(i * ni_dpm::kSpllStep, &params) != NiDpmStatus::Ok) [[unlikely]] return NiDpmStatus::SpllTable;
    uint32_t freq = 0, ss = 0;
    if (!ni_spll_entry(params.spll_func_cntl, params.spll_func_cntl_3, params.spll_ss, params.spll_ss_2, &freq, &ss)) [[unlikely]] {
      return NiDpmStatus::SpllTable;
    }
    w.u32(sp::kFreq + 4 * i, freq);
    w.u32(sp::kSs + 4 * i, ss);
  }
  if (!w.ok() || !sram_.copy_big_endian(spll_table_, ConstByteView(image_, sp::kSize))) [[unlikely]] return NiDpmStatus::SramFailed;
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::arb_timings(const NiState& state, uint8_t first_set) {
  namespace ar = sl::smc_nislands_mcarbdramtimingregisters;
  namespace as = sl::smc_nislands_mcarbdramtimingregisterset;
  if (state.count > ni_dpm::kArbSets || first_set > ni_dpm::kArbSets - state.count) [[unlikely]] return NiDpmStatus::BadState;
  const uint32_t ramcfg = read(r7::kMcArbRamcfg), misc0 = read(r7::kMcSeqMisc0);
  for (uint32_t i = 0; i < state.count; ++i) {
    const CyLevel& level = state.levels[i];
    uint8_t set[as::kSize] = {};
    BeWriter w(ByteView(set, sizeof set));
    w.u8(as::kMcArbRfshRate, cy_refresh_rate(ramcfg, misc0, level.sclk_10khz));
    // DynamicMemorySettings writes the pair's DRAM timings into MC_ARB_DRAM_TIMING / _2; a failure keeps the current ones (as the
    // reference does, which ignores the result).
    (void)atom_.set_engine_dram_timings(level.sclk_10khz, level.mclk_10khz);
    w.u32(as::kMcArbDramTiming, read(ni::kMcArbDramTiming));
    w.u32(as::kMcArbDramTiming2, read(ni::kMcArbDramTiming2));
    const uint32_t address = uint32_t{arb_table_} + ar::kData + (first_set + i) * as::kSize;
    if (!w.ok() || !sram_.copy_big_endian(address, ConstByteView(set, sizeof set))) [[unlikely]] return NiDpmStatus::SramFailed;
  }
  return NiDpmStatus::Ok;
}

void AmdEvergreenCaymanDpm::copy_arb_set(uint8_t from, uint8_t to) {
  struct Set {
    uint32_t timing, timing2;
    RegisterField burst;
  };
  static constexpr Set kSets[4] = {{ni::kMcArbDramTiming, ni::kMcArbDramTiming2, ni::kMcArbBurstTime_State0},
                                   {ni::kMcArbDramTiming1, ni::kMcArbDramTiming21, ni::kMcArbBurstTime_State1},
                                   {ni::kMcArbDramTiming2_2, ni::kMcArbDramTiming22, ni::kMcArbBurstTime_State2},
                                   {ni::kMcArbDramTiming3, ni::kMcArbDramTiming23, ni::kMcArbBurstTime_State3}};
  const uint32_t a = static_cast<uint32_t>(from - cy_dpm::kArbF0), b = static_cast<uint32_t>(to - cy_dpm::kArbF0);
  if (a >= 4 || b >= 4) [[unlikely]] return;
  const uint32_t timing = read(kSets[a].timing), timing2 = read(kSets[a].timing2);
  const uint32_t burst = kSets[a].burst.take(read(ni::kMcArbBurstTime));
  write(kSets[b].timing, timing);
  write(kSets[b].timing2, timing2);
  update(ni::kMcArbBurstTime, kSets[b].burst.mask(), kSets[b].burst.place(burst));
  write(ni::kMcCgConfig, read(ni::kMcCgConfig) | 0xF);
  update(ni::kMcArbCg, ni::kMcArbCg_CgArbReq.mask(), ni::kMcArbCg_CgArbReq.place(to));
}

bool AmdEvergreenCaymanDpm::mc_registers() {
  if (board_.vbios_mc == nullptr) {
    mc_status_ = NiMcStatus::NoRanges;
    return false;
  }
  mc_status_ = ni_mc_table(*board_.vbios_mc, read(ni::kMcPmgCmdEmrs), read(ni::kMcPmgCmdMrs), read(ni::kMcPmgCmdMrs1), gddr5_, &mc_);
  return mc_status_ == NiMcStatus::Ok;
}

bool AmdEvergreenCaymanDpm::cac_tables() {
  if (!cac_) return true;
  const pt::CacWeights& wt = *weights_;
  update(ni::kCgCacCtrl, ni::kCgCacCtrl_TidCnt.mask() | ni::kCgCacCtrl_TidUnit.mask(),
         ni::kCgCacCtrl_TidCnt.place(wt.tid_cnt) | ni::kCgCacCtrl_TidUnit.place(wt.tid_unit));
  NiCacTable& t = cac_table_values_;
  t = NiCacTable();
  for (uint32_t i = 0; i < ni_dpm::kBifEntries; ++i) t.bif_lut[i] = wt.pcie_cac[i];
  t.pwr_const = 0;
  t.dc_cac = wt.dc_cac[0];
  t.bif_cac = 0;
  t.mc_write_weight = static_cast<uint8_t>(wt.mc_write_weight);
  t.mc_read_weight = static_cast<uint8_t>(wt.mc_read_weight);
  t.allow_overflow = 0;
  t.l2_num_win_tdp = static_cast<uint8_t>(wt.l2_lta_window_size);
  t.num_win_tdp = 0;
  t.lts_truncate_n = static_cast<uint8_t>(wt.lts_truncate);
  scaling_factor_ = ni_power_scaling_factor(read(ni::kCgCacCtrl), xclk_);
  namespace ct = sl::pp_nislands_cactables;
  static_assert(sizeof(image_) >= ct::kSize);
  const bool ok = ni_leakage_lut(board_, board_.base.vddc, scaling_factor_, &t) && cac_table_ != 0 &&
                  ni_serialize_cac_table(t, ByteView(image_, ct::kSize)) &&
                  sram_.copy_big_endian(cac_table_, ConstByteView(image_, ct::kSize));
  if (!ok) {
    // As the reference: without a CAC table neither CAC nor power containment run, and the enable goes on.
    cac_ = false;
    power_containment_ = false;
  }
  return ok;
}

void AmdEvergreenCaymanDpm::cac_manager() {
  if (!cac_) return;
  const pt::CacWeights& wt = *weights_;
  amd_radeon::AmdRadeonRegisterAccess& win = hw_.windows;
  struct Weight {
    RegisterField field;
    uint32_t value;
  };
  auto program = [&](uint32_t reg, std::initializer_list<Weight> weights) {
    uint32_t value = win.indexed_read(IndexSpace::Cg, reg);
    for (const Weight& w : weights) value &= ~w.field.mask();
    for (const Weight& w : weights) value |= w.field.place(w.value);
    win.indexed_write(IndexSpace::Cg, reg, value);
  };
  program(ni::kCgCacRegion1Weight0, {{ni::kCgCacRegion1Weight0_WeightTcpSig0, wt.weight_tcp_sig0},
                                     {ni::kCgCacRegion1Weight0_WeightTcpSig1, wt.weight_tcp_sig1},
                                     {ni::kCgCacRegion1Weight0_WeightTaSig, wt.weight_ta_sig}});
  program(ni::kCgCacRegion1Weight1, {{ni::kCgCacRegion1Weight1_WeightTccEn0, wt.weight_tcc_en0},
                                     {ni::kCgCacRegion1Weight1_WeightTccEn1, wt.weight_tcc_en1},
                                     {ni::kCgCacRegion1Weight1_WeightTccEn2, wt.weight_tcc_en2}});
  program(ni::kCgCacRegion2Weight0, {{ni::kCgCacRegion2Weight0_WeightCbEn0, wt.weight_cb_en0},
                                     {ni::kCgCacRegion2Weight0_WeightCbEn1, wt.weight_cb_en1},
                                     {ni::kCgCacRegion2Weight0_WeightCbEn2, wt.weight_cb_en2},
                                     {ni::kCgCacRegion2Weight0_WeightCbEn3, wt.weight_cb_en3}});
  program(ni::kCgCacRegion2Weight1, {{ni::kCgCacRegion2Weight1_WeightDbSig0, wt.weight_db_sig0},
                                     {ni::kCgCacRegion2Weight1_WeightDbSig1, wt.weight_db_sig1},
                                     {ni::kCgCacRegion2Weight1_WeightDbSig2, wt.weight_db_sig2},
                                     {ni::kCgCacRegion2Weight1_WeightDbSig3, wt.weight_db_sig3}});
  program(ni::kCgCacRegion2Weight2, {{ni::kCgCacRegion2Weight2_WeightSxmSig0, wt.weight_sxm_sig0},
                                     {ni::kCgCacRegion2Weight2_WeightSxmSig1, wt.weight_sxm_sig1},
                                     {ni::kCgCacRegion2Weight2_WeightSxmSig2, wt.weight_sxm_sig2},
                                     {ni::kCgCacRegion2Weight2_WeightSxsSig0, wt.weight_sxs_sig0},
                                     {ni::kCgCacRegion2Weight2_WeightSxsSig1, wt.weight_sxs_sig1}});
  program(ni::kCgCacRegion3Weight0, {{ni::kCgCacRegion3Weight0_WeightXbr0, wt.weight_xbr_0},
                                     {ni::kCgCacRegion3Weight0_WeightXbr1, wt.weight_xbr_1},
                                     {ni::kCgCacRegion3Weight0_WeightXbr2, wt.weight_xbr_2},
                                     {ni::kCgCacRegion3Weight0_WeightSpiSig0, wt.weight_spi_sig0}});
  program(ni::kCgCacRegion3Weight1, {{ni::kCgCacRegion3Weight1_WeightSpiSig1, wt.weight_spi_sig1},
                                     {ni::kCgCacRegion3Weight1_WeightSpiSig2, wt.weight_spi_sig2},
                                     {ni::kCgCacRegion3Weight1_WeightSpiSig3, wt.weight_spi_sig3},
                                     {ni::kCgCacRegion3Weight1_WeightSpiSig4, wt.weight_spi_sig4},
                                     {ni::kCgCacRegion3Weight1_WeightSpiSig5, wt.weight_spi_sig5}});
  program(ni::kCgCacRegion4Weight0, {{ni::kCgCacRegion4Weight0_WeightLdsSig0, wt.weight_lds_sig0},
                                     {ni::kCgCacRegion4Weight0_WeightLdsSig1, wt.weight_lds_sig1},
                                     {ni::kCgCacRegion4Weight0_WeightSc, wt.weight_sc}});
  program(ni::kCgCacRegion4Weight1, {{ni::kCgCacRegion4Weight1_WeightBif, wt.weight_bif},
                                     {ni::kCgCacRegion4Weight1_WeightCp, wt.weight_cp},
                                     {ni::kCgCacRegion4Weight1_WeightPaSig0, wt.weight_pa_sig0},
                                     {ni::kCgCacRegion4Weight1_WeightPaSig1, wt.weight_pa_sig1},
                                     {ni::kCgCacRegion4Weight1_WeightVgtSig0, wt.weight_vgt_sig0}});
  program(ni::kCgCacRegion4Weight2, {{ni::kCgCacRegion4Weight2_WeightVgtSig1, wt.weight_vgt_sig1},
                                     {ni::kCgCacRegion4Weight2_WeightVgtSig2, wt.weight_vgt_sig2},
                                     {ni::kCgCacRegion4Weight2_WeightDcSig0, wt.weight_dc_sig0},
                                     {ni::kCgCacRegion4Weight2_WeightDcSig1, wt.weight_dc_sig1},
                                     {ni::kCgCacRegion4Weight2_WeightDcSig2, wt.weight_dc_sig2}});
  program(ni::kCgCacRegion4Weight3, {{ni::kCgCacRegion4Weight3_WeightDcSig3, wt.weight_dc_sig3},
                                     {ni::kCgCacRegion4Weight3_WeightUvdSig0, wt.weight_uvd_sig0},
                                     {ni::kCgCacRegion4Weight3_WeightUvdSig1, wt.weight_uvd_sig1},
                                     {ni::kCgCacRegion4Weight3_WeightSpare0, wt.weight_spare0},
                                     {ni::kCgCacRegion4Weight3_WeightSpare1, wt.weight_spare1}});
  program(ni::kCgCacRegion5Weight0, {{ni::kCgCacRegion5Weight0_WeightSqVsp, wt.weight_sq_vsp},
                                     {ni::kCgCacRegion5Weight0_WeightSqVsp0, wt.weight_sq_vsp0}});
  program(ni::kCgCacRegion5Weight1, {{ni::kCgCacRegion5Weight1_WeightSqGpr, wt.weight_sq_gpr}});
  program(ni::kCgCacRegion4Override4, {{ni::kCgCacRegion4Override4_OvrModeSpare0, wt.ovr_mode_spare_0},
                                       {ni::kCgCacRegion4Override4_OvrValSpare0, wt.ovr_val_spare_0},
                                       {ni::kCgCacRegion4Override4_OvrModeSpare1, wt.ovr_mode_spare_1},
                                       {ni::kCgCacRegion4Override4_OvrValSpare1, wt.ovr_val_spare_1}});
  update(ni::kSqCacThreshold, ni::kSqCacThreshold_Vsp.mask() | ni::kSqCacThreshold_Vsp0.mask() | ni::kSqCacThreshold_Gpr.mask(),
         ni::kSqCacThreshold_Vsp.place(wt.vsp) | ni::kSqCacThreshold_Vsp0.place(wt.vsp0) | ni::kSqCacThreshold_Gpr.place(wt.gpr));
  write(ni::kMcCgConfig, ni::kMcCgConfig_McdwWrEnable.mask() | ni::kMcCgConfig_McdxWrEnable.mask() | ni::kMcCgConfig_McdyWrEnable.mask() |
                             ni::kMcCgConfig_McdzWrEnable.mask() | ni::kMcCgConfig_Index.place(ni_dpm::kMcCacIndex));
  // The data port writes MC_ARB_CAC_CNTL (the index above) on every channel: its weight and overflow fields.
  write(ni::kMcCgDataport, ni::kMcArbCacCntl_ReadWeight.place(wt.mc_read_weight) | ni::kMcArbCacCntl_WriteWeight.place(wt.mc_write_weight) |
                               ni::kMcArbCacCntl_AllowOverflow.mask());
}

NiDpmStatus AmdEvergreenCaymanDpm::tdp_limits(const NiState& state) {
  if (!power_containment_) return NiDpmStatus::Ok;
  scaling_factor_ = ni_power_scaling_factor(read(ni::kCgCacCtrl), xclk_);
  if (scaling_factor_ == 0) [[unlikely]] return NiDpmStatus::NoScalingFactor;
  uint32_t tdp = 0, near_tdp = 0;
  if (!ni_adjusted_tdp_limits(board_.tdp_limit, board_.near_tdp_limit, board_.tdp_od_limit, board_.tdp_adjustment, board_.tdp_adjust_up,
                              &tdp, &near_tdp)) [[unlikely]] {
    return NiDpmStatus::BadTdp;
  }
  const uint32_t boost = boost_limit(state, near_tdp);
  NiDpm2Params& p = table_.dpm2;
  p.tdp = ni_scale_power(tdp, scaling_factor_);
  p.near_tdp = ni_scale_power(near_tdp, scaling_factor_);
  p.safe = ni_scale_power(static_cast<uint32_t>(uint64_t{near_tdp} * ni_dpm::kSafeLimitPercent / 100), scaling_factor_);
  p.boost = ni_scale_power(boost, scaling_factor_);
  uint8_t bytes[sl::pp_nislands_dpm2parameters::kSize];
  if (!ni_serialize_dpm2_params(p, ByteView(bytes, sizeof bytes)) ||
      !sram_.copy_big_endian(uint32_t{state_table_} + sl::nislands_smc_statetable::kDpm2Params, ConstByteView(bytes, sizeof bytes)))
      [[unlikely]] {
    return NiDpmStatus::SramFailed;
  }
  return NiDpmStatus::Ok;
}

void AmdEvergreenCaymanDpm::program_response_times() {
  (void)soft_register(sl::kNiSmcSoftRegisterMvddChgTime, cy_dpm::kMvddChangeTime);
  const uint64_t voltage = board_.base.voltage_response_us != 0 ? board_.base.voltage_response_us : cy_dpm::kDefaultResponseUs;
  const uint64_t backbias = board_.base.backbias_response_us != 0 ? board_.base.backbias_response_us : cy_dpm::kDefaultResponseUs;
  (void)soft_register(sl::kNiSmcSoftRegisterDelayVreg, static_cast<uint32_t>(voltage * xclk_ / 1600));
  (void)soft_register(sl::kNiSmcSoftRegisterDelayBbias, static_cast<uint32_t>(backbias * xclk_ / 1600));
  (void)soft_register(sl::kNiSmcSoftRegisterDelayAcpi, static_cast<uint32_t>(uint64_t{cy_dpm::kAcpiDelayUs} * xclk_ / 1600));
  (void)soft_register(sl::kNiSmcSoftRegisterMclkChgTimeout, static_cast<uint32_t>(uint64_t{cy_dpm::kVbiTimeoutUs} * xclk_ / 1600));
  (void)soft_register(sl::kNiSmcSoftRegisterMcBlockDelay, cy_dpm::kMcBlockDelay);
  (void)soft_register(sl::kNiSmcSoftRegisterMclkSwitchLim, cy_dpm::kMclkSwitchLimit * xclk_ / 100);
}

void AmdEvergreenCaymanDpm::clock_gating(bool enable) {
  const BtcCgSequences cg = btc_cg_sequences(hw_.chip);
  if (board_.gfx_clock_gating) btc_apply_sequence(hw_.mmio, enable ? cg.cgcg_enable : cg.cgcg_disable);
  if (board_.mg_clock_gating) btc_apply_sequence(hw_.mmio, enable ? cg.mgcg_enable : cg.mgcg_disable);
  if (board_.light_sleep) btc_apply_sequence(hw_.mmio, enable ? cg.sysls_enable : cg.sysls_disable);
}

void AmdEvergreenCaymanDpm::spread_spectrum(bool on) {
  if (on) {
    if (board_.base.engine_ss) update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), ~0u);
    if (board_.base.memory_ss) update(eg::kMpllCntlMode, eg::kMpllCntlMode_SsSsen.mask(), ~0u);
    return;
  }
  update(eg::kCgSpllSpreadSpectrum, eg::kCgSpllSpreadSpectrum_Ssen.mask(), 0);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), 0);
  update(eg::kMpllCntlMode, eg::kMpllCntlMode_SsSsen.mask(), 0);
  update(eg::kMpllCntlMode, eg::kMpllCntlMode_SsDsmodeEn.mask(), 0);
}

void AmdEvergreenCaymanDpm::dynamic_pcie_gen2(bool on) {
  amd_radeon::AmdRadeonRegisterAccess& w = hw_.windows;
  uint32_t speed = w.indexed_read(IndexSpace::PciePort, eg::kPcieLcSpeedCntl);
  const bool capable = eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.take(speed) && eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.take(speed);
  auto bif_request = [&] {
    update(eg::kCgBifReqAndRsp, eg::kCgBifReqAndRsp_CgClientReq.mask(), eg::kCgBifReqAndRsp_CgClientReq.place(cy_dpm::kBifClientRequest));
  };
  if (capable) {
    if (on) {
      if (!boot_in_gen2_) bif_request();
      speed = place(eg::kPcieLcSpeedCntl_LcHwVoltageIfControl, speed, 1);
      speed |= eg::kPcieLcSpeedCntl_LcGen2EnStrap.mask() | eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
      w.indexed_write(IndexSpace::PciePort, eg::kPcieLcSpeedCntl, speed);
      hw_.time.delay_us(10);
      speed &= ~eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
      w.indexed_write(IndexSpace::PciePort, eg::kPcieLcSpeedCntl, speed);
    } else {
      if (!boot_in_gen2_) {
        bif_request();
        speed &= ~(eg::kPcieLcSpeedCntl_LcHwVoltageIfControl.mask() | eg::kPcieLcSpeedCntl_LcGen2EnStrap.mask());
      }
      w.indexed_write(IndexSpace::PciePort, eg::kPcieLcSpeedCntl, speed);
    }
  }
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_EnableGen2pcie.mask(), on ? ~0u : 0);
}

bool AmdEvergreenCaymanDpm::power_containment_on(const NiState& state, bool on) {
  if (!power_containment_) return true;
  if (on) {
    if (state.uvd) return true;
    pc_active_ = message(sl::kPpsmcTdpClampingActive);
    return pc_active_;
  }
  const bool ok = message(sl::kPpsmcTdpClampingInactive);
  pc_active_ = false;
  return ok;
}

bool AmdEvergreenCaymanDpm::smc_cac_on(const NiState& state, bool on) {
  if (!cac_) return true;
  if (on) {
    if (state.uvd) return true;
    (void)message(sl::kPpsmcMsgCollectCacPowerCorreln);   // the reference ignores its answer
    if (long_term_average_ && !message(sl::kPpsmcCacLongTermAvgEnable)) long_term_average_ = false;
    cac_active_ = message(sl::kPpsmcMsgEnableCac);
    return cac_active_;
  }
  if (!cac_active_) return true;
  (void)message(sl::kPpsmcMsgDisableCac);   // the reference ignores its answer
  cac_active_ = false;
  if (long_term_average_ && !message(sl::kPpsmcCacLongTermAvgDisable)) long_term_average_ = false;
  return true;
}

void AmdEvergreenCaymanDpm::stop_smc() {
  // Wait (bounded) until the line buffer leaves sync-reset select 1, then 100 us, then reset and clock off.
  for (uint64_t us = 0; us < defs::kUsecTimeout; ++us) {
    if (ni::kLbSyncResetSel_LbSyncResetSel.take(read(ni::kLbSyncResetSel)) != 1) break;
    hw_.time.delay_us(1);
  }
  hw_.time.delay_us(100);
  smc_.halt();
}

void AmdEvergreenCaymanDpm::set_uvd(const NiState& state) {
  if (uvd_ && (state.vclk_10khz != current_.vclk_10khz || state.dclk_10khz != current_.dclk_10khz)) {
    (void)uvd_->set_uvd_clocks(state.vclk_10khz, state.dclk_10khz);   // a failed UPLL change leaves the old UVD clocks running
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Enable, disable, state change.

NiDpmStatus AmdEvergreenCaymanDpm::enable(const AmdEvergreenFirmware& firmware, const NiState& boot) {
  kernel::ScopedMutex guard(lock_);
  if (!set_up_) [[unlikely]] return NiDpmStatus::NotSetUp;
  if (!hw_.chip.is(Family::Cayman)) [[unlikely]] return NiDpmStatus::NotCayman;
  if (boot.count == 0 || boot.count > ni_dpm::kMaxLevels) [[unlikely]] return NiDpmStatus::BadState;
  return enable_locked(firmware, boot);
}

NiDpmStatus AmdEvergreenCaymanDpm::enable_locked(const AmdEvergreenFirmware& firmware, const NiState& boot) {
  const BtcCgSequences cg = btc_cg_sequences(hw_.chip);
  // Clock-gating defaults; refuse when DPM runs (the SMC is running or GLOBAL_PWRMGT_EN is set).
  if (board_.gfx_clock_gating) btc_apply_sequence(hw_.mmio, cg.cgcg_default);
  if (smc_.running() || eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(read(eg::kGeneralPwrmgt))) [[unlikely]] return NiDpmStatus::AlreadyEnabled;
  if (board_.mg_clock_gating) btc_apply_sequence(hw_.mmio, cg.mgcg_default);
  if (board_.light_sleep) btc_apply_sequence(hw_.mmio, cg.sysls_default);
  pc_active_ = cac_active_ = false;
  // Voltage tables. Every Cayman level names a VDDC table index, so the DPM needs VDDC under GPIO control.
  vddc_control_ = board_.base.vddc_control;
  vddci_control_ = board_.base.vddci_control;
  if (!vddc_control_ || board_.base.vddc.count == 0 || board_.base.vddc.count > cy_dpm::kMaxVoltageSteps) [[unlikely]] {
    return NiDpmStatus::BadVoltageTable;
  }
  if (vddci_control_ && (board_.base.vddci.count == 0 || board_.base.vddci.count > cy_dpm::kMaxVoltageSteps)) [[unlikely]] {
    return NiDpmStatus::BadVoltageTable;
  }
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_VoltPwrmgtEn.mask(), ~0u);
  // The MC register table: the S1 timings copied into their _LP shadows, then the VBIOS table.
  static constexpr uint32_t kLpPairs[][2] = {
      {ni::kMcSeqRasTiming, ni::kMcSeqRasTimingLp}, {ni::kMcSeqCasTiming, ni::kMcSeqCasTimingLp},
      {ni::kMcSeqMiscTiming, ni::kMcSeqMiscTimingLp}, {ni::kMcSeqMiscTiming2, ni::kMcSeqMiscTiming2Lp},
      {ni::kMcPmgCmdEmrs, ni::kMcSeqPmgCmdEmrsLp}, {ni::kMcPmgCmdMrs, ni::kMcSeqPmgCmdMrsLp},
      {ni::kMcPmgCmdMrs1, ni::kMcSeqPmgCmdMrs1Lp}, {ni::kMcSeqWrCtlD0, ni::kMcSeqWrCtlD0Lp},
      {ni::kMcSeqWrCtlD1, ni::kMcSeqWrCtlD1Lp}, {ni::kMcSeqRdCtlD0, ni::kMcSeqRdCtlD0Lp},
      {ni::kMcSeqRdCtlD1, ni::kMcSeqRdCtlD1Lp}, {ni::kMcSeqPmgTiming, ni::kMcSeqPmgTimingLp},
      {ni::kMcPmgCmdMrs2, ni::kMcSeqPmgCmdMrs2Lp},
  };
  for (const auto& pair : kLpPairs) write(pair[1], read(pair[0]));
  mc_ = NiMcRegisterTable();
  dynamic_ac_timing_ = mc_registers();
  // Spread spectrum, thermal protection.
  if (board_.base.engine_ss || board_.base.memory_ss) spread_spectrum(true);
  const bool thermal_protection = board_.base.thermal_controller != power_state::kThermalNone;
  if (thermal_protection) update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(), 0);
  // BSP, GIT, TP, TPP, SSTP, display gap, VC.
  const UAndP low = calculate_u_and_p(cy_dpm::kSampleInterval, xclk_, 16);
  const UAndP high = calculate_u_and_p(cy_dpm::kHighSampleInterval, xclk_, 16);
  bsp_ = low.p;
  high_bsp_ = high.p;
  dsp_ = r7::kCgBsp_BspMask.place(low.p) | r7::kCgBsp_BsuMask.place(low.u);
  psp_ = r7::kCgBsp_BspMask.place(high.p) | r7::kCgBsp_BsuMask.place(high.u);
  write(r7::kCgBsp, dsp_);
  update(r7::kCgGit, r7::kCgGit_CgGicstMask.mask(), r7::kCgGit_CgGicstMask.place(cy_dpm::kGicst));
  for (uint32_t i = 0; i < cy_dpm::kTrendCoefficients; ++i) {
    const uint32_t c = i == 0 ? cy_dpm::kUtc0 : cy_dpm::kUtcN;
    write(r7::kCgFfct0 + 4 * i, r7::kCgFfct0_Utc0Mask.place(c) | r7::kCgFfct0_Dtc0Mask.place(c));
  }
  update(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_FirForceTrendSel.mask(), 0);
  write(r7::kCgTpc, cy_dpm::kTpc);
  write(r7::kCgSsp, r7::kCgSsp_SstMask.place(cy_dpm::kSst) | r7::kCgSsp_SstuMask.place(0));
  uint32_t gap = read(eg::kCgDisplayGapCntl);
  gap = place(eg::kCgDisplayGapCntl_Disp1Gap, gap, kGapIgnore);
  gap = place(eg::kCgDisplayGapCntl_Disp2Gap, gap, kGapIgnore);
  gap = place(eg::kCgDisplayGapCntl_Disp1GapMchg, gap, kGapVblank);
  gap = place(eg::kCgDisplayGapCntl_Disp2GapMchg, gap, kGapIgnore);
  write(eg::kCgDisplayGapCntl, gap);
  write(r7::kCgFtv, cy_dpm::kVoltageChangeTiming);
  // Dynamic PCIe gen 2.
  if (board_.dynamic_pcie_gen2) dynamic_pcie_gen2(true);
  // The firmware and its header.
  if (!smc_.upload(firmware)) [[unlikely]] return NiDpmStatus::SmcFirmware;
  NiDpmStatus status = NiDpmStatus::Ok;
  auto fail = [&](NiDpmStatus s) {
    smc_.halt();
    return s;
  };
  if (!smc_.table_address(AmdEvergreenSmc::kStateTable, &state_table_) ||
      !smc_.table_address(AmdEvergreenSmc::kSoftRegisters, &soft_registers_) ||
      !smc_.table_address(AmdEvergreenSmc::kMcRegisterTable, &mc_register_table_) ||
      !smc_.table_address(AmdEvergreenSmc::kMcArbDramAutoRefreshTable, &arb_table_) ||
      !smc_.table_address(AmdEvergreenSmc::kSpllTable, &spll_table_) || spll_table_ == 0 || arb_table_ == 0) [[unlikely]] {
    return fail(NiDpmStatus::NoTables);
  }
  if (!smc_.table_address(AmdEvergreenSmc::kCacTable, &cac_table_)) cac_table_ = 0;
  // The arbiter from set F0 to F1 (the SMC owns F1 .. F3 from here on).
  copy_arb_set(cy_dpm::kArbF0, cy_dpm::kArbF1);
  // The state table.
  table_ = NiSmcStateTable();
  for (uint32_t i = 0; i < board_.base.vddc.count && i < cy_dpm::kMaxVoltageSteps; ++i) {
    table_.high_smio[i] = 0;
    table_.low_smio[i] |= board_.base.vddc.entries[i].smio_low;
  }
  table_.high_mask[sl::kNislandsSmcVoltagemaskVddc] = 0;
  table_.low_mask[sl::kNislandsSmcVoltagemaskVddc] = board_.base.vddc.mask_low;
  for (uint32_t i = 0; i < board_.base.vddc.count && i < cy_dpm::kMaxVoltageSteps; ++i) {
    if (board_.base.max_vddc <= board_.base.vddc.entries[i].mv) {
      table_.max_vddc_index = static_cast<uint8_t>(i);
      break;
    }
  }
  if (vddci_control_) {
    for (uint32_t i = 0; i < board_.base.vddci.count && i < cy_dpm::kMaxVoltageSteps; ++i) {
      table_.high_smio[i] = 0;
      table_.low_smio[i] |= board_.base.vddci.entries[i].smio_low;
    }
    table_.high_mask[sl::kNislandsSmcVoltagemaskVddci] = 0;
    table_.low_mask[sl::kNislandsSmcVoltagemaskVddci] = board_.base.vddci.mask_low;
  }
  const uint8_t thermal = board_.base.thermal_controller;
  table_.thermal_protect_type = internal_sensor(thermal)                 ? sl::kPpsmcThermalProtectTypeInternal
                                : thermal == power_state::kThermalNone ? sl::kPpsmcThermalProtectTypeNone
                                                                       : sl::kPpsmcThermalProtectTypeExternal;
  const uint32_t caps = board_.base.platform_caps;
  table_.system_flags |= (caps & power_state::kPlatformHardwareDc) != 0 ? sl::kPpsmcSystemflagGpioDc : 0;
  table_.system_flags |= (caps & power_state::kPlatformRegulatorHot) != 0 ? sl::kPpsmcSystemflagRegulatorHot : 0;
  table_.system_flags |= (caps & power_state::kPlatformStepVddc) != 0 ? sl::kPpsmcSystemflagStepvddc : 0;
  table_.system_flags |= gddr5_ ? sl::kPpsmcSystemflagGddr5 : 0;
  status = initial_state(boot);
  if (status == NiDpmStatus::Ok) status = acpi_state();
  if (status != NiDpmStatus::Ok) [[unlikely]] return fail(status);
  table_.driver = NiSmcSwState();
  table_.driver.flags = table_.initial_flags;
  table_.driver.count = 1;
  table_.driver.levels[0] = table_.initial;
  table_.ulv = table_.initial;
  table_.ulv_flags = table_.initial_flags;
  NiState initial;
  initial.count = 1;
  initial.levels[0] = boot.levels[0];
  status = arb_timings(initial, ni_dpm::kArbInitial);
  if (status != NiDpmStatus::Ok) [[unlikely]] return fail(status);
  if (!ni_serialize_table(table_, ByteView(image_, sizeof image_)) ||
      !sram_.copy_big_endian(state_table_, ConstByteView(image_, sizeof image_))) [[unlikely]] {
    return fail(NiDpmStatus::SramFailed);
  }
  // The SPLL table, the arbiter table index, the MC register table.
  status = spll_table();
  if (status != NiDpmStatus::Ok) [[unlikely]] return fail(status);
  uint32_t arb = 0;
  if (!sram_.read(arb_table_, &arb) || !sram_.write(arb_table_, (arb & 0x00FFFFFFu) | (uint32_t{cy_dpm::kArbF1} << 24))) [[unlikely]] {
    return fail(NiDpmStatus::SramFailed);
  }
  if (dynamic_ac_timing_) {
    if (!soft_register(sl::kNiSmcSoftRegisterSeqIndex, 1) || !ni_serialize_mc_table(mc_, boot, ByteView(mc_image_, sizeof mc_image_)) ||
        !sram_.copy_big_endian(mc_register_table_, ConstByteView(mc_image_, sizeof mc_image_))) [[unlikely]] {
      return fail(NiDpmStatus::SramFailed);
    }
  }
  // CAC: the SMC table, the hardware CAC manager; the TDP limits of the boot state.
  (void)cac_tables();   // a failure turns CAC and power containment off; the enable goes on
  cac_manager();
  status = tdp_limits(boot);
  if (status != NiDpmStatus::Ok) [[unlikely]] return fail(status);
  // Response times; the SMC starts; no display; SCLK and MCLK under DPM; start.
  program_response_times();
  smc_.start();
  if (!message(sl::kPpsmcMsgNoDisplay)) [[unlikely]] return fail(NiDpmStatus::SmcFailed);
  update(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask(), 0);
  update(eg::kMclkPwrmgtCntl, eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask(), 0);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), ~0u);
  clock_gating(true);
  // The thermal auto-throttle source (digital) and with it thermal protection.
  update(r7::kCgThermalCtrl, r7::kCgThermalCtrl_DpmEventSrcMask.mask(), r7::kCgThermalCtrl_DpmEventSrcMask.place(kDpmEventSourceDigital));
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(), thermal_protection ? 0 : ~0u);
  boot_ = boot;
  current_ = boot;
  uvd_active_ = false;
  enabled_ = true;
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return NiDpmStatus::NotEnabled;
  if (!internal_sensor(board_.base.thermal_controller)) return NiDpmStatus::Ok;
  update(r7::kCgThermalInt, r7::kCgThermalInt_DigThermInthMask.mask() | r7::kCgThermalInt_DigThermIntlMask.mask(),
         r7::kCgThermalInt_DigThermInthMask.place(kThermalRangeHighC) | r7::kCgThermalInt_DigThermIntlMask.place(kThermalRangeLowC));
  update(r7::kCgThermalCtrl, r7::kCgThermalCtrl_DigThermDpmMask.mask(), r7::kCgThermalCtrl_DigThermDpmMask.place(kThermalRangeHighC));
  if (!message(sl::kPpsmcMsgEnableThermalInterrupt)) [[unlikely]] return NiDpmStatus::SmcFailed;
  return NiDpmStatus::Ok;
}

void AmdEvergreenCaymanDpm::disable() {
  kernel::ScopedMutex guard(lock_);
  if (!smc_.running() && !enabled_) return;
  write(r7::kCgFtv, 0);
  const bool thermal_protection = board_.base.thermal_controller != power_state::kThermalNone;
  if (thermal_protection) update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(), ~0u);
  (void)power_containment_on(boot_, false);   // the SMC is stopped below either way
  (void)smc_cac_on(boot_, false);
  spread_spectrum(false);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(), ~0u);   // no auto-throttle source left
  if (board_.dynamic_pcie_gen2) dynamic_pcie_gen2(false);
  clock_gating(false);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), 0);
  (void)message(sl::kPpsmcMsgResetToDefaults);
  stop_smc();
  // Back on arbiter set F0 (the set the arbiter table says is current, copied into F0).
  uint32_t arb = 0;
  if (arb_table_ != 0 && sram_.read(arb_table_, &arb)) {
    const uint8_t current = static_cast<uint8_t>(arb >> 24);
    if (current != cy_dpm::kArbF0) copy_arb_set(current, cy_dpm::kArbF0);
  }
  current_ = boot_;
  enabled_ = false;
}

bool AmdEvergreenCaymanDpm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

NiDpmStatus AmdEvergreenCaymanDpm::set_state(const NiState& state) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return NiDpmStatus::NotEnabled;
  return set_state_locked(state);
}

NiDpmStatus AmdEvergreenCaymanDpm::set_state_locked(const NiState& state) {
  // The new software state is built before anything changes, so a state the table cannot hold leaves the old one running.
  if (state.count == 0 || state.count > ni_dpm::kMaxLevels || state.count + ni_dpm::kMcFirstDriverSlot > ni_dpm::kMcSets ||
      state.count + ni_dpm::kArbDriver > ni_dpm::kArbSets) [[unlikely]] {
    return NiDpmStatus::BadState;
  }
  uint32_t boost = 0;
  NiDpmStatus status = state_value(state, &pending_, &boost);
  if (status != NiDpmStatus::Ok) [[unlikely]] return status;
  static_assert(sizeof(image_) >= kDriverStateBytes);
  if (!ni_serialize_driver_state(pending_, ByteView(image_, kDriverStateBytes))) [[unlikely]] return NiDpmStatus::SramFailed;
  constexpr uint32_t kSet = sl::smc_nislands_mcregisterset::kSize;
  if (dynamic_ac_timing_) {
    for (uint32_t i = 0; i < state.count; ++i) {
      const uint32_t entry = ni_mc_entry_for(mc_, state.levels[i].mclk_10khz);
      if (!ni_serialize_mc_set(mc_, entry, ByteView(mc_image_ + i * kSet, kSet))) [[unlikely]] return NiDpmStatus::SramFailed;
    }
  }
  // Restrict the levels; UVD clocks first when the top engine clock drops; power containment and CAC off.
  if (!restrict_levels()) [[unlikely]] return NiDpmStatus::SmcFailed;
  const bool lowering = state.levels[state.count - 1].sclk_10khz < current_.levels[current_.count - 1].sclk_10khz;
  if (lowering) set_uvd(state);
  if (!power_containment_on(state, false)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!smc_cac_on(state, false)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!message(sl::kPpsmcMsgHalt)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!smc_.wait_for_inactive()) [[unlikely]] return NiDpmStatus::SmcBusy;
  // While halted: the UVD notification, the watermark threshold, the power boost limit, the software state, the MC register sets, the
  // memory timing parameters.
  if (board_.uvd_high_speed && !soft_register(sl::kNiSmcSoftRegisterUvdEnabled, state.uvd ? 1 : 0)) [[unlikely]] return NiDpmStatus::SramFailed;
  uvd_active_ = state.uvd;
  if (!soft_register(sl::kNiSmcSoftRegisterWatermarkThreshold, state.levels[state.count - 1].sclk_10khz / 512)) [[unlikely]] {
    return NiDpmStatus::SramFailed;
  }
  if (power_containment_) {
    const uint32_t address = uint32_t{state_table_} + sl::nislands_smc_statetable::kDpm2Params + sl::pp_nislands_dpm2parameters::kPowerBoostLimit;
    table_.dpm2.boost = ni_scale_power(boost, scaling_factor_);
    if (!sram_.write(address, table_.dpm2.boost)) [[unlikely]] return NiDpmStatus::SramFailed;
  }
  if (!sram_.copy_big_endian(uint32_t{state_table_} + sl::nislands_smc_statetable::kDriverState, ConstByteView(image_, kDriverStateBytes)))
      [[unlikely]] {
    return NiDpmStatus::SramFailed;
  }
  if (dynamic_ac_timing_) {
    const uint32_t address = uint32_t{mc_register_table_} + sl::smc_nislands_mcregisters::kData + ni_dpm::kMcFirstDriverSlot * kSet;
    if (!sram_.copy_big_endian(address, ConstByteView(mc_image_, state.count * kSet))) [[unlikely]] return NiDpmStatus::SramFailed;
  }
  status = arb_timings(state, ni_dpm::kArbDriver);
  if (status != NiDpmStatus::Ok) [[unlikely]] return status;
  if (!message(sl::kPpsmcMsgResume)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!message(sl::kPpsmcMsgSwitchToSwState)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!lowering) set_uvd(state);
  current_ = state;
  table_.driver = pending_;
  // CAC and power containment on again (not for a UVD state); the TDP limits for the new state.
  if (!smc_cac_on(state, true)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!power_containment_on(state, true)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!restrict_levels() || !message(sl::kPpsmcMsgHalt)) [[unlikely]] return NiDpmStatus::SmcFailed;
  if (!smc_.wait_for_inactive()) [[unlikely]] return NiDpmStatus::SmcBusy;
  status = tdp_limits(state);
  if (status != NiDpmStatus::Ok) [[unlikely]] return status;
  if (!message(sl::kPpsmcMsgResume) || !message(sl::kPpsmcMsgSwitchToSwState)) [[unlikely]] return NiDpmStatus::SmcFailed;
  return NiDpmStatus::Ok;
}

NiDpmStatus AmdEvergreenCaymanDpm::force_level(CyForcedLevel level) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return NiDpmStatus::NotEnabled;
  bool ok = false;
  switch (level) {
    case CyForcedLevel::High:
      ok = message(sl::kPpsmcMsgSetEnabledLevels, 0) && message(sl::kPpsmcMsgSetForcedLevels, 1);
      break;
    case CyForcedLevel::Low:
      ok = message(sl::kPpsmcMsgSetForcedLevels, 0) && message(sl::kPpsmcMsgSetEnabledLevels, 1);
      break;
    case CyForcedLevel::Auto:
      ok = message(sl::kPpsmcMsgSetForcedLevels, 0) && message(sl::kPpsmcMsgSetEnabledLevels, 0);
      break;
  }
  return ok ? NiDpmStatus::Ok : NiDpmStatus::SmcFailed;
}

NiDpmStatus AmdEvergreenCaymanDpm::display_changed(uint32_t active_crtc_mask) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return NiDpmStatus::NotEnabled;
  const uint32_t crtcs = hw_.chip.crtc_count();
  const uint32_t mask = active_crtc_mask & ((1u << crtcs) - 1);
  const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
  uint32_t gap = read(eg::kCgDisplayGapCntl);
  gap = place(eg::kCgDisplayGapCntl_Disp1Gap, gap, count > 0 ? kGapVblankOrWm : kGapIgnore);
  gap = place(eg::kCgDisplayGapCntl_Disp2Gap, gap, count > 1 ? kGapVblankOrWm : kGapIgnore);
  write(eg::kCgDisplayGapCntl, gap);
  const uint32_t slow = read(eg::kDccgDispSlowSelectReg);
  const uint32_t pipe = eg::kDccgDispSlowSelectReg_DccgDisp1SlowSelect.take(slow);
  if (count > 0 && (mask & (1u << pipe)) == 0) {
    const uint32_t first = static_cast<uint32_t>(__builtin_ctz(mask));   // mask is not 0 here
    write(eg::kDccgDispSlowSelectReg, place(eg::kDccgDispSlowSelectReg_DccgDisp1SlowSelect, slow, first));
  }
  if (!message(count > 0 ? sl::kPpsmcMsgHasDisplay : sl::kPpsmcMsgNoDisplay)) [[unlikely]] return NiDpmStatus::SmcFailed;
  return NiDpmStatus::Ok;
}

NiSmcStateTable AmdEvergreenCaymanDpm::table() const {
  kernel::ScopedMutex guard(lock_);
  return table_;
}
NiMcRegisterTable AmdEvergreenCaymanDpm::mc_table() const {
  kernel::ScopedMutex guard(lock_);
  return mc_;
}
NiMcStatus AmdEvergreenCaymanDpm::mc_status() const {
  kernel::ScopedMutex guard(lock_);
  return mc_status_;
}
bool AmdEvergreenCaymanDpm::dynamic_ac_timing() const {
  kernel::ScopedMutex guard(lock_);
  return dynamic_ac_timing_;
}
bool AmdEvergreenCaymanDpm::power_containment() const {
  kernel::ScopedMutex guard(lock_);
  return power_containment_;
}
bool AmdEvergreenCaymanDpm::cac() const {
  kernel::ScopedMutex guard(lock_);
  return cac_;
}
bool AmdEvergreenCaymanDpm::sq_ramping() const {
  kernel::ScopedMutex guard(lock_);
  return sq_ramping_;
}
bool AmdEvergreenCaymanDpm::power_containment_active() const {
  kernel::ScopedMutex guard(lock_);
  return pc_active_;
}
bool AmdEvergreenCaymanDpm::cac_active() const {
  kernel::ScopedMutex guard(lock_);
  return cac_active_;
}
uint32_t AmdEvergreenCaymanDpm::scaling_factor() const {
  kernel::ScopedMutex guard(lock_);
  return scaling_factor_;
}
NiState AmdEvergreenCaymanDpm::current() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}

}  // namespace hardware::amd_evergreen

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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace msg = smc::msg;
namespace pplib = amd_atom::pplib;
namespace hl = smc::si::SISLANDS_SMC_HW_PERFORMANCE_LEVEL;
namespace sv = smc::si::SISLANDS_SMC_SCLK_VALUE;
namespace mk = smc::si::SISLANDS_SMC_MCLK_VALUE;
namespace vv = smc::si::SISLANDS_SMC_VOLTAGE_VALUE;
namespace sw = smc::si::SISLANDS_SMC_SWSTATE;
namespace st = smc::si::SISLANDS_SMC_STATETABLE;
namespace ar = smc::si::SMC_SIslands_MCArbDramTimingRegisterSet;
namespace sp = smc::si::SMC_SISLANDS_SPLL_DIV_TABLE;

static_assert(hl::kSize == kSiLevelBytes);
static_assert(smc::si::SISLANDS_SMC_SWSTATE_SINGLE::kSize == kSiSingleStateBytes);
static_assert(smc::si::SISLANDS_SMC_SWSTATE_SINGLE::kLevel == kSiSwStateHeaderBytes);
static_assert(st::kDriverState == kSiDriverStateOffset);
static_assert(st::kInitialState + kSiSingleStateBytes == st::kACPIState && st::kACPIState + kSiSingleStateBytes == st::kULVState &&
              st::kULVState + kSiSingleStateBytes == st::kDriverState);
static_assert(st::kLowSMIOElements == kSiMaxVoltageSteps);
static_assert(ar::kSize == kSiArbSetBytes && smc::si::SMC_SIslands_MCArbDramTimingRegisters::kSize == kSiArbTableBytes);
static_assert(smc::si::SMC_SIslands_MCArbDramTimingRegisters::kData == 4);
static_assert(sp::kSize == kSiSpllTableBytes && sp::kFreqElements == kSpllTableEntries);
static_assert(smc::si::PP_SIslands_Dpm2PerfLevel::kSize == 16 && hl::kDpm2 + 16 == hl::kSize);
static_assert(msg::kPPSMC_SWSTATE_FLAG_DC == kSiSwStateFlagDc && msg::kPPSMC_SWSTATE_FLAG_UVD == kSiSwStateFlagUvd &&
              msg::kPPSMC_SWSTATE_FLAG_PCIE_X1 == kSiSwStateFlagPcieX1);
static_assert(msg::kPPSMC_STATEFLAG_DEEPSLEEP_BYPASS == kSiStateFlagDeepSleepBypass &&
              msg::kPPSMC_STATEFLAG_DEEPSLEEP_THROTTLE == kSiStateFlagDeepSleepThrottle);
static_assert(kSiStateTableBytes == 3012);

// The voltage mask slots of SISLANDS_SMC_VOLTAGEMASKTABLE.
constexpr uint32_t kMaskVddc = 0, kMaskMvdd = 1, kMaskVddci = 2, kMaskPhase = 3;

void put_be16(ByteView out, uint32_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value >> 8);
  out[at + 1] = static_cast<uint8_t>(value);
}
void put_be32(ByteView out, uint32_t at, uint32_t value) {
  put_be16(out, at, value >> 16);
  put_be16(out, at + 2, value);
}

constexpr bool fits(uint64_t value, driver::RegisterField field) { return value <= (field.mask() >> field.shift); }
constexpr uint32_t replace(uint32_t reg, driver::RegisterField field, uint32_t value) { return (reg & ~field.mask()) | field.place(value); }

ArrayView<const CiClockVoltage> entries(const CiDependencyTable& table) {
  return ArrayView<const CiClockVoltage>(table.entries).at_most(table.count);
}

uint32_t max_clock(const CiDependencyTable& table) {
  uint32_t clock = 0;
  for (const CiClockVoltage& e : entries(table)) clock = e.clock_10khz > clock ? e.clock_10khz : clock;
  return clock;
}

// btc_find_voltage: the first entry at or above `mv`, the last when none is. False for an empty table.
bool find_voltage(const SiVoltageTable& table, uint32_t mv, uint16_t* out) {
  const ArrayView<const SiVoltageEntry> list = ArrayView<const SiVoltageEntry>(table.entries).at_most(table.count);
  if (list.size() == 0) [[unlikely]] return false;
  for (const SiVoltageEntry& e : list) {
    if (mv <= e.value_mv) {
      *out = e.value_mv;
      return true;
    }
  }
  *out = list[list.size() - 1].value_mv;
  return true;
}

SpllWords initial_spll(const CiClockRegisters& r) {
  SpllWords w;
  w.func_cntl = r.spll_func_cntl;
  w.func_cntl_2 = r.spll_func_cntl_2;
  w.func_cntl_3 = r.spll_func_cntl_3;
  w.func_cntl_4 = r.spll_func_cntl_4;
  w.spread = r.spll_spread;
  w.spread_2 = r.spll_spread_2;
  return w;
}

SiMclkWords initial_mclk(const CiClockRegisters& r) {
  SiMclkWords w;
  w.mpll_func_cntl = r.mpll_func_cntl;
  w.mpll_func_cntl_1 = r.mpll_func_cntl_1;
  w.mpll_func_cntl_2 = r.mpll_func_cntl_2;
  w.mpll_ad_func_cntl = r.mpll_ad_func_cntl;
  w.mpll_dq_func_cntl = r.mpll_dq_func_cntl;
  w.mclk_pwrmgt_cntl = r.mclk_pwrmgt_cntl;
  w.dll_cntl = r.dll_cntl;
  w.mpll_ss1 = r.mpll_ss1;
  w.mpll_ss2 = r.mpll_ss2;
  return w;
}

SiDpmStatus from_level_status(DpmLevelStatus s) {
  switch (s) {
    case DpmLevelStatus::Ok: return SiDpmStatus::Ok;
    case DpmLevelStatus::BadClock: return SiDpmStatus::NoDivider;   // a post divider of 0 from the video BIOS (the clocks are checked first)
    case DpmLevelStatus::DoesNotFit: return SiDpmStatus::DoesNotFit;
    case DpmLevelStatus::BadSpread: return SiDpmStatus::BadSpread;
  }
  return SiDpmStatus::DoesNotFit;
}

bool gfx6(Chip chip) { return chip_info(chip).generation == Generation::Gfx6; }

// The leakage table's VDDC of entry i: usVddc, or usVddc1 in the "new CAC voltage" format (the reference reads the first field of a union).
uint16_t cac_vddc(const CiPowerPlay& pp, uint32_t i) { return pp.cac_three_voltages ? pp.cac[i].vddc1 : pp.cac[i].vddc; }

void put_voltage(ByteView level, uint32_t at, const SiSmcVoltage& v) {
  put_be16(level, at + vv::kValue, v.value);
  level[at + vv::kIndex] = v.index;
  level[at + vv::kPhase_settings] = v.phase_settings;
}

// The DPM2 / SQ values of the initial and ACPI states (1.9): containment 0, SQ ramping off.
void quiet_level_values(SiSmcLevel* level) {
  level->dpm2 = SiDpm2Level();
  level->sq_throttle = kSiSqThrottleOff;
  level->sq_throttle_2 = kSiSqThrottle2Off;
}

}  // namespace

const char* si_dpm_status_name(SiDpmStatus status) {
  switch (status) {
    case SiDpmStatus::Ok: return "ok";
    case SiDpmStatus::NotGfx6: return "not a GFX6 discrete chip";
    case SiDpmStatus::BadState: return "bad state";
    case SiDpmStatus::BadVoltage: return "voltage not in the voltage table";
    case SiDpmStatus::NoLevels: return "no VDDC-on-engine-clock table";
    case SiDpmStatus::BadClock: return "bad clock";
    case SiDpmStatus::NoDivider: return "no dividers from the video BIOS";
    case SiDpmStatus::DoesNotFit: return "value does not fit its field";
    case SiDpmStatus::BadSpread: return "unusable spread-spectrum entry";
    case SiDpmStatus::NoArbiterTiming: return "no arbiter timing";
    case SiDpmStatus::BadBuffer: return "bad buffer";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Inputs

void si_trim_voltage_table(SiVoltageTable* table, uint32_t steps) {
  if (table->count <= steps) return;
  const uint32_t diff = table->count - steps;
  for (uint32_t i = 0; i < steps; ++i) table->entries[i] = table->entries[i + diff];
  for (uint32_t i = steps; i < table->count && i < kSiMaxVoltageSteps; ++i) table->entries[i] = SiVoltageEntry();
  table->count = steps;
}

SiVoltageTable si_svi2_voltage_table(const CiDependencyTable& dependency) {
  SiVoltageTable t;
  const ArrayView<const CiClockVoltage> list = entries(dependency);
  // A dependency table holds at most kCiDependencyEntries (16), below the 32 SMIO slots: nothing to trim.
  static_assert(kCiDependencyEntries <= kSiMaxVoltageSteps);
  for (const CiClockVoltage& e : list) t.entries[t.count++] = SiVoltageEntry{e.voltage_mv, 0};
  return t;
}

uint16_t si_vce_voltage(ArrayView<const SiVceLimit> limits, uint32_t evclk, uint32_t ecclk, const LeakageList& leakage) {
  if ((evclk == 0 && ecclk == 0) || limits.size() == 0) return 0;
  uint16_t voltage = limits[limits.size() - 1].voltage_mv;
  for (const SiVceLimit& l : limits) {
    if (evclk <= l.evclk_10khz && ecclk <= l.ecclk_10khz) {
      voltage = l.voltage_mv;
      break;
    }
  }
  return si_vce_min_vddc(voltage, leakage);
}

void si_clock_voltage_limits(const SiPowerState& performance, const CiPowerPlay& pp, SiClockVoltageLimits* ac, SiClockVoltageLimits* dc) {
  *ac = SiClockVoltageLimits();
  if (performance.level_count != 0 && performance.level_count <= kSiMaxPerformanceLevels) {
    const SiPowerLevel& top = performance.levels[performance.level_count - 1];
    *ac = SiClockVoltageLimits{top.sclk_10khz, top.mclk_10khz, top.vddc_mv, top.vddci_mv};
  }
  *dc = SiClockVoltageLimits{pp.dc_max_sclk_10khz, pp.dc_max_mclk_10khz, pp.dc_max_vddc, pp.dc_max_vddci};
  if (dc->sclk_10khz == 0 || dc->mclk_10khz == 0) *dc = *ac;
}

void si_resolve_phase_shedding(SiDpmFacts* facts) {
  if (!facts->options.phase_shed_control) return;
  const uint32_t bits = static_cast<uint32_t>(__builtin_popcount(facts->phase.mask_low));
  // 2^bits must be representable: a LUT has at most 32 entries, so more than 5 bits can never match.
  const bool valid = bits != 0 && bits <= 5 && facts->phase.count == (1u << bits) && facts->powerplay.phase_count == (1u << bits) - 1;
  if (!valid) facts->options.phase_shed_control = false;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.3

void si_apply_voltage_dependency(ArrayView<const CiClockVoltage> table, uint32_t clock, uint16_t max_mv, uint16_t* voltage) {
  if (table.size() == 0) return;
  for (const CiClockVoltage& e : table) {
    if (clock <= e.clock_10khz) {
      if (*voltage < e.voltage_mv) *voltage = e.voltage_mv < max_mv ? e.voltage_mv : max_mv;
      return;
    }
  }
  // Past the last entry the table cannot vouch for the clock: the limit (btc_apply_voltage_dependency_rules).
  *voltage = *voltage > max_mv ? *voltage : max_mv;
}

void si_adjust_clock_combination(const SiClockVoltageLimits& limits, SiPowerLevel* pl) {
  if (pl->mclk_10khz == 0 || pl->sclk_10khz == 0 || pl->mclk_10khz == pl->sclk_10khz) return;
  if (pl->mclk_10khz > pl->sclk_10khz) {
    const uint64_t ratio = (uint64_t{pl->mclk_10khz} + pl->sclk_10khz - 1) / pl->sclk_10khz;
    if (ratio > kSiMclkSclkRatio) {
      const uint32_t wanted = static_cast<uint32_t>((uint64_t{pl->mclk_10khz} + kSiMclkSclkRatio - 1) / kSiMclkSclkRatio);
      pl->sclk_10khz = wanted < limits.sclk_10khz ? wanted : limits.sclk_10khz;
    }
  } else if (pl->sclk_10khz - pl->mclk_10khz > kSiSclkMclkDelta) {
    const uint32_t wanted = pl->sclk_10khz - kSiSclkMclkDelta;
    pl->mclk_10khz = wanted < limits.mclk_10khz ? wanted : limits.mclk_10khz;
  }
}

void si_apply_voltage_delta(const SiVoltageTable& vddc_table, const SiVoltageTable& vddci_table, uint16_t max_vddc, uint16_t max_vddci,
                            uint16_t* vddc, uint16_t* vddci) {
  if (*vddc == 0 || *vddci == 0) return;
  uint16_t found = 0;
  if (*vddc > *vddci) {
    if (*vddc - *vddci > kSiVddcVddciDelta && find_voltage(vddci_table, *vddc - kSiVddcVddciDelta, &found)) {
      *vddci = found < max_vddci ? found : max_vddci;
    }
  } else if (*vddci - *vddc > kSiVddcVddciDelta && find_voltage(vddc_table, *vddci - kSiVddcVddciDelta, &found)) {
    *vddc = found < max_vddc ? found : max_vddc;
  }
}

SiDpmStatus si_adjust_state(const SiPowerState& requested, const SiDpmFacts& f, const SiAdjustInputs& in, SiPowerState* out) {
  if (!gfx6(f.chip)) [[unlikely]] return SiDpmStatus::NotGfx6;
  if (requested.level_count == 0 || requested.level_count > kSiMaxPerformanceLevels) [[unlikely]] return SiDpmStatus::BadState;
  SiPowerState s = requested;
  const uint32_t n = s.level_count;
  ArrayView<SiPowerLevel> levels = ArrayView<SiPowerLevel>(s.levels).first(n);
  // Items 1 and 2: the board caps and the switching rules (section 16).
  const DpmBoardCaps caps = dpm_board_caps(f.chip, f.device_id, f.revision, f.rules);
  const DpmSwitching switching = dpm_switching(f.chip, in.display, s.has_video());
  const SiClockVoltageLimits& limits = in.ac_power ? f.ac : f.dc;
  // Item 3: VDDC non-increasing from the top down; the battery clamps; the dependency tables' clocks and the board caps.
  for (uint32_t i = n - 1; i-- > 0;) {
    levels[i].vddc_mv = levels[i].vddc_mv > levels[i + 1].vddc_mv ? levels[i + 1].vddc_mv : levels[i].vddc_mv;
  }
  if (!in.ac_power) {
    for (SiPowerLevel& l : levels) {
      l.mclk_10khz = l.mclk_10khz > limits.mclk_10khz ? limits.mclk_10khz : l.mclk_10khz;
      l.sclk_10khz = l.sclk_10khz > limits.sclk_10khz ? limits.sclk_10khz : l.sclk_10khz;
      l.vddc_mv = l.vddc_mv > limits.vddc_mv ? limits.vddc_mv : l.vddc_mv;
      l.vddci_mv = l.vddci_mv > limits.vddci_mv ? limits.vddci_mv : l.vddci_mv;
    }
  }
  const CiPowerPlay& pp = f.powerplay;
  const uint32_t max_sclk_vddc = max_clock(pp.vddc_on_sclk);
  const uint32_t max_mclk_vddci = max_clock(pp.vddci_on_mclk);
  const uint32_t max_mclk_vddc = max_clock(pp.vddc_on_mclk);
  auto cap = [](uint32_t value, uint32_t limit) { return limit != 0 && value > limit ? limit : value; };
  for (SiPowerLevel& l : levels) {
    l.sclk_10khz = cap(l.sclk_10khz, max_sclk_vddc);
    l.mclk_10khz = cap(cap(l.mclk_10khz, max_mclk_vddci), max_mclk_vddc);
    l.mclk_10khz = cap(l.mclk_10khz, caps.max_mclk_10khz);
    l.sclk_10khz = cap(l.sclk_10khz, caps.max_sclk_10khz);
  }
  // Item 4: level 0.
  const SiPowerLevel& top = levels[n - 1];
  uint32_t mclk = switching.mclk ? levels[0].mclk_10khz : top.mclk_10khz;
  const uint16_t vddci = switching.mclk ? levels[0].vddci_mv : top.vddci_mv;
  uint32_t sclk = switching.sclk ? levels[0].sclk_10khz : top.sclk_10khz;
  const uint16_t vddc = switching.sclk ? levels[0].vddc_mv : top.vddc_mv;
  if (s.vce_active) {
    sclk = sclk < s.vce_sclk_10khz ? s.vce_sclk_10khz : sclk;
    mclk = mclk < s.vce_mclk_10khz ? s.vce_mclk_10khz : mclk;
  }
  levels[0].sclk_10khz = sclk;
  levels[0].mclk_10khz = mclk;
  levels[0].vddc_mv = vddc;
  levels[0].vddci_mv = vddci;
  // Item 5: switching off sets every level to the highest clock and the level-0 voltage; otherwise non-decreasing upwards.
  if (!switching.sclk) {
    uint32_t highest = 0;
    for (const SiPowerLevel& l : levels) highest = l.sclk_10khz > highest ? l.sclk_10khz : highest;
    for (SiPowerLevel& l : levels) {
      l.sclk_10khz = highest;
      l.vddc_mv = vddc;
    }
  } else {
    for (uint32_t i = 1; i < n; ++i) {
      levels[i].sclk_10khz = levels[i].sclk_10khz < levels[i - 1].sclk_10khz ? levels[i - 1].sclk_10khz : levels[i].sclk_10khz;
      levels[i].vddc_mv = levels[i].vddc_mv < levels[i - 1].vddc_mv ? levels[i - 1].vddc_mv : levels[i].vddc_mv;
    }
  }
  if (!switching.mclk) {
    uint32_t highest = 0;
    for (const SiPowerLevel& l : levels) highest = l.mclk_10khz > highest ? l.mclk_10khz : highest;
    for (SiPowerLevel& l : levels) {
      l.mclk_10khz = highest;
      l.vddci_mv = vddci;
    }
  } else {
    for (uint32_t i = 1; i < n; ++i) {
      levels[i].mclk_10khz = levels[i].mclk_10khz < levels[i - 1].mclk_10khz ? levels[i - 1].mclk_10khz : levels[i].mclk_10khz;
      levels[i].vddci_mv = levels[i].vddci_mv < levels[i - 1].vddci_mv ? levels[i - 1].vddci_mv : levels[i].vddci_mv;
    }
  }
  // Item 6: the clock combinations, then the voltages the VCE state and the dependency tables need, capped at the limits.
  for (SiPowerLevel& l : levels) si_adjust_clock_combination(limits, &l);
  const ArrayView<const CiClockVoltage> dispclk(kSiDispclkDependency);
  for (SiPowerLevel& l : levels) {
    l.vddc_mv = l.vddc_mv < in.vce_min_vddc_mv ? in.vce_min_vddc_mv : l.vddc_mv;
    si_apply_voltage_dependency(entries(pp.vddc_on_sclk), l.sclk_10khz, limits.vddc_mv, &l.vddc_mv);
    si_apply_voltage_dependency(entries(pp.vddci_on_mclk), l.mclk_10khz, limits.vddci_mv, &l.vddci_mv);
    si_apply_voltage_dependency(entries(pp.vddc_on_mclk), l.mclk_10khz, limits.vddc_mv, &l.vddc_mv);
    si_apply_voltage_dependency(dispclk, in.current_dispclk_10khz, limits.vddc_mv, &l.vddc_mv);
  }
  // Item 7: the VDDC / VDDCI delta, then DC compatibility.
  bool dc = true;
  for (SiPowerLevel& l : levels) {
    si_apply_voltage_delta(f.vddc, f.vddci, limits.vddc_mv, limits.vddci_mv, &l.vddc_mv, &l.vddci_mv);
    dc = dc && l.vddc_mv <= f.dc.vddc_mv;
  }
  s.dc_compatible = dc;
  *out = s;
  return SiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Encoding

SiDpmStatus si_encode_level(const SiSmcLevel& l, ByteView out) {
  if (out.size() != kSiLevelBytes) [[unlikely]] return SiDpmStatus::BadBuffer;
  out.fill(0);
  out[hl::kACIndex] = l.ac_index;
  out[hl::kDisplayWatermark] = l.display_watermark;
  out[hl::kGen2PCIE] = l.gen2pcie;
  out[hl::kStrobeMode] = l.strobe_mode;
  out[hl::kMcFlags] = l.mc_flags;
  put_be32(out, hl::kAT, l.at);
  put_be32(out, hl::kBSP, l.bsp);
  const uint32_t s = hl::kSclk;
  put_be32(out, s + sv::kVCG_SPLL_FUNC_CNTL, l.sclk.func_cntl);
  put_be32(out, s + sv::kVCG_SPLL_FUNC_CNTL_2, l.sclk.func_cntl_2);
  put_be32(out, s + sv::kVCG_SPLL_FUNC_CNTL_3, l.sclk.func_cntl_3);
  put_be32(out, s + sv::kVCG_SPLL_FUNC_CNTL_4, l.sclk.func_cntl_4);
  put_be32(out, s + sv::kVCG_SPLL_SPREAD_SPECTRUM, l.sclk.spread);
  put_be32(out, s + sv::kVCG_SPLL_SPREAD_SPECTRUM_2, l.sclk.spread_2);
  put_be32(out, s + sv::kSclk_value, l.sclk_value);
  const uint32_t m = hl::kMclk;
  put_be32(out, m + mk::kVMPLL_FUNC_CNTL, l.mclk.mpll_func_cntl);
  put_be32(out, m + mk::kVMPLL_FUNC_CNTL_1, l.mclk.mpll_func_cntl_1);
  put_be32(out, m + mk::kVMPLL_FUNC_CNTL_2, l.mclk.mpll_func_cntl_2);
  put_be32(out, m + mk::kVMPLL_AD_FUNC_CNTL, l.mclk.mpll_ad_func_cntl);
  put_be32(out, m + mk::kVMPLL_DQ_FUNC_CNTL, l.mclk.mpll_dq_func_cntl);
  put_be32(out, m + mk::kVMCLK_PWRMGT_CNTL, l.mclk.mclk_pwrmgt_cntl);
  put_be32(out, m + mk::kVDLL_CNTL, l.mclk.dll_cntl);
  put_be32(out, m + mk::kVMPLL_SS, l.mclk.mpll_ss1);
  put_be32(out, m + mk::kVMPLL_SS2, l.mclk.mpll_ss2);
  put_be32(out, m + mk::kMclk_value, l.mclk_value);
  put_voltage(out, hl::kVddc, l.vddc);
  put_voltage(out, hl::kMvdd, l.mvdd);
  put_voltage(out, hl::kVddci, l.vddci);
  put_voltage(out, hl::kStd_vddc, l.std_vddc);
  out[hl::kStateFlags] = l.state_flags;
  out[hl::kArbRefreshState] = l.arb_refresh_state;
  put_be32(out, hl::kSQPowerThrottle, l.sq_throttle);
  put_be32(out, hl::kSQPowerThrottle_2, l.sq_throttle_2);
  put_be32(out, hl::kMaxPoweredUpCU, l.max_powered_up_cu);
  if (si_encode_dpm2_level(l.dpm2, out.subview(hl::kDpm2, smc::si::PP_SIslands_Dpm2PerfLevel::kSize)) != SiPowerTuneStatus::Ok) [[unlikely]] {
    return SiDpmStatus::BadBuffer;
  }
  return SiDpmStatus::Ok;
}

uint32_t si_state_bytes(uint32_t levels) { return kSiSwStateHeaderBytes + levels * kSiLevelBytes; }

SiDpmStatus si_encode_state(const SiSmcState& state, ByteView out) {
  if (state.level_count == 0 || state.level_count > kSiMaxPerformanceLevels) [[unlikely]] return SiDpmStatus::BadState;
  if (out.size() != si_state_bytes(state.level_count)) [[unlikely]] return SiDpmStatus::BadBuffer;
  out.fill(0);
  out[sw::kFlags] = state.flags;
  out[sw::kLevelCount] = state.level_count;
  for (uint32_t i = 0; i < state.level_count; ++i) {
    if (const SiDpmStatus e = si_encode_level(state.levels[i], out.subview(kSiSwStateHeaderBytes + i * kSiLevelBytes, kSiLevelBytes));
        e != SiDpmStatus::Ok) [[unlikely]] {
      return e;
    }
  }
  return SiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.4

bool si_voltage_value(const SiVoltageTable& table, uint16_t mv, SiSmcVoltage* out) {
  const ArrayView<const SiVoltageEntry> list = ArrayView<const SiVoltageEntry>(table.entries).at_most(table.count);
  for (uint32_t i = 0; i < list.size(); ++i) {
    if (mv <= list[i].value_mv) {
      out->index = static_cast<uint8_t>(i);
      out->value = list[i].value_mv;
      return true;
    }
  }
  return false;
}

SiDpmStatus si_std_vddc(const CiPowerPlay& pp, const SiSmcVoltage& vddc, uint16_t* std_mv) {
  *std_mv = vddc.value;
  const uint32_t leakage = pp.cac_count < kCiDependencyEntries ? pp.cac_count : kCiDependencyEntries;
  if (leakage == 0) return SiDpmStatus::Ok;
  if ((pp.platform_caps & pplib::ATOM_PP_PLATFORM_CAP_NEW_CAC_VOLTAGE) == 0) {
    if (vddc.index < leakage) *std_mv = cac_vddc(pp, vddc.index);
    return SiDpmStatus::Ok;
  }
  const ArrayView<const CiClockVoltage> sclk = entries(pp.vddc_on_sclk);
  if (sclk.size() == 0) [[unlikely]] return SiDpmStatus::NoLevels;
  // The exact VDDC first, then the first entry at or above it; the leakage table's last entry when it is shorter.
  uint32_t found = UINT32_MAX;
  for (uint32_t i = 0; i < sclk.size() && found == UINT32_MAX; ++i) found = vddc.value == sclk[i].voltage_mv ? i : found;
  for (uint32_t i = 0; i < sclk.size() && found == UINT32_MAX; ++i) found = vddc.value <= sclk[i].voltage_mv ? i : found;
  if (found == UINT32_MAX) return SiDpmStatus::Ok;
  *std_mv = cac_vddc(pp, found < leakage ? found : leakage - 1);
  return SiDpmStatus::Ok;
}

uint8_t si_phase_shedding_index(const CiPowerPlay& pp, uint16_t mv, uint32_t sclk, uint32_t mclk) {
  const uint32_t count = pp.phase_count < kCiDependencyEntries ? pp.phase_count : kCiDependencyEntries;
  for (uint32_t i = 0; i < count; ++i) {
    const CiPhaseShedding& p = pp.phase[i];
    if (mv <= p.voltage_mv && sclk <= p.sclk_10khz && mclk <= p.mclk_10khz) return static_cast<uint8_t>(i);
  }
  return static_cast<uint8_t>(count);
}

void si_mvdd_value(const SiDpmFacts& f, uint32_t mclk, SiSmcVoltage* out) {
  if (!f.options.mvdd_control || f.mvdd.count == 0 || f.mvdd.count > kSiMaxVoltageSteps) return;
  out->index = static_cast<uint8_t>(mclk <= kSiMvddSplitFrequency ? 0 : f.mvdd.count - 1);
  out->value = f.mvdd.entries[out->index].value_mv;
}

SiDpmStatus si_sclk_value(const SiDpmFacts& f, uint32_t sclk, IAmdSiCiPmBios& bios, SclkParams* out) {
  if (f.spll_reference_10khz == 0) [[unlikely]] return SiDpmStatus::BadClock;
  CiEngineDividers d;
  if (!bios.engine_dividers(sclk, &d)) [[unlikely]] return SiDpmStatus::NoDivider;
  EngineSpread spread;
  const EngineSpread* use = nullptr;
  if (f.options.sclk_spread) {
    const uint64_t vco = uint64_t{sclk} * d.pll_post_div;
    CiSpread ss;
    if (vco <= 0xFFFFFFFFu && bios.engine_spread(static_cast<uint32_t>(vco), &ss)) {
      spread = EngineSpread{ss.rate, ss.percentage};
      use = &spread;
    }
  }
  return from_level_status(sclk_params(sclk, f.spll_reference_10khz, d.ref_div, d.pll_post_div, initial_spll(f.clocks), use, out));
}

SiDpmStatus si_mclk_value(const SiDpmFacts& f, uint32_t mclk, bool strobe, bool dll_on, IAmdSiCiPmBios& bios, SiMclkWords* out) {
  if (mclk == 0) [[unlikely]] return SiDpmStatus::BadClock;
  CiMemoryPll p;
  if (!bios.memory_pll(mclk, strobe, &p)) [[unlikely]] return SiDpmStatus::NoDivider;
  if (!fits(p.bwcntl, g6::kMpllFuncCntl_Bwctrl) || !fits(p.clkf, g6::kMpllFuncCntl1_Clkf) || !fits(p.clkfrac, g6::kMpllFuncCntl1_Clkfrac) ||
      !fits(p.vco_mode, g6::kMpllFuncCntl1_VcoMode) || !fits(p.post_div, g6::kMpllAdFuncCntl_YclkPostDiv) || p.yclk_sel > 1 ||
      !fits(p.dll_speed, g6::kMclkPwrmgtCntl_DllSpeed)) [[unlikely]] {
    return SiDpmStatus::DoesNotFit;
  }
  SiMclkWords w = initial_mclk(f.clocks);
  w.mpll_func_cntl = replace(w.mpll_func_cntl, g6::kMpllFuncCntl_Bwctrl, p.bwcntl);
  w.mpll_func_cntl_1 = replace(w.mpll_func_cntl_1, g6::kMpllFuncCntl1_Clkf, p.clkf);
  w.mpll_func_cntl_1 = replace(w.mpll_func_cntl_1, g6::kMpllFuncCntl1_Clkfrac, p.clkfrac);
  w.mpll_func_cntl_1 = replace(w.mpll_func_cntl_1, g6::kMpllFuncCntl1_VcoMode, p.vco_mode);
  w.mpll_ad_func_cntl = replace(w.mpll_ad_func_cntl, g6::kMpllAdFuncCntl_YclkPostDiv, p.post_div);
  if (f.memory == DpmMemoryType::Gddr5) {
    w.mpll_dq_func_cntl = replace(w.mpll_dq_func_cntl, g6::kMpllDqFuncCntl_YclkSelMask, p.yclk_sel);
    w.mpll_dq_func_cntl = replace(w.mpll_dq_func_cntl, g6::kMpllAdFuncCntl_YclkPostDiv, p.post_div);   // the same 2:0 field
  }
  if (f.options.mclk_spread) {
    const uint64_t reference = f.mpll_reference_10khz;
    if (reference == 0) [[unlikely]] return SiDpmStatus::BadClock;
    const uint64_t nominal = uint64_t{mclk} * (f.memory == DpmMemoryType::Gddr5 ? 4 : 2);
    CiSpread ss;
    if (nominal <= 0xFFFFFFFFu && bios.memory_spread(static_cast<uint32_t>(nominal), &ss)) {
      if (ss.rate == 0) [[unlikely]] return SiDpmStatus::BadSpread;
      const uint64_t clks = reference * 5 / ss.rate;
      if (clks == 0) [[unlikely]] return SiDpmStatus::BadSpread;
      const uint64_t ratio = nominal / reference;
      // percentage and rate are 16-bit table values, so 131 * p * r / 100 stays below 2^33; the products with ratio^2 are checked.
      uint64_t product = 131 * uint64_t{ss.percentage} * ss.rate / 100;
      if (__builtin_mul_overflow(product, ratio, &product) || __builtin_mul_overflow(product, ratio, &product)) [[unlikely]] {
        return SiDpmStatus::DoesNotFit;
      }
      const uint64_t clkv = product / nominal;
      if (!fits(clkv, g6::kMpllSs1_Clkv) || !fits(clks, g6::kMpllSs2_Clks)) [[unlikely]] return SiDpmStatus::DoesNotFit;
      w.mpll_ss1 = replace(w.mpll_ss1, g6::kMpllSs1_Clkv, static_cast<uint32_t>(clkv));
      w.mpll_ss2 = replace(w.mpll_ss2, g6::kMpllSs2_Clks, static_cast<uint32_t>(clks));
    }
  }
  w.mclk_pwrmgt_cntl = replace(w.mclk_pwrmgt_cntl, g6::kMclkPwrmgtCntl_DllSpeed, p.dll_speed);
  constexpr uint32_t pdnb = g6::kMclkPwrmgtCntl_Mrdck0Pdnb.mask() | g6::kMclkPwrmgtCntl_Mrdck1Pdnb.mask();
  w.mclk_pwrmgt_cntl = dll_on ? (w.mclk_pwrmgt_cntl | pdnb) : (w.mclk_pwrmgt_cntl & ~pdnb);
  *out = w;
  return SiDpmStatus::Ok;
}

SiDpmStatus si_convert_level(const SiDpmFacts& f, const SiLevelContext& ctx, const SiPowerLevel& pl, IAmdSiCiPmBios& bios, SiSmcLevel* out) {
  SiSmcLevel l;
  l.gen2pcie = f.options.forced_pcie_gen != kSiNoForcedPcieGen ? f.options.forced_pcie_gen : pl.pcie_gen;
  SclkParams sclk;
  if (const SiDpmStatus e = si_sclk_value(f, pl.sclk_10khz, bios, &sclk); e != SiDpmStatus::Ok) [[unlikely]] return e;
  l.sclk = sclk.words;
  l.sclk_value = pl.sclk_10khz;
  McFlagInputs mc;
  mc.memory = f.memory;
  mc.mclk_10khz = pl.mclk_10khz;
  mc.stutter_threshold = f.stutter_threshold;
  mc.uvd_active = ctx.uvd_active;
  mc.dpg_pipe_stutter_control = ctx.dpg_pipe_stutter_control;
  mc.active_crtcs = ctx.active_crtcs;
  l.mc_flags = dpm_mc_flags(mc);
  l.strobe_mode = dpm_strobe_mode(f.memory, pl.mclk_10khz);
  const bool strobe = (l.strobe_mode & kStrobeModeFlag) != 0;
  const bool dll_on = dpm_dll_on(f.memory, pl.mclk_10khz, f.mc_seq_misc5, f.mc_seq_misc6, f.mc_seq_misc7);
  if (const SiDpmStatus e = si_mclk_value(f, pl.mclk_10khz, strobe, dll_on, bios, &l.mclk); e != SiDpmStatus::Ok) [[unlikely]] return e;
  l.mclk_value = pl.mclk_10khz;
  if (!si_voltage_value(f.vddc, pl.vddc_mv, &l.vddc)) [[unlikely]] return SiDpmStatus::BadVoltage;
  uint16_t std_mv = 0;
  if (const SiDpmStatus e = si_std_vddc(f.powerplay, l.vddc, &std_mv); e != SiDpmStatus::Ok) [[unlikely]] return e;
  l.std_vddc = SiSmcVoltage{std_mv, l.vddc.index, 0};
  if (f.options.vddci_control && !si_voltage_value(f.vddci, pl.vddci_mv, &l.vddci)) [[unlikely]] return SiDpmStatus::BadVoltage;
  if (f.options.phase_shed_control) {
    l.vddc.phase_settings = si_phase_shedding_index(f.powerplay, pl.vddc_mv, pl.sclk_10khz, pl.mclk_10khz);
  }
  l.max_powered_up_cu = f.max_cu;
  si_mvdd_value(f, pl.mclk_10khz, &l.mvdd);
  *out = l;
  return SiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.5

SiDpmStatus si_convert_state(const SiDpmFacts& f, const SiLevelContext& ctx, const SiPowerState& state, IAmdSiCiPmBios& bios, SiSmcState* out,
                             uint32_t* watermark_threshold) {
  if (!gfx6(f.chip)) [[unlikely]] return SiDpmStatus::NotGfx6;
  const uint32_t n = state.level_count;
  if (n == 0 || n > kSiMaxPerformanceLevels) [[unlikely]] return SiDpmStatus::BadState;
  SiSmcState s;
  // UVD runs when the state has both video clocks (eg_pi->uvd_enabled, which the stutter rule of every level reads).
  SiLevelContext level_ctx = ctx;
  level_ctx.uvd_active = state.vclk_10khz != 0 && state.dclk_10khz != 0;
  s.flags |= level_ctx.uvd_active && f.options.smu_uvd_handshake ? kSiSwStateFlagUvd : 0;
  s.flags |= state.dc_compatible ? kSiSwStateFlagDc : 0;
  uint32_t sclks[kSiMaxPerformanceLevels] = {};
  for (uint32_t i = 0; i < n; ++i) {
    if (const SiDpmStatus e = si_convert_level(f, level_ctx, state.levels[i], bios, &s.levels[i]); e != SiDpmStatus::Ok) [[unlikely]] return e;
    s.levels[i].ac_index = f.options.dynamic_ac_timing ? static_cast<uint8_t>(kSiMcSlotDriver + i) : 0;
    sclks[i] = state.levels[i].sclk_10khz;
  }
  s.level_count = static_cast<uint8_t>(n);
  // aT, bSP, the display watermarks, the arbiter sets and the level-0 deep-sleep flag (AmdSiDpmLevels).
  StateControlInputs control;
  control.sclk_10khz = ArrayView<const uint32_t>(sclks).first(n);
  control.bsp = f.bsp;
  control.pbsp = f.pbsp;
  control.dsp = f.dsp;
  control.psp = f.psp;
  control.power_containment = f.options.power_containment;
  LevelControl levels[kSiMaxPerformanceLevels];
  if (!dpm_state_control(control, ArrayView<LevelControl>(levels).first(n))) [[unlikely]] return SiDpmStatus::BadState;
  for (uint32_t i = 0; i < n; ++i) {
    SiSmcLevel& l = s.levels[i];
    l.at = levels[i].at;
    l.bsp = levels[i].bsp;
    l.display_watermark = levels[i].display_watermark;
    l.arb_refresh_state = levels[i].arb_refresh_state;
    // Deep sleep on level 0 only (sclk_deep_sleep_above_low is off): the fixed 1350 is not above the minimum, so it is a bypass.
    l.state_flags = f.options.sclk_deep_sleep ? levels[i].flags : 0;
  }
  *out = s;
  *watermark_threshold = dpm_watermark_threshold(state.levels[n - 1].sclk_10khz);
  return SiDpmStatus::Ok;
}

void si_level_clocks(const SiSmcState& state, ArrayView<SiLevelClocks> out) {
  for (uint32_t i = 0; i < state.level_count && i < kSiMaxPerformanceLevels && i < out.size(); ++i) {
    out[i] = SiLevelClocks{state.levels[i].sclk_value, state.levels[i].std_vddc.value};
  }
}

void si_apply_level_values(SiSmcState* state, ArrayView<const SiDpm2Level> dpm2, ArrayView<const SiSqThrottle> sq) {
  const uint32_t n = state->level_count;
  if (n > kSiMaxPerformanceLevels || dpm2.size() < n || sq.size() < n) [[unlikely]] return;
  for (uint32_t i = 0; i < n; ++i) {
    state->levels[i].dpm2 = dpm2[i];
    state->levels[i].sq_throttle = sq[i].throttle;
    state->levels[i].sq_throttle_2 = sq[i].throttle2;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.6, 1.7

SiDpmStatus si_arbiter_set(const SiDpmFacts& f, uint32_t sclk, uint32_t mclk, IAmdSiCiPmBios& bios, SiArbSet* out) {
  SiArbSet s;
  if (!dpm_refresh_rate(sclk, f.mc_arb_ramcfg, f.mc_seq_misc0, &s.refresh_rate)) [[unlikely]] return SiDpmStatus::NoArbiterTiming;
  CiArbTiming t;
  if (!bios.arbiter_timing(sclk, mclk, &t)) [[unlikely]] return SiDpmStatus::NoArbiterTiming;
  s.dram_timing = t.dram_timing;
  s.dram_timing2 = t.dram_timing2;
  s.burst_time = static_cast<uint8_t>(g6::kMcArbBurstTime_State0.take(t.burst_time));
  *out = s;
  return SiDpmStatus::Ok;
}

SiDpmStatus si_encode_arbiter_set(const SiArbSet& set, ByteView out) {
  if (out.size() != kSiArbSetBytes) [[unlikely]] return SiDpmStatus::BadBuffer;
  out.fill(0);
  put_be32(out, ar::kMc_arb_dram_timing, set.dram_timing);
  put_be32(out, ar::kMc_arb_dram_timing2, set.dram_timing2);
  out[ar::kMc_arb_rfsh_rate] = set.refresh_rate;
  out[ar::kMc_arb_burst_time] = set.burst_time;
  return SiDpmStatus::Ok;
}

SiDpmStatus si_build_spll_table(const SiDpmFacts& f, IAmdSiCiPmBios& bios, ByteView out) {
  if (out.size() != kSiSpllTableBytes) [[unlikely]] return SiDpmStatus::BadBuffer;
  uint32_t freq[kSpllTableEntries];
  uint32_t ss[kSpllTableEntries];
  for (uint32_t i = 0; i < kSpllTableEntries; ++i) {
    SclkParams p;
    if (const SiDpmStatus e = si_sclk_value(f, i * kSpllTableStep, bios, &p); e != SiDpmStatus::Ok) [[unlikely]] return e;
    SpllTableEntry entry;
    if (!spll_table_entry(p, &entry)) [[unlikely]] return SiDpmStatus::DoesNotFit;
    freq[i] = entry.freq;
    ss[i] = entry.ss;
  }
  for (uint32_t i = 0; i < kSpllTableEntries; ++i) {
    put_be32(out, sp::kFreq + i * sp::kFreqStride, freq[i]);
    put_be32(out, sp::kSs + i * sp::kSsStride, ss[i]);
  }
  return SiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.8, 1.9

bool si_ulv_compatible(const SiDpmFacts& f, const SiPowerState& state, uint32_t dispclk) {
  if (state.level_count == 0 || state.level_count > kSiMaxPerformanceLevels) return false;
  if (state.levels[0].mclk_10khz != f.ulv.mclk_10khz) return false;
  // The display-clock dependency for the current display clock: the first entry at or above it (none past the table).
  for (const CiClockVoltage& e : kSiDispclkDependency) {
    if (dispclk <= e.clock_10khz) {
      if (f.ulv.vddc_mv < e.voltage_mv) return false;
      break;
    }
  }
  return !state.has_video();
}

SiDpmStatus si_ulv_state(const SiDpmFacts& f, const SiLevelContext& ctx, IAmdSiCiPmBios& bios, SiSmcState* out) {
  SiSmcState s;
  if (const SiDpmStatus e = si_convert_level(f, ctx, f.ulv, bios, &s.levels[0]); e != SiDpmStatus::Ok) [[unlikely]] return e;
  SiSmcLevel& l = s.levels[0];
  if (f.options.sclk_deep_sleep) l.state_flags |= kSiDeepSleepSclk <= kSiMinDeepSleepSclk ? kSiStateFlagDeepSleepBypass : kSiStateFlagDeepSleepThrottle;
  s.flags |= f.ulv_one_lane ? kSiSwStateFlagPcieX1 : 0;
  l.arb_refresh_state = kSiArbUlv;
  l.ac_index = kSiMcSlotUlvState;
  l.std_vddc = l.vddc;
  s.level_count = 1;
  s.flags |= kSiSwStateFlagDc;
  *out = s;
  return SiDpmStatus::Ok;
}

SiDpmStatus si_initial_state(const SiDpmFacts& f, SiSmcState* out) {
  if (f.boot.level_count == 0 || f.boot.level_count > kSiMaxPerformanceLevels) [[unlikely]] return SiDpmStatus::BadState;
  const SiPowerLevel& boot = f.boot.levels[0];
  SiSmcState s;
  SiSmcLevel& l = s.levels[0];
  l.mclk = initial_mclk(f.clocks);
  l.mclk_value = boot.mclk_10khz;
  l.sclk = initial_spll(f.clocks);
  l.sclk_value = boot.sclk_10khz;
  l.arb_refresh_state = kSiArbInitial;
  l.ac_index = kSiMcSlotInitial;
  // The voltage lookups of 1.4; a boot VDDC above the table leaves VDDC and the standard VDDC 0, as the drivers do.
  if (si_voltage_value(f.vddc, boot.vddc_mv, &l.vddc)) {
    uint16_t std_mv = 0;
    if (si_std_vddc(f.powerplay, l.vddc, &std_mv) == SiDpmStatus::Ok) l.std_vddc = SiSmcVoltage{std_mv, l.vddc.index, 0};
  }
  if (f.options.vddci_control) (void)si_voltage_value(f.vddci, boot.vddci_mv, &l.vddci);
  if (f.options.phase_shed_control) l.vddc.phase_settings = si_phase_shedding_index(f.powerplay, boot.vddc_mv, boot.sclk_10khz, boot.mclk_10khz);
  if (f.options.mvdd_control) (void)si_voltage_value(f.mvdd, f.boot_mvdd_mv, &l.mvdd);
  l.at = g6::kCgAt_CgR.place(0xFFFF) | g6::kCgAt_CgL.place(0);
  l.bsp = f.dsp;
  l.gen2pcie = f.boot_pcie_gen;
  if (f.memory == DpmMemoryType::Gddr5) {
    l.strobe_mode = dpm_strobe_mode(f.memory, boot.mclk_10khz);
    l.mc_flags = boot.mclk_10khz > kDpmEdcReadThreshold ? (kMcFlagEdcRead | kMcFlagEdcWrite) : 0;
  }
  quiet_level_values(&l);
  s.level_count = 1;
  s.flags = kSiSwStateFlagDc;
  *out = s;
  return SiDpmStatus::Ok;
}

SiDpmStatus si_acpi_state(const SiDpmFacts& f, const SiSmcState& initial, SiSmcState* out) {
  if (initial.level_count != 1) [[unlikely]] return SiDpmStatus::BadState;
  SiSmcState s = initial;
  s.flags &= static_cast<uint8_t>(~kSiSwStateFlagDc);
  SiSmcLevel& l = s.levels[0];
  const bool bios_vddc = f.acpi_vddc_mv != 0;
  const uint16_t vddc = bios_vddc ? f.acpi_vddc_mv : f.min_vddc_in_table;
  if (si_voltage_value(f.vddc, vddc, &l.vddc)) {
    uint16_t std_mv = 0;
    if (si_std_vddc(f.powerplay, l.vddc, &std_mv) == SiDpmStatus::Ok) l.std_vddc = SiSmcVoltage{std_mv, l.vddc.index, 0};
  }
  // Without a BIOS ACPI level: gen 1 as far as the system and the boot generation allow, which is always gen 1 (r600_get_pcie_gen_support).
  l.gen2pcie = bios_vddc ? f.acpi_pcie_gen : 0;
  if (f.options.phase_shed_control) l.vddc.phase_settings = si_phase_shedding_index(f.powerplay, vddc, 0, 0);
  if (bios_vddc && f.acpi_vddci_mv != 0) (void)si_voltage_value(f.vddci, f.acpi_vddci_mv, &l.vddci);
  const CiClockRegisters& r = f.clocks;
  uint32_t pwrmgt = r.mclk_pwrmgt_cntl | g6::kMclkPwrmgtCntl_Mrdck0Reset.mask() | g6::kMclkPwrmgtCntl_Mrdck1Reset.mask();
  pwrmgt &= ~(g6::kMclkPwrmgtCntl_Mrdck0Pdnb.mask() | g6::kMclkPwrmgtCntl_Mrdck1Pdnb.mask());
  l.mclk = initial_mclk(r);
  l.mclk.mclk_pwrmgt_cntl = pwrmgt;
  l.mclk.dll_cntl = r.dll_cntl & ~(g6::kDllCntl_Mrdck0Bypass.mask() | g6::kDllCntl_Mrdck1Bypass.mask());
  l.sclk.func_cntl = r.spll_func_cntl;
  l.sclk.func_cntl_2 = replace(r.spll_func_cntl_2, g6::kCgSpllFuncCntl2_SclkMuxSel, 4);
  l.sclk.func_cntl_3 = r.spll_func_cntl_3;
  l.sclk.func_cntl_4 = r.spll_func_cntl_4;
  l.mclk_value = 0;
  l.sclk_value = 0;
  si_mvdd_value(f, 0, &l.mvdd);
  if (f.options.dynamic_ac_timing) l.ac_index = kSiMcSlotInitial;
  quiet_level_values(&l);
  *out = s;
  return SiDpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The state table

SiDpmStatus si_build_state_table(const SiDpmFacts& f, const SiLevelContext& ctx, IAmdSiCiPmBios& bios, SiStateTable* out) {
  if (!gfx6(f.chip)) [[unlikely]] return SiDpmStatus::NotGfx6;
  if (f.vddc.count > kSiMaxVoltageSteps || f.vddci.count > kSiMaxVoltageSteps || f.mvdd.count > kSiMaxVoltageSteps ||
      f.phase.count > kSiMaxVoltageSteps) [[unlikely]] {
    return SiDpmStatus::BadVoltage;
  }
  SiStateTable t;
  auto soft = [&t](uint32_t offset, uint32_t value) {
    if (t.soft_count < kSiMaxTableWrites) t.soft[t.soft_count++] = SiTableWrite{offset, value};
  };
  auto smio = [&t](const SiVoltageTable& table) {
    for (uint32_t i = 0; i < table.count; ++i) t.low_smio[i] |= table.entries[i].smio_low;
  };
  // si_populate_smc_voltage_tables.
  if (f.options.svi2) {
    soft(si_soft::kSviReworkGpioIdSvc, f.svc_gpio_id);
    soft(si_soft::kSviReworkGpioIdSvd, f.svd_gpio_id);
    soft(si_soft::kSviReworkPlatType, 2);
  } else {
    if (f.vddc.count != 0) {
      smio(f.vddc);
      t.voltage_mask[kMaskVddc] = f.vddc.mask_low;
      for (uint32_t i = 0; i < f.vddc.count; ++i) {
        if (f.max_vddc_in_table <= f.vddc.entries[i].value_mv) {
          t.max_vddc_index = static_cast<uint8_t>(i);
          break;
        }
      }
    }
    if (f.vddci.count != 0) {
      smio(f.vddci);
      t.voltage_mask[kMaskVddci] = f.vddci.mask_low;
    }
    if (f.mvdd.count != 0) {
      smio(f.mvdd);
      t.voltage_mask[kMaskMvdd] = f.mvdd.mask_low;
    }
    if (f.options.phase_shed_control) {
      smio(f.phase);
      t.phase_mask[kMaskPhase] = f.phase.mask_low;
      soft(si_soft::kPhaseSheddingDelay, f.phase.phase_delay);
    }
  }
  t.thermal_protect_type = static_cast<uint8_t>(f.thermal_protect);
  const uint32_t caps = f.powerplay.platform_caps;
  uint32_t flags = 0;
  flags |= (caps & pplib::ATOM_PP_PLATFORM_CAP_HARDWAREDC) != 0 ? msg::kPPSMC_SYSTEMFLAG_GPIO_DC : 0;
  // Regulator-hot is not given to the SMC on the Pitcairn boards 0x6818 / 0x6819.
  const bool vr_hot_board = f.device_id != 0x6818 && f.device_id != 0x6819;
  flags |= (caps & pplib::ATOM_PP_PLATFORM_CAP_REGULATOR_HOT) != 0 && vr_hot_board ? msg::kPPSMC_SYSTEMFLAG_REGULATOR_HOT : 0;
  flags |= (caps & pplib::ATOM_PP_PLATFORM_CAP_STEPVDDC) != 0 ? msg::kPPSMC_SYSTEMFLAG_STEPVDDC : 0;
  flags |= f.memory == DpmMemoryType::Gddr5 ? msg::kPPSMC_SYSTEMFLAG_GDDR5 : 0;
  t.extra_flags = (caps & pplib::ATOM_PP_PLATFORM_CAP_REVERT_GPIO5_POLARITY) != 0 ? msg::kPPSMC_EXTRAFLAGS_AC2DC_GPIO5_POLARITY_HIGH : 0;
  if ((caps & pplib::ATOM_PP_PLATFORM_CAP_VRHOT_GPIO_CONFIGURABLE) != 0) {
    flags |= msg::kPPSMC_SYSTEMFLAG_REGULATOR_HOT_PROG_GPIO;
    soft(si_soft::kVrHotGpio, f.backbias_response_time);
  }
  t.system_flags = static_cast<uint8_t>(flags);
  if (const SiDpmStatus e = si_initial_state(f, &t.initial); e != SiDpmStatus::Ok) [[unlikely]] return e;
  if (const SiDpmStatus e = si_acpi_state(f, t.initial, &t.acpi); e != SiDpmStatus::Ok) [[unlikely]] return e;
  t.driver = t.initial;
  // The boot state's arbiter set 0 (si_do_program_memory_timing_parameters with the initial index; the boot state has one level).
  const SiPowerLevel& boot = f.boot.levels[0];
  if (const SiDpmStatus e = si_arbiter_set(f, boot.sclk_10khz, boot.mclk_10khz, bios, &t.arb_initial); e != SiDpmStatus::Ok) [[unlikely]] return e;
  if (f.options.ulv && f.ulv_present && f.ulv.vddc_mv != 0) {
    if (const SiDpmStatus e = si_ulv_state(f, ctx, bios, &t.ulv); e != SiDpmStatus::Ok) [[unlikely]] return e;
    if (const SiDpmStatus e = si_arbiter_set(f, f.ulv.sclk_10khz, f.ulv.mclk_10khz, bios, &t.arb_ulv); e != SiDpmStatus::Ok) [[unlikely]] return e;
    soft(si_soft::kUlvVoltChangeDelay, kSiUlvVoltageChangeDelay);
    t.registers[0] = SiTableWrite{g6::kCgUlvControl, kSiUlvControl};
    t.registers[1] = SiTableWrite{g6::kCgUlvParameter, kSiUlvParameter};
    t.register_count = 2;
    soft(si_soft::kNonUlvPcieLinkWidth, f.pcie_lanes);
    t.ulv_used = true;
  } else {
    t.ulv = t.initial;
  }
  *out = t;
  return SiDpmStatus::Ok;
}

SiDpmStatus si_encode_state_table(const SiStateTable& t, ByteView out) {
  if (out.size() != kSiStateTableBytes) [[unlikely]] return SiDpmStatus::BadBuffer;
  if (t.initial.level_count != 1 || t.acpi.level_count != 1 || t.ulv.level_count != 1 || t.driver.level_count == 0 ||
      t.driver.level_count > kSiMaxPerformanceLevels) [[unlikely]] {
    return SiDpmStatus::BadState;
  }
  out.fill(0);
  out[st::kThermalProtectType] = t.thermal_protect_type;
  out[st::kSystemFlags] = t.system_flags;
  out[st::kMaxVDDCIndexInPPTable] = t.max_vddc_index;
  out[st::kExtraFlags] = t.extra_flags;
  for (uint32_t i = 0; i < kSiMaxVoltageSteps; ++i) put_be32(out, st::kLowSMIO + i * st::kLowSMIOStride, t.low_smio[i]);
  for (uint32_t i = 0; i < 4; ++i) {
    put_be32(out, st::kVoltageMaskTable + 4 * i, t.voltage_mask[i]);
    put_be32(out, st::kPhaseMaskTable + 4 * i, t.phase_mask[i]);
  }
  const struct {
    const SiSmcState& state;
    uint32_t at;
  } singles[] = {{t.initial, st::kInitialState}, {t.acpi, st::kACPIState}, {t.ulv, st::kULVState}};
  for (const auto& s : singles) {
    if (const SiDpmStatus e = si_encode_state(s.state, out.subview(s.at, kSiSingleStateBytes)); e != SiDpmStatus::Ok) [[unlikely]] return e;
  }
  return si_encode_state(t.driver, out.subview(kSiDriverStateOffset, si_state_bytes(t.driver.level_count)));
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Video BIOS

bool AmdSiAtomSiPmBios::engine_dividers(uint32_t sclk, CiEngineDividers* out) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  amd_atom::AtomPllRequest request;
  request.clock = amd_atom::AtomPllClock::Engine;
  request.clock_10khz = sclk;
  amd_atom::AtomPllResult r;
  if (amd_atom::compute_pll(*interpreter_, image_, request, &r) != amd_atom::AtomError::None) [[unlikely]] return false;
  // GFX6 images carry COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3 / V5 (crev 3 / 5): the reference and post dividers 1.4 step 2 takes.
  if (r.crev != 3 && r.crev != 5) [[unlikely]] return false;
  *out = CiEngineDividers();
  out->fb_div = (uint32_t{r.fb_div} << 16) | r.fb_div_frac;
  out->ref_div = r.ref_div;
  out->pll_post_div = r.post_div;
  return true;
}

}  // namespace hardware::amd_si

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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSumoDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace sumo = reg::sumo;
using amd_radeon::IndexSpace;

constexpr uint64_t kPollUs = 1;
constexpr uint32_t kMaxClock = 0xFFFFFF;
constexpr uint8_t kMaxVoltageIndex = 3;
constexpr uint16_t kMaxTdpLimit = 0xFFF;
constexpr uint32_t kWlMask = 0xFF;   // CG_SCLK_DPM_CTRL_4 bits 7:0: the "watermark level" bits of the top level and the boost level

// The divider and valid fields of one level: four levels per register, 8 bits apart (7-bit divider, valid bit 7).
constexpr uint32_t level_register(uint32_t index) { return sumo::kCgSclkDpmCtrl + (index / 4) * 4; }
constexpr uint32_t level_shift(uint32_t index) { return (index % 4) * 8; }

uint32_t place_up(uint32_t input, uint32_t xclk, uint32_t prescale, driver::RegisterField p_field, driver::RegisterField u_field) {
  const UAndP up = calculate_u_and_p(input, xclk, prescale);
  return p_field.place(up.p) | u_field.place(up.u);
}

bool level_ok(const SumoLevel& level) {
  return level.sclk_10khz != 0 && level.sclk_10khz <= kMaxClock && level.vddc_index <= kMaxVoltageIndex &&
         level.tdp_limit <= kMaxTdpLimit;
}

}  // namespace

SumoDpmConfig sumo_default_config(Family family, uint32_t hw_rev) {
  SumoDpmConfig config;
  // 15.7.3: Palm with HW_REV < 3 must not power-gate graphics while UVD runs, and the driver leaves graphics power gating off on Palm.
  config.gfx_power_gating = family != Family::Palm;
  config.no_gfx_power_gating_in_uvd = family == Family::Palm && hw_rev < 3;
  return config;
}

void sumo_sleep_dividers(uint32_t sclk_10khz, uint32_t sclk_in_sr_10khz, bool deep_sleep, uint8_t* ss, uint8_t* ds) {
  uint8_t s = tn_sleep_divider_id(sclk_10khz, sclk_in_sr_10khz, deep_sleep);
  uint8_t d = tn_sleep_divider_id(sclk_10khz, 0, deep_sleep);   // the 800 minimum
  if (d > s + 1) d = static_cast<uint8_t>(s + 1);
  if (s == d && s > 1) --s;
  if (s == 0) d = 0;
  if (d == 0) s = 0;
  *ss = s;
  *ds = d;
}

uint32_t sumo_asi(uint32_t top_sclk_10khz) { return top_sclk_10khz == 0 ? 0 : 65535u * 100u / top_sclk_10khz; }

uint32_t sumo_activity_threshold(uint32_t asi, uint32_t sclk_10khz, uint32_t level) {
  const uint32_t index = level < sumo_dpm::kLevels ? level : sumo_dpm::kLevels - 1;
  const uint64_t m_a = uint64_t{asi} * sclk_10khz / 100;
  const uint64_t r = m_a * sumo_dpm::kRatioR[index] / 100, l = m_a * sumo_dpm::kRatioL[index] / 100;
  return sumo::kCgAt0_CgR.place(static_cast<uint32_t>(r > 0xFFFF ? 0xFFFF : r)) |
         sumo::kCgAt0_CgL.place(static_cast<uint32_t>(l > 0xFFFF ? 0xFFFF : l));
}

SumoAdjustStatus sumo_adjust_state(const SumoDpmConfig& config, const SumoRequest& request, const SumoState* current,
                                   SumoState* out) {
  if (request.count == 0 || request.count > sumo_dpm::kLevels) [[unlikely]] return SumoAdjustStatus::BadLevels;
  for (uint32_t i = 0; i < request.count; ++i) {
    if (!level_ok(request.levels[i])) [[unlikely]] return SumoAdjustStatus::BadLevels;
  }
  SumoState s;
  s.count = request.count;
  for (uint32_t i = 0; i < request.count; ++i) s.levels[i] = request.levels[i];
  s.vclk_10khz = request.vclk_10khz;
  s.dclk_10khz = request.dclk_10khz;
  s.uvd = (request.classification & sumo_dpm::kClassUvd) != 0;
  const uint32_t sclk_in_sr = config.min_sclk_10khz;
  const auto dividers = [&](SumoLevel& level) {
    sumo_sleep_dividers(level.sclk_10khz, sclk_in_sr, config.sclk_deep_sleep, &level.ss_divider, &level.ds_divider);
  };
  if ((request.classification & sumo_dpm::kClassThermal) != 0) {
    // The thermal state keeps the running state's level 0 voltage and never raises its clock.
    const SumoLevel& now = current && current->count != 0 ? current->levels[0] : config.boot;
    SumoLevel& level = s.levels[0];
    level.vddc_index = now.vddc_index;
    if (level.sclk_10khz > now.sclk_10khz) level.sclk_10khz = now.sclk_10khz;
    dividers(level);
    *out = s;
    return SumoAdjustStatus::Ok;
  }
  const uint16_t ui = request.classification & sumo_dpm::kClassUiMask;
  s.boost = config.boost.enabled && ui == sumo_dpm::kClassUiPerformance;
  s.force_nbps1 = ui == sumo_dpm::kClassUiBattery || (request.classification & (sumo_dpm::kClassSd | sumo_dpm::kClassHd)) != 0;
  const bool video = (request.classification & sumo_dpm::kClassUvd) != 0 || (request.classification2 & sumo_dpm::kClass2Mvc) != 0;
  for (uint32_t i = 0; i < s.count; ++i) {
    SumoLevel& level = s.levels[i];
    if (level.sclk_10khz < config.min_sclk_10khz) {
      uint32_t raised = config.min_sclk_10khz;
      if (config.valid_sclk_count != 0) {
        const uint32_t n = config.valid_sclk_count < sumo_dpm::kLevels ? config.valid_sclk_count : sumo_dpm::kLevels;
        raised = config.valid_sclk_10khz[n - 1];
        for (uint32_t k = 0; k < n; ++k) {
          if (config.valid_sclk_10khz[k] >= config.min_sclk_10khz) {
            raised = config.valid_sclk_10khz[k];
            break;
          }
        }
      }
      level.sclk_10khz = raised;
    }
    dividers(level);
    if (s.force_nbps1) {
      level.allow_gnb_slow = true;
    } else {
      level.allow_gnb_slow = !video && i + 1 != s.count;
    }
  }
  *out = s;
  return SumoAdjustStatus::Ok;
}

const char* sumo_dpm_status_name(SumoDpmStatus status) {
  switch (status) {
    case SumoDpmStatus::Ok: return "ok";
    case SumoDpmStatus::AlreadyEnabled: return "DPM already enabled";
    case SumoDpmStatus::NotEnabled: return "DPM not enabled";
    case SumoDpmStatus::BadLevels: return "bad levels";
    case SumoDpmStatus::NoDivider: return "no engine PLL divider";
    case SumoDpmStatus::NotEntered: return "level 0 not reached";
    case SumoDpmStatus::NotForced: return "forced mode not taken";
    case SumoDpmStatus::SmuFailed: return "SMU service request failed";
    case SumoDpmStatus::UvdClocksFailed: return "UVD clocks not set";
    case SumoDpmStatus::BadThermalRange: return "empty thermal range";
  }
  return "?";
}

uint32_t AmdEvergreenSumoDpm::rcu_read(uint32_t reg) { return hw_.windows.indexed_read(IndexSpace::Rcu, reg); }
void AmdEvergreenSumoDpm::rcu_write(uint32_t reg, uint32_t value) { hw_.windows.indexed_write(IndexSpace::Rcu, reg, value); }

bool AmdEvergreenSumoDpm::divider(uint32_t sclk, uint32_t* out) {
  uint32_t value = 0;
  if (!pll_.engine_post_divider(sclk, &value) || value > sumo::kCgSclkDpmCtrl_SclkFstate0Div.take(~0u)) [[unlikely]] return false;
  *out = value;
  return true;
}

// ---- levels

void AmdEvergreenSumoDpm::program_level(const SumoLevel& level, uint32_t index, uint32_t post_divider) {
  const uint32_t shift = level_shift(index);
  hw_.mmio.update32(level_register(index), sumo::kCgSclkDpmCtrl_SclkFstate0Div.mask() << shift,
                    sumo::kCgSclkDpmCtrl_SclkFstate0Div.place(post_divider) << shift);
  // The 2-bit voltage index of level n at bits 2n+1:2n.
  hw_.mmio.update32(sumo::kCgDpmVoltageCntl, sumo::kCgDpmVoltageCntl_DpmState0Level.mask() << (index * 2),
                    sumo::kCgDpmVoltageCntl_DpmState0Level.place(level.vddc_index) << (index * 2));
  const uint32_t ds_enable = sumo::kDeepSleepCntl_EnableDs.mask();
  const bool ds_on = (hw_.mmio.read32(sumo::kDeepSleepCntl) & ds_enable) != 0;
  if (level.ss_divider == 0 || level.ds_divider == 0) {
    if (ds_on) hw_.mmio.update32(sumo::kDeepSleepCntl, ds_enable, 0);
  } else {
    if (config_.sclk_deep_sleep) {
      hw_.mmio.update32(sumo::kCgSclkDpmCtrl11, 0x7u << (index * 3), uint32_t{level.ss_divider & 0x7u} << (index * 3));
      hw_.mmio.update32(sumo::kCgSclkDpmCtrl6, 0x7u << (index * 3), uint32_t{level.ds_divider & 0x7u} << (index * 3));
    }
    if (!ds_on) hw_.mmio.update32(sumo::kDeepSleepCntl, ds_enable, ds_enable);
  }
  const uint32_t gnb_slow = config_.nbps_policy_disabled || level.allow_gnb_slow ? 1 : 0;
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, sumo::kCgSclkDpmCtrl3_GnbSlowFstate0.mask() << index,
                    sumo::kCgSclkDpmCtrl3_GnbSlowFstate0.place(gnb_slow) << index);
  if (config_.boost.enabled) set_tdp_limit(index, level.tdp_limit);
}

void AmdEvergreenSumoDpm::level_valid(uint32_t index, bool valid) {
  const uint32_t bit = sumo::kCgSclkDpmCtrl_SclkFstate0Vld.mask() << level_shift(index);
  hw_.mmio.update32(level_register(index), bit, valid ? bit : 0);
}

// 15.7.5: two 12-bit limits per register; the even level (and 4) in the high half, the odd level (and 7) in the low half.
void AmdEvergreenSumoDpm::set_tdp_limit(uint32_t index, uint16_t limit) {
  uint32_t reg = 0, shift = 0;
  switch (index) {
    case 0: reg = sumo::kRcuSclkdpmtdplimit01, shift = 16; break;
    case 1: reg = sumo::kRcuSclkdpmtdplimit01, shift = 0; break;
    case 2: reg = sumo::kRcuSclkdpmtdplimit23, shift = 16; break;
    case 3: reg = sumo::kRcuSclkdpmtdplimit23, shift = 0; break;
    case 4: reg = sumo::kRcuSclkdpmtdplimit47, shift = 16; break;
    case sumo_dpm::kBoostLevel: reg = sumo::kRcuSclkdpmtdplimit47, shift = 0; break;
    default: return;   // levels 5 and 6 have no limit
  }
  const uint32_t mask = uint32_t{kMaxTdpLimit} << shift;
  rcu_write(reg, (rcu_read(reg) & ~mask) | ((uint32_t{limit} << shift) & mask));
}

void AmdEvergreenSumoDpm::boost_enable(bool enable) {
  rcu_write(sumo::kRcuGpuBoostDisable, (rcu_read(sumo::kRcuGpuBoostDisable) & ~1u) | (enable ? 0u : 1u));
}

SumoLevel AmdEvergreenSumoDpm::boost_level(const SumoState& state) const {
  SumoLevel level = state.levels[state.count - 1];
  level.sclk_10khz = config_.boost.sclk_10khz;
  level.vddc_index = config_.boost.vid_2bit;
  level.tdp_limit = config_.boost.tdp_limit_boost;
  return level;
}

void AmdEvergreenSumoDpm::write_at_register(uint32_t index, uint32_t value) {
  // CG_AT_0..2 are contiguous, CG_THERMAL_INT sits between _2 and _3.
  static constexpr uint32_t kAt[sumo_dpm::kRegisterLevels] = {sumo::kCgAt0, sumo::kCgAt1, sumo::kCgAt2, sumo::kCgAt3,
                                                              sumo::kCgAt4, sumo::kCgAt5, sumo::kCgAt6, sumo::kCgAt7};
  if (index < sumo_dpm::kRegisterLevels) hw_.mmio.write32(kAt[index], value);
}

// BSP: the deep value for every level below the top, the top (and the boost level) the "performance" one. Both come from asi = pasi =
// 65535 x 100 / the highest clock, so they are equal.
void AmdEvergreenSumoDpm::write_bsp(const SumoState& state) {
  const uint32_t top = state.boost ? config_.boost.sclk_10khz : state.top_sclk();
  const uint32_t bsp = place_up(sumo_asi(top), config_.xclk_10khz, 16, sumo::kCgBsp0_Bsp, sumo::kCgBsp0_Bsu);
  for (uint32_t i = 0; i < state.count; ++i) hw_.mmio.write32(sumo::kCgBsp0 + i * 4, bsp);
  if (state.boost) hw_.mmio.write32(sumo::kCgBsp0 + sumo_dpm::kBoostLevel * 4, bsp);
}

void AmdEvergreenSumoDpm::write_at(const SumoState& state) {
  const uint32_t top = state.boost ? config_.boost.sclk_10khz : state.top_sclk();
  const uint32_t asi = sumo_asi(top);
  for (uint32_t i = 0; i < state.count; ++i) write_at_register(i, sumo_activity_threshold(asi, state.levels[i].sclk_10khz, i));
  if (state.boost) {
    write_at_register(sumo_dpm::kBoostLevel, sumo_activity_threshold(asi, config_.boost.sclk_10khz, state.count - 1));
  }
}

bool AmdEvergreenSumoDpm::wait_level_0() {
  const bool sclk = hw_.mmio.poll32(sumo::kTargetAndCurrentProfileIndex, sumo::kTargetAndCurrentProfileIndex_CurrSclkIndex.mask(), 0,
                                    hw_.time, defs::kUsecTimeout, kPollUs);
  const bool index = hw_.mmio.poll32(sumo::kTargetAndCurrentProfileIndex, sumo::kTargetAndCurrentProfileIndex_CurrIndex.mask(), 0,
                                     hw_.time, defs::kUsecTimeout, kPollUs);
  return sclk && index;
}

bool AmdEvergreenSumoDpm::force_mode_on() {
  const uint32_t en = sumo::kCgSclkDpmCtrl3_ForceSclkStateEn.mask();
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, en, en);
  const uint32_t detect = sumo::kCgSclkStatus_SclkOverclkDetect.mask();
  return hw_.mmio.poll32(sumo::kCgSclkStatus, detect, detect, hw_.time, defs::kUsecTimeout, kPollUs);
}

// ---- clock and power gating

void AmdEvergreenSumoDpm::gfx_clock_gating(bool enable) {
  const uint32_t off_en = sumo::kSclkPwrmgtCntl_DynGfxClkOffEn.mask(), force_on = sumo::kSclkPwrmgtCntl_GfxClkForceOn.mask();
  if (enable) {
    hw_.mmio.update32(sumo::kSclkPwrmgtCntl, off_en, off_en);
    return;
  }
  hw_.mmio.update32(sumo::kSclkPwrmgtCntl, off_en, 0);
  hw_.mmio.update32(sumo::kSclkPwrmgtCntl, force_on, force_on);
  hw_.mmio.update32(sumo::kSclkPwrmgtCntl, force_on, 0);
  (void)hw_.mmio.read32(sumo::kGbAddrConfig);   // posting read
}

void AmdEvergreenSumoDpm::gfx_power_gating(bool enable) {
  const uint32_t bit = sumo::kCgPwrGatingCntl_DynPwrDownEn.mask();
  hw_.mmio.update32(sumo::kCgPwrGatingCntl, bit, enable ? bit : 0);
  if (!enable) (void)hw_.mmio.read32(sumo::kGbAddrConfig);
}

void AmdEvergreenSumoDpm::mg_clock_gating(bool enable) {
  const uint32_t l0 = enable ? 0 : sumo_dpm::kMgcgLocal0Off, l1 = enable ? 0 : sumo_dpm::kMgcgLocal1Off;
  hw_.mmio.update32(sumo::kCgCgttLocal0, sumo_dpm::kMgcgLocal0Mask, l0);
  hw_.mmio.update32(sumo::kCgCgttLocal1, sumo_dpm::kMgcgLocal1Mask, l1);
}

// Graphics power-gating set-up (15.7.3): the timers, the RCU sequence, then three RCU_PWR_GATING_CNTL steps (PGS 1, 4, 5), each
// followed by the PG-init service request.
bool AmdEvergreenSumoDpm::power_gating_init() {
  const bool palm = hw_.chip.family() == Family::Palm;
  const uint32_t p_c = palm ? 4 : 16, d_p = palm ? 10 : 50, r_t = palm ? 10 : 50, i_t = palm ? 4 : 50, p_p = palm ? 247 : 113;
  hw_.mmio.write32(sumo::kCgScratch2, sumo_dpm::kScratch2);
  const uint32_t pgpu = sumo::kCgPwrGatingCntl_Pgp.mask() | sumo::kCgPwrGatingCntl_Pgu.mask();
  hw_.mmio.update32(sumo::kCgPwrGatingCntl, pgpu,
                    place_up(sumo_dpm::kGfxPowerGatingT, config_.xclk_10khz, 16, sumo::kCgPwrGatingCntl_Pgp, sumo::kCgPwrGatingCntl_Pgu));
  hw_.mmio.update32(sumo::kCgCgVoltageCntl, pgpu,
                    place_up(sumo_dpm::kVoltageDropT, config_.xclk_10khz, 16, sumo::kCgPwrGatingCntl_Pgp, sumo::kCgPwrGatingCntl_Pgu));
  rcu_write(sumo::kRcuPwrGatingSeq0, palm ? 0x10103210 : 0x76543210);
  rcu_write(sumo::kRcuPwrGatingSeq1, palm ? 0x10101010 : 0xFEDCBA98);

  const uint32_t step_mask = sumo::kRcuPwrGatingCntl_Rsvd.mask() | sumo::kRcuPwrGatingCntl_Pcv.mask() | sumo::kRcuPwrGatingCntl_Pgs.mask();
  // Palm's PCP is 0x77 placed at bit 8: wider than the 4-bit field, so bits 14:12 are set as well (the driver writes it so).
  const auto pcp = [&](uint32_t value) {
    if (!palm) return value;
    return (value & ~sumo::kRcuPwrGatingCntl_Pcp.mask()) | (0x77u << sumo::kRcuPwrGatingCntl_Pcp.shift);
  };
  const auto step = [&](uint32_t pcv, uint32_t pgs) {
    uint32_t value = rcu_read(sumo::kRcuPwrGatingCntl) & ~step_mask;
    value |= sumo::kRcuPwrGatingCntl_Pcv.place(pcv) | sumo::kRcuPwrGatingCntl_Pgs.place(pgs) | sumo::kRcuPwrGatingCntl_PwrGatingEn.mask();
    rcu_write(sumo::kRcuPwrGatingCntl, pcp(value));
  };
  const auto cntl2 = [&](uint32_t mppu) {
    const uint32_t mask = sumo::kRcuPwrGatingCntl2_Mppu.mask() | sumo::kRcuPwrGatingCntl2_Mppd.mask();
    rcu_write(sumo::kRcuPwrGatingCntl2, (rcu_read(sumo::kRcuPwrGatingCntl2) & ~mask) | sumo::kRcuPwrGatingCntl2_Mppu.place(mppu) |
                                            sumo::kRcuPwrGatingCntl2_Mppd.place(50));
  };
  const auto cntl3 = [&](uint32_t dppu) {
    const uint32_t mask = sumo::kRcuPwrGatingCntl3_Dppu.mask() | sumo::kRcuPwrGatingCntl3_Dppd.mask();
    rcu_write(sumo::kRcuPwrGatingCntl3, (rcu_read(sumo::kRcuPwrGatingCntl3) & ~mask) | sumo::kRcuPwrGatingCntl3_Dppu.place(dppu) |
                                            sumo::kRcuPwrGatingCntl3_Dppd.place(50));
  };
  bool ok = true;
  // Step 1.
  step(p_c, 1);
  cntl2(p_p);
  cntl3(d_p);
  {
    const uint32_t mask = sumo::kRcuPwrGatingCntl4_Rt.mask() | sumo::kRcuPwrGatingCntl4_It.mask();
    rcu_write(sumo::kRcuPwrGatingCntl4,
              (rcu_read(sumo::kRcuPwrGatingCntl4) & ~mask) | sumo::kRcuPwrGatingCntl4_Rt.place(r_t) | sumo::kRcuPwrGatingCntl4_It.place(i_t));
  }
  if (palm) rcu_write(sumo::kRcuPwrGatingCntl5, 0xA02);
  ok = sumo_service_request(hw_, smu::kServicePgInit) == SumoServiceResult::Ok && ok;
  // Step 4.
  step(p_c, 4);
  if (palm) {
    cntl2(113);
    cntl3(16);
  }
  ok = sumo_service_request(hw_, smu::kServicePgInit) == SumoServiceResult::Ok && ok;
  // Step 5.
  step(palm ? 4 : 11, 5);
  if (palm) {
    cntl2(113);
    cntl3(22);
  }
  ok = sumo_service_request(hw_, smu::kServicePgInit) == SumoServiceResult::Ok && ok;
  return ok;
}

void AmdEvergreenSumoDpm::voltage_scaling(bool enable) {
  const uint32_t dpm = sumo::kCgDpmVoltageCntl_DpmVoltageEn.mask(), cg = sumo::kCgCgVoltageCntl_CgVoltageEn.mask();
  if (enable) {
    hw_.mmio.update32(sumo::kCgDpmVoltageCntl, dpm, dpm);
    hw_.mmio.update32(sumo::kCgCgVoltageCntl, cg, 0);
  } else {
    hw_.mmio.update32(sumo::kCgCgVoltageCntl, cg, cg);
    hw_.mmio.update32(sumo::kCgDpmVoltageCntl, dpm, 0);
  }
}

// 15.7.5: RCU_GNB_PWR_REP_TIMER_CNTL = (period << 16) | (unit << 4) with unit the LCLK scaling prescaler and period = 100 x (xclk / 100 /
// 4^unit); the margins and TDP limits; service 20.
bool AmdEvergreenSumoDpm::boost_timer() {
  const uint32_t unit = sumo::kRcuLclkScalingCntl_LclkScalingTimerPrescaler.take(rcu_read(sumo::kRcuLclkScalingCntl));
  const uint32_t period = 100 * ((config_.xclk_10khz / 100) >> (2 * unit));
  rcu_write(sumo::kRcuGnbPwrRepTimerCntl, (period << 16) | (unit << 4));
  rcu_write(sumo::kRcuBoostMargin, config_.boost.boost_margin);
  rcu_write(sumo::kRcuThrottleMargin, config_.boost.throttle_margin);
  rcu_write(sumo::kGnbTdpLimit, config_.boost.gnb_tdp_limit);
  rcu_write(sumo::kRcuSclkdpmtdplimitpg, config_.boost.tdp_limit_pg);
  return sumo_service_request(hw_, smu::kServiceBoostTimer) == SumoServiceResult::Ok;
}

void AmdEvergreenSumoDpm::notify_alt_vddnb(bool power_saving, bool force_nbps1) {
  // Sumo and Sumo2 with firmware >= 0x00010C00 only; a refusal (Palm, old firmware) is not an error, a failed request is ignored as the
  // driver ignores it (the NB voltage simply stays).
  (void)sumo_notify_alt_vddnb(hw_, power_saving, force_nbps1);
}

SumoDpmStatus AmdEvergreenSumoDpm::uvd_clocks(const SumoState& state) {
  if (config_.gfx_power_gating) gfx_power_gating(false);
  // A state without UVD clocks (0 / 0: UVD is not running) leaves the dividers as they are: ComputeMemoryEnginePLL has no divider for
  // a clock of 0, and the stopped UVD block does not use them.
  const bool none = state.vclk_10khz == 0 && state.dclk_10khz == 0;
  const bool ok = none || uvd_clocks_.set_uvd_clocks(state.vclk_10khz, state.dclk_10khz);
  if (config_.gfx_power_gating && (!config_.no_gfx_power_gating_in_uvd || !state.uvd)) gfx_power_gating(true);
  return ok ? SumoDpmStatus::Ok : SumoDpmStatus::UvdClocksFailed;
}

// ---- public

SumoDpmStatus AmdEvergreenSumoDpm::setup(const SumoDpmConfig& config) {
  kernel::ScopedMutex guard(lock_);
  if (!level_ok(config.boot)) [[unlikely]] return SumoDpmStatus::BadLevels;
  if (config.boost.enabled && (config.boost.sclk_10khz == 0 || config.boost.sclk_10khz > kMaxClock ||
                               config.boost.vid_2bit > kMaxVoltageIndex || config.boost.tdp_limit_boost > kMaxTdpLimit)) [[unlikely]] {
    return SumoDpmStatus::BadLevels;
  }
  uint32_t acpi_divider = 0;
  if (!divider(config.boot.sclk_10khz, &acpi_divider)) [[unlikely]] return SumoDpmStatus::NoDivider;
  config_ = config;
  current_ = SumoState();
  current_.count = 1;
  current_.levels[0] = config.boot;
  current_.levels[0].ds_divider = current_.levels[0].ss_divider = 0;
  current_.levels[0].allow_gnb_slow = true;
  // The ACPI level is the boot level, with its voltage control off.
  hw_.mmio.update32(sumo::kCgAcpiCntl, sumo::kCgAcpiCntl_SclkAcpiDiv.mask(), sumo::kCgAcpiCntl_SclkAcpiDiv.place(acpi_divider));
  hw_.mmio.update32(sumo::kCgAcpiVoltageCntl, sumo::kCgAcpiVoltageCntl_AcpiVoltageEn.mask(), 0);
  hw_.mmio.update32(sumo::kGeneralPwrmgt, sumo::kGeneralPwrmgt_StaticPmEn.mask(), sumo::kGeneralPwrmgt_StaticPmEn.mask());
  firmware_ = rcu_read(sumo::kRcuFwVersion);
  return SumoDpmStatus::Ok;
}

SumoDpmStatus AmdEvergreenSumoDpm::enable() {
  kernel::ScopedMutex guard(lock_);
  if ((hw_.mmio.read32(sumo::kCgSclkDpmCtrl3) & sumo::kCgSclkDpmCtrl3_DpmSclkEnable.mask()) != 0) [[unlikely]] {
    return SumoDpmStatus::AlreadyEnabled;
  }
  SumoState boot;
  boot.count = 1;
  boot.levels[0] = config_.boot;
  boot.levels[0].ds_divider = boot.levels[0].ss_divider = 0;
  boot.levels[0].allow_gnb_slow = true;
  uint32_t boot_divider = 0;
  if (!divider(boot.levels[0].sclk_10khz, &boot_divider)) [[unlikely]] return SumoDpmStatus::NoDivider;
  // Boot state: level 0, WL cleared, levels 1-7 invalid.
  program_level(boot.levels[0], 0, boot_divider);
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl4, kWlMask, 0);
  for (uint32_t i = 1; i < sumo_dpm::kRegisterLevels; ++i) level_valid(i, false);
  // BSP of the boot state (its only level is the top one).
  hw_.mmio.write32(sumo::kCgBsp0, place_up(sumo_asi(boot.top_sclk()), config_.xclk_10khz, 16, sumo::kCgBsp0_Bsp, sumo::kCgBsp0_Bsu));
  // Reset the activity monitor, TP (the trend direction automatic), the boot AT, start the activity monitor.
  const uint32_t fir_reset = sumo::kSclkPwrmgtCntl_FirReset.mask();
  hw_.mmio.update32(sumo::kSclkPwrmgtCntl, fir_reset, fir_reset);
  for (uint32_t i = 0; i < sumo_dpm::kTrendCount; ++i) {
    const uint32_t tc = i == 0 ? sumo_dpm::kTrendFirst : sumo_dpm::kTrendOther;
    hw_.mmio.update32(sumo::kCgFfct0 + i * 4, sumo::kCgFfct0_Utc0.mask(), sumo::kCgFfct0_Utc0.place(tc));
    hw_.mmio.update32(sumo::kCgFfct0 + i * 4, sumo::kCgFfct0_Dtc0.mask(), sumo::kCgFfct0_Dtc0.place(tc));
  }
  hw_.mmio.update32(sumo::kSclkPwrmgtCntl, sumo::kSclkPwrmgtCntl_FirForceTrendSel.mask(), 0);
  hw_.mmio.update32(sumo::kCgAt0, sumo::kCgAt0_CgR.mask(), sumo::kCgAt0_CgR.place(0xFFFF));
  hw_.mmio.update32(sumo::kCgAt0, sumo::kCgAt0_CgL.mask(), 0);
  hw_.mmio.update32(sumo::kSclkPwrmgtCntl, fir_reset, 0);
  if (config_.auto_thermal_throttle) {
    hw_.mmio.update32(sumo::kCgSclkDpmCtrl5, sumo::kCgSclkDpmCtrl5_TtTp.mask() | sumo::kCgSclkDpmCtrl5_TtTu.mask(),
                      place_up(sumo_dpm::kTtp, config_.xclk_10khz, 16, sumo::kCgSclkDpmCtrl5_TtTp, sumo::kCgSclkDpmCtrl5_TtTu));
    hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, sumo::kCgSclkDpmCtrl3_GnbTt.mask() | sumo::kCgSclkDpmCtrl3_GnbThermthro.mask(),
                      sumo::kCgSclkDpmCtrl3_GnbTt.place(config_.htc_celsius + sumo_dpm::kThermalOffset));
  }
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl4, sumo::kCgSclkDpmCtrl4_DcHdc.mask() | sumo::kCgSclkDpmCtrl4_DcHu.mask(),
                    place_up(sumo_dpm::kDcHto, config_.xclk_10khz, 14, sumo::kCgSclkDpmCtrl4_DcHdc, sumo::kCgSclkDpmCtrl4_DcHu));
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl5, sumo::kCgSclkDpmCtrl5_SclkFstateBootup.mask(), 0);
  voltage_scaling(true);
  hw_.mmio.write32(sumo::kCgSsp, place_up(sumo_dpm::kSst, config_.xclk_10khz, 16, sumo::kCgSsp_Sst, sumo::kCgSsp_Sstu));
  hw_.mmio.write32(sumo::kCgFtv, sumo_dpm::kVoltageChangeTiming);
  const uint32_t cnb = sumo::kCgSclkDpmCtrl3_CnbThermthroMaskSclk.mask();
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, cnb, cnb);
  const uint32_t start = sumo::kCgSclkDpmCtrl3_DpmSclkEnable.mask();
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, start, start);
  enabled_ = true;
  current_ = boot;
  const bool entered = wait_level_0();
  if (config_.sclk_deep_sleep) {
    // Deep sleep: R_DIS off, HS 1. DEEP_SLEEP_CNTL2 ends with only its INOUT_C bits kept and 0xF ORed in: the driver sets LB_UFP_EN and
    // then masks with INOUT_C_MASK, which clears it again (the written value is reproduced here).
    uint32_t cntl = hw_.mmio.read32(sumo::kDeepSleepCntl);
    uint32_t cntl2 = hw_.mmio.read32(sumo::kDeepSleepCntl2);
    cntl = (cntl & ~(sumo::kDeepSleepCntl_RDis.mask() | sumo::kDeepSleepCntl_Hs.mask())) | sumo::kDeepSleepCntl_Hs.place(1);
    cntl2 = (cntl2 & sumo::kDeepSleepCntl2_InoutC.mask()) | sumo::kDeepSleepCntl2_InoutC.place(0xF);
    hw_.mmio.write32(sumo::kDeepSleepCntl2, cntl2);
    hw_.mmio.write32(sumo::kDeepSleepCntl, cntl);
  }
  const bool boosted = !config_.boost.enabled || boost_timer();
  if (!entered) [[unlikely]] return SumoDpmStatus::NotEntered;
  if (!boosted) [[unlikely]] return SumoDpmStatus::SmuFailed;
  return SumoDpmStatus::Ok;
}

SumoDpmStatus AmdEvergreenSumoDpm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return SumoDpmStatus::NotEnabled;
  bool ok = true;
  if (config_.gfx_clock_gating) {
    hw_.mmio.update32(sumo::kCgGit, sumo::kCgGit_CgGicst.mask(),
                      sumo::kCgGit_CgGicst.place(calculate_u_and_p(sumo_dpm::kGicst, config_.xclk_10khz, 16).p));
    // GRSD: PHC 64 does not fit the 5-bit PHC field; the value is written unmasked (bit 6 set), as the driver's macros do.
    const UAndP up = calculate_u_and_p(1, config_.xclk_10khz, 14);
    hw_.mmio.write32(sumo::kCgGcoor, (sumo_dpm::kGrs << sumo::kCgGcoor_Phc.shift) | sumo::kCgGcoor_Sdc.place(up.p) |
                                         sumo::kCgGcoor_Su.place(up.u));
  }
  if (config_.gfx_power_gating) ok = power_gating_init();
  if (config_.mg_clock_gating) mg_clock_gating(true);
  if (config_.gfx_clock_gating) gfx_clock_gating(true);
  if (config_.gfx_power_gating) gfx_power_gating(true);
  return ok ? SumoDpmStatus::Ok : SumoDpmStatus::SmuFailed;
}

SumoDpmStatus AmdEvergreenSumoDpm::disable() {
  kernel::ScopedMutex guard(lock_);
  if ((hw_.mmio.read32(sumo::kCgSclkDpmCtrl3) & sumo::kCgSclkDpmCtrl3_DpmSclkEnable.mask()) == 0) [[unlikely]] {
    enabled_ = false;
    return SumoDpmStatus::NotEnabled;
  }
  if (config_.gfx_clock_gating) gfx_clock_gating(false);
  if (config_.gfx_power_gating) gfx_power_gating(false);
  if (config_.mg_clock_gating) mg_clock_gating(false);
  if (config_.sclk_deep_sleep) hw_.mmio.update32(sumo::kDeepSleepCntl, sumo::kDeepSleepCntl_EnableDs.mask(), 0);
  hw_.mmio.write32(sumo::kCgFtv, 0);
  const bool entered = wait_level_0();
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, sumo::kCgSclkDpmCtrl3_DpmSclkEnable.mask(), 0);
  voltage_scaling(false);
  enabled_ = false;
  current_ = SumoState();
  current_.count = 1;
  current_.levels[0] = config_.boot;
  return entered ? SumoDpmStatus::Ok : SumoDpmStatus::NotEntered;
}

bool AmdEvergreenSumoDpm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

SumoDpmStatus AmdEvergreenSumoDpm::set_state(const SumoState& state) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return SumoDpmStatus::NotEnabled;
  if (state.count == 0 || state.count > sumo_dpm::kLevels) [[unlikely]] return SumoDpmStatus::BadLevels;
  for (uint32_t i = 0; i < state.count; ++i) {
    if (!level_ok(state.levels[i])) [[unlikely]] return SumoDpmStatus::BadLevels;
  }
  const bool boost = state.boost && config_.boost.enabled;
  // Every divider first, so that a clock without one changes nothing.
  uint32_t dividers[sumo_dpm::kLevels] = {};
  for (uint32_t i = 0; i < state.count; ++i) {
    if (!divider(state.levels[i].sclk_10khz, &dividers[i])) [[unlikely]] return SumoDpmStatus::NoDivider;
  }
  uint32_t boost_divider = 0;
  if (boost && !divider(config_.boost.sclk_10khz, &boost_divider)) [[unlikely]] return SumoDpmStatus::NoDivider;
  SumoState next = state;
  next.boost = boost;
  const SumoState old = current_;
  const bool uvd_change = next.vclk_10khz != old.vclk_10khz || next.dclk_10khz != old.dclk_10khz;
  SumoDpmStatus uvd = SumoDpmStatus::Ok;
  if (uvd_change && next.top_sclk() < old.top_sclk()) uvd = uvd_clocks(next);
  if (config_.boost.enabled) boost_enable(false);
  if (old.force_nbps1 && !next.force_nbps1) notify_alt_vddnb(false, false);
  // Level 0 forced and waited for.
  level_valid(0, true);
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, sumo::kCgSclkDpmCtrl3_ForceSclkState.mask(), 0);
  bool forced = force_mode_on();
  bool entered = wait_level_0();
  for (uint32_t i = 0; i < next.count; ++i) {
    program_level(next.levels[i], i, dividers[i]);
    level_valid(i, true);
  }
  for (uint32_t i = next.count; i < old.count; ++i) level_valid(i, false);
  if (boost) program_level(boost_level(next), sumo_dpm::kBoostLevel, boost_divider);
  // WL: the top level's bit, and the boost level's.
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl4, kWlMask, (1u << (next.count - 1)) | (boost ? 1u << sumo_dpm::kBoostLevel : 0u));
  write_bsp(next);
  write_at(next);
  if (!config_.nbps_policy_disabled) {
    const uint32_t nbps1 = sumo::kCgSclkDpmCtrl3_ForceNbPstate1.mask();
    hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, nbps1, next.force_nbps1 ? nbps1 : 0);
  }
  // Release the forced level, take and release the forced mode once more.
  const uint32_t force_en = sumo::kCgSclkDpmCtrl3_ForceSclkStateEn.mask();
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, force_en, 0);
  forced = force_mode_on() && forced;
  hw_.mmio.update32(sumo::kCgSclkDpmCtrl3, force_en, 0);
  if (!old.force_nbps1 && next.force_nbps1) notify_alt_vddnb(true, true);
  if (boost) boost_enable(true);
  if (uvd_change && next.top_sclk() >= old.top_sclk()) uvd = uvd_clocks(next);
  current_ = next;
  if (!entered) [[unlikely]] return SumoDpmStatus::NotEntered;
  if (!forced) [[unlikely]] return SumoDpmStatus::NotForced;
  return uvd;
}

SumoDpmStatus AmdEvergreenSumoDpm::set_thermal_range(int32_t min_millicelsius, int32_t max_millicelsius) {
  kernel::ScopedMutex guard(lock_);
  int32_t low = 0, high = 255 * 1000;
  if (low < min_millicelsius) low = min_millicelsius;
  if (high > max_millicelsius) high = max_millicelsius;
  if (high < low) [[unlikely]] return SumoDpmStatus::BadThermalRange;
  const uint32_t inth = sumo_dpm::kThermalOffset + static_cast<uint32_t>(high / 1000);
  const uint32_t intl = sumo_dpm::kThermalOffset + static_cast<uint32_t>(low / 1000);
  // INTH bits 15:8, INTL bits 23:16 (the high temperature + 49 can exceed 8 bits; the field keeps its low byte, as the driver's macro).
  hw_.mmio.update32(sumo::kCgThermalInt, sumo::kCgThermalInt_DigThermInthMask, (inth << 8) & sumo::kCgThermalInt_DigThermInthMask);
  hw_.mmio.update32(sumo::kCgThermalInt, sumo::kCgThermalInt_DigThermIntlMask, (intl << 16) & sumo::kCgThermalInt_DigThermIntlMask);
  return SumoDpmStatus::Ok;
}

uint32_t AmdEvergreenSumoDpm::current_sclk() {
  kernel::ScopedMutex guard(lock_);
  const uint32_t index = sumo::kTargetAndCurrentProfileIndex_CurrIndex.take(hw_.mmio.read32(sumo::kTargetAndCurrentProfileIndex));
  if (index == sumo_dpm::kBoostLevel) return current_.boost ? config_.boost.sclk_10khz : 0;
  return index < current_.count ? current_.levels[index].sclk_10khz : 0;
}

SumoState AmdEvergreenSumoDpm::current() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}

uint32_t AmdEvergreenSumoDpm::firmware_version() const {
  kernel::ScopedMutex guard(lock_);
  return firmware_;
}

}  // namespace hardware::amd_evergreen

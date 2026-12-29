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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace tn = reg::tn;
namespace sumo = reg::sumo;
using amd_radeon::IndexSpace;

constexpr uint32_t kMaxClock = 0xFFFFFF;
constexpr uint32_t kMaxVid = 0x7F;

uint32_t block(uint32_t base, uint32_t index) { return base + index * tn_dpm::kLevelStride; }

}  // namespace

UAndP calculate_u_and_p(uint32_t i, uint32_t r, uint32_t b) {
  const uint64_t ic = uint64_t{i} * r / 100;
  const uint64_t shifted = b >= 64 ? 0 : ic >> b;
  const uint32_t bits = shifted == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(shifted));
  UAndP out;
  out.u = (bits + 1) / 2;
  const uint64_t p = out.u >= 32 ? 0 : ic >> (2 * out.u);
  out.p = p > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(p);
  return out;
}

uint8_t tn_display_watermark(uint32_t level, uint32_t level_count, uint32_t sclk_10khz) {
  if (level_count <= 1) return 0;
  if (level_count == 2) return level == 0 ? 0 : 1;
  return level == 0 || sclk_10khz < tn_dpm::kDisplayWmSclk ? 0 : 1;
}

uint8_t tn_sleep_divider_id(uint32_t sclk_10khz, uint32_t min_sclk_in_sr_10khz, bool deep_sleep) {
  const uint32_t minimum = min_sclk_in_sr_10khz > tn_dpm::kMinimumEngineClock ? min_sclk_in_sr_10khz : tn_dpm::kMinimumEngineClock;
  if (sclk_10khz < minimum || !deep_sleep) return 0;
  uint8_t id = tn_dpm::kMaxDeepSleepDividerId;
  while (id > 0 && (sclk_10khz >> id) < minimum) --id;
  return id;
}

uint32_t TnNbPstates::register_value() const {
  return tn::kNbPstateConfig_Dpm0pgnbpslo.place(dpm0_pg_lo) | tn::kNbPstateConfig_Dpm0pgnbpshi.place(dpm0_pg_hi) |
         tn::kNbPstateConfig_Dpmxnbpslo.place(dpmx_lo) | tn::kNbPstateConfig_Dpmxnbpshi.place(dpmx_hi);
}

TnNbPstates tn_nb_pstates(bool battery_or_video, bool force_high) {
  TnNbPstates out;
  if (!battery_or_video) return out;
  out.top_level_gnb_slow_off = true;
  if (force_high) {
    out.dpm0_pg_lo = 2, out.dpm0_pg_hi = 1, out.dpmx_lo = 2, out.dpmx_hi = 2;
  } else {
    out.dpm0_pg_lo = 3, out.dpm0_pg_hi = 1, out.dpmx_lo = 3, out.dpmx_hi = 2;
  }
  return out;
}

uint32_t tn_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays, uint32_t window_size) {
  const uint64_t mhz = default_dispclk_10khz / 100;
  const uint32_t window = window_size > 32 ? 32 : window_size;
  // 14213 x mhz^2 fits 64 bits for any 24-bit clock (mhz <= 167772); the display count could take it past, so saturate.
  uint64_t product = 0;
  if (__builtin_mul_overflow(tn_dpm::kDcCacFactor * mhz * mhz, uint64_t{active_displays}, &product)) [[unlikely]] {
    product = ~uint64_t{0};
  }
  const uint64_t value = product >> (32 - window);
  return value > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(value);
}

uint32_t tn_ttt_value(uint32_t htc_celsius, uint32_t hysteresis) {
  const uint32_t high = htc_celsius + tn_dpm::kThermalOffset;
  const uint32_t low = hysteresis > high ? 0 : high - hysteresis;
  return tn::kSmuSclkDpmTtt_Ht.place(high * 8) | tn::kSmuSclkDpmTtt_Lt.place(low * 8);
}

bool tn_sclk_dpm_interval(uint32_t xclk_10khz, uint32_t pm_tp, uint32_t* interval) {
  if (pm_tp == 0) [[unlikely]] return false;
  const UAndP up = calculate_u_and_p(tn_dpm::kIntervalValue, xclk_10khz, tn_dpm::kIntervalPrescale);
  const uint64_t value = (uint64_t{up.p} + pm_tp - 1) / pm_tp;
  if (value > tn::kPmICntl1_SclkDpm.take(~0u)) [[unlikely]] return false;   // would not fit the 8-bit field
  *interval = static_cast<uint32_t>(value);
  return true;
}

const char* tn_dpm_status_name(TnDpmStatus status) {
  switch (status) {
    case TnDpmStatus::Ok: return "ok";
    case TnDpmStatus::AlreadyEnabled: return "DPM already enabled";
    case TnDpmStatus::NotEnabled: return "DPM not enabled";
    case TnDpmStatus::BadLevels: return "bad levels";
    case TnDpmStatus::NoDivider: return "no engine PLL divider";
    case TnDpmStatus::NoInterval: return "no sclk DPM interval";
    case TnDpmStatus::MutexTimeout: return "SMU mutex not granted";
    case TnDpmStatus::SmuFailed: return "SMU message failed";
    case TnDpmStatus::NotEntered: return "DPM did not start";
  }
  return "?";
}

uint32_t AmdEvergreenTrinityDpm::smc_read(uint32_t reg) { return hw_.windows.indexed_read(IndexSpace::Smc, reg); }

void AmdEvergreenTrinityDpm::smc_update(uint32_t reg, uint32_t mask, uint32_t value) {
  (void)hw_.windows.indexed_update(IndexSpace::Smc, reg, mask, value & mask);
}

TnDpmStatus AmdEvergreenTrinityDpm::message(uint32_t id) {
  return tn_smu_message(hw_, id) == TnSmuResult::Ok ? TnDpmStatus::Ok : TnDpmStatus::SmuFailed;
}

TnDpmStatus AmdEvergreenTrinityDpm::message(uint32_t id, uint32_t argument) {
  return tn_smu_message_with_argument(hw_, id, argument) == TnSmuResult::Ok ? TnDpmStatus::Ok : TnDpmStatus::SmuFailed;
}

TnDpmStatus AmdEvergreenTrinityDpm::level_values(const TnLevel& level, uint32_t index, uint32_t count, const TnNbPstates& nb,
                                                 TnLevelValues* out) {
  if (level.sclk_10khz == 0 || level.sclk_10khz > kMaxClock || level.vid > kMaxVid || index >= count) [[unlikely]] {
    return TnDpmStatus::BadLevels;
  }
  uint32_t divider = 0, pd_divider = 0;
  if (!pll_.engine_post_divider(level.sclk_10khz, &divider) || !pll_.engine_post_divider(level.sclk_10khz / 2, &pd_divider)) [[unlikely]] {
    return TnDpmStatus::NoDivider;
  }
  TnLevelValues v;
  v.divider = static_cast<uint8_t>(divider);
  v.pd_divider = static_cast<uint8_t>(pd_divider);
  v.vid = level.vid;
  v.ds_divider = tn_sleep_divider_id(level.sclk_10khz, config_.min_sclk_in_sr_10khz, config_.deep_sleep);
  v.ss_divider = v.ds_divider;
  v.display_wm = tn_display_watermark(index, count, level.sclk_10khz);
  v.vce_wm = tn_vce_watermark(level.sclk_10khz);
  const bool top = index + 1 == count;
  v.gnb_slow = level.gnb_slow && !(top && nb.top_level_gnb_slow_off) ? 1 : 0;
  v.force_nbps1 = level.force_nbps1 ? 1 : 0;
  v.at = tn_dpm::kDefaultAt;
  *out = v;
  return TnDpmStatus::Ok;
}

TnDpmStatus AmdEvergreenTrinityDpm::program_level(uint32_t index, const TnLevelValues& v) {
  if (index >= tn_dpm::kLevels) [[unlikely]] return TnDpmStatus::BadLevels;
  smc_update(block(tn::kSmuSclkDpmState0Cntl0, index),
             tn::kSmuSclkDpmState0Cntl0_ClkDivider.mask() | tn::kSmuSclkDpmState0Cntl0_Vid.mask() |
                 tn::kSmuSclkDpmState0Cntl0_Lvrt.mask(),
             tn::kSmuSclkDpmState0Cntl0_ClkDivider.place(v.divider) | tn::kSmuSclkDpmState0Cntl0_Vid.place(v.vid));
  smc_update(block(tn::kSmuSclkDpmState0PgCntl, index), tn::kSmuSclkDpmState0PgCntl_PdSclkDivider.mask(),
             tn::kSmuSclkDpmState0PgCntl_PdSclkDivider.place(v.pd_divider));
  smc_update(block(tn::kSmuSclkDpmState0Cntl1, index),
             tn::kSmuSclkDpmState0Cntl1_DsDiv.mask() | tn::kSmuSclkDpmState0Cntl1_DsShDiv.mask() |
                 tn::kSmuSclkDpmState0Cntl1_DisplayWm.mask() | tn::kSmuSclkDpmState0Cntl1_VceWm.mask(),
             tn::kSmuSclkDpmState0Cntl1_DsDiv.place(v.ds_divider) | tn::kSmuSclkDpmState0Cntl1_DsShDiv.place(v.ss_divider) |
                 tn::kSmuSclkDpmState0Cntl1_DisplayWm.place(v.display_wm) | tn::kSmuSclkDpmState0Cntl1_VceWm.place(v.vce_wm));
  smc_update(block(tn::kSmuSclkDpmState0Cntl3, index),
             tn::kSmuSclkDpmState0Cntl3_GnbSlow.mask() | tn::kSmuSclkDpmState0Cntl3_ForceNbps1.mask(),
             tn::kSmuSclkDpmState0Cntl3_GnbSlow.place(v.gnb_slow) | tn::kSmuSclkDpmState0Cntl3_ForceNbps1.place(v.force_nbps1));
  smc_update(block(tn::kSmuSclkDpmState0At, index), tn::kSmuSclkDpmState0At_At.mask(), tn::kSmuSclkDpmState0At_At.place(v.at));
  values_[index] = v;
  return TnDpmStatus::Ok;
}

void AmdEvergreenTrinityDpm::set_level_valid(uint32_t index, bool valid) {
  smc_update(block(tn::kSmuSclkDpmState0Cntl0, index), tn::kSmuSclkDpmState0Cntl0_StateValid.mask(),
             tn::kSmuSclkDpmState0Cntl0_StateValid.place(valid ? 1 : 0));
}

TnDpmStatus AmdEvergreenTrinityDpm::enable(const TnDpmConfig& config, const TnLevel& boot) {
  kernel::ScopedMutex guard(lock_);
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  if (tn::kSmuSclkDpmCntl_SclkDpmEn.take(smc_read(tn::kSmuSclkDpmCntl)) != 0) [[unlikely]] return TnDpmStatus::AlreadyEnabled;
  config_ = config;
  // Boot state: level 0 the only valid one.
  TnLevelValues values;
  TnDpmStatus status = level_values(boot, 0, 1, TnNbPstates{}, &values);
  if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  status = program_level(0, values);
  if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  set_level_valid(0, true);
  for (uint32_t i = 1; i < tn_dpm::kLevels; ++i) set_level_valid(i, false);
  boot_ = boot;
  levels_ = 1;
  // VC, then start the activity monitor.
  hw_.mmio.write32(sumo::kCgFtv, tn_dpm::kVoltageChangeTiming);
  const uint32_t am_reset = tn::kSclkPwrmgtCntl_ResetSclkCnt.mask() | tn::kSclkPwrmgtCntl_ResetBusyCnt.mask();
  hw_.mmio.write32(tn::kSclkPwrmgtCntl, hw_.mmio.read32(tn::kSclkPwrmgtCntl) & ~am_reset);
  if (config.auto_thermal_throttle) {
    smc_update(tn::kSmuSclkDpmTtt, tn::kSmuSclkDpmTtt_Ht.mask() | tn::kSmuSclkDpmTtt_Lt.mask(),
               tn_ttt_value(config.htc_celsius, config.htc_hysteresis));
    smc_update(tn::kSmuSclkDpmTtCntl, tn::kSmuSclkDpmTtCntl_SclkTtEn.mask(), tn::kSmuSclkDpmTtCntl_SclkTtEn.place(1));
  }
  uint32_t interval = 0;
  if (!tn_sclk_dpm_interval(config.xclk_10khz, smc_read(tn::kPmTp), &interval)) [[unlikely]] return TnDpmStatus::NoInterval;
  smc_update(tn::kPmICntl1, tn::kPmICntl1_SclkDpm.mask(), tn::kPmICntl1_SclkDpm.place(interval));
  // Start.
  smc_update(tn::kSmuSclkDpmCntl,
             tn::kSmuSclkDpmCntl_SclkDpmEn.mask() | tn::kSmuSclkDpmCntl_SclkDpmBootState.mask() |
                 tn::kSmuSclkDpmCntl_VoltageChgEn.mask(),
             tn::kSmuSclkDpmCntl_SclkDpmEn.place(1) | tn::kSmuSclkDpmCntl_VoltageChgEn.place(1));
  hw_.mmio.write32(tn::kGeneralPwrmgt, hw_.mmio.read32(tn::kGeneralPwrmgt) | tn::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  hw_.mmio.write32(tn::kCgCgVoltageCntl, hw_.mmio.read32(tn::kCgCgVoltageCntl) & ~tn::kCgCgVoltageCntl_En.mask());
  enabled_ = true;
  bapm_ = config.subsystem_vendor == tn_dpm::kBapmVendor;
  status = message(smu::kMsgDpmConfig, 1);
  // Wait for DYNAMIC_PM_EN, then for the target and the current level to be 0.
  const uint32_t target = tn::kTargetAndCurrentProfileIndex_TargetState.mask();
  const uint32_t current = tn::kTargetAndCurrentProfileIndex_CurrentState.mask();
  const uint32_t dynamic = tn::kSclkPwrmgtCntl_DynamicPmEn.mask();
  bool entered = hw_.mmio.poll32(tn::kSclkPwrmgtCntl, dynamic, dynamic, hw_.time, defs::kUsecTimeout, 1);
  entered = hw_.mmio.poll32(tn::kTargetAndCurrentProfileIndex, target, 0, hw_.time, defs::kUsecTimeout, 1) && entered;
  entered = hw_.mmio.poll32(tn::kTargetAndCurrentProfileIndex, current, 0, hw_.time, defs::kUsecTimeout, 1) && entered;
  const TnDpmStatus bapm_off = message(smu::kMsgDisableBapm);
  if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  if (!entered) [[unlikely]] return TnDpmStatus::NotEntered;
  return bapm_off;
}

TnDpmStatus AmdEvergreenTrinityDpm::disable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  const TnDpmStatus bapm_off = message(smu::kMsgDisableBapm);
  hw_.mmio.write32(tn::kCgCgVoltageCntl, hw_.mmio.read32(tn::kCgCgVoltageCntl) | tn::kCgCgVoltageCntl_En.mask());
  smc_update(tn::kSmuSclkDpmCntl, tn::kSmuSclkDpmCntl_SclkDpmEn.mask() | tn::kSmuSclkDpmCntl_VoltageChgEn.mask(), 0);
  const TnDpmStatus config_off = message(smu::kMsgDpmConfig, 0);
  enabled_ = false;
  // The boot level again, alone.
  TnLevelValues values;
  TnDpmStatus status = level_values(boot_, 0, 1, TnNbPstates{}, &values);
  if (status == TnDpmStatus::Ok) status = program_level(0, values);
  set_level_valid(0, true);
  for (uint32_t i = 1; i < tn_dpm::kLevels; ++i) set_level_valid(i, false);
  levels_ = 1;
  if (bapm_off != TnDpmStatus::Ok) [[unlikely]] return bapm_off;
  if (config_off != TnDpmStatus::Ok) [[unlikely]] return config_off;
  return status;
}

bool AmdEvergreenTrinityDpm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

TnDpmStatus AmdEvergreenTrinityDpm::set_state(const TnLevel* levels, uint32_t count, bool battery_or_video, bool force_high) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  if (levels == nullptr || count == 0 || count > tn_dpm::kLevels) [[unlikely]] return TnDpmStatus::BadLevels;
  const TnNbPstates nb = tn_nb_pstates(battery_or_video, force_high);
  // Every level's values first, so that a bad level changes nothing.
  TnLevelValues values[tn_dpm::kLevels];
  for (uint32_t i = 0; i < count; ++i) {
    const TnDpmStatus status = level_values(levels[i], i, count, nb, &values[i]);
    if (status != TnDpmStatus::Ok) [[unlikely]] return status;
  }
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  TnDpmStatus result = message(smu::kMsgDpmForceState, 0);
  for (uint32_t i = 0; i < count; ++i) {
    (void)program_level(i, values[i]);
    set_level_valid(i, true);
  }
  for (uint32_t i = count; i < levels_; ++i) set_level_valid(i, false);
  levels_ = count;
  smc_update(tn::kNbPstateConfig,
             tn::kNbPstateConfig_Dpm0pgnbpslo.mask() | tn::kNbPstateConfig_Dpm0pgnbpshi.mask() |
                 tn::kNbPstateConfig_Dpmxnbpslo.mask() | tn::kNbPstateConfig_Dpmxnbpshi.mask(),
             nb.register_value());
  const TnDpmStatus unforce = message(smu::kMsgNoForcedLevel);
  if (result == TnDpmStatus::Ok) result = unforce;
  return result;
}

TnDpmStatus AmdEvergreenTrinityDpm::set_power_source(bool on_ac) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return TnDpmStatus::NotEnabled;
  if (!bapm_) return TnDpmStatus::Ok;
  TnSmuMutexGuard smu(hw_);
  if (!smu.held()) [[unlikely]] return TnDpmStatus::MutexTimeout;
  return message(on_ac ? smu::kMsgEnableBapm : smu::kMsgDisableBapm);
}

void AmdEvergreenTrinityDpm::update_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t window = tn::kGpuCacAvrgCntl_WindowSize.take(smc_read(tn::kGpuCacAvrgCntl));
  hw_.windows.indexed_write(IndexSpace::Smc, tn::kDcCacValue, tn_dc_cac(default_dispclk_10khz, active_displays, window));
}

uint32_t AmdEvergreenTrinityDpm::level_count() const {
  kernel::ScopedMutex guard(lock_);
  return levels_;
}

TnLevelValues AmdEvergreenTrinityDpm::level(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < tn_dpm::kLevels ? values_[index] : TnLevelValues{};
}

}  // namespace hardware::amd_evergreen

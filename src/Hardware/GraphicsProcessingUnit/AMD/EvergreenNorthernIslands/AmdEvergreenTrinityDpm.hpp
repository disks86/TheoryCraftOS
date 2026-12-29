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

// Trinity/Richland (Aruba) hardware DPM, docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.4: the engine levels in SMC space (the
// eight SMU_SCLK_DPM_STATE_i blocks), the level rules (display and VCE watermarks, deep-sleep dividers, GNB slow, NB P-states), the
// DC CAC estimate, the thermal throttle thresholds, the sclk DPM interval, and the enable / disable / state-change order over the SMU
// (AmdEvergreenSmu: the mutex and the messages).
//
// The caller gives each level its engine clock and its 7-bit VID: the 2-bit voltage index of the PowerPlay clock info is turned into a
// VID through the IntegratedSystemInfo VID mapping table, which the document does not describe (open gap of the status file, K12).
//
// Thread safety: every public call of AmdEvergreenTrinityDpm takes one mutex; the SMU mutex is held around the sequences that the
// document puts under it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_evergreen {

namespace tn_dpm {
inline constexpr uint32_t kLevels = 8;                       // SMU_SCLK_DPM_STATE_0 .. 7
inline constexpr uint32_t kLevelStride = 0x20;
inline constexpr uint32_t kVoltageChangeTiming = 0x00C00033; // the VC value (CG_FTV)
inline constexpr uint8_t kDefaultAt = 30;
inline constexpr uint32_t kIntervalValue = 400;              // the u/p input of the sclk DPM interval
inline constexpr uint32_t kIntervalPrescale = 16;
inline constexpr uint32_t kDisplayWmSclk = 30000;            // 10 kHz: levels at or above it get DISPLAY_WM 1 (three levels or more)
inline constexpr uint32_t kVceWmSclk = 20000;                // levels below it get VCE_WM 1
inline constexpr uint32_t kMinimumEngineClock = 800;         // 10 kHz: the lowest clock a deep-sleep divider may give
inline constexpr uint8_t kMaxDeepSleepDividerId = 5;
inline constexpr uint32_t kThermalOffset = 49;               // the SMU's temperature scale: degrees C + 49, in 1/8 degree for TTT
inline constexpr uint32_t kDcCacFactor = 14213;
inline constexpr uint16_t kBapmVendor = 0x1462;              // BAPM is on by default only for this subsystem vendor
}  // namespace tn_dpm

// The common RV6xx u/p helper: ic = i x r / 100, bc = the number of bits of ic >> b, u = (bc + 1) / 2, p = ic / 4^u.
struct UAndP {
  uint32_t u = 0, p = 0;
};
UAndP calculate_u_and_p(uint32_t i, uint32_t r, uint32_t b);

// 15.7.4 adjust rules.
uint8_t tn_display_watermark(uint32_t level, uint32_t level_count, uint32_t sclk_10khz);
inline uint8_t tn_vce_watermark(uint32_t sclk_10khz) { return sclk_10khz < tn_dpm::kVceWmSclk ? 1 : 0; }
// The deep-sleep (and sleep) divider id: the largest id <= 5 whose divider (1 << id) keeps the clock at or above the minimum (and the
// minimum self-refresh clock, when larger); 0 for a clock below the minimum or with deep sleep off.
uint8_t tn_sleep_divider_id(uint32_t sclk_10khz, uint32_t min_sclk_in_sr_10khz, bool deep_sleep);

// NB_PSTATE_CONFIG (15.7.4 "NB P-states").
struct TnNbPstates {
  uint8_t dpm0_pg_lo = 1, dpm0_pg_hi = 0, dpmx_lo = 2, dpmx_hi = 1;
  bool top_level_gnb_slow_off = false;   // battery / HD / SD video: the top level's GNB slow is 0
  uint32_t register_value() const;
};
TnNbPstates tn_nb_pstates(bool battery_or_video, bool force_high);

// DC_CAC_VALUE: 14213 x dispclk(MHz)^2 x displays >> (32 - window). `default_dispclk_10khz` is the default display clock. A window size
// above 32 (the field is 8 bits) is clamped to 32.
uint32_t tn_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays, uint32_t window_size);

// SMU_SCLK_DPM_TTT: HT = (HTC + 49) x 8, LT = (HTC + 49 - hysteresis) x 8 (hysteresis above HTC + 49 gives LT 0).
uint32_t tn_ttt_value(uint32_t htc_celsius, uint32_t hysteresis);

// PM_I_CNTL_1.SCLK_DPM = ceil(p / PM_TP) with p from calculate_u_and_p(400, xclk, 16). False for PM_TP 0 (nothing to divide by) and
// for a result above the 8-bit field (the driver would OR it into the bits above).
[[nodiscard]] bool tn_sclk_dpm_interval(uint32_t xclk_10khz, uint32_t pm_tp, uint32_t* interval);

// One level as the caller gives it.
struct TnLevel {
  uint32_t sclk_10khz = 0;
  uint8_t vid = 0;                // 7-bit VID
  bool gnb_slow = true;           // the PowerPlay state allows GNB slow
  bool force_nbps1 = false;
};

// The values written into one SMU_SCLK_DPM_STATE_i block.
struct TnLevelValues {
  uint8_t divider = 0, pd_divider = 0, vid = 0, ds_divider = 0, ss_divider = 0;
  uint8_t display_wm = 0, vce_wm = 0, gnb_slow = 0, force_nbps1 = 0, at = tn_dpm::kDefaultAt;
};

struct TnDpmConfig {
  uint32_t xclk_10khz = 0;           // the crystal clock
  bool auto_thermal_throttle = true;
  uint32_t htc_celsius = 0, htc_hysteresis = 0;   // IntegratedSystemInfo's HTC limit and hysteresis
  uint16_t subsystem_vendor = 0;
  bool deep_sleep = true;
  uint32_t min_sclk_in_sr_10khz = 0;
};

enum class TnDpmStatus : uint8_t {
  Ok,
  AlreadyEnabled,    // SCLK_DPM_EN was set before enable
  NotEnabled,        // a state change or BAPM change before enable
  BadLevels,         // no level, more than eight, a clock of 0 or above 24 bits, a VID above 7 bits
  NoDivider,         // ComputeMemoryEnginePLL failed for a level's clock (that level not changed)
  NoInterval,        // PM_TP read 0, or the interval does not fit SCLK_DPM
  MutexTimeout,      // the SMU never granted its mutex
  SmuFailed,         // a message failed, was unknown, or got no answer
  NotEntered,        // DPM did not come up (DYNAMIC_PM_EN, or the target/current level 0) within usec_timeout
};
const char* tn_dpm_status_name(TnDpmStatus status);

class AmdEvergreenTrinityDpm {
 public:
  AmdEvergreenTrinityDpm(AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll) : hw_(hw), pll_(pll) {}

  // The values of `level` (index `index` of a state of `count` levels) as the adjust rules make them; the dividers come from the PLL.
  [[nodiscard]] TnDpmStatus level_values(const TnLevel& level, uint32_t index, uint32_t count, const TnNbPstates& nb,
                                         TnLevelValues* out);

  // The enable order of 15.7.4 with `boot` as level 0 (the only valid level), under the SMU mutex: refuse if DPM is on; boot state;
  // VC; start AM; TTT and ATT when configured; the sclk DPM interval; start (SCLK_DPM_EN, boot state 0, voltage change, GLOBAL_PWRMGT_EN,
  // CG_CG_VOLTAGE_CNTL.EN cleared, DPM_Config 1); wait; BAPM off.
  [[nodiscard]] TnDpmStatus enable(const TnDpmConfig& config, const TnLevel& boot);
  // Under the SMU mutex: BAPM off, CG_CG_VOLTAGE_CNTL.EN set, SCLK_DPM_EN and VOLTAGE_CHG_EN cleared, DPM_Config 0; the boot level is
  // programmed again as the only level.
  [[nodiscard]] TnDpmStatus disable();
  bool enabled() const;

  // A new state: level 0 forced, levels 0..n-1 programmed and made valid, the old state's other levels made invalid, NB_PSTATE_CONFIG
  // written, the forced level released (NoForcedLevel).
  [[nodiscard]] TnDpmStatus set_state(const TnLevel* levels, uint32_t count, bool battery_or_video, bool force_high);

  // Battery/AC: BAPM on for AC, off on battery, when BAPM is enabled for the board (subsystem vendor 0x1462). Ok and nothing sent for
  // any other board.
  [[nodiscard]] TnDpmStatus set_power_source(bool on_ac);
  // DC_CAC_VALUE from the display configuration (the window from GPU_CAC_AVRG_CNTL).
  void update_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays);

  uint32_t level_count() const;
  TnLevelValues level(uint32_t index) const;

 private:
  [[nodiscard]] TnDpmStatus program_level(uint32_t index, const TnLevelValues& values);
  void set_level_valid(uint32_t index, bool valid);
  [[nodiscard]] TnDpmStatus message(uint32_t id);
  [[nodiscard]] TnDpmStatus message(uint32_t id, uint32_t argument);
  uint32_t smc_read(uint32_t reg);
  void smc_update(uint32_t reg, uint32_t mask, uint32_t value);

  AmdEvergreenHardware& hw_;
  IAmdEvergreenEnginePll& pll_;
  mutable kernel::Mutex lock_;
  TnDpmConfig config_;
  TnLevel boot_;
  bool enabled_ = false;
  bool bapm_ = false;
  uint32_t levels_ = 0;
  TnLevelValues values_[tn_dpm::kLevels];
};

}  // namespace hardware::amd_evergreen

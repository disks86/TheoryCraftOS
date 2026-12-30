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

// Sumo, Sumo2 and Palm hardware DPM, docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.3 and 15.7.5: no SMC state table, the engine
// levels (0-4, and 7 for boost) live in CG registers:
//
// - per level: the engine post divider and valid bit in CG_SCLK_DPM_CTRL / _2 (four levels per register), the deep-sleep and
//   sleep-sleep dividers in CG_SCLK_DPM_CTRL_6 / _11 (3 bits per level), the 2-bit voltage index in CG_DPM_VOLTAGE_CNTL, "GNB slow" in
//   CG_SCLK_DPM_CTRL_3 (bit 23 + level), the activity threshold CG_AT_n, the behaviour-select CG_BSP_n and, with boost, the level's
//   TDP limit in the RCU_SclkDpmTdpLimit registers;
// - the state-independent set-up: TP (CG_FFCT_0..14), GIT, GRSD, TTP, TTT, the DC timeout, SSTP, VC, the CNB thermal override, deep
//   sleep, the boost timer, the ACPI level, graphics and medium-grain clock gating and graphics power gating (with the PG-init service
//   requests of AmdEvergreenSmu);
// - the enable, disable and state-change orders, the state adjust rules (sleep dividers, GNB slow, NB P-state 1, the thermal state,
//   the minimum engine clock), and the thermal interrupt range.
//
// Every engine divider comes from ATOM ComputeMemoryEnginePLL (IAmdEvergreenEnginePll); the UVD clocks of a state from the IGP UVD clock
// path (amd_radeon::IAmdRadeonUvdClocks). Every wait polls every 1 us up to usec_timeout; the radeon driver ignores their time-outs, this
// file carries the sequence to its end as the driver does and reports the first one.
//
// Thread safety: every public call of AmdEvergreenSumoDpm takes one mutex (the SMU has one request register).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_evergreen {

namespace sumo_dpm {
inline constexpr uint32_t kLevels = 5;                     // hardware levels 0..4
inline constexpr uint32_t kBoostLevel = 7;
inline constexpr uint32_t kRegisterLevels = 8;             // the valid bits of CG_SCLK_DPM_CTRL and _2
inline constexpr uint32_t kTrendCount = 15;                // CG_FFCT_0 .. 14
inline constexpr uint32_t kTrendFirst = 0x48, kTrendOther = 0x44;   // UTC and DTC of entry 0, and of the other 14
inline constexpr uint32_t kRatioR[kLevels] = {70, 70, 70, 70, 100};
inline constexpr uint32_t kRatioL[kLevels] = {0, 20, 20, 20, 20};
inline constexpr uint32_t kVoltageChangeTiming = 0x30033;  // VC (CG_FTV)
inline constexpr uint32_t kGicst = 19;                     // GIT: the u/p input with prescale 16
inline constexpr uint32_t kSst = 8;                        // SSTP: the u/p input with prescale 16
inline constexpr uint32_t kGrs = 256 * 25 / 100;           // GRSD PHC (64)
inline constexpr uint32_t kTtp = 1000;                     // TTP: the u/p input with prescale 16
inline constexpr uint32_t kDcHto = 100000;                 // DC timeout: the u/p input with prescale 14
inline constexpr uint32_t kGfxPowerGatingT = 100;          // CG_PWR_GATING_CNTL PGP/PGU: the u/p input with prescale 16
inline constexpr uint32_t kVoltageDropT = 1;               // CG_CG_VOLTAGE_CNTL PGP/PGU: the u/p input with prescale 16
inline constexpr uint32_t kScratch2 = 0x01B60A17;
inline constexpr uint32_t kThermalOffset = 49;             // the SMU's temperature scale: degrees C + 49
inline constexpr uint32_t kDefaultHtc = 203;               // IntegratedSystemInfo's ucHtcTmpLmt when it is 0
inline constexpr uint8_t kDefaultDsDivider = 5, kDefaultSsDivider = 4;   // the PowerPlay levels' dividers before the adjust rules
// Medium-grain clock gating: the bits of CG_CGTT_LOCAL_0 / _1 it owns, and the values for "off" (enable writes 0 into them).
inline constexpr uint32_t kMgcgLocal0Mask = 0xE5BFFFFF, kMgcgLocal1Mask = 0xEFFF07FF;
inline constexpr uint32_t kMgcgLocal0Off = 0xFFFFFFFF, kMgcgLocal1Off = 0xFFFFCFFF;
// PowerPlay classification bits the adjust rules read (AtomBios.PowerPlay.md).
inline constexpr uint16_t kClassUiMask = 0x0007, kClassUiBattery = 1, kClassUiPerformance = 5;
inline constexpr uint16_t kClassThermal = 0x0010, kClassUvd = 0x0400, kClassHd = 0x4000, kClassSd = 0x8000;
inline constexpr uint16_t kClass2Mvc = 0x0004;
}  // namespace sumo_dpm

// One engine level.
struct SumoLevel {
  uint32_t sclk_10khz = 0;
  uint8_t vddc_index = 0;      // the 2-bit voltage index (PowerPlay vddcIndex)
  uint8_t ds_divider = 0;      // deep-sleep divider id (0: off)
  uint8_t ss_divider = 0;      // sleep-sleep divider id (0: off)
  bool allow_gnb_slow = true;
  uint16_t tdp_limit = 0;      // 12 bits, used with boost
};

// A state as the engine runs it: the levels after the adjust rules.
struct SumoState {
  SumoLevel levels[sumo_dpm::kLevels];
  uint32_t count = 0;
  bool force_nbps1 = false;
  bool boost = false;
  bool uvd = false;            // a UVD state (graphics power gating rule on early Palm)
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
  uint32_t top_sclk() const { return count == 0 ? 0 : levels[count - 1].sclk_10khz; }
};

// A state as the PowerPlay table gives it.
struct SumoRequest {
  SumoLevel levels[sumo_dpm::kLevels];   // sclk, vddc_index and tdp_limit are read; the dividers and GNB slow come from the rules
  uint32_t count = 0;
  uint16_t classification = 0, classification2 = 0;
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
};

// The board's boost parameters (IntegratedSystemInfo crev 6/7).
struct SumoBoost {
  bool enabled = false;
  uint32_t sclk_10khz = 0;
  uint8_t vid_2bit = 0;
  uint16_t tdp_limit_boost = 0, tdp_limit_pg = 0, gnb_tdp_limit = 0;
  uint32_t boost_margin = 0, throttle_margin = 0;
};

struct SumoDpmConfig {
  uint32_t xclk_10khz = 0;                // the crystal clock
  SumoLevel boot;                         // boot sclk and boot NB voltage index; also the ACPI level
  uint32_t min_sclk_10khz = 0;            // IntegratedSystemInfo ulMinEngineClock (also the self-refresh minimum)
  // The valid engine clocks (IntegratedSystemInfo sAvail_SCLK, ascending): a level below the minimum is raised to the first entry at or
  // above it (the last entry when none is).
  uint32_t valid_sclk_10khz[sumo_dpm::kLevels] = {};
  uint32_t valid_sclk_count = 0;
  uint32_t htc_celsius = sumo_dpm::kDefaultHtc;   // auto-throttle temperature (IntegratedSystemInfo, 203 when it gives 0)
  bool auto_thermal_throttle = true;
  bool sclk_deep_sleep = true;
  bool gfx_clock_gating = true;
  bool mg_clock_gating = true;
  bool gfx_power_gating = true;           // the driver leaves it off on Palm
  bool no_gfx_power_gating_in_uvd = false;   // Palm with HW_REV < 3
  bool nbps_policy_disabled = false;      // GNB slow forced on and NB P-state 1 left alone
  SumoBoost boost;
};
// The configuration of a chip (Palm: no graphics power gating, the UVD rule from HW_REV) with the board values left 0.
SumoDpmConfig sumo_default_config(Family family, uint32_t hw_rev);

// 15.7.3 sleep dividers: ss from the self-refresh minimum, ds from 800; ds at most ss + 1; equal ids lower ss by one when it is above
// 1; either 0 makes both 0. Deep sleep off gives 0 / 0.
void sumo_sleep_dividers(uint32_t sclk_10khz, uint32_t sclk_in_sr_10khz, bool deep_sleep, uint8_t* ss, uint8_t* ds);

enum class SumoAdjustStatus : uint8_t { Ok, BadLevels };
// The adjust rules of 15.7.3. A thermal state is patched instead: one level at the current state's level 0 voltage, its clock capped at
// the current level 0 clock, with the dividers. `current` is the running state (null: the boot level).
[[nodiscard]] SumoAdjustStatus sumo_adjust_state(const SumoDpmConfig& config, const SumoRequest& request, const SumoState* current,
                                                 SumoState* out);

// Activity threshold of a level: m_a = asi x sclk / 100, CG_R = m_a x r / 100, CG_L = m_a x l / 100. `asi` is 65535 x 100 / top clock.
uint32_t sumo_activity_threshold(uint32_t asi, uint32_t sclk_10khz, uint32_t level);
// 65535 x 100 / the highest engine clock (0 for a clock of 0).
uint32_t sumo_asi(uint32_t top_sclk_10khz);

enum class SumoDpmStatus : uint8_t {
  Ok,
  AlreadyEnabled,     // DPM_SCLK_ENABLE was set before enable
  NotEnabled,         // a state change or late enable before enable
  BadLevels,          // no level, more than five, a clock of 0, a voltage index above 2 bits, a TDP limit above 12 bits
  NoDivider,          // ComputeMemoryEnginePLL failed for a clock (nothing written for the state)
  NotEntered,         // the current level did not reach 0 within usec_timeout
  NotForced,          // SCLK_OVERCLK_DETECT did not come up after the forced mode was set
  SmuFailed,          // a service request (PG init, boost timer) did not complete
  UvdClocksFailed,    // the UVD clocks of the new state could not be set (the engine state was still changed)
  BadThermalRange,    // the range is empty after clamping to 0 .. 255 degrees
};
const char* sumo_dpm_status_name(SumoDpmStatus status);

class AmdEvergreenSumoDpm {
 public:
  AmdEvergreenSumoDpm(AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll, amd_radeon::IAmdRadeonUvdClocks& uvd_clocks)
      : hw_(hw), pll_(pll), uvd_clocks_(uvd_clocks) {}

  // setup_asic: the ACPI level (CG_ACPI_CNTL divider of the boot clock, CG_ACPI_VOLTAGE_CNTL.ACPI_VOLTAGE_EN off), STATIC_PM_EN, and the
  // running SMU firmware (RCU_FW_VERSION). Keeps `config` for the calls below.
  [[nodiscard]] SumoDpmStatus setup(const SumoDpmConfig& config);
  // The enable order of 15.7.3 with the boot state: refuse if DPM is on; boot level 0 (WL cleared, levels 1-7 invalid); BSP; reset AM;
  // TP; boot AT; start AM; TTP and TTT (auto throttle); DC timeout; boot-up level 0; voltage scaling; SSTP; VC; CNB override; start DPM;
  // wait for level 0; deep sleep; boost timer.
  [[nodiscard]] SumoDpmStatus enable();
  // Late enable: graphics CG (GIT, GRSD), graphics PG (the three set-up steps with their PG-init requests), MGCG, then the enables.
  [[nodiscard]] SumoDpmStatus late_enable();
  // CG/PG off, deep sleep off, VC cleared, wait for level 0, DPM stopped, voltage scaling off. The boot state becomes current.
  [[nodiscard]] SumoDpmStatus disable();
  bool enabled() const;

  // A new state (already adjusted): the UVD clocks before (when the top clock falls), boost off, the alternative VDDNB notification
  // before (NB P-state 1 leaving), level 0 forced and waited for, levels 0..n-1 and the boost level programmed, the old state's other
  // levels invalid, WL, BSP, AT, the NB P-state 1 force, the forced-mode release toggle, the notification after (NB P-state 1
  // entering), boost on, the UVD clocks after (when the top clock rises or stays).
  [[nodiscard]] SumoDpmStatus set_state(const SumoState& state);

  // CG_THERMAL_INT: INTH and INTL in degrees C + 49 from the range in millidegrees, clamped to 0 .. 255 degrees.
  [[nodiscard]] SumoDpmStatus set_thermal_range(int32_t min_millicelsius, int32_t max_millicelsius);

  // The engine clock of the level TARGET_AND_CURRENT_PROFILE_INDEX.CURR_INDEX names (the boost clock for level 7, 0 for an unused one).
  uint32_t current_sclk();
  SumoState current() const;
  uint32_t firmware_version() const;

 private:
  [[nodiscard]] bool divider(uint32_t sclk, uint32_t* out);
  void program_level(const SumoLevel& level, uint32_t index, uint32_t post_divider);
  void level_valid(uint32_t index, bool valid);
  void write_bsp(const SumoState& state);
  void write_at(const SumoState& state);
  void write_at_register(uint32_t index, uint32_t value);
  void set_tdp_limit(uint32_t index, uint16_t limit);
  void boost_enable(bool enable);
  [[nodiscard]] bool wait_level_0();
  [[nodiscard]] bool force_mode_on();
  void gfx_clock_gating(bool enable);
  void gfx_power_gating(bool enable);
  void mg_clock_gating(bool enable);
  [[nodiscard]] bool power_gating_init();
  void voltage_scaling(bool enable);
  [[nodiscard]] bool boost_timer();
  [[nodiscard]] SumoDpmStatus uvd_clocks(const SumoState& state);
  void notify_alt_vddnb(bool power_saving, bool force_nbps1);
  SumoLevel boost_level(const SumoState& state) const;
  uint32_t rcu_read(uint32_t reg);
  void rcu_write(uint32_t reg, uint32_t value);

  AmdEvergreenHardware& hw_;
  IAmdEvergreenEnginePll& pll_;
  amd_radeon::IAmdRadeonUvdClocks& uvd_clocks_;
  mutable kernel::Mutex lock_;
  SumoDpmConfig config_;
  SumoState current_;
  uint32_t firmware_ = 0;
  bool enabled_ = false;
};

}  // namespace hardware::amd_evergreen

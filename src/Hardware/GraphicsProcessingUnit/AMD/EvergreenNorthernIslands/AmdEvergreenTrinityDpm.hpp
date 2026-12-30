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
// eight SMU_SCLK_DPM_STATE_i blocks, at most five used by a state), the adjust rules (display and VCE watermarks, deep-sleep dividers,
// GNB slow, NB P-states, the minimum and valid engine clocks, thermal and UVD states), the VID mapping built from IntegratedSystemInfo's
// sAvail_SCLK entries, the UVD DPM states and interval, the DC CAC estimate, the thermal throttle thresholds and interrupt range, the
// sclk DPM interval, clock and power gating (the PowerTables companion's Trinity sequences, the medium-grain masks, CGTS_SM_CTRL,
// graphics power gating), and the enable / late enable / disable / state change / forcing orders over the SMU (AmdEvergreenSmu: the
// mutex and the messages).
//
// Facts the document leaves open and that were settled from the radeon driver's behaviour are listed in the status file's open gaps
// (the VID mapping construction, the UVD divider choice, the gating order and values, the disable order, the thermal range).
//
// Thread safety: every public call of AmdEvergreenTrinityDpm takes one mutex; the SMU mutex is held around the sequences that the
// document puts under it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

namespace tn_dpm {
inline constexpr uint32_t kLevels = 8;                       // SMU_SCLK_DPM_STATE_0 .. 7 (the hardware blocks)
inline constexpr uint32_t kStateLevels = 5;                  // the levels one state may use (the IGP's hardware power levels)
inline constexpr uint32_t kLevelStride = 0x20;
inline constexpr uint32_t kVoltageChangeTiming = 0x00C00033; // the VC value (CG_FTV)
inline constexpr uint8_t kDefaultAt = 30;
inline constexpr uint32_t kIntervalValue = 400;              // the u/p input of the sclk DPM interval
inline constexpr uint32_t kIntervalPrescale = 16;
inline constexpr uint32_t kDisplayWmSclk = 30000;            // 10 kHz: levels at or above it get DISPLAY_WM 1 (three levels or more)
inline constexpr uint32_t kVceWmSclk = 20000;                // a level 0 below it gives VCE_WM 1
inline constexpr uint32_t kMinimumEngineClock = 800;         // 10 kHz: the lowest clock a deep-sleep divider may give
inline constexpr uint8_t kMaxDeepSleepDividerId = 5;
inline constexpr uint8_t kParsedSleepDividerId = 5;          // a PowerPlay level's dividers before the adjust rules (deep sleep on)
inline constexpr uint32_t kThermalOffset = 49;               // the SMU's temperature scale: degrees C + 49 (in 1/8 degree for TTT)
inline constexpr uint32_t kDcCacFactor = 14213;
inline constexpr uint16_t kBapmVendor = 0x1462;              // BAPM is on by default only for this subsystem vendor
inline constexpr uint32_t kVoltages = 4;                     // entries of the VID mapping (2-bit voltage indices)
inline constexpr uint32_t kUvdClockEntries = 4;              // IntegratedSystemInfo's DPMState0..3 VCLK/DCLK dividers
inline constexpr uint32_t kUvdDpmInterval = 3000;            // the u/p input of SMU_UVD_DPM_CNTL while UVD runs
inline constexpr uint32_t kUvdClockOffBit = 0x2;             // CG_MISC_REG bit cleared when UVD clocks start
inline constexpr uint32_t kPgSclk = 25000;                   // 10 kHz: the clock whose post divider is PDS_DIV
inline constexpr uint32_t kPgInterval = 500;                 // the u/p input of CG_PG_CTRL and CG_GIPOT
inline constexpr uint32_t kSst = 8;                          // SSTP: the u/p input with prescale 16
inline constexpr uint32_t kMgcgLocal0Mask = 0xFFFF33FF, kMgcgLocal1Mask = 0xFFFB0FFE;
inline constexpr uint32_t kMgcgLocal0On = 0x00380000, kMgcgLocal1On = 0x0E000000;
inline constexpr uint32_t kCgtsSmCtrlOn = 0x96944200, kCgtsSmCtrlOff = 0x00600000;
inline constexpr int32_t kThermalMinMilliC = 90000, kThermalMaxMilliC = 120000;   // the late enable's range (R600_TEMP_RANGE)
inline constexpr uint32_t kDefaultHtc = 203, kDefaultHysteresis = 5;              // IntegratedSystemInfo values of 0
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
// SMU_UVD_DPM_CNTL = ceil(p / PM_TP) with p from calculate_u_and_p(interval, xclk, 16) (the whole register). False for PM_TP 0.
[[nodiscard]] bool tn_uvd_dpm_interval(uint32_t interval, uint32_t xclk_10khz, uint32_t pm_tp, uint32_t* value);

// The clock of a DENTIST divider id: ceil(vco x 100 / divider), the divider in 1/100 steps (ids 8-63: x 25; 64-95: (id - 64) x 50 +
// 1600; 96-126: (id - 96) x 100 + 3200; 127: 12800). Any other id gives 10000, as the radeon driver does.
uint32_t tn_did_to_freq(uint32_t dentist_vco_10khz, uint8_t did);

// The VID mapping (2-bit voltage index -> 7-bit VID) from sAvail_SCLK: each entry with a clock puts its usVoltageID at its
// usVoltageIndex (indices above 3 skipped); then the table is compacted (an empty slot takes the next filled one), and its size is the
// number of filled slots before the first that stays empty.
struct TnVidMapping {
  uint8_t vid_2bit[tn_dpm::kVoltages] = {};
  uint16_t vid_7bit[tn_dpm::kVoltages] = {};
  uint32_t count = 0;
};
TnVidMapping tn_vid_mapping(ArrayView<const amd_atom::AtomAvailableSclk> entries);
// The 7-bit VID of a 2-bit index: the entry with that index, else the last entry's. False for an empty mapping and for a VID above 7
// bits.
[[nodiscard]] bool tn_vid_7bit(const TnVidMapping& mapping, uint8_t vid_2bit, uint8_t* vid);
// The voltage of a 7-bit VID in mV: (155000 - (vid x step + 50)) / 100 with step 1250 (SVI mode 0) or 625 (SVI2); 0 below the range.
uint32_t tn_vid_to_mv(uint8_t vid, bool svi2);

// One UVD DPM state of IntegratedSystemInfo: its divider ids and their clocks.
struct TnUvdClock {
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
  uint8_t vclk_did = 0, dclk_did = 0;
};
// The four entries from the DPMState0..3 VCLK/DCLK FIDs and the DENTIST VCO.
void tn_uvd_clock_table(const uint8_t vclk_did[tn_dpm::kUvdClockEntries], const uint8_t dclk_did[tn_dpm::kUvdClockEntries],
                        uint32_t dentist_vco_10khz, TnUvdClock out[tn_dpm::kUvdClockEntries]);

// SMU_UVD_DPM_STATES: vclk low, vclk high, dclk low, dclk high divider bytes.
struct TnUvdDividers {
  uint8_t vclk_low = 0, vclk_high = 0, dclk_low = 0, dclk_high = 0;
  uint32_t register_value() const;
  bool operator==(const TnUvdDividers& other) const = default;
};
// The UVD state's dividers: the entry whose clocks equal the state's (entry 3 when none does) gives the low bytes, entry 1 (for entries
// 2 and 3) or entry 0 (for 0 and 1) the high bytes.
TnUvdDividers tn_uvd_dividers(const TnUvdClock table[tn_dpm::kUvdClockEntries], uint32_t vclk_10khz, uint32_t dclk_10khz);

// One engine level as the adjust rules make it.
struct TnLevel {
  uint32_t sclk_10khz = 0;
  uint8_t vid = 0;                // 7-bit VID
  uint8_t ds_divider = 0, ss_divider = 0;   // deep-sleep and sleep divider ids (0..5)
  uint8_t display_wm = 0, vce_wm = 0;
  bool gnb_slow = true;
  bool force_nbps1 = false;
};

// A state for the engine (already adjusted).
struct TnState {
  TnLevel levels[tn_dpm::kStateLevels];
  uint32_t count = 0;
  TnNbPstates nb;                 // written when the board has NB DPM (TnDpmConfig::nb_dpm_enable)
  uint32_t vclk_10khz = 0, dclk_10khz = 0;   // 0 / 0: no UVD clocks
  TnUvdDividers uvd;
  uint32_t evclk_10khz = 0, ecclk_10khz = 0; // the VCE clocks the state wants (0 / 0: VCE idle); AmdEvergreenTrinityPm sets them
  uint32_t top_sclk() const { return count ? levels[count - 1].sclk_10khz : 0; }
  bool uvd_clocks_zero() const { return vclk_10khz == 0 && dclk_10khz == 0; }
};

// A PowerPlay state before the adjust rules: each level's clock and 2-bit voltage index, the classes, the UVD clocks.
struct TnRequest {
  struct Level {
    uint32_t sclk_10khz = 0;
    uint8_t vddc_index = 0;
  };
  Level levels[tn_dpm::kStateLevels];
  uint32_t count = 0;
  uint16_t classification = 0, classification2 = 0;
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
};

// What the adjust rules need of the board and the moment.
struct TnAdjustInput {
  TnVidMapping vids;
  uint32_t min_sclk_10khz = 0;                     // ulMinEngineClock (also the self-refresh minimum)
  uint32_t valid_sclk_10khz[tn_dpm::kStateLevels] = {};   // sAvail_SCLK's rising clocks
  uint32_t valid_sclk_count = 0;
  bool deep_sleep = true;
  bool uvd_dpm = true;
  TnUvdClock uvd_table[tn_dpm::kUvdClockEntries];
  bool nb_dpm_enable = false;
  uint8_t uma_channels = 0;
  uint32_t active_displays = 0;
  // VCE encoding (the PowerPlay VCE state the PM picked, see AmdEvergreenTrinityPm): every level runs at least the state's engine clock
  // and voltage index, and the state carries its VCE clocks. Off: the VCE clocks are 0.
  bool vce_active = false;
  uint32_t vce_sclk_10khz = 0;
  uint8_t vce_vddc_index = 0;
  uint32_t evclk_10khz = 0, ecclk_10khz = 0;
};

enum class TnAdjustStatus : uint8_t { Ok, BadLevels };
// The adjust rules of 15.7.4, with the VCE floors after the minimum clock (input.vce_active). A thermal state is patched instead
// (without the VCE floors; it still carries the VCE clocks): level 0 at the running state's level 0 VID with its clock capped at
// the running level 0 clock (the other levels as parsed). `current` is the running state (null: `boot`). BadLevels for no level, more
// than five, a VID that does not map, or a clock below the minimum with no valid clock at or above it.
[[nodiscard]] TnAdjustStatus tn_adjust_state(const TnAdjustInput& input, const TnRequest& request, const TnState* current,
                                             const TnLevel& boot, TnState* out);
// A PPLib UVD state (r600_is_uvd_state): UVD, HD2, HD or SD class, or the MVC class2 bit.
bool tn_is_uvd_state(uint16_t classification, uint16_t classification2);

// The values written into one SMU_SCLK_DPM_STATE_i block.
struct TnLevelValues {
  uint8_t divider = 0, pd_divider = 0, vid = 0, ds_divider = 0, ss_divider = 0;
  uint8_t display_wm = 0, vce_wm = 0, gnb_slow = 0, force_nbps1 = 0, at = tn_dpm::kDefaultAt;
};

struct TnDpmConfig {
  uint32_t xclk_10khz = 0;           // the crystal clock
  TnLevel boot;                      // the boot level (IntegratedSystemInfo's boot clock and NB voltage, no sleep dividers)
  bool auto_thermal_throttle = true;
  uint32_t htc_celsius = tn_dpm::kDefaultHtc, htc_hysteresis = tn_dpm::kDefaultHysteresis;
  bool bapm = false;                 // BAPM enabled for this board (subsystem vendor 0x1462 by default)
  bool gfx_clock_gating = true;
  bool mg_clock_gating = false;      // medium-grain CG and system light sleep: off by default
  bool gfx_power_gating = true;
  bool gfx_dynamic_mgpg = false;     // dynamic medium-grain power gating: off by default
  bool override_mgpg = false;        // the override_mgpg write list on hardware revision 0: off by default
  bool uvd_dpm = true;
  bool nb_dpm_enable = false;        // IntegratedSystemInfo ucNBDPMEnable (with the NB P-state policy on)
  uint32_t hw_rev = 0;               // HW_REV.ATI_REV_ID
};

enum class TnForcedLevel : uint8_t { Auto, Low, High };

enum class TnDpmStatus : uint8_t {
  Ok,
  NotSetUp,          // enable before setup
  AlreadyEnabled,    // SCLK_DPM_EN was set before enable
  NotEnabled,        // a state change, late enable, forcing or BAPM change before enable
  BadLevels,         // no level, more than five, a clock of 0 or above 24 bits, a VID above 7 bits, a divider id above 5
  NoDivider,         // ComputeMemoryEnginePLL failed for a level's clock (nothing written), or for the power-gating clock
  NoInterval,        // PM_TP read 0, or the interval does not fit SCLK_DPM
  MutexTimeout,      // the SMU never granted its mutex
  SmuFailed,         // a message failed, was unknown, or got no answer
  NotEntered,        // DPM did not come up, or level 0 was not reached, within usec_timeout
  UvdClocksFailed,   // the UVD clocks of the new state could not be set (the engine state was still changed)
  BadThermalRange,   // the range is empty after clamping to 0 .. 255 degrees
  NotSupported,      // forcing the high level: the hardware cannot
};
const char* tn_dpm_status_name(TnDpmStatus status);

class AmdEvergreenTrinityDpm {
 public:
  AmdEvergreenTrinityDpm(AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll, amd_radeon::IAmdRadeonUvdClocks& uvd_clocks)
      : hw_(hw), pll_(pll), uvd_clocks_(uvd_clocks) {}

  // setup_asic, under the SMU mutex: SSTP (CG_SSP) and the fused minimum sclk divider (CC_SMU_MISC_FUSES.MinSClkDid). Keeps `config`.
  [[nodiscard]] TnDpmStatus setup(const TnDpmConfig& config);
  // The enable order of 15.7.4 with the boot level as level 0 (the only valid level), under the SMU mutex: refuse if DPM is on; boot
  // state; VC; start AM; TTT and ATT when configured; the sclk DPM interval; start (SCLK_DPM_EN, boot state 0, voltage change,
  // GLOBAL_PWRMGT_EN, CG_CG_VOLTAGE_CNTL.EN cleared, DPM_Config 1); wait; BAPM off.
  [[nodiscard]] TnDpmStatus enable();
  // Late enable, under the SMU mutex: graphics CG (GIT, GRSD), MGCG defaults, graphics PG set-up (PDS_DIV, SSSD, CG_PG_CTRL, CG_GIPOT,
  // the override list), system light sleep and MGCG, graphics CG on, dynamic MGPG, graphics PG on; then the thermal range.
  [[nodiscard]] TnDpmStatus late_enable();
  // Under the SMU mutex: BAPM off, clock and power gating off in the reverse order, VC cleared, level 0 waited for, DPM stopped
  // (CG_CG_VOLTAGE_CNTL.EN set, SCLK_DPM_EN and VOLTAGE_CHG_EN cleared, DPM_Config 0), AM reset. The boot level becomes current.
  [[nodiscard]] TnDpmStatus disable();
  bool enabled() const;

  // A new state, under the SMU mutex: BAPM for the power source (BAPM boards), the UVD clocks before (when the top clock falls), level
  // 0 valid, forced and waited for, NB_PSTATE_CONFIG (NB DPM boards), levels 0..n-1 programmed and valid, the old state's other levels
  // invalid, level 0 forced again, the forced level released, the UVD clocks after (when the top clock rises or stays).
  [[nodiscard]] TnDpmStatus set_state(const TnState& state, bool on_ac);
  // Low: DPM_N_LevelsDisabled(count - 1); Auto: DPM_N_LevelsDisabled(0); High: NotSupported. Nothing for a state of one level.
  [[nodiscard]] TnDpmStatus force_level(TnForcedLevel level);

  // Battery/AC: BAPM on for AC, off on battery, when BAPM is enabled for the board. Ok and nothing sent for any other board.
  [[nodiscard]] TnDpmStatus set_power_source(bool on_ac);
  // DC_CAC_VALUE from the display configuration (the window from GPU_CAC_AVRG_CNTL).
  void update_dc_cac(uint32_t default_dispclk_10khz, uint32_t active_displays);
  // CG_THERMAL_INT_CTRL: DIG_THERM_INTH / INTL in degrees C + 49 from the range in millidegrees, clamped to 0 .. 255 degrees.
  [[nodiscard]] TnDpmStatus set_thermal_range(int32_t min_millicelsius, int32_t max_millicelsius);

  // The engine clock of the level TARGET_AND_CURRENT_PROFILE_INDEX.CURRENT_STATE names (0 for an unused one).
  uint32_t current_sclk();
  TnState current() const;
  uint8_t min_sclk_did() const;
  uint32_t level_count() const;
  TnLevelValues level(uint32_t index) const;

 private:
  [[nodiscard]] TnDpmStatus level_values(const TnLevel& level, TnLevelValues* out);
  void program_level(uint32_t index, const TnLevelValues& values);
  void set_level_valid(uint32_t index, bool valid);
  [[nodiscard]] TnDpmStatus message(uint32_t id);
  [[nodiscard]] TnDpmStatus message(uint32_t id, uint32_t argument);
  [[nodiscard]] bool wait_level_0();
  void gfx_clock_gating(bool enable);
  void mg_clock_gating(bool enable);
  void ls_clock_gating(bool enable);
  [[nodiscard]] bool gfx_power_gating_init();
  void gfx_power_gating(bool enable);
  [[nodiscard]] TnDpmStatus dynamic_mgpg(bool enable);
  [[nodiscard]] TnDpmStatus uvd_clocks(const TnState& next, const TnState& old);
  void gating_off();
  uint32_t smc_read(uint32_t reg);
  void smc_write(uint32_t reg, uint32_t value);
  void smc_update(uint32_t reg, uint32_t mask, uint32_t value);

  AmdEvergreenHardware& hw_;
  IAmdEvergreenEnginePll& pll_;
  amd_radeon::IAmdRadeonUvdClocks& uvd_clocks_;
  mutable kernel::Mutex lock_;
  TnDpmConfig config_;
  bool set_up_ = false;
  bool enabled_ = false;
  bool gating_ = false;       // late enable ran (the disable turns gating off)
  bool pg_ready_ = false;     // graphics power gating was set up (its divider existed)
  uint8_t min_sclk_did_ = 0;
  TnState current_;
  uint32_t levels_ = 0;       // valid hardware blocks
  TnLevelValues values_[tn_dpm::kLevels];
};

}  // namespace hardware::amd_evergreen

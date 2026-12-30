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

// GFX6 PowerTune (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.1 to 4.8, the tables of SouthernSeaIslands.PowerTune.md sections 2 to 4
// generated into AmdSiSiPowerTune.hpp, the SMC layouts of SouthernSeaIslands.Smc.md section 2 generated into AmdSiSmcLayouts.hpp):
//
//   - 4.1: the per-chip and per-device choice of the CAC weight, LCAC and override lists, the PowerTune data and the DTE data, the feature
//     switches that follow (containment, CAC and SQ ramping from "PowerTune by default", DTE from the DTE set) and max_cu;
//   - 4.2: the hardware CAC manager (every list entry one read-modify-write, CGIND in the SMC space below 0xC0040000, MMR by dword index);
//   - 4.3: the CAC table with the leakage lookup table, computed in signed 32.32 fixed point (si_leakage);
//   - 4.4: the DTE table and the PL2 rescale;
//   - 4.5: the adjusted TDP limits, the DPM2 parameters, PAPM and the `_2` variant;
//   - 4.6 / 4.7: the power-containment and SQ-ramping values of each performance level (pure, for the state conversion of 1.5);
//   - 4.8: the PowerTune part of the start-up (CAC table, CAC manager, DTE table, TDP limits, in that order, each failure turning its feature
//     off as the drivers do) and the CAC / containment enable and disable messages.
//
// GFX7 has none of this (its PowerTune is the BAPM of AmdSiCiDpm): every entry point refuses it with NotGfx6 and writes nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiPowerTune.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

enum class SiPowerTuneStatus : uint8_t {
  Ok,
  NotGfx6,          // GFX7: nothing done
  BadLeakageRange,  // 4.3 step 2: no CAC leakage VDDC, a percentage above 100, a minimum of 0, above 0xFFFF or above the maximum
  LeakageOverflow,  // 4.3 step 4: a leakage value whose fixed-point arithmetic leaves the 32.32 range
  BadDte,           // 4.4: the DTE data's k is 0
  BadTdp,           // 4.5: an adjustment above the OD limit, a limit of 0 or above its bound, or a value * 1000 beyond 32 bits
  BadLevels,        // 4.6: no level, more than kSiMaxPerformanceLevels, a clock that goes down, a minimum clock of 0
  BadBuffer,        // an output view of the wrong size
  NoFirmwareTable,  // the firmware header gives no table address, or the table does not fit SMC RAM
  SmcFailed,        // the SMC refused a message
};
const char* si_powertune_status_name(SiPowerTuneStatus status);

// Dpm.md 1.1.
inline constexpr uint32_t kSiMaxPerformanceLevels = 5;
// 4.3.
inline constexpr uint32_t kSiLeakageRows = 16, kSiLeakageColumns = 32;
inline constexpr uint32_t kSiLeakageT0 = 60, kSiLeakageTstep = 4;   // degrees C
inline constexpr uint32_t kSiCalculationRepeats = 2;
inline constexpr uint32_t kSiLog2PgLkgScale = 12;
inline constexpr uint32_t kSiSoftRegisterTicksPerUs = 0xA8;
// 4.2: CGIND registers live at 0xC0030000 + offset and only addresses below 0xC0040000 are touched.
inline constexpr uint32_t kSiCgindBase = 0xC0030000u, kSiCgindEnd = 0xC0040000u;
// 4.6.
inline constexpr uint32_t kSiPulseSkipPercent = 99;
inline constexpr uint8_t kSiNearTdpDec = 10, kSiAboveSafeInc = 5, kSiBelowSafeInc = 20;
inline constexpr uint32_t kSiEfficiencyMarginPermille = 10;
// 4.7.
inline constexpr uint32_t kSiSqMinPower = 0x12, kSiSqMaxPower = 0x3FFF, kSiSqMaxPowerDelta = 0x15, kSiSqStiSize = 0x1E, kSiSqLtiRatio = 0xF;
inline constexpr uint32_t kSiSqThrottleOff = 0x3FFF3FFFu, kSiSqThrottle2Off = 0x7BFF3FFFu;
// 4.5 PAPM.
inline constexpr uint32_t kSiPapmTWarning = 95, kSiPapmTHysteresis = 5;

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.1

struct SiPowerTuneSelection {
  ArrayView<const tables::SiCacEntry> weights, lcac, overrides;
  const tables::SiPowerTuneData* data = nullptr;
  tables::SiDteData dte{};       // a copy: the PL2 rescale (4.4) changes it
  bool pl2 = false;              // the set is rescaled from the PowerPlay TDP limits when DTE is on
  bool enable_powertune = false; // containment, CAC and SQ ramping
  bool enable_dte = false;
  uint32_t max_cu = 0;           // each level's MaxPoweredUpCU (1.4 step 8)
};
// The table of 4.1 for a GFX6 chip and PCI device id. False for GFX7 and the APUs (`out` untouched).
[[nodiscard]] bool si_select_powertune(Chip chip, uint16_t device_id, SiPowerTuneSelection* out);
// si_set_max_cu_value: 10 / 8 on the listed Cape Verde devices, 0 otherwise.
uint32_t si_max_cu(Chip chip, uint16_t device_id);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.3: the leakage in signed 32.32 fixed point (drm fixed point). The coefficients are the PowerTune data's (scaled by 10^8), `ileak` the
// PowerPlay ulCACLeakage (scaled by 100), `vddc_mv` in mV and `temperature_mc` in thousandths of a degree. False when an intermediate value
// leaves the 32.32 range.
[[nodiscard]] bool si_leakage(const tables::SiPowerTuneData& data, uint32_t ileak, uint32_t vddc_mv, uint32_t temperature_mc, int64_t* leakage);
// The fixed-point functions themselves (exposed for the host test): 32.32 values in int64_t.
namespace fixed32 {
inline constexpr int64_t kOne = int64_t{1} << 32;
[[nodiscard]] bool from_fraction(int64_t numerator, int64_t denominator, int64_t* out);   // numerator / denominator, rounded to nearest
[[nodiscard]] bool mul(int64_t a, int64_t b, int64_t* out);                               // rounded to nearest
[[nodiscard]] bool div(int64_t a, int64_t b, int64_t* out);                               // rounded to nearest; b != 0
[[nodiscard]] bool exp(int64_t x, int64_t* out);                                           // e^x
int64_t to_int(int64_t a);                                                                  // the integer part (toward zero)
}  // namespace fixed32

struct SiCacInputs {
  const tables::SiPowerTuneData* data = nullptr;
  ArrayView<const uint16_t> leakage_vddc;   // the VDDC of every record of the PowerPlay CAC leakage table (mV)
  uint32_t cac_leakage = 0;                 // POWERPLAYTABLE5 ulCACLeakage
  uint16_t load_line_slope = 0;             // POWERPLAYTABLE5 usLoadLineSlope
  uint32_t xclk_10khz = 0;                  // the timer reference clock of 15.5 in 10 kHz
  uint32_t cac_window = 0;                  // CG_CAC_CTRL.CAC_WINDOW as read back after the write of step 1
};
// Steps 2 to 7: the 1064-byte PP_SIslands_CacConfig, big-endian, into `out` (exactly that size; nothing written on failure).
[[nodiscard]] SiPowerTuneStatus si_build_cac_table(const SiCacInputs& in, ByteView out);
// WinTime of step 1: (bits 23:16 * bits 15:0 of the window) * 100 / xclk; 0 for an xclk of 0.
uint32_t si_cac_win_time(uint32_t cac_window, uint32_t xclk_10khz);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.4

// The 204-byte Smc_SIslands_DTE_Configuration, big-endian. BadDte for k = 0.
[[nodiscard]] SiPowerTuneStatus si_build_dte_table(const tables::SiDteData& dte, ByteView out);
// si_update_dte_from_pl2 with p1 = ulTDPLimit, p2 = ulNearTDPLimit: false (the data unchanged) unless 0 < p2 <= p1, and when the formula
// does not give a value that fits 32 bits (max_t below t0 / 1000).
[[nodiscard]] bool si_update_dte_from_pl2(tables::SiDteData* dte, uint32_t tdp_limit, uint32_t near_tdp_limit);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.5

struct SiTdpLimits {
  uint32_t tdp = 0, near_tdp = 0;
};
// si_calculate_adjusted_tdp_limits. `raise` is the "raising" form (unused by radeon), otherwise the lowering one.
[[nodiscard]] SiPowerTuneStatus si_adjusted_tdp_limits(bool raise, uint32_t adjustment, uint32_t tdp, uint32_t near_tdp_adjusted,
                                                       uint32_t tdp_od_limit, SiTdpLimits* out);
struct SiDpm2Parameters {
  uint32_t tdp_limit = 0, near_tdp_limit = 0, safe_power_limit = 0;   // TDPLimit, NearTDPLimit, SafePowerLimit (the values * 1000)
};
[[nodiscard]] SiPowerTuneStatus si_dpm2_parameters(const SiTdpLimits& limits, SiDpm2Parameters* out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.6 / 4.7

struct SiLevelClocks {
  uint32_t sclk_10khz = 0;
  uint16_t std_vddc_mv = 0;   // the standard VDDC of 1.4 step 7
};
struct SiDpm2Level {
  uint8_t max_ps = 0, near_tdp_dec = 0, above_safe_inc = 0, below_safe_inc = 0;
  uint16_t power_efficiency_ratio = 0;
};
// 4.6 for every level of a state. `uvd_powertune_disabled`: disable_uvd_powertune and the state has video clocks (min_sclk = max_sclk).
[[nodiscard]] SiPowerTuneStatus si_power_containment_values(ArrayView<const SiLevelClocks> levels, bool uvd_powertune_disabled,
                                                            ArrayView<SiDpm2Level> out);
// The PwrEfficiencyRatio of 4.6 step 7.
uint16_t si_power_efficiency_ratio(uint16_t vcur_mv, uint16_t vprev_mv);
// The 16-byte PP_SIslands_Dpm2PerfLevel of one level (MaxPS, NearTDPDec, AboveSafeInc, BelowSafeInc, PwrEfficiencyRatio big-endian; the
// other fields 0).
[[nodiscard]] SiPowerTuneStatus si_encode_dpm2_level(const SiDpm2Level& level, ByteView out);

struct SiSqThrottle {
  uint32_t throttle = kSiSqThrottleOff, throttle2 = kSiSqThrottle2Off;   // SQPowerThrottle, SQPowerThrottle_2
};
// 4.7: ramping applies when `enabled` and the threshold is not 0; a level at or above the threshold gets the ramping values, every other
// level (and every level without ramping) all field bits set. Returns whether ramping applied.
bool si_sq_ramping_values(bool enabled, uint32_t sq_ramping_threshold, ArrayView<const SiLevelClocks> levels, ArrayView<SiSqThrottle> out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 4.8: the PowerTune state of one GFX6 card.

// The POWERPLAYTABLE5 inputs (0 when the table is older).
struct SiPowerTunePowerPlay {
  uint32_t tdp_limit = 0, near_tdp_limit = 0, sq_ramping_threshold = 0, cac_leakage = 0;
  uint16_t tdp_od_limit = 0, load_line_slope = 0;
  ArrayView<const uint16_t> leakage_vddc;   // the CAC leakage table's VDDC values; the caller keeps them alive
  bool enable_ppm = false;                  // PAPM (never set by radeon)
  uint32_t ppm_dgpu_tdp = 0, ppm_tj_max = 0;
};

class AmdSiPowerTune {
 public:
  AmdSiPowerTune(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, uint16_t device_id);
  AmdSiPowerTune(const AmdSiPowerTune&) = delete;
  AmdSiPowerTune& operator=(const AmdSiPowerTune&) = delete;

  // The PowerTune part of the start-up order of 4.8, after the SMC table, the SPLL table and the arbiter index are in SMC RAM and before the
  // SMC starts: the PL2 rescale (when DTE is on), the CAC table (4.3), the hardware CAC manager (4.2), the DTE table (4.4), the TDP limits and
  // their `_2` variant (4.5). A failing step turns its features off as the drivers do (CAC table: CAC and containment; DTE: DTE; TDP:
  // containment) and the next steps go on; the status is that of the first failure, Ok when none failed. NotGfx6 on GFX7 (nothing written).
  [[nodiscard]] SiPowerTuneStatus initialize(const SiPowerTunePowerPlay& powerplay, uint32_t xclk_10khz);
  // 4.5 again with a new adjustment (si_power_control_set_level writes the limits with the SMC halted; the halt is the caller's).
  [[nodiscard]] SiPowerTuneStatus write_tdp_limits(uint32_t adjustment);

  // 4.8 CAC enable / disable (only when CAC is on, and not for a state with video clocks when UVD PowerTune is disabled).
  [[nodiscard]] SiPowerTuneStatus enable_cac(bool state_has_video);
  [[nodiscard]] SiPowerTuneStatus disable_cac();
  // 4.6 enable (TDPClampingActive; skipped as for CAC) and disable (TDPClampingInactive).
  [[nodiscard]] SiPowerTuneStatus enable_containment(bool state_has_video);
  [[nodiscard]] SiPowerTuneStatus disable_containment();

  struct Features {
    bool containment = false, cac = false, dte = false, sq_ramping = false, long_term_average = false;
    bool cac_enabled = false, containment_enabled = false;
    bool disable_uvd_powertune = false;   // false in radeon (4.1)
  };
  Features features();
  const SiPowerTuneSelection& selection() const { return selection_; }

  // 4.6 / 4.7 for a state's levels with the current feature switches: containment values when containment is on (a failure turns it off and
  // leaves `dpm2` zero), the SQ throttle words (ramping off when it does not apply).
  void level_values(ArrayView<const SiLevelClocks> levels, bool state_has_video, ArrayView<SiDpm2Level> dpm2, ArrayView<SiSqThrottle> sq);

 private:
  [[nodiscard]] SiPowerTuneStatus program_cac_lists();
  [[nodiscard]] SiPowerTuneStatus upload_cac_table(const SiPowerTunePowerPlay& powerplay, uint32_t xclk_10khz);
  [[nodiscard]] SiPowerTuneStatus upload_dte_table();
  [[nodiscard]] SiPowerTuneStatus upload_tdp_limits_locked(uint32_t adjustment);
  [[nodiscard]] SiPowerTuneStatus table_address(SmcHeaderField field, uint32_t bytes, uint32_t* address);
  bool video_blocks_powertune(bool state_has_video) const { return state_has_video && features_.disable_uvd_powertune; }

  AmdSiRegisterAccess& access_;
  AmdSiSmc& smc_;
  bool gfx6_ = false;
  SiPowerTuneSelection selection_{};
  kernel::Mutex mutex_;   // the feature switches and the PowerPlay limits below, one operation at a time
  Features features_{};
  uint32_t tdp_limit_ = 0, near_tdp_limit_ = 0, near_tdp_limit_adjusted_ = 0, tdp_od_limit_ = 0;
  uint32_t sq_ramping_threshold_ = 0;
  bool enable_ppm_ = false;
  uint32_t ppm_dgpu_tdp_ = 0, ppm_tj_max_ = 0;
};

}  // namespace hardware::amd_si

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

// Dynamic power management of the GFX7 APUs (Kaveri, Kabini, Mullins) through the processor's SMU (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md
// sections 3 and 6, the SMU7_Fusion tables of SouthernSeaIslands.Smc.md section 4, generated into AmdSiSmcLayouts.hpp):
//
//   - the platform facts of IntegratedSystemInfo revision 8 (6.1: boot clocks, HTC limits, NB DPM, NB P-states, DFS bypass, the engine-clock /
//     voltage mapping and the 2-bit to 7-bit VID mapping) and the PowerPlay tables (VDDC on SCLK, UVD, VCE, SAMU, ACP, the VCE states), the
//     multimedia voltages converted from VID codes to mV once;
//   - the graphics levels of section 3 (dividers, VID conversion, activity target, throttle enable, DFS bypass codes), the boot level, the
//     upload of the eight GraphicsLevel entries and the multimedia tables of 6.3;
//   - the start-up, late-enable and shut-down orders of 6.2 (firmware header, FPS limits, voltage-change timer, activity monitor, ULV, DPM,
//     CAC, BAPM, the thermal interrupt range and enable);
//   - the multimedia power gating and boot levels of 6.4 (UVD, VCE, SAMU, ACP);
//   - a state change (6.5-6.7): state adjustment, valid level range, DFS bypass, deep-sleep dividers, NB P-state settings, watermarks, the
//     Kabini / Mullins and Kaveri message sequences, NB_DPM_CONFIG_1, the VCE update, the ACP boot level, LowSclkInterruptT, BAPM by power
//     source, NB DPM;
//   - forcing the highest or lowest enabled level, and back to automatic.
//
// Where section 7 of the companion lists a quirk of the Linux code, the hardware intent is followed (see the status file): the stable P-state
// floor is the entry that matched, the VCE boot level never points past the table, and a mask with no enabled level is refused rather than
// forced to a level that does not exist.
//
// The UVD and VCE engines themselves (stop, resume, start, their clock gating) are reached through IAmdSiKvEngineHooks; without one (no video
// engine is driven yet) only the SMU side of 6.4 runs.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmSensors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideoClocks.hpp"
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kKvGraphicsLevels = 8;      // SMU7_Fusion_DpmTable GraphicsLevel[8]
inline constexpr uint32_t kKvMultimediaLevels = 8;    // UvdLevel / VceLevel / AcpLevel / SamuLevel [8]
inline constexpr uint32_t kKvSclkMappingEntries = 5;  // sAvail_SCLK
inline constexpr uint32_t kKvVidMappingEntries = 4;   // 2-bit VID indices
inline constexpr uint32_t kKvNbPStates = 4;
inline constexpr uint32_t kKvVceStates = 6;           // the VCE states the drivers keep
inline constexpr uint32_t kKvMaxStateLevels = 5;      // performance levels of one PowerPlay state on these chips
inline constexpr uint32_t kKvActivityTarget = 30;     // TRINITY_AT_DFLT
inline constexpr uint32_t kKvMinimumEngineClock = 800;      // 10 kHz
inline constexpr uint32_t kKvDeepSleepMinimum = 10000;      // 10 kHz: max(10000, 800)
inline constexpr uint32_t kKvMaxDeepSleepDividerId = 5;
inline constexpr uint32_t kKvFloorEngineClock = 10000;      // 6.7 step 2
inline constexpr uint32_t kKvFpsHigh = 45, kKvFpsLow = 30;
inline constexpr uint32_t kKvVoltageChange = 0x3FFFC100;    // CG_FTV_0 (6.2 step 8)
inline constexpr uint32_t kKvKaveriBatteryUpH = 0x28;
inline constexpr int32_t kKvThermalLowMilli = 90000, kKvThermalHighMilli = 120000;   // the range the driver asks for (6.2 late enable)
inline constexpr uint8_t kKvAcpBootLevelUnknown = 0xFF;
inline constexpr uint16_t kKvNoNbDpmSubsystemVendor = 0x1849;

// Section 3: V (mV) = 6200 - 25 * VID. A code above 248 would give a negative voltage; it reads as 0.
constexpr uint32_t kv_vid_to_mv(uint32_t vid) { return vid * 25 >= 6200 ? 0 : 6200 - 25 * vid; }

// Section 3: the DFS bypass codes, by a clock within 2 MHz (200) of the listed ones; 0 otherwise.
uint8_t kv_graphics_bypass_code(uint32_t clock_10khz);
uint8_t kv_multimedia_bypass_code(uint32_t clock_10khz);
// 6.5: the deep-sleep divider id of a clock (0 without deep sleep or below the minimum).
uint8_t kv_deep_sleep_divider_id(uint32_t sclk_10khz, bool deep_sleep);

enum class KvDpmStatus : uint8_t {
  Ok,
  NotApu,          // not Kaveri, Kabini or Mullins
  BadRevision,     // IntegratedSystemInfo is not revision 8
  BadLimits,       // the HTC limit is not above its hysteresis
  BadTable,        // a mapping entry names a 2-bit index above 3, a table could not be read, or a VCE state names a missing clock info
  NoLevels,        // neither the dependency table nor the mapping table gives a graphics level
  NoDivider,       // the video BIOS gave no post divider for a clock
  SmcFailed,       // the SMU refused a message (0xFE, 0xFF), did not answer, or a table write left its RAM
  NoFirmwareTable, // the firmware header gives no DPM table or soft-register address
  NotEnabled,      // a state change or level force before enable()
  BadState,        // a state with no levels, more than kKvMaxStateLevels, or a VCE state index past the table
  NoEnabledLevel,  // the SMU reports no enabled graphics level to force
  BadRange,        // a thermal range whose high end is below its low end
  NoMemory,        // kv_tables_from_powerplay's scratch space
};
const char* kv_dpm_status_name(KvDpmStatus status);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Platform facts (6.1)

struct KvSclkVoltage {
  uint32_t sclk_10khz = 0;
  uint8_t vid_2bit = 0;
};
struct KvVidMapping {
  uint8_t vid_2bit = 0;
  uint8_t vid_7bit = 0;
};
struct KvPlatform {
  uint32_t boot_sclk_10khz = 0;
  uint32_t boot_uma_clock_10khz = 0;
  uint16_t boot_nb_voltage_index = 0;
  uint8_t htc_temperature_limit = 0, htc_hysteresis_limit = 0;   // 203 / 5 when the table gives 0
  bool nb_dpm_present = false;                                    // ulSystemConfig bit 3
  bool dfs_bypass_allowed = false;                                // ulGPUCapInfo 0x10
  uint32_t nb_pstate_memclk_10khz[kKvNbPStates] = {};
  uint32_t nb_pstate_nclk_10khz[kKvNbPStates] = {};
  uint32_t sclk_mapping_count = 0;                                // strictly increasing clocks of sAvail_SCLK
  KvSclkVoltage sclk_mapping[kKvSclkMappingEntries];
  uint32_t vid_mapping_count = 0;                                 // compacted: the slots with a 7-bit VID, in 2-bit order
  KvVidMapping vid_mapping[kKvVidMappingEntries];
};
// 6.1 kv_parse_sys_info_table. BadRevision unless crev 8; BadLimits unless the HTC limit is above the hysteresis; BadTable for a supported
// clock whose 2-bit voltage index is above 3.
[[nodiscard]] KvDpmStatus kv_platform_from_info(const amd_atom::AtomLegacyIntegratedInfo& info, KvPlatform* platform);

// ---------------------------------------------------------------------------------------------------------------------------------------
// PowerPlay tables

struct KvClockVoltage {
  uint32_t clock_10khz = 0;
  uint16_t voltage = 0;     // VDDC on SCLK: the VID code; SAMU, ACP: mV (converted from the VID once)
};
struct KvUvdEntry {
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
  uint16_t voltage_mv = 0;
};
struct KvVceEntry {
  uint32_t evclk_10khz = 0, ecclk_10khz = 0;
  uint16_t voltage_mv = 0;
};
struct KvVceState {
  uint32_t evclk_10khz = 0, ecclk_10khz = 0;
  uint32_t sclk_10khz = 0;  // the engine clock of the state's clock info (its index is the low 6 bits of ucClockInfoIndex)
};
// Each table keeps at most the entries the SMU table has slots for (8); `*_dropped` counts the ones beyond (a BIOS with more is outside what
// the firmware can take).
struct KvTables {
  uint32_t vddc_count = 0;
  KvClockVoltage vddc_on_sclk[kKvGraphicsLevels];
  uint32_t uvd_count = 0;
  KvUvdEntry uvd[kKvMultimediaLevels];
  uint32_t vce_count = 0;
  KvVceEntry vce[kKvMultimediaLevels];
  uint32_t samu_count = 0;
  KvClockVoltage samu[kKvMultimediaLevels];
  uint32_t acp_count = 0;
  KvClockVoltage acp[kKvMultimediaLevels];
  uint32_t vce_state_count = 0;
  KvVceState vce_states[kKvVceStates];
  uint32_t dropped = 0;
};
// The tables of an opened PowerPlay table (a missing table is an empty one). BadTable when a present table cannot be read; NoMemory when the
// scratch space for the BIOS tables (several KB, taken from `allocator` to keep it off the stack) cannot be had.
[[nodiscard]] KvDpmStatus kv_tables_from_powerplay(const amd_atom::AmdAtomPowerPlay& powerplay, allocators::IAllocator& allocator, KvTables* tables);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Options (6.1)

struct KvDpmOptions {
  bool nb_dpm = true;                    // NB DPM allowed (not on subsystem vendor 0x1849)
  bool bapm = false;                     // radeon_bapm -1: Kabini and Mullins only
  bool fps_cap = false;
  bool uvd_power_gating = true, uvd_dpm = true;
  bool vce_power_gating = false, samu_power_gating = false, acp_power_gating = false;
  bool stable_pstate = false;
  bool deep_sleep = true;
  bool auto_thermal_throttling = true;
  bool cac = true;
  bool disable_nb_ps3_on_battery = false;
  bool sclk_throttle_low_notification = false;
  uint32_t low_sclk_interrupt_10khz = 0;   // LowSclkInterruptT, written only with the notification
  uint32_t high_voltage_mv = 0;             // 0: no high-voltage limit (radeon never sets one)
  bool thermal_interrupt = true;            // an interrupt handler and the internal sensor: late enable programs the range
};
// The defaults of 6.1. `bapm_parameter` follows radeon_bapm: -1 on Kabini and Mullins only, 0 off, 1 on.
KvDpmOptions kv_default_options(Chip chip, uint16_t subsystem_vendor, int bapm_parameter = -1);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Levels and states

struct KvGraphicsLevel {
  uint32_t min_vdd_nb_mv = 0;   // MinVddNb
  uint32_t sclk_10khz = 0;      // SclkFrequency
  uint16_t at = 0;              // AT
  uint8_t vid = 0, vid_offset = 0, power_throttle = 0;
  uint8_t gnb_slow = 0, force_nb_ps1 = 0, sclk_did = 0, display_watermark = 0;
  uint8_t enabled_for_activity = 0, enabled_for_throttle = 0;
  uint8_t up_h = 0, down_h = 0, voltage_down_h = 0, deep_sleep_div_id = 0, clk_bypass_cntl = 0;
};
// The 28-byte SMU7_Fusion_GraphicsLevel, big-endian.
void kv_encode_graphics_level(const KvGraphicsLevel& level, ByteView out);

struct KvPowerLevel {
  uint32_t sclk_10khz = 0;
  uint8_t vddc_index = 0;
};
// A state asked for, as the PowerPlay state and the system describe it.
struct KvStateRequest {
  uint32_t level_count = 0;
  KvPowerLevel levels[kKvMaxStateLevels];
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
  bool vce_active = false;
  uint32_t vce_state = 0;       // the VCE state in use when vce_active
  bool battery_ui_class = false;
  bool ac_power = true;
  uint32_t active_crtcs = 0;    // the number of active CRTCs
};
inline constexpr uint8_t kKvUiBattery = 1, kKvUiBalanced = 3, kKvUiPerformance = 5;   // ATOM_PPLIB_CLASSIFICATION_UI_*
// The state of the PowerPlay table whose UI class is `ui_class` (the first such), else the boot state: its levels (engine clock and voltage
// index of each Kaveri clock info, at most kKvMaxStateLevels, as the drivers keep), UVD clocks and battery class. BadState when the table
// has neither; BadTable when a state or clock info cannot be read.
[[nodiscard]] KvDpmStatus kv_state_from_powerplay(const amd_atom::AmdAtomPowerPlay& powerplay, uint8_t ui_class, KvStateRequest* out);

struct KvNbPsIndices {
  uint8_t dpm0_pg_lo = 0, dpm0_pg_hi = 0, dpmx_lo = 0, dpmx_hi = 0;
};
struct KvAdjustedState {
  uint32_t level_count = 0;
  KvPowerLevel levels[kKvMaxStateLevels];
  uint32_t evclk_10khz = 0, ecclk_10khz = 0;
  bool need_dfs_bypass = false;
  bool video_running = false;
  bool battery = false;
  KvNbPsIndices nb;
};
struct KvValidRange {
  uint32_t lowest = 0, highest = 0;
};

// 6.7 kv_apply_state_adjust_rules. BadState for no level, too many, or a VCE state past the table.
[[nodiscard]] KvDpmStatus kv_adjust_state(Chip chip, const KvPlatform& platform, const KvTables& tables, const KvDpmOptions& options,
                                          const KvStateRequest& request, KvAdjustedState* out);
// 6.5 kv_set_valid_clock_range over the clocks of `count` graphics levels (count > 0).
KvValidRange kv_valid_range(ArrayView<const KvGraphicsLevel> levels, uint32_t count, const KvAdjustedState& state);
// 6.6: NB_DPM_CONFIG_1 from the indices.
constexpr uint32_t kv_nb_dpm_config(const KvNbPsIndices& nb) {
  return uint32_t{nb.dpm0_pg_lo} | (uint32_t{nb.dpm0_pg_hi} << 8) | (uint32_t{nb.dpmx_lo} << 16) | (uint32_t{nb.dpmx_hi} << 24);
}

// The video engines' side of 6.4.
class IAmdSiKvEngineHooks {
 public:
  virtual ~IAmdSiKvEngineHooks() = default;
  virtual void uvd_stop() = 0;
  // Resume and start UVD after it is powered on; false when it did not come up (the gating call then fails).
  [[nodiscard]] virtual bool uvd_start() = 0;
  virtual void uvd_clock_gating(bool enable) = 0;
  virtual void vce_clock_gating(bool enable) = 0;
};

enum class KvForcedLevel : uint8_t { Auto, High, Low };

class AmdSiKvDpm final : public IAmdSiDpmSensors {
 public:
  // `dividers` gives the engine-PLL post dividers (COMPUTE_ENGINE_PLL_PARAM); `hooks` may be null.
  AmdSiKvDpm(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, IAmdSiClockDividers& dividers, IAmdSiKvEngineHooks* hooks);
  AmdSiKvDpm(const AmdSiKvDpm&) = delete;
  AmdSiKvDpm& operator=(const AmdSiKvDpm&) = delete;

  // 6.2 kv_dpm_enable. The tables are copied. Stops at the first failure (what was written stays; disable() undoes it).
  [[nodiscard]] KvDpmStatus enable(const KvPlatform& platform, const KvTables& tables, const KvDpmOptions& options);
  // 6.2 late enable: the thermal range and interrupt (with options.thermal_interrupt), then ACP, SAMU, VCE and UVD power-gated.
  [[nodiscard]] KvDpmStatus late_enable();
  // 6.2 kv_dpm_disable. Runs every step, returning the first failure.
  [[nodiscard]] KvDpmStatus disable();
  // 6.7: adjust `request` and switch to it.
  [[nodiscard]] KvDpmStatus set_power_state(const KvStateRequest& request);
  [[nodiscard]] KvDpmStatus force_level(KvForcedLevel level);
  // 6.4. Asking for the gating already in effect does nothing.
  [[nodiscard]] KvDpmStatus powergate_uvd(bool gate);
  [[nodiscard]] KvDpmStatus powergate_vce(bool gate);
  [[nodiscard]] KvDpmStatus powergate_samu(bool gate);
  [[nodiscard]] KvDpmStatus powergate_acp(bool gate);
  // 6.2: CG_THERMAL_INT_CTRL from a range in thousandths of a degree, clamped to 0..255 degrees (a field code above 255 held at 255);
  // BadRange when high < low.
  [[nodiscard]] KvDpmStatus set_thermal_range(int32_t low_milli, int32_t high_milli);
  void enable_thermal_interrupt(bool enable);

  bool enabled() const { return enabled_; }
  uint32_t dpm_table_start() const { return dpm_table_; }
  uint32_t soft_registers_start() const { return soft_registers_; }
  uint32_t graphics_level_count() const { return level_count_; }
  const KvGraphicsLevel& graphics_level(uint32_t index) const { return levels_[index < kKvGraphicsLevels ? index : 0]; }
  uint8_t graphics_boot_level() const { return boot_level_; }
  KvValidRange valid_range() const { return range_; }
  const KvAdjustedState& current_state() const { return current_; }
  uint8_t uvd_boot_level() const { return uvd_boot_level_; }
  uint8_t vce_boot_level() const { return vce_boot_level_; }
  uint8_t samu_boot_level() const { return samu_boot_level_; }
  uint8_t acp_boot_level() const { return acp_boot_level_; }
  bool nb_dpm_enabled() const { return nb_dpm_enabled_; }
  // A copy of the adjusted state and the platform facts taken under the lock (the watermark clocks of 12.1); false while DPM is not
  // enabled (nothing is written then).
  [[nodiscard]] bool snapshot(KvAdjustedState* state, KvPlatform* platform);
  // IAmdSiDpmSensors: the engine clock of the graphics level TARGET_AND_CURRENT_PROFILE_INDEX.CURR_SCLK_INDEX (SMC 0xC0200014) names (0 for
  // an index past the levels), the boot UMA clock of IntegratedSystemInfo as the memory clock (the APU has no memory-clock DPM: the same
  // clock the watermarks of 12.1 use), and the APU temperature register of 15.5.
  bool dpm_running() override;
  [[nodiscard]] bool current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) override;
  [[nodiscard]] bool temperature(int32_t* millicelsius) override;

 private:
  [[nodiscard]] KvDpmStatus send(uint32_t message);
  [[nodiscard]] KvDpmStatus send(uint32_t message, uint32_t argument);
  [[nodiscard]] KvDpmStatus write_table(uint32_t offset, ConstByteView bytes);
  [[nodiscard]] KvDpmStatus write_table_u8(uint32_t offset, uint8_t value);
  [[nodiscard]] KvDpmStatus write_table_u16(uint32_t offset, uint16_t value);
  [[nodiscard]] KvDpmStatus write_table_u32(uint32_t offset, uint32_t value);
  [[nodiscard]] KvDpmStatus read_firmware_header();
  [[nodiscard]] KvDpmStatus init_graphics_levels();
  [[nodiscard]] KvDpmStatus upload_graphics_levels();
  [[nodiscard]] KvDpmStatus populate_multimedia_tables();
  [[nodiscard]] KvDpmStatus enabled_mask(uint32_t* mask);
  [[nodiscard]] KvDpmStatus force_locked(KvForcedLevel level);
  [[nodiscard]] KvDpmStatus enable_nb_dpm(bool enable);
  [[nodiscard]] KvDpmStatus update_vce(const KvAdjustedState& next);
  [[nodiscard]] KvDpmStatus powergate_uvd_locked(bool gate);
  [[nodiscard]] KvDpmStatus powergate_vce_locked(bool gate);
  [[nodiscard]] KvDpmStatus powergate_samu_locked(bool gate);
  [[nodiscard]] KvDpmStatus powergate_acp_locked(bool gate);
  [[nodiscard]] KvDpmStatus set_thermal_range_locked(int32_t low_milli, int32_t high_milli);
  void enable_thermal_interrupt_locked(bool enable);
  uint32_t valid_mask() const;
  uint32_t two_bit_to_mv(uint32_t vid_2bit) const;
  uint32_t seven_to_two_bit(uint32_t vid_7bit) const;
  bool kabini_like() const { return chip_ == Chip::Kabini || chip_ == Chip::Mullins; }

  AmdSiRegisterAccess& access_;
  AmdSiSmc& smc_;
  Chip chip_;
  IAmdSiClockDividers& dividers_;
  IAmdSiKvEngineHooks* hooks_;
  kernel::Mutex mutex_;   // one DPM operation at a time (the SMU tables and the cached state below)

  KvPlatform platform_;
  KvTables tables_;
  KvDpmOptions options_;
  bool enabled_ = false;
  uint32_t dpm_table_ = 0, soft_registers_ = 0;
  KvGraphicsLevel levels_[kKvGraphicsLevels];
  uint32_t level_count_ = 0;
  uint8_t boot_level_ = 0;
  KvValidRange range_;
  KvAdjustedState current_;
  uint8_t uvd_boot_level_ = 0, vce_boot_level_ = 0, samu_boot_level_ = 0, acp_boot_level_ = kKvAcpBootLevelUnknown;
  bool uvd_gated_ = false, vce_gated_ = false, samu_gated_ = false, acp_gated_ = false;
  bool nb_dpm_enabled_ = false;
  bool cac_enabled_ = false;
};

}  // namespace hardware::amd_si

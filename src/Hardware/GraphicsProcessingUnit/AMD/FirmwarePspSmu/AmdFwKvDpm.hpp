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

// The legacy DPM of the Sea Islands APUs Kaveri, Kabini and Mullins (docs/Hardware/AMD/FirmwarePspSmu.md section 15.3.3, with the
// SMU7_Fusion table layouts of SouthernSeaIslands.Smc.md section 4 and the level rules of SouthernSeaIslands.Dpm.md sections 3 and 6):
//   - kv_parse_platform(): the IntegratedSystemInfo (content revision 8) values, their defaults and checks, the SCLK/voltage mapping and
//     the 2-bit to 7-bit VID mapping;
//   - AmdFwKvDpm: the graphics and multimedia levels written into the big-endian SMU7_Fusion_DpmTable in SMC RAM, the enable and disable
//     sequences, the power-state change (valid range, DFS bypass, deep-sleep dividers, NB p-state settings, the Kabini/Mullins and the
//     Kaveri upload orders, VCE and ACP updates), forced levels, multimedia power gating, the thermal range, and the read-backs.
// Everything goes through AmdFwSmc (the SMC_IND_INDEX_0 / _DATA_0 pair) and the Smu7Fusion LegacyMailbox. What belongs to other blocks
// (the AtomBIOS engine-PLL post divider, the DIDT space inside RLC safe mode, the VCE clock gating) comes in through IKvDpmHooks.
// The public operations are serialized by the instance's mutex; hooks are called with it held and must not call back into the instance.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_fw {

// --- SMC-space registers of 15.3.3 (byte addresses in the SMC space)
namespace kvsmc {
inline constexpr uint32_t kGeneralPwrmgt = 0xC0200000;           // bit 0 GLOBAL_PWRMGT_EN
inline constexpr uint32_t kGlobalPwrmgtEn = 1u << 0;
inline constexpr uint32_t kSclkPwrmgtCntl = 0xC0200008;          // bit 4 RESET_BUSY_CNT, bit 5 RESET_SCLK_CNT, bit 21 DYNAMIC_PM_EN
inline constexpr uint32_t kResetBusyCnt = 1u << 4;
inline constexpr uint32_t kResetSclkCnt = 1u << 5;
inline constexpr uint32_t kDynamicPmEn = 1u << 21;
inline constexpr uint32_t kTargetAndCurrentProfileIndex = 0xC0200014;   // bits 20:16 current SCLK level
inline constexpr uint32_t kCurrSclkIndexShift = 16, kCurrSclkIndexMask = 0x1Fu << 16;
inline constexpr uint32_t kSmuVoltageStatus = 0xC0200094;        // bits 8:1 current voltage level (8-bit VID)
inline constexpr uint32_t kCurrVoltageShift = 1, kCurrVoltageMask = 0xFFu << 1;
inline constexpr uint32_t kCgFreqTranVoting0 = 0xC02001A8;
inline constexpr uint32_t kFreqTranVotingEnable = 0x3FFFC100;    // enable the voting clients (step 5)
inline constexpr uint32_t kCgThermalIntCtrl = 0xC2100028;        // 7:0 DIG_THERM_INTH, 15:8 DIG_THERM_INTL, 24 THERM_INTH_MASK, 25 THERM_INTL_MASK
inline constexpr uint32_t kDigThermIntHMask = 0xFFu, kDigThermIntLShift = 8, kDigThermIntLMask = 0xFFu << 8;
inline constexpr uint32_t kThermIntHMask = 1u << 24, kThermIntLMask = 1u << 25;
inline constexpr uint32_t kNbDpmConfig1 = 0x3F9E8;               // 7:0 Dpm0PgNbPsLo, 15:8 Dpm0PgNbPsHi, 23:16 DpmXNbPsLo, 31:24 DpmXNbPsHi
}  // namespace kvsmc

// The DIDT CTRL0 registers (DIDT space, SouthernSeaIslands.Registers.md section 3) and their DIDT_CTRL_EN bit.
inline constexpr uint32_t kDidtSqCtrl0 = 0x0, kDidtDbCtrl0 = 0x20, kDidtTdCtrl0 = 0x40, kDidtTcpCtrl0 = 0x60;
inline constexpr uint32_t kDidtCtrlEn = 1u << 0;

// --- Table geometry (SouthernSeaIslands.Smc.md section 4)
inline constexpr uint32_t kKvMaxLevels = 8;                // SMU7 graphics and multimedia level slots
inline constexpr uint32_t kKvMaxMappingEntries = 5;        // sAvail_SCLK
inline constexpr uint32_t kKvMaxVidEntries = 4;            // 2-bit VIDs
inline constexpr uint32_t kKvNbPstates = 4;
inline constexpr uint32_t kKvDpmTableBytes = 788;          // SMU7_Fusion_DpmTable
inline constexpr uint32_t kKvGraphicsLevelBytes = 28;      // SMU7_Fusion_GraphicsLevel
inline constexpr uint32_t kKvUvdLevelBytes = 16;           // SMU7_Fusion_UvdLevel
inline constexpr uint32_t kKvExtClkLevelBytes = 12;        // SMU7_Fusion_ExtClkLevel
namespace kvdpm {   // field offsets in SMU7_Fusion_DpmTable
inline constexpr uint32_t kGraphicsDpmLevelCount = 0x04C, kUvdLevelCount = 0x04E, kVceLevelCount = 0x04F, kAcpLevelCount = 0x050,
                          kSamuLevelCount = 0x051, kFpsHighT = 0x052, kGraphicsLevel = 0x054, kUvdLevel = 0x148, kVceLevel = 0x1C8,
                          kAcpLevel = 0x228, kSamuLevel = 0x288, kUvdBootLevel = 0x2E8, kVceBootLevel = 0x2E9, kAcpBootLevel = 0x2EA,
                          kSamuBootLevel = 0x2EB, kUvdInterval = 0x2EC, kVceInterval = 0x2ED, kAcpInterval = 0x2EE, kSamuInterval = 0x2EF,
                          kGraphicsBootLevel = 0x2F0, kGraphicsInterval = 0x2F1, kGraphicsThermThrottleEnable = 0x2F2,
                          kGraphicsVoltageChangeEnable = 0x2F3, kFpsLowT = 0x2F6, kLowSclkInterruptT = 0x2FC;
// Byte offsets inside one SMU7_Fusion_GraphicsLevel.
inline constexpr uint32_t kLevelDeepSleepDivId = 0x16, kLevelClkBypassCntl = 0x17;
}  // namespace kvdpm

// --- Defaults (15.3.3)
inline constexpr uint16_t kKvActivityTarget = 30;
inline constexpr uint32_t kKvMinSclk = 10000;              // 100 MHz in 10 kHz units (also the deep-sleep floor)
inline constexpr uint32_t kKvMaxDeepSleepDivId = 5;
inline constexpr uint8_t kKvHtcLimitDefault = 203, kKvHtcHysteresisDefault = 5;
inline constexpr int32_t kKvThermalLowDefault = 90, kKvThermalHighDefault = 120;
inline constexpr uint8_t kKvAcpBootLevelUnset = 0xFF;      // "forgotten": the next update sends it
inline constexpr uint32_t kKvSystemInfoRevision = 8;
inline constexpr uint16_t kKvNoNbDpmSubsystemVendor = 0x1849;   // SouthernSeaIslands.Dpm.md 6.1: NB DPM not allowed on these boards
inline constexpr uint16_t kKvFpsHigh = 45, kKvFpsLow = 30;

// 6200 - 25 x VID in mV (7- and 8-bit VIDs); a VID above 248 gives 0.
uint32_t kv_vid_to_mv(uint32_t vid);
// DFS bypass codes (15.3.3 step 3): a clock (10 kHz) within 200 of a listed value, else 0.
uint8_t kv_graphics_bypass_code(uint32_t sclk);
uint8_t kv_media_bypass_code(uint32_t clock);
// Step 4 of the state change: the largest id <= 5 with sclk >> id >= 10000, 0 below 10000 or without deep sleep.
uint8_t kv_deep_sleep_divider_id(uint32_t sclk, bool deep_sleep);
// Whether NB DPM is allowed on a board (by its PCI subsystem vendor).
bool kv_nb_dpm_allowed(uint16_t subsystem_vendor);

// --- Platform data (VBIOS IntegratedSystemInfo, read by the AtomBIOS unit)

struct KvAvailableSclk {   // ATOM_AVAILABLE_SCLK_LIST
  uint32_t sclk = 0;        // ulSupportedSCLK, 10 kHz
  uint16_t voltage_index = 0;   // usVoltageIndex (2-bit VID)
  uint16_t voltage_id = 0;      // usVoltageID (7-bit VID)
};

struct KvSystemInfoValues {
  uint32_t content_revision = 0;
  uint32_t boot_sclk = 0, boot_uma_clock = 0;   // 10 kHz
  uint16_t boot_nb_voltage_index = 0;
  uint8_t htc_temperature_limit = 0, htc_hysteresis = 0;
  uint32_t system_config = 0;                   // bit 3: NB DPM present
  uint32_t gpu_cap_info = 0;                    // bit 4 (0x10): DFS bypass allowed
  uint32_t nb_pstate_memory_clock[kKvNbPstates] = {};
  uint32_t nb_pstate_nclk[kKvNbPstates] = {};
  KvAvailableSclk available_sclk[kKvMaxMappingEntries] = {};
};

struct KvSclkVoltage {
  uint32_t sclk = 0;
  uint8_t vid_2bit = 0;
};
struct KvVidMapping {
  uint8_t vid_2bit = 0;
  uint8_t vid_7bit = 0;
};

struct KvPlatform {
  uint32_t boot_sclk = 0, boot_uma_clock = 0;
  uint16_t boot_nb_voltage_index = 0;
  uint8_t htc_temperature_limit = kKvHtcLimitDefault, htc_hysteresis = kKvHtcHysteresisDefault;
  bool nb_dpm_present = false;
  bool dfs_bypass_allowed = false;
  uint32_t nb_pstate_memory_clock[kKvNbPstates] = {};
  uint32_t nb_pstate_nclk[kKvNbPstates] = {};
  KvSclkVoltage sclk_map[kKvMaxMappingEntries] = {};   // strictly increasing clocks
  uint8_t sclk_map_count = 0;
  KvVidMapping vid_map[kKvMaxVidEntries] = {};          // compacted
  uint8_t vid_map_count = 0;
};

enum class KvStatus : uint8_t {
  Ok,
  BadPlatform,    // IntegratedSystemInfo is not revision 8, or the HTC limit is not above the hysteresis, or a VID index is beyond 3
  BadTable,       // a dependency table with more than 8 entries, or no graphics level at all
  NoDivider,      // the AtomBIOS post-divider query failed
  SmcAccess,      // an SMC RAM access was refused (outside the RAM)
  MessageFailed,  // the SMU answered a message with a failure (see failed_message())
  HookFailed,     // a hook (DIDT) reported a failure
  NotEnabled,     // the operation needs enable() first
  BadState,       // a power state with no level or more than kKvMaxStateLevels
};
const char* kv_status_name(KvStatus status);

[[nodiscard]] KvStatus kv_parse_platform(const KvSystemInfoValues& values, KvPlatform* out);

// --- Dependency tables (VBIOS power-play; voltages are VID codes as stored)

struct KvClockVoltage {
  uint32_t clock = 0;   // 10 kHz
  uint16_t vid = 0;
};
struct KvUvdClockVoltage {
  uint32_t vclk = 0, dclk = 0;
  uint16_t vid = 0;
};
struct KvVceClockVoltage {
  uint32_t evclk = 0, ecclk = 0;
  uint16_t vid = 0;
};
struct KvTables {
  ArrayView<const KvClockVoltage> vddc_on_sclk;
  ArrayView<const KvUvdClockVoltage> uvd;
  ArrayView<const KvVceClockVoltage> vce;
  ArrayView<const KvClockVoltage> samu;
  ArrayView<const KvClockVoltage> acp;
};

// Capabilities and policy (SouthernSeaIslands.Dpm.md 6.1 for the defaults: kv_default_caps()).
struct KvCaps {
  bool nb_dpm_allowed = true;           // policy (board); the system-info "NB DPM present" is separate
  bool bapm = false;                    // Kabini and Mullins by default
  bool cac = true;
  bool sclk_deep_sleep = true;
  bool auto_thermal_throttling = true;
  bool disable_nb_ps3_on_battery = false;
  bool fps_cap = false;
  bool stable_pstate = false;
  bool uvd_power_gating = true;
  bool uvd_dpm = true;
  bool vce_power_gating = false;
  bool samu_power_gating = false;
  bool acp_power_gating = false;
  bool low_sclk_interrupt = false;
  bool sq_ramping = false, db_ramping = false, td_ramping = false, tcp_ramping = false;   // DIDT, off by default
  uint32_t high_voltage_limit_mv = 0;   // 0: no limit
};
KvCaps kv_default_caps(Chip chip, uint16_t subsystem_vendor);

class IKvDpmHooks {
 public:
  // The engine-PLL post divider the VBIOS computes for a clock (AtomBIOS COMPUTE_ENGINE_PLL_PARAM). Empty: the query failed.
  virtual Optional<uint8_t> engine_post_divider(uint32_t clock_10khz) = 0;
  // Sets or clears `bits` of a DIDT-space register (inside RLC safe mode, as the GC 7 family programs it). False: it failed.
  [[nodiscard]] virtual bool didt_update(uint32_t didt_register, uint32_t bits, bool set) = 0;
  // The VCE block's own clock gating (VCE start: off, VCE stop: on).
  virtual void vce_clock_gating(bool gate) = 0;

 protected:
  constexpr IKvDpmHooks() = default;
  ~IKvDpmHooks() = default;
};

// One requested power state.
inline constexpr uint32_t kKvMaxStateLevels = 8;
struct KvPowerState {
  uint32_t sclk[kKvMaxStateLevels] = {};   // 10 kHz, ascending
  uint8_t level_count = 0;
  uint32_t vclk = 0, dclk = 0;             // UVD clocks of the state (video when either is set)
  bool battery = false;                    // the battery UI class
};
struct KvContext {
  bool ac_power = true;
  uint32_t active_displays = 0;
  bool vce_active = false;
  uint32_t vce_sclk = 0, evclk = 0, ecclk = 0;   // the current VCE state's clocks
  uint32_t low_sclk_interrupt_t = 0;              // LowSclkInterruptT, with the low-SCLK notification cap
};

// What the state change computed (also what AmdFwKvDpm keeps).
struct KvGraphicsLevel {
  uint32_t min_vdd_nb = 0;     // mV
  uint32_t sclk = 0;           // 10 kHz
  uint8_t vid = 0, vid_offset = 0;
  uint16_t activity_target = 0;
  uint8_t power_throttle = 0, gnb_slow = 0, force_nb_ps1 = 0, sclk_did = 0, display_watermark = 0, enabled_for_activity = 0,
          enabled_for_throttle = 0, up_h = 0, down_h = 0, voltage_down_h = 0, deep_sleep_div_id = 0, clk_bypass_cntl = 0;
};
// The 28-byte big-endian image of one level (SouthernSeaIslands.Smc.md section 4).
void kv_encode_graphics_level(const KvGraphicsLevel& level, ByteView out);

struct KvMediaLevel {
  uint32_t clock = 0, clock2 = 0;   // UVD: VCLK, DCLK; others: the one clock
  uint16_t min_voltage = 0;         // mV
  uint8_t divider = 0, divider2 = 0, bypass = 0, bypass2 = 0;
};

enum class KvForcedLevel : uint8_t { Auto, High, Low };

class AmdFwKvDpm {
 public:
  // `chip` is Kaveri, Kabini or Mullins; `mailbox` the Smu7Fusion mailbox on the same register space as `smc` (kv_access_layout()).
  AmdFwKvDpm(AmdFwSmc& smc, LegacyMailbox& mailbox, IKvDpmHooks& hooks, Chip chip, const KvPlatform& platform, const KvCaps& caps);
  AmdFwKvDpm(const AmdFwKvDpm&) = delete;
  AmdFwKvDpm& operator=(const AmdFwKvDpm&) = delete;

  // Copies the dependency tables (voltages converted to mV once). BadTable for more than 8 entries in any of them.
  [[nodiscard]] KvStatus set_tables(const KvTables& tables);

  // The enable sequence (15.3.3 steps 1 to 11).
  [[nodiscard]] KvStatus enable();
  // The late part: the thermal interrupt range (step 12, `low`..`high` in degrees C) with the interrupts on, then the multimedia
  // blocks power-gated (ACP, SAMU, VCE, UVD).
  [[nodiscard]] KvStatus late_enable(int32_t low = kKvThermalLowDefault, int32_t high = kKvThermalHighDefault);
  // The disable sequence.
  [[nodiscard]] KvStatus disable();

  // The power-state change (15.3.3 "Changing the power state").
  [[nodiscard]] KvStatus set_power_state(const KvPowerState& state, const KvContext& context);
  [[nodiscard]] KvStatus force_level(KvForcedLevel level);

  // Multimedia power gating. Ungate: power message ON (with that block's power gating), then the DPM update; the caller ungates the
  // engine afterwards. Gate: the caller gates the engine first; then the DPM disable and the power message OFF. ACP is a no-op on
  // Kabini and Mullins. VCE's DPM side follows the state change (evclk); these send only VCE's power message.
  [[nodiscard]] KvStatus set_uvd_gated(bool gate);
  [[nodiscard]] KvStatus set_vce_gated(bool gate);
  [[nodiscard]] KvStatus set_samu_gated(bool gate);
  [[nodiscard]] KvStatus set_acp_gated(bool gate);

  // CG_THERMAL_INT_CTRL: DIG_THERM_INTH = 49 + high, DIG_THERM_INTL = 49 + low (each clamped to 0..255), and the interrupt mask bits.
  void set_thermal_range(int32_t low, int32_t high);
  void set_thermal_interrupt(bool enable);

  // Read-backs.
  int32_t temperature();
  // The current SCLK level and its clock (10 kHz). False when the level is beyond the table.
  [[nodiscard]] bool current_sclk(uint32_t* level, uint32_t* sclk);
  uint32_t current_voltage_mv();

  // The computed state (for the tests and for debug output).
  const KvGraphicsLevel& graphics_level(uint32_t index) const { return levels_[index < kKvMaxLevels ? index : 0]; }
  uint32_t graphics_level_count() const { return level_count_; }
  uint32_t boot_level() const { return boot_level_; }
  uint32_t lowest_valid() const { return lowest_valid_; }
  uint32_t highest_valid() const { return highest_valid_; }
  uint32_t nb_dpm_config() const { return nb_config_; }
  const KvMediaLevel& media_level(uint32_t table, uint32_t index) const;   // table: 0 UVD, 1 VCE, 2 SAMU, 3 ACP
  uint32_t media_level_count(uint32_t table) const;
  uint32_t dpm_table_address() const { return dpm_table_; }
  uint16_t failed_message() const { return failed_message_; }
  SmuStatus failed_status() const { return failed_status_; }
  bool enabled() const { return enabled_; }
  bool nb_dpm_enabled() const { return nb_dpm_on_; }

  // The 2-bit VID conversions of 15.3.3 "Platform data".
  uint32_t vid2_to_mv(uint8_t vid_2bit) const;
  uint8_t vid7_to_vid2(uint32_t vid_7bit) const;

 private:
  struct MediaTable {
    KvMediaLevel levels[kKvMaxLevels] = {};
    uint8_t count = 0;
    uint8_t boot = 0;
  };
  struct SourceEntry {
    uint32_t clock = 0, clock2 = 0;
    uint32_t mv = 0;
    uint16_t vid = 0;   // as stored (the VDDC-on-SCLK table maps it back to a 2-bit VID)
  };
  struct SourceTable {
    SourceEntry entries[kKvMaxLevels] = {};
    uint8_t count = 0;
  };

  bool kabini_class() const { return chip_ == Chip::Kabini || chip_ == Chip::Mullins; }
  [[nodiscard]] KvStatus send(uint32_t message);
  [[nodiscard]] KvStatus send(uint32_t message, uint32_t argument);
  [[nodiscard]] KvStatus query(uint32_t message, uint32_t* result);
  [[nodiscard]] KvStatus write_bytes(uint32_t offset, ConstByteView bytes);
  [[nodiscard]] KvStatus write_u8(uint32_t offset, uint8_t value);
  [[nodiscard]] KvStatus write_be16(uint32_t offset, uint16_t value);
  [[nodiscard]] KvStatus write_be32(uint32_t offset, uint32_t value);

  [[nodiscard]] KvStatus init_graphics_levels();
  [[nodiscard]] KvStatus upload_graphics_levels();
  [[nodiscard]] KvStatus populate_media(uint32_t which);
  [[nodiscard]] KvStatus set_didt(bool enable);
  uint32_t snap_down(uint32_t sclk) const;
  void adjust_state(const KvPowerState& in, const KvContext& context, uint32_t* low, uint32_t* high) const;
  void valid_range(uint32_t low, uint32_t high);
  void nb_settings(const KvPowerState& state, const KvContext& context);
  [[nodiscard]] KvStatus update_dfs_bypass();
  [[nodiscard]] KvStatus force_lowest_or_highest(bool highest);
  [[nodiscard]] KvStatus update_vce(const KvContext& context);
  [[nodiscard]] KvStatus update_acp_boot_level();
  [[nodiscard]] KvStatus enable_nb_dpm();
  [[nodiscard]] KvStatus uvd_dpm(bool gate);
  [[nodiscard]] KvStatus ext_dpm(uint32_t which, bool gate);
  [[nodiscard]] KvStatus set_uvd_gated_locked(bool gate);
  [[nodiscard]] KvStatus set_vce_gated_locked(bool gate);
  [[nodiscard]] KvStatus set_samu_gated_locked(bool gate);
  [[nodiscard]] KvStatus set_acp_gated_locked(bool gate);
  void set_thermal_range_locked(int32_t low, int32_t high);
  void set_thermal_interrupt_locked(bool enable);
  uint32_t valid_mask() const;

  AmdFwSmc& smc_;
  LegacyMailbox& mailbox_;
  IKvDpmHooks& hooks_;
  Chip chip_;
  KvPlatform platform_;
  KvCaps caps_;
  kernel::Mutex mutex_;

  SourceTable sclk_table_;   // VDDC-on-SCLK, mV
  bool has_sclk_table_ = false;
  SourceTable media_source_[4];   // UVD, VCE, SAMU, ACP, mV
  MediaTable media_[4];

  KvGraphicsLevel levels_[kKvMaxLevels] = {};
  uint32_t level_count_ = 0;
  uint32_t boot_level_ = 0;
  uint32_t lowest_valid_ = 0, highest_valid_ = 0;
  uint32_t nb_config_ = 0;
  uint32_t dpm_table_ = 0;
  uint32_t current_evclk_ = 0;
  uint8_t acp_boot_level_ = kKvAcpBootLevelUnset;
  bool force_high_ = false;
  bool enabled_ = false;
  bool nb_dpm_on_ = false;
  bool vce_dpm_on_ = false;
  bool gated_[4] = {};   // UVD, VCE, SAMU, ACP power gated
  uint16_t failed_message_ = 0;
  SmuStatus failed_status_ = SmuStatus::Ok;
};

}  // namespace hardware::amd_fw

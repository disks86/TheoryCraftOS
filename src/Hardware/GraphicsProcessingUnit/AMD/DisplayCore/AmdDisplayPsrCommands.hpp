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

// The DMUB ring commands of panel self refresh (docs/Hardware/AMD/DisplayCore.Sequences.md section 5, layouts of
// DisplayCore.DmubInterface.md): DMUB_CMD__PSR (set version, copy settings, enable, disable, set level, force static, sink vtotal in
// PSR active, power optimisation), DMUB_CMD__REPLAY (FreeSync Panel Replay: copy settings, enable, power optimisation, coasting vtotal,
// both at once, timing sync, frame-update timer, pseudo vtotal, adaptive-sync SDP off, the general sub-commands) and DMUB_CMD__PR (VESA
// Panel Replay: enable, copy settings, state update, general command), and the state codes the GPINT queries return. Pure functions over
// 64-byte slots; AmdDisplayPsr sends them.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

inline constexpr uint8_t kDmubCmdPsr = 64;            // DMUB_CMD__PSR
inline constexpr uint8_t kDmubCmdReplay = 83;         // DMUB_CMD__REPLAY
inline constexpr uint8_t kDmubCmdPanelReplay = 94;    // DMUB_CMD__PR
inline constexpr uint8_t kDmubPsrControlVersion1 = 1; // DMUB_CMD_PSR_CONTROL_VERSION_1, the cmd_version of the PSR commands

// GPINT commands of the state and residency queries (dmub_gpint_command).
inline constexpr uint16_t kDmubGpintGetPsrState = 7;
inline constexpr uint16_t kDmubGpintPsrResidency = 9;
inline constexpr uint16_t kDmubGpintGetReplayState = 13;

enum class DmubPsrCommand : uint8_t {
  SetVersion = 0, CopySettings = 1, Enable = 2, Disable = 3, SetLevel = 4, ForceStatic = 5, SetSinkVtotalInPsrActive = 6, SetPowerOpt = 7,
};
enum class DmubReplayCommand : uint8_t {
  CopySettings = 0, Enable = 1, SetPowerOpt = 2, SetCoastingVtotal = 3, SetPowerOptAndCoastingVtotal = 4, SetTimingSyncSupported = 5,
  SetResidencyFrameupdateTimer = 6, SetPseudoVtotal = 7, DisabledAdaptiveSyncSdp = 8, SetGeneralCmd = 0x10,
};
enum class DmubPanelReplayCommand : uint8_t { Enable = 0, CopySettings = 1, UpdateState = 2, GeneralCmd = 3 };

// enum psr_version (the wire values: PSR1 is 0, PSR-SU 1 is 1).
enum class DmubPsrVersion : uint32_t { Psr1 = 0, PsrSu1 = 1 };
// enum psr_residency_mode.
enum class DmubPsrResidencyMode : uint8_t { Phy = 0, Alpm = 1, EnablementPeriod = 2 };
// enum dmub_alpm_mode.
enum class DmubAlpmMode : uint8_t { AuxWake = 0, AuxLess = 1, Unsupported = 2 };
// dmub_cmd_replay_general_subtype.
enum class DmubReplayGeneral : uint8_t {
  DisabledAdaptiveSyncSdp = 0, DisabledDesyncErrorDetection = 1, UpdateErrorStatus = 2, SetLowRrActivate = 3, VideoConferencing = 4,
  SetContinuouslyResync = 5, SetCoastingVtotalWithoutFrameUpdate = 6, LiveCaptureWithCvt = 7,
};
// dmub_cmd_panel_replay_state_update_subtype: the update_flag bits of PR_UPDATE_STATE (1 << subtype).
enum class DmubPanelReplayUpdate : uint8_t { CoastingVtotal = 1, SyncMode = 2, RuntimeFlags = 3, PseudoVtotal = 4 };

// union dmub_psr_debug_flags.
inline constexpr uint32_t kDmubPsrDebugVisualConfirm = 1u << 0, kDmubPsrDebugForceFullFrameUpdate = 1u << 1;
inline constexpr uint32_t kDmubPsrDebugUseHwLockMgr = 1u << 2, kDmubPsrDebugForceWakeupByTps3 = 1u << 3;
// union replay_hw_flags / pr_hw_flags (the bit positions differ between the two from bit 4).
inline constexpr uint32_t kDmubReplayHwAllowAlpmFwStandby = 1u << 0, kDmubReplayHwDsc = 1u << 1, kDmubReplayHwFec = 1u << 2;
inline constexpr uint32_t kDmubReplayHwSmuOptimizations = 1u << 3, kDmubReplayHwForceWakeupByTps3 = 1u << 6, kDmubReplayHwAlpmModeShift = 8;
inline constexpr uint32_t kDmubPrHwForceWakeupByTps3 = 1u << 5, kDmubPrHwAlpmModeShift = 7;

// PSR_COPY_SETTINGS data (dmub_cmd_psr_copy_settings_data).
struct DmubPsrCopySettings {
  uint32_t debug = kDmubPsrDebugUseHwLockMgr;
  uint16_t psr_level = 0;
  uint8_t dpp = 0, mpcc = 0, opp = 0, otg = 0, dig_fe = 0, dig_be = 0, dp_phy = 0, aux = 0;
  bool smu_optimizations = false, multi_display_optimizations = false;
  uint8_t frame_delay = 0;
  bool frame_capture_indication = false;
  uint8_t su_y_granularity = 0;            // 0 when the panel does not require one
  bool line_capture_indication = false;
  uint16_t init_sdp_deadline = 0;
  uint8_t rate_control_caps = 0;
  bool force_ffu_mode = false;
  uint32_t line_time_us = 0;
  bool fec_enabled = false;
  uint8_t fec_enable_delay_100us = 0;
  uint8_t panel = 0;
  bool dsc_enabled = false;
  bool use_phy_fsm = false;
  uint8_t relock_delay_frames = 0;
  bool esd_recovery = false;
  uint16_t dsc_slice_height = 0;
  uint16_t poweroff_before_vertical_line = 0;
  bool power_down_phy_before_disable_stream = false;
};

// False when the slot is shorter than 64 bytes.
[[nodiscard]] bool dmub_build_psr_set_version(ByteView command64, DmubPsrVersion version, uint8_t panel);
[[nodiscard]] bool dmub_build_psr_copy_settings(ByteView command64, const DmubPsrCopySettings& settings);
// PSR_ENABLE / PSR_DISABLE: command version 1 and the panel; phy_fsm_state and phy_rate stay 0 (the firmware's own choice).
[[nodiscard]] bool dmub_build_psr_enable(ByteView command64, bool enable, uint8_t panel);
[[nodiscard]] bool dmub_build_psr_set_level(ByteView command64, uint16_t level, uint8_t panel);
[[nodiscard]] bool dmub_build_psr_force_static(ByteView command64, uint8_t panel);
[[nodiscard]] bool dmub_build_psr_set_vtotal(ByteView command64, uint16_t vtotal_idle, uint16_t vtotal_su, uint8_t panel);
[[nodiscard]] bool dmub_build_psr_set_power_opt(ByteView command64, uint32_t power_opt, uint8_t panel);

// struct dmub_alpm_auxless_data.
struct DmubAlpmAuxless {
  uint16_t lfps_setup_ns = 0, lfps_period_ns = 0, lfps_silence_ns = 0, lfps_t1_t2_override_us = 0;
  int16_t lfps_t1_t2_offset_us = 0;
  uint8_t lttpr_count = 0;
};
// REPLAY_COPY_SETTINGS data (dmub_cmd_replay_copy_settings_data).
struct DmubReplayCopySettings {
  uint32_t debug = 0;
  uint32_t flags = 0;              // replay_hw_flags
  uint8_t dpp = 0, otg = 0, dig_fe = 0, dig_be = 0, aux = 0, panel = 0, dp_phy = 0;
  uint8_t pixel_deviation_per_line = 0, max_deviation_line = 0;   // DPCD 0x379, 0x37A
  uint32_t line_time_ns = 0;
  bool smu_optimizations = false, timing_sync_supported = false, use_phy_fsm = false;
  DmubAlpmAuxless auxless;
  uint8_t hpo_stream_encoder = 0, hpo_link_encoder = 0;
  bool fast_resync_in_ultra_sleep = false;
};
[[nodiscard]] bool dmub_build_replay_copy_settings(ByteView command64, const DmubReplayCopySettings& settings);
[[nodiscard]] bool dmub_build_replay_enable(ByteView command64, bool enable, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_set_power_opt(ByteView command64, uint32_t power_opt, uint8_t panel);
// REPLAY_SET_COASTING_VTOTAL: the 32-bit vtotal as low and high halves, and the frame skip number.
[[nodiscard]] bool dmub_build_replay_set_coasting_vtotal(ByteView command64, uint32_t vtotal, uint16_t frame_skip, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_set_power_opt_and_coasting_vtotal(ByteView command64, uint32_t power_opt, uint32_t vtotal,
                                                                      uint16_t frame_skip, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_set_timing_sync(ByteView command64, bool supported, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_set_frameupdate_timer(ByteView command64, bool enable, uint16_t frame_count, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_set_pseudo_vtotal(ByteView command64, uint16_t vtotal, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_disable_adaptive_sync_sdp(ByteView command64, bool force_disabled, uint8_t panel);
[[nodiscard]] bool dmub_build_replay_general(ByteView command64, DmubReplayGeneral subtype, uint32_t param1, uint32_t param2, uint8_t panel);

// PR_COPY_SETTINGS data (dmub_cmd_pr_copy_settings_data).
struct DmubPanelReplayCopySettings {
  uint32_t debug = 0;
  uint32_t flags = 0;              // pr_hw_flags
  uint8_t dpp = 0, otg = 0, dig_fe = 0, dig_be = 0, aux = 0, panel = 0, dp_phy = 0;
  bool smu_optimizations = false;
  uint32_t line_time_ns = 0, pixel_clock_100hz = 0, sink_pixel_clock_100hz = 0;
  DmubAlpmAuxless auxless;
  uint16_t dsc_slice_height = 0;
  bool use_phy_fsm = false;
  uint8_t hpo_stream_encoder = 0, hpo_link_encoder = 0;
  bool su_granularity_needed = false;
  uint16_t su_x_granularity = 0, su_y_granularity_extended = 0;
  uint8_t su_y_granularity = 0;
  uint8_t main_link_activity_option = 0;   // pr_ml_activity_option
};
[[nodiscard]] bool dmub_build_panel_replay_copy_settings(ByteView command64, const DmubPanelReplayCopySettings& settings);
[[nodiscard]] bool dmub_build_panel_replay_enable(ByteView command64, bool enable, uint8_t panel, uint8_t hpo_stream_encoder = 0,
                                                  uint8_t hpo_link_encoder = 0);
struct DmubPanelReplayState {
  uint32_t update_flags = 0;       // bit (1 << DmubPanelReplayUpdate) per field that carries a new value
  uint32_t coasting_vtotal = 0, sync_mode = 0, pseudo_vtotal = 0;
  uint32_t runtime_flags = 0;      // dmub_pr_runtime_flags
};
[[nodiscard]] bool dmub_build_panel_replay_update_state(ByteView command64, const DmubPanelReplayState& state, uint8_t panel);
[[nodiscard]] bool dmub_build_panel_replay_general(ByteView command64, uint8_t subtype, uint32_t data, uint8_t panel);

// State codes (Sequences 5.2, enum replay_state, enum pr_state). Anything outside the lists is invalid: query again.
[[nodiscard]] bool dmub_psr_state_valid(uint32_t state);
[[nodiscard]] bool dmub_replay_state_valid(uint32_t state);
[[nodiscard]] bool dmub_panel_replay_state_valid(uint32_t state);

}  // namespace hardware::amd_display

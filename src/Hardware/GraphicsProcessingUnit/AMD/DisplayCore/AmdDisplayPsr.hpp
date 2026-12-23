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

// Panel self refresh through the DMCUB (docs/Hardware/AMD/DisplayCore.md 15.5, DisplayCore.Sequences.md 5.1 to 5.3): PSR and PSR-SU
// set-up (the sink's DPCD 0x170, 0x116 and 0x375, the PSR level, SET_VERSION and COPY_SETTINGS with the sink quirks), enable and disable
// waited for through GPINT GET_PSR_STATE, level, sink vtotal, power optimisation, force static and the residency query; FreeSync Panel
// Replay (DPCD 0x37B and 0x116, COPY_SETTINGS with the line time in ns, enable waited for through GET_REPLAY_STATE, power optimisation and
// coasting vtotal, the general sub-commands); VESA Panel Replay (DPCD 0x1B0/0x1B1/0x116/0x37B, PR_COPY_SETTINGS, PR_ENABLE, state
// updates, the static-screen frame count of non-embedded links).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPsrCommands.hpp"

namespace hardware::amd_display {

// DPCD addresses of 5.1 to 5.3.
inline constexpr uint32_t kDpcdPsrSupport = 0x070, kDpcdPsrConfiguration = 0x170, kDpcdAlpmConfiguration = 0x116;
inline constexpr uint32_t kDpcdPsrActiveVtotalControl = 0x375, kDpcdReplayDeviation = 0x379, kDpcdReplayMaxDeviationLines = 0x37A;
inline constexpr uint32_t kDpcdFreesyncReplayConfiguration = 0x37B, kDpcdPanelReplayConfiguration = 0x1B0, kDpcdPanelReplayConfiguration2 = 0x1B1;
inline constexpr uint32_t kDpcdSinkOui = 0x400, kDpcdSinkDeviceIdString = 0x403;

// DPCD 0x170 (5.1 step 2).
inline constexpr uint8_t kPsrConfigEnable = 1u << 0, kPsrConfigCrcVerification = 1u << 2, kPsrConfigFrameCapture = 1u << 3;
inline constexpr uint8_t kPsrConfigIrqHpdOnCrcError = 1u << 5, kPsrConfigPsr2Enable = 1u << 6, kPsrConfigEarlyTransport = 1u << 7;
// DPCD 0x116 (ALPM).
inline constexpr uint8_t kAlpmEnable = 1u << 0, kAlpmAuxlessModeSelect = 1u << 2, kAlpmAcdsPeriod = 1u << 3;
// DPCD 0x37B (FreeSync Replay).
inline constexpr uint8_t kReplayConfigEnable = 1u << 0, kReplayConfigStateTransitionErrorDetection = 1u << 2;
inline constexpr uint8_t kReplayConfigFrameSkippingErrorDetection = 1u << 4, kReplayConfigFrameSkipping = 1u << 5;
// DPCD 0x1B0 / 0x1B1 (VESA Panel Replay; the bit order of 5.3, which is the DisplayPort standard's PANEL_REPLAY_CONFIG layout).
inline constexpr uint8_t kPanelReplayEnable = 1u << 0, kPanelReplayCrc = 1u << 1, kPanelReplayIrqAsSdpMissing = 1u << 2;
inline constexpr uint8_t kPanelReplayIrqVscUncorrectable = 1u << 3, kPanelReplayIrqRfbError = 1u << 4, kPanelReplayIrqActiveFrameCrc = 1u << 5;
inline constexpr uint8_t kPanelReplaySelectiveUpdate = 1u << 6, kPanelReplayEarlyTransport = 1u << 7;
inline constexpr uint8_t kPanelReplay2SuYGranularityExtended = 1u << 2;

// The PSR level bits of 5.1 step 5.
inline constexpr uint16_t kPsrLevelSkipCrtcDisable = 1u << 4, kPsrLevelDisableEntryAbort = 1u << 8, kPsrLevelAlpmDefaultPowerDown = 1u << 11;
// The level for this chip: bits 8 and 11 always; bit 4 on every DCN except Yellow Carp, GC 10.3.6, GC 11.0.1 and GC 11.5.4, where it is set
// only when Z10 is disabled or `force_skip_crtc_disable` asks.
[[nodiscard]] uint16_t amd_display_psr_level(const AmdDisplayIdentity& identity, bool z10_disabled, bool force_skip_crtc_disable);

// What the panel reported (DPCD 0x070, 0x400..0x408, the PSR-SU capabilities).
struct AmdDisplayPsrSink {
  bool supported = false;             // DPCD 0x070 non-zero
  bool su = false;                    // PSR-SU (PSR2) is to be used
  bool crc_verification = false, frame_capture_indication = false, early_transport = false;
  bool su_granularity_required = false;
  uint8_t su_y_granularity = 0;
  bool active_vtotal_control = false; // the panel supports PSR-active vtotal control (DPCD 0x375)
  uint8_t rate_control_caps = 0;
  uint32_t oui = 0;                   // DPCD 0x400..0x402 as a 24-bit big-endian number
  uint8_t device_id[6] = {};          // DPCD 0x403..0x408
};

// The eDP pipe and link (instances are 0-based hardware instances).
struct AmdDisplayPsrPipe {
  uint8_t otg = 0, opp = 0, mpcc = 0, dpp = 0;
  uint8_t dig_fe = 0;                 // the stream encoder (preferred engine)
  uint8_t transmitter = 0;            // DIG back end and DP PHY
  uint8_t aux = 0;
  uint8_t panel = 0;                  // the panel instance the firmware addresses
};

struct AmdDisplayPsrConfig {
  AmdDisplayPsrSink sink;
  AmdDisplayPsrPipe pipe;
  uint32_t h_total = 0, pixel_clock_khz = 0;
  uint16_t init_sdp_deadline = 0;     // SDP transmit line deadline of the PSR context
  bool smu_optimizations = false, multi_display_optimizations = false;
  bool fec_enabled = false, dsc_enabled = false;
  uint8_t fec_enable_delay_100us = 0;
  uint16_t dsc_slice_height = 0;
  bool z10_disabled = false, force_skip_crtc_disable = false;
  bool use_phy_fsm = false, visual_confirm = false;
};

// The settings 5.1 step 7 sends, from a configuration (pure; exposed for the tests and for callers that send it themselves).
[[nodiscard]] AmdDisplayStatus amd_display_psr_settings(const AmdDisplayIdentity& identity, const AmdDisplayPsrConfig& config,
                                                        DmubPsrCopySettings* out);
// FreeSync Replay line time of 5.3 step 2: h_total x 10^6 / pixel clock (kHz) + 1, in ns.
[[nodiscard]] uint32_t amd_display_replay_line_time_ns(uint32_t h_total, uint32_t pixel_clock_khz);
// The static-screen frame count of a non-embedded Panel Replay link: 2, or (refresh + 10) / 20 above 40 Hz (at least 50 ms).
[[nodiscard]] uint32_t amd_display_replay_static_frames(uint32_t refresh_hz);

struct AmdDisplayReplayConfig {
  AmdDisplayPsrPipe pipe;
  uint32_t h_total = 0, pixel_clock_khz = 0, sink_pixel_clock_khz = 0;
  uint8_t dp_phy = 0;
  bool alpm_supported = false, auxless_alpm = false;
  DmubAlpmAuxless auxless;
  bool smu_optimizations = false, timing_sync_supported = false, fast_resync_in_ultra_sleep = false;
  bool fec_enabled = false, dsc_enabled = false, wakeup_by_tps3 = false;
  uint32_t debug = 0;
  // VESA Panel Replay only.
  bool embedded = true;               // eDP: the error reporting and SU bits of 0x1B0
  bool selective_update = false, early_transport = false, su_y_granularity_extended = false, frame_skipping = false;
  bool su_granularity_needed = false;
  uint16_t su_x_granularity = 0, su_y_granularity_extended_caps = 0, dsc_slice_height = 0;
  uint8_t su_y_granularity = 0, main_link_activity_option = 0;
  uint8_t hpo_stream_encoder = 0, hpo_link_encoder = 0;
};

class AmdDisplayPsr {
 public:
  AmdDisplayPsr(AmdDisplayDmub& dmub, IDpcdAux& aux, driver::ITimeSource& time, const AmdDisplayIdentity& identity)
      : dmub_(dmub), aux_(aux), time_(time), identity_(identity) {}

  // 5.1: the sink's DPCD, the version and the settings. BadArgument for a timing without a pixel clock or a sink without PSR.
  [[nodiscard]] AmdDisplayStatus setup_psr(const AmdDisplayPsrConfig& config);
  // 5.2: PSR_ENABLE or PSR_DISABLE; with `wait`, poll GET_PSR_STATE every 500 us up to 1000 times (not state 0 for enable, state 0
  // for disable; invalid codes are queried again within the same budget).
  [[nodiscard]] AmdDisplayStatus enable_psr(bool enable, bool wait);
  [[nodiscard]] AmdDisplayStatus psr_state(uint32_t* state);
  // PSR_SET_LEVEL, only while PSR is enabled (BadArgument otherwise).
  [[nodiscard]] AmdDisplayStatus set_psr_level(uint16_t level);
  [[nodiscard]] AmdDisplayStatus set_psr_vtotal(uint16_t vtotal_idle, uint16_t vtotal_su);
  [[nodiscard]] AmdDisplayStatus set_psr_power_opt(uint32_t power_opt);
  [[nodiscard]] AmdDisplayStatus force_psr_static();
  // GPINT PSR_RESIDENCY with panel << 8 | mode; the firmware's answer in SCRATCH7.
  [[nodiscard]] AmdDisplayStatus psr_residency(DmubPsrResidencyMode mode, uint32_t* residency);

  // 5.3 FreeSync Replay set-up (steps 1 to 4).
  [[nodiscard]] AmdDisplayStatus setup_replay(const AmdDisplayReplayConfig& config);
  // REPLAY_ENABLE {1/0}; with `wait` the GET_REPLAY_STATE polling of PSR.
  [[nodiscard]] AmdDisplayStatus enable_replay(bool enable, bool wait);
  [[nodiscard]] AmdDisplayStatus replay_state(uint32_t* state);
  [[nodiscard]] AmdDisplayStatus set_replay_power_opt(uint32_t power_opt);
  [[nodiscard]] AmdDisplayStatus set_replay_coasting_vtotal(uint32_t vtotal, uint16_t frame_skip);
  [[nodiscard]] AmdDisplayStatus set_replay_power_opt_and_coasting_vtotal(uint32_t power_opt, uint32_t vtotal, uint16_t frame_skip);
  [[nodiscard]] AmdDisplayStatus set_replay_timing_sync(bool supported);
  [[nodiscard]] AmdDisplayStatus set_replay_frameupdate_timer(bool enable, uint16_t frame_count);
  [[nodiscard]] AmdDisplayStatus set_replay_pseudo_vtotal(uint16_t vtotal);
  [[nodiscard]] AmdDisplayStatus disable_replay_adaptive_sync_sdp(bool force_disabled);
  [[nodiscard]] AmdDisplayStatus replay_general(DmubReplayGeneral subtype, uint32_t param1, uint32_t param2);

  // 5.3 VESA Panel Replay set-up; PR_ENABLE; PR_UPDATE_STATE.
  [[nodiscard]] AmdDisplayStatus setup_panel_replay(const AmdDisplayReplayConfig& config);
  [[nodiscard]] AmdDisplayStatus enable_panel_replay(bool enable);
  [[nodiscard]] AmdDisplayStatus update_panel_replay(const DmubPanelReplayState& state);

  bool psr_ready() const { return psr_ready_; }
  bool psr_enabled() const { return psr_enabled_; }
  bool replay_ready() const { return replay_ready_; }
  DmubStatus dmub_status() const { return dmub_status_; }

  static constexpr uint64_t kStatePollUs = 500;
  static constexpr uint32_t kStatePolls = 1000;
  static constexpr uint64_t kCommandTimeoutUs = 100'000;
  static constexpr uint64_t kGpintTimeoutUs = 30'000;

 private:
  [[nodiscard]] AmdDisplayStatus send(ByteView command, bool built);
  [[nodiscard]] AmdDisplayStatus write_dpcd(uint32_t address, uint8_t value);
  [[nodiscard]] AmdDisplayStatus query(uint16_t gpint, uint32_t* state);
  // Poll until the state is (want_zero) or is not (!want_zero) 0, using `valid` to skip invalid codes.
  [[nodiscard]] AmdDisplayStatus wait_state(uint16_t gpint, bool want_zero, bool (*valid)(uint32_t));
  [[nodiscard]] AmdDisplayStatus require_replay() const { return replay_ready_ ? AmdDisplayStatus::Ok : AmdDisplayStatus::BadArgument; }

  AmdDisplayDmub& dmub_;
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
  AmdDisplayIdentity identity_;
  uint8_t panel_ = 0, hpo_stream_ = 0, hpo_link_ = 0;
  bool psr_ready_ = false, psr_enabled_ = false, replay_ready_ = false, panel_replay_ready_ = false;
  DmubStatus dmub_status_ = DmubStatus::Ok;
};

}  // namespace hardware::amd_display

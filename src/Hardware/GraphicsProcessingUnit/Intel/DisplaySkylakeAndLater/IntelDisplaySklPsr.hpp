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

// Panel Self Refresh, Panel Replay, ALPM and LOBF (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.11.1-12.11.3 and 12.11.5):
//
//   read_psr_sink_caps   the sink's PSR, ALPM and Panel Replay capabilities over DPCD, with the granularity defaults (12.11.2)
//   compute_alpm         the eDP wake times in lines, the version 20+ entry check and the AUX-less wake parameters (12.11.5)
//   compute_psr          where PSR1, PSR2 or Panel Replay is possible (12.11.1), the setup time, the SU granularity, the guard
//                        band, and the register values of 12.11.3 (EDP_PSR_CTL, EDP_PSR2_CTL, EDP_PSR_DEBUG, ALPM_CTL, ...)
//   lobf_allowed         link off between frames without PSR (12.11.5)
//   IntelDisplaySklPsr   the sink enable, the source enable with its workarounds, activation and exit, disable, pause and resume,
//                        the wait before a pipe update, front-buffer invalidate and flush, the PSR interrupt, the sink's IRQ_HPD
//                        errors, and LOBF on its own
//
// Selective fetch (12.11.4) is IntelDisplaySklSelFetch.hpp. The DPCD addresses and bit positions of the sink side are the eDP and
// DisplayPort standards' (the document names the registers; the status file lists which positions came from the standard).
//
// Thread context only (the waits sleep: 2 s for idle, 50 ms before an update). The object's state is behind a mutex because the
// interrupt layer's thread half (an error), the IRQ_HPD handler and front-buffer writers reach it while a commit enables it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// ------------------------------------------------------------------ sink side (DPCD)
namespace psrdpcd {
inline constexpr uint32_t kAlpmCap = 0x02E, kPsrSupport = 0x070, kPsrCaps = 0x071, kSuXGranularity = 0x072, kSuYGranularity = 0x074;
inline constexpr uint32_t kPrCapSupport = 0x0B0, kPrCapCapability = 0x0B1, kPrXGranularity = 0x0B2, kPrYGranularity = 0x0B4;
inline constexpr uint32_t kAlpmConfig = 0x116, kPrConfig3 = 0x11A, kPsrEnCfg = 0x170, kPrConfig = 0x1B0, kPrConfig2 = 0x1B1,
                          kSetPower = 0x600;
inline constexpr uint32_t kPsrErrorStatus = 0x2006, kPsrEsi = 0x2007, kPsrStatus = 0x2008, kSyncLatency = 0x2009, kAlpmStatus = 0x200B,
                          kPrErrorStatus = 0x2020, kPrStatus = 0x2022;
// 0x02E
inline constexpr uint8_t kAlpmCapAlpm = 1u << 0, kAlpmCapPmState2a = 1u << 1, kAlpmCapAuxLess = 1u << 2;
// 0x070 values
inline constexpr uint8_t kPsr1 = 1, kPsr2 = 2, kPsr2YCoord = 3, kPsr2YCoordEt = 4;
// 0x071
inline constexpr uint8_t kCapsNoTrainOnExit = 1u << 0, kCapsSetupTimeShift = 1, kCapsSetupTimeMask = 7u << 1, kCapsYCoordRequired = 1u << 4,
                         kCapsGranularityRequired = 1u << 5;
// 0x0B0 / 0x0B1
inline constexpr uint8_t kPrSupport = 1u << 0, kPrSuSupport = 1u << 1, kPrEarlyTransport = 1u << 2;
inline constexpr uint8_t kPrDscShift = 1, kPrDscMask = 3u << 1, kPrAsyncVideoNotSupported = 1u << 3, kPrGranularityRequired = 1u << 5,
                         kPrLinkOffAfterAsSdp = 1u << 7;
inline constexpr uint8_t kPrDscSupported = 0, kPrDscFullFrameOnly = 1, kPrDscNotSupported = 2;
inline constexpr uint16_t kPrFullLineGranularity = 0xFFFF;
// 0x116
inline constexpr uint8_t kAlpmEnable = 1u << 0, kAlpmLockErrorIrqHpd = 1u << 1, kAlpmAuxLess = 1u << 2;
// 0x170
inline constexpr uint8_t kEnCfgEnable = 1u << 0, kEnCfgMainLinkActive = 1u << 1, kEnCfgCrcVerification = 1u << 2, kEnCfgFrameCapture = 1u << 3,
                         kEnCfgSuScanlineCapture = 1u << 4, kEnCfgIrqHpdCrcErrors = 1u << 5, kEnCfgPsr2 = 1u << 6, kEnCfgSuEarlyTransport = 1u << 7;
// 0x1B0 / 0x1B1 / 0x11A
inline constexpr uint8_t kPrCfgEnable = 1u << 0, kPrCfgVscSdpCrc = 1u << 1, kPrCfgUnrecoverableError = 1u << 3, kPrCfgRfbStorageError = 1u << 4,
                         kPrCfgActiveFrameCrcError = 1u << 5, kPrCfgSuEnable = 1u << 6, kPrCfgSuEarlyTransport = 1u << 7;
inline constexpr uint8_t kPrCfg2CrcVerification = 1u << 1, kPrCfg2SuScanlineCapture = 1u << 7;
inline constexpr uint8_t kPrCfg3AsSdpSetupTimeMask = 3u << 6, kPrCfg3AsSdpSetupTimeT1 = 0;
// 0x2006 / 0x2020 / 0x2007 / 0x2008 / 0x200B
inline constexpr uint8_t kErrLinkCrc = 1u << 0, kErrRfbStorage = 1u << 1, kErrVscSdpUncorrectable = 1u << 2;
inline constexpr uint8_t kEsiCapsChange = 1u << 0;
inline constexpr uint8_t kSinkStateMask = 7, kSinkInternalError = 7;
inline constexpr uint8_t kAlpmLockTimeoutError = 1u << 0;
}  // namespace psrdpcd

struct PsrSinkCaps {
  uint8_t psr_version = 0;          // DPCD 0x070
  uint8_t psr_caps = 0;             // DPCD 0x071
  bool psr = false, psr2 = false, psr2_early_transport = false;
  uint16_t setup_time_us = 0;       // 330, 275, 220, 165, 110, 55 or 0
  bool setup_time_valid = false;    // codes 7 and above are reserved
  uint16_t su_x_granularity = 4, su_y_granularity = 4;
  uint8_t sync_latency = 8;         // DPCD 0x2009 [3:0]; 8 when unreadable
  bool alpm = false, alpm_aux_less = false, alpm_pm_state_2a = false;
  bool pr = false, pr_su = false, pr_early_transport = false;
  uint8_t pr_dsc = psrdpcd::kPrDscNotSupported;   // DSC decode in Panel Replay (0 with SU, 1 full frames only, 2 none)
  bool pr_async_video_not_supported = false, pr_link_off_after_as_sdp = false;
  uint16_t pr_x_granularity = 4, pr_y_granularity = 4;   // 0xFFFF: full line
};

enum class [[nodiscard]] PsrStatus : uint8_t {
  Ok,
  NotPossible,        // the configuration does not allow it (compute_psr's reason says why)
  NoSuchTranscoder,
  BadMode,            // zero sizes or clocks
  AuxFailed,          // a DPCD transfer failed
  Timeout,            // the PSR state did not reach idle within 2 s (exit) or 50 ms (before an update)
  NotEnabled,         // nothing is enabled
  KeptOff,            // an error disabled it; it stays off until a new enable
  WakeTooLong,        // the wake lines do not fit the version's limit
  DeviceNotAnswering,
};
[[nodiscard]] const char* psr_status_name(PsrStatus status);

// `edp` selects which blocks are read: PSR and ALPM (eDP), Panel Replay (eDP and DP).
[[nodiscard]] PsrStatus read_psr_sink_caps(IDpcdAux& aux, bool edp, PsrSinkCaps* out);

// ------------------------------------------------------------------ ALPM (12.11.5)
struct AlpmInput {
  uint32_t clock_khz = 0, htotal = 0;   // the mode's pixel clock and line length
  uint32_t port_clock = 0;              // link rate in the units of 12.5 (162000 for RBR)
  bool sync_length_quirk = false;       // a panel needing the longer fast-wake sync (precharge 12)
  bool aux_less = false;                // compute the AUX-less wake (eDP Panel Replay, AUX-less LOBF)
};
struct AlpmParams {
  uint32_t io_wake_us = 0, fast_wake_us = 0;
  uint32_t io_wake_lines = 0, fast_wake_lines = 0;   // the programmed values (at least 7)
  uint32_t entry_check_lines = 0;       // version 20+: 2 + ceil(5 us), at most 15
  bool aux_less = false;
  uint32_t aux_less_wake_us = 0, aux_less_wake_lines = 0, silence_period = 0, lfps_half_cycle = 0, lfps_cycle_ns = 0;
};
// The microseconds rounded up to whole lines of the mode.
[[nodiscard]] uint32_t psr_us_to_lines(uint64_t us, uint32_t clock_khz, uint32_t htotal);
// WakeTooLong when a wake time exceeds the version's line limit (8, 12 or 68; AUX-less: 63 lines, silence 255, half cycle 31).
[[nodiscard]] PsrStatus compute_alpm(const DisplayInfo& info, const AlpmInput& in, AlpmParams* out);

// ------------------------------------------------------------------ the decision (12.11.1, 12.11.2, 12.11.3)
enum class PsrMode : uint8_t { None, Psr1, Psr2, PanelReplay };

struct PsrVbt {
  bool present = true;                  // the device has PSR (VBT PSR block)
  uint8_t idle_frames = 0;
  uint16_t tp1_wakeup_us = 0, tp2_tp3_wakeup_us = 0, psr2_tp2_tp3_wakeup_us = 0;
  bool full_link = false;               // below version 12: use link standby
};

struct PsrRequest {
  uint8_t pipe = 0, transcoder = 0, port = 0;
  bool edp = false;
  PsrSinkCaps sink;
  PsrVbt vbt;
  // the mode
  uint32_t clock_khz = 0, htotal = 0, hdisplay = 0, vdisplay = 0, vtotal = 0, vblank_start = 0;
  uint32_t pipe_bpp = 24;
  bool ycbcr420 = false;
  uint32_t port_clock = 0;
  bool uhbr = false, sink_tps3 = false;
  // what else runs on the pipe
  bool dsc = false;
  uint32_t dsc_slice_height = 0;
  bool vrr = false, pipe_crc = false, hdcp = false;
  bool wm_level_disabled = false;       // a watermark level had to be disabled (12.9)
  bool dc3co_allowed = false;
  bool selective_fetch = true;          // use selective fetch where the version has it (12.11.4)
  bool early_transport = true;          // use SU region early transport where both sides have it (20+)
  bool sdp_prior_scanline = false;      // the SDP-prior-scanline indication is used (12.16.6)
  bool dp_tunnel_pr = false;            // a DP tunnel with bandwidth allocation that supports Panel Replay
  bool sync_length_quirk = false;
  bool allow_panel_replay = true, allow_psr2 = true;
  uint32_t guardband_lines = 0;         // the pipe's guard band (12.12)
  uint32_t set_context_latency = 0;
  uint32_t as_sdp_skip_frames = 0;      // version 35: max/min refresh - 1 for periodic AS SDP without VRR, else 0
};

enum class PsrReason : uint8_t {
  None, NotEdp, NoVbtPsr, SinkNoPsr, VrrOn, PipeCrc, WmLevelDisabled, SetupTime, BadSetupTime, Transcoder, Platform, Stepping, Dsc,
  ModeTooLarge, Granularity, Guardband, WakeTime, SinkNoPsr2, NoSelectiveFetch,
};
[[nodiscard]] const char* psr_reason_name(PsrReason reason);

struct PsrConfig {
  PsrMode mode = PsrMode::None;
  PsrReason psr2_reason = PsrReason::None;   // why PSR2/SU was not used (None when it is)
  uint8_t pipe = 0, transcoder = 0, port = 0;
  bool edp = false;
  bool su = false;                  // selective update (PSR2, or Panel Replay with SU)
  bool selective_fetch = false, hw_tracking = false, early_transport = false, sdp_prior_scanline = false;
  bool link_standby = false, dc3co = false, tunnel = false;
  uint8_t entry_setup_frames = 0;
  uint8_t idle_frames = 0, frames_before_su = 0;
  uint16_t su_x_granularity = 0, su_y_granularity = 0;
  uint32_t setup_lines = 0;
  AlpmParams alpm;
  bool alpm_programmed = false;     // version 20+ eDP: ALPM_CTL is written
  bool wa_pkgc_block = false;       // Wa_16025596647
  bool dcpr_latency_removed = false;
  uint32_t wake_guard_lines = 0;    // what the guard band had to hold
  // register values
  uint32_t psr_ctl = 0, psr2_ctl = 0, psr_debug = 0;
  uint32_t alpm_ctl = 0, port_alpm_ctl = 0, port_alpm_lfps_ctl = 0, pr_alpm_ctl = 0;
  // DPCD values
  uint8_t sink_alpm = 0, sink_psr_cfg = 0, sink_pr_cfg = 0, sink_pr_cfg2 = 0;
  bool sink_alpm_write = false;
};

// Chooses the mode (Panel Replay first, then PSR2, then PSR1) and computes everything. Ok with mode None when nothing is possible
// (`psr2_reason` and the returned reason in `*reason` say why); BadMode/NoSuchTranscoder for unusable input.
[[nodiscard]] PsrStatus compute_psr(const DisplayInfo& info, const PsrRequest& request, PsrConfig* out, PsrReason* reason = nullptr);

// Pieces of compute_psr, exposed for the tests and the family units.
[[nodiscard]] bool psr2_transcoder_ok(const DisplayInfo& info, uint8_t transcoder);
[[nodiscard]] bool psr_hw_tracking(const DisplayInfo& info);          // the version has PSR2 hardware tracking
[[nodiscard]] bool psr_selective_fetch(const DisplayInfo& info);      // version 12+
[[nodiscard]] bool panel_replay_source(const DisplayInfo& info, bool edp, uint8_t pipe);
// EDP_PSR_CTL TP time codes from the VBT wake-up times; EDP_PSR2_CTL TP2 code.
[[nodiscard]] uint32_t psr1_tp_code(uint16_t us);
[[nodiscard]] uint32_t psr2_tp2_code(uint16_t us);
// EDP_PSR2_CTL's I/O buffer wake and fast wake fields for `lines`, per version (ADL-P's Wa_22012278275 code map).
[[nodiscard]] uint32_t psr2_wake_fields(const DisplayInfo& info, uint32_t io_lines, uint32_t fast_lines);
// The bits of EDP_PSR_IIR (below version 12) for a transcoder: eDP at 0, A-C at 8 + 8n; (pre-entry, post-exit, error) = shift 0/1/2.
[[nodiscard]] uint32_t psr_legacy_irq_shift(uint8_t transcoder);
[[nodiscard]] uint32_t dcpr_latency_removed_bit(uint8_t pipe);

// LOBF (version 20+, eDP, no PSR, fixed refresh through the VRR timing generator with AS SDP, sink ALPM).
struct LobfInput {
  bool edp = false, psr = false, fixed_refresh_tg = false, as_sdp = false, sink_alpm = false;
  uint32_t vblank_lines = 0, guardband_lines = 0, set_context_latency = 0, vtotal = 0, vsync_start = 0;
};
[[nodiscard]] bool lobf_allowed(const DisplayInfo& info, const LobfInput& in, const AlpmParams& alpm);

// ------------------------------------------------------------------ the source
struct PsrEvent {
  bool error = false, post_exit = false, pre_entry = false;
  uint32_t exit_reason = 0;         // PSR_EVENT after a post-exit
};

// The PHY PSR lane power state of DG2's Synopsys PHY (12.6.4): `snps_set_psr_lane_power` on the port; a hook so the tests can see it.
class IPsrPhyHooks {
 public:
  virtual void psr_lane_power(uint8_t port, bool may_power_down) = 0;

 protected:
  IPsrPhyHooks() = default;
  ~IPsrPhyHooks() = default;
};

class IntelDisplaySklPsr {
 public:
  static constexpr uint64_t kIdleTimeoutUs = 2'000'000, kUpdateTimeoutUs = 50'000, kPollUs = 1000;
  static constexpr uint32_t kTransDp2PanelReplay = 1u << 30, kTransDp2PrTunneling = 1u << 26;
  static constexpr uint32_t kChickenPar1IgnoreHwTracking = 1u << 1;
  static constexpr uint32_t kChickenTransVscHeader = 1u << 12, kChickenTransAddLineCount = 1u << 15, kChickenTrans1BasedX = 1u << 18;
  static constexpr uint32_t kClkgateMiscDmasc = 1u << 21, kMtlClkgateTransDmasc = 1u << 7, kDcpr4BlockDc3co = 1u << 24;
  static constexpr uint32_t kPkgcBlockAlways = 1u << 31;

  // `phy` may be null (the DG2 lane power state is then left to the caller).
  IntelDisplaySklPsr(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IDpcdAux& aux,
                     IPsrPhyHooks* phy = nullptr)
      : r_(registers), time_(time), info_(info), aux_(aux), phy_(phy) {}

  // After the pipe runs with its planes: the sink (ALPM, then the PSR or Panel Replay configuration, D0 on eDP), then the source
  // (EDP_PSR_DEBUG, the interrupts, CHICKEN_PAR1_1, the workarounds, ALPM, TRANS_PUSH) and the activation. Ok with nothing done for
  // mode None.
  [[nodiscard]] PsrStatus enable(const PsrConfig& config);
  // Exit, wait for idle, undo the workarounds, the PHY state, ALPM and the sink configuration. Timeout: the rest was done anyway.
  [[nodiscard]] PsrStatus disable();
  // Around CD clock changes and the like: the first pause exits and waits; resume re-activates after the last pause.
  [[nodiscard]] PsrStatus pause();
  [[nodiscard]] PsrStatus resume();
  // Before a pipe update (vblank evasion): PSR1 waits for EDP_PSR_STATUS idle, PSR2 for EDP_PSR2_STATUS below deep sleep (50 ms).
  [[nodiscard]] PsrStatus wait_for_update();
  // Front-buffer rendering: `invalidate` when a scanned-out buffer is being written, `flush` when the write is done.
  [[nodiscard]] PsrStatus invalidate();
  [[nodiscard]] PsrStatus flush();
  // A forced exit and one full update (CURSURFLIVE).
  void force_update();
  // The interrupt layer's PSR report (IInterruptSink::psr). An error masks the error interrupt and disables PSR for good.
  [[nodiscard]] PsrStatus handle_interrupt(uint32_t iir, PsrEvent* out);
  // An IRQ_HPD short pulse from the sink: its error and status registers; an error disables PSR for good.
  [[nodiscard]] PsrStatus handle_short_pulse(bool* disabled);

  // LOBF without PSR (version 20+ eDP): ALPM_CTL with the LOBF enable and the sink's ALPM; `disable_lobf` clears them.
  [[nodiscard]] PsrStatus enable_lobf(uint8_t transcoder, uint8_t port, const AlpmParams& alpm);
  [[nodiscard]] PsrStatus disable_lobf();

  bool enabled() const;
  bool active() const;
  bool kept_off() const;
  // The continuous full frame of an invalidate is in force (selective fetch must not overwrite PSR2_MAN_TRK_CTL below 20).
  bool continuous_full_frame() const;
  PsrMode mode() const;

 private:
  [[nodiscard]] PsrStatus sink_enable(const PsrConfig& c);
  void sink_disable(const PsrConfig& c);
  void source_enable(const PsrConfig& c);
  void apply_workarounds(const PsrConfig& c, bool on);
  void program_alpm(const PsrConfig& c);
  void activate_locked();
  [[nodiscard]] bool exit_locked();
  [[nodiscard]] bool wait_idle_locked(uint64_t timeout_us);
  [[nodiscard]] PsrStatus disable_locked();
  void force_update_locked();
  void mask_error_locked();
  uint32_t man_trk_full_frame_bits(bool single) const;

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IDpcdAux& aux_;
  IPsrPhyHooks* phy_;
  mutable kernel::Mutex lock_;
  PsrConfig config_;
  bool enabled_ = false, active_ = false, kept_off_ = false, busy_ = false, cff_ = false;
  uint32_t pause_count_ = 0;
  bool lobf_ = false;
  uint8_t lobf_transcoder_ = 0, lobf_port_ = 0;
};

}  // namespace hardware::intel_display_skl

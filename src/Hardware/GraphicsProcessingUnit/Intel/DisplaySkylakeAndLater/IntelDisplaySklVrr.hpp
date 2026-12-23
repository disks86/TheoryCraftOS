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

// Variable refresh rate, CMRR, DC balance and the CMTG (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.12):
//
//   vrr_capable     whether a sink and its path qualify (DP/eDP that ignore the MSA timing, an EDID range wider than 10 Hz, the eDP
//                   VBT flag, no MST, no joined pipes, no HDMI or PCON)
//   compute_vrr     the timing values (vmin, vmax, flipline, the fixed-refresh values), the guard band or pipeline full, the control
//                   value per version, TRANS_VRR_VSYNC, the version 30+ vblank start, the vblank-evasion window, CMRR and DC balance
//   compute_cmrr    the CMRR remainder accumulator (M, N) and the vtotal of a refresh rate that is not a whole number of lines
//   IntelDisplaySklVrr   the programming steps 1-4 (transcoder enable, VRR enable, push, disable), the version 30+ always-on timing
//                   generator, DC balance with its live copies, pipe DMC registers and the DMC trigger event, the flip count
//   IntelDisplaySklCmtg  the common timing generator: start-up sanitizing, enable and disable on version 35 eDP transcoders A/B
//
// The waits sleep (VRR live status, 1 s; CMTG sync and state, 50 ms): thread context only. Not synchronised: a transcoder belongs to
// its commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

// ------------------------------------------------------------------ qualification
struct VrrSink {
  bool dp = false, edp = false, hdmi = false;
  bool ignore_msa = false;        // DPCD 0x007 bit 6 (MSA_TIMING_PAR_IGNORED)
  bool branch_device = false;     // a protocol converter (PCON) between the port and the panel
  uint32_t min_hz = 0, max_hz = 0;   // the EDID monitor range
  bool vbt_vrr = false;           // eDP: the VBT allows VRR
  bool mst = false, joined = false;
};
// Version 11+: a DP or eDP sink that ignores the MSA timing, whose range is wider than 10 Hz; eDP also needs the VBT flag; not over
// MST, not with joined pipes; HDMI and PCONs are not driven with VRR.
[[nodiscard]] bool vrr_capable(const DisplayInfo& info, const VrrSink& sink);

// ------------------------------------------------------------------ timing values
struct VrrRequest {
  ModeTiming mode;
  uint8_t pipe = 0, transcoder = 0;
  bool capable = false;           // vrr_capable()
  bool enable = false;            // VRR wanted on (a capable sink with VRR off runs at fixed refresh)
  uint32_t min_hz = 0, max_hz = 0;
  uint32_t set_context_latency = 0;   // effective_set_context_latency() of 12.1.1 (0 on version 11)
  uint32_t frame_start_delay = 1;     // below 13: 1..4 (12.1.1)
  bool hdmi = false;
  // The guard-band needs in lines (12.12): the plane prefill at the worst latency (12.9), the PSR/Panel Replay wake lines (12.11.3),
  // the DP SDP lines and the LOBF lines (12.11.5).
  uint32_t prefill_lines = 0, psr_wake_lines = 0, sdp_lines = 0, lobf_lines = 0;
  // CMRR (version 20+ with the always-on timing generator, i.e. 30+): the target refresh in mHz (0: none) and whether it is a video
  // rate (m/d = 1000/1001). CMRR replaces the fixed refresh vtotal and cannot be combined with VRR on.
  uint32_t cmrr_target_mhz = 0;
  bool cmrr_video = false;
  bool dc_balance = false;        // version 30+, pipes A/B, with VRR on
};

struct CmrrValues {
  uint64_t m = 0, n = 0;
  uint32_t vtotal = 0;
};
// N = R x htotal x m / 1000, vtotal = floor(clock x d x 1000 / N), M = the remainder (m/d = 1000/1001 for video rates, else 1/1).
// False for a zero input or a vtotal that does not fit.
[[nodiscard]] bool compute_cmrr(uint32_t clock_khz, uint32_t htotal, uint32_t target_mhz, bool video, CmrrValues* out);

struct DcBalance {
  bool enable = false;
  uint32_t vmin = 0, vmax = 0, max_increase = 0, max_decrease = 0, guardband = 0, slope = 0, vblank_target = 0;
};

struct VrrConfig {
  uint8_t pipe = 0, transcoder = 0;
  bool possible = false;          // the timing generator is programmed (a capable sink, or version 30+ where it is always used)
  bool enable = false;            // VRR on
  bool in_range = false;          // the mode's refresh lies in the sink's range
  uint32_t set_context_latency = 0;
  uint32_t vmin = 0, vmax = 0, flipline = 0;   // the VRR values in lines (equal to fixed_vtotal when VRR is off)
  uint32_t fixed_vtotal = 0;      // the fixed-refresh vtotal (the mode's, or CMRR's)
  uint32_t guardband = 0;
  uint32_t pipeline_full = 0;     // below 13
  uint32_t vblank_start = 0;      // version 30+: the transcoder's vblank start (fixed vtotal - guard band); 0 below
  uint32_t ctl = 0;               // TRANS_VRR_CTL without the enable bit
  uint32_t vsync = 0;             // TRANS_VRR_VSYNC (13+)
  bool cmrr = false;
  CmrrValues cmrr_values;
  DcBalance dcb;
  uint32_t evasion_start = 0, evasion_end = 0;   // the vblank-evasion window (12.12), lines
};

// The register values of a set of timings: each holds value - 1, below 13 relative to vtotal - SCL with vmin one lower.
struct VrrTimingRegisters {
  uint32_t vmin = 0, vmax = 0, flipline = 0;
};
[[nodiscard]] VrrTimingRegisters vrr_timing_registers(const DisplayInfo& info, uint32_t set_context_latency, uint32_t vmin, uint32_t vmax,
                                                      uint32_t flipline);

enum class [[nodiscard]] VrrStatus : uint8_t {
  Ok,
  NoVrr,               // version below 11
  NoSuchTranscoder,
  BadMode,             // zero sizes, a vtotal not above vdisplay + SCL, values that do not fit their fields
  NoCmrr,              // CMRR below version 30, with VRR on, or its values do not compute
  NoDcBalance,         // DC balance below 30, on pipes C/D, without VRR or without a DMC
  StillLive,           // the VRR live status did not clear within 1 s
  PushPending,         // the previous push has not been taken yet
  DmcEvent,            // the pipe DMC program has not exactly one handler for the DC balance trigger: DC balance stays off
  DeviceNotAnswering,
};
const char* vrr_status_name(VrrStatus status);

[[nodiscard]] VrrStatus compute_vrr(const DisplayInfo& info, const VrrRequest& request, VrrConfig* out);

// ------------------------------------------------------------------ programming
// Transcoder registers of 12.12 (transcoder A offsets; trans_reg() places them).
namespace vrrreg {
inline constexpr uint32_t kCtl = 0x60420, kVmax = 0x60424, kStatus = 0x6042C, kVmin = 0x60434, kFlipline = 0x60438, kVsync = 0x60078,
                          kPush = 0x60A70;
inline constexpr uint32_t kCmrrMLo = 0x604F0, kCmrrMHi = 0x604F4, kCmrrNLo = 0x604F8, kCmrrNHi = 0x604FC;
inline constexpr uint32_t kDcbVmax = 0x60414, kDcbFlipline = 0x60418, kAdaptiveSyncDcbCtl = 0x604C0, kDcbAdjFliplineCfg = 0x604D4,
                          kDcbAdjVmaxCfg = 0x604D8;
}  // namespace vrrreg

// What the registers say (firmware take-over, 7.2).
struct VrrHwState {
  bool enabled = false, live = false, flipline_enabled = false, cmrr = false, dcb = false, push_enabled = false;
  uint32_t vmin = 0, vmax = 0, flipline = 0;   // register + 1
  uint32_t guardband = 0, pipeline_full = 0;   // 13+ / below 13
};

// The next frame lengths DC balance chose (read from the live copies): `valid` when the count field is non-zero.
struct DcbNext {
  bool flipline_valid = false, vmax_valid = false;
  uint32_t flipline_vtotal = 0, vmax_vtotal = 0;   // the adjusted value + 1
};

class IntelDisplaySklVrr {
 public:
  static constexpr uint64_t kLiveTimeoutUs = 1'000'000, kLivePollUs = 1000;
  static constexpr uint32_t kCtlEnable = 1u << 31, kCtlIgnoreMaxShift = 1u << 30, kCtlFlipLineEnable = 1u << 29, kCtlDcbAdjEnable = 1u << 28,
                            kCtlCmrrEnable = 1u << 27, kCtlPipelineFullOverride = 1u;
  static constexpr uint32_t kStatusLive = 1u << 27;
  static constexpr uint32_t kPushEnable = 1u << 31, kPushSend = 1u << 30, kPushFrameChange = 1u << 16;
  static constexpr uint32_t kAdaptiveSyncCounterEnable = 1u << 31, kPipeDmcDcbEnable = 1u << 31;

  // `dmc` may be null on a part without a DMC: DC balance is then refused.
  IntelDisplaySklVrr(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IDmcEventControl* dmc)
      : r_(registers), time_(time), info_(info), dmc_(dmc) {}

  // Step 1, in the transcoder enable after TRANS_DDI_FUNC_CTL and before TRANSCONF: CHICKEN_TRANS "pipe vblank with delay" on 12-13;
  // TRANS_VRR_CTL = 0 when VRR is not possible; otherwise the fixed timings, CMRR, the control value (below 30), TRANS_VRR_VSYNC
  // (13+), and on 30+ the timing generator.
  [[nodiscard]] VrrStatus transcoder_enable(const VrrConfig& config);
  // Step 2, after the transcoder (or at run time): the VRR timings, DC balance, and below 30 the timing generator. Nothing when the
  // configuration has VRR off. DmcEvent: VRR is on but DC balance is not.
  [[nodiscard]] VrrStatus enable(const VrrConfig& config);
  // Step 3, after a flip's plane registers: TRANS_PUSH = enable | send. PushPending (nothing written) while the last send is set.
  [[nodiscard]] VrrStatus push(const VrrConfig& config);
  [[nodiscard]] bool push_pending(uint8_t transcoder);
  // Step 4: below 30 the timing generator off (waits up to 1 s for the live bit), then DC balance off and the fixed timings back.
  // Version 30+ keeps the generator running with the fixed timings. StillLive: the rest was done anyway.
  [[nodiscard]] VrrStatus disable(const VrrConfig& config);
  // Version 30+: the timing generator off when the transcoder is disabled.
  [[nodiscard]] VrrStatus transcoder_disable(const VrrConfig& config);
  // DC balance: each flip increments PIPEDMC_DCB_FLIP_COUNT; a mode set zeroes it and PIPEDMC_DCB_BALANCE_RESET.
  void dcb_flip(const VrrConfig& config);
  void dcb_reset(const VrrConfig& config);
  [[nodiscard]] DcbNext read_dcb_next(uint8_t transcoder);
  [[nodiscard]] VrrStatus read_state(uint8_t transcoder, VrrHwState* out);
  uint32_t flip_count(uint8_t pipe) const { return pipe < 2 ? flip_count_[pipe] : 0u; }

 private:
  void write_timings(uint8_t transcoder, const VrrTimingRegisters& regs);
  void write_cmrr(const VrrConfig& config);
  void tg_enable(const VrrConfig& config);
  [[nodiscard]] bool tg_disable(const VrrConfig& config);
  [[nodiscard]] VrrStatus dcb_enable(const VrrConfig& config);
  void dcb_disable(const VrrConfig& config);
  uint32_t push_value(bool send) const;

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IDmcEventControl* dmc_;
  uint32_t flip_count_[2] = {};
  bool dcb_on_[2] = {};
};

// ------------------------------------------------------------------ CMTG
// Version 13+ except DG2 has CMTG A; version 20+ also CMTG B (not on parts whose DisplayInfo says has_cmtg = false); the clock select
// exists from 14.
[[nodiscard]] bool cmtg_present(const DisplayInfo& info, uint8_t cmtg);
// The reference driver's use: version 35, eDP on transcoder A or B.
[[nodiscard]] bool cmtg_allowed(const DisplayInfo& info, uint8_t transcoder, bool edp);
// A CMTG block register (transcoder A offset): CMTG0 at 0x6F000, CMTG1 at 0x6F100.
[[nodiscard]] constexpr uint32_t cmtg_reg(uint32_t offset_a, uint8_t cmtg) { return offset_a - kTranscoderBlockA + 0x6F000u + 0x100u * cmtg; }
// CMTG_HW_GB: ceil(55 us / line time) | ceil(40 us / line time) << 16 | 1 << 28, the line time from WM_LINETIME (1/8 us), 75 us if 0.
[[nodiscard]] uint32_t cmtg_hw_gb(uint32_t linetime_eighth_us);

struct CmtgState {
  bool a_enabled = false, b_enabled = false, a_secondary = false, b_secondary = false;
};

enum class [[nodiscard]] CmtgStatus : uint8_t {
  Ok,
  NotPresent,
  NeedsModeset,     // sanitize below 20: a transcoder follows a CMTG; only a full mode set can turn it off (nothing was written)
  NotAllowed,       // enable outside cmtg_allowed()
  SyncTimeout,      // sync-to-port did not clear within 50 ms (the CMTG was left enabled and secondary mode not set)
  DisableTimeout,   // the state bit did not clear within 50 ms (the clock select and the interrupt mask were left)
  DeviceNotAnswering,
};
const char* cmtg_status_name(CmtgStatus status);

class IntelDisplaySklCmtg {
 public:
  static constexpr uint32_t kCtlEnable = 1u << 31, kCtlSyncToPort = 1u << 29, kCtlState = 1u << 23;
  static constexpr uint32_t kSecondaryMode = 1u << 3, kHwGbEnable = 1u << 31;
  static constexpr uint32_t kClkSelAMask = 7u << 29, kClkSelAPhyA = 4u << 29, kClkSelBMask = 7u << 13, kClkSelBPhyB = 6u << 13;
  static constexpr uint64_t kTimeoutUs = 50'000, kPollUs = 100;

  // `irq` may be null (the CMTG vblank mask is then left alone).
  IntelDisplaySklCmtg(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, ICmtgVblankMask* irq)
      : r_(registers), time_(time), info_(info), irq_(irq) {}

  // The state left by the firmware. The transcoders' wells must be on (TRANS_DDI_FUNC_CTL2 is read).
  [[nodiscard]] CmtgStatus read(CmtgState* out);
  // Start-up: below 20 a secondary transcoder needs a mode set (NeedsModeset); otherwise secondary mode cleared on A/B, the enabled
  // CMTGs disabled, their clock selects set to disabled (14+).
  [[nodiscard]] CmtgStatus sanitize();
  // Version 35 eDP: clock select, the transcoder's timings, the fixed VRR timings, TRANS_VRR_CTL and the link M/N into the CMTG block,
  // sync-to-port and enable (50 ms), CMTG_HW_GB, secondary mode and the guard-band enable, the CMTG vblank unmasked.
  [[nodiscard]] CmtgStatus enable(uint8_t transcoder, bool edp, const TimingRegisters& timings, const VrrConfig& vrr, const DpMn& m_n,
                                  uint32_t linetime_eighth_us);
  // The reverse; nothing when this object did not enable it.
  [[nodiscard]] CmtgStatus disable(uint8_t transcoder);
  bool enabled(uint8_t transcoder) const { return transcoder < 2 && enabled_[transcoder]; }

 private:
  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  ICmtgVblankMask* irq_;
  bool enabled_[2] = {};
};

}  // namespace hardware::intel_display_skl

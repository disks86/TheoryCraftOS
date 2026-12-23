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

// DDI ports (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.1, 12.5.2, 12.5.4):
//
//   ddi_buf_ctl_value       DDI_BUF_CTL without the enable bit: width, reversal, DDI-A 4 lanes, the ADL-P Type-C link rate and PHY
//                           ownership, the 11-13 Type-C lane stagger, the 14+ data width
//   trans_ddi_func_ctl      TRANS_DDI_FUNC_CTL / _CTL2 without the enable bit: port select per version, mode, bpc, sync polarity,
//                           eDP input, MST transport select, HDMI scrambling and character rate, port width, port sync
//   dp_tp_ctl_offset        DP_TP_CTL / DP_TP_STATUS: per port below 12, per transcoder from 12 (MST: the master's)
//   msa_misc_value          TRANS_MSA_MISC
//   tc_dp_mode              the Type-C DP_MODE bits of 12.5.2 from the pin assignment and lane count
//   ddi_min_voltage_level   the voltage level a port clock needs (input to 12.8)
//   IntelDisplaySklDdi      the register steps: Type-C DP mode (with Wa_14018221282), "prepare link retrain" per version, training
//                           patterns and the idle-done wait, FEC with its status wait and the version 30 retry, the buffer disable,
//                           128b/132b VFREQ, VC payload allocation with ACT, WA #1143
//   IntelDisplaySklDdiLinkSource   IDpLinkSource over the DDI and the signal levels (what the link trainer drives)
//   IntelDisplaySklDpPort   the DP enable and disable sequences of 12.5.2 for versions 9-11, 12-13 and 14+, over IDdiHooks (the
//                           steps other layers own: panel power, PLL routing, DDI IO power, TRANS_CLK_SEL, lane power-up, MSO, the
//                           transcoder, VRR, DSC, ALPM, infoframes, backlight)
//
// The waits sleep: thread context only. Not synchronised: a port belongs to its commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBufTrans.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLinkTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSignalLevels.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklDekel;

// ------------------------------------------------------------------ register values
struct DdiPortConfig {
  uint8_t port = kPortA;
  DdiOutput output = DdiOutput::Dp;
  uint8_t lanes = 4;              // DP 1, 2, 4; HDMI 3 (TMDS) or 4 (FRL)
  uint32_t port_clock = 0;        // kHz
  bool lane_reversal = false;     // VBT
  bool ddi_a_4_lanes = false;     // DDI_BUF_CTL.DDI_A_4_LANES as the strap left it (port A, versions 9-10)
  bool thunderbolt = false;       // Type-C port in Thunderbolt mode
};
// The port width field value for a lane count (1 -> 0, 2 -> 1, 3 -> 4, 4 -> 3, as the companion's DDI_PORT_WIDTH_ENCODE).
[[nodiscard]] constexpr uint32_t ddi_port_width_encode(uint32_t lanes) { return lanes == 3 ? 4u : lanes - 1u; }
// The ADL-P Type-C DDI_BUF_CTL [23:20] code of a link rate; false for a rate without one.
[[nodiscard]] bool adlp_phy_link_rate_code(uint32_t port_clock, uint32_t* code);
// DDI_BUF_CTL without the enable bit and with level select 0. False for a port the part lacks or a lane count it cannot have.
[[nodiscard]] bool ddi_buf_ctl_value(const DisplayInfo& info, const DdiPortConfig& config, uint32_t* value);
// Version 14+: XELPDP_PORT_BUF_CTL1 / 2 of a port (A/B at 0x64004 + 0x100 x port below 20; Type-C and 20+ A/B at 0x16F200 +
// 0x200 x (index - 3), A/B taking index 7/8). 0xFFFFFFFF for a port without one.
[[nodiscard]] uint32_t port_buf_ctl1_offset(uint8_t version, uint8_t port);

// TRANS_DDI_FUNC_CTL [26:24]; Reserved is what the take-over reports for a code the field does not define (never written).
enum class DdiMode : uint8_t { Hdmi = 0, Dvi = 1, DpSst = 2, DpMst = 3, Dp128b132b = 4, Reserved = 0xFF };
struct TransDdiConfig {
  uint8_t transcoder = kTranscoderA;
  uint8_t port = kPortA;
  DdiMode mode = DdiMode::DpSst;
  uint8_t bpc = 8;                     // 6, 8, 10, 12
  bool hsync_high = false, vsync_high = false;
  uint8_t pipe = kPipeA;               // transcoder EDP: the pipe feeding it
  bool edp_a_on = false;               // transcoder EDP on pipe A: the "always on" input (else the on/off one)
  uint8_t mst_master = kTranscoderA;   // version 12+, MST and 128b/132b: the master transcoder
  uint8_t lanes = 4;
  bool hdmi_scrambling = false, high_tmds_char_rate = false;
  bool hdcp_signalling = false;
  uint8_t port_sync_master = 0xFF;     // port sync (tiled monitors): the master transcoder, 0xFF for none
};
enum class [[nodiscard]] FuncCtlStatus : uint8_t { Ok, NoSuchTranscoder, NoSuchPort, BadBpc, BadMode, PortSyncDefeatured, BadEdpPipe };
// TRANS_DDI_FUNC_CTL (and _CTL2 on version 11+) without the enable bit.
[[nodiscard]] FuncCtlStatus trans_ddi_func_ctl(const DisplayInfo& info, const TransDdiConfig& config, uint32_t* ctl, uint32_t* ctl2);

// DP_TP_CTL / DP_TP_STATUS: per port below version 12, per transcoder from 12 (MST and 128b/132b: the master's copy).
[[nodiscard]] uint32_t dp_tp_ctl_offset(const DisplayInfo& info, uint8_t port, uint8_t transcoder);
[[nodiscard]] uint32_t dp_tp_status_offset(const DisplayInfo& info, uint8_t port, uint8_t transcoder);
// The DP_TP_CTL [10:8] code of a pattern.
[[nodiscard]] uint32_t dp_tp_pattern_bits(DpPattern pattern);

// TRANS_MSA_MISC (MISC0 in [7:0], MISC1 in [15:8]).
enum class MsaColor : uint8_t { RgbFull, RgbLimited, Ycbcr444Bt709, Ycbcr420 };
[[nodiscard]] bool msa_misc_value(uint8_t bpc, MsaColor color, bool vsc_colorimetry, uint32_t* value);

// Type-C pin assignment (12.7): none (legacy), A-F.
enum class PinAssignment : uint8_t { None, A, B, C, D, E, F };
struct TcDpMode {
  bool lane0_x1 = false, lane0_x2 = false, lane1_x1 = false, lane1_x2 = false;
};
[[nodiscard]] TcDpMode tc_dp_mode(PinAssignment assignment, uint8_t lanes);

// The minimum voltage level a DDI needs (12.5.6, input to the CD clock voltage of 12.8).
[[nodiscard]] uint8_t ddi_min_voltage_level(const DisplayInfo& info, uint32_t port_clock);

// The MSO segment configuration of ICL_PIPE_DSS_CTL1 is the transcoder's (12.1.4); the DDI only asks whether it is allowed here.
[[nodiscard]] bool mso_allowed(const DisplayInfo& info, uint8_t pipe);

// ------------------------------------------------------------------ the sink's payload table (MST and 128b/132b, DisplayPort standard)
inline constexpr uint64_t kPayloadUpdateTimeoutUs = 400'000, kActHandledTimeoutUs = 3'000'000, kPayloadPollUs = 10'000;
// Clears "table updated", writes (VC id, start slot, slot count) to PAYLOAD_ALLOCATE_SET, waits for "table updated". A count of 0
// removes the VC's slots.
[[nodiscard]] bool dpcd_write_payload(IDpcdAux& aux, driver::ITimeSource& time, uint8_t vcpi, uint8_t start_slot, uint8_t slot_count);
// Waits for the sink's "ACT handled".
[[nodiscard]] bool dpcd_wait_act_handled(IDpcdAux& aux, driver::ITimeSource& time);

// ------------------------------------------------------------------ register steps
enum class [[nodiscard]] DdiStatus : uint8_t {
  Ok,
  NoSuchPort,
  NoSuchTranscoder,
  BufferNotActive,     // DDI_BUF_CTL stayed idle after the enable (10 ms)
  BufferNotIdle,       // version 14+: DDI_BUF_CTL did not go idle after the disable (10 ms)
  D2dTimeout,          // 14+: the D2D link state did not follow its enable (100 µs)
  IdleDoneTimeout,     // DP_TP_STATUS idle done did not come (2 ms)
  ActTimeout,          // DP_TP_STATUS ACT sent did not come (1 ms)
  FecTimeout,          // DP_TP_STATUS FEC status did not follow the enable
  DekelRefused,
  DpModeNotTaken,      // 12-13: a DP_MODE value did not stick after the rewrite (Wa_14018221282)
  NotApplicable,       // the step does not exist on this version or PHY
};
const char* ddi_status_name(DdiStatus status);

// What "prepare link retrain" needs (12.5.2).
struct DdiLink {
  uint8_t port = kPortA;
  uint8_t transcoder = kTranscoderA;     // the DP_TP_CTL owner from version 12 (MST: the master)
  bool mst = false, uhbr = false;
  bool enhanced_framing = false;         // the sink has it (SST 8b/10b only)
  bool thunderbolt = false;
  uint32_t buf_ctl = 0;                  // ddi_buf_ctl_value()
  uint8_t lanes = 4;
  bool lane_reversal = false;
};

class IntelDisplaySklDdi {
 public:
  static constexpr uint64_t kBufActiveTimeoutUs = 10'000, kBufIdleTimeoutUs = 10'000, kSkylakeBufActiveUs = 518, kBroxtonIdleUs = 16;
  static constexpr uint64_t kD2dTimeoutUs = 100, kIdleDoneTimeoutUs = 2'000, kActTimeoutUs = 1'000, kFecTimeoutUs = 1'000;
  static constexpr uint32_t kFecRetries = 3;

  IntelDisplaySklDdi(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklDekel* dekel)
      : r_(registers), time_(time), info_(info), dekel_(dekel) {}

  // 12.5.2: the Type-C DP_MODE bits of PHY lanes 0 and 1 (MG through MMIO, Dekel through the window); 12-13 read them back and
  // rewrite what did not stick. Not for Thunderbolt mode or a non-Type-C port (NotApplicable).
  [[nodiscard]] DdiStatus write_tc_dp_mode(uint8_t port, PinAssignment assignment, uint8_t lanes);
  // "Prepare link retrain": DP_TP_CTL = enable | TPS1 | mode; versions 9-13: the ADL-P Dekel soft-reset workaround, DDI_BUF_CTL
  // enable and the wait for the buffer to leave idle; 14+: the D2D link, PORT_BUF_CTL1 width/data width/reversal, DDI_BUF_CTL enable
  // and the idle wait. Signal levels for the first try are the trainer's (12.6.5 levels on 14+ come with the PHY layer).
  [[nodiscard]] DdiStatus prepare_link_retrain(const DdiLink& link);
  // The buffer alone (HDMI, and the last step of "prepare link retrain"): 14+ PORT_BUF_CTL1 width/data width/reversal and the
  // version 20 D2D bit, DDI_BUF_CTL enable, the wait for it to leave idle.
  [[nodiscard]] DdiStatus enable_buffer(const DdiLink& link);
  // 14+: the D2D link on (PORT_BUF_CTL1 on 14, DDI_BUF_CTL from 20) and its state wait; nothing below 14.
  [[nodiscard]] DdiStatus d2d_enable(uint8_t port);
  // DP_TP_CTL [10:8] (and the TPS4 variant A).
  [[nodiscard]] DdiStatus set_pattern(const DdiLink& link, DpPattern pattern);
  // DP_TP_STATUS idle done (2 ms); port A below version 12 has no such bit to wait for.
  [[nodiscard]] DdiStatus wait_idle_done(const DdiLink& link);
  // FEC: DP_TP_CTL.FEC_ENABLE, then (version 30+) the status wait with up to three toggles.
  [[nodiscard]] DdiStatus enable_fec(const DdiLink& link);
  // Waits for DP_TP_STATUS FEC live to be `on` (1 ms).
  [[nodiscard]] DdiStatus wait_fec(const DdiLink& link, bool on);
  // The buffer side of the disable: DDI_BUF_CTL off (14+: idle wait), D2D off, DP_TP_CTL and FEC off, the idle wait below 14
  // (Broxton: fixed 16 µs).
  [[nodiscard]] DdiStatus disable_buffer(const DdiLink& link, bool dp);
  // TRANS_DP2_CTL 128b/132b and the VFREQ halves (written before a 128b/132b SST or MST stream is enabled).
  void write_dp2(uint8_t transcoder, bool uhbr, uint64_t pixel_clock_hz);
  // VC payload allocation: clear ACT sent, set or clear VC_PAYLOAD_ALLOC, wait for ACT sent (1 ms).
  [[nodiscard]] DdiStatus vc_payload(uint8_t transcoder, const DdiLink& link, bool allocate);
  // Display WA #1143 (Skylake class, HDMI): the training override bits of the port in its CHICKEN_TRANS, 1 µs, cleared.
  [[nodiscard]] DdiStatus hdmi_training_override(uint8_t port);
  // Version 14+: PORT_BUF_CTL1.IO_SELECT_TBT.
  [[nodiscard]] DdiStatus set_io_select_tbt(uint8_t port, bool tbt);

  // TRANS_DDI_FUNC_CTL (and _CTL2 on 11+) as given; TRANS_MSA_MISC.
  void write_func_ctl(uint8_t transcoder, uint32_t ctl, uint32_t ctl2);
  void write_msa_misc(uint8_t transcoder, uint32_t value);
  // DP_TP_CTL value for "prepare link retrain".
  uint32_t initial_tp_ctl(const DdiLink& link) const;

 private:
  bool wait_buffer_active(uint8_t port);
  DdiStatus d2d(uint8_t port, bool on);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklDekel* dekel_;
};

// The PHY levels of 14+ (C10/C20/LT) come from the PHY layer (12.6.5, 12.6.6); the link source calls it when the signal-level code
// answers NotThisLayer.
class IPhyLevels {
 public:
  virtual bool set_levels(const BufTransView& view, const SignalLevelRequest& request) = 0;

 protected:
  IPhyLevels() = default;
  ~IPhyLevels() = default;
};

// IDpLinkSource over a DDI: patterns into DP_TP_CTL, train sets into signal levels through the buffer translation table.
class IntelDisplaySklDdiLinkSource final : public IDpLinkSource {
 public:
  IntelDisplaySklDdiLinkSource(IntelDisplaySklDdi& ddi, IntelDisplaySklSignalLevels& levels, const DdiLink& link, const BufTransView& table,
                               const SignalLevelRequest& base, IPhyLevels* phy_levels)
      : ddi_(ddi), levels_(levels), link_(link), table_(table), base_(base), phy_levels_(phy_levels) {}

  bool set_source_pattern(DpPattern pattern) override;
  bool set_source_levels(const uint8_t (&train_set)[4], uint8_t lanes, bool uhbr) override;
  bool wait_idle_done() override;
  // The levels last written (one per DDI lane).
  const SignalLevelRequest& last_request() const { return base_; }

 private:
  IntelDisplaySklDdi& ddi_;
  IntelDisplaySklSignalLevels& levels_;
  DdiLink link_;
  const BufTransView& table_;
  SignalLevelRequest base_;
  IPhyLevels* phy_levels_;
};

// ------------------------------------------------------------------ the DP enable and disable sequences (12.5.2)
// Steps other layers own. Each returns false on failure; the "off" halves cannot fail.
class IDdiHooks {
 public:
  virtual bool panel_power(bool on) = 0;            // eDP: the panel power sequencer (12.16.4)
  virtual bool route_clock(bool on) = 0;            // PLL routing to the DDI / gating (12.4)
  virtual bool io_power(bool on) = 0;               // the DDI IO power well (15.1)
  virtual bool trans_clock(bool on) = 0;            // TRANS_CLK_SEL of the transcoder (12.4)
  virtual bool lane_power_up() = 0;                 // combo PHY lanes (12.6.1)
  virtual bool mso_configure() = 0;                 // eDP MSO (ICL_PIPE_DSS_CTL1 splitter)
  virtual bool sink_setup() = 0;                    // protocol converters, DSC decompression in the sink (after D0 and FEC_READY)
  virtual bool alpm_configure() = 0;                // 14+: AUX-less ALPM (12.11)
  virtual bool sdp_lines() = 0;                     // 14+: SDP transmission line configuration (12.16.6)
  virtual bool dsc_pps() = 0;                       // DSC picture parameter set (12.10)
  virtual bool transcoder_enable(uint32_t func_ctl) = 0;   // IntelDisplaySklTranscoder::enable (TRANSCONF, PIPEDSL)
  virtual void transcoder_disable() = 0;
  virtual bool vrr(bool on) = 0;                    // 12.12
  virtual bool stream_extras(bool on) = 0;          // backlight, infoframes/SDPs, HDCP (after the transcoder)

 protected:
  IDdiHooks() = default;
  ~IDdiHooks() = default;
};

struct DpPortConfig {
  DdiLink link;
  TransDdiConfig func;                // mode DpSst or Dp128b132b (MST streams go through IntelDisplaySklMst)
  DdiOutput output = DdiOutput::Dp;
  uint32_t port_clock = 0;
  uint64_t pixel_clock_hz = 0;
  bool fec = false;
  bool dsc = false;
  bool edp_mso = false;
  bool type_c = false;
  PinAssignment pin_assignment = PinAssignment::None;
  bool port_synced = false;           // the normal pattern waits until every port-synced transcoder is enabled
  uint32_t msa_misc = 0;
  uint8_t uhbr_slots = 64;            // 128b/132b SST: the time slots of the stream (the M/N TU), VC 1 from slot 0
  DpLinkConfig training;              // rate, lanes and abilities for the trainer
  DpSinkCaps sink;
};

enum class [[nodiscard]] DpPortStatus : uint8_t {
  Ok, PanelPower, Clock, IoPower, DpMode, TransClock, FuncCtl, SignalLevels, LanePower, Mso, SinkPower, SinkFec, SinkSetup, Retrain,
  Training, Normal, Fec, Pps, Alpm, SdpLines, Payload, Transcoder, Vrr, Act, StreamExtras, IoSelect,
};
const char* dp_port_status_name(DpPortStatus status);

class IntelDisplaySklDpPort {
 public:
  IntelDisplaySklDpPort(IntelDisplaySklDdi& ddi, IntelDisplaySklSignalLevels& levels, IDpcdAux& aux, driver::ITimeSource& time,
                        const DisplayInfo& info)
      : ddi_(ddi), levels_(levels), aux_(aux), time_(time), info_(info) {}

  // The whole enable of 12.5.2 after the PLL is enabled: pre-enable (clock, power, Type-C mode, buffers, levels, sink, training,
  // normal pattern, FEC, PPS), then the transcoder side (VFREQ, TRANS_DDI_FUNC_CTL, VRR, 128b/132b payload, TRANSCONF, FEC wait,
  // backlight/infoframes). On a failure the steps done are undone in reverse; the status says which step failed and `training` the
  // trainer's outcome when that was the step.
  [[nodiscard]] DpPortStatus enable(const DpPortConfig& config, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& hooks,
                                    IPhyLevels* phy_levels, DpTrainOutcome* training);
  // The disable of 12.5.2 (transcoder side, then the buffer side).
  void disable(const DpPortConfig& config, IDdiHooks& hooks);
  // The port half alone (MST, 12.5.5: the port comes up with the first stream and goes down with the last): everything of enable()
  // before the transcoder side, with MSTM_CTRL written before training when config.link.mst; and the buffer half of disable().
  [[nodiscard]] DpPortStatus enable_link(const DpPortConfig& config, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& hooks,
                                         IPhyLevels* phy_levels, DpTrainOutcome* training);
  void disable_link(const DpPortConfig& config, IDdiHooks& hooks);
  // The DP_TP_CTL normal pattern of port-synced transcoders, once all of them are enabled.
  [[nodiscard]] DdiStatus finish_port_sync(const DpPortConfig& config);

 private:
  DpPortStatus pre_enable(const DpPortConfig& c, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& hooks,
                          IPhyLevels* phy_levels, DpTrainOutcome* training, uint32_t* done);
  void undo(const DpPortConfig& c, IDdiHooks& hooks, uint32_t done);
  bool sink_power(bool d0);
  bool sink_fec(bool ready);
  bool payload_128b132b(const DpPortConfig& c, bool allocate);

  IntelDisplaySklDdi& ddi_;
  IntelDisplaySklSignalLevels& levels_;
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl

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

// DisplayPort link training, the DPCD side (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.4, which defers to the DisplayPort
// standard): the sink and LTTPR capabilities, the link configuration, 8b/10b clock recovery (TPS1) and channel equalisation
// (TPS2/3/4) per hop with LTTPRs in non-transparent mode, 128b/132b channel equalisation and CDS for UHBR, the idle pattern and the
// end of training, and the rate/lane fallback policy.
//
// The source hardware is reached through IDpLinkSource (the DDI: DP_TP_CTL pattern, signal levels, idle-done wait), so this file
// has no register in it and the trainer runs against a sink model in the host tests. The existing AMD trainer (AMD/DpLinkTrain)
// drives an ATOM encoder and has no TPS4, LTTPR or 128b/132b; only its IDpcdAux interface is shared.
//
// The DPCD addresses and bits used are the DisplayPort standard's (1.4a, 2.0): see the status file's gap list.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

namespace dpcd {
// Receiver capabilities.
inline constexpr uint32_t kRev = 0x000, kMaxLinkRate = 0x001, kMaxLaneCount = 0x002, kMaxDownspread = 0x003, kMainLinkChannelCoding = 0x006,
                          kTrainingAuxRdInterval = 0x00E, kSupportedLinkRates = 0x010, kMstmCap = 0x021, kExtendedCaps = 0x2200,
                          k128b132bSupportedLinkRates = 0x2215, k128b132bTrainingAuxRdInterval = 0x2216;
inline constexpr uint8_t kEnhancedFrameCap = 0x80, kTps3Supported = 0x40, kTps4Supported = 0x80, kMaxDownspread05 = 0x01,
                         kCapAnsi128b132b = 0x02, kExtendedReceiverCapPresent = 0x80, kMstCap = 0x01;
inline constexpr uint8_t kUhbr10 = 0x01, kUhbr20 = 0x02, kUhbr135 = 0x04;
// Link configuration.
inline constexpr uint32_t kLinkBwSet = 0x100, kLaneCountSet = 0x101, kTrainingPatternSet = 0x102, kTrainingLane0Set = 0x103,
                          kDownspreadCtrl = 0x107, kMainLinkChannelCodingSet = 0x108, kLinkRateSet = 0x115, kMstmCtrl = 0x111,
                          kFecConfiguration = 0x120;
inline constexpr uint8_t kLinkBw10 = 0x01, kLinkBw135 = 0x04, kLinkBw20 = 0x02;
inline constexpr uint8_t kLaneCountEnhancedFraming = 0x80, kSpreadAmp05 = 0x10, kSetAnsi8b10b = 0x01, kSetAnsi128b132b = 0x02;
inline constexpr uint8_t kTrainingPatternDisable = 0, kTps1 = 1, kTps2 = 2, kTps2Cds = 3, kTps3 = 3, kTps4 = 7, kScramblingDisable = 0x20;
inline constexpr uint8_t kMaxSwingReached = 0x04, kMaxPreEmphasisReached = 0x20;
inline constexpr uint8_t kFecReady = 0x01;
// Status.
inline constexpr uint32_t kLane01Status = 0x202, kSinkStatus = 0x205;
inline constexpr uint8_t kLaneCrDone = 0x1, kLaneEqDone = 0x2, kLaneSymbolLocked = 0x4, kInterlaneAlignDone = 0x01,
                         k128EqInterlaneAlignDone = 0x04, k128CdsInterlaneAlignDone = 0x08, k128LtFailed = 0x10, kIntraHopAuxReply = 0x08;
// MST payload table.
inline constexpr uint32_t kPayloadAllocateSet = 0x1C0, kPayloadAllocateStartSlot = 0x1C1, kPayloadAllocateSlotCount = 0x1C2,
                          kPayloadTableUpdateStatus = 0x2C0;
inline constexpr uint8_t kPayloadTableUpdated = 0x01, kPayloadActHandled = 0x02;
// Power, OUIs.
inline constexpr uint32_t kSetPower = 0x600, kSinkOui = 0x400, kBranchOui = 0x500;
inline constexpr uint8_t kPowerD0 = 1, kPowerD3 = 2;
// LTTPR (PHY repeater) capabilities and the per-repeater registers of repeater n at 0xF0010 + 0x50 x (n - 1). Repeaters are numbered
// from the sink side: LTTPR(count) is next to the source and is trained first.
inline constexpr uint32_t kLttprCaps = 0xF0000, kLttprCapsBytes = 8, kPhyRepeaterMode = 0xF0003;
inline constexpr uint8_t kRepeaterTransparent = 0x55, kRepeaterNonTransparent = 0xAA;
inline constexpr uint32_t kLttprStride = 0x50, kLttprTrainingPatternSet = 0xF0010, kLttprTrainingLane0Set = 0xF0011,
                          kLttprAuxRdInterval = 0xF0020, kLttprLane01Status = 0xF0030;
}  // namespace dpcd

// What the sink reports (DPCD receiver capabilities, with the extended field of DP 1.3+ when present).
struct DpSinkCaps {
  uint8_t rev = 0;
  uint8_t max_link_rate_code = 0;     // 0x06, 0x0A, 0x14, 0x1E
  uint8_t max_lanes = 0;
  bool enhanced_framing = false, tps3 = false, tps4 = false, downspread = false;
  bool coding_128b132b = false;
  uint8_t uhbr_rates = 0;             // DP_128B132B_SUPPORTED_LINK_RATES
  uint8_t aux_rd_interval = 0;        // 0x00E [6:0]
  uint8_t aux_rd_interval_128 = 0;    // 0x2216
  bool mst = false;
  uint32_t edp_rates[8] = {};         // eDP 1.4 rate table in port-clock kHz (0 = none)
  uint8_t edp_rate_count = 0;
  uint32_t max_port_clock() const;    // the highest 8b/10b rate in kHz, or the highest UHBR rate the 128b/132b field lists
};
// Parses 16 receiver bytes (0x000 or the extended 0x2200 copy) and the optional extra fields. False when the field is not a DPCD.
[[nodiscard]] bool parse_sink_caps(ConstByteView receiver, DpSinkCaps* out);
// Reads the field (with the extended copy when 0x00E bit 7 says so), the 128b/132b rates and interval, MSTM_CAP and for eDP the rate
// table. False when an AUX read fails or the field is not a DPCD.
[[nodiscard]] bool read_sink_caps(IDpcdAux& aux, bool edp, DpSinkCaps* out);

// LTTPRs.
struct LttprCaps {
  uint8_t count = 0;                  // 0: none or unusable (the link is trained end to end)
  uint8_t max_link_rate_code = 0, max_lanes = 0;
  bool coding_128b132b = false;
  uint8_t uhbr_rates = 0;
  bool non_transparent = false;
};
// PHY_REPEATER_CNT -> 1..8, 0 for no repeater or an invalid value.
[[nodiscard]] uint8_t lttpr_count_from(uint8_t cnt);
// Reads the LTTPR capabilities, then puts every repeater in transparent mode and, when `non_transparent` is asked and there are
// repeaters, in non-transparent mode (12.5.4 "per-hop training"). A failed switch leaves them transparent with count 0.
[[nodiscard]] bool init_lttprs(IDpcdAux& aux, bool non_transparent, LttprCaps* out);

// The source side of training.
enum class DpPattern : uint8_t { Tps1, Tps2, Tps3, Tps4, Idle, Normal };
class IDpLinkSource {
 public:
  // DP_TP_CTL training pattern (12.5.4).
  virtual bool set_source_pattern(DpPattern pattern) = 0;
  // Drive the lanes: 8b/10b DP_TRAINING_LANEx_SET values (swing [1:0], pre-emphasis [4:3]), or 128b/132b TX FFE presets [3:0].
  virtual bool set_source_levels(const uint8_t (&train_set)[4], uint8_t lanes, bool uhbr) = 0;
  // After 8b/10b training: wait for DP_TP_STATUS idle done (the source knows the port A exception). False on a time-out.
  virtual bool wait_idle_done() = 0;

 protected:
  IDpLinkSource() = default;
  ~IDpLinkSource() = default;
};

struct DpLinkConfig {
  uint32_t port_clock = 0;        // kHz: 162000 ... 810000, or 1000000/1350000/2000000 for UHBR
  uint8_t lanes = 4;
  uint8_t rate_index = 0xFF;      // eDP 1.4 rate table index (LINK_RATE_SET), or 0xFF for LINK_BW_SET
  bool enhanced_framing = true;
  bool downspread = false;        // SSC on (also written to the sink's DOWNSPREAD_CTRL)
  bool msa_timing_ignore = false; // VRR: DOWNSPREAD_CTRL.MSA_TIMING_PAR_IGNORE_EN
  // Source abilities.
  bool source_tps3 = true, source_tps4 = true;
  bool per_lane_levels = true;    // the PHY drives each lane with its own level; else every lane gets the maximum of the requests
  uint8_t max_swing = 3;          // the highest swing the buffer table offers (dp_max_voltage_swing)
  uint8_t lttpr_count = 0;        // repeaters in non-transparent mode (trained one hop at a time)
  bool uhbr() const { return port_clock >= 1000000; }
};

enum class DpTrainResult : uint8_t {
  Trained,
  AuxError,          // a DPCD access failed
  SourceError,       // the source refused a pattern or levels
  ClockRecovery,     // 8b/10b CR failed (maximum swing, five identical voltages, or the try limit)
  ChannelEq,         // 8b/10b EQ failed (or CR was lost during it)
  Lttpr,             // a repeater hop failed (Outcome::failed_hop says which)
  EqTimeout128,      // 128b/132b EQ did not finish in time
  CdsTimeout128,     // 128b/132b CDS did not finish in time
  LtFailed128,       // the sink reported 128b/132b link training failed
  IdleTimeout,       // the source never reported idle done
  IntraHop,          // 128b/132b: intra-hop AUX reply indication stayed set
};
const char* dp_train_result_name(DpTrainResult result);

struct DpTrainOutcome {
  DpTrainResult result = DpTrainResult::AuxError;
  uint8_t failed_hop = 0;        // 1..8 for an LTTPR, 0 for the DPRX
  uint8_t train_set[4] = {};     // what the lanes ended with
  uint32_t cr_loops = 0, eq_loops = 0;
  bool trained() const { return result == DpTrainResult::Trained; }
};

class IntelDisplaySklLinkTrainer {
 public:
  static constexpr uint32_t kMaxCrTries = 80, kMaxSameVoltage = 5, kMaxEqTries = 5;
  static constexpr uint32_t k128EqMaxTries = 20;
  static constexpr uint64_t k128EqTimeoutUs = 400'000, k128CdsTimeoutPerHopUs = 20'000, k128PollUs = 2'000, kIntraHopTimeoutUs = 500'000;

  IntelDisplaySklLinkTrainer(IDpcdAux& aux, IDpLinkSource& source, driver::ITimeSource& time) : aux_(aux), source_(source), time_(time) {}

  // The link configuration (rate, lanes, enhanced framing, downspread, channel coding), then every hop (8b/10b: LTTPR(count) ...
  // LTTPR(1), then the DPRX) or 128b/132b EQ and CDS (12.5.4). 8b/10b ends with the source in the idle pattern and its idle-done
  // wait; the sink keeps the pattern until finish(). On a failure the sink's pattern is switched off.
  [[nodiscard]] DpTrainOutcome train(const DpSinkCaps& sink, const DpLinkConfig& config);
  // "Normal" once the stream is ready: the sink's pattern off, DP_TP_CTL normal, and for 128b/132b the wait for the sink's intra-hop
  // AUX reply indication to clear (500 ms).
  [[nodiscard]] DpTrainResult finish(bool uhbr);
  // Training pattern off on the sink or on repeater `hop`.
  [[nodiscard]] bool disable_sink_pattern(uint8_t hop = 0);

 private:
  bool configure_link(const DpSinkCaps& sink, const DpLinkConfig& config);
  DpTrainResult train_hop_8b10b(const DpSinkCaps& sink, const DpLinkConfig& config, uint8_t hop, DpTrainOutcome* out);
  DpTrainResult train_128b132b(const DpSinkCaps& sink, const DpLinkConfig& config, DpTrainOutcome* out);
  bool write_pattern(uint8_t hop, uint8_t pattern, const uint8_t (&train_set)[4], uint8_t lanes, bool with_levels);
  bool write_levels(uint8_t hop, const uint8_t (&train_set)[4], uint8_t lanes);
  bool read_status(uint8_t hop, uint8_t (&status)[6]);
  uint64_t cr_delay_us(const DpSinkCaps& sink, uint8_t hop);
  uint64_t eq_delay_us(const DpSinkCaps& sink, uint8_t hop);

  IDpcdAux& aux_;
  IDpLinkSource& source_;
  driver::ITimeSource& time_;
  uint8_t hop_interval_[9] = {};   // LTTPR training AUX read interval per hop
};

// The DPCD (LINK_BW_SET) code of a rate, 0 for a rate without one.
[[nodiscard]] uint8_t dp_link_bw_code(uint32_t port_clock);
// The fallback policy of 12.5.4 (Linux's): the next lower rate the sink and source share at the same lane count, else the highest
// rate at half the lanes. `rates` the common rates in ascending order. False when nothing is left.
[[nodiscard]] bool dp_link_fallback(ArrayView<const uint32_t> rates, uint32_t* port_clock, uint8_t* lanes);

}  // namespace hardware::intel_display_skl

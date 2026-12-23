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

// DisplayPort link setup and training for the Qualcomm DP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.2, 12.7.3): the
// sink's capabilities (receiver capability field, the extended field of DP 1.3, the eDP 1.4 rate table, the LTTPR capability block),
// the choice of link rate and lane count, and the training of one link configuration over every target in order (the LTTPRs in
// non-transparent mode from the one nearest the source outward, then the sink): clock recovery with TPS1 and channel equalisation with
// TPS4 / TPS3 / TPS2, the wait-time table, the adjust requests reduced to one level for all lanes. The fallback between configurations
// and the re-initialisation of the main link belong to DpLink (QcomDisplayDpLink.hpp), which drives this through IDpTrainingSource.
//
// The DPCD is reached through IDpcdAux (AMD/Dpcd.hpp; DpAux implements it) and the register names are Dpcd's where it has them. The
// training loop of AMD/DpLinkTrain is not used: it has neither TPS4, LTTPRs, the 4-try counter that restarts on a swing change, nor the
// source pattern handshake (MAINLINK_READY) this controller needs (status file, "DP training").
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"

namespace hardware::qcom_display {

// DPCD addresses and bits beyond those Dpcd names (DisplayPort 1.4a DPCD layout; drm_dp.h names).
namespace dpcd {
inline constexpr uint32_t kReceiverCapBytes = 16, kExtendedCaps = 0x2200;
inline constexpr uint32_t kMainLinkChannelCodingSet = 0x108;
inline constexpr uint32_t kLttprCaps = 0xf0000, kLttprCapBytes = 8, kPhyRepeaterCount = 0xf0002, kPhyRepeaterMode = 0xf0003;
inline constexpr uint32_t kRepeaterPatternSet = 0xf0010, kRepeaterLane0Set = 0xf0011, kRepeaterAuxRdInterval = 0xf0020,
                          kRepeaterLaneStatus = 0xf0030, kRepeaterStride = 0x50;
inline constexpr uint8_t kRepeaterTransparent = 0x55, kRepeaterNonTransparent = 0xaa;
inline constexpr uint8_t kMaxLaneCountMask = 0x1f, kEnhancedFrameCap = 0x80, kTps3Supported = 0x40, kTps4Supported = 0x80,
                         kMaxDownspread05 = 0x01, kAlternateScramblerResetCap = 0x01, kAuxRdIntervalMask = 0x7f,
                         kExtendedReceiverCapPresent = 0x80;
inline constexpr uint8_t kTrainingPattern4 = 0x07, kScramblingDisable = 0x20, kCoding8b10b = 0x01, kAssrEnable = 0x01;
inline constexpr uint8_t kCrDone = 0x1, kChannelEqDone = 0x2, kSymbolLocked = 0x4, kInterlaneAlignDone = 0x01;
}  // namespace dpcd

// The four rates of 12.7.2 (kHz of the link symbol clock).
inline constexpr uint32_t kDpRates[4] = {162'000, 270'000, 540'000, 810'000};
// LINK_BW_SET code of a standard rate (rate / 27000); 0 for any other.
constexpr uint8_t dp_rate_code(uint32_t rate_khz) {
  return rate_khz == 162'000 || rate_khz == 270'000 || rate_khz == 540'000 || rate_khz == 810'000 ? static_cast<uint8_t>(rate_khz / 27'000) : 0;
}

struct DpSinkCaps {
  uint8_t revision = 0;          // DPCD_REV (after the extended field, when it is present and not older)
  uint32_t max_rate_khz = 0;     // the highest standard rate at or below MAX_LINK_RATE
  uint8_t max_lanes = 0;         // 1, 2 or 4
  bool enhanced_framing = false, tps3 = false, tps4 = false, downspread = false, assr = false;
  bool extended = false;         // the DP 1.3 extended receiver capability field was used
  uint8_t aux_rd_interval = 0;   // TRAINING_AUX_RD_INTERVAL & 0x7f
  uint8_t edp_revision = 0xff;   // eDP only: EDP_DPCD_REV (0x700); 0xff for DP
  uint8_t edp_rate_count = 0;    // eDP 1.4 SUPPORTED_LINK_RATES before the first zero
  uint32_t edp_rates_khz[8] = {};
  uint8_t lttpr_count = 0;       // PHY_REPEATER_CNT decoded (1..8); 0: none, or the block is unreadable or invalid
  uint8_t lttpr_max_lanes = 0;
  uint32_t lttpr_max_rate_khz = 0;
};

// 12.7.2 step 1 (the DPCD part): the LTTPR block first (a failed read means none), then the receiver field, the extended field when
// announced, and for `edp` the eDP revision and rate table. False when the receiver field cannot be read or is not a DPCD (revision
// 0, no lanes or a lane count other than 1, 2, 4, no standard rate at or below MAX_LINK_RATE and no eDP rate table).
[[nodiscard]] bool read_dp_sink_caps(IDpcdAux& aux, bool edp, DpSinkCaps* out);
// The same from bytes (`receiver`: 16 bytes from 0x000; `extended`: 16 from 0x2200 or empty; `lttpr`: 8 from 0xf0000 or empty;
// `edp_rates`: 16 from 0x010 or empty).
[[nodiscard]] bool parse_dp_sink_caps(ConstByteView receiver, ConstByteView extended, ConstByteView lttpr, uint8_t edp_revision,
                                      ConstByteView edp_rates, DpSinkCaps* out);

// The rates a link may run at, ascending: the eDP table entries that are standard rates (with their LINK_RATE_SET index), else the
// standard rates; both capped by the sink, the LTTPRs and `source_max_rate_khz`.
struct DpRateList {
  uint8_t count = 0;
  uint32_t rate_khz[8] = {};
  uint8_t index[8] = {};         // LINK_RATE_SET index, kNoRateIndex when set through LINK_BW_SET
  static constexpr uint8_t kNoRateIndex = 0xff;
};
DpRateList dp_rate_list(const DpSinkCaps& caps, uint32_t source_max_rate_khz);
uint8_t dp_max_lanes(const DpSinkCaps& caps, uint8_t source_lanes);

// 12.7.2 step 2: the maximum rate and lanes of both sides (`minimum`: the platform policy that takes the lowest rate, then the fewest
// lanes at it, that carry `pixel_khz` at `bpp` bits per pixel). False when nothing carries the mode or the lists are empty.
struct DpLinkChoice {
  uint8_t lanes = 0;
  uint8_t rate_position = 0;     // into the rate list
};
[[nodiscard]] bool choose_dp_link(const DpRateList& rates, uint8_t max_lanes, uint32_t pixel_khz, uint32_t bpp, bool minimum, DpLinkChoice* out);
// The 8b/10b payload the link carries: rate_khz * lanes bytes per ms against pixel_khz * bpp / 8.
constexpr bool dp_link_carries(uint32_t rate_khz, uint32_t lanes, uint32_t pixel_khz, uint32_t bpp) {
  return uint64_t{pixel_khz} * bpp <= uint64_t{rate_khz} * lanes * 8;
}

// What training needs from the source side; DpLink implements it over STATE_CTRL / MAINLINK_READY and the DP PHY.
class IDpTrainingSource {
 public:
  // 0: STATE_CTRL = 0. 1..4: the training pattern bit, then MAINLINK_READY polled (false on its time-out).
  [[nodiscard]] virtual bool source_pattern(uint8_t pattern) = 0;
  // Voltage swing and pre-emphasis of every lane (levels 0..3); false when the PHY table has no entry.
  [[nodiscard]] virtual bool source_levels(uint8_t swing, uint8_t pre_emphasis) = 0;
  // HPD still reports a sink (eDP: always).
  virtual bool sink_connected() = 0;

 protected:
  IDpTrainingSource() = default;
  ~IDpTrainingSource() = default;
};

enum class DpTrainResult : uint8_t {
  Trained,
  ClockRecoveryFailed,   // a lane without CR_DONE at swing 3, or 4 reads at one swing
  ChannelEqFailed,       // 6 reads without every lane equalised and aligned
  SourcePattern,         // MAINLINK_READY did not report the pattern within 10 ms
  Levels,                // the PHY refused the levels
  Aux,                   // a DPCD access failed
  Disconnected,          // the sink went away
};

struct DpTrainConfig {
  uint8_t lanes = 0;
  uint32_t rate_khz = 0;
  uint8_t rate_index = DpRateList::kNoRateIndex;   // LINK_RATE_SET instead of LINK_BW_SET
  bool enhanced_framing = false, downspread = false, assr = false;
  uint8_t eq_pattern = 2;          // 2, 3 or 4
  uint8_t repeaters = 0;           // LTTPRs in non-transparent mode to train before the sink (0: transparent or none)
};

struct DpTrainOutcome {
  DpTrainResult result = DpTrainResult::Aux;
  uint8_t target = 0;              // where it ended: 0 the sink, n the repeater n
  uint8_t cr_lanes = 0;            // leading lanes with CR_DONE in the last status read
  bool cr_ok = false;              // every active lane had CR_DONE in the last status read
  uint8_t swing = 0, pre_emphasis = 0;
  uint32_t cr_reads = 0, eq_reads = 0;
  bool trained() const { return result == DpTrainResult::Trained; }
};

class DpLinkTrainer {
 public:
  static constexpr uint32_t kCrSameSwingReads = 4, kEqReads = 6, kLevelMax = 3;
  static constexpr uint32_t kCrDefaultUs = 100, kEqDefaultUs = 400, kIntervalUnitUs = 4'000;

  DpLinkTrainer(IDpcdAux& aux, IDpTrainingSource& source, driver::ITimeSource& time, const DpSinkCaps& caps)
      : aux_(aux), source_(source), time_(time), caps_(caps) {}

  // The DPCD writes before training (12.7.3 first paragraph): LANE_COUNT_SET (+ ENHANCED_FRAME_EN), LINK_BW_SET or LINK_RATE_SET,
  // DOWNSPREAD_CTRL and MAIN_LINK_CHANNEL_CODING_SET, and for eDP with ASSR EDP_CONFIGURATION_SET.
  [[nodiscard]] bool write_link_config(const DpTrainConfig& config);
  // One configuration over every target: each repeater from `config.repeaters` down to 1 (CR, EQ, its pattern back to 0), then the
  // sink (CR, EQ, pattern 0 and the EQ wait). Stops at the first failure; the source is left in the last pattern.
  DpTrainOutcome train(const DpTrainConfig& config);
  // TRAINING_PATTERN_SET = 0 of `target`.
  [[nodiscard]] bool clear_pattern(uint8_t target);
  // Lane status of the sink (6 bytes from LANE0_1_STATUS) decoded for `lanes`: leading CR lanes and whether all have CR.
  [[nodiscard]] bool read_cr_state(uint8_t lanes, uint8_t* cr_lanes, bool* cr_ok);

  // The waits of the table in 12.7.3 (microseconds); `target` 0 is the sink, `repeater_interval` the value read for a repeater.
  uint32_t cr_wait_us(uint8_t target) const;
  uint32_t eq_wait_us(uint8_t target, uint8_t repeater_interval) const;

 private:
  struct Status {
    uint8_t lanes[4] = {};
    uint8_t align = 0;
    uint8_t adjust[2] = {};
  };
  [[nodiscard]] bool read_status(uint8_t target, Status* out);
  [[nodiscard]] DpTrainResult apply_levels(uint8_t target, uint8_t lanes, uint8_t swing, uint8_t pre);
  void note_cr(const Status& s, uint8_t lanes, DpTrainOutcome* out) const;
  DpTrainResult clock_recovery(uint8_t target, const DpTrainConfig& config, DpTrainOutcome* out);
  DpTrainResult channel_eq(uint8_t target, const DpTrainConfig& config, DpTrainOutcome* out);

  IDpcdAux& aux_;
  IDpTrainingSource& source_;
  driver::ITimeSource& time_;
  const DpSinkCaps& caps_;
  uint8_t repeaters_ = 0;
};

}  // namespace hardware::qcom_display

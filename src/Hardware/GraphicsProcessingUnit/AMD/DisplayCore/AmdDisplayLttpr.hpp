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

// Link-training tunable PHY repeaters (LTTPRs) and the 8b/10b trainer that trains through them (docs/Hardware/AMD/DisplayCore.md 12.12,
// 12.14, 12.15 and the AUX row of section 16): the LTTPR capability field at DPCD 0xF0000, the repeater mode, the 3.2 ms AUX timeout
// once repeaters are present, the link limit they impose, and 8b/10b training hop by hop in non-transparent mode (each repeater from the
// source side outwards, then the sink), with the document's clock-recovery and equalisation rules for every hop: the CR interval chosen
// once per training from the DPCD revision, DPCD 0x0E and the LTTPR mode; the 5-byte first burst; the stop on maximum swing, five equal
// swing requests or 100 tries; TPS4 for repeaters and the best common pattern for the sink; up to 6 EQ tries with the per-repeater
// interval table; the "CR partial" and "CR" EQ failures; training off; the post-training adjust of step 5.
//
// The DPCD layout of the repeater field is not in the document (it names only "0xF0000.."): the addresses, the repeater count
// encoding, the mode values, the per-repeater block stride and the shorter repeater status block are those of the DisplayPort 1.4a/2.0
// specification; the status file lists them as facts taken from outside the document. The sink's 0x002/0x003 capability bits (TPS3,
// TPS4, POST_LT_ADJ_REQ) and the POST_LT_ADJ_REQ grant and progress bits are from the same specification.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// --- The repeater capability field and mode ----------------------------------------------------------------------------------------

inline constexpr uint32_t kLttprCapsAddress = 0xF0000;     // LT_TUNABLE_PHY_REPEATER_FIELD_DATA_STRUCTURE_REV
inline constexpr uint32_t kLttprCapsBytes = 8;             // 0xF0000..0xF0007
inline constexpr uint32_t kLttprModeAddress = 0xF0003;     // PHY_REPEATER_MODE
inline constexpr uint32_t kLttprMaxRepeaters = 8;
inline constexpr uint32_t kLttprBlockStride = 0x50;        // the per-repeater blocks from 0xF0010
inline constexpr uint32_t kLttprPatternSet1 = 0xF0010;     // TRAINING_PATTERN_SET_PHY_REPEATER1 (then TRAINING_LANE0..3_SET)
inline constexpr uint32_t kLttprAuxRdInterval1 = 0xF0020;  // TRAINING_AUX_RD_INTERVAL_PHY_REPEATER1
inline constexpr uint32_t kLttprStatus1 = 0xF0030;         // LANE0_1_STATUS_PHY_REPEATER1, LANE2_3, ALIGN, ADJUST_REQUEST0_1, 2_3

enum class AmdDisplayLttprMode : uint8_t { Transparent = 0x55, NonTransparent = 0xAA };

struct AmdDisplayLttprCaps {
  bool present = false;            // a valid repeater count, a revision and 1, 2 or 4 lanes
  uint8_t revision = 0;            // 0xF0000 (0x14 = 1.4, 0x20 = 2.0)
  uint8_t max_link_rate_code = 0;  // 0xF0001, the 8b/10b rate in 0.27 Gb/s units
  uint8_t raw_count = 0;           // 0xF0002: one bit, 0x80 = 1 repeater .. 0x01 = 8
  uint32_t count = 0;              // decoded
  uint8_t mode = 0;                // 0xF0003 as read
  uint8_t max_lanes = 0;           // 0xF0004 bits 4:0
  uint8_t extended_wake = 0;       // 0xF0005
  bool coding_128b132b = false;    // 0xF0006 bit 0
  uint8_t uhbr_rates = 0;          // 0xF0007: bit 0 UHBR10, bit 1 UHBR20, bit 2 UHBR13.5
};

// The repeater count of PHY_REPEATER_CNT: 0 for no repeater; false for a value with more than one bit set.
[[nodiscard]] bool amd_display_lttpr_decode_count(uint8_t raw, uint32_t* count);
// The capability field (at least kLttprCapsBytes bytes from 0xF0000). False when it is too short; `caps->present` says whether a repeater
// is there (a short or empty field from a sink without repeaters is not an error: `present` stays false).
[[nodiscard]] bool amd_display_lttpr_parse(ConstByteView field, AmdDisplayLttprCaps* caps);
// Read and parse the field (12.15: on connect, after the receiver capabilities). Failed when the AUX read failed.
[[nodiscard]] AmdDisplayStatus amd_display_lttpr_read_caps(IDpcdAux& aux, AmdDisplayLttprCaps* caps);
// The AUX timeout for the link (12.14, section 16): 3.2 ms once repeaters are present, else the default 552 us.
[[nodiscard]] uint32_t amd_display_lttpr_aux_timeout_us(const AmdDisplayLttprCaps& caps);
// The mode to use: none without repeaters (Transparent is the reset state); non-transparent for a 128b/132b link (the DP 2.0 rule) or
// when the caller prefers it, else transparent.
[[nodiscard]] AmdDisplayLttprMode amd_display_lttpr_choose_mode(const AmdDisplayLttprCaps& caps, bool uhbr_link, bool prefer_non_transparent);
// Write PHY_REPEATER_MODE: transparent (0x55), or for non-transparent first 0x55 and then 0xAA. BadArgument for another value, Failed
// on an AUX failure.
[[nodiscard]] AmdDisplayStatus amd_display_lttpr_set_mode(IDpcdAux& aux, AmdDisplayLttprMode mode);
// The highest setting the link can carry through the repeaters: the lanes and the 8b/10b rate cut to the repeaters' maximum; a 128b/132b
// sink maximum kept only at a UHBR rate every repeater lists (else the fastest listed one below it, else the repeaters' 8b/10b maximum).
// `sink_max` unchanged without repeaters.
[[nodiscard]] AmdDisplayDpLinkSetting amd_display_lttpr_limit(const AmdDisplayLttprCaps& caps, const AmdDisplayDpLinkSetting& sink_max);
// The training registers of hop `hop` (1..8 a repeater, 0 the sink): the pattern set (the lane sets follow it), the status block and,
// for a repeater, its interval byte.
[[nodiscard]] constexpr uint32_t amd_display_lttpr_pattern_address(uint32_t hop) {
  return hop == 0 ? Dpcd::kTrainingPatternSet : kLttprPatternSet1 + (hop - 1) * kLttprBlockStride;
}
[[nodiscard]] constexpr uint32_t amd_display_lttpr_status_address(uint32_t hop) {
  return hop == 0 ? Dpcd::kLaneStatus : kLttprStatus1 + (hop - 1) * kLttprBlockStride;
}
[[nodiscard]] constexpr uint32_t amd_display_lttpr_interval_address(uint32_t hop) { return kLttprAuxRdInterval1 + (hop - 1) * kLttprBlockStride; }
// A repeater's EQ interval byte (bit 7 masked): 0 -> 400 us, 1 -> 4 ms, 2 -> 8, 3 -> 12, 4 -> 16, 5 -> 32, 6 -> 64 ms, other -> 400 us.
[[nodiscard]] uint32_t amd_display_lttpr_eq_interval_us(uint8_t raw);

// --- 8b/10b training through the repeaters ----------------------------------------------------------------------------------------

struct AmdDisplayDp8b10bOptions {
  uint32_t repeaters = 0;          // LTTPRs on the link (AmdDisplayLttprCaps::count)
  bool non_transparent = false;    // the repeaters are in non-transparent mode (amd_display_lttpr_set_mode done): train each hop
  bool downspread = true;          // DPCD 0x107: 0.5 % at 30 kHz, when the sink can (0x003 bit 0)
  bool source_tps3 = true;         // the encoder has TPS3 / TPS4 (every DCN DIG has both)
  bool source_tps4 = true;
};

struct AmdDisplayDp8b10bOutcome {
  AmdDisplayDpTrainingResult result = AmdDisplayDpTrainingResult::Abort;
  uint32_t failed_hop = 0;         // the hop that failed (repeaters numbered 1..8, 0 the sink)
  uint32_t hops_trained = 0;       // hops that completed CR and EQ (repeaters, then the sink)
  uint32_t cr_interval_us = 0;     // the CR wait chosen for this training
  uint32_t cr_tries = 0;           // status reads of the last CR loop
  uint32_t eq_tries = 0;           // status reads of the last EQ loop
  uint8_t eq_pattern = 0;          // the sink's EQ pattern (DPCD 0x102 code without the scrambling bit: 2, 3 or 7)
  uint32_t post_adjustments = 0;   // drive changes of the post-training adjust (step 5)
  bool post_adjust_timed_out = false;
  uint8_t lane_set[4] = {};        // the sink hop's final DP_TRAINING_LANEx_SET values
};

class AmdDisplayDp8b10bTrainer {
 public:
  AmdDisplayDp8b10bTrainer(IDpcdAux& aux, IDpSource& source, driver::ITimeSource& time) : aux_(aux), source_(source), time_(time) {}

  // 12.12 8b/10b: reads the receiver capabilities (0x000..0x00F); writes 0x100 (rate), 0x101 (lanes, enhanced framing when the sink
  // has it, POST_LT_ADJ_REQ_GRANTED when it supports that), 0x107 (downspread) and 0x108 = 8b/10b; starts the source; in non-transparent
  // mode trains each repeater from `repeaters` down to 1 and clears its pattern; then trains the sink, writes 0x102 = 0, completes the
  // source training, and runs the post-training adjust. The source's drive follows only the hop next to it (the repeater numbered
  // `repeaters`, or the sink); each hop's own lane sets carry the drive of the transmitter in front of it.
  // BadArgument (nothing done) for a setting that is not an 8b/10b one or more than 8 repeaters; NotSupported (nothing done) for
  // non-transparent repeaters with a source that has no TPS4; otherwise Ok with the result in
  // `outcome` (an AUX or source failure is Abort; any failure also writes 0 to the failed hop's pattern and to 0x102, best effort).
  [[nodiscard]] AmdDisplayStatus train(const AmdDisplayDpLinkSetting& setting, const AmdDisplayDp8b10bOptions& options, AmdDisplayDp8b10bOutcome* outcome);

  static constexpr uint32_t kCrMaxTries = 100, kCrSameSwingLimit = 5, kEqMaxTries = 6;
  static constexpr uint32_t kPostAdjustLimit = 6;
  static constexpr uint64_t kPostAdjustTimeoutUs = 200000, kPostAdjustPollUs = 1000;
  static constexpr uint8_t kCoding8b10b = 0x01;
  static constexpr uint8_t kScramblingDisable = 0x20;
  static constexpr uint8_t kPatternTps4 = 0x07;

 private:
  struct HopStatus {
    uint8_t lane[2];
    uint8_t align;
    uint8_t adjust[2];
  };
  struct Hop {
    uint32_t number;               // 0 the sink, 1..8 a repeater
    bool drives_source;            // the hop next to the source
    uint32_t lanes;
    uint32_t cr_interval_us;
    uint32_t eq_interval_us;
    uint8_t eq_pattern;            // the DPCD code (2, 3 or 7)
    uint8_t source_eq_pattern;     // the IDpSource pattern number (2, 3 or 4)
  };
  [[nodiscard]] bool read_status(uint32_t hop, HopStatus* status);
  [[nodiscard]] bool write_lanes(const Hop& hop, const uint8_t* lane_set, bool with_pattern, uint8_t pattern);
  [[nodiscard]] bool apply_drive(const Hop& hop, const uint8_t* lane_set);
  [[nodiscard]] AmdDisplayDpTrainingResult clock_recovery(const Hop& hop, uint8_t* lane_set, AmdDisplayDp8b10bOutcome* outcome);
  [[nodiscard]] AmdDisplayDpTrainingResult equalisation(const Hop& hop, uint8_t* lane_set, AmdDisplayDp8b10bOutcome* outcome);
  [[nodiscard]] AmdDisplayDpTrainingResult post_adjust(uint32_t lanes, uint8_t* lane_set, AmdDisplayDp8b10bOutcome* outcome);
  void abandon(uint32_t hop);

  IDpcdAux& aux_;
  IDpSource& source_;
  driver::ITimeSource& time_;
};

// The drive the sink (or a repeater) asks for, from its two ADJUST_REQUEST bytes: the highest swing and the highest pre-emphasis of the
// first `lanes` lanes, each capped at level 3 with its "maximum reached" bit, as one DP_TRAINING_LANEx_SET value.
[[nodiscard]] uint8_t amd_display_dp_requested_drive(const uint8_t* adjust, uint32_t lanes);

}  // namespace hardware::amd_display

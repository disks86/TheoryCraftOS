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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLttpr.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAux.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using Res = AmdDisplayDpTrainingResult;

// DPCD bits (DisplayPort 1.4a): lane status nibbles, alignment, receiver capabilities, the POST_LT_ADJ_REQ handshake.
constexpr uint8_t kLaneCrDone = 0x1, kLaneEqDone = 0x2, kLaneSymbolLocked = 0x4;
constexpr uint8_t kInterlaneAlignDone = 0x01, kPostLtAdjInProgress = 0x02;
constexpr uint8_t kCapEnhancedFraming = 0x80, kCapTps3 = 0x40, kCapPostLtAdj = 0x20;   // 0x002
constexpr uint8_t kCapTps4 = 0x80, kCapDownspread = 0x01;                              // 0x003
constexpr uint8_t kEnhancedFraming = 0x80, kPostLtAdjGranted = 0x20, kDownspread05 = 0x10;
constexpr uint8_t kLanesMask = 0x1F;
constexpr uint8_t kCodingUhbr10 = 0x01, kCodingUhbr20 = 0x02, kCodingUhbr13_5 = 0x04;

constexpr uint32_t kCrDefaultUs = 100, kCrWithByteUs = 400, kEqDefaultUs = 400, kIntervalUnitUs = 4000;
constexpr uint8_t kRevision12 = 0x12, kAssumedIntervalWithLttpr = 0x04;
constexpr uint8_t kIntervalMask = 0x7F;

constexpr uint32_t kRepeaterEqIntervalUs[7] = {400, 4000, 8000, 12000, 16000, 32000, 64000};

uint8_t lane_nibble(const uint8_t* lane_status, uint32_t lane) { return uint8_t((lane_status[lane / 2] >> (4 * (lane % 2))) & 0x0F); }

uint32_t lanes_with(const uint8_t* lane_status, uint32_t lanes, uint8_t bits) {
  uint32_t count = 0;
  for (uint32_t lane = 0; lane < lanes; ++lane) count += (lane_nibble(lane_status, lane) & bits) == bits;
  return count;
}

// The CR failure named by the lanes that achieved CR, in the groups the fallback uses: lane 0 missing, lane 1 missing, lanes 2/3.
Res cr_failure(const uint8_t* lane_status, uint32_t lanes) {
  if (!(lane_nibble(lane_status, 0) & kLaneCrDone)) return Res::CrFailLane0;
  if (lanes > 1 && !(lane_nibble(lane_status, 1) & kLaneCrDone)) return Res::CrFailLane1;
  return Res::CrFailLane23;
}

}  // namespace

// --- Capabilities and mode ---------------------------------------------------------------------------------------------------------

bool amd_display_lttpr_decode_count(uint8_t raw, uint32_t* count) {
  if (raw == 0) {
    *count = 0;
    return true;
  }
  if ((raw & (raw - 1)) != 0) [[unlikely]] return false;   // more than one bit
  // 0x80 -> 1 .. 0x01 -> 8 (a shift loop: no ctz, which is a library call on some targets)
  uint32_t n = 8;
  for (uint8_t bit = 0x01; bit != raw; bit = uint8_t(bit << 1)) --n;
  *count = n;
  return true;
}

bool amd_display_lttpr_parse(ConstByteView field, AmdDisplayLttprCaps* caps) {
  *caps = AmdDisplayLttprCaps{};
  if (field.size() < kLttprCapsBytes) [[unlikely]] return false;
  caps->revision = field[0];
  caps->max_link_rate_code = field[1];
  caps->raw_count = field[2];
  caps->mode = field[3];
  caps->max_lanes = uint8_t(field[4] & kLanesMask);
  caps->extended_wake = field[5];
  caps->coding_128b132b = (field[6] & 0x01) != 0;
  caps->uhbr_rates = uint8_t(field[7] & (kCodingUhbr10 | kCodingUhbr20 | kCodingUhbr13_5));
  uint32_t count = 0;
  const bool count_ok = amd_display_lttpr_decode_count(caps->raw_count, &count);
  const bool lanes_ok = caps->max_lanes == 1 || caps->max_lanes == 2 || caps->max_lanes == 4;
  caps->count = count_ok ? count : 0;
  caps->present = count_ok && count > 0 && lanes_ok && caps->revision != 0;
  if (!caps->present) caps->count = 0;
  return true;
}

AmdDisplayStatus amd_display_lttpr_read_caps(IDpcdAux& aux, AmdDisplayLttprCaps* caps) {
  *caps = AmdDisplayLttprCaps{};
  uint8_t field[kLttprCapsBytes] = {};
  if (!aux.dpcd_read(kLttprCapsAddress, ByteView(field, kLttprCapsBytes))) [[unlikely]] return S::Failed;
  (void)amd_display_lttpr_parse(ConstByteView(field, kLttprCapsBytes), caps);   // (cannot fail: the field has its full size)
  return S::Ok;
}

uint32_t amd_display_lttpr_aux_timeout_us(const AmdDisplayLttprCaps& caps) { return caps.present ? kAuxLttprTimeoutUs : kAuxDefaultTimeoutUs; }

AmdDisplayLttprMode amd_display_lttpr_choose_mode(const AmdDisplayLttprCaps& caps, bool uhbr_link, bool prefer_non_transparent) {
  if (!caps.present) return AmdDisplayLttprMode::Transparent;
  return uhbr_link || prefer_non_transparent ? AmdDisplayLttprMode::NonTransparent : AmdDisplayLttprMode::Transparent;
}

AmdDisplayStatus amd_display_lttpr_set_mode(IDpcdAux& aux, AmdDisplayLttprMode mode) {
  if (mode != AmdDisplayLttprMode::Transparent && mode != AmdDisplayLttprMode::NonTransparent) [[unlikely]] return S::BadArgument;
  // Non-transparent mode is entered from transparent mode.
  const uint8_t transparent = uint8_t(AmdDisplayLttprMode::Transparent);
  if (!aux.dpcd_write(kLttprModeAddress, ConstByteView(&transparent, 1))) [[unlikely]] return S::Failed;
  if (mode == AmdDisplayLttprMode::Transparent) return S::Ok;
  const uint8_t non_transparent = uint8_t(AmdDisplayLttprMode::NonTransparent);
  if (!aux.dpcd_write(kLttprModeAddress, ConstByteView(&non_transparent, 1))) [[unlikely]] return S::Failed;
  return S::Ok;
}

AmdDisplayDpLinkSetting amd_display_lttpr_limit(const AmdDisplayLttprCaps& caps, const AmdDisplayDpLinkSetting& sink_max) {
  if (!caps.present) return sink_max;
  AmdDisplayDpLinkSetting out = sink_max;
  out.lanes = sink_max.lanes < caps.max_lanes ? sink_max.lanes : caps.max_lanes;
  const uint32_t lttpr_8b10b = uint32_t(caps.max_link_rate_code) * 27;   // 0x06 -> 162 .. 0x1E -> 810 (10 Mb/s units)
  if (amd_display_dp_is_uhbr(sink_max.rate_10mbps)) {
    if (caps.coding_128b132b) {
      // The fastest UHBR rate both list, not above the sink's.
      const uint32_t rates[3] = {kAmdDisplayUhbr20, kAmdDisplayUhbr13_5, kAmdDisplayUhbr10};
      const uint8_t bits[3] = {kCodingUhbr20, kCodingUhbr13_5, kCodingUhbr10};
      for (uint32_t i = 0; i < 3; ++i) {
        if (rates[i] <= sink_max.rate_10mbps && (caps.uhbr_rates & bits[i])) {
          out.rate_10mbps = rates[i];
          return out;
        }
      }
    }
    out.rate_10mbps = lttpr_8b10b < kAmdDisplayHbr3 ? lttpr_8b10b : kAmdDisplayHbr3;
    return out;
  }
  out.rate_10mbps = sink_max.rate_10mbps < lttpr_8b10b ? sink_max.rate_10mbps : lttpr_8b10b;
  return out;
}

uint32_t amd_display_lttpr_eq_interval_us(uint8_t raw) {
  const uint8_t value = uint8_t(raw & kIntervalMask);
  return value < 7 ? kRepeaterEqIntervalUs[value] : kEqDefaultUs;
}

uint8_t amd_display_dp_requested_drive(const uint8_t* adjust, uint32_t lanes) {
  uint8_t swing = 0, emphasis = 0;
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const uint8_t nibble = lane_nibble(adjust, lane);
    const uint8_t s = uint8_t(nibble & 0x3), e = uint8_t((nibble >> 2) & 0x3);
    swing = s > swing ? s : swing;
    emphasis = e > emphasis ? e : emphasis;
  }
  uint8_t value = uint8_t(swing | (emphasis << Dpcd::kTrainPreEmphasisShift));
  value |= swing == 3 ? Dpcd::kTrainMaxSwingReached : 0;
  value |= emphasis == 3 ? Dpcd::kTrainMaxPreEmphasisReached : 0;
  return value;
}

// --- 8b/10b trainer ----------------------------------------------------------------------------------------------------------------

bool AmdDisplayDp8b10bTrainer::read_status(uint32_t hop, HopStatus* status) {
  if (hop == 0) {
    // 0x202..0x207: lane 0/1, lane 2/3, alignment, sink status, adjust 0/1, adjust 2/3.
    uint8_t bytes[6] = {};
    if (!aux_.dpcd_read(Dpcd::kLaneStatus, ByteView(bytes, 6))) [[unlikely]] return false;
    *status = {{bytes[0], bytes[1]}, bytes[2], {bytes[4], bytes[5]}};
    return true;
  }
  // A repeater's block has no sink status byte.
  uint8_t bytes[5] = {};
  if (!aux_.dpcd_read(amd_display_lttpr_status_address(hop), ByteView(bytes, 5))) [[unlikely]] return false;
  *status = {{bytes[0], bytes[1]}, bytes[2], {bytes[3], bytes[4]}};
  return true;
}

bool AmdDisplayDp8b10bTrainer::write_lanes(const Hop& hop, const uint8_t* lane_set, bool with_pattern, uint8_t pattern) {
  uint8_t burst[5] = {pattern, 0, 0, 0, 0};
  for (uint32_t lane = 0; lane < hop.lanes; ++lane) burst[1 + lane] = lane_set[lane];
  const uint32_t address = amd_display_lttpr_pattern_address(hop.number);
  if (with_pattern) return aux_.dpcd_write(address, ConstByteView(burst, 1 + hop.lanes));
  return aux_.dpcd_write(address + 1, ConstByteView(burst + 1, hop.lanes));
}

bool AmdDisplayDp8b10bTrainer::apply_drive(const Hop& hop, const uint8_t* lane_set) {
  // Only the transmitter in front of the hop next to the source is the source's own.
  return !hop.drives_source || source_.set_drive(lane_set[0]);
}

void AmdDisplayDp8b10bTrainer::abandon(uint32_t hop) {
  const uint8_t off = Dpcd::kTrainingPatternDisable;
  if (hop != 0) (void)aux_.dpcd_write(amd_display_lttpr_pattern_address(hop), ConstByteView(&off, 1));
  (void)aux_.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(&off, 1));
}

AmdDisplayDpTrainingResult AmdDisplayDp8b10bTrainer::clock_recovery(const Hop& hop, uint8_t* lane_set, AmdDisplayDp8b10bOutcome* outcome) {
  if (!source_.set_pattern(Dpcd::kTrainingPattern1)) [[unlikely]] return Res::Abort;
  const uint8_t pattern = uint8_t(Dpcd::kTrainingPattern1 | kScramblingDisable);
  uint32_t same_swing = 0;
  outcome->cr_tries = 0;
  for (bool first = true;; first = false) {
    if (!apply_drive(hop, lane_set) || !write_lanes(hop, lane_set, first, pattern)) [[unlikely]] return Res::Abort;
    time_.delay_us(hop.cr_interval_us);
    HopStatus status{};
    if (!read_status(hop.number, &status)) [[unlikely]] return Res::Abort;
    ++outcome->cr_tries;
    if (lanes_with(status.lane, hop.lanes, kLaneCrDone) == hop.lanes) return Res::Success;
    if (lane_set[0] & Dpcd::kTrainMaxSwingReached) return cr_failure(status.lane, hop.lanes);
    const uint8_t requested = amd_display_dp_requested_drive(status.adjust, hop.lanes);
    same_swing = (requested & Dpcd::kTrainVoltageMask) == (lane_set[0] & Dpcd::kTrainVoltageMask) ? same_swing + 1 : 0;
    if (same_swing >= kCrSameSwingLimit || outcome->cr_tries >= kCrMaxTries) return cr_failure(status.lane, hop.lanes);
    for (uint32_t lane = 0; lane < hop.lanes; ++lane) lane_set[lane] = requested;
  }
}

AmdDisplayDpTrainingResult AmdDisplayDp8b10bTrainer::equalisation(const Hop& hop, uint8_t* lane_set, AmdDisplayDp8b10bOutcome* outcome) {
  if (!source_.set_pattern(hop.source_eq_pattern)) [[unlikely]] return Res::Abort;
  // Scrambling stays on for TPS4 only.
  const uint8_t pattern = uint8_t(hop.eq_pattern | (hop.eq_pattern == kPatternTps4 ? 0 : kScramblingDisable));
  if (!write_lanes(hop, lane_set, true, pattern)) [[unlikely]] return Res::Abort;
  outcome->eq_tries = 0;
  for (;;) {
    time_.delay_us(hop.eq_interval_us);
    HopStatus status{};
    if (!read_status(hop.number, &status)) [[unlikely]] return Res::Abort;
    ++outcome->eq_tries;
    const uint32_t cr = lanes_with(status.lane, hop.lanes, kLaneCrDone);
    if (cr == 0) return Res::EqFailCr;
    if (cr < hop.lanes) return Res::EqFailCrPartial;
    const bool eq = lanes_with(status.lane, hop.lanes, kLaneCrDone | kLaneEqDone | kLaneSymbolLocked) == hop.lanes;
    if (eq && (status.align & kInterlaneAlignDone)) return Res::Success;
    if (outcome->eq_tries >= kEqMaxTries) return Res::EqFailEq;
    const uint8_t requested = amd_display_dp_requested_drive(status.adjust, hop.lanes);
    for (uint32_t lane = 0; lane < hop.lanes; ++lane) lane_set[lane] = requested;
    if (!apply_drive(hop, lane_set) || !write_lanes(hop, lane_set, false, 0)) [[unlikely]] return Res::Abort;
  }
}

AmdDisplayDpTrainingResult AmdDisplayDp8b10bTrainer::post_adjust(uint32_t lanes, uint8_t* lane_set, AmdDisplayDp8b10bOutcome* outcome) {
  const Hop sink{0, true, lanes, 0, 0, 0, 0};
  outcome->post_adjustments = 0;
  uint64_t waited = 0;
  for (;;) {
    HopStatus status{};
    if (!read_status(0, &status)) [[unlikely]] return Res::Abort;
    if (!(status.align & kPostLtAdjInProgress)) return Res::Success;
    const uint32_t cr = lanes_with(status.lane, lanes, kLaneCrDone);
    if (cr == 0) return Res::EqFailCr;
    if (cr < lanes) return Res::EqFailCrPartial;
    if (lanes_with(status.lane, lanes, kLaneCrDone | kLaneEqDone | kLaneSymbolLocked) != lanes || !(status.align & kInterlaneAlignDone))
      return Res::EqFailEq;
    const uint8_t requested = amd_display_dp_requested_drive(status.adjust, lanes);
    if (requested != lane_set[0]) {
      // A new request: apply it and give the sink a fresh 200 ms.
      if (outcome->post_adjustments >= kPostAdjustLimit) return Res::Success;
      for (uint32_t lane = 0; lane < lanes; ++lane) lane_set[lane] = requested;
      if (!apply_drive(sink, lane_set) || !write_lanes(sink, lane_set, false, 0)) [[unlikely]] return Res::Abort;
      ++outcome->post_adjustments;
      waited = 0;
    } else if (waited >= kPostAdjustTimeoutUs) {
      // The sink kept the request open with no new drive: the link stays as trained.
      outcome->post_adjust_timed_out = true;
      return Res::Success;
    }
    time_.delay_us(kPostAdjustPollUs);
    waited += kPostAdjustPollUs;
  }
}

AmdDisplayStatus AmdDisplayDp8b10bTrainer::train(const AmdDisplayDpLinkSetting& setting, const AmdDisplayDp8b10bOptions& options,
                                                 AmdDisplayDp8b10bOutcome* outcome) {
  if (amd_display_dp_is_uhbr(setting.rate_10mbps) || !amd_display_dp_setting_valid(setting) || options.repeaters > kLttprMaxRepeaters) [[unlikely]]
    return S::BadArgument;
  // Repeaters are always trained with TPS4: an encoder without it cannot train them hop by hop.
  if (options.non_transparent && options.repeaters > 0 && !options.source_tps4) [[unlikely]] return S::NotSupported;
  *outcome = AmdDisplayDp8b10bOutcome{};
  const uint32_t lanes = setting.lanes;
  const uint32_t trained_repeaters = options.non_transparent ? options.repeaters : 0;
  outcome->failed_hop = trained_repeaters;

  // The receiver capabilities: the revision, the interval byte, TPS3/TPS4, framing, downspread, POST_LT_ADJ_REQ.
  uint8_t caps[Dpcd::kReceiverBytes] = {};
  if (!aux_.dpcd_read(0, ByteView(caps, Dpcd::kReceiverBytes))) [[unlikely]] return S::Ok;
  const bool post_adjust_supported = (caps[2] & kCapPostLtAdj) != 0;

  // Step 1: the link configuration.
  const uint8_t config[2] = {amd_display_dp_rate_code(setting.rate_10mbps),
                             uint8_t(lanes | ((caps[2] & kCapEnhancedFraming) ? kEnhancedFraming : 0) | (post_adjust_supported ? kPostLtAdjGranted : 0))};
  const uint8_t coding[2] = {uint8_t(options.downspread && (caps[3] & kCapDownspread) ? kDownspread05 : 0), kCoding8b10b};
  if (!aux_.dpcd_write(Dpcd::kLinkBwSet, ConstByteView(config, 2)) || !aux_.dpcd_write(Dpcd::kDownspreadCtrl, ConstByteView(coding, 2))) [[unlikely]]
    return S::Ok;

  // The CR interval, chosen once: 100 us; the 0x0E byte from DPCD 1.2 on, or 0x04 for an older sink behind repeaters; a non-zero byte
  // means 400 us (100 us stays with non-transparent repeaters), and a non-zero interval field means field x 4 ms.
  const uint8_t revision = caps[0];
  const uint8_t interval_byte = revision >= kRevision12 ? caps[Dpcd::kTrainingAuxRdInterval] : (options.repeaters > 0 ? kAssumedIntervalWithLttpr : 0);
  uint32_t cr_interval = kCrDefaultUs;
  if (interval_byte != 0) {
    cr_interval = options.non_transparent && options.repeaters > 0 ? kCrDefaultUs : kCrWithByteUs;
    if (interval_byte & kIntervalMask) cr_interval = uint32_t(interval_byte & kIntervalMask) * kIntervalUnitUs;
  }
  outcome->cr_interval_us = cr_interval;
  const uint32_t sink_eq_interval = (interval_byte & kIntervalMask) ? uint32_t(interval_byte & kIntervalMask) * kIntervalUnitUs : kEqDefaultUs;

  // The sink's EQ pattern: TPS4 when both have it, else TPS3, else TPS2.
  uint8_t sink_pattern = Dpcd::kTrainingPattern2, sink_source_pattern = 2;
  if ((caps[3] & kCapTps4) && options.source_tps4) {
    sink_pattern = kPatternTps4;
    sink_source_pattern = 4;
  } else if ((caps[2] & kCapTps3) && options.source_tps3) {
    sink_pattern = Dpcd::kTrainingPattern3;
    sink_source_pattern = 3;
  }

  if (!source_.start_training()) [[unlikely]] return S::Ok;

  uint8_t lane_set[4] = {};
  for (uint32_t number = trained_repeaters;; --number) {
    Hop hop{number, number == trained_repeaters, lanes, cr_interval, sink_eq_interval, sink_pattern, sink_source_pattern};
    if (number != 0) {
      // A repeater: TPS4 always, its own EQ interval.
      uint8_t raw = 0;
      if (!aux_.dpcd_read(amd_display_lttpr_interval_address(number), ByteView(&raw, 1))) [[unlikely]] {
        abandon(number);
        return S::Ok;
      }
      hop.eq_interval_us = amd_display_lttpr_eq_interval_us(raw);
      hop.eq_pattern = kPatternTps4;
      hop.source_eq_pattern = 4;
    }
    for (uint8_t& lane : lane_set) lane = 0;
    outcome->failed_hop = number;
    outcome->eq_pattern = hop.eq_pattern;
    Res result = clock_recovery(hop, lane_set, outcome);
    if (result == Res::Success) result = equalisation(hop, lane_set, outcome);
    if (result != Res::Success) {
      outcome->result = result;
      abandon(number);
      return S::Ok;
    }
    ++outcome->hops_trained;
    if (number == 0) break;
    // The repeater is done: its pattern off before the next hop.
    const uint8_t off = Dpcd::kTrainingPatternDisable;
    if (!aux_.dpcd_write(amd_display_lttpr_pattern_address(number), ConstByteView(&off, 1))) [[unlikely]] {
      abandon(number);
      return S::Ok;
    }
  }
  for (uint32_t lane = 0; lane < 4; ++lane) outcome->lane_set[lane] = lane_set[lane];

  // Step 4: training off in the sink and complete in the source.
  const uint8_t off = Dpcd::kTrainingPatternDisable;
  if (!aux_.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(&off, 1)) || !source_.complete_training()) [[unlikely]] return S::Ok;
  // Step 5: the post-training adjust, when granted.
  Res result = Res::Success;
  if (post_adjust_supported) result = post_adjust(lanes, lane_set, outcome);
  for (uint32_t lane = 0; lane < 4; ++lane) outcome->lane_set[lane] = lane_set[lane];
  outcome->result = result;
  return S::Ok;
}

}  // namespace hardware::amd_display

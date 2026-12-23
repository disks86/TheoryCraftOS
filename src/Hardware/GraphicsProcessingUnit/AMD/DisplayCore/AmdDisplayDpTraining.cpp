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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpTraining.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using Res = AmdDisplayDpTrainingResult;

constexpr uint32_t kEqLoopLimit = 20;
constexpr uint64_t kEqPatternUs = 2500, kEqWaitLimitUs = 400000;     // EQ alignment poll and the limit since the start of EQ
constexpr uint64_t kCdsPatternUs = 2500, kCdsPerHopUs = 20000;       // CDS poll and (repeaters + 1) x 20 ms
constexpr uint64_t kRetryDelayUs = 50000;                            // 50 ms, growing by 50 ms per counted attempt
constexpr uint32_t kFailuresPerAttempt = 10;

// DPCD bits (DisplayPort 2.0, as the reference driver's headers define them).
constexpr uint8_t kLaneEqDone = 0x2, kLaneSymbolLocked = 0x4;
constexpr uint8_t kEqInterlaneAlignDone = 0x04, kCdsInterlaneAlignDone = 0x08, kLtFailed = 0x10;
constexpr uint8_t kEnhancedFraming = 0x80, kDownspread05 = 0x10;
constexpr uint8_t kPresetMask = 0x0F;

// The fallback table of 12.12, highest bandwidth first.
constexpr AmdDisplayDpLinkSetting kFallback[kAmdDisplayDpFallbackEntries] = {
    {kAmdDisplayUhbr20, 4}, {kAmdDisplayUhbr13_5, 4}, {kAmdDisplayUhbr20, 2}, {kAmdDisplayUhbr10, 4}, {kAmdDisplayUhbr13_5, 2},
    {kAmdDisplayHbr3, 4},   {kAmdDisplayUhbr20, 1},   {kAmdDisplayUhbr10, 2}, {kAmdDisplayHbr2, 4},   {kAmdDisplayUhbr13_5, 1},
    {kAmdDisplayHbr3, 2},   {kAmdDisplayUhbr10, 1},   {kAmdDisplayHbr2, 2},   {kAmdDisplayHbr, 4},    {kAmdDisplayHbr3, 1},
    {kAmdDisplayRbr, 4},    {kAmdDisplayHbr2, 1},     {kAmdDisplayHbr, 2},    {kAmdDisplayRbr, 2},    {kAmdDisplayHbr, 1},
    {kAmdDisplayRbr, 1}};

constexpr bool valid_lanes(uint32_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

uint32_t lower_8b10b_rate(uint32_t rate) {
  switch (rate) {
    case kAmdDisplayHbr3: return kAmdDisplayHbr2;
    case kAmdDisplayHbr2: return kAmdDisplayHbr;
    default: return kAmdDisplayRbr;
  }
}
constexpr uint32_t lower_lanes(uint32_t lanes) { return lanes == 4 ? 2 : 1; }

bool is_min(const AmdDisplayDpLinkSetting& s) { return s.rate_10mbps <= kAmdDisplayRbr && s.lanes <= 1; }

}  // namespace

bool amd_display_dp_setting_valid(const AmdDisplayDpLinkSetting& s) {
  if (!valid_lanes(s.lanes)) [[unlikely]] return false;
  return amd_display_dp_rate_code(s.rate_10mbps) != 0;
}

uint64_t amd_display_dp_link_bandwidth_kbps(const AmdDisplayDpLinkSetting& s) {
  if (!amd_display_dp_setting_valid(s)) [[unlikely]] return 0;
  if (amd_display_dp_is_uhbr(s.rate_10mbps)) return amd_display_uhbr_bandwidth_kbps(s.rate_10mbps, s.lanes);
  return uint64_t(s.rate_10mbps) * s.lanes * 8000;   // rate x 10000 kb/s x lanes x 8/10
}

uint8_t amd_display_dp_rate_code(uint32_t rate) {
  switch (rate) {
    case kAmdDisplayRbr: return 0x06;
    case kAmdDisplayHbr: return 0x0A;
    case kAmdDisplayHbr2: return 0x14;
    case kAmdDisplayHbr3: return 0x1E;
    case kAmdDisplayUhbr10: return 0x01;
    case kAmdDisplayUhbr20: return 0x02;
    case kAmdDisplayUhbr13_5: return 0x04;
    default: return 0;
  }
}

AmdDisplayDpLinkSetting amd_display_dp_fallback_entry(uint32_t index) {
  return index < kAmdDisplayDpFallbackEntries ? kFallback[index] : AmdDisplayDpLinkSetting{};
}

bool amd_display_dp_fallback_8b10b(AmdDisplayDpLinkSetting* max, AmdDisplayDpLinkSetting* current, AmdDisplayDpTrainingResult result) {
  const bool min_rate = current->rate_10mbps <= kAmdDisplayRbr;
  const bool min_lanes = current->lanes <= 1;
  switch (result) {
    case Res::CrFailLane0:
    case Res::CrFailLane1:
    case Res::CrFailLane23:
      if (!min_rate) {
        current->rate_10mbps = lower_8b10b_rate(current->rate_10mbps);
        return true;
      }
      if (min_lanes || result == Res::CrFailLane0) return false;   // no lane achieved CR
      current->rate_10mbps = max->rate_10mbps;
      current->lanes = result == Res::CrFailLane1 ? 1 : 2;           // the lanes that achieved CR
      return true;
    case Res::EqFailEq:
    case Res::EqFailCrPartial:
      if (!min_lanes) {
        current->lanes = lower_lanes(current->lanes);
        return true;
      }
      [[fallthrough]];
    case Res::EqFailCr:
      if (min_rate) return false;
      current->rate_10mbps = lower_8b10b_rate(current->rate_10mbps);
      max->rate_10mbps = current->rate_10mbps;   // a later CR fallback must not climb back above this rate
      current->lanes = max->lanes;
      return true;
    default:
      return false;
  }
}

bool amd_display_dp_fallback_table(const AmdDisplayDpLinkSetting& max, bool uhbr13_5_supported, AmdDisplayDpLinkSetting* current,
                                   AmdDisplayDpTrainingResult result) {
  if (result == Res::Abort) return false;
  uint32_t index = 0;
  while (index < kAmdDisplayDpFallbackEntries && !(kFallback[index] == *current)) ++index;
  for (uint32_t next = index + 1; next < kAmdDisplayDpFallbackEntries; ++next) {
    const AmdDisplayDpLinkSetting& candidate = kFallback[next];
    if (candidate.lanes > max.lanes || candidate.rate_10mbps > max.rate_10mbps) continue;
    if (candidate.rate_10mbps == kAmdDisplayUhbr13_5 && !uhbr13_5_supported) continue;
    *current = candidate;
    return true;
  }
  return false;
}

bool amd_display_dp_fallback(AmdDisplayDpLinkSetting* max, bool uhbr13_5_supported, AmdDisplayDpLinkSetting* current, AmdDisplayDpTrainingResult result) {
  if (amd_display_dp_is_uhbr(max->rate_10mbps)) return amd_display_dp_fallback_table(*max, uhbr13_5_supported, current, result);
  return amd_display_dp_fallback_8b10b(max, current, result);
}

// --- 128b/132b ----------------------------------------------------------------------------------------------------------------------

bool AmdDisplayUhbrTrainer::read_status(Status* status) {
  uint8_t bytes[6] = {};
  if (!aux_.dpcd_read(Dpcd::kLaneStatus, ByteView(bytes, 6))) [[unlikely]] return false;
  status->lane[0] = bytes[0];
  status->lane[1] = bytes[1];
  status->align = bytes[2];
  status->sink = bytes[3];
  status->adjust[0] = bytes[4];
  status->adjust[1] = bytes[5];
  return true;
}

bool AmdDisplayUhbrTrainer::read_interval(uint32_t* interval_us) {
  uint8_t raw = 0;
  if (!aux_.dpcd_read(kDpcdTrainingAuxRdInterval, ByteView(&raw, 1))) [[unlikely]] return false;
  const uint32_t unit_ms = (raw & 0x80) ? 1 : 2;   // bit 7 set: 1 ms units, clear: 2 ms
  *interval_us = ((raw & 0x7F) + 1) * unit_ms * 1000;   // at most 128 x 2 ms = 256 ms
  return true;
}

uint8_t AmdDisplayUhbrTrainer::requested_preset(const Status& status, uint32_t lanes) const {
  uint8_t highest = 0;
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const uint8_t preset = uint8_t((status.adjust[lane / 2] >> (4 * (lane % 2))) & kPresetMask);
    highest = preset > highest ? preset : highest;
  }
  return highest;
}

bool AmdDisplayUhbrTrainer::apply_preset(uint8_t preset, uint32_t lanes) {
  uint8_t presets[4] = {preset, preset, preset, preset};
  preset_ = preset;
  return phy_.set_ffe_presets(ConstByteView(presets, lanes));
}

AmdDisplayStatus AmdDisplayUhbrTrainer::train(uint32_t link, const AmdDisplayDpLinkSetting& setting, const AmdDisplayUhbrTrainingOptions& options,
                                              AmdDisplayDpTrainingResult* result) {
  if (!amd_display_dp_is_uhbr(setting.rate_10mbps) || !amd_display_dp_setting_valid(setting) || options.repeaters > 8) [[unlikely]]
    return S::BadArgument;
  eq_wait_us_ = 0;
  *result = Res::Abort;
  const uint32_t lanes = setting.lanes;
  // The link configuration.
  const uint8_t config[2] = {amd_display_dp_rate_code(setting.rate_10mbps), uint8_t(lanes | (options.enhanced_framing ? kEnhancedFraming : 0))};
  const uint8_t coding[2] = {uint8_t(options.downspread ? kDownspread05 : 0), kCoding128b132b};
  if (!aux_.dpcd_write(Dpcd::kLinkBwSet, ConstByteView(config, 2)) || !aux_.dpcd_write(Dpcd::kDownspreadCtrl, ConstByteView(coding, 2))) [[unlikely]]
    return S::Ok;
  // TPS1, then the presets the sink asks for and TPS2.
  if (encoder_.set_mode(link, AmdDisplayHpoMode::Tps1) != S::Ok) [[unlikely]] return S::Ok;
  const uint8_t tps1 = kPatternTps1;
  if (!aux_.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(&tps1, 1))) [[unlikely]] return S::Ok;
  uint32_t interval = 0;
  Status status{};
  if (!read_interval(&interval) || !read_status(&status)) [[unlikely]] return S::Ok;
  uint8_t preset = requested_preset(status, lanes);
  if (!apply_preset(preset, lanes) || encoder_.set_mode(link, AmdDisplayHpoMode::Tps2) != S::Ok) [[unlikely]] return S::Ok;
  {
    const uint8_t pattern_and_lanes[5] = {kPatternTps2, preset, preset, preset, preset};
    if (!aux_.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(pattern_and_lanes, 5))) [[unlikely]] return S::Ok;
  }
  // Channel equalisation.
  uint64_t waited = 0;
  for (uint32_t loop = 1;; ++loop) {
    time_.delay_us(interval);
    waited += interval;
    if (!read_status(&status)) [[unlikely]] return S::Ok;
    preset = requested_preset(status, lanes);
    if (!read_interval(&interval)) [[unlikely]] return S::Ok;
    bool eq_done = true;
    for (uint32_t lane = 0; lane < lanes; ++lane) eq_done &= ((status.lane[lane / 2] >> (4 * (lane % 2))) & kLaneEqDone) != 0;
    if (eq_done) break;
    if (loop >= kEqLoopLimit) {
      eq_wait_us_ = waited;
      *result = Res::MaxLoopCount;
      return S::Ok;
    }
    if (status.align & kLtFailed) {
      eq_wait_us_ = waited;
      *result = Res::LtFailed;
      return S::Ok;
    }
    if (!apply_preset(preset, lanes)) [[unlikely]] return S::Ok;
    const uint8_t lane_set[4] = {preset, preset, preset, preset};
    if (!aux_.dpcd_write(Dpcd::kTrainingLane0Set, ConstByteView(lane_set, 4))) [[unlikely]] return S::Ok;
  }
  // EQ interlane alignment, within 400 ms of the start of EQ.
  while (!(status.align & kEqInterlaneAlignDone)) {
    if (waited >= kEqWaitLimitUs) {
      eq_wait_us_ = waited;
      *result = Res::EqDoneTimeout;
      return S::Ok;
    }
    if (status.align & kLtFailed) {
      eq_wait_us_ = waited;
      *result = Res::LtFailed;
      return S::Ok;
    }
    time_.delay_us(kEqPatternUs);
    waited += kEqPatternUs;
    if (!read_status(&status)) [[unlikely]] return S::Ok;
  }
  eq_wait_us_ = waited;
  // CDS.
  const uint8_t cds = kPatternTps2Cds;
  if (!aux_.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(&cds, 1))) [[unlikely]] return S::Ok;
  const uint64_t cds_limit = uint64_t(options.repeaters + 1) * kCdsPerHopUs;
  for (uint64_t cds_wait = 0;;) {
    time_.delay_us(kCdsPatternUs);
    cds_wait += kCdsPatternUs;
    if (!read_status(&status)) [[unlikely]] return S::Ok;
    bool locked = true;
    for (uint32_t lane = 0; lane < lanes; ++lane) locked &= ((status.lane[lane / 2] >> (4 * (lane % 2))) & kLaneSymbolLocked) != 0;
    if (locked && (status.align & kCdsInterlaneAlignDone)) break;
    if (status.align & kLtFailed) {
      *result = Res::LtFailed;
      return S::Ok;
    }
    if (cds_wait >= cds_limit) {
      *result = Res::CdsTimeout;
      return S::Ok;
    }
  }
  // Training off; the link carries data.
  const uint8_t off = 0;
  if (!aux_.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(&off, 1))) [[unlikely]] return S::Ok;
  if (encoder_.set_mode(link, AmdDisplayHpoMode::Active) != S::Ok) [[unlikely]] return S::Ok;
  *result = Res::Success;
  return S::Ok;
}

// --- Retries --------------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus amd_display_dp_train_with_retries(IAmdDisplayDpLinkAttempt& attempt, driver::ITimeSource& time, const AmdDisplayDpLinkSetting& requested,
                                                   const AmdDisplayDpRetryPolicy& policy, AmdDisplayDpRetryOutcome* outcome) {
  if (!amd_display_dp_setting_valid(requested) || policy.attempts == 0) [[unlikely]] return S::BadArgument;
  *outcome = AmdDisplayDpRetryOutcome{};
  AmdDisplayDpLinkSetting current = requested, max = requested;
  uint64_t delay = kRetryDelayUs;
  bool too_slow = false;              // the fallback setting no longer carries the stream
  bool at_minimum = is_min(current);  // RBR x 1
  uint32_t attempt_index = 0;
  while (attempt_index < policy.attempts && outcome->failures < policy.attempts * kFailuresPerAttempt) {
    const Res result = attempt.train(current);
    outcome->last = result;
    if (result == Res::Success && !too_slow) {
      outcome->trained = current;
      return S::Ok;
    }
    ++outcome->failures;
    // The last attempt, or an abort: stop with the PHY on, without the delay.
    if (attempt_index == policy.attempts - 1 || result == Res::Abort) break;
    attempt.link_off();
    AmdDisplayDpLinkSetting next = current;
    const bool fell_back = policy.fallback && !(result == Res::Success && too_slow) && !at_minimum &&
                           amd_display_dp_fallback(&max, policy.uhbr13_5_supported, &next, result);
    if (fell_back) {
      current = next;
      too_slow = policy.stream_kbps > amd_display_dp_link_bandwidth_kbps(current);
      at_minimum = is_min(current);
    } else {
      // No fallback allowed or nothing lower left: a new attempt at the requested setting.
      ++attempt_index;
      current = requested;
      max = requested;
      delay += kRetryDelayUs;
      too_slow = false;
      at_minimum = is_min(current);
    }
    time.delay_us(delay);
  }
  return S::Failed;
}

}  // namespace hardware::amd_display

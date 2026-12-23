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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpTraining.hpp"

namespace hardware::qcom_display {
namespace {

uint32_t standard_rate_at_or_below(uint32_t khz) {
  uint32_t best = 0;
  for (uint32_t r : kDpRates) best = r <= khz ? r : best;
  return best;
}

uint8_t decode_repeater_count(uint8_t raw) {
  // PHY_REPEATER_CNT: one bit, 0x80 for one repeater down to 0x01 for eight.
  if (raw == 0 || (raw & (raw - 1)) != 0) return 0;
  return static_cast<uint8_t>(__builtin_clz(uint32_t{raw}) - 23);
}

constexpr bool valid_lanes(uint8_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

uint32_t pattern_set_address(uint8_t target) {
  return target == 0 ? Dpcd::kTrainingPatternSet : dpcd::kRepeaterPatternSet + dpcd::kRepeaterStride * (target - 1u);
}
uint32_t lane_set_address(uint8_t target) {
  return target == 0 ? Dpcd::kTrainingLane0Set : dpcd::kRepeaterLane0Set + dpcd::kRepeaterStride * (target - 1u);
}

}  // namespace

bool parse_dp_sink_caps(ConstByteView receiver, ConstByteView extended, ConstByteView lttpr, uint8_t edp_revision, ConstByteView edp_rates,
                        DpSinkCaps* out) {
  if (out == nullptr || receiver.size() < dpcd::kReceiverCapBytes) [[unlikely]] return false;
  uint8_t field[dpcd::kReceiverCapBytes];
  for (uint32_t i = 0; i < dpcd::kReceiverCapBytes; ++i) field[i] = receiver[i];
  DpSinkCaps c;
  // DP 1.3: the extended field replaces the base one unless it reports an older revision.
  if ((field[0x0e] & dpcd::kExtendedReceiverCapPresent) && extended.size() >= dpcd::kReceiverCapBytes && extended[0] >= field[0]) {
    for (uint32_t i = 0; i < dpcd::kReceiverCapBytes; ++i) field[i] = extended[i];
    c.extended = true;
  }
  c.revision = field[0];
  c.max_rate_khz = standard_rate_at_or_below(uint32_t{field[1]} * 27'000);
  c.max_lanes = field[2] & dpcd::kMaxLaneCountMask;
  c.enhanced_framing = (field[2] & dpcd::kEnhancedFrameCap) != 0;
  c.tps3 = (field[2] & dpcd::kTps3Supported) != 0;
  c.downspread = (field[3] & dpcd::kMaxDownspread05) != 0;
  c.tps4 = (field[3] & dpcd::kTps4Supported) != 0;
  c.assr = (field[0x0d] & dpcd::kAlternateScramblerResetCap) != 0;
  c.aux_rd_interval = field[0x0e] & dpcd::kAuxRdIntervalMask;
  c.edp_revision = edp_revision;
  if (edp_revision != 0xff && edp_revision >= Dpcd::kEdp14 && edp_rates.size() >= 16) {
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t v = uint32_t{edp_rates[2 * i]} | uint32_t{edp_rates[2 * i + 1]} << 8;
      if (v == 0) break;
      c.edp_rates_khz[c.edp_rate_count++] = v * 20;   // 200 kHz units of the bit rate; the symbol clock is a tenth
    }
  }
  if (lttpr.size() >= dpcd::kLttprCapBytes && lttpr[0] != 0) {
    const uint8_t count = decode_repeater_count(lttpr[2]);
    const uint8_t lanes = lttpr[4] & dpcd::kMaxLaneCountMask;
    const uint32_t rate = standard_rate_at_or_below(uint32_t{lttpr[1]} * 27'000);
    if (count != 0 && valid_lanes(lanes) && rate != 0) {
      c.lttpr_count = count;
      c.lttpr_max_lanes = lanes;
      c.lttpr_max_rate_khz = rate;
    }
  }
  if (c.revision == 0 || !valid_lanes(c.max_lanes) || (c.max_rate_khz == 0 && c.edp_rate_count == 0)) [[unlikely]] return false;
  *out = c;
  return true;
}

bool read_dp_sink_caps(IDpcdAux& aux, bool edp, DpSinkCaps* out) {
  uint8_t lttpr[dpcd::kLttprCapBytes] = {};
  const bool have_lttpr = aux.dpcd_read(dpcd::kLttprCaps, ByteView(lttpr, sizeof(lttpr)));
  uint8_t receiver[dpcd::kReceiverCapBytes] = {};
  if (!aux.dpcd_read(0, ByteView(receiver, sizeof(receiver)))) [[unlikely]] return false;
  uint8_t extended[dpcd::kReceiverCapBytes] = {};
  bool have_extended = false;
  if (receiver[0x0e] & dpcd::kExtendedReceiverCapPresent) have_extended = aux.dpcd_read(dpcd::kExtendedCaps, ByteView(extended, sizeof(extended)));
  uint8_t edp_revision = 0xff;
  uint8_t rates[16] = {};
  bool have_rates = false;
  if (edp) {
    uint8_t rev = 0;
    if (aux.dpcd_read(Dpcd::kEdpRevision, ByteView(&rev, 1))) {
      edp_revision = rev;
      if (rev >= Dpcd::kEdp14) have_rates = aux.dpcd_read(Dpcd::kSupportedLinkRates, ByteView(rates, sizeof(rates)));
    }
  }
  return parse_dp_sink_caps(ConstByteView(receiver, sizeof(receiver)), have_extended ? ConstByteView(extended, sizeof(extended)) : ConstByteView(),
                            have_lttpr ? ConstByteView(lttpr, sizeof(lttpr)) : ConstByteView(), edp_revision,
                            have_rates ? ConstByteView(rates, sizeof(rates)) : ConstByteView(), out);
}

DpRateList dp_rate_list(const DpSinkCaps& caps, uint32_t source_max_rate_khz) {
  DpRateList list;
  uint32_t cap = source_max_rate_khz;
  if (caps.lttpr_count != 0 && caps.lttpr_max_rate_khz < cap) cap = caps.lttpr_max_rate_khz;
  if (caps.edp_rate_count != 0) {
    for (uint8_t i = 0; i < caps.edp_rate_count && i < 8; ++i) {
      const uint32_t r = caps.edp_rates_khz[i];
      if (dp_rate_code(r) == 0 || r > cap) continue;
      // Insertion in ascending order (the table should already be ascending).
      uint8_t at = list.count;
      while (at > 0 && list.rate_khz[at - 1] > r) {
        list.rate_khz[at] = list.rate_khz[at - 1];
        list.index[at] = list.index[at - 1];
        --at;
      }
      list.rate_khz[at] = r;
      list.index[at] = i;
      ++list.count;
    }
    return list;
  }
  if (caps.max_rate_khz < cap) cap = caps.max_rate_khz;
  for (uint32_t r : kDpRates) {
    if (r > cap) break;
    list.rate_khz[list.count] = r;
    list.index[list.count] = DpRateList::kNoRateIndex;
    ++list.count;
  }
  return list;
}

uint8_t dp_max_lanes(const DpSinkCaps& caps, uint8_t source_lanes) {
  uint8_t lanes = caps.max_lanes < source_lanes ? caps.max_lanes : source_lanes;
  if (caps.lttpr_count != 0 && caps.lttpr_max_lanes < lanes) lanes = caps.lttpr_max_lanes;
  return lanes >= 4 ? 4 : lanes >= 2 ? 2 : lanes;
}

bool choose_dp_link(const DpRateList& rates, uint8_t max_lanes, uint32_t pixel_khz, uint32_t bpp, bool minimum, DpLinkChoice* out) {
  if (out == nullptr || rates.count == 0 || !valid_lanes(max_lanes) || pixel_khz == 0 || bpp == 0) [[unlikely]] return false;
  if (!minimum) {
    const uint8_t top = static_cast<uint8_t>(rates.count - 1);
    if (!dp_link_carries(rates.rate_khz[top], max_lanes, pixel_khz, bpp)) return false;
    *out = DpLinkChoice{max_lanes, top};
    return true;
  }
  for (uint8_t pos = 0; pos < rates.count; ++pos) {
    for (uint8_t lanes = 1; lanes <= max_lanes; lanes = static_cast<uint8_t>(lanes * 2)) {
      if (dp_link_carries(rates.rate_khz[pos], lanes, pixel_khz, bpp)) {
        *out = DpLinkChoice{lanes, pos};
        return true;
      }
    }
  }
  return false;
}

// --- Training

uint32_t DpLinkTrainer::cr_wait_us(uint8_t target) const {
  if (target != 0 || caps_.revision >= 0x14 || caps_.aux_rd_interval == 0) return kCrDefaultUs;
  return uint32_t{caps_.aux_rd_interval} * kIntervalUnitUs;
}

uint32_t DpLinkTrainer::eq_wait_us(uint8_t target, uint8_t repeater_interval) const {
  const uint8_t v = target == 0 ? caps_.aux_rd_interval : static_cast<uint8_t>(repeater_interval & dpcd::kAuxRdIntervalMask);
  return v == 0 ? kEqDefaultUs : uint32_t{v} * kIntervalUnitUs;
}

bool DpLinkTrainer::write_link_config(const DpTrainConfig& config) {
  if (!valid_lanes(config.lanes)) [[unlikely]] return false;
  const uint8_t lane_count = static_cast<uint8_t>(config.lanes | (config.enhanced_framing ? Dpcd::kLaneCountEnhancedFraming : 0));
  if (!aux_.dpcd_write(Dpcd::kLaneCountSet, ConstByteView(&lane_count, 1))) [[unlikely]] return false;
  if (config.rate_index != DpRateList::kNoRateIndex) {
    if (!aux_.dpcd_write(Dpcd::kLinkRateSet, ConstByteView(&config.rate_index, 1))) [[unlikely]] return false;
  } else {
    const uint8_t code = dp_rate_code(config.rate_khz);
    if (code == 0) [[unlikely]] return false;
    if (!aux_.dpcd_write(Dpcd::kLinkBwSet, ConstByteView(&code, 1))) [[unlikely]] return false;
  }
  const uint8_t spread_coding[2] = {static_cast<uint8_t>(config.downspread ? Dpcd::kSpreadAmp05 : 0), dpcd::kCoding8b10b};
  if (!aux_.dpcd_write(Dpcd::kDownspreadCtrl, ConstByteView(spread_coding, 2))) [[unlikely]] return false;
  if (config.assr) {
    const uint8_t assr = dpcd::kAssrEnable;
    if (!aux_.dpcd_write(Dpcd::kEdpConfigurationSet, ConstByteView(&assr, 1))) [[unlikely]] return false;
  }
  return true;
}

bool DpLinkTrainer::read_status(uint8_t target, Status* out) {
  uint8_t raw[6] = {};
  if (target == 0) {
    // LANE0_1, LANE2_3, ALIGN, SINK_STATUS, ADJUST_REQUEST_LANE0_1, _2_3
    if (!aux_.dpcd_read(Dpcd::kLaneStatus, ByteView(raw, 6))) [[unlikely]] return false;
    out->adjust[0] = raw[4];
    out->adjust[1] = raw[5];
  } else {
    // The repeater's copy has no sink status byte.
    if (!aux_.dpcd_read(dpcd::kRepeaterLaneStatus + dpcd::kRepeaterStride * (target - 1u), ByteView(raw, 5))) [[unlikely]] return false;
    out->adjust[0] = raw[3];
    out->adjust[1] = raw[4];
  }
  out->lanes[0] = raw[0] & 0xf;
  out->lanes[1] = raw[0] >> 4;
  out->lanes[2] = raw[1] & 0xf;
  out->lanes[3] = raw[1] >> 4;
  out->align = raw[2];
  return true;
}

bool DpLinkTrainer::read_cr_state(uint8_t lanes, uint8_t* cr_lanes, bool* cr_ok) {
  Status s;
  if (!read_status(0, &s)) [[unlikely]] return false;
  DpTrainOutcome o;
  note_cr(s, lanes, &o);
  *cr_lanes = o.cr_lanes;
  *cr_ok = o.cr_ok;
  return true;
}

void DpLinkTrainer::note_cr(const Status& s, uint8_t lanes, DpTrainOutcome* out) const {
  uint8_t leading = 0;
  bool all = true;
  for (uint8_t i = 0; i < lanes && i < 4; ++i) {
    const bool cr = (s.lanes[i] & dpcd::kCrDone) != 0;
    all = all && cr;
    leading = static_cast<uint8_t>(leading + (all ? 1 : 0));
  }
  out->cr_lanes = leading;
  out->cr_ok = all;
}

DpTrainResult DpLinkTrainer::apply_levels(uint8_t target, uint8_t lanes, uint8_t swing, uint8_t pre) {
  // The PHY is driven only for the link segment that starts at the source: the repeater nearest it, or the sink without repeaters.
  const bool adjacent = target == repeaters_;
  if (adjacent && !source_.source_levels(swing, pre)) [[unlikely]] return DpTrainResult::Levels;
  uint8_t value = static_cast<uint8_t>(swing | pre << Dpcd::kTrainPreEmphasisShift);
  value = static_cast<uint8_t>(value | (swing >= kLevelMax ? Dpcd::kTrainMaxSwingReached : 0) | (pre >= kLevelMax ? Dpcd::kTrainMaxPreEmphasisReached : 0));
  const uint8_t set[4] = {value, value, value, value};
  if (!aux_.dpcd_write(lane_set_address(target), ConstByteView(set, lanes))) [[unlikely]] return DpTrainResult::Aux;
  return DpTrainResult::Trained;
}

namespace {
// The highest request over the active lanes, reduced to the allowed combination (swing <= 3, pre-emphasis <= 3 - swing).
void requested_levels(const uint8_t adjust[2], uint8_t lanes, uint8_t* swing, uint8_t* pre) {
  uint8_t v = 0, p = 0;
  for (uint8_t i = 0; i < lanes && i < 4; ++i) {
    const uint8_t byte = adjust[i >> 1];
    const uint8_t shift = (i & 1) ? 4 : 0;
    const uint8_t lv = (byte >> shift) & 3, lp = (byte >> (shift + 2)) & 3;
    v = lv > v ? lv : v;
    p = lp > p ? lp : p;
  }
  const uint8_t max_pre = static_cast<uint8_t>(DpLinkTrainer::kLevelMax - v);
  *swing = v;
  *pre = p > max_pre ? max_pre : p;
}
}  // namespace

DpTrainResult DpLinkTrainer::clock_recovery(uint8_t target, const DpTrainConfig& config, DpTrainOutcome* out) {
  if (!source_.source_pattern(0)) [[unlikely]] return DpTrainResult::SourcePattern;
  if (!source_.source_pattern(1)) [[unlikely]] return DpTrainResult::SourcePattern;
  const uint8_t pattern = Dpcd::kTrainingPattern1 | dpcd::kScramblingDisable;
  if (!aux_.dpcd_write(pattern_set_address(target), ConstByteView(&pattern, 1))) [[unlikely]] return DpTrainResult::Aux;
  uint8_t swing = 0, pre = 0;
  DpTrainResult r = apply_levels(target, config.lanes, swing, pre);
  out->swing = swing, out->pre_emphasis = pre;
  if (r != DpTrainResult::Trained) [[unlikely]] return r;
  uint32_t same_swing = 0;
  const uint32_t wait = cr_wait_us(target);
  for (;;) {
    if (!source_.sink_connected()) [[unlikely]] return DpTrainResult::Disconnected;
    time_.delay_us(wait);
    Status s;
    if (!read_status(target, &s)) [[unlikely]] return DpTrainResult::Aux;
    ++out->cr_reads;
    note_cr(s, config.lanes, out);
    if (out->cr_ok) return DpTrainResult::Trained;
    ++same_swing;
    if (swing >= kLevelMax || same_swing >= kCrSameSwingReads) return DpTrainResult::ClockRecoveryFailed;
    uint8_t next_swing = 0, next_pre = 0;
    requested_levels(s.adjust, config.lanes, &next_swing, &next_pre);
    if (next_swing != swing) same_swing = 0;
    swing = next_swing, pre = next_pre;
    r = apply_levels(target, config.lanes, swing, pre);
    out->swing = swing, out->pre_emphasis = pre;
    if (r != DpTrainResult::Trained) [[unlikely]] return r;
  }
}

DpTrainResult DpLinkTrainer::channel_eq(uint8_t target, const DpTrainConfig& config, DpTrainOutcome* out) {
  const uint8_t tps = config.eq_pattern >= 2 && config.eq_pattern <= 4 ? config.eq_pattern : 2;
  if (!source_.source_pattern(tps)) [[unlikely]] return DpTrainResult::SourcePattern;
  const uint8_t sink_pattern = tps == 4 ? dpcd::kTrainingPattern4 : static_cast<uint8_t>(tps | dpcd::kScramblingDisable);
  if (!aux_.dpcd_write(pattern_set_address(target), ConstByteView(&sink_pattern, 1))) [[unlikely]] return DpTrainResult::Aux;
  uint8_t interval = 0;
  if (target != 0 && !aux_.dpcd_read(dpcd::kRepeaterAuxRdInterval + dpcd::kRepeaterStride * (target - 1u), ByteView(&interval, 1))) interval = 0;
  const uint32_t wait = eq_wait_us(target, interval);
  uint8_t swing = out->swing, pre = out->pre_emphasis;
  for (uint32_t read = 0; read < kEqReads; ++read) {
    if (!source_.sink_connected()) [[unlikely]] return DpTrainResult::Disconnected;
    time_.delay_us(wait);
    Status s;
    if (!read_status(target, &s)) [[unlikely]] return DpTrainResult::Aux;
    ++out->eq_reads;
    note_cr(s, config.lanes, out);
    bool done = (s.align & dpcd::kInterlaneAlignDone) != 0;
    for (uint8_t i = 0; i < config.lanes; ++i) done = done && (s.lanes[i] & 7) == (dpcd::kCrDone | dpcd::kChannelEqDone | dpcd::kSymbolLocked);
    if (done) {
      if (target != 0) {
        if (!clear_pattern(target)) [[unlikely]] return DpTrainResult::Aux;
      } else {
        if (!clear_pattern(0)) [[unlikely]] return DpTrainResult::Aux;
        time_.delay_us(wait);
      }
      return DpTrainResult::Trained;
    }
    if (read + 1 == kEqReads) break;
    requested_levels(s.adjust, config.lanes, &swing, &pre);
    const DpTrainResult r = apply_levels(target, config.lanes, swing, pre);
    out->swing = swing, out->pre_emphasis = pre;
    if (r != DpTrainResult::Trained) [[unlikely]] return r;
  }
  return DpTrainResult::ChannelEqFailed;
}

bool DpLinkTrainer::clear_pattern(uint8_t target) {
  const uint8_t zero = 0;
  return aux_.dpcd_write(pattern_set_address(target), ConstByteView(&zero, 1));
}

DpTrainOutcome DpLinkTrainer::train(const DpTrainConfig& config) {
  DpTrainOutcome out;
  if (!valid_lanes(config.lanes)) [[unlikely]] return out;
  repeaters_ = config.repeaters > 8 ? 8 : config.repeaters;
  // The repeater nearest the source (the highest index) first, the sink (target 0) last.
  for (int32_t target = repeaters_; target >= 0; --target) {
    const uint8_t t = static_cast<uint8_t>(target);
    out = DpTrainOutcome{};
    out.target = t;
    out.result = clock_recovery(t, config, &out);
    if (out.result != DpTrainResult::Trained) return out;
    out.result = channel_eq(t, config, &out);
    if (out.result != DpTrainResult::Trained) return out;
  }
  return out;
}

}  // namespace hardware::qcom_display

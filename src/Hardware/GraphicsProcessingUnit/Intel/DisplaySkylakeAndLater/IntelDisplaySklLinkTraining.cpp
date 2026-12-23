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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLinkTraining.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint64_t kDefaultCrDelayUs = 100, kDefaultEqDelayUs = 400, kIntervalUnitUs = 4000;
constexpr uint8_t kStatusBytes = 6;   // lane 0/1, lane 2/3, align, sink status, adjust 0/1, adjust 2/3

bool read_bytes(IDpcdAux& aux, uint32_t address, uint8_t* out, uint32_t count) { return aux.dpcd_read(address, ByteView(out, count)); }
bool write_bytes(IDpcdAux& aux, uint32_t address, const uint8_t* data, uint32_t count) {
  return aux.dpcd_write(address, ConstByteView(data, count));
}
bool write_byte(IDpcdAux& aux, uint32_t address, uint8_t value) { return write_bytes(aux, address, &value, 1); }

uint32_t hop_reg(uint32_t lttpr1_address, uint8_t hop) { return lttpr1_address + dpcd::kLttprStride * (hop - 1u); }

uint8_t lane_nibble(const uint8_t (&status)[6], uint32_t lane) { return uint8_t(status[lane >> 1] >> (4u * (lane & 1u)) & 0xFu); }
uint8_t adjust_nibble(const uint8_t (&status)[6], uint32_t lane) { return uint8_t(status[4 + (lane >> 1)] >> (4u * (lane & 1u)) & 0xFu); }

bool lanes_have(const uint8_t (&status)[6], uint8_t lanes, uint8_t bits) {
  bool ok = true;
  for (uint32_t lane = 0; lane < lanes; ++lane) ok &= (lane_nibble(status, lane) & bits) == bits;
  return ok;
}
bool cr_ok(const uint8_t (&s)[6], uint8_t lanes) { return lanes_have(s, lanes, dpcd::kLaneCrDone); }
bool eq_ok(const uint8_t (&s)[6], uint8_t lanes) {
  return lanes_have(s, lanes, dpcd::kLaneCrDone | dpcd::kLaneEqDone | dpcd::kLaneSymbolLocked) && (s[2] & dpcd::kInterlaneAlignDone) != 0;
}

// The sink's adjust requests -> the next train set. 8b/10b: swing [1:0], pre-emphasis [4:3], capped by the table, with the
// "maximum reached" flags; per lane, or the maximum of all lanes for a PHY with one level per port. 128b/132b: the FFE preset.
void next_train_set(const uint8_t (&s)[6], const DpLinkConfig& config, uint8_t (&train_set)[4]) {
  const uint8_t lanes = config.lanes <= 4 ? config.lanes : 4;
  if (config.uhbr()) {
    uint8_t highest = 0;
    for (uint32_t lane = 0; lane < lanes; ++lane) highest = adjust_nibble(s, lane) > highest ? adjust_nibble(s, lane) : highest;
    for (uint32_t lane = 0; lane < 4; ++lane) train_set[lane] = config.per_lane_levels && lane < lanes ? adjust_nibble(s, lane) : highest;
    return;
  }
  uint8_t max_v = 0, max_p = 0;
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const uint8_t a = adjust_nibble(s, lane);
    const uint8_t v = a & 3u, p = uint8_t(a >> 2 & 3u);
    max_v = v > max_v ? v : max_v;
    max_p = p > max_p ? p : max_p;
  }
  for (uint32_t lane = 0; lane < 4; ++lane) {
    const uint8_t a = lane < lanes ? adjust_nibble(s, lane) : 0;
    uint8_t v = config.per_lane_levels ? uint8_t(a & 3u) : max_v;
    uint8_t p = config.per_lane_levels ? uint8_t(a >> 2 & 3u) : max_p;
    if (lane >= lanes) v = max_v, p = max_p;
    v = v > config.max_swing ? config.max_swing : v;
    const uint8_t max_pre = uint8_t(3u - v);
    p = p > max_pre ? max_pre : p;
    train_set[lane] = uint8_t(v | (p << 3) | (v == config.max_swing ? dpcd::kMaxSwingReached : 0u) |
                              (p == max_pre ? dpcd::kMaxPreEmphasisReached : 0u));
  }
}

}  // namespace

const char* dp_train_result_name(DpTrainResult result) {
  switch (result) {
    case DpTrainResult::Trained: return "trained";
    case DpTrainResult::AuxError: return "AUX error";
    case DpTrainResult::SourceError: return "source refused";
    case DpTrainResult::ClockRecovery: return "clock recovery failed";
    case DpTrainResult::ChannelEq: return "channel equalisation failed";
    case DpTrainResult::Lttpr: return "repeater hop failed";
    case DpTrainResult::EqTimeout128: return "128b/132b EQ time-out";
    case DpTrainResult::CdsTimeout128: return "128b/132b CDS time-out";
    case DpTrainResult::LtFailed128: return "128b/132b link training failed";
    case DpTrainResult::IdleTimeout: return "idle pattern not sent";
    case DpTrainResult::IntraHop: return "intra-hop AUX reply stayed set";
  }
  return "?";
}

uint32_t DpSinkCaps::max_port_clock() const {
  if (coding_128b132b) {
    if (uhbr_rates & dpcd::kUhbr20) return 2000000;
    if (uhbr_rates & dpcd::kUhbr135) return 1350000;
    if (uhbr_rates & dpcd::kUhbr10) return 1000000;
  }
  uint32_t edp_max = 0;
  for (uint32_t i = 0; i < edp_rate_count && i < 8; ++i) edp_max = edp_rates[i] > edp_max ? edp_rates[i] : edp_max;
  return edp_max != 0 ? edp_max : uint32_t(max_link_rate_code) * 27000u;
}

bool parse_sink_caps(ConstByteView r, DpSinkCaps* out) {
  if (r.size() < 16) [[unlikely]] return false;
  DpSinkCaps c;
  c.rev = r[dpcd::kRev];
  c.max_link_rate_code = r[dpcd::kMaxLinkRate];
  c.max_lanes = r[dpcd::kMaxLaneCount] & 0x1Fu;
  c.enhanced_framing = (r[dpcd::kMaxLaneCount] & dpcd::kEnhancedFrameCap) != 0;
  c.tps3 = (r[dpcd::kMaxLaneCount] & dpcd::kTps3Supported) != 0;
  c.tps4 = (r[dpcd::kMaxDownspread] & dpcd::kTps4Supported) != 0;
  c.downspread = (r[dpcd::kMaxDownspread] & dpcd::kMaxDownspread05) != 0;
  c.coding_128b132b = (r[dpcd::kMainLinkChannelCoding] & dpcd::kCapAnsi128b132b) != 0;
  c.aux_rd_interval = r[dpcd::kTrainingAuxRdInterval] & 0x7Fu;
  const bool lanes_ok = c.max_lanes == 1 || c.max_lanes == 2 || c.max_lanes == 4;
  if (c.rev < 0x10 || !lanes_ok || c.max_link_rate_code == 0) [[unlikely]] return false;
  *out = c;
  return true;
}

bool read_sink_caps(IDpcdAux& aux, bool edp, DpSinkCaps* out) {
  uint8_t receiver[16] = {};
  if (!read_bytes(aux, dpcd::kRev, receiver, sizeof receiver)) [[unlikely]] return false;
  const uint8_t interval = receiver[dpcd::kTrainingAuxRdInterval];
  if (interval & dpcd::kExtendedReceiverCapPresent) {
    // DP 1.3+: the extended copy at 0x2200 has the real maximum rate; the training interval stays the one of 0x00E.
    uint8_t extended[16] = {};
    if (!read_bytes(aux, dpcd::kExtendedCaps, extended, sizeof extended)) [[unlikely]] return false;
    extended[dpcd::kTrainingAuxRdInterval] = interval;
    for (uint32_t i = 0; i < 16; ++i) receiver[i] = extended[i];
  }
  DpSinkCaps c;
  if (!parse_sink_caps(ConstByteView(receiver, sizeof receiver), &c)) [[unlikely]] return false;
  if (c.coding_128b132b) {
    uint8_t u[2] = {};
    if (!read_bytes(aux, dpcd::k128b132bSupportedLinkRates, u, 2)) [[unlikely]] return false;
    c.uhbr_rates = u[0];
    c.aux_rd_interval_128 = u[1];
  }
  uint8_t mst = 0;
  if (c.rev >= 0x12) {
    if (!read_bytes(aux, dpcd::kMstmCap, &mst, 1)) [[unlikely]] return false;
    c.mst = (mst & dpcd::kMstCap) != 0;
  }
  if (edp) {
    uint8_t rates[16] = {};
    if (!read_bytes(aux, dpcd::kSupportedLinkRates, rates, sizeof rates)) [[unlikely]] return false;
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t value = uint32_t(rates[2 * i]) | uint32_t(rates[2 * i + 1]) << 8;   // units of 200 kHz of the bit rate
      if (value == 0) break;
      c.edp_rates[c.edp_rate_count++] = value * 20u;   // port clock (link symbol clock) kHz: 8100 x 200 / 10 = 162000
    }
  }
  *out = c;
  return true;
}

uint8_t lttpr_count_from(uint8_t cnt) {
  switch (cnt) {
    case 0x80: return 1;
    case 0x40: return 2;
    case 0x20: return 3;
    case 0x10: return 4;
    case 0x08: return 5;
    case 0x04: return 6;
    case 0x02: return 7;
    case 0x01: return 8;
    default: return 0;
  }
}

bool init_lttprs(IDpcdAux& aux, bool non_transparent, LttprCaps* out) {
  *out = LttprCaps{};
  uint8_t caps[dpcd::kLttprCapsBytes] = {};
  if (!read_bytes(aux, dpcd::kLttprCaps, caps, sizeof caps)) return true;   // a sink before DP 1.3 has no such field: no repeaters
  out->max_link_rate_code = caps[1];
  out->max_lanes = caps[4] & 0x1Fu;
  out->coding_128b132b = (caps[6] & 0x01u) != 0;
  out->uhbr_rates = caps[7];
  const uint8_t count = lttpr_count_from(caps[2]);
  if (count == 0) return true;
  // Transparent first (the repeaters' reset state), then non-transparent when asked.
  if (!write_byte(aux, dpcd::kPhyRepeaterMode, dpcd::kRepeaterTransparent)) [[unlikely]] return false;
  out->count = count;
  if (!non_transparent) {
    out->count = 0;   // transparent: trained end to end
    return true;
  }
  if (!write_byte(aux, dpcd::kPhyRepeaterMode, dpcd::kRepeaterNonTransparent)) [[unlikely]] {
    (void)write_byte(aux, dpcd::kPhyRepeaterMode, dpcd::kRepeaterTransparent);
    out->count = 0;
    return true;
  }
  out->non_transparent = true;
  return true;
}

uint8_t dp_link_bw_code(uint32_t port_clock) {
  switch (port_clock) {
    case 1000000: return dpcd::kLinkBw10;
    case 1350000: return dpcd::kLinkBw135;
    case 2000000: return dpcd::kLinkBw20;
    default: break;
  }
  return port_clock % 27000u == 0 && port_clock <= 810000 ? uint8_t(port_clock / 27000u) : 0;
}

bool dp_link_fallback(ArrayView<const uint32_t> rates, uint32_t* port_clock, uint8_t* lanes) {
  uint32_t index = rates.size();
  for (uint32_t i = 0; i < rates.size(); ++i)
    if (rates[i] == *port_clock) index = i;
  if (index == rates.size()) [[unlikely]] return false;
  if (index > 0) {
    *port_clock = rates[index - 1];
    return true;
  }
  if (*lanes > 1) {
    *lanes = uint8_t(*lanes >> 1);
    *port_clock = rates[rates.size() - 1];
    return true;
  }
  return false;
}

uint64_t IntelDisplaySklLinkTrainer::cr_delay_us(const DpSinkCaps& sink, uint8_t hop) {
  // DP 1.4: 100 µs for clock recovery whatever the field says; before 1.4 the field (4 ms units). Repeaters: 100 µs.
  if (hop != 0 || sink.rev >= 0x14 || sink.aux_rd_interval == 0) return kDefaultCrDelayUs;
  return uint64_t(sink.aux_rd_interval) * kIntervalUnitUs;
}

uint64_t IntelDisplaySklLinkTrainer::eq_delay_us(const DpSinkCaps& sink, uint8_t hop) {
  const uint8_t interval = hop == 0 ? sink.aux_rd_interval : hop_interval_[hop];
  return interval == 0 ? kDefaultEqDelayUs : uint64_t(interval) * kIntervalUnitUs;
}

bool IntelDisplaySklLinkTrainer::write_pattern(uint8_t hop, uint8_t pattern, const uint8_t (&train_set)[4], uint8_t lanes, bool with_levels) {
  uint8_t buffer[5] = {pattern, train_set[0], train_set[1], train_set[2], train_set[3]};
  const uint32_t address = hop == 0 ? dpcd::kTrainingPatternSet : hop_reg(dpcd::kLttprTrainingPatternSet, hop);
  return write_bytes(aux_, address, buffer, with_levels ? 1u + lanes : 1u);
}

bool IntelDisplaySklLinkTrainer::write_levels(uint8_t hop, const uint8_t (&train_set)[4], uint8_t lanes) {
  const uint32_t address = hop == 0 ? dpcd::kTrainingLane0Set : hop_reg(dpcd::kLttprTrainingLane0Set, hop);
  return write_bytes(aux_, address, train_set, lanes);
}

bool IntelDisplaySklLinkTrainer::read_status(uint8_t hop, uint8_t (&status)[6]) {
  if (hop == 0) return read_bytes(aux_, dpcd::kLane01Status, status, kStatusBytes);
  // A repeater's status has no sink-status byte: lane 0/1, lane 2/3, align, adjust 0/1, adjust 2/3.
  uint8_t raw[5] = {};
  if (!read_bytes(aux_, hop_reg(dpcd::kLttprLane01Status, hop), raw, sizeof raw)) [[unlikely]] return false;
  status[0] = raw[0], status[1] = raw[1], status[2] = raw[2], status[3] = 0, status[4] = raw[3], status[5] = raw[4];
  return true;
}

bool IntelDisplaySklLinkTrainer::disable_sink_pattern(uint8_t hop) {
  const uint32_t address = hop == 0 ? dpcd::kTrainingPatternSet : hop_reg(dpcd::kLttprTrainingPatternSet, hop);
  return write_byte(aux_, address, dpcd::kTrainingPatternDisable);
}

bool IntelDisplaySklLinkTrainer::configure_link(const DpSinkCaps& sink, const DpLinkConfig& c) {
  const bool uhbr = c.uhbr();
  // Rate and lanes (enhanced framing is an 8b/10b feature).
  const uint8_t bw = c.rate_index != 0xFF ? 0 : dp_link_bw_code(c.port_clock);
  const uint8_t link[2] = {bw, uint8_t(c.lanes | (c.enhanced_framing && sink.enhanced_framing && !uhbr ? dpcd::kLaneCountEnhancedFraming : 0u))};
  if (!write_bytes(aux_, dpcd::kLinkBwSet, link, 2)) [[unlikely]] return false;
  if (c.rate_index != 0xFF && !write_byte(aux_, dpcd::kLinkRateSet, c.rate_index)) [[unlikely]] return false;
  // DOWNSPREAD_CTRL and MAIN_LINK_CHANNEL_CODING_SET together.
  const uint8_t spread = uint8_t((c.downspread && sink.downspread ? dpcd::kSpreadAmp05 : 0u) | (c.msa_timing_ignore ? 0x80u : 0u));
  const uint8_t coding[2] = {spread, uhbr ? dpcd::kSetAnsi128b132b : dpcd::kSetAnsi8b10b};
  return write_bytes(aux_, dpcd::kDownspreadCtrl, coding, 2);
}

DpTrainResult IntelDisplaySklLinkTrainer::train_hop_8b10b(const DpSinkCaps& sink, const DpLinkConfig& c, uint8_t hop, DpTrainOutcome* out) {
  uint8_t train_set[4] = {};
  const uint8_t lanes = c.lanes;
  if (hop != 0) {
    uint8_t interval = 0;
    if (!read_bytes(aux_, hop_reg(dpcd::kLttprAuxRdInterval, hop), &interval, 1)) [[unlikely]] return DpTrainResult::AuxError;
    hop_interval_[hop] = interval & 0x7Fu;
  }
  // Clock recovery with TPS1, scrambling off.
  if (!source_.set_source_pattern(DpPattern::Tps1) || !source_.set_source_levels(train_set, lanes, false)) [[unlikely]]
    return DpTrainResult::SourceError;
  if (!write_pattern(hop, uint8_t(dpcd::kTps1 | dpcd::kScramblingDisable), train_set, lanes, true)) [[unlikely]] return DpTrainResult::AuxError;
  uint8_t status[6] = {};
  uint32_t same_voltage = 1;
  bool recovered = false;
  for (uint32_t tries = 0; tries < kMaxCrTries; ++tries) {
    time_.delay_us(cr_delay_us(sink, hop));
    ++out->cr_loops;
    if (!read_status(hop, status)) [[unlikely]] return DpTrainResult::AuxError;
    if (cr_ok(status, lanes)) {
      recovered = true;
      break;
    }
    bool all_max = true;
    for (uint32_t lane = 0; lane < lanes; ++lane) all_max &= (train_set[lane] & dpcd::kMaxSwingReached) != 0;
    if (all_max) [[unlikely]] break;
    // Five tries at the same voltage swing end clock recovery.
    const uint8_t before = train_set[0] & 3u;
    next_train_set(status, c, train_set);
    same_voltage = (train_set[0] & 3u) == before ? same_voltage + 1u : 1u;
    if (same_voltage == kMaxSameVoltage) [[unlikely]] break;
    if (!source_.set_source_levels(train_set, lanes, false)) [[unlikely]] return DpTrainResult::SourceError;
    if (!write_levels(hop, train_set, lanes)) [[unlikely]] return DpTrainResult::AuxError;
  }
  for (uint32_t i = 0; i < 4; ++i) out->train_set[i] = train_set[i];
  if (!recovered) [[unlikely]] return DpTrainResult::ClockRecovery;
  // Channel equalisation with the best pattern both ends have (repeaters support TPS3 and TPS4).
  const bool sink_tps4 = hop != 0 || sink.tps4, sink_tps3 = hop != 0 || sink.tps3;
  DpPattern pattern = DpPattern::Tps2;
  uint8_t dpcd_pattern = uint8_t(dpcd::kTps2 | dpcd::kScramblingDisable);
  if (c.source_tps4 && sink_tps4) {
    pattern = DpPattern::Tps4, dpcd_pattern = dpcd::kTps4;   // TPS4 is scrambled
  } else if (c.source_tps3 && sink_tps3) {
    pattern = DpPattern::Tps3, dpcd_pattern = uint8_t(dpcd::kTps3 | dpcd::kScramblingDisable);
  }
  if (!source_.set_source_pattern(pattern) || !source_.set_source_levels(train_set, lanes, false)) [[unlikely]]
    return DpTrainResult::SourceError;
  if (!write_pattern(hop, dpcd_pattern, train_set, lanes, true)) [[unlikely]] return DpTrainResult::AuxError;
  for (uint32_t tries = 0; tries < kMaxEqTries; ++tries) {
    time_.delay_us(eq_delay_us(sink, hop));
    ++out->eq_loops;
    if (!read_status(hop, status)) [[unlikely]] return DpTrainResult::AuxError;
    if (!cr_ok(status, lanes)) [[unlikely]] break;   // clock recovery lost
    if (eq_ok(status, lanes)) {
      for (uint32_t i = 0; i < 4; ++i) out->train_set[i] = train_set[i];
      return DpTrainResult::Trained;
    }
    next_train_set(status, c, train_set);
    if (!source_.set_source_levels(train_set, lanes, false)) [[unlikely]] return DpTrainResult::SourceError;
    if (!write_levels(hop, train_set, lanes)) [[unlikely]] return DpTrainResult::AuxError;
  }
  for (uint32_t i = 0; i < 4; ++i) out->train_set[i] = train_set[i];
  return DpTrainResult::ChannelEq;
}

DpTrainResult IntelDisplaySklLinkTrainer::train_128b132b(const DpSinkCaps& sink, const DpLinkConfig& c, DpTrainOutcome* out) {
  const uint8_t lanes = c.lanes;
  uint8_t status[6] = {}, train_set[4] = {};
  // The sink's interval: (value + 1) x unit, the unit 1 ms with bit 7 set, else 2 ms; 0 is 400 µs.
  const uint8_t v = sink.aux_rd_interval_128 & 0x7Fu;
  const uint64_t unit_us = (sink.aux_rd_interval_128 & 0x80u) ? 1000u : 2000u;
  const uint64_t delay = v == 0 ? kDefaultEqDelayUs : uint64_t(v + 1u) * unit_us;
  // TPS1 with zero presets, then the presets the sink asks for.
  if (!source_.set_source_pattern(DpPattern::Tps1) || !source_.set_source_levels(train_set, lanes, true)) [[unlikely]]
    return DpTrainResult::SourceError;
  if (!write_pattern(0, dpcd::kTps1, train_set, lanes, true)) [[unlikely]] return DpTrainResult::AuxError;
  if (!read_status(0, status)) [[unlikely]] return DpTrainResult::AuxError;
  next_train_set(status, c, train_set);
  if (!source_.set_source_levels(train_set, lanes, true) || !write_levels(0, train_set, lanes)) [[unlikely]] return DpTrainResult::SourceError;
  // EQ with TPS2.
  if (!source_.set_source_pattern(DpPattern::Tps2)) [[unlikely]] return DpTrainResult::SourceError;
  if (!write_pattern(0, dpcd::kTps2, train_set, lanes, true)) [[unlikely]] return DpTrainResult::AuxError;
  const uint64_t eq_start = time_.now_us();
  bool lanes_done = false;
  for (uint32_t tries = 0; tries < k128EqMaxTries; ++tries) {
    time_.delay_us(delay);
    ++out->eq_loops;
    if (!read_status(0, status)) [[unlikely]] return DpTrainResult::AuxError;
    if (status[2] & dpcd::k128LtFailed) [[unlikely]] return DpTrainResult::LtFailed128;
    if (lanes_have(status, lanes, dpcd::kLaneEqDone)) {
      lanes_done = true;
      break;
    }
    if (time_.now_us() - eq_start > k128EqTimeoutUs) [[unlikely]] return DpTrainResult::EqTimeout128;
    next_train_set(status, c, train_set);
    if (!source_.set_source_levels(train_set, lanes, true)) [[unlikely]] return DpTrainResult::SourceError;
    if (!write_levels(0, train_set, lanes)) [[unlikely]] return DpTrainResult::AuxError;
  }
  for (uint32_t i = 0; i < 4; ++i) out->train_set[i] = train_set[i];
  if (!lanes_done) [[unlikely]] return DpTrainResult::EqTimeout128;
  for (;;) {
    if (time_.now_us() - eq_start > k128EqTimeoutUs) [[unlikely]] return DpTrainResult::EqTimeout128;
    time_.delay_us(k128PollUs);
    if (!read_status(0, status)) [[unlikely]] return DpTrainResult::AuxError;
    if (status[2] & dpcd::k128LtFailed) [[unlikely]] return DpTrainResult::LtFailed128;
    if (status[2] & dpcd::k128EqInterlaneAlignDone) break;
  }
  // CDS: only the sink's pattern changes; the source keeps sending TPS2.
  if (!write_byte(aux_, dpcd::kTrainingPatternSet, dpcd::kTps2Cds)) [[unlikely]] return DpTrainResult::AuxError;
  const uint64_t cds_timeout = k128CdsTimeoutPerHopUs * (uint64_t(c.lttpr_count) + 1u);
  const uint64_t cds_start = time_.now_us();
  for (;;) {
    const bool timed_out = time_.now_us() - cds_start > cds_timeout;
    time_.delay_us(k128PollUs);
    if (!read_status(0, status)) [[unlikely]] return DpTrainResult::AuxError;
    const bool done = (status[2] & dpcd::k128EqInterlaneAlignDone) && (status[2] & dpcd::k128CdsInterlaneAlignDone) &&
                      lanes_have(status, lanes, dpcd::kLaneSymbolLocked);
    if (done) return DpTrainResult::Trained;
    if (status[2] & dpcd::k128LtFailed) [[unlikely]] return DpTrainResult::LtFailed128;
    if (timed_out) [[unlikely]] return DpTrainResult::CdsTimeout128;
  }
}

DpTrainOutcome IntelDisplaySklLinkTrainer::train(const DpSinkCaps& sink, const DpLinkConfig& config) {
  DpTrainOutcome out;
  DpLinkConfig c = config;
  if (c.lanes == 0 || c.lanes == 3 || c.lanes > 4) [[unlikely]] {
    out.result = DpTrainResult::SourceError;
    return out;
  }
  c.lttpr_count = c.lttpr_count > 8 ? 8 : c.lttpr_count;
  if (!configure_link(sink, c)) [[unlikely]] {
    out.result = DpTrainResult::AuxError;
    return out;
  }
  if (c.uhbr()) {
    // The sink must not be busy with an intra-hop AUX reply before training starts.
    uint8_t sink_status = 0;
    const bool clear = driver::IRegisterSpace::poll(time_, kIntraHopTimeoutUs, 1000, [&] {
      return read_bytes(aux_, dpcd::kSinkStatus, &sink_status, 1) && (sink_status & dpcd::kIntraHopAuxReply) == 0;
    });
    if (!clear) [[unlikely]] {
      out.result = DpTrainResult::IntraHop;
      return out;
    }
    out.result = train_128b132b(sink, c, &out);
    if (!out.trained()) (void)disable_sink_pattern(0);
    return out;
  }
  // Each repeater from the one next to the source, its pattern off once it is trained, then the sink.
  for (uint8_t hop = c.lttpr_count; hop >= 1; --hop) {
    const DpTrainResult r = train_hop_8b10b(sink, c, hop, &out);
    const bool off = disable_sink_pattern(hop);
    if (r != DpTrainResult::Trained) [[unlikely]] {
      out.result = r == DpTrainResult::AuxError || r == DpTrainResult::SourceError ? r : DpTrainResult::Lttpr;
      out.failed_hop = hop;
      return out;
    }
    if (!off) [[unlikely]] {
      out.result = DpTrainResult::AuxError;
      out.failed_hop = hop;
      return out;
    }
  }
  out.result = train_hop_8b10b(sink, c, 0, &out);
  if (!out.trained()) [[unlikely]] {
    (void)disable_sink_pattern(0);
    return out;
  }
  // Idle pattern and its five symbols sent before the stream.
  if (!source_.set_source_pattern(DpPattern::Idle)) [[unlikely]] {
    out.result = DpTrainResult::SourceError;
    return out;
  }
  if (!source_.wait_idle_done()) [[unlikely]] out.result = DpTrainResult::IdleTimeout;
  return out;
}

DpTrainResult IntelDisplaySklLinkTrainer::finish(bool uhbr) {
  if (!disable_sink_pattern(0)) [[unlikely]] return DpTrainResult::AuxError;
  if (!source_.set_source_pattern(DpPattern::Normal)) [[unlikely]] return DpTrainResult::SourceError;
  if (!uhbr) return DpTrainResult::Trained;
  uint8_t sink_status = 0;
  const bool clear = driver::IRegisterSpace::poll(time_, kIntraHopTimeoutUs, 1000, [&] {
    return read_bytes(aux_, dpcd::kSinkStatus, &sink_status, 1) && (sink_status & dpcd::kIntraHopAuxReply) == 0;
  });
  return clear ? DpTrainResult::Trained : DpTrainResult::IntraHop;
}

}  // namespace hardware::intel_display_skl

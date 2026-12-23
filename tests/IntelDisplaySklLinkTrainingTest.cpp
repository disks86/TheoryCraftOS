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

// DisplayPort link training (12.5.4) against a sink model: the receiver capabilities (extended field, 128b/132b, eDP rate table,
// truncated and corrupt fields), LTTPR detection and mode, 8b/10b clock recovery and equalisation per hop with TPS2/3/4 choice,
// per-lane and single levels, 128b/132b EQ and CDS, and the failures (AUX errors, five identical voltages, maximum swing, EQ tries,
// a repeater that never locks, LT failed, EQ/CDS time-outs, intra-hop busy, idle-done time-out), plus the rate/lane fallback.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLinkTraining.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDpSink;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

// The source side: records patterns and levels.
struct Source final : IDpLinkSource {
  std::vector<DpPattern> patterns;
  std::vector<std::vector<uint8_t>> levels;
  bool refuse_levels = false, idle_ok = true;
  bool set_source_pattern(DpPattern p) override {
    patterns.push_back(p);
    return true;
  }
  bool set_source_levels(const uint8_t (&t)[4], uint8_t lanes, bool) override {
    if (refuse_levels) return false;
    levels.push_back({t[0], t[1], t[2], t[3], lanes});
    return true;
  }
  bool wait_idle_done() override { return idle_ok; }
};

DpLinkConfig config(uint32_t clock, uint8_t lanes) {
  DpLinkConfig c;
  c.port_clock = clock;
  c.lanes = lanes;
  return c;
}

void test_caps() {
  FakeIntelDisplaySklDpSink sink;
  sink.dp14(4, 0x1E);
  sink.dpcd[0x021] = 1;
  DpSinkCaps caps;
  CHECK(read_sink_caps(sink, false, &caps));
  CHECK(caps.rev == 0x14 && caps.max_lanes == 4 && caps.enhanced_framing && caps.tps3 && caps.tps4 && caps.downspread && caps.mst);
  CHECK(caps.max_port_clock() == 810000 && !caps.coding_128b132b);
  // Extended field with 128b/132b: UHBR20 is the maximum; the interval stays the one of 0x00E.
  sink.uhbr(dpcd::kUhbr10 | dpcd::kUhbr20, 0x81);
  CHECK(read_sink_caps(sink, false, &caps) && caps.rev == 0x20 && caps.coding_128b132b && caps.max_port_clock() == 2000000);
  CHECK(caps.aux_rd_interval_128 == 0x81 && caps.aux_rd_interval == 0);
  // eDP rate table: 8100 x 200 kHz = 1.62 Gb/s -> 162000, 27000 -> 540000.
  FakeIntelDisplaySklDpSink edp;
  edp.dp14(2, 0x14);
  const uint16_t rates[3] = {8100, 10800, 27000};
  for (uint32_t i = 0; i < 3; ++i) edp.dpcd[0x10 + 2 * i] = uint8_t(rates[i]), edp.dpcd[0x11 + 2 * i] = uint8_t(rates[i] >> 8);
  CHECK(read_sink_caps(edp, true, &caps) && caps.edp_rate_count == 3 && caps.edp_rates[0] == 162000 && caps.edp_rates[1] == 216000 &&
        caps.edp_rates[2] == 540000 && caps.max_port_clock() == 540000);
  // Truncated and corrupt fields.
  const uint8_t short_field[8] = {0x14, 0x14, 0x84};
  CHECK(!parse_sink_caps(ConstByteView(short_field, 8), &caps));
  uint8_t bad[16] = {0x14, 0x14, 0x83};   // three lanes
  CHECK(!parse_sink_caps(ConstByteView(bad, 16), &caps));
  bad[2] = 0x84, bad[0] = 0x00;            // no revision
  CHECK(!parse_sink_caps(ConstByteView(bad, 16), &caps));
  bad[0] = 0x12, bad[1] = 0;               // no rate
  CHECK(!parse_sink_caps(ConstByteView(bad, 16), &caps));
  bad[1] = 0x0A;
  CHECK(parse_sink_caps(ConstByteView(bad, 16), &caps) && caps.max_lanes == 4 && caps.max_port_clock() == 270000);
  // Every single bit flip of a good field parses or is refused, never anything else.
  for (uint32_t bit = 0; bit < 128; ++bit) {
    uint8_t f[16] = {0x14, 0x1E, 0xC4, 0x81, 0, 0, 0x01};
    f[bit / 8] ^= uint8_t(1u << (bit % 8));
    DpSinkCaps c;
    if (parse_sink_caps(ConstByteView(f, 16), &c)) CHECK(c.max_lanes == 1 || c.max_lanes == 2 || c.max_lanes == 4);
  }
  // An AUX failure in the middle.
  sink.fail_read = 0x2205;
  CHECK(!read_sink_caps(sink, false, &caps));
}

void test_lttpr() {
  CHECK(lttpr_count_from(0x80) == 1 && lttpr_count_from(0x01) == 8 && lttpr_count_from(0x03) == 0 && lttpr_count_from(0) == 0);
  FakeIntelDisplaySklDpSink sink;
  sink.dp14();
  LttprCaps caps;
  CHECK(init_lttprs(sink, true, &caps) && caps.count == 0 && sink.writes_to(dpcd::kPhyRepeaterMode).empty());
  sink.lttprs(2);
  CHECK(init_lttprs(sink, true, &caps) && caps.count == 2 && caps.non_transparent && caps.max_lanes == 4);
  CHECK(sink.writes_to(dpcd::kPhyRepeaterMode) == (std::vector<uint8_t>{0x55, 0xAA}));
  // Transparent requested: one write, count 0.
  sink.log.clear();
  CHECK(init_lttprs(sink, false, &caps) && caps.count == 0 && sink.writes_to(dpcd::kPhyRepeaterMode) == std::vector<uint8_t>{0x55});
  // A capability read failure counts as "no repeaters".
  sink.fail_read = dpcd::kLttprCaps;
  CHECK(init_lttprs(sink, true, &caps) && caps.count == 0);
}

void test_8b10b() {
  FakeIntelDisplaySklDpSink sink;
  sink.dp14();
  for (uint32_t l = 0; l < 4; ++l) sink.hops[0].want_swing[l] = uint8_t(l == 2 ? 2 : 1), sink.hops[0].want_pre[l] = 1;
  DpSinkCaps caps;
  CHECK(read_sink_caps(sink, false, &caps));
  FakeDriverTime time;
  Source source;
  IntelDisplaySklLinkTrainer trainer(sink, source, time);
  DpTrainOutcome out = trainer.train(caps, config(540000, 4));
  CHECK(out.trained() && out.cr_loops == 2 && out.eq_loops == 1);
  // Link config: HBR2 code 0x14, 4 lanes with enhanced framing, downspread off, 8b/10b.
  CHECK(sink.writes_to(dpcd::kLinkBwSet) == std::vector<uint8_t>{0x14} && sink.writes_to(dpcd::kLaneCountSet) == std::vector<uint8_t>{0x84});
  CHECK(sink.writes_to(dpcd::kMainLinkChannelCodingSet) == std::vector<uint8_t>{0x01});
  // TPS1 with scrambling off, then TPS4 (both ends support it), scrambled.
  CHECK(sink.writes_to(dpcd::kTrainingPatternSet) == (std::vector<uint8_t>{0x21, 0x07}));
  CHECK((source.patterns == std::vector<DpPattern>{DpPattern::Tps1, DpPattern::Tps4, DpPattern::Idle}));
  // Per-lane levels: lane 2 swing 2, the others 1, pre-emphasis 1 each.
  CHECK(out.train_set[0] == (1 | 1 << 3) && out.train_set[2] == (2 | 1 << 3 | dpcd::kMaxPreEmphasisReached) && out.train_set[3] == (1 | 1 << 3));
  // The sink keeps its pattern until finish(); finish switches it off and the source to normal.
  CHECK(trainer.finish(false) == DpTrainResult::Trained && sink.dpcd[dpcd::kTrainingPatternSet] == 0 && source.patterns.back() == DpPattern::Normal);
  // DP 1.4: CR waits 100 µs, EQ 400 µs (interval 0).
  CHECK(time.total_delay_us() == 2 * 100 + 400);

  // One level for all lanes (a Skylake DDI): every lane gets the maximum, capped by max_swing 2 with the "maximum reached" flags.
  FakeIntelDisplaySklDpSink s2;
  s2.dp14();
  s2.dpcd[0x003] = 0x01;   // no TPS4
  s2.dpcd[0x002] = 0x84;   // no TPS3
  for (uint32_t l = 0; l < 4; ++l) s2.hops[0].want_swing[l] = uint8_t(l == 1 ? 2 : 0), s2.hops[0].want_pre[l] = uint8_t(l == 3 ? 1 : 0);
  CHECK(read_sink_caps(s2, false, &caps));
  Source src2;
  IntelDisplaySklLinkTrainer t2(s2, src2, time);
  DpLinkConfig c2 = config(270000, 4);
  c2.per_lane_levels = false, c2.max_swing = 2;
  out = t2.train(caps, c2);
  CHECK(out.trained());
  CHECK(s2.writes_to(dpcd::kTrainingPatternSet) == (std::vector<uint8_t>{0x21, 0x22}));   // TPS2, scrambling off
  CHECK(out.train_set[0] == (2 | 1 << 3 | dpcd::kMaxSwingReached | dpcd::kMaxPreEmphasisReached) && out.train_set[0] == out.train_set[3]);
  // TPS3 when the sink has it and the source has no TPS4.
  s2.dpcd[0x002] = 0xC4;
  CHECK(read_sink_caps(s2, false, &caps));
  c2.source_tps4 = false;
  s2.log.clear();
  CHECK(t2.train(caps, c2).trained() && s2.writes_to(dpcd::kTrainingPatternSet).back() == 0x23);
  // eDP rate index: LINK_BW_SET 0 and LINK_RATE_SET.
  s2.log.clear();
  c2.rate_index = 2;
  CHECK(t2.train(caps, c2).trained() && s2.writes_to(dpcd::kLinkBwSet) == std::vector<uint8_t>{0} &&
        s2.writes_to(dpcd::kLinkRateSet) == std::vector<uint8_t>{2});
}

void test_8b10b_failures() {
  FakeDriverTime time;
  DpSinkCaps caps;
  // Clock recovery never: five identical requests end it.
  {
    FakeIntelDisplaySklDpSink sink;
    sink.dp14();
    sink.hops[0].never_cr = true;
    CHECK(read_sink_caps(sink, false, &caps));
    Source source;
    IntelDisplaySklLinkTrainer trainer(sink, source, time);
    const DpTrainOutcome out = trainer.train(caps, config(270000, 4));
    CHECK(out.result == DpTrainResult::ClockRecovery && out.cr_loops == 4 && sink.dpcd[dpcd::kTrainingPatternSet] == 0);
  }
  // A sink asking for more swing every time stops at the maximum.
  {
    FakeIntelDisplaySklDpSink sink;
    sink.dp14();
    for (auto& w : sink.hops[0].want_swing) w = 3;
    sink.hops[0].never_cr = true;
    CHECK(read_sink_caps(sink, false, &caps));
    Source source;
    IntelDisplaySklLinkTrainer trainer(sink, source, time);
    DpLinkConfig c = config(270000, 2);
    c.max_swing = 2;
    const DpTrainOutcome out = trainer.train(caps, c);
    CHECK(out.result == DpTrainResult::ClockRecovery && out.cr_loops == 2);
  }
  // EQ never: five tries.
  {
    FakeIntelDisplaySklDpSink sink;
    sink.dp14();
    sink.hops[0].never_eq = true;
    CHECK(read_sink_caps(sink, false, &caps));
    Source source;
    IntelDisplaySklLinkTrainer trainer(sink, source, time);
    const DpTrainOutcome out = trainer.train(caps, config(810000, 1));
    CHECK(out.result == DpTrainResult::ChannelEq && out.eq_loops == 5);
  }
  // AUX errors and a refusing source.
  {
    FakeIntelDisplaySklDpSink sink;
    sink.dp14();
    CHECK(read_sink_caps(sink, false, &caps));
    Source source;
    IntelDisplaySklLinkTrainer trainer(sink, source, time);
    sink.fail_write = dpcd::kLinkBwSet;
    CHECK(trainer.train(caps, config(270000, 4)).result == DpTrainResult::AuxError);
    sink.fail_write = 0xFFFFFFFF, sink.fail_read = dpcd::kLane01Status;
    CHECK(trainer.train(caps, config(270000, 4)).result == DpTrainResult::AuxError);
    sink.fail_read = 0xFFFFFFFF;
    source.refuse_levels = true;
    CHECK(trainer.train(caps, config(270000, 4)).result == DpTrainResult::SourceError);
    source.refuse_levels = false, source.idle_ok = false;
    CHECK(trainer.train(caps, config(270000, 4)).result == DpTrainResult::IdleTimeout);
    CHECK(trainer.train(caps, config(270000, 3)).result == DpTrainResult::SourceError);
  }
  // Before DP 1.4 the CR wait follows the interval field (4 ms units).
  {
    FakeIntelDisplaySklDpSink sink;
    sink.dp14();
    sink.dpcd[0] = 0x12, sink.dpcd[0x00E] = 2;
    CHECK(read_sink_caps(sink, false, &caps));
    Source source;
    FakeDriverTime t;
    IntelDisplaySklLinkTrainer trainer(sink, source, t);
    CHECK(trainer.train(caps, config(270000, 4)).trained() && t.total_delay_us() == 8000 + 8000);
  }
}

void test_lttpr_training() {
  FakeIntelDisplaySklDpSink sink;
  sink.dp14();
  sink.lttprs(2);
  sink.dpcd[0xF0020] = 0;            // LTTPR(1) interval 0 -> 400 µs
  sink.dpcd[0xF0020 + 0x50] = 1;     // LTTPR(2): 4 ms
  for (uint32_t h = 0; h < 3; ++h)
    for (uint32_t l = 0; l < 4; ++l) sink.hops[h].want_swing[l] = uint8_t(h), sink.hops[h].want_pre[l] = 0;
  DpSinkCaps caps;
  LttprCaps lttpr;
  CHECK(read_sink_caps(sink, false, &caps) && init_lttprs(sink, true, &lttpr) && lttpr.count == 2);
  FakeDriverTime time;
  Source source;
  IntelDisplaySklLinkTrainer trainer(sink, source, time);
  DpLinkConfig c = config(810000, 4);
  c.lttpr_count = lttpr.count;
  DpTrainOutcome out = trainer.train(caps, c);
  CHECK(out.trained());
  // LTTPR(2) first, then LTTPR(1), then the DPRX; each repeater's pattern off after its hop.
  const uint32_t p2 = 0xF0010 + 0x50, p1 = 0xF0010;
  size_t i2 = 0, i1 = 0, i0 = 0;
  for (size_t i = 0; i < sink.log.size(); ++i) {
    if (sink.log[i].address == p2 && i2 == 0) i2 = i + 1;
    if (sink.log[i].address == p1 && i1 == 0) i1 = i + 1;
    if (sink.log[i].address == dpcd::kTrainingPatternSet && i0 == 0) i0 = i + 1;
  }
  CHECK(i2 != 0 && i1 > i2 && i0 > i1);
  CHECK(sink.writes_to(p2).back() == 0 && sink.writes_to(p1).back() == 0);
  CHECK(sink.writes_to(p2).front() == 0x21 && sink.writes_to(p2)[1] == 0x07);   // repeaters take TPS4
  // A repeater that never locks: the hop number comes back.
  sink.hops[1].never_eq = true;
  sink.log.clear();
  out = trainer.train(caps, c);
  CHECK(out.result == DpTrainResult::Lttpr && out.failed_hop == 1 && sink.writes_to(p1).back() == 0);
  sink.hops[1].never_eq = false;
  sink.fail_read = 0xF0020 + 0x50;
  CHECK(trainer.train(caps, c).result == DpTrainResult::AuxError);
}

void test_128b132b() {
  FakeIntelDisplaySklDpSink sink;
  sink.dp14();
  sink.uhbr(dpcd::kUhbr10 | dpcd::kUhbr135, 0x00);
  for (uint32_t l = 0; l < 4; ++l) sink.hops[0].want_swing[l] = uint8_t(l + 3);   // FFE presets 3..6
  DpSinkCaps caps;
  CHECK(read_sink_caps(sink, false, &caps) && caps.coding_128b132b);
  FakeDriverTime time;
  Source source;
  IntelDisplaySklLinkTrainer trainer(sink, source, time);
  DpTrainOutcome out = trainer.train(caps, config(1000000, 4));
  CHECK(out.trained());
  CHECK(sink.writes_to(dpcd::kLinkBwSet) == std::vector<uint8_t>{dpcd::kLinkBw10} && sink.writes_to(dpcd::kLaneCountSet) == std::vector<uint8_t>{4});
  CHECK(sink.writes_to(dpcd::kMainLinkChannelCodingSet) == std::vector<uint8_t>{0x02});
  CHECK((sink.writes_to(dpcd::kTrainingPatternSet) == std::vector<uint8_t>{1, 2, 3}));
  CHECK(out.train_set[0] == 3 && out.train_set[3] == 6);
  CHECK((source.patterns == std::vector<DpPattern>{DpPattern::Tps1, DpPattern::Tps2}));
  CHECK(trainer.finish(true) == DpTrainResult::Trained);
  // LT failed, EQ that never comes, CDS that never comes.
  sink.lt_failed = true;
  CHECK(trainer.train(caps, config(1000000, 4)).result == DpTrainResult::LtFailed128 && sink.dpcd[dpcd::kTrainingPatternSet] == 0);
  sink.lt_failed = false;
  sink.hops[0].never_eq = true;
  CHECK(trainer.train(caps, config(1000000, 4)).result == DpTrainResult::EqTimeout128);
  sink.hops[0].never_eq = false;
  sink.cds_after = 1000;
  CHECK(trainer.train(caps, config(1350000, 2)).result == DpTrainResult::CdsTimeout128);
  sink.cds_after = 2;
  // A sink busy with an intra-hop reply.
  sink.intra_hop_busy = true;
  CHECK(trainer.train(caps, config(1000000, 4)).result == DpTrainResult::IntraHop);
  CHECK(trainer.finish(true) == DpTrainResult::IntraHop);
}

void test_rates() {
  CHECK(dp_link_bw_code(162000) == 0x06 && dp_link_bw_code(270000) == 0x0A && dp_link_bw_code(540000) == 0x14 && dp_link_bw_code(810000) == 0x1E);
  CHECK(dp_link_bw_code(1000000) == 1 && dp_link_bw_code(1350000) == 4 && dp_link_bw_code(2000000) == 2 && dp_link_bw_code(216000) == 0x08);
  CHECK(dp_link_bw_code(123456) == 0 && dp_link_bw_code(1080000) == 0);
  const uint32_t rates[4] = {162000, 270000, 540000, 810000};
  uint32_t clock = 810000;
  uint8_t lanes = 4;
  CHECK(dp_link_fallback(ArrayView<const uint32_t>(rates, 4), &clock, &lanes) && clock == 540000 && lanes == 4);
  clock = 162000;
  CHECK(dp_link_fallback(ArrayView<const uint32_t>(rates, 4), &clock, &lanes) && clock == 810000 && lanes == 2);
  clock = 162000, lanes = 1;
  CHECK(!dp_link_fallback(ArrayView<const uint32_t>(rates, 4), &clock, &lanes));
  clock = 300000;
  CHECK(!dp_link_fallback(ArrayView<const uint32_t>(rates, 4), &clock, &lanes));
  CHECK(dp_train_result_name(DpTrainResult::Lttpr)[0] != '?');
}

}  // namespace

int main() {
  test_caps();
  test_lttpr();
  test_8b10b();
  test_8b10b_failures();
  test_lttpr_training();
  test_128b132b();
  test_rates();
  if (g_failed != 0) {
    printf("IntelDisplaySklLinkTrainingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklLinkTrainingTest: all passed\n");
  return 0;
}

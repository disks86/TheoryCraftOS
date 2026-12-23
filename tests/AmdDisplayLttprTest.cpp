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

// LTTPRs and 8b/10b training through them (DisplayCore.md 12.12, 12.14, section 16): the capability field (count encoding, truncation,
// bit flips), the mode writes, the AUX timeout, the link limit, the repeater EQ interval table; the trainer against a modelled chain of
// repeaters and a sink (each hop answers through its own DPCD block): the link configuration, the 5-byte first burst, the CR interval
// rules, the EQ pattern choice, hop order and the source drive following only the first hop, the CR stops (maximum swing, five equal
// requests, lanes that achieved CR), the EQ failures, the post-training adjust, AUX and source failures and the argument checks.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeAmdDisplayDpSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLttpr.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeDpSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using S = AmdDisplayStatus;
using Res = AmdDisplayDpTrainingResult;
using Setting = AmdDisplayDpLinkSetting;

// --- The capability field ----------------------------------------------------------------------------------------------------------

void test_count() {
  uint32_t n = 99;
  CHECK(amd_display_lttpr_decode_count(0, &n) && n == 0);
  const uint8_t raws[8] = {0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01};
  for (uint32_t i = 0; i < 8; ++i) CHECK(amd_display_lttpr_decode_count(raws[i], &n) && n == i + 1);
  CHECK(!amd_display_lttpr_decode_count(0x81, &n) && !amd_display_lttpr_decode_count(0xFF, &n) && !amd_display_lttpr_decode_count(0x06, &n));
}

void test_parse() {
  const uint8_t field[8] = {0x20, 0x1E, 0x40, 0x55, 0x04, 0x01, 0x01, 0x07};
  AmdDisplayLttprCaps caps;
  CHECK(amd_display_lttpr_parse(ConstByteView(field, 8), &caps));
  CHECK(caps.present && caps.count == 2 && caps.revision == 0x20 && caps.max_link_rate_code == 0x1E && caps.mode == 0x55 && caps.max_lanes == 4);
  CHECK(caps.extended_wake == 1 && caps.coding_128b132b && caps.uhbr_rates == 0x07);
  // Truncation: every shorter length is refused, with nothing present.
  for (uint32_t len = 0; len < 8; ++len) CHECK(!amd_display_lttpr_parse(ConstByteView(field, len), &caps) && !caps.present && caps.count == 0);
  // Bit flips: each single-bit change parses; the count byte, a zero revision and the lane count decide presence.
  for (uint32_t byte = 0; byte < 8; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      uint8_t flipped[8];
      memcpy(flipped, field, 8);
      flipped[byte] ^= uint8_t(1u << bit);
      CHECK(amd_display_lttpr_parse(ConstByteView(flipped, 8), &caps));
      uint32_t count = 0;
      const bool count_ok = amd_display_lttpr_decode_count(flipped[2], &count);
      const uint8_t lanes = flipped[4] & 0x1F;
      const bool expect = count_ok && count > 0 && flipped[0] != 0 && (lanes == 1 || lanes == 2 || lanes == 4);
      CHECK(caps.present == expect && (caps.present ? caps.count == count : caps.count == 0));
      CHECK(caps.count <= kLttprMaxRepeaters);
    }
  }
  // No repeater: a zero field.
  const uint8_t none[8] = {};
  CHECK(amd_display_lttpr_parse(ConstByteView(none, 8), &caps) && !caps.present);
}

void test_read_and_mode() {
  FakeDpSink sink;
  const uint8_t field[8] = {0x14, 0x14, 0x80, 0x55, 0x02, 0x00, 0x00, 0x00};
  for (uint32_t i = 0; i < 8; ++i) sink.set(kLttprCapsAddress + i, field[i]);
  AmdDisplayLttprCaps caps;
  CHECK(amd_display_lttpr_read_caps(sink, &caps) == S::Ok && caps.present && caps.count == 1 && caps.max_lanes == 2);
  CHECK(amd_display_lttpr_aux_timeout_us(caps) == 3200);
  sink.set_failing(true);
  CHECK(amd_display_lttpr_read_caps(sink, &caps) == S::Failed && !caps.present);
  CHECK(amd_display_lttpr_aux_timeout_us(caps) == 552);
  sink.set_failing(false);
  CHECK(amd_display_lttpr_read_caps(sink, &caps) == S::Ok && caps.present);

  // Mode: transparent is one write, non-transparent goes through transparent first.
  CHECK(amd_display_lttpr_set_mode(sink, AmdDisplayLttprMode::Transparent) == S::Ok);
  CHECK(sink.writes_to(kLttprModeAddress) == std::vector<std::vector<uint8_t>>({{0x55}}));
  sink.clear_log();
  CHECK(amd_display_lttpr_set_mode(sink, AmdDisplayLttprMode::NonTransparent) == S::Ok);
  CHECK(sink.writes_to(kLttprModeAddress) == std::vector<std::vector<uint8_t>>({{0x55}, {0xAA}}));
  sink.clear_log();
  CHECK(amd_display_lttpr_set_mode(sink, AmdDisplayLttprMode(0x12)) == S::BadArgument && sink.writes().empty());
  sink.set_failing(true);
  CHECK(amd_display_lttpr_set_mode(sink, AmdDisplayLttprMode::NonTransparent) == S::Failed);
  sink.set_failing(false);

  // The mode choice.
  CHECK(amd_display_lttpr_choose_mode(caps, false, false) == AmdDisplayLttprMode::Transparent);
  CHECK(amd_display_lttpr_choose_mode(caps, true, false) == AmdDisplayLttprMode::NonTransparent);
  CHECK(amd_display_lttpr_choose_mode(caps, false, true) == AmdDisplayLttprMode::NonTransparent);
  AmdDisplayLttprCaps absent;
  CHECK(amd_display_lttpr_choose_mode(absent, true, true) == AmdDisplayLttprMode::Transparent);
}

void test_limit_and_tables() {
  AmdDisplayLttprCaps caps;
  const uint8_t field[8] = {0x20, 0x14, 0x80, 0x55, 0x02, 0x00, 0x01, 0x01};   // HBR2, 2 lanes, 128b/132b at UHBR10 only
  CHECK(amd_display_lttpr_parse(ConstByteView(field, 8), &caps) && caps.present);
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayHbr3, 4}) == Setting({kAmdDisplayHbr2, 2}));
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayHbr, 1}) == Setting({kAmdDisplayHbr, 1}));
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayUhbr20, 4}) == Setting({kAmdDisplayUhbr10, 2}));
  caps.uhbr_rates = 0x06;   // UHBR20 and UHBR13.5
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayUhbr20, 4}) == Setting({kAmdDisplayUhbr20, 2}));
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayUhbr13_5, 4}) == Setting({kAmdDisplayUhbr13_5, 2}));
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayUhbr10, 4}) == Setting({kAmdDisplayHbr2, 2}));   // no common UHBR rate
  caps.coding_128b132b = false;
  CHECK(amd_display_lttpr_limit(caps, {kAmdDisplayUhbr20, 4}) == Setting({kAmdDisplayHbr2, 2}));
  AmdDisplayLttprCaps absent;
  CHECK(amd_display_lttpr_limit(absent, {kAmdDisplayUhbr20, 4}) == Setting({kAmdDisplayUhbr20, 4}));

  const uint32_t expect[8] = {400, 4000, 8000, 12000, 16000, 32000, 64000, 400};
  for (uint32_t raw = 0; raw < 8; ++raw) {
    CHECK(amd_display_lttpr_eq_interval_us(uint8_t(raw)) == expect[raw]);
    CHECK(amd_display_lttpr_eq_interval_us(uint8_t(raw | 0x80)) == expect[raw]);   // bit 7 masked
  }
  CHECK(amd_display_lttpr_eq_interval_us(0x7F) == 400);
  CHECK(amd_display_lttpr_pattern_address(0) == 0x102 && amd_display_lttpr_pattern_address(1) == 0xF0010 && amd_display_lttpr_pattern_address(8) == 0xF0240);
  CHECK(amd_display_lttpr_status_address(0) == 0x202 && amd_display_lttpr_status_address(2) == 0xF0080);
  CHECK(amd_display_lttpr_interval_address(3) == 0xF00C0);

  // The requested drive: the highest of the lanes, with the maximum bits.
  const uint8_t adjust[2] = {0x81, 0x03};   // lane 0 swing 1, lane 1 swing 0 emphasis 2, lane 2 swing 3
  CHECK(amd_display_dp_requested_drive(adjust, 2) == (1 | (2 << 3)));
  CHECK(amd_display_dp_requested_drive(adjust, 4) == (3 | 0x04 | (2 << 3)));
  const uint8_t max[2] = {0xFF, 0xFF};
  CHECK(amd_display_dp_requested_drive(max, 4) == (3 | 0x04 | (3 << 3) | 0x20));
}

// --- The trainer against a modelled link ------------------------------------------------------------------------------------------

class FakeSource final : public IDpSource {
 public:
  bool start_training() override {
    ++starts;
    return !fail_start;
  }
  bool set_pattern(uint8_t pattern) override {
    patterns.push_back(pattern);
    return !fail_pattern;
  }
  bool complete_training() override {
    ++completes;
    return true;
  }
  bool set_drive(uint8_t lane_set) override {
    drives.push_back(lane_set);
    return true;
  }
  void delay_us(uint32_t) override {}

  uint32_t starts = 0, completes = 0;
  bool fail_start = false, fail_pattern = false;
  std::vector<uint8_t> patterns, drives;
};

// One hop's receiver: CR when the swing reaches `cr_swing` on the first `cr_lanes` lanes; EQ after `eq_reads` status reads under an EQ
// pattern; optional CR loss during EQ; asks for one more swing level each CR read (or the same one with `stubborn`).
struct HopModel {
  uint32_t cr_swing = 1;
  uint32_t cr_lanes = 4;
  uint32_t eq_reads = 2;
  uint32_t eq_cr_lanes = 4;     // lanes keeping CR during EQ
  bool stubborn = false;
  uint32_t eq_seen = 0;
  uint32_t cr_reads = 0;
};

class LinkModel {
 public:
  LinkModel(FakeDpSink& sink, uint32_t repeaters) : sink_(sink), hops_(repeaters + 1) {
    sink_.before_read = [this](uint32_t address, size_t) { refresh(address); };
  }
  HopModel& hop(uint32_t n) { return hops_[n]; }
  // The sink's POST_LT_ADJ_REQ: in progress for `polls` status reads, asking for `drive` from read `change_at` on (with `toggle`, a
  // different drive on every read).
  uint32_t post_polls = 0, post_change_at = 0;
  uint8_t post_drive_adjust = 0;
  bool post_toggle = false;
  bool post_forever = false;

 private:
  void refresh(uint32_t address) {
    for (uint32_t n = 0; n < hops_.size(); ++n) {
      if (address == amd_display_lttpr_status_address(n)) update(n);
    }
  }
  void update(uint32_t n) {
    HopModel& h = hops_[n];
    const uint32_t pattern_address = amd_display_lttpr_pattern_address(n);
    const uint8_t pattern = sink_.get(pattern_address) & 0x0F;
    const uint8_t swing = sink_.get(pattern_address + 1) & 0x3;
    uint8_t nibbles[4] = {};
    uint8_t adjust[4] = {};
    uint8_t align = 0;
    if (pattern == 1) {
      ++h.cr_reads;
      const bool cr = swing >= h.cr_swing;
      for (uint32_t lane = 0; lane < 4; ++lane) {
        nibbles[lane] = cr && lane < h.cr_lanes ? 0x1 : 0;
        adjust[lane] = h.stubborn ? swing : uint8_t(swing < 3 ? swing + 1 : 3);
      }
    } else if (pattern != 0) {
      ++h.eq_seen;
      const bool eq = h.eq_seen >= h.eq_reads;
      for (uint32_t lane = 0; lane < 4; ++lane) {
        nibbles[lane] = lane < h.eq_cr_lanes ? uint8_t(eq ? 0x7 : 0x1) : 0;
        adjust[lane] = swing;
      }
      align = eq ? 0x01 : 0;
    } else if (n == 0) {
      // Training off: the link as trained, with the post-training adjust.
      ++post_seen_;
      for (uint32_t lane = 0; lane < 4; ++lane) nibbles[lane] = 0x7;
      align = 0x01;
      if (post_forever || post_seen_ <= post_polls) align |= 0x02;
      uint8_t drive = swing;
      if (post_toggle) drive = uint8_t(post_seen_ % 2 ? 2 : 1);
      else if (post_seen_ >= post_change_at && post_change_at != 0) drive = post_drive_adjust;
      for (uint32_t lane = 0; lane < 4; ++lane) adjust[lane] = drive;
    }
    const uint32_t status = amd_display_lttpr_status_address(n);
    sink_.set(status, uint8_t(nibbles[0] | nibbles[1] << 4));
    sink_.set(status + 1, uint8_t(nibbles[2] | nibbles[3] << 4));
    sink_.set(status + 2, align);
    const uint32_t adj = n == 0 ? status + 4 : status + 3;
    sink_.set(adj, uint8_t(adjust[0] | adjust[1] << 4));
    sink_.set(adj + 1, uint8_t(adjust[2] | adjust[3] << 4));
  }

  FakeDpSink& sink_;
  std::vector<HopModel> hops_;
  uint32_t post_seen_ = 0;
};

// A DPCD 1.4 sink with TPS3 and TPS4, enhanced framing and downspread.
void receiver(FakeDpSink& sink, uint8_t revision = 0x14, uint8_t interval = 0x00, bool tps3 = true, bool tps4 = true, bool post_adjust = false) {
  sink.set(0x000, revision);
  sink.set(0x001, 0x1E);
  sink.set(0x002, uint8_t(0x84 | (tps3 ? 0x40 : 0) | (post_adjust ? 0x20 : 0)));
  sink.set(0x003, uint8_t(0x01 | (tps4 ? 0x80 : 0)));
  sink.set(0x00E, interval);
}

void test_train_sink_only() {
  FakeDpSink sink;
  FakeDriverTime time;
  FakeSource source;
  receiver(sink);
  LinkModel model(sink, 0);
  model.hop(0).cr_swing = 2;
  AmdDisplayDp8b10bTrainer trainer(sink, source, time);
  AmdDisplayDp8b10bOutcome out;
  CHECK(trainer.train({kAmdDisplayHbr2, 4}, {}, &out) == S::Ok);
  CHECK(out.result == Res::Success && out.hops_trained == 1 && out.failed_hop == 0);
  // The link configuration.
  CHECK(sink.writes_to(0x100) == std::vector<std::vector<uint8_t>>({{0x14, 0x84}}));
  CHECK(sink.writes_to(0x107) == std::vector<std::vector<uint8_t>>({{0x10, 0x01}}));
  // CR: the first pass a 5-byte burst with TPS1 and scrambling off, then lane sets only; TPS4 for EQ, scrambled.
  const auto bursts = sink.writes_to(0x102);
  CHECK(bursts.size() == 3);
  CHECK(bursts[0] == std::vector<uint8_t>({0x21, 0, 0, 0, 0}));
  CHECK(bursts[1] == std::vector<uint8_t>({0x07, 2, 2, 2, 2}));
  CHECK(bursts[2] == std::vector<uint8_t>({0x00}));
  const auto lanes = sink.writes_to(0x103);
  CHECK(lanes.size() == 3 && lanes[0] == std::vector<uint8_t>({1, 1, 1, 1}) && lanes[1] == std::vector<uint8_t>({2, 2, 2, 2}));
  CHECK(lanes[2] == std::vector<uint8_t>({2, 2, 2, 2}));   // the drive applied between the two EQ tries
  CHECK(out.cr_tries == 3 && out.eq_tries == 2 && out.eq_pattern == 0x07);
  CHECK(source.starts == 1 && source.completes == 1);
  CHECK(source.patterns == std::vector<uint8_t>({1, 4}));
  CHECK(source.drives == std::vector<uint8_t>({0, 1, 2, 2}));
  CHECK(out.lane_set[0] == 2 && out.lane_set[3] == 2);
  // Waits: 3 x 100 us CR (DPCD 1.4 with a zero byte) and 2 x 400 us EQ.
  CHECK(out.cr_interval_us == 100 && time.total_delay_us() == 3 * 100 + 2 * 400);
  // No post-training adjust without the capability.
  CHECK(sink.get(0x101) == 0x84);

  // Two lanes, TPS3 and TPS2 sinks, no downspread capability.
  for (int variant = 0; variant < 2; ++variant) {
    FakeDpSink s2;
    FakeSource src2;
    receiver(s2, 0x12, 0, variant == 0, false);
    s2.set(0x003, 0x00);
    LinkModel m2(s2, 0);
    AmdDisplayDp8b10bTrainer t2(s2, src2, time);
    CHECK(t2.train({kAmdDisplayHbr, 2}, {}, &out) == S::Ok && out.result == Res::Success);
    const auto b = s2.writes_to(0x102);
    CHECK(b.size() == 3 && b[0].size() == 3 && b[1].size() == 3);
    CHECK(b[1][0] == (variant == 0 ? 0x23 : 0x22));
    CHECK(src2.patterns == std::vector<uint8_t>({1, uint8_t(variant == 0 ? 3 : 2)}));
    CHECK(s2.writes_to(0x107) == std::vector<std::vector<uint8_t>>({{0x00, 0x01}}));
    CHECK(s2.writes_to(0x103).empty() || s2.writes_to(0x103)[0].size() == 2);
  }
  // The source without TPS4 uses TPS3 even with a TPS4 sink.
  {
    FakeDpSink s3;
    FakeSource src3;
    receiver(s3);
    LinkModel m3(s3, 0);
    AmdDisplayDp8b10bTrainer t3(s3, src3, time);
    AmdDisplayDp8b10bOptions o;
    o.source_tps4 = false;
    CHECK(t3.train({kAmdDisplayRbr, 1}, o, &out) == S::Ok && out.result == Res::Success && out.eq_pattern == 3);
  }
}

uint32_t cr_interval_for(uint8_t revision, uint8_t interval, uint32_t repeaters, bool non_transparent) {
  FakeDpSink sink;
  FakeDriverTime time;
  FakeSource source;
  receiver(sink, revision, interval);
  LinkModel model(sink, repeaters);
  AmdDisplayDp8b10bTrainer trainer(sink, source, time);
  AmdDisplayDp8b10bOptions options;
  options.repeaters = repeaters;
  options.non_transparent = non_transparent;
  AmdDisplayDp8b10bOutcome out;
  if (trainer.train({kAmdDisplayHbr, 1}, options, &out) != S::Ok || out.result != Res::Success) return 0;
  return out.cr_interval_us;
}

void test_intervals() {
  CHECK(cr_interval_for(0x11, 0x00, 0, false) == 100);         // old sink, no repeater: 100 us
  CHECK(cr_interval_for(0x11, 0x03, 0, false) == 100);         // the byte is ignored below DPCD 1.2
  CHECK(cr_interval_for(0x11, 0x00, 1, false) == 16000);       // ... but behind a repeater it is taken as 0x04 (16 ms)
  CHECK(cr_interval_for(0x12, 0x00, 0, false) == 100);
  CHECK(cr_interval_for(0x14, 0x80, 0, false) == 400);         // a non-zero byte with a zero field: 400 us
  CHECK(cr_interval_for(0x14, 0x80, 1, true) == 100);          // ... except with non-transparent repeaters
  CHECK(cr_interval_for(0x14, 0x02, 0, false) == 8000);        // field x 4 ms
  CHECK(cr_interval_for(0x14, 0x82, 1, true) == 8000);

  // The sink's EQ interval: field x 4 ms.
  FakeDpSink sink;
  FakeDriverTime time;
  FakeSource source;
  receiver(sink, 0x14, 0x01);
  LinkModel model(sink, 0);
  model.hop(0).cr_swing = 0;
  model.hop(0).eq_reads = 3;
  AmdDisplayDp8b10bTrainer trainer(sink, source, time);
  AmdDisplayDp8b10bOutcome out;
  CHECK(trainer.train({kAmdDisplayHbr, 1}, {}, &out) == S::Ok && out.result == Res::Success);
  CHECK(time.total_delay_us() == 4000 + 3 * 4000);
}

void test_repeaters() {
  FakeDpSink sink;
  FakeDriverTime time;
  FakeSource source;
  receiver(sink, 0x14, 0x00, true, false);   // the sink has TPS3 only
  LinkModel model(sink, 2);
  model.hop(2).cr_swing = 1;
  model.hop(1).cr_swing = 3;
  model.hop(0).cr_swing = 0;
  sink.set(amd_display_lttpr_interval_address(2), 0x85);   // 32 ms
  sink.set(amd_display_lttpr_interval_address(1), 0x01);   // 4 ms
  // The order of the training writes, and how many source drives had happened when each hop started.
  std::vector<uint32_t> order;
  std::vector<size_t> drives_at_start;
  sink.on_write = [&](uint32_t address, const std::vector<uint8_t>& data) {
    if (data.size() >= 2 && (address == 0x102 || address == 0xF0010 || address == 0xF0060) && (data[0] & 0x0F) == 1) {
      order.push_back(address);
      drives_at_start.push_back(source.drives.size());
    }
  };
  AmdDisplayDp8b10bTrainer trainer(sink, source, time);
  AmdDisplayDp8b10bOptions options;
  options.repeaters = 2;
  options.non_transparent = true;
  AmdDisplayDp8b10bOutcome out;
  CHECK(trainer.train({kAmdDisplayHbr3, 2}, options, &out) == S::Ok);
  CHECK(out.result == Res::Success && out.hops_trained == 3 && out.eq_pattern == 0x03);
  CHECK(order == std::vector<uint32_t>({0xF0060, 0xF0010, 0x102}));
  // The source drive followed repeater 2 only (set before each write: two CR passes and one EQ adjustment there), not repeater 1's climb to swing 3.
  CHECK(drives_at_start.size() == 3 && drives_at_start[0] == 1 && drives_at_start[1] == 3 && drives_at_start[2] == 3);
  CHECK(source.drives == std::vector<uint8_t>({0, 1, 1}));
  // Repeater 1's own lane sets carried its swing.
  const auto r1 = sink.writes_to(0xF0011);
  CHECK(!r1.empty() && r1.back() == std::vector<uint8_t>({3 | 0x04, 3 | 0x04}));
  // Repeaters train EQ with TPS4 (scrambled) and their patterns are cleared after each hop.
  const auto p2 = sink.writes_to(0xF0060);
  CHECK(p2.size() == 3 && p2[1][0] == 0x07 && p2[2] == std::vector<uint8_t>({0x00}));
  const auto p1 = sink.writes_to(0xF0010);
  CHECK(p1.size() == 3 && p1[1][0] == 0x07 && p1[2] == std::vector<uint8_t>({0x00}));
  // Each repeater waited its own EQ interval: hop 2 (32 ms) x 2 reads, hop 1 (4 ms) x 2, sink 400 us x 2; CR 100 us each pass.
  const uint64_t cr = (2 + 4 + 1) * 100;
  CHECK(time.total_delay_us() == cr + 2 * 32000 + 2 * 4000 + 2 * 400);
  CHECK(source.patterns == std::vector<uint8_t>({1, 4, 1, 4, 1, 3}));

  // Transparent repeaters: only the sink is trained.
  FakeDpSink s2;
  FakeSource src2;
  receiver(s2);
  LinkModel m2(s2, 2);
  AmdDisplayDp8b10bTrainer t2(s2, src2, time);
  options.non_transparent = false;
  CHECK(t2.train({kAmdDisplayHbr3, 2}, options, &out) == S::Ok && out.result == Res::Success && out.hops_trained == 1);
  CHECK(s2.writes_to(0xF0010).empty() && s2.writes_to(0xF0060).empty());
}

AmdDisplayDp8b10bOutcome run(std::unique_ptr<LinkModel>& model, FakeDpSink& sink, uint32_t repeaters, uint32_t lanes, void (*setup)(LinkModel&),
                             FakeSource* source_override = nullptr) {
  FakeDriverTime time;
  FakeSource local;
  FakeSource& source = source_override ? *source_override : local;
  receiver(sink);
  model = std::make_unique<LinkModel>(sink, repeaters);
  setup(*model);
  AmdDisplayDp8b10bTrainer trainer(sink, source, time);
  AmdDisplayDp8b10bOptions options;
  options.repeaters = repeaters;
  options.non_transparent = repeaters > 0;
  AmdDisplayDp8b10bOutcome out;
  if (trainer.train({kAmdDisplayHbr2, lanes}, options, &out) != S::Ok) out.result = Res::Abort;
  return out;
}

void test_failures() {
  std::unique_ptr<LinkModel> model;
  {
    // CR never: the swing climbs to the maximum and stops there (no lane had CR).
    FakeDpSink sink;
    const auto out = run(model, sink, 0, 4, [](LinkModel& m) { m.hop(0).cr_swing = 4; });
    CHECK(out.result == Res::CrFailLane0 && out.cr_tries == 4);
    CHECK(sink.writes_to(0x102).back() == std::vector<uint8_t>({0x00}));
  }
  {
    // CR on lanes 0 and 1 only, and on lane 0 only.
    FakeDpSink a, b;
    CHECK(run(model, a, 0, 4, [](LinkModel& m) { m.hop(0).cr_lanes = 2; }).result == Res::CrFailLane23);
    CHECK(run(model, b, 0, 4, [](LinkModel& m) { m.hop(0).cr_lanes = 1; }).result == Res::CrFailLane1);
  }
  {
    // The same swing asked five times.
    FakeDpSink sink;
    const auto out = run(model, sink, 0, 2, [](LinkModel& m) {
      m.hop(0).cr_swing = 2;
      m.hop(0).stubborn = true;
    });
    CHECK(out.result == Res::CrFailLane0 && out.cr_tries == 5);
  }
  {
    // EQ never: six tries.
    FakeDpSink sink;
    const auto out = run(model, sink, 0, 4, [](LinkModel& m) { m.hop(0).eq_reads = 100; });
    CHECK(out.result == Res::EqFailEq && out.eq_tries == 6);
  }
  {
    // CR lost in EQ on some lanes and on all.
    FakeDpSink a, b;
    CHECK(run(model, a, 0, 4, [](LinkModel& m) { m.hop(0).eq_cr_lanes = 3; }).result == Res::EqFailCrPartial);
    CHECK(run(model, b, 0, 4, [](LinkModel& m) { m.hop(0).eq_cr_lanes = 0; }).result == Res::EqFailCr);
  }
  {
    // A repeater fails: the hop is named and its pattern and the sink's are cleared.
    FakeDpSink sink;
    const auto out = run(model, sink, 2, 2, [](LinkModel& m) { m.hop(1).eq_reads = 100; });
    CHECK(out.result == Res::EqFailEq && out.failed_hop == 1 && out.hops_trained == 1);
    CHECK(sink.writes_to(0xF0010).back() == std::vector<uint8_t>({0x00}) && sink.writes_to(0x102) == std::vector<std::vector<uint8_t>>({{0x00}}));
  }
  {
    // AUX gone in the middle of CR: Abort.
    FakeDpSink sink;
    FakeSource source;
    receiver(sink);
    LinkModel m(sink, 0);
    uint32_t writes = 0;
    sink.on_write = [&](uint32_t, const std::vector<uint8_t>&) {
      if (++writes == 3) sink.set_failing(true);
    };
    FakeDriverTime time;
    AmdDisplayDp8b10bTrainer trainer(sink, source, time);
    AmdDisplayDp8b10bOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 4}, {}, &out) == S::Ok && out.result == Res::Abort);
    CHECK(source.completes == 0);
  }
  {
    // The capability read fails; the source refuses to start or to send a pattern.
    FakeDpSink sink;
    FakeSource source;
    FakeDriverTime time;
    AmdDisplayDp8b10bTrainer trainer(sink, source, time);
    AmdDisplayDp8b10bOutcome out;
    sink.set_failing(true);
    CHECK(trainer.train({kAmdDisplayHbr2, 4}, {}, &out) == S::Ok && out.result == Res::Abort && source.starts == 0);
    sink.set_failing(false);
    FakeSource refusing;
    refusing.fail_start = true;
    CHECK(run(model, sink, 0, 4, [](LinkModel&) {}, &refusing).result == Res::Abort);
    FakeDpSink s2;
    FakeSource no_pattern;
    no_pattern.fail_pattern = true;
    CHECK(run(model, s2, 0, 4, [](LinkModel&) {}, &no_pattern).result == Res::Abort);
  }
  {
    // Arguments.
    FakeDpSink sink;
    FakeSource source;
    FakeDriverTime time;
    AmdDisplayDp8b10bTrainer trainer(sink, source, time);
    AmdDisplayDp8b10bOutcome out;
    CHECK(trainer.train({kAmdDisplayUhbr10, 4}, {}, &out) == S::BadArgument);
    CHECK(trainer.train({kAmdDisplayHbr, 3}, {}, &out) == S::BadArgument);
    AmdDisplayDp8b10bOptions o;
    o.repeaters = 9;
    CHECK(trainer.train({kAmdDisplayHbr, 4}, o, &out) == S::BadArgument);
    o.repeaters = 1;
    o.non_transparent = true;
    o.source_tps4 = false;
    CHECK(trainer.train({kAmdDisplayHbr, 4}, o, &out) == S::NotSupported);
    CHECK(sink.writes().empty() && sink.reads() == 0 && source.starts == 0);
  }
}

void test_post_adjust() {
  FakeDriverTime time;
  {
    // A new drive asked for once while the request is in progress.
    FakeDpSink sink;
    FakeSource source;
    receiver(sink, 0x14, 0, true, true, true);
    LinkModel m(sink, 0);
    m.post_polls = 3;
    m.post_change_at = 2;
    m.post_drive_adjust = 2;
    AmdDisplayDp8b10bTrainer trainer(sink, source, time);
    AmdDisplayDp8b10bOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 4}, {}, &out) == S::Ok && out.result == Res::Success);
    CHECK(sink.writes_to(0x100) == std::vector<std::vector<uint8_t>>({{0x14, 0x84 | 0x20}}));   // granted
    CHECK(out.post_adjustments == 1 && !out.post_adjust_timed_out && out.lane_set[0] == 2);
    CHECK(source.drives.back() == 2 && sink.writes_to(0x103).back() == std::vector<uint8_t>({2, 2, 2, 2}));
  }
  {
    // In progress for ever with no new drive: 200 ms, then the link stays as trained.
    FakeDpSink sink;
    FakeSource source;
    receiver(sink, 0x14, 0, true, true, true);
    LinkModel m(sink, 0);
    m.post_forever = true;
    AmdDisplayDp8b10bTrainer trainer(sink, source, time);
    AmdDisplayDp8b10bOutcome out;
    const uint64_t before = time.total_delay_us();
    CHECK(trainer.train({kAmdDisplayHbr2, 4}, {}, &out) == S::Ok && out.result == Res::Success && out.post_adjust_timed_out);
    CHECK(time.total_delay_us() - before >= 200000 && out.post_adjustments == 0);
  }
  {
    // A new drive on every poll: six adjustments at most.
    FakeDpSink sink;
    FakeSource source;
    receiver(sink, 0x14, 0, true, true, true);
    LinkModel m(sink, 0);
    m.post_forever = true;
    m.post_toggle = true;
    AmdDisplayDp8b10bTrainer trainer(sink, source, time);
    AmdDisplayDp8b10bOutcome out;
    CHECK(trainer.train({kAmdDisplayHbr2, 4}, {}, &out) == S::Ok && out.result == Res::Success && out.post_adjustments == 6);
  }
}

}  // namespace

int main() {
  test_count();
  test_parse();
  test_read_and_mode();
  test_limit_and_tables();
  test_train_sink_only();
  test_intervals();
  test_repeaters();
  test_failures();
  test_post_adjust();
  if (g_failed) {
    printf("AmdDisplayLttprTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayLttprTest: all passed\n");
  return 0;
}

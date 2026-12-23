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

// DisplayPort training beyond 8b/10b (DisplayCore.md 12.12): the link settings and their bandwidth, the 8b/10b fallback rules, the
// 128b/132b fallback table, the 128b/132b trainer against a fake sink that answers through DPCD (presets, channel EQ loop, EQ alignment
// within 400 ms, CDS, LT_FAILED, AUX and PHY failures) driving an HPO link encoder register model, and the retry loop of step 6.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdDisplayDpSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpTraining.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeDpSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using Res = AmdDisplayDpTrainingResult;
using Setting = AmdDisplayDpLinkSetting;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

// --- Settings and fallback ----------------------------------------------------------------------------------------------------------

void test_settings() {
  CHECK(amd_display_dp_setting_valid({kAmdDisplayHbr3, 4}) && amd_display_dp_setting_valid({kAmdDisplayUhbr13_5, 1}));
  CHECK(!amd_display_dp_setting_valid({kAmdDisplayHbr3, 3}) && !amd_display_dp_setting_valid({500, 4}) && !amd_display_dp_setting_valid({0, 0}));
  CHECK(amd_display_dp_link_bandwidth_kbps({kAmdDisplayHbr3, 4}) == 25920000);   // 8.1 Gb/s x 4 x 0.8
  CHECK(amd_display_dp_link_bandwidth_kbps({kAmdDisplayRbr, 1}) == 1296000);
  CHECK(amd_display_dp_link_bandwidth_kbps({kAmdDisplayUhbr20, 4}) == 77368000);
  CHECK(amd_display_dp_link_bandwidth_kbps({kAmdDisplayHbr, 3}) == 0);
  CHECK(amd_display_dp_rate_code(kAmdDisplayRbr) == 0x06 && amd_display_dp_rate_code(kAmdDisplayHbr3) == 0x1E);
  CHECK(amd_display_dp_rate_code(kAmdDisplayUhbr10) == 1 && amd_display_dp_rate_code(kAmdDisplayUhbr20) == 2 && amd_display_dp_rate_code(kAmdDisplayUhbr13_5) == 4);
  CHECK(amd_display_dp_rate_code(999) == 0);
  // The table never goes up in bandwidth (2 x UHBR20 and 4 x UHBR10 carry the same).
  for (uint32_t i = 1; i < kAmdDisplayDpFallbackEntries; ++i)
    CHECK(amd_display_dp_link_bandwidth_kbps(amd_display_dp_fallback_entry(i)) <= amd_display_dp_link_bandwidth_kbps(amd_display_dp_fallback_entry(i - 1)));
  CHECK(amd_display_dp_fallback_entry(kAmdDisplayDpFallbackEntries) == Setting{});
}

void test_fallback_8b10b() {
  // CR failure: the rate falls first.
  Setting max{kAmdDisplayHbr3, 4}, cur = max;
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane23) && cur == Setting({kAmdDisplayHbr2, 4}));
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane23) && cur == Setting({kAmdDisplayHbr, 4}));
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane23) && cur == Setting({kAmdDisplayRbr, 4}));
  // At RBR: the lanes that achieved CR, the rate back at the maximum.
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane23) && cur == Setting({kAmdDisplayHbr3, 2}));
  cur = {kAmdDisplayRbr, 4};
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane1) && cur == Setting({kAmdDisplayHbr3, 1}));
  cur = {kAmdDisplayRbr, 4};
  CHECK(!amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane0));   // no lane achieved CR
  cur = {kAmdDisplayRbr, 1};
  CHECK(!amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane1));
  // EQ failure: lanes first, then the rate with the maximum lanes, and the maximum rate follows.
  max = {kAmdDisplayHbr2, 4};
  cur = max;
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::EqFailEq) && cur == Setting({kAmdDisplayHbr2, 2}));
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::EqFailCrPartial) && cur == Setting({kAmdDisplayHbr2, 1}));
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::EqFailEq) && cur == Setting({kAmdDisplayHbr, 4}) && max.rate_10mbps == kAmdDisplayHbr);
  // A CR failure at RBR afterwards returns to the lowered maximum, not HBR2.
  cur = {kAmdDisplayRbr, 4};
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::CrFailLane23) && cur == Setting({kAmdDisplayHbr, 2}));
  // EQ fail CR: the rate directly.
  max = {kAmdDisplayHbr3, 4};
  cur = max;
  CHECK(amd_display_dp_fallback_8b10b(&max, &cur, Res::EqFailCr) && cur == Setting({kAmdDisplayHbr2, 4}));
  cur = {kAmdDisplayRbr, 1};
  CHECK(!amd_display_dp_fallback_8b10b(&max, &cur, Res::EqFailEq));
  cur = {kAmdDisplayHbr, 2};
  CHECK(!amd_display_dp_fallback_8b10b(&max, &cur, Res::Abort) && !amd_display_dp_fallback_8b10b(&max, &cur, Res::Success));
}

void test_fallback_table() {
  const Setting max{kAmdDisplayUhbr20, 4};
  Setting cur = max;
  CHECK(amd_display_dp_fallback_table(max, true, &cur, Res::LtFailed) && cur == Setting({kAmdDisplayUhbr13_5, 4}));
  CHECK(amd_display_dp_fallback_table(max, true, &cur, Res::LtFailed) && cur == Setting({kAmdDisplayUhbr20, 2}));
  // Without UHBR13.5: UHBR20 x 4 then UHBR20 x 2.
  cur = max;
  CHECK(amd_display_dp_fallback_table(max, false, &cur, Res::CdsTimeout) && cur == Setting({kAmdDisplayUhbr20, 2}));
  CHECK(amd_display_dp_fallback_table(max, false, &cur, Res::CdsTimeout) && cur == Setting({kAmdDisplayUhbr10, 4}));
  CHECK(amd_display_dp_fallback_table(max, false, &cur, Res::CdsTimeout) && cur == Setting({kAmdDisplayHbr3, 4}));
  // A two-lane UHBR10 sink skips every four-lane and faster entry.
  const Setting two{kAmdDisplayUhbr10, 2};
  cur = two;
  CHECK(amd_display_dp_fallback_table(two, true, &cur, Res::MaxLoopCount) && cur == Setting({kAmdDisplayHbr3, 2}));
  CHECK(amd_display_dp_fallback_table(two, true, &cur, Res::MaxLoopCount) && cur == Setting({kAmdDisplayUhbr10, 1}));
  // The end of the table, an abort, a setting not in it.
  cur = {kAmdDisplayRbr, 1};
  CHECK(!amd_display_dp_fallback_table(max, true, &cur, Res::LtFailed));
  cur = max;
  CHECK(!amd_display_dp_fallback_table(max, true, &cur, Res::Abort) && cur == max);
  cur = {kAmdDisplayHbr3, 3};
  CHECK(!amd_display_dp_fallback_table(max, true, &cur, Res::LtFailed));
  // The dispatcher.
  Setting m8{kAmdDisplayHbr3, 4}, c8 = m8, mu = max, cu = max;
  CHECK(amd_display_dp_fallback(&m8, true, &c8, Res::CrFailLane23) && c8 == Setting({kAmdDisplayHbr2, 4}));
  CHECK(amd_display_dp_fallback(&mu, true, &cu, Res::LtFailed) && cu == Setting({kAmdDisplayUhbr13_5, 4}));
}

// --- 128b/132b training -------------------------------------------------------------------------------------------------------------

struct FakePhy final : IAmdDisplayUhbrPhy {
  std::vector<std::vector<uint8_t>> calls;
  bool fail = false;
  bool set_ffe_presets(ConstByteView presets) override {
    std::vector<uint8_t> v;
    for (uint8_t p : presets) v.push_back(p);
    calls.push_back(v);
    return !fail;
  }
};

// A UHBR sink: after TPS2 it reports EQ done once the source has used preset `wanted` for `eq_loops` intervals, then EQ interlane
// alignment after `align_us`, and CDS alignment and symbol lock `cds_us` after TPS2_CDS.
struct UhbrRig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity id = ip(3, 1, 4);
  AmdDisplayRegisterMap map{mmio, amd_display_register_table(id.version), amd_display_default_segments(id)};
  AmdDisplayHpoDpLinkEncoder encoder{map, time, id};
  FakePhy phy;
  FakeDpSink sink;
  AmdDisplayUhbrTrainer trainer{encoder, phy, sink, time};
  uint32_t lanes = 4;
  uint8_t wanted = 5;
  uint32_t eq_loops = 3;
  uint64_t align_us = 0;         // after EQ done
  uint64_t cds_us = 5000;
  bool lt_failed_in_eq = false;
  bool lose_lock_in_cds = false;
  uint32_t loops = 0;
  uint64_t eq_done_at = ~uint64_t{0}, cds_start = ~uint64_t{0};
  uint8_t pattern = 0;
  uint8_t interval_raw = 0x83;   // (3 + 1) x 1 ms

  UhbrRig() {
    sink.set(0x2216, interval_raw);
    sink.set(0x206, uint8_t(wanted | wanted << 4));
    sink.set(0x207, uint8_t(wanted | wanted << 4));
    sink.on_write = [this](uint32_t address, const std::vector<uint8_t>& data) {
      if (address == 0x102) {
        pattern = data[0];
        if (pattern == 3) cds_start = time.now_us();
      }
    };
    sink.before_read = [this](uint32_t address, size_t) {
      if (address != 0x202) return;
      uint8_t lane = 0, align = 0;
      if (pattern == 2) {
        if (sink.get(0x103) == wanted) ++loops;
        if (lt_failed_in_eq) align |= 0x10;
        if (loops >= eq_loops) {
          if (eq_done_at == ~uint64_t{0}) eq_done_at = time.now_us();
          lane = 0x2;
          if (time.now_us() - eq_done_at >= align_us) align |= 0x04;
        }
      } else if (pattern == 3) {
        lane = 0x2;
        align = 0x04;
        if (!lose_lock_in_cds && time.now_us() - cds_start >= cds_us) {
          lane = 0x6;
          align |= 0x08;
        }
      }
      const uint8_t pair = uint8_t(lane | lane << 4);
      sink.set(0x202, pair);
      sink.set(0x203, lanes > 2 ? pair : uint8_t(0));
      sink.set(0x204, align);
    };
  }
  uint32_t mode() const {
    uint64_t at = 0;
    if (!map.offset(AmdDisplayReg::DpDphySym32Control, 0, &at)) return 99;
    return map.field(Fd::DpDphySym32Control_Mode).take(uint32_t(mmio.peek(at)));
  }
};

void test_uhbr_success() {
  UhbrRig rig;
  Res result = Res::Abort;
  CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok);
  CHECK(result == Res::Success);
  // The link configuration: 0x100 = UHBR20, 0x101 = 4 lanes with enhanced framing; 0x107 downspread, 0x108 = 128b/132b.
  CHECK(rig.sink.writes_to(0x100).at(0) == std::vector<uint8_t>({0x02, 0x84}));
  CHECK(rig.sink.writes_to(0x107).at(0) == std::vector<uint8_t>({0x10, 0x02}));
  // TPS1, then TPS2 with the presets in one write, then CDS, then off.
  const auto patterns = rig.sink.writes_to(0x102);
  CHECK(patterns.size() == 4 && patterns[0] == std::vector<uint8_t>({1}) && patterns[1] == std::vector<uint8_t>({2, 5, 5, 5, 5}));
  CHECK(patterns[2] == std::vector<uint8_t>({3}) && patterns[3] == std::vector<uint8_t>({0}));
  CHECK(rig.trainer.preset() == 5 && !rig.phy.calls.empty() && rig.phy.calls[0] == std::vector<uint8_t>({5, 5, 5, 5}));
  CHECK(rig.mode() == 2);   // link active
  CHECK(rig.trainer.eq_wait_us() == 3 * 4000);
}

void test_uhbr_presets() {
  // Lanes ask for different presets: the highest goes to every lane, and the loop follows a changed request.
  UhbrRig rig;
  rig.lanes = 2;
  rig.sink.set(0x206, 0x72);   // lane 0 preset 2, lane 1 preset 7
  rig.sink.set(0x207, 0xFF);   // lanes 2 and 3 not used
  rig.wanted = 9;
  rig.eq_loops = 1;
  bool switched = false;
  rig.sink.on_write = [&](uint32_t address, const std::vector<uint8_t>& data) {
    if (address == 0x102) rig.pattern = data[0];
    if (address == 0x102 && data[0] == 3) rig.cds_start = rig.time.now_us();
    if (address == 0x102 && data[0] == 2 && !switched) {
      rig.sink.set(0x206, 0x99);   // the sink then asks for preset 9
      switched = true;
    }
  };
  Res result = Res::Abort;
  CHECK(rig.trainer.train(0, {kAmdDisplayUhbr10, 2}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::Success);
  CHECK(rig.phy.calls.size() == 2 && rig.phy.calls[0] == std::vector<uint8_t>({7, 7}) && rig.phy.calls[1] == std::vector<uint8_t>({9, 9}));
  CHECK(rig.sink.writes_to(0x103).at(0) == std::vector<uint8_t>({9, 9, 9, 9}));
  CHECK(rig.sink.writes_to(0x100).at(0) == std::vector<uint8_t>({0x01, 0x82}));
}

void test_uhbr_failures() {
  {
    UhbrRig rig;   // the sink never reaches EQ done: MAX_LOOP_COUNT after 20 intervals
    rig.eq_loops = 1000;
    Res result = Res::Success;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::MaxLoopCount);
    CHECK(rig.trainer.eq_wait_us() == 20 * 4000);
    CHECK(rig.sink.writes_to(0x102).size() == 2);   // no CDS
  }
  {
    UhbrRig rig;   // LT_FAILED during EQ
    rig.eq_loops = 1000;
    rig.lt_failed_in_eq = true;
    Res result = Res::Success;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::LtFailed);
  }
  {
    UhbrRig rig;   // EQ done, alignment too late: EQ done timeout at 400 ms from the start of EQ
    rig.align_us = 1000000;
    Res result = Res::Success;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::EqDoneTimeout);
    CHECK(rig.trainer.eq_wait_us() >= 400000 && rig.trainer.eq_wait_us() < 400000 + 2500 + 4000);
  }
  {
    UhbrRig rig;   // alignment after 100 ms: inside the limit
    rig.align_us = 100000;
    Res result = Res::Abort;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::Success);
  }
  {
    UhbrRig rig;   // CDS never locks: 20 ms without repeaters, 60 ms with two
    rig.lose_lock_in_cds = true;
    Res result = Res::Success;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::CdsTimeout);
    CHECK(rig.time.now_us() - rig.cds_start == 20000);
    UhbrRig hops;
    hops.lose_lock_in_cds = true;
    AmdDisplayUhbrTrainingOptions options;
    options.repeaters = 2;
    CHECK(hops.trainer.train(0, {kAmdDisplayUhbr20, 4}, options, &result) == S::Ok && result == Res::CdsTimeout);
    CHECK(hops.time.now_us() - hops.cds_start == 60000);
    // ... and a CDS lock after 50 ms passes with two repeaters.
    UhbrRig late;
    late.cds_us = 50000;
    CHECK(late.trainer.train(0, {kAmdDisplayUhbr20, 4}, options, &result) == S::Ok && result == Res::Success);
  }
  {
    UhbrRig rig;   // AUX gone, PHY refusing: Abort
    rig.sink.set_failing(true);
    Res result = Res::Success;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::Abort);
    UhbrRig phy;
    phy.phy.fail = true;
    CHECK(phy.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::Abort);
  }
  {
    UhbrRig rig;   // not a 128b/132b setting, too many repeaters
    Res result = Res::Success;
    CHECK(rig.trainer.train(0, {kAmdDisplayHbr3, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::BadArgument);
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 3}, AmdDisplayUhbrTrainingOptions{}, &result) == S::BadArgument);
    AmdDisplayUhbrTrainingOptions options;
    options.repeaters = 9;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, options, &result) == S::BadArgument);
    CHECK(rig.sink.writes().empty());
  }
  {
    // A part without HPO: Abort at the first encoder step.
    RegisterModel mmio{"dcn", 0x1000000};
    FakeDriverTime time;
    const AmdDisplayIdentity id = ip(3, 0, 0);
    AmdDisplayRegisterMap map{mmio, amd_display_register_table(id.version), amd_display_default_segments(id)};
    AmdDisplayHpoDpLinkEncoder encoder{map, time, id};
    FakePhy phy;
    FakeDpSink sink;
    AmdDisplayUhbrTrainer trainer{encoder, phy, sink, time};
    Res result = Res::Success;
    CHECK(trainer.train(0, {kAmdDisplayUhbr10, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::Abort);
  }
  {
    // The interval of 0x2216 in 2 ms units: (0x04 + 1) x 2 ms.
    UhbrRig rig;
    rig.sink.set(0x2216, 0x04);
    Res result = Res::Abort;
    CHECK(rig.trainer.train(0, {kAmdDisplayUhbr20, 4}, AmdDisplayUhbrTrainingOptions{}, &result) == S::Ok && result == Res::Success);
    CHECK(rig.trainer.eq_wait_us() == 3 * 10000);
  }
}

// --- Retries --------------------------------------------------------------------------------------------------------------------------

struct FakeAttempt final : IAmdDisplayDpLinkAttempt {
  std::vector<Setting> tried;
  std::vector<uint64_t> at;
  uint32_t offs = 0;
  FakeDriverTime* time = nullptr;
  std::vector<Res> results;     // one per call; the last one repeats
  Res train(const Setting& setting) override {
    tried.push_back(setting);
    at.push_back(time->now_us());
    const size_t i = tried.size() - 1;
    return results.empty() ? Res::Abort : results[i < results.size() ? i : results.size() - 1];
  }
  void link_off() override { ++offs; }
};

void test_retries() {
  FakeDriverTime time;
  {
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::Success};
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr3, 4}, AmdDisplayDpRetryPolicy{}, &out) == S::Ok);
    CHECK(out.trained == Setting({kAmdDisplayHbr3, 4}) && out.failures == 0 && a.offs == 0);
  }
  {
    // Fallback: CR fails twice, then HBR x 4 trains; 50 ms between attempts without growth (same attempt).
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::CrFailLane23, Res::CrFailLane23, Res::Success};
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr3, 4}, AmdDisplayDpRetryPolicy{}, &out) == S::Ok);
    CHECK(out.trained == Setting({kAmdDisplayHbr, 4}) && out.failures == 2 && a.offs == 2);
    CHECK(a.at[1] - a.at[0] == 50000 && a.at[2] - a.at[1] == 50000);
  }
  {
    // Without fallback: the requested setting each attempt, the delay growing by 50 ms, no delay after the last.
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::EqFailEq};
    AmdDisplayDpRetryPolicy policy;
    policy.fallback = false;
    policy.attempts = 3;
    AmdDisplayDpRetryOutcome out;
    const uint64_t before = time.now_us();
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr2, 2}, policy, &out) == S::Failed);
    CHECK(a.tried.size() == 3 && a.tried[2] == Setting({kAmdDisplayHbr2, 2}) && out.failures == 3 && out.last == Res::EqFailEq);
    CHECK(a.at[1] - a.at[0] == 100000 && a.at[2] - a.at[1] == 150000 && time.now_us() - before == 250000);
    CHECK(a.offs == 2);   // the PHY stays on after the last attempt
  }
  {
    // An abort ends at once, the PHY on.
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::Abort};
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr3, 4}, AmdDisplayDpRetryPolicy{}, &out) == S::Failed);
    CHECK(a.tried.size() == 1 && a.offs == 0);
  }
  {
    // A fallback below the stream's need: trained but too slow counts as a failure and restarts at the requested setting.
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::CrFailLane23, Res::Success, Res::Success};
    AmdDisplayDpRetryPolicy policy;
    policy.stream_kbps = 20000000;   // more than HBR2 x 4 (17.28 Gb/s)
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr3, 4}, policy, &out) == S::Ok);
    CHECK(a.tried.size() == 3 && a.tried[1] == Setting({kAmdDisplayHbr2, 4}) && a.tried[2] == Setting({kAmdDisplayHbr3, 4}));
    CHECK(out.trained == Setting({kAmdDisplayHbr3, 4}) && out.failures == 2);
  }
  {
    // 128b/132b: the table walk, then the failure limit of attempts x 10 at the table's end.
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::LtFailed};
    AmdDisplayDpRetryPolicy policy;
    policy.attempts = 2;
    policy.uhbr13_5_supported = false;
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayUhbr20, 4}, policy, &out) == S::Failed);
    CHECK(a.tried[1] == Setting({kAmdDisplayUhbr20, 2}) && a.tried[2] == Setting({kAmdDisplayUhbr10, 4}));
    // UHBR20 x 4 and then the 17 lower entries without UHBR13.5 down to RBR x 1 (18 tries), a restart at UHBR20 x 4 as the second
    // and last attempt (19 tries).
    CHECK(a.tried.size() == 19 && a.tried[17] == Setting({kAmdDisplayRbr, 1}) && a.tried[18] == Setting({kAmdDisplayUhbr20, 4}));
    CHECK(out.failures == 19 && a.offs == 18);
  }
  {
    // The failure limit: two attempts allow 20 failures, one short of the 21-entry chain; one attempt stops at the first failure.
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::LtFailed};
    AmdDisplayDpRetryPolicy policy;
    policy.attempts = 2;
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayUhbr20, 4}, policy, &out) == S::Failed);
    CHECK(a.tried.size() == 20 && out.failures == 20 && a.tried[19] == Setting({kAmdDisplayHbr, 1}));
    FakeAttempt one;
    one.time = &time;
    one.results = {Res::LtFailed};
    policy.attempts = 1;
    CHECK(amd_display_dp_train_with_retries(one, time, {kAmdDisplayUhbr20, 4}, policy, &out) == S::Failed);
    CHECK(one.tried.size() == 1 && one.offs == 0);
  }
  {
    // CR fails on every lane at RBR: no fallback, so the next attempt restarts at the requested setting, with the longer delay.
    FakeAttempt a;
    a.time = &time;
    a.results = {Res::CrFailLane0, Res::CrFailLane0, Res::CrFailLane0, Res::CrFailLane0, Res::Success};
    AmdDisplayDpRetryOutcome out;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr2, 4}, AmdDisplayDpRetryPolicy{}, &out) == S::Ok);
    CHECK(a.tried[2] == Setting({kAmdDisplayRbr, 4}) && a.tried[3] == Setting({kAmdDisplayHbr2, 4}));
    CHECK(a.at[3] - a.at[2] == 100000 && out.trained == Setting({kAmdDisplayHbr, 4}));
  }
  {
    FakeAttempt a;
    a.time = &time;
    AmdDisplayDpRetryOutcome out;
    AmdDisplayDpRetryPolicy policy;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr3, 3}, policy, &out) == S::BadArgument);
    policy.attempts = 0;
    CHECK(amd_display_dp_train_with_retries(a, time, {kAmdDisplayHbr3, 4}, policy, &out) == S::BadArgument);
    CHECK(a.tried.empty());
  }
}

}  // namespace

int main() {
  test_settings();
  test_fallback_8b10b();
  test_fallback_table();
  test_uhbr_success();
  test_uhbr_presets();
  test_uhbr_failures();
  test_retries();
  if (g_failed) {
    printf("AmdDisplayDpTrainingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDpTrainingTest: all passed\n");
  return 0;
}

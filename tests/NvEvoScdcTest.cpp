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

// The sink side of HDMI in the NvEvo unit (DisplayEvo.md 12.8.2 SCDC, 12.18.3 FRL training) against the SCDC sink model: register access,
// the TMDS configuration with its reserved bits, the scrambling set-up ordered sink first then SOR, and the FRL training: a clean pass with
// patterns per lane, 3-lane rates ignoring lane 3, holds, FFE steps with wrap, a lower-rate request, timeouts with the retries and their
// pauses, a missing FLT_READY, a missing FRL_START, a sink without FRL, a dead bus and a failing transmitter.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoScdc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoScdc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakeNvEvoScdc;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

// The transmitter, recording what training asked of it.
struct FakeLink final : INvEvoFrlLink {
  std::vector<uint8_t> rates;
  std::vector<Patterns> patterns;
  std::vector<uint32_t> ffe;
  uint32_t starts = 0;
  NvEvoStatus fail_rate = NvEvoStatus::Ok;

  NvEvoStatus frl_rate(uint8_t rate) override {
    rates.push_back(rate);
    return rate != 0 ? fail_rate : NvEvoStatus::Ok;
  }
  NvEvoStatus frl_patterns(const Patterns& p) override {
    patterns.push_back(p);
    return NvEvoStatus::Ok;
  }
  NvEvoStatus frl_ffe(uint32_t level) override {
    ffe.push_back(level);
    return NvEvoStatus::Ok;
  }
  NvEvoStatus frl_start() override {
    ++starts;
    return NvEvoStatus::Ok;
  }
};

bool same(const INvEvoFrlLink::Patterns& p, uint8_t l0, uint8_t l1, uint8_t l2, uint8_t l3) {
  return p.lane[0] == l0 && p.lane[1] == l1 && p.lane[2] == l2 && p.lane[3] == l3;
}

void registers() {
  FakeNvEvoScdc sink;
  NvEvoScdc scdc(sink);
  uint8_t v = 0;
  sink.regs[0x01] = 1;
  CHECK(scdc.read(scdc::kSinkVersion, v) == NvEvoStatus::Ok && v == 1);
  CHECK(scdc.write(scdc::kSourceVersion, 1) == NvEvoStatus::Ok && sink.regs[0x02] == 1);
  uint8_t two[2] = {};
  sink.regs[0x41] = 0x21, sink.regs[0x42] = 0x43;
  CHECK(scdc.read(scdc::kLaneRequest01, ByteView(two, 2)) == NvEvoStatus::Ok && two[0] == 0x21 && two[1] == 0x43);
  CHECK(scdc.read(0x41, ByteView()) == NvEvoStatus::BadArgument);
  // TMDS configuration: reserved bits kept, no write when nothing changes.
  sink.regs[0x20] = 0x80;
  CHECK(scdc.set_tmds_config(true, true) == NvEvoStatus::Ok && sink.regs[0x20] == 0x83);
  const uint64_t writes = sink.writes.size();
  CHECK(scdc.set_tmds_config(true, true) == NvEvoStatus::Ok && sink.writes.size() == writes);
  CHECK(scdc.set_tmds_config(false, true) == NvEvoStatus::Ok && sink.regs[0x20] == 0x81);
  sink.regs[0x21] = 1;
  bool scrambled = false;
  CHECK(scdc.scrambling_status(scrambled) == NvEvoStatus::Ok && scrambled);
  sink.fail = true;
  CHECK(scdc.read(0x01, v) == NvEvoStatus::NoDevice && scdc.write(0x02, 1) == NvEvoStatus::NoDevice);
  CHECK(scdc.set_tmds_config(true, true) == NvEvoStatus::NoDevice && scdc.scrambling_status(scrambled) == NvEvoStatus::NoDevice);
}

void scrambling_setup() {
  EventLog log;
  RegisterModel bar("bar0", 0x1000000, &log);
  FakeDriverTime time;
  FakeNvEvoScdc sink(&log);
  NvEvoScdc scdc(sink);
  NvEvoHdmi hdmi(bar, time, chip(0x124));
  // 4K60 (594 MHz): the sink's TMDS configuration first, then the SOR register.
  CHECK(nv_evo_hdmi_scrambling(hdmi, &scdc, 1, 594000, false) == NvEvoStatus::Ok);
  CHECK(sink.regs[0x20] == 0x03 && bar.peek(0x61cdbc) == 3);
  CHECK(log.in_order({"scdc w 0x20 0x3", "bar0 w 0x61cdbc 0x3"}));
  // Back to a low rate: both off.
  CHECK(nv_evo_hdmi_scrambling(hdmi, &scdc, 1, 148500, false) == NvEvoStatus::Ok && sink.regs[0x20] == 0 && bar.peek(0x61cdbc) == 0);
  // Low-rate scrambling at the sink's request.
  CHECK(nv_evo_hdmi_scrambling(hdmi, &scdc, 1, 148500, true) == NvEvoStatus::Ok && sink.regs[0x20] == 0x01 && bar.peek(0x61cdbc) == 1);
  // No SCDC: a low-rate mode is fine (the SOR only), a high-speed mode is refused without touching anything.
  CHECK(nv_evo_hdmi_scrambling(hdmi, nullptr, 2, 148500, false) == NvEvoStatus::Ok && bar.peek(0x61d5bc) == 0);
  bar.clear_log();
  CHECK(nv_evo_hdmi_scrambling(hdmi, nullptr, 2, 594000, false) == NvEvoStatus::BadArgument && bar.writes().empty());
  // The SOR check comes first: nothing goes to the sink on a chip without the register, or under GSP-RM.
  const uint64_t writes = sink.writes.size();
  NvEvoHdmi gk(bar, time, chip(0xe4));
  CHECK(nv_evo_hdmi_scrambling(gk, &scdc, 0, 594000, false) == NvEvoStatus::Unsupported && sink.writes.size() == writes);
  NvEvoHdmi gsp(bar, time, chip(0x162), true);
  CHECK(nv_evo_hdmi_scrambling(gsp, &scdc, 0, 594000, false) == NvEvoStatus::GspOwned && sink.writes.size() == writes);
  // A sink that does not answer: the SOR is left alone.
  sink.fail = true;
  bar.clear_log();
  CHECK(nv_evo_hdmi_scrambling(hdmi, &scdc, 1, 594000, false) == NvEvoStatus::NoDevice && bar.writes().empty());
}

void frl_clean() {
  FakeDriverTime time;
  FakeNvEvoScdc sink;
  NvEvoScdc scdc(sink);
  FakeLink link;
  NvEvoFrlTrainer t(scdc, link, time);
  // 4 x 12 Gbit/s (rate 6): LTP1 on all lanes, then a mix, then done; FRL_START follows.
  sink.requests[6] = {0x1111, 0x4521, 0x0000};
  sink.regs[0x31] = 0x35;   // a rate left over from before: cleared first
  uint8_t rate = 0;
  CHECK(t.train(6, 2, rate) == NvEvoStatus::Ok && rate == 6 && t.attempts() == 1);
  CHECK(sink.writes_to(0x02) == std::vector<uint8_t>{1});              // version 1 sink: source version 1
  CHECK(sink.writes_to(0x31) == (std::vector<uint8_t>{0x00, 0x26}));   // cleared, then rate 6 with 2 FFE levels
  CHECK(link.rates == std::vector<uint8_t>{6} && link.ffe == std::vector<uint32_t>{0} && link.starts == 1);
  CHECK(link.patterns.size() == 2 && same(link.patterns[0], 1, 1, 1, 1) && same(link.patterns[1], 1, 2, 5, 4));
  // FLT_UPDATE cleared after each request, FRL_START cleared at the end.
  CHECK(sink.writes_to(0x10) == (std::vector<uint8_t>{0x20, 0x20, 0x20, 0x10}) && sink.regs[0x10] == 0);

  // A sink code above 6 is taken as 6; a sink of version 2 gets no source version write.
  FakeNvEvoScdc sink2;
  sink2.regs[0x01] = 2;
  sink2.requests[6] = {0x0000};
  NvEvoScdc scdc2(sink2);
  FakeLink link2;
  NvEvoFrlTrainer t2(scdc2, link2, time);
  CHECK(t2.train(15, 9, rate) == NvEvoStatus::Ok && rate == 6 && sink2.writes_to(0x02).empty());
  CHECK(sink2.writes_to(0x31) == std::vector<uint8_t>{0x36});   // FFE levels capped at 3
  CHECK(t2.train(0, 0, rate) == NvEvoStatus::BadArgument);
}

void frl_three_lanes_hold_ffe() {
  FakeDriverTime time;
  FakeNvEvoScdc sink;
  NvEvoScdc scdc(sink);
  FakeLink link;
  NvEvoFrlTrainer t(scdc, link, time);
  // Rate 2 (3 x 6 Gbit/s): lane 3's nibble is ignored. A hold (3) keeps the patterns; 0xe steps the FFE level (1, 2, then back to 0
  // past the 2 levels announced) and keeps the patterns; reserved 9 leaves lane 0 as it was; done with a junk lane 3.
  sink.requests[2] = {0xf222, 0x0312, 0x00e0, 0x0e00, 0x000e, 0x0559, 0xa000};
  uint8_t rate = 0;
  CHECK(t.train(2, 2, rate) == NvEvoStatus::Ok && rate == 2);
  CHECK(link.ffe == (std::vector<uint32_t>{0, 1, 2, 0}) && t.ffe_level() == 0);
  CHECK(link.patterns.size() == 2 && same(link.patterns[0], 2, 2, 2, 0) && same(link.patterns[1], 2, 5, 5, 0));
  CHECK(link.starts == 1);
}

void frl_lower_rate() {
  FakeDriverTime time;
  FakeNvEvoScdc sink;
  NvEvoScdc scdc(sink);
  FakeLink link;
  NvEvoFrlTrainer t(scdc, link, time);
  // Rate 4 asks for a lower rate on lane 2; rate 3 passes.
  sink.requests[4] = {0x1111, 0x0f00};
  sink.requests[3] = {0x2222, 0x0000};
  uint8_t rate = 0;
  CHECK(t.train(4, 0, rate) == NvEvoStatus::Ok && rate == 3 && t.attempts() == 2);
  CHECK(sink.writes_to(0x31) == (std::vector<uint8_t>{0x04, 0x00, 0x03}));
  CHECK(link.rates == (std::vector<uint8_t>{4, 3}));
  // Every rate asks for lower: TrainingFailed, FRL off on both sides.
  FakeNvEvoScdc sink2;
  NvEvoScdc scdc2(sink2);
  FakeLink link2;
  NvEvoFrlTrainer t2(scdc2, link2, time);
  sink2.requests[2] = {0x0fff};
  sink2.requests[1] = {0x0f00};
  CHECK(t2.train(2, 0, rate) == NvEvoStatus::TrainingFailed && t2.attempts() == 2);
  CHECK(sink2.regs[0x31] == 0 && link2.rates.back() == 0);
}

void frl_timeouts() {
  FakeDriverTime time;
  // The sink never finishes: the first try and three retries, 200 ms apart, then TrainingFailed.
  {
    FakeNvEvoScdc sink;
    NvEvoScdc scdc(sink);
    FakeLink link;
    NvEvoFrlTrainer t(scdc, link, time);
    sink.requests[5] = {0x1111};
    uint8_t rate = 0;
    const uint64_t t0 = time.total_delay_us();
    CHECK(t.train(5, 0, rate) == NvEvoStatus::TrainingFailed && t.attempts() == 4 && sink.rate_writes == 4);
    const uint64_t spent = time.total_delay_us() - t0;
    CHECK(spent >= 4 * NvEvoFrlTrainer::kTrainingTimeoutUs + 3 * NvEvoFrlTrainer::kRetryPauseUs);
    CHECK(spent < 4 * (NvEvoFrlTrainer::kTrainingTimeoutUs + NvEvoFrlTrainer::kPollUs) + 3 * NvEvoFrlTrainer::kRetryPauseUs + 1000);
    CHECK(sink.regs[0x31] == 0 && link.rates.back() == 0);
  }
  // FLT_READY late but within 220 ms: trains. Never: four tries, no rate written to the sink.
  {
    FakeNvEvoScdc sink;
    sink.ready_after_polls = 50;   // 100 ms of 2 ms polls
    sink.requests[1] = {0x0000};
    NvEvoScdc scdc(sink);
    FakeLink link;
    NvEvoFrlTrainer t(scdc, link, time);
    uint8_t rate = 0;
    CHECK(t.train(1, 0, rate) == NvEvoStatus::Ok && rate == 1);
    FakeNvEvoScdc never;
    never.flt_ready = false;
    NvEvoScdc scdc2(never);
    FakeLink link2;
    NvEvoFrlTrainer t2(scdc2, link2, time);
    CHECK(t2.train(1, 0, rate) == NvEvoStatus::TrainingFailed && t2.attempts() == 4 && never.rate_writes == 0);
    CHECK(link2.rates == std::vector<uint8_t>{0});
  }
  // Trained, but FRL_START never comes: a timeout like the others; video is never started.
  {
    FakeNvEvoScdc sink;
    sink.send_frl_start = false;
    sink.requests[3] = {0x0000};
    NvEvoScdc scdc(sink);
    FakeLink link;
    NvEvoFrlTrainer t(scdc, link, time);
    uint8_t rate = 0;
    CHECK(t.train(3, 0, rate) == NvEvoStatus::TrainingFailed && link.starts == 0 && t.attempts() == 4);
  }
}

void frl_failures() {
  FakeDriverTime time;
  uint8_t rate = 0;
  {
    FakeNvEvoScdc sink;
    sink.regs[0x01] = 0;   // sink version 0: no FRL
    NvEvoScdc scdc(sink);
    FakeLink link;
    NvEvoFrlTrainer t(scdc, link, time);
    CHECK(t.train(6, 0, rate) == NvEvoStatus::Unsupported && link.rates.empty());
  }
  {
    FakeNvEvoScdc sink;
    sink.fail = true;
    NvEvoScdc scdc(sink);
    FakeLink link;
    NvEvoFrlTrainer t(scdc, link, time);
    CHECK(t.train(6, 0, rate) == NvEvoStatus::NoDevice);
    CHECK(t.stop() == NvEvoStatus::NoDevice);
  }
  {
    FakeNvEvoScdc sink;
    sink.requests[6] = {0x0000};
    NvEvoScdc scdc(sink);
    FakeLink link;
    link.fail_rate = NvEvoStatus::GspOwned;
    NvEvoFrlTrainer t(scdc, link, time);
    CHECK(t.train(6, 0, rate) == NvEvoStatus::GspOwned && sink.rate_writes == 0);
    link.fail_rate = NvEvoStatus::Ok;
    CHECK(t.stop() == NvEvoStatus::Ok && link.rates.back() == 0 && sink.regs[0x31] == 0);
  }
  CHECK(nv_evo_frl_lanes(0) == 0 && nv_evo_frl_lanes(1) == 3 && nv_evo_frl_lanes(2) == 3 && nv_evo_frl_lanes(3) == 4 && nv_evo_frl_lanes(6) == 4);
  CHECK(nv_evo_frl_gbps(1) == 3 && nv_evo_frl_gbps(3) == 6 && nv_evo_frl_gbps(4) == 8 && nv_evo_frl_gbps(6) == 12 && nv_evo_frl_gbps(15) == 12);
}

}  // namespace

int main() {
  registers();
  scrambling_setup();
  frl_clean();
  frl_three_lanes_hold_ffe();
  frl_lower_rate();
  frl_timeouts();
  frl_failures();
  if (g_failed) {
    printf("NvEvoScdcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoScdcTest: all passed\n");
  return 0;
}

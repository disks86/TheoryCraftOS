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

// Section 15 of Falcon.md (checklist items M1..M3): the recovery of a hung falcon against the falcon model of tests/FakeNvFalcon.hpp, the
// GK20A DVFS loop (counter set-up, sampling, the level decision worked out by hand from 15.2) against a PMU model and a fake clock, and the
// PGOB sequences of GK104 (fuse check, War00C800_0) and GK110/GK208 (the table) against a BAR0 model whose busy bits clear as the
// hardware's would.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconSequences.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;
using W = drivertest::RegisterModel::Write;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}
NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine) {
  NvFalconConfig config;
  if (nv_falcon_config(chip_of(chipset), engine, {}, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

// --- 15.1

void test_recovery() {
  FakeNvGpu gpu(0x12000000);
  const NvFalconConfig config = config_for(0x120, NvFalconEngine::Pmu);
  FakeNvFalcon::Options o;
  o.base = config.base;
  o.pmc_mask = config.pmc_enable;
  o.fbif = config.fbif;
  FakeNvFalcon model(gpu, o);
  gpu.bar.poke(0x200, config.pmc_enable);
  model.reset_lines_changed();
  NvFalcon falcon(gpu.bar, gpu.time, config);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  gpu.time.advance(1000);

  // The falcon hangs while running: an exception at PC 0x1234 (cause 3), an external error and a trace of three PCs.
  model.on_start = nullptr;
  falcon.start_cpu();
  model.set_trace({0x100, 0x104, 0x1234});
  gpu.bar.poke(config.base + 0x0d0, 0x1234 | (3u << 20) | (1u << 28));
  gpu.bar.poke(config.base + 0x16c, 0x80000000u | (1u << 24) | 0x1230);
  gpu.bar.poke(config.base + 0x168, 0x00c0ffee);
  const uint32_t resets = model.resets();
  NvFalconAcrState acr;
  NvFalconRecovery recovery;
  CHECK(nv_falcon_recover(falcon, chip_of(0x120), NvFalconLoadKind::Host, acr, &recovery) == NvFalconStatus::Ok);
  CHECK(!recovery.halted);
  CHECK(recovery.trace.count == 3 && recovery.trace.pc[2] == 0x1234);
  CHECK(recovery.exception.pc == (0x1234 | (1u << 20)) && recovery.exception.cause == 3);
  CHECK(recovery.external.valid && recovery.external.address == 0x00c0ffee && recovery.external.pc == 0x1230 && recovery.external.status == 1);
  CHECK(gpu.bar.peek(config.base + 0x16c) == 0);   // cleared
  CHECK(recovery.reload == NvFalconReload::Host);
  CHECK(model.resets() == resets + 1);
  const auto masks = gpu.bar.writes_to(config.base + 0x014);
  CHECK(!masks.empty() && masks.back() == 0xffffffffu);
  CHECK(gpu.bar.wrote_in_order({W{config.base + 0x014, 0xffffffff}, W{0x200, 0}}));   // masked before the reset

  // An LS falcon: bootstrapped again while the WPR is loaded, after the HS load image once it was unloaded.
  acr.loaded();
  CHECK(nv_falcon_recover(falcon, chip_of(0x120), NvFalconLoadKind::Ls, acr, &recovery) == NvFalconStatus::Ok);
  CHECK(recovery.reload == NvFalconReload::AcrBootstrap && !recovery.external.valid);
  acr.unloaded();
  CHECK(!acr.ls_bootstrap_allowed());
  CHECK(nv_falcon_recover(falcon, chip_of(0x120), NvFalconLoadKind::Ls, acr, &recovery) == NvFalconStatus::Ok);
  CHECK(recovery.reload == NvFalconReload::AcrLoadThenBootstrap);
  // A halted falcon is reported as such.
  model.halt(0x1);
  CHECK(nv_falcon_recover(falcon, chip_of(0x120), NvFalconLoadKind::Host, acr, &recovery) == NvFalconStatus::Ok && recovery.halted);
  // No ACR before GM200; FECS has its own reset; a dead GPU fails the reset.
  CHECK(nv_falcon_recover(falcon, chip_of(0x0e4), NvFalconLoadKind::Ls, acr, &recovery) == NvFalconStatus::BadArgument);
  NvFalcon fecs(gpu.bar, gpu.time, config_for(0x120, NvFalconEngine::Fecs));
  CHECK(nv_falcon_recover(fecs, chip_of(0x120), NvFalconLoadKind::Host, acr, &recovery) == NvFalconStatus::BadArgument);
  gpu.bar.set_dead(true);
  CHECK(nv_falcon_recover(falcon, chip_of(0x120), NvFalconLoadKind::Host, acr, &recovery) != NvFalconStatus::Ok);
  gpu.bar.set_dead(false);
}

// --- 15.2

class FakeClock : public INvFalconDvfsClock {
 public:
  explicit FakeClock(uint32_t count) : count_(count) {}
  uint32_t state_count() override { return count_; }
  uint32_t current_state() override { return state_; }
  NvFalconStatus set_state(uint32_t state) override {
    sets.push_back(state);
    if (fail) return NvFalconStatus::Timeout;
    state_ = state;
    return NvFalconStatus::Ok;
  }
  std::vector<uint32_t> sets;
  bool fail = false;
  uint32_t count_, state_ = 0;
};

void test_dvfs_decision() {
  // Worked out from 15.2 step 5 with 6 states.
  CHECK(nv_falcon_dvfs_decide(95, 1, 6) == 3);    // max load: + 6/3
  CHECK(nv_falcon_dvfs_decide(91, 5, 6) == 5);    // capped at n - 1
  CHECK(nv_falcon_dvfs_decide(90, 2, 6) == 3);    // not above 90: 200/70 = 2, /2 = 1
  CHECK(nv_falcon_dvfs_decide(70, 3, 6) == 3);    // on target
  CHECK(nv_falcon_dvfs_decide(84, 3, 6) == 4);    // 140/70 = 2, /2 = 1
  CHECK(nv_falcon_dvfs_decide(83, 3, 6) == 3);    // 130/70 = 1, /2 = 0
  CHECK(nv_falcon_dvfs_decide(56, 3, 6) == 2);    // -140/70 = -2, /2 = -1
  CHECK(nv_falcon_dvfs_decide(57, 3, 6) == 3);    // -130/70 = -1, /2 = 0 (toward zero)
  CHECK(nv_falcon_dvfs_decide(0, 3, 6) == 0);     // -700/70 = -10, /2 = -5, clamped
  CHECK(nv_falcon_dvfs_decide(50, 9, 6) == 4);    // a level past the top is taken as the top: 5 - 1
  CHECK(nv_falcon_dvfs_decide(95, 2, 0) == 2);    // no states
  CHECK(nv_falcon_dvfs_decide(95, 0, 1) == 0);
}

void test_dvfs() {
  FakeNvGpu gpu(0x0ea00000);
  const NvFalconConfig config = config_for(0x0ea, NvFalconEngine::Pmu);
  CHECK(config.base == 0x10a000);
  // Writing bit 31 resets a count (15.2).
  for (uint32_t r : {0x10a508u, 0x10a578u}) {
    gpu.bar.define(r).on_write([&gpu, r](uint64_t v) {
      if (v & 0x80000000u) gpu.bar.poke(r, 0);
    });
  }
  NvFalcon pmu(gpu.bar, gpu.time, config);
  NvFalconGk20aDvfs dvfs(pmu);
  NvFalconDvfsSample s;
  CHECK(dvfs.sample(nullptr, &s) == NvFalconStatus::NotProbed);
  CHECK(dvfs.init(chip_of(0x0e4)) == NvFalconStatus::Unsupported);
  CHECK(dvfs.init(chip_of(0x0ea)) == NvFalconStatus::Ok);
  CHECK(gpu.bar.wrote_exactly({W{0x10a504, 0x00200001}, W{0x10a50c, 2}, W{0x10a57c, 3}}));
  CHECK(dvfs.next_delay_us() == 2'000'000);

  FakeClock clock(6);
  clock.state_ = 2;
  // 95 % busy: avg (0 + 95) / 2 = 47 -> (-230/70 = -3) / 2 = -1: level 1.
  gpu.bar.clear_log();
  gpu.bar.poke(0x10a508, 950);
  gpu.bar.poke(0x10a578, 0x80000000u | 1000);   // bit 31 is not part of the count
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::Ok);
  CHECK(s.busy == 950 && s.total == 1000 && s.utilization == 95 && s.average == 47 && s.decided && s.level == 1 && s.changed);
  CHECK(gpu.bar.wrote_exactly({W{0x10a508, 0x80000000}, W{0x10a578, 0x80000000}}));
  CHECK(dvfs.next_delay_us() == 100'000);
  // 100 % twice more: avg 73 -> (30/70 = 0): stays; then 86 -> (160/70 = 2) / 2 = 1: level 2.
  gpu.bar.poke(0x10a508, 1000);
  gpu.bar.poke(0x10a578, 1000);
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::Ok && s.average == 73 && s.level == 1 && !s.changed);
  gpu.bar.poke(0x10a508, 2000);
  gpu.bar.poke(0x10a578, 1000);   // busy above total counts as 100 %
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::Ok && s.utilization == 100 && s.average == 86 && s.level == 2 && s.changed);
  // Again: avg 93 > 90: + 6/3.
  gpu.bar.poke(0x10a508, 1000);
  gpu.bar.poke(0x10a578, 1000);
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::Ok && s.average == 93 && s.level == 4);
  CHECK(clock.sets.size() == 3 && clock.sets[2] == 4);
  // No clock: counters read and reset, no decision, the average kept.
  gpu.bar.clear_log();
  CHECK(dvfs.sample(nullptr, &s) == NvFalconStatus::Ok && !s.decided && s.average == 93);
  CHECK(gpu.bar.writes_to(0x10a508).size() == 1 && gpu.bar.writes_to(0x10a578).size() == 1);
  // A period without counted cycles: no decision.
  gpu.bar.poke(0x10a578, 0);
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::Ok && !s.decided && dvfs.average() == 93);
  // The clock refuses the state.
  gpu.bar.poke(0x10a508, 0);
  gpu.bar.poke(0x10a578, 100);
  clock.fail = true;
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::Timeout && s.decided && !s.changed);
  // A dead GPU.
  gpu.bar.poke(0x10a508, 0xffffffff);
  CHECK(dvfs.sample(&clock, &s) == NvFalconStatus::DeviceLost);
}

// --- 15.3

// BAR0 for PGOB: the fuse window, the GK110 table registers (bit 31 clears once written, unless stuck) and the War00C800 control (bit 30
// sets after a write with bit 31, unless stuck).
struct PgobGpu {
  explicit PgobGpu(uint32_t chipset) : gpu(chipset << 20) {
    gpu.bar.poke(0x200, 0x08001100);   // PGRAPH on, BLG on, another engine
    gpu.bar.poke(0x021000, 0x10);
    gpu.bar.define(0x02141c).on_read([this](uint64_t v) {
      if ((gpu.bar.peek(0x021000) & 1) == 0) fuse_closed_read = true;
      return v;
    });
    for (uint32_t r : {0x020520u, 0x020524u, 0x020528u, 0x02052cu, 0x020530u}) {
      gpu.bar.define(r).on_write([this, r](uint64_t v) {
        if (r != stuck) gpu.bar.poke(r, v & 0x7fffffffu);
      });
    }
    gpu.bar.define(0x00c800).on_write([this](uint64_t v) {
      if ((v & 0x80000000u) && !war_stuck) gpu.bar.poke(0x00c800, v | 0x40000000u);
    });
  }
  FakeNvGpu gpu;
  uint32_t stuck = 0;
  bool war_stuck = false, fuse_closed_read = false;
};

std::vector<W> pgob_head() {
  return {W{0x200, 0x08000100}, W{0x200, 0x08000100}, W{0x10a78c, 2}, W{0x10a78c, 3}, W{0x10a78c, 2}};
}

void test_pgob_gk104() {
  {  // fuse set: the whole sequence, disable, then War00C800 for 0xe7 (one control value)
    PgobGpu p(0x0e7);
    p.gpu.bar.poke(0x02141c, 1);
    p.gpu.bar.poke(0x020004, 0x00000005);
    const uint64_t before = p.gpu.time.now_us();
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0e7), false, true, &r) == NvFalconStatus::Ok);
    CHECK(r.applied && r.timeouts == 0);
    CHECK(!p.fuse_closed_read);
    CHECK(p.gpu.time.now_us() - before >= 100'000);
    CHECK(p.gpu.bar.wrote_exactly({W{0x021000, 0x11}, W{0x021000, 0x10},
                                   W{0x200, 0x08000100}, W{0x200, 0x08000100}, W{0x10a78c, 2}, W{0x10a78c, 3}, W{0x10a78c, 2},
                                   W{0x020004, 0x40000005},
                                   W{0x10a78c, 0}, W{0x10a78c, 1}, W{0x10a78c, 0}, W{0x200, 0x00000100}, W{0x200, 0x00001100},
                                   W{0xc800, 0}, W{0xc808, 0}, W{0xc800, 0x8000a41f | 0x02000000}, W{0xc804, 0}, W{0xc804, 0}, W{0xc804, 0},
                                   W{0xc804, 0}, W{0xc804, 0}, W{0xc804, 0}, W{0xc800, 0},
                                   W{0xc800, 0}, W{0xc808, 0}, W{0xc800, 0x80000421 | 0x02000000}, W{0xc804, 0}, W{0xc800, 0}}));
  }
  {  // enable on GK104: bits 31:30 = 0b11; four control values; War00C800 off
    PgobGpu p(0x0e4);
    p.gpu.bar.poke(0x02141c, 0xff);
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0e4), true, false, &r) == NvFalconStatus::Ok && r.applied);
    CHECK(p.gpu.bar.peek(0x020004) == 0xc0000000u);
    CHECK(p.gpu.bar.writes_to(0xc800).empty());
    PgobGpu q(0x0e4);
    q.gpu.bar.poke(0x02141c, 1);
    CHECK(nv_falcon_pgob(q.gpu.bar, q.gpu.time, chip_of(0x0e4), true, true, &r) == NvFalconStatus::Ok);
    const auto controls = q.gpu.bar.writes_to(0xc800);
    CHECK(controls.size() == 4 * 2 * 3);   // per magic_: 0, c, 0
    CHECK(controls[1] == (0x8000a41fu | 0x04000000u) && controls[22] == (0x80000421u | 0x0e000000u));
    CHECK(q.gpu.bar.writes_to(0xc804).size() == 4 * 7);
  }
  {  // the War00C800 control never becomes ready: 0x00c800 = 0 anyway, no data words, the timeouts counted
    PgobGpu p(0x0e6);
    p.gpu.bar.poke(0x02141c, 1);
    p.war_stuck = true;
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0e6), false, true, &r) == NvFalconStatus::Ok);
    CHECK(r.timeouts == 6 && p.gpu.bar.writes_to(0xc804).empty());
    CHECK(p.gpu.bar.peek(0xc800) == 0);
  }
  {  // fuse clear: only the fuse read, the window restored
    PgobGpu p(0x0e4);
    NvFalconPgobResult r;
    r.applied = true;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0e4), false, true, &r) == NvFalconStatus::Ok && !r.applied);
    CHECK(p.gpu.bar.wrote_exactly({W{0x021000, 0x11}, W{0x021000, 0x10}}));
  }
  {  // dead
    PgobGpu p(0x0e4);
    p.gpu.bar.set_dead(true);
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0e4), false, true, &r) == NvFalconStatus::DeviceLost);
  }
}

void test_pgob_gk110() {
  for (uint32_t chipset : {0x0f0u, 0x0f1u, 0x106u, 0x108u}) {
    PgobGpu p(chipset);
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(chipset), true, true, &r) == NvFalconStatus::Ok && r.applied && r.timeouts == 0);
    std::vector<W> want = pgob_head();
    want.push_back(W{0x0206b4, 0});
    for (const auto& w : seq::kPgobGk110) want.push_back(W{w.reg, w.value});
    for (const auto& w : std::vector<W>{W{0x10a78c, 0}, W{0x10a78c, 1}, W{0x10a78c, 0}, W{0x200, 0x00000100}, W{0x200, 0x00001100}}) want.push_back(w);
    CHECK(p.gpu.bar.wrote_exactly(want));
    CHECK(p.gpu.bar.read_count(0x02141c) == 0 && p.gpu.bar.writes_to(0x020004).empty() && p.gpu.bar.writes_to(0xc800).empty());
    CHECK(p.gpu.bar.read_count(0x02052c) >= 8);   // each write polled
  }
  // The table's first entry check: 0x020520 = 0xfffffffc, last 0x020528 = 0xfffffffc.
  CHECK(seq::kPgobGk110[0].reg == 0x020520 && seq::kPgobGk110[0].value == 0xfffffffc);
  CHECK(seq::kPgobGk110[15].reg == 0x020528 && seq::kPgobGk110[15].value == 0xfffffffc);
  {  // a register that stays busy: each of its writes waits 2 s, the sequence finishes
    PgobGpu p(0x0f0);
    p.stuck = 0x020524;
    const uint64_t before = p.gpu.time.now_us();
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0f0), false, true, &r) == NvFalconStatus::Ok && r.timeouts == 4);
    CHECK(p.gpu.time.now_us() - before >= 4 * kPgobPollTimeoutUs);
    CHECK(p.gpu.bar.peek(0x200) == 0x00001100);
  }
  {  // chips without PGOB
    PgobGpu p(0x0e4);
    NvFalconPgobResult r;
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x0ea), false, true, &r) == NvFalconStatus::Unsupported);
    CHECK(nv_falcon_pgob(p.gpu.bar, p.gpu.time, chip_of(0x117), false, true, &r) == NvFalconStatus::Unsupported);
    CHECK(p.gpu.bar.write_count() == 0);
    CHECK(nv_falcon_pgob_kind(chip_of(0x0e7)) == NvFalconPgobKind::Gk104 && nv_falcon_pgob_kind(chip_of(0x108)) == NvFalconPgobKind::Gk110);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_recovery();
  test_dvfs_decision();
  test_dvfs();
  test_pgob_gk104();
  test_pgob_gk110();
  if (g_failed) {
    printf("NvFalconPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconPowerTest: all passed\n");
  return 0;
}

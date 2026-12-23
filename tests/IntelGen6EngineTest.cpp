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

// Engine start, stop and tail writes of the Sandy Bridge unit (Gen6SandyBridge.md 7.4, 10.3, 10.7, 15.5 step 2, 15.6) against the ring
// model of tests/FakeIntelGen6Engines.hpp: the exact write order of each sequence, every timeout with its documented length and what it
// leaves behind, the logged-only conditions, a dead device, and three threads driving the three engines at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Engines.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Engines;
using drivertest::FakeIntelGen6Gt;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

IntelMemDevice snb() { return identify(0x8086, 0x0126, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

struct Rig {
  Rig() : rings(gt), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()), engines(uncore) {
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start();
    gt.regs.clear_log();
  }
  // The writes of the engine's block and the video-only registers, forcewake left out.
  std::vector<RegisterModel::Write> ring_writes() {
    std::vector<RegisterModel::Write> out;
    for (const auto& w : gt.regs.writes())
      if (w.offset != FakeIntelGen6Gt::kForcewake) out.push_back(w);
    return out;
  }
  FakeIntelGen6Gt gt;
  FakeIntelGen6Engines rings;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  IntelGen6Engines engines;
  bool started = false;
};

bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& want) {
  if (got.size() != want.size()) return false;
  for (size_t i = 0; i < got.size(); ++i)
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) return false;
  return true;
}

EngineStart ring_at(uint64_t ring, uint64_t page) {
  EngineStart s;
  s.ring_ggtt = ring;
  s.status_page = page;
  return s;
}

void test_start_render() {
  Rig r;
  CHECK(r.started);
  EngineStart s = ring_at(0x100000, 0x200000);
  s.ppgtt = true;
  s.directory_base = 0x7FE00000;
  EngineReport report;
  CHECK(r.engines.start(Engine::Render, s, &report) == MemStatus::Ok);
  CHECK(report.failed == EngineStep::None && !report.was_not_idle && !report.sync_flush_timeout);
  // 7.4 steps 1 to 13, exactly.
  CHECK(same(r.ring_writes(), {
      {0x2034, 0},                 // 1: HEAD = TAIL
      {0x203C, 0},                 //    CTL
      {0x2034, 0},                 //    HEAD
      {0x2030, 0},                 //    TAIL
      {0x4080, 0x200000},          // 2: status page (base + 0x2080)
      {0x2098, 0xFFFFFFFE},        // 3: HWSTAM, user interrupt left unmasked
      {0x20C0, 0x02200220},        // 5: TLB invalidate and sync flush
      {0x2038, 0x100000},          // 7: START
      {0x2220, 0xFFFFFFFF},        // 8: DCLV
      {0x2228, 0x7FE00000},        //    DIR_BASE
      {0x2034, 0},                 // 9: HEAD
      {0x2030, 0},                 // 10: TAIL
      {0x203C, 0x3001},            // 11: 16 KiB, valid
      {0x209C, 0x01000000},        // 13: stop bit cleared
  }) || (r.gt.regs.dump_writes(), false));
  // The status page and the posting read of HEAD were read back.
  CHECK(r.gt.regs.read_count(0x4080) >= 1 && r.gt.regs.read_count(0x2034) >= 3);
  CHECK(report.ctl == 0x3001 && report.start == 0x100000);
  CHECK(r.gt.regs.violations().empty());
  CHECK(r.fw.users(Domain::Render) == 0);   // forcewake released
}

void test_start_video_blitter() {
  Rig r;
  EngineStart s = ring_at(0x10000, 0x20000);
  CHECK(r.engines.start(Engine::Video, s, nullptr) == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0x14080) == std::vector<uint64_t>{0x20000});      // the Linux register (status file: the PRM's 0x4180)
  CHECK(r.gt.regs.writes_to(0x12098) == std::vector<uint64_t>{0xFFFFFFFF});
  CHECK(r.gt.regs.writes_to(0x12220).empty());                                 // no PPGTT asked for
  r.gt.regs.clear_log();
  CHECK(r.engines.start(Engine::Blitter, ring_at(0x30000, 0x40000), nullptr) == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0x24080) == std::vector<uint64_t>{0x40000});
  CHECK(r.gt.regs.writes_to(0x22098) == std::vector<uint64_t>{0xFFFFFFFF});
  CHECK(r.gt.regs.writes_to(0x2223C).empty() && r.gt.regs.writes_to(0x2203C).back() == 0x3001);
  // Resuming a ring with queued requests (step 9 and 14): HEAD at 0x100, then the queued tail written (which the model executes).
  r.gt.regs.clear_log();
  s = ring_at(0x30000, 0x40000);
  s.head = 0x100;
  s.queued_tail = 0x180;
  CHECK(r.engines.start(Engine::Blitter, s, nullptr) == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0x22030) == (std::vector<uint64_t>{0, 0x100, 0x180}));
  CHECK(r.rings.snapshot(2).head == 0x180);
  // The video engine's queued tail goes through the wake sequence of 10.3.
  r.gt.regs.clear_log();
  s = ring_at(0x10000, 0x20000);
  s.queued_tail = 0x40;
  CHECK(r.engines.start(Engine::Video, s, nullptr) == MemStatus::Ok);
  const auto w = r.ring_writes();
  CHECK(w.size() >= 4);
  if (w.size() >= 4) {
    const size_t n = w.size();
    CHECK(w[n - 4].offset == 0x12050 && w[n - 4].value == 0x00010001);   // sleep message disabled
    CHECK(w[n - 3].offset == 0x12198 && w[n - 3].value == 0);            // RNCID, 64 bits
    CHECK(w[n - 2].offset == 0x12030 && w[n - 2].value == 0x40);         // TAIL
    CHECK(w[n - 1].offset == 0x12050 && w[n - 1].value == 0x00010000);   // re-enabled
  }
}

void test_start_logged_conditions() {
  // Not idle at step 4 and a sync flush that never finishes: logged, the start goes on.
  Rig r;
  r.rings.with(0, [](FakeIntelGen6Engines::Engine& e) {
    e.never_idle = true;
    e.sync_flush_stuck = true;
  });
  EngineReport report;
  const uint64_t before = r.time.total_delay_us();
  CHECK(r.engines.start(Engine::Render, ring_at(0x1000, 0x2000), &report) == MemStatus::Ok);
  CHECK(report.was_not_idle && report.sync_flush_timeout);
  CHECK(r.time.total_delay_us() - before >= IntelGen6Engines::kSyncFlushUs);
}

void test_start_failures() {
  // Step 1: HEAD does not read 0 after the stop.
  {
    Rig r;
    r.rings.with(0, [](FakeIntelGen6Engines::Engine& e) {
      e.head_stuck = true;
      e.stuck_head = 0x40;
    });
    EngineReport report;
    CHECK(r.engines.start(Engine::Render, ring_at(0x1000, 0x2000), &report) == MemStatus::Timeout);
    CHECK(report.failed == EngineStep::StopRing && report.head == 0x40);
    CHECK(r.gt.regs.writes_to(0x4080).empty() && r.gt.regs.writes_to(0x203C) == std::vector<uint64_t>{0});
    CHECK(r.fw.users(Domain::Render) == 0);
  }
  // Step 9: HEAD does not take the resume offset within 50 ms; the ring is left disabled.
  {
    Rig r;
    r.rings.with(0, [](FakeIntelGen6Engines::Engine& e) {
      e.head_stuck = true;
      e.stuck_head = 0;
    });
    EngineStart s = ring_at(0x1000, 0x2000);
    s.head = 0x200;
    s.queued_tail = 0x200;
    EngineReport report;
    const uint64_t before = r.time.total_delay_us();
    CHECK(r.engines.start(Engine::Render, s, &report) == MemStatus::Timeout);
    CHECK(report.failed == EngineStep::Head && r.time.total_delay_us() - before >= IntelGen6Engines::kHeadRetryUs);
    CHECK(r.gt.regs.writes_to(0x2034).size() > 10);   // rewritten while waiting
    CHECK(r.gt.regs.writes_to(0x203C).back() == 0 && r.gt.regs.writes_to(0x2030).size() == 1);
  }
  // Step 10: TAIL does not match HEAD.
  {
    Rig r;
    r.rings.with(2, [](FakeIntelGen6Engines::Engine& e) { e.tail_drops = true; });
    EngineStart s = ring_at(0x1000, 0x2000);
    s.head = 0x80;
    s.queued_tail = 0x80;
    EngineReport report;
    CHECK(r.engines.start(Engine::Blitter, s, &report) == MemStatus::Invalid);
    CHECK(report.failed == EngineStep::TailCheck && report.head == 0x80 && report.tail == 0);
    CHECK(r.gt.regs.writes_to(0x2203C) == std::vector<uint64_t>{0});   // CTL never enabled
  }
  // Step 12: the valid bit never sets in 5 ms; CTL, HEAD, TAIL and START are reported and the ring is disabled again.
  {
    Rig r;
    r.rings.with(1, [](FakeIntelGen6Engines::Engine& e) { e.never_valid = true; });
    EngineReport report;
    const uint64_t before = r.time.total_delay_us();
    CHECK(r.engines.start(Engine::Video, ring_at(0x5000, 0x6000), &report) == MemStatus::Timeout);
    CHECK(report.failed == EngineStep::Valid && report.start == 0x5000 && report.ctl == 0x3000);
    CHECK(r.time.total_delay_us() - before >= IntelGen6Engines::kValidUs);
    CHECK(r.gt.regs.writes_to(0x1203C) == (std::vector<uint64_t>{0, 0x3001, 0}));
    CHECK(r.gt.regs.writes_to(0x1209C).empty());   // never let run
    CHECK(r.fw.users(Domain::Render) == 0);
  }
  // Arguments the section does not allow: nothing is written.
  {
    Rig r;
    EngineStart bad = ring_at(0x1000, 0x2000);
    bad.ring_size = 6000;
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    bad.ring_size = 4u << 20;
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    bad = ring_at(0x1001, 0x2000);
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    bad = ring_at(0x1000, uint64_t{1} << 32);
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    bad = ring_at(0x1000, 0x2000);
    bad.head = 4;
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    bad.head = 16 * 1024;
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    bad.head = 0;
    bad.ppgtt = true;
    bad.directory_base = 0x1234;
    CHECK(r.engines.start(Engine::Render, bad, nullptr) == MemStatus::BadArgument);
    CHECK(r.ring_writes().empty());
  }
  // A dead device; a well that never wakes.
  {
    Rig r;
    r.gt.regs.set_dead(true);
    EngineReport report;
    const MemStatus st = r.engines.start(Engine::Render, ring_at(0x1000, 0x2000), &report);
    CHECK(st == MemStatus::Dead || st == MemStatus::NoWake);
  }
  {
    FakeIntelGen6Gt gt(FakeIntelGen6Gt::Mode::Never);
    FakeIntelGen6Engines rings(gt);
    FakeDriverTime time;
    IntelMemForcewake fw(gt.regs, time, fw_config());
    IntelMemUncore uncore(gt.regs, time, fw, snb());
    (void)fw.reset();
    (void)uncore.start();
    IntelGen6Engines engines(uncore);
    EngineReport report;
    CHECK(engines.start(Engine::Render, ring_at(0x1000, 0x2000), &report) != MemStatus::Ok && report.failed == EngineStep::Wake);
    CHECK(gt.regs.writes_to(0x2030).empty());
  }
}

void test_stop() {
  // An idle engine: stop bit, then the ring registers cleared.
  {
    Rig r;
    CHECK(r.engines.start(Engine::Render, ring_at(0x1000, 0x2000), nullptr) == MemStatus::Ok);
    CHECK(r.engines.write_tail(Engine::Render, 0x40) == MemStatus::Ok);
    r.gt.regs.clear_log();
    EngineReport report;
    CHECK(r.engines.stop(Engine::Render, &report) == MemStatus::Ok && !report.stop_timeout);
    CHECK(same(r.ring_writes(), {{0x209C, 0x01000100}, {0x2034, 0x40}, {0x203C, 0}, {0x2034, 0}, {0x2030, 0}}) || (r.gt.regs.dump_writes(), false));
  }
  // Never idle but HEAD == TAIL: accepted as stopped, after the full wait.
  {
    Rig r;
    r.rings.with(2, [](FakeIntelGen6Engines::Engine& e) { e.never_idle = true; });
    EngineReport report;
    const uint64_t before = r.time.total_delay_us();
    CHECK(r.engines.stop(Engine::Blitter, &report) == MemStatus::Ok && !report.stop_timeout);
    CHECK(r.time.total_delay_us() - before >= IntelGen6Engines::kIdlePollUs - IntelGen6Engines::kPollStepUs);
  }
  // A hung engine (HEAD behind TAIL, never idle): Timeout, but the registers are cleared for the reset that follows.
  {
    Rig r;
    CHECK(r.engines.start(Engine::Video, ring_at(0x1000, 0x2000), nullptr) == MemStatus::Ok);
    r.rings.with(1, [](FakeIntelGen6Engines::Engine& e) {
      e.hung = true;
      e.never_idle = true;
    });
    CHECK(r.engines.write_tail(Engine::Video, 0x80) == MemStatus::Ok);
    EngineReport report;
    CHECK(r.engines.stop(Engine::Video, &report) == MemStatus::Timeout);
    CHECK(report.failed == EngineStep::Idle && report.stop_timeout && report.head == 0 && report.tail == 0x80);
    CHECK(r.gt.regs.writes_to(0x1203C).back() == 0 && r.rings.snapshot(1).head == 0 && r.rings.snapshot(1).tail == 0);
  }
  // HEAD never clears: retried for 20 ms (15.5 step 2).
  {
    Rig r;
    r.rings.with(0, [](FakeIntelGen6Engines::Engine& e) {
      e.head_stuck = true;
      e.stuck_head = 0x100;
    });
    EngineReport report;
    const uint64_t before = r.time.total_delay_us();
    CHECK(r.engines.stop(Engine::Render, &report) == MemStatus::Timeout && report.failed == EngineStep::ClearRegisters);
    CHECK(r.time.total_delay_us() - before >= IntelGen6Engines::kClearRetryUs);
    CHECK(r.gt.regs.writes_to(0x203C).size() > 2);
  }
}

void test_tail_and_waits() {
  Rig r;
  CHECK(r.engines.start(Engine::Render, ring_at(0x1000, 0x2000), nullptr) == MemStatus::Ok);
  CHECK(r.engines.write_tail(Engine::Render, 0x48) == MemStatus::Ok);
  uint32_t head = 0;
  CHECK(r.engines.read_head(Engine::Render, &head) == MemStatus::Ok && head == 0x48);
  CHECK(r.engines.write_tail(Engine::Render, 0x44) == MemStatus::BadArgument);
  CHECK(r.engines.write_tail(Engine::Render, 0x200000) == MemStatus::BadArgument);
  // The video engine asleep: the tail is written all the same, Timeout after 1 ms.
  CHECK(r.engines.start(Engine::Video, ring_at(0x3000, 0x4000), nullptr) == MemStatus::Ok);
  r.rings.set_video_asleep(true);
  const uint64_t before = r.time.total_delay_us();
  CHECK(r.engines.write_tail(Engine::Video, 0x10) == MemStatus::Timeout);
  CHECK(r.time.total_delay_us() - before >= 1000 && r.rings.snapshot(1).tail == 0x10);
  r.rings.set_video_asleep(false);
  // RING_CTL bits 10 and 11 (15.6).
  bool sem = false, ev = false;
  r.rings.with(2, [](FakeIntelGen6Engines::Engine& e) { e.semaphore_wait = true; });
  CHECK(r.engines.waiting(Engine::Blitter, &sem, &ev) == MemStatus::Ok && sem && !ev);
  r.gt.regs.clear_log();
  CHECK(r.engines.release_wait(Engine::Blitter, IntelGen6Engines::kCtlSemaphoreWait) == MemStatus::Ok);
  CHECK(r.engines.waiting(Engine::Blitter, &sem, &ev) == MemStatus::Ok && !sem && !ev);
  CHECK(r.gt.regs.writes_to(0x2203C) == std::vector<uint64_t>{1u << 10});   // the ring was never started: size and valid 0
  CHECK(r.engines.release_wait(Engine::Blitter, 3u << 10) == MemStatus::BadArgument);
  CHECK(r.engines.release_wait(Engine::Blitter, 1) == MemStatus::BadArgument);
  r.rings.with(0, [](FakeIntelGen6Engines::Engine& e) { e.event_wait = true; });
  CHECK(r.engines.release_wait(Engine::Render, IntelGen6Engines::kCtlEventWait) == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0x203C).back() == (0x3001u | (1u << 11)));   // size and valid kept
  CHECK(engine_name(Engine::Video)[0] == 'v' && engine_step_name(EngineStep::Valid)[0] == 'r');
}

void test_threads() {
  Rig r;
  std::vector<std::thread> threads;
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    threads.emplace_back([&r, e] {
      const Engine engine = static_cast<Engine>(e);
      for (uint32_t i = 0; i < 40; ++i) {
        CHECK(r.engines.start(engine, ring_at(0x10000 * (e + 1), 0x100000 + 0x1000 * e), nullptr) == MemStatus::Ok);
        CHECK(r.engines.write_tail(engine, 0x100) == MemStatus::Ok);
        CHECK(r.engines.stop(engine, nullptr) == MemStatus::Ok);
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(r.fw.users(Domain::Render) == 0);
  for (const auto& v : r.gt.regs.violations()) printf("violation: %s\n", v.c_str());
  CHECK(r.gt.regs.violations().empty());
}

}  // namespace

int main() {
  test_start_render();
  test_start_video_blitter();
  test_start_logged_conditions();
  test_start_failures();
  test_stop();
  test_tail_and_waits();
  test_threads();
  if (g_failed) {
    printf("IntelGen6EngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6EngineTest: all passed\n");
  return 0;
}

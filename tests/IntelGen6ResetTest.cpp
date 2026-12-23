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

// Error capture and the full GT reset of the Sandy Bridge unit (Gen6SandyBridge.md 5.1 to 5.4, 10.3, 14.4, 15.5, 15.6) against the GT
// and ring models: the record's registers, the fault decoding, the error clearing of step 7 (write-one-to-clear and plain EIR, stuck bits
// masked in EMR with GEN2_IIR bit 15, fault valid bits), the reset's order (engines stopped, GDRST written raw twice with forcewake held,
// 2 ms polls, 50 us settling, forcewake bookkeeping, then the error state), three attempts and the wedged verdict, an engine that does
// not stop, a dead device, and two threads resetting at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Engines.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Reset.hpp"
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

constexpr uint32_t kGdrst = 0x941C, kEir = 0x20B0, kEmr = 0x20B4, kGen2Iir = 0x20A4, kPgtblEr = 0x2024, kIpeir = 0x2064;
constexpr uint32_t kFaults[3] = {0x4094, 0x4194, 0x4294};
constexpr uint8_t kAll = 7;

IntelMemDevice snb() { return identify(0x8086, 0x0102, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

// GDRST: bit 0 clears `clear_after` reads after each write (never with `stuck`); each write records whether forcewake was held and
// whether the GT FIFO was polled since the previous write (it must not be: the write is raw).
struct Gdrst {
  explicit Gdrst(FakeIntelGen6Gt& gt) : gt_(gt) {
    gt.regs.define(kGdrst).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m);
      ++writes;
      awake_at_write.push_back(gt_.awake());
      fifo_reads_at_write.push_back(gt_.regs.read_count(0x120008));
      left = (v & 1u) ? clear_after : 0;
      pending = (v & 1u) != 0;
    }).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m);
      if (!pending) return 0;
      if (stuck) return 1;
      if (left > 0) {
        --left;
        return 1;
      }
      pending = false;
      ++completions;
      return 0;
    });
  }
  FakeIntelGen6Gt& gt_;
  std::mutex m;
  uint32_t clear_after = 3, left = 0, writes = 0, completions = 0;
  bool pending = false, stuck = false;
  std::vector<bool> awake_at_write;
  std::vector<uint64_t> fifo_reads_at_write;
};

struct Rig {
  Rig() : rings(gt), gdrst(gt), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()), engines(uncore), reset(uncore, engines) {
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start();
    gt.regs.clear_log();
  }
  // The position of the first write to `offset` at or after `from`, or SIZE_MAX.
  size_t find(uint32_t offset, size_t from = 0) {
    const auto w = gt.regs.writes();
    for (size_t i = from; i < w.size(); ++i)
      if (w[i].offset == offset) return i;
    return SIZE_MAX;
  }
  FakeIntelGen6Gt gt;
  FakeIntelGen6Engines rings;
  Gdrst gdrst;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  IntelGen6Engines engines;
  IntelGen6Reset reset;
  bool started = false;
};

void test_decode_fault() {
  const FaultInfo f = decode_fault(0x12345000u | (1u << 11) | (0x5Au << 3) | (2u << 1) | 1u);
  CHECK(f.valid && f.type == FaultType::UnloadedDirectory && f.source_unit == 0x5A && f.ggtt && f.page_address == 0x12345000u);
  const FaultInfo g = decode_fault(0x00001006u);
  CHECK(!g.valid && g.type == FaultType::InvalidAndUnloaded && !g.ggtt && g.page_address == 0x1000u);
  CHECK(fault_register(Engine::Render) == 0x4094 && fault_register(Engine::Video) == 0x4194 && fault_register(Engine::Blitter) == 0x4294);
  CHECK(eir::kFatal == 0x11u);
}

void test_capture() {
  Rig r;
  CHECK(r.started);
  r.gt.regs.poke(kEir, eir::kPageTableError | eir::kMemoryPrivilegeViolation);
  r.gt.regs.poke(kEmr, 0x20);
  r.gt.regs.poke(0x20B8, 0x30);
  r.gt.regs.poke(0x40A0, 0x7);
  r.gt.regs.poke(kPgtblEr, 0x2);
  r.gt.regs.poke(0x207C, 0xFFFE);
  r.gt.regs.poke(0x2180, 0x00ABC00Du);
  const uint32_t bases[3] = {0x2000, 0x12000, 0x22000};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t b = bases[i];
    r.gt.regs.poke(b + 0x64, 0x100 + i);
    r.gt.regs.poke(b + 0x68, 0x18800000u + i);
    r.gt.regs.poke(b + 0x6C, 0xFFFF0000u + i);
    r.gt.regs.poke(b + 0x74, 0x00440000u + i);
    r.gt.regs.poke(b + 0x140, 0x00880000u + i);
    r.gt.regs.poke(b + 0x110, 0x20u);
    if (i != 0) {   // (the render engine's RING_EIR and RING_ESR are EIR and ESR themselves: 0x20B0, 0x20B8)
      r.gt.regs.poke(b + 0xB0, 0x10u + i);
      r.gt.regs.poke(b + 0xB8, 0x1u);
    }
    r.gt.regs.poke(kFaults[i], 0x00123001u + (i << 3));
    r.rings.with(i, [&](FakeIntelGen6Engines::Engine& e) {
      e.head = 0x100 + 8 * i;
      e.tail = 0x200;
      e.ctl = 0x3001;
      e.start = 0x00400000u * (i + 1);
      e.semaphore_wait = i == 1;
    });
  }
  ErrorRecord rec;
  r.time.advance(1234);
  CHECK(capture_errors(r.uncore, 0x5, &rec) == MemStatus::Ok);   // render and blitter
  CHECK(rec.time_us == r.time.now_us());
  CHECK(rec.eir == (eir::kPageTableError | eir::kMemoryPrivilegeViolation) && rec.fatal());
  CHECK(rec.emr == 0x20 && rec.esr == 0x30 && rec.error_gen6 == 7 && rec.pgtbl_er == 2 && rec.instdone1 == 0xFFFE && rec.ccid == 0x00ABC00Du);
  CHECK(rec.engines[0].captured && !rec.engines[1].captured && rec.engines[2].captured);
  CHECK(rec.engines[0].ipeir == 0x100 && rec.engines[0].ipehr == 0x18800000u && rec.engines[0].instdone == 0xFFFF0000u);
  CHECK(rec.engines[0].acthd == 0x00440000u && rec.engines[0].bbaddr == 0x00880000u && rec.engines[0].bbstate == 0x20);
  CHECK(rec.engines[0].head == 0x100 && rec.engines[0].tail == 0x200 && rec.engines[0].ctl == 0x3001 && rec.engines[0].start == 0x00400000u);
  CHECK(rec.engines[0].eir == rec.eir && rec.engines[0].esr == rec.esr && rec.engines[0].fault_info().valid);
  CHECK(rec.engines[2].eir == 0x12 && rec.engines[2].esr == 1);
  CHECK(rec.engines[2].ipeir == 0x102 && rec.engines[2].start == 0x00C00000u && rec.engines[2].fault == 0x00123011u);
  CHECK(!rec.engines[0].semaphore_wait());
  // The video engine parked on a semaphore (15.6).
  CHECK(capture_errors(r.uncore, 0x2, &rec) == MemStatus::Ok && rec.engines[1].semaphore_wait() && !rec.engines[1].event_wait());
  CHECK(!r.fw.domains() || r.fw.users(Domain::Render) == 0);
  // A record of a healthy GT is not fatal.
  r.gt.regs.poke(kEir, eir::kCommandPrivilegeViolation);
  CHECK(capture_errors(r.uncore, 0, &rec) == MemStatus::Ok && !rec.fatal());
  r.gt.regs.set_dead(true);
  CHECK(capture_errors(r.uncore, kAll, &rec) == MemStatus::Dead);
}

void test_clear_plain_eir() {
  // EIR as plain storage (the reading of step 7): writing 0 clears it.
  Rig r;
  r.gt.regs.poke(kEir, 0x11);
  r.gt.regs.poke(kPgtblEr, 3);
  r.gt.regs.poke(kIpeir, 4);
  r.gt.regs.poke(kFaults[0], 0x00555001u);
  r.gt.regs.poke(kFaults[2], 0x00666000u);
  r.gt.regs.clear_log();
  ClearReport rep;
  CHECK(clear_error_state(r.uncore, kAll, &rep) == MemStatus::Ok);
  CHECK(rep.stuck_eir == 0 && rep.stuck_faults == 0);
  CHECK(r.gt.regs.peek(kPgtblEr) == 0 && r.gt.regs.peek(kIpeir) == 0 && r.gt.regs.peek(kEir) == 0);
  CHECK(r.gt.regs.writes_to(kEir) == std::vector<uint64_t>{0});
  CHECK(r.gt.regs.writes_to(kEmr).empty() && r.gt.regs.writes_to(kGen2Iir).empty());
  // Fault registers: valid bit cleared by read-modify-write, the rest kept, read back.
  CHECK(r.gt.regs.peek(kFaults[0]) == 0x00555000u && r.gt.regs.peek(kFaults[2]) == 0x00666000u);
  CHECK(r.gt.regs.read_count(kFaults[0]) >= 2);
  // Order: PGTBL_ER, IPEIR, EIR, then the fault registers.
  CHECK(r.find(kPgtblEr) < r.find(kIpeir) && r.find(kIpeir) < r.find(kEir) && r.find(kEir) < r.find(kFaults[0]));
}

void test_clear_w1c_and_stuck() {
  {
    // EIR write-one-to-clear (section 5.2): the 0 write does nothing, the bits written back clear it.
    Rig r;
    r.gt.regs.define(kEir).write_one_to_clear(0xFFFFFFFFu);
    r.gt.regs.poke(kEir, 0x14);
    r.gt.regs.clear_log();
    ClearReport rep;
    CHECK(clear_error_state(r.uncore, kAll, &rep) == MemStatus::Ok);
    CHECK(rep.stuck_eir == 0 && r.gt.regs.peek(kEir) == 0);
    CHECK((r.gt.regs.writes_to(kEir) == std::vector<uint64_t>{0, 0x14}));
    CHECK(r.gt.regs.writes_to(kEmr).empty());
  }
  {
    // Bits that never clear: masked in EMR (kept bits ORed), GEN2_IIR bit 15 written.
    Rig r;
    r.gt.regs.define(kEir).read_only(0x8);
    r.gt.regs.poke(kEir, 0x9);
    r.gt.regs.poke(kEmr, 0x40);
    r.gt.regs.define(kFaults[1]).read_only(1);
    r.gt.regs.poke(kFaults[1], 0x00777001u);
    ClearReport rep;
    CHECK(clear_error_state(r.uncore, kAll, &rep) == MemStatus::Ok);
    CHECK(rep.stuck_eir == 0x8 && r.gt.regs.peek(kEmr) == 0x48);
    CHECK(r.gt.regs.writes_to(kGen2Iir) == std::vector<uint64_t>{0x8000});
    CHECK(rep.stuck_faults == 0x2);
  }
  {
    // Only the engines asked for.
    Rig r;
    r.gt.regs.poke(kFaults[1], 0x00777001u);
    ClearReport rep;
    CHECK(clear_error_state(r.uncore, 0x1, &rep) == MemStatus::Ok);
    CHECK(r.gt.regs.peek(kFaults[1]) == 0x00777001u);
  }
}

void test_reset_order() {
  Rig r;
  CHECK(r.started);
  for (uint32_t i = 0; i < 3; ++i) {
    r.rings.with(i, [](FakeIntelGen6Engines::Engine& e) {
      e.ctl = 0x3001;
      e.head = 0x40;
      e.tail = 0x40;
    });
  }
  r.gt.regs.poke(kEir, 0x1);
  r.gt.regs.clear_log();
  const uint64_t t0 = r.time.now_us();
  ResetReport rep;
  CHECK(r.reset.reset(kAll, &rep) == MemStatus::Ok);
  CHECK(rep.attempts == 1 && !rep.wedged && rep.stop_failed == 0);
  // GDRST = 1 twice, each with forcewake held and without a FIFO poll before it.
  CHECK(r.gt.regs.writes_to(kGdrst) == (std::vector<uint64_t>{1, 1}));
  CHECK(r.gdrst.completions == 2);
  CHECK(r.gdrst.awake_at_write.size() == 2 && r.gdrst.awake_at_write[0] && r.gdrst.awake_at_write[1]);
  CHECK(r.gdrst.fifo_reads_at_write.size() == 2 && r.gdrst.fifo_reads_at_write[0] == r.gdrst.fifo_reads_at_write[1]);
  // Step 2 before step 3: every ring's MI_MODE stop bit and the cleared registers come before the first GDRST write.
  const size_t gdrst_at = r.find(kGdrst);
  for (uint32_t base : {0x2000u, 0x12000u, 0x22000u}) {
    CHECK(r.find(base + 0x9C) < gdrst_at);
    CHECK(r.find(base + 0x3C) < gdrst_at);
  }
  // Step 5: 50 us of settling (the virtual clock moved at least that far).
  CHECK(r.time.now_us() - t0 >= IntelGen6Reset::kSettleUs);
  // Step 6: the forcewake request cleared after the reset (Sandy Bridge: a plain 0 write), then step 7 (which wakes the GT again).
  const auto all = r.gt.regs.writes();
  size_t cleared_at = SIZE_MAX;
  for (size_t i = gdrst_at + 1; i < all.size(); ++i) {
    if (all[i].offset == FakeIntelGen6Gt::kForcewake && all[i].value == 0) {
      cleared_at = i;
      break;
    }
  }
  CHECK(cleared_at != SIZE_MAX && r.find(kPgtblEr) > cleared_at);
  CHECK(r.gt.regs.peek(kEir) == 0);
  CHECK(r.fw.users(Domain::Render) == 0);
}

void test_reset_retries() {
  {
    // The first attempt's request never completes; the second does.
    Rig r;
    r.gdrst.stuck = true;
    r.time.at(IntelGen6Reset::kGdrstTimeoutUs + 100, [&] {
      std::lock_guard<std::mutex> g(r.gdrst.m);
      r.gdrst.stuck = false;
    });
    ResetReport rep;
    CHECK(r.reset.reset(kAll, &rep) == MemStatus::Ok);
    CHECK(rep.attempts == 2 && !rep.wedged);
    CHECK(r.gt.regs.writes_to(kGdrst).size() == 3);   // one of the failed attempt, two of the good one
  }
  {
    // Never completes: three attempts of 2 ms each, then wedged; forcewake left as it was and no error clearing.
    Rig r;
    r.gdrst.stuck = true;
    r.gt.regs.clear_log();
    const uint64_t t0 = r.time.now_us();
    ResetReport rep;
    CHECK(r.reset.reset(kAll, &rep) == MemStatus::Timeout);
    CHECK(rep.wedged && rep.attempts == IntelGen6Reset::kAttempts);
    CHECK(r.gt.regs.writes_to(kGdrst).size() == 3);
    CHECK(r.time.now_us() - t0 >= 3 * IntelGen6Reset::kGdrstTimeoutUs);
    CHECK(r.gt.regs.writes_to(kPgtblEr).empty());
    CHECK(r.fw.users(Domain::Render) == 0);
  }
}

void test_reset_engine_not_stopping() {
  Rig r;
  r.rings.with(0, [](FakeIntelGen6Engines::Engine& e) {
    e.ctl = 0x3001;
    e.head = 0x40;
    e.tail = 0x80;
    e.never_idle = true;
    e.hung = true;
  });
  ResetReport rep;
  CHECK(r.reset.reset(0x1, &rep) == MemStatus::Ok);
  CHECK(rep.stop_failed == 0x1 && rep.stops[0].stop_timeout);
  CHECK(r.gt.regs.writes_to(kGdrst).size() == 2);
  // Only the render engine was touched.
  CHECK(r.gt.regs.writes_to(0x1209C).empty() && r.gt.regs.writes_to(0x2209C).empty());
}

void test_reset_dead() {
  Rig r;
  r.gt.regs.set_dead(true);
  ResetReport rep;
  CHECK(r.reset.reset(kAll, &rep) == MemStatus::Dead);
  Rig s;
  // GDRST alone reads all-ones (the device fell off the bus during the reset).
  s.gt.regs.define(kGdrst).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFFu; });
  CHECK(s.reset.reset(0, &rep) == MemStatus::Dead && rep.attempts == 1);
}

void test_reset_no_wake() {
  // The acknowledge never comes: no GDRST write at all.
  FakeIntelGen6Gt gt(FakeIntelGen6Gt::Mode::Never);
  FakeDriverTime time;
  IntelMemForcewake fw(gt.regs, time, fw_config());
  IntelMemUncore uncore(gt.regs, time, fw, snb());
  IntelGen6Engines engines(uncore);
  IntelGen6Reset reset(uncore, engines);
  CHECK(fw.reset() == ForcewakeStatus::Ok && uncore.start());
  ResetReport rep;
  CHECK(reset.reset(0, &rep) == MemStatus::NoWake);
  CHECK(gt.regs.writes_to(kGdrst).empty());
}

void test_threads() {
  Rig r;
  std::vector<std::thread> threads;
  std::atomic<int> bad{0};
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 20; ++i) {
        ErrorRecord rec;
        if (capture_errors(r.uncore, kAll, &rec) != MemStatus::Ok) bad.fetch_add(1);
        ClearReport rep;
        if (clear_error_state(r.uncore, kAll, &rep) != MemStatus::Ok) bad.fetch_add(1);
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(bad.load() == 0);
  CHECK(r.fw.users(Domain::Render) == 0);
}

}  // namespace

int main() {
  test_decode_fault();
  test_capture();
  test_clear_plain_eir();
  test_clear_w1c_and_stuck();
  test_reset_order();
  test_reset_retries();
  test_reset_engine_not_stopping();
  test_reset_dead();
  test_reset_no_wake();
  test_threads();
  if (g_failed) {
    printf("IntelGen6ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6ResetTest: all passed\n");
  return 0;
}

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

// The interrupt banks of the Sandy Bridge unit (Gen6SandyBridge.md 14) against tests/FakeIntelGen6Irq.hpp: the exact reset and enable
// sequences of 14.3 with their read-backs, a queued second event, stuck bits, the two-level masking of 14.2 in its order, the handler of
// 14.4 (master off, acknowledge before dispatch, the display bank, PM events masked until the RPS thread is done, master restored), the
// PM enables of 15.2, a dead device, and threads adding and removing waiters while the interrupt routine runs.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Irq;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kDe = FakeIntelGen6Irq::kDe, kGt = FakeIntelGen6Irq::kGt, kPm = FakeIntelGen6Irq::kPm;
constexpr uint32_t kRingImr[3] = {0x20A8, 0x120A8, 0x220A8};

IntelMemDevice snb() { return identify(0x8086, 0x0116, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

struct Rig {
  explicit Rig(const InterruptOptions& options = {})
      : irq(gt), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()), interrupts(uncore, options) {
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start();
    gt.regs.clear_log();
  }
  // Writes other than forcewake.
  std::vector<RegisterModel::Write> writes() {
    std::vector<RegisterModel::Write> out;
    for (const auto& w : gt.regs.writes())
      if (w.offset != FakeIntelGen6Gt::kForcewake) out.push_back(w);
    return out;
  }
  FakeIntelGen6Gt gt;
  FakeIntelGen6Irq irq;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  IntelGen6Interrupts interrupts;
  bool started = false;
};

bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& want) {
  if (got.size() != want.size()) {
    printf("  %zu writes, wanted %zu\n", got.size(), want.size());
    for (const auto& w : got) printf("  0x%llx = 0x%llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
    return false;
  }
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) {
      printf("  write %zu: 0x%llx = 0x%llx, wanted 0x%llx = 0x%llx\n", i, (unsigned long long)got[i].offset, (unsigned long long)got[i].value,
             (unsigned long long)want[i].offset, (unsigned long long)want[i].value);
      return false;
    }
  }
  return true;
}

void test_split() {
  const EngineInterrupts e = split_gt_events(gt_irq::kRenderUser | gt_irq::kRenderContextSwitch | gt_irq::kVideoUser | gt_irq::kVideoError |
                                             gt_irq::kBlitterUser | gt_irq::kBlitterFlushNotify | gt_irq::kBlitterError);
  CHECK(e.events[0] == (engine_irq::kUser | engine_irq::kContextSwitch));
  CHECK(e.events[1] == (engine_irq::kUser | engine_irq::kError));
  CHECK(e.events[2] == (engine_irq::kUser | engine_irq::kError | engine_irq::kNotify));
  // Bit 11 is the render engine's last, bit 21 the video engine's last (14.4 step 2).
  const EngineInterrupts edges = split_gt_events((1u << 11) | (1u << 21) | (1u << 31));
  CHECK(edges.events[0] == (1u << 11) && edges.events[1] == (1u << 9) && edges.events[2] == (1u << 9));
  CHECK(gt_user_bit(Engine::Render) == 1u && gt_user_bit(Engine::Video) == (1u << 12) && gt_user_bit(Engine::Blitter) == (1u << 22));
  CHECK(gt_error_bit(Engine::Render) == 8u && gt_error_bit(Engine::Video) == (1u << 15) && gt_error_bit(Engine::Blitter) == (1u << 25));
}

void test_reset() {
  Rig r;
  CHECK(r.started);
  // Stale events in every bank, a second GT event queued behind the first.
  r.irq.raise(kDe, 0x5);
  r.irq.raise(kGt, gt_irq::kRenderUser);
  r.irq.raise(kGt, gt_irq::kRenderUser);
  r.irq.raise(kPm, pm_irq::kUpThreshold);
  CHECK(r.irq.queued(kGt) == gt_irq::kRenderUser);
  r.gt.regs.poke(kDe + 0xC, 0x80000001u);
  r.gt.regs.clear_log();
  CHECK(r.interrupts.reset() == MemStatus::Ok);
  std::vector<RegisterModel::Write> want;
  for (uint32_t bank : {kDe, kGt, kPm}) {
    want.push_back({bank + 4, 0xFFFFFFFFu});
    want.push_back({bank + 0xC, 0});
    want.push_back({bank + 8, 0xFFFFFFFFu});
    want.push_back({bank + 8, 0xFFFFFFFFu});
  }
  for (uint32_t offset : kRingImr) want.push_back({offset, 0xFFFFFFFFu});
  CHECK(same(r.writes(), want));
  // Every IMR and IIR write read back (14.3).
  for (uint32_t bank : {kDe, kGt, kPm}) {
    CHECK(r.gt.regs.read_count(bank + 4) >= 1);
    CHECK(r.gt.regs.read_count(bank + 8) >= 2);
    CHECK(r.irq.iir(bank) == 0 && r.irq.imr(bank) == 0xFFFFFFFFu && r.irq.ier(bank) == 0);
  }
  CHECK(r.irq.queued(kGt) == 0);
  CHECK(!r.irq.line());
  // No storm with everything masked (18 item 3): new events reach no IIR.
  r.irq.raise(kGt, 0xFFFFFFFFu);
  r.irq.raise(kPm, 0xFFFFFFFFu);
  CHECK(r.irq.iir(kGt) == 0 && r.irq.iir(kPm) == 0 && !r.irq.line());
}

void test_enable() {
  Rig r;
  CHECK(r.interrupts.reset() == MemStatus::Ok);
  r.gt.regs.poke(kDe + 0xC, 0x00000081u);   // the display side's enables, kept
  r.gt.regs.clear_log();
  CHECK(r.interrupts.enable() == MemStatus::Ok);
  const std::vector<RegisterModel::Write> want = {
      {kGt + 4, 0xFFFFFFFFu},          // GTIMR all masked
      {kGt + 0xC, 0x00401001u},        // GTIER bits 0, 12, 22
      {kPm + 4, 0xFFFFFFFFu},          // PMIMR
      {kPm + 0xC, 0},                  // PMIER
      {kRingImr[0], 0xFFFFFFFFu}, {kRingImr[1], 0xFFFFFFFFu}, {kRingImr[2], 0xFFFFFFFFu},
      {kDe + 0xC, 0x80000081u},        // DEIER bit 31, the rest kept
  };
  CHECK(same(r.writes(), want));
  CHECK(r.interrupts.gt_enable_bits() == 0x00401001u);
  // A user interrupt raised while nobody waits does not reach GTIIR.
  r.irq.raise(kGt, gt_irq::kRenderUser);
  CHECK(r.irq.iir(kGt) == 0);
  // set_master.
  CHECK(r.interrupts.set_master(false) == MemStatus::Ok && r.irq.ier(kDe) == 0x00000081u);
  CHECK(r.interrupts.set_master(true) == MemStatus::Ok && r.irq.ier(kDe) == 0x80000081u);
}

void test_enable_clears_and_stuck() {
  {
    Rig r;
    CHECK(r.interrupts.reset() == MemStatus::Ok);
    // An event latched between reset and enable is cleared by step 1.
    r.gt.regs.poke(kGt + 8, gt_irq::kVideoUser);
    CHECK(r.interrupts.enable() == MemStatus::Ok);
    CHECK(r.irq.iir(kGt) == 0);
  }
  {
    Rig r;
    CHECK(r.interrupts.reset() == MemStatus::Ok);
    r.irq.stuck(kGt, 1u << 30);
    r.gt.regs.clear_log();
    CHECK(r.interrupts.enable() == MemStatus::Invalid);
    CHECK(r.interrupts.stuck_bits() == (1u << 30));
    CHECK(r.gt.regs.writes_to(kGt + 0xC).empty() && r.gt.regs.writes_to(kDe + 0xC).empty());
  }
  {
    Rig r;
    CHECK(r.interrupts.reset() == MemStatus::Ok);
    r.irq.stuck(kPm, pm_irq::kThermal);
    r.gt.regs.clear_log();
    CHECK(r.interrupts.enable() == MemStatus::Invalid);
    CHECK(r.interrupts.stuck_bits() == pm_irq::kThermal);
    CHECK(r.gt.regs.writes_to(kGt + 0xC).empty() && r.gt.regs.writes_to(kDe + 0xC).empty());
  }
}

void test_options() {
  {
    InterruptOptions o;
    o.blitter = false;   // section 16: pre-production revisions
    Rig r(o);
    CHECK(r.interrupts.reset() == MemStatus::Ok && r.interrupts.enable() == MemStatus::Ok);
    CHECK(r.irq.ier(kGt) == 0x00001001u);
    CHECK(r.interrupts.add_waiter(Engine::Blitter) == MemStatus::BadArgument);
    CHECK(r.interrupts.remove_waiter(Engine::Blitter) == MemStatus::BadArgument);
  }
  {
    InterruptOptions o;
    o.error_interrupts = true;
    Rig r(o);
    CHECK(r.interrupts.reset() == MemStatus::Ok);
    CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRingImr[0])) == ~8u && static_cast<uint32_t>(r.gt.regs.peek(kRingImr[1])) == ~(1u << 15));
    CHECK(r.interrupts.enable() == MemStatus::Ok);
    CHECK(r.irq.ier(kGt) == (0x00401001u | 8u | (1u << 15) | (1u << 25)));
    CHECK(r.irq.imr(kGt) == ~(8u | (1u << 15) | (1u << 25)));
    CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRingImr[2])) == ~(1u << 25));
    // An error reaches the CPU without a waiter.
    r.irq.raise(kGt, gt_irq::kBlitterError);
    CHECK(r.irq.iir(kGt) == gt_irq::kBlitterError && r.irq.line());
    // A waiter on the render engine keeps the error bit open in RING_IMR.
    CHECK(r.interrupts.add_waiter(Engine::Render) == MemStatus::Ok);
    CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRingImr[0])) == ~(1u | 8u));
    CHECK(r.interrupts.remove_waiter(Engine::Render) == MemStatus::Ok);
    CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRingImr[0])) == ~8u);
  }
}

void test_waiters() {
  Rig r;
  CHECK(r.interrupts.reset() == MemStatus::Ok && r.interrupts.enable() == MemStatus::Ok);
  r.gt.regs.clear_log();
  // 14.2: RING_IMR (read back) first, then GTIMR (read back).
  CHECK(r.interrupts.add_waiter(Engine::Video) == MemStatus::Ok);
  CHECK(same(r.writes(), {{kRingImr[1], ~uint64_t{1u << 12} & 0xFFFFFFFFu}, {kGt + 4, ~uint64_t{1u << 12} & 0xFFFFFFFFu}}));
  CHECK(r.gt.regs.read_count(kRingImr[1]) >= 1 && r.gt.regs.read_count(kGt + 4) >= 1);
  r.gt.regs.clear_log();
  CHECK(r.interrupts.add_waiter(Engine::Video) == MemStatus::Ok);   // second waiter: nothing written
  CHECK(r.writes().empty() && r.interrupts.waiters(Engine::Video) == 2);
  CHECK(r.interrupts.add_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(r.irq.imr(kGt) == ~(1u | (1u << 12)));
  // The video user interrupt now reaches the CPU.
  r.irq.raise(kGt, gt_irq::kVideoUser);
  CHECK(r.irq.line());
  CHECK(r.interrupts.remove_waiter(Engine::Video) == MemStatus::Ok);
  r.gt.regs.clear_log();
  CHECK(r.interrupts.remove_waiter(Engine::Video) == MemStatus::Ok);
  // The last waiter: GTIMR first, then RING_IMR.
  CHECK(same(r.writes(), {{kGt + 4, ~uint64_t{1} & 0xFFFFFFFFu}, {kRingImr[1], 0xFFFFFFFFu}}));
  CHECK(r.interrupts.remove_waiter(Engine::Video) == MemStatus::BadArgument);
  CHECK(r.interrupts.remove_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(r.irq.imr(kGt) == 0xFFFFFFFFu);
  // enable() after a reset keeps nobody's mask open; an enable without reset reopens what waiters hold.
  CHECK(r.interrupts.add_waiter(Engine::Blitter) == MemStatus::Ok);
  CHECK(r.interrupts.enable() == MemStatus::Ok);
  CHECK(r.irq.imr(kGt) == ~(1u << 22) && static_cast<uint32_t>(r.gt.regs.peek(kRingImr[2])) == ~(1u << 22));
  CHECK(r.interrupts.reset() == MemStatus::Ok);
  CHECK(r.interrupts.waiters(Engine::Blitter) == 0 && r.irq.imr(kGt) == 0xFFFFFFFFu);
}

struct Display final : IIntelGen6DisplayInterrupt {
  explicit Display(Rig& r) : rig(r) {}
  bool display_interrupt() override {
    ++calls;
    master_seen = rig.irq.ier(kDe);
    return claims;
  }
  bool claims = false;
  Rig& rig;
  int calls = 0;
  uint32_t master_seen = 0;
};

void test_handler() {
  Rig r;
  CHECK(r.interrupts.reset() == MemStatus::Ok && r.interrupts.enable() == MemStatus::Ok);
  CHECK(r.interrupts.add_waiter(Engine::Render) == MemStatus::Ok && r.interrupts.add_waiter(Engine::Blitter) == MemStatus::Ok);
  // Nothing pending: the master goes off and back, nothing acknowledged.
  InterruptSnapshot s;
  r.gt.regs.clear_log();
  CHECK(!r.interrupts.fast_routine(&s));
  CHECK(same(r.writes(), {{kDe + 0xC, 0x00000000u}, {kDe + 0xC, 0x80000000u}}));
  // Two events, and a second render event queued behind the first.
  r.irq.raise(kGt, gt_irq::kRenderUser | gt_irq::kBlitterUser);
  r.irq.raise(kGt, gt_irq::kRenderUser);
  r.gt.regs.poke(kDe + 4, ~uint64_t{0x14} & 0xFFFFFFFFu);   // the display side unmasked two of its sources
  r.irq.raise(kDe, 0x10);
  r.gt.regs.poke(kDe + 0xC, 0x80000010u);
  r.gt.regs.clear_log();
  CHECK(r.interrupts.fast_routine(&s));
  CHECK(!s.dead && s.gt == (gt_irq::kRenderUser | gt_irq::kBlitterUser) && s.de == 0x10 && s.pm == 0);
  CHECK(same(r.writes(), {{kDe + 0xC, 0x00000010u},
                          {kGt + 8, gt_irq::kRenderUser | gt_irq::kBlitterUser},
                          {kDe + 8, 0x10},
                          {kDe + 0xC, 0x80000010u}}));
  const EngineInterrupts e = split_gt_events(s.gt);
  CHECK(e.events[0] == engine_irq::kUser && e.events[1] == 0 && e.events[2] == engine_irq::kUser);
  // The queued event latched again when the first was acknowledged: the next run gets it.
  CHECK(r.irq.iir(kGt) == gt_irq::kRenderUser && r.irq.line());
  CHECK(r.interrupts.fast_routine(&s) && s.gt == gt_irq::kRenderUser);
  CHECK(!r.irq.line());
  // The master bit was off in DEIER: it stays off.
  r.gt.regs.poke(kDe + 0xC, 0x00000010u);
  r.irq.raise(kGt, gt_irq::kRenderUser);
  CHECK(r.interrupts.fast_routine(&s) && r.irq.ier(kDe) == 0x00000010u);
  r.gt.regs.poke(kDe + 0xC, 0x80000000u);

  // A display handler attached: called with the master off; DEIIR is its own.
  Display display(r);
  r.interrupts.attach_display(&display);
  r.irq.raise(kDe, 0x4);
  r.gt.regs.clear_log();
  CHECK(!r.interrupts.fast_routine(&s));   // nothing of ours pending
  CHECK(display.calls == 1 && (display.master_seen & kDeMasterEnable) == 0);
  CHECK(r.gt.regs.writes_to(kDe + 8).empty() && r.irq.iir(kDe) == 0x4 && s.de == 0 && !s.display);
  // The handler took an event of its bank: the interrupt is the device's.
  display.claims = true;
  CHECK(r.interrupts.fast_routine(&s) && s.display && s.gt == 0 && s.de == 0 && display.calls == 2);
  CHECK(r.irq.ier(kDe) == 0x80000000u);   // the master back on
  r.interrupts.attach_display(nullptr);
}

void test_pm_events() {
  Rig r;
  CHECK(r.interrupts.reset() == MemStatus::Ok && r.interrupts.enable() == MemStatus::Ok);
  const uint32_t events = pm_irq::kUpThreshold | pm_irq::kDownThreshold | pm_irq::kDownTimeout;
  CHECK(r.interrupts.enable_pm_events(events | pm_irq::kThermal) == MemStatus::BadArgument);
  r.gt.regs.clear_log();
  CHECK(r.interrupts.enable_pm_events(events) == MemStatus::Ok);
  // 15.2 enable step 4: PMIIR twice, PMIMR &= ~events, PMIER |= events.
  CHECK(same(r.writes(), {{kPm + 8, events}, {kPm + 8, events}, {kPm + 4, ~uint64_t{events} & 0xFFFFFFFFu}, {kPm + 0xC, events}}));
  CHECK(r.interrupts.pm_enabled() == events);
  // The routine acknowledges and masks the frequency events until the thread is done.
  r.irq.raise(kPm, pm_irq::kUpThreshold | pm_irq::kMailbox);
  InterruptSnapshot s;
  r.gt.regs.clear_log();
  CHECK(r.interrupts.fast_routine(&s) && s.pm == pm_irq::kUpThreshold && s.gt == 0);
  CHECK(same(r.writes(), {{kDe + 0xC, 0}, {kPm + 8, pm_irq::kUpThreshold}, {kPm + 4, ~uint64_t{events & ~pm_irq::kUpThreshold} & 0xFFFFFFFFu},
                          {kDe + 0xC, 0x80000000u}}));
  // A second up event while masked does not latch.
  r.irq.raise(kPm, pm_irq::kUpThreshold);
  CHECK(r.irq.iir(kPm) == 0);
  r.interrupts.pm_events_done();
  CHECK(r.irq.imr(kPm) == ~events);
  // Disable: PMIMR |= events, PMIER &= ~events, PMIIR twice.
  r.gt.regs.clear_log();
  CHECK(r.interrupts.disable_pm_events(events) == MemStatus::Ok);
  CHECK(same(r.writes(), {{kPm + 4, 0xFFFFFFFFu}, {kPm + 0xC, 0}, {kPm + 8, events}, {kPm + 8, events}}));
  CHECK(r.interrupts.pm_enabled() == 0);
  r.interrupts.pm_events_done();
  CHECK(r.irq.imr(kPm) == 0xFFFFFFFFu);
}

void test_dead() {
  Rig r;
  r.gt.regs.set_dead(true);
  r.gt.regs.clear_log();
  CHECK(r.interrupts.reset() == MemStatus::Dead);
  CHECK(r.interrupts.enable() == MemStatus::Dead);
  InterruptSnapshot s;
  CHECK(!r.interrupts.fast_routine(&s) && s.dead);
  CHECK(r.interrupts.set_master(true) == MemStatus::Dead);
  CHECK(r.interrupts.enable_pm_events(pm_irq::kUpThreshold) == MemStatus::Dead);
  CHECK(r.writes().empty());
}

void test_threads() {
  Rig r;
  CHECK(r.interrupts.reset() == MemStatus::Ok && r.interrupts.enable() == MemStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread isr([&] {
    InterruptSnapshot s;
    while (!stop.load()) {
      r.irq.raise(kGt, gt_irq::kRenderUser | gt_irq::kVideoUser | gt_irq::kBlitterUser);
      (void)r.interrupts.fast_routine(&s);
      if (s.dead) errors.fetch_add(1);
    }
  });
  std::vector<std::thread> waiters;
  for (int t = 0; t < 6; ++t) {
    waiters.emplace_back([&, t] {
      const Engine engine = static_cast<Engine>(t % 3);
      for (int i = 0; i < 300; ++i) {
        if (r.interrupts.add_waiter(engine) != MemStatus::Ok) errors.fetch_add(1);
        if (r.interrupts.remove_waiter(engine) != MemStatus::Ok) errors.fetch_add(1);
      }
    });
  }
  for (auto& w : waiters) w.join();
  stop.store(true);
  isr.join();
  CHECK(errors.load() == 0);
  for (Engine e : {Engine::Render, Engine::Video, Engine::Blitter}) CHECK(r.interrupts.waiters(e) == 0);
  CHECK(r.irq.imr(kGt) == 0xFFFFFFFFu);
  for (uint32_t offset : kRingImr) CHECK(r.gt.regs.peek(offset) == 0xFFFFFFFFu);
  CHECK((r.irq.ier(kDe) & kDeMasterEnable) != 0);
}

}  // namespace

int main() {
  test_split();
  test_reset();
  test_enable();
  test_enable_clears_and_stuck();
  test_options();
  test_waiters();
  test_handler();
  test_pm_events();
  test_dead();
  test_threads();
  if (g_failed) {
    printf("IntelGen6InterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6InterruptsTest: all passed\n");
  return 0;
}

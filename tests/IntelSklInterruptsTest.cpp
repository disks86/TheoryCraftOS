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

// The GT interrupts of docs/Hardware/Intel/Gen9Skylake.md 14 on the GT model's interrupt tree: the setup writes in their order with the
// values of steps 1 to 3 and 5 for a GT3 and a GT2, the message line (programmed, attached as an edge, detached and cleared again), the
// fast routine's "not ours" with the master enabled again, the handler (IIR written back, master re-enabled, events per engine), the
// error event with EIR read and cleared, waiters in RING_IMR, the PM bank, polling without lines / target / free line / attach, a device
// that reads all-ones, and the threaded half (real threads: HostThreads).
#include <stdio.h>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInterrupts.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ForcewakeStatus;
using hardware::intel_mem::MemStatus;
using drivertest::FakeInterruptLines;
using drivertest::FakeIntelSklGt;
using drivertest::RegisterModel;
using drivertest::skl_identity;

namespace {

constexpr EngineMask kAllEngines = 0x1F;
constexpr EngineMask kGt2Engines = static_cast<EngineMask>(0x1F & ~(1u << 3));   // no VCS1

struct Target final : IIntelSklMessageTarget {
  bool refuse = false;
  std::vector<uint32_t> programmed;
  uint32_t cleared = 0;
  bool program_message(uint32_t vector) override {
    if (refuse) return false;
    programmed.push_back(vector);
    return true;
  }
  void clear_message() override { ++cleared; }
};

struct Listener final : IIntelSklInterruptListener {
  struct Error {
    Engine engine;
    uint32_t eir;
    bool hang;
  };
  std::mutex mutex;
  std::vector<std::pair<Engine, uint16_t>> events;
  std::vector<Error> errors;
  std::vector<uint16_t> pm;
  std::vector<uint16_t> guc;
  void on_engine_events(Engine engine, uint16_t e) override {
    std::lock_guard<std::mutex> guard(mutex);
    events.push_back({engine, e});
  }
  void on_engine_error(Engine engine, uint32_t eir, bool hang) override {
    std::lock_guard<std::mutex> guard(mutex);
    errors.push_back({engine, eir, hang});
  }
  void on_pm_events(uint16_t e) override {
    std::lock_guard<std::mutex> guard(mutex);
    pm.push_back(e);
  }
  void on_guc_events(uint16_t v) override {
    std::lock_guard<std::mutex> guard(mutex);
    guc.push_back(v);
  }
  size_t count() {
    std::lock_guard<std::mutex> guard(mutex);
    return events.size() + errors.size() + pm.size() + guc.size();
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex);
    events.clear();
    errors.clear();
    pm.clear();
    guc.clear();
  }
};

// The interrupt-register writes (master, banks, RING_IMR, RING_HWSTAM) in order, without the forcewake traffic.
std::vector<RegisterModel::Write> irq_writes(const RegisterModel& bar) {
  std::vector<RegisterModel::Write> out;
  for (const auto& w : bar.writes()) {
    const bool tree = w.offset == irq::kMaster || (w.offset >= 0x44300 && w.offset < 0x44340);
    const uint32_t low = static_cast<uint32_t>(w.offset & 0xFFF);
    const bool ring = (low == irq::kRingImr || low == 0x98) && w.offset >= 0x2000 && w.offset < 0x30000;
    if (tree || ring) out.push_back(w);
  }
  return out;
}

// Waits (polling the unit as its wait loops do) until the listener saw `n` calls.
bool wait_for(IntelSklInterrupts& irq, Listener& listener, size_t n) {
  for (int i = 0; i < 2000; ++i) {
    irq.poll();
    if (listener.count() >= n) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

void prepare(FakeIntelSklGt& gt) {
  gt.interrupt_tree();
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
}

void test_setup_sequence() {
  for (const bool gt3 : {true, false}) {
    FakeIntelSklGt gt(skl_identity(gt3 ? 0x1926 : 0x1912, 0x6));
    prepare(gt);
    const EngineMask engines = gt3 ? kAllEngines : kGt2Engines;
    IntelSklInterrupts irq(gt.uncore(), engines);
    Listener listener;
    gt.bar0().clear_log();
    CHECK(irq.install(nullptr, nullptr, &listener) == MemStatus::Ok);
    CHECK(irq.installed() && !irq.delivered());
    const auto w = irq_writes(gt.bar0());
    // Step 1: master 0, then every bank IMR all-ones, IER 0, IIR all-ones twice.
    std::vector<RegisterModel::Write> want = {{irq::kMaster, 0}};
    for (uint32_t n = 0; n < 4; ++n) {
      want.push_back({irq::bank_imr(n), 0xFFFFFFFFu});
      want.push_back({irq::bank_ier(n), 0});
      want.push_back({irq::bank_iir(n), 0xFFFFFFFFu});
      want.push_back({irq::bank_iir(n), 0xFFFFFFFFu});
    }
    bool prefix = w.size() >= want.size();
    for (size_t i = 0; prefix && i < want.size(); ++i) prefix = w[i].offset == want[i].offset && w[i].value == want[i].value;
    CHECK(prefix);
    // Step 2: the bank values.
    const uint32_t bank1 = gt3 ? (irq::kEngineEvents | (irq::kEngineEvents << 16)) : irq::kEngineEvents;
    CHECK(gt.bar0().peek(irq::bank_ier(0)) == (irq::kEngineEvents | (irq::kEngineEvents << 16)));
    CHECK(gt.bar0().peek(irq::bank_imr(0)) == static_cast<uint32_t>(~(irq::kEngineEvents | (irq::kEngineEvents << 16))));
    CHECK(gt.bar0().peek(irq::bank_ier(1)) == bank1 && gt.bar0().peek(irq::bank_imr(1)) == static_cast<uint32_t>(~bank1));
    CHECK(gt.bar0().peek(irq::bank_ier(2)) == 0 && gt.bar0().peek(irq::bank_imr(2)) == 0xFFFFFFFFu);
    CHECK(gt.bar0().peek(irq::bank_ier(3)) == irq::kEngineEvents && gt.bar0().peek(irq::bank_imr(3)) == static_cast<uint32_t>(~irq::kEngineEvents));
    // Step 3: RING_HWSTAM all-ones and RING_IMR = ~0x0108 on every engine the GT has, nothing on VCS1 of a GT2.
    for (uint32_t e = 0; e < kEngineCount; ++e) {
      const EngineInfo& info = engine_info(static_cast<Engine>(e));
      const bool present = (engines & engine_bit(info.engine)) != 0;
      CHECK(gt.bar0().peek(info.base + irq::kRingImr) == (present ? irq::kRingImrDelivered : 0u));
      CHECK(gt.bar0().writes_to(info.base + 0x98) == (present ? std::vector<uint64_t>{0xFFFFFFFFu} : std::vector<uint64_t>{}));
    }
    // Step 5 last.
    CHECK(!w.empty() && w.back().offset == irq::kMaster && w.back().value == irq::kMasterEnable);
    irq.uninstall();
    CHECK(!irq.installed());
    CHECK((gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) == 0);
    CHECK(gt.bar0().peek(irq::bank_ier(0)) == 0 && gt.bar0().peek(irq::bank_imr(0)) == 0xFFFFFFFFu);
    irq.uninstall();   // (twice is harmless)
  }
}

void test_message_line_and_handler() {
  FakeIntelSklGt gt(skl_identity(0x1926, 0x6));
  prepare(gt);
  FakeInterruptLines lines;
  Target target;
  Listener listener;
  IntelSklInterrupts irq(gt.uncore(), kAllEngines);
  CHECK(irq.install(&lines, &target, &listener) == MemStatus::Ok);
  CHECK(irq.delivered() && irq.line() == 1000);
  CHECK(target.programmed == std::vector<uint32_t>{0x40u});
  CHECK(lines.attached(1000) == 1);
  CHECK(irq.install(&lines, &target, &listener) == MemStatus::Busy);
  // Nothing pending: not ours, and the master is enabled again at once.
  CHECK(!lines.raise(1000));
  CHECK(lines.unhandled(1000) == 1 && irq.not_ours() == 1);
  CHECK((gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) != 0);
  // A render user interrupt and context switch, and a blitter user interrupt.
  gt.raise_gt(0, 0x0101u | (0x0001u << 16));
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 2));
  CHECK(gt.bar0().peek(irq::bank_iir(0)) == 0);                       // handler step 3: written back
  CHECK((gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) != 0);    // step 5
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    bool render = false, blitter = false;
    for (const auto& [engine, events] : listener.events) {
      render |= engine == Engine::Rcs0 && events == 0x0101u;
      blitter |= engine == Engine::Bcs0 && events == 0x0001u;
    }
    CHECK(render && blitter && listener.errors.empty());
  }
  // The handler writes: master 0 (fast routine), bank 0 IIR read and written back, master enabled.
  listener.clear();
  gt.bar0().clear_log();
  gt.raise_gt(1, 0x0100u << 16);   // VCS1 context switch
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 1));
  const auto w = irq_writes(gt.bar0());
  CHECK(w.size() >= 3 && w.front().offset == irq::kMaster && w.front().value == 0);
  CHECK(gt.bar0().writes_to(irq::bank_iir(1)) == std::vector<uint64_t>{0x01000000u});
  CHECK(gt.bar0().writes_to(irq::bank_iir(0)).empty());   // a bank whose master bit is clear is not read
  CHECK(!w.empty() && w.back().offset == irq::kMaster && w.back().value == irq::kMasterEnable);
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.events.size() == 1 && listener.events[0].first == Engine::Vcs1 && listener.events[0].second == 0x0100u);
  }
  // An error event: EIR read and cleared, bit 0 a hang.
  listener.clear();
  gt.bar0().poke(0x1A000 + irq::kEir, 0x1u | 0x10u);
  gt.raise_gt(3, 0x0008u);
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 2));
  CHECK(gt.bar0().peek(0x1A000 + irq::kEir) == 0);
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.errors.size() == 1 && listener.errors[0].engine == Engine::Vecs0 && listener.errors[0].eir == 0x11u && listener.errors[0].hang);
  }
  listener.clear();
  gt.bar0().poke(0x2000 + irq::kEir, 0x40u);   // a page-table error, not an instruction error
  gt.raise_gt(0, 0x0008u);
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 2));
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.errors.size() == 1 && listener.errors[0].engine == Engine::Rcs0 && listener.errors[0].eir == 0x40u && !listener.errors[0].hang);
  }
  // A masked event never reaches IIR, so it is not ours.
  const uint64_t before = irq.not_ours();
  gt.raise_gt(0, 0x0002u);   // bit 1 is masked in bank 0
  CHECK(!lines.raise(1000));
  CHECK(irq.not_ours() == before + 1);
  // Waiters: RING_IMR bit 0 unmasked while someone waits.
  CHECK(irq.add_waiter(Engine::Rcs0) == MemStatus::Ok && irq.add_waiter(Engine::Rcs0) == MemStatus::Ok);
  CHECK(gt.bar0().peek(0x2000 + irq::kRingImr) == static_cast<uint32_t>(~0x0109u));
  CHECK(irq.remove_waiter(Engine::Rcs0) == MemStatus::Ok);
  CHECK(gt.bar0().peek(0x2000 + irq::kRingImr) == static_cast<uint32_t>(~0x0109u));
  CHECK(irq.remove_waiter(Engine::Rcs0) == MemStatus::Ok);
  CHECK(gt.bar0().peek(0x2000 + irq::kRingImr) == irq::kRingImrDelivered);
  CHECK(irq.remove_waiter(Engine::Rcs0) == MemStatus::BadArgument);
  // The PM bank (RPS, 15.3 step 5).
  CHECK(irq.set_pm_events(0x30) == MemStatus::Ok);
  CHECK(gt.bar0().peek(irq::bank_ier(2)) == 0x30 && gt.bar0().peek(irq::bank_imr(2)) == static_cast<uint32_t>(~0x30u));
  listener.clear();
  gt.raise_gt(2, 0x20u | 0x04u);   // up threshold; the masked up-EI bit stays out
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 1));
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.pm == std::vector<uint16_t>{0x20u});
  }
  // Uninstall: masked, detached, MSI off.
  irq.uninstall();
  CHECK(lines.attached(1000) == 0 && target.cleared == 1 && !irq.delivered());
  CHECK((gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) == 0);
  CHECK(!lines.raise(1000));
  CHECK(gt.bar0().violations().empty());
}

// I7: bank 2 bits 31:16 for the GuC (14; GuCHuC.md 5.1, GUC2HOST bit 31) beside the RPS events in bits 15:0.
void test_guc_bank() {
  FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
  prepare(gt);
  FakeInterruptLines lines;
  Target target;
  Listener listener;
  IntelSklInterrupts irq(gt.uncore(), kGt2Engines);
  CHECK(irq.set_guc_events(0x8000) == MemStatus::NotReady);   // not installed
  CHECK(irq.install(&lines, &target, &listener) == MemStatus::Ok && irq.delivered());
  CHECK(irq.set_pm_events(0x30) == MemStatus::Ok);
  CHECK(irq.set_guc_events(0x8000) == MemStatus::Ok && irq.guc_events() == 0x8000);
  CHECK(gt.bar0().peek(irq::bank_ier(2)) == 0x80000030u && gt.bar0().peek(irq::bank_imr(2)) == static_cast<uint32_t>(~0x80000030u));
  CHECK(irq::kMasterGuc == 1u << 5 && irq::kGucShift == 16);
  // Both halves at once: one read and clear of IIR(2), each half to its listener.
  listener.clear();
  gt.raise_gt(2, 0x80000020u | 0x40000000u);   // bit 30 is masked
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 2));
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.pm == std::vector<uint16_t>{0x20u} && listener.guc == std::vector<uint16_t>{0x8000u});
  }
  CHECK(gt.bar0().peek(irq::bank_iir(2)) == 0);
  // The GuC half alone (master bit 5 only).
  listener.clear();
  gt.raise_gt(2, 0x80000000u);
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 1));
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.pm.empty() && listener.guc == std::vector<uint16_t>{0x8000u});
  }
  // RPS changes its events while the GuC owns the bank: the GuC half is kept.
  CHECK(irq.set_pm_events(0x10) == MemStatus::Ok && gt.bar0().peek(irq::bank_ier(2)) == 0x80000010u);
  listener.clear();
  gt.raise_gt(2, 0x80000010u);
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 2));
  // Given back: the shared code owns the bank with the RPS events alone again.
  CHECK(irq.set_guc_events(0) == MemStatus::Ok && irq.guc_events() == 0);
  CHECK(gt.bar0().peek(irq::bank_ier(2)) == 0x10u && gt.bar0().peek(irq::bank_imr(2)) == static_cast<uint32_t>(~0x10u));
  listener.clear();
  gt.raise_gt(2, 0x80000010u);   // the GuC bit is masked now
  CHECK(lines.raise(1000));
  CHECK(wait_for(irq, listener, 1));
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(listener.pm == std::vector<uint16_t>{0x10u} && listener.guc.empty());
  }
  // Uninstall forgets both.
  CHECK(irq.set_guc_events(0x8000) == MemStatus::Ok);
  irq.uninstall();
  CHECK(irq.guc_events() == 0 && irq.set_guc_events(0x8000) == MemStatus::NotReady);
  CHECK(gt.bar0().violations().empty());
}

void test_polling() {
  // Every way of ending up without a delivered line: the unit polls, and still sees its events.
  for (int variant = 0; variant < 5; ++variant) {
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    FakeInterruptLines lines;
    Target target;
    Listener listener;
    lines.refuse_attach = variant == 0;
    lines.message_lines_left = variant == 1 ? 0 : 8;
    target.refuse = variant == 2;
    IntelSklInterrupts irq(gt.uncore(), kGt2Engines);
    CHECK(irq.install(variant == 3 ? nullptr : &lines, variant == 4 ? nullptr : &target, &listener) == MemStatus::Ok);
    CHECK(!irq.delivered() && lines.total_attached() == 0);
    CHECK(target.cleared == (variant == 0 ? 1u : 0u));   // programmed, then attach refused: cleared again
    gt.raise_gt(1, 0x0001u);
    CHECK(wait_for(irq, listener, 1));
    {
      std::lock_guard<std::mutex> guard(listener.mutex);
      CHECK(listener.events.size() == 1 && listener.events[0].first == Engine::Vcs0 && listener.events[0].second == 1);
    }
    CHECK(gt.bar0().peek(irq::bank_iir(1)) == 0);
    irq.uninstall();
    CHECK(target.cleared == (variant == 0 ? 1u : 0u));
  }
}

void test_failures() {
  {
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    IntelSklInterrupts irq(gt.uncore(), kGt2Engines);
    Listener listener;
    CHECK(irq.install(nullptr, nullptr, nullptr) == MemStatus::BadArgument);
    IntelSklInterrupts no_render(gt.uncore(), static_cast<EngineMask>(kGt2Engines & ~1u));
    CHECK(no_render.install(nullptr, nullptr, &listener) == MemStatus::BadArgument);
    gt.bar0().set_dead(true);
    FakeInterruptLines lines;
    CHECK(irq.install(&lines, nullptr, &listener) == MemStatus::Dead);
    CHECK(!irq.installed() && lines.total_attached() == 0);
  }
  {
    // A device that disappears while installed: the fast routine says "not ours" and the unit notes it.
    FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
    prepare(gt);
    FakeInterruptLines lines;
    Target target;
    Listener listener;
    IntelSklInterrupts irq(gt.uncore(), kGt2Engines);
    CHECK(irq.install(&lines, &target, &listener) == MemStatus::Ok && irq.delivered());
    gt.bar0().set_dead(true);
    CHECK(!lines.raise(1000));
    CHECK(irq.dead());
    irq.poll();
    CHECK(listener.count() == 0);
    irq.uninstall();
    CHECK(lines.attached(1000) == 0 && target.cleared == 1);
  }
  CHECK(engine_set_of(kAllEngines).video == 3 && engine_set_of(kAllEngines).copy == 1 && engine_set_of(kGt2Engines).video == 1);
  Engine e = Engine::Rcs0;
  CHECK(engine_of(hardware::intel_mem::EngineClass::Video, 1, &e) && e == Engine::Vcs1);
  CHECK(!engine_of(hardware::intel_mem::EngineClass::Video, 2, &e));
  CHECK(!engine_of(hardware::intel_mem::EngineClass::Compute, 0, &e));
}

void test_threads() {
  // Interrupts raised from two threads while the thread half runs: every event arrives exactly once.
  FakeIntelSklGt gt(skl_identity(0x1926, 0x6));
  prepare(gt);
  FakeInterruptLines lines;
  Target target;
  Listener listener;
  IntelSklInterrupts irq(gt.uncore(), kAllEngines);
  CHECK(irq.install(&lines, &target, &listener) == MemStatus::Ok);
  constexpr int kRounds = 200;
  int seen = 0;
  for (int round = 0; round < kRounds; ++round) {
    listener.clear();
    std::thread a([&] {
      gt.raise_gt(0, 0x0001u);
      (void)lines.raise(1000);
    });
    std::thread b([&] {
      gt.raise_gt(3, 0x0100u);
      (void)lines.raise(1000);
    });
    a.join();
    b.join();
    (void)lines.raise(1000);   // (an edge folded into the one before is raised again, as the device does for a new event)
    if (!wait_for(irq, listener, 2)) break;
    std::lock_guard<std::mutex> guard(listener.mutex);
    bool render = false, vecs = false;
    for (const auto& [engine, events] : listener.events) {
      render |= engine == Engine::Rcs0 && events == 1;
      vecs |= engine == Engine::Vecs0 && events == 0x100;
    }
    seen += render && vecs;
  }
  CHECK(seen == kRounds);
  irq.uninstall();
}

// The display unit's link (status file K1; sections 12 and 14 handler step 4): the master's display groups taken only while a link is
// set; the link's routine runs with the master still disabled and enables it itself; GT bits it reads come back through defer(); a
// routine that did not run leaves the master to this class; a service request alone; set_display(nullptr) waits for a call in progress;
// the link survives uninstall() and install().
struct DisplayLink final : IIntelSklDisplayLink {
  FakeIntelSklGt* gt = nullptr;
  IntelSklInterrupts* irq = nullptr;
  uint32_t level = 0;             // atomic: the display groups' level the master shows
  bool run = true;                // atomic; false: display_interrupt() says no routine ran
  bool raise_during = false;      // atomic: a render user interrupt arrives while the routine runs
  uint32_t routines = 0, services = 0, entered_enabled = 0;   // atomics
  uint32_t slow_service_ms = 0;   // atomic
  bool in_service = false;        // atomic
  bool display_interrupt() override {
    __atomic_add_fetch(&routines, 1u, __ATOMIC_RELAXED);
    if (gt->bar0().peek(irq::kMaster) & irq::kMasterEnable) __atomic_add_fetch(&entered_enabled, 1u, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&run, __ATOMIC_ACQUIRE)) return false;
    if (__atomic_load_n(&raise_during, __ATOMIC_ACQUIRE)) gt->raise_gt(0, 1u << 0);
    // The display's routine as the display unit has it on version 9: master off, read, GT bits handed back, its groups, master on.
    gt->bar0().write(irq::kMaster, 4, 0);
    const uint32_t master = static_cast<uint32_t>(gt->bar0().read(irq::kMaster, 4));
    irq->defer(master);
    __atomic_store_n(&level, 0u, __ATOMIC_RELEASE);
    gt->bar0().write(irq::kMaster, 4, irq::kMasterEnable);
    return true;
  }
  void display_service() override {
    __atomic_store_n(&in_service, true, __ATOMIC_RELEASE);
    const uint32_t slow = __atomic_load_n(&slow_service_ms, __ATOMIC_ACQUIRE);
    if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
    __atomic_add_fetch(&services, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&in_service, false, __ATOMIC_RELEASE);
  }
  uint32_t get(const uint32_t& v) const { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); }
};

template <typename F>
bool settle(F done) {
  for (int i = 0; i < 2000; ++i) {
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return done();
}

void test_display_link() {
  FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
  prepare(gt);
  DisplayLink link;
  link.gt = &gt;
  // The master also shows the display groups' level (bit 23, PCH) while the link's `level` is set.
  gt.bar0().define(irq::kMaster).on_read([&](uint64_t value) -> uint64_t {
    return (value & irq::kMasterEnable) | gt.master_groups() | __atomic_load_n(&link.level, __ATOMIC_ACQUIRE);
  });
  FakeInterruptLines lines;
  Target target;
  Listener listener;
  IntelSklInterrupts irq(gt.uncore(), kGt2Engines);
  link.irq = &irq;
  CHECK(irq::kMasterDisplayGroups == 0x00D70000u);
  CHECK(irq.install(&lines, &target, &listener) == MemStatus::Ok && irq.delivered());
  // No link: a display group bit is not ours, the master on again.
  __atomic_store_n(&link.level, 1u << 23, __ATOMIC_RELEASE);
  CHECK(!lines.raise(irq.line()));
  CHECK(irq.not_ours() == 1 && (gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) != 0);
  // Linked: taken; the routine runs with the master disabled, then the display's thread half.
  irq.set_display(&link);
  CHECK(irq.display_linked());
  CHECK(lines.raise(irq.line()));
  CHECK(settle([&] { return link.get(link.services) == 1; }));
  CHECK(link.get(link.routines) == 1 && link.get(link.entered_enabled) == 0);
  CHECK((gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) != 0);
  CHECK(irq.display_interrupts() == 1 && irq.display_services() == 1);
  // A GT event at the same time: its bank serviced by this class, its event to the listener, the display's routine still run.
  listener.clear();
  __atomic_store_n(&link.level, 1u << 23, __ATOMIC_RELEASE);
  gt.raise_gt(0, 1u << 0);
  CHECK(lines.raise(irq.line()));
  CHECK(wait_for(irq, listener, 1));
  CHECK(settle([&] { return link.get(link.services) == 2; }));
  CHECK(gt.bar0().peek(irq::bank_iir(0)) == 0 && link.get(link.routines) == 2);
  // A GT event that arrives while the display's routine runs: the routine reads it from the master and hands it back (defer).
  listener.clear();
  __atomic_store_n(&link.raise_during, true, __ATOMIC_RELEASE);
  __atomic_store_n(&link.level, 1u << 22, __ATOMIC_RELEASE);
  CHECK(lines.raise(irq.line()));
  CHECK(wait_for(irq, listener, 1));
  CHECK(irq.deferred() >= 1 && gt.bar0().peek(irq::bank_iir(0)) == 0);
  {
    std::lock_guard<std::mutex> guard(listener.mutex);
    CHECK(!listener.events.empty() && listener.events[0].first == Engine::Rcs0 && (listener.events[0].second & 1u) != 0);
  }
  __atomic_store_n(&link.raise_during, false, __ATOMIC_RELEASE);
  // A routine that did not run: this class enables the master.
  CHECK(settle([&] { return link.get(link.services) >= 3; }));
  __atomic_store_n(&link.run, false, __ATOMIC_RELEASE);
  __atomic_store_n(&link.level, 1u << 16, __ATOMIC_RELEASE);
  const uint32_t routines = link.get(link.routines);
  CHECK(lines.raise(irq.line()));
  CHECK(settle([&] { return link.get(link.routines) == routines + 1; }));
  CHECK(settle([&] { return (gt.bar0().peek(irq::kMaster) & irq::kMasterEnable) != 0; }));
  __atomic_store_n(&link.level, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&link.run, true, __ATOMIC_RELEASE);
  // A service request alone: the thread half without the routine and without a master write.
  CHECK(settle([&] { return link.get(link.services) >= 4; }));
  const uint32_t services = link.get(link.services), before_routines = link.get(link.routines);
  const size_t master_writes = gt.bar0().writes_to(irq::kMaster).size();
  irq.request_display_service();
  CHECK(settle([&] { return link.get(link.services) == services + 1; }));
  CHECK(link.get(link.routines) == before_routines && gt.bar0().writes_to(irq::kMaster).size() == master_writes);
  // The link survives uninstall and install (suspend, resume, a GT reset).
  irq.uninstall();
  CHECK(irq.display_linked());
  CHECK(irq.install(&lines, &target, &listener) == MemStatus::Ok);
  __atomic_store_n(&link.level, 1u << 20, __ATOMIC_RELEASE);
  CHECK(lines.raise(irq.line()));
  CHECK(settle([&] { return link.get(link.services) == services + 2; }));
  // set_display(nullptr) waits for a display service in progress; nothing calls the old link afterwards.
  __atomic_store_n(&link.slow_service_ms, 50u, __ATOMIC_RELEASE);
  irq.request_display_service();
  CHECK(settle([&] { return __atomic_load_n(&link.in_service, __ATOMIC_ACQUIRE); }));
  irq.set_display(nullptr);
  CHECK(!__atomic_load_n(&link.in_service, __ATOMIC_ACQUIRE) && !irq.display_linked());
  const uint32_t final_services = link.get(link.services), final_routines = link.get(link.routines);
  irq.request_display_service();
  __atomic_store_n(&link.level, 1u << 23, __ATOMIC_RELEASE);
  (void)lines.raise(irq.line());
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(link.get(link.services) == final_services && link.get(link.routines) == final_routines);
  irq.uninstall();
}

}  // namespace

int main() {
  test_setup_sequence();
  test_message_line_and_handler();
  test_guc_bank();
  test_polling();
  test_failures();
  test_threads();
  test_display_link();
  if (g_failed == 0) printf("IntelSklInterruptsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}

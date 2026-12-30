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

// NvTuringIrq against the board's vector tree model (docs/Hardware/Nvidia/TuringAndLater.md 14.1) and FakeInterruptLines: message
// delivery and every fallback to polling, the fast routine and its leaf clear, the deferred work, unknown vectors disabled, add/remove
// rules, a device that reads all-ones, stop. Built twice: with real threads (NvTuringIrqTest, -pthread; also a test with several threads
// raising, polling and registering at once) and with KernelStubs (NvTuringIrqPumpTest, NVTURING_IRQ_PUMP: no thread can be started, the
// work runs only from poll()).
#include <atomic>
#include <chrono>
#include <thread>
#include "FakeNvTuringBoard.hpp"
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"

using namespace hardware::nv_turing;
using nvturingtest::FakeNvTuringBoard;

namespace {

struct FakeTarget final : INvTuringMessageTarget {
  bool refuse = false;
  int programmed = 0, cleared = 0;
  uint32_t vector = 0;
  bool program_message(uint32_t v) override {
    if (refuse) return false;
    ++programmed;
    vector = v;
    return true;
  }
  void clear_message() override { ++cleared; }
};

// One source per vector: the "unit" has its own status word that the fast routine clears.
struct Source {
  FakeNvTuringBoard* board = nullptr;
  std::atomic<int> fast{0}, work{0};
  std::atomic<uint32_t> last_vector{0};
  bool known = true;
};
bool source_fast(void* context, uint32_t vector) {
  Source* s = static_cast<Source*>(context);
  s->fast.fetch_add(1);
  s->last_vector = vector;
  return s->known;
}
void source_work(void* context, uint32_t) { static_cast<Source*>(context)->work.fetch_add(1); }

// Waits (real time) for the deferred thread, or runs the work by hand where there is none.
bool settle(NvTuringIrq& irq, const std::atomic<int>& counter, int wanted) {
  for (int i = 0; i < 2000; ++i) {
    irq.poll();
    if (counter.load() >= wanted) return true;
#ifndef NVTURING_IRQ_PUMP
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
  }
  return counter.load() >= wanted;
}

bool wrote(drivertest::RegisterModel& bar0, uint64_t offset, uint64_t value) {
  for (const auto& w : bar0.writes())
    if (w.offset == offset && w.value == value) return true;
  return false;
}

void message_delivery() {
  FakeNvTuringBoard board(0x172);
  FakeTarget target;
  NvTuringIrq irq(board.bar0);
  CHECK(irq.start(&board.lines, &target, "nvturing-test") == NvTuringDelivery::Message);
  CHECK(target.programmed == 1 && target.vector == 0x40);   // FakeInterruptLines: line 1000, vector 0x40
  CHECK(board.lines.attached(1000) == 1);
  CHECK(wrote(board.bar0, 0xb81608, 0xf));                  // the tree armed
  CHECK(board.log.in_order({"irq attach 1000 nvturing-test"}));

  Source source;
  CHECK(irq.add(37, &source_fast, &source_work, &source));
  CHECK(irq.registered(37));
  CHECK(board.enabled(1) == (1u << 5));                     // leaf 1 bit 5 (enable set 0xb81204)
  CHECK(wrote(board.bar0, 0xb81204, 1u << 5));
  board.bar0.clear_log();
  board.raise_vector(37);
  CHECK(board.lines.raise(1000));
  CHECK(source.fast.load() == 1 && source.last_vector.load() == 37);
  CHECK(settle(irq, source.work, 1));
  // 14.1: disarm, walk, the leaf bit cleared, re-arm.
  CHECK(board.bar0.wrote_in_order({{0xb81610, 0xf}, {0xb81004, 1u << 5}, {0xb81608, 0xf}}));
  CHECK(board.bar0.peek(0xb81004) == 0 && board.bar0.peek(0xb81600) == 0);
  CHECK(irq.interrupts() == 1);
  // Nothing pending: not this device's interrupt.
  CHECK(!board.lines.raise(1000));
  CHECK(irq.interrupts() == 1);

  // Two interrupts before the work runs fold into the work's batch; both fast routines run.
  board.raise_vector(37);
  CHECK(board.lines.raise(1000));
  board.raise_vector(37);
  CHECK(board.lines.raise(1000));
  CHECK(source.fast.load() == 3);
  CHECK(settle(irq, source.work, 2));
  CHECK(source.work.load() <= 3);

  // A handler that does not know its vector: disabled like an unknown one.
  Source unknown;
  unknown.known = false;
  CHECK(irq.add(200, &source_fast, nullptr, &unknown));
  board.raise_vector(200);
  CHECK(board.lines.raise(1000));
  CHECK(unknown.fast.load() == 1 && irq.unknown_vectors() == 1);
  CHECK(board.enabled(6) == 0);                             // leaf 6 bit 8 disabled again (0xb81418)
  CHECK(wrote(board.bar0, 0xb81418, 1u << 8));

  // An enabled vector nobody registered.
  board.bar0.write32(0xb81200, 1u << 3);
  board.raise_vector(3);
  CHECK(board.lines.raise(1000));
  CHECK(irq.unknown_vectors() == 2 && board.enabled(0) == 0);

  // remove(): disabled, then no longer called.
  irq.remove(37);
  CHECK(!irq.registered(37) && board.enabled(1) == 0);
  const int fast_before = source.fast.load();
  board.bar0.write32(0xb81204, 1u << 5);                    // (enabled behind the driver's back: it is unknown now)
  board.raise_vector(37);
  CHECK(board.lines.raise(1000));
  CHECK(source.fast.load() == fast_before);
  irq.remove(37);                                           // twice: nothing
  irq.remove(999);

  irq.stop();
  CHECK(target.cleared == 1 && board.lines.attached(1000) == 0);
  CHECK(wrote(board.bar0, 0xb81610, 0xf));
  CHECK(irq.delivery() == NvTuringDelivery::Stopped);
  CHECK(!irq.add(5, &source_fast, nullptr, &source));       // stopped
  CHECK(!irq.service());
  irq.stop();                                               // twice: nothing
  CHECK(board.bar0.violations().empty());
}

void add_rules() {
  FakeNvTuringBoard board(0x172);
  NvTuringIrq irq(board.bar0);
  Source source;
  CHECK(!irq.add(5, &source_fast, nullptr, &source));       // not started
  CHECK(irq.start(nullptr, nullptr, "t") == NvTuringDelivery::Polled);
  CHECK(irq.start(nullptr, nullptr, "t") == NvTuringDelivery::Polled);   // already started
  CHECK(!irq.add(256, &source_fast, nullptr, &source));
  CHECK(!irq.add(5, nullptr, nullptr, &source));
  CHECK(irq.add(5, &source_fast, nullptr, &source));
  CHECK(!irq.add(5, &source_fast, nullptr, &source));       // taken
  CHECK(irq.add(255, &source_fast, nullptr, &source));
  CHECK(board.enabled(7) == (1u << 31));
  irq.stop();                                               // removes both
  CHECK(board.enabled(0) == 0 && board.enabled(7) == 0);
  CHECK(!irq.registered(5) && !irq.registered(255) && !irq.registered(300));
}

void fallbacks() {
  {
    FakeNvTuringBoard board(0x172);
    FakeTarget target;
    target.refuse = true;                                   // MSI would not switch on
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Polled);
    CHECK(board.lines.attached(1000) == 0);
    CHECK(board.log.in_order({"irq attach 1000 t", "irq detach 1000"}));
    irq.stop();
    CHECK(target.cleared == 0);
  }
  {
    FakeNvTuringBoard board(0x172);
    board.lines.refuse_attach = true;
    FakeTarget target;
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Polled);
    CHECK(target.programmed == 0);
  }
  {
    FakeNvTuringBoard board(0x172);
    board.lines.message_lines_left = 0;
    FakeTarget target;
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Polled);
    CHECK(target.programmed == 0);
  }
  {
    // Polled: poll() walks the tree and runs the work.
    FakeNvTuringBoard board(0x194);
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, nullptr, "t") == NvTuringDelivery::Polled);
    Source source;
    CHECK(irq.add(130, &source_fast, &source_work, &source));
    irq.poll();
    CHECK(source.fast.load() == 0);                         // nothing pending
    board.raise_vector(130);
    CHECK(settle(irq, source.work, 1));
    CHECK(source.fast.load() == 1 && board.bar0.peek(0xb81010) == 0);
  }
}

// A line kept across stop and start (suspend and resume) is allocated once: the platform cannot take a line back.
void kept_line() {
  FakeNvTuringBoard board(0x172);
  FakeTarget target;
  const uint32_t before = board.lines.message_lines_left;
  Optional<hardware::driver::IInterruptLines::MessageLine> kept;
  for (int round = 0; round < 4; ++round) {
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, &target, "t", &kept) == NvTuringDelivery::Message);
    CHECK(kept.has_value() && kept.value().number == 1000);
    CHECK(board.lines.attached(1000) == 1);
    CHECK(target.vector == 0x40);
    irq.stop();
    CHECK(board.lines.attached(1000) == 0);
  }
  CHECK(board.lines.message_lines_left == before - 1);
  CHECK(target.programmed == 4 && target.cleared == 4);
  // A refused message keeps the line too, so the next start does not allocate another.
  target.refuse = true;
  {
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, &target, "t", &kept) == NvTuringDelivery::Polled);
    CHECK(board.lines.attached(1000) == 0);
  }
  CHECK(board.lines.message_lines_left == before - 1);
  // Without `kept`, every start allocates.
  target.refuse = false;
  {
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Message);
  }
  CHECK(board.lines.message_lines_left == before - 2);
}

void device_gone() {
  FakeNvTuringBoard board(0x172);
  FakeTarget target;
  NvTuringIrq irq(board.bar0);
  CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Message);
  Source source;
  CHECK(irq.add(1, &source_fast, &source_work, &source));
  board.bar0.set_dead(true);
  CHECK(!board.lines.raise(1000));
  CHECK(irq.device_gone() && source.fast.load() == 0);
  irq.stop();   // writes into the dead device are dropped; nothing hangs
}

#ifndef NVTURING_IRQ_PUMP
// Several threads at once: two raise the line, one polls, and the main thread registers and removes a second vector, while the first
// vector's work counts. Run under ASan/UBSan here; the status file records the TSan run.
void threads() {
  FakeNvTuringBoard board(0x172);
  FakeTarget target;
  NvTuringIrq irq(board.bar0);
  CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Message);
  Source steady, churn;
  CHECK(irq.add(10, &source_fast, &source_work, &steady));
  std::atomic<bool> done{false};
  std::atomic<int> raised{0};
  auto raiser = [&] {
    while (!done.load()) {
      board.raise_vector(10);
      if (board.lines.raise(1000)) raised.fetch_add(1);
      std::this_thread::yield();
    }
  };
  std::thread a(raiser), b(raiser);
  std::thread poller([&] {
    while (!done.load()) {
      irq.poll();
      std::this_thread::yield();
    }
  });
  for (int i = 0; i < 300; ++i) {
    CHECK(irq.add(11, &source_fast, &source_work, &churn));
    board.raise_vector(11);
    (void)board.lines.raise(1000);
    irq.remove(11);
  }
  done = true;
  a.join();
  b.join();
  poller.join();
  CHECK(steady.fast.load() > 0);
  CHECK(settle(irq, steady.work, 1));
  irq.stop();
  CHECK(!irq.registered(10) && board.lines.attached(1000) == 0);
}
#endif

// 14.1: the PMC stall tree of Turing without GSP-RM, walked after the vector tree. The model: 0x000100 reads the pending unit bits (the
// units' own status), 0x000160 / 0x000180 set and clear a PMC enable word.
void pmc_tree() {
  FakeNvTuringBoard board(0x164);   // TU104
  std::atomic<uint32_t> pmc_enable{0};
  board.bar0.define(0x000100).reset_value(0);
  board.bar0.define(0x000160).on_write([&](uint64_t v) { pmc_enable.fetch_or(uint32_t(v)); });
  board.bar0.define(0x000180).on_write([&](uint64_t v) { pmc_enable.fetch_and(~uint32_t(v)); });
  FakeTarget target;
  NvTuringIrq irq(board.bar0);
  Source fifo;
  CHECK(!irq.use_pmc(*nv_turing_find_chip(0x164)));   // not started
  CHECK(irq.start(&board.lines, &target, "t") == NvTuringDelivery::Message);
  CHECK(!irq.add_pmc(8, &source_fast, &source_work, &fifo));   // the PMC walk is not switched on
  CHECK(!irq.use_pmc(*nv_turing_find_chip(0x172)));   // GA102: no PMC tree (vector tree only)
  CHECK(!irq.pmc_used());
  CHECK(irq.use_pmc(*nv_turing_find_chip(0x164)));
  CHECK(irq.use_pmc(*nv_turing_find_chip(0x164)));    // twice: still on
  CHECK(!irq.add_pmc(32, &source_fast, nullptr, &fifo));
  CHECK(!irq.add_pmc(8, nullptr, nullptr, &fifo));
  CHECK(irq.add_pmc(8, &source_fast, &source_work, &fifo));
  CHECK(!irq.add_pmc(8, &source_fast, nullptr, &fifo));        // taken
  CHECK(irq.pmc_registered(8) && !irq.pmc_registered(9) && !irq.pmc_registered(40));
  CHECK(wrote(board.bar0, 0x000160, 0x100) && pmc_enable.load() == 0x100);

  // The FIFO raises: the routine runs with the bit number, the work follows.
  board.bar0.poke(0x000100, 0x100);
  CHECK(board.lines.raise(1000));
  CHECK(fifo.fast.load() == 1 && fifo.last_vector.load() == 8);
  board.bar0.poke(0x000100, 0);
  CHECK(settle(irq, fifo.work, 1));
  CHECK(irq.interrupts() == 1);
  CHECK(!board.lines.raise(1000));                    // nothing pending in either tree

  // A pending PMC bit nobody registered (PRI ring, bit 30) is disabled in the PMC tree.
  board.bar0.poke(0x000100, 0x40000000u);
  CHECK(board.lines.raise(1000));
  CHECK(wrote(board.bar0, 0x000180, 0x40000000u) && irq.unknown_pmc_bits() == 1);
  board.bar0.poke(0x000100, 0);
  // A handler that does not know its bit: disabled the same way.
  fifo.known = false;
  board.bar0.poke(0x000100, 0x100);
  CHECK(board.lines.raise(1000));
  CHECK(wrote(board.bar0, 0x000180, 0x100) && irq.unknown_pmc_bits() == 2);
  board.bar0.poke(0x000100, 0);
  fifo.known = true;

  // Both trees in one walk: a vector and the PMC bit.
  Source vector;
  CHECK(irq.add(37, &source_fast, &source_work, &vector));
  board.raise_vector(37);
  board.bar0.poke(0x000100, 0x100);
  CHECK(board.lines.raise(1000));
  CHECK(vector.fast.load() == 1 && fifo.fast.load() == 3);
  board.bar0.poke(0x000100, 0);

  // A PMC register that reads all-ones: the device is gone.
  board.bar0.poke(0x000100, 0xffffffffu);
  CHECK(!board.lines.raise(1000));
  CHECK(irq.device_gone());
  board.bar0.poke(0x000100, 0);

  irq.remove_pmc(8);
  CHECK(!irq.pmc_registered(8) && (pmc_enable.load() & 0x100) == 0);
  irq.remove_pmc(8);    // twice: nothing
  irq.remove_pmc(99);
  CHECK(irq.add_pmc(8, &source_fast, nullptr, &fifo));
  irq.stop();           // removes the PMC slot and switches the walk off
  CHECK(!irq.pmc_registered(8) && !irq.pmc_used() && (pmc_enable.load() & 0x100) == 0);
  CHECK(board.bar0.violations().empty());
}

}  // namespace

int main() {
  pmc_tree();
  message_delivery();
  add_rules();
  fallbacks();
  kept_line();
  device_gone();
#ifndef NVTURING_IRQ_PUMP
  threads();
  return nvturingtest::report("NvTuringIrqTest");
#else
  return nvturingtest::report("NvTuringIrqPumpTest");
#endif
}

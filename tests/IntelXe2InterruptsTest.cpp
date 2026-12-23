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
// Interrupt registers of Xe2Xe3.md 14.1 to 14.4: the reset, the post-install enables, the engine and GuC enables of each GT, and the
// handler against the interrupt model of tests/FakeIntelXe2Device.hpp (selector/identity handshake, write-1-to-clear words).
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Interrupts.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct Event {
  int kind;   // 0 engine, 1 guc, 2 other, 3 error, 4 tile0, 5 gunit, 6 unknown
  uint32_t a;
  uint32_t b;
  bool operator==(const Event&) const = default;
};

class Sink final : public IXe2InterruptSink {
 public:
  void engine_interrupt(EngineId e, uint16_t bits) override { add({0, static_cast<uint32_t>(e), bits}); }
  void guc_interrupt(Gt gt, uint16_t bits) override { add({1, static_cast<uint32_t>(gt), bits}); }
  void other_interrupt(Xe2IrqOther s, uint16_t bits) override { add({2, static_cast<uint32_t>(s), bits}); }
  void hardware_error(uint32_t severities) override { add({3, severities, 0}); }
  void tile0_interrupt(Xe2Tile0Source s) override { add({4, static_cast<uint32_t>(s), 0}); }
  void gunit_misc_interrupt(uint32_t identity) override { add({5, identity, 0}); }
  void unknown_identity(uint32_t word, uint32_t identity) override { add({6, word, identity}); }
  void add(Event e) {
    std::lock_guard<std::mutex> guard(mutex);
    events.push_back(e);
  }
  std::mutex mutex;
  std::vector<Event> events;
};

// A clock that moves 10 us at every reading.
class TickingTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override { return __atomic_add_fetch(&now_, 10, __ATOMIC_RELAXED); }
  void delay_us(uint64_t us) override { __atomic_add_fetch(&now_, us, __ATOMIC_RELAXED); }

 private:
  mutable uint64_t now_ = 0;
};

constexpr EngineMask kLnl = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) |
                            engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Vcs0) | engine_bit(EngineId::Vcs2) |
                            engine_bit(EngineId::Vecs0) | engine_bit(EngineId::Gsccs0);

void setup(FakeIntelXe2Device& dev) {
  dev.add_interrupts();
  for (uint32_t r = 0x190030; r <= 0x19011C; r += 4) {
    if (r < 0x190060 || r >= 0x190080) dev.regs.define(r);
  }
  for (uint32_t base : {0x444E0u, 0x444F0u}) {
    dev.regs.define(base + 4);
    dev.regs.define(base + 0xC);
  }
  dev.regs.define(0x444E8).write_one_to_clear();
}

void test_tables() {
  const Xe2IrqEnables a = irq_enables(2004, false), b = irq_enables(3511, false), c = irq_enables(3511, true);
  CHECK(a.common == 0x11 && a.render_compute == 0x11 && b.render_compute == 0x15 && c.render_compute == 0x11 && b.common == 0x11);
  EngineId id = EngineId::Count;
  CHECK(engine_of_identity(0, 0, &id) && id == EngineId::Rcs0);
  CHECK(engine_of_identity(3, 8, &id) && id == EngineId::Bcs8);
  CHECK(engine_of_identity(4, 6, &id) && id == EngineId::Gsccs0);
  CHECK(engine_of_identity(5, 3, &id) && id == EngineId::Ccs3);
  CHECK(engine_of_identity(2, 3, &id) && id == EngineId::Vecs3);
  CHECK(!engine_of_identity(4, 0, &id) && !engine_of_identity(0, 1, &id) && !engine_of_identity(6, 0, &id) && !engine_of_identity(1, 9, &id));
  CHECK(engine_irq_bit(EngineId::Rcs0).word == 0 && engine_irq_bit(EngineId::Rcs0).bit == 0);
  CHECK(engine_irq_bit(EngineId::Ccs2).bit == 6 && engine_irq_bit(EngineId::Bcs0).bit == 15 && engine_irq_bit(EngineId::Bcs7).bit == 8);
  CHECK(engine_irq_bit(EngineId::Bcs8).bit == 23 && engine_irq_bit(EngineId::Gsccs0).bit == 31);
  CHECK(engine_irq_bit(EngineId::Vcs3).word == 1 && engine_irq_bit(EngineId::Vcs3).bit == 3 && engine_irq_bit(EngineId::Vecs1).bit == 30);
}

void test_reset_and_enable() {
  FakeIntelXe2Device dev;
  setup(dev);
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Interrupts irq(mmio, time, 2004, kLnl, true, false);
  dev.regs.poke(0x444F0 + 8, 0x08000000);
  dev.raise_master(1u << 16);
  irq.reset();
  CHECK(dev.regs.peek(0x190030) == 0 && dev.regs.peek(0x190034) == 0 && dev.regs.peek(0x190048) == 0);
  for (uint32_t r : {0x190090u, 0x1900A0u, 0x1900A8u, 0x1900ACu, 0x1900D0u, 0x190100u, 0x19011Cu, 0x1900E8u, 0x1900F4u, 0x1900E4u,
                     0x1900F0u, 0x444E4u, 0x444F4u}) {
    CHECK(dev.regs.peek(r) == 0xFFFFFFFFu);
  }
  CHECK(dev.regs.writes_to(0x190110).size() == 0 && dev.regs.writes_to(0x1900B0).size() == 0 && dev.regs.writes_to(0x190104).size() == 0);
  CHECK(dev.regs.peek(0x444F8) == 0 && dev.regs.writes_to(0x444F8).size() == 2 && dev.regs.peek(0x444FC) == 0);
  CHECK(!dev.master_enabled() && dev.regs.read(0x190010, 4) == 0);   // the latched display bit was acknowledged
  CHECK(dev.regs.wrote_in_order({{0x190008, 0}, {0x190030, 0}, {0x190090, 0xFFFFFFFFu}, {0x444E4, 0xFFFFFFFFu}, {0x444EC, 0},
                                 {0x444F4, 0xFFFFFFFFu}, {0x190010, 0xFFFFFFFFu}}));
  // Without a GSC engine the GSC and KCR registers are left alone.
  {
    FakeIntelXe2Device d2;
    setup(d2);
    IntelXe2Mmio m2(d2.regs, false);
    IntelXe2Interrupts i2(m2, time, 2004, kLnl & ~engine_bit(EngineId::Gsccs0), false, false);
    i2.reset();
    CHECK(d2.regs.writes_to(0x190044).size() == 0 && d2.regs.writes_to(0x1900F0).size() == 0 && d2.regs.writes_to(0x1900E4).size() == 0);
  }
  irq.enable_engines(Gt::Primary);
  CHECK(dev.regs.peek(0x190030) == 0x00110011 && dev.regs.peek(0x190048) == 0x00110000);
  CHECK(dev.regs.peek(0x190090) == ~0x00110000u && dev.regs.peek(0x1900A0) == ~0x00110000u);
  CHECK(dev.regs.peek(0x19011C) == ~0x00110011u && dev.regs.peek(0x190100) == ~0x00110011u);
  irq.enable_engines(Gt::Media);
  CHECK(dev.regs.peek(0x190034) == 0x00110011 && dev.regs.peek(0x1900A8) == ~0x00110011u && dev.regs.peek(0x1900AC) == ~0x00110011u);
  CHECK(dev.regs.peek(0x1900D0) == ~0x00110011u && dev.regs.writes_to(0x1900B0).size() == 0);
  CHECK(dev.regs.peek(0x190044) == (0x31u | 0x4000u) && dev.regs.peek(0x1900F4) == ~0x31u && dev.regs.peek(0x1900E4) == ~0x40000000u);
  CHECK(dev.regs.peek(0x190040) == 0x000E0000 && dev.regs.peek(0x1900F0) == ~0x000E0000u);
  irq.enable_guc(Gt::Primary);
  CHECK(dev.regs.peek(0x190038) == 0x80000000u && dev.regs.peek(0x1900E8) == 0x7FFFFFFFu);
  irq.enable_guc(Gt::Media);
  CHECK(dev.regs.peek(0x1900E8) == 0x7FFF7FFFu);
  irq.post_install();
  CHECK(dev.regs.peek(0x444F4) == ~0x08000000u && dev.regs.peek(0x444FC) == 0x08000000u && dev.master_enabled());
  // 35.11 without MSI-X: the compute-walker bit for render and compute only.
  FakeIntelXe2Device d3;
  setup(d3);
  IntelXe2Mmio m3(d3.regs, false);
  IntelXe2Interrupts i3(m3, time, 3511, kLnl | engine_bit(EngineId::Bcs1), false, false);
  i3.enable_engines(Gt::Primary);
  CHECK(d3.regs.peek(0x190030) == 0x00150011 && d3.regs.peek(0x190048) == 0x00150000 && d3.regs.peek(0x190090) == ~0x00150000u);
  CHECK(d3.regs.peek(0x1900A0) == ~0x00110000u && d3.regs.peek(0x190110) == ~0x00110011u && d3.regs.peek(0x190100) == ~0x00150015u);
}

void test_handle() {
  FakeIntelXe2Device dev;
  setup(dev);
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Interrupts irq(mmio, time, 2004, kLnl, true, false);
  irq.post_install();
  Sink sink;
  // Nothing pending: not ours, master back on.
  CHECK(!irq.handle(sink) && dev.master_enabled() && sink.events.empty());
  // Several sources in both words.
  dev.raise_gt(0, 0, 0, 0, kIrqUser);                      // rcs0
  dev.raise_gt(0, 23, 3, 8, kIrqUser | kIrqFlushComplete); // bcs8
  dev.raise_gt(0, 25, 4, 0, kIrqGucToHost);                // primary GuC
  dev.raise_gt(0, 24, 4, 16, kIrqGucToHost);               // media GuC
  dev.raise_gt(0, 31, 4, 6, kIrqGscErComplete);            // the GSC engine
  dev.raise_gt(1, 2, 1, 2, kIrqUser);                      // vcs2
  dev.raise_gt(1, 31, 2, 0, kIrqUser);                     // vecs0
  dev.raise_gt(1, 5, 4, 3, 0x1);                           // GSC proxy (HECI2)
  dev.raise_gt(1, 6, 4, 4, 0x2);                           // KCR
  dev.raise_gt(1, 7, 1, 5, kIrqUser);                      // vcs5: not fused in
  dev.set_identity_delay(3);
  dev.regs.poke(0x444F8, 0x08000000);
  dev.raise_master((1u << 26) | (1u << 28) | (1u << 10) | (1u << 16) | (1u << 12) | (1u << 11) | (1u << 13) | (1u << 29));
  CHECK(irq.handle(sink));
  CHECK(dev.gt_pending(0) == 0 && dev.gt_pending(1) == 0 && dev.regs.read(0x190010, 4) == 0 && dev.master_enabled());
  CHECK(dev.irq_acknowledged() == 10 && dev.irq_selector_errors() == 0 && dev.regs.peek(0x444F8) == 0);
  const std::vector<Event> want = {
      {0, static_cast<uint32_t>(EngineId::Rcs0), kIrqUser},
      {0, static_cast<uint32_t>(EngineId::Bcs8), kIrqUser | kIrqFlushComplete},
      {1, 1, kIrqGucToHost},
      {1, 0, kIrqGucToHost},
      {0, static_cast<uint32_t>(EngineId::Gsccs0), kIrqGscErComplete},
      {0, static_cast<uint32_t>(EngineId::Vcs2), kIrqUser},
      {2, 0, 1},
      {2, 1, 2},
      {6, 1, (5u << 20) | (1u << 16) | 1u | 0x80000000u},
      {0, static_cast<uint32_t>(EngineId::Vecs0), kIrqUser},
      {3, 5, 0},
      {4, static_cast<uint32_t>(Xe2Tile0Source::CscHeci), 0},
      {4, static_cast<uint32_t>(Xe2Tile0Source::Display), 0},
      {4, static_cast<uint32_t>(Xe2Tile0Source::I2c), 0},
      {4, static_cast<uint32_t>(Xe2Tile0Source::SystemController), 0},
      {4, static_cast<uint32_t>(Xe2Tile0Source::Mert), 0},
      {5, 0x08000000u, 0},
  };
  CHECK(sink.events == want);
  CHECK(irq.unknown_identities() == 1 && irq.identity_timeouts() == 0);
  // Order of 14.4: master off, acknowledge the tile, the master word, then the GT words; master on last.
  sink.events.clear();
  dev.raise_gt(0, 0, 0, 0, kIrqUser);
  const uint64_t from = dev.regs.write_count();
  CHECK(irq.handle(sink));
  CHECK(dev.regs.wrote_exactly({{0x190008, 0}, {0x190008, 1}, {0x190010, 1}, {0x190070, 1}, {0x190060, 0x80000001u},
                                {0x190018, 1}, {0x190008, 0x80000000u}}, from));
  // An identity that never becomes valid: counted, nothing dispatched, the word still cleared.
  sink.events.clear();
  dev.set_identity_delay(0, true);
  dev.raise_gt(0, 4, 5, 0, kIrqUser);
  CHECK(irq.handle(sink) && sink.events.empty() && irq.identity_timeouts() == 1 && dev.gt_pending(0) == 0);
  dev.set_identity_delay(0, false);
  // The time limit ends the poll before the read limit when the clock moves.
  {
    TickingTime ticking;
    IntelXe2Interrupts timed(mmio, ticking, 2004, kLnl, true, false);
    dev.set_identity_delay(1000000);
    dev.raise_gt(0, 4, 5, 0, kIrqUser);
    const uint64_t reads = dev.regs.read_count(0x190060);
    CHECK(timed.handle(sink) && timed.identity_timeouts() == 1);
    const uint64_t polled = dev.regs.read_count(0x190060) - reads;
    CHECK(polled >= 10 && polled <= 12);   // 10 us a tick, 100 us allowed
    dev.set_identity_delay(0);
  }
  // A device that is gone: the master stays off.
  dev.regs.set_dead(true);
  CHECK(!irq.handle(sink) && irq.dead_reads() == 1);
  dev.regs.set_dead(false);
}

void test_threads() {
  FakeIntelXe2Device dev;
  setup(dev);
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Interrupts irq(mmio, time, 2004, kLnl, false, false);
  irq.post_install();
  Sink sink;
  std::vector<std::thread> threads;
  bool stop = false;
  threads.emplace_back([&] {
    for (int i = 0; i < 500; ++i) {
      dev.raise_gt(0, 0, 0, 0, kIrqUser);
      dev.raise_gt(1, 0, 1, 0, kIrqUser);
      std::this_thread::yield();
    }
    __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
  });
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&] {
      while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) (void)irq.handle(sink);
    });
  }
  for (std::thread& t : threads) t.join();
  while (dev.gt_pending(0) | dev.gt_pending(1)) (void)irq.handle(sink);
  CHECK(dev.irq_selector_errors() == 0 && irq.identity_timeouts() == 0 && irq.unknown_identities() == 0);
  CHECK(dev.irq_acknowledged() == sink.events.size() && !sink.events.empty());
}

}  // namespace

int main() {
  test_tables();
  test_reset_and_enable();
  test_handle();
  test_threads();
  if (g_failed) {
    printf("IntelXe2InterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2InterruptsTest: all passed\n");
  return 0;
}

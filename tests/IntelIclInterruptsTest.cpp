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

// The Gen11 interrupt tree (docs/Hardware/Intel/Gen11IceLake.md 14, 5.3): the exact reset and enable values of 14.2 on full and
// cut-down parts, the handler of 14.3 (not ours, GT banks through the selector/identity handshake, GU_MISC and PCU written back, the
// display bit left for the display unit, the master re-enabled last), the dispatch to the unit's engines (VCS2 is instance 2), class 4
// sources, polling, a device that answers all-ones, and several threads raising events while one services them.
//
// Model (readings of 5.3 and 14.3): GT_INTR_DW, INTR_IDENTITY, the GU_MISC and PCU IIRs are write-one-to-clear; a selector write makes
// the identity of that bit valid at once; the master register shows the pending sources (bits 0, 1, 16, 29, 30) and its enable bit as
// last written.
#include <stdio.h>
#include <atomic>
#include <map>
#include <thread>
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInterrupts.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;

namespace {

struct Tree {
  explicit Tree(uint16_t id, uint32_t vv = 0) : device(make(id)), gt(device.mem) {
    IclFuses f;
    f.vebox_vdbox_disable = vv;
    f.subslice_disable = device.platform() == IclPlatform::IceLake ? 0 : 0xF0;
    (void)decode_topology(device.platform(), f, &topology);
    auto& r = gt.regs();
    for (uint32_t bank = 0; bank < 2; ++bank) {
      r.define(0x190018 + 4 * bank).write_one_to_clear();
      r.define(0x190060 + 4 * bank).write_one_to_clear();
      r.define(0x190070 + 4 * bank).on_write([this, bank](uint64_t v) {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(static_cast<uint32_t>(v)));
        std::lock_guard<std::mutex> g(m);
        gt.regs().poke(0x190060 + 4 * bank, (1u << 31) | identities[bank * 32 + bit]);
      });
    }
    r.define(kGuMiscIir).write_one_to_clear();
    r.define(kPcuIir).write_one_to_clear();
    r.define(kMasterIrq).on_write([this](uint64_t v) { enable = (v & kMasterEnable) != 0; })
        .on_read([this](uint64_t) -> uint64_t { return master_value(); });
  }
  static IclDevice make(uint16_t id) {
    IclDevice d;
    (void)identify(0x8086, id, id >= 0x8A00 ? 7 : 1, &d);
    return d;
  }
  uint32_t master_value() {
    auto& r = gt.regs();
    uint32_t v = enable ? kMasterEnable : 0;
    if (r.peek(0x190018)) v |= kMasterDw0;
    if (r.peek(0x19001C)) v |= kMasterDw1;
    if (display) v |= kMasterDisplay;
    if (r.peek(kGuMiscIir)) v |= kMasterGuMisc;
    if (r.peek(kPcuIir)) v |= kMasterPcu;
    return v;
  }
  // An engine event: DW bit plus the identity the selector will show.
  void raise(uint32_t bank, uint32_t bit, uint32_t engine_class, uint32_t instance, uint32_t events) {
    std::lock_guard<std::mutex> g(m);
    identities[bank * 32 + bit] = (instance << 20) | (engine_class << 16) | events;
    gt.regs().poke(0x190018 + 4 * bank, gt.regs().peek(0x190018 + 4 * bank) | (1u << bit));
  }
  IclDevice device;
  drivertest::FakeIntelIclGt gt;
  IclTopology topology;
  std::mutex m;
  std::map<uint32_t, uint32_t> identities;
  std::atomic<bool> enable{false};
  std::atomic<bool> display{false};
};

}  // namespace

static void test_reset() {
  Tree t(0x8A52);
  auto& r = t.gt.regs();
  r.poke(kGuMiscIir, 0x08000000);
  IntelIclInterrupts irq(t.gt.rig.uncore, t.topology);
  CHECK(irq.reset() == MemStatus::Ok);
  // Step 1 before step 2; 2: every enable 0 and every mask all-ones.
  CHECK(r.wrote_in_order({{kMasterIrq, 0}, {0x190030, 0}, {0x190090, 0xFFFFFFFF}}));
  for (uint32_t e = 0x190030; e <= 0x190044; e += 4) CHECK(!r.writes_to(e).empty() && r.writes_to(e).back() == 0);
  for (uint32_t m : {0x190090u, 0x1900A0u, 0x1900A8u, 0x1900ACu, 0x1900D0u, 0x1900E8u, 0x1900ECu, 0x1900F0u, 0x1900F4u}) {
    CHECK(!r.writes_to(m).empty() && r.writes_to(m).back() == 0xFFFFFFFF);
  }
  // 3, 4.
  CHECK(r.writes_to(kPmIntrMsk).back() == 0xFFFFFFFF);
  CHECK(r.wrote_in_order({{kGuMiscImr, 0xFFFFFFFF}, {kGuMiscIer, 0}, {kGuMiscIir, 0xFFFFFFFF}, {kGuMiscIir, 0xFFFFFFFF}}));
  CHECK(r.wrote_in_order({{kPcuImr, 0xFFFFFFFF}, {kPcuIer, 0}, {kPcuIir, 0xFFFFFFFF}, {kPcuIir, 0xFFFFFFFF}}));
  CHECK(r.writes_to(kPcuIir).size() == 2 && r.writes_to(kGuMiscIir).size() == 2);
  CHECK(r.writes_to(kDisplayIntCtl).back() == 0);
  CHECK(r.peek(kGuMiscIir) == 0);
  CHECK(!t.enable);
  // A device that answers all-ones.
  Tree dead(0x8A52);
  dead.gt.regs().set_dead(true);
  IntelIclInterrupts d(dead.gt.rig.uncore, dead.topology);
  CHECK(d.reset() == MemStatus::Dead);
}

static void test_enable() {
  Tree t(0x8A52);
  auto& r = t.gt.regs();
  IntelIclInterrupts irq(t.gt.rig.uncore, t.topology);
  CHECK(irq.reset() == MemStatus::Ok);
  r.clear_log();
  CHECK(irq.enable(true) == MemStatus::Ok);
  const uint32_t irqs = 0x0909;
  CHECK(r.writes_to(0x190030).back() == (irqs << 16 | irqs));
  CHECK(r.writes_to(0x190034).back() == (irqs << 16 | irqs));
  CHECK(r.writes_to(0x190090).back() == ~(irqs << 16));
  CHECK(r.writes_to(0x1900A0).back() == ~(irqs << 16));
  // VCS0 in the upper half of 0x1900A8, VCS2 in the upper half of 0x1900AC, VECS0 in the upper half of 0x1900D0.
  CHECK((r.writes_to(0x1900A8).back() >> 16) == static_cast<uint16_t>(~irqs));
  CHECK((r.writes_to(0x1900AC).back() >> 16) == static_cast<uint16_t>(~irqs));
  CHECK((r.writes_to(0x1900D0).back() >> 16) == static_cast<uint16_t>(~irqs));
  // Frequency events off until RPS asks; the GuC's off.
  CHECK(r.writes_to(0x19003C).empty() || r.writes_to(0x19003C).back() == 0);
  CHECK(r.writes_to(0x1900EC).empty() || r.writes_to(0x1900EC).back() == 0xFFFFFFFF);
  CHECK(r.writes_to(0x190038).empty() || r.writes_to(0x190038).back() == 0);
  CHECK(r.writes_to(0x1900E8).empty() || r.writes_to(0x1900E8).back() == 0xFFFFFFFF);
  // GU_MISC bit 27 for the OpRegion; the master last.
  CHECK(r.writes_to(kGuMiscIer).back() == kGuMiscGse && r.writes_to(kGuMiscImr).back() == ~kGuMiscGse);
  CHECK(r.wrote_in_order({{kGuMiscIer, kGuMiscGse}, {0x190030, irqs << 16 | irqs}, {kMasterIrq, kMasterEnable}}));
  CHECK(r.writes().back().offset == kMasterIrq && t.enable);
  // Every engine's user interrupt stays unmasked in RING_IMR (bit 0 clear) together with context switch and error.
  for (uint32_t base : {0x2000u, 0x22000u, 0x1C0000u, 0x1D0000u, 0x1C8000u}) {
    CHECK(!r.writes_to(base + 0xA8).empty() && (r.writes_to(base + 0xA8).back() & 0x109u) == 0);
  }
  // Without the OpRegion GU_MISC stays as reset left it.
  Tree u(0x8A52);
  IntelIclInterrupts quiet(u.gt.rig.uncore, u.topology);
  CHECK(quiet.reset() == MemStatus::Ok && quiet.enable(false) == MemStatus::Ok);
  CHECK(u.gt.regs().writes_to(kGuMiscIer).back() == 0);
  // Elkhart Lake: VCS2 does not exist, its mask field stays all-ones.
  Tree e(0x4571);
  IntelIclInterrupts ehl(e.gt.rig.uncore, e.topology);
  CHECK(ehl.reset() == MemStatus::Ok && ehl.enable(false) == MemStatus::Ok);
  CHECK((e.gt.regs().writes_to(0x1900AC).back() >> 16) == 0xFFFF);
  CHECK(e.gt.regs().writes_to(0x1D0000 + 0xA8).empty());
}

static void test_handler() {
  Tree t(0x8A52);
  auto& r = t.gt.regs();
  IntelIclInterrupts irq(t.gt.rig.uncore, t.topology);
  CHECK(irq.reset() == MemStatus::Ok && irq.enable(false) == MemStatus::Ok);
  // Not ours: master written 0, read 0, written back.
  r.clear_log();
  CHECK(!irq.on_interrupt());
  CHECK(r.wrote_exactly({{kMasterIrq, 0}, {kMasterIrq, kMasterEnable}}));
  CHECK(t.enable);
  // RCS0 user interrupt and context switch (bank 0 bit 0), VCS2 user interrupt (bank 1 bit 2), the GuC (bank 0 bit 25), PM (bit 16).
  t.raise(0, 0, 0, 0, 0x0101);
  t.raise(1, 2, 1, 2, 0x0001);
  t.raise(0, 25, 4, 0, 0x8000);
  t.raise(0, 16, 4, 1, 0x0030);
  r.poke(kGuMiscIir, kGuMiscGse);
  r.poke(kPcuIir, 0x4);
  t.display = true;
  r.clear_log();
  CHECK(irq.on_interrupt());
  CHECK(!t.enable);   // left disabled for the thread half
  IclInterruptEvents ev;
  CHECK(irq.service(&ev) == MemStatus::Ok);
  CHECK(ev.engine[static_cast<uint32_t>(IclEngine::Rcs0)] == 0x0101);
  CHECK(ev.engine[static_cast<uint32_t>(IclEngine::Vcs2)] == 0x0001);
  CHECK(ev.engine[static_cast<uint32_t>(IclEngine::Vcs0)] == 0 && ev.engine[static_cast<uint32_t>(IclEngine::Bcs0)] == 0);
  CHECK(ev.guc == 0x8000 && ev.pm == 0x0030 && ev.lost == 0);
  CHECK(ev.gu_misc == kGuMiscGse && ev.pcu == 0x4 && ev.display);
  CHECK(r.peek(0x190018) == 0 && r.peek(0x19001C) == 0 && r.peek(kGuMiscIir) == 0 && r.peek(kPcuIir) == 0);
  // 14.3 order for bank 1: selector, identity acknowledged, DW written back.
  CHECK(r.wrote_in_order({{0x190074, 1u << 2}, {0x190064, (1u << 31) | (2u << 20) | (1u << 16) | 1u}, {0x19001C, 1u << 2}}));
  CHECK(!t.enable);
  irq.finish();
  CHECK(t.enable && r.writes().back().offset == kMasterIrq);
  // Polling: nothing pending gives an empty result; a pending event is serviced and finished.
  t.display = false;
  CHECK(irq.poll(&ev) == MemStatus::Ok && !ev.any());
  t.raise(0, 15, 3, 0, 0x0008);   // BCS0 error
  CHECK(irq.poll(&ev) == MemStatus::Ok && ev.engine[static_cast<uint32_t>(IclEngine::Bcs0)] == 0x0008 && t.enable);
  // An identity of an engine the part lacks (VCS1) is counted, not dispatched.
  t.raise(1, 1, 1, 1, 0x0001);
  CHECK(irq.poll(&ev) == MemStatus::Ok && ev.lost == 1 && !ev.any());
  // All-ones: not ours, Dead from the poll, master not touched again.
  r.set_dead(true);
  CHECK(!irq.on_interrupt());
  CHECK(irq.poll(&ev) == MemStatus::Dead);
}

static void test_engine_map() {
  IclEngine e;
  CHECK(engine_of(intel_mem::EngineClass::Video, 2, &e) && e == IclEngine::Vcs2);
  CHECK(engine_of(intel_mem::EngineClass::Video, 0, &e) && e == IclEngine::Vcs0);
  CHECK(!engine_of(intel_mem::EngineClass::Video, 1, &e));
  CHECK(engine_of(intel_mem::EngineClass::Copy, 0, &e) && e == IclEngine::Bcs0);
  CHECK(!engine_of(intel_mem::EngineClass::Render, 1, &e));
  CHECK(!engine_of(intel_mem::EngineClass::Other, 0, &e));
}

// Several threads raise events (as the hardware would) while one thread runs the fast routine and the service.
static void test_threads() {
  Tree t(0x8A52);
  IntelIclInterrupts irq(t.gt.rig.uncore, t.topology);
  CHECK(irq.reset() == MemStatus::Ok && irq.enable(false) == MemStatus::Ok);
  std::atomic<uint32_t> raised{0};
  std::atomic<bool> stop{false};
  std::thread producers[2];
  for (uint32_t k = 0; k < 2; ++k) {
    producers[k] = std::thread([&, k] {
      for (uint32_t i = 0; i < 200; ++i) {
        if (k == 0) t.raise(0, 0, 0, 0, 0x0001);
        else t.raise(0, 15, 3, 0, 0x0001);
        raised.fetch_add(1);
        std::this_thread::yield();
      }
    });
  }
  uint32_t serviced = 0;
  std::thread consumer([&] {
    while (!stop.load() || t.gt.regs().peek(0x190018) != 0) {
      if (irq.on_interrupt()) {
        IclInterruptEvents ev;
        if (irq.service(&ev) == MemStatus::Ok) serviced += ev.engine[0] != 0 || ev.engine[1] != 0;
        irq.finish();
      }
      std::this_thread::yield();
    }
  });
  for (auto& p : producers) p.join();
  stop = true;
  consumer.join();
  CHECK(raised.load() == 400 && serviced > 0);
  CHECK(t.gt.regs().peek(0x190018) == 0 && t.enable);
}

int main() {
  test_reset();
  test_enable();
  test_handler();
  test_engine_map();
  test_threads();
  if (g_failed) {
    printf("IntelIclInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclInterruptsTest: all passed\n");
  return 0;
}

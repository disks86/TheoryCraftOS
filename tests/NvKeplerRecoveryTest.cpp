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

// Recovery of docs/Hardware/Nvidia/NVE0Kepler.md 15.7 and 14.3 against the register and VRAM models: the channel error recovery in
// 15.7's order (runlist blocked, channel disabled, preempt, PBDMAs idle, the engines holding the channel reset through PMC_ENABLE, the
// runlist without it, the fault cleared, the runlist allowed, the update waited for), a TSG taken whole, an idle engine left alone,
// the preempt and PBDMA timeouts that do not stop it, a dead device; the context-switch timeout's MMU-fault trigger and its end; the
// BAR rebind of 14.3 step 2; and the device doing all of it from a fatal PBDMA interrupt, an MMU fault and a context-switch timeout,
// with PGRAPH initialised again and FECS restarted after its reset.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerBoard.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kGr = 1u << static_cast<uint32_t>(NvKeplerEngineKind::Gr);
constexpr uint32_t kBusy = 0x80000000u, kFaulted = 0x40000000u, kCtxsw = 0x8000u, kLoad = 0x2000u, kPrevTsg = 0x1000u;

struct Rig {
  explicit Rig(uint16_t chipset)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, 64 * kMiB),
        instmem(arena, chip, bar0, time, vram), vm(arena, instmem, nullptr), fifo(arena, instmem) {
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    bar0.poke(0x002390, 0x1);   // PBDMA 0 serves runlist 0
    bar0.poke(0x002394, 0x2);   // PBDMA 1 serves runlist 1
    bar0.poke(0x000200, 0xffffffffu);
    vram.bar2_bytes = 12 * kMiB;
    NvKeplerInstmemConfig c;
    c.heap_address = 32 * kMiB;
    c.heap_bytes = 12 * kMiB;
    c.bar1_bytes = 64 * kMiB;
    c.bar2_bytes = 16 * kMiB;
    started = instmem.start(c) == NvKeplerStatus::Ok && vm.initialize() == NvKeplerStatus::Ok && fifo.start() == NvKeplerStatus::Ok;
  }
  std::vector<uint32_t> list(uint32_t runlist) {
    std::vector<uint32_t> words;
    const uint64_t at = fifo.runlist_address(runlist);
    for (uint32_t i = 0; i < fifo.runlist_count(runlist); ++i) words.push_back(vram.read32(at + 8 * i));
    return words;
  }
  // Index of the first write to `offset` at or after `from` whose value satisfies `want`, or the write count.
  template <class Want>
  uint64_t first(uint64_t offset, uint64_t from, Want want) const {
    const auto all = bar0.writes();
    for (uint64_t i = from; i < all.size(); ++i)
      if (all[i].offset == offset && want(all[i].value)) return i;
    return all.size();
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  NvKeplerInstmem instmem;
  NvKeplerVm vm;
  NvKeplerFifoManager fifo;
  bool started = false;
};

NvKeplerChannelConfig on(uint32_t runlist, uint32_t tsg = kNvKeplerNoTsg) {
  NvKeplerChannelConfig c;
  c.runlist = runlist;
  c.tsg = tsg;
  c.gpfifo_entries = 64;
  c.push_bytes = 0x1000;
  return c;
}

void channel_recovery() {
  Rig r(0xe4);
  CHECK(r.started);
  NvKeplerChannel a(r.fifo, r.vm), b(r.fifo, r.vm), c(r.fifo, r.vm);
  CHECK(a.create(on(0)) == NvKeplerStatus::Ok && b.create(on(0)) == NvKeplerStatus::Ok && c.create(on(1)) == NvKeplerStatus::Ok);
  CHECK(r.fifo.channel_by_instance(a.instance().address).value_or(~0u) == a.id());
  CHECK(!r.fifo.channel_by_instance(0).has_value() && !r.fifo.channel_by_instance(0x12345000).has_value());
  // PGRAPH (engine 0) busy on A; CE0 (engine 1, runlist 1) idle with C as its last channel.
  r.bar0.poke(0x002640, kBusy | a.id());
  r.bar0.poke(0x002648, c.id());
  r.bar0.clear_log();
  NvKeplerRecovery out;
  CHECK(r.fifo.recover_channel(a.id(), true, &out) == NvKeplerStatus::Ok);
  CHECK(out.runlist == 0 && out.owner == a.id() && !out.tsg && out.channels == 1 && out.reset_engines == kGr);
  CHECK(!out.preempt_timeout && !out.pbdma_timeout);
  // 15.7's order.
  const uint64_t block = r.first(0x002630, 0, [](uint64_t v) { return (v & 1) != 0; });
  const uint64_t disable = r.first(0x800004 + a.id() * 8, block, [](uint64_t v) { return (v & 0x800) != 0; });
  const uint64_t preempt = r.first(0x002634, disable, [&](uint64_t v) { return v == a.id(); });
  const uint64_t reset_off = r.first(0x000200, preempt, [](uint64_t v) { return (v & 0x1000) == 0; });
  const uint64_t reset_on = r.first(0x000200, reset_off, [](uint64_t v) { return (v & 0x1000) != 0; });
  const uint64_t submit = r.first(0x002274, reset_on, [](uint64_t v) { return v == 1; });   // runlist 0, one entry (B)
  const uint64_t clear = r.first(0x00262c, submit, [](uint64_t v) { return v == 1; });
  const uint64_t allow = r.first(0x002630, clear, [](uint64_t v) { return (v & 1) == 0; });
  const uint64_t end = r.bar0.writes().size();
  CHECK(block < disable && disable < preempt && preempt < reset_off && reset_off < reset_on && reset_on < submit && submit < clear &&
        clear < allow && allow < end);
  CHECK(r.list(0) == std::vector<uint32_t>{b.id()});
  CHECK(r.bar0.writes_to(0x000200).size() == 2);   // only PGRAPH reset (CE0 idle, and on another runlist)
  // The recovered channel: off the runlist for good, refused for submission, still destroyable; others untouched.
  CHECK(r.fifo.faulted(a.id()) && !r.fifo.faulted(b.id()));
  const uint32_t nop[] = {0x20010000u, 0};
  CHECK(a.submit(ArrayView<const uint32_t>(nop, 2)) == NvKeplerStatus::BadState);
  CHECK(b.submit(ArrayView<const uint32_t>(nop, 2)) == NvKeplerStatus::Ok);
  CHECK(r.fifo.recover_channel(a.id(), true, &out) == NvKeplerStatus::BadState);
  CHECK(a.destroy() == NvKeplerStatus::Ok && r.list(0) == std::vector<uint32_t>{b.id()});
  CHECK(r.fifo.recover_channel(a.id(), true, &out) == NvKeplerStatus::BadArgument);
  // A new channel may take the id again and is a normal channel.
  NvKeplerChannel d(r.fifo, r.vm);
  CHECK(d.create(on(0)) == NvKeplerStatus::Ok && !r.fifo.faulted(d.id()));

  // An idle engine whose PREV_ID names the channel holds nothing: no reset. A faulted engine does.
  r.bar0.poke(0x002640, b.id());
  r.bar0.clear_log();
  CHECK(r.fifo.recover_channel(b.id(), true, &out) == NvKeplerStatus::Ok && out.reset_engines == 0);
  CHECK(r.bar0.writes_to(0x000200).empty());
  r.bar0.poke(0x002648, kFaulted | c.id());
  CHECK(r.fifo.recover_channel(c.id(), true, &out) == NvKeplerStatus::Ok && out.runlist == 1);
  CHECK(out.reset_engines == (1u << static_cast<uint32_t>(NvKeplerEngineKind::Ce0)));
  CHECK(r.fifo.runlist_count(1) == 0);
  CHECK(b.destroy() == NvKeplerStatus::Ok && c.destroy() == NvKeplerStatus::Ok && d.destroy() == NvKeplerStatus::Ok);
  CHECK(r.bar0.violations().empty());
}

void tsg_recovery() {
  Rig r(0xf0);
  CHECK(r.started);
  uint32_t tsg = 0;
  CHECK(r.fifo.tsg_create(0, mf::NvMemFifoTimeslice{}, &tsg) == NvKeplerStatus::Ok);
  NvKeplerChannel m1(r.fifo, r.vm), m2(r.fifo, r.vm), plain(r.fifo, r.vm);
  CHECK(m1.create(on(0, tsg)) == NvKeplerStatus::Ok && m2.create(on(0, tsg)) == NvKeplerStatus::Ok && plain.create(on(0)) == NvKeplerStatus::Ok);
  CHECK(r.list(0).size() == 4);
  r.bar0.poke(0x002640, kBusy | kPrevTsg | tsg);
  r.bar0.clear_log();
  NvKeplerRecovery out;
  CHECK(r.fifo.recover_channel(m2.id(), true, &out) == NvKeplerStatus::Ok);
  CHECK(out.tsg && out.owner == tsg && out.channels == 2 && out.reset_engines == kGr);
  CHECK(r.bar0.writes_to(0x002634).back() == (0x01000000u | tsg));
  CHECK(!r.bar0.writes_to(0x800004 + m1.id() * 8).empty() && !r.bar0.writes_to(0x800004 + m2.id() * 8).empty());
  CHECK(r.bar0.writes_to(0x800004 + plain.id() * 8).empty());
  CHECK(r.list(0) == std::vector<uint32_t>{plain.id()});
  CHECK(r.fifo.faulted(m1.id()) && r.fifo.faulted(m2.id()) && !r.fifo.faulted(plain.id()));
  CHECK(m1.destroy() == NvKeplerStatus::Ok && m2.destroy() == NvKeplerStatus::Ok && plain.destroy() == NvKeplerStatus::Ok);
  CHECK(r.fifo.tsg_destroy(tsg) == NvKeplerStatus::Ok);
}

void timeouts_and_loss() {
  {
    // The preempt never finishes and PBDMA 0 stays busy: the recovery goes on (the engine reset ends both), each wait noted.
    Rig r(0xe4);
    NvKeplerChannel a(r.fifo, r.vm);
    CHECK(r.started && a.create(on(0)) == NvKeplerStatus::Ok);
    r.bar0.define(0x002634).on_write([&](uint64_t v) { r.bar0.poke(0x002634, v | 0x00100000); });
    r.bar0.poke(0x003080, 0x0000e000);
    r.bar0.poke(0x003084, 0x0000e000);   // PBDMA 1 serves runlist 1 only: not waited for
    r.bar0.poke(0x002640, kBusy | a.id());
    const uint64_t before = r.time.now_us();
    NvKeplerRecovery out;
    CHECK(r.fifo.recover_channel(a.id(), true, &out) == NvKeplerStatus::Ok);
    CHECK(out.preempt_timeout && out.pbdma_timeout && out.reset_engines == kGr && r.list(0).empty());
    CHECK(r.time.now_us() - before >= 12'000'000 && r.time.now_us() - before < 13'000'000);   // 10 s preempt + 2 s PBDMA
    r.bar0.poke(0x002634, 0);
    r.bar0.define(0x002634).on_write([](uint64_t) {});
    CHECK(a.destroy() == NvKeplerStatus::Ok);
  }
  {
    Rig r(0xe4);
    NvKeplerChannel a(r.fifo, r.vm);
    CHECK(r.started && a.create(on(0)) == NvKeplerStatus::Ok);
    NvKeplerRecovery out;
    CHECK(r.fifo.recover_channel(a.id(), true, nullptr) == NvKeplerStatus::BadArgument);
    CHECK(r.fifo.recover_channel(4095, true, &out) == NvKeplerStatus::BadArgument);
    r.bar0.set_dead(true);
    CHECK(r.fifo.recover_channel(a.id(), true, &out) == NvKeplerStatus::DeviceLost);
    r.bar0.set_dead(false);
  }
}

void ctxsw_timeout() {
  Rig r(0xe4);
  NvKeplerChannel a(r.fifo, r.vm);
  CHECK(r.started && a.create(on(0)) == NvKeplerStatus::Ok);
  r.bar0.poke(0x002140, 0x7fffffffu);
  // PGRAPH is stuck loading A's context (BUSY, CTXSW, LOAD: NEXT owns it); the copy engines are idle.
  r.bar0.poke(0x002640, kBusy | kCtxsw | kLoad | (a.id() << 16));
  r.bar0.clear_log();
  NvKeplerCtxswRecovery out;
  CHECK(r.fifo.recover_ctxsw_timeout(&out) == NvKeplerStatus::Ok);
  CHECK(out.triggered == kGr && out.runlists == 1);
  CHECK(r.bar0.peek(0x002a30) == 0x100);                 // 0x100 | fault id 0x00
  CHECK((r.bar0.peek(0x002140) & 0x100) == 0);            // SCHED_ERROR masked
  CHECK(r.bar0.writes_to(0x002100) == std::vector<uint64_t>{0x100});
  CHECK(r.bar0.writes_to(0x002630) == (std::vector<uint64_t>{1, 0}));
  const uint64_t block = r.first(0x002630, 0, [](uint64_t v) { return v == 1; });
  const uint64_t trigger = r.first(0x002a30, block, [](uint64_t v) { return v == 0x100; });
  const uint64_t allow = r.first(0x002630, trigger, [](uint64_t v) { return v == 0; });
  CHECK(block < trigger && trigger < allow && allow < r.bar0.writes().size());
  // Step 4: the fault arrives for fault unit 0x00: the trigger is recognised, cleared, SCHED_ERROR enabled again; the owner is A.
  CHECK(!r.fifo.fault_triggered(0x15));
  CHECK(r.fifo.owner_of_fault_unit(0x00, true).value_or(~0u) == a.id());
  CHECK(r.fifo.fault_triggered(0x00));
  CHECK(r.bar0.peek(0x002a30) == 0 && (r.bar0.peek(0x002140) & 0x100) != 0);
  CHECK(!r.fifo.fault_triggered(0x00));
  CHECK(!r.fifo.owner_of_fault_unit(0x7f, true).has_value());
  // Nothing switching: nothing triggered.
  r.bar0.poke(0x002640, kBusy | a.id());
  r.bar0.clear_log();
  CHECK(r.fifo.recover_ctxsw_timeout(&out) == NvKeplerStatus::Ok && out.triggered == 0 && r.bar0.writes().empty());
  CHECK(a.destroy() == NvKeplerStatus::Ok);
}

void bar_rebind() {
  Rig r(0xe4);
  CHECK(r.started);
  const uint64_t bar1 = r.bar0.peek(0x001704), bar2 = r.bar0.peek(0x001714);
  r.bar0.clear_log();
  CHECK(r.instmem.rebind(1) == NvKeplerStatus::Ok);
  CHECK(r.bar0.writes_to(0x001704) == std::vector<uint64_t>{bar1} && r.bar0.writes_to(0x070000).size() >= 2);
  const uint64_t bound = r.first(0x001704, 0, [](uint64_t) { return true; });
  const uint64_t flush1 = r.first(0x070000, bound, [](uint64_t v) { return v == 1; });
  CHECK(r.first(0x070000, flush1 + 1, [](uint64_t v) { return v == 1; }) < r.bar0.writes().size());
  r.bar0.clear_log();
  CHECK(r.instmem.rebind(2) == NvKeplerStatus::Ok && r.bar0.writes_to(0x001714) == std::vector<uint64_t>{bar2});
  CHECK(r.instmem.rebind(0) == NvKeplerStatus::BadArgument && r.instmem.rebind(3) == NvKeplerStatus::BadArgument);
  r.fifo.stop();
  r.instmem.stop();
  CHECK(r.instmem.rebind(1) == NvKeplerStatus::BadState);
}

// The device end to end: a fatal PBDMA error on a PGRAPH channel, a BAR1 fault, then a context-switch timeout ending in the triggered
// MMU fault.
void device_recovery() {
  nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
  NvKeplerDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.windows = &b.vram;
  c.firmware = &b.firmware;
  c.bar1_bytes = nvktest::kBoardBar1Bytes;
  c.bar2_bytes = nvktest::kBoardBar2Bytes;
  c.pci_device = 0x1180;
  NvKeplerDevice dev(c);
  CHECK(dev.start() == NvKeplerStatus::Ok && dev.graphics_contexts());
  if (!dev.fifo() || !dev.instmem()) return;
  NvKeplerVm vm(b.arena, *dev.instmem(), nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerChannel a(*dev.fifo(), vm), d(*dev.fifo(), vm);
  CHECK(a.create(on(0)) == NvKeplerStatus::Ok && d.create(on(0)) == NvKeplerStatus::Ok);
  const uint32_t starts = b.fecs.starts;
  // A PGRAPH reset (PMC_ENABLE bit 12 cleared) empties its ENGINE_STATUS, as the hardware's would.
  b.bar0.define(0x000200).on_write([&b](uint64_t v) {
    if ((v & 0x1000) == 0) b.bar0.poke(0x002640, 0);
  });

  // PBDMA 0 raises a fatal INTR_0 bit (0x2000, 13 GPFIFO) for A while PGRAPH runs A.
  b.bar0.poke(0x000100, 0x00000100);                // PMC: PFIFO
  b.bar0.poke(0x002100, 0x20000000);                // PFIFO: PBDMA_INTR
  b.bar0.poke(0x0025a0, 0x1);
  b.bar0.poke(0x040108, 0x00002000);
  b.bar0.poke(0x040120, a.id());
  b.bar0.poke(0x002640, kBusy | a.id());
  b.bar0.clear_log();
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  b.bar0.poke(0x000100, 0);
  b.bar0.poke(0x002100, 0);
  b.bar0.poke(0x0025a0, 0);
  b.bar0.poke(0x040108, 0);
  NvKeplerDeviceCounters k = dev.counters();
  CHECK(k.fatal_pbdma_errors == 1 && k.recoveries == 1 && k.engine_resets == 1 && k.gr_restarts == 1 && k.recovery_failures == 0);
  CHECK(dev.fifo()->faulted(a.id()) && !dev.fifo()->faulted(d.id()) && dev.fifo()->runlist_count(0) == 1);
  CHECK(b.fecs.starts == starts + 1 && dev.graphics_contexts() && std::string(dev.status()) == "running");
  CHECK(!b.bar0.writes_to(0x400500).empty());       // PGRAPH init ran again (7.5 step 1 writes 0x400500)

  // An MMU fault of unit 0x04 (BAR1) without a channel: BAR1 rebound, nothing recovered.
  const uint64_t bar1 = b.bar0.peek(0x001704);
  b.bar0.poke(0x000100, 0x00000100);
  b.bar0.poke(0x002100, 0x10000000);
  b.bar0.poke(0x00259c, 1u << 4);
  b.bar0.poke(0x002800 + 4 * 16, 0);
  b.bar0.clear_log();
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  b.bar0.poke(0x000100, 0);
  b.bar0.poke(0x002100, 0);
  b.bar0.poke(0x00259c, 0);
  k = dev.counters();
  CHECK(k.bar_rebinds == 1 && k.bar_rebind_failures == 0 && k.recoveries == 1);
  CHECK(b.bar0.writes_to(0x001704) == std::vector<uint64_t>{bar1});

  // A context-switch timeout with PGRAPH switching to D: the fault is triggered on PGRAPH, and when it arrives D is recovered.
  b.bar0.poke(0x000100, 0x00000100);
  b.bar0.poke(0x002100, 0x00000100);
  b.bar0.poke(0x00254c, 0x0a);
  b.bar0.poke(0x002640, kBusy | kCtxsw | kLoad | (d.id() << 16));
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  b.bar0.poke(0x000100, 0);
  b.bar0.poke(0x002100, 0);
  k = dev.counters();
  CHECK(k.ctxsw_timeouts == 1 && k.ctxsw_recoveries == 1 && b.bar0.peek(0x002a30) == 0x100);
  b.bar0.poke(0x000100, 0x00000100);
  b.bar0.poke(0x002100, 0x10000000);
  b.bar0.poke(0x00259c, 1u << 0);                   // fault unit 0x00: PGRAPH
  b.bar0.poke(0x002800, 0);
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  b.bar0.poke(0x000100, 0);
  b.bar0.poke(0x002100, 0);
  b.bar0.poke(0x00259c, 0);
  k = dev.counters();
  CHECK(k.triggered_faults == 1 && k.recoveries == 2 && k.gr_restarts == 2 && dev.fifo()->faulted(d.id()));
  CHECK(b.bar0.peek(0x002a30) == 0 && dev.fifo()->runlist_count(0) == 0);

  CHECK(a.destroy() == NvKeplerStatus::Ok && d.destroy() == NvKeplerStatus::Ok);
  vm.shutdown();
  dev.stop();
  CHECK(b.untouched());
  CHECK(b.fecs.violations.empty());
}

// NvKeplerDevice::retire_channel: a channel whose preempt hangs while PGRAPH is stuck on it is recovered (PGRAPH reset, which ends the
// hang, and started again) and then destroyed; one whose preempt never finishes stays, with Timeout.
void device_retire() {
  nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
  NvKeplerDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.windows = &b.vram;
  c.firmware = &b.firmware;
  c.bar1_bytes = nvktest::kBoardBar1Bytes;
  c.bar2_bytes = nvktest::kBoardBar2Bytes;
  c.pci_device = 0x1180;
  NvKeplerDevice dev(c);
  CHECK(dev.start() == NvKeplerStatus::Ok && dev.graphics_contexts());
  if (!dev.fifo() || !dev.instmem()) return;
  NvKeplerVm vm(b.arena, *dev.instmem(), nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerChannel e(*dev.fifo(), vm), f(*dev.fifo(), vm), g(*dev.fifo(), vm);
  CHECK(e.create(on(0)) == NvKeplerStatus::Ok && f.create(on(0)) == NvKeplerStatus::Ok && g.create(on(0)) == NvKeplerStatus::Ok);
  const uint32_t starts = b.fecs.starts;
  // PGRAPH hangs on E: a preempt stays pending until PGRAPH is reset (PMC_ENABLE bit 12 cleared), which also empties ENGINE_STATUS.
  bool hung = true, stuck_for_good = false;
  b.bar0.define(0x002634).on_write([&](uint64_t v) { b.bar0.poke(0x002634, (hung || stuck_for_good) ? (v | 0x00100000) : v); });
  b.bar0.define(0x000200).on_write([&](uint64_t v) {
    if ((v & 0x1000) == 0) {
      hung = false;
      b.bar0.poke(0x002640, 0);
    }
  });
  b.bar0.poke(0x002640, kBusy | e.id());
  NvKeplerDeviceCounters before = dev.counters();
  CHECK(dev.retire_channel(e) == NvKeplerStatus::Ok);
  NvKeplerDeviceCounters k = dev.counters();
  CHECK(!e.live() && !hung && k.recoveries == before.recoveries + 1 && k.engine_resets == before.engine_resets + 1);
  CHECK(k.gr_restarts == before.gr_restarts + 1 && b.fecs.starts == starts + 1 && dev.graphics_contexts());
  CHECK(dev.fifo()->runlist_count(0) == 2 && !dev.fifo()->faulted(f.id()));
  // A channel that destroys normally is not recovered.
  before = dev.counters();
  CHECK(dev.retire_channel(f) == NvKeplerStatus::Ok && !f.live() && dev.counters().recoveries == before.recoveries);
  CHECK(dev.retire_channel(f) == NvKeplerStatus::Ok);   // already gone
  // A preempt that never finishes, whatever is reset: recovered, still not gone, Timeout; its memory stays with it.
  stuck_for_good = true;
  b.bar0.poke(0x002640, kBusy | g.id());
  before = dev.counters();
  CHECK(dev.retire_channel(g) == NvKeplerStatus::Timeout);
  CHECK(g.live() && dev.fifo()->faulted(g.id()) && dev.counters().recoveries == before.recoveries + 1);
  stuck_for_good = false;
  b.bar0.poke(0x002634, 0);
  CHECK(g.destroy() == NvKeplerStatus::Ok);
  b.bar0.define(0x002634).on_write([](uint64_t) {});
  b.bar0.define(0x000200).on_write([](uint64_t) {});
  vm.shutdown();
  dev.stop();
  CHECK(b.untouched());
  CHECK(b.fecs.violations.empty());
}

}  // namespace

int main() {
  channel_recovery();
  tsg_recovery();
  timeouts_and_loss();
  ctxsw_timeout();
  bar_rebind();
  device_recovery();
  device_retire();
  return nvktest::report("NvKeplerRecoveryTest");
}

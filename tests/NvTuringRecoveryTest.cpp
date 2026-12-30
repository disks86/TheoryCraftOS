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

// NvTuringRecovery (docs/Hardware/Nvidia/TuringAndLater.md 9.7, 10.9, 14.3) on the TU104 FIFO model of FakeNvTuringFifo.hpp: the channel
// table and its refusals, an MMU fault found by its instance block and recovering the whole TSG, faults that are not channel faults or
// match nothing, a fault that raced with the removal of its channel, the runlist receiver's CTXSW timeout, fatal PBDMA, BAD_TSG and
// record-less batches, the Turing FIFO receiver (14.2) and its channel lookup, the FIFO interrupt end to end (CTXNOTVALID to the killed
// TSG), and threads raising faults while the table changes.
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringFifo.hpp"
#include "FakeNvTuringPfifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRecovery.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using S = NvTuringFifoStatus;

namespace {

struct Gpu {
  Gpu() : bar0("bar0", 0x1000000, &log), space(arena, tables) {
    tu104_fifo(bar0);
    tu = nv_turing_find_chip(0x164);
    CHECK(nv_turing_space_init(*tu, space, 0, uint64_t{1} << 40) == NvTuringMemStatus::Ok);
    CHECK(fifo.init(*tu, bar0) == S::Ok);
    mf::NvMemFifoRunlist::Buffer a{ByteView(rl.a.data(), rl.a.size()), FakeRunlistMemory::kA, mf::NvMemFifoAperture::Vram};
    mf::NvMemFifoRunlist::Buffer b{ByteView(rl.b.data(), rl.b.size()), FakeRunlistMemory::kB, mf::NvMemFifoAperture::Vram};
    CHECK(runlist.init(fifo, fifo.runlists()[0], a, b, ArrayView<NvTuringRunlistMember>(members, 8),
                       ArrayView<mf::NvMemFifoRunlistItem>(scratch, 16)) == S::Ok);
    bar0.define(0x002638).self_clearing(0xffffffffu);   // runlist preempts finish at once
  }
  NvTuringChannelConfig config(FakeChannelMemory& m, uint32_t id, uint32_t tsg) {
    NvTuringChannelConfig c;
    c.id = id;
    c.tsg = tsg;
    c.privileged = true;
    c.instance = ByteView(m.instance.data(), m.instance.size());
    c.instance_address = m.instance_address();
    c.userd = &m.userd;
    c.userd_address = m.userd_address();
    c.gpfifo = ArrayView<uint32_t>(m.gpfifo.data(), m.gpfifo.size());
    c.gpfifo_va = m.gpfifo_va();
    c.gpfifo_entries = m.entries;
    c.space = &space;
    c.fence = &m.fence;
    c.fence_va = m.fence_va();
    return c;
  }
  // GR (engine 0) shows `tsg` as its current context.
  void gr_holds(uint32_t tsg) { bar0.define(0x002640).reset_value((1u << 12) | tsg); }
  EventLog log;
  RegisterModel bar0;
  FakeDriverTime time;
  DmaArena arena;
  FifoTables tables;
  mf::NvMemFifoAddressSpace space;
  const NvTuringChip* tu = nullptr;
  NvTuringFifo fifo;
  FakeRunlistMemory rl;
  NvTuringRunlistMember members[8];
  mf::NvMemFifoRunlistItem scratch[16];
  NvTuringRunlist runlist;
};

struct Events final : INvTuringRecoveryEvents {
  struct Killed {
    uint32_t channel;
    uint32_t causes;
  };
  void channel_killed(NvTuringChannel& channel, uint32_t causes) override { killed.push_back({channel.id(), causes}); }
  void runlist_recovered(const NvTuringRunlistInfo& runlist, uint32_t engines, S result) override {
    recovered.push_back(runlist.id);
    engines_reset |= engines;
    last = result;
  }
  uint32_t causes_of(uint32_t channel) const {
    for (const Killed& k : killed) {
      if (k.channel == channel) return k.causes;
    }
    return 0;
  }
  std::vector<Killed> killed;
  std::vector<uint32_t> recovered;
  uint32_t engines_reset = 0;
  S last = S::Ok;
};

NvTuringFault mmu_fault(uint64_t instance, uint8_t aperture = 0, NvTuringFaultAction action = NvTuringFaultAction::RecoverChannel) {
  NvTuringFault f;
  f.entry.instance = instance;
  f.entry.instance_aperture = aperture;
  f.action = action;
  f.engine.source = NvTuringFaultSource::Graphics;
  return f;
}

// Three channels: 1 and 3 in TSG 3, 2 in TSG 4, in a recovery object with four slots.
struct Setup {
  Setup() : m0(&g.log, 0), m1(&g.log, 1), m2(&g.log, 2) {
    CHECK(a.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m0, 1, 3)) == S::Ok);
    CHECK(b.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m1, 2, 4)) == S::Ok);
    CHECK(c.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m2, 3, 3)) == S::Ok);
    NvTuringRunlist* lists[] = {&g.runlist};
    CHECK(rec.init(ArrayView<NvTuringRunlist* const>(lists, 1), ArrayView<NvTuringChannelSlot>(slots, 4), g.bar0, g.time, events) == S::Ok);
    kernel::ScopedMutex hold(rec.channel_lock());
    CHECK(rec.add(a) == S::Ok && rec.add(b) == S::Ok && rec.add(c) == S::Ok);
  }
  Gpu g;
  FakeChannelMemory m0, m1, m2;
  NvTuringChannel a, b, c;
  NvTuringChannelSlot slots[4];
  Events events;
  NvTuringRecovery rec;
};

void table() {
  Setup s;
  kernel::ScopedMutex hold(s.rec.channel_lock());
  CHECK(s.rec.size() == 3);
  CHECK(s.rec.find_instance(s.m1.instance_address(), 0) == &s.b);
  CHECK(s.rec.find_instance(s.m1.instance_address(), 2) == nullptr);        // the same address in coherent system memory
  CHECK(s.rec.find_instance(s.m1.instance_address() + 0x10, 0) == nullptr);  // not an instance block address
  CHECK(s.rec.find_instance(0x7000000, 0) == nullptr);
  CHECK(s.rec.find_channel(0, 3) == &s.c && s.rec.find_channel(0, 9) == nullptr && s.rec.find_channel(1, 3) == nullptr);
  // A channel twice, a channel that is not live, and a full table.
  CHECK(s.rec.add(s.a) == S::BadArgument);
  NvTuringChannel idle;
  CHECK(s.rec.add(idle) == S::BadArgument);
  FakeChannelMemory m3(&s.g.log, 3), m4(&s.g.log, 4);
  NvTuringChannel d, e;
  CHECK(d.create(s.g.fifo, s.g.runlist, s.g.bar0, s.g.time, s.g.config(m3, 4, 5)) == S::Ok);
  CHECK(e.create(s.g.fifo, s.g.runlist, s.g.bar0, s.g.time, s.g.config(m4, 5, 6)) == S::Ok);
  CHECK(s.rec.add(d) == S::Ok && s.rec.add(e) == S::NoRoom && s.rec.size() == 4);
  CHECK(s.rec.remove(d) && !s.rec.remove(d) && s.rec.size() == 3);
  CHECK(s.rec.add(e) == S::Ok && s.rec.find_instance(m4.instance_address(), 0) == &e);
  CHECK(s.rec.remove(e));
  CHECK(d.destroy(s.g.bar0, s.g.time) == S::Ok && e.destroy(s.g.bar0, s.g.time) == S::Ok);

  // init refusals: no slots, no runlists, too many, a runlist that is not ready.
  NvTuringRecovery r;
  Events ev;
  NvTuringChannelSlot slots[2];
  NvTuringRunlist* one[] = {&s.g.runlist};
  NvTuringRunlist not_ready;
  NvTuringRunlist* bad[] = {&not_ready};
  NvTuringRunlist* many[kNvTuringMaxRunlists + 1] = {};
  CHECK(r.init(ArrayView<NvTuringRunlist* const>(one, 1), ArrayView<NvTuringChannelSlot>(), s.g.bar0, s.g.time, ev) == S::BadArgument);
  CHECK(r.init(ArrayView<NvTuringRunlist* const>(), ArrayView<NvTuringChannelSlot>(slots, 2), s.g.bar0, s.g.time, ev) == S::BadArgument);
  CHECK(r.init(ArrayView<NvTuringRunlist* const>(many, kNvTuringMaxRunlists + 1), ArrayView<NvTuringChannelSlot>(slots, 2), s.g.bar0,
               s.g.time, ev) == S::BadArgument);
  CHECK(r.init(ArrayView<NvTuringRunlist* const>(bad, 1), ArrayView<NvTuringChannelSlot>(slots, 2), s.g.bar0, s.g.time, ev) == S::BadArgument);
  // Before init nothing is accepted and nothing runs.
  CHECK(r.add(s.a) == S::BadArgument && r.run_pending() == S::BadArgument);
  // A channel of a runlist the table does not have (null entry).
  NvTuringRunlist* none[] = {nullptr};
  CHECK(r.init(ArrayView<NvTuringRunlist* const>(none, 1), ArrayView<NvTuringChannelSlot>(slots, 2), s.g.bar0, s.g.time, ev) == S::Ok);
  CHECK(r.add(s.a) == S::BadArgument && r.size() == 0);
}

void mmu_fault_recovers_tsg() {
  Setup s;
  s.g.gr_holds(3);
  // Faults that are not channel faults, and one of an unknown context, change nothing.
  s.rec.fault(mmu_fault(s.m0.instance_address(), 0, NvTuringFaultAction::RebindBar1));
  s.rec.fault(mmu_fault(s.m0.instance_address(), 0, NvTuringFaultAction::ReadIfb));
  CHECK(!s.rec.has_pending());
  s.rec.fault(mmu_fault(0x7000000));
  s.rec.fault(mmu_fault(s.m0.instance_address(), 3));   // the right address in the wrong aperture
  CHECK(!s.rec.has_pending() && s.rec.counts().faults == 2 && s.rec.counts().unmatched == 2);
  CHECK(s.rec.run_pending() == S::Ok && s.events.killed.empty() && s.events.recovered.empty());
  // Channel 1's instance block faults, the low bits of the entry's word 0 set: TSG 3 (channels 1 and 3) is recovered, TSG 4 stays.
  s.rec.fault(mmu_fault(s.m0.instance_address() | 0x300));
  CHECK(s.rec.has_pending() && !s.a.killed());   // nothing happens in interrupt context
  CHECK(s.rec.run_pending() == S::Ok && !s.rec.has_pending());
  CHECK(s.a.killed() && !s.b.killed() && s.c.killed());
  CHECK(s.events.killed.size() == 2 && s.events.causes_of(1) == kNvTuringKillMmuFault && s.events.causes_of(3) == kNvTuringKillTsg);
  CHECK(s.events.recovered.size() == 1 && s.events.engines_reset == 0x1 && s.events.last == S::Ok);
  CHECK(!s.g.runlist.contains(1) && s.g.runlist.contains(2) && !s.g.runlist.contains(3));
  CHECK(s.g.bar0.writes_to(0x000200).size() == 2);   // GR reset through PMC once
  const NvTuringRecoveryCounts c = s.rec.counts();
  CHECK(c.recoveries == 1 && c.channels_killed == 2 && c.failures == 0 && c.faults == 3);
  // A second fault of the killed channel recovers nothing more.
  s.rec.fault(mmu_fault(s.m0.instance_address()));
  CHECK(s.rec.run_pending() == S::Ok && s.events.killed.size() == 2 && s.rec.counts().recoveries == 1);
  // The owner removes and destroys them; a later fault of that instance block is unmatched.
  {
    kernel::ScopedMutex hold(s.rec.channel_lock());
    CHECK(s.rec.remove(s.a) && s.rec.remove(s.c) && s.rec.size() == 1);
  }
  CHECK(s.a.destroy(s.g.bar0, s.g.time) == S::Ok && s.c.destroy(s.g.bar0, s.g.time) == S::Ok);
  s.rec.fault(mmu_fault(s.m0.instance_address()));
  CHECK(s.rec.counts().unmatched == 3 && !s.rec.has_pending());
}

void stale_fault() {
  Setup s;
  // Channel 2 faults, then (before the work runs) it is removed and another channel takes its slot at another address: dropped.
  s.rec.fault(mmu_fault(s.m1.instance_address()));
  FakeChannelMemory m3(&s.g.log, 3);
  NvTuringChannel d;
  CHECK(d.create(s.g.fifo, s.g.runlist, s.g.bar0, s.g.time, s.g.config(m3, 4, 8)) == S::Ok);
  {
    kernel::ScopedMutex hold(s.rec.channel_lock());
    CHECK(s.rec.remove(s.b) && s.rec.add(d) == S::Ok);
  }
  CHECK(s.rec.run_pending() == S::Ok && s.rec.counts().stale == 1 && s.events.killed.empty() && !d.killed());
  // The same, with the new channel at the old address (the instance block memory reused): the generation tells them apart.
  s.rec.fault(mmu_fault(m3.instance_address()));
  {
    kernel::ScopedMutex hold(s.rec.channel_lock());
    CHECK(s.rec.remove(d));
  }
  CHECK(d.destroy(s.g.bar0, s.g.time) == S::Ok);
  NvTuringChannel e;
  CHECK(e.create(s.g.fifo, s.g.runlist, s.g.bar0, s.g.time, s.g.config(m3, 5, 9)) == S::Ok);
  {
    kernel::ScopedMutex hold(s.rec.channel_lock());
    CHECK(s.rec.add(e) == S::Ok);
  }
  CHECK(s.rec.run_pending() == S::Ok && s.rec.counts().stale == 2 && !e.killed());
  CHECK(s.b.destroy(s.g.bar0, s.g.time) == S::Ok);
}

void runlist_events() {
  // A CTXSW timeout names TSG 4: channel 2 only.
  {
    Setup s;
    s.g.gr_holds(4);
    NvTuringRunlistFault f;
    f.runlist = 0;
    f.reasons = kNvTuringRlCtxswTimeout;
    f.ctxsw_tsg[0] = 4;
    s.rec.runlist_fault(s.g.runlist.info(), f);
    CHECK(!s.a.killed() && s.b.killed() && !s.c.killed());
    CHECK(s.events.causes_of(2) == kNvTuringKillCtxswTimeout && s.events.engines_reset == 0x1);
  }
  // A fatal PBDMA error on channel 3: its TSG (channels 1 and 3).
  {
    Setup s;
    NvTuringRunlistFault f;
    f.reasons = kNvTuringRlFatalPbdma;
    f.fatal_channel[1] = 3;
    s.rec.runlist_fault(s.g.runlist.info(), f);
    CHECK(s.a.killed() && !s.b.killed() && s.c.killed());
    CHECK(s.events.causes_of(3) == kNvTuringKillFatalPbdma && s.events.causes_of(1) == kNvTuringKillTsg);
    CHECK(s.events.engines_reset == 0);   // no engine held TSG 3
  }
  // BAD_TSG, and a CTXSW timeout without its record: every channel of the runlist.
  for (const uint32_t reasons : {kNvTuringRlBadTsg, kNvTuringRlCtxswTimeout}) {
    Setup s;
    NvTuringRunlistFault f;
    f.reasons = reasons;
    s.rec.runlist_fault(s.g.runlist.info(), f);
    CHECK(s.a.killed() && s.b.killed() && s.c.killed() && s.g.runlist.size() == 0);
    CHECK(s.events.causes_of(1) == kNvTuringKillRunlist && s.events.causes_of(2) == kNvTuringKillRunlist);
  }
  // Reasons that need no recovery, a record for a channel the table does not have, another runlist, an index out of range.
  {
    Setup s;
    NvTuringRunlistFault f;
    f.reasons = kNvTuringRlPbdmaError | kNvTuringRlTsgPreemptComplete | kNvTuringRlMasked;
    s.rec.runlist_fault(s.g.runlist.info(), f);
    f.reasons = kNvTuringRlFatalPbdma;
    f.fatal_channel[0] = 9;
    s.rec.runlist_fault(s.g.runlist.info(), f);
    NvTuringRunlistInfo other = s.g.runlist.info();
    other.id += 1;
    f.reasons = kNvTuringRlBadTsg;
    s.rec.runlist_fault(other, f);
    f.runlist = 5;
    s.rec.runlist_fault(s.g.runlist.info(), f);
    CHECK(!s.a.killed() && !s.b.killed() && !s.c.killed() && s.events.recovered.empty());
  }
}

void channel_lookup() {
  Setup s;
  // Interrupt context: the TSG of a live channel, on any runlist (Turing) or on the one given (Ampere and later).
  CHECK(s.rec.tsg_of(kNvTuringFifoNone, 1).has_value() && s.rec.tsg_of(kNvTuringFifoNone, 1).value() == 3);
  CHECK(s.rec.tsg_of(0, 2).has_value() && s.rec.tsg_of(0, 2).value() == 4);
  CHECK(!s.rec.tsg_of(1, 2).has_value());
  CHECK(!s.rec.tsg_of(kNvTuringFifoNone, 9).has_value());
  {
    kernel::ScopedMutex hold(s.rec.channel_lock());
    CHECK(s.rec.remove(s.b));
  }
  CHECK(!s.rec.tsg_of(kNvTuringFifoNone, 2).has_value());
  CHECK(s.b.destroy(s.g.bar0, s.g.time) == S::Ok);
}

void fifo_events() {
  // A CTXSW timeout of engine 0 (GR, runlist 0) naming TSG 4: channel 2 only.
  {
    Setup s;
    s.g.gr_holds(4);
    NvTuringFifoFault f;
    f.reasons = kNvTuringFifoCtxswTimeout;
    f.ctxsw_tsg[0] = 4;
    s.rec.fifo_fault(f);
    CHECK(!s.a.killed() && s.b.killed() && !s.c.killed());
    CHECK(s.events.causes_of(2) == kNvTuringKillCtxswTimeout && s.events.engines_reset == 0x1);
    CHECK(s.events.recovered.size() == 1 && s.events.recovered[0] == 0);
  }
  // Engine 1 (CE0 on runlist 0) naming TSG 3, and an engine no runlist of the table serves naming TSG 4: both TSGs.
  {
    Setup s;
    NvTuringFifoFault f;
    f.reasons = kNvTuringFifoCtxswTimeout;
    f.ctxsw_tsg[1] = 3;
    f.ctxsw_tsg[5] = 4;
    s.rec.fifo_fault(f);
    CHECK(s.a.killed() && s.b.killed() && s.c.killed());
    CHECK(s.events.causes_of(1) == kNvTuringKillCtxswTimeout && s.events.causes_of(2) == kNvTuringKillCtxswTimeout);
  }
  // CTXNOTVALID on channel 3 (PBDMA 0): its TSG, channel 1 because of it.
  {
    Setup s;
    NvTuringFifoFault f;
    f.reasons = kNvTuringFifoCtxNotValid;
    f.kill_channel[0] = 3;
    f.ctxnotvalid = 1u;
    s.rec.fifo_fault(f);
    CHECK(s.a.killed() && !s.b.killed() && s.c.killed());
    CHECK(s.events.causes_of(3) == kNvTuringKillCtxNotValid && s.events.causes_of(1) == kNvTuringKillTsg);
  }
  // A kill-mask error on channel 2 (PBDMA 1).
  {
    Setup s;
    NvTuringFifoFault f;
    f.reasons = kNvTuringFifoFatalPbdma;
    f.kill_channel[1] = 2;
    s.rec.fifo_fault(f);
    CHECK(!s.a.killed() && s.b.killed() && !s.c.killed() && s.events.causes_of(2) == kNvTuringKillFatalPbdma);
  }
  // Lost records: PBDMA 0 serves runlist 0 (every channel), GR's record lost (every channel of its runlist).
  for (int which = 0; which < 2; ++which) {
    Setup s;
    NvTuringFifoFault f;
    f.reasons = kNvTuringFifoLost;
    if (which == 0) f.kill_lost = 1u;
    else f.ctxsw_lost = 1u;
    s.rec.fifo_fault(f);
    CHECK(s.a.killed() && s.b.killed() && s.c.killed() && s.g.runlist.size() == 0);
    CHECK(s.events.causes_of(1) == kNvTuringKillRunlist && s.events.causes_of(2) == kNvTuringKillRunlist);
  }
  // Nothing to do: a lost record of a PBDMA that serves no runlist of the table (PBDMA 2: runlist 1), a reason whose record an earlier
  // batch took, a channel the table does not have, reasons that need no recovery.
  {
    Setup s;
    NvTuringFifoFault f;
    f.reasons = kNvTuringFifoLost;
    f.kill_lost = 1u << 2;
    s.rec.fifo_fault(f);
    f = NvTuringFifoFault();
    f.reasons = kNvTuringFifoCtxswTimeout | kNvTuringFifoFatalPbdma;
    s.rec.fifo_fault(f);
    f.kill_channel[0] = 9;
    s.rec.fifo_fault(f);
    f = NvTuringFifoFault();
    f.reasons = kNvTuringFifoPbdmaError | kNvTuringFifoBindError | kNvTuringFifoNonStall | kNvTuringFifoMasked;
    f.kill_channel[0] = 1;   // (ignored: no recovery reason)
    s.rec.fifo_fault(f);
    CHECK(!s.a.killed() && !s.b.killed() && !s.c.killed() && s.events.recovered.empty());
  }
}

// The whole Turing path: the PMC walk, NvTuringFifoIrq, the lookup and the recovery, with the deferred thread.
void fifo_interrupt_end_to_end() {
  Setup s;
  FakeNvTuringPfifo pfifo(s.g.bar0);
  pfifo.clear_status();   // the FIFO set-up ran before the model existed
  NvTuringIrq irq(s.g.bar0);
  CHECK(irq.start(nullptr, nullptr, "nv-fifo") == NvTuringDelivery::Polled);
  NvTuringFifoIrq fifo_irq;
  CHECK(fifo_irq.attach(s.g.fifo, irq, s.g.bar0, s.rec, &s.rec) == S::Ok);
  s.g.bar0.clear_log();
  pfifo.raise_pbdma(0, 0, kNvTuringPbdmaCtxNotValid, 1);
  for (int i = 0; i < 2000 && s.events.killed.size() < 2; ++i) {
    irq.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // Channel 1 disabled and TSG 3 preempted in the interrupt, before INTR_1 is cleared; then TSG 3 (channels 1 and 3) killed.
  CHECK(s.g.bar0.wrote_in_order({{0x800004 + 8 * 1, 0x800}, {0x002634, 0x01000003u}, {FakeNvTuringPfifo::pbdma(0) + 0x148, 1u << 31}}));
  CHECK(s.a.killed() && !s.b.killed() && s.c.killed());
  CHECK(s.events.causes_of(1) == kNvTuringKillCtxNotValid && s.events.causes_of(3) == kNvTuringKillTsg);
  CHECK(pfifo.quiet());
  fifo_irq.detach();
  irq.stop();
}

void recovery_timeout() {
  // The runlist update after the recovery never finishes: the failure is reported, and the TSG is killed all the same (off the
  // runlist and disabled).
  Setup s;
  s.g.bar0.poke(0x002b0c, 1u << 15);   // the runlist update never finishes
  s.rec.fault(mmu_fault(s.m1.instance_address()));
  CHECK(s.rec.run_pending() == S::Timeout);
  CHECK(s.b.killed());
  CHECK(s.events.last == S::Timeout && s.rec.counts().failures == 1 && s.events.causes_of(2) == kNvTuringKillMmuFault);
}

void threads() {
  // Two "interrupt" threads raise faults for channels 1 and 2 while the main thread removes and re-adds channel 3 (its slot's tag
  // changes under them) and looks channels up. Nothing is recovered while they run; afterwards every fault is counted, and one
  // run_pending recovers what was marked.
  Setup s;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> raised[3] = {};
  auto raiser = [&](uint64_t instance, std::atomic<uint64_t>* count) {
    while (!stop.load(std::memory_order_acquire)) {
      s.rec.fault(mmu_fault(instance));
      count->fetch_add(1, std::memory_order_relaxed);
    }
  };
  std::thread t1(raiser, s.m0.instance_address(), &raised[0]), t2(raiser, s.m1.instance_address(), &raised[1]);
  std::thread t3(raiser, s.m2.instance_address(), &raised[2]);
  // At least 2000 table changes, and until every raiser has run a while alongside them.
  for (int i = 0; i < 2000 || raised[0].load() < 1000 || raised[1].load() < 1000 || raised[2].load() < 1000; ++i) {
    kernel::ScopedMutex hold(s.rec.channel_lock());
    CHECK(s.rec.remove(s.c));
    CHECK(s.rec.find_instance(s.m2.instance_address(), 0) == nullptr);
    CHECK(s.rec.add(s.c) == S::Ok);
    CHECK(s.rec.find_instance(s.m0.instance_address(), 0) == &s.a);
  }
  stop.store(true, std::memory_order_release);
  t1.join();
  t2.join();
  t3.join();
  const uint64_t total = raised[0].load() + raised[1].load() + raised[2].load();
  const NvTuringRecoveryCounts c = s.rec.counts();
  CHECK(c.faults == total && c.recoveries == 0 && s.rec.has_pending());
  s.g.gr_holds(3);
  CHECK(s.rec.run_pending() == S::Ok);
  CHECK(s.a.killed() && s.b.killed() && s.c.killed() && s.g.runlist.size() == 0);
  CHECK(s.events.causes_of(1) & kNvTuringKillMmuFault);
  CHECK(s.events.causes_of(2) == kNvTuringKillMmuFault);
}

}  // namespace

int main() {
  table();
  mmu_fault_recovers_tsg();
  stale_fault();
  runlist_events();
  channel_lookup();
  fifo_events();
  fifo_interrupt_end_to_end();
  recovery_timeout();
  threads();
  return nvturingtest::report("NvTuringRecoveryTest");
}

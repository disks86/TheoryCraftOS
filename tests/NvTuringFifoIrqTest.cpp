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

// NvTuringFifoIrq (docs/Hardware/Nvidia/TuringAndLater.md 14.2, 5.3, 5.4) on a TU104: the FIFO model of FakeNvTuringFifo.hpp, the
// PFIFO / PBDMA / PMC interrupt model of FakeNvTuringPfifo.hpp and the vector-tree board, through NvTuringIrq's PMC walk on the message
// line. Without a thread (KernelStubs): the deferred work runs from poll(). Covered: the attach rules, a killing PBDMA error (METHOD0
// NOP, acknowledgement, the batch), CTXNOTVALID with the channel disabled and its TSG preempted before INTR_1 is cleared, a PBDMA error
// outside the kill mask, CTXSW timeouts with a record that is no real timeout, BIND / SCHED / CHSW errors, runlist events, NON_STALL
// waking the fence sink, an unknown bit masked off, records lost to overwriting, a GPU that reads all-ones, detach.
#include <map>
#include <vector>
#include "FakeNvTuringBoard.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringFifo.hpp"
#include "FakeNvTuringPfifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
using S = NvTuringFifoStatus;

namespace {

struct FakeTarget final : INvTuringMessageTarget {
  bool program_message(uint32_t) override { return true; }
  void clear_message() override {}
};

struct Events final : INvTuringFifoEvents {
  void fifo_fault(const NvTuringFifoFault& fault) override { faults.push_back(fault); }
  std::vector<NvTuringFifoFault> faults;
};

struct Lookup final : INvTuringChannelLookup {
  Optional<uint32_t> tsg_of(uint32_t runlist, uint32_t channel) const override {
    ++calls;
    last_runlist = runlist;
    const auto found = tsgs.find(channel);
    if (found == tsgs.end()) return {};
    return found->second;
  }
  std::map<uint32_t, uint32_t> tsgs;
  mutable int calls = 0;
  mutable uint32_t last_runlist = 0;
};

struct NonStall final : INvTuringNonStall {
  void non_stall() override { ++count; }
  int count = 0;
};

struct Rig {
  Rig() : board(0x164), pfifo(board.bar0), irq(board.bar0) {
    tu104_fifo(board.bar0);
    tu = nv_turing_find_chip(0x164);
    CHECK(fifo.init(*tu, board.bar0) == S::Ok);
    CHECK(irq.start(&board.lines, &target, "nv-fifo") == NvTuringDelivery::Message);
  }
  // One interrupt on the message line, then the deferred work.
  bool interrupt() {
    const bool taken = board.lines.raise(1000);
    irq.poll();
    return taken;
  }
  FakeNvTuringBoard board;
  FakeNvTuringPfifo pfifo;
  const NvTuringChip* tu = nullptr;
  NvTuringFifo fifo;
  FakeTarget target;
  NvTuringIrq irq;
  Events events;
  Lookup lookup;
  NonStall sink;
  NvTuringFifoIrq fifo_irq;
};

bool wrote(drivertest::RegisterModel& bar0, uint64_t offset, uint64_t value) {
  for (const auto& w : bar0.writes())
    if (w.offset == offset && w.value == value) return true;
  return false;
}

void attach_rules() {
  {
    Rig rig;
    // 14.2: the FIFO set-up cleared INTR_0 and enabled every source but NON_STALL (bit 31).
    CHECK(wrote(rig.board.bar0, 0x002100, 0xffffffffu) && wrote(rig.board.bar0, 0x002140, 0x7fffffffu));
    NvTuringFifo not_ready;
    CHECK(rig.fifo_irq.attach(not_ready, rig.irq, rig.board.bar0, rig.events) == S::BadArgument);
    CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events, &rig.lookup, &rig.sink) == S::Ok);
    CHECK(rig.fifo_irq.attached() && rig.irq.pmc_used() && rig.irq.pmc_registered(8));
    CHECK(rig.pfifo.pmc_enable.load() == 0x100);   // PMC stall bit 8 enabled (0x000160)
    CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events) == S::BadArgument);   // already attached
    rig.fifo_irq.detach();
    CHECK(!rig.fifo_irq.attached() && !rig.irq.pmc_registered(8) && rig.pfifo.pmc_enable.load() == 0);
    rig.fifo_irq.detach();   // twice: nothing
  }
  {
    // A stopped interrupt path refuses the PMC tree.
    Rig rig;
    rig.irq.stop();
    CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events) == S::Failed);
    CHECK(!rig.fifo_irq.attached());
  }
  {
    // GA104 has runlist blocks (14.3): not this path.
    FakeNvTuringBoard board(0x174);
    ga104_fifo(board.bar0);
    NvTuringFifo fifo;
    CHECK(fifo.init(*nv_turing_find_chip(0x174), board.bar0) == S::Ok);
    NvTuringIrq irq(board.bar0);
    CHECK(irq.start(nullptr, nullptr, "t") == NvTuringDelivery::Polled);
    Events events;
    NvTuringFifoIrq fifo_irq;
    CHECK(fifo_irq.attach(fifo, irq, board.bar0, events) == S::Unsupported);
  }
}

void fatal_pbdma() {
  Rig rig;
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events, &rig.lookup, &rig.sink) == S::Ok);
  // PBDMA 2 (TU104: runlist 1) hits METHOD (INTR_0 bit 21, in the kill mask 0xc67fe000) on channel 5.
  rig.board.bar0.clear_log();
  rig.pfifo.raise_pbdma(2, 1u << 21, 0, 5);
  CHECK(rig.pfifo.fifo_pending());
  CHECK(rig.interrupt());
  const uint32_t p2 = FakeNvTuringPfifo::pbdma(2);
  // 5.4: the stuck method replaced by a NOP, then INTR_0 written back; INTR_PBDMA_ID and INTR_0 bit 29 written back.
  CHECK(rig.board.bar0.wrote_in_order({{p2 + 0x0c0, 0x80400008u}, {p2 + 0x108, 1u << 21}, {0x002100, 1u << 29}, {0x0025a0, 1u << 2}}));
  CHECK(rig.pfifo.quiet());
  CHECK(!rig.pfifo.fifo_pending());
  CHECK(rig.events.faults.size() == 1);
  if (!rig.events.faults.empty()) {
    const NvTuringFifoFault& f = rig.events.faults[0];
    CHECK((f.reasons & kNvTuringFifoFatalPbdma) != 0 && (f.reasons & kNvTuringFifoCtxNotValid) == 0 && f.needs_recovery());
    CHECK(f.kill_channel[2] == 5 && f.kill_channel[0] == kNvTuringFifoNone && f.kill_lost == 0 && f.ctxnotvalid == 0);
    CHECK(f.last_intr0 == (1u << 21) && f.last_intr1 == 0);
  }
  CHECK(rig.lookup.calls == 0);                               // no preempt for a plain kill: recovery preempts the runlist
  CHECK(!wrote(rig.board.bar0, 0x002634, 0x01000000u | 5));
  CHECK(rig.fifo_irq.interrupts() == 1);
  // Nothing pending afterwards: the line is not this device's.
  CHECK(!rig.interrupt());
  CHECK(rig.events.faults.size() == 1);
  CHECK(rig.board.bar0.violations().empty());
}

void ctxnotvalid() {
  Rig rig;
  rig.lookup.tsgs[7] = 9;
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events, &rig.lookup, &rig.sink) == S::Ok);
  rig.board.bar0.clear_log();
  rig.pfifo.raise_pbdma(0, 0, kNvTuringPbdmaCtxNotValid, 7);
  CHECK(rig.interrupt());
  const uint32_t p0 = FakeNvTuringPfifo::pbdma(0);
  // 14.2 step 2 before step 4: PCCSR_CHANNEL(7) ENABLE_CLR and PREEMPT = 0x01000000 | TSG 9, then INTR_1 bit 31 written back.
  CHECK(rig.board.bar0.wrote_in_order({{0x800004 + 8 * 7, 0x800}, {0x002634, 0x01000009u}, {p0 + 0x148, 1u << 31}}));
  CHECK(rig.lookup.calls == 1 && rig.lookup.last_runlist == kNvTuringFifoNone);
  // Step 3 (MemoryAndFifo, Volta and later): TARGET ENG_CTX_VALID and CE_CTX_VALID set.
  CHECK((rig.board.bar0.peek(p0 + 0x0ac) & 0x30000u) == 0x30000u);
  CHECK(rig.pfifo.quiet());
  CHECK(rig.events.faults.size() == 1);
  if (!rig.events.faults.empty()) {
    const NvTuringFifoFault& f = rig.events.faults[0];
    CHECK((f.reasons & kNvTuringFifoCtxNotValid) != 0 && (f.reasons & kNvTuringFifoFatalPbdma) == 0);
    CHECK(f.kill_channel[0] == 7 && f.ctxnotvalid == 1u && f.last_intr1 == kNvTuringPbdmaCtxNotValid);
  }
  // A channel the lookup does not know: still disabled, no preempt.
  rig.board.bar0.clear_log();
  rig.pfifo.raise_pbdma(1, 0, kNvTuringPbdmaCtxNotValid, 11);
  CHECK(rig.interrupt());
  CHECK(wrote(rig.board.bar0, 0x800004 + 8 * 11, 0x800));
  CHECK(rig.board.bar0.writes_to(0x002634).empty());
  // CTXNOTVALID together with a kill-mask bit: both reasons.
  rig.lookup.tsgs[12] = 2;
  rig.pfifo.raise_pbdma(3, 1u << 13, kNvTuringPbdmaCtxNotValid, 12);
  CHECK(rig.interrupt());
  CHECK(rig.events.faults.size() == 3);
  if (rig.events.faults.size() == 3) {
    const NvTuringFifoFault& f = rig.events.faults[2];
    CHECK((f.reasons & kNvTuringFifoCtxNotValid) != 0 && (f.reasons & kNvTuringFifoFatalPbdma) != 0 && f.kill_channel[3] == 12);
  }
  // Without a lookup: the channel is disabled, nothing preempted.
  Rig bare;
  CHECK(bare.fifo_irq.attach(bare.fifo, bare.irq, bare.board.bar0, bare.events) == S::Ok);
  bare.board.bar0.clear_log();
  bare.pfifo.raise_pbdma(0, 0, kNvTuringPbdmaCtxNotValid, 7);
  CHECK(bare.interrupt());
  CHECK(wrote(bare.board.bar0, 0x800004 + 8 * 7, 0x800) && bare.board.bar0.writes_to(0x002634).empty());
  CHECK(bare.events.faults.size() == 1);
}

void other_sources() {
  Rig rig;
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events, &rig.lookup, &rig.sink) == S::Ok);
  // A PBDMA error outside the kill mask (bit 24 ENG_RESET): reported, acknowledged, no kill.
  rig.pfifo.raise_pbdma(1, 1u << 24, 0, 3);
  CHECK(rig.interrupt());
  CHECK(rig.events.faults.size() == 1);
  if (!rig.events.faults.empty()) {
    const NvTuringFifoFault& f = rig.events.faults[0];
    CHECK(f.reasons == kNvTuringFifoPbdmaError && !f.needs_recovery() && f.pbdma_errors == 1 && f.kill_channel[1] == kNvTuringFifoNone);
  }
  CHECK(rig.pfifo.quiet());

  // CTXSW timeouts (14.2): engine 0 in LOAD with incoming TSG 3, engine 2 in SAVE with outgoing TSG 6, engine 1 with bits 31:30 set (no
  // real timeout: skipped). The mask is written back, which clears INTR_0 bit 1 at its source.
  rig.events.faults.clear();
  rig.board.bar0.clear_log();
  rig.pfifo.raise_ctxsw(0, (1u << 14) | (3u << 16) | 0x11);
  rig.pfifo.raise_ctxsw(1, (2u << 30) | (2u << 14) | 4);
  rig.pfifo.raise_ctxsw(2, (2u << 14) | (0x7u << 16) | 6);
  CHECK(rig.pfifo.fifo_pending());
  CHECK(rig.interrupt());
  CHECK(wrote(rig.board.bar0, 0x002a30, 0x7));
  CHECK(rig.board.bar0.writes_to(0x002100).empty());           // bit 1 is not written: it clears at 0x002a30
  CHECK(rig.pfifo.quiet() && !rig.pfifo.fifo_pending());
  CHECK(rig.events.faults.size() == 1);
  if (!rig.events.faults.empty()) {
    const NvTuringFifoFault& f = rig.events.faults[0];
    CHECK(f.reasons == kNvTuringFifoCtxswTimeout);
    CHECK(f.ctxsw_tsg[0] == 3 && f.ctxsw_tsg[1] == kNvTuringFifoNone && f.ctxsw_tsg[2] == 6 && f.ctxsw_lost == 0);
  }
  // Only a record that is no real timeout: nothing to recover.
  rig.events.faults.clear();
  rig.pfifo.raise_ctxsw(4, 1u << 31);
  CHECK(rig.interrupt());
  CHECK(rig.events.faults.empty() && rig.pfifo.quiet());

  // BIND_ERROR, SCHED_ERROR and CHSW_ERROR with their codes, the runlist event, NON_STALL.
  rig.events.faults.clear();
  rig.board.bar0.poke(0x00252c, 0x1234u);
  rig.board.bar0.poke(0x00254c, 0x0au);
  rig.board.bar0.poke(0x00256c, 0x55u);
  rig.board.bar0.poke(0x002a00, 0x3u);
  rig.board.bar0.write32(0x002140, 0xffffffffu);              // NON_STALL enabled (the fence path does this)
  rig.board.bar0.clear_log();
  rig.pfifo.raise_intr((1u << 0) | (1u << 8) | (1u << 16) | (1u << 30) | (1u << 31));
  CHECK(rig.interrupt());
  CHECK(wrote(rig.board.bar0, 0x00256c, 0x55u) && wrote(rig.board.bar0, 0x002a00, 0x3u));
  CHECK(rig.pfifo.quiet());
  CHECK(rig.events.faults.size() == 1 && rig.sink.count == 1 && rig.fifo_irq.non_stall_count() == 1);
  if (!rig.events.faults.empty()) {
    const NvTuringFifoFault& f = rig.events.faults[0];
    CHECK(f.reasons == (kNvTuringFifoBindError | kNvTuringFifoSchedError | kNvTuringFifoChswError | kNvTuringFifoRunlistEvent |
                        kNvTuringFifoNonStall));
    CHECK(f.bind_code == 0x34 && f.sched_code == 0x0a && f.chsw_status == 0x55 && f.runlist_events == 0x3 && !f.needs_recovery());
  }

  // A bit this driver does not know (bit 4 RUNLIST_IDLE): acknowledged and masked off in INTR_EN_0.
  rig.events.faults.clear();
  rig.pfifo.raise_intr(1u << 4);
  CHECK(rig.interrupt());
  CHECK((rig.board.bar0.peek(0x002140) & (1u << 4)) == 0 && rig.pfifo.quiet());
  CHECK(rig.events.faults.size() == 1 && rig.events.faults[0].reasons == kNvTuringFifoMasked && rig.events.faults[0].masked == (1u << 4));
  CHECK(rig.board.bar0.violations().empty());
}

void lost_records() {
  Rig rig;
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events) == S::Ok);
  // Two kills on PBDMA 0 and two timeouts of engine 0 before the work runs: the second record replaces the first, which is reported lost.
  rig.pfifo.raise_pbdma(0, 1u << 21, 0, 4);
  CHECK(rig.board.lines.raise(1000));
  rig.pfifo.raise_pbdma(0, 1u << 21, 0, 8);
  CHECK(rig.board.lines.raise(1000));
  rig.pfifo.raise_ctxsw(0, (2u << 14) | 3);
  CHECK(rig.board.lines.raise(1000));
  rig.pfifo.raise_ctxsw(0, (2u << 14) | 5);
  CHECK(rig.board.lines.raise(1000));
  // The same record twice is not a loss.
  rig.pfifo.raise_pbdma(1, 1u << 21, 0, 9);
  CHECK(rig.board.lines.raise(1000));
  rig.pfifo.raise_pbdma(1, 1u << 21, 0, 9);
  CHECK(rig.board.lines.raise(1000));
  CHECK(rig.events.faults.empty());   // no thread: nothing reaches the receiver before the poll
  rig.irq.poll();
  CHECK(rig.events.faults.size() == 1);
  if (!rig.events.faults.empty()) {
    const NvTuringFifoFault& f = rig.events.faults[0];
    CHECK((f.reasons & kNvTuringFifoLost) != 0 && f.needs_recovery());
    CHECK(f.kill_channel[0] == 8 && f.kill_lost == 1u && f.kill_channel[1] == 9);
    CHECK(f.ctxsw_tsg[0] == 5 && f.ctxsw_lost == 1u);
  }
  // The next batch starts empty.
  rig.irq.poll();
  CHECK(rig.events.faults.size() == 1);
}

void device_gone() {
  Rig rig;
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events) == S::Ok);
  rig.board.bar0.set_dead(true);
  // The PMC walk reads all-ones and stops before any routine.
  CHECK(!rig.board.lines.raise(1000));
  CHECK(rig.irq.device_gone());
  // The routine itself on a dead GPU (a walk that raced with the loss): it writes nothing and reports the loss.
  rig.board.bar0.clear_log();
  CHECK(NvTuringFifoIrq::fast_entry(&rig.fifo_irq, 8));
  CHECK(rig.board.bar0.writes().empty());
  NvTuringFifoIrq::work_entry(&rig.fifo_irq, 8);
  CHECK(rig.events.faults.size() == 1 && rig.events.faults[0].reasons == kNvTuringFifoDeviceGone);
  CHECK(!NvTuringFifoIrq::fast_entry(&rig.fifo_irq, 9));   // another bit is not this routine's
  rig.board.bar0.set_dead(false);
  rig.fifo_irq.detach();
}

void detach_stops_delivery() {
  Rig rig;
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events) == S::Ok);
  rig.fifo_irq.detach();
  rig.pfifo.raise_pbdma(0, 1u << 21, 0, 4);
  // The bit is no longer registered: the PMC walk disables it, the routine does not run.
  (void)rig.interrupt();
  CHECK(rig.events.faults.empty() && rig.irq.unknown_pmc_bits() == 1);
  // Attach again after a detach.
  CHECK(rig.fifo_irq.attach(rig.fifo, rig.irq, rig.board.bar0, rig.events) == S::Ok);
  CHECK(rig.interrupt());
  CHECK(rig.events.faults.size() == 1 && rig.events.faults[0].kill_channel[0] == 4);
}

}  // namespace

int main() {
  attach_rules();
  fatal_pbdma();
  ctxnotvalid();
  other_sources();
  lost_records();
  device_gone();
  detach_stops_delivery();
  return report("NvTuringFifoIrqTest");
}

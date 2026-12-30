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

// NvTuringRunlistIrq (docs/Hardware/Nvidia/TuringAndLater.md 14.3) on a GA104 board: the FIFO of tests/FakeNvTuringFifo.hpp with the
// runlist interrupt registers of its two blocks and their PBDMAs, the vector tree of FakeNvTuringBoard, and NvTuringIrq polled with
// KernelStubs (the deferred work runs from poll()). Every row of the 14.3 table, a batch of two interrupts, a vector shared by two
// runlists, an all-ones INTR_0, detach, the doorbell teardown, and every refusal of attach with its undo.
#include <vector>
#include "FakeNvTuringBoard.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRunlistIrq.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
using S = NvTuringFifoStatus;

namespace {

constexpr uint32_t kBlock0 = 0x002000, kBlock1 = 0x002400;
constexpr uint32_t kPbdma0 = 0x040000, kPbdma1 = 0x040800;

struct Receiver final : INvTuringRunlistEvents {
  struct Call {
    uint32_t block;
    NvTuringRunlistFault fault;
  };
  std::vector<Call> calls;
  void runlist_fault(const NvTuringRunlistInfo& runlist, const NvTuringRunlistFault& fault) override {
    calls.push_back({runlist.block, fault});
  }
};

bool wrote(drivertest::RegisterModel& bar0, uint64_t offset, uint64_t value) {
  for (const auto& w : bar0.writes())
    if (w.offset == offset && w.value == value) return true;
  return false;
}

// A GA104 with its FIFO set up and NvTuringIrq polling.
struct Rig {
  explicit Rig(uint32_t vector0 = 0x0a1, uint32_t vector1 = 0x0a2) : board(0x174), irq(board.bar0) {
    ga104_fifo(board.bar0);
    board.bar0.define(kBlock0 + 0x160).reset_value(vector0);
    board.bar0.define(kBlock1 + 0x160).reset_value(vector1);
    for (const uint32_t b : {kBlock0, kBlock1}) {
      board.bar0.define(b + 0x100).write_one_to_clear();   // INTR_0
      board.bar0.define(b + 0x174);                        // INTR_BAD_TSG
      for (uint32_t e = 0; e < 3; ++e) board.bar0.define(b + 0x224 + 0x40 * e);
    }
    for (const uint32_t p : {kPbdma0, kPbdma1}) {
      board.bar0.define(p + 0x108).write_one_to_clear();   // INTR_0
      board.bar0.define(p + 0x148).write_one_to_clear();   // INTR_1
    }
    board.bar0.reset();
    tu = nv_turing_find_chip(0x174);
    CHECK(tu != nullptr);
    CHECK(fifo.init(*tu, board.bar0) == S::Ok);
    CHECK(irq.start(nullptr, nullptr, "nvturing-rl") == NvTuringDelivery::Polled);
  }
  // Raises the runlist block's INTR_0 bits and its vector, then lets the poll loop walk the tree and run the work.
  void raise(uint32_t block, uint32_t bits, uint32_t vector) {
    board.bar0.poke(block + 0x100, board.bar0.peek(block + 0x100) | bits);
    board.raise_vector(vector);
  }
  FakeNvTuringBoard board;
  NvTuringIrq irq;
  const NvTuringChip* tu = nullptr;
  NvTuringFifo fifo;
  Receiver receiver;
  NvTuringRunlistIrq rl;
};

void attach_and_rows() {
  Rig rig;
  // The FIFO keeps the PBDMAs of each block (PBDMA_CONFIG) for the interrupt.
  CHECK(rig.fifo.runlists().size() == 2);
  CHECK(rig.fifo.runlists()[0].pbdma[0].valid && rig.fifo.runlists()[0].pbdma[0].base == kPbdma0 && rig.fifo.runlists()[0].pbdma[0].id == 0);
  CHECK(rig.fifo.runlists()[1].pbdma[0].valid && rig.fifo.runlists()[1].pbdma[0].base == kPbdma1 && rig.fifo.runlists()[1].pbdma[0].id == 1);
  CHECK(!rig.fifo.runlists()[0].pbdma[1].valid);
  CHECK(rig.fifo.runlists()[0].vector[0] == 0x0a1 && rig.fifo.runlists()[1].vector[0] == 0x0a2);

  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Ok);
  CHECK(rig.rl.attached() && rig.rl.runlists() == 2);
  CHECK(rig.irq.registered(0x0a1) && rig.irq.registered(0x0a2));
  CHECK(rig.board.enabled(5) == ((1u << 1) | (1u << 2)));   // vectors 161 and 162: leaf 5 bits 1 and 2
  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::BadArgument);   // already attached

  // Bits 0-2: a CTXSW timeout on engine 0 awaiting acknowledgement, in SAVE: the previous TSG (5) is the one to recover.
  rig.board.bar0.poke(kBlock0 + 0x224, (2u << 14) | 5u);
  rig.board.bar0.clear_log();
  rig.raise(kBlock0, 0x1, 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  {
    const NvTuringRunlistFault& f = rig.receiver.calls[0].fault;
    CHECK(rig.receiver.calls[0].block == kBlock0 && f.runlist == 0);
    CHECK(f.reasons == kNvTuringRlCtxswTimeout && f.needs_recovery());
    CHECK(f.ctxsw_tsg[0] == 5 && f.ctxsw_tsg[1] == kNvTuringRlNone && f.ctxsw_tsg[2] == kNvTuringRlNone);
    CHECK(f.fatal_channel[0] == kNvTuringRlNone && f.fatal_channel[1] == kNvTuringRlNone);
  }
  CHECK(rig.board.bar0.peek(kBlock0 + 0x100) == 0);
  CHECK(rig.board.bar0.wrote_in_order({{kBlock0 + 0x100, 0x1}, {kBlock0 + 0x180, 1}}));   // acknowledged, then INTR_RETRIGGER(0)
  CHECK(rig.board.bar0.peek(0xb81000 + 4 * 5) == 0);                                       // the leaf bit cleared by the walk
  CHECK(rig.rl.interrupts(0) == 1 && rig.rl.interrupts(1) == 0);

  // A record whose status is not "awaiting acknowledgement" (ACK_RECEIVED, 2) is ignored: the bit is handled, nothing to recover.
  rig.receiver.calls.clear();
  rig.board.bar0.poke(kBlock0 + 0x224 + 0x40, (2u << 30) | (2u << 14) | 6u);
  rig.raise(kBlock0, 0x2, 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.empty());
  CHECK(rig.board.bar0.peek(kBlock0 + 0x100) == 0);

  // Bit 12: BAD_TSG with its code (3: the runlist ended inside a TSG).
  rig.board.bar0.poke(kBlock0 + 0x174, 0x3);
  rig.raise(kBlock0, 1u << 12, 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  CHECK(rig.receiver.calls[0].fault.reasons == kNvTuringRlBadTsg && rig.receiver.calls[0].fault.bad_tsg_code == 3);
  CHECK(rig.receiver.calls[0].fault.needs_recovery());
  CHECK(mf::nvmf_ga100_bad_tsg_name(rig.receiver.calls[0].fault.bad_tsg_code) != nullptr);

  // Bits 8 and 9: preempt complete, informational (acknowledged, reported, no recovery).
  rig.receiver.calls.clear();
  rig.raise(kBlock0, (1u << 8) | (1u << 9), 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  CHECK(rig.receiver.calls[0].fault.reasons == (kNvTuringRlTsgPreemptComplete | kNvTuringRlRunlistPreemptComplete));
  CHECK(!rig.receiver.calls[0].fault.needs_recovery());
  CHECK(rig.board.bar0.peek(kBlock0 + 0x100) == 0);

  // Bit 16 on block 1: its PBDMA 0 (global PBDMA 1) with a fatal bit (13, in 0xc6afe000) on channel 0x42.
  rig.receiver.calls.clear();
  rig.board.bar0.poke(kPbdma1 + 0x120, 0x42);
  rig.board.bar0.poke(kPbdma1 + 0x108, 1u << 13);
  rig.board.bar0.clear_log();
  rig.raise(kBlock1, 1u << 16, 0x0a2);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  {
    const NvTuringRunlistFault& f = rig.receiver.calls[0].fault;
    CHECK(rig.receiver.calls[0].block == kBlock1 && f.runlist == 1);
    CHECK(f.reasons == kNvTuringRlFatalPbdma && f.needs_recovery());
    CHECK(f.fatal_channel[0] == 0x42 && f.fatal_channel[1] == kNvTuringRlNone);
    CHECK(f.pbdma_intr0[0] == (1u << 13) && f.pbdma_errors == 0);
  }
  CHECK(wrote(rig.board.bar0, kPbdma1 + 0x0c0, mf::kNvmfPbdmaMethod0Nop));   // the stuck method made a NOP
  CHECK(rig.board.bar0.peek(kPbdma1 + 0x108) == 0 && rig.board.bar0.peek(kBlock1 + 0x100) == 0);
  CHECK(wrote(rig.board.bar0, kBlock1 + 0x180, 1));

  // A PBDMA error outside the fatal mask (24, ENG_RESET) with an INTR_1 bit: reported and counted, no recovery.
  rig.receiver.calls.clear();
  rig.board.bar0.poke(kPbdma1 + 0x120, 0x43);
  rig.board.bar0.poke(kPbdma1 + 0x108, 1u << 24);
  rig.board.bar0.poke(kPbdma1 + 0x148, 0x1);
  rig.raise(kBlock1, 1u << 16, 0x0a2);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  {
    const NvTuringRunlistFault& f = rig.receiver.calls[0].fault;
    CHECK(f.reasons == kNvTuringRlPbdmaError && !f.needs_recovery());
    CHECK(f.pbdma_errors == 1 && f.pbdma_intr0[0] == (1u << 24) && f.pbdma_intr1[0] == 0x1);
    CHECK(f.fatal_channel[0] == kNvTuringRlNone);
  }
  CHECK(rig.board.bar0.peek(kPbdma1 + 0x148) == 0);

  // A bit this driver does not handle (4, RUNLIST_IDLE): acknowledged and disabled on tree 0 (+0x140), reported as masked.
  rig.receiver.calls.clear();
  rig.board.bar0.clear_log();
  rig.raise(kBlock0, 1u << 4, 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  CHECK(rig.receiver.calls[0].fault.reasons == kNvTuringRlMasked && rig.receiver.calls[0].fault.masked == (1u << 4));
  CHECK(wrote(rig.board.bar0, kBlock0 + 0x140, 1u << 4));

  // A vector raised with nothing in INTR_0: no call, no count.
  rig.receiver.calls.clear();
  const uint64_t before = rig.rl.interrupts(0);
  rig.board.raise_vector(0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.empty() && rig.rl.interrupts(0) == before);

  // An all-ones INTR_0: the device is gone; reported once, nothing written to the block.
  rig.board.bar0.poke(kBlock0 + 0x100, 0xffffffffu);
  rig.board.bar0.clear_log();
  rig.board.raise_vector(0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1 && rig.receiver.calls[0].fault.reasons == kNvTuringRlDeviceGone);
  CHECK(!wrote(rig.board.bar0, kBlock0 + 0x180, 1));
  rig.board.bar0.poke(kBlock0 + 0x100, 0);

  // detach: both vectors removed and disabled; a later interrupt reaches nobody.
  rig.rl.detach();
  CHECK(!rig.rl.attached() && !rig.irq.registered(0x0a1) && !rig.irq.registered(0x0a2));
  CHECK(rig.board.enabled(5) == 0);
  rig.receiver.calls.clear();
  rig.raise(kBlock0, 0x1 << 12, 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.empty());
  // And it may be attached again.
  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Ok);
  rig.rl.detach();
}

// 14.2 on Ampere: CTXNOTVALID (PBDMA INTR_1 bit 31) kills the channel; with a channel lookup the TSG's preempt (+0x098) is started
// before INTR_1 is written back, and TARGET's context valid bits are set (MemoryAndFifo, step 3).
struct Lookup final : INvTuringChannelLookup {
  Optional<uint32_t> tsg_of(uint32_t runlist, uint32_t channel) const override {
    last_runlist = runlist;
    if (channel == 0x44) return 0x21u;
    return {};
  }
  mutable uint32_t last_runlist = 0xffffffffu;
};

void ctxnotvalid() {
  Rig rig;
  Lookup lookup;
  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver, &lookup) == S::Ok);
  rig.board.bar0.poke(kPbdma1 + 0x120, 0x44);
  rig.board.bar0.poke(kPbdma1 + 0x148, 1u << 31);
  rig.board.bar0.clear_log();
  rig.raise(kBlock1, 1u << 16, 0x0a2);
  rig.irq.poll();
  CHECK(rig.board.bar0.wrote_in_order({{kBlock1 + 0x098, 0x01000021u}, {kPbdma1 + 0x148, 1u << 31}}));
  CHECK(lookup.last_runlist == 1);
  CHECK((rig.board.bar0.peek(kPbdma1 + 0x0ac) & 0x30000u) == 0x30000u);
  CHECK(rig.receiver.calls.size() == 1);
  if (!rig.receiver.calls.empty()) {
    const NvTuringRunlistFault& f = rig.receiver.calls[0].fault;
    CHECK(f.reasons == kNvTuringRlFatalPbdma && f.needs_recovery() && f.fatal_channel[0] == 0x44 && f.pbdma_intr1[0] == (1u << 31));
  }
  // A channel the lookup does not know: killed all the same, no preempt.
  rig.receiver.calls.clear();
  rig.board.bar0.poke(kPbdma1 + 0x120, 0x45);
  rig.board.bar0.poke(kPbdma1 + 0x148, 1u << 31);
  rig.board.bar0.clear_log();
  rig.raise(kBlock1, 1u << 16, 0x0a2);
  rig.irq.poll();
  CHECK(rig.board.bar0.writes_to(kBlock1 + 0x098).empty());
  CHECK(rig.receiver.calls.size() == 1 && rig.receiver.calls[0].fault.fatal_channel[0] == 0x45);
  rig.rl.detach();
}

void batch() {
  // Two interrupts before the work runs: the mailbox merges them into one call with both records.
  Rig rig;
  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Ok);
  rig.board.bar0.poke(kBlock0 + 0x224, (2u << 14) | 7u);              // engine 0: SAVE, previous TSG 7
  rig.raise(kBlock0, 0x1, 0x0a1);
  CHECK(rig.irq.service());                                          // the walk only: the work has not run
  CHECK(rig.receiver.calls.empty());
  rig.board.bar0.poke(kBlock0 + 0x224 + 0x40, (1u << 14) | (9u << 16));   // engine 1: LOAD, next TSG 9
  rig.board.bar0.poke(kBlock0 + 0x174, 0x1);
  rig.raise(kBlock0, 0x2 | (1u << 12), 0x0a1);
  CHECK(rig.irq.service());
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
  const NvTuringRunlistFault& f = rig.receiver.calls[0].fault;
  CHECK(f.reasons == (kNvTuringRlCtxswTimeout | kNvTuringRlBadTsg));
  CHECK(f.ctxsw_tsg[0] == 7 && f.ctxsw_tsg[1] == 9 && f.ctxsw_tsg[2] == kNvTuringRlNone && f.bad_tsg_code == 1);
  CHECK(rig.rl.interrupts(0) == 2);
  // The mailbox is empty afterwards.
  rig.board.raise_vector(0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1);
}

void shared_vector() {
  // Both runlists on vector 161: one registration; each runlist's INTR_0 is read, only the one that raised is reported.
  Rig rig(0x0a1, 0x0a1);
  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Ok);
  CHECK(rig.irq.registered(0x0a1) && !rig.irq.registered(0x0a2));
  rig.board.bar0.poke(kBlock1 + 0x174, 0x2);
  rig.raise(kBlock1, 1u << 12, 0x0a1);
  rig.irq.poll();
  CHECK(rig.receiver.calls.size() == 1 && rig.receiver.calls[0].block == kBlock1 && rig.receiver.calls[0].fault.bad_tsg_code == 2);
  CHECK(rig.rl.interrupts(0) == 0 && rig.rl.interrupts(1) == 1);
  rig.rl.detach();
  CHECK(!rig.irq.registered(0x0a1));
}

void doorbells() {
  Rig rig;
  NvTuringRunlistIrq idle;
  CHECK(idle.doorbells_off() == S::BadArgument);   // nothing attached
  CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Ok);
  rig.board.bar0.poke(kBlock0 + 0x300, 0x800007ffu);
  rig.board.bar0.poke(kBlock1 + 0x300, 0x000007ffu);
  rig.board.bar0.clear_log();
  CHECK(rig.rl.doorbells_off() == S::Ok);
  CHECK(rig.board.bar0.peek(kBlock0 + 0x300) == 0x7ff);
  CHECK(rig.board.bar0.write_count() == 1);   // block 1 had them off already: not written
  rig.board.bar0.set_dead(true);
  CHECK(rig.rl.doorbells_off() == S::Dead);
  rig.board.bar0.set_dead(false);
}

void refusals() {
  // A FIFO that was never set up.
  {
    Rig rig;
    NvTuringFifo blank;
    CHECK(rig.rl.attach(blank, rig.irq, rig.board.bar0, rig.receiver) == S::BadArgument);
    CHECK(!rig.rl.attached());
  }
  // Turing has no runlist blocks: its FIFO interrupt is the PMC bit (14.2).
  {
    FakeNvTuringBoard board(0x164);
    tu104_fifo(board.bar0);
    board.bar0.reset();
    NvTuringFifo fifo;
    CHECK(fifo.init(*nv_turing_find_chip(0x164), board.bar0) == S::Ok);
    NvTuringIrq irq(board.bar0);
    (void)irq.start(nullptr, nullptr, "nvturing-rl");
    Receiver receiver;
    NvTuringRunlistIrq rl;
    CHECK(rl.attach(fifo, irq, board.bar0, receiver) == S::Unsupported);
    CHECK(!rl.attached());
  }
  // A runlist vector beyond the 256 of the tree.
  {
    Rig rig(0x0a1, 0x300);
    CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::BadArgument);
    CHECK(!rig.irq.registered(0x0a1));
  }
  // A stopped interrupt path refuses the first vector.
  {
    Rig rig;
    rig.irq.stop();
    CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Failed);
    CHECK(!rig.rl.attached());
  }
  // The second vector already belongs to someone else: the first one is removed again (all or nothing).
  {
    Rig rig;
    CHECK(rig.irq.add(0x0a2, [](void*, uint32_t) { return true; }, nullptr, nullptr));
    CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Failed);
    CHECK(!rig.rl.attached() && !rig.irq.registered(0x0a1) && rig.irq.registered(0x0a2));
    CHECK(rig.board.enabled(5) == (1u << 2));
    rig.irq.remove(0x0a2);
    // Once it is free, attach succeeds.
    CHECK(rig.rl.attach(rig.fifo, rig.irq, rig.board.bar0, rig.receiver) == S::Ok);
  }
}

}  // namespace

int main() {
  attach_and_rows();
  ctxnotvalid();
  batch();
  shared_vector();
  doorbells();
  refusals();
  return nvturingtest::report("NvTuringRunlistIrqTest");
}

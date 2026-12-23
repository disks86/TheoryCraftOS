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

// Kernel-driven submission (AdrenoA8xx.md sections 9 and 10) against the CP model after a real hw_init: the exact A8xx packet sequence of one
// submit (pagetable switch with both SRAM clears and the status wait, statistics from RBBM_PERFCTR_CP[0] and CP_ALWAYS_ON_CONTEXT, IFPC markers,
// IB1LIST markers, CP_SCRATCH_GLOBAL[2], the BV and BR fences), the memstore fence and the CP_CACHE_FLUSH_TS retire through the interrupt handler,
// a second submit of the same context without the switch, system profiling, refusals, the in-flight limit, a dropped doorbell, out-of-memory,
// abandoning on recovery; with four rings the preemption trigger (record wptr, SMMU-info copy, keep-alive vote, the fenced registers and the
// control value), the CP_SW completion, the switch back to a higher-priority ring, a stuck switch, a lost fenced write, the 10 s watchdog; and
// several threads submitting while another retires.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAdrenoA8xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsGeneration.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxBoard;
using drivertest::FakeAdrenoA8xxCp;
namespace g = reg::gpu;
namespace cs = hardware::adreno_cs;
namespace gmu = hardware::adreno_gmu;
using Packet = FakeAdrenoA8xxCp::Packet;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
uint64_t le64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

struct Gpu {
  explicit Gpu(Chip chip, uint32_t rings, bool sysprof = false)
      : board(a8xx_chip(chip)), submitter(*board.hw, board.rig.aperture, board.rig.map, board.rig.time, board.arena, rings),
        interrupts(board.rig.aperture, board.rig.map) {
    // The RBBM interrupt registers are not banked (the model's A6) and RBBM_INT_CLEAR_CMD clears what it names.
    board.rig.gpu.unbanked = {g::kRbbmInt0Status, g::kRbbmIntClearCmd, g::kRbbmMiscStatus};
    board.cp->also_on_write = [this](uint32_t reg, uint32_t, uint32_t, uint32_t value) {
      if (reg == g::kRbbmIntClearCmd) board.rig.gpu.poke(g::kRbbmInt0Status, board.rig.gpu.peek(g::kRbbmInt0Status) & ~value);
    };
    up = board.bring_up(rings, sysprof) && submitter.start(board.buffers, PreemptConfig{}, sysprof);
    board.cp->clear_packets();
    board.rig.gpu.clear_log();
  }
  // The interrupt line: the fast routine, then the thread half.
  InterruptReport interrupt() {
    (void)interrupts.on_interrupt();
    return interrupts.service();
  }
  SubmitResult submit(uint32_t ring, uint32_t context, uint64_t ttbr0, std::vector<cs::SubmitCmd> cmds, bool preempt = false,
                      uint64_t cookie = 0) {
    SubmitRequest r;
    r.ring = ring;
    r.context_seqno = context;
    r.has_pagetable = true;
    r.ttbr0 = ttbr0;
    r.cmds = ArrayView<const cs::SubmitCmd>(cmds.data(), cmds.size());
    r.allow_preempt = preempt;
    r.cookie = cookie;
    return submitter.submit(r);
  }
  FakeAdrenoA8xxBoard board;
  AdrenoA8xxSubmitter submitter;
  AdrenoA8xxInterrupts interrupts;
  bool up = false;
};

std::vector<uint32_t> opcodes(const std::vector<Packet>& packets) {
  std::vector<uint32_t> out;
  for (const Packet& p : packets) out.push_back(p.type7 ? p.opcode : 0x1000 | p.reg);
  return out;
}
size_t count_reg(const std::vector<Packet>& packets, uint32_t reg) {
  size_t n = 0;
  for (const Packet& p : packets) n += !p.type7 && p.reg == reg;
  return n;
}

void test_constants() {
  // The shared emitter's A8xx CP registers are the A8xx document's.
  const cs::CpRegisters& cp = cs::cp_registers(cs::Generation::A8xx);
  CHECK(cp.scratch_base == g::kCpScratchGlobal.at(0));
  CHECK(cp.always_on_context == g::kCpAlwaysOnContext);
  CHECK(g::kRbbmPerfctrCp.at(0) == 0x1b0 && g::kRbbmPerfctrSramInitCmd == 0x449 && g::kRbbmSlicePerfctrSramInitCmd == 0x5e8 &&
        g::kRbbmPerfctrSramInitStatus == 0x19f);
  // Step 2 of the trigger: LEVEL 1, USES_GMEM, SKIP_SAVE_RESTORE, STOP.
  CHECK(preempt_control(PreemptConfig{}) == (1u << 6 | 1u << 8 | 1u << 9 | 1u));
  PreemptConfig plain;
  plain.level = 2;
  plain.uses_gmem = false;
  plain.skip_save_restore = false;
  CHECK(preempt_control(plain) == (2u << 6 | 1u));
  CHECK(kPreemptTimeoutUs == 10'000'000);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(SubmitStatus::Lost); ++s) CHECK(submit_status_name(static_cast<SubmitStatus>(s))[0] != '?');
}

void test_single_ring() {
  Gpu gpu(Chip::A830, 1);
  CHECK(gpu.up);
  const uint64_t ttbr0 = 0x0000'0012'3456'7000ull;
  const SubmitResult r = gpu.submit(0, 7, ttbr0, {{0x10000000, 64, cs::CmdType::Buffer}, {0x10002000, 32, cs::CmdType::Buffer}}, true, 0xc0de);
  CHECK(r.status == SubmitStatus::Ok && r.seqno == 1 && r.fence == 1 && r.doorbell && r.switched_table);
  const std::vector<Packet> p = gpu.board.cp->packets();
  CHECK(!gpu.board.cp->faulted());
  const uint32_t r4 = 0x1000;
  const std::vector<uint32_t> expected = {
      cs::op::kCpThreadControl,                                                    // 1 SYNC | BR
      cs::op::kCpWaitTimestamp, cs::op::kCpThreadControl, cs::op::kCpResetContextState, cs::op::kCpThreadControl, cs::op::kCpEventWrite7,
      cs::op::kCpThreadControl,                                                    // 2 switch, step 1
      r4 | g::kRbbmPerfctrSramInitCmd, r4 | g::kRbbmSlicePerfctrSramInitCmd,      //   step 2
      cs::op::kCpSmmuTableUpdate, cs::op::kCpMemWrite, cs::op::kCpThreadControl, cs::op::kCpEventWrite7, cs::op::kCpWaitRegMem,
      cs::op::kCpRegToMem, cs::op::kCpRegToMem,                                    // 4
      cs::op::kCpThreadControl, cs::op::kCpSetMarker, cs::op::kCpSetMarker,       // 5, 6, 7
      cs::op::kCpIndirectBuffer, cs::op::kCpIndirectBuffer,                        // 8
      cs::op::kCpSetMarker,                                                        // 9
      cs::op::kCpRegToMem, cs::op::kCpRegToMem,                                    // 10
      r4 | g::kCpScratchGlobal.at(2),                                              // 11
      cs::op::kCpThreadControl, cs::op::kCpEventWrite7, cs::op::kCpEventWrite7,   // 12
      cs::op::kCpThreadControl, cs::op::kCpEventWrite7,                            // 13
      cs::op::kCpThreadControl, cs::op::kCpWaitTimestamp, cs::op::kCpEventWrite7, // 14
      cs::op::kCpThreadControl, cs::op::kCpSetMarker};                            // 15
  CHECK(opcodes(p) == expected);
  if (opcodes(p) == expected) {
    CHECK(p[0].payload == std::vector<uint32_t>{cs::kThreadSync | cs::kThreadBr});
    CHECK(p[7].payload == std::vector<uint32_t>{1} && p[8].payload == std::vector<uint32_t>{1});
    CHECK(p[9].payload == std::vector<uint32_t>{0x34567000u, 0x12u, 0, 0});
    const uint64_t ttbr_slot = gpu.board.buffers.memptrs(0).address_of(cs::kMemptrsTtbr0);
    CHECK(p[10].payload == std::vector<uint32_t>{uint32_t(ttbr_slot), uint32_t(ttbr_slot >> 32), 0x34567000u, 0x12u, 7});
    CHECK(p[13].payload.size() >= 2 && p[13].payload[1] == g::kRbbmPerfctrSramInitStatus);
    CHECK((p[14].payload[0] & 0x3ffff) == g::kRbbmPerfctrCp.at(0) && (p[15].payload[0] & 0x3ffff) == g::kCpAlwaysOnContext);
    CHECK(p[16].payload == std::vector<uint32_t>{cs::kThreadBoth});
    CHECK(p[17].payload == std::vector<uint32_t>{0x101} && p[18].payload == std::vector<uint32_t>{0x00d} &&
          p[21].payload == std::vector<uint32_t>{0x00e});
    CHECK(p[19].payload == std::vector<uint32_t>{0x10000000, 0, 64} && p[20].payload == std::vector<uint32_t>{0x10002000, 0, 32});
    CHECK(p[24].payload == std::vector<uint32_t>{1});
    CHECK(p[25].payload == std::vector<uint32_t>{cs::kThreadBr} && p[28].payload == std::vector<uint32_t>{cs::kThreadBv});
    const uint64_t fence = gpu.board.buffers.memptrs(0).address_of(cs::kMemptrsFence);
    const uint64_t bv = gpu.board.buffers.memptrs(0).address_of(cs::kMemptrsBvFence);
    CHECK(p[29].payload == std::vector<uint32_t>{cs::event::kCacheClean | cs::kEvent7WriteEnabled, uint32_t(bv), uint32_t(bv >> 32), 1});
    CHECK(p[32].payload == std::vector<uint32_t>{cs::event::kCacheClean | cs::kEvent7WriteEnabled | cs::kEvent7Irq, uint32_t(fence),
                                                 uint32_t(fence >> 32), 1});
    CHECK(p[34].payload == std::vector<uint32_t>{0x100});
  }
  // The CP wrote the memstore: TTBR0 and the context, both fences, CP_SCRATCH_GLOBAL[2].
  cs::Memptrs& m = gpu.board.buffers.memptrs(0);
  CHECK(m.fence() == 1 && m.bv_fence() == 1 && m.ttbr0() == ttbr0 && m.context_id() == 7);
  CHECK(gpu.board.rig.gpu.peek(g::kCpScratchGlobal.at(2)) == 1);
  // The doorbell is a fenced write of CP_RB_WPTR on the global view.
  const auto wptr = gpu.board.rig.gpu.writes_to(g::kCpRbWptr);
  CHECK(wptr.size() == 1 && wptr[0].first == gpu.board.buffers.ring(0).committed() && wptr[0].second == 0);
  CHECK(!gpu.submitter.timeline(0).finished(1));
  // CP_CACHE_FLUSH_TS through the handler, then retire.
  const InterruptReport report = gpu.interrupt();
  CHECK(report.retire && !report.recovery);
  std::vector<uint64_t> cookies;
  CHECK(gpu.submitter.retire([&](uint64_t cookie, uint32_t ring, uint32_t seqno) {
    CHECK(ring == 0 && seqno == 1);
    cookies.push_back(cookie);
  }) == 1);
  CHECK(cookies == std::vector<uint64_t>{0xc0de});
  CHECK(gpu.submitter.timeline(0).wait(1, 0) == hardware::driver::FenceStatus::Done);
  CHECK(gpu.submitter.retire() == 0);

  // The same context again: no switch, a context-restore buffer skipped, IB targets never called.
  gpu.board.cp->clear_packets();
  const SubmitResult again = gpu.submit(0, 7, ttbr0,
                                        {{0x20000000, 8, cs::CmdType::ContextRestore}, {0x20001000, 8, cs::CmdType::Buffer},
                                         {0x20002000, 8, cs::CmdType::IbTarget}});
  CHECK(again.status == SubmitStatus::Ok && again.seqno == 2 && again.fence == 2 && !again.switched_table);
  const std::vector<Packet> q = gpu.board.cp->packets();
  size_t ibs = 0, tables = 0;
  for (const Packet& x : q) {
    ibs += x.type7 && x.opcode == cs::op::kCpIndirectBuffer;
    tables += x.type7 && x.opcode == cs::op::kCpSmmuTableUpdate;
  }
  CHECK(ibs == 1 && tables == 0 && count_reg(q, g::kRbbmPerfctrSramInitCmd) == 0);
  // Without IB1LIST markers (the queue does not allow preemption).
  size_t markers = 0;
  for (const Packet& x : q) markers += x.type7 && x.opcode == cs::op::kCpSetMarker;
  CHECK(markers == 2);
  // Another context switches again; a context-restore buffer is now called.
  gpu.board.cp->clear_packets();
  const SubmitResult other = gpu.submit(0, 8, ttbr0 + 0x1000, {{0x20000000, 8, cs::CmdType::ContextRestore}});
  CHECK(other.status == SubmitStatus::Ok && other.switched_table);
  ibs = 0;
  for (const Packet& x : gpu.board.cp->packets()) ibs += x.type7 && x.opcode == cs::op::kCpIndirectBuffer;
  CHECK(ibs == 1 && m.context_id() == 8);
  (void)gpu.interrupt();
  CHECK(gpu.submitter.retire() == 2 && gpu.submitter.timeline(0).finished(3));
  CHECK(gpu.board.rig.gpu.violations().empty() && gpu.board.rig.map.bad_accesses() == 0);
}

void test_unreadable_pagetable_and_sysprof() {
  // No page-table parameters: the switch is skipped even for a new context.
  {
    Gpu gpu(Chip::A840, 1);
    CHECK(gpu.up);
    const cs::SubmitCmd cmd{0x10000000, 16, cs::CmdType::Buffer};
    SubmitRequest r;
    r.context_seqno = 3;
    r.cmds = ArrayView<const cs::SubmitCmd>(&cmd, 1);
    const SubmitResult result = gpu.submitter.submit(r);
    CHECK(result.status == SubmitStatus::Ok && !result.switched_table);
    for (const Packet& p : gpu.board.cp->packets()) CHECK(!(p.type7 && p.opcode == cs::op::kCpSmmuTableUpdate));
  }
  // System profiling keeps the counters: no SRAM clears and no status wait in the switch.
  {
    Gpu gpu(Chip::A840, 1, true);
    CHECK(gpu.up);
    CHECK(gpu.submit(0, 3, 0x1000, {{0x10000000, 16, cs::CmdType::Buffer}}).status == SubmitStatus::Ok);
    const std::vector<Packet> p = gpu.board.cp->packets();
    CHECK(count_reg(p, g::kRbbmPerfctrSramInitCmd) == 0 && count_reg(p, g::kRbbmSlicePerfctrSramInitCmd) == 0);
    size_t waits = 0, tables = 0;
    for (const Packet& x : p) {
      waits += x.type7 && x.opcode == cs::op::kCpWaitRegMem;
      tables += x.type7 && x.opcode == cs::op::kCpSmmuTableUpdate;
    }
    CHECK(waits == 0 && tables == 1);
  }
}

void test_refusals() {
  Gpu gpu(Chip::A830, 1);
  CHECK(gpu.up);
  CHECK(gpu.submit(1, 1, 0, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::BadRequest);   // one ring only
  CHECK(gpu.submit(0, 0, 0, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::BadRequest);   // context 0
  CHECK(gpu.submit(0, 1, 0, {}).status == SubmitStatus::BadRequest);
  CHECK(gpu.submit(0, 1, 0, {{0x1000, 0, cs::CmdType::Buffer}}).status == SubmitStatus::BadRequest);   // an empty IB
  CHECK(gpu.submit(0, 1, 0, {{0x1002, 4, cs::CmdType::Buffer}}).status == SubmitStatus::BadRequest);   // misaligned
  CHECK(gpu.submit(0, 1, 0, {{0x1000, cs::kMaxIbDwords + 1, cs::CmdType::Buffer}}).status == SubmitStatus::BadRequest);
  CHECK(gpu.submitter.inflight(0) == 0 && gpu.board.cp->packets().empty() && gpu.board.rig.gpu.writes_to(g::kCpRbWptr).empty());
  CHECK(gpu.submitter.timeline(0).last_created() == 0);
  // A refused stream does not leave its context as the ring's last: the next submit of that context still switches.
  const SubmitResult ok = gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}});
  CHECK(ok.status == SubmitStatus::Ok && ok.seqno == 1 && ok.switched_table);
  // Stopped: nothing is accepted.
  gpu.submitter.stop();
  CHECK(!gpu.submitter.running());
  CHECK(gpu.submit(0, 1, 0, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::NotRunning);
  // start() refuses buffers with another ring count.
  AdrenoA8xxSubmitter four(*gpu.board.hw, gpu.board.rig.aperture, gpu.board.rig.map, gpu.board.rig.time, gpu.board.arena, 4);
  CHECK(!four.start(gpu.board.buffers, PreemptConfig{}, false) && !four.running());
}

void test_inflight_limit_and_abandon() {
  Gpu gpu(Chip::A830, 1);
  CHECK(gpu.up);
  gpu.board.cp->broken = true;   // the CP stops fetching: nothing completes
  for (uint32_t i = 0; i < cs::kMaxInflightPerRing; ++i) {
    const SubmitResult r = gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}}, false, 100 + i);
    CHECK(r.status == SubmitStatus::Ok && r.seqno == i + 1 && r.fence == i + 1);
  }
  CHECK(gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::Full);
  CHECK(gpu.submitter.inflight(0) == 8 && gpu.submitter.retire() == 0);
  uint64_t cookie = 0;
  uint32_t seqno = 0;
  CHECK(gpu.submitter.oldest(0, &cookie, &seqno) && cookie == 100 && seqno == 1);
  CHECK(gpu.submitter.timeline(0).wait(1, 1000) == hardware::driver::FenceStatus::TimedOut);
  // Recovery gives up on all of them: every fence fails, in order.
  std::vector<uint64_t> seen;
  CHECK(gpu.submitter.abandon([&](uint64_t c, uint32_t ring, uint32_t) {
    CHECK(ring == 0);
    seen.push_back(c);
  }) == 8);
  CHECK(seen.size() == 8 && seen.front() == 100 && seen.back() == 107);
  for (uint64_t f = 1; f <= 8; ++f) CHECK(gpu.submitter.timeline(0).wait(f, 0) == hardware::driver::FenceStatus::Failed);
  CHECK(gpu.submitter.inflight(0) == 0);
  // After a new hw_init the numbers carry on.
  gpu.board.cp->broken = false;
  CHECK(gpu.board.hw->start(gpu.board.input()).ok() && gpu.submitter.start(gpu.board.buffers, PreemptConfig{}, false));
  const SubmitResult next = gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}});
  CHECK(next.status == SubmitStatus::Ok && next.seqno == 9 && next.fence == 9 && next.switched_table);
  (void)gpu.interrupt();
  CHECK(gpu.submitter.retire() == 1 && gpu.submitter.timeline(0).wait(9, 0) == hardware::driver::FenceStatus::Done);
}

void test_doorbell_and_memory_failures() {
  {
    Gpu gpu(Chip::A830, 1);
    CHECK(gpu.up);
    gpu.board.rig.gmu_poke(gmu::reg::gmu::kGmuAhbFenceStatus, 1);   // every CP_RB_WPTR write is dropped
    const SubmitResult r = gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}});
    CHECK(r.status == SubmitStatus::Lost && r.fence == 1);
    // The submit is in flight (it is in the ring) and recovery fails it.
    CHECK(gpu.submitter.inflight(0) == 1 && gpu.submitter.abandon() == 1);
    CHECK(gpu.submitter.timeline(0).wait(1, 0) == hardware::driver::FenceStatus::Failed);
  }
  {
    Gpu gpu(Chip::A830, 1);
    CHECK(gpu.up);
    const uint64_t heap = gpu.board.arena.live_heap_allocations();
    gpu.board.arena.fail_after(0);
    const SubmitResult r = gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}});
    gpu.board.arena.clear_failures();
    CHECK(r.status == SubmitStatus::Stream && gpu.submitter.inflight(0) == 0 && gpu.board.cp->packets().empty());
    CHECK(gpu.board.arena.live_heap_allocations() == heap);
    const SubmitResult ok = gpu.submit(0, 1, 0x5000, {{0x1000, 4, cs::CmdType::Buffer}});
    CHECK(ok.status == SubmitStatus::Ok && ok.seqno == 1 && ok.switched_table);
  }
}

uint32_t gmu_writes_of(Gpu& gpu, uint32_t reg, uint32_t value) {
  uint32_t n = 0;
  for (uint64_t v : gpu.board.rig.gmu_writes(reg)) n += v == value;
  return n;
}

void test_preemption() {
  Gpu gpu(Chip::A830, 4);
  CHECK(gpu.up && gpu.submitter.current_ring() == 0 && gpu.submitter.preempt_state() == PreemptState::None);
  // Work on ring 2 while ring 0 is current: committed without a doorbell, then the trigger switches to ring 2.
  const SubmitResult r = gpu.submit(2, 5, 0x0000'0001'0000'0000ull, {{0x30000000, 16, cs::CmdType::Buffer}}, true, 22);
  CHECK(r.status == SubmitStatus::Ok && !r.doorbell && r.seqno == 1);
  CHECK(gpu.board.rig.gpu.writes_to(g::kCpRbWptr).empty());
  // The ring 2 stream carries the CP_SET_PSEUDO_REG / CP_SET_AMBLE block and the closing yield.
  const ByteView record = gpu.board.buffers.record(2);
  const ByteView info = gpu.board.buffers.smmu_info(2);
  // Trigger steps 2-6 (the model switched at once: C6).
  CHECK(le32(record.data() + kRecordWptrOffset) == gpu.board.buffers.ring(2).committed());
  CHECK(gpu.board.rig.gpu.writes_to(g::kCpContextSwitchSmmuInfo).back().first == uint32_t(gpu.board.buffers.smmu_info_address(2)));
  CHECK(gpu.board.rig.gpu.writes_to(g::kCpContextSwitchPrivNonSecureRestoreAddr).back().first == uint32_t(gpu.board.buffers.record_address(2)));
  const auto cntl = gpu.board.rig.gpu.writes_to(g::kCpContextSwitchCntl);
  CHECK(cntl.size() == 1 && cntl[0].first == preempt_control(PreemptConfig{}) && cntl[0].second == 0);
  CHECK(gmu_writes_of(gpu, g::kGmuPwrColPreemptKeepalive, 1) == 1);
  CHECK(gpu.submitter.preempt_state() == PreemptState::Triggered && gpu.submitter.next_ring() == 2 && gpu.board.cp->switches() == 1);
  CHECK(gpu.board.cp->current_base() == gpu.board.buffers.ring(2).gpu_address());
  // The register order of the trigger: the two addresses, then the control word.
  {
    const auto writes = gpu.board.rig.gpu.register_writes();
    size_t smmu = SIZE_MAX, restore = SIZE_MAX, control = SIZE_MAX;
    for (size_t i = 0; i < writes.size(); ++i) {
      if (writes[i].reg == g::kCpContextSwitchSmmuInfo && smmu == SIZE_MAX) smmu = i;
      if (writes[i].reg == g::kCpContextSwitchPrivNonSecureRestoreAddr && restore == SIZE_MAX) restore = i;
      if (writes[i].reg == g::kCpContextSwitchCntl) control = i;
    }
    CHECK(smmu < restore && restore < control && control != SIZE_MAX);
  }
  // The CP ran ring 2: its memstore has the switch's TTBR0 and context, and its fence.
  cs::Memptrs& m2 = gpu.board.buffers.memptrs(2);
  CHECK(m2.fence() == 1 && m2.ttbr0() == 0x0000'0001'0000'0000ull && m2.context_id() == 5);
  // CP_SW and CP_CACHE_FLUSH_TS.
  const InterruptReport report = gpu.interrupt();
  CHECK(report.preemption_done && report.retire);
  CHECK(gpu.submitter.preemption_done() == PreemptResult::Completed);
  CHECK(gpu.submitter.current_ring() == 2 && gpu.submitter.preempt_state() == PreemptState::None);
  CHECK(gmu_writes_of(gpu, g::kGmuPwrColPreemptKeepalive, 0) == 1);
  CHECK(gpu.board.rig.gpu.writes_to(g::kCpRbWptr).back().first == gpu.board.buffers.ring(2).committed());
  CHECK(gpu.submitter.retire() == 1 && gpu.submitter.timeline(2).finished(1));
  // A second switch of ring 2's work later copies the memstore's TTBR0 and context into ring 2's SMMU block.
  CHECK(le64(info.data() + kSmmuInfoTtbr0Offset) == gpu.board.space.ttbr());   // the first switch: nothing in the memstore yet
  // Ring 2 is current: its next submit rings the doorbell itself.
  const SubmitResult on2 = gpu.submit(2, 5, 0x0000'0001'0000'0000ull, {{0x30001000, 16, cs::CmdType::Buffer}});
  CHECK(on2.status == SubmitStatus::Ok && on2.doorbell && !on2.switched_table);
  (void)gpu.interrupt();
  CHECK(gpu.submitter.retire() == 1);
  // Work for ring 0 (higher priority): deferred, then the switch back.
  const SubmitResult on0 = gpu.submit(0, 9, 0x0000'0002'0000'0000ull, {{0x40000000, 16, cs::CmdType::Buffer}}, false, 0);
  CHECK(on0.status == SubmitStatus::Ok && !on0.doorbell && on0.seqno == 1);
  CHECK(gpu.board.cp->switches() == 2 && gpu.board.cp->current_base() == gpu.board.buffers.ring(0).gpu_address());
  CHECK(gpu.board.buffers.memptrs(0).fence() == 1);
  (void)gpu.interrupt();
  CHECK(gpu.submitter.preemption_done() == PreemptResult::Completed && gpu.submitter.current_ring() == 0);
  CHECK(gpu.submitter.retire() == 1 && gpu.submitter.timeline(0).finished(1));
  // Ring 2 now has a TTBR0 and context in its memstore; switching to it copies them into its block.
  const SubmitResult back2 = gpu.submit(2, 5, 0x0000'0001'0000'0000ull, {{0x30002000, 16, cs::CmdType::Buffer}});
  CHECK(back2.status == SubmitStatus::Ok && !back2.doorbell);
  CHECK(le64(info.data() + kSmmuInfoTtbr0Offset) == 0x0000'0001'0000'0000ull && le32(info.data() + kSmmuInfoContextIdrOffset) == 5);
  CHECK(le32(info.data()) == 0x241350d5 && le32(info.data() + 16) == kSmmuInfoInitialAsid);
  (void)gpu.interrupt();
  CHECK(gpu.submitter.preemption_done() == PreemptResult::Completed && gpu.submitter.current_ring() == 2);
  CHECK(gpu.submitter.retire() == 1);
  // A CP_SW with nothing in flight is spurious.
  CHECK(gpu.submitter.preemption_done() == PreemptResult::Spurious);
  // Nothing to switch to: the trigger only refreshes and goes back to NONE.
  CHECK(gpu.submitter.try_preempt() == PreemptResult::Idle && gpu.submitter.preempt_state() == PreemptState::None);
  CHECK(gpu.board.rig.gpu.violations().empty() && gpu.board.rig.map.bad_accesses() == 0 && !gpu.board.cp->faulted());
}

void test_preemption_failures() {
  // STOP still set at CP_SW: a failed switch, recovery.
  {
    Gpu gpu(Chip::A840, 4);
    CHECK(gpu.up);
    gpu.board.cp->switch_mode = FakeAdrenoA8xxCp::SwitchMode::Stuck;
    CHECK(gpu.submit(1, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::Ok);
    CHECK(gpu.submitter.preempt_state() == PreemptState::Triggered);
    const InterruptReport report = gpu.interrupt();
    CHECK(report.preemption_done);
    CHECK(gpu.submitter.preemption_done() == PreemptResult::Fault && gpu.submitter.preempt_state() == PreemptState::Faulted);
    CHECK(gpu.submitter.check_watchdog());
    CHECK(gpu.submitter.current_ring() == 0);
    // Further work waits for recovery: no doorbell, no trigger.
    const SubmitResult r = gpu.submit(0, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}});
    CHECK(r.status == SubmitStatus::Ok && !r.doorbell && gpu.submitter.try_preempt() == PreemptResult::Busy);
    // Recovery: abandon, hw_init, start again.
    CHECK(gpu.submitter.abandon() == 2);
    gpu.board.cp->switch_mode = FakeAdrenoA8xxCp::SwitchMode::Complete;
    CHECK(gpu.board.hw->start(gpu.board.input()).ok() && gpu.submitter.start(gpu.board.buffers, PreemptConfig{}, false));
    CHECK(gpu.submitter.preempt_state() == PreemptState::None && gpu.submitter.current_ring() == 0);
  }
  // The CP never answers: the watchdog fires after 10 s, not before.
  {
    Gpu gpu(Chip::A830, 2);
    CHECK(gpu.up);
    gpu.board.cp->switch_mode = FakeAdrenoA8xxCp::SwitchMode::Silent;
    CHECK(gpu.submit(1, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::Ok);
    CHECK(gpu.submitter.preempt_state() == PreemptState::Triggered);
    gpu.board.rig.time.advance(kPreemptTimeoutUs - 1);
    CHECK(!gpu.submitter.check_watchdog());
    gpu.board.rig.time.advance(1);
    CHECK(gpu.submitter.check_watchdog() && gpu.submitter.preempt_state() == PreemptState::Faulted);
  }
  // The context-switch registers' fenced writes are dropped: a fault at once.
  {
    Gpu gpu(Chip::A830, 2);
    CHECK(gpu.up);
    gpu.board.rig.gmu_poke(gmu::reg::gmu::kGmuAhbFenceStatus, 2);
    const SubmitResult r = gpu.submit(1, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}});
    CHECK(r.status == SubmitStatus::Ok && gpu.submitter.last_preempt() == PreemptResult::Fault);
    CHECK(gpu.submitter.preempt_state() == PreemptState::Faulted && gpu.board.rig.gpu.writes_to(g::kCpContextSwitchCntl).empty());
  }
  // A GPU that reads all-ones: STOP looks set.
  {
    Gpu gpu(Chip::A830, 2);
    CHECK(gpu.up);
    gpu.board.cp->switch_mode = FakeAdrenoA8xxCp::SwitchMode::Silent;
    CHECK(gpu.submit(1, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::Ok);
    gpu.board.rig.gpu.poke(g::kCpContextSwitchCntl, 0xffffffffu);
    CHECK(gpu.submitter.preemption_done() == PreemptResult::Fault);
  }
}

void test_preemption_sysprof_postamble() {
  Gpu gpu(Chip::A830, 2);
  CHECK(gpu.up && gpu.board.buffers.postamble_enabled());
  gpu.submitter.set_sysprof(true);
  CHECK(gpu.submit(1, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::Ok);
  CHECK(gpu.submitter.preempt_state() == PreemptState::Triggered && !gpu.board.buffers.postamble_enabled());
  (void)gpu.interrupt();
  CHECK(gpu.submitter.preemption_done() == PreemptResult::Completed);
  CHECK(gpu.submitter.retire() == 1);
  gpu.submitter.set_sysprof(false);
  CHECK(gpu.submit(0, 2, 0x1000, {{0x1000, 4, cs::CmdType::Buffer}}).status == SubmitStatus::Ok);
  CHECK(gpu.board.buffers.postamble_enabled());
}

void test_threads() {
  Gpu gpu(Chip::A830, 2);
  CHECK(gpu.up);
  constexpr int kThreads = 4, kEach = 40;
  std::atomic<int> done{0};
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> retired{0};
  std::thread retirer([&] {
    while (!stop.load()) {
      (void)gpu.interrupts.on_interrupt();
      (void)gpu.interrupts.service();
      // Unconditionally: the model's status bits are set and cleared by two threads without a common lock, so a bit can be lost; a CP_SW
      // without a switch in flight is only Spurious.
      (void)gpu.submitter.preemption_done();
      retired += gpu.submitter.retire();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        const uint32_t ring = static_cast<uint32_t>(t & 1);
        for (;;) {
          const SubmitResult r = gpu.submit(ring, 1 + t, 0x1000 * (t + 1), {{0x1000, 4, cs::CmdType::Buffer}});
          if (r.status == SubmitStatus::Ok) break;
          if (r.status != SubmitStatus::Full) {
            CHECK(r.status == SubmitStatus::Ok);
            break;
          }
          std::this_thread::yield();
        }
      }
      ++done;
    });
  }
  for (std::thread& t : threads) t.join();
  // Drain what is left (the last switch may still be finishing).
  for (int spin = 0; spin < 100000 && retired.load() < kThreads * kEach; ++spin) std::this_thread::yield();
  stop = true;
  retirer.join();
  for (int spin = 0; spin < 8; ++spin) {
    (void)gpu.interrupts.on_interrupt();
    (void)gpu.interrupts.service();
    (void)gpu.submitter.preemption_done();
    retired += gpu.submitter.retire();
    (void)gpu.submitter.try_preempt();
  }
  CHECK(done.load() == kThreads);
  CHECK(retired.load() == kThreads * kEach);
  CHECK(gpu.submitter.timeline(0).finished(kThreads / 2 * kEach) && gpu.submitter.timeline(1).finished(kThreads / 2 * kEach));
  CHECK(gpu.submitter.preempt_state() == PreemptState::None && !gpu.board.cp->faulted());
  CHECK(gpu.board.rig.gpu.violations().empty());
}

}  // namespace

int main() {
  test_constants();
  test_single_ring();
  test_unreadable_pagetable_and_sysprof();
  test_refusals();
  test_inflight_limit_and_abandon();
  test_doorbell_and_memory_failures();
  test_preemption();
  test_preemption_failures();
  test_preemption_sysprof_postamble();
  test_threads();
  if (g_failed != 0) {
    printf("AdrenoA8xxSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxSubmitTest: all passed\n");
  return 0;
}

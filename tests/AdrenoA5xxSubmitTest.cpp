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

// Host test of A5xx submission, retirement and preemption (docs/Hardware/Qualcomm/AdrenoA5xx.md 10, 15 "Hang detection and recovery"): the exact
// stream of a submit, the CP_WHERE_AM_I cadence and the skipping rules, fences and retire through the CP model, the doorbell rules, the
// preemption state machine (switch to a higher and to a lower ring, ABORT, the watchdog, a faulted completion, spurious CP_SW), one ring, the
// debug copy-into-ring mode, the recovery steps (blame, advance, resubmit), a stuck ring, memory running out at every allocation, abandoning.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeAdrenoA5xxRingCp.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxSubmit.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeAdrenoA5xxRingCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using adreno_cs::CmdType;
using adreno_cs::pkt4;
using adreno_cs::pkt7;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

struct Rig {
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu{"gpu", kSpace};
  FakeDriverTime time;
  FakeAdrenoA5xxRingCp model{gpu, map};
  AdrenoA5xxRings rings;
  const ChipInfo& info;
  AdrenoA5xxCp cp;
  AdrenoA5xxScheduler sched;
  explicit Rig(ChipKind kind, bool where_am_i = true)
      : info(chip(kind)), cp(gpu, arena, time, info, rings), sched(gpu, arena, time, cp, rings, where_am_i) {
    gpu.define(reg::byte(reg::kGpmuGeneral0)).reset_value(kGpmuRunning);
    CHECK(rings.create(arena, map, info, where_am_i) == RingsStatus::Ok);
    CHECK(start() == CpStatus::Ok);
  }
  ~Rig() {
    sched.abandon_all();
    CHECK(rings.release(map));
    CHECK_EQ(map.live(), 0);
  }
  CpStatus start() {
    CpStart p;
    p.pm4_address = 0x10000000;
    p.pfp_address = 0x10100000;
    sched.last_fences(p.last_fence);
    const CpStatus s = cp.start(p);
    sched.reset_after_init();
    return s;
  }
  uint32_t fence_of(uint32_t ring) { return sched.ring_fence(ring); }
  size_t wptr_writes() { return gpu.writes_to(reg::byte(reg::kCpRbWptr)).size(); }
  bool irq(uint32_t bit) { return (gpu.peek(reg::byte(reg::kRbbmInt0Status)) & bit) != 0; }
  void clear_irq() { gpu.poke(reg::byte(reg::kRbbmInt0Status), 0); }
};

A5xxCommand ib(uint64_t address, uint32_t dwords, CmdType type = CmdType::Buffer) {
  A5xxCommand c;
  c.address = address;
  c.dwords = dwords;
  c.type = type;
  return c;
}

A5xxSubmission on(uint32_t ring, const std::vector<A5xxCommand>& cmds, uint32_t context = 1) {
  A5xxSubmission s;
  s.ring = ring;
  s.context = context;
  s.commands = ArrayView<const A5xxCommand>(cmds.data(), cmds.size());
  return s;
}

std::vector<uint32_t> stream_of(const A5xxSubmitStream& p, bool* ok = nullptr) {
  DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  const bool r = emit_a5xx_submit(out, p);
  if (ok) *ok = r;
  return std::vector<uint32_t>(words.view().begin(), words.view().end());
}

// --- the stream ---

void test_stream_exact() {
  const adreno_cs::SubmitCmd cmds[] = {{0x1000'2000, 64, CmdType::Buffer}, {0x1'0000'4000, 8, CmdType::Buffer}};
  A5xxSubmitStream p;
  p.record = 0x0123'4567'8000;
  p.fence_address = 0x0200'0004;
  p.rptr_shadow = 0x0300'0000;
  p.where_am_i = true;
  p.seqno = 77;
  p.commands = ArrayView<const adreno_cs::SubmitCmd>(cmds, 2);
  const std::vector<uint32_t> expected = {
      pkt7(op::kCpPreemptEnableGlobal, 1), 2,
      pkt7(op::kCpSetProtectedMode, 1), 0,
      pkt4(reg::kCpContextSwitchSaveAddrLo, 2), 0x4567'8000, 0x0123,
      pkt7(op::kCpSetProtectedMode, 1), 1,
      pkt7(op::kCpPreemptEnableLocal, 1), 0,
      pkt7(op::kCpYieldEnable, 1), 2,
      pkt7(op::kCpIndirectBufferPfe, 3), 0x1000'2000, 0, 64,
      pkt7(op::kCpIndirectBufferPfe, 3), 0x4000, 1, 8,
      pkt7(op::kCpSetRenderMode, 5), 0, 0, 0, 0, 0,
      pkt7(op::kCpYieldEnable, 1), 1,
      pkt4(reg::kCpScratchReg + 2, 1), 77,
      pkt7(op::kCpEventWrite, 4), 0x8000'0004, 0x0200'0004, 0, 77,
      pkt7(op::kCpContextSwitchYield, 4), 0, 0, 1, 1,
  };
  bool ok = false;
  CHECK(stream_of(p, &ok) == expected);
  CHECK(ok);
  CHECK_EQ(reg::kCpContextSwitchSaveAddrLo, 0x083e);
  CHECK_EQ(reg::kCpScratchReg + 2, 0x0b7a);
}

size_t count_where(const std::vector<uint32_t>& words) {
  size_t n = 0;
  for (uint32_t w : words) n += w == pkt7(op::kCpWhereAmI, 2);
  return n;
}

void test_stream_cadence_and_skipping() {
  A5xxSubmitStream p;
  p.fence_address = 0x2000;
  p.rptr_shadow = 0x3000;
  p.where_am_i = true;
  // 33 buffers: one CP_WHERE_AM_I after the 32nd.
  std::vector<adreno_cs::SubmitCmd> many(33, adreno_cs::SubmitCmd{0x10000, 4, CmdType::Buffer});
  p.commands = ArrayView<const adreno_cs::SubmitCmd>(many.data(), many.size());
  std::vector<uint32_t> w = stream_of(p);
  CHECK_EQ(count_where(w), 1);
  // A leading IB target is skipped; the count is then 0, a multiple of 32: CP_WHERE_AM_I after it, before the first call.
  const adreno_cs::SubmitCmd lead[] = {{0x10000, 4, CmdType::IbTarget}, {0x20000, 4, CmdType::Buffer}};
  p.commands = ArrayView<const adreno_cs::SubmitCmd>(lead, 2);
  w = stream_of(p);
  CHECK_EQ(count_where(w), 1);
  size_t where = 0, call = 0;
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i] == pkt7(op::kCpWhereAmI, 2) && !where) where = i;
    if (w[i] == pkt7(op::kCpIndirectBufferPfe, 3) && !call) call = i;
  }
  CHECK(where != 0 && call != 0 && where < call);
  CHECK(w[call + 1] == 0x20000);   // the IB target is never called
  // Without CP_WHERE_AM_I in the microcode, or without a shadow: none.
  p.where_am_i = false;
  CHECK_EQ(count_where(stream_of(p)), 0);
  p.where_am_i = true;
  p.rptr_shadow = 0;
  CHECK_EQ(count_where(stream_of(p)), 0);
  // Context-restore buffers: called when another context ran last, skipped for the same context.
  const adreno_cs::SubmitCmd restore[] = {{0x40000, 4, CmdType::ContextRestore}, {0x50000, 4, CmdType::Buffer}};
  p.commands = ArrayView<const adreno_cs::SubmitCmd>(restore, 2);
  p.same_context = false;
  w = stream_of(p);
  size_t calls = 0;
  for (uint32_t x : w) calls += x == pkt7(op::kCpIndirectBufferPfe, 3);
  CHECK_EQ(calls, 2);
  p.same_context = true;
  w = stream_of(p);
  calls = 0;
  for (uint32_t x : w) calls += x == pkt7(op::kCpIndirectBufferPfe, 3);
  CHECK_EQ(calls, 1);
  // Buffers the CP cannot call.
  const adreno_cs::SubmitCmd bad[][1] = {{{0x1000, 0, CmdType::Buffer}}, {{0x1002, 4, CmdType::Buffer}}, {{0x1000, 1u << 20, CmdType::Buffer}}};
  for (const auto& b : bad) {
    p.commands = ArrayView<const adreno_cs::SubmitCmd>(b, 1);
    bool ok = true;
    (void)stream_of(p, &ok);
    CHECK(!ok);
  }
}

// --- submit and retire ---

void test_submit_and_retire_one_ring() {
  Rig rig(ChipKind::A510);
  CHECK_EQ(rig.rings.count(), 1);
  const size_t wptr_before = rig.wptr_writes();
  const std::vector<A5xxCommand> cmds = {ib(0x2000'0000, 16)};
  uint64_t fence = 0;
  CHECK(rig.sched.submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  CHECK_EQ(fence, 1);
  CHECK(rig.wptr_writes() == wptr_before + 1);   // the current ring, nothing in flight: the doorbell
  CHECK_EQ(rig.gpu.peek(reg::byte(reg::kCpScratchReg + 2)), 1);
  CHECK_EQ(rig.fence_of(0), 1);
  CHECK(rig.irq(FakeAdrenoA5xxRingCp::kCacheFlushTsBit));
  CHECK(rig.sched.inflight(0) == 1 && rig.sched.work_pending());
  CHECK(rig.sched.timeline(0).wait(fence, 0) == driver::FenceStatus::TimedOut);
  CHECK_EQ(rig.sched.on_fence_interrupt(), 1);
  CHECK(rig.sched.timeline(0).wait(fence, 0) == driver::FenceStatus::Done);
  CHECK(!rig.sched.work_pending());
  CHECK_EQ(rig.sched.last_completed(0), 1);
  // No preemption with one ring: CP_CONTEXT_SWITCH_CNTL is never written.
  CHECK(rig.gpu.writes_to(reg::byte(reg::kCpContextSwitchCntl)).empty());
  CHECK_EQ(rig.model.bad_headers, 0);
  CHECK_EQ(rig.model.faults, 0);
  // The IB call reached the CP with its address and size.
  const auto calls = rig.model.find(op::kCpIndirectBufferPfe);
  CHECK(calls.size() == 1 && calls[0]->payload[0] == 0x2000'0000 && calls[0]->payload[2] == 16);
}

void test_full_and_wrap_safe_retire() {
  Rig rig(ChipKind::A510);
  rig.model.stuck = true;   // nothing completes
  const std::vector<A5xxCommand> cmds = {ib(0x2000'0000, 4)};
  uint64_t fence = 0;
  for (uint32_t i = 0; i < kMaxInflight; ++i) CHECK(rig.sched.submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.sched.submit(on(0, cmds), &fence) == SubmitStatus::Full);   // an ordinary outcome
  CHECK_EQ(rig.sched.last_submitted(0), kMaxInflight);
  // The CP reports seqno 3: three retire, oldest first.
  rig.rings.memptrs(0).set_fence(3);
  CHECK_EQ(rig.sched.retire(), 3);
  CHECK(rig.sched.timeline(0).finished(3) && !rig.sched.timeline(0).finished(4));
  CHECK(rig.sched.submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  // A fence that moved backwards (a corrupt value) retires nothing.
  rig.rings.memptrs(0).set_fence(1);
  CHECK_EQ(rig.sched.retire(), 0);
}

void test_bad_arguments() {
  Rig rig(ChipKind::A530);
  uint64_t fence = 0;
  const std::vector<A5xxCommand> good = {ib(0x2000'0000, 4)};
  CHECK(rig.sched.submit(on(4, good), &fence) == SubmitStatus::BadRing);
  CHECK(rig.sched.submit(on(0, {}), &fence) == SubmitStatus::BadArgument);
  CHECK(rig.sched.submit(on(0, {ib(0x2000'0000, 0)}), &fence) == SubmitStatus::BadArgument);
  CHECK(rig.sched.submit(on(0, {ib(0x2000'0002, 4)}), &fence) == SubmitStatus::BadArgument);
  CHECK(rig.sched.submit(on(0, {ib(0x2000'0000, 1u << 20)}), &fence) == SubmitStatus::BadArgument);
  CHECK_EQ(rig.sched.last_submitted(0), 0);   // nothing taken
}

// --- preemption ---

void test_preemption_switches() {
  Rig rig(ChipKind::A530);
  CHECK_EQ(rig.rings.count(), 4);
  CHECK_EQ(rig.sched.current_ring(), 0);
  const std::vector<A5xxCommand> cmds = {ib(0x2000'0000, 4)};
  const size_t wptr_before = rig.wptr_writes();
  // A submit on ring 2 while ring 0 is current and idle: no doorbell for ring 2, a switch is triggered and the CP (stopped at the preemption-start
  // yield) switches at once.
  uint64_t fence = 0;
  CHECK(rig.sched.submit(on(2, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.wptr_writes() == wptr_before);
  CHECK(rig.sched.preemption_state() == PreemptState::Triggered);
  CHECK_EQ(rig.gpu.peek(reg::byte(reg::kCpContextSwitchRestoreAddrLo)) | rig.gpu.peek(reg::byte(reg::kCpContextSwitchRestoreAddrHi)) << 32,
           rig.rings.record_address(2));
  uint32_t record_wptr = 0;
  memcpy(&record_wptr, rig.rings.record_header(2).data() + record::kWptr, 4);
  CHECK_EQ(record_wptr, rig.rings.ring(2).committed());
  CHECK(rig.gpu.writes_to(reg::byte(reg::kCpContextSwitchCntl)).size() == 1);
  CHECK_EQ(rig.model.switches, 1);
  CHECK(rig.irq(FakeAdrenoA5xxRingCp::kCpSwBit));
  CHECK_EQ(rig.fence_of(2), 1);   // ring 2's submit ran after the switch
  // CP_SW: ring 2 becomes current, its WPTR is written, nothing else to switch to (ABORT then NONE).
  CHECK(rig.sched.on_preemption_interrupt());
  CHECK_EQ(rig.sched.current_ring(), 2);
  CHECK(rig.sched.preemption_state() == PreemptState::None);
  CHECK(rig.wptr_writes() > wptr_before);
  CHECK_EQ(rig.gpu.writes_to(reg::byte(reg::kCpRbWptr)).back(), rig.rings.ring(2).committed());
  CHECK_EQ(rig.sched.on_fence_interrupt(), 1);
  CHECK(rig.sched.timeline(2).wait(fence, 0) == driver::FenceStatus::Done);

  // A submit on ring 0 (higher priority) while ring 2 is current: switch back.
  rig.clear_irq();
  uint64_t fence0 = 0;
  CHECK(rig.sched.submit(on(0, cmds), &fence0) == SubmitStatus::Ok);
  CHECK(rig.sched.preemption_state() == PreemptState::Triggered);
  CHECK_EQ(rig.model.switches, 2);
  CHECK(rig.sched.on_preemption_interrupt());
  CHECK_EQ(rig.sched.current_ring(), 0);
  CHECK_EQ(rig.sched.on_fence_interrupt(), 1);
  CHECK(rig.sched.timeline(0).wait(fence0, 0) == driver::FenceStatus::Done);
  // A submit on the current ring with nothing else waiting: the doorbell, no switch (ABORT path).
  const size_t cntl = rig.gpu.writes_to(reg::byte(reg::kCpContextSwitchCntl)).size();
  CHECK(rig.sched.submit(on(0, cmds), &fence0) == SubmitStatus::Ok);
  CHECK(rig.gpu.writes_to(reg::byte(reg::kCpContextSwitchCntl)).size() == cntl);
  CHECK(rig.sched.preemption_state() == PreemptState::None);
  CHECK_EQ(rig.sched.on_fence_interrupt(), 1);
  CHECK_EQ(rig.model.bad_headers, 0);
  CHECK_EQ(rig.model.faults, 0);
}

void test_preemption_watchdog_and_doorbell_held() {
  Rig rig(ChipKind::A530);
  rig.model.ignore_switch = true;
  const std::vector<A5xxCommand> cmds = {ib(0x2000'0000, 4)};
  uint64_t fence = 0;
  CHECK(rig.sched.submit(on(1, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.sched.preemption_state() == PreemptState::Triggered);
  // While the switch is in flight, a submit on the current ring leaves CP_RB_WPTR alone.
  const size_t wptr = rig.wptr_writes();
  CHECK(rig.sched.submit(on(0, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.wptr_writes() == wptr);
  CHECK(!rig.sched.preemption_timed_out());
  rig.time.advance(kPreemptTimeoutUs - 1);
  CHECK(!rig.sched.preemption_timed_out());
  rig.time.advance(1);
  CHECK(rig.sched.preemption_timed_out());
  CHECK(rig.sched.preemption_state() == PreemptState::Faulted);
  CHECK(!rig.sched.preemption_timed_out());   // reported once
  // A late CP_SW in FAULTED is ignored.
  CHECK(rig.sched.on_preemption_interrupt());
  CHECK(rig.sched.preemption_state() == PreemptState::Faulted);
  // Recovery: a new init brings the state back to NONE.
  rig.model.ignore_switch = false;
  rig.model.power_cycle();
  CHECK(rig.start() == CpStatus::Ok);
  CHECK(rig.sched.preemption_state() == PreemptState::None);
  CHECK_EQ(rig.sched.current_ring(), 0);
}

void test_preemption_faulted_completion() {
  Rig rig(ChipKind::A540);
  rig.model.keep_cntl = true;
  const std::vector<A5xxCommand> cmds = {ib(0x2000'0000, 4)};
  uint64_t fence = 0;
  CHECK(rig.sched.submit(on(3, cmds), &fence) == SubmitStatus::Ok);
  CHECK(rig.sched.preemption_state() == PreemptState::Triggered);
  CHECK(!rig.sched.on_preemption_interrupt());   // CP_CONTEXT_SWITCH_CNTL not 0: recover
  CHECK(rig.sched.preemption_state() == PreemptState::Faulted);
  CHECK_EQ(rig.sched.current_ring(), 0);
}

void test_spurious_cp_sw() {
  Rig rig(ChipKind::A530);
  CHECK(rig.sched.on_preemption_interrupt());
  CHECK(rig.sched.preemption_state() == PreemptState::None);
  CHECK(rig.gpu.writes_to(reg::byte(reg::kCpContextSwitchCntl)).empty());
}

// --- debug copy into the ring ---

void test_copy_into_ring() {
  Rig rig(ChipKind::A510);
  const uint32_t contents[] = {pkt4(reg::kCpScratchReg + 6, 1), 0xC0FFEE};
  A5xxCommand c = ib(0x2000'0000, 2);
  c.contents = ArrayView<const uint32_t>(contents, 2);
  const std::vector<A5xxCommand> cmds = {c};
  A5xxSubmission s = on(0, cmds);
  s.copy_into_ring = true;
  uint64_t fence = 0;
  CHECK(rig.sched.submit(s, &fence) == SubmitStatus::Ok);
  CHECK(rig.sched.timeline(0).wait(fence, 0) == driver::FenceStatus::Done);   // the CPU wrote the fence and retired
  CHECK_EQ(rig.fence_of(0), 1);
  CHECK_EQ(rig.gpu.peek(reg::byte(reg::kCpScratchReg + 6)), 0xC0FFEE);
  CHECK(rig.model.find(op::kCpIndirectBufferPfe).empty());   // copied, not called
  CHECK(rig.model.find(op::kCpEventWrite).empty() || rig.model.find(op::kCpEventWrite).back()->payload.size() != 4);
  // contents that do not match the size, and copy mode on a ring the CP is not running.
  c.dwords = 3;
  const std::vector<A5xxCommand> wrong = {c};
  A5xxSubmission bad = on(0, wrong);
  bad.copy_into_ring = true;
  CHECK(rig.sched.submit(bad, &fence) == SubmitStatus::BadArgument);
  Rig four(ChipKind::A530);
  A5xxSubmission other = on(1, cmds);
  other.copy_into_ring = true;
  CHECK(four.sched.submit(other, &fence) == SubmitStatus::BadArgument);
  // The GPU does not go idle.
  rig.model.stuck = true;
  CHECK(rig.sched.submit(s, &fence) == SubmitStatus::NotIdle);
  CHECK_EQ(rig.sched.inflight(0), 1);   // in flight: recovery resubmits it
}

// --- recovery ---

void test_blame_and_resubmit() {
  Rig rig(ChipKind::A510);
  rig.model.stuck = true;
  const std::vector<A5xxCommand> a = {ib(0x2000'0000, 4)}, b = {ib(0x2100'0000, 4), ib(0x2200'0000, 8, CmdType::ContextRestore)}, c = {ib(0x2300'0000, 4)};
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(rig.sched.submit(on(0, a, 1), &f1) == SubmitStatus::Ok);
  CHECK(rig.sched.submit(on(0, b, 1), &f2) == SubmitStatus::Ok);   // same context: the restore buffer is skipped the first time
  CHECK(rig.sched.submit(on(0, c, 2), &f3) == SubmitStatus::Ok);
  // The hang: seqno 1 is blamed, the fence advanced to it.
  uint64_t blamed = 0;
  uint32_t seqno = 0;
  CHECK(rig.sched.blame_hung(0, &blamed, &seqno));
  CHECK(blamed == f1 && seqno == 1);
  CHECK_EQ(rig.fence_of(0), 1);
  // Power cycle and init again; retire; resubmit.
  rig.model.stuck = false;
  rig.model.power_cycle();
  rig.model.packets.clear();
  CHECK(rig.start() == CpStatus::Ok);
  CHECK_EQ(rig.fence_of(0), 1);   // not ahead of the last submitted seqno: kept
  CHECK_EQ(rig.sched.retire(), 1);
  CHECK(rig.sched.timeline(0).wait(f1, 0) == driver::FenceStatus::Failed);
  CHECK(rig.sched.resubmit() == SubmitStatus::Ok);
  CHECK_EQ(rig.fence_of(0), 3);
  // Resubmitted with their seqnos, and no context ran last: the context-restore buffer is called now.
  const auto calls = rig.model.find(op::kCpIndirectBufferPfe);
  CHECK(calls.size() == 3);
  CHECK(calls.size() == 3 && calls[0]->payload[0] == 0x2100'0000 && calls[1]->payload[0] == 0x2200'0000 && calls[2]->payload[0] == 0x2300'0000);
  CHECK_EQ(rig.sched.on_fence_interrupt(), 2);
  CHECK(rig.sched.timeline(0).wait(f2, 0) == driver::FenceStatus::Done);
  CHECK(rig.sched.timeline(0).wait(f3, 0) == driver::FenceStatus::Done);
  CHECK(!rig.sched.blame_hung(0));   // nothing in flight
}

void test_stuck_ring_and_abandon() {
  Rig rig(ChipKind::A510);
  rig.model.stuck = true;
  // A copied stream larger than the free space: the ring never drains, the submit is in flight and reported as hung after 1 s.
  std::vector<uint32_t> nops;
  for (uint32_t i = 0; i < 2100; ++i) {
    nops.push_back(pkt7(op::kCpNop, 3));
    nops.push_back(0), nops.push_back(0), nops.push_back(0);
  }
  A5xxCommand c = ib(0x2000'0000, static_cast<uint32_t>(nops.size()));
  c.contents = ArrayView<const uint32_t>(nops.data(), nops.size());
  const std::vector<A5xxCommand> cmds = {c};
  A5xxSubmission s = on(0, cmds);
  s.copy_into_ring = true;
  uint64_t fence = 0;
  const uint64_t waited = rig.time.total_delay_us();
  CHECK(rig.sched.submit(s, &fence) == SubmitStatus::Hung);
  CHECK(rig.time.total_delay_us() - waited >= adreno_cs::kRingWaitTimeoutUs);
  CHECK_EQ(rig.sched.inflight(0), 1);
  uint64_t other = 0;
  rig.model.stuck = true;
  rig.sched.abandon_all();
  CHECK(rig.sched.timeline(0).wait(fence, 0) == driver::FenceStatus::Failed);
  CHECK(!rig.sched.work_pending());
  (void)other;
}

void test_out_of_memory_everywhere() {
  Rig rig(ChipKind::A530);
  std::vector<A5xxCommand> cmds;
  for (uint32_t i = 0; i < 40; ++i) cmds.push_back(ib(0x2000'0000 + i * 0x1000, 4));
  // One submit first, so that the list of kept command buffers has its capacity (it is kept for reuse, not a leak).
  uint64_t first = 0;
  CHECK(rig.sched.submit(on(0, cmds), &first) == SubmitStatus::Ok);
  CHECK_EQ(rig.sched.on_fence_interrupt(), 1);
  for (uint32_t n = 0; n < 64; ++n) {
    const uint64_t heap = rig.arena.live_heap_allocations();
    rig.arena.fail_after(n);
    uint64_t fence = 0;
    const SubmitStatus s = rig.sched.submit(on(0, cmds), &fence);
    rig.arena.clear_failures();
    if (s == SubmitStatus::Ok) {
      CHECK(n > 0);
      break;
    }
    CHECK(s == SubmitStatus::OutOfMemory);
    CHECK_EQ(rig.sched.last_submitted(0), 1);   // no seqno taken, nothing kept
    CHECK_EQ(rig.arena.live_heap_allocations(), heap);
    CHECK(n < 63);
  }
  CHECK_EQ(rig.sched.last_submitted(0), 2);
  CHECK_EQ(rig.sched.on_fence_interrupt(), 1);
}

}  // namespace

int main() {
  test_stream_exact();
  test_stream_cadence_and_skipping();
  test_submit_and_retire_one_ring();
  test_full_and_wrap_safe_retire();
  test_bad_arguments();
  test_preemption_switches();
  test_preemption_watchdog_and_doorbell_held();
  test_preemption_faulted_completion();
  test_spurious_cp_sw();
  test_copy_into_ring();
  test_blame_and_resubmit();
  test_stuck_ring_and_abandon();
  test_out_of_memory_everywhere();
  if (g_failed) {
    printf("AdrenoA5xxSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxSubmitTest: all passed\n");
  return 0;
}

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

// Submission and preemption of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 10.3, 10.4, 10.6, 14.1): the packet
// sequence of a submit with and without the page-table switch, with one ring and with four, the fenced doorbell, retirement, the 8-in-flight
// limit, every failure (bad request, no memory at each allocation, a stuck CP, a lost doorbell, not started), the preemption trigger with its
// register writes, its completion, the STOP fault, the watchdog, the wake timeout and the re-check after completion, and submitters and a
// retirer running at once on several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxSubmit.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeA7xxPacket;
using drivertest::FakeAdrenoA7xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA702 = 0x07000200;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }
uint64_t last(const std::vector<uint64_t>& v) { return v.empty() ? ~uint64_t{0} : v.back(); }
namespace op = adreno_cs::op;
constexpr uint32_t kPkt4 = 0x10000;

struct Gpu {
  FakeAdrenoA7xx w;
  adreno_gmu::AdrenoGmuZap zap;
  AdrenoA7xxSubmitter submitter;
  adreno_cs::SubmitCmd cmd{0x0000'0002'0000'1000, 0x40, adreno_cs::CmdType::Buffer};

  Gpu(uint32_t chip_id, uint32_t rings) : w(chip_id), submitter(w.map, *w.identity.chip, w.buffers, w.time, w.heap) {
    if (w.buffers.allocate(w.memory, w.chip(), rings) != AdrenoA7xxKernelBuffers::Status::Ok) printf("allocate failed\n");
    if (zap.prepare(nullptr, *w.identity.gmu, adreno_gmu::ZapNode{}) != adreno_gmu::AdrenoGmuZap::Result::Ready) printf("zap failed\n");
    CpStartInput input;
    input.chip = w.identity.chip;
    input.gmu_chip = w.identity.gmu;
    input.buffers = &w.buffers;
    input.sqe_address = 0x0000'0001'0040'0000;
    input.zap = &zap;
    input.global_ttbr0 = 0x8000'0000;
    if (!run_cp_start(w.map, input, w.time, w.heap).ok()) printf("cp start failed\n");
    submitter.restart();
  }
  SubmitRequest request(uint32_t ring = 0, uint64_t ttbr0 = 0x0000'0001'2340'0000) {
    SubmitRequest r;
    r.ring = ring;
    r.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
    r.ttbr0 = ttbr0;
    r.asid = 5;
    r.context_seqno = 11;
    r.allow_preempt = true;
    r.cookie = 0xc0ffee;
    return r;
  }
};

const std::vector<uint32_t> kTableSwitch = {op::kCpWaitTimestamp, op::kCpThreadControl, op::kCpResetContextState, op::kCpThreadControl,
                                            op::kCpEventWrite, op::kCpThreadControl, kPkt4 | reg::gpu::kRbbmPerfctrSramInitCmd,
                                            op::kCpSmmuTableUpdate, op::kCpMemWrite, op::kCpThreadControl, op::kCpEventWrite,
                                            op::kCpWaitRegMem};

std::vector<uint32_t> submit_shape(bool table, bool rings) {
  std::vector<uint32_t> s = {op::kCpThreadControl};
  if (table) s.insert(s.end(), kTableSwitch.begin(), kTableSwitch.end());
  if (rings) s.insert(s.end(), {op::kCpSetPseudoReg, op::kCpSetAmble});
  s.insert(s.end(), {op::kCpRegToMem, op::kCpRegToMem, op::kCpThreadControl, op::kCpSetMarker});
  if (rings) s.push_back(op::kCpSetMarker);
  s.push_back(op::kCpIndirectBuffer);
  if (rings) s.push_back(op::kCpSetMarker);
  s.insert(s.end(), {op::kCpRegToMem, op::kCpRegToMem, kPkt4 | (reg::gpu::kCpScratch + 2), op::kCpThreadControl, op::kCpEventWrite,
                     op::kCpEventWrite, op::kCpThreadControl, op::kCpEventWrite7, op::kCpThreadControl, op::kCpWaitTimestamp,
                     op::kCpEventWrite7, op::kCpThreadControl, op::kCpSetMarker});
  if (rings) s.push_back(op::kCpContextSwitchYield);
  return s;
}

void dump(const std::vector<uint32_t>& got) {
  for (uint32_t v : got) printf(" %x", v);
  printf("\n");
}

// ------------------------------------------------------------------------------------------------------------------- one ring

void test_submit_one_ring() {
  using namespace reg::gpu;
  Gpu g(kA740, 1);
  FakeAdrenoA7xx& w = g.w;
  const uint32_t start = w.buffers.ring(0).committed();
  const uint32_t doorbells = w.wptr_writes;
  uint32_t seqno = 0;
  CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Ok);
  CHECK(seqno == 1);
  CHECK(w.wptr_writes == doorbells + 1);
  CHECK(last(w.gpu.writes_to(W(kCpRbWptr))) == w.buffers.ring(0).committed());
  const std::vector<uint32_t> shape = w.shape(0, start);
  CHECK(shape == submit_shape(true, false));
  if (shape != submit_shape(true, false)) dump(shape);

  const std::vector<FakeA7xxPacket> p = w.packets(0, start);
  const adreno_cs::Memptrs& m = w.buffers.memptrs(0);
  for (const FakeA7xxPacket& packet : p) {
    if (packet.decoded.is_opcode() && packet.decoded.opcode == op::kCpIndirectBuffer)
      CHECK(packet.payload == (std::vector<uint32_t>{0x00001000, 0x2, 0x40}));
    if (!packet.decoded.is_opcode() && packet.decoded.reg == kCpScratch + 2) CHECK(packet.payload == std::vector<uint32_t>{1});
    if (packet.decoded.is_opcode() && packet.decoded.opcode == op::kCpSmmuTableUpdate)
      CHECK(packet.payload == (std::vector<uint32_t>{0x23400000, 0x1 | 5u << 16, 0, 0}));
  }
  if (p.size() == shape.size() && p.size() > 30) {
    CHECK(p[0].payload == std::vector<uint32_t>{0x80000001});
    // The last EVENT_WRITE7 (10.3 step 15): CACHE_CLEAN with IRQ to memptrs.fence, the sequence number.
    const FakeA7xxPacket& fence = p[p.size() - 3];
    CHECK(fence.decoded.opcode == op::kCpEventWrite7);
    const uint64_t at = m.address_of(adreno_cs::kMemptrsFence);
    CHECK(fence.payload == (std::vector<uint32_t>{0x88000031, static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32), 1}));
    CHECK(p.back().payload == std::vector<uint32_t>{0x100});
  }
  CHECK(g.submitter.installed_ttbr0(0) == 0x0000'0001'2340'0000);

  // The same process again: no table switch.
  const uint32_t second = w.buffers.ring(0).committed();
  CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Ok);
  CHECK(seqno == 2);
  CHECK(w.shape(0, second) == submit_shape(false, false));
  // Another process: the switch again.
  const uint32_t third = w.buffers.ring(0).committed();
  CHECK(g.submitter.submit(g.request(0, 0x0000'0001'5550'0000), &seqno) == SubmitStatus::Ok);
  CHECK(w.shape(0, third) == submit_shape(true, false));
  if (w.shape(0, third) != submit_shape(true, false)) dump(w.shape(0, third));

  // Retirement: the CP wrote 2 to memptrs.fence.
  w.complete(0, 2);
  std::vector<uint32_t> retired;
  CHECK(g.submitter.retire([&](uint32_t ring, uint64_t cookie, uint32_t s) {
    CHECK(ring == 0 && cookie == 0xc0ffee);
    retired.push_back(s);
  }) == 2);
  CHECK(retired == (std::vector<uint32_t>{1, 2}));
  CHECK(g.submitter.schedule().inflight(0) == 1);
  // One ring: no preemption ever.
  CHECK(g.submitter.check_preemption() == PreemptOutcome::None);
  CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Ignored);
  CHECK(w.gpu.writes_to(W(kCpContextSwitchCntl)).empty());
}

void test_submit_limits() {
  Gpu g(kA740, 1);
  uint32_t seqno = 0;
  for (uint32_t i = 0; i < adreno_cs::kMaxInflightPerRing; ++i) CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Ok);
  const uint32_t committed = g.w.buffers.ring(0).committed();
  CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Full);
  CHECK(g.w.buffers.ring(0).committed() == committed);
  g.w.complete(0, 1);
  CHECK(g.submitter.retire([](uint32_t, uint64_t, uint32_t) {}) == 1);
  CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Ok);
  CHECK(seqno == 9);
}

void test_submit_failures() {
  using namespace reg::gpu;
  {
    Gpu g(kA740, 1);
    uint32_t seqno = 77;
    SubmitRequest r = g.request();
    r.ring = 1;
    CHECK(g.submitter.submit(r, &seqno) == SubmitStatus::BadRequest);
    r = g.request();
    r.cmds = ArrayView<const adreno_cs::SubmitCmd>();
    CHECK(g.submitter.submit(r, &seqno) == SubmitStatus::BadRequest);
    r = g.request();
    r.context_seqno = 0;
    CHECK(g.submitter.submit(r, &seqno) == SubmitStatus::BadRequest);
    CHECK(seqno == 77);
    CHECK(g.submitter.schedule().inflight(0) == 0);
  }
  {
    // Not started.
    FakeAdrenoA7xx w(kA740);
    CHECK(w.buffers.allocate(w.memory, w.chip(), 1) == AdrenoA7xxKernelBuffers::Status::Ok);
    AdrenoA7xxSubmitter submitter(w.map, *w.identity.chip, w.buffers, w.time, w.heap);
    adreno_cs::SubmitCmd cmd{0x1000, 4, adreno_cs::CmdType::Buffer};
    SubmitRequest r;
    r.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
    r.context_seqno = 1;
    uint32_t seqno = 0;
    CHECK(submitter.submit(r, &seqno) == SubmitStatus::NotStarted);
  }
  {
    // No memory for the stream, at every allocation it makes: nothing on the ring, nothing admitted.
    for (int64_t at = 0; at < 8; ++at) {
      Gpu g(kA740, 1);
      const uint32_t committed = g.w.buffers.ring(0).committed();
      const uint32_t doorbells = g.w.wptr_writes;
      g.w.heap.fail_at = at;
      g.w.heap.count = 0;
      uint32_t seqno = 0;
      const SubmitStatus status = g.submitter.submit(g.request(), &seqno);
      g.w.heap.fail_at = -1;
      if (status == SubmitStatus::Ok) break;   // past the last allocation
      CHECK(status == SubmitStatus::OutOfMemory);
      CHECK(g.w.buffers.ring(0).committed() == committed);
      CHECK(g.w.wptr_writes == doorbells);
      CHECK(g.submitter.schedule().inflight(0) == 0);
      CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Ok);
      CHECK(seqno == 1);
    }
  }
  {
    // The CP is stuck and the submit does not fit in the free space: a second later RingFull, nothing committed or admitted.
    Gpu g(kA740, 1);
    g.w.cp_stalled = true;
    std::vector<adreno_cs::SubmitCmd> cmds(2100, g.cmd);
    SubmitRequest r = g.request();
    r.cmds = ArrayView<const adreno_cs::SubmitCmd>(cmds.data(), cmds.size());
    const uint32_t committed = g.w.buffers.ring(0).committed();
    const uint64_t start = g.w.time.now_us();
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(r, &seqno) == SubmitStatus::RingFull);
    CHECK(g.w.time.now_us() - start >= 1'000'000);
    CHECK(g.w.buffers.ring(0).committed() == committed);
    CHECK(g.submitter.schedule().inflight(0) == 0);
  }
  {
    // The doorbell is lost: the submit is on the ring and in flight (recovery replays it).
    Gpu g(kA740, 1);
    g.w.gmu.define(g.w.g(reg::gmu::kGmuAhbFenceStatus)).reset_value(adreno_gmu::kFenceDroppedWrite);
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Doorbell);
    CHECK(g.submitter.schedule().inflight(0) == 1);
  }
  CHECK(submit_status_name(SubmitStatus::RingFull)[0] != 'u');
  CHECK(preempt_outcome_name(PreemptOutcome::WakeTimeout)[0] != 'u');
}

void test_submit_a702() {
  Gpu g(kA702, 1);
  const uint32_t start = g.w.buffers.ring(0).committed();
  uint32_t seqno = 0;
  CHECK(g.submitter.submit(g.request(), &seqno) == SubmitStatus::Ok);
  // The A6xx sequence: no CP_THREAD_CONTROL (one pipe), the indirect buffer, and the doorbell written directly.
  const std::vector<uint32_t> shape = g.w.shape(0, start);
  bool thread_control = false, ib = false;
  for (uint32_t v : shape) {
    thread_control |= v == op::kCpThreadControl;
    ib |= v == op::kCpIndirectBuffer;
  }
  CHECK(!thread_control);
  CHECK(ib);
  CHECK(last(g.w.gpu.writes_to(W(reg::gpu::kCpRbWptr))) == g.w.buffers.ring(0).committed());
}

// ------------------------------------------------------------------------------------------------------------------- preemption

void test_preemption_switch() {
  using namespace reg::gpu;
  Gpu g(kA740, 4);
  FakeAdrenoA7xx& w = g.w;
  CHECK(g.submitter.current_ring() == 0);
  // A submit on ring 0 (current) has the multi-ring sequence and rings the doorbell; nothing to switch to.
  uint32_t start = w.buffers.ring(0).committed();
  uint32_t seqno = 0;
  CHECK(g.submitter.submit(g.request(0), &seqno) == SubmitStatus::Ok);
  const std::vector<uint32_t> shape = w.shape(0, start);
  CHECK(shape == submit_shape(true, true));
  if (shape != submit_shape(true, true)) dump(shape);
  CHECK(g.submitter.preempt_state() == PreemptState::Idle);
  CHECK(w.gpu.writes_to(W(kCpContextSwitchCntl)).empty());

  // A submit on ring 2: only recorded, then the trigger (ring 0 is drained, ring 2 has work).
  const uint32_t doorbells = w.wptr_writes;
  w.gpu.clear_log();
  w.gmu.clear_log();
  const SubmitStatus st = g.submitter.submit(g.request(2, 0x0000'0001'7770'0000), &seqno);
  if (st != SubmitStatus::Ok) printf("status %s\n", submit_status_name(st));
  CHECK(st == SubmitStatus::Ok);
  CHECK(w.wptr_writes == doorbells);
  CHECK(g.submitter.preempt_state() == PreemptState::Triggered);
  const uint64_t info = w.buffers.smmu_info_address(2), record = w.buffers.record_address(2);
  CHECK(w.gpu.wrote_exactly({{W(kCpContextSwitchSmmuInfo), static_cast<uint32_t>(info)},
                             {W(kCpContextSwitchSmmuInfo + 1), static_cast<uint32_t>(info >> 32)},
                             {W(kCpContextSwitchPrivNonSecureRestoreAddr), static_cast<uint32_t>(record)},
                             {W(kCpContextSwitchPrivNonSecureRestoreAddr + 1), static_cast<uint32_t>(record >> 32)},
                             {W(kCpContextSwitchCntl), 0x341}}));
  CHECK(w.gmu.writes_to(w.g(w.map.set().preempt_keepalive)) == std::vector<uint64_t>{1});
  CHECK(w.qword(info + 8) == 0x0000'0001'7770'0000);
  CHECK(w.dword(info + 0x10) == 5);
  CHECK(w.dword(info + 0x14) == 11);
  CHECK(w.dword(record + 0x18) == w.buffers.ring(2).committed());
  // While the switch is in flight no other trigger and no doorbell.
  CHECK(g.submitter.check_preemption() == PreemptOutcome::None);
  CHECK(!g.submitter.preemption_watchdog_expired());

  // CP_SW: STOP is clear, ring 2 becomes current, its write pointer goes to CP_RB_WPTR, keepalive off.
  w.gpu.poke(W(kCpContextSwitchCntl), 0x340);
  w.cp_ring = 2;
  CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Completed);
  CHECK(g.submitter.current_ring() == 2);
  CHECK(g.submitter.preempt_state() == PreemptState::Idle);
  CHECK(w.gpu.writes_to(W(kCpRbWptr)) == std::vector<uint64_t>{w.buffers.ring(2).committed()});
  CHECK(w.gmu.writes_to(w.g(w.map.set().preempt_keepalive)) == (std::vector<uint64_t>{1, 0}));
  CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Ignored);

  // Back to ring 0 when it gets work (higher priority).
  CHECK(g.submitter.submit(g.request(0), &seqno) == SubmitStatus::Ok);
  CHECK(g.submitter.preempt_state() == PreemptState::Triggered);
  w.gpu.poke(W(kCpContextSwitchCntl), 0x340);
  w.cp_ring = 0;
  CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Completed);
  CHECK(g.submitter.current_ring() == 0);
  // Ring 0 current: its submits ring the doorbell directly.
  const uint32_t before = w.wptr_writes;
  CHECK(g.submitter.submit(g.request(0), &seqno) == SubmitStatus::Ok);
  CHECK(w.wptr_writes == before + 1);
}

void test_preemption_recheck() {
  using namespace reg::gpu;
  Gpu g(kA740, 4);
  FakeAdrenoA7xx& w = g.w;
  uint32_t seqno = 0;
  CHECK(g.submitter.submit(g.request(3), &seqno) == SubmitStatus::Ok);
  CHECK(g.submitter.preempt_state() == PreemptState::Triggered);
  // Ring 1 gets work during the switch to ring 3: skipped now, taken up at completion.
  CHECK(g.submitter.submit(g.request(1), &seqno) == SubmitStatus::Ok);
  CHECK(w.gpu.writes_to(W(kCpContextSwitchCntl)).size() == 1);
  w.gpu.poke(W(kCpContextSwitchCntl), 0x340);
  w.cp_stalled = true;   // ring 3 not consumed yet
  CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Completed);
  CHECK(g.submitter.current_ring() == 3);
  CHECK(g.submitter.preempt_state() == PreemptState::Triggered);
  CHECK(w.gpu.writes_to(W(kCpContextSwitchCntl)).size() == 2);
  const uint64_t record = w.buffers.record_address(1);
  CHECK(last(w.gpu.writes_to(W(kCpContextSwitchPrivNonSecureRestoreAddr))) == static_cast<uint32_t>(record));
}

void test_preemption_faults() {
  using namespace reg::gpu;
  {
    // STOP still set at CP_SW: faulted.
    Gpu g(kA740, 4);
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(g.request(1), &seqno) == SubmitStatus::Ok);
    CHECK(g.submitter.preempt_state() == PreemptState::Triggered);
    CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Failed);   // CNTL still reads 0x341
    CHECK(g.submitter.preempt_state() == PreemptState::Faulted);
    CHECK(g.submitter.current_ring() == 0);
    // Faulted: submits are recorded but nothing is triggered until restart().
    CHECK(g.submitter.submit(g.request(0), &seqno) == SubmitStatus::Ok);
    CHECK(g.submitter.check_preemption() == PreemptOutcome::None);
    g.submitter.restart();
    CHECK(g.submitter.preempt_state() == PreemptState::Idle);
    CHECK(g.submitter.installed_ttbr0(1) == 0);
  }
  {
    // The watchdog: not at 10 s minus 1 us, at 10 s.
    Gpu g(kA740, 4);
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(g.request(1), &seqno) == SubmitStatus::Ok);
    g.w.time.advance(kPreemptWatchdogUs - 1);
    CHECK(!g.submitter.preemption_watchdog_expired());
    g.w.time.advance(1);
    CHECK(g.submitter.preemption_watchdog_expired());
    CHECK(g.submitter.preempt_state() == PreemptState::Faulted);
    CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Ignored);
  }
  {
    // The GMU never wakes after the first fenced write: no further writes, keepalive back off.
    Gpu g(kA740, 4);
    g.w.gmu.define(g.w.g(g.w.map.set().rpmh_power_state)).reset_value(0x2);
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(g.request(1), &seqno) == SubmitStatus::Ok);
    CHECK(g.submitter.preempt_state() == PreemptState::Faulted);
    CHECK(g.w.gpu.writes_to(W(kCpContextSwitchPrivNonSecureRestoreAddr)).empty());
    CHECK(g.w.gpu.writes_to(W(kCpContextSwitchCntl)).empty());
    CHECK(g.w.gmu.writes_to(g.w.g(g.w.map.set().preempt_keepalive)) == (std::vector<uint64_t>{1, 0}));
  }
  {
    Gpu g(kA740, 4);
    g.w.gmu.define(g.w.g(reg::gmu::kGmuAhbFenceStatus)).reset_value(adreno_gmu::kFenceDroppedContextSwitch);
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(g.request(1), &seqno) == SubmitStatus::Ok);
    CHECK(g.submitter.preempt_state() == PreemptState::Faulted);
  }
  {
    // A lost WPTR write at completion is a fault.
    Gpu g(kA740, 4);
    uint32_t seqno = 0;
    CHECK(g.submitter.submit(g.request(1), &seqno) == SubmitStatus::Ok);
    g.w.gpu.poke(W(kCpContextSwitchCntl), 0x340);
    g.w.gmu.define(g.w.g(reg::gmu::kGmuAhbFenceStatus)).reset_value(adreno_gmu::kFenceDroppedWrite);
    CHECK(g.submitter.preemption_interrupt() == PreemptOutcome::Failed);
    CHECK(g.submitter.preempt_state() == PreemptState::Faulted);
  }
}

// ------------------------------------------------------------------------------------------------------------------- threads

void test_threads() {
  Gpu g(kA740, 1);
  constexpr uint32_t kThreads = 4, kEach = 50;
  std::atomic<uint32_t> retired{0};
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> errors{0};
  std::thread retirer([&] {
    while (!stop.load()) {
      g.w.complete(0, g.submitter.schedule().last_issued(0));
      retired += g.submitter.retire([](uint32_t, uint64_t, uint32_t) {});
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> submitters;
  for (uint32_t t = 0; t < kThreads; ++t) {
    submitters.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach;) {
        SubmitRequest r = g.request(0, 0x0000'0001'0000'0000 + uint64_t{t} * 0x10000);
        r.context_seqno = t + 1;
        uint32_t seqno = 0;
        const SubmitStatus status = g.submitter.submit(r, &seqno);
        if (status == SubmitStatus::Ok) {
          ++i;
        } else if (status == SubmitStatus::Full) {
          std::this_thread::yield();
        } else {
          ++errors;
          break;
        }
      }
    });
  }
  for (std::thread& t : submitters) t.join();
  while (retired.load() < kThreads * kEach && errors.load() == 0) std::this_thread::yield();
  stop = true;
  retirer.join();
  CHECK(errors.load() == 0);
  CHECK(retired.load() == kThreads * kEach);
  CHECK(g.submitter.schedule().last_issued(0) == kThreads * kEach);
  CHECK(g.submitter.schedule().inflight(0) == 0);
}

}  // namespace

int main() {
  test_submit_one_ring();
  test_submit_limits();
  test_submit_failures();
  test_submit_a702();
  test_preemption_switch();
  test_preemption_recheck();
  test_preemption_faults();
  test_threads();
  if (g_failed) {
    printf("AdrenoA7xxSubmitTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxSubmitTest: all passed\n");
  return 0;
}

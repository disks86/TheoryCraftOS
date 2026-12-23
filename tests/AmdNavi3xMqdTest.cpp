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

// Host test of the GC 11 queue descriptors and MES pipes (Navi3x.md 7.5, 10.3): the generated MQD layout against the document's
// offsets, the gfx and compute MQDs field by field for kernel, user, high-priority and MES pipe queues, every refusal (which must leave
// the MQD untouched), the direct HQD programming order, and the MES enable / disable / version / scheduler sequences.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
uint64_t at(reg::Reg r) { return reg::gc_byte(r); }
uint32_t select_value(uint32_t me, uint32_t pipe, uint32_t queue) { return pipe | me << 2 | queue << 8; }

void test_layout() {
  // Spot checks against the byte offsets of Navi3x.MesApi.md.
  CHECK(mqd::gfx::kDwords == 512 && mqd::compute::kDwords == 512 && mqd::sdma::kDwords == 128);
  CHECK(mqd::gfx::kCpMqdBaseAddr * 4 == 0x200 && mqd::gfx::kCpGfxHqdCntl * 4 == 0x244 && mqd::gfx::kFenceAddressLo * 4 == 0x7F8);
  CHECK(mqd::compute::kHeader == 0 && mqd::compute::kComputeMiscReserved * 4 == 0x80 && mqd::compute::kCpHqdPqControl * 4 == 0x244);
  CHECK(mqd::compute::kCpHqdEopControl * 4 == 0x29C && mqd::compute::kComputeStaticThreadMgmtSe4 * 4 == 0xB0);
}

GfxQueueSpec gfx_spec() {
  GfxQueueSpec s;
  s.mqd_gpu = 0x0000800000001000ull;
  s.ring_gpu = 0x0000800000100000ull;
  s.ring_bytes = 64 * 1024;
  s.rptr_report_gpu = 0x0000800000002004ull;
  s.wptr_poll_gpu = 0x0000800000002008ull;
  s.doorbell_slot = 0x116;
  s.csa_gpu = 0x0000800000300000ull;
  return s;
}

void test_gfx_mqd() {
  namespace m = mqd::gfx;
  std::vector<uint32_t> q(512, 0xCCCCCCCC);
  ArrayView<uint32_t> view(q.data(), q.size());
  GfxQueueSpec s = gfx_spec();
  CHECK(build_gfx_mqd(view, s) == MqdError::None);
  CHECK(q[m::kCpMqdBaseAddr] == 0x1000 && q[m::kCpMqdBaseAddrHi] == 0x8000);
  CHECK(q[m::kCpGfxMqdControl] == 0x100 && q[m::kCpGfxHqdVmid] == 0 && q[m::kCpGfxHqdQueuePriority] == 0);
  CHECK(q[m::kCpGfxHqdQuantum] == 0xA01);
  CHECK(q[m::kCpGfxHqdBase] == 0x00001000 && q[m::kCpGfxHqdBaseHi] == 0x80);   // 0x800000100000 >> 8
  CHECK(q[m::kCpGfxHqdRptrAddr] == 0x2004 && q[m::kCpGfxHqdRptrAddrHi] == 0x8000);
  CHECK(q[m::kCpRbWptrPollAddrLo] == 0x2008 && q[m::kCpRbWptrPollAddrHi] == 0x8000);
  // 64 KiB: RB_BUFSZ = log2(16384) - 1 = 13, RB_BLKSZ = 11, KMD_QUEUE.
  CHECK(q[m::kCpGfxHqdCntl] == (0x00A00000u | 13 | 11u << 8 | 1u << 29));
  CHECK(q[m::kCpRbDoorbellControl] == (0x116u << 2 | 1u << 30));
  CHECK(q[m::kCpGfxHqdActive] == 1 && q[m::kCpGfxHqdRptr] == 0 && q[m::kCpGfxHqdWptr] == 0);
  CHECK(q[m::kFwWorkAreaBaseLo] == 0x00300000 && q[m::kFwWorkAreaBaseHi] == 0x8000 && q[m::kShadowBaseLo] == 0);
  uint32_t stray = 0;
  for (uint32_t i = 0; i < 512; ++i) stray += q[i] == 0xCCCCCCCC;
  CHECK(stray == 0);   // zeroed first
  // A protected user queue at high priority, with shadow and fence.
  s.kernel_queue = false, s.tmz = true, s.high_priority = true, s.shadow_gpu = 0x123400, s.fence_gpu = 0x0000700000000040ull;
  CHECK(build_gfx_mqd(view, s) == MqdError::None);
  CHECK(q[m::kCpGfxHqdCntl] == (0x00A00000u | 13 | 11u << 8 | 1u << 15 | 1u << 7));
  CHECK(q[m::kCpGfxHqdQueuePriority] == 1 && q[m::kShadowBaseLo] == 0x123400 && q[m::kFenceAddressLo] == 0x40 && q[m::kFenceAddressHi] == 0x7000);

  // Refusals leave the buffer as it was.
  std::vector<uint32_t> before = q;
  auto refused = [&](GfxQueueSpec bad, MqdError want) { return build_gfx_mqd(view, bad) == want && q == before; };
  GfxQueueSpec b = gfx_spec();
  b.ring_bytes = 3000;
  CHECK(refused(b, MqdError::BadRing));
  b.ring_bytes = 16;
  CHECK(refused(b, MqdError::BadRing));
  b = gfx_spec(), b.ring_gpu += 0x80;
  CHECK(refused(b, MqdError::BadAddress));
  b = gfx_spec(), b.mqd_gpu = 1ull << 48;
  CHECK(refused(b, MqdError::BadAddress));
  b = gfx_spec(), b.wptr_poll_gpu |= 2;
  CHECK(refused(b, MqdError::BadAddress));
  b = gfx_spec(), b.fence_gpu = ~0ull;
  CHECK(refused(b, MqdError::BadAddress));
  b = gfx_spec(), b.doorbell_slot = 1u << 26;
  CHECK(refused(b, MqdError::BadDoorbell));
  CHECK(build_gfx_mqd(ArrayView<uint32_t>(q.data(), 511), gfx_spec()) == MqdError::TooSmall && q == before);
}

ComputeQueueSpec compute_spec() {
  ComputeQueueSpec s;
  s.mqd_gpu = 0x0000800000004000ull;
  s.ring_gpu = 0x0000800000200000ull;
  s.ring_bytes = 4096;
  s.eop_gpu = 0x0000800000005000ull;
  s.rptr_report_gpu = 0x0000800000006004ull;
  s.wptr_poll_gpu = 0x0000800000006008ull;
  s.doorbell_slot = 0x6;
  return s;
}

void test_compute_mqd() {
  namespace m = mqd::compute;
  std::vector<uint32_t> q(512, 0xCCCCCCCC);
  ArrayView<uint32_t> view(q.data(), q.size());
  ComputeQueueSpec s = compute_spec();
  CHECK(build_compute_mqd(view, s) == MqdError::None);
  CHECK(q[m::kHeader] == 0xC0310800 && q[m::kComputePipelinestatEnable] == 1 && q[m::kComputeMiscReserved] == 7);
  CHECK(q[m::kComputeStaticThreadMgmtSe0] == 0xFFFFFFFF && q[m::kComputeStaticThreadMgmtSe7] == 0xFFFFFFFF);
  CHECK(q[m::kCpHqdEopBaseAddrLo] == 0x50 && q[m::kCpHqdEopBaseAddrHi] == 0x80);   // 0x800000005000 >> 8
  CHECK(q[m::kCpHqdEopControl] == 8);    // EOP_SIZE = log2(512) - 1
  CHECK(q[m::kCpHqdPqDoorbellControl] == (0x6u << 2 | 1u << 30));
  CHECK(q[m::kCpMqdBaseAddrLo] == 0x4000 && q[m::kCpMqdBaseAddrHi] == 0x8000 && q[m::kCpMqdControl] == 0x100);
  CHECK(q[m::kCpHqdPqBaseLo] == 0x2000 && q[m::kCpHqdPqBaseHi] == 0x80);
  // 4 KiB: QUEUE_SIZE 9, RPTR_BLOCK_SIZE 9, UNORD_DISPATCH, PRIV_STATE, KMD_QUEUE; the default's PQ_EMPTY and MIN_AVAIL_SIZE stay.
  CHECK(q[m::kCpHqdPqControl] == (9u | 9u << 8 | 1u << 15 | 3u << 20 | 1u << 28 | 1u << 30 | 1u << 31));
  CHECK(q[m::kCpHqdPqRptrReportAddrLo] == 0x6004 && q[m::kCpHqdPqRptrReportAddrHi] == 0x8000);
  CHECK(q[m::kCpHqdPqWptrPollAddrLo] == 0x6008 && q[m::kCpHqdPqWptrPollAddrHi] == 0x8000);
  CHECK(q[m::kCpHqdPersistentState] == 0x0BE05501 && q[m::kCpHqdIbControl] == 0x00300000);
  CHECK(q[m::kCpHqdPipePriority] == 0 && q[m::kCpHqdQueuePriority] == 0);
  CHECK(q[m::kCpHqdQuantum] == (1u | 1u << 4 | 1u << 8) && q[m::kCpHqdActive] == 0 && q[m::kCpHqdPqWptrLo] == 0);
  // The high-priority kernel compute ring.
  s.high_priority = true, s.active = true;
  CHECK(build_compute_mqd(view, s) == MqdError::None);
  CHECK(q[m::kCpHqdPipePriority] == 2 && q[m::kCpHqdQueuePriority] == 15 && (q[m::kCpHqdPqControl] & 1u << 29) != 0 && q[m::kCpHqdActive] == 1);
  // A protected user queue with its own priorities and CU mask.
  s = compute_spec();
  s.kernel_queue = false, s.tmz = true, s.pipe_priority = 1, s.queue_priority = 7, s.cu_mask[2] = 0x0F;
  CHECK(build_compute_mqd(view, s) == MqdError::None);
  CHECK((q[m::kCpHqdPqControl] & (1u << 30 | 1u << 31)) == 0 && (q[m::kCpHqdPqControl] & 1u << 22) != 0);
  CHECK(q[m::kCpHqdPipePriority] == 1 && q[m::kCpHqdQueuePriority] == 7 && q[m::kComputeStaticThreadMgmtSe2] == 0x0F);
  // The MES pipe queue: 1024-byte ring, NO_UPDATE_RPTR, RPTR_BLOCK_SIZE 0, active, quantum and IQ timer at their defaults.
  s = compute_spec();
  s.ring_bytes = 1024, s.mes_pipe_queue = true, s.doorbell_slot = 0xB;
  CHECK(build_compute_mqd(view, s) == MqdError::None);
  CHECK(q[m::kCpHqdPqControl] == (7u | 1u << 15 | 3u << 20 | 1u << 27 | 1u << 28 | 1u << 30 | 1u << 31));
  CHECK(q[m::kCpHqdActive] == 1 && q[m::kCpHqdQuantum] == 0 && q[m::kCpHqdIqTimer] == 0 && q[m::kCpHqdIbControl] == 0x00300000);

  std::vector<uint32_t> before = q;
  auto refused = [&](ComputeQueueSpec bad, MqdError want) { return build_compute_mqd(view, bad) == want && q == before; };
  ComputeQueueSpec b = compute_spec();
  b.eop_bytes = 2000;
  CHECK(refused(b, MqdError::BadEop));
  b.eop_bytes = 4;
  CHECK(refused(b, MqdError::BadEop));
  b = compute_spec(), b.wptr_poll_gpu = 0x6004;   // needs 8-byte alignment
  CHECK(refused(b, MqdError::BadAddress));
  b = compute_spec(), b.eop_gpu += 0x10;
  CHECK(refused(b, MqdError::BadAddress));
  b = compute_spec(), b.ring_bytes = 0;
  CHECK(refused(b, MqdError::BadRing));
  b = compute_spec(), b.doorbell_slot = 0xFFFFFFFF;
  CHECK(refused(b, MqdError::BadDoorbell));
  CHECK(build_compute_mqd(ArrayView<uint32_t>(q.data(), 100), compute_spec()) == MqdError::TooSmall && q == before);
}

void test_program_hqd() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  std::vector<uint32_t> q(512);
  ComputeQueueSpec s = compute_spec();
  s.ring_bytes = 1024, s.mes_pipe_queue = true, s.doorbell_slot = 0xC;
  CHECK(build_compute_mqd(ArrayView<uint32_t>(q.data(), q.size()), s) == MqdError::None);
  mmio.poke(at(gc::CpHqdPqDoorbellControl::kRegister), 1u << 30);
  mmio.poke(at(gc::CpHqdVmid::kRegister), 0x0305);
  const ArrayView<const uint32_t> mqd(q.data(), q.size());
  CHECK(program_compute_hqd(g, 3, 1, 0, mqd) == LoadError::None);
  namespace m = mqd::compute;
  const uint64_t select = at(gc::GrbmGfxCntl::kRegister);
  CHECK(mmio.wrote_exactly({{select, select_value(3, 1, 0)},
                            {at(gc::CpHqdVmid::kRegister), 0x0300},
                            {at(gc::CpHqdPqDoorbellControl::kRegister), 0},
                            {at(gc::CpMqdBaseAddr::kRegister), 0x4000},
                            {at(gc::CpMqdBaseAddrHi::kRegister), 0x8000},
                            {at(gc::CpMqdControl::kRegister), 0},
                            {at(gc::CpHqdPqBase::kRegister), q[m::kCpHqdPqBaseLo]},
                            {at(gc::CpHqdPqBaseHi::kRegister), q[m::kCpHqdPqBaseHi]},
                            {at(gc::CpHqdPqRptrReportAddr::kRegister), 0x6004},
                            {at(gc::CpHqdPqRptrReportAddrHi::kRegister), 0x8000},
                            {at(gc::CpHqdPqControl::kRegister), q[m::kCpHqdPqControl]},
                            {at(gc::CpHqdPqWptrPollAddr::kRegister), 0x6008},
                            {at(gc::CpHqdPqWptrPollAddrHi::kRegister), 0x8000},
                            {at(gc::CpHqdPqDoorbellControl::kRegister), 0xCu << 2 | 1u << 30},
                            {at(gc::CpHqdPersistentState::kRegister), 0x0BE05501},
                            {at(gc::CpHqdActive::kRegister), 1},
                            {select, 0}}));
  const uint64_t writes = mmio.write_count();
  CHECK(program_compute_hqd(g, 4, 0, 0, mqd) == LoadError::NotApplicable && program_compute_hqd(g, 3, 4, 0, mqd) == LoadError::NotApplicable);
  CHECK(program_compute_hqd(g, 3, 0, 8, mqd) == LoadError::NotApplicable);
  CHECK(program_compute_hqd(g, 3, 0, 0, ArrayView<const uint32_t>(q.data(), 511)) == LoadError::NotApplicable && mmio.write_count() == writes);
  RegisterModel small("small", 0x1000);
  AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
  CHECK(program_compute_hqd(tiny, 3, 0, 0, mqd) == LoadError::Unreachable);
}

void test_mes() {
  const uint64_t cntl = at(gc::CpMesCntl::kRegister), select = at(gc::GrbmGfxCntl::kRegister);
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(cntl, 3u << 26 | 1);
    mes_disable(g);
    CHECK(mmio.peek(cntl) == (1u | 1u << 4 | 3u << 16 | 1u << 30));
  }
  {
    // Scheduler and KIQ pipes with an event log.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(cntl, 1u << 30);
    MesPipeStart sched{0x0000000123456780ull}, kiq{0x0000000200000000ull};
    MesEventLog log{0x0000800000000000ull, 0x4000};
    CHECK(mes_enable(g, time, sched, &kiq, &log) == LoadError::None);
    CHECK(mmio.wrote_exactly({{at(gc::CpMesMscratchLo::kRegister), 0x4000},
                              {at(gc::CpMesMscratchHi::kRegister), 0x8000},
                              {cntl, 1u << 30 | 3u << 16},
                              {select, select_value(3, 0, 0)},
                              {at(gc::CpMesPrgrmCntrStart::kRegister), 0x48D159E0},
                              {at(gc::CpMesPrgrmCntrStartHi::kRegister), 0},
                              {select, select_value(3, 1, 0)},
                              {at(gc::CpMesPrgrmCntrStart::kRegister), 0x80000000},
                              {at(gc::CpMesPrgrmCntrStartHi::kRegister), 0},
                              {select, 0},
                              {cntl, 3u << 26}}));
    CHECK(time.total_delay_us() == kMesStartWaitUs);
  }
  {
    // Scheduler alone, no log; then the refusals (misaligned start, a log that wraps) write nothing.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    CHECK(mes_enable(g, time, MesPipeStart{0x1000}, nullptr) == LoadError::None);
    CHECK(mmio.peek(cntl) == 1u << 26 && mmio.writes_to(cntl).size() == 2 && mmio.writes_to(cntl)[0] == 1u << 16);
    const uint64_t writes = mmio.write_count();
    CHECK(mes_enable(g, time, MesPipeStart{0x1002}, nullptr) == LoadError::BadImage);
    MesEventLog wrap{~0ull - 4, 0x100};
    CHECK(mes_enable(g, time, MesPipeStart{0x1000}, nullptr, &wrap) == LoadError::BadImage && mmio.write_count() == writes);
  }
  {
    // Direct load: halt, both pipes' images, then enable.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    const uint64_t code[2] = {0x0000800000010000ull, 0x0000800000020000ull}, data[2] = {0x0000800000030000ull, 0x0000800000040000ull};
    MesPipeStart sched{0}, kiq{0x100};
    CHECK(mes_direct_load_and_enable(g, time, code, data, sched, &kiq) == LoadError::None);
    const std::vector<uint64_t> ic = mmio.writes_to(at(gc::CpMesIcBaseLo::kRegister));
    CHECK(ic.size() == 2 && ic[0] == 0x10000 && ic[1] == 0x20000);
    CHECK(mmio.wrote_in_order({{cntl, 1u << 4 | 3u << 16 | 1u << 30}, {at(gc::CpMesIcBaseLo::kRegister), 0x10000},
                               {at(gc::CpMesIcBaseLo::kRegister), 0x20000}, {cntl, 3u << 26}}));
  }
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    CHECK(scheduler_byte(3, 1, 0) == 0xE8 && scheduler_byte(1, 0, 0) == 0xA0);
    mmio.poke(at(gc::RlcCpSchedulers::kRegister), 0xFFFF0000);
    set_kiq_scheduler(g, true);
    CHECK(mmio.peek(at(gc::RlcCpSchedulers::kRegister)) == 0xFFFFE800);
    set_kiq_scheduler(g, false, 2, 1);
    CHECK(mmio.peek(at(gc::RlcCpSchedulers::kRegister)) == 0xFFFFE8B1);
    mmio.poke(at(gc::CpMesGp3Lo::kRegister), 0x3405B06E);
    const hardware::amd_core::MesVersion v = read_mes_version(g, 0);
    CHECK(v.scheduler == 0x06E && v.api == 0x05B && v.feature_level == 0x34 && mmio.peek(at(gc::GrbmGfxCntl::kRegister)) == 0);
    CHECK(mmio.writes_to(at(gc::GrbmGfxCntl::kRegister))[0] == select_value(3, 0, 0));
  }
  CHECK(mqd_error_name(MqdError::BadEop)[0] != '\0');
}

}  // namespace

int main() {
  test_layout();
  test_gfx_mqd();
  test_compute_mqd();
  test_program_hqd();
  test_mes();
  if (g_failed) {
    printf("AmdNavi3xMqdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xMqdTest: all passed\n");
  return 0;
}

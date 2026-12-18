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

// The self-test of user queues (AmdGfx11Rings::test_user_queues): two processes' address spaces and compute queues through the MES, driven the
// way a program drives its own queue (packets in its ring at its own addresses, the write pointer in its memory, then its doorbell).
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11RingsDetail.hpp"

namespace hardware {

namespace {
using namespace gfx11;
// The test's pages (one carve-out block): each process's ring, control page (read pointer, write pointer, fence, ring-test target), EOP buffer,
// IB and output; one shader page both processes map; the page the first process's output is moved to.
constexpr uint32_t kRingBytes = 8 * 1024;
constexpr uint64_t kPage = 4096;
constexpr uint64_t kRingPage[2] = {0, 2}, kControlPage[2] = {4, 5}, kEopPage[2] = {6, 7}, kIbPage[2] = {8, 9}, kShaderPage = 10,
                   kOutputPage[2] = {11, 12}, kMovedOutputPage = 13, kTestPages = 14;
constexpr uint64_t kRptr = 0, kWptr = 8, kFence = 16, kTarget = 24;   // in the control page
// The addresses both processes use, spread so the walk goes through different entries at every level.
constexpr uint64_t kRingVa = 0x0000000000100000ull, kControlVa = 0x0000000040200000ull, kEopVa = 0x0000008000300000ull,
                   kIbVa = 0x0000100000400000ull, kShaderVa = 0x00007F1234500000ull, kOutputVa = 0x0000400000600000ull,
                   kUnmappedVa = 0x0000200000700000ull;
// Doorbells for the two queues (dword index in the doorbell page, 64 bits each), inside the MEC's range and clear of the kernel's.
constexpr uint32_t kUserDoorbell[2] = {0x40, 0x42};
constexpr uint32_t kPasid[2] = {0x101, 0x102};
constexpr uint32_t kSeed[2] = {0x11110001u, 0x22220002u}, kMovedSeed = 0x33330003u, kFaultSeed = 0x44440004u,
                   kAfterSeed = 0x55550005u;
// How long the faulting queue is given to reach its fence anyway, once the fault is recorded.
constexpr uint64_t kFaultFenceUs = 10000;
constexpr uint32_t value_for(uint32_t g, uint32_t seed) { return g * AmdGfx11Rings::kDispatchMultiplier ^ seed; }
constexpr uint32_t kOutputs = AmdGfx11Rings::kDispatchGroups * AmdGfx11Rings::kDispatchThreads;
static_assert(kOutputs * 4 <= kPage, "a dispatch's output fits a page");
static_assert(kTestPages * kPage <= 64 * 1024, "the test's pages");
}  // namespace

void AmdGfx11Rings::dump_user_queues(UserQueueReport* r) {
  // (gfx_v11_0's debug dump of the compute HQDs: each queue selected in turn.)
  r->hqds = 0;
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    for (uint32_t queue = 0; queue < 8; ++queue) {
      select(1, pipe, queue, 0);
      if (!(read(kCpHqdActive) & 1) || r->hqds >= sizeof(r->hqd) / sizeof(r->hqd[0])) continue;
      UserQueueReport::Hqd& h = r->hqd[r->hqds++];
      h.pipe = pipe;
      h.queue = queue;
      h.vmid = read(kCpHqdVmid);
      h.doorbell = read(kCpHqdPqDoorbellControl);
      h.control = read(kCpHqdPqControl);
      h.rptr = read(kCpHqdPqRptr);
      h.wptr = read(kCpHqdPqWptrLo);
      h.base_lo = read(kCpHqdPqBase);
      h.mqd_lo = read(kCpMqdBaseAddr);
    }
  }
  select(0, 0, 0, 0);
  for (uint32_t v = 0; v < 8; ++v) {
    const Reg lo_reg{kGcvmContext0Base.segment, kGcvmContext0Base.offset + (8 + v) * 2};
    const Reg hi_reg{kGcvmContext0Base.segment, kGcvmContext0Base.offset + (8 + v) * 2 + 1};
    r->vmid_table[v] = uint64_t{read(hi_reg)} << 32 | read(lo_reg);
  }
  r->fault_status = read(kGcvmFaultStatus);
  r->fault_addr_lo = read(kGcvmFaultAddrLo);
  r->fault_addr_hi = read(kGcvmFaultAddrHi);
  r->fault_vmid = (r->fault_status >> 20) & 0xF;
}

AmdGfx11Rings::Error AmdGfx11Rings::test_user_queues(AmdCarvePagePool& pool, AmdTlbFlusher& hubs, UserQueueReport* r) {
  *r = UserQueueReport{};
  if (!mes_on_ || !compute_on_ || !pool.valid()) [[unlikely]] return Error::BadState;
  if (!doorbells_.valid()) {   // (a user queue moves only on its doorbell)
    r->step = UserStep::NoDoorbells;
    return Error::BadState;
  }
  const uint64_t began = now();
  auto fail = [&](UserStep step, Error e) {
    r->step = step;
    r->grbm_status = read(kGrbmStatus);
    r->cp_stat = read(kCpStat);
    r->microseconds = now() - began;
    return e;
  };
  if (!allocate_page(user_memory_, kTestPages * kPage)) [[unlikely]] return fail(UserStep::Memory, Error::NoMemory);
  auto page = [&](uint64_t n, uint64_t count = 1) { return user_memory_.sub(n * kPage, count * kPage); };
  uint64_t offset = 0;
  for (uint32_t dword : kTestShader) {
    memory_.write32(page(kShaderPage), offset, dword);
    offset += 4;
  }

  // Everything a process holds; given back whatever happens.
  struct Process {
    AmdGpuVm vm;
    UserProcess p;
    UserQueue q;
    AmdCarveOut::Block mqd, gang;
    uint64_t wptr = 0;   // dwords written to its ring
    uint32_t sequence = 0;
  };
  Process procs[2];
  auto snapshot = [&] {
    if (procs[0].mqd.valid()) {
      r->mqd_active = memory_.read32(procs[0].mqd, ComputeMqd::kActive * 4);
      r->mqd_vmid = memory_.read32(procs[0].mqd, ComputeMqd::kVmid * 4);
      r->mqd_rptr = memory_.read32(procs[0].mqd, ComputeMqd::kPqRptr * 4);
      r->mqd_doorbell = memory_.read32(procs[0].mqd, ComputeMqd::kDoorbellControl * 4);
    }
    for (uint32_t i = 0; i < 2; ++i) {
      r->rptr_written[i] = memory_.read32(page(kControlPage[i]), kRptr);
      r->wptr_written[i] = memory_.read32(page(kControlPage[i]), kWptr);
    }
  };
  auto release = [&] {
    for (Process& x : procs) {
      if (x.q.mapped) (void)remove_user_queue(&x.q, &r->mes);
      x.vm.destroy();
      const AmdCarveOut::Block* pages[] = {&x.p.context, &x.mqd, &x.gang};
      for (const AmdCarveOut::Block* b : pages) {
        if (b->valid()) (void)pool.give_back(*b);
      }
    }
  };
  // A failure: what the hardware shows is read while the queues are still there, then everything is given back.
  auto give_up = [&](UserStep step, Error e) {
    snapshot();
    if (step != UserStep::Fault) dump_user_queues(r);
    release();
    return fail(step, e);
  };

  // The address spaces: each process's own ring, control page, EOP buffer, IB and output; the shared shader, read and executed only.
  using Access = AmdGpuVm::Access;
  constexpr Access kData{true, true, false, AmdGpuVm::Mtype::Uncached};
  // The CP (client CPF) reaches a ring, an IB and the EOP buffer as instructions: their pages must be executable. On the Framework Desktop a ring
  // mapped without EXECUTABLE faulted at its first fetch, and an EOP buffer without it at the first RELEASE_MEM (PERMISSION_FAULTS 0x8 both
  // times). The write-pointer page and the shader's output need no EXECUTABLE. (Mesa maps every buffer readable, writable and executable.)
  constexpr Access kCommands{true, true, true, AmdGpuVm::Mtype::Uncached};
  constexpr Access kCode{true, false, true, AmdGpuVm::Mtype::NonCoherent};
  for (uint32_t i = 0; i < 2; ++i) {
    Process& x = procs[i];
    r->pasid[i] = kPasid[i];
    r->doorbell[i] = kUserDoorbell[i];
    if (x.vm.create(pool) != AmdGpuVm::Error::None) [[unlikely]] {
      return give_up(UserStep::AddressSpace, Error::NoMemory);
    }
    const bool mapped = x.vm.map(kRingVa, page(kRingPage[i], 2), 0, kRingBytes, kCommands) == AmdGpuVm::Error::None &&
                        x.vm.map(kControlVa, page(kControlPage[i]), 0, kPage, kData) == AmdGpuVm::Error::None &&
                        x.vm.map(kEopVa, page(kEopPage[i]), 0, kPage, kCommands) == AmdGpuVm::Error::None &&
                        x.vm.map(kIbVa, page(kIbPage[i]), 0, kPage, kCommands) == AmdGpuVm::Error::None &&
                        x.vm.map(kShaderVa, page(kShaderPage), 0, kPage, kCode) == AmdGpuVm::Error::None &&
                        x.vm.map(kOutputVa, page(kOutputPage[i]), 0, kPage, kData) == AmdGpuVm::Error::None;
    r->tables[i] = x.vm.tables();
    x.p.pasid = kPasid[i];
    x.p.page_table = x.vm.root_pde();
    x.p.context = pool.take();
    x.mqd = pool.take();
    x.gang = pool.take();
    if (!mapped || !x.p.context.valid() || !x.mqd.valid() || !x.gang.valid()) [[unlikely]] {
      return give_up(UserStep::AddressSpace, Error::NoMemory);
    }
    memory_.fill(page(kRingPage[i], 2), 0, kRingBytes, 0);
    memory_.fill(page(kControlPage[i]), 0, kPage, 0);
    UserQueueSpec spec;
    spec.ring_va = kRingVa;
    spec.ring_bytes = kRingBytes;
    spec.rptr_va = kControlVa + kRptr;
    spec.wptr_va = kControlVa + kWptr;
    spec.wptr_mc = page(kControlPage[i]).mc + kWptr;
    spec.eop_va = kEopVa;
    spec.doorbell = kUserDoorbell[i];
    if (add_user_compute_queue(x.p, spec, x.mqd, x.gang, &x.q, &r->mes) != Error::None) [[unlikely]] {
      return give_up(UserStep::AddQueue, Error::Timeout);
    }
  }

  // The program's side: packets into its ring, padded to the fetch size, its write pointer into its memory, then its doorbell.
  auto emit_to = [&](uint32_t i, uint32_t dword) {
    memory_.write32(page(kRingPage[i], 2), (procs[i].wptr & (kRingBytes / 4 - 1)) * 4, dword);
    ++procs[i].wptr;
  };
  auto submit = [&](uint32_t i) {
    while (procs[i].wptr & 0xFF) emit_to(i, kGfxNop);
    memory_.write32(page(kControlPage[i]), kWptr, lo(procs[i].wptr));
    memory_.write32(page(kControlPage[i]), kWptr + 4, hi(procs[i].wptr));
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    (void)ring_doorbell(kUserDoorbell[i], procs[i].wptr);
  };
  auto control = [&](uint32_t i, uint64_t at) { return memory_.read32(page(kControlPage[i]), at); };
  // An IB at the process's IB address the way a program submits one: caches invalidated, the IB, then a fence at its control page.
  auto ib_and_fence = [&](uint32_t i, uint32_t dwords) {
    constexpr uint32_t kGcrCntl = 1u << 14 | 1u << 15 | 1u << 5 | 1u << 4 | 1u << 9 | 1u << 8 | 1u << 7 | 1u << 0;
    emit_to(i, packet3(kOpAcquireMem, 6));
    emit_to(i, 0);
    emit_to(i, 0xFFFFFFFFu);
    emit_to(i, 0x00FFFFFFu);
    emit_to(i, 0);
    emit_to(i, 0);
    emit_to(i, 0x0000000Au);
    emit_to(i, kGcrCntl);
    emit_to(i, packet3(kOpIndirectBuffer, 2));
    emit_to(i, lo(kIbVa));
    emit_to(i, hi(kIbVa));
    emit_to(i, 1u << 23 | dwords);
    constexpr uint32_t kCacheFlushAndInvTsEvent = 0x14;
    emit_to(i, packet3(kOpReleaseMem, 6));
    emit_to(i, 1u << 22 | 1u << 21 | 1u << 13 | 1u << 12 | 3u << 25 | kCacheFlushAndInvTsEvent | 5u << 8);
    emit_to(i, 1u << 29);
    emit_to(i, lo(kControlVa + kFence));
    emit_to(i, hi(kControlVa + kFence));
    emit_to(i, ++procs[i].sequence);
    emit_to(i, 0);
    emit_to(i, 0);
  };
  // The dispatch test's IB: the shader at its address in the process, storing to `output` with `seed`.
  auto write_dispatch_ib = [&](uint32_t i, uint64_t output, uint32_t seed) {
    uint32_t ib[64];
    uint32_t n = 0;
    auto sh = [&](Reg reg, uint32_t value) {
      ib[n++] = packet3(kOpSetShReg, 1);
      ib[n++] = address(reg) - kSetShRegStart;
      ib[n++] = value;
    };
    sh(kComputePgmLo, lo(kShaderVa >> 8));
    sh(kComputePgmHi, hi(kShaderVa >> 8));
    sh(kComputePgmRsrc1, kDispatchRsrc1);
    sh(kComputePgmRsrc2, kDispatchRsrc2);
    sh(kComputePgmRsrc3, 0);
    sh(kComputeResourceLimits, 0);
    sh(kComputeTmpringSize, 0);
    sh(kComputeNumThreadX, kDispatchThreads);
    sh(kComputeNumThreadY, 1);
    sh(kComputeNumThreadZ, 1);
    sh(kComputeUserData0, lo(output));
    sh(Reg{kComputeUserData0.segment, kComputeUserData0.offset + 1}, hi(output));
    sh(Reg{kComputeUserData0.segment, kComputeUserData0.offset + 2}, seed);
    ib[n++] = packet3(kOpDispatchDirect, 3);
    ib[n++] = kDispatchGroups;
    ib[n++] = 1;
    ib[n++] = 1;
    ib[n++] = kDispatchInitiator;
    for (uint32_t k = 0; k < n; ++k) memory_.write32(page(kIbPage[i]), uint64_t{k} * 4, ib[k]);
    return n;
  };
  auto fenced = [&](uint32_t i) { return control(i, kFence) == procs[i].sequence; };
  auto count_wrong = [&](const AmdCarveOut::Block& out, uint32_t seed, uint32_t* first) {
    uint32_t wrong = 0;
    for (uint32_t g = 0; g < kOutputs; ++g) {
      const bool bad = memory_.read32(out, uint64_t{g} * 4) != value_for(g, seed);
      if (bad && wrong == 0 && first) *first = g;
      wrong += bad;
    }
    return wrong;
  };

  // Each queue's ring test: WRITE_DATA (to memory, confirmed) at its own control page's address.
  for (uint32_t i = 0; i < 2; ++i) {
    const uint64_t t0 = now();
    memory_.write32(page(kControlPage[i]), kTarget, kTestSeed);
    emit_to(i, packet3(kOpWriteData, 3));
    emit_to(i, 5u << 8 | 1u << 20);
    emit_to(i, lo(kControlVa + kTarget));
    emit_to(i, hi(kControlVa + kTarget));
    emit_to(i, kTestValue ^ kPasid[i]);
    submit(i);
    const bool done = poll(kTimeoutUs, [&] { return control(i, kTarget) == (kTestValue ^ kPasid[i]); });
    r->ring_us[i] = now() - t0;
    r->ring_value[i] = control(i, kTarget);
    if (!done) [[unlikely]] {
      return give_up(UserStep::RingTest, Error::Timeout);
    }
  }

  // Both queues at once: the same addresses, each process's own pages.
  {
    const uint64_t t0 = now();
    for (uint32_t i = 0; i < 2; ++i) {
      memory_.fill(page(kOutputPage[i]), 0, kPage, 0xCD);
      ib_and_fence(i, write_dispatch_ib(i, kOutputVa, kSeed[i]));
    }
    submit(0);
    submit(1);
    const bool done = poll(kTimeoutUs, [&] { return fenced(0) && fenced(1); });
    r->dispatch_us = now() - t0;
    for (uint32_t i = 0; i < 2; ++i) {
      r->fence[i] = control(i, kFence);
      r->value[i] = memory_.read32(page(kOutputPage[i]), 0);
      r->mismatches[i] = count_wrong(page(kOutputPage[i]), kSeed[i], &r->first_mismatch[i]);
    }
    if (!done) [[unlikely]] {
      return give_up(UserStep::Dispatch, Error::Timeout);
    }
    if (r->mismatches[0] != 0 || r->mismatches[1] != 0) [[unlikely]] {
      return give_up(UserStep::Separation, Error::BadState);
    }
  }

  // The first process's output moved to another page under the same address: the TLBs flushed for its PASID, then a dispatch that must reach
  // the new page and leave the old one as it was.
  {
    const uint64_t t0 = now();
    memory_.fill(page(kMovedOutputPage), 0, kPage, 0xCD);
    if (procs[0].vm.unmap(kOutputVa, kPage) != AmdGpuVm::Error::None ||
        procs[0].vm.map(kOutputVa, page(kMovedOutputPage), 0, kPage, kData) != AmdGpuVm::Error::None) [[unlikely]] {
      return give_up(UserStep::TlbFlush, Error::NoMemory);
    }
    const uint64_t flush_began = now();
    const Error flushed = invalidate_tlbs(procs[0].vm.root_pde(), hubs, &r->flushed_vmids);
    r->flush_us = now() - flush_began;
    if (flushed != Error::None) [[unlikely]] return give_up(UserStep::TlbFlush, flushed);
    ib_and_fence(0, write_dispatch_ib(0, kOutputVa, kMovedSeed));
    submit(0);
    const bool done = poll(kTimeoutUs, [&] { return fenced(0); });
    r->tlb_us = now() - t0;
    r->tlb_mismatches = count_wrong(page(kMovedOutputPage), kMovedSeed, nullptr);
    r->old_page_changed = count_wrong(page(kOutputPage[0]), kSeed[0], nullptr);
    if (!done) [[unlikely]] {
      return give_up(UserStep::TlbFlush, Error::Timeout);
    }
    if (r->tlb_mismatches != 0 || r->old_page_changed != 0) [[unlikely]] {
      return give_up(UserStep::TlbFlush, Error::BadState);
    }
  }

  // A store to an address the first process never mapped: the graphics hub must refuse it and record the fault naming the address, a write, and
  // the process's VMID. The wave that faulted stops there (a memory violation halts a wave with no trap handler; KFD installs one and ends the
  // process, amdgpu's user queues reset the queue), so its queue never reaches its fence: on the Framework Desktop it did not. Whether it did
  // is reported, not required.
  {
    const uint64_t t0 = now();
    write(kGcvmFaultCntl, read(kGcvmFaultCntl) | 1);   // (gmc_v11_0_process_interrupt's clear)
    write(kGcvmFaultCntl, read(kGcvmFaultCntl) & ~1u);
    ib_and_fence(0, write_dispatch_ib(0, kUnmappedVa, kFaultSeed));
    submit(0);
    // (The record is what is waited for: polled, as the hub's fault interrupt is not taken.)
    const bool recorded_at_all = poll(kTimeoutUs, [&] { return read(kGcvmFaultStatus) != 0; });
    r->fault_us = now() - t0;
    r->fault_fenced = poll(kFaultFenceUs, [&] { return fenced(0); });
    r->fault_fence = control(0, kFence);
    r->fault_status = read(kGcvmFaultStatus);
    r->fault_addr_lo = read(kGcvmFaultAddrLo);
    r->fault_addr_hi = read(kGcvmFaultAddrHi);
    r->fault_vmid = (r->fault_status >> 20) & 0xF;
    // GCVM_L2_PROTECTION_FAULT_STATUS: RW (bit 18) set for a write; the VMID the TLB flush found for this process.
    const bool recorded = recorded_at_all && (r->fault_status & (1u << 18)) && (r->flushed_vmids >> r->fault_vmid & 1) && r->fault_vmid >= 8 &&
                          r->fault_addr_lo == static_cast<uint32_t>(kUnmappedVa >> 12) &&
                          (r->fault_addr_hi & 0xF) == static_cast<uint32_t>(kUnmappedVa >> 44);
    // Nothing the process can see changed.
    const bool untouched = count_wrong(page(kMovedOutputPage), kMovedSeed, nullptr) == 0;
    if (!recorded || !untouched) [[unlikely]] {
      return give_up(UserStep::Fault, recorded_at_all ? Error::BadState : Error::Timeout);
    }
  }

  // The process that faulted is ended. A queue whose wave halted cannot be preempted, so it is reset first (amdgpu's mes_userq_reset), then
  // removed.
  if (!r->fault_fenced) {
    const uint64_t t0 = now();
    const Error reset = reset_user_queue(&procs[0].q, &r->mes);
    r->reset_us = now() - t0;
    r->reset = reset == Error::None;
    if (reset != Error::None) [[unlikely]] return give_up(UserStep::ResetQueue, reset);
  }
  {
    const uint64_t t0 = now();
    const Error removed = remove_user_queue(&procs[0].q, &r->mes);
    r->remove_us[0] = now() - t0;
    if (removed != Error::None) [[unlikely]] return give_up(UserStep::RemoveQueue, removed);
  }
  // The other process is untouched by it: its queue dispatches again, and every value lands in its own page.
  {
    const uint64_t t0 = now();
    ib_and_fence(1, write_dispatch_ib(1, kOutputVa, kAfterSeed));
    submit(1);
    const bool done = poll(kTimeoutUs, [&] { return fenced(1); });
    r->after_us = now() - t0;
    r->after_mismatches = count_wrong(page(kOutputPage[1]), kAfterSeed, nullptr);
    if (!done || r->after_mismatches != 0) [[unlikely]] {
      return give_up(UserStep::AfterFault, done ? Error::BadState : Error::Timeout);
    }
  }
  {
    const uint64_t t0 = now();
    const Error removed = remove_user_queue(&procs[1].q, &r->mes);
    r->remove_us[1] = now() - t0;
    if (removed != Error::None) [[unlikely]] return give_up(UserStep::RemoveQueue, removed);
  }
  release();
  r->step = UserStep::Done;
  r->grbm_status = read(kGrbmStatus);
  r->cp_stat = read(kCpStat);
  r->microseconds = now() - began;
  return Error::None;
}

}  // namespace hardware

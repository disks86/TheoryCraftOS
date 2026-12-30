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

// Host test of the kernel-to-user pieces of GC 12 (docs/Hardware/AMD/Navi4x.md 10.2, 9.4, 10.3, 10.8, 15.2, 17):
// - the job frame of 10.2, word by word, on graphics and compute rings (order, the COND_EXEC skip, the pipeline sync, the cleaner
//   shader between the sync and the TLB flush, FRAME_CONTROL with TMZ, ACQUIRE_MEM's GCR word, the user fence) and every refusal;
// - the 9.4 ring flush registers of a VMID on an invalidation engine;
// - the scheduler ring (AmdNavi4xJobRing) over a real kernel ring and the fake command processor: the VMID grab and its flush, the PASID
//   lookup-table write, the VM fence signalled with the job's ring fence, the cleaner shader only for a new process under isolation,
//   refused jobs that still retire behind a fence and finish with EINVAL, a full ring, force_completion();
// - the user-queue descriptors of 10.3 built from amd_core's properties (firmware gates of 8.1, sizes, refusals that write nothing);
// - GFXOFF (15.2): holds, the bring-up hold, refused messages, detach, and threads taking holds at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xCp.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfxOff.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUserq.hpp"

using namespace hardware::amd_navi4x;
namespace amd_core = hardware::amd_core;
namespace amd_fw = hardware::amd_fw;
namespace g10 = hardware::amd_core::packet::pm4_gfx10;
using drivertest::DmaArena;
using drivertest::FakeNavi4xCpEngine;
using drivertest::FakeNavi4xGartView;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kPoison = 0xA5A5A5A5u;
constexpr int kEinval = amd_core::uapi_err::kEinval;

uint8_t opcode_of(uint32_t header) { return static_cast<uint8_t>(header >> 8); }
uint32_t body_of(uint32_t header) { return ((header >> 16) & 0x3FFF) + 1; }

// The packets of a linear buffer: (offset, opcode) of each.
std::vector<std::pair<uint32_t, uint8_t>> packets(const std::vector<uint32_t>& words, uint32_t count) {
  std::vector<std::pair<uint32_t, uint8_t>> out;
  for (uint32_t at = 0; at < count;) {
    out.push_back({at, opcode_of(words[at])});
    at += 1 + body_of(words[at]);
  }
  return out;
}
std::vector<uint8_t> opcodes(const std::vector<std::pair<uint32_t, uint8_t>>& p) {
  std::vector<uint8_t> out;
  for (const auto& x : p) out.push_back(x.second);
  return out;
}

FakeNavi4xGpu& shared_gpu() {
  static FakeNavi4xGpu gpu;
  return gpu;
}

amd_core::JobIb ib(uint64_t address, uint32_t words, uint32_t vmid) {
  amd_core::JobIb i;
  i.address = address;
  i.size_words = words;
  i.options.vmid = vmid;
  return i;
}

Gfx12Job full_gfx_job(const std::vector<amd_core::JobIb>& ibs) {
  Gfx12Job j;
  j.cond_exec = true;
  j.cond_exec_address = 0x0000800000001000ull;
  j.pipeline_sync = true;
  j.sync_address = 0x0000800000001010ull;
  j.sync_value = 41;
  j.cleaner_shader = true;
  j.vm_flush = true;
  CHECK(gfx12_ring_flush(shared_gpu().mmio, job::kFlushEngineGfx, 3, 0x0000000123456001ull, &j.vm));
  j.vm.pasid = 0x812;
  j.pasid_mapping = true;
  j.context_control = true;
  j.context_switch = true;
  j.memory_sync = true;
  j.ibs = ArrayView<const amd_core::JobIb>(ibs.data(), ibs.size());
  j.frame_control = true;
  j.user_fence = true;
  j.user_fence_address = 0x0000800000002000ull;
  j.user_fence_value = 0x1122334455667788ull;
  return j;
}

// --- 10.2 frame -------------------------------------------------------------------------------------------------------------------------
void test_frame() {
  const std::vector<amd_core::JobIb> ibs = {ib(0x0000400000010000ull, 256, 3), ib(0x0000400000020000ull, 64, 3)};
  {
    Gfx12Job j = full_gfx_job(ibs);
    CHECK(gfx12_job_valid(j));
    std::vector<uint32_t> words(1024, kPoison);
    amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(words.data(), words.size()), amd_core::CpGeneration::kGfx12);
    emit_gfx12_job(w, j);
    CHECK(w.ok() && w.written() == gfx12_job_words(j));
    const auto p = packets(words, w.written());
    const std::vector<uint8_t> expected = {
        g10::cond_exec::kOpcode, g10::wait_reg_mem::kOpcode, job::kOpRunCleanerShader,
        g10::write_data::kOpcode, g10::write_data::kOpcode, g10::wait_reg_mem::kOpcode, g10::pfp_sync_me::kOpcode,
        g10::write_data::kOpcode, g10::context_control::kOpcode, job::kOpAcquireMem, g10::frame_control::kOpcode,
        g10::indirect_buffer::kOpcode, g10::indirect_buffer::kOpcode, g10::frame_control::kOpcode, g10::release_mem::kOpcode};
    CHECK(opcodes(p) == expected);
    // COND_EXEC: the slot, then the count of the words up to the end of the second FRAME_CONTROL (the IBs and their frame).
    CHECK(words[1] == 0x00001000u && words[2] == 0x00008000u && words[3] == 0);
    CHECK(words[4] == p[14].first - 5);
    // The pipeline sync: memory space, equal, PFP on a graphics ring, the previous fence, poll interval 4.
    const uint32_t sync = p[1].first;
    CHECK(g10::wait_reg_mem::kMemSpace.take(words[sync + 1]) == 1 && g10::wait_reg_mem::kFunction.take(words[sync + 1]) == 3);
    CHECK(((words[sync + 1] >> g10::wait_reg_mem::kWaitRegMemEngineShift) & 3) == 1);
    CHECK(words[sync + 2] == 0x00001010u && words[sync + 3] == 0x00008000u && words[sync + 4] == 41 && words[sync + 5] == 0xFFFFFFFFu &&
          words[sync + 6] == 4);
    // RUN_CLEANER_SHADER: header with count 0 and one reserved dword.
    CHECK(words[p[2].first] == amd_core::pm4::type3_header(0xD2, 0) && words[p[2].first + 1] == 0);
    // 9.4: base low and high of VMID 3, REQ written and ACK awaited on engine 0, the PASID into IH_VMID_3_LUT.
    const HubRegisters& h = hub_registers(Hub::kGfx);
    const FakeNavi4xGpu& gpu = shared_gpu();
    CHECK(words[p[3].first + 2] == gpu.mmio.word(context_register(h.context0_base_lo, h.context0_base_lo, h.context1_base_lo, 3)));
    CHECK(words[p[3].first + 4] == 0x23456001u);
    CHECK(words[p[4].first + 2] == gpu.mmio.word(context_register(h.context0_base_hi, h.context0_base_lo, h.context1_base_lo, 3)));
    CHECK(words[p[4].first + 4] == 0x00000001u);
    const uint32_t flush = p[5].first;
    CHECK(g10::wait_reg_mem::kOperation.take(words[flush + 1]) == 1);
    CHECK(words[flush + 2] == gpu.mmio.word(engine_register(h, h.inv_req0, 0)) && words[flush + 3] == gpu.mmio.word(engine_register(h, h.inv_ack0, 0)));
    CHECK(words[flush + 4] == invalidate_request(3, FlushType::kLegacy) && words[flush + 5] == (1u << 3));
    CHECK(words[p[7].first + 2] == gpu.mmio.word(reg::Reg{kIhVmid0Lut.block, kIhVmid0Lut.segment, kIhVmid0Lut.index + 3}) &&
          words[p[7].first + 4] == 0x812);
    // CONTEXT_CONTROL with the load bits of a switch; ACQUIRE_MEM as 10.2 gives it.
    CHECK(words[p[8].first + 1] == (0x80000000u | 0x8001u | 0x01000000u | 0x10002u));
    const uint32_t acquire = p[9].first;
    CHECK(body_of(words[acquire]) == 7 && words[acquire + 1] == 0 && words[acquire + 2] == 0xFFFFFFFFu && words[acquire + 3] == 0x00FFFFFFu &&
          words[acquire + 4] == 0 && words[acquire + 5] == 0 && words[acquire + 6] == 0xA && words[acquire + 7] == job::kAcquireGcr);
    CHECK(job::kAcquireGcr == 0x0000C3B1u);
    // FRAME_CONTROL start then end, no TMZ; the IBs with VMID 3; the 64-bit user fence, write-back only and no interrupt.
    CHECK(words[p[10].first + 1] == 0 && words[p[13].first + 1] == (1u << g10::frame_control::kFrameCmdShift));
    CHECK(words[p[11].first + 1] == 0x00010000u && words[p[11].first + 2] == 0x00004000u && (words[p[11].first + 3] & 0xFFFFF) == 256 &&
          ((words[p[11].first + 3] >> 24) & 0xF) == 3);
    const uint32_t fence = p[14].first;
    CHECK(words[fence + 3] == 0x00002000u && words[fence + 4] == 0x00008000u && words[fence + 5] == 0x55667788u && words[fence + 6] == 0x11223344u);
    CHECK(((words[fence + 2] >> g10::release_mem::kDataSelShift) & 7) == 2);
    CHECK(words[w.written()] == kPoison);
  }
  {
    // Secure IBs: TMZ on the frame, an end and a new start where it changes.
    const std::vector<amd_core::JobIb> three = {ib(0x10000, 256, 1), ib(0x20000, 256, 1), ib(0x30000, 256, 1)};
    const bool secure[3] = {true, true, false};
    Gfx12Job j;
    j.ibs = ArrayView<const amd_core::JobIb>(three.data(), three.size());
    j.frame_control = true;
    j.secure = ArrayView<const bool>(secure, 3);
    std::vector<uint32_t> words(256, kPoison);
    amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(words.data(), words.size()), amd_core::CpGeneration::kGfx12);
    emit_gfx12_job(w, j);
    CHECK(w.ok() && w.written() == gfx12_job_words(j) && w.written() == 3 * 4 + 4 * 2);
    const auto p = packets(words, w.written());
    const uint32_t tmz = g10::frame_control::kFrameTmz.place(1u), end = 1u << g10::frame_control::kFrameCmdShift;
    CHECK(opcodes(p) == std::vector<uint8_t>({g10::frame_control::kOpcode, g10::indirect_buffer::kOpcode, g10::indirect_buffer::kOpcode,
                                              g10::frame_control::kOpcode, g10::frame_control::kOpcode, g10::indirect_buffer::kOpcode,
                                              g10::frame_control::kOpcode}));
    CHECK(words[p[0].first + 1] == tmz && words[p[3].first + 1] == (tmz | end) && words[p[4].first + 1] == 0 && words[p[6].first + 1] == end);
  }
  {
    // A compute ring: no CONTEXT_CONTROL, PFP_SYNC_ME or FRAME_CONTROL, the waits on the ME, the compute header bit, the MEC IB layout.
    Gfx12Job j = full_gfx_job(ibs);
    j.compute = true;
    j.cond_exec = false;
    CHECK(gfx12_job_valid(j));
    std::vector<uint32_t> words(1024, kPoison);
    amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(words.data(), words.size()), amd_core::CpGeneration::kGfx12);
    emit_gfx12_job(w, j);
    CHECK(w.ok() && w.written() == gfx12_job_words(j));
    const auto p = packets(words, w.written());
    CHECK(opcodes(p) == std::vector<uint8_t>({g10::wait_reg_mem::kOpcode, job::kOpRunCleanerShader, g10::write_data::kOpcode,
                                              g10::write_data::kOpcode, g10::wait_reg_mem::kOpcode, g10::write_data::kOpcode,
                                              job::kOpAcquireMem, g10::indirect_buffer::kOpcode, g10::indirect_buffer::kOpcode,
                                              g10::release_mem::kOpcode}));
    CHECK(((words[p[0].first + 1] >> g10::wait_reg_mem::kWaitRegMemEngineShift) & 3) == 0);
    CHECK((words[p[1].first] & 2) != 0 && (words[p[6].first] & 2) != 0);
    CHECK(g10::indirect_buffer::kIndirectBufferValid.take(words[p[7].first + 3]) == 1);
    // A secure IB on a compute ring cannot be honoured.
    const bool secure[2] = {false, true};
    j.secure = ArrayView<const bool>(secure, 2);
    CHECK(!gfx12_job_valid(j));
  }
  // A frame without the VM part: only the PASID mapping (a write of the lookup table, no flush, no PFP_SYNC_ME).
  {
    Gfx12Job j;
    CHECK(gfx12_ring_flush(shared_gpu().mmio, 1, 5, 0, &j.vm));
    j.pasid_mapping = true;
    j.vm.pasid = 9;
    std::vector<uint32_t> words(64, kPoison);
    amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(words.data(), words.size()), amd_core::CpGeneration::kGfx12);
    emit_gfx12_job(w, j);
    CHECK(w.ok() && w.written() == 5 && opcode_of(words[0]) == g10::write_data::kOpcode && words[4] == 9);
  }
}

void test_frame_refusals() {
  const std::vector<amd_core::JobIb> good = {ib(0x10000, 256, 1)};
  auto refused = [](const Gfx12Job& j) {
    std::vector<uint32_t> words(1024, kPoison);
    amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(words.data(), words.size()), amd_core::CpGeneration::kGfx12);
    emit_gfx12_job(w, j);
    return !gfx12_job_valid(j) && !w.ok() && w.written() == 0 && words[0] == kPoison;
  };
  for (const amd_core::JobIb& bad : {ib(0x10004, 256, 1), ib(0x10000, 250, 1), ib(0x10000, 0, 1), ib(0x10000, 256, 16)}) {
    const std::vector<amd_core::JobIb> one = {bad};
    Gfx12Job j;
    j.ibs = ArrayView<const amd_core::JobIb>(one.data(), one.size());
    CHECK(refused(j));
  }
  Gfx12Job j;
  j.ibs = ArrayView<const amd_core::JobIb>(good.data(), good.size());
  CHECK(gfx12_job_valid(j));
  Gfx12Job k = j;
  k.vm_flush = true;
  k.vm.vmid = 16;
  CHECK(refused(k));
  k = j;
  k.pasid_mapping = true;   // no lookup-table register
  CHECK(refused(k));
  k = j;
  k.cond_exec = true;
  k.cond_exec_address = 0x1004;
  CHECK(refused(k));
  k = j;
  k.user_fence = true;
  k.user_fence_address = 0x2004;
  CHECK(refused(k));
  k = j;
  k.pipeline_sync = true;
  k.sync_address = 0x2002;
  CHECK(refused(k));
  const bool secure[2] = {true, true};
  k = j;
  k.secure = ArrayView<const bool>(secure, 2);   // not one flag per IB
  CHECK(refused(k));
  // A COND_EXEC whose skip does not fit 14 bits.
  std::vector<amd_core::JobIb> many(0x3FFF / job::kIbWords + 1, good[0]);
  k = j;
  k.ibs = ArrayView<const amd_core::JobIb>(many.data(), many.size());
  CHECK(gfx12_job_valid(k));
  k.cond_exec = true;
  k.cond_exec_address = 0x1000;
  CHECK(!gfx12_job_valid(k));
  // The flush registers: VMID 16 and engine 17 (the CPU's) are refused.
  amd_core::RingVmFlush f;
  f.vmid = 99;
  CHECK(!gfx12_ring_flush(shared_gpu().mmio, 0, 16, 0, &f) && f.vmid == 99);
  CHECK(!gfx12_ring_flush(shared_gpu().mmio, kCpuFlushEngine, 1, 0, &f) && f.vmid == 99);
  CHECK(gfx12_ring_flush(shared_gpu().mmio, 16, 15, 0x1000, &f) && f.vmid == 15 && f.engine == 16 && f.pde == 0x1000 && !f.semaphore);
}

// --- the scheduler ring -----------------------------------------------------------------------------------------------------------------
constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;

struct Device final : IAmdNavi4xJobDevice {
  uint32_t resets = 0, lost = 0;
  uint32_t gpu_reset_counter() override { return resets; }
  uint32_t vram_lost_counter() override { return lost; }
};

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram vram{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory;
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  AmdNavi4xWriteback writeback;
  FakeNavi4xGartView gart{memory};

  Rig() : memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false), writeback(arena, memory.gart()) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
    CHECK(writeback.initialize() == CpStatus::kOk);
    // The hub acknowledges every invalidation at once (the fake engine decides each wait as it reaches it).
    const HubRegisters& h = hub_registers(Hub::kGfx);
    for (uint32_t engine = 0; engine <= kCpuFlushEngine; ++engine) gpu.regs.poke(gpu.at(engine_register(h, h.inv_ack0, engine)), 0xFFFF);
  }
  CpRingContext context() {
    CpRingContext c;
    c.mmio = &gpu.mmio;
    c.core = &core;
    c.allocator = &arena;
    c.gart = &memory.gart();
    c.writeback = writeback.get();
    c.doorbells = &doorbells;
    return c;
  }
};

struct JobSetup {
  uint64_t owner = 1, pd = 0x0000000200000001ull;
  uint32_t pasid = 0x101;
  std::vector<amd_core::AmdCsIb> ibs;
  uint64_t user_fence = 0;
};

uint64_t make_job(amd_core::AmdCoreCsJobs& jobs, const JobSetup& s, amd_core::AmdCsJob** out = nullptr) {
  amd_core::AmdCsJob* job = jobs.create();
  CHECK(job != nullptr);
  if (!job) return 0;
  for (const amd_core::AmdCsIb& i : s.ibs) CHECK(job->ibs.push_back(i));
  job->vm.owner = s.owner;
  job->vm.pd_address = s.pd;
  job->vm.pasid = s.pasid;
  job->user_fence_address = s.user_fence;
  job->user_fence_sequence = s.user_fence ? 77 : 0;
  if (out) *out = job;
  return amd_core::AmdCoreCsJobs::cookie_of(job);
}

void test_job_ring() {
  for (const CpRingKind kind : {CpRingKind::kGfx, CpRingKind::kCompute}) {
    Rig rig;
    const uint32_t index = kind == CpRingKind::kGfx ? doorbell::kGfxRing0 : doorbell::kComputeRing0;
    AmdNavi4xCpRing ring(rig.context(), kind, index);
    FakeNavi4xCpEngine engine(rig.gpu, rig.gart, [&] { return ring.ring_words(); }, [&] { return ring.rptr_address(); });
    rig.doorbells.define(doorbell::byte_offset(index)).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
    amd_core::AmdCoreCsJobs jobs(rig.arena);
    amd_core::AmdCoreVmidManager vmids(rig.arena, 0x00FE, true);
    Device device;
    JobRingConfig config;
    config.flush_engine = kind == CpRingKind::kGfx ? job::kFlushEngineGfx : job::kFlushEngineComputeFirst;
    config.cleaner_shader = true;
    config.enforce_isolation = true;
    {
      AmdNavi4xJobRing jr(rig.arena, ring, rig.gpu.mmio, rig.memory.tlb(), jobs, vmids, device, config);
      // Not initialised: nothing emitted, the job stays queued.
      JobSetup s;
      AmdNavi4xGartBuffer ibuf(rig.arena, rig.memory.gart());
      CHECK(ibuf.allocate(3 * 4096) == CpStatus::kOk);
      ArrayView<uint32_t> ibw = ibuf.words(0, 3 * 1024);
      for (uint32_t& word : ibw) word = amd_core::pm4::kPaddingNop;
      s.ibs = {{ibuf.gpu_address(), 256, 0}};
      s.user_fence = ibuf.gpu_address(8192);
      amd_core::AmdCsJob* first = nullptr;
      const uint64_t c1 = make_job(jobs, s, &first);
      CHECK(!jr.emit(c1, false).has_value());
      CHECK(ring.initialize(4096) == CpStatus::kOk);

      // The first job: a VMID, its flush and PASID mapping, the cleaner shader (a new process), the user fence.
      const Optional<uint64_t> q1 = jr.emit(c1, false);
      CHECK(q1.has_value() && engine.errors.empty());
      CHECK(engine.cleaner_runs == 1 && jr.cleaner_runs() == 1 && jr.pending_vm_fences() == 1);
      CHECK(engine.cond_execs == (kind == CpRingKind::kGfx ? 1u : 0u) && engine.cond_skips == 0);
      uint32_t* user = rig.gart.map(ibuf.gpu_address(8192), 8, engine.errors);
      CHECK(user != nullptr && user[0] == 77 && user[1] == 0);
      const uint32_t vmid = first->grant.vmid;
      CHECK(first->has_grant && vmid >= 1 && vmid <= 7);
      CHECK(rig.memory.tlb().pasid_of(Hub::kGfx, vmid) == 0x101);
      CHECK(rig.gpu.regs.peek(uint64_t{rig.gpu.mmio.word(reg::Reg{kIhVmid0Lut.block, kIhVmid0Lut.segment, kIhVmid0Lut.index + vmid})} * 4) == 0x101);
      // The flush: the write-then-wait on this ring's engine.
      const HubRegisters& h = hub_registers(Hub::kGfx);
      bool flushed = false;
      for (const FakeNavi4xCpEngine::Wait& w : engine.waits) {
        flushed |= !w.memory && w.target == rig.gpu.mmio.word(engine_register(h, h.inv_ack0, config.flush_engine)) && w.mask == (1u << vmid);
      }
      CHECK(flushed);
      CHECK(jr.signalled() == q1.value() && jr.pending_vm_fences() == 0);
      jr.finished(c1, 0);
      CHECK(jobs.count() == 0);

      // The same process again: no flush, no cleaner shader; a pipeline sync only when asked for.
      const size_t waits = engine.waits.size();
      amd_core::AmdCsJob* second = nullptr;
      const uint64_t c2 = make_job(jobs, s, &second);
      second->pipeline_sync = true;
      const Optional<uint64_t> q2 = jr.emit(c2, false);
      CHECK(q2.has_value() && q2.value() == q1.value() + 1 && engine.errors.empty());
      CHECK(engine.cleaner_runs == 1 && jr.pending_vm_fences() == 0);
      CHECK(engine.waits.size() == waits + 1 && engine.waits.back().memory && engine.waits.back().target == ring.fence_address() &&
            engine.waits.back().reference == static_cast<uint32_t>(q1.value()));
      CHECK(jr.signalled() == q2.value());
      jr.finished(c2, 0);

      // Another process: a new VMID or flush, and the cleaner shader before it.
      JobSetup other = s;
      other.owner = 2;
      other.pd = 0x0000000300000001ull;
      other.pasid = 0x202;
      const uint64_t c3 = make_job(jobs, other);
      const Optional<uint64_t> q3 = jr.emit(c3, false);
      CHECK(q3.has_value() && engine.cleaner_runs == 2 && engine.errors.empty());
      CHECK(jr.signalled() == q3.value());
      jr.finished(c3, 0);

      // A misaligned IB: the job takes a fence of its own and finishes with EINVAL.
      JobSetup bad = s;
      bad.ibs = {{ibuf.gpu_address() + 4, 256, 0}};
      amd_core::AmdCsJob* badjob = nullptr;
      const uint64_t c4 = make_job(jobs, bad, &badjob);
      amd_core::AmdFenceRef badfence = badjob->finished;
      const Optional<uint64_t> q4 = jr.emit(c4, false);
      CHECK(q4.has_value() && q4.value() == q3.value() + 1 && jr.refused() == 1 && engine.errors.empty());
      CHECK(jr.signalled() == q4.value());
      jr.finished(c4, 0);
      CHECK(badfence->signaled() && badfence->error() == kEinval);

      // An unknown job and a cancelled one: a fence each; the unknown one finishes with EINVAL (and is not reported as run).
      const Optional<uint64_t> q5 = jr.emit(0xDEAD0000ull, false);
      CHECK(q5.has_value() && jr.refused() == 2);
      amd_core::AmdCsJob* cancelled = nullptr;
      const uint64_t c6 = make_job(jobs, s, &cancelled);
      amd_core::AmdFenceRef cancelled_fence = cancelled->finished;
      const Optional<uint64_t> q6 = jr.emit(c6, true);
      CHECK(q6.has_value() && q6.value() == q5.value() + 1 && jr.refused() == 2);
      CHECK(jr.signalled() == q6.value());
      jr.finished(c6, amd_core::sched_err::kEcanceled);
      CHECK(cancelled_fence->signaled() && cancelled_fence->error() == amd_core::sched_err::kEcanceled);

      // A stopped engine: the ring fills; nothing more is taken until it runs again; force_completion() ends what is in flight.
      engine.running = false;
      std::vector<uint64_t> queued;
      for (int i = 0; i < 64; ++i) {
        const uint64_t c = make_job(jobs, s);
        const Optional<uint64_t> q = jr.emit(c, false);
        if (!q) {
          queued.push_back(c);
          break;
        }
        queued.push_back(c);
      }
      CHECK(!queued.empty() && queued.size() < 64);
      jr.force_completion();
      CHECK(jr.signalled() == ring.fences()->last_emitted() && jr.pending_vm_fences() == 0);
      for (uint64_t c : queued) jr.finished(c, amd_core::sched_err::kEcanceled);
      CHECK(jobs.count() == 0);
      ibuf.release();
    }
    CHECK(engine.errors.empty());
    for (const std::string& e : engine.errors) printf("  engine: %s\n", e.c_str());
  }
}

// --- the CS device -------------------------------------------------------------------------------------------------------------------------
struct Host final : IAmdNavi4xCsHost {
  bool working = true, fatal = false;
  int resume_result = 0;
  uint32_t resumes = 0, puts = 0;
  bool host_accel_working() override { return working; }
  bool host_ras_fatal() override { return fatal; }
  bool host_sriov_vf() override { return false; }
  uint32_t host_gpu_resets() override { return 0; }
  uint32_t host_vram_lost() override { return 0; }
  int host_runtime_resume() override {
    ++resumes;
    return resume_result;
  }
  void host_runtime_put() override { ++puts; }
};

void test_cs_device() {
  Rig rig;
  AmdNavi4xCpRing gfx(rig.context(), CpRingKind::kGfx, doorbell::kGfxRing0);
  AmdNavi4xCpRing compute(rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0);
  FakeNavi4xCpEngine gfx_engine(rig.gpu, rig.gart, [&] { return gfx.ring_words(); }, [&] { return gfx.rptr_address(); });
  FakeNavi4xCpEngine compute_engine(rig.gpu, rig.gart, [&] { return compute.ring_words(); }, [&] { return compute.rptr_address(); });
  rig.doorbells.define(doorbell::byte_offset(doorbell::kGfxRing0)).width(8).on_write([&](uint64_t v) { gfx_engine.rang(v); });
  rig.doorbells.define(doorbell::byte_offset(doorbell::kComputeRing0)).width(8).on_write([&](uint64_t v) { compute_engine.rang(v); });
  Host host;
  AmdNavi4xCsDevice cs(rig.arena, rig.gpu.mmio, rig.memory.tlb(), rig.gpu.time, host);
  AmdNavi4xCpRing* const rings[1] = {&compute};
  // Rings not initialised, a ring of the wrong kind, too many rings: refused.
  CHECK(cs.start(&gfx, ArrayView<AmdNavi4xCpRing* const>(rings, 1), CsDeviceConfig{}) == CsDeviceStatus::kBadConfig);
  CHECK(gfx.initialize(4096) == CpStatus::kOk && compute.initialize(4096) == CpStatus::kOk);
  CHECK(cs.start(&compute, ArrayView<AmdNavi4xCpRing* const>(rings, 1), CsDeviceConfig{}) == CsDeviceStatus::kBadConfig);
  AmdNavi4xCpRing* const too_many[kMaxCsComputeRings + 1] = {&compute, &compute, &compute, &compute, &compute, &compute, &compute, &compute, &compute};
  CHECK(cs.start(&gfx, ArrayView<AmdNavi4xCpRing* const>(too_many, kMaxCsComputeRings + 1), CsDeviceConfig{}) == CsDeviceStatus::kBadConfig);
  CHECK(!cs.started() && cs.rings(amd_core::uapi::drm::kAmdgpuHwIpGfx, 0).empty() && !cs.accel_working());
  // Memory running out at every allocation of the start: nothing kept.
  for (uint32_t n = 0; n < 4; ++n) {
    rig.arena.fail_after(n);
    const CsDeviceStatus status = cs.start(&gfx, ArrayView<AmdNavi4xCpRing* const>(rings, 1), CsDeviceConfig{});
    rig.arena.clear_failures();
    CHECK(status == CsDeviceStatus::kNoMemory && !cs.started() && cs.scheduler_count() == 0);
  }
  CsDeviceConfig config;
  config.cleaner_shader = true;
  CHECK(cs.start(&gfx, ArrayView<AmdNavi4xCpRing* const>(rings, 1), config) == CsDeviceStatus::kOk);
  CHECK(cs.start(&gfx, ArrayView<AmdNavi4xCpRing* const>(rings, 1), config) == CsDeviceStatus::kNotReady);
  CHECK(cs.started() && cs.scheduler_count() == 2 && cs.accel_working() && cs.concurrent_flush() && !cs.ce_submissions_allowed());
  const ArrayView<const amd_core::AmdCsRing> g = cs.rings(amd_core::uapi::drm::kAmdgpuHwIpGfx, 0);
  const ArrayView<const amd_core::AmdCsRing> c = cs.rings(amd_core::uapi::drm::kAmdgpuHwIpCompute, 2);
  CHECK(g.size() == 1 && g[0].id == kCsRingIdGfx && g[0].scheduler == cs.scheduler(0) && g[0].hub == 0);
  CHECK(c.size() == 1 && c[0].id == kCsRingIdComputeFirst && c[0].scheduler == cs.scheduler(1));
  CHECK(cs.rings(amd_core::uapi::drm::kAmdgpuHwIpDma, 0).empty() && cs.rings(amd_core::uapi::drm::kAmdgpuHwIpVcnDec, 0).empty());
  CHECK(cs.vmids(0) == &cs.gfx_vmids() && cs.vmids(1) == nullptr);
  CHECK(cs.job_ring(0)->config().flush_engine == job::kFlushEngineGfx && cs.job_ring(1)->config().flush_engine == 1);
  CHECK(cs.job_ring(0)->config().cond_exec && !cs.job_ring(1)->config().cond_exec && cs.job_ring(2) == nullptr);
  CHECK(cs.runtime_resume() == 0 && host.resumes == 1);
  cs.runtime_put();
  CHECK(host.puts == 1);
  host.fatal = true;
  CHECK(cs.ras_fatal());
  host.fatal = false;

  // Jobs through the schedulers: pushed, emitted by run(), retired by the next run().
  AmdNavi4xGartBuffer ibuf(rig.arena, rig.memory.gart());
  CHECK(ibuf.allocate(4096) == CpStatus::kOk);
  for (uint32_t& word : ibuf.words(0, 1024)) word = amd_core::pm4::kPaddingNop;
  JobSetup s;
  s.ibs = {{ibuf.gpu_address(), 256, 0}};
  for (uint32_t r = 0; r < 2; ++r) {
    amd_core::AmdCoreScheduler* sched = cs.scheduler(r);
    amd_core::AmdCoreScheduler::Entity* entity = sched->create_entity(amd_core::SchedPriority::kNormal, nullptr);
    CHECK(entity != nullptr);
    amd_core::AmdCsJob* job = nullptr;
    const uint64_t cookie = make_job(cs.jobs(), s, &job);
    amd_core::AmdFenceRef done = job->finished;
    uint64_t fence = 0;
    CHECK(sched->push(entity, cookie, ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
    cs.run();
    cs.run();
    CHECK(done->signaled() && done->error() == 0);
    // Suspend: the ring drains; a job pushed while suspended waits and runs after the resume.
    cs.suspend(1000);
    CHECK(cs.suspended());
    const uint64_t later = make_job(cs.jobs(), s, &job);
    amd_core::AmdFenceRef after = job->finished;
    CHECK(sched->push(entity, later, ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
    cs.run();
    CHECK(!after->signaled());
    cs.resume();
    CHECK(!cs.suspended());
    cs.run();
    cs.run();
    CHECK(after->signaled() && after->error() == 0);
    sched->destroy_entity(entity, 0);
  }
  CHECK(cs.job_ring(0)->cleaner_runs() == 0);   // isolation not enforced
  // Stop: queued jobs finish with ENODEV, the lists empty.
  gfx_engine.running = false;
  amd_core::AmdCoreScheduler::Entity* entity = cs.scheduler(0)->create_entity(amd_core::SchedPriority::kNormal, nullptr);
  amd_core::AmdCsJob* job = nullptr;
  const uint64_t cookie = make_job(cs.jobs(), s, &job);
  amd_core::AmdFenceRef stuck = job->finished;
  uint64_t fence = 0;
  CHECK(cs.scheduler(0)->push(entity, cookie, ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
  cs.run();
  cs.stop();
  CHECK(stuck->signaled() && stuck->error() == amd_core::sched_err::kEnodev);
  CHECK(!cs.started() && cs.scheduler_count() == 0 && cs.rings(amd_core::uapi::drm::kAmdgpuHwIpGfx, 0).empty() && cs.jobs().count() == 0);
  CHECK(gfx_engine.errors.empty() && compute_engine.errors.empty());
  ibuf.release();
}

void test_dcc_alignment() {
  // Navi 48 has 64 channel caches: 16 x 64 KiB = 1 MiB; Navi 44 has 32: 8 x 32 KiB; a part with 24: 32 x 24 KiB.
  CHECK(gfx12_dcc_alignment(64).value_or(0) == 1024 * 1024);
  CHECK(gfx12_dcc_alignment(32).value_or(0) == 256 * 1024);
  CHECK(gfx12_dcc_alignment(24).value_or(0) == 32ull * 24 * 1024);
  CHECK(gfx12_dcc_alignment(16).value_or(0) == 64 * 1024 && gfx12_dcc_alignment(4).value_or(0) == 4096);
  CHECK(gfx12_dcc_alignment(3).value_or(0) == 4ull * 3 * 1024 && gfx12_dcc_alignment(2).value_or(1) == 0);
  CHECK(!gfx12_dcc_alignment(0).has_value() && !gfx12_dcc_alignment(1025).has_value() && gfx12_dcc_alignment(1024).has_value());
}

// --- 10.3 user queues ---------------------------------------------------------------------------------------------------------------------
void test_userq() {
  FeatureGates none;
  FeatureGates all;
  all.user_queues_gfx_compute = all.user_queues_sdma = true;
  CHECK(userq_mqd_bytes(amd_core::userq::kIpGfx, none) == 0 && userq_mqd_bytes(amd_core::userq::kIpDma, none) == 0);
  CHECK(userq_mqd_bytes(amd_core::userq::kIpGfx, all) == mqd_gfx::kDwords * 4);
  CHECK(userq_mqd_bytes(amd_core::userq::kIpCompute, all) == mqd_compute::kDwords * 4);
  CHECK(userq_mqd_bytes(amd_core::userq::kIpDma, all) == mqd_sdma::kDwords * 4);
  CHECK(userq_mqd_bytes(3, all) == 0 && userq_mqd_bytes(7, all) == 0);
  FeatureGates sdma_only;
  sdma_only.user_queues_sdma = true;
  CHECK(userq_mqd_bytes(amd_core::userq::kIpCompute, sdma_only) == 0 && userq_mqd_bytes(amd_core::userq::kIpDma, sdma_only) != 0);
  const amd_core::UserqGfxShadowInfo info = userq_gfx_shadow_info();
  CHECK(info.shadow_bytes == 73728 && info.csa_bytes == 484 && kUserqBufferAlignment == 256);

  amd_core::UserqMqdProperties p;
  p.queue_va = 0x0000100000000000ull;
  p.queue_bytes = 64 * 1024;
  p.rptr_va = 0x0000100000100000ull;
  p.wptr_va = 0x0000100000100008ull;
  p.mqd_gpu_address = 0x0000800000400000ull;
  p.doorbell_index = 0x200;
  p.fence_address = 0x0000800000500008ull;
  p.eop_va = 0x0000100000200000ull;
  p.shadow_va = 0x0000100000300000ull;
  p.csa_va = 0x0000100000340000ull;
  UserqRegisterDefaults defaults;
  defaults.doorbell_control = 0x12;
  defaults.sdma_ib_cntl = 0x34;
  for (uint32_t ip : {amd_core::userq::kIpGfx, amd_core::userq::kIpCompute, amd_core::userq::kIpDma}) {
    p.ip_type = ip;
    const uint32_t bytes = userq_mqd_bytes(ip, all);
    std::vector<uint8_t> out(bytes + 16, 0xA5);
    CHECK(userq_build_mqd(p, defaults, all, ByteView(out.data(), out.size())) == 0);
    std::vector<uint32_t> expected(bytes / 4);
    MqdStatus s = MqdStatus::kOk;
    if (ip == amd_core::userq::kIpGfx) {
      GfxQueueConfig c;
      c.user = true;
      c.mqd_address = p.mqd_gpu_address;
      c.ring_address = p.queue_va;
      c.ring_bytes = 64 * 1024;
      c.rptr_report_address = p.rptr_va;
      c.wptr_poll_address = p.wptr_va;
      c.doorbell_index = p.doorbell_index;
      c.shadow_address = p.shadow_va;
      c.fw_work_area_address = p.csa_va;
      c.fence_address = p.fence_address;
      s = build_gfx_mqd(c, ArrayView<uint32_t>(expected.data(), expected.size()));
      CHECK(expected[510] == 0x00500008u && expected[511] == 0x00008000u);
    } else if (ip == amd_core::userq::kIpCompute) {
      ComputeQueueConfig c;
      c.kind = ComputeQueueKind::kUser;
      c.mqd_address = p.mqd_gpu_address;
      c.ring_address = p.queue_va;
      c.ring_bytes = 64 * 1024;
      c.eop_address = p.eop_va;
      c.rptr_report_address = p.rptr_va;
      c.wptr_poll_address = p.wptr_va;
      c.doorbell = true;
      c.doorbell_index = p.doorbell_index;
      c.doorbell_control_default = 0x12;
      c.fence_address = p.fence_address;
      s = build_compute_mqd(c, ArrayView<uint32_t>(expected.data(), expected.size()));
      CHECK(expected[446] == 0x00500008u && expected[447] == 0x00008000u);
    } else {
      SdmaMqdConfig c;
      c.ring_address = p.queue_va;
      c.ring_bytes = 64 * 1024;
      c.rptr_report_address = p.rptr_va;
      c.wptr_poll_address = p.wptr_va;
      c.ib_cntl = 0x34;
      c.doorbell_index = p.doorbell_index;
      c.csa_address = p.csa_va;
      c.fence_address = p.fence_address;
      s = build_sdma_mqd(c, ArrayView<uint32_t>(expected.data(), expected.size()));
    }
    CHECK(s == MqdStatus::kOk);
    bool same = true;
    for (uint32_t i = 0; i < bytes / 4; ++i) {
      const uint32_t got = out[4 * i] | uint32_t{out[4 * i + 1]} << 8 | uint32_t{out[4 * i + 2]} << 16 | uint32_t{out[4 * i + 3]} << 24;
      same &= got == expected[i];
    }
    CHECK(same);
    for (uint32_t i = bytes; i < bytes + 16; ++i) CHECK(out[i] == 0xA5);
    // Refusals write nothing.
    std::vector<uint8_t> untouched(bytes, 0xA5);
    auto clean = [&] {
      for (uint8_t b : untouched) if (b != 0xA5) return false;
      return true;
    };
    CHECK(userq_build_mqd(p, defaults, none, ByteView(untouched.data(), untouched.size())) == kEinval && clean());
    CHECK(userq_build_mqd(p, defaults, all, ByteView(untouched.data(), bytes - 4)) == kEinval && clean());
    amd_core::UserqMqdProperties q = p;
    q.queue_bytes = 3 * 4096;
    CHECK(userq_build_mqd(q, defaults, all, ByteView(untouched.data(), untouched.size())) == kEinval && clean());
    q = p;
    q.queue_va += 4;
    CHECK(userq_build_mqd(q, defaults, all, ByteView(untouched.data(), untouched.size())) == kEinval && clean());
    if (ip == amd_core::userq::kIpGfx) {
      q = p;
      q.shadow_va += 0x40;
      CHECK(userq_build_mqd(q, defaults, all, ByteView(untouched.data(), untouched.size())) == kEinval && clean());
    }
  }
  p.ip_type = 5;
  std::vector<uint8_t> any(4096, 0);
  CHECK(userq_build_mqd(p, UserqRegisterDefaults{}, all, ByteView(any.data(), any.size())) == kEinval);
}

// --- 15.2 GFXOFF ----------------------------------------------------------------------------------------------------------------------------
struct FakeGfxOffSmu final : IGfxOffSmu {
  std::atomic<uint32_t> allows{0}, disallows{0};
  std::atomic<bool> refuse_allow{false}, refuse_disallow{false};
  std::atomic<int> state{0};   // 1: allowed off
  std::atomic<bool> touched_while_off{false};
  amd_fw::SmuStatus set_gfxoff(bool allow) override {
    if (allow) {
      if (refuse_allow) return amd_fw::SmuStatus::Busy;
      ++allows;
      state = 1;
    } else {
      if (refuse_disallow) return amd_fw::SmuStatus::Failed;
      ++disallows;
      state = 0;
    }
    return amd_fw::SmuStatus::Ok;
  }
};

void test_gfxoff() {
  {
    AmdNavi4xGfxOff g;
    // Not attached: holds succeed, nothing is sent.
    CHECK(!g.attached() && g.disallow() == GfxOffStatus::kOk && g.holds() == 1);
    g.allow();
    g.allow();   // no hold: ignored
    CHECK(g.holds() == 0 && !g.allowed() && g.release_bring_up() == GfxOffStatus::kNotAttached);
  }
  {
    AmdNavi4xGfxOff g;
    FakeGfxOffSmu smu;
    g.attach(smu);
    CHECK(g.attached() && !g.allowed());
    // The bring-up hold keeps the core on: an access sends nothing.
    { GfxOffHold h(&g); CHECK(h.ok() && g.holds() == 1); }
    CHECK(smu.allows == 0 && smu.disallows == 0);
    CHECK(g.release_bring_up() == GfxOffStatus::kOk && g.allowed() && smu.allows == 1);
    CHECK(g.release_bring_up() == GfxOffStatus::kNotAttached);
    // A hold: Disallow first, Allow at its end; nested holds send one pair.
    {
      GfxOffHold a(&g);
      CHECK(a.ok() && smu.disallows == 1 && smu.state == 0 && !g.allowed());
      GfxOffHold b(&g);
      CHECK(b.ok() && smu.disallows == 1 && g.holds() == 2);
    }
    CHECK(smu.allows == 2 && g.allowed() && g.holds() == 0);
    // A refused Disallow refuses the access; the core stays allowed off.
    smu.refuse_disallow = true;
    {
      GfxOffHold h(&g);
      CHECK(!h.ok() && g.holds() == 0);
    }
    CHECK(g.counters().refused_disallows == 1 && smu.allows == 2 && g.allowed());
    smu.refuse_disallow = false;
    // A refused Allow leaves the core on (safe), counted; the next hold sends no Disallow, its end tries Allow again.
    smu.refuse_allow = true;
    { GfxOffHold h(&g); CHECK(h.ok()); }
    CHECK(!g.allowed() && g.counters().refused_allows == 1 && smu.disallows == 2);
    smu.refuse_allow = false;
    { GfxOffHold h(&g); CHECK(h.ok()); }
    CHECK(smu.disallows == 2 && smu.allows == 3 && g.allowed());
    // detach(): Disallow, then holds go through without messages.
    g.detach();
    CHECK(!g.attached() && smu.disallows == 3 && smu.state == 0);
    { GfxOffHold h(&g); CHECK(h.ok()); }
    CHECK(smu.allows == 3 && smu.disallows == 3);
    const AmdNavi4xGfxOff::Counters c = g.counters();
    CHECK(c.allow_messages == 3 && c.disallow_messages == 3);
  }
  {
    // A null controller always succeeds.
    GfxOffHold h(nullptr);
    CHECK(h.ok());
  }
  {
    // Threads: every access runs with the core on (state 0), and the messages pair up.
    AmdNavi4xGfxOff g;
    FakeGfxOffSmu smu;
    g.attach(smu);
    CHECK(g.release_bring_up() == GfxOffStatus::kOk);
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
      threads.emplace_back([&] {
        for (int i = 0; i < 2000; ++i) {
          GfxOffHold h(&g);
          if (!h.ok() || smu.state != 0) smu.touched_while_off = true;
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(!smu.touched_while_off && g.holds() == 0 && g.allowed());
    CHECK(smu.allows == smu.disallows + 1);
  }
}

// --- 15.4: the job time-out handler ------------------------------------------------------------------------------------------------------
// The engines' side as a fake: the graphics ring alone on its pipe, the two compute rings on one pipe. A successful reset restores the
// descriptor (the ring cleared) and the command processor starts again at the driver's write pointer.
struct RecoveryHost final : IAmdNavi4xRingRecoveryHost {
  struct Ring {
    AmdNavi4xCpRing* ring;
    FakeNavi4xCpEngine* engine;
  };
  std::vector<Ring> gfx_pipe, compute_pipe;
  QueueResetStatus queue_result = QueueResetStatus::kOk, pipe_result = QueueResetStatus::kOk;
  std::vector<AmdNavi4xCpRing*> queue_resets, pipe_resets;
  uint32_t succeeded = 0, failed = 0;

  std::vector<Ring>* pipe_of(const AmdNavi4xCpRing& ring) {
    for (Ring& r : gfx_pipe)
      if (r.ring == &ring) return &gfx_pipe;
    for (Ring& r : compute_pipe)
      if (r.ring == &ring) return &compute_pipe;
    return nullptr;
  }
  static void restore(Ring& r) {
    CHECK(r.ring->restore_after_reset() == CpStatus::kOk);
    r.engine->skip_to(r.ring->ring()->write_pointer());
  }
  QueueResetStatus recovery_reset_queue(AmdNavi4xCpRing& ring) override {
    queue_resets.push_back(&ring);
    if (queue_result != QueueResetStatus::kOk) return queue_result;
    for (Ring& r : *pipe_of(ring))
      if (r.ring == &ring) restore(r);
    return QueueResetStatus::kOk;
  }
  uint32_t recovery_pipe_rings(const AmdNavi4xCpRing& ring, ArrayView<AmdNavi4xCpRing*> out) override {
    std::vector<Ring>* pipe = pipe_of(ring);
    if (pipe == nullptr) return 0;
    uint32_t n = 0;
    for (Ring& r : *pipe)
      if (n < out.size()) out[n++] = r.ring;
    return n;
  }
  QueueResetStatus recovery_reset_pipe(AmdNavi4xCpRing& ring) override {
    pipe_resets.push_back(&ring);
    if (pipe_result != QueueResetStatus::kOk) return pipe_result;
    for (Ring& r : *pipe_of(ring)) restore(r);
    return QueueResetStatus::kOk;
  }
  void recovery_succeeded() override { ++succeeded; }
  void recovery_failed() override { ++failed; }
};

struct RecoveryRig {
  Rig rig;
  AmdNavi4xCpRing gfx{rig.context(), CpRingKind::kGfx, doorbell::kGfxRing0};
  AmdNavi4xCpRing c0{rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0};
  AmdNavi4xCpRing c1{rig.context(), CpRingKind::kCompute, doorbell::kComputeRing0 + 1};
  FakeNavi4xCpEngine gfx_engine{rig.gpu, rig.gart, [this] { return gfx.ring_words(); }, [this] { return gfx.rptr_address(); }};
  FakeNavi4xCpEngine c0_engine{rig.gpu, rig.gart, [this] { return c0.ring_words(); }, [this] { return c0.rptr_address(); }};
  FakeNavi4xCpEngine c1_engine{rig.gpu, rig.gart, [this] { return c1.ring_words(); }, [this] { return c1.rptr_address(); }};
  Host host;
  RecoveryHost recovery_host;
  AmdNavi4xCsDevice cs{rig.arena, rig.gpu.mmio, rig.memory.tlb(), rig.gpu.time, host};
  AmdNavi4xRingRecovery recovery{cs, recovery_host};
  AmdNavi4xGartBuffer ibuf{rig.arena, rig.memory.gart()};
  JobSetup setup;

  RecoveryRig() {
    rig.doorbells.define(doorbell::byte_offset(doorbell::kGfxRing0)).width(8).on_write([this](uint64_t v) { gfx_engine.rang(v); });
    rig.doorbells.define(doorbell::byte_offset(doorbell::kComputeRing0)).width(8).on_write([this](uint64_t v) { c0_engine.rang(v); });
    rig.doorbells.define(doorbell::byte_offset(doorbell::kComputeRing0 + 1)).width(8).on_write([this](uint64_t v) { c1_engine.rang(v); });
    CHECK(gfx.initialize(4096) == CpStatus::kOk && gfx.build_descriptor(0) == CpStatus::kOk);
    CHECK(c0.initialize(4096) == CpStatus::kOk && c0.build_descriptor(0) == CpStatus::kOk);
    CHECK(c1.initialize(4096) == CpStatus::kOk && c1.build_descriptor(0) == CpStatus::kOk);
    recovery_host.gfx_pipe = {{&gfx, &gfx_engine}};
    recovery_host.compute_pipe = {{&c0, &c0_engine}, {&c1, &c1_engine}};
    CsDeviceConfig config;
    config.timeout = &recovery;
    AmdNavi4xCpRing* const compute[2] = {&c0, &c1};
    CHECK(cs.start(&gfx, ArrayView<AmdNavi4xCpRing* const>(compute, 2), config) == CsDeviceStatus::kOk);
    CHECK(ibuf.allocate(4096) == CpStatus::kOk);
    for (uint32_t& word : ibuf.words(0, 1024)) word = amd_core::pm4::kPaddingNop;
    setup.ibs = {{ibuf.gpu_address(), 256, 0}};
  }
  ~RecoveryRig() {
    cs.stop();
    ibuf.release();
  }
  // A job pushed on scheduler `index`; its finished fence.
  amd_core::AmdFenceRef push(uint32_t index, amd_core::AmdCoreScheduler::Entity* entity) {
    amd_core::AmdCsJob* job = nullptr;
    const uint64_t cookie = make_job(cs.jobs(), setup, &job);
    amd_core::AmdFenceRef done = job->finished;
    uint64_t fence = 0;
    CHECK(cs.scheduler(index)->push(entity, cookie, ArrayView<const amd_core::SchedDependency>(), &fence) == 0);
    return done;
  }
  void time_passes() { rig.gpu.time.advance(60'000'000); }
  bool engines_clean() const { return gfx_engine.errors.empty() && c0_engine.errors.empty() && c1_engine.errors.empty(); }
};

void test_recovery_queue_level() {
  RecoveryRig r;
  amd_core::AmdCoreScheduler* sched = r.cs.scheduler(0);
  amd_core::AmdCoreScheduler::Entity* entity = sched->create_entity(amd_core::SchedPriority::kNormal, nullptr);
  CHECK(entity != nullptr);
  // The graphics engine hangs on the first job; a second job is in flight behind it.
  r.gfx_engine.running = false;
  amd_core::AmdFenceRef hung = r.push(0, entity);
  amd_core::AmdFenceRef behind = r.push(0, entity);
  r.cs.run();
  CHECK(sched->in_flight() == 2 && !hung->signaled());
  // Before the time-out nothing happens.
  r.cs.run();
  CHECK(r.recovery_host.queue_resets.empty());
  r.time_passes();
  r.cs.run();
  // The queue alone was reset; the hung job ends with ETIME, the one behind it ran again on the cleared ring and finished.
  CHECK(r.recovery_host.queue_resets.size() == 1 && r.recovery_host.queue_resets[0] == &r.gfx && r.recovery_host.pipe_resets.empty());
  r.cs.run();
  CHECK(hung->signaled() && hung->error() == amd_core::sched_err::kEtime);
  CHECK(behind->signaled() && behind->error() == 0);
  CHECK(r.recovery_host.succeeded == 1 && r.recovery_host.failed == 0 && r.recovery.queue_recoveries() == 1);
  const RingRecoveryResult last = r.recovery.last();
  CHECK(last.level == RingRecoveryLevel::kQueue && last.ring_id == kCsRingIdGfx && last.queue == QueueResetStatus::kOk);
  CHECK(!sched->stopped() && !sched->dead());
  // The ring works on: a later job finishes normally (the stale guilty mark does not catch it).
  amd_core::AmdFenceRef later = r.push(0, entity);
  r.cs.run();
  r.cs.run();
  CHECK(later->signaled() && later->error() == 0);
  // The other schedulers were never touched.
  CHECK(!r.cs.scheduler(1)->stopped() && !r.cs.scheduler(2)->stopped());
  sched->destroy_entity(entity, 0);
  CHECK(r.engines_clean());
}

void test_recovery_pipe_level() {
  RecoveryRig r;
  r.recovery_host.queue_result = QueueResetStatus::kTimeout;
  amd_core::AmdCoreScheduler* s0 = r.cs.scheduler(1);
  amd_core::AmdCoreScheduler* s1 = r.cs.scheduler(2);
  amd_core::AmdCoreScheduler::Entity* e0 = s0->create_entity(amd_core::SchedPriority::kNormal, nullptr);
  amd_core::AmdCoreScheduler::Entity* e1 = s1->create_entity(amd_core::SchedPriority::kNormal, nullptr);
  // The whole compute pipe stalls: compute ring 0's job is the one that times out first; compute ring 1 has an innocent job in flight.
  r.c0_engine.running = false;
  r.c1_engine.running = false;
  amd_core::AmdFenceRef hung = r.push(1, e0);
  amd_core::AmdFenceRef innocent = r.push(2, e1);
  r.cs.run();
  r.time_passes();
  r.cs.run();
  CHECK(r.recovery_host.queue_resets.size() == 1 && r.recovery_host.pipe_resets.size() == 1 && r.recovery_host.pipe_resets[0] == &r.c0);
  r.cs.run();
  CHECK(hung->signaled() && hung->error() == amd_core::sched_err::kEtime);
  // Compute ring 1 was reset with its pipe: its job was emitted again (not failed) and its time-out started anew, so it was not
  // recovered a second time.
  CHECK(innocent->signaled() && innocent->error() == 0);
  CHECK(r.recovery.pipe_recoveries() == 1 && r.recovery.queue_recoveries() == 0 && r.recovery_host.succeeded == 1);
  const RingRecoveryResult last = r.recovery.last();
  CHECK(last.level == RingRecoveryLevel::kPipe && last.ring_id == kCsRingIdComputeFirst && last.queue == QueueResetStatus::kTimeout);
  CHECK(!s0->stopped() && !s1->stopped() && !s0->dead() && !s1->dead() && !r.cs.scheduler(0)->stopped());
  // A time-out of compute ring 1 that was waiting for the lock while the pipe recovery ran: its scheduler runs again with a new
  // deadline, so nothing is reset and its job in flight is left alone.
  r.c1_engine.running = false;
  amd_core::AmdFenceRef waiting = r.push(2, e1);
  r.cs.run();
  CHECK(r.recovery.timed_out(*s1, 0, nullptr) == amd_core::TimeoutOutcome::kRecovered);
  CHECK(r.recovery_host.queue_resets.size() == 1 && r.recovery_host.pipe_resets.size() == 1 && !waiting->signaled() && !s1->stopped());
  r.c1_engine.resume();
  r.cs.run();
  CHECK(waiting->signaled() && waiting->error() == 0);
  s0->destroy_entity(e0, 0);
  s1->destroy_entity(e1, 0);
  CHECK(r.engines_clean());
}

void test_recovery_failure() {
  // Neither level: the scheduler is lost (ENODEV for everything it holds), and the full reset is asked for.
  {
    RecoveryRig r;
    r.recovery_host.queue_result = QueueResetStatus::kTimeout;
    r.recovery_host.pipe_result = QueueResetStatus::kTimeout;
    amd_core::AmdCoreScheduler* sched = r.cs.scheduler(0);
    amd_core::AmdCoreScheduler::Entity* entity = sched->create_entity(amd_core::SchedPriority::kNormal, nullptr);
    r.gfx_engine.running = false;
    amd_core::AmdFenceRef hung = r.push(0, entity);
    amd_core::AmdFenceRef behind = r.push(0, entity);
    amd_core::AmdFenceRef queued = r.push(0, entity);
    r.cs.run();
    r.time_passes();
    r.cs.run();
    CHECK(sched->dead() && r.recovery_host.failed == 1 && r.recovery_host.succeeded == 0 && r.recovery.failures() == 1);
    CHECK(hung->signaled() && hung->error() == amd_core::sched_err::kEnodev);
    CHECK(behind->signaled() && behind->error() == amd_core::sched_err::kEnodev);
    CHECK(queued->signaled() && queued->error() == amd_core::sched_err::kEnodev);
    CHECK(r.recovery.last().level == RingRecoveryLevel::kFailed && r.recovery.last().pipe == QueueResetStatus::kTimeout);
    // Later pushes are refused; the compute schedulers run on.
    amd_core::AmdCsJob* job = nullptr;
    const uint64_t cookie = make_job(r.cs.jobs(), r.setup, &job);
    uint64_t fence = 0;
    CHECK(sched->push(entity, cookie, ArrayView<const amd_core::SchedDependency>(), &fence) == amd_core::sched_err::kEnodev);
    r.cs.jobs().abandon(job, amd_core::sched_err::kEnodev);
    CHECK(!r.cs.scheduler(1)->dead() && !r.cs.scheduler(1)->stopped());
    sched->destroy_entity(entity, 0);
  }
  // A compute pipe that cannot be reset (no register-reset firmware): both rings of the pipe stopped for it are lost.
  {
    RecoveryRig r;
    r.recovery_host.queue_result = QueueResetStatus::kUnsupported;
    r.recovery_host.pipe_result = QueueResetStatus::kUnsupported;
    amd_core::AmdCoreScheduler* s0 = r.cs.scheduler(1);
    amd_core::AmdCoreScheduler* s1 = r.cs.scheduler(2);
    amd_core::AmdCoreScheduler::Entity* e0 = s0->create_entity(amd_core::SchedPriority::kNormal, nullptr);
    amd_core::AmdCoreScheduler::Entity* e1 = s1->create_entity(amd_core::SchedPriority::kNormal, nullptr);
    r.c0_engine.running = false;
    r.c1_engine.running = false;
    amd_core::AmdFenceRef hung = r.push(1, e0);
    amd_core::AmdFenceRef other = r.push(2, e1);
    r.cs.run();
    r.time_passes();
    r.cs.run();
    CHECK(s0->dead() && s1->dead() && r.recovery_host.failed == 1);
    CHECK(hung->error() == amd_core::sched_err::kEnodev && other->error() == amd_core::sched_err::kEnodev);
    CHECK(r.recovery.last().queue == QueueResetStatus::kUnsupported && r.recovery.last().pipe == QueueResetStatus::kUnsupported);
    CHECK(!r.cs.scheduler(0)->dead());
    s0->destroy_entity(e0, 0);
    s1->destroy_entity(e1, 0);
  }
  // A ring the host does not know (no pipe): lost without a pipe reset.
  {
    RecoveryRig r;
    r.recovery_host.queue_result = QueueResetStatus::kBadQueue;
    r.recovery_host.gfx_pipe.clear();
    r.recovery_host.gfx_pipe.push_back({nullptr, nullptr});
    amd_core::AmdCoreScheduler* sched = r.cs.scheduler(0);
    amd_core::AmdCoreScheduler::Entity* entity = sched->create_entity(amd_core::SchedPriority::kNormal, nullptr);
    r.gfx_engine.running = false;
    amd_core::AmdFenceRef hung = r.push(0, entity);
    r.cs.run();
    r.time_passes();
    r.cs.run();
    CHECK(sched->dead() && r.recovery_host.pipe_resets.empty() && r.recovery.last().pipe == QueueResetStatus::kBadQueue);
    CHECK(hung->error() == amd_core::sched_err::kEnodev);
    sched->destroy_entity(entity, 0);
  }
}

// Two threads run the schedulers while both the graphics and a compute ring hang and recover: one recovery at a time, every job ends.
void test_recovery_threads() {
  RecoveryRig r;
  amd_core::AmdCoreScheduler::Entity* eg = r.cs.scheduler(0)->create_entity(amd_core::SchedPriority::kNormal, nullptr);
  amd_core::AmdCoreScheduler::Entity* ec = r.cs.scheduler(1)->create_entity(amd_core::SchedPriority::kNormal, nullptr);
  r.gfx_engine.running = false;
  r.c0_engine.running = false;
  std::vector<amd_core::AmdFenceRef> fences;
  for (int i = 0; i < 4; ++i) {
    fences.push_back(r.push(0, eg));
    fences.push_back(r.push(1, ec));
  }
  r.cs.run();
  r.time_passes();
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&r, &go] {
      while (!go.load()) {
      }
      for (int i = 0; i < 50; ++i) r.cs.run();
    });
  }
  go.store(true);
  for (std::thread& t : threads) t.join();
  for (int i = 0; i < 4; ++i) r.cs.run();
  uint32_t etime = 0, ok = 0;
  for (const amd_core::AmdFenceRef& f : fences) {
    CHECK(f->signaled());
    etime += f->error() == amd_core::sched_err::kEtime;
    ok += f->error() == 0;
  }
  CHECK(etime == 2 && ok == fences.size() - 2);
  CHECK(r.recovery.queue_recoveries() == 2 && r.recovery_host.succeeded == 2 && r.recovery_host.failed == 0);
  r.cs.scheduler(0)->destroy_entity(eg, 0);
  r.cs.scheduler(1)->destroy_entity(ec, 0);
  CHECK(r.engines_clean());
}

}  // namespace

int main() {
  test_frame();
  test_frame_refusals();
  test_job_ring();
  test_cs_device();
  test_dcc_alignment();
  test_userq();
  test_gfxoff();
  test_recovery_queue_level();
  test_recovery_pipe_level();
  test_recovery_failure();
  test_recovery_threads();
  if (g_failed != 0) {
    printf("AmdNavi4xJobTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xJobTest: all passed\n");
  return 0;
}

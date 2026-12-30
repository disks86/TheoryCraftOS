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

// Host test of the GC 11 kernel-queue packets (Navi3x.md 10.5) and the ring and IB tests (10.6): the job layout word by word for a gfx
// job with every step, a compute job, the DE-meta block of F32 firmware, the refusals and the no-room case; the tests against a fake
// command processor that runs the ring (passing, a hung CP, a ring that is not ready).
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSubmit.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
namespace amd_core = hardware::amd_core;
using amd_core::pm4::type3_header;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;

void test_gds_backup() {
  CHECK(csa_gds_backup_address(0x100000, 0x20000, 0x10000).value_or(0) == 0x110000);
  // A tail that is not page aligned rounds up past the end of the CSA: refused.
  CHECK(!csa_gds_backup_address(0x100000, 0x20000, 0x0F800));
  CHECK(csa_gds_backup_address(0x100000, 0x20000, 0x0F000).value_or(0) == 0x111000);
  CHECK(!csa_gds_backup_address(0x100000, 0x20000, 0x30000));                           // larger than the CSA
  CHECK(!csa_gds_backup_address(0x100000, 0x20000, 0x20000));                           // would overlap the metadata
  CHECK(!csa_gds_backup_address(0x100000, 0x800, 0));                                   // no room for the metadata block
  CHECK(!csa_gds_backup_address(~uint64_t{0} - 0x100, 0x20000, 0x1000));                // wraps
}

void test_gfx_job() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  RegisterModel hub_mmio("hub", kBarBytes);
  AmdNavi3xHub hub(hub_mmio, reg::hub::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2));
  std::vector<uint32_t> ring(256, 0);
  amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  const JobIb ibs[] = {{0x0000800000400000ull, 64}, {0x0000800000500000ull, 16}};
  GfxJob job;
  job.cond_exec = true;
  job.cond_exec_gpu = 0x0000800000001000ull;
  job.hub = &hub;
  job.vm_engine = 4;
  job.pde = 0x0000004000000001ull;
  job.pipeline_sync = true;
  job.previous_fence_gpu = 0x0000800000001010ull;
  job.previous_sequence = 41;
  job.context_switch = true;
  job.tmz = true;
  job.ibs = ArrayView<const JobIb>(ibs, 2);
  job.vmid = 3;
  job.preemptible = true;
  job.fence_gpu = 0x0000800000001020ull;
  job.sequence = 42;
  job.fence_flags = amd_core::kFenceFlagInterrupt;
  CHECK(emit_job(g, w, job) == SubmitStatus::kOk);
  // 1: COND_EXEC with the count patched later.
  CHECK(ring[0] == type3_header(0x22, 3) && ring[1] == 0x00001000 && ring[2] == 0x8000 && ring[3] == 0);
  // 2: the VM flush (17 words on GFXHUB without semaphore) then WAIT_REG_MEM memory / equal / PFP / interval 4 on the previous fence.
  CHECK(ring[5] == type3_header(0x37, 3));
  const uint32_t sync = 5 + 17;
  CHECK(ring[sync] == type3_header(0x3C, 5) && ring[sync + 1] == (3u | 1u << 4 | 1u << 8) && ring[sync + 2] == 0x00001010 &&
        ring[sync + 3] == 0x8000 && ring[sync + 4] == 41 && ring[sync + 5] == 0xFFFFFFFF && ring[sync + 6] == 4);
  // 3: CONTEXT_CONTROL 0x81018003, 0.
  const uint32_t cc = sync + 7;
  CHECK(ring[cc] == type3_header(0x28, 1) && ring[cc + 1] == 0x81018003 && ring[cc + 2] == 0);
  // 4: FRAME_CONTROL begin with TMZ.
  CHECK(ring[cc + 3] == type3_header(0x90, 0) && ring[cc + 4] == 1);
  // 5: the IBs: length | VMID << 24 | PRE_ENB (bit 21).
  const uint32_t ib = cc + 5;
  CHECK(ring[ib] == type3_header(0x3F, 2) && ring[ib + 1] == 0x00400000 && ring[ib + 2] == 0x8000 &&
        ring[ib + 3] == (64u | 3u << 24 | 1u << 21));
  CHECK(ring[ib + 4] == type3_header(0x3F, 2) && ring[ib + 7] == (16u | 3u << 24 | 1u << 21));
  // The guard skips from the VM flush to the last IB.
  const uint32_t fence = ib + 8;
  CHECK(ring[4] == fence - 5);
  // 6: RELEASE_MEM: event word with the GCR bits, DATA_SEL 1 | INT_SEL 2, address, sequence.
  CHECK(ring[fence] == type3_header(0x49, 6) && ring[fence + 1] == (0x14u | 5u << 8 | 1u << 12 | 1u << 13 | 1u << 21 | 1u << 22 | 3u << 25));
  CHECK(ring[fence + 2] == (1u << 29 | 2u << 24) && ring[fence + 3] == 0x00001020 && ring[fence + 4] == 0x8000 && ring[fence + 5] == 42 &&
        ring[fence + 6] == 0 && ring[fence + 7] == 0);
  // The frame end after the fence.
  CHECK(ring[fence + 8] == type3_header(0x90, 0) && ring[fence + 9] == (1u << 28 | 1u));
  CHECK(w.written() == fence + 10);
  // The hub's registers were not touched by the CPU: the switch is in the ring.
  CHECK(hub_mmio.write_count() == 0);

  // No context switch: load enable only.
  std::vector<uint32_t> ring2(64, 0);
  amd_core::AmdCorePm4Writer w2(ArrayView<uint32_t>(ring2.data(), ring2.size()), amd_core::CpGeneration::kGfx11);
  GfxJob plain;
  plain.ibs = ArrayView<const JobIb>(ibs, 1);
  plain.fence_gpu = 0x0000800000001020ull;
  plain.sequence = 0x1'0000'0001ull;
  plain.fence_flags = amd_core::kFenceFlag64Bit;
  CHECK(emit_job(g, w2, plain) == SubmitStatus::kOk);
  CHECK(ring2[0] == type3_header(0x28, 1) && ring2[1] == 0x80000000 && ring2[3] == type3_header(0x90, 0) && ring2[4] == 0);
  CHECK(ring2[8] == 64);   // VMID 0, not preemptible
  CHECK(ring2[9] == type3_header(0x49, 6) && ring2[11] == (2u << 29) && ring2[14] == 1 && ring2[15] == 1);
  CHECK(w2.written() == 19);
}

void test_de_meta_and_compute() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  const JobIb ib[] = {{0x0000800000400000ull, 8}};
  // F32 firmware, VMID 5: the DE record precedes the IB.
  std::vector<uint32_t> ring(128, 0);
  amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  GfxJob job;
  job.ibs = ArrayView<const JobIb>(ib, 1);
  job.vmid = 5;
  job.f32_firmware = true;
  job.csa_gpu = 0x0000800000600000ull;
  job.gds_backup_gpu = 0x0000800000610000ull;
  job.fence_gpu = 0x0000800000001020ull;
  job.sequence = 7;
  CHECK(emit_job(g, w, job) == SubmitStatus::kOk);
  const uint32_t de = 5;
  CHECK(ring[de] == type3_header(0x37, 29) && ring[de + 1] == (8u << 8 | 1u << 20 | 1u << 30));
  CHECK(ring[de + 2] == 0x00600100 && ring[de + 3] == 0x8000);
  CHECK(ring[de + 4] == 0 && ring[de + 4 + 22] == 0x00610000 && ring[de + 4 + 23] == 0x8000 && ring[de + 4 + 26] == 0);
  CHECK(ring[de + 31] == type3_header(0x3F, 2) && ring[de + 34] == (8u | 5u << 24));
  // Resume: the saved record goes back with the GDS address replaced; PRE_RESUME (bit 30).
  std::vector<uint32_t> saved(kDeMetaDwords);
  for (uint32_t i = 0; i < kDeMetaDwords; ++i) saved[i] = 0x100 + i;
  std::vector<uint32_t> ring2(128, 0);
  amd_core::AmdCorePm4Writer w2(ArrayView<uint32_t>(ring2.data(), ring2.size()), amd_core::CpGeneration::kGfx11);
  job.pre_resume = true;
  job.de_resume_payload = ArrayView<const uint32_t>(saved.data(), saved.size());
  CHECK(emit_job(g, w2, job) == SubmitStatus::kOk);
  CHECK(ring2[de + 4] == 0x100 && ring2[de + 4 + 21] == 0x115 && ring2[de + 4 + 22] == 0x00610000 && ring2[de + 4 + 26] == 0x11A);
  CHECK(ring2[de + 34] == (8u | 5u << 24 | 1u << 30));
  // Resume without the saved record is refused.
  amd_core::AmdCorePm4Writer w3(ArrayView<uint32_t>(ring2.data(), ring2.size()), amd_core::CpGeneration::kGfx11);
  job.de_resume_payload = ArrayView<const uint32_t>();
  CHECK(emit_job(g, w3, job) == SubmitStatus::kBadJob && !w3.ok());
  // RS64: no record.
  std::vector<uint32_t> ring3(64, 0);
  amd_core::AmdCorePm4Writer w4(ArrayView<uint32_t>(ring3.data(), ring3.size()), amd_core::CpGeneration::kGfx11);
  job.pre_resume = false;
  job.f32_firmware = false;
  CHECK(emit_job(g, w4, job) == SubmitStatus::kOk && ring3[5] == type3_header(0x3F, 2));

  // Compute: no CONTEXT_CONTROL / FRAME_CONTROL; GDS_COMPUTE_MAX_WAVE_ID by WRITE_DATA; VALID (bit 23); pipeline sync on the ME.
  std::vector<uint32_t> ring4(64, 0);
  amd_core::AmdCorePm4Writer w5(ArrayView<uint32_t>(ring4.data(), ring4.size()), amd_core::CpGeneration::kGfx11);
  GfxJob c;
  c.compute = true;
  c.ibs = ArrayView<const JobIb>(ib, 1);
  c.vmid = 2;
  c.f32_firmware = true;   // no DE record on compute
  c.pipeline_sync = true;
  c.previous_fence_gpu = 0x0000800000001010ull;
  c.previous_sequence = 9;
  c.set_gds_max_wave_id = true;
  c.gds_max_wave_id = 0x7FF;
  c.fence_gpu = 0x0000800000001020ull;
  c.sequence = 10;
  CHECK(emit_job(g, w5, c) == SubmitStatus::kOk);
  CHECK(ring4[0] == type3_header(0x3C, 5) && ring4[1] == (3u | 1u << 4));
  CHECK(ring4[7] == type3_header(0x37, 3) && ring4[9] == 0x1260 + 0x20E8 && ring4[11] == 0x7FF);
  CHECK(ring4[12] == type3_header(0x3F, 2) && ring4[15] == (8u | 2u << 24 | 1u << 23));
  CHECK(ring4[16] == type3_header(0x49, 6) && w5.written() == 24);

  // Refusals.
  const auto refused = [&](const GfxJob& bad) {
    std::vector<uint32_t> r(128, 0);
    amd_core::AmdCorePm4Writer wr(ArrayView<uint32_t>(r.data(), r.size()), amd_core::CpGeneration::kGfx11);
    return emit_job(g, wr, bad) == SubmitStatus::kBadJob && !wr.ok() && wr.written() == 0;
  };
  GfxJob bad = c;
  bad.ibs = ArrayView<const JobIb>();
  CHECK(refused(bad));
  bad = c;
  bad.vmid = 16;
  CHECK(refused(bad));
  bad = c;
  bad.preemptible = true;
  CHECK(refused(bad));
  bad = c;
  bad.previous_fence_gpu += 2;
  CHECK(refused(bad));
  const JobIb odd[] = {{0x0000800000400002ull, 8}};
  bad = c;
  bad.ibs = ArrayView<const JobIb>(odd, 1);
  CHECK(refused(bad));
  const JobIb huge[] = {{0x0000800000400000ull, 1u << 20}};
  bad = c;
  bad.ibs = ArrayView<const JobIb>(huge, 1);
  CHECK(refused(bad));
  bad = job;
  bad.f32_firmware = true;
  bad.csa_gpu = 0;
  CHECK(refused(bad));
  bad = job;
  bad.set_gds_max_wave_id = true;
  CHECK(refused(bad));
  // A gfx9 writer is refused.
  std::vector<uint32_t> r9(64, 0);
  amd_core::AmdCorePm4Writer w9(ArrayView<uint32_t>(r9.data(), r9.size()), amd_core::CpGeneration::kGfx9);
  CHECK(emit_job(g, w9, c) == SubmitStatus::kBadJob);
  // No room: the writer fails, nothing past its room.
  std::vector<uint32_t> small(16, 0);
  amd_core::AmdCorePm4Writer ws(ArrayView<uint32_t>(small.data(), small.size()), amd_core::CpGeneration::kGfx11);
  CHECK(emit_job(g, ws, c) == SubmitStatus::kNoRoom && !ws.ok());

  // ACQUIRE_MEM.
  std::vector<uint32_t> a(8, 0);
  amd_core::AmdCorePm4Writer wa(ArrayView<uint32_t>(a.data(), a.size()), amd_core::CpGeneration::kGfx11);
  emit_acquire_mem_all(wa);
  CHECK(wa.ok() && a[0] == type3_header(0x58, 6) && a[2] == 0xFFFFFFFF && a[3] == 0x00FFFFFF && a[6] == 0xA && a[7] == 0xC3B1);
  amd_core::AmdCorePm4Writer wb(ArrayView<uint32_t>(a.data(), 7), amd_core::CpGeneration::kGfx11);
  emit_acquire_mem_all(wb);
  CHECK(!wb.ok());
}

struct CpRig {
  RegisterModel mmio{"gc", kBarBytes};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  static constexpr uint64_t kWbGpu = 0x0000800000100000ull, kIbGpu = 0x0000800000400000ull, kRingGpu = 0x0000800000200000ull;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ib_words = std::vector<uint32_t>(64, 0);
  std::vector<uint32_t> ring_words;
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  amd_core::AmdCoreRing ring;
  FakeAmdNavi3xCp cp;
  AmdNavi3xGc gc{mmio, reg::GcHeader::Gc1100};
  static amd_core::RingConfig config(amd_core::RingType type) {
    amd_core::RingConfig c;
    c.type = type;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = 0x10;
    c.doorbell_64 = true;
    return c;
  }
  explicit CpRig(amd_core::RingType type = amd_core::RingType::kGfx, uint32_t words = 1024)
      : ring_words(words, 0), ring(config(type), ArrayView<uint32_t>(ring_words.data(), ring_words.size()), kRingGpu, wb, core, &doorbells),
        cp(mmio, doorbells, 0x10, ArrayView<uint32_t>(ring_words.data(), ring_words.size()), wb_words, kWbGpu, ib_words, kIbGpu) {
    (void)ring.init();
    cp.set_rptr_slot(ring.rptr_slot());
  }
};

void test_ring_tests() {
  CpRig rig;
  const uint64_t scratch = reg::gc_byte(gc::ScratchReg0::kRegister);
  CHECK(ring_test(rig.gc, rig.ring, rig.time) == SubmitStatus::kOk && rig.ring.ready());
  CHECK(rig.mmio.writes_to(scratch) == (std::vector<uint64_t>{kRingTestPreset, kRingTestPattern}));
  CHECK(rig.ring_words[0] == type3_header(0x79, 1) && rig.ring_words[1] == 0x40 && rig.ring_words[2] == kRingTestPattern);
  CHECK(rig.ring.write_pointer() == 256 && rig.cp.bad == 0);
  // Memory form and the IB test on the same ring.
  const uint32_t used = rig.wb.used();
  CHECK(ring_test_memory(rig.ring, rig.time) == SubmitStatus::kOk && rig.wb.used() == used);
  CHECK(ib_test(rig.ring, ArrayView<uint32_t>(rig.ib_words.data(), rig.ib_words.size()), CpRig::kIbGpu, rig.time) == SubmitStatus::kOk);
  CHECK(rig.cp.ibs == 1 && rig.cp.fences == 1 && rig.wb.read(rig.ring.fence_slot()) == 1 && rig.wb.used() == used);
  CHECK(rig.ib_words[0] == type3_header(0x37, 3) && rig.ib_words[4] == kRingTestPattern);
  CHECK(ib_test(rig.ring, ArrayView<uint32_t>(rig.ib_words.data(), rig.ib_words.size()), CpRig::kIbGpu, rig.time) == SubmitStatus::kOk);
  CHECK(rig.wb.read(rig.ring.fence_slot()) == 2);
  // A hung CP: every test times out; the register / memory tests mark the ring not ready.
  rig.cp.stalled = true;
  CHECK(ib_test(rig.ring, ArrayView<uint32_t>(rig.ib_words.data(), rig.ib_words.size()), CpRig::kIbGpu, rig.time, 200) ==
        SubmitStatus::kTimeout);
  CHECK(ring_test(rig.gc, rig.ring, rig.time, 200) == SubmitStatus::kTimeout && !rig.ring.ready());
  rig.ring.set_ready(true);
  CHECK(ring_test_memory(rig.ring, rig.time, 200) == SubmitStatus::kTimeout && !rig.ring.ready());
  // Bad arguments.
  CHECK(ib_test(rig.ring, ArrayView<uint32_t>(rig.ib_words.data(), 4), CpRig::kIbGpu, rig.time) == SubmitStatus::kBadJob);
  CHECK(ib_test(rig.ring, ArrayView<uint32_t>(rig.ib_words.data(), 8), CpRig::kIbGpu + 2, rig.time) == SubmitStatus::kBadJob);
  // A compute ring: the IB carries VALID.
  CpRig compute(amd_core::RingType::kCompute);
  CHECK(ib_test(compute.ring, ArrayView<uint32_t>(compute.ib_words.data(), compute.ib_words.size()), CpRig::kIbGpu, compute.time) ==
        SubmitStatus::kOk);
  CHECK((compute.ring_words[3] & (1u << 23)) != 0);
  // An SDMA ring is not for these tests.
  CpRig sdma(amd_core::RingType::kSdma);
  CHECK(ring_test(sdma.gc, sdma.ring, sdma.time) == SubmitStatus::kBadJob);
  // A BAR that does not reach SCRATCH_REG0.
  RegisterModel small("small", 0x1000);
  AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
  CpRig other;
  CHECK(ring_test(tiny, other.ring, other.time) == SubmitStatus::kUnreachable && small.write_count() == 0);
}

// 16.4 / 10.5: the shadow binding of a kernel gfx queue, word by word; the refusals; no room.
// 11.2: the clear state a kernel gfx ring starts with.
void test_clear_state() {
  CpRig rig(amd_core::RingType::kGfx, 2048);
  CHECK(submit_clear_state(rig.gc, rig.ring, 0) == SubmitStatus::kOk);
  CHECK(rig.mmio.peek(reg::gc_byte(gc::CpMaxContext::at(reg::GcHeader::Gc1100))) == 7);
  CHECK(rig.mmio.peek(reg::gc_byte(gc::CpDeviceId::at(reg::GcHeader::Gc1100))) == 1);
  // The ring holds build_clear_state()'s words from position 0, then padding; the CP ran all of it.
  std::vector<uint32_t> want(clear_state_words(), 0);
  CHECK(build_clear_state(ArrayView<uint32_t>(want.data(), want.size())));
  bool same = true;
  for (uint32_t i = 0; i < want.size(); ++i) same &= rig.ring_words[i] == want[i];
  CHECK(same && rig.ring.write_pointer() % 256 == 0 && rig.ring.write_pointer() >= want.size());
  CHECK(rig.cp.packets_of(0x4A).size() == 2 && rig.cp.packets_of(0x12).size() == 1 && rig.cp.bad == 0);
  // Gfx ring 1: CLEAR_STATE 0 only, no MMIO.
  CpRig one(amd_core::RingType::kGfx, 2048);
  CHECK(submit_clear_state(one.gc, one.ring, 1) == SubmitStatus::kOk);
  CHECK(one.ring_words[0] == amd_core::pm4::type3_header(0x12, 0) && one.ring_words[1] == 0);
  CHECK(one.mmio.writes_to(reg::gc_byte(gc::CpMaxContext::at(reg::GcHeader::Gc1100))).empty());
  // Refusals: a third gfx ring, a compute ring; a ring too small takes nothing.
  CHECK(submit_clear_state(one.gc, one.ring, 2) == SubmitStatus::kBadJob);
  CpRig compute(amd_core::RingType::kCompute, 2048);
  CHECK(submit_clear_state(compute.gc, compute.ring, 0) == SubmitStatus::kBadJob && compute.ring.write_pointer() == 0);
  CpRig small(amd_core::RingType::kGfx, 512);
  CHECK(submit_clear_state(small.gc, small.ring, 0) == SubmitStatus::kNoRoom);
  CHECK(small.ring.write_pointer() == 0 && small.cp.packets.empty());
}

void test_shadow_binding() {
  CHECK(!kKernelGfxShadowingDefault);   // 16.4: off for kernel queues on GFX11
  std::vector<uint32_t> ring(64, 0xFFFFFFFFu);
  amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  ShadowBinding b;
  b.cond_exec_gpu = 0x0000800000002000ull;
  b.shadow_gpu = 0x0000800012345600ull;
  b.gds_backup_gpu = 0x0000800000010000ull;
  b.csa_gpu = 0x0000800000020100ull;
  b.ib_vmid = 5;
  b.init_shadow = true;
  CHECK(emit_shadow_binding(w, b) == SubmitStatus::kOk && w.written() == 14);
  CHECK(ring[0] == type3_header(0x22, 3));
  CHECK(ring[1] == 0x00002000u && ring[2] == 0x00008000u && ring[3] == 0);
  CHECK(ring[4] == 9);                                    // the nine words of SET_Q_PREEMPTION_MODE are skipped when the slot is 0
  CHECK(ring[5] == type3_header(0xF0, 7));
  CHECK(ring[6] == 0x12345600u && ring[7] == 0x00008000u);
  CHECK(ring[8] == 0x00010000u && ring[9] == 0x00008000u);
  CHECK(ring[10] == 0x00020100u && ring[11] == 0x00008000u);
  CHECK(ring[12] == 5 && ring[13] == 1);
  // No shadow, VMID 0, no initialisation: the "unbind" form.
  {
    std::vector<uint32_t> r(64, 0);
    amd_core::AmdCorePm4Writer w2(ArrayView<uint32_t>(r.data(), r.size()), amd_core::CpGeneration::kGfx11);
    ShadowBinding none;
    none.cond_exec_gpu = 0x1000;
    CHECK(emit_shadow_binding(w2, none) == SubmitStatus::kOk && w2.written() == 14 && r[12] == 0 && r[13] == 0 && r[6] == 0);
  }
  // Refusals.
  auto refused = [](const ShadowBinding& bad, amd_core::CpGeneration generation = amd_core::CpGeneration::kGfx11) {
    std::vector<uint32_t> r(64, 0);
    amd_core::AmdCorePm4Writer wb(ArrayView<uint32_t>(r.data(), r.size()), generation);
    return emit_shadow_binding(wb, bad) == SubmitStatus::kBadJob && !wb.ok() && wb.written() == 0;
  };
  ShadowBinding bad = b;
  bad.shadow_gpu += 0x80;                                  // not 256-byte aligned
  CHECK(refused(bad));
  bad = b;
  bad.csa_gpu |= 4;
  CHECK(refused(bad));
  bad = b;
  bad.gds_backup_gpu = 1ull << 48;                         // beyond the 48-bit GPU address space
  CHECK(refused(bad));
  bad = b;
  bad.cond_exec_gpu |= 2;
  CHECK(refused(bad));
  bad = b;
  bad.ib_vmid = 16;
  CHECK(refused(bad));
  bad = b;
  bad.shadow_gpu = 0;                                      // a VMID without a shadow address
  CHECK(refused(bad));
  CHECK(refused(b, amd_core::CpGeneration::kGfx10));
  // No room: the guard fits, the packet does not; and nothing fits at all.
  for (const uint32_t size : {7u, 3u}) {
    std::vector<uint32_t> r(size, 0);
    amd_core::AmdCorePm4Writer ws(ArrayView<uint32_t>(r.data(), r.size()), amd_core::CpGeneration::kGfx11);
    CHECK(emit_shadow_binding(ws, b) == SubmitStatus::kNoRoom && !ws.ok());
  }
}

}  // namespace

// The CS-job fields of GfxJob (M3): the GDS words after the VM switch, ACQUIRE_MEM, FRAME_CONTROL per IB, PRE_ENB per IB, the user
// fence; job_words() bounds what emit_job writes; the refusals.
void test_cs_fields() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  RegisterModel hub_mmio("hub", kBarBytes);
  AmdNavi3xHub hub(hub_mmio, reg::hub::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2));
  std::vector<uint32_t> ring(512, 0);
  JobIb ibs[3] = {{0x0000800000400000ull, 8}, {0x0000800000500000ull, 8}, {0x0000800000600000ull, 8}};
  ibs[0].preemptible = true;
  ibs[1].secure = true;
  const uint32_t extra[2] = {type3_header(0x10, 0), 0};
  GfxJob job;
  job.hub = &hub;
  job.vm_engine = 2;
  job.pde = 0x0000004000000001ull;
  job.vm_extra = ArrayView<const uint32_t>(extra, 2);
  job.pipeline_sync = true;
  job.previous_fence_gpu = 0x0000800000001010ull;
  job.previous_sequence = 6;
  job.context_switch = true;
  job.memory_sync = true;
  job.per_ib_secure = true;
  job.ibs = ArrayView<const JobIb>(ibs, 3);
  job.vmid = 4;
  job.user_fence = true;
  job.user_fence_gpu = 0x0000800000002000ull;
  job.user_fence_value = 0x1234'0000'0042ull;
  job.fence_gpu = 0x0000800000001020ull;
  job.sequence = 7;
  job.fence_flags = amd_core::kFenceFlagInterrupt;
  amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  CHECK(emit_job(g, w, job) == SubmitStatus::kOk);
  // The bound counts the MMHUB semaphore (12 words) that GFXHUB does not take.
  CHECK(w.written() + 12 == job_words(job));
  // The VM switch is 17 words; the extra words follow it, then the pipeline sync.
  CHECK(ring[17] == extra[0] && ring[18] == 0 && ring[19] == type3_header(0x3C, 5));
  uint32_t at = 19 + 7;
  CHECK(ring[at] == type3_header(0x28, 1) && ring[at + 1] == 0x81018003u);
  at += 3;
  CHECK(ring[at] == type3_header(0x90, 0) && ring[at + 1] == 0);   // begin, not secure (IB 0)
  at += 2;
  CHECK(ring[at] == type3_header(0x58, 6) && ring[at + 7] == kAcquireMemGcrAll);
  at += 8;
  CHECK(ring[at] == type3_header(0x3F, 2) && ring[at + 3] == (8u | 4u << 24 | 1u << 21));   // PRE_ENB on IB 0 only
  at += 4;
  CHECK(ring[at] == type3_header(0x90, 0) && ring[at + 1] == (1u << 28) && ring[at + 2] == type3_header(0x90, 0) && ring[at + 3] == 1u);
  at += 4;
  CHECK(ring[at] == type3_header(0x3F, 2) && ring[at + 3] == (8u | 4u << 24));
  at += 4;
  CHECK(ring[at] == type3_header(0x90, 0) && ring[at + 1] == (1u << 28 | 1u) && ring[at + 2] == type3_header(0x90, 0) && ring[at + 3] == 0);
  at += 4;
  CHECK(ring[at] == type3_header(0x3F, 2));
  at += 4;
  // The user fence: 64 bits (DATA_SEL 2), no interrupt; then the ring fence and the frame end.
  CHECK(ring[at] == type3_header(0x49, 6) && ring[at + 2] == (2u << 29) && ring[at + 3] == 0x00002000 && ring[at + 5] == 0x42 &&
        ring[at + 6] == 0x1234);
  at += 8;
  CHECK(ring[at] == type3_header(0x49, 6) && ring[at + 2] == (1u << 29 | 2u << 24) && ring[at + 5] == 7);
  at += 8;
  CHECK(ring[at] == type3_header(0x90, 0) && ring[at + 1] == (1u << 28) && w.written() == at + 2);

  // Refusals: an unaligned or missing user fence, per-IB TMZ together with the job's, a secure or preemptible IB on a compute ring.
  auto refused = [&](const GfxJob& bad) {
    std::vector<uint32_t> r(512, 0);
    amd_core::AmdCorePm4Writer bw(ArrayView<uint32_t>(r.data(), r.size()), amd_core::CpGeneration::kGfx11);
    return emit_job(g, bw, bad) == SubmitStatus::kBadJob && !bw.ok();
  };
  GfxJob bad = job;
  bad.user_fence_gpu = 0x0000800000002004ull;
  CHECK(refused(bad));
  bad = job;
  bad.user_fence_gpu = 0;
  CHECK(refused(bad));
  bad = job;
  bad.tmz = true;
  CHECK(refused(bad));
  bad = job;
  bad.compute = true;
  bad.per_ib_secure = false;
  bad.hub = nullptr;
  CHECK(refused(bad));   // IB 1 is secure, IB 0 preemptible
  // A writer one word short of the frame runs out of room.
  std::vector<uint32_t> small(w.written() - 1, 0);
  amd_core::AmdCorePm4Writer sw(ArrayView<uint32_t>(small.data(), small.size()), amd_core::CpGeneration::kGfx11);
  CHECK(emit_job(g, sw, job) == SubmitStatus::kNoRoom);
}

int main() {
  test_gds_backup();
  test_gfx_job();
  test_de_meta_and_compute();
  test_ring_tests();
  test_shadow_binding();
  test_clear_state();
  test_cs_fields();
  if (g_failed) {
    printf("AmdNavi3xSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xSubmitTest: all passed\n");
  return 0;
}

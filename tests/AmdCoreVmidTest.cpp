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

// Host test of the kernel-queue VMID manager and the VM ioctl (AmdgpuCore.md 9.8, 17.1 VM): the round robin over the graphics
// VMIDs of vmid_partition(), idle and busy VMIDs (same-ring users only needing emission without concurrent flushes), the fairness
// fence, reuse by the same VM and every reason to flush (never flushed, a foreign unfinished flush, page-table changes, the CPU
// updating the tables), the GDS partition switch, the VM part's plan (GPU reset, PASID mapping, SPM for the reserved VMID, pipeline
// sync), the reserved VMID (ENOENT for a second VM, starvation guard, back to the LRU), the VM ending, reset_all, VM ioctl argument
// rules with every bit of the argument flipped, out of memory at every allocation, and four threads grabbing at once.
#include <stdio.h>
#include <atomic>
#include <random>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"

using namespace hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Job {
  AmdFenceRef finished, scheduled;
  explicit Job(drivertest::DmaArena& arena) : finished(AmdFenceRef::make(arena)), scheduled(AmdFenceRef::make(arena)) {}
  void done() {
    scheduled->signal(0);
    finished->signal(0);
  }
};

VmidRequest request(uint64_t owner, uint64_t pd, uint64_t tlb, uint32_t ring = 1) {
  VmidRequest r;
  r.owner = owner;
  r.pd_address = pd;
  r.tlb_seq = tlb;
  r.pasid = static_cast<uint32_t>(owner);
  r.ring = ring;
  return r;
}

// A flush emitted for `grant` with an already finished fence.
void flushed(drivertest::DmaArena& arena, AmdCoreVmidManager& m, const VmidGrant& g, uint32_t ring, uint32_t pasid, uint32_t reset = 0) {
  const VmidFlushPlan plan = m.prepare_flush(g, pasid, reset, AmdCoreVmidManager::RingAbilities{});
  m.flush_emitted(g.vmid, plan, amd_signaled_fence(arena), ring, pasid, reset);
}

void test_partition_and_lru() {
  drivertest::DmaArena arena;
  VmidPolicy policy;
  const VmidPartition part = vmid_partition(IpVersion{11, 0, 0, 0, 0}, policy);
  CHECK(part.graphics_mask == 0x00FE);
  AmdCoreVmidManager m(arena, part.graphics_mask, true);
  uint8_t lru[16] = {};
  CHECK(m.lru(ArrayView<uint8_t>(lru, 16)) == 7);
  for (uint32_t i = 0; i < 7; ++i) CHECK(lru[i] == i + 1);
  // Bit 0 is never handed out.
  AmdCoreVmidManager zero(arena, 0x0003, true);
  CHECK(zero.mask() == 0x0002 && zero.lru(ArrayView<uint8_t>(lru, 16)) == 1 && lru[0] == 1);
  AmdCoreVmidManager none(arena, 0, true);
  Job j(arena);
  VmidRingWait w;
  VmidGrant g;
  AmdFenceRef wait;
  CHECK(none.grab(request(1, 0x1000, 1), w, j.finished, j.scheduled, &g, &wait) == uapi_err::kEinval);
  CHECK(m.grab(request(0, 0x1000, 1), w, j.finished, j.scheduled, &g, &wait) == uapi_err::kEinval);   // no owner
  CHECK(m.grab(request(1, 0x1000, 1), w, AmdFenceRef(), j.scheduled, &g, &wait) == uapi_err::kEinval);
}

void test_reuse_and_flush_reasons() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, true);
  VmidRingWait w;
  AmdFenceRef wait;
  // First job: the most recently used idle VMID (7), always flushed.
  Job a(arena);
  VmidGrant g;
  CHECK(m.grab(request(100, 0x1000, 5), w, a.finished, a.scheduled, &g, &wait) == 0 && !wait);
  CHECK(g.vmid == 7 && g.needs_flush && !g.gds_switch && !g.reserved);
  CHECK(m.owner_of(7) == 100);
  // Same VM while the first runs: reused; its flush was never emitted, so it flushes again.
  Job b(arena);
  VmidGrant g2;
  CHECK(m.grab(request(100, 0x1000, 5), w, b.finished, b.scheduled, &g2, &wait) == 0 && g2.vmid == 7 && g2.needs_flush);
  flushed(arena, m, g2, 1, 100);
  // Flushed on this ring and nothing changed: no flush.
  Job c(arena);
  VmidGrant g3;
  CHECK(m.grab(request(100, 0x1000, 5), w, c.finished, c.scheduled, &g3, &wait) == 0 && g3.vmid == 7 && !g3.needs_flush);
  // The page tables changed: flush.
  Job e(arena);
  VmidGrant g4;
  CHECK(m.grab(request(100, 0x1000, 6), w, e.finished, e.scheduled, &g4, &wait) == 0 && g4.vmid == 7 && g4.needs_flush);
  // A flush by another ring that has not finished yet: flush here too.
  {
    const VmidFlushPlan plan = m.prepare_flush(g4, 100, 0, AmdCoreVmidManager::RingAbilities{});
    AmdFenceRef pending = AmdFenceRef::make(arena);
    m.flush_emitted(g4.vmid, plan, pending, 2, 100, 0);
    Job f(arena);
    VmidGrant g5;
    CHECK(m.grab(request(100, 0x1000, 6), w, f.finished, f.scheduled, &g5, &wait) == 0 && g5.vmid == 7 && g5.needs_flush);
    pending->signal(0);
    flushed(arena, m, g5, 1, 100);
    f.done();
  }
  // The CPU updates the tables: every job flushes.
  {
    Job f(arena);
    VmidGrant g6;
    VmidRequest r = request(100, 0x1000, 6);
    r.cpu_updates = true;
    CHECK(m.grab(r, w, f.finished, f.scheduled, &g6, &wait) == 0 && g6.vmid == 7 && g6.needs_flush);
    f.done();
  }
  // Another page directory: not reused; the next idle one (6, as 7 is busy) is taken and flushed.
  Job h(arena);
  VmidGrant g7;
  CHECK(m.grab(request(100, 0x2000, 6), w, h.finished, h.scheduled, &g7, &wait) == 0 && g7.vmid == 6 && g7.needs_flush);
  // Another GDS partition: not reused either; the switch is reported when the VMID had another one.
  Job k(arena);
  VmidGrant g8;
  VmidRequest gds = request(100, 0x2000, 6);
  gds.resources.gds_size = 4;
  CHECK(m.grab(gds, w, k.finished, k.scheduled, &g8, &wait) == 0 && g8.vmid == 5);
  CHECK(g8.gds_switch);   // VMID 5 had no partition
  CHECK(g8.needs_flush);
  a.done(); b.done(); c.done(); e.done(); h.done(); k.done();
  // Idle again: VMID 5 (most recently used, idle) taken by a job without GDS switches back.
  Job l(arena);
  VmidGrant g9;
  CHECK(m.grab(request(200, 0x3000, 1), w, l.finished, l.scheduled, &g9, &wait) == 0 && g9.vmid == 5 && g9.gds_switch);
  l.done();
}

void test_busy_and_fairness() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x000E, true);   // VMIDs 1 to 3
  VmidRingWait w1, w2;
  AmdFenceRef wait;
  std::vector<std::unique_ptr<Job>> jobs;
  std::vector<uint32_t> got;
  for (uint32_t i = 0; i < 3; ++i) {
    jobs.push_back(std::make_unique<Job>(arena));
    VmidGrant g;
    CHECK(m.grab(request(10 + i, 0x1000 * (i + 1), 1), w1, jobs.back()->finished, jobs.back()->scheduled, &g, &wait) == 0 && !wait);
    got.push_back(g.vmid);
  }
  CHECK(got[0] == 3 && got[1] == 2 && got[2] == 1);
  // All busy: wait for the least recently used one's user (VMID 3, job 0); the ring remembers it.
  Job x(arena);
  VmidGrant g;
  CHECK(m.grab(request(20, 0x9000, 1), w1, x.finished, x.scheduled, &g, &wait) == 0 && wait.get() == jobs[0]->finished.get());
  CHECK(w1.fence.get() == jobs[0]->finished.get());
  // Fairness: while that fence is pending, even a job that could reuse its VMID waits on this ring.
  CHECK(m.grab(request(10, 0x1000, 1), w1, x.finished, x.scheduled, &g, &wait) == 0 && wait.get() == jobs[0]->finished.get());
  // Another ring has its own fairness state, but with concurrent flushes every user counts: all three are busy for it too.
  wait = AmdFenceRef();
  CHECK(m.grab(request(10, 0x1000, 1, 2), w2, x.finished, x.scheduled, &g, &wait) == 0 && wait.get() == jobs[0]->finished.get());
  jobs[0]->done();
  jobs[1]->done();
  Job y(arena);
  CHECK(m.grab(request(20, 0x9000, 1), w1, y.finished, y.scheduled, &g, &wait) == 0 && !wait && g.vmid == 2);
  x.done(); y.done(); jobs[2]->done();
}

void test_same_ring_scheduled() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x0002, false);   // VMID 1 only, no concurrent flushes
  VmidRingWait w;
  AmdFenceRef wait;
  Job a(arena);
  VmidGrant g;
  CHECK(m.grab(request(1, 0x1000, 1, 7), w, a.finished, a.scheduled, &g, &wait) == 0 && g.vmid == 1);
  // A user of the same ring that is not emitted yet: wait for its emission.
  Job b(arena);
  CHECK(m.grab(request(2, 0x2000, 1, 7), w, b.finished, b.scheduled, &g, &wait) == 0 && wait.get() == a.scheduled.get());
  a.scheduled->signal(0);
  w.fence = AmdFenceRef();
  wait = AmdFenceRef();
  // Emitted on the same ring: idle for this ring though still running.
  CHECK(m.grab(request(2, 0x2000, 1, 7), w, b.finished, b.scheduled, &g, &wait) == 0 && !wait && g.vmid == 1 && g.needs_flush);
  // From another ring it is busy until it finished.
  Job c(arena);
  VmidRingWait w2;
  CHECK(m.grab(request(3, 0x3000, 1, 8), w2, c.finished, c.scheduled, &g, &wait) == 0 && wait.get() == a.finished.get());
  // Without concurrent flushes a VMID of the same VM that needs a flush is not reused while busy: VM 2 again, tables changed.
  a.done();
  b.scheduled->signal(0);
  wait = AmdFenceRef();
  w2.fence = AmdFenceRef();
  Job e(arena);
  CHECK(m.grab(request(2, 0x2000, 9, 8), w2, e.finished, e.scheduled, &g, &wait) == 0);
  CHECK(wait.get() == b.finished.get());   // b runs on ring 7 still: busy for ring 8
  b.done(); c.done(); e.done();
}

void test_plan() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, true);
  VmidRingWait w;
  AmdFenceRef wait;
  Job a(arena);
  VmidGrant g;
  CHECK(m.grab(request(1, 0x1000, 1), w, a.finished, a.scheduled, &g, &wait) == 0);
  AmdCoreVmidManager::RingAbilities all;
  VmidFlushPlan p = m.prepare_flush(g, 1, 0, all);
  CHECK(p.vm_flush && p.pasid_mapping && !p.gds_switch && !p.spm_update && p.pipeline_sync && p.emits_fence());
  // A ring that cannot emit a piece leaves it out.
  AmdCoreVmidManager::RingAbilities none;
  none.vm_flush = none.pasid_mapping = none.gds_switch = none.spm_update = false;
  p = m.prepare_flush(g, 1, 0, none);
  CHECK(!p.vm_flush && !p.pasid_mapping && !p.emits_fence() && p.pipeline_sync);
  // After the flush and mapping, with the same PASID nothing is needed.
  flushed(arena, m, g, 1, 1);
  a.done();
  Job b(arena);
  CHECK(m.grab(request(1, 0x1000, 1), w, b.finished, b.scheduled, &g, &wait) == 0 && !g.needs_flush);
  p = m.prepare_flush(g, 1, 0, all);
  CHECK(!p.vm_flush && !p.pasid_mapping && !p.pipeline_sync && !p.emits_fence());
  // Another PASID: remap only.
  p = m.prepare_flush(g, 2, 0, all);
  CHECK(!p.vm_flush && p.pasid_mapping);
  // A GPU reset since the VMID's flush: everything again.
  p = m.prepare_flush(g, 1, 1, all);
  CHECK(p.vm_flush && p.pasid_mapping && p.gds_switch && p.spm_update && p.pipeline_sync);
  // The compute VM bug: a pipeline sync every time.
  AmdCoreVmidManager::RingAbilities bug;
  bug.compute_vm_bug = true;
  p = m.prepare_flush(g, 1, 0, bug);
  CHECK(p.pipeline_sync && !p.vm_flush);
  // A mapping fence that has not finished: map again.
  m.flush_emitted(g.vmid, VmidFlushPlan{false, true, false, false, false}, AmdFenceRef::make(arena), 1, 1, 0);
  p = m.prepare_flush(g, 1, 0, all);
  CHECK(p.pasid_mapping && !p.vm_flush);
  // reset_all: the owner is forgotten, so the next job flushes.
  b.done();
  m.reset_all();
  Job c(arena);
  CHECK(m.grab(request(1, 0x1000, 1), w, c.finished, c.scheduled, &g, &wait) == 0 && g.needs_flush);
  c.done();
  // Bad grants plan nothing.
  VmidGrant bad;
  bad.vmid = 16;
  p = m.prepare_flush(bad, 1, 0, all);
  CHECK(!p.vm_flush && !p.pipeline_sync);
  m.flush_emitted(0, p, AmdFenceRef(), 0, 0, 0);
}

void test_reserved() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, false);
  CHECK(m.reserve(0) == uapi_err::kEinval);
  CHECK(m.reserve(50) == 0 && m.uses_reserved(50) && !m.uses_reserved(51));
  CHECK(m.reserve(50) == 0);
  CHECK(m.reserve(51) == uapi_err::kEnoent);
  uint8_t lru[16] = {};
  CHECK(m.lru(ArrayView<uint8_t>(lru, 16)) == 6 && lru[0] == 2);   // VMID 1 (least recently used) left the round robin
  VmidRingWait w;
  AmdFenceRef wait;
  Job a(arena);
  VmidGrant g;
  CHECK(m.grab(request(50, 0x1000, 1), w, a.finished, a.scheduled, &g, &wait) == 0 && !wait && g.vmid == 1 && g.reserved && g.needs_flush);
  VmidFlushPlan p = m.prepare_flush(g, 50, 0, AmdCoreVmidManager::RingAbilities{});
  CHECK(p.spm_update && p.vm_flush);
  m.flush_emitted(g.vmid, p, amd_signaled_fence(arena), 1, 50, 0);
  // While its user runs, a job of the same VM needing no flush uses it at once.
  Job b(arena);
  CHECK(m.grab(request(50, 0x1000, 1), w, b.finished, b.scheduled, &g, &wait) == 0 && !wait && g.vmid == 1 && !g.needs_flush);
  // Tables changed and no concurrent flushes: wait for its users first (and the starvation guard clears its directory).
  Job c(arena);
  CHECK(m.grab(request(50, 0x1000, 2), w, c.finished, c.scheduled, &g, &wait) == 0 && wait);
  a.done(); b.done();
  wait = AmdFenceRef();
  CHECK(m.grab(request(50, 0x1000, 2), w, c.finished, c.scheduled, &g, &wait) == 0 && !wait && g.vmid == 1 && g.needs_flush);
  c.done();
  // Other VMs never get it.
  for (uint32_t i = 0; i < 6; ++i) {
    Job j(arena);
    CHECK(m.grab(request(60 + i, 0x5000 + i, 1), w, j.finished, j.scheduled, &g, &wait) == 0 && g.vmid != 1);
    j.done();
  }
  m.unreserve(51);   // not the holder: nothing
  CHECK(m.uses_reserved(50));
  m.unreserve(50);
  CHECK(!m.uses_reserved(50) && m.lru(ArrayView<uint8_t>(lru, 16)) == 7 && lru[0] == 1);
  m.unreserve(50);
  CHECK(m.reserve(51) == 0);
  m.release_owner(51);
  CHECK(!m.uses_reserved(51) && m.reserve(52) == 0);
}

void test_release_owner() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, true);
  VmidRingWait w;
  AmdFenceRef wait;
  Job a(arena);
  VmidGrant g;
  CHECK(m.grab(request(9, 0x1000, 1), w, a.finished, a.scheduled, &g, &wait) == 0);
  flushed(arena, m, g, 1, 9);
  a.done();
  m.release_owner(9);
  CHECK(m.owner_of(g.vmid) == 0);
  // A new VM that happens to get the same value and directory flushes all the same.
  Job b(arena);
  CHECK(m.grab(request(9, 0x1000, 1), w, b.finished, b.scheduled, &g, &wait) == 0 && g.needs_flush);
  b.done();
}

int vm_ioctl(AmdCoreVmidManager& m, uint64_t owner, uint32_t op, uint32_t flags, uint32_t size = 8) {
  uint8_t b[8] = {};
  (void)uapi_put(ByteView(b, 8), d::drm_amdgpu_vm::in_op, op);
  (void)uapi_put(ByteView(b, 8), d::drm_amdgpu_vm::in_flags, flags);
  return amdgpu_ioctl_vm(ByteView(b, size), m, owner);
}

void test_vm_ioctl() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, true);
  CHECK(vm_ioctl(m, 1, d::kAmdgpuVmOpReserveVmid, 1) == uapi_err::kEinval);
  CHECK(!m.uses_reserved(1));
  CHECK(vm_ioctl(m, 1, 0, 0) == uapi_err::kEinval);
  CHECK(vm_ioctl(m, 1, 3, 0) == uapi_err::kEinval);
  CHECK(vm_ioctl(m, 1, d::kAmdgpuVmOpReserveVmid, 0, 4) == uapi_err::kEinval);   // short argument
  CHECK(vm_ioctl(m, 1, d::kAmdgpuVmOpReserveVmid, 0) == 0 && m.uses_reserved(1));
  CHECK(vm_ioctl(m, 1, d::kAmdgpuVmOpReserveVmid, 0) == 0);
  CHECK(vm_ioctl(m, 2, d::kAmdgpuVmOpReserveVmid, 0) == uapi_err::kEnoent);
  CHECK(vm_ioctl(m, 2, d::kAmdgpuVmOpUnreserveVmid, 0) == 0 && m.uses_reserved(1));
  CHECK(vm_ioctl(m, 1, d::kAmdgpuVmOpUnreserveVmid, 0) == 0 && !m.uses_reserved(1));
  CHECK(vm_ioctl(m, 1, d::kAmdgpuVmOpUnreserveVmid, 0) == 0);
  // Every bit of a valid request flipped: only op and flag values the rules allow succeed.
  for (uint32_t bit = 0; bit < 64; ++bit) {
    uint8_t b[8] = {};
    (void)uapi_put(ByteView(b, 8), d::drm_amdgpu_vm::in_op, d::kAmdgpuVmOpReserveVmid);
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t op = static_cast<uint32_t>(*uapi_get(ConstByteView(b, 8), d::drm_amdgpu_vm::in_op));
    const uint32_t flags = static_cast<uint32_t>(*uapi_get(ConstByteView(b, 8), d::drm_amdgpu_vm::in_flags));
    const int r = amdgpu_ioctl_vm(ByteView(b, 8), m, 7);
    const bool valid = flags == 0 && (op == d::kAmdgpuVmOpReserveVmid || op == d::kAmdgpuVmOpUnreserveVmid);
    CHECK((r == 0) == valid);
    if (r != 0) CHECK(r == uapi_err::kEinval);
    m.unreserve(7);
  }
}

void test_out_of_memory() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, true);
  VmidRingWait w;
  bool ok = false, failed = false;
  std::vector<std::unique_ptr<Job>> jobs;
  for (uint32_t i = 0; i < 8; ++i) {
    jobs.push_back(std::make_unique<Job>(arena));
    AmdFenceRef wait;
    VmidGrant g;
    uint8_t before[16] = {}, after[16] = {};
    (void)m.lru(ArrayView<uint8_t>(before, 16));
    const uint64_t owner = m.owner_of(7);
    arena.fail_after(i % 2);
    const int r = m.grab(request(1 + i, 0x1000, 1), w, jobs.back()->finished, jobs.back()->scheduled, &g, &wait);
    arena.clear_failures();
    CHECK(r == 0 || r == uapi_err::kEnomem);
    if (r != 0) {
      // Nothing changed: the round robin and the owners are as they were.
      failed = true;
      (void)m.lru(ArrayView<uint8_t>(after, 16));
      for (uint32_t k = 0; k < 16; ++k) CHECK(before[k] == after[k]);
      CHECK(m.owner_of(7) == owner);
    }
    ok |= r == 0;
  }
  CHECK(ok && failed);
  for (auto& j : jobs) j->done();
  Job last(arena);
  AmdFenceRef wait;
  VmidGrant g;
  CHECK(m.grab(request(1, 0x1000, 1), w, last.finished, last.scheduled, &g, &wait) == 0);
  last.done();
}

void test_threads() {
  drivertest::DmaArena arena;
  AmdCoreVmidManager m(arena, 0x00FE, true);
  std::atomic<int> grants{0}, waits{0}, bad{0};
  auto worker = [&](uint32_t t) {
    std::mt19937 rng(t);
    VmidRingWait w;
    std::vector<std::unique_ptr<Job>> running;
    for (int i = 0; i < 2000; ++i) {
      auto j = std::make_unique<Job>(arena);
      AmdFenceRef wait;
      VmidGrant g;
      const int r = m.grab(request(1 + rng() % 5, 0x1000 * (1 + rng() % 3), rng() % 4, t), w, j->finished, j->scheduled, &g, &wait);
      if (r != 0) {
        ++bad;
      } else if (wait) {
        ++waits;
      } else {
        ++grants;
        if (g.vmid < 1 || g.vmid > 7) ++bad;
        const VmidFlushPlan p = m.prepare_flush(g, 1, 0, AmdCoreVmidManager::RingAbilities{});
        if (p.emits_fence()) m.flush_emitted(g.vmid, p, amd_signaled_fence(arena), t, 1, 0);
        j->scheduled->signal(0);
        running.push_back(std::move(j));
      }
      if (running.size() > 3 || (rng() & 1)) {
        for (auto& r2 : running) r2->done();
        running.clear();
      }
      if (rng() % 50 == 0) (void)m.reserve(t + 100), m.unreserve(t + 100);
    }
    for (auto& r2 : running) r2->done();
  };
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) threads.emplace_back(worker, t);
  for (auto& t : threads) t.join();
  CHECK(bad == 0);
  CHECK(grants > 0);
  uint8_t lru[16] = {};
  CHECK(m.lru(ArrayView<uint8_t>(lru, 16)) == 7);
}

}  // namespace

int main() {
  test_partition_and_lru();
  test_reuse_and_flush_reasons();
  test_busy_and_fairness();
  test_same_ring_scheduled();
  test_plan();
  test_reserved();
  test_release_owner();
  test_vm_ioctl();
  test_out_of_memory();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreVmidTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreVmidTest: all passed\n");
  return 0;
}

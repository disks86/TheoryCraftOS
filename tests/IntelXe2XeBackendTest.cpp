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

// The xe backend of Xe2/Xe3 (IntelXe2XeBackend: IntelMem's IIntelMemXeBackend over IntelXe2Submission, IntelXe2PageTable and
// IntelXe2Vram; docs/Hardware/Intel/Xe2Xe3.md 9, 10, 17) against the GuC CT model and command-streamer model of the submission test,
// the page walker of FakeIntelXe2PageWalker.hpp and a process model. Checks: objects in system memory (chunks, zeroed) and local
// memory (blocks, cleared by migration jobs from the batch slots, the clear a dependency of binds), every refusal, deferred backing,
// purging under pressure, region fallback; VMs (ASIDs, scratch, fault mode refused); binds (object, read-only, null and userptr
// mappings as the walker sees them, an unmap that cuts a 2 MiB page and the remap of its outer parts, unmap-all, prefetch, the TLB
// invalidations, user fences, waits, the unmap barrier behind earlier exec jobs, long-running VMs without it, the undo of a failed
// bind at every allocation, a TLB failure keeping the memory); exec queues (class, GT, priority, low latency, policies) and jobs
// (the batch reaching the engine, the TLB-invalidating first job after a map, deferred jobs, a full ring, kill, a hang and its ban
// status); madvise zaps and the rebind at exec; userptr repinning; user_fence_after; the whole path through IntelMemXeFile; threads.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "FakeIntelMemXe.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Engine.hpp"
#include "FakeIntelXe2PageWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeBackend.hpp"

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;
namespace im = hardware::intel_mem;
namespace ux = hardware::intel_mem::uapi_xe;
namespace err = hardware::intel_mem::err;
using FenceRef = SharedPointer<im::IntelMemDmaFence>;
using im::XeBindStep;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000;
constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kProcess = 7;

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { free(p); }
};

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

// One GT's GuC with the scheduler and command-streamer model (as in IntelXe2SubmissionTest).
struct GucSide final : IUcCtListener {
  IntelXe2Submission* sub = nullptr;
  Gt gt;
  FakeIntelUcGuc guc;
  FakeIntelUcCtGuc ct_model;
  UcMmioTransport mmio;
  UcCtChannel ct;
  FakeIntelXe2Engine engine;
  GucSide(Gt which, FakeDriverTime& time, FakeIntelUcGgtt& ggtt, const UcPlatform& p)
      : gt(which), guc(time), ct_model(guc, ggtt), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kGucGgttTop), engine(ggtt) {
    ct_model.on_message = [this](const FakeIntelUcCtGuc::Message& m) { return engine.handle(m); };
    ct.set_listener(this);
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (sub) (void)sub->on_guc_event(gt, action, data0, payload);
  }
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override {
    if (sub) (void)sub->on_fast_request_failed(gt, fence, action, error, hint);
  }
  void on_broken(UcCtBreak) override {}
};

// The kernel's process side: user memory written by user fences, pages handed out for userptr ranges.
struct FakeProcesses final : IXe2UserProcesses {
  std::mutex m;
  std::map<uint64_t, uint64_t> words;           // user address -> value written
  std::set<uint64_t> unwritable;                // addresses whose write fails
  std::map<uint64_t, uint64_t> page_of;         // user page -> bus address (pages not listed: unmapped)
  uint64_t generation = 1;
  int64_t held = 0, pinned = 0;
  uint64_t current = kProcess;
  uint64_t acquire_current() override {
    std::lock_guard<std::mutex> g(m);
    if (current) ++held;
    return current;
  }
  void release(uint64_t) override {
    std::lock_guard<std::mutex> g(m);
    --held;
  }
  bool write_u64(uint64_t process, uint64_t address, uint64_t value) override {
    std::lock_guard<std::mutex> g(m);
    if (process != kProcess || unwritable.count(address)) return false;
    words[address] = value;
    return true;
  }
  bool pin_pages(uint64_t process, uint64_t address, bool, ArrayView<uint64_t> pages) override {
    std::lock_guard<std::mutex> g(m);
    if (process != kProcess) return false;
    for (uint64_t i = 0; i < pages.size(); ++i) {
      auto it = page_of.find(address + i * 4096);
      if (it == page_of.end()) return false;
      pages[i] = it->second;
    }
    pinned += static_cast<int64_t>(pages.size());
    return true;
  }
  void unpin_pages(uint64_t, ArrayView<const uint64_t> pages) override {
    std::lock_guard<std::mutex> g(m);
    pinned -= static_cast<int64_t>(pages.size());
  }
  uint64_t mapping_generation(uint64_t) override {
    std::lock_guard<std::mutex> g(m);
    return generation;
  }
  uint64_t word(uint64_t address) {
    std::lock_guard<std::mutex> g(m);
    auto it = words.find(address);
    return it == words.end() ? 0 : it->second;
  }
};

struct FakeTlb final : IXe2VmTlb {
  struct Call {
    uint32_t asid;
    uint64_t start, end;
  };
  std::mutex m;
  std::vector<Call> calls;
  bool fail = false;
  bool invalidate_vm(uint32_t asid, uint64_t start, uint64_t end) override {
    std::lock_guard<std::mutex> g(m);
    calls.push_back({asid, start, end});
    return !fail;
  }
  std::vector<Call> take() {
    std::lock_guard<std::mutex> g(m);
    std::vector<Call> out;
    out.swap(calls);
    return out;
  }
};

struct Part {
  uint16_t device = 0x64A0;   // Lunar Lake
  uint32_t graphics = 2004, media = 2000;
  bool discrete = false;
  uint32_t batch_slots = 2;
  uint64_t vram_bytes = 64 * kMiB;
  bool flat_ccs = false;
};

Part battlemage() {
  Part p;
  p.device = 0xE20B;
  p.graphics = 2001;
  p.media = 1301;
  p.discrete = true;
  return p;
}

struct Rig final : IXe2SubmissionHost {
  Part part;
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  HeapAllocator heap;
  DmaArena arena{256ull << 20};
  UcPlatform platform;
  Xe2Identity identity;
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Steering steering;
  GucSide primary;
  GucSide media;
  EngineMask engines = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Vcs0) |
                       engine_bit(EngineId::Vecs0);
  IntelXe2Migrate migrate{arena};
  IntelXe2Vram vram{arena};
  Optional<IntelXe2Submission> sub;
  FakeTlb tlb;
  FakeProcesses processes;
  Optional<IntelXe2XeBackend> be;

  static UcPlatform make_platform() {
    UcPlatform p;
    p.platform = UcPlatformId::LunarLake;
    p.graphics_ip = 2004;
    p.media_ip = 2000;
    return p;
  }
  explicit Rig(const Part& p = Part(), uint64_t job_timeout_us = kXe2JobTimeoutUs)
      : part(p), platform(make_platform()), identity(identity_of(p.device, p.graphics, p.media)),
        steering(mmio, time, static_cast<uint16_t>(p.graphics), static_cast<uint16_t>(p.media)), primary(Gt::Primary, time, ggtt, platform),
        media(Gt::Media, time, ggtt, platform) {
    Xe2Topology topo;
    topo.gt = Gt::Primary;
    topo.geometry_dss[0] = 0xF;
    topo.l3_banks[0] = 0x1;
    steering.set_targets(Gt::Primary, compute_steer_targets(topo, static_cast<uint16_t>(p.graphics), 4));
    Xe2MigrateConfig mc;
    mc.graphics_version = static_cast<uint16_t>(p.graphics);
    mc.discrete = p.discrete;
    mc.local_memory_bytes = p.discrete ? p.vram_bytes : 0;
    mc.uncached_pat_index = 3;
    mc.write_back_pat_index = 0;
    mc.local_pat_index = 3;
    mc.system_pat_index = 1;
    mc.mocs = 2;
    mc.batch_slots = p.batch_slots;
    mc.flat_ccs = p.flat_ccs;
    CHECK(migrate.initialize(mc) == PtStatus::Ok);
    if (p.discrete) CHECK(vram.init_range(0, p.vram_bytes) == VramStatus::Ok);
    Xe2SubmissionParts parts;
    parts.identity = &identity;
    parts.ggtt = &ggtt;
    parts.time = &time;
    parts.allocator = &heap;
    parts.host = this;
    parts.steering = &steering;
    parts.migrate[0] = &migrate;
    Xe2SubmissionConfig config;
    config.engines = engines;
    config.job_timeout_us = job_timeout_us;
    sub.emplace(parts, config);
    primary.sub = &*sub;
    media.sub = &*sub;
    if (p.discrete) CHECK(sub->create_migration(Gt::Primary));
    Xe2XeBackendParts bp;
    bp.identity = &identity;
    bp.submission = &*sub;
    bp.allocator = &arena;
    bp.time = &time;
    bp.tlb = &tlb;
    bp.processes = &processes;
    bp.vram = p.discrete ? &vram : nullptr;
    bp.migrate = &migrate;
    Xe2XeBackendConfig bc;
    bc.flat_ccs = p.flat_ccs;
    be.emplace(bp, bc);
  }
  ~Rig() {
    be.reset();
    primary.sub = nullptr;
    media.sub = nullptr;
  }
  GucSide& side(Gt gt) { return gt == Gt::Media ? media : primary; }
  UcCtChannel* guc_ct(Gt gt) override { return &side(gt).ct; }
  UcVersion guc_submission_version(Gt) override { return UcVersion{1, 20, 0, 0}; }
  uint64_t guc_ggtt_floor(Gt) override { return kFloor; }
  bool workaround_target(Gt gt, Xe2WaTarget* out) override {
    out->identity = &identity;
    out->gt = gt;
    out->engines = engines;
    return true;
  }
  void request_gt_reset(Gt) override {}

  void settle(uint32_t rounds = 6) {
    for (uint32_t i = 0; i < rounds; ++i) be->poll();
  }
  uint64_t object(uint64_t size, uint32_t placement = 1, uint32_t flags = 0) {
    im::XeObjectDesc d;
    d.size = size;
    d.placement = placement;
    d.flags = flags;
    d.cpu_caching = ux::kDrmXeGemCpuCachingWc;
    uint64_t t = 0;
    CHECK(be->create_object(d, &t) == 0 && t != 0);
    return t;
  }
  uint64_t vm(uint32_t flags = ux::kDrmXeVmCreateFlagScratchPage) {
    uint64_t t = 0;
    CHECK(be->create_vm(flags, &t) == 0 && t != 0);
    return t;
  }
  uint64_t root(uint64_t vm_token) {
    IntelXe2XeBackend::VmInfo info;
    CHECK(be->vm_info(vm_token, &info));
    return info.root;
  }
  uint64_t queue(uint64_t vm_token, uint16_t user_class = 0, uint16_t gt = 0, bool bind_queue = false) {
    im::XeQueueDesc d;
    d.vm_token = vm_token;
    d.engine_class = user_class;
    d.gt_id = gt;
    d.bind_queue = bind_queue;
    uint64_t t = 0;
    CHECK(be->create_queue(d, &t) == 0 && t != 0);
    return t;
  }
  Xe2Walk walk(uint64_t vm_token, uint64_t va) { return xe2_walk(arena, root(vm_token), va); }
};

XeBindStep map_step(uint64_t object, uint64_t start, uint64_t bytes, uint64_t offset = 0, uint16_t pat = 0, uint32_t flags = 0) {
  XeBindStep s;
  s.op = im::XeStepOp::Map;
  s.kind = im::XeVmaKind::Object;
  s.start = start;
  s.end = start + bytes;
  s.object_token = object;
  s.offset = offset;
  s.pat_index = pat;
  s.flags = flags;
  return s;
}
XeBindStep unmap_step(uint64_t start, uint64_t bytes) {
  XeBindStep s;
  s.op = im::XeStepOp::Unmap;
  s.start = start;
  s.end = start + bytes;
  return s;
}

// A bind job of the given steps on the VM's default lane (or `queue`).
int32_t bind(Rig& r, uint64_t vm, std::vector<XeBindStep> steps, FenceRef* fence, std::vector<FenceRef> waits = {}, uint64_t queue = 0,
             im::XeUserFence uf = {}) {
  im::XeBindJob job(r.arena);
  job.vm_token = vm;
  job.queue_token = queue;
  for (const XeBindStep& s : steps) CHECK(job.steps.push_back(s));
  for (const FenceRef& w : waits) CHECK(job.waits.push_back(w));
  job.user_fence = uf;
  return r.be->bind(job, fence);
}

int32_t exec(Rig& r, uint64_t queue, uint64_t vm, uint64_t batch, FenceRef* fence, std::vector<FenceRef> waits = {},
             im::XeUserFence uf = {}) {
  im::XeExecJob job(r.arena);
  job.queue_token = queue;
  job.vm_token = vm;
  CHECK(job.batches.push_back(batch));
  for (const FenceRef& w : waits) CHECK(job.waits.push_back(w));
  job.user_fence = uf;
  return r.be->submit(job, fence);
}

FenceRef standalone(Rig& r) { return FenceRef::make(r.arena, r.arena, false); }

// --- Objects in system memory

void test_system_objects() {
  Rig r;
  im::XeObjectDesc d;
  uint64_t t = 0;
  d.size = 0;
  d.placement = 1;
  CHECK(r.be->create_object(d, &t) == -err::kInval);
  d.size = 4096 + 1;
  CHECK(r.be->create_object(d, &t) == -err::kInval);
  d.size = 4096;
  d.placement = 0;
  CHECK(r.be->create_object(d, &t) == -err::kInval);
  d.placement = 2;   // local memory on an integrated part
  CHECK(r.be->create_object(d, &t) == -err::kInval);
  d.placement = 1;
  d.pxp = true;
  CHECK(r.be->create_object(d, &t) == -err::kNoDev);
  CHECK(r.be->create_object(d, nullptr) == -err::kInval);

  const uint64_t big = r.object(3 * kMiB + 4096);
  IntelXe2XeBackend::ObjectInfo info;
  CHECK(r.be->object_info(big, &info) && info.backed && !info.local && info.size == 3 * kMiB + 4096 && info.mappings == 0);
  const uint64_t deferred = r.object(64 * 1024, 1, ux::kDrmXeGemCreateFlagDeferBacking);
  CHECK(r.be->object_info(deferred, &info) && !info.backed);
  CHECK(r.be->pxp_key_valid(big) && !r.be->object_purged(big));
  r.be->destroy_object(big);
  CHECK(!r.be->object_info(big, &info));
  CHECK(r.be->counters().objects == 2);
}

// --- VMs, binds and the page tables

void test_bind_map_unmap() {
  Rig r;
  uint64_t t = 0;
  CHECK(r.be->create_vm(ux::kDrmXeVmCreateFlagFaultMode | ux::kDrmXeVmCreateFlagLrMode, &t) == -err::kInval);
  CHECK(r.be->create_vm(0x100, &t) == -err::kInval);
  const uint64_t vm = r.vm();
  const uint64_t other = r.vm(0);
  IntelXe2XeBackend::VmInfo a, b;
  CHECK(r.be->vm_info(vm, &a) && r.be->vm_info(other, &b) && a.asid != 0 && b.asid != 0 && a.asid != b.asid);
  // Scratch: unmapped addresses read as null pages; without it they fault.
  CHECK(r.walk(vm, 0x40000000).kind == Xe2Walk::Null);
  CHECK(r.walk(other, 0x40000000).kind == Xe2Walk::Fault);

  const uint64_t obj = r.object(4 * kMiB);
  const uint64_t va = 0x200000;   // 2 MiB aligned: the 2 MiB chunks map as 2 MiB pages
  FenceRef f;
  CHECK(bind(r, vm, {map_step(obj, va, 4 * kMiB, 0, 2)}, &f) == 0 && f && f->signaled() && !f->failed());
  Xe2Walk w0 = r.walk(vm, va + 0x1234), w1 = r.walk(vm, va + 2 * kMiB + 0x5678);
  CHECK(w0.kind == Xe2Walk::Page && w0.page_bytes == 2 * kMiB && w1.kind == Xe2Walk::Page && w1.page_bytes == 2 * kMiB);
  CHECK((w0.entry & pte::kWritable) && !(w0.entry & pte::kDevice) && pte_pat_index(w0.entry, 1) == 2);
  CHECK(r.tlb.take().empty());   // a map invalidates through the next job (tlb_dirty), not at once
  CHECK(r.be->vm_info(vm, &a) && a.tlb_dirty && a.mappings == 1);
  IntelXe2XeBackend::ObjectInfo info;
  CHECK(r.be->object_info(obj, &info) && info.mappings == 1);
  // Overlapping maps are refused, nothing changes.
  CHECK(bind(r, vm, {map_step(obj, va + kMiB, 4096)}, &f) == -err::kInval);
  CHECK(r.walk(vm, va + kMiB).physical == w0.physical - 0x1234 + kMiB);
  // An unmap that cuts the first 2 MiB page: the record is unmapped whole and its outer parts mapped again.
  const uint64_t page0 = w0.physical - 0x1234;
  CHECK(bind(r, vm, {unmap_step(va + 0x10000, 0x3000)}, &f) == 0 && f->signaled() && !f->failed());
  CHECK(r.walk(vm, va + 0x10000).kind == Xe2Walk::Null && r.walk(vm, va + 0x12000).kind == Xe2Walk::Null);
  Xe2Walk left = r.walk(vm, va + 0xF000), right = r.walk(vm, va + 0x13000), far = r.walk(vm, va + 3 * kMiB);
  CHECK(left.kind == Xe2Walk::Page && left.physical == page0 + 0xF000 && left.page_bytes < 2 * kMiB);
  CHECK(right.kind == Xe2Walk::Page && right.physical == page0 + 0x13000);
  CHECK(far.kind == Xe2Walk::Page && far.page_bytes == 2 * kMiB);
  std::vector<FakeTlb::Call> calls = r.tlb.take();
  CHECK(calls.size() == 1 && calls[0].asid == a.asid && calls[0].start == va && calls[0].end == va + 4 * kMiB);   // the whole record was rewritten
  CHECK(r.be->vm_info(vm, &a) && a.mappings == 2 && r.be->object_info(obj, &info) && info.mappings == 2);
  CHECK(r.be->counters().remaps == 2);
  // A whole-range unmap needs no cut; afterwards nothing is mapped and the object's records are gone.
  CHECK(bind(r, vm, {unmap_step(va, 4 * kMiB)}, &f) == 0);
  CHECK(r.walk(vm, va).kind == Xe2Walk::Null && r.walk(vm, va + 3 * kMiB).kind == Xe2Walk::Null);
  CHECK(r.be->object_info(obj, &info) && info.mappings == 0 && r.be->vm_info(vm, &a) && a.mappings == 0);
  // Read-only and null mappings; an offset into the object.
  CHECK(bind(r, vm, {map_step(obj, 0x10000000, 0x3000, 0x5000, 0, ux::kDrmXeVmBindFlagReadonly)}, &f) == 0);
  Xe2Walk ro = r.walk(vm, 0x10000000);
  CHECK(ro.kind == Xe2Walk::Page && !(ro.entry & pte::kWritable) && ro.physical == page0 + 0x5000);
  XeBindStep null = map_step(0, 0x20000000, 0x10000);
  null.kind = im::XeVmaKind::Null;
  CHECK(bind(r, other, {null}, &f) == 0 && r.walk(other, 0x20000000).kind == Xe2Walk::Null);
  CHECK(r.walk(other, 0x20010000).kind == Xe2Walk::Fault);
  // Refusals: unknown VM or object, a range past the object, unaligned, mirror, decompression, an unknown bind queue.
  CHECK(bind(r, 999, {map_step(obj, 0x30000000, 4096)}, &f) == -err::kInval);
  CHECK(bind(r, vm, {map_step(12345, 0x30000000, 4096)}, &f) == -err::kInval);
  CHECK(bind(r, vm, {map_step(obj, 0x30000000, 8192, 4 * kMiB - 4096)}, &f) == -err::kInval);
  CHECK(bind(r, vm, {map_step(obj, 0x30000800, 4096)}, &f) == -err::kInval);
  XeBindStep mirror = map_step(0, 0x30000000, 4096);
  mirror.kind = im::XeVmaKind::Mirror;
  CHECK(bind(r, vm, {mirror}, &f) == -err::kInval);
  CHECK(bind(r, vm, {map_step(obj, 0x30000000, 4096, 0, 0, ux::kDrmXeVmBindFlagDecompress)}, &f) == -err::kOpNotSupp);
  CHECK(bind(r, vm, {map_step(obj, 0x30000000, 4096)}, &f, {}, 4242) == -err::kInval);
  CHECK(r.walk(vm, 0x30000000).kind == Xe2Walk::Null);
  // Deferred backing: memory at the first map.
  const uint64_t lazy = r.object(64 * 1024, 1, ux::kDrmXeGemCreateFlagDeferBacking);
  CHECK(bind(r, vm, {map_step(lazy, 0x40000000, 64 * 1024)}, &f) == 0);
  CHECK(r.be->object_info(lazy, &info) && info.backed && r.walk(vm, 0x40000000).kind == Xe2Walk::Page);
  // Prefetch: memory in the asked-for region; a region the placement does not allow is refused.
  const uint64_t lazy2 = r.object(64 * 1024, 1, ux::kDrmXeGemCreateFlagDeferBacking);
  XeBindStep pf = map_step(lazy2, 0x50000000, 64 * 1024);
  pf.op = im::XeStepOp::Prefetch;
  pf.region = 1;
  CHECK(bind(r, vm, {pf}, &f) == -err::kInval);
  pf.region = 0;
  CHECK(bind(r, vm, {pf}, &f) == 0 && r.be->object_info(lazy2, &info) && info.backed);
  // Destroying a VM: it goes once nothing uses it, after a full invalidation of its ASID.
  CHECK(r.be->live_vms() == 2);
  r.tlb.take();
  r.be->destroy_vm(other);
  calls = r.tlb.take();
  CHECK(r.be->live_vms() == 1 && calls.size() == 1 && calls[0].asid == b.asid && calls[0].start == 0 && calls[0].end == (1ull << 48));
}

// --- Exec queues and jobs

void test_exec() {
  Rig r;
  const uint64_t vm = r.vm();
  const uint64_t obj = r.object(64 * 1024);
  FenceRef f;
  CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f) == 0);
  // Refused queues: no VM, an unknown class or GT, PXP, hang replay, a priority out of range.
  im::XeQueueDesc d;
  uint64_t t = 0;
  d.vm_token = 999;
  CHECK(r.be->create_queue(d, &t) == -err::kInval);
  d.vm_token = vm;
  d.engine_class = 9;
  CHECK(r.be->create_queue(d, &t) == -err::kInval);
  d.engine_class = 0;
  d.gt_id = 2;
  CHECK(r.be->create_queue(d, &t) == -err::kInval);
  d.gt_id = 0;
  d.pxp_type = 1;
  CHECK(r.be->create_queue(d, &t) == -err::kNoDev);
  d.pxp_type = 0;
  d.hang_replay = 0x1000;
  CHECK(r.be->create_queue(d, &t) == -err::kOpNotSupp);
  d.hang_replay = 0;
  d.priority = 3;
  CHECK(r.be->create_queue(d, &t) == -err::kInval);
  // A render queue: its context names the VM's root and ASID; the first job invalidates the TLB (the map before it).
  const uint64_t q = r.queue(vm);
  const uint64_t hw = r.be->hardware_queue(q);
  CHECK(hw != 0);
  FenceRef j1;
  CHECK(exec(r, q, vm, 0x100000, &j1) == 0 && j1 && j1->engine_class() == 0);
  IntelXe2XeBackend::VmInfo info;
  CHECK(r.be->vm_info(vm, &info) && !info.tlb_dirty);
  CHECK(r.primary.engine.ppgtt_batches.size() == 1 && r.primary.engine.ppgtt_batches[0] == 0x100000);
  r.settle();
  CHECK(j1->signaled() && !j1->failed());
  im::XeQueueStatus st = r.be->queue_status(q);
  CHECK(st.jobs_in_flight == 0 && !st.banned && !st.reset);
  // A job waiting for a fence runs once it has signalled.
  FenceRef gate = standalone(r);
  FenceRef j2;
  CHECK(exec(r, q, vm, 0x101000, &j2, {gate}) == 0 && !j2->signaled());
  r.settle();
  CHECK(r.primary.engine.ppgtt_batches.size() == 1 && r.be->queue_status(q).jobs_in_flight == 1 && r.be->pending_work() == 1);
  CHECK(gate->signal());
  r.settle();
  CHECK(r.primary.engine.ppgtt_batches.size() == 2 && j2->signaled() && !j2->failed() && r.be->pending_work() == 0);
  // Jobs behind a waiting job wait too (order within a queue).
  FenceRef gate2 = standalone(r), j3, j4;
  CHECK(exec(r, q, vm, 0x102000, &j3, {gate2}) == 0 && exec(r, q, vm, 0x103000, &j4) == 0);
  r.settle();
  CHECK(!j4->signaled() && r.primary.engine.ppgtt_batches.size() == 2);
  CHECK(gate2->signal());
  r.settle();
  CHECK(j3->signaled() && j4->signaled() && r.primary.engine.ppgtt_batches.size() == 4 && r.primary.engine.ppgtt_batches[3] == 0x103000);
  // Wrong VM, wrong width, unknown queue, a bind queue.
  FenceRef x;
  CHECK(exec(r, q, r.vm(), 0x100000, &x) == -err::kInval);
  CHECK(exec(r, 4242, vm, 0x100000, &x) == -err::kNoEnt);
  const uint64_t bq = r.queue(vm, 5, 0, true);
  CHECK(r.be->hardware_queue(bq) == 0 && exec(r, bq, vm, 0x100000, &x) == -err::kNoEnt);
  // A hang: the queue is banned with the GPU-hang reason, later jobs are refused, waiting ones fail.
  r.primary.engine.hang_batch = 0x104000;
  FenceRef hung;
  CHECK(exec(r, q, vm, 0x104000, &hung) == 0);
  r.time.advance(kXe2JobTimeoutUs + 1);
  r.settle(20);
  CHECK(hung->signaled() && hung->failed());
  st = r.be->queue_status(q);
  CHECK(st.banned && st.ban_reasons == ux::kDrmXeExecQueueBanReasonGpuHang);
  CHECK(exec(r, q, vm, 0x105000, &x) == -err::kCanceled);
  // Kill: what waits in its lane fails at once.
  const uint64_t q2 = r.queue(vm, 1);   // copy
  FenceRef gate3 = standalone(r), waiting;
  CHECK(exec(r, q2, vm, 0x106000, &waiting, {gate3}) == 0 && !waiting->signaled());
  r.be->kill_queue(q2);
  CHECK(waiting->signaled() && waiting->failed() && r.be->hardware_queue(q2) == 0);
  CHECK(exec(r, q2, vm, 0x106000, &x) == -err::kNoEnt);
  // Media queues and the policies.
  im::XeQueueDesc md;
  md.vm_token = vm;
  md.engine_class = 2;   // video decode
  md.gt_id = 1;
  md.priority = 2;
  md.timeslice_us = 5000;
  md.flags = ux::kDrmXeExecQueueLowLatencyHint;
  uint64_t mq = 0;
  CHECK(r.be->create_queue(md, &mq) == 0);
  FenceRef mj;
  CHECK(exec(r, mq, vm, 0x107000, &mj) == 0);
  CHECK(r.media.engine.ppgtt_batches.size() == 1 && r.media.engine.ppgtt_batches[0] == 0x107000);
  r.settle();
  CHECK(mj->signaled() && !mj->failed());
  CHECK(r.be->counters().exec_failures == 1);   // the killed queue's waiting job
}

// The unmap barrier: a bind that unmaps waits for the exec jobs submitted before it; not in long-running mode.
void test_unmap_barrier() {
  Rig r;
  for (const bool lr : {false, true}) {
    const uint64_t vm = r.vm(ux::kDrmXeVmCreateFlagScratchPage | (lr ? ux::kDrmXeVmCreateFlagLrMode : 0));
    const uint64_t obj = r.object(64 * 1024);
    const uint64_t q = r.queue(vm);
    FenceRef f, j;
    CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f) == 0);
    r.primary.engine.paused = true;   // the job is accepted but does not run yet
    CHECK(exec(r, q, vm, 0x100000, &j) == 0);
    r.settle();
    CHECK(!j->signaled());
    FenceRef u;
    CHECK(bind(r, vm, {unmap_step(0x100000, 64 * 1024)}, &u) == 0);
    if (!lr) {
      CHECK(!u->signaled() && r.walk(vm, 0x100000).kind == Xe2Walk::Page && r.be->pending_work() == 1);
      // A map on another lane (a bind queue) is not held back by the default lane.
      const uint64_t bq = r.queue(vm, 5, 0, true);
      FenceRef m2;
      CHECK(bind(r, vm, {map_step(obj, 0x900000, 64 * 1024)}, &m2, {}, bq) == 0 && m2->signaled());
    } else {
      CHECK(u->signaled() && r.walk(vm, 0x100000).kind == Xe2Walk::Null);
    }
    {
      std::lock_guard<std::mutex> g(r.primary.engine.mutex);
      r.primary.engine.paused = false;
    }
    // A new job on the queue lets the model run the context again.
    FenceRef j2;
    CHECK(exec(r, q, vm, 0x200000, &j2) == 0);
    r.settle(10);
    CHECK(j->signaled() && j2->signaled() && u->signaled() && !u->failed());
    CHECK(r.walk(vm, 0x100000).kind == Xe2Walk::Null);
    r.be->kill_queue(q);
    r.settle();
  }
}

// --- User fences

void test_user_fences() {
  Rig r;
  im::IntelMemXeUserFenceEvents events(r.arena);
  r.be->set_events(&events);
  const uint64_t vm = r.vm();
  const uint64_t obj = r.object(64 * 1024);
  FenceRef f;
  im::XeUserFence uf{true, 0x7000, 0xABCD};
  FenceRef wake = events.current();
  CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f, {}, 0, uf) == 0);
  CHECK(r.processes.word(0x7000) == 0xABCD && wake->signaled());
  // A deferred bind writes it when it is applied.
  FenceRef gate = standalone(r);
  uf.address = 0x7008;
  uf.value = 5;
  CHECK(bind(r, vm, {unmap_step(0x100000, 64 * 1024)}, &f, {gate}, 0, uf) == 0);
  r.settle();
  CHECK(r.processes.word(0x7008) == 0 && !f->signaled());
  CHECK(gate->signal());
  r.settle();
  CHECK(r.processes.word(0x7008) == 5 && f->signaled());
  // user_fence_after: at once for a signalled fence, later otherwise; each waits for its own fence only.
  FenceRef done = standalone(r), later = standalone(r), other = standalone(r);
  CHECK(done->signal());
  r.be->user_fence_after(done, 0x7010, 1);
  CHECK(r.processes.word(0x7010) == 1);
  r.be->user_fence_after(later, 0x7018, 2);
  r.be->user_fence_after(other, 0x7020, 3);
  CHECK(other->signal());
  r.settle();
  CHECK(r.processes.word(0x7018) == 0 && r.processes.word(0x7020) == 3);
  CHECK(later->signal());
  r.settle();
  CHECK(r.processes.word(0x7018) == 2);
  // A write that fails is counted (the address is not writable); no process means EFAULT for a bind with a user fence.
  r.processes.unwritable.insert(0x7028);
  r.be->user_fence_after(done, 0x7028, 4);
  CHECK(r.be->counters().user_fence_failures == 1);
  r.processes.current = 0;
  uf.address = 0x7030;
  CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f, {}, 0, uf) == -err::kFault);
  r.processes.current = kProcess;
  // An exec job's user fence is the GPU's (the job writes it); its end wakes the waiters.
  const uint64_t q = r.queue(vm);
  CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f) == 0);
  wake = events.current();
  FenceRef j;
  im::XeUserFence guf{true, 0x8000, 77};
  CHECK(exec(r, q, vm, 0x100000, &j, {}, guf) == 0);
  r.settle();
  CHECK(j->signaled() && wake->signaled());
  bool written = false;
  for (const FakeIntelXe2Engine::Write& w : r.primary.engine.ppgtt_writes) written = written || (w.address == 0x8000 && w.value == 77);
  CHECK(written);
  CHECK(exec(r, q, vm, 0x100000, &j, {}, im::XeUserFence{true, 0x8004, 1}) == -err::kInval);   // not 8-byte aligned
  r.be->set_events(nullptr);
  CHECK(r.processes.held == 0);
}

// --- Userptr ranges and repinning

void test_userptr() {
  Rig r;
  const uint64_t vm = r.vm();
  // Four user pages: two physically consecutive, then two elsewhere.
  r.processes.page_of[0x10000] = 0x80000000;
  r.processes.page_of[0x11000] = 0x80001000;
  r.processes.page_of[0x12000] = 0x90000000;
  r.processes.page_of[0x13000] = 0xA0005000;
  XeBindStep s = map_step(0, 0x400000, 0x4000, 0x10000, 1);
  s.kind = im::XeVmaKind::Userptr;
  FenceRef f;
  CHECK(bind(r, vm, {s}, &f) == 0);
  CHECK(r.walk(vm, 0x400000).physical == 0x80000000 && r.walk(vm, 0x401234).physical == 0x80001234);
  CHECK(r.walk(vm, 0x402000).physical == 0x90000000 && r.walk(vm, 0x403000).physical == 0xA0005000);
  CHECK(r.processes.pinned == 4);
  // Not mapped in the process: EFAULT, nothing pinned.
  XeBindStep bad = s;
  bad.start = 0x500000;
  bad.end = 0x505000;
  bad.offset = 0x10000;
  CHECK(bind(r, vm, {bad}, &f) == -err::kFault && r.processes.pinned == 4);
  // The process's mappings changed: the range is pinned again and points at the new pages; the old pins go after the invalidation.
  CHECK(r.be->repin_userptrs(vm) == 0 && r.processes.pinned == 4);
  r.processes.generation = 2;
  r.processes.page_of[0x12000] = 0xB0000000;
  r.tlb.take();
  CHECK(r.be->repin_userptrs(vm) == 0);
  CHECK(r.walk(vm, 0x402000).physical == 0xB0000000 && r.processes.pinned == 4 && r.tlb.take().size() == 1);
  // A page that went away: EFAULT.
  r.processes.generation = 3;
  r.processes.page_of.erase(0x13000);
  CHECK(r.be->repin_userptrs(vm) == -err::kFault);
  CHECK(r.be->repin_userptrs(999) == -err::kInval);
  // Unmapping releases the pins.
  CHECK(bind(r, vm, {unmap_step(0x400000, 0x4000)}, &f) == 0);
  CHECK(r.processes.pinned == 0 && r.processes.held == 0);
}

// --- madvise: zapped records come back at the next exec

void test_invalidate_range() {
  Rig r;
  const uint64_t vm = r.vm();
  const uint64_t obj = r.object(64 * 1024);
  const uint64_t q = r.queue(vm);
  FenceRef f;
  CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f) == 0);
  const uint64_t phys = r.walk(vm, 0x100000).physical;
  r.tlb.take();
  r.be->invalidate_range(vm, 0x104000, 0x105000);
  CHECK(r.walk(vm, 0x100000).kind == Xe2Walk::Null && r.walk(vm, 0x10F000).kind == Xe2Walk::Null);   // the whole record
  CHECK(r.tlb.take().size() == 1);
  r.be->invalidate_range(vm, 0x104000, 0x105000);   // already out: nothing to do
  CHECK(r.tlb.take().empty());
  FenceRef j;
  CHECK(exec(r, q, vm, 0x100000, &j) == 0);
  CHECK(r.walk(vm, 0x100000).physical == phys);
  r.settle();
  CHECK(j->signaled());
}

// --- Local memory (Battlemage): clears, waits, purging, fallback

void test_local_memory() {
  Rig r(battlemage());
  const uint64_t vm = r.vm();
  const size_t before = r.primary.engine.ppgtt_batches.size();
  // 24 MiB: three clear jobs of 8 MiB through two batch slots (the third waits for a slot).
  const uint64_t big = r.object(24 * kMiB, 2);
  IntelXe2XeBackend::ObjectInfo info;
  CHECK(r.be->object_info(big, &info) && info.backed && info.local);
  CHECK(r.be->counters().clears == 3);
  std::vector<uint64_t> batches(r.primary.engine.ppgtt_batches.begin() + static_cast<long>(before), r.primary.engine.ppgtt_batches.end());
  CHECK(batches.size() == 6);   // update and copy batch of each job, from the slots
  if (batches.size() == 6) {
    CHECK(batches[0] == kMigrateBatchBase && batches[1] == kMigrateBatchBase + kMigrateUpdateBytes);
    CHECK(batches[2] == kMigrateBatchBase + kMigrateBatchSlotBytes);
  }
  // Mapped with the device-memory bit, at its local address.
  FenceRef f;
  CHECK(bind(r, vm, {map_step(big, 0x40000000, 24 * kMiB, 0, 3)}, &f) == 0);
  r.settle();
  CHECK(f->signaled() && !f->failed());
  const Xe2Walk w = r.walk(vm, 0x40000000);
  CHECK(w.kind == Xe2Walk::Page && (w.entry & pte::kDevice) && w.physical < 64 * kMiB);
  // A bind waits for the clear of its object: with the copy engine paused the clear does not finish.
  {
    std::lock_guard<std::mutex> g(r.primary.engine.mutex);
    r.primary.engine.paused = true;
  }
  const uint64_t small = r.object(64 * 1024, 2);
  CHECK(bind(r, vm, {map_step(small, 0x10000000, 64 * 1024)}, &f) == 0);
  r.settle();
  CHECK(!f->signaled() && r.walk(vm, 0x10000000).kind == Xe2Walk::Null);
  {
    std::lock_guard<std::mutex> g(r.primary.engine.mutex);
    r.primary.engine.paused = false;
  }
  const uint64_t small2 = r.object(64 * 1024, 2);   // its clear job makes the model run the queue again
  (void)small2;
  r.settle(10);
  CHECK(f->signaled() && r.walk(vm, 0x10000000).kind == Xe2Walk::Page);
  // Full: a local-only object fails with ENOSPC; with system memory allowed it goes there; purgeable memory is given back.
  const uint64_t filler = r.object(32 * kMiB, 2);
  r.settle();   // its clears finish: a clear still running is never purged
  im::XeObjectDesc d;
  d.size = 16 * kMiB;
  d.placement = 2;
  uint64_t t = 0;
  CHECK(r.be->create_object(d, &t) == -err::kNoSpc);
  d.placement = 3;
  CHECK(r.be->create_object(d, &t) == 0 && r.be->object_info(t, &info) && info.backed && !info.local);
  d.size = 128 * kMiB;
  d.placement = 2;
  CHECK(r.be->create_object(d, &t) == -err::kTooBig);
  r.be->set_purgeable(filler, true);
  d.size = 16 * kMiB;
  CHECK(r.be->create_object(d, &t) == 0 && r.be->object_info(t, &info) && info.local);
  CHECK(r.be->object_purged(filler) && r.be->counters().purged == 1);
  // A purged object gets new memory at its next map.
  r.be->set_purgeable(filler, false);
  r.be->destroy_object(t);
  r.settle();
  CHECK(bind(r, vm, {map_step(filler, 0x80000000, 64 * 1024)}, &f) == 0);
  r.settle();
  CHECK(r.be->object_info(filler, &info) && info.backed && !info.purged && f->signaled());
  // Prefetch to a region the placement does not allow is refused; to its own region it is nothing.
  XeBindStep pf = map_step(big, 0x40000000, 64 * 1024);
  pf.op = im::XeStepOp::Prefetch;
  pf.region = 0;
  CHECK(bind(r, vm, {pf}, &f) == -err::kInval);
  pf.region = 1;
  CHECK(bind(r, vm, {pf}, &f) == 0);
  CHECK(r.be->counters().moves == 0);
}

// --- Moving memory between regions (9.8): prefetch, eviction under pressure, suspend

uint32_t copy_commands(Rig& r, size_t from) {
  // The copy batches of the migration jobs since `from`: every second batch is a copy batch (the update batch comes first).
  return static_cast<uint32_t>((r.primary.engine.ppgtt_batches.size() - from) / 2);
}

void test_moves() {
  for (bool ccs : {false, true}) {
    Part p = battlemage();
    p.flat_ccs = ccs;
    Rig r(p);
    const uint64_t vm = r.vm();
    // 12 MiB allowed in both regions, backed in local memory, mapped.
    const uint64_t o = r.object(12 * kMiB, 3);
    IntelXe2XeBackend::ObjectInfo info;
    CHECK(r.be->object_info(o, &info) && info.local);
    FenceRef f;
    CHECK(bind(r, vm, {map_step(o, 0x40000000, 12 * kMiB, 0, 3)}, &f) == 0);
    r.settle();
    CHECK(f->signaled() && (r.walk(vm, 0x40000000).entry & pte::kDevice));
    CHECK(r.be->local_memory_in_use() == 12 * kMiB);
    const uint64_t free_before = r.vram.stats().free;
    // Prefetch to system memory: copied (8 + 4 MiB blocks, 4 MiB chunks with CCS), mapped again without the device bit, the TLB told,
    // the old local memory given back.
    const size_t batches = r.primary.engine.ppgtt_batches.size();
    (void)r.tlb.take();
    XeBindStep pf = map_step(o, 0x40000000, 12 * kMiB);
    pf.op = im::XeStepOp::Prefetch;
    pf.region = 0;
    CHECK(bind(r, vm, {pf}, &f) == 0);
    r.settle();
    CHECK(f->signaled() && !f->failed());
    CHECK(r.be->object_info(o, &info) && info.backed && !info.local && info.mappings == 1);
    CHECK(info.ccs_buffers == (ccs ? 3u : 0u));
    const uint32_t copies = ccs ? 3 : 2;
    CHECK(r.be->counters().moves == 1 && r.be->counters().copies == copies && copy_commands(r, batches) == copies);
    const Xe2Walk w = r.walk(vm, 0x40000000);
    CHECK(w.kind == Xe2Walk::Page && !(w.entry & pte::kDevice));
    CHECK(!r.tlb.take().empty());
    CHECK(r.vram.stats().free == free_before + 12 * kMiB && r.be->local_memory_in_use() == 0);
    // And back: the saved CCS goes back with the data (or, without one, nothing extra); the mapping is local again.
    const size_t batches2 = r.primary.engine.ppgtt_batches.size();
    pf.region = 1;
    CHECK(bind(r, vm, {pf}, &f) == 0);
    r.settle();
    CHECK(r.be->object_info(o, &info) && info.local && info.ccs_buffers == 0 && info.mappings == 1);
    CHECK(r.be->counters().moves == 2 && copy_commands(r, batches2) == copies);
    CHECK(r.walk(vm, 0x40000000).entry & pte::kDevice);

    // A small object out and not back.
    const uint64_t sys = r.object(64 * 1024, 3);
    CHECK(bind(r, vm, {map_step(sys, 0x50000000, 64 * 1024)}, &f) == 0);
    r.settle();
    XeBindStep ps = map_step(sys, 0x50000000, 64 * 1024);
    ps.op = im::XeStepOp::Prefetch;
    ps.region = 0;
    CHECK(bind(r, vm, {ps}, &f) == 0);
    r.settle();
    CHECK(r.be->object_info(sys, &info) && !info.local);

    // Suspend (15.3 step 4): every local object leaves, whatever its placement; resume step 6 brings them back.
    const uint64_t only_local = r.object(4 * kMiB, 2);
    r.settle();
    CHECK(r.be->local_memory_in_use() == 16 * kMiB);
    CHECK(r.be->evict_local_memory() == 0);
    CHECK(r.be->local_memory_in_use() == 0 && r.be->counters().suspend_evictions == 2);
    CHECK(r.be->object_info(only_local, &info) && !info.local && info.evicted);
    CHECK(r.be->object_info(sys, &info) && !info.local && !info.evicted);   // it was in system memory: it stays there
    CHECK(r.be->restore_local_memory() == 0);
    CHECK(r.be->local_memory_in_use() == 16 * kMiB && r.be->counters().suspend_restores == 2);
    CHECK(r.be->object_info(only_local, &info) && info.local && !info.evicted);
    CHECK(r.be->object_info(o, &info) && info.local && info.mappings == 1 && (r.walk(vm, 0x40000000).entry & pte::kDevice));

    // Eviction under pressure: local memory is 64 MiB; a 52 MiB local-only object pushes the idle 12 MiB one (system allowed) out.
    const uint64_t huge = r.object(52 * kMiB, 2);
    CHECK(r.be->object_info(huge, &info) && info.local);
    CHECK(r.be->object_info(o, &info) && !info.local && r.be->counters().evictions == 1);
    CHECK(!(r.walk(vm, 0x40000000).entry & pte::kDevice));
    r.settle();
    // An object that was never in local memory (it went to system memory while local memory was full) comes in by prefetch: with flat
    // CCS its CCS is cleared first (one clear and one copy per 4 MiB chunk), without it two 8 MiB copies.
    const uint64_t late = r.object(16 * kMiB, 3);
    CHECK(r.be->object_info(late, &info) && !info.local);
    r.be->destroy_object(huge);
    r.settle();
    CHECK(bind(r, vm, {map_step(late, 0x60000000, 16 * kMiB)}, &f) == 0);
    r.settle();
    const uint64_t copies_before = r.be->counters().copies;
    const size_t batches3 = r.primary.engine.ppgtt_batches.size();
    XeBindStep pl = map_step(late, 0x60000000, 16 * kMiB);
    pl.op = im::XeStepOp::Prefetch;
    pl.region = 1;
    CHECK(bind(r, vm, {pl}, &f) == 0);
    r.settle();
    CHECK(r.be->object_info(late, &info) && info.local && (r.walk(vm, 0x60000000).entry & pte::kDevice));
    CHECK(r.be->counters().copies - copies_before == (ccs ? 4u : 2u));
    CHECK(copy_commands(r, batches3) == (ccs ? 8u : 2u));
    CHECK(r.be->counters().move_failures == 0);
  }
}

// A move waits for exec jobs of VMs that map the object; with them stuck it is refused (EBUSY) and nothing changes. A copy job that
// fails leaves the object in its old memory.
void test_move_failures() {
  Rig r(battlemage());
  const uint64_t vm = r.vm();
  const uint64_t o = r.object(1 * kMiB, 3);
  FenceRef f;
  CHECK(bind(r, vm, {map_step(o, 0x40000000, 1 * kMiB, 0, 3)}, &f) == 0);
  r.settle();
  const uint64_t q = r.queue(vm);
  {
    std::lock_guard<std::mutex> g(r.primary.engine.mutex);
    r.primary.engine.paused = true;
  }
  FenceRef j;
  CHECK(exec(r, q, vm, 0x100000, &j) == 0);
  r.settle();
  CHECK(r.be->evict_local_memory() == -err::kBusy);
  IntelXe2XeBackend::ObjectInfo info;
  CHECK(r.be->object_info(o, &info) && info.local && !info.evicted);
  CHECK(r.be->counters().move_failures >= 1);
  {
    std::lock_guard<std::mutex> g(r.primary.engine.mutex);
    r.primary.engine.paused = false;
  }
  r.settle(20);
  CHECK(r.be->evict_local_memory() == 0 && r.be->object_info(o, &info) && !info.local && info.evicted);
  CHECK(r.be->restore_local_memory() == 0 && r.be->object_info(o, &info) && info.local);
  // No migration batch slots: nothing can move.
  Part p = battlemage();
  p.batch_slots = 0;
  Rig none(p);
  CHECK(none.be->evict_local_memory() == 0);   // nothing in local memory (no object could be cleared there)
}

void test_small_bar() {
  DmaArena arena;
  Rig r(battlemage());
  // Rebuild the backend with a small BAR: local memory 0 to 60 MiB, its visible part (a second allocator) 60 to 64 MiB.
  r.be.reset();
  r.vram.shutdown();
  CHECK(r.vram.init_range(0, 60 * kMiB) == VramStatus::Ok);
  Xe2XeBackendParts bp;
  bp.identity = &r.identity;
  bp.submission = &*r.sub;
  bp.allocator = &r.arena;
  bp.time = &r.time;
  bp.tlb = &r.tlb;
  bp.processes = &r.processes;
  bp.vram = &r.vram;
  bp.migrate = &r.migrate;
  Xe2XeBackendConfig bc;
  bc.vram_all_visible = false;
  r.be.emplace(bp, bc);
  im::XeObjectDesc d;
  d.size = 64 * 1024;
  d.placement = 2;
  d.flags = ux::kDrmXeGemCreateFlagNeedsVisibleVram;
  uint64_t t = 0;
  CHECK(r.be->create_object(d, &t) == -err::kNoSpc);
  d.flags = 0;
  CHECK(r.be->create_object(d, &t) == 0);
  // With a visible allocator the flag takes memory from it.
  IntelXe2Vram visible(arena);
  CHECK(visible.init_range(60 * kMiB, 4 * kMiB) == VramStatus::Ok);
  r.be.reset();
  bp.visible_vram = &visible;
  r.be.emplace(bp, bc);
  d.flags = ux::kDrmXeGemCreateFlagNeedsVisibleVram;
  CHECK(r.be->create_object(d, &t) == 0 && visible.stats().allocations == 1);
  r.settle();
  r.be.reset();
}

// --- Failures: memory running out at every allocation of a bind leaves the VM as it was.

void test_bind_out_of_memory() {
  for (uint32_t n = 0;; ++n) {
    Rig r;
    const uint64_t vm = r.vm();
    const uint64_t obj = r.object(4 * kMiB);
    FenceRef f;
    // A small mapping keeps the upper tables of the first GiB alive, so putting the old records back needs no memory.
    CHECK(bind(r, vm, {map_step(obj, 0x1000, 4096)}, &f) == 0);
    CHECK(bind(r, vm, {map_step(obj, 0x200000, 4 * kMiB)}, &f) == 0);
    const uint64_t page = r.walk(vm, 0x200000).physical;
    // An unmap that cuts a 2 MiB page (a remap), then a map of a new range in one job; the job is built before memory runs out.
    im::XeBindJob job(r.arena);
    job.vm_token = vm;
    CHECK(job.steps.push_back(unmap_step(0x210000, 0x1000)) && job.steps.push_back(map_step(obj, 0x40000000, kMiB)));
    r.arena.fail_after(n);
    const int32_t res = r.be->bind(job, &f);
    r.arena.clear_failures();
    if (res != 0 && res != -err::kNoMem) printf("n %u res %d\n", n, res);
    IntelXe2XeBackend::VmInfo info;
    CHECK(r.be->vm_info(vm, &info));
    if (res == 0) {
      CHECK(n > 0 && r.walk(vm, 0x210000).kind == Xe2Walk::Null && r.walk(vm, 0x40000000).kind == Xe2Walk::Page);
      CHECK(info.mappings == 4);
      break;
    }
    CHECK(res == -err::kNoMem);
    // As before: two records, every page mapped where it was; the VM is still usable.
    if (info.banned || info.mappings != 2 || r.walk(vm, 0x210000).physical != page + 0x10000 || r.walk(vm, 0x40000000).kind != Xe2Walk::Null)
      printf("n %u banned %d mappings %llu at %d/%llx new %d\n", n, info.banned, (unsigned long long)info.mappings, r.walk(vm, 0x210000).kind,
             (unsigned long long)r.walk(vm, 0x210000).physical, r.walk(vm, 0x40000000).kind);
    CHECK(!info.banned && info.mappings == 2 && r.walk(vm, 0x210000).physical == page + 0x10000);
    CHECK(r.walk(vm, 0x40000000).kind == Xe2Walk::Null && r.walk(vm, 0x1000).kind == Xe2Walk::Page);
    IntelXe2XeBackend::ObjectInfo oi;
    CHECK(r.be->object_info(obj, &oi) && oi.mappings == info.mappings);
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
}

// A failed TLB invalidation keeps the removed memory until the VM goes.
void test_tlb_failure() {
  Rig r;
  const uint64_t vm = r.vm();
  const uint64_t obj = r.object(64 * 1024);
  FenceRef f;
  CHECK(bind(r, vm, {map_step(obj, 0x100000, 64 * 1024)}, &f) == 0);
  r.be->destroy_object(obj);
  r.tlb.fail = true;
  CHECK(bind(r, vm, {unmap_step(0x100000, 64 * 1024)}, &f) == 0);
  CHECK(r.be->counters().tlb_failures == 1);
  // The object is gone from the table but its memory lives on in the stale record: the arena still has its chunk.
  const uint64_t live = r.arena.live_device_allocations();
  r.tlb.fail = false;
  r.be->destroy_vm(vm);
  CHECK(r.arena.live_device_allocations() < live);
}

// --- Xe2GucVmTlb: GTs whose GuC does not run need nothing.

void test_guc_tlb() {
  FakeDriverTime time;
  IntelXe2Tlb tlb(time);
  Xe2GucVmTlb v(tlb);
  CHECK(v.invalidate_vm(5, 0, 1ull << 30));
  CHECK(tlb.issued(Gt::Primary) == 0 && tlb.issued(Gt::Media) == 0);
}

// --- The whole path: IntelMemXeFile's ioctls over this backend.

void test_through_xe_file() {
  Rig r;
  im::XeDeviceFacts facts;
  facts.device = im::make_device(im::Platform::LunarLake);
  facts.va_bits = 48;
  CHECK(facts.add_engine({im::XeEngineClass::Render, 0, 0, 0, 0x2000}));
  im::XeRegionFacts sys;
  sys.total_size = 1ull << 30;
  CHECK(facts.add_region(sys));
  im::XeGtFacts g0;
  CHECK(facts.add_gt(g0));
  im::XeDeviceConfig cfg;
  FakeIntelMemXeWaiter waiter;
  FakeIntelMemSyncFiles files(r.arena);
  im::IntelMemSyncObjects sync(waiter, files, r.arena);
  im::IntelMemSyncObjFile syncfile(sync, r.arena);
  FakeIntelMemUser user;
  im::IntelMemXeDevice device(facts, cfg, *r.be, sync, r.arena);
  r.be->set_events(&device.user_fence_events());
  {
    im::IntelMemXeFile file(device, syncfile, r.arena);
    user.map(0x100000, 0x10000);
    ux::XeGemCreate gc{};
    gc.size = 0x10000;
    gc.placement = 1;
    gc.cpu_caching = ux::kDrmXeGemCpuCachingWb;
    CHECK(file.gem_create(&gc, user) == 0 && gc.handle != 0);
    ux::XeVmCreate vc{};
    vc.flags = ux::kDrmXeVmCreateFlagScratchPage;
    CHECK(file.vm_create(&vc) == 0);
    ux::XeVmBind vb{};
    vb.vm_id = vc.vm_id;
    vb.num_binds = 1;
    vb.bind.obj = gc.handle;
    vb.bind.addr = 0x1000000;
    vb.bind.range = 0x10000;
    vb.bind.op = ux::kDrmXeVmBindOpMap;
    vb.bind.pat_index = 2;
    CHECK(file.vm_bind(vb, user) == 0);
    ux::XeEngineClassInstance eci{0, 0, 0, 0};
    CHECK(user.poke(0x108000, &eci, sizeof(eci)));
    ux::XeExecQueueCreate qc{};
    qc.width = 1;
    qc.num_placements = 1;
    qc.vm_id = vc.vm_id;
    qc.instances = 0x108000;
    CHECK(file.exec_queue_create(&qc, im::IntelMemCaller{}, user) == 0);
    ux::XeExec ex{};
    ex.exec_queue_id = qc.exec_queue_id;
    ex.address = 0x1000000;
    ex.num_batch_buffer = 1;
    CHECK(file.exec(ex, user) == 0);
    CHECK(r.primary.engine.ppgtt_batches.size() == 1 && r.primary.engine.ppgtt_batches[0] == 0x1000000);
    r.settle();
    ux::XeExecQueueGetProperty gp{};
    gp.exec_queue_id = qc.exec_queue_id;
    gp.property = ux::kDrmXeExecQueueGetPropertyBan;
    CHECK(file.exec_queue_get_property(&gp) == 0 && gp.value == 0);
    CHECK(r.be->live_vms() == 1);
  }
  // Closing the file destroyed the queue, unmapped and destroyed the VM.
  r.settle();
  CHECK(r.be->live_vms() == 0);
  r.be->set_events(nullptr);
}

// --- Threads: four threads with their own VMs and queues, the worker running.

void test_threads() {
  Rig r;
  CHECK(r.be->start_worker());
  CHECK(r.sub->start_worker());
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&r, &errors, t] {
      uint64_t vm = 0;
      if (r.be->create_vm(ux::kDrmXeVmCreateFlagScratchPage, &vm) != 0) ++errors;
      im::XeObjectDesc d;
      d.size = 64 * 1024;
      d.placement = 1;
      uint64_t obj = 0;
      if (r.be->create_object(d, &obj) != 0) ++errors;
      im::XeQueueDesc qd;
      qd.vm_token = vm;
      qd.engine_class = t % 2 ? 1 : 0;
      uint64_t q = 0;
      if (r.be->create_queue(qd, &q) != 0) ++errors;
      for (int i = 0; i < 20; ++i) {
        FenceRef bf, jf, uf;
        const uint64_t va = 0x100000 + static_cast<uint64_t>(i % 4) * 0x100000;
        if (bind(r, vm, {map_step(obj, va, 64 * 1024)}, &bf) != 0) ++errors;
        if (exec(r, q, vm, va, &jf, {bf}) != 0) ++errors;
        if (bind(r, vm, {unmap_step(va, 64 * 1024)}, &uf) != 0) ++errors;
        if (uf->wait_us(5'000'000, r.time) != hardware::driver::FenceStatus::Done || !jf->signaled()) ++errors;
      }
      r.be->kill_queue(q);
      r.be->destroy_object(obj);
      r.be->destroy_vm(vm);
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors == 0);
  for (int i = 0; i < 100 && r.be->live_vms() != 0; ++i) {
    r.be->poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(r.be->live_vms() == 0 && r.be->pending_work() == 0);
  r.be->stop_worker();
}

}  // namespace

int main() {
  test_system_objects();
  test_bind_map_unmap();
  test_exec();
  test_unmap_barrier();
  test_user_fences();
  test_userptr();
  test_invalidate_range();
  test_local_memory();
  test_moves();
  test_move_failures();
  test_small_bar();
  test_bind_out_of_memory();
  test_tlb_failure();
  test_guc_tlb();
  test_through_xe_file();
  test_threads();
  if (g_failed) {
    printf("IntelXe2XeBackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2XeBackendTest: all passed\n");
  return 0;
}

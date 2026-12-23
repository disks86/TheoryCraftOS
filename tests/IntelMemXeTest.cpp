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

// The xe ioctls of the Intel memory-and-submission unit (MemoryAndSubmission.md 17.2, IoctlSemantics 2.1 to 2.6): GEM_CREATE with
// every rule and the PXP extension, GEM_MMAP_OFFSET and mmap() lookups, VM_CREATE / VM_DESTROY with every flag rule, exec queues with
// every placement rule and property, WAIT_USER_FENCE (every operator, relative, absolute and endless timeouts, interruption, queue
// reset), VM_BIND (every argument rule, the mapping list after maps, overlapping maps, unmaps, unmap-all and prefetch, undo on
// failure, the jobs and syncs), EXEC (every rule, parallel queues, sync-only calls, long-running VMs, the fences waited for and left in
// objects), MADVISE (every attribute, splitting, purging), VM_QUERY_MEM_RANGE_ATTRS and VM_GET_PROPERTY (sizes, contents, every rule,
// the fault log's limit and closing, a reporter thread), the PAT view, a fault at every user access, bit flips of the bind
// operations, and threads.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemSync.hpp"
#include "FakeIntelMemUser.hpp"
#include "FakeIntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"

using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_xe;
namespace us = hardware::intel_mem::uapi_sync;
using drivertest::DmaArena;
using drivertest::FakeIntelMemSyncFiles;
using drivertest::FakeIntelMemUser;
using drivertest::FakeIntelMemXeBackend;
using drivertest::FakeIntelMemXeWaiter;
using FenceRef = SharedPointer<IntelMemDmaFence>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kArgs = 0x100000;    // extensions, instance arrays, bind arrays
constexpr uint64_t kSyncs = 0x200000;   // sync arrays
constexpr uint64_t kFence = 0x300000;   // user-fence words

XeDeviceFacts lunar_lake() {
  XeDeviceFacts f;
  f.device = make_device(Platform::LunarLake);
  f.va_bits = 48;
  f.pxp_status = 1;
  f.cpu_addr_mirror = true;
  f.disable_state_cache_fix = true;
  CHECK(f.add_engine({XeEngineClass::Render, 0, 0, 0, 0x2000}));
  CHECK(f.add_engine({XeEngineClass::Copy, 0, 0, 0, 0x22000}));
  CHECK(f.add_engine({XeEngineClass::VideoDecode, 0, 1, 0, 0x1c0000}));
  CHECK(f.add_engine({XeEngineClass::VideoDecode, 1, 1, 1, 0x1c4000}));
  CHECK(f.add_engine({XeEngineClass::VideoDecode, 2, 1, 2, 0x1c8000}));
  CHECK(f.add_engine({XeEngineClass::VideoDecode, 3, 1, 3, 0x1cc000}));
  XeRegionFacts sys;
  sys.total_size = 16ull << 30;
  CHECK(f.add_region(sys));
  XeGtFacts g0;
  g0.gt_id = 0;
  CHECK(f.add_gt(g0));
  XeGtFacts g1;
  g1.gt_id = 1;
  g1.type = 1;
  CHECK(f.add_gt(g1));
  return f;
}

XeDeviceFacts battlemage() {
  XeDeviceFacts f;
  f.device = make_device(Platform::Battlemage);
  f.discrete = true;
  f.needs_64k_vram_pages = true;
  f.va_bits = 48;
  CHECK(f.add_engine({XeEngineClass::Render, 0, 0, 0, 0x2000}));
  XeRegionFacts sys;
  CHECK(f.add_region(sys));
  XeRegionFacts vram;
  vram.mem_class = 1;
  vram.instance = 1;
  vram.min_page_size = 65536;
  CHECK(f.add_region(vram));
  XeGtFacts g0;
  CHECK(f.add_gt(g0));
  return f;
}

struct Rig {
  explicit Rig(const XeDeviceFacts& f = lunar_lake(), XeDeviceConfig c = config())
      : facts(f), cfg(c), backend(arena), files(arena), sync(waiter, files, arena), syncfile(sync, arena),
        device(facts, cfg, backend, sync, arena), file(device, syncfile, arena) {
    user.map(kArgs, 0x10000);
    user.map(kSyncs, 0x10000);
    user.map(kFence, 0x1000);
  }
  static XeDeviceConfig config() {
    XeDeviceConfig c;
    c.page_faults = true;
    c.multi_queue = true;
    c.parallel_class_mask = 1u << 2;
    return c;
  }
  DmaArena arena{256ull << 20};
  XeDeviceFacts facts;
  XeDeviceConfig cfg;
  FakeIntelMemXeBackend backend;
  FakeIntelMemXeWaiter waiter;
  FakeIntelMemSyncFiles files;
  IntelMemSyncObjects sync;
  IntelMemSyncObjFile syncfile;
  FakeIntelMemUser user;
  IntelMemXeDevice device;
  IntelMemXeFile file;

  uint32_t bo(uint64_t size = 0x10000, uint16_t caching = u::kDrmXeGemCpuCachingWb, uint32_t placement = 1, uint32_t vm = 0,
              uint32_t flags = 0) {
    u::XeGemCreate a{};
    a.size = size;
    a.cpu_caching = caching;
    a.placement = placement;
    a.vm_id = vm;
    a.flags = flags;
    const int32_t r = file.gem_create(&a, user);
    CHECK(r == 0);
    return a.handle;
  }
  uint32_t vm(uint32_t flags = 0) {
    u::XeVmCreate a{};
    a.flags = flags;
    CHECK(file.vm_create(&a) == 0);
    return a.vm_id;
  }
  int32_t queue(uint32_t vm_id, std::vector<u::XeEngineClassInstance> eci, uint16_t width = 1, uint64_t ext = 0, uint32_t* id = nullptr,
                IntelMemCaller caller = {}) {
    CHECK(user.poke(kArgs + 0x8000, eci.data(), eci.size() * sizeof(eci[0])));
    u::XeExecQueueCreate a{};
    a.width = width;
    a.num_placements = static_cast<uint16_t>(eci.size() / width);
    a.vm_id = vm_id;
    a.instances = kArgs + 0x8000;
    a.extensions = ext;
    const int32_t r = file.exec_queue_create(&a, caller, user);
    if (id) *id = a.exec_queue_id;
    return r;
  }
  uint32_t render_queue(uint32_t vm_id) {
    uint32_t id = 0;
    CHECK(queue(vm_id, {{0, 0, 0, 0}}, 1, 0, &id) == 0);
    return id;
  }
  uint32_t bind_queue(uint32_t vm_id) {
    uint32_t id = 0;
    CHECK(queue(vm_id, {{5, 0, 0, 0}}, 1, 0, &id) == 0);
    return id;
  }
  uint32_t syncobj() {
    us::SyncobjCreate a{};
    CHECK(syncfile.create(&a) == 0);
    return a.handle;
  }
  FenceRef syncobj_fence(uint32_t handle) {
    SharedPointer<IntelMemSyncObj> o;
    CHECK(syncfile.lookup(handle, &o) == 0);
    return o ? o->fence() : FenceRef();
  }
  void put_syncs(std::vector<u::XeSync> s) { CHECK(user.poke(kSyncs, s.data(), s.size() * sizeof(u::XeSync))); }
  int32_t bind(uint32_t vm_id, u::XeVmBindOp op, uint32_t queue_id = 0, uint32_t num_syncs = 0) {
    u::XeVmBind a{};
    a.vm_id = vm_id;
    a.exec_queue_id = queue_id;
    a.num_binds = 1;
    a.bind = op;
    a.num_syncs = num_syncs;
    a.syncs = kSyncs;
    return file.vm_bind(a, user);
  }
  std::vector<XeVma> vmas(uint32_t vm_id) {
    List<XeVma> l(arena);
    CHECK(file.vmas(vm_id, &l));
    std::vector<XeVma> out;
    for (const XeVma& v : l) out.push_back(v);
    return out;
  }
};

u::XeVmBindOp map_op(uint32_t obj, uint64_t addr, uint64_t range, uint64_t offset = 0, uint16_t pat = 2) {
  u::XeVmBindOp op{};
  op.obj = obj;
  op.addr = addr;
  op.range = range;
  op.obj_offset = offset;
  op.op = u::kDrmXeVmBindOpMap;
  op.pat_index = pat;
  return op;
}

u::XeVmBindOp unmap_op(uint64_t addr, uint64_t range) {
  u::XeVmBindOp op{};
  op.addr = addr;
  op.range = range;
  op.op = u::kDrmXeVmBindOpUnmap;
  return op;
}

u::XeSync sync_of(uint32_t type, uint32_t handle_or_zero, bool signal, uint64_t point = 0) {
  u::XeSync s{};
  s.type = type;
  s.flags = signal ? u::kDrmXeSyncFlagSignal : 0;
  s.handle = handle_or_zero;
  s.timeline_value = point;
  return s;
}

u::XeSync ufence(uint64_t addr, uint64_t value) {
  u::XeSync s{};
  s.type = u::kDrmXeSyncTypeUserFence;
  s.flags = u::kDrmXeSyncFlagSignal;
  s.addr = addr;
  s.timeline_value = value;
  return s;
}

// ---------------------------------------------------------------- PAT

void test_pat() {
  XePatEntry e;
  const IntelMemDevice lnl = make_device(Platform::LunarLake), ptl = make_device(Platform::PantherLake);
  CHECK(xe_pat_entry(lnl, 0, &e) && !e.coherent && !e.compressed);
  CHECK(xe_pat_entry(lnl, 2, &e) && e.coherent && e.two_way);
  CHECK(xe_pat_entry(lnl, 1, &e) && e.coherent && !e.two_way);
  CHECK(xe_pat_entry(lnl, 12, &e) && e.compressed && !e.coherent);
  CHECK(!xe_pat_entry(lnl, 16, &e) && !xe_pat_entry(lnl, 17, &e) && !xe_pat_entry(lnl, 18, &e) && !xe_pat_entry(lnl, 32, &e));
  CHECK(xe_pat_entry(ptl, 16, &e) && e.compressed && e.coherent);
  CHECK(!xe_pat_entry(ptl, 17, &e) && !xe_pat_entry(ptl, 19, &e));
  CHECK(xe_pat_entry(make_device(Platform::Xe3pAndLater), 19, &e) && e.coherent);
  IntelMemDevice bmg = make_device(Platform::Battlemage);
  bmg.graphics_version = 2001;
  CHECK(xe_pat_entry(bmg, 27, &e) && !xe_pat_entry(bmg, 28, &e));
  const IntelMemDevice mtl = make_device(Platform::MeteorLake);
  CHECK(xe_pat_entry(mtl, 3, &e) && e.coherent && !e.two_way);
  CHECK(xe_pat_entry(mtl, 4, &e) && e.two_way && xe_pat_entry(mtl, 0, &e) && !e.coherent && !xe_pat_entry(mtl, 5, &e));
  const IntelMemDevice tgl = make_device(Platform::TigerLake);
  CHECK(xe_pat_entry(tgl, 0, &e) && e.coherent && xe_pat_entry(tgl, 3, &e) && !e.coherent && !xe_pat_entry(tgl, 4, &e));
  const IntelMemDevice pvc = make_device(Platform::PonteVecchio);
  CHECK(xe_pat_entry(pvc, 7, &e) && e.coherent && xe_pat_entry(pvc, 6, &e) && !e.coherent && !xe_pat_entry(pvc, 8, &e));
  CHECK(!xe_pat_entry(make_device(Platform::Skylake), 0, &e));
}

// ---------------------------------------------------------------- GEM

void test_gem_create() {
  Rig r;
  auto create = [&](u::XeGemCreate a) { return r.file.gem_create(&a, r.user); };
  u::XeGemCreate good{};
  good.size = 0x2000;
  good.placement = 1;
  good.cpu_caching = u::kDrmXeGemCpuCachingWb;
  CHECK(create(good) == 0);
  u::XeGemCreate a = good;
  a.pad[1] = 1;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.reserved[0] = 1;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.flags = 0x10;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.handle = 5;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.size = 0;
  CHECK(create(a) == -err::kInval);
  a.size = 0x1001;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.placement = 0;
  CHECK(create(a) == -err::kInval);
  a.placement = 2;   // no VRAM on Lunar Lake
  CHECK(create(a) == -err::kInval);
  a = good;
  a.cpu_caching = 0;
  CHECK(create(a) == -err::kInval);
  a.cpu_caching = 3;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.flags = u::kDrmXeGemCreateFlagScanout;
  CHECK(create(a) == -err::kInval);
  a.cpu_caching = u::kDrmXeGemCpuCachingWc;
  CHECK(create(a) == 0);
  a = good;
  a.flags = u::kDrmXeGemCreateFlagNeedsVisibleVram;
  CHECK(create(a) == -err::kInval);
  a = good;
  a.flags = u::kDrmXeGemCreateFlagNoCompression | u::kDrmXeGemCreateFlagDeferBacking;
  CHECK(create(a) == 0);
  a = good;
  a.vm_id = 9;
  CHECK(create(a) == -err::kNoEnt);
  // Handles: lowest free from 1.
  CHECK(r.file.close(2) == 0 && r.file.close(2) == -err::kInval);
  a = good;
  CHECK(r.file.gem_create(&a, r.user) == 0 && a.handle == 2);
  // Backend failures pass through; nothing is left behind.
  r.backend.fail_next(r.backend.fail_object, err::kNoSpc);
  a = good;
  CHECK(r.file.gem_create(&a, r.user) == -err::kNoSpc && a.handle == 0);

  // Meteor Lake: no-compression is EOPNOTSUPP before Xe2.
  {
    XeDeviceFacts m = lunar_lake();
    m.device = make_device(Platform::MeteorLake);
    Rig rm(m);
    u::XeGemCreate b = good;
    b.flags = u::kDrmXeGemCreateFlagNoCompression;
    CHECK(rm.file.gem_create(&b, rm.user) == -err::kOpNotSupp);
  }
  // Battlemage: VRAM needs WC; needs-visible needs VRAM.
  {
    Rig rb(battlemage());
    u::XeGemCreate b = good;
    b.placement = 3;
    CHECK(rb.file.gem_create(&b, rb.user) == -err::kInval);
    b.cpu_caching = u::kDrmXeGemCpuCachingWc;
    b.flags = u::kDrmXeGemCreateFlagNeedsVisibleVram;
    CHECK(rb.file.gem_create(&b, rb.user) == 0 && rb.backend.objects.rbegin()->second.placement == 3);
    b = good;
    b.placement = 4;
    CHECK(rb.file.gem_create(&b, rb.user) == -err::kInval);
  }
  // A VM-private object; a destroyed VM is ENOENT.
  {
    const uint32_t vm = r.vm();
    a = good;
    a.vm_id = vm;
    CHECK(r.file.gem_create(&a, r.user) == 0 && r.backend.objects.rbegin()->second.vm_token != 0);
    u::XeVmDestroy d{};
    d.vm_id = vm;
    CHECK(r.file.vm_destroy(d) == 0);
    a = good;
    a.vm_id = vm;
    CHECK(r.file.gem_create(&a, r.user) == -err::kNoEnt);
  }
}

void test_gem_pxp_extension() {
  Rig r;
  u::XeGemCreate good{};
  good.size = 0x1000;
  good.placement = 1;
  good.cpu_caching = u::kDrmXeGemCpuCachingWc;
  auto with = [&](u::XeExtSetProperty p) {
    CHECK(r.user.put(kArgs, p));
    u::XeGemCreate a = good;
    a.extensions = kArgs;
    return r.file.gem_create(&a, r.user);
  };
  u::XeExtSetProperty p{};
  p.base.name = u::kDrmXeGemCreateExtensionSetProperty;
  p.property = u::kDrmXeGemCreateSetPropertyPxpType;
  p.value = u::kDrmXePxpTypeHwdrm;
  CHECK(with(p) == 0 && r.backend.objects.rbegin()->second.pxp);
  p.value = u::kDrmXePxpTypeNone;
  CHECK(with(p) == 0 && !r.backend.objects.rbegin()->second.pxp);
  p.value = 2;
  CHECK(with(p) == -err::kInval);
  p.value = 1;
  p.property = 1;
  CHECK(with(p) == -err::kInval);
  p.property = 0;
  p.pad = 1;
  CHECK(with(p) == -err::kInval);
  p.pad = 0;
  p.reserved[1] = 1;
  CHECK(with(p) == -err::kInval);
  p.reserved[1] = 0;
  p.base.pad = 1;
  CHECK(with(p) == -err::kInval);
  p.base.pad = 0;
  p.base.name = 1;
  CHECK(with(p) == -err::kInval);
  p.base.name = 0;
  // Set twice in one chain.
  {
    u::XeExtSetProperty second = p;
    p.base.next_extension = kArgs + 0x100;
    CHECK(r.user.put(kArgs + 0x100, second));
    CHECK(with(p) == -err::kInval);
    p.base.next_extension = 0;
  }
  // A chain that loops: E2BIG after 16 links.
  {
    u::XeExtSetProperty loop = p;
    loop.value = 0;
    loop.base.next_extension = kArgs;
    loop.property = 0;
    CHECK(r.user.put(kArgs, loop));
    u::XeGemCreate a = good;
    a.extensions = kArgs;
    const int32_t res = r.file.gem_create(&a, r.user);
    CHECK(res == -err::kInval || res == -err::kTooBig);   // (the second link is the same property: EINVAL)
  }
  // Unreadable.
  {
    u::XeGemCreate a = good;
    a.extensions = 0x900000;
    CHECK(r.file.gem_create(&a, r.user) == -err::kFault);
  }
  // No PXP on the part.
  r.facts.pxp_status = -err::kNoDev;
  p.value = 1;
  CHECK(with(p) == -err::kNoDev);
}

void test_extension_chains() {
  // Exec-queue chains: a property named twice ends the walk with EINVAL at its second link; an unknown extension name is EINVAL; a
  // chain of seven distinct properties (the most there are) is accepted, so the 16-link limit is never the first rule a real chain
  // meets.
  Rig r;
  const uint32_t vm = r.vm();
  auto chain = [&](std::vector<std::pair<uint32_t, uint64_t>> props) {
    for (size_t i = 0; i < props.size(); ++i) {
      u::XeExtSetProperty p{};
      p.base.name = u::kDrmXeExecQueueExtensionSetProperty;
      p.base.next_extension = i + 1 < props.size() ? kArgs + (i + 1) * 64 : 0;
      p.property = props[i].first;
      p.value = props[i].second;
      CHECK(r.user.put(kArgs + i * 64, p));
    }
    return r.queue(vm, {{0, 0, 0, 0}}, 1, kArgs);
  };
  CHECK(chain({{0, 1}, {0, 1}}) == -err::kInval);
  CHECK(chain({{0, 1}, {1, 1000}, {2, 0}, {3, 0x5000}, {6, 1}}) == 0);
  u::XeExtSetProperty self{};
  self.base.name = 7;
  self.base.next_extension = kArgs;
  CHECK(r.user.put(kArgs, self));
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, kArgs) == -err::kInval);
  // A self-loop of a property that may repeat does not exist; a loop is ended by the set-twice rule.
  self.base.name = 0;
  self.property = 1;
  self.value = 1000;
  CHECK(r.user.put(kArgs, self));
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, kArgs) == -err::kInval);
}

void test_mmap_offset() {
  Rig r;
  const uint32_t a = r.bo(0x3000), b = r.bo(0x1000);
  u::XeGemMmapOffset m{};
  m.handle = a;
  CHECK(r.file.gem_mmap_offset(&m) == 0);
  const uint64_t off_a = m.offset;
  CHECK(off_a != 0 && off_a % 4096 == 0 && off_a > kXePciBarrierOffset);
  CHECK(r.file.gem_mmap_offset(&m) == 0 && m.offset == off_a);
  m.handle = b;
  CHECK(r.file.gem_mmap_offset(&m) == 0 && m.offset == off_a + 0x3000);
  const uint64_t off_b = m.offset;
  m = {};
  m.flags = u::kDrmXeMmapOffsetFlagPciBarrier;
  CHECK(r.file.gem_mmap_offset(&m) == 0 && m.offset == kXePciBarrierOffset);
  m.handle = a;
  CHECK(r.file.gem_mmap_offset(&m) == -err::kInval);
  m = {};
  m.handle = a;
  m.flags = 2;
  CHECK(r.file.gem_mmap_offset(&m) == -err::kInval);
  m.flags = 0;
  m.extensions = 1;
  CHECK(r.file.gem_mmap_offset(&m) == -err::kInval);
  m.extensions = 0;
  m.reserved[1] = 1;
  CHECK(r.file.gem_mmap_offset(&m) == -err::kInval);
  m.reserved[1] = 0;
  m.handle = 77;
  CHECK(r.file.gem_mmap_offset(&m) == -err::kNoEnt);
  // mmap(): inside the object, not past it; another file without a handle EACCES, with one it may.
  SharedPointer<IntelMemXeObject> o;
  uint64_t inside = 0;
  CHECK(r.file.mmap_lookup(off_a + 0x1000, 0x2000, &o, &inside) == 0 && inside == 0x1000 && o->size == 0x3000);
  CHECK(r.file.mmap_lookup(off_a + 0x1000, 0x2001, &o, &inside) == -err::kInval);
  CHECK(r.file.mmap_lookup(off_a + 1, 0x1000, &o, &inside) == -err::kInval);
  CHECK(r.file.mmap_lookup(off_a, 0, &o, &inside) == -err::kInval);
  CHECK(r.file.mmap_lookup(kXePciBarrierOffset, 0x1000, &o, &inside) == -err::kInval);
  IntelMemSyncObjFile sync2(r.sync, r.arena);
  IntelMemXeFile other(r.device, sync2, r.arena);
  CHECK(other.mmap_lookup(off_b, 0x1000, &o, &inside) == -err::kAccess);
  SharedPointer<IntelMemXeObject> shared;
  CHECK(r.file.lookup(b, &shared) == 0);
  uint32_t h2 = 0;
  CHECK(other.add_handle(shared, &h2) == 0 && h2 == 1);
  CHECK(other.mmap_lookup(off_b, 0x1000, &o, &inside) == 0 && o.get() == shared.get());
  // A freed object gives its offsets back; the next object reuses them.
  o.reset();
  shared.reset();
  CHECK(r.file.close(a) == 0);
  CHECK(r.file.mmap_lookup(off_a, 0x1000, &o, &inside) == -err::kInval);
  const uint32_t c = r.bo(0x2000);
  m = {};
  m.handle = c;
  CHECK(r.file.gem_mmap_offset(&m) == 0 && m.offset == off_a);
}

// ---------------------------------------------------------------- VMs

void test_vm_create() {
  Rig r;
  auto create = [&](uint32_t flags) {
    u::XeVmCreate a{};
    a.flags = flags;
    const int32_t res = r.file.vm_create(&a);
    return res;
  };
  CHECK(create(0) == 0);
  CHECK(create(u::kDrmXeVmCreateFlagScratchPage) == 0);
  CHECK(create(u::kDrmXeVmCreateFlagLrMode) == 0);
  CHECK(create(u::kDrmXeVmCreateFlagLrMode | u::kDrmXeVmCreateFlagFaultMode) == 0);
  CHECK(create(u::kDrmXeVmCreateFlagLrMode | u::kDrmXeVmCreateFlagFaultMode | u::kDrmXeVmCreateFlagNoVmOvercommit) == 0);
  CHECK(create(u::kDrmXeVmCreateFlagFaultMode) == -err::kInval);
  CHECK(create(u::kDrmXeVmCreateFlagNoVmOvercommit) == -err::kInval);
  CHECK(create(u::kDrmXeVmCreateFlagLrMode | u::kDrmXeVmCreateFlagFaultMode | u::kDrmXeVmCreateFlagScratchPage) == -err::kInval);
  CHECK(create(0x10) == -err::kInval);
  u::XeVmCreate a{};
  a.extensions = 1;
  CHECK(r.file.vm_create(&a) == -err::kInval);
  a = {};
  a.reserved[0] = 1;
  CHECK(r.file.vm_create(&a) == -err::kInval);
  CHECK(r.file.vm_count() == 5);
  // Ids from 1, the lowest free one reused.
  u::XeVmDestroy d{};
  d.vm_id = 2;
  CHECK(r.file.vm_destroy(d) == 0 && r.file.vm_destroy(d) == -err::kNoEnt);
  a = {};
  CHECK(r.file.vm_create(&a) == 0 && a.vm_id == 2);
  d.pad = 1;
  CHECK(r.file.vm_destroy(d) == -err::kInval);
  d.pad = 0;
  d.reserved[1] = 1;
  CHECK(r.file.vm_destroy(d) == -err::kInval);
  // Backend failure.
  r.backend.fail_next(r.backend.fail_vm, err::kNoMem);
  a = {};
  CHECK(r.file.vm_create(&a) == -err::kNoMem && a.vm_id == 0);
  // Without page-fault support fault mode is refused; with it allowed, scratch pages may go with it; the workaround adds scratch.
  {
    XeDeviceConfig c = Rig::config();
    c.page_faults = false;
    c.force_scratch = true;
    Rig rn(lunar_lake(), c);
    u::XeVmCreate b{};
    b.flags = u::kDrmXeVmCreateFlagLrMode | u::kDrmXeVmCreateFlagFaultMode;
    CHECK(rn.file.vm_create(&b) == -err::kInval);
    b.flags = 0;
    CHECK(rn.file.vm_create(&b) == 0 && rn.backend.vms.begin()->second == u::kDrmXeVmCreateFlagScratchPage);
    c.page_faults = true;
    c.scratch_with_faults = true;
    Rig rs(lunar_lake(), c);
    b.flags = u::kDrmXeVmCreateFlagLrMode | u::kDrmXeVmCreateFlagFaultMode;
    CHECK(rs.file.vm_create(&b) == 0);
  }
  // A VM's mappings go when it does; the backend's address space with the last reference.
  {
    Rig rv;
    const uint32_t vm = rv.vm();
    const uint32_t bo = rv.bo();
    CHECK(rv.bind(vm, map_op(bo, 0x100000, 0x10000)) == 0);
    d = {};
    d.vm_id = vm;
    CHECK(rv.file.vm_destroy(d) == 0 && rv.backend.destroyed_vms.size() == 1);
  }
}

// ---------------------------------------------------------------- exec queues

void test_exec_queue_create() {
  Rig r;
  const uint32_t vm = r.vm();
  uint32_t id = 0;
  CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, 0, &id) == 0 && id == 1);
  const XeQueueDesc& d = r.backend.queues.rbegin()->second;
  CHECK(d.engine_class == 0 && d.logical_mask == 1 && d.priority == 1 && d.timeslice_us == 1000 && !d.bind_queue);
  // Placements: four video decode engines; a parallel queue of width 2 over two placements each, logically contiguous.
  CHECK(r.queue(vm, {{2, 0, 1, 0}, {2, 1, 1, 0}, {2, 2, 1, 0}, {2, 3, 1, 0}}, 1, 0, &id) == 0 &&
        r.backend.queues.rbegin()->second.logical_mask == 0xf);
  CHECK(r.queue(vm, {{2, 0, 1, 0}, {2, 2, 1, 0}, {2, 1, 1, 0}, {2, 3, 1, 0}}, 2, 0, &id) == 0 &&
        r.backend.queues.rbegin()->second.logical_mask == 0x5);
  CHECK(r.queue(vm, {{2, 0, 1, 0}, {2, 1, 1, 0}, {2, 2, 1, 0}, {2, 3, 1, 0}}, 2) == -err::kInval);   // not contiguous
  CHECK(r.queue(vm, {{0, 0, 0, 0}, {0, 0, 0, 0}}, 2) == -err::kInval);   // render cannot be parallel... (same engine: not contiguous)
  CHECK(r.queue(vm, {{0, 0, 0, 0}, {1, 0, 0, 0}}) == -err::kInval);       // two classes
  CHECK(r.queue(vm, {{2, 0, 1, 0}, {2, 1, 0, 0}}) == -err::kInval);       // two GTs
  CHECK(r.queue(vm, {{0, 1, 0, 0}}) == -err::kInval);                     // no such engine
  CHECK(r.queue(vm, {{0, 0, 5, 0}}) == -err::kInval);                     // no such GT
  // Width above 1 on a class without parallel submission.
  {
    XeDeviceFacts f = lunar_lake();
    CHECK(f.add_engine({XeEngineClass::Copy, 1, 0, 1, 0x24000}));
    Rig rc(f);
    const uint32_t v = rc.vm();
    CHECK(rc.queue(v, {{1, 0, 0, 0}, {1, 1, 0, 0}}, 2) == -err::kOpNotSupp);
    CHECK(rc.queue(v, {{1, 0, 0, 0}, {1, 1, 0, 0}}, 1) == 0);
  }
  // Counts: zero and above the limit.
  {
    u::XeExecQueueCreate a{};
    a.vm_id = vm;
    a.instances = kArgs;
    a.width = 0;
    a.num_placements = 1;
    CHECK(r.file.exec_queue_create(&a, {}, r.user) == -err::kInval);
    a.width = 5;
    a.num_placements = 2;
    CHECK(r.file.exec_queue_create(&a, {}, r.user) == -err::kInval);
    a.width = 1;
    a.num_placements = 1;
    a.flags = 2;
    CHECK(r.file.exec_queue_create(&a, {}, r.user) == -err::kInval);
    a.flags = u::kDrmXeExecQueueLowLatencyHint;
    a.reserved[0] = 1;
    CHECK(r.file.exec_queue_create(&a, {}, r.user) == -err::kInval);
    a.reserved[0] = 0;
    a.instances = 0x900000;
    CHECK(r.file.exec_queue_create(&a, {}, r.user) == -err::kFault);
  }
  // VM-bind queues: width, placements and instance must be 1, 1, 0.
  CHECK(r.queue(vm, {{5, 0, 0, 0}}, 1, 0, &id) == 0 && r.backend.queues.rbegin()->second.bind_queue);
  CHECK(r.queue(vm, {{5, 1, 0, 0}}) == -err::kInval);
  CHECK(r.queue(vm, {{5, 0, 0, 0}, {5, 0, 0, 0}}) == -err::kInval);
  // Unknown, destroyed VMs.
  CHECK(r.queue(99, {{0, 0, 0, 0}}) == -err::kNoEnt);
  const uint32_t gone = r.vm();
  u::XeVmDestroy vd{};
  vd.vm_id = gone;
  CHECK(r.file.vm_destroy(vd) == 0);
  CHECK(r.queue(gone, {{0, 0, 0, 0}}) == -err::kNoEnt);
  // Backend failure.
  r.backend.fail_next(r.backend.fail_queue, err::kNoMem);
  CHECK(r.queue(vm, {{0, 0, 0, 0}}) == -err::kNoMem);
}

void test_exec_queue_properties() {
  Rig r;
  const uint32_t vm = r.vm();
  auto with = [&](std::vector<std::pair<uint32_t, uint64_t>> props, IntelMemCaller caller = {}, std::vector<u::XeEngineClassInstance> eci = {{0, 0, 0, 0}},
                  uint32_t* id = nullptr) {
    for (size_t i = 0; i < props.size(); ++i) {
      u::XeExtSetProperty p{};
      p.base.name = u::kDrmXeExecQueueExtensionSetProperty;
      p.base.next_extension = i + 1 < props.size() ? kArgs + (i + 1) * 64 : 0;
      p.property = props[i].first;
      p.value = props[i].second;
      CHECK(r.user.put(kArgs + i * 64, p));
    }
    return r.queue(vm, eci, 1, props.empty() ? 0 : kArgs, id, caller);
  };
  IntelMemCaller nice;
  nice.sys_nice = true;
  // Priority.
  CHECK(with({{0, 0}}) == 0 && r.backend.queues.rbegin()->second.priority == 0);
  CHECK(with({{0, 1}}) == 0);
  CHECK(with({{0, 2}}) == -err::kPerm);
  CHECK(with({{0, 2}}, nice) == 0 && r.backend.queues.rbegin()->second.priority == 2);
  CHECK(with({{0, 3}}, nice) == -err::kInval);
  // Set twice.
  CHECK(with({{0, 1}, {0, 1}}) == -err::kInval);
  // Unknown property, pads.
  CHECK(with({{7, 0}}) == -err::kInval);
  {
    u::XeExtSetProperty p{};
    p.property = 0;
    p.pad = 1;
    CHECK(r.user.put(kArgs, p));
    CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, kArgs) == -err::kInval);
    p.pad = 0;
    p.reserved[0] = 1;
    CHECK(r.user.put(kArgs, p));
    CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, kArgs) == -err::kInval);
    p.reserved[0] = 0;
    p.base.name = 1;
    CHECK(r.user.put(kArgs, p));
    CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, kArgs) == -err::kInval);
    CHECK(r.queue(vm, {{0, 0, 0, 0}}, 1, 0x900000) == -err::kFault);
  }
  // Timeslice: within the class's limits; CAP_SYS_NICE against the fixed ones, or none without the limit option.
  CHECK(with({{1, 0}}) == -err::kInval);
  CHECK(with({{1, 1}}) == 0 && with({{1, 10000000}}) == 0 && with({{1, 10000001}}) == -err::kInval);
  r.cfg.timeslice_max_us[0] = 5000;
  CHECK(with({{1, 6000}}) == -err::kInval && with({{1, 6000}}, nice) == 0);
  CHECK(with({{1, 20000000}}, nice) == -err::kInval);
  r.cfg.schedtimeout_limit = false;
  CHECK(with({{1, 20000000}}, nice) == 0 && r.backend.queues.rbegin()->second.timeslice_us == 20000000);
  r.cfg.schedtimeout_limit = true;
  // PXP.
  CHECK(with({{2, 1}}) == 0 && r.backend.queues.rbegin()->second.pxp_type == 1);
  CHECK(with({{2, 2}}) == -err::kInval);
  r.facts.pxp_status = -err::kNoDev;
  CHECK(with({{2, 1}}) == -err::kNoDev && with({{2, 0}}) == 0);
  r.facts.pxp_status = 1;
  // Hang replay: kept; twice EINVAL.
  CHECK(with({{3, 0x1234000}}) == 0 && r.backend.queues.rbegin()->second.hang_replay == 0x1234000);
  CHECK(with({{3, 1}, {3, 2}}) == -err::kInval);
  // Disable the state-cache fix: render only.
  CHECK(with({{6, 1}}) == 0 && r.backend.queues.rbegin()->second.disable_state_cache_fix);
  CHECK(with({{6, 1}}, {}, {{1, 0, 0, 0}}) == -err::kOpNotSupp);
  // Multi-queue groups.
  uint32_t primary = 0, secondary = 0;
  CHECK(with({{4, u::kDrmXeMultiGroupCreate}}, {}, {{0, 0, 0, 0}}, &primary) == 0 && r.backend.queues.rbegin()->second.group_primary);
  CHECK(with({{4, primary}, {5, 2}}, {}, {{0, 0, 0, 0}}, &secondary) == 0);
  CHECK(r.backend.queues.rbegin()->second.group_priority == 2);
  CHECK(with({{4, secondary}}) == -err::kInval);   // a secondary is not a primary
  CHECK(with({{4, 99}}) == -err::kNoEnt);
  CHECK(with({{4, 1ull << 32}}) == -err::kInval);
  CHECK(with({{4, primary}}, {}, {{2, 1, 1, 0}}) == -err::kInval);   // another logical mask
  CHECK(with({{4, primary}, {0, 1}}) == -err::kInval);              // a secondary sets only group properties
  CHECK(with({{4, u::kDrmXeMultiGroupCreate}, {2, 1}}) == -err::kInval);   // with PXP
  CHECK(with({{5, 1}}) == -err::kInval);                           // group priority without group
  CHECK(with({{4, u::kDrmXeMultiGroupCreate}, {5, 3}}) == -err::kInval);
  // A group is full at 64.
  {
    Rig g;
    const uint32_t v = g.vm();
    uint32_t p = 0;
    u::XeExtSetProperty e{};
    e.base.name = 0;
    e.property = 4;
    e.value = u::kDrmXeMultiGroupCreate;
    CHECK(g.user.put(kArgs, e));
    CHECK(g.queue(v, {{0, 0, 0, 0}}, 1, kArgs, &p) == 0);
    e.value = p;
    CHECK(g.user.put(kArgs, e));
    for (uint32_t i = 1; i < kXeMaxGroupQueues; ++i) CHECK(g.queue(v, {{0, 0, 0, 0}}, 1, kArgs) == 0);
    CHECK(g.queue(v, {{0, 0, 0, 0}}, 1, kArgs) == -err::kInval);
    // Destroying a member makes room.
    u::XeExecQueueDestroy dq{};
    dq.exec_queue_id = p + 1;
    CHECK(g.file.exec_queue_destroy(dq) == 0);
    CHECK(g.queue(v, {{0, 0, 0, 0}}, 1, kArgs) == 0);
  }
  // Groups need the feature and a microcontroller; a parallel queue cannot join.
  r.cfg.has_uc = false;
  CHECK(with({{4, u::kDrmXeMultiGroupCreate}}) == -err::kOpNotSupp);
  r.cfg.multi_queue = false;
  CHECK(with({{4, u::kDrmXeMultiGroupCreate}}) == -err::kNoDev);
  r.cfg.multi_queue = true;
  r.cfg.has_uc = true;
  {
    u::XeExtSetProperty e{};
    e.property = 4;
    e.value = u::kDrmXeMultiGroupCreate;
    CHECK(r.user.put(kArgs, e));
    CHECK(r.queue(vm, {{2, 0, 1, 0}, {2, 1, 1, 0}}, 2, kArgs) == -err::kInval);
  }

  // GET_PROPERTY (ban), SET_PROPERTY (group priority), DESTROY.
  uint32_t q = 0;
  CHECK(with({}, {}, {{0, 0, 0, 0}}, &q) == 0);
  const uint64_t token = r.backend.queues.rbegin()->first;
  u::XeExecQueueGetProperty gp{};
  gp.exec_queue_id = q;
  CHECK(r.file.exec_queue_get_property(&gp) == 0 && gp.value == 0);
  r.backend.status[token].banned = true;
  CHECK(r.file.exec_queue_get_property(&gp) == 0 && gp.value == u::kDrmXeExecQueueBanReasonGpuHang);
  r.backend.status[token].ban_reasons = u::kDrmXeExecQueueBanReasonPageOffline;
  CHECK(r.file.exec_queue_get_property(&gp) == 0 && gp.value == u::kDrmXeExecQueueBanReasonPageOffline);
  gp.property = 1;
  CHECK(r.file.exec_queue_get_property(&gp) == -err::kInval);
  gp.property = 0;
  gp.extensions = 1;
  CHECK(r.file.exec_queue_get_property(&gp) == -err::kInval);
  gp.extensions = 0;
  gp.exec_queue_id = 99;
  CHECK(r.file.exec_queue_get_property(&gp) == -err::kNoEnt);
  u::XeExecQueueSetProperty sp{};
  sp.exec_queue_id = secondary;
  sp.property = u::kDrmXeExecQueueSetPropertyMultiQueuePriority;
  sp.value = 0;
  CHECK(r.file.exec_queue_set_property(sp) == 0);
  sp.value = 3;
  CHECK(r.file.exec_queue_set_property(sp) == -err::kInval);
  sp.value = 1;
  sp.exec_queue_id = q;   // not in a group
  CHECK(r.file.exec_queue_set_property(sp) == -err::kInval);
  sp.exec_queue_id = 99;
  CHECK(r.file.exec_queue_set_property(sp) == -err::kNoEnt);
  sp.exec_queue_id = secondary;
  sp.property = 0;
  CHECK(r.file.exec_queue_set_property(sp) == -err::kInval);
  sp.property = u::kDrmXeExecQueueSetPropertyMultiQueuePriority;
  sp.reserved[1] = 1;
  CHECK(r.file.exec_queue_set_property(sp) == -err::kInval);
  sp.reserved[1] = 0;
  r.backend.fail_next(r.backend.fail_priority, err::kIo);
  CHECK(r.file.exec_queue_set_property(sp) == -err::kIo);
  u::XeExecQueueDestroy dq{};
  dq.exec_queue_id = q;
  const size_t killed = r.backend.killed.size();
  CHECK(r.file.exec_queue_destroy(dq) == 0 && r.backend.killed.size() == killed + 1 && r.backend.killed.back() == token);
  CHECK(r.file.exec_queue_destroy(dq) == -err::kNoEnt);
  dq.pad = 1;
  CHECK(r.file.exec_queue_destroy(dq) == -err::kInval);
}

// ---------------------------------------------------------------- WAIT_USER_FENCE

void test_wait_user_fence() {
  Rig r;
  auto wait = [&](u::XeWaitUserFence* a) { return r.file.wait_user_fence(a, r.user); };
  CHECK(r.user.put<uint64_t>(kFence, 5));
  u::XeWaitUserFence a{};
  a.addr = kFence;
  a.mask = ~uint64_t{0};
  a.value = 5;
  a.timeout = 1000;
  a.op = u::kDrmXeUfenceWaitOpEq;
  CHECK(wait(&a) == 0 && a.timeout == 1000 && r.waiter.waits == 0);
  // Every operator: (memory & mask) op (value & mask).
  struct Case {
    uint16_t op;
    uint64_t value;
    bool pass;
  };
  for (Case c : {Case{0, 5, true}, Case{0, 4, false}, Case{1, 4, true}, Case{1, 5, false}, Case{2, 4, true}, Case{2, 5, false},
                 Case{3, 5, true}, Case{3, 6, false}, Case{4, 6, true}, Case{4, 5, false}, Case{5, 5, true}, Case{5, 4, false}}) {
    u::XeWaitUserFence b = a;
    b.op = c.op;
    b.value = c.value;
    b.timeout = 0;
    CHECK(wait(&b) == (c.pass ? 0 : -err::kTime));
  }
  u::XeWaitUserFence m = a;
  m.value = 0x105;
  m.mask = 0xff;
  CHECK(wait(&m) == 0);
  // Argument rules.
  for (int field = 0; field < 6; ++field) {
    u::XeWaitUserFence b = a;
    if (field == 0) b.extensions = 1;
    if (field == 1) b.pad = 1;
    if (field == 2) b.pad2 = 1;
    if (field == 3) b.reserved[1] = 1;
    if (field == 4) b.flags = 2;
    if (field == 5) b.op = 6;
    CHECK(wait(&b) == -err::kInval);
  }
  u::XeWaitUserFence b = a;
  b.addr = kFence + 4;
  CHECK(wait(&b) == -err::kInval);
  b = a;
  b.addr = 0x900000;
  CHECK(wait(&b) == -err::kFault);
  b = a;
  b.exec_queue_id = 9;
  CHECK(wait(&b) == -err::kNoEnt);
  // A relative timeout that runs out: ETIME, 0 left.
  b = a;
  b.value = 6;
  b.timeout = 3000000;
  CHECK(wait(&b) == -err::kTime && b.timeout == 0);
  // The value changes while it sleeps: woken, the time left written back.
  r.waiter.waits = 0;
  r.waiter.step_on_signal = 1000;
  b = a;
  b.value = 6;
  b.timeout = 5000000;
  r.waiter.hook = [&] {
    CHECK(r.user.put<uint64_t>(kFence, 6));
    r.device.user_fence_events().notify();
  };
  CHECK(wait(&b) == 0 && b.timeout == 5000000 - 1000 && r.waiter.waits == 1);
  // Endless: written back as the largest value.
  b = a;
  b.value = 7;
  b.timeout = -1;
  r.waiter.hook = [&] {
    CHECK(r.user.put<uint64_t>(kFence, 7));
    r.device.user_fence_events().notify();
  };
  CHECK(wait(&b) == 0 && b.timeout == INT64_MAX);
  CHECK(r.waiter.timeouts.back() == IIntelMemFenceWaiter::kForeverNs);
  // Absolute: against the clock, not written back; one already past is ETIME at once.
  b = a;
  b.value = 8;
  b.flags = u::kDrmXeUfenceWaitFlagAbstime;
  b.timeout = static_cast<int64_t>(r.waiter.now_ns() + 2000);
  const int64_t abs = b.timeout;
  CHECK(wait(&b) == -err::kTime && b.timeout == abs && r.waiter.timeouts.back() == 2000);
  b.timeout = 5;
  const uint64_t waits = r.waiter.waits;
  CHECK(wait(&b) == -err::kTime && r.waiter.waits == waits);
  // Interrupted: ERESTARTSYS.
  b = a;
  b.value = 9;
  b.timeout = 1000000;
  r.waiter.interrupt = true;
  CHECK(wait(&b) == -err::kRestartSys);
  // A queue reset while waiting: EIO.
  const uint32_t vm = r.vm();
  const uint32_t q = r.render_queue(vm);
  const uint64_t token = r.backend.queues.rbegin()->first;
  b = a;
  b.value = 9;
  b.timeout = 1000000;
  b.exec_queue_id = q;
  r.waiter.hook = [&] { r.backend.status[token].reset = true; };
  CHECK(wait(&b) == -err::kIo);
}

// ---------------------------------------------------------------- VM_BIND

void test_bind_op_rules() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t bo = r.bo(0x20000);
  auto check = [&](u::XeVmBindOp op, int32_t expect) {
    const int32_t res = r.bind(vm, op);
    CHECK(res == expect);
    if (res != expect) printf("  got %d expected %d\n", res, expect);
  };
  u::XeVmBindOp good = map_op(bo, 0x100000, 0x10000);
  check(good, 0);
  u::XeVmBindOp op = good;
  op.extensions = 1;
  check(op, -err::kInval);
  op = good;
  op.pad = 1;
  check(op, -err::kInval);
  op = good;
  op.pad2 = 1;
  check(op, -err::kInval);
  op = good;
  op.reserved[2] = 1;
  check(op, -err::kInval);
  op = good;
  op.pat_index = 17;   // reserved on Xe2
  check(op, -err::kInval);
  op.pat_index = 32;
  check(op, -err::kInval);
  op = good;
  op.op = 5;
  check(op, -err::kInval);
  op = good;
  op.flags = 0x100;
  check(op, -err::kInval);
  op = good;
  op.flags = u::kDrmXeVmBindFlagNull;
  check(op, -err::kInval);   // an object with null
  op.obj = 0;
  op.obj_offset = 0x1000;
  check(op, -err::kInval);   // an offset with null
  op.obj_offset = 0;
  check(op, 0);
  op.op = u::kDrmXeVmBindOpUnmap;
  check(op, -err::kInval);   // null on an unmap
  op = good;
  op.obj = 0;
  check(op, -err::kInval);   // a map with nothing
  op = good;
  op.op = u::kDrmXeVmBindOpUnmapAll;
  check(op, -err::kInval);   // with address and range
  op.addr = 0;
  op.range = 0;
  op.obj_offset = 0;
  check(op, 0);
  op.obj = 0;
  check(op, -err::kInval);
  op = good;
  op.op = u::kDrmXeVmBindOpUnmap;
  check(op, -err::kInval);   // an unmap with an object
  op.obj = 0;
  op.obj_offset = 0;
  check(op, 0);
  op = good;
  op.op = u::kDrmXeVmBindOpMapUserptr;
  check(op, -err::kInval);   // userptr with an object
  op.obj = 0;
  op.userptr = 0x7000000;
  op.pat_index = 0;          // no coherency
  check(op, -err::kInval);
  op.pat_index = 12;         // compression
  check(op, -err::kInval);
  op.pat_index = 1;
  check(op, 0);
  op = good;
  op.op = u::kDrmXeVmBindOpPrefetch;
  check(op, -err::kInval);   // prefetch with an object
  op.obj = 0;
  op.obj_offset = 0;
  op.prefetch_mem_region_instance = 3;
  check(op, -err::kInval);   // no such region
  op.prefetch_mem_region_instance = 0;
  check(op, 0);
  op.prefetch_mem_region_instance = 0xffffffffu;
  check(op, 0);
  op = good;
  op.prefetch_mem_region_instance = 1;
  check(op, -err::kInval);   // a region on a non-prefetch
  op = good;
  op.flags = u::kDrmXeVmBindFlagDecompress;
  check(op, -err::kOpNotSupp);   // integrated
  op = good;
  op.flags = u::kDrmXeVmBindFlagCpuAddrMirror;
  op.obj = 0;
  op.obj_offset = 0;
  check(op, 0);
  op.flags |= u::kDrmXeVmBindFlagMadviseAutoreset;
  check(op, 0);
  op.flags = u::kDrmXeVmBindFlagMadviseAutoreset;
  op.obj = bo;
  check(op, -err::kInval);   // autoreset without mirror
  op = good;
  op.addr += 0x800;
  check(op, -err::kInval);
  op = good;
  op.range = 0x1800;
  check(op, -err::kInval);
  op = good;
  op.obj_offset = 0x10;
  check(op, -err::kInval);
  op = good;
  op.range = 0;
  check(op, -err::kInval);
  // Per object (2.6.3): range and offset inside it, coherency against its CPU caching.
  op = good;
  op.range = 0x30000;
  check(op, -err::kInval);
  op = good;
  op.obj_offset = 0x18000;
  check(op, -err::kInval);
  op.obj_offset = 0x10000;
  check(op, 0);
  op = good;
  op.pat_index = 0;   // WB object, non-coherent entry
  check(op, -err::kInval);
  const uint32_t wc = r.bo(0x10000, u::kDrmXeGemCpuCachingWc);
  op = map_op(wc, 0x200000, 0x10000, 0, 0);
  check(op, 0);
  // Compression on a no-compression object.
  const uint32_t nc = r.bo(0x10000, u::kDrmXeGemCpuCachingWc, 1, 0, u::kDrmXeGemCreateFlagNoCompression);
  check(map_op(nc, 0x300000, 0x10000, 0, 12), -err::kInval);
  check(map_op(wc, 0x300000, 0x10000, 0, 12), 0);
  // Unknown object, beyond the VM.
  check(map_op(77, 0x100000, 0x10000), -err::kNoEnt);
  check(map_op(bo, (1ull << 48) - 0x8000, 0x10000), -err::kInval);
  // A protected object whose key went stale: ENOEXEC with the check flag.
  {
    u::XeExtSetProperty p{};
    p.property = 0;
    p.value = 1;
    CHECK(r.user.put(kArgs, p));
    u::XeGemCreate a{};
    a.size = 0x10000;
    a.placement = 1;
    a.cpu_caching = u::kDrmXeGemCpuCachingWb;
    a.extensions = kArgs;
    CHECK(r.file.gem_create(&a, r.user) == 0);
    r.backend.invalid_keys.insert(r.backend.objects.rbegin()->first);
    op = map_op(a.handle, 0x400000, 0x10000);
    op.flags = u::kDrmXeVmBindFlagCheckPxp;
    check(op, -err::kNoExec);
    op.flags = 0;
    check(op, 0);
  }
  // A private object of another VM.
  {
    const uint32_t vm2 = r.vm();
    const uint32_t priv = r.bo(0x10000, u::kDrmXeGemCpuCachingWb, 1, vm2);
    check(map_op(priv, 0x500000, 0x10000), -err::kInval);
    CHECK(r.bind(vm2, map_op(priv, 0x500000, 0x10000)) == 0);
  }
  // VM and queue rules.
  CHECK(r.bind(99, good) == -err::kInval);
  CHECK(r.bind(vm, good, 99) == -err::kNoEnt);
  const uint32_t rq = r.render_queue(vm);
  CHECK(r.bind(vm, good, rq) == -err::kInval);
  const uint32_t other_vm = r.vm();
  const uint32_t bq_other = r.bind_queue(other_vm);
  CHECK(r.bind(vm, good, bq_other) == -err::kInval);
  const uint32_t bq = r.bind_queue(vm);
  CHECK(r.bind(vm, good, bq) == 0 && r.backend.binds.back().queue == r.backend.queues.rbegin()->first);
  // Top-level fields.
  u::XeVmBind a{};
  a.vm_id = vm;
  a.num_binds = 1;
  a.bind = good;
  a.pad = 1;
  CHECK(r.file.vm_bind(a, r.user) == -err::kInval);
  a.pad = 0;
  a.reserved[1] = 1;
  CHECK(r.file.vm_bind(a, r.user) == -err::kInval);
  a.reserved[1] = 0;
  a.num_syncs = 1025;
  CHECK(r.file.vm_bind(a, r.user) == -err::kInval);
}

void test_bind_battlemage() {
  XeDeviceConfig c = Rig::config();
  c.l2_flush_opt = true;
  Rig r(battlemage(), c);
  const uint32_t vm = r.vm();
  const uint32_t vram = r.bo(0x40000, u::kDrmXeGemCpuCachingWc, 2);
  CHECK(r.bind(vm, map_op(vram, 0x100000, 0x10000)) == 0);
  CHECK(r.bind(vm, map_op(vram, 0x108000, 0x10000)) == -err::kInval);   // 64 KiB pages
  CHECK(r.bind(vm, map_op(vram, 0x200000, 0x8000)) == -err::kInval);
  CHECK(r.bind(vm, map_op(vram, 0x200000, 0x10000, 0x1000)) == -err::kInval);
  const uint32_t sys = r.bo(0x10000, u::kDrmXeGemCpuCachingWc, 1);
  CHECK(r.bind(vm, map_op(sys, 0x308000, 0x8000, 0, 0)) == 0);           // system memory: 4 KiB is enough
  // Decompression: discrete Xe2 with flat CCS only, and an uncompressed entry.
  u::XeVmBindOp d = map_op(vram, 0x400000, 0x10000);
  d.flags = u::kDrmXeVmBindFlagDecompress;
  CHECK(r.bind(vm, d) == -err::kOpNotSupp);
  r.cfg.has_flat_ccs = true;
  CHECK(r.bind(vm, d) == 0);
  d.pat_index = 12;
  CHECK(r.bind(vm, d) == -err::kInval);
  // Imported buffers: coherent entries only, no compression, PAT 19 or 2-way with the L2 flush optimisation.
  SharedPointer<IntelMemXeObject> imported = r.device.make_imported(0x9999, 0x10000);
  uint32_t h = 0;
  CHECK(r.file.add_handle(imported, &h) == 0);
  CHECK(r.bind(vm, map_op(h, 0x500000, 0x10000, 0, 0)) == -err::kInval);
  CHECK(r.bind(vm, map_op(h, 0x500000, 0x10000, 0, 1)) == -err::kInval);   // 1-way
  CHECK(r.bind(vm, map_op(h, 0x500000, 0x10000, 0, 2)) == 0);              // 2-way
  r.cfg.l2_flush_opt = false;
  CHECK(r.bind(vm, map_op(h, 0x600000, 0x10000, 0, 1)) == 0);
}

void test_bind_mappings() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t a = r.bo(0x100000), b = r.bo(0x10000);
  const uint64_t ta = r.backend.objects.begin()->first;
  CHECK(r.bind(vm, map_op(a, 0x100000, 0x40000, 0x10000)) == 0);
  auto v = r.vmas(vm);
  CHECK(v.size() == 1 && v[0].start == 0x100000 && v[0].end == 0x140000 && v[0].offset == 0x10000 && v[0].kind == XeVmaKind::Object);
  CHECK(r.backend.binds.back().steps.size() == 1 && r.backend.binds.back().steps[0].op == XeStepOp::Map &&
        r.backend.binds.back().steps[0].object_token == ta && r.backend.binds.back().steps[0].pat_index == 2);
  // Unmap the middle: two pieces, the right one's offset moved.
  CHECK(r.bind(vm, unmap_op(0x110000, 0x10000)) == 0);
  v = r.vmas(vm);
  CHECK(v.size() == 2 && v[0].end == 0x110000 && v[1].start == 0x120000 && v[1].offset == 0x30000);
  CHECK(r.backend.binds.back().steps.size() == 1 && r.backend.binds.back().steps[0].op == XeStepOp::Unmap &&
        r.backend.binds.back().steps[0].start == 0x110000 && r.backend.binds.back().steps[0].end == 0x120000);
  // A map over both pieces and a gap: the overlapped parts are unmapped first, then the new mapping.
  CHECK(r.bind(vm, map_op(b, 0x108000, 0x10000)) == 0);
  v = r.vmas(vm);
  CHECK(v.size() == 3 && v[0].end == 0x108000 && v[1].start == 0x108000 && v[1].end == 0x118000 && v[2].start == 0x120000);
  const auto& steps = r.backend.binds.back().steps;
  CHECK(steps.size() == 2 && steps[0].op == XeStepOp::Unmap && steps[0].start == 0x108000 && steps[0].end == 0x110000 &&
        steps[1].op == XeStepOp::Map);
  // Null and user-pointer mappings.
  u::XeVmBindOp n{};
  n.op = u::kDrmXeVmBindOpMap;
  n.flags = u::kDrmXeVmBindFlagNull;
  n.addr = 0x200000;
  n.range = 0x10000;
  CHECK(r.bind(vm, n) == 0);
  u::XeVmBindOp up{};
  up.op = u::kDrmXeVmBindOpMapUserptr;
  up.userptr = 0x7f0000000000ull;
  up.addr = 0x300000;
  up.range = 0x20000;
  up.pat_index = 1;
  CHECK(r.bind(vm, up) == 0);
  v = r.vmas(vm);
  CHECK(v.size() == 5 && v[3].kind == XeVmaKind::Null && v[4].kind == XeVmaKind::Userptr && v[4].offset == 0x7f0000000000ull);
  // Prefetch: one step per overlapped mapping, null ranges skipped.
  u::XeVmBindOp pf{};
  pf.op = u::kDrmXeVmBindOpPrefetch;
  pf.addr = 0x100000;
  pf.range = 0x210000;
  CHECK(r.bind(vm, pf) == 0);
  CHECK(r.backend.binds.back().steps.size() == 4 && r.backend.binds.back().steps[0].op == XeStepOp::Prefetch &&
        r.backend.binds.back().steps[3].start == 0x300000 && r.backend.binds.back().steps[3].end == 0x310000);
  CHECK(r.vmas(vm).size() == 5);
  // Unmap-all of `a`: both pieces.
  u::XeVmBindOp all{};
  all.op = u::kDrmXeVmBindOpUnmapAll;
  all.obj = a;
  CHECK(r.bind(vm, all) == 0 && r.backend.binds.back().steps.size() == 2);
  v = r.vmas(vm);
  CHECK(v.size() == 3 && v[0].start == 0x108000);
  // Nothing to do (unmapping a hole): no job; the syncs get the last fence.
  const size_t jobs = r.backend.binds.size();
  const uint32_t so = r.syncobj();
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, so, true)});
  CHECK(r.bind(vm, unmap_op(0x800000, 0x10000), 0, 1) == 0 && r.backend.binds.size() == jobs);
  CHECK(r.syncobj_fence(so).get() == r.backend.binds.back().fence.get());
  // An array of operations runs as one job; a failure undoes everything.
  u::XeVmBindOp ops[2] = {unmap_op(0x108000, 0x10000), map_op(b, 0x900000, 0x10000)};
  CHECK(r.user.poke(kArgs, ops, sizeof(ops)));
  u::XeVmBind arr{};
  arr.vm_id = vm;
  arr.num_binds = 2;
  arr.vector_of_binds = kArgs;
  r.backend.fail_next(r.backend.fail_bind, err::kNoMem);
  const auto before = r.vmas(vm);
  CHECK(r.file.vm_bind(arr, r.user) == -err::kNoMem && r.vmas(vm).size() == before.size() && r.vmas(vm)[0].start == before[0].start);
  CHECK(r.file.vm_bind(arr, r.user) == 0 && r.backend.binds.back().steps.size() == 2);
  v = r.vmas(vm);
  CHECK(v.back().start == 0x900000);
  // A failing operation in the array: nothing is planned at all.
  ops[1].op = 9;
  CHECK(r.user.poke(kArgs, ops, sizeof(ops)));
  CHECK(r.file.vm_bind(arr, r.user) == -err::kInval);
  arr.vector_of_binds = 0x900000;
  CHECK(r.file.vm_bind(arr, r.user) == -err::kFault);
  arr.num_binds = kXeMaxBindOps + 1;
  CHECK(r.file.vm_bind(arr, r.user) == -err::kNoBufs);
}

void test_bind_syncs() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t bo = r.bo(0x100000);
  const uint32_t in = r.syncobj(), out = r.syncobj(), tl = r.syncobj();
  // An input sync object without a fence is EINVAL.
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, in, false)});
  CHECK(r.bind(vm, map_op(bo, 0x100000, 0x10000), 0, 1) == -err::kInval);
  // Give it one: the job waits for it; the out object and timeline point get the job's fence; the user fence goes with the job.
  FenceRef pending = FenceRef::make(r.arena, r.arena, false);
  {
    SharedPointer<IntelMemSyncObj> o;
    CHECK(r.syncfile.lookup(in, &o) == 0);
    r.sync.replace_fence(*o, pending);
  }
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, in, false), sync_of(u::kDrmXeSyncTypeSyncobj, out, true),
               sync_of(u::kDrmXeSyncTypeTimelineSyncobj, tl, true, 3), ufence(kFence, 42)});
  CHECK(r.bind(vm, map_op(bo, 0x100000, 0x10000), 0, 4) == 0);
  const auto& job = r.backend.binds.back();
  CHECK(job.waits.size() == 1 && job.waits[0].get() == pending.get());
  CHECK(job.user_fence.present && job.user_fence.address == kFence && job.user_fence.value == 42);
  CHECK(r.syncobj_fence(out).get() == job.fence.get());
  FenceRef point;
  {
    SharedPointer<IntelMemSyncObj> o;
    CHECK(r.syncfile.lookup(tl, &o) == 0);
    CHECK(r.sync.find_fence(*o, 3, false, 0, &point) == 0 && point);
    CHECK(point.get() == job.fence.get() || (point->kind() == IntelMemDmaFence::Kind::Chain && point->chain_fence().get() == job.fence.get()));
  }
  // The next bind on the default queue: the VM keeps its last fence; num_binds 0 signals the syncs with it.
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, true)});
  u::XeVmBind none{};
  none.vm_id = vm;
  none.num_syncs = 1;
  none.syncs = kSyncs;
  CHECK(r.file.vm_bind(none, r.user) == 0 && r.syncobj_fence(out).get() == job.fence.get());
  // ...but not with a user fence there.
  r.put_syncs({ufence(kFence, 1)});
  CHECK(r.file.vm_bind(none, r.user) == -err::kOpNotSupp);
  // Sync rules.
  auto one = [&](u::XeSync s) {
    r.put_syncs({s});
    return r.bind(vm, map_op(bo, 0x200000, 0x10000), 0, 1);
  };
  u::XeSync s = sync_of(u::kDrmXeSyncTypeSyncobj, out, true);
  s.flags = 2;
  CHECK(one(s) == -err::kInval);
  s = sync_of(u::kDrmXeSyncTypeSyncobj, out, true);
  s.reserved[0] = 1;
  CHECK(one(s) == -err::kInval);
  s = sync_of(u::kDrmXeSyncTypeSyncobj, out, true);
  s.extensions = 1;
  CHECK(one(s) == -err::kInval);
  s = sync_of(3, out, true);
  CHECK(one(s) == -err::kInval);
  s = sync_of(u::kDrmXeSyncTypeSyncobj, 99, true);
  CHECK(one(s) == -err::kNoEnt);
  s = sync_of(u::kDrmXeSyncTypeSyncobj, out, true);
  s.addr |= 1ull << 32;
  CHECK(one(s) == -err::kInval);
  s = sync_of(u::kDrmXeSyncTypeTimelineSyncobj, tl, true, 0);
  CHECK(one(s) == -err::kInval);
  s = sync_of(u::kDrmXeSyncTypeTimelineSyncobj, tl, false, 9);   // not submitted
  CHECK(one(s) == -err::kInval);
  s = ufence(kFence + 4, 1);
  CHECK(one(s) == -err::kInval);
  s = ufence(kFence, 1);
  s.flags = 0;
  CHECK(one(s) == -err::kOpNotSupp);
  r.put_syncs({ufence(kFence, 1), ufence(kFence + 8, 1)});
  CHECK(r.bind(vm, map_op(bo, 0x200000, 0x10000), 0, 2) == -err::kInval);
  u::XeVmBind a{};
  a.vm_id = vm;
  a.num_binds = 1;
  a.bind = map_op(bo, 0x200000, 0x10000);
  a.num_syncs = 1;
  a.syncs = 0x900000;
  CHECK(r.file.vm_bind(a, r.user) == -err::kFault);
  // Long-running VMs: sync objects cannot be signalled.
  const uint32_t lr = r.vm(u::kDrmXeVmCreateFlagLrMode);
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, true)});
  CHECK(r.bind(lr, map_op(bo, 0x200000, 0x10000), 0, 1) == -err::kOpNotSupp);
  r.put_syncs({ufence(kFence, 5)});
  CHECK(r.bind(lr, map_op(bo, 0x200000, 0x10000), 0, 1) == 0);
}

// ---------------------------------------------------------------- EXEC

int32_t do_exec(Rig& r, uint32_t q, uint64_t address, uint16_t batches, uint32_t num_syncs = 0) {
  u::XeExec e{};
  e.exec_queue_id = q;
  e.address = address;
  e.num_batch_buffer = batches;
  e.num_syncs = num_syncs;
  e.syncs = kSyncs;
  return r.file.exec(e, r.user);
}

void test_exec() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t q = r.render_queue(vm);
  const uint64_t qt = r.backend.queues.rbegin()->first;
  const uint32_t shared = r.bo(0x10000), priv = r.bo(0x10000, u::kDrmXeGemCpuCachingWb, 1, vm);
  CHECK(r.bind(vm, map_op(shared, 0x100000, 0x10000)) == 0);
  CHECK(r.bind(vm, map_op(priv, 0x200000, 0x10000)) == 0);
  const FenceRef bind_fence = r.backend.binds.back().fence;
  const uint32_t out = r.syncobj();
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, true), ufence(kFence, 77)});
  CHECK(do_exec(r, q, 0x100000, 1, 2) == 0);
  const auto& job = r.backend.execs.back();
  CHECK(job.queue == qt && job.batches.size() == 1 && job.batches[0] == 0x100000 && job.user_fence.present && job.user_fence.value == 77);
  // It waits for the VM's pending binds (both of them).
  CHECK(job.waits.size() == 2 && job.waits[1].get() == bind_fence.get());
  CHECK(r.syncobj_fence(out).get() == job.fence.get());
  CHECK(r.backend.repins == 1);
  // The bookkeeping fence went into the shared object (not the private one, which shares the VM's).
  SharedPointer<IntelMemXeObject> so, po;
  CHECK(r.file.lookup(shared, &so) == 0 && r.file.lookup(priv, &po) == 0);
  CHECK(so->fences.count() == 1 && so->fences[0].get() == job.fence.get() && po->fences.count() == 0);
  // Signalled binds are not waited for again.
  for (auto& b : r.backend.binds) (void)b.fence->signal();
  CHECK(do_exec(r, q, 0x100000, 1) == 0 && r.backend.execs.back().waits.empty());
  // Rules.
  u::XeExec e{};
  e.exec_queue_id = q;
  e.num_batch_buffer = 1;
  e.pad[2] = 1;
  CHECK(r.file.exec(e, r.user) == -err::kInval);
  e.pad[2] = 0;
  e.extensions = 1;
  CHECK(r.file.exec(e, r.user) == -err::kInval);
  e.extensions = 0;
  e.reserved[0] = 1;
  CHECK(r.file.exec(e, r.user) == -err::kInval);
  e.reserved[0] = 0;
  e.num_syncs = 1025;
  CHECK(r.file.exec(e, r.user) == -err::kInval);
  CHECK(do_exec(r, 99, 0x100000, 1) == -err::kNoEnt);
  CHECK(do_exec(r, r.bind_queue(vm), 0x100000, 1) == -err::kInval);
  CHECK(do_exec(r, q, 0x100000, 2) == -err::kInval);
  r.backend.status[qt].jobs_in_flight = 1000;
  CHECK(do_exec(r, q, 0x100000, 1) == -err::kAgain);
  r.backend.status[qt].jobs_in_flight = 999;
  CHECK(do_exec(r, q, 0x100000, 1) == 0);
  r.backend.status[qt].banned = true;
  CHECK(do_exec(r, q, 0x100000, 1) == -err::kCanceled);
  r.backend.status[qt] = {};
  r.put_syncs({ufence(kFence, 1), ufence(kFence + 8, 2)});
  CHECK(do_exec(r, q, 0x100000, 1, 2) == -err::kInval);
  r.backend.fail_next(r.backend.fail_repin, err::kFault);
  CHECK(do_exec(r, q, 0x100000, 1) == -err::kFault);
  r.backend.fail_next(r.backend.fail_submit, err::kNoMem);
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, true)});
  const FenceRef was = r.syncobj_fence(out);
  CHECK(do_exec(r, q, 0x100000, 1, 1) == -err::kNoMem && r.syncobj_fence(out).get() == was.get());
  // Syncs only: chained to the last fence; not with waits, not in long-running mode.
  const FenceRef last = r.backend.execs.back().fence;
  const size_t n = r.backend.execs.size();
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, true), ufence(kFence, 3)});
  CHECK(do_exec(r, q, 0, 0, 2) == 0 && r.backend.execs.size() == n && r.syncobj_fence(out).get() == last.get());
  CHECK(r.backend.after.size() == 1 && r.backend.after[0].fence.get() == last.get() && r.backend.after[0].value == 3);
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, false)});
  CHECK(do_exec(r, q, 0, 0, 1) == -err::kOpNotSupp);
  // A fresh queue with no job yet: a signalled fence.
  const uint32_t q2 = r.render_queue(vm);
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, out, true)});
  CHECK(do_exec(r, q2, 0, 0, 1) == 0 && r.syncobj_fence(out)->signaled());
  // A destroyed VM: the queue's work is ECANCELED.
  u::XeVmDestroy vd{};
  vd.vm_id = vm;
  CHECK(r.file.vm_destroy(vd) == 0);
  CHECK(do_exec(r, q, 0x100000, 1) == -err::kCanceled);
}

void test_exec_parallel_and_lr() {
  Rig r;
  const uint32_t vm = r.vm();
  uint32_t q = 0;
  CHECK(r.queue(vm, {{2, 0, 1, 0}, {2, 1, 1, 0}}, 2, 0, &q) == 0);
  const uint64_t addresses[2] = {0x100000, 0x200000};
  CHECK(r.user.poke(kArgs, addresses, sizeof(addresses)));
  CHECK(do_exec(r, q, kArgs, 2) == 0);
  CHECK(r.backend.execs.back().batches.size() == 2 && r.backend.execs.back().batches[1] == 0x200000);
  CHECK(do_exec(r, q, 0x900000, 2) == -err::kFault);
  CHECK(do_exec(r, q, kArgs, 1) == -err::kInval);
  // Long-running: user fences out only; no syncs-only calls.
  const uint32_t lr = r.vm(u::kDrmXeVmCreateFlagLrMode);
  const uint32_t ql = r.render_queue(lr);
  const uint32_t so = r.syncobj();
  r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, so, true)});
  CHECK(do_exec(r, ql, 0x100000, 1, 1) == -err::kOpNotSupp);
  r.put_syncs({ufence(kFence, 9)});
  CHECK(do_exec(r, ql, 0x100000, 1, 1) == 0 && r.backend.execs.back().long_running);
  CHECK(do_exec(r, ql, 0, 0, 1) == -err::kOpNotSupp);
}

// ---------------------------------------------------------------- MADVISE

void test_madvise() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t bo = r.bo(0x100000);
  CHECK(r.bind(vm, map_op(bo, 0x100000, 0x40000)) == 0);
  auto advise = [&](u::XeMadvise a) { return r.file.madvise(a, r.user); };
  u::XeMadvise a{};
  a.vm_id = vm;
  a.start = 0x110000;
  a.range = 0x10000;
  a.type = u::kDrmXeMemRangeAttrAtomic;
  a.atomic.val = u::kDrmXeAtomicDevice;
  CHECK(advise(a) == 0);
  auto v = r.vmas(vm);
  CHECK(v.size() == 3 && v[1].start == 0x110000 && v[1].end == 0x120000 && v[1].atomic == u::kDrmXeAtomicDevice && v[0].atomic == 0 &&
        v[2].offset == 0x20000);
  CHECK(r.backend.invalidations.size() == 1 && r.backend.invalidations[0].start == 0x110000 && r.backend.invalidations[0].end == 0x120000);
  // PAT: a coherent entry; non-coherent refused for this WB object on an integrated part.
  a.type = u::kDrmXeMemRangeAttrPat;
  a.pat_index.val = 1;
  a.pat_index.pad = 0;
  a.pat_index.reserved = 0;
  CHECK(advise(a) == 0 && r.vmas(vm)[1].pat_index == 1);
  a.pat_index.val = 0;
  CHECK(advise(a) == -err::kInval);
  a.pat_index.val = 17;
  CHECK(advise(a) == -err::kInval);
  // Preferred location.
  a = {};
  a.vm_id = vm;
  a.start = 0x100000;
  a.range = 0x40000;
  a.type = u::kDrmXeMemRangeAttrPreferredLoc;
  a.preferred_mem_loc.devmem_fd = static_cast<uint32_t>(-1);
  a.preferred_mem_loc.migration_policy = 1;
  CHECK(advise(a) == 0 && r.vmas(vm)[0].preferred_fd == -1 && r.vmas(vm)[2].migration_policy == 1);
  a.preferred_mem_loc.devmem_fd = static_cast<uint32_t>(-2);
  CHECK(advise(a) == -err::kInval);
  a.preferred_mem_loc.devmem_fd = 0;
  a.preferred_mem_loc.region_instance = 1;
  CHECK(advise(a) == -err::kInval);
  a.preferred_mem_loc.region_instance = 0;
  a.preferred_mem_loc.migration_policy = 2;
  CHECK(advise(a) == -err::kInval);
  a.preferred_mem_loc.migration_policy = 0;
  a.preferred_mem_loc.reserved = 1;
  CHECK(advise(a) == -err::kInval);
  // Atomic value, unknown type.
  a = {};
  a.vm_id = vm;
  a.start = 0x100000;
  a.range = 0x1000;
  a.type = u::kDrmXeMemRangeAttrAtomic;
  a.atomic.val = 4;
  CHECK(advise(a) == -err::kInval);
  a.atomic.val = 0;
  a.atomic.pad = 1;
  CHECK(advise(a) == -err::kInval);
  a.atomic.pad = 0;
  a.type = 4;
  CHECK(advise(a) == -err::kInval);
  // Range rules, VM rules.
  a.type = u::kDrmXeMemRangeAttrAtomic;
  a.range = 0;
  CHECK(advise(a) == -err::kInval);
  a.range = 0x1800;
  CHECK(advise(a) == -err::kInval);
  a.range = 0x1000;
  a.start = 0x100800;
  CHECK(advise(a) == -err::kInval);
  a.start = 0x100000;
  a.vm_id = 99;
  CHECK(advise(a) == -err::kInval);
  a.vm_id = vm;
  a.extensions = 1;
  CHECK(advise(a) == -err::kInval);
  a.extensions = 0;
  // Purgeable: retained written back; must point to zero.
  a = {};
  a.vm_id = vm;
  a.start = 0x100000;
  a.range = 0x40000;
  a.type = u::kDrmXeVmaAttrPurgeableState;
  a.purge_state_val.val = u::kDrmXeVmaPurgeableStateDontneed;
  a.purge_state_val.retained_ptr = kFence;
  CHECK(r.user.put<uint32_t>(kFence, 0));
  const size_t inval = r.backend.invalidations.size();
  CHECK(advise(a) == 0 && r.user.get<uint32_t>(kFence) == 1 && r.backend.invalidations.size() == inval);
  const uint64_t token = r.backend.objects.begin()->first;
  CHECK(r.backend.purgeable_state[token]);
  r.backend.purged.insert(token);
  CHECK(r.user.put<uint32_t>(kFence, 0));
  a.purge_state_val.val = u::kDrmXeVmaPurgeableStateWillneed;
  CHECK(advise(a) == 0 && r.user.get<uint32_t>(kFence) == 0 && !r.backend.purgeable_state[token]);
  CHECK(r.user.put<uint32_t>(kFence, 5));
  CHECK(advise(a) == -err::kInval);
  a.purge_state_val.retained_ptr = 0x900000;
  CHECK(advise(a) == -err::kFault);
  a.purge_state_val.retained_ptr = 0;
  CHECK(advise(a) == 0);
  a.purge_state_val.val = 2;
  CHECK(advise(a) == -err::kInval);
  // A destroyed VM.
  u::XeVmDestroy vd{};
  vd.vm_id = vm;
  CHECK(r.file.vm_destroy(vd) == 0);
  a.purge_state_val.val = 0;
  CHECK(advise(a) == -err::kInval);   // unknown now
}

// ---------------------------------------------------------------- faults, bit flips, threads

// ---------------------------------------------------------------- VM_QUERY_MEM_RANGE_ATTRS, VM_GET_PROPERTY

void test_vm_queries() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t bo = r.bo(0x100000);
  CHECK(r.bind(vm, map_op(bo, 0x100000, 0x40000)) == 0);
  CHECK(r.bind(vm, map_op(bo, 0x400000, 0x10000, 0, 1)) == 0);
  u::XeMadvise m{};
  m.vm_id = vm;
  m.start = 0x110000;
  m.range = 0x10000;
  m.type = u::kDrmXeMemRangeAttrAtomic;
  m.atomic.val = u::kDrmXeAtomicDevice;
  CHECK(r.file.madvise(m, r.user) == 0);   // three mappings at 0x100000, one at 0x400000
  auto query = [&](u::XeVmQueryMemRangeAttr* a) { return r.file.vm_query_mem_range_attrs(a, r.user); };
  // The size call.
  u::XeVmQueryMemRangeAttr q{};
  q.vm_id = vm;
  q.start = 0x108000;
  q.range = 0x400000;
  CHECK(query(&q) == 0 && q.num_mem_ranges == 4 && q.sizeof_mem_range_attr == sizeof(u::XeMemRangeAttr));
  q.num_mem_ranges = 0;
  q.sizeof_mem_range_attr = 0;
  q.start = 0x118000;   // overlaps the middle and last split of the first object mapping only
  q.range = 0x10000;
  CHECK(query(&q) == 0 && q.num_mem_ranges == 2);
  q.start = 0x200000;   // a hole
  q.range = 0x1000;
  q.num_mem_ranges = 0;
  q.sizeof_mem_range_attr = 0;
  CHECK(query(&q) == 0 && q.num_mem_ranges == 0);
  // The fill call: whole mappings with their attributes, in address order.
  q = {};
  q.vm_id = vm;
  q.start = 0;
  q.range = 0x1000000;
  q.num_mem_ranges = 8;
  q.sizeof_mem_range_attr = sizeof(u::XeMemRangeAttr);
  q.vector_of_mem_attr = kArgs;
  CHECK(query(&q) == 0 && q.num_mem_ranges == 4);
  u::XeMemRangeAttr got[4] = {};
  CHECK(r.user.peek(kArgs, got, sizeof(got)));
  CHECK(got[0].start == 0x100000 && got[0].end == 0x110000 && got[0].atomic.val == 0 && got[0].pat_index.val == 2);
  CHECK(got[1].start == 0x110000 && got[1].end == 0x120000 && got[1].atomic.val == u::kDrmXeAtomicDevice);
  CHECK(got[2].start == 0x120000 && got[2].end == 0x140000);
  CHECK(got[3].start == 0x400000 && got[3].end == 0x410000 && got[3].pat_index.val == 1 && got[3].extensions == 0 &&
        got[3].reserved[0] == 0 && got[3].preferred_mem_loc.devmem_fd == 0);
  // Too little room: ENOSPC, nothing written.
  u::XeMemRangeAttr marker{};
  marker.start = 0x5a5a;
  CHECK(r.user.poke(kArgs, &marker, sizeof(marker)));
  q.num_mem_ranges = 3;
  CHECK(query(&q) == -err::kNoSpc);
  u::XeMemRangeAttr first{};
  CHECK(r.user.peek(kArgs, &first, sizeof(first)) && first.start == 0x5a5a);
  // Argument rules.
  q.num_mem_ranges = 8;
  q.sizeof_mem_range_attr = 32;
  CHECK(query(&q) == -err::kInval);
  q.sizeof_mem_range_attr = sizeof(u::XeMemRangeAttr);
  q.vector_of_mem_attr = 0;
  CHECK(query(&q) == -err::kInval);
  q.vector_of_mem_attr = kArgs;
  q.num_mem_ranges = 0;
  CHECK(query(&q) == -err::kInval);   // a size call with an array
  q.num_mem_ranges = 8;
  q.extensions = 1;
  CHECK(query(&q) == -err::kInval);
  q.extensions = 0;
  q.reserved[1] = 1;
  CHECK(query(&q) == -err::kInval);
  q.reserved[1] = 0;
  q.start = ~uint64_t{0} - 0x1000;
  CHECK(query(&q) == -err::kInval);   // wraps
  q.start = 0;
  q.vm_id = 99;
  CHECK(query(&q) == -err::kInval);
  q.vm_id = vm;
  q.vector_of_mem_attr = 0x7000000;   // unmapped
  CHECK(query(&q) == -err::kFault);
  q.vector_of_mem_attr = kArgs;
  for (int64_t n = 0; n < 4; ++n) {
    r.user.fail_after(n);
    CHECK(query(&q) == -err::kFault);
  }
  r.user.fail_after(-1);
  CHECK(query(&q) == 0);

  // VM_GET_PROPERTY(FAULTS): the size, then the records the page-fault handler reported, sign-extended from bit 47.
  auto get = [&](u::XeVmGetProperty* a) { return r.file.vm_get_property(a, r.user); };
  const uint64_t token = r.backend.vms.rbegin()->first;
  u::XeVmGetProperty g{};
  g.vm_id = vm;
  g.property = u::kDrmXeVmGetPropertyFaults;
  CHECK(get(&g) == 0 && g.size == 0);
  XeVmFaultRecord f1;
  f1.address = 0x800000001000;   // bit 47 set: canonical form has the upper bits set
  f1.access_type = 1;
  f1.fault_type = 0;
  f1.fault_level = 2;
  f1.srcid = 7;
  XeVmFaultRecord f2;
  f2.address = 0x123000;
  f2.access_type = 2;
  f2.fault_type = 2;
  CHECK(r.backend.report_fault(token, f1) && r.backend.report_fault(token, f2));
  g.size = 0;
  CHECK(get(&g) == 0 && g.size == 2 * sizeof(u::XeVmFault));
  g.data = kArgs;
  CHECK(get(&g) == 0);
  u::XeVmFault out[2] = {};
  CHECK(r.user.peek(kArgs, out, sizeof(out)));
  CHECK(out[0].address == 0xffff800000001000ull && out[0].address_precision == 4096 && out[0].access_type == 1 &&
        out[0].fault_level == 2 && out[0].srcid == 7 && out[0].reserved[3] == 0);
  CHECK(out[1].address == 0x123000 && out[1].fault_type == 2 && out[1].access_type == 2);
  // Fewer than there are is allowed; more, or a size that is not a multiple of the record, is not.
  g.size = sizeof(u::XeVmFault);
  CHECK(get(&g) == 0);
  g.size = 3 * sizeof(u::XeVmFault);
  CHECK(get(&g) == -err::kInval);
  g.size = sizeof(u::XeVmFault) + 8;
  CHECK(get(&g) == -err::kInval);
  g.size = 2 * sizeof(u::XeVmFault);
  g.data = 0x7000000;
  CHECK(get(&g) == -err::kFault);
  g.data = kArgs;
  r.user.fail_after(1);
  CHECK(get(&g) == -err::kFault);
  r.user.fail_after(-1);
  g.property = 1;
  CHECK(get(&g) == -err::kInval);
  g.property = u::kDrmXeVmGetPropertyFaults;
  g.pad = 1;
  CHECK(get(&g) == -err::kInval);
  g.pad = 0;
  g.reserved[2] = 1;
  CHECK(get(&g) == -err::kInval);
  g.reserved[2] = 0;
  g.extensions = 8;
  CHECK(get(&g) == -err::kInval);
  g.extensions = 0;
  g.vm_id = 99;
  CHECK(get(&g) == -err::kNoEnt);
  g.vm_id = vm;
  // The log keeps the first 50.
  int kept = 2;
  for (int i = 0; i < 60; ++i) kept += r.backend.report_fault(token, f2) ? 1 : 0;
  CHECK(kept == static_cast<int>(IntelMemXeFaultLog::kMaxFaults));
  g.size = 0;
  CHECK(get(&g) == 0 && g.size == IntelMemXeFaultLog::kMaxFaults * sizeof(u::XeVmFault));
  // Bit flips of both argument structures: an error or a result that stays inside what was asked for.
  uint32_t seed = 7;
  for (int i = 0; i < 4000; ++i) {
    u::XeVmQueryMemRangeAttr fq{};
    fq.vm_id = vm;
    fq.range = 0x1000000;
    fq.num_mem_ranges = 8;
    fq.sizeof_mem_range_attr = sizeof(u::XeMemRangeAttr);
    fq.vector_of_mem_attr = kArgs;
    u::XeVmGetProperty fg{};
    fg.vm_id = vm;
    fg.property = u::kDrmXeVmGetPropertyFaults;
    fg.size = 2 * sizeof(u::XeVmFault);
    fg.data = kArgs;
    seed = seed * 1664525u + 1013904223u;
    const uint32_t bit = (seed >> 8) % (sizeof(fq) * 8);
    reinterpret_cast<uint8_t*>(&fq)[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t asked = fq.num_mem_ranges;
    const int32_t rq = query(&fq);
    CHECK(rq <= 0);
    if (rq == 0 && asked != 0) CHECK(fq.num_mem_ranges <= asked);
    const uint32_t gbit = (seed >> 3) % (sizeof(fg) * 8);
    reinterpret_cast<uint8_t*>(&fg)[gbit / 8] ^= static_cast<uint8_t>(1u << (gbit % 8));
    CHECK(get(&fg) <= 0);
  }
  // Destroying the VM closes its log: the handler's later reports are dropped.
  u::XeVmDestroy d{};
  d.vm_id = vm;
  CHECK(r.file.vm_destroy(d) == 0);
  CHECK(!r.backend.report_fault(token, f1));
  g.size = 0;
  CHECK(get(&g) == -err::kNoEnt);

  // A fault log that fills from another thread while the file reads it.
  Rig t;
  const uint32_t tvm = t.vm();
  const uint64_t ttoken = t.backend.vms.rbegin()->first;
  std::thread reporter([&] {
    XeVmFaultRecord rec;
    for (int i = 0; i < 200; ++i) {
      rec.address = uint64_t(i) << 12;
      (void)t.backend.report_fault(ttoken, rec);
    }
  });
  uint32_t last = 0;
  for (int i = 0; i < 200; ++i) {
    u::XeVmGetProperty a{};
    a.vm_id = tvm;
    a.property = u::kDrmXeVmGetPropertyFaults;
    CHECK(t.file.vm_get_property(&a, t.user) == 0 && a.size >= last && a.size % sizeof(u::XeVmFault) == 0);
    last = a.size;
    if (a.size != 0) {
      a.data = kArgs;
      CHECK(t.file.vm_get_property(&a, t.user) == 0);
    }
  }
  reporter.join();
}

void test_faults() {
  // VM_BIND with an array and four syncs, EXEC with syncs: a fault at every access is EFAULT and changes nothing.
  for (int64_t n = 0;; ++n) {
    Rig r;
    const uint32_t vm = r.vm();
    const uint32_t bo = r.bo(0x100000);
    const uint32_t so = r.syncobj();
    u::XeVmBindOp ops[3] = {map_op(bo, 0x100000, 0x10000), map_op(bo, 0x200000, 0x10000), unmap_op(0x100000, 0x8000)};
    CHECK(r.user.poke(kArgs, ops, sizeof(ops)));
    r.put_syncs({sync_of(u::kDrmXeSyncTypeSyncobj, so, true), ufence(kFence, 1)});
    u::XeVmBind a{};
    a.vm_id = vm;
    a.num_binds = 3;
    a.vector_of_binds = kArgs;
    a.num_syncs = 2;
    a.syncs = kSyncs;
    r.user.fail_after(n);
    const int32_t res = r.file.vm_bind(a, r.user);
    if (res == 0) {
      CHECK(n == 5 && r.vmas(vm).size() == 2);
      break;
    }
    CHECK(res == -err::kFault && r.vmas(vm).empty() && r.backend.binds.empty());
    if (n > 20) {
      CHECK(false);
      break;
    }
  }
}

void test_bit_flips() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t bo = r.bo(0x100000);
  uint32_t seed = 99;
  int accepted = 0;
  for (int i = 0; i < 6000; ++i) {
    u::XeVmBindOp op = map_op(bo, 0x100000 + (uint64_t(i % 64) << 16), 0x10000);
    seed = seed * 1664525u + 1013904223u;
    const uint32_t bit = (seed >> 8) % (sizeof(op) * 8);
    reinterpret_cast<uint8_t*>(&op)[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const int32_t res = r.bind(vm, op);
    CHECK(res <= 0);
    accepted += res == 0;
  }
  CHECK(accepted > 0);
  // The mapping list stays sorted and without overlaps whatever was accepted.
  const auto v = r.vmas(vm);
  for (size_t i = 0; i < v.size(); ++i) {
    CHECK(v[i].start < v[i].end);
    if (i) CHECK(v[i - 1].end <= v[i].start);
  }
}

void test_threads() {
  Rig r;
  const uint32_t vm = r.vm();
  const uint32_t q = r.render_queue(vm);
  std::vector<std::thread> threads;
  for (int t = 0; t < 6; ++t) {
    threads.emplace_back([&r, vm, q, t] {
      for (int i = 0; i < 200; ++i) {
        u::XeGemCreate c{};
        c.size = 0x10000;
        c.placement = 1;
        c.cpu_caching = u::kDrmXeGemCpuCachingWb;
        CHECK(r.file.gem_create(&c, r.user) == 0);
        u::XeVmBind b{};
        b.vm_id = vm;
        b.num_binds = 1;
        b.bind = map_op(c.handle, (uint64_t(t) << 32) + (uint64_t(i) << 16), 0x10000);
        CHECK(r.file.vm_bind(b, r.user) == 0);
        u::XeExec e{};
        e.exec_queue_id = q;
        e.address = b.bind.addr;
        e.num_batch_buffer = 1;
        CHECK(r.file.exec(e, r.user) == 0);
        u::XeGemMmapOffset m{};
        m.handle = c.handle;
        CHECK(r.file.gem_mmap_offset(&m) == 0);
        if (i % 2) CHECK(r.file.close(c.handle) == 0);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(r.vmas(vm).size() == 6 * 200);
  // Mappings hold the closed objects: none was destroyed.
  CHECK(r.backend.destroyed_objects.empty());
}

}  // namespace

int main() {
  test_pat();
  test_gem_create();
  test_gem_pxp_extension();
  test_extension_chains();
  test_mmap_offset();
  test_vm_create();
  test_exec_queue_create();
  test_exec_queue_properties();
  test_wait_user_fence();
  test_bind_op_rules();
  test_bind_battlemage();
  test_bind_mappings();
  test_bind_syncs();
  test_exec();
  test_exec_parallel_and_lr();
  test_madvise();
  test_vm_queries();
  test_faults();
  test_bit_flips();
  test_threads();
  if (g_failed) {
    printf("IntelMemXeTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelMemXeTest: all passed\n");
  return 0;
}

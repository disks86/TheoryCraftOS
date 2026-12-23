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

// Host test of command submission (AmdgpuCore.md 17.1 CS, WAIT_CS, WAIT_FENCES, FENCE_TO_HANDLE; 10.4; 9.8): real schedulers, GEM
// file, BO lists, contexts and VMID managers behind a ring model. A submission end to end (sequence numbers, the frame's pieces, the
// VMID and its flush, reservations); every argument rule of passes 1 and 2 in the reference's order (chunk copies, sizes, entities,
// gangs, IB counts and sizes, the user fence, CE and preemption, BO lists, the VM generation); IBs outside the VM's mappings;
// dependencies (finished and scheduled), sync objects in and out, the GFX shadow, the preamble; gang submission; implicit
// synchronization by owner and EXPLICIT_SYNC; the 32-fence window; an entity whose last job failed; freed contexts; the reserved
// VMID with gangs; WAIT_CS, WAIT_FENCES (all and any) and FENCE_TO_HANDLE; out of memory at every allocation; bit flips of a valid
// submission; and four threads submitting while a fifth completes.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdCoreCs.hpp"

using namespace hardware::amd_core;
using namespace fakeamdcs;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVram = 16ull << 20;
constexpr uint32_t kRw = d::kAmdgpuVmPageReadable | d::kAmdgpuVmPageWriteable | d::kAmdgpuVmPageExecutable;
constexpr uint64_t kIbVa = 0x100000;

template <size_t N>
struct Args {
  uint8_t b[N] = {};
  ByteView v() { return ByteView(b, N); }
  void put(const uapi::UapiField& f, uint64_t x, uint32_t index = 0) { (void)uapi_put(v(), f, x, index); }
  uint64_t get(const uapi::UapiField& f) const { return uapi_get(ConstByteView(b, N), f).value_or(~0ull); }
};

// A chunk being built: its id and its bytes.
struct Chunk {
  uint32_t id = 0;
  std::vector<uint8_t> data;
  uint32_t length_dw_override = ~0u;
  uint64_t data_address_override = 0;
};

Chunk ib_chunk(uint32_t ip, uint32_t ring, uint64_t va, uint32_t bytes, uint32_t flags = 0, uint32_t instance = 0) {
  Chunk c;
  c.id = d::kAmdgpuChunkIdIb;
  c.data.resize(d::drm_amdgpu_cs_chunk_ib::kSize);
  ByteView v(c.data.data(), c.data.size());
  namespace ib = d::drm_amdgpu_cs_chunk_ib;
  (void)uapi_put(v, ib::flags, flags);
  (void)uapi_put(v, ib::va_start, va);
  (void)uapi_put(v, ib::ib_bytes, bytes);
  (void)uapi_put(v, ib::ip_type, ip);
  (void)uapi_put(v, ib::ip_instance, instance);
  (void)uapi_put(v, ib::ring, ring);
  return c;
}

Chunk fence_chunk(uint32_t handle, uint32_t offset) {
  Chunk c;
  c.id = d::kAmdgpuChunkIdFence;
  c.data.resize(8);
  ByteView v(c.data.data(), 8);
  (void)uapi_put(v, d::drm_amdgpu_cs_chunk_fence::handle, handle);
  (void)uapi_put(v, d::drm_amdgpu_cs_chunk_fence::offset, offset);
  return c;
}

struct Dep {
  uint32_t ip = 0, instance = 0, ring = 0, ctx = 0;
  uint64_t handle = 0;
};
Chunk dep_chunk(const std::vector<Dep>& deps, bool scheduled = false) {
  Chunk c;
  c.id = scheduled ? d::kAmdgpuChunkIdScheduledDependencies : d::kAmdgpuChunkIdDependencies;
  namespace dp = d::drm_amdgpu_cs_chunk_dep;
  c.data.resize(deps.size() * dp::kSize);
  for (size_t i = 0; i < deps.size(); ++i) {
    ByteView v(c.data.data() + i * dp::kSize, dp::kSize);
    (void)uapi_put(v, dp::ip_type, deps[i].ip);
    (void)uapi_put(v, dp::ip_instance, deps[i].instance);
    (void)uapi_put(v, dp::ring, deps[i].ring);
    (void)uapi_put(v, dp::ctx_id, deps[i].ctx);
    (void)uapi_put(v, dp::handle, deps[i].handle);
  }
  return c;
}

Chunk sem_chunk(uint32_t id, const std::vector<uint32_t>& handles) {
  Chunk c;
  c.id = id;
  c.data.resize(handles.size() * 4);
  for (size_t i = 0; i < handles.size(); ++i) (void)uapi_put(ByteView(c.data.data() + i * 4, 4), d::drm_amdgpu_cs_chunk_sem::handle, handles[i]);
  return c;
}

Chunk syncobj_chunk(uint32_t id, const std::vector<std::pair<uint32_t, uint64_t>>& points) {
  Chunk c;
  c.id = id;
  namespace so = d::drm_amdgpu_cs_chunk_syncobj;
  c.data.resize(points.size() * so::kSize);
  for (size_t i = 0; i < points.size(); ++i) {
    ByteView v(c.data.data() + i * so::kSize, so::kSize);
    (void)uapi_put(v, so::handle, points[i].first);
    (void)uapi_put(v, so::point, points[i].second);
  }
  return c;
}

Chunk shadow_chunk(uint64_t shadow, uint64_t csa, uint64_t gds, uint64_t flags) {
  Chunk c;
  c.id = d::kAmdgpuChunkIdCpGfxShadow;
  namespace sh = d::drm_amdgpu_cs_chunk_cp_gfx_shadow;
  c.data.resize(sh::kSize);
  ByteView v(c.data.data(), sh::kSize);
  (void)uapi_put(v, sh::shadow_va, shadow);
  (void)uapi_put(v, sh::csa_va, csa);
  (void)uapi_put(v, sh::gds_va, gds);
  (void)uapi_put(v, sh::flags, flags);
  return c;
}

struct Env {
  drivertest::DmaArena arena{160ull << 20};
  RealTime time;
  fakeamdgem::DevicePlatform devp{kVram};
  AmdGemDeviceConfig cfg;
  AddressingProfile profile;
  PageTableGeometry geometry;
  std::unique_ptr<AmdCorePageFormat> format;
  std::unique_ptr<AmdCoreVm> vm;
  fakeamdgem::FilePlatform fp{arena};
  std::unique_ptr<AmdCoreGemDevice> gemdev;
  std::unique_ptr<AmdCoreGemFile> gem;
  std::unique_ptr<Device> device;
  std::unique_ptr<Platform> platform;
  CtxDevice ctxdev;
  std::unique_ptr<AmdCoreStablePstate> pstate;
  std::unique_ptr<File> file;
  uint32_t gfx = 0, compute0 = 0, compute1 = 0, dma = 0, vcn = 0;
  uint64_t user_next = fakeamdgem::FilePlatform::kUserBase;
  uint32_t ib_handle = 0;

  Env() {
    const IpVersion version{11, 0, 0, 0, 0};
    CHECK(addressing_profile(GmcGeneration::kGc11, version, &profile));
    CHECK(page_table_geometry(GmcGeneration::kGc11, version, 0, &geometry));
    cfg.generation = GmcGeneration::kGc11;
    cfg.gc = version;
    cfg.family = d::kAmdgpuFamilyGc1100;
    cfg.profile = profile;
    cfg.max_pfn = geometry.max_pfn;
    cfg.vram_bytes = kVram;
    cfg.visible_vram_bytes = 8ull << 20;
    cfg.vram_base_offset = 0x0000008000000000ull;
    cfg.fb_bar_bus = 0xE0000000ull;
    cfg.gtt_bytes = 64ull << 20;
    cfg.gds_bytes = 4096;
    cfg.gws_count = 64;
    cfg.oa_count = 16;
    format = std::make_unique<AmdCorePageFormat>(GmcGeneration::kGc11, profile, geometry, false, false);
    vm = std::make_unique<AmdCoreVm>(arena, *format);
    CHECK(vm->initialize() == VmError::kNone);
    gemdev = std::make_unique<AmdCoreGemDevice>(arena, devp, time, cfg);
    CHECK(gemdev->initialize());
    gem = std::make_unique<AmdCoreGemFile>(*gemdev, fp, *vm);
    device = std::make_unique<Device>(arena);
    gfx = device->add_ring(d::kAmdgpuHwIpGfx, 0);
    compute0 = device->add_ring(d::kAmdgpuHwIpCompute, 0);
    compute1 = device->add_ring(d::kAmdgpuHwIpCompute, 1);   // the high-priority pipe
    dma = device->add_ring(d::kAmdgpuHwIpDma, 0);
    vcn = device->add_ring(d::kAmdgpuHwIpVcnDec, 0, true);
    platform = std::make_unique<Platform>(fp);
    pstate = std::make_unique<AmdCoreStablePstate>(ctxdev);
    file = std::make_unique<File>(arena, *device, *platform, *pstate, *gem);
    // The IB buffer: 64 KiB of GTT mapped at kIbVa.
    CHECK(create(64 * 1024, d::kAmdgpuGemDomainGtt, 0, &ib_handle) == 0);
    CHECK(map(ib_handle, kIbVa, 64 * 1024) == 0);
  }
  ~Env() {
    device->complete_all();
    file.reset();
    for (auto& s : device->schedulers) s->kill(-19);
    gem.reset();
    device.reset();
    gemdev.reset();
  }

  int create(uint64_t size, uint64_t domains, uint64_t flags, uint32_t* handle) {
    namespace f = d::drm_amdgpu_gem_create;
    Args<f::kSize> a;
    a.put(f::in_bo_size, size);
    a.put(f::in_domains, domains);
    a.put(f::in_domain_flags, flags);
    const int r = gem->gem_create(a.v());
    if (r == 0) *handle = static_cast<uint32_t>(a.get(f::out_handle));
    return r;
  }
  int map(uint32_t handle, uint64_t va, uint64_t size, uint32_t flags = kRw) {
    namespace f = d::drm_amdgpu_gem_va;
    Args<f::kSize> a;
    a.put(f::handle, handle);
    a.put(f::operation, d::kAmdgpuVaOpMap);
    a.put(f::flags, flags);
    a.put(f::va_address, va);
    a.put(f::map_size, size);
    return gem->gem_va(a.v());
  }
  uint32_t ctx(int32_t priority = 0) {
    namespace f = d::drm_amdgpu_ctx;
    Args<f::kSize> a;
    a.put(f::in_op, d::kAmdgpuCtxOpAllocCtx);
    a.put(f::in_priority, static_cast<uint64_t>(static_cast<int64_t>(priority)));
    CHECK(file->ctx.ioctl_ctx(a.v(), true) == 0);
    return static_cast<uint32_t>(a.get(f::out_alloc_ctx_id));
  }
  int free_ctx(uint32_t id) {
    namespace f = d::drm_amdgpu_ctx;
    Args<f::kSize> a;
    a.put(f::in_op, d::kAmdgpuCtxOpFreeCtx);
    a.put(f::in_ctx_id, id);
    return file->ctx.ioctl_ctx(a.v(), true);
  }
  // Copies bytes into the process's memory; returns their address.
  uint64_t put_user(const void* data, size_t bytes) {
    const uint64_t at = (user_next + 7) & ~uint64_t{7};
    CHECK(fp.copy_to_user(at, ConstByteView(static_cast<const uint8_t*>(data), bytes)));
    user_next = at + bytes;
    return at;
  }
  void reset_user() { user_next = fakeamdgem::FilePlatform::kUserBase; }
  // Lays the chunks out in user memory: the pointer array's address.
  uint64_t layout(const std::vector<Chunk>& chunks) {
    reset_user();
    std::vector<uint64_t> pointers;
    for (const Chunk& c : chunks) {
      uint64_t data = c.data.empty() ? 0x10 : put_user(c.data.data(), c.data.size());
      if (c.data_address_override != 0) data = c.data_address_override;
      uint8_t header[16] = {};
      (void)uapi_put(ByteView(header, 16), d::drm_amdgpu_cs_chunk::chunk_id, c.id);
      (void)uapi_put(ByteView(header, 16), d::drm_amdgpu_cs_chunk::length_dw,
                     c.length_dw_override != ~0u ? c.length_dw_override : static_cast<uint32_t>(c.data.size() / 4));
      (void)uapi_put(ByteView(header, 16), d::drm_amdgpu_cs_chunk::chunk_data, data);
      pointers.push_back(put_user(header, 16));
    }
    return put_user(pointers.data(), pointers.size() * 8);
  }
  int cs(uint32_t ctx_id, const std::vector<Chunk>& chunks, uint64_t* seq = nullptr, uint32_t bo_list = 0, uint32_t flags = 0,
         uint64_t chunks_override = 0, uint32_t count_override = ~0u) {
    namespace f = d::drm_amdgpu_cs;
    Args<f::kSize> a;
    const uint64_t at = layout(chunks);
    a.put(f::in_ctx_id, ctx_id);
    a.put(f::in_bo_list_handle, bo_list);
    a.put(f::in_num_chunks, count_override != ~0u ? count_override : static_cast<uint32_t>(chunks.size()));
    a.put(f::in_flags, flags);
    a.put(f::in_chunks, chunks_override != 0 ? chunks_override : at);
    const int r = file->cs.cs(a.v());
    if (r == 0) {
      if (seq != nullptr) *seq = a.get(f::out_handle);
      for (uint32_t i = 8; i < f::kSize; ++i) CHECK(a.b[i] == 0);
    }
    return r;
  }
  int wait_cs(uint32_t ctx_id, uint32_t ip, uint32_t ring, uint64_t handle, uint64_t timeout, uint64_t* status, uint32_t instance = 0) {
    namespace f = d::drm_amdgpu_wait_cs;
    Args<f::kSize> a;
    a.put(f::in_handle, handle);
    a.put(f::in_timeout, timeout);
    a.put(f::in_ip_type, ip);
    a.put(f::in_ip_instance, instance);
    a.put(f::in_ring, ring);
    a.put(f::in_ctx_id, ctx_id);
    const int r = file->cs.wait_cs(a.v());
    if (r == 0 && status != nullptr) *status = a.get(f::out_status);
    return r;
  }
  uint64_t now_ns() const { return time.now_us() * 1000; }
  Ring& ring(uint32_t index) { return *device->rings_[index]; }
  AmdCoreScheduler& sched(uint32_t index) { return *device->schedulers[index]; }
};

Chunk ib(uint32_t ip = d::kAmdgpuHwIpGfx, uint32_t ring = 0, uint32_t flags = 0) { return ib_chunk(ip, ring, kIbVa, 256, flags); }

// --- the main path ---------------------------------------------------------------------------------------------------------------

void test_submit_end_to_end() {
  Env env;
  const uint32_t c = env.ctx();
  uint64_t seq = 0;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagTcWbNotInvalidate | d::kAmdgpuIbFlagEmitMemSync)}, &seq) == 0);
  CHECK(seq == 1);
  CHECK(env.file->cs.entity_count() == 1);
  CHECK(env.file->cs.next_sequence(c, d::kAmdgpuHwIpGfx, 0) == 2);
  CHECK(env.device->resumes == 1 && env.device->puts == 1);
  std::vector<Emitted> e = env.ring(env.gfx).take();
  CHECK(e.size() == 1);
  if (e.size() == 1) {
    CHECK(e[0].vmid == 7 && e[0].vm_flush && e[0].pasid_mapping && e[0].pipeline_sync);
    CHECK(e[0].ibs.size() == 1 && e[0].ibs[0].address == kIbVa && e[0].ibs[0].size_words == 64 && e[0].ibs[0].options.vmid == 7);
    CHECK(!e[0].ibs[0].options.compute && e[0].writeback_only && e[0].memory_sync && !e[0].user_fence);
  }
  uint64_t status = 9;
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 1, 0, &status) == 0 && status == 1);   // still running, time-out 0
  env.device->complete_all();
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 1, 0, &status) == 0 && status == 0);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, ~0ull, 0, &status) == 0 && status == 0);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 2, 0, &status) == uapi_err::kEinval);   // not handed out yet
  CHECK(env.device->jobs.count() == 0);
  // The second job of the same VM reuses VMID 7 without a flush.
  CHECK(env.cs(c, {ib()}, &seq) == 0 && seq == 2);
  e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && e[0].vmid == 7 && !e[0].vm_flush && !e[0].pasid_mapping && !e[0].pipeline_sync);
  // Compute: the MEC layout; a HIGH context goes to the high-priority pipe.
  const uint32_t high = env.ctx(512);
  CHECK(env.cs(high, {ib(d::kAmdgpuHwIpCompute, 0, d::kAmdgpuIbFlagResetGdsMaxWaveId | d::kAmdgpuIbFlagPreempt)}, &seq) == 0 && seq == 1);
  e = env.ring(env.compute1).take();
  CHECK(e.size() == 1 && e[0].ibs.size() == 1 && e[0].ibs[0].options.compute && !e[0].ibs[0].options.preemptible && e[0].reset_gds);
  CHECK(env.ring(env.compute0).take().empty());
  // Secure IBs are reported per IB.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagsSecure), ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt)}, &seq) == 0);
  e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && e[0].secure.size() == 2 && e[0].secure[0] && !e[0].secure[1] && e[0].ibs[1].options.preemptible);
  env.device->complete_all();
  CHECK(env.device->jobs.count() == 0);
}

void test_pass1_rules() {
  Env env;
  const uint32_t c = env.ctx();
  CHECK(env.cs(c, {}, nullptr) == uapi_err::kEinval);                                        // no chunks
  CHECK(env.cs(99, {ib()}) == uapi_err::kEinval);                                           // unknown context
  CHECK(env.cs(c, {ib()}, nullptr, 0, 1) == uapi_err::kEinval);                              // flags
  CHECK(env.cs(c, {ib()}, nullptr, 0, 0, 0x8) == uapi_err::kEfault);                         // the pointer array
  CHECK(env.cs(99, {ib()}, nullptr, 0, 0, 0x8) == uapi_err::kEinval);                        // the context comes first
  {
    Chunk bad = ib();
    bad.data_address_override = 0x8;
    CHECK(env.cs(c, {bad}) == uapi_err::kEfault);                                           // chunk data
    Chunk huge = ib();
    huge.length_dw_override = 0x20000000;
    CHECK(env.cs(c, {huge}) == uapi_err::kEinval);                                          // above INT_MAX / 4 dwords
    // The checks of the chunks before a failed copy come first.
    Chunk unknown;
    unknown.id = 0x55;
    unknown.data.resize(4);
    CHECK(env.cs(c, {unknown, bad}) == uapi_err::kEinval);
    CHECK(env.cs(c, {ib(), bad}) == uapi_err::kEfault);
  }
  // Chunk headers that cannot be read.
  {
    env.reset_user();
    const uint64_t pointers[1] = {0x8};
    const uint64_t at = env.put_user(pointers, 8);
    CHECK(env.cs(c, {ib()}, nullptr, 0, 0, at, 1) == uapi_err::kEfault);
  }
  Chunk unknown;
  unknown.id = 0xB;
  CHECK(env.cs(c, {ib(), unknown}) == uapi_err::kEinval);
  {
    Chunk short_ib = ib();
    short_ib.data.resize(28);
    CHECK(env.cs(c, {short_ib}) == uapi_err::kEinval);
  }
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpNum, 0, kIbVa, 256)}) == uapi_err::kEinval);       // IP type
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, kIbVa, 256, 0, 1)}) == uapi_err::kEinval); // instance
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 1)}) == uapi_err::kEinval);                         // GFX has one slot
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpDma, 2)}) == uapi_err::kEinval);                         // DMA two
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpUvd, 0)}) == uapi_err::kEinval);                         // no UVD rings
  CHECK(env.cs(c, {Chunk{d::kAmdgpuChunkIdSyncobjIn, {}, ~0u, 0}}) == uapi_err::kEinval);   // no IB
  // A gang of five entities.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute, 0), ib(d::kAmdgpuHwIpCompute, 1), ib(d::kAmdgpuHwIpCompute, 2),
                   ib(d::kAmdgpuHwIpCompute, 3), ib(d::kAmdgpuHwIpGfx, 0)}) == uapi_err::kEinval);
  // IB counts: 125 compute IBs pass, 126 do not.
  {
    std::vector<Chunk> many(125, ib(d::kAmdgpuHwIpCompute, 0));
    CHECK(env.cs(c, many) == 0);
    many.push_back(ib(d::kAmdgpuHwIpCompute, 0));
    CHECK(env.cs(c, many) == uapi_err::kEinval);
    env.device->complete_all();
  }
  // SR-IOV allows no gangs.
  env.device->vf = true;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx), ib(d::kAmdgpuHwIpCompute)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx)}) == 0);
  env.device->vf = false;
  // The VM's generation changed since the context was made: ECANCELED; a new context works.
  env.platform->generation += 1;
  CHECK(env.cs(c, {ib()}) == -125);
  CHECK(env.cs(env.ctx(), {ib()}) == 0);
  // Device states before anything.
  env.device->fatal = true;
  CHECK(env.cs(99, {}) == -133);
  env.device->fatal = false;
  env.device->working = false;
  CHECK(env.cs(99, {}) == -16);
  env.device->working = true;
  env.device->resume_error = -13;
  CHECK(env.cs(c, {ib()}) == -13);
  env.device->resume_error = 0;
  CHECK(env.device->resumes == env.device->puts);
  env.device->complete_all();
  CHECK(env.device->jobs.count() == 0);
}

void test_user_fence() {
  Env env;
  const uint32_t c = env.ctx();
  uint32_t page = 0, big = 0, vram = 0, user = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &page) == 0);
  CHECK(env.create(8192, d::kAmdgpuGemDomainGtt, 0, &big) == 0);
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, 0, &vram) == 0);
  {
    namespace f = d::drm_amdgpu_gem_userptr;
    env.fp.back(0x40000000, 4096);
    Args<f::kSize> a;
    a.put(f::addr, 0x40000000);
    a.put(f::size_, 4096);
    a.put(f::flags, d::kAmdgpuGemUserptrReadonly);
    CHECK(env.gem->gem_userptr(a.v()) == 0);
    user = static_cast<uint32_t>(a.get(f::handle));
  }
  CHECK(env.cs(c, {ib(), fence_chunk(77, 0)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(), fence_chunk(big, 0)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(), fence_chunk(page, 4089)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(), fence_chunk(user, 0)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(), fence_chunk(vram, 0)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(), fence_chunk(page, 0), fence_chunk(page, 8)}) == uapi_err::kEinval);
  {
    Chunk short_fence = fence_chunk(page, 0);
    short_fence.data.resize(4);
    CHECK(env.cs(c, {ib(), short_fence}) == uapi_err::kEinval);
  }
  // VCN rings take no user fence (pass 2).
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpVcnDec, 0), fence_chunk(page, 0)}) == uapi_err::kEinval);
  uint64_t seq = 0;
  CHECK(env.cs(c, {ib(), fence_chunk(page, 4088)}, &seq) == 0 && seq == 1);
  std::vector<Emitted> e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && e[0].user_fence && e[0].user_fence_address == 0x7F00000000ull + 4088 && e[0].user_fence_value == 1);
  // The GART binding can fail.
  env.platform->gart_error = -12;
  CHECK(env.cs(c, {ib(), fence_chunk(page, 0)}) == -12);
  env.platform->gart_error = 0;
  env.device->complete_all();
}

void test_pass2_rules() {
  Env env;
  const uint32_t c = env.ctx();
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagCe)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt), ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt)}) ==
        uapi_err::kEinval);
  env.device->ce = true;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt), ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt | d::kAmdgpuIbFlagCe)}) == 0);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt | d::kAmdgpuIbFlagCe),
                   ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreempt | d::kAmdgpuIbFlagCe)}) == uapi_err::kEinval);
  env.device->ce = false;
  // Compute IBs may all be preemptible.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute, 0, d::kAmdgpuIbFlagPreempt), ib(d::kAmdgpuHwIpCompute, 0, d::kAmdgpuIbFlagPreempt)}) == 0);
  // IB sizes: 0xFFFFF dwords on GFX (checked against the packet size before the mapping); the multimedia limit on VCN.
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, kIbVa, (0xFFFFF + 1) * 4)}) == uapi_err::kEinval);
  CHECK(cs_ib_max_dwords(d::kAmdgpuHwIpVcnDec) == 0x7FFFF0 && cs_ib_max_dwords(d::kAmdgpuHwIpVpe) == 0xFFFFF);
  CHECK(cs_max_ibs(d::kAmdgpuHwIpGfx) == 192 && cs_max_ibs(d::kAmdgpuHwIpVcnJpeg) == 16 && cs_max_ibs(d::kAmdgpuHwIpDma) == 49);
  CHECK(cs_entities_per_ip(d::kAmdgpuHwIpCompute) == 4 && cs_entities_per_ip(d::kAmdgpuHwIpNum) == 0);
  CHECK(cs_hw_priority(d::kAmdgpuHwIpVcnEnc, 1023) == 2 && cs_hw_priority(d::kAmdgpuHwIpVcnEnc, 512) == 1 &&
        cs_hw_priority(d::kAmdgpuHwIpGfx, 1023) == 1 && cs_hw_priority(d::kAmdgpuHwIpDma, 1023) == 0);
  // A ring closed to user submissions.
  const uint32_t closed = env.device->add_ring(d::kAmdgpuHwIpVpe, 0, false, true);
  (void)closed;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpVpe, 0)}) == uapi_err::kEinval);
  // The GFX shadow: unknown flags refused; the addresses reach the frame.
  CHECK(env.cs(c, {ib(), shadow_chunk(1, 2, 3, 2)}) == uapi_err::kEinval);
  {
    Chunk s = shadow_chunk(1, 2, 3, 1);
    s.data.resize(24);
    CHECK(env.cs(c, {ib(), s}) == uapi_err::kEinval);
  }
  (void)env.ring(env.gfx).take();
  CHECK(env.cs(c, {ib(), shadow_chunk(0x1000, 0x2000, 0x3000, 1)}) == 0);
  std::vector<Emitted> e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && e[0].shadow && e[0].init_shadow && e[0].shadow_va == 0x1000 && e[0].csa_va == 0x2000 && e[0].gds_va == 0x3000);
  // The preamble: the first one in the context is marked as such.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreamble), ib()}) == 0);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx, 0, d::kAmdgpuIbFlagPreamble), ib()}) == 0);
  env.device->complete_all();
  e = env.ring(env.gfx).take();
  CHECK(e.size() == 2 && e[0].preamble == (cs::kPreamblePresent | cs::kPreamblePresentFirst) && e[1].preamble == cs::kPreamblePresent);
}

void test_ib_mappings() {
  Env env;
  const uint32_t c = env.ctx();
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, 0x900000, 256)}) == uapi_err::kEinval);                 // nothing mapped
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, kIbVa + 64 * 1024 - 256, 256)}) == 0);                  // the last bytes
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, kIbVa + 64 * 1024 - 256, 260)}) == uapi_err::kEinval);  // past the end
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, 0x0000800000000000ull, 256)}) == uapi_err::kEinval);    // in the hole
  // A PRT range has no buffer.
  {
    namespace f = d::drm_amdgpu_gem_va;
    Args<f::kSize> a;
    a.put(f::operation, d::kAmdgpuVaOpMap);
    a.put(f::flags, d::kAmdgpuVmPagePrt);
    a.put(f::va_address, 0x2000000);
    a.put(f::map_size, 0x10000);
    CHECK(env.gem->gem_va(a.v()) == 0);
    CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, 0x2000000, 256)}) == uapi_err::kEinval);
  }
  // A buffer mapped in the upper half, reached through its canonical address.
  uint32_t high = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &high) == 0);
  const uint64_t upper = 0xFFFF800000100000ull;
  CHECK(env.map(high, upper, 4096) == 0);
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, upper, 256)}) == 0);
  env.device->complete_all();
}

void test_bo_lists_and_implicit_sync() {
  Env env;
  const uint32_t c = env.ctx();
  uint32_t a = 0, b = 0, ex = 0, gds = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &a) == 0);
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &b) == 0);
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, d::kAmdgpuGemCreateExplicitSync, &ex) == 0);
  CHECK(env.create(1024, d::kAmdgpuGemDomainGds, 0, &gds) == 0);
  // A BO_HANDLES chunk.
  auto handles = [&](const std::vector<uint32_t>& list) {
    std::vector<uint8_t> entries(list.size() * 8);
    for (size_t i = 0; i < list.size(); ++i) {
      (void)uapi_put(ByteView(entries.data() + i * 8, 8), d::drm_amdgpu_bo_list_entry::bo_handle, list[i]);
    }
    // The entries go to the far end of user memory (the chunk layout starts at the front).
    const uint64_t at = fakeamdgem::FilePlatform::kUserBase + 48 * 1024;
    CHECK(env.fp.copy_to_user(at, ConstByteView(entries.data(), entries.size())));
    Chunk ch;
    ch.id = d::kAmdgpuChunkIdBoHandles;
    ch.data.resize(d::drm_amdgpu_bo_list_in::kSize);
    ByteView v(ch.data.data(), ch.data.size());
    (void)uapi_put(v, d::drm_amdgpu_bo_list_in::bo_number, list.size());
    (void)uapi_put(v, d::drm_amdgpu_bo_list_in::bo_info_size, 8);
    (void)uapi_put(v, d::drm_amdgpu_bo_list_in::bo_info_ptr, at);
    return ch;
  };
  CHECK(env.cs(c, {ib(), handles({a}), handles({b})}) == uapi_err::kEinval);   // one list only
  CHECK(env.cs(c, {ib(), handles({99})}) == uapi_err::kEnoent);
  {
    Chunk short_list = handles({a});
    short_list.data.resize(16);
    CHECK(env.cs(c, {ib(), short_list}) == uapi_err::kEinval);
  }
  // A list handle: unknown ENOENT; with a chunk as well EINVAL.
  CHECK(env.cs(c, {ib()}, nullptr, 5) == uapi_err::kEnoent);
  uint32_t list = 0;
  {
    std::vector<uint8_t> entries(16);
    (void)uapi_put(ByteView(entries.data(), 8), d::drm_amdgpu_bo_list_entry::bo_handle, a);
    (void)uapi_put(ByteView(entries.data() + 8, 8), d::drm_amdgpu_bo_list_entry::bo_handle, gds);
    const uint64_t at = fakeamdgem::FilePlatform::kUserBase + 50 * 1024;
    CHECK(env.fp.copy_to_user(at, ConstByteView(entries.data(), 16)));
    namespace f = d::drm_amdgpu_bo_list;
    Args<f::kSize> args;
    args.put(f::in_operation, d::kAmdgpuBoListOpCreate);
    args.put(f::in_bo_number, 2);
    args.put(f::in_bo_info_size, 8);
    args.put(f::in_bo_info_ptr, at);
    CHECK(env.file->lists.ioctl(args.v()) == 0);
    list = static_cast<uint32_t>(args.get(f::out_list_handle));
  }
  CHECK(env.cs(c, {ib(), handles({b})}, nullptr, list) == uapi_err::kEinval);
  uint64_t seq = 0;
  CHECK(env.cs(c, {ib()}, &seq, list) == 0);
  std::vector<Emitted> e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && e[0].gds_size == 1024);   // GDS sizes count bytes, one page each
  // The buffer remembers the job as a writer of this VM, and the submission let go of it (eviction may take it again, after the
  // job's fence).
  const AmdGemRef obj_a = env.gem->lookup(a);
  CHECK(obj_a && !obj_a->reservation().idle(FenceUsage::kWrite) && !obj_a->held());
  // A submission that fails after validating its buffers (an IB outside every mapping) lets go of them too.
  CHECK(env.cs(c, {ib_chunk(d::kAmdgpuHwIpGfx, 0, 0x900000, 256)}, nullptr, list) == uapi_err::kEinval && !obj_a->held());
  env.device->complete_all();
  CHECK(obj_a->reservation().idle(FenceUsage::kBookkeep));

  // Implicit sync: another VM's fence on a buffer holds the job back; this VM's own does not; EXPLICIT_SYNC buffers wait for kernel
  // fences only.
  AmdFenceRef foreign = AmdFenceRef::make(env.arena);
  CHECK(obj_a->reservation().add(foreign, FenceUsage::kWrite, 0x99));
  CHECK(env.cs(c, {ib(), handles({a})}) == 0);
  env.sched(env.gfx).run();
  CHECK(env.ring(env.gfx).take().empty() && env.sched(env.gfx).queued() == 1);
  foreign->signal(0);
  env.sched(env.gfx).run();
  CHECK(env.ring(env.gfx).take().size() == 1);
  env.device->complete_all();
  AmdFenceRef own = AmdFenceRef::make(env.arena);
  CHECK(obj_a->reservation().add(own, FenceUsage::kWrite, 0x77));
  CHECK(env.cs(c, {ib(), handles({a})}) == 0);
  CHECK(env.ring(env.gfx).take().size() == 1);
  own->signal(0);
  const AmdGemRef obj_ex = env.gem->lookup(ex);
  AmdFenceRef other = AmdFenceRef::make(env.arena), kernel = AmdFenceRef::make(env.arena);
  CHECK(obj_ex->reservation().add(other, FenceUsage::kWrite, 0x99));
  CHECK(env.cs(c, {ib(), handles({ex})}) == 0);
  CHECK(env.ring(env.gfx).take().size() == 1);   // another VM's fence: not waited for
  CHECK(obj_ex->reservation().add(kernel, FenceUsage::kKernel, 0));
  CHECK(env.cs(c, {ib(), handles({ex})}) == 0);
  env.sched(env.gfx).run();
  CHECK(env.ring(env.gfx).take().empty());       // a kernel move: waited for
  kernel->signal(0);
  other->signal(0);
  env.device->complete_all();
  CHECK(env.ring(env.gfx).take().size() == 1);
}

void test_dependencies_and_syncobjs() {
  Env env;
  const uint32_t c = env.ctx(), c2 = env.ctx();
  uint64_t seq = 0;
  // A compute job, then a GFX job of another context that depends on it.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute, 0)}, &seq) == 0 && seq == 1);
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpCompute, 0, 0, c, 1}})}) == 0);
  env.sched(env.gfx).run();
  CHECK(env.ring(env.gfx).take().empty());
  env.ring(env.compute0).complete();
  env.sched(env.compute0).run();
  env.sched(env.gfx).run();
  std::vector<Emitted> e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && !e[0].pipeline_sync);   // a dependency on another ring needs no pipeline sync; first GFX job of the VM
  env.device->complete_all();
  // Dependency errors: unknown context, a number not handed out, bad entity; ~0 and old ones are fine.
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpCompute, 0, 0, 77, 1}})}) == uapi_err::kEinval);
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpCompute, 0, 0, c, 2}})}) == uapi_err::kEinval);
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpCompute, 1, 0, c, 1}})}) == uapi_err::kEinval);
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpCompute, 0, 0, c, ~0ull}, {d::kAmdgpuHwIpCompute, 0, 0, c, 0}})}) == 0);
  // A dependency on a job of the same ring asks for a pipeline sync.
  CHECK(env.cs(c, {ib()}, &seq) == 0);
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpGfx, 0, 0, c, seq}})}) == 0);
  env.device->complete_all();
  e = env.ring(env.gfx).take();
  CHECK(e.size() == 3 && e[2].pipeline_sync);
  // A scheduled dependency only waits for the other job's emission: hold a compute job back by its own dependency, then release it.
  AmdFenceRef gate = AmdFenceRef::make(env.arena);
  env.platform->syncs.fences[5] = gate;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute, 0), sem_chunk(d::kAmdgpuChunkIdSyncobjIn, {5})}, &seq) == 0);
  CHECK(env.cs(c2, {ib(), dep_chunk({{d::kAmdgpuHwIpCompute, 0, 0, c, seq}}, true)}) == 0);
  env.sched(env.gfx).run();
  CHECK(env.ring(env.gfx).take().empty());
  gate->signal(0);
  env.sched(env.compute0).run();   // emitted, not finished
  env.sched(env.gfx).run();
  CHECK(env.ring(env.gfx).take().size() == 1);
  env.device->complete_all();
  // Sync objects in: an unknown handle is ENOENT, a handle without a fence EINVAL; timeline waits read the point.
  CHECK(env.cs(c, {ib(), sem_chunk(d::kAmdgpuChunkIdSyncobjIn, {6})}) == uapi_err::kEnoent);
  env.platform->syncs.fences[6] = AmdFenceRef();
  CHECK(env.cs(c, {ib(), sem_chunk(d::kAmdgpuChunkIdSyncobjIn, {6})}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(), syncobj_chunk(d::kAmdgpuChunkIdSyncobjTimelineWait, {{5, 3}})}) == 0);
  // Sync objects out: each must exist; one output chunk only; the fence (or the timeline point) is published.
  CHECK(env.cs(c, {ib(), sem_chunk(d::kAmdgpuChunkIdSyncobjOut, {40})}) == uapi_err::kEinval);
  env.platform->syncs.fences[40] = AmdFenceRef();
  env.platform->syncs.fences[41] = AmdFenceRef();
  CHECK(env.cs(c, {ib(), sem_chunk(d::kAmdgpuChunkIdSyncobjOut, {40}), syncobj_chunk(d::kAmdgpuChunkIdSyncobjTimelineSignal, {{41, 2}})}) ==
        uapi_err::kEinval);
  env.platform->syncs.signalled.clear();
  CHECK(env.cs(c, {ib(), syncobj_chunk(d::kAmdgpuChunkIdSyncobjTimelineSignal, {{40, 0}, {41, 7}})}) == 0);
  CHECK(env.platform->syncs.signalled.size() == 2 && env.platform->syncs.signalled[1].first == 41 &&
        env.platform->syncs.signalled[1].second == 7);
  const AmdFenceRef published = env.platform->syncs.signalled_fences[0];
  CHECK(published && !published->signaled());
  env.device->complete_all();
  CHECK(published->signaled());
  // Without a sync-object layer every handle is unknown.
  env.platform->have_syncs = false;
  CHECK(env.cs(c, {ib(), sem_chunk(d::kAmdgpuChunkIdSyncobjIn, {5})}) == uapi_err::kEnoent);
  CHECK(env.cs(c, {ib(), sem_chunk(d::kAmdgpuChunkIdSyncobjOut, {40})}) == uapi_err::kEinval);
  env.platform->have_syncs = true;
  env.device->complete_all();
}

void test_gang() {
  Env env;
  const uint32_t c = env.ctx();
  uint64_t seq = 0;
  // GFX and compute in one submission; the compute IB comes last, so the compute job leads.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx), ib(d::kAmdgpuHwIpCompute)}, &seq) == 0 && seq == 1);
  CHECK(env.file->cs.next_sequence(c, d::kAmdgpuHwIpCompute, 0) == 2);
  CHECK(env.file->cs.next_sequence(c, d::kAmdgpuHwIpGfx, 0) == 1);   // members do not take a sequence number
  env.sched(env.gfx).run();
  env.sched(env.compute0).run();
  CHECK(env.ring(env.gfx).take().size() == 1 && env.ring(env.compute0).take().size() == 1);
  env.device->complete_all();
  // A reserved VMID in a gang without concurrent flushes: EINVAL; alone it is fine.
  CHECK(env.device->gfxhub.reserve(env.platform->owner) == 0);
  env.device->concurrent = false;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx), ib(d::kAmdgpuHwIpCompute)}) == uapi_err::kEinval);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx)}) == 0);
  std::vector<Emitted> e = env.ring(env.gfx).take();
  CHECK(e.size() == 1 && e[0].vmid == 1 && e[0].spm);
  env.device->concurrent = true;
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpGfx), ib(d::kAmdgpuHwIpCompute)}) == 0);
  env.device->complete_all();
  env.device->gfxhub.unreserve(env.platform->owner);
}

void test_window_errors_and_free() {
  Env env;
  const uint32_t c = env.ctx();
  uint64_t seq = 0;
  // 40 submissions, completing as they go: the 33rd waits for the 1st, which is done.
  for (int i = 0; i < 40; ++i) {
    CHECK(env.cs(c, {ib()}, &seq) == 0);
    env.device->complete_all();
  }
  CHECK(seq == 40);
  uint64_t status = 9;
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 1, 0, &status) == 0 && status == 0);   // out of the window: done
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 40, env.now_ns() + 1000000, &status) == 0 && status == 0);
  CHECK(env.wait_cs(77, d::kAmdgpuHwIpGfx, 0, 1, 0, &status) == uapi_err::kEinval);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 1, 1, 0, &status) == uapi_err::kEinval);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 1, 0, &status, 1) == uapi_err::kEinval);
  // No entity yet: the newest of none is done, a number is not.
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpDma, 0, ~0ull, 0, &status) == 0 && status == 0);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpDma, 0, 1, 0, &status) == uapi_err::kEinval);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpUvd, 0, 0, 0, &status) == uapi_err::kEinval);
  // A job that fails: WAIT_CS returns its error, and the entity refuses more work.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0);
  env.sched(env.dma).kill(-125);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpDma, 0, seq, ~0ull, &status) == -125);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpDma)}) == -125);
  // Freeing the context destroys its entities; it can no longer submit or wait.
  const uint32_t entities = env.file->cs.entity_count();
  CHECK(env.free_ctx(c) == 0);
  CHECK(env.file->cs.entity_count() < entities);
  CHECK(env.cs(c, {ib()}) == uapi_err::kEinval);
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpGfx, 0, 1, 0, &status) == uapi_err::kEinval);
}

int wait_fences(Env& env, const std::vector<std::array<uint64_t, 5>>& fences, bool all, uint64_t timeout, uint32_t* status,
                uint32_t* first, uint64_t pointer_override = 0, uint32_t count_override = ~0u) {
  namespace f = d::drm_amdgpu_wait_fences;
  namespace fe = d::drm_amdgpu_fence;
  std::vector<uint8_t> bytes(fences.size() * fe::kSize);
  for (size_t i = 0; i < fences.size(); ++i) {
    ByteView v(bytes.data() + i * fe::kSize, fe::kSize);
    (void)uapi_put(v, fe::ctx_id, fences[i][0]);
    (void)uapi_put(v, fe::ip_type, fences[i][1]);
    (void)uapi_put(v, fe::ip_instance, fences[i][2]);
    (void)uapi_put(v, fe::ring, fences[i][3]);
    (void)uapi_put(v, fe::seq_no, fences[i][4]);
  }
  env.reset_user();
  const uint64_t at = bytes.empty() ? fakeamdgem::FilePlatform::kUserBase : env.put_user(bytes.data(), bytes.size());
  Args<f::kSize> a;
  a.put(f::in_fences, pointer_override != 0 ? pointer_override : at);
  a.put(f::in_fence_count, count_override != ~0u ? count_override : fences.size());
  a.put(f::in_wait_all, all ? 1 : 0);
  a.put(f::in_timeout_ns, timeout);
  const int r = env.file->cs.wait_fences(a.v());
  if (status != nullptr) *status = static_cast<uint32_t>(a.get(f::out_status));
  if (first != nullptr) *first = static_cast<uint32_t>(a.get(f::out_first_signaled));
  return r;
}

// Load balancing (17.1 CS): an idle entity moves to the least busy ring of its level at its next submission, a busy one stays (no
// reordering); the multimedia decode/encode entities never move; a COMPUTE entity follows SCHED's priority to the high-priority pipe
// at its next idle submission. The context's sequence numbers continue across a move.
void test_load_balancing() {
  Env env;
  const uint32_t dma2 = env.device->add_ring(d::kAmdgpuHwIpDma, 0);
  const uint32_t vcn2 = env.device->add_ring(d::kAmdgpuHwIpVcnDec, 0, true);
  const uint32_t c = env.ctx(), c2 = env.ctx(), c3 = env.ctx();
  uint64_t seq = 0;
  // First of equals, then the less busy ring for another context.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0 && seq == 1);
  CHECK(env.ring(env.dma).take().size() == 1);
  CHECK(env.cs(c2, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0);
  CHECK(env.ring(dma2).take().size() == 1);
  // Busy: c stays on its ring although the other one is as busy.
  CHECK(env.cs(c3, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0);   // dma: 1, dma2: 1 -> dma
  CHECK(env.ring(env.dma).take().size() == 1);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0 && seq == 2);
  // (two in flight on dma already: queued there)
  CHECK(env.sched(env.dma).queued() == 1 && env.ring(dma2).take().empty());
  env.device->complete_all();
  CHECK(env.ring(env.dma).take().size() == 1);   // emitted once the others finished
  // Idle now; another context loads the first ring, so c moves to the second.
  CHECK(env.cs(c3, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0);
  CHECK(env.ring(env.dma).take().size() == 1);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0 && seq == 3);
  CHECK(env.ring(dma2).take().size() == 1 && env.ring(env.dma).take().empty());
  CHECK(env.file->cs.entity_count() == 3 && env.file->cs.next_sequence(c, d::kAmdgpuHwIpDma, 0) == 4);
  uint64_t status = 9;
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpDma, 0, 2, 0, &status) == 0 && status == 0);   // done on the old ring
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpDma, 0, 3, 0, &status) == 0 && status == 1);   // running on the new one
  // c2 sat on dma2 and is idle; both rings are equally busy now (c3 on dma, c on dma2): it moves to the first.
  CHECK(env.cs(c2, {ib(d::kAmdgpuHwIpDma)}, &seq) == 0);
  CHECK(env.ring(env.dma).take().size() == 1 && env.ring(dma2).take().empty());
  env.device->complete_all();
  CHECK(env.wait_cs(c, d::kAmdgpuHwIpDma, 0, 3, 0, &status) == 0 && status == 0);
  env.device->complete_all();

  // VCN decode keeps its ring.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpVcnDec)}, &seq) == 0);
  CHECK(env.ring(env.vcn).take().size() == 1);
  env.device->complete_all();
  CHECK(env.cs(c2, {ib(d::kAmdgpuHwIpVcnDec)}, &seq) == 0);   // c2 goes to the idle one of equals: vcn
  CHECK(env.ring(env.vcn).take().size() == 1);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpVcnDec)}, &seq) == 0);    // idle, vcn busier, but it stays
  CHECK(env.ring(env.vcn).take().size() == 1 && env.ring(vcn2).take().empty());
  env.device->complete_all();

  // COMPUTE follows the SCHED override at its next idle submission; a busy entity waits.
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute)}, &seq) == 0);
  CHECK(env.ring(env.compute0).take().size() == 1);
  CHECK(env.file->ctx.override_one(c, 512) == 0);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute)}, &seq) == 0);    // still busy: same ring
  CHECK(env.ring(env.compute0).take().size() == 1 && env.ring(env.compute1).take().empty());
  env.device->complete_all();
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute)}, &seq) == 0);
  CHECK(env.ring(env.compute1).take().size() == 1 && env.ring(env.compute0).take().empty());
  env.device->complete_all();
  CHECK(env.file->ctx.override_one(c, 0) == 0);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute)}, &seq) == 0);
  CHECK(env.ring(env.compute0).take().size() == 1);
  // GFX keeps the level of its creation (only its run queue changes); with one GFX ring it stays there.
  CHECK(env.file->ctx.override_one(c2, 1023) == 0);
  CHECK(env.cs(c2, {ib()}, &seq) == 0);
  CHECK(env.ring(env.gfx).take().size() == 1);
  env.device->complete_all();
  CHECK(env.device->jobs.count() == 0);
}

void test_wait_fences_and_fence_to_handle() {
  Env env;
  const uint32_t c = env.ctx();
  uint64_t s1 = 0, s2 = 0;
  CHECK(env.cs(c, {ib()}, &s1) == 0);
  CHECK(env.cs(c, {ib(d::kAmdgpuHwIpCompute)}, &s2) == 0);
  uint32_t status = 9, first = 9;
  CHECK(wait_fences(env, {}, true, 0, &status, &first) == uapi_err::kEinval);
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}}, true, 0, &status, &first, 0x8) == uapi_err::kEfault);
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}, {c, 1, 0, 0, s2}}, true, 0, &status, &first) == 0 && status == 0);
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}, {c, 1, 0, 0, s2}}, false, 0, &status, &first) == 0 && status == 0);
  CHECK(wait_fences(env, {{c, 0, 0, 0, 5}}, true, 0, &status, &first) == uapi_err::kEinval);
  env.ring(env.compute0).complete();
  env.sched(env.compute0).run();
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}, {c, 1, 0, 0, s2}}, false, env.now_ns() + 100000000, &status, &first) == 0 && status == 1 &&
        first == 1);
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}, {c, 1, 0, 0, s2}}, true, env.now_ns() + 2000, &status, &first) == 0 && status == 0);
  // A fence out of the window wins at once.
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}, {c, 2, 0, 0, ~0ull}}, false, 0, &status, &first) == 0 && status == 1 && first == 1);
  // Any signals while waiting: another thread completes the GFX job.
  std::thread later([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    env.ring(env.gfx).complete();
    env.sched(env.gfx).run();
  });
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}}, false, ~0ull, &status, &first) == 0 && status == 1 && first == 0);
  later.join();
  CHECK(wait_fences(env, {{c, 0, 0, 0, s1}, {c, 1, 0, 0, s2}}, true, 0, &status, &first) == 0 && status == 1);

  // FENCE_TO_HANDLE.
  namespace f = d::drm_amdgpu_fence_to_handle;
  auto to_handle = [&](uint32_t ctx_id, uint32_t ip, uint64_t s, uint32_t what, uint32_t* handle) {
    Args<f::kSize> a;
    a.put(f::in_fence_ctx_id, ctx_id);
    a.put(f::in_fence_ip_type, ip);
    a.put(f::in_fence_seq_no, s);
    a.put(f::in_what, what);
    const int r = env.file->cs.fence_to_handle(a.v());
    if (handle != nullptr) *handle = static_cast<uint32_t>(a.get(f::out_handle));
    return r;
  };
  uint32_t h = 0;
  CHECK(to_handle(c, 0, s1, 3, &h) == uapi_err::kEinval);
  CHECK(to_handle(99, 0, s1, 0, &h) == uapi_err::kEinval);
  CHECK(to_handle(c, 0, 9, 0, &h) == uapi_err::kEinval);
  CHECK(to_handle(c, 0, s1, d::kAmdgpuFenceToHandleGetSyncobj, &h) == 0 && h == 101);
  CHECK(to_handle(c, 0, s1, d::kAmdgpuFenceToHandleGetSyncFileFd, &h) == 0 && h == 102);
  CHECK(env.platform->exported.size() == 2 && env.platform->exported[1].first == d::kAmdgpuFenceToHandleGetSyncFileFd);
  // No entity: an already signalled fence.
  CHECK(to_handle(c, d::kAmdgpuHwIpDma, ~0ull, d::kAmdgpuFenceToHandleGetSyncobjFd, &h) == 0 && env.platform->exported.back().second->signaled());
  env.platform->export_error = -19;
  CHECK(to_handle(c, 0, s1, 0, &h) == -19);
  env.platform->export_error = 0;
  env.device->complete_all();
}

// --- failures, flips, threads ----------------------------------------------------------------------------------------------------

void test_out_of_memory() {
  Env env;
  const uint32_t c = env.ctx();
  uint32_t a = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &a) == 0);
  env.platform->syncs.fences[40] = AmdFenceRef();
  bool ok = false;
  for (uint32_t i = 0; i < 300 && !ok; ++i) {
    const uint64_t before = env.file->cs.next_sequence(c, d::kAmdgpuHwIpCompute, 0);
    env.arena.fail_after(i);
    const int r = env.cs(c, {ib(), ib(d::kAmdgpuHwIpCompute), sem_chunk(d::kAmdgpuChunkIdSyncobjOut, {40}),
                             dep_chunk({{d::kAmdgpuHwIpGfx, 0, 0, c, ~0ull}})});
    env.arena.clear_failures();
    CHECK(r == 0 || r == uapi_err::kEnomem);
    if (r != 0) {
      // A failed submission takes no sequence number and leaves no job behind once the pushed ones have run.
      // (The entity itself may stay: a context's entities are made on first use and kept.)
      const uint64_t after = env.file->cs.next_sequence(c, d::kAmdgpuHwIpCompute, 0);
      CHECK(after == before || (before == 0 && after == 1));
    }
    ok = r == 0;
    env.device->complete_all();
    CHECK(env.device->jobs.count() == 0);
  }
  CHECK(ok);
}

void test_bit_flips() {
  Env env;
  const uint32_t c = env.ctx();
  env.platform->syncs.fences[40] = AmdFenceRef();
  std::mt19937 rng(7);
  const std::vector<Chunk> base = {ib(), ib(d::kAmdgpuHwIpCompute, 1), dep_chunk({{d::kAmdgpuHwIpGfx, 0, 0, c, ~0ull}}),
                                   sem_chunk(d::kAmdgpuChunkIdSyncobjOut, {40}), shadow_chunk(1, 2, 3, 1)};
  int accepted = 0;
  for (int round = 0; round < 1500; ++round) {
    std::vector<Chunk> chunks = base;
    Chunk& victim = chunks[rng() % chunks.size()];
    const uint32_t flips = 1 + rng() % 3;
    for (uint32_t k = 0; k < flips; ++k) {
      const uint32_t bit = rng() % (victim.data.size() * 8 + 32);
      if (bit < victim.data.size() * 8) {
        victim.data[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      } else {
        victim.id ^= 1u << (bit - victim.data.size() * 8);
      }
    }
    const int r = env.cs(c, chunks);
    CHECK(r == 0 || r == uapi_err::kEinval || r == uapi_err::kEnoent || r == uapi_err::kEfault || r == uapi_err::kEnomem || r == -125);
    accepted += r == 0;
    if (round % 16 == 0) env.device->complete_all();
  }
  env.device->complete_all();
  CHECK(accepted > 0);
  CHECK(env.device->jobs.count() == 0);
}

void test_threads() {
  Env env;
  std::atomic<bool> stop{false};
  std::atomic<int> submitted{0}, failures{0};
  std::thread completer([&] {
    while (!stop) {
      env.device->complete_all();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  });
  // The chunk layout lives in the shared user memory, so each thread builds its own submission in its own part of it through a
  // private Env-free path: the submissions are laid out once up front.
  std::vector<uint32_t> contexts;
  for (int t = 0; t < 4; ++t) contexts.push_back(env.ctx());
  std::vector<std::pair<uint64_t, uint32_t>> layouts;
  for (int t = 0; t < 4; ++t) {
    const std::vector<Chunk> chunks = {ib(t % 2 ? d::kAmdgpuHwIpCompute : d::kAmdgpuHwIpGfx, 0)};
    env.user_next = fakeamdgem::FilePlatform::kUserBase + static_cast<uint64_t>(t) * 4096;
    std::vector<uint64_t> pointers;
    for (const Chunk& ch : chunks) {
      const uint64_t data = env.put_user(ch.data.data(), ch.data.size());
      uint8_t header[16] = {};
      (void)uapi_put(ByteView(header, 16), d::drm_amdgpu_cs_chunk::chunk_id, ch.id);
      (void)uapi_put(ByteView(header, 16), d::drm_amdgpu_cs_chunk::length_dw, ch.data.size() / 4);
      (void)uapi_put(ByteView(header, 16), d::drm_amdgpu_cs_chunk::chunk_data, data);
      pointers.push_back(env.put_user(header, 16));
    }
    layouts.emplace_back(env.put_user(pointers.data(), pointers.size() * 8), static_cast<uint32_t>(chunks.size()));
  }
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 300; ++i) {
        namespace f = d::drm_amdgpu_cs;
        Args<f::kSize> a;
        a.put(f::in_ctx_id, contexts[t]);
        a.put(f::in_num_chunks, layouts[t].second);
        a.put(f::in_chunks, layouts[t].first);
        const int r = env.file->cs.cs(a.v());
        if (r == 0) {
          ++submitted;
        } else {
          ++failures;
        }
        if (i % 50 == 0) {
          uint64_t status = 0;
          (void)env.wait_cs(contexts[t], t % 2 ? d::kAmdgpuHwIpCompute : d::kAmdgpuHwIpGfx, 0, ~0ull, env.now_ns() + 1000000, &status);
        }
      }
    });
  }
  for (auto& th : threads) th.join();
  stop = true;
  completer.join();
  env.device->complete_all();
  CHECK(failures == 0 && submitted == 1200);
  CHECK(env.file->cs.next_sequence(contexts[0], d::kAmdgpuHwIpGfx, 0) == 301);
  CHECK(env.device->jobs.count() == 0);
}

}  // namespace

int main() {
  test_submit_end_to_end();
  test_pass1_rules();
  test_user_fence();
  test_pass2_rules();
  test_ib_mappings();
  test_bo_lists_and_implicit_sync();
  test_dependencies_and_syncobjs();
  test_gang();
  test_window_errors_and_free();
  test_wait_fences_and_fence_to_handle();
  test_load_balancing();
  test_out_of_memory();
  test_bit_flips();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreCsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreCsTest: all passed\n");
  return 0;
}

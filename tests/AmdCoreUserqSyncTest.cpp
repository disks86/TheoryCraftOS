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

// Host test of DRM_AMDGPU_USERQ_SIGNAL and DRM_AMDGPU_USERQ_WAIT (AmdgpuCore.md 10.11, 17.1; AmdCoreUserqSync.hpp) against real user
// queues (AmdCoreUserqManager), a real GEM file with its reservations, and a sync-object model with timelines: every check of both
// ioctls in the reference's order, the fence published in buffers and sync objects, WAIT's count mode with its 65535 cap, the pairs
// with the newest fence per queue in queue order, other fences waited for, fences beyond the room waited for at once, the slots the
// waiting queue keeps, interruption, copy faults, bit-flipped arguments, and several threads signalling and waiting at once.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdCoreGem.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqSync.hpp"

using namespace hardware::amd_core;
using namespace hardware::amd_core::uapi_err;
namespace d = hardware::amd_core::uapi::drm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVram = 16ull << 20;
constexpr uint64_t kSeqGpu = 0x8000'0000, kSeqPhys = 0x1'2000'0000, kSeqVa = 0x7FFF'FFA0'0000ull;
constexpr uint32_t kDoorbellHandle = 5;
constexpr uint64_t kWptrBase = 0x30'0008;   // queue n's write pointer at kWptrBase + 0x10 * n
constexpr int kErestartsys = -512, kEtimeErr = -62, kEcanceledErr = -125;

template <size_t N>
struct Args {
  uint8_t b[N] = {};
  ByteView v() { return ByteView(b, N); }
  void put(const uapi::UapiField& f, uint64_t x) { (void)uapi_put(v(), f, x); }
  uint64_t get(const uapi::UapiField& f) const { return uapi_get(ConstByteView(b, N), f).value_or(~0ull); }
};

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

// --- the user queues' platform ---------------------------------------------------------------------------------------------------------

struct Space final : IUserqAddressSpace {
  bool covered(uint64_t, uint64_t) override { return true; }
  uint64_t fold(uint64_t va) const override { return va & 0x0000'FFFF'FFFF'FFFFull; }
};

struct QueuePlatform final : IUserqPlatform {
  IUserqAddressSpace& address_space() override { return space; }
  UserqGfxShadowInfo gfx_shadow_info() override { return UserqGfxShadowInfo{0x10000, 0x8000}; }
  uint32_t mqd_bytes(uint32_t ip) override { return ip == 1 ? 2048 : 0; }
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (address != 0x40'0000 || out.size() != 8) return false;
    for (uint32_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(0x20'0000ull >> (8 * i));   // eop_va
    return true;
  }
  int read_wptr(uint64_t wptr_va, uint64_t* value) override {
    std::lock_guard<std::mutex> g(m);
    auto it = wptrs.find(wptr_va);
    if (it == wptrs.end()) return -22;
    *value = it->second;
    return 0;
  }
  bool pin_doorbell(uint32_t handle, uint64_t* bytes, uint32_t* first) override {
    if (handle != kDoorbellHandle) return false;
    *bytes = 4096;
    *first = 0x400;
    return true;
  }
  void unpin_doorbell(uint32_t) override {}
  bool allocate_gtt(uint64_t bytes, UserqBuffer* out) override {
    std::lock_guard<std::mutex> g(m);
    auto buffer = std::make_unique<std::vector<uint8_t>>(bytes, 0);
    out->cpu = ByteView(buffer->data(), buffer->size());
    out->gpu_address = next_gtt;
    out->handle = next_gtt;
    next_gtt += (bytes + 0xFFF) & ~0xFFFull;
    gtt[out->handle] = std::move(buffer);
    return true;
  }
  void free_gtt(const UserqBuffer& b) override {
    std::lock_guard<std::mutex> g(m);
    gtt.erase(b.handle);
  }
  int map_wptr(uint64_t wptr_va, uint64_t* mc, uint64_t* handle) override {
    *mc = 0x9000'0000 + (wptr_va & 0xFFF);
    *handle = wptr_va;
    return 0;
  }
  void unmap_wptr(uint64_t) override {}
  int build_mqd(const UserqMqdProperties&, ByteView) override { return 0; }
  void request_reset() override {}
  void set_wptr(uint32_t n, uint64_t value) {
    std::lock_guard<std::mutex> g(m);
    wptrs[kWptrBase + 0x10 * n] = value;
  }

  Space space;
  std::mutex m;
  std::map<uint64_t, uint64_t> wptrs;
  uint64_t next_gtt = 0x4000'0000;
  std::map<uint64_t, std::unique_ptr<std::vector<uint8_t>>> gtt;
};

struct Mes final : IUserqMes {
  int add_queue(MesUserQueue&, uint32_t) override { return 0; }
  int remove_queue(uint32_t, uint64_t, MesQueueType, bool, uint32_t) override { return 0; }
  bool context_indices() const override { return false; }
};

// --- sync objects with timelines ------------------------------------------------------------------------------------------------------

struct Syncs final : IAmdSyncObjects {
  struct Object {
    AmdFenceRef fence;                       // point 0
    std::map<uint64_t, AmdFenceRef> points;  // timeline points
  };
  std::mutex m;
  std::map<uint32_t, Object> objects;
  int submit_error = 0;   // what a wait for a missing fence ends with (ETIME, ERESTARTSYS)
  int signal_error = 0;
  int find_fence(uint32_t handle, uint64_t point, AmdFenceRef* out) override {
    std::lock_guard<std::mutex> g(m);
    auto it = objects.find(handle);
    if (it == objects.end()) return -2;
    if (point == 0) {
      if (!it->second.fence) return -22;
      *out = it->second.fence;
      return 0;
    }
    auto p = it->second.points.lower_bound(point);
    if (p == it->second.points.end()) return -22;
    *out = p->second;
    return 0;
  }
  int find_fence_for_submit(uint32_t handle, uint64_t point, AmdFenceRef* out) override {
    const int r = find_fence(handle, point, out);
    if (r == -22) return submit_error != 0 ? submit_error : kEtimeErr;
    return r;
  }
  bool exists(uint32_t handle) override {
    std::lock_guard<std::mutex> g(m);
    return objects.count(handle) != 0;
  }
  int signal(uint32_t handle, uint64_t point, const AmdFenceRef& fence) override {
    std::lock_guard<std::mutex> g(m);
    if (signal_error != 0) return signal_error;
    Object& o = objects[handle];
    if (point == 0) {
      o.fence = fence;
    } else {
      o.points[point] = fence;
    }
    return 0;
  }
  void make(uint32_t handle) {
    std::lock_guard<std::mutex> g(m);
    objects[handle];
  }
};

// The process: user memory from fakeamdgem::FilePlatform, the sync objects, and the waits. A wait for a fence that has not signalled
// stands for the work finishing meanwhile: the model signals it.
struct SyncPlatform final : IAmdUserqSyncPlatform {
  explicit SyncPlatform(fakeamdgem::FilePlatform& user) : user(user) {}
  fakeamdgem::FilePlatform& user;
  Syncs syncs;
  bool have_syncs = true;
  std::mutex m;
  std::vector<const AmdCoreFence*> waited;
  int interrupt_after = -1;   // waits allowed before one is interrupted (-1: never)
  bool copy_from_user(uint64_t address, ByteView out) override { return user.copy_from_user(address, out); }
  bool copy_to_user(uint64_t address, ConstByteView in) override { return user.copy_to_user(address, in); }
  IAmdSyncObjects* sync_objects() override { return have_syncs ? &syncs : nullptr; }
  int wait_interruptible(AmdCoreFence& fence) override {
    {
      std::lock_guard<std::mutex> g(m);
      if (interrupt_after == 0) return kErestartsys;
      if (interrupt_after > 0) --interrupt_after;
      waited.push_back(&fence);
    }
    if (!fence.signaled()) fence.signal(0);
    return 0;
  }
};

struct Env {
  drivertest::DmaArena arena{96ull << 20};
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
  std::vector<uint64_t> seq_memory;
  std::unique_ptr<AmdCoreSeq64> seq;
  std::unique_ptr<AmdCoreUserqDevice> qdev;
  QueuePlatform qp;
  Mes mes;
  std::unique_ptr<AmdCoreUserqManager> queues;
  SyncPlatform sp{fp};
  std::unique_ptr<AmdCoreUserqSync> sync;
  uint64_t user_next = fakeamdgem::FilePlatform::kUserBase;

  explicit Env(bool enabled = true) : seq_memory(AmdCoreSeq64::kSlots, 0) {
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
    cfg.gtt_bytes = 32ull << 20;
    format = std::make_unique<AmdCorePageFormat>(GmcGeneration::kGc11, profile, geometry, false, false);
    vm = std::make_unique<AmdCoreVm>(arena, *format);
    CHECK(vm->initialize() == VmError::kNone);
    gemdev = std::make_unique<AmdCoreGemDevice>(arena, devp, time, cfg);
    CHECK(gemdev->initialize());
    gem = std::make_unique<AmdCoreGemFile>(*gemdev, fp, *vm);
    seq = std::make_unique<AmdCoreSeq64>(ArrayView<uint64_t>(seq_memory.data(), seq_memory.size()), kSeqGpu, kSeqPhys, kSeqVa);
    qdev = std::make_unique<AmdCoreUserqDevice>(arena, *seq, time);
    UserqProcess process;
    process.pasid = 0x8001;
    process.page_table_base = 0xF0'0012'3001ull;
    process.va_end_pages = (1ull << 36) - 1;
    AmdCoreUserqManager::Config config;
    config.timeouts_us[1] = 2000;
    queues = std::make_unique<AmdCoreUserqManager>(arena, *qdev, qp, mes, process, config);
    sync = std::make_unique<AmdCoreUserqSync>(arena, *queues, *gem, sp, enabled);
  }
  ~Env() {
    // Let the queues end without waiting for their last fences.
    for (uint64_t& word : seq_memory) word = ~0ull;
    sync.reset();
    queues.reset();
    gem.reset();
    gemdev.reset();
  }

  // A compute queue numbered n (its doorbell and write pointer).
  uint32_t queue(uint32_t n) {
    UserqIn in;
    in.op = userq::kOpCreate;
    in.ip_type = userq::kIpCompute;
    in.doorbell_handle = kDoorbellHandle;
    in.doorbell_offset = 2 * n;
    in.queue_va = 0x10'0000;
    in.queue_size = 0x1'0000;
    in.rptr_va = 0x30'0000 + 0x10 * n;
    in.wptr_va = kWptrBase + 0x10 * n;
    in.mqd = 0x40'0000;
    in.mqd_size = userq::kMqdComputeBytes;
    uint32_t id = 0;
    CHECK(queues->create(in, false, &id) == 0);
    return id;
  }
  uint32_t bo() {
    namespace f = d::drm_amdgpu_gem_create;
    Args<f::kSize> a;
    a.put(f::in_bo_size, 4096);
    a.put(f::in_domains, d::kAmdgpuGemDomainGtt);
    CHECK(gem->gem_create(a.v()) == 0);
    return static_cast<uint32_t>(a.get(f::out_handle));
  }
  AmdCoreReservation& resv(uint32_t handle) { return gem->lookup(handle)->reservation(); }
  uint64_t put(const void* data, size_t bytes) {
    const uint64_t at = (user_next + 7) & ~uint64_t{7};
    CHECK(fp.copy_to_user(at, ConstByteView(static_cast<const uint8_t*>(data), bytes)));
    user_next = at + bytes;
    return at;
  }
  uint64_t put32(const std::vector<uint32_t>& v) { return v.empty() ? 0 : put(v.data(), v.size() * 4); }
  uint64_t put64(const std::vector<uint64_t>& v) { return v.empty() ? 0 : put(v.data(), v.size() * 8); }
  void reach(uint32_t queue_id, uint64_t value) {
    __atomic_store_n(&seq_memory[queues->queue(queue_id)->fence_slot().index], value, __ATOMIC_RELEASE);
    (void)qdev->on_end_of_pipe(queues->queue(queue_id)->doorbell_index());
  }

  struct SignalReq {
    uint32_t queue = 0;
    std::vector<uint32_t> syncobjs, reads, writes;
    std::vector<uint64_t> points;
  };
  int signal(const SignalReq& r) {
    namespace f = d::drm_amdgpu_userq_signal;
    Args<f::kSize> a;
    a.put(f::queue_id, r.queue);
    a.put(f::syncobj_handles, put32(r.syncobjs));
    a.put(f::num_syncobj_handles, r.syncobjs.size());
    a.put(f::syncobj_points, put64(r.points));
    a.put(f::bo_read_handles, put32(r.reads));
    a.put(f::num_bo_read_handles, r.reads.size());
    a.put(f::bo_write_handles, put32(r.writes));
    a.put(f::num_bo_write_handles, r.writes.size());
    return sync->signal_ioctl(a.v());
  }
  struct WaitReq {
    uint32_t waitq = 0;
    std::vector<uint32_t> syncobjs, timelines, reads, writes;
    std::vector<uint64_t> points;
    uint32_t num_fences = 0;
    uint64_t out = 0;   // 0: room is made in user memory
  };
  int wait(const WaitReq& r, uint32_t* num_fences, std::vector<std::pair<uint64_t, uint64_t>>* pairs = nullptr) {
    namespace f = d::drm_amdgpu_userq_wait;
    Args<f::kSize> a;
    a.put(f::waitq_id, r.waitq);
    a.put(f::syncobj_handles, put32(r.syncobjs));
    a.put(f::num_syncobj_handles, r.syncobjs.size());
    a.put(f::syncobj_timeline_handles, put32(r.timelines));
    a.put(f::syncobj_timeline_points, put64(r.points));
    a.put(f::num_syncobj_timeline_handles, r.timelines.size());
    a.put(f::bo_read_handles, put32(r.reads));
    a.put(f::num_bo_read_handles, r.reads.size());
    a.put(f::bo_write_handles, put32(r.writes));
    a.put(f::num_bo_write_handles, r.writes.size());
    a.put(f::num_fences, r.num_fences);
    uint64_t out = r.out;
    if (out == 0 && r.num_fences != 0) {
      std::vector<uint8_t> zero(uint64_t{r.num_fences} * 16, 0xEE);
      out = put(zero.data(), zero.size());
    }
    a.put(f::out_fences, out);
    const int result = sync->wait_ioctl(a.v());
    if (num_fences != nullptr) *num_fences = static_cast<uint32_t>(a.get(f::num_fences));
    if (pairs != nullptr && result == 0 && r.num_fences != 0) {
      pairs->clear();
      for (uint32_t i = 0; i < a.get(f::num_fences); ++i) {
        uint8_t pair[16] = {};
        CHECK(fp.copy_from_user(out + 16ull * i, ByteView(pair, 16)));
        pairs->emplace_back(uapi_get(ConstByteView(pair, 16), d::drm_amdgpu_userq_fence_info::va).value_or(0),
                            uapi_get(ConstByteView(pair, 16), d::drm_amdgpu_userq_fence_info::value).value_or(0));
      }
    }
    return result;
  }
  void reset_user() { user_next = fakeamdgem::FilePlatform::kUserBase; }
};

bool contains(const List<AmdFenceRef>& list, const AmdFenceRef& fence) {
  for (const AmdFenceRef& f : list.view())
    if (f.get() == fence.get()) return true;
  return false;
}

// --- SIGNAL -------------------------------------------------------------------------------------------------------------------------------

void test_disabled_and_short() {
  Env e(false);
  uint8_t s[56] = {}, w[72] = {};
  CHECK(e.sync->signal_ioctl(ByteView(s, 56)) == kEnotsupp && e.sync->wait_ioctl(ByteView(w, 72)) == kEnotsupp);
  Env on;
  CHECK(on.sync->signal_ioctl(ByteView(s, 55)) == kEinval && on.sync->wait_ioctl(ByteView(w, 71)) == kEinval);
}

void test_signal_checks() {
  Env e;
  const uint32_t q = e.queue(1);
  e.qp.set_wptr(1, 64);
  const uint32_t x = e.bo();
  e.sp.syncs.make(10);
  Env::SignalReq r;
  r.queue = q;
  // Handle counts: 65536 per direction passes, 65537 does not (checked before anything is copied).
  {
    namespace f = d::drm_amdgpu_userq_signal;
    Args<f::kSize> a;
    a.put(f::queue_id, q);
    a.put(f::num_bo_read_handles, 65537);
    CHECK(e.sync->signal_ioctl(a.v()) == kEinval);
    a.put(f::num_bo_read_handles, 0);
    a.put(f::num_bo_write_handles, 65537);
    CHECK(e.sync->signal_ioctl(a.v()) == kEinval);
    a.put(f::num_bo_write_handles, 65536);
    a.put(f::bo_write_handles, 0x1234);   // outside user memory
    CHECK(e.sync->signal_ioctl(a.v()) == kEfault);
    // Sync-object handles and points that cannot be copied.
    a.put(f::num_bo_write_handles, 0);
    a.put(f::num_syncobj_handles, 1);
    a.put(f::syncobj_handles, 0x1234);
    CHECK(e.sync->signal_ioctl(a.v()) == kEfault);
    const uint32_t ten = 10;
    a.put(f::syncobj_handles, e.put(&ten, 4));
    a.put(f::syncobj_points, 0x1234);
    CHECK(e.sync->signal_ioctl(a.v()) == kEfault);
    // A count of 0 never copies.
    a.put(f::num_syncobj_handles, 0);
    a.put(f::syncobj_handles, 0x1234);
    CHECK(e.sync->signal_ioctl(a.v()) == 0);
  }
  CHECK(e.queues->last_fence(q));
  // Unknown sync object, buffer, queue; no sync-object layer.
  r.syncobjs = {11};
  CHECK(e.signal(r) == kEnoent);
  r.syncobjs = {10};
  e.sp.have_syncs = false;
  CHECK(e.signal(r) == kEnoent);
  e.sp.have_syncs = true;
  r.reads = {x, 99};
  CHECK(e.signal(r) == kEnoent);
  r.reads = {x};
  r.writes = {98};
  CHECK(e.signal(r) == kEnoent);
  r.writes = {x};
  r.queue = 7;
  CHECK(e.signal(r) == kEnoent);
  // A sync object that does not exist comes before an unknown buffer and an unknown queue.
  r.syncobjs = {12};
  r.reads = {97};
  CHECK(e.signal(r) == kEnoent && e.sp.syncs.objects.count(12) == 0);
  // The write pointer cannot be read: nothing is published.
  const uint32_t q2 = e.queue(2);
  r = Env::SignalReq();
  r.queue = q2;
  r.syncobjs = {10};
  r.writes = {x};
  CHECK(e.signal(r) == kEinval && e.resv(x).count() == 0 && !e.sp.syncs.objects[10].fence);
  CHECK(e.queues->held(q) == 0);
}

void test_signal_publishes() {
  Env e;
  const uint32_t q = e.queue(1);
  const uint32_t x = e.bo(), y = e.bo();
  e.sp.syncs.make(10);
  e.sp.syncs.make(11);
  e.qp.set_wptr(1, 256);
  Env::SignalReq r;
  r.queue = q;
  r.syncobjs = {10, 11};
  r.points = {0, 7};
  r.reads = {x};
  r.writes = {y};
  CHECK(e.signal(r) == 0);
  const AmdFenceRef fence = e.queues->last_fence(q);
  CHECK(fence && !fence->signaled() && fence->user_queue_value() == 256 &&
        fence->user_queue_slot()->va() == e.queues->queue(q)->fence_slot().va);
  // The read buffer: a READ fence (what a later writer waits for, not a later reader); the write buffer: a WRITE fence.
  List<AmdFenceRef> got(e.arena);
  CHECK(e.resv(x).collect(FenceUsage::kRead, got) && contains(got, fence));
  got.clear();
  CHECK(e.resv(x).collect(FenceUsage::kWrite, got) && !contains(got, fence));
  got.clear();
  CHECK(e.resv(y).collect(FenceUsage::kWrite, got) && contains(got, fence));
  // CS's implicit synchronization sees it as a kernel fence even with EXPLICIT_SYNC.
  got.clear();
  CHECK(e.resv(y).collect_for_submission(0x77, true, got) && contains(got, fence));
  // Sync object 10 replaced, 11 got point 7.
  CHECK(e.sp.syncs.objects[10].fence.get() == fence.get() && e.sp.syncs.objects[11].points[7].get() == fence.get() &&
        !e.sp.syncs.objects[11].fence);
  // Without points every object is replaced.
  e.qp.set_wptr(1, 300);
  r.points.clear();
  r.reads.clear();
  r.writes.clear();
  CHECK(e.signal(r) == 0);
  const AmdFenceRef second = e.queues->last_fence(q);
  CHECK(second.get() != fence.get() && e.sp.syncs.objects[11].fence.get() == second.get());
  // A sync-object layer that refuses the fence is reported.
  e.sp.syncs.signal_error = kEnomem;
  CHECK(e.signal(r) == kEnomem);
  e.sp.syncs.signal_error = 0;
  // The fences signal with the queue.
  e.reach(q, 256);
  CHECK(fence->signaled() && !second->signaled() && e.resv(x).idle(FenceUsage::kBookkeep) && e.resv(y).idle(FenceUsage::kBookkeep));
  e.reach(q, 300);
  CHECK(second->signaled() && second->error() == 0);
}

// --- WAIT ---------------------------------------------------------------------------------------------------------------------------------

void test_wait_count_and_pairs() {
  Env e;
  const uint32_t a = e.queue(1), b = e.queue(2), w = e.queue(3);
  const uint32_t x = e.bo(), y = e.bo();
  e.sp.syncs.make(10);   // A's fence
  e.sp.syncs.make(20);   // timeline: A's newer fence at point 3, B's at point 5
  // A signals at 40 into X (write) and sync object 10; then at 80 into timeline point 3; B at 9 into point 5.
  e.qp.set_wptr(1, 40);
  Env::SignalReq s;
  s.queue = a;
  s.syncobjs = {10};
  s.writes = {x};
  CHECK(e.signal(s) == 0);
  const AmdFenceRef a40 = e.queues->last_fence(a);
  e.qp.set_wptr(1, 80);
  s = Env::SignalReq();
  s.queue = a;
  s.syncobjs = {20};
  s.points = {3};
  CHECK(e.signal(s) == 0);
  const AmdFenceRef a80 = e.queues->last_fence(a);
  e.qp.set_wptr(2, 9);
  s.queue = b;
  s.points = {5};
  CHECK(e.signal(s) == 0);
  const AmdFenceRef b9 = e.queues->last_fence(b);
  // Y holds a kernel fence (a move) that is not a user-queue fence.
  const AmdFenceRef move = AmdFenceRef::make(e.arena);
  CHECK(e.resv(y).add(move, FenceUsage::kKernel));

  // Count mode: timeline 3 and 5 (2), sync object 10 (1), X read (a40) and Y read (move) and Y write (move): 6.
  Env::WaitReq r;
  r.waitq = w;
  r.timelines = {20, 20};
  r.points = {3, 5};
  r.syncobjs = {10};
  r.reads = {x, y};
  r.writes = {y};
  uint32_t n = 0;
  CHECK(e.wait(r, &n) == 0 && n == 6 && e.sp.waited.empty() && e.queues->held(w) == 0);
  // The waiting queue is not looked at when only counting.
  r.waitq = 99;
  CHECK(e.wait(r, &n) == 0 && n == 6);
  // A point or object without a fence waits for one: ETIME, or the interruption.
  r.points = {3, 9};
  CHECK(e.wait(r, &n) == kEtimeErr);
  e.sp.syncs.make(30);
  r.points = {3, 5};
  r.syncobjs = {30};
  e.sp.syncs.submit_error = kErestartsys;
  CHECK(e.wait(r, &n) == kErestartsys);
  e.sp.syncs.submit_error = 0;
  r.syncobjs = {31};
  CHECK(e.wait(r, &n) == kEnoent);
  r.syncobjs = {10};

  // The pairs: the newest of A (80) and B's (9), in queue order; the move is waited for; W keeps A's and B's slots.
  r.waitq = w;
  r.num_fences = 6;
  std::vector<std::pair<uint64_t, uint64_t>> pairs;
  CHECK(e.wait(r, &n, &pairs) == 0 && n == 2 && pairs.size() == 2);
  const uint64_t va_a = e.queues->queue(a)->fence_slot().va, va_b = e.queues->queue(b)->fence_slot().va;
  CHECK(pairs[0] == std::make_pair(va_a, uint64_t{80}) && pairs[1] == std::make_pair(va_b, uint64_t{9}));
  CHECK(move->signaled() && e.sp.waited.size() == 1 && e.sp.waited[0] == move.get());
  CHECK(e.queues->held(w) == 2);
  // Asked again: still one entry per slot until W signals.
  CHECK(e.wait(r, &n, &pairs) == 0 && n == 2 && e.queues->held(w) == 2);
  // W signals (wptr 5) and gets there: the slots go.
  e.qp.set_wptr(3, 5);
  s = Env::SignalReq();
  s.queue = w;
  CHECK(e.signal(s) == 0);
  e.reach(w, 5);
  CHECK(e.queues->held(w) == 0);

  // An unknown waiting queue is EINVAL, after the fences were gathered but before any is waited for.
  const AmdFenceRef move2 = AmdFenceRef::make(e.arena);
  CHECK(e.resv(y).add(move2, FenceUsage::kKernel));
  e.sp.waited.clear();
  r.waitq = 99;
  CHECK(e.wait(r, &n) == kEinval && e.sp.waited.empty() && !move2->signaled());
  // Interrupted while waiting for it.
  r.waitq = w;
  e.sp.interrupt_after = 0;
  CHECK(e.wait(r, &n) == kErestartsys && !move2->signaled());
  e.sp.interrupt_after = -1;
  // The pairs cannot be copied out: EFAULT, num_fences already set.
  r.out = 0x1234;
  CHECK(e.wait(r, &n) == kEfault && n == 2);
  r.out = 0;

  // Too little room: one slot; the fences after the first are waited for as they are found (here, B's).
  e.sp.waited.clear();
  r.num_fences = 1;
  r.reads.clear();
  r.writes.clear();
  r.syncobjs.clear();
  CHECK(e.wait(r, &n, &pairs) == 0 && n == 1 && pairs.size() == 1 && pairs[0] == std::make_pair(va_a, uint64_t{80}));
  CHECK(e.sp.waited.size() == 1 && e.sp.waited[0] == b9.get());
  // Signalled user-queue fences are still handed out (the queue sees they are done at once).
  CHECK(a40->signaled() == false && a80->signaled() == false);
  e.reach(a, 80);
  r.num_fences = 4;
  CHECK(e.wait(r, &n, &pairs) == 0 && n == 2 && pairs[0] == std::make_pair(va_a, uint64_t{80}));
  // No fences at all: num_fences 0 and nothing copied (even to an address that would fault).
  Env::WaitReq none;
  none.waitq = w;
  none.num_fences = 3;
  none.out = 0x1234;
  CHECK(e.wait(none, &n) == 0 && n == 0);
}

void test_wait_copy_faults_and_cap() {
  Env e;
  const uint32_t w = e.queue(1);
  namespace f = d::drm_amdgpu_userq_wait;
  Args<f::kSize> a;
  a.put(f::waitq_id, w);
  a.put(f::num_bo_read_handles, 65537);
  CHECK(e.sync->wait_ioctl(a.v()) == kEinval);
  a.put(f::num_bo_read_handles, 0);
  a.put(f::num_bo_write_handles, 65537);
  CHECK(e.sync->wait_ioctl(a.v()) == kEinval);
  a.put(f::num_bo_write_handles, 0);
  a.put(f::num_syncobj_handles, 1);
  a.put(f::syncobj_handles, 0x1234);
  CHECK(e.sync->wait_ioctl(a.v()) == kEfault);
  a.put(f::num_syncobj_handles, 0);
  a.put(f::num_syncobj_timeline_handles, 1);
  a.put(f::syncobj_timeline_handles, 0x1234);
  CHECK(e.sync->wait_ioctl(a.v()) == kEfault);
  const uint32_t one = 1;
  a.put(f::syncobj_timeline_handles, e.put(&one, 4));
  a.put(f::syncobj_timeline_points, 0x1234);
  CHECK(e.sync->wait_ioctl(a.v()) == kEfault);
  a.put(f::num_syncobj_timeline_handles, 0);
  a.put(f::num_bo_read_handles, 1);
  a.put(f::bo_read_handles, 0x1234);
  CHECK(e.sync->wait_ioctl(a.v()) == kEfault);
  a.put(f::bo_read_handles, e.put(&one, 4));
  CHECK(e.sync->wait_ioctl(a.v()) == kEnoent);   // handle 1 does not exist yet

  // The count is capped at 65535: one buffer with an unsignalled fence, listed 65536 times for reading and for writing.
  const uint32_t x = e.bo();
  const AmdFenceRef busy = AmdFenceRef::make(e.arena);
  CHECK(e.resv(x).add(busy, FenceUsage::kWrite));
  e.fp.user.resize(1u << 20);
  e.reset_user();
  std::vector<uint32_t> many(65536, x);
  const uint64_t list = e.put(many.data(), many.size() * 4);
  a.put(f::num_bo_read_handles, 65536);
  a.put(f::bo_read_handles, list);
  a.put(f::num_bo_write_handles, 65536);
  a.put(f::bo_write_handles, list);
  a.put(f::num_fences, 0);
  CHECK(e.sync->wait_ioctl(a.v()) == 0 && a.get(f::num_fences) == 65535);
  // Listed once for each: 2.
  a.put(f::num_bo_read_handles, 1);
  a.put(f::num_bo_write_handles, 1);
  a.put(f::num_fences, 0);
  CHECK(e.sync->wait_ioctl(a.v()) == 0 && a.get(f::num_fences) == 2);
  // The same fence twice is waited for (once found, the second time already signalled).
  a.put(f::num_fences, 2);
  a.put(f::out_fences, e.put(many.data(), 32));
  CHECK(e.sync->wait_ioctl(a.v()) == 0 && a.get(f::num_fences) == 0 && busy->signaled());
}

// Random bit flips of both arguments: every result is one of the ioctls' errnos and nothing leaks (ASan) or hangs.
void test_bit_flips() {
  Env e;
  const uint32_t q = e.queue(1), w = e.queue(2);
  e.qp.set_wptr(1, 10);
  const uint32_t x = e.bo();
  e.sp.syncs.make(1);
  e.sp.syncs.make(2);
  std::mt19937_64 rng(7);
  const std::vector<int> allowed = {0, kEinval, kEfault, kEnoent, kEnomem, kEtimeErr};
  for (int round = 0; round < 3000; ++round) {
    e.reset_user();
    const uint32_t handles[4] = {1, 2, x, w};
    const uint64_t points[4] = {0, 3, 0, 1};
    const uint64_t h = e.put(handles, sizeof(handles));
    const uint64_t p = e.put(points, sizeof(points));
    const uint64_t out = e.put(std::vector<uint8_t>(256, 0).data(), 256);
    if (round % 2 == 0) {
      namespace f = d::drm_amdgpu_userq_signal;
      Args<f::kSize> a;
      a.put(f::queue_id, q);
      a.put(f::syncobj_handles, h);
      a.put(f::num_syncobj_handles, 2);
      a.put(f::syncobj_points, p);
      a.put(f::bo_read_handles, h + 8);
      a.put(f::num_bo_read_handles, 1);
      a.put(f::bo_write_handles, h + 8);
      a.put(f::num_bo_write_handles, 1);
      const uint32_t bit = static_cast<uint32_t>(rng() % (f::kSize * 8));
      a.b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const int r = e.sync->signal_ioctl(a.v());
      bool ok = false;
      for (int v : allowed) ok |= r == v;
      CHECK(ok);
    } else {
      namespace f = d::drm_amdgpu_userq_wait;
      Args<f::kSize> a;
      a.put(f::waitq_id, w);
      a.put(f::syncobj_handles, h);
      a.put(f::num_syncobj_handles, 1);
      a.put(f::syncobj_timeline_handles, h + 4);
      a.put(f::syncobj_timeline_points, p + 8);
      a.put(f::num_syncobj_timeline_handles, 1);
      a.put(f::bo_read_handles, h + 8);
      a.put(f::num_bo_read_handles, 1);
      a.put(f::num_fences, round % 4 == 1 ? 0 : 8);
      a.put(f::out_fences, out);
      const uint32_t bit = static_cast<uint32_t>(rng() % (f::kSize * 8));
      a.b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const int r = e.sync->wait_ioctl(a.v());
      bool ok = false;
      for (int v : allowed) ok |= r == v;
      CHECK(ok);
      CHECK(r != 0 || a.get(f::num_fences) <= 65535);
    }
    // The queue keeps up now and then, so the reservations do not grow without end.
    if (round % 16 == 0) e.reach(q, ~0ull >> 1);
  }
}

// Two queues signalling into one buffer and its sync object while two others wait on them and the "CP" completes fences.
void test_threads() {
  Env e;
  const uint32_t q1 = e.queue(1), q2 = e.queue(2), w1 = e.queue(3), w2 = e.queue(4);
  const uint32_t x = e.bo();
  e.sp.syncs.make(1);
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::mutex user_lock;   // the shared user-memory cursor of the test environment
  auto signaller = [&](uint32_t q, uint32_t n) {
    for (uint64_t i = 1; i <= 400; ++i) {
      e.qp.set_wptr(n, i);
      Env::SignalReq r;
      r.queue = q;
      r.syncobjs = {1};
      r.writes = {x};
      int result;
      {
        std::lock_guard<std::mutex> g(user_lock);
        e.reset_user();
        result = e.signal(r);
      }
      if (result != 0) ++errors;
    }
  };
  auto waiter = [&](uint32_t q) {
    while (!stop.load()) {
      Env::WaitReq r;
      r.waitq = q;
      r.syncobjs = {1};
      r.reads = {x};
      r.num_fences = 8;
      uint32_t n = 0;
      std::vector<std::pair<uint64_t, uint64_t>> pairs;
      int result;
      {
        std::lock_guard<std::mutex> g(user_lock);
        e.reset_user();
        e.user_next += 4096 * (q % 4);
        result = e.wait(r, &n, &pairs);
      }
      if (result != 0 || n > 2) ++errors;
    }
  };
  // The sync object has a fence before anyone waits for it (else WAIT would time out waiting for a submission).
  e.qp.set_wptr(1, 0);
  {
    Env::SignalReq first;
    first.queue = q1;
    first.syncobjs = {1};
    CHECK(e.signal(first) == 0);
  }
  std::thread cp([&] {
    uint64_t v = 0;
    while (!stop.load()) {
      ++v;
      e.reach(q1, v);
      e.reach(q2, v);
      e.reach(w1, v);
      e.reach(w2, v);
    }
  });
  std::thread s1(signaller, q1, 1), s2(signaller, q2, 2), t1(waiter, w1), t2(waiter, w2);
  s1.join();
  s2.join();
  stop = true;
  t1.join();
  t2.join();
  cp.join();
  CHECK(errors.load() == 0);
}

}  // namespace

int main() {
  test_disabled_and_short();
  test_signal_checks();
  test_signal_publishes();
  test_wait_count_and_pairs();
  test_wait_copy_faults_and_cap();
  test_bit_flips();
  test_threads();
  if (g_failed) {
    printf("AmdCoreUserqSyncTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreUserqSyncTest: all passed\n");
  return 0;
}

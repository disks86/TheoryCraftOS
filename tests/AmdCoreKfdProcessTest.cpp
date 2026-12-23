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

// Host test of one KFD process (AmdgpuCore.md 17.2.1, 17.2.3, 17.2.4): ACQUIRE_VM (same and other file, failures, the file
// references), the binding rule (ENODEV before ACQUIRE_VM, runtime PM taken once), ALLOC/FREE with the handle indices, the VRAM
// usage, the doorbell and MMIO offsets, the signal page; MAP/UNMAP with n_success and resuming, the TLB flush rules and their order;
// AVAILABLE_MEMORY's alignment; SET_MEMORY_POLICY, SET_SCRATCH_BACKING_VA, GET_TILE_CONFIG, SET_TRAP_HANDLER, GET_CLOCK_COUNTERS;
// the queue ioctls (UPDATE_QUEUE rules, SET_CU_MASK cut to 1024 bits, GET_QUEUE_WAVE_STATE, ALLOC_QUEUE_GWS with every rule); every
// ioctl with a short buffer, bit flips of every byte of a MAP request, allocation failure, and ioctls from several threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdProcess.hpp"

using namespace hardware::amd_core;
namespace kfd = hardware::amd_core::uapi::kfd;
using namespace hardware::amd_core::uapi_err;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ByteView bv(std::vector<uint8_t>& b) { return ByteView(b.data(), b.size()); }
void put(std::vector<uint8_t>& b, size_t at, uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t get(const std::vector<uint8_t>& b, size_t at, int bytes) {
  uint64_t v = 0;
  for (int i = 0; i < bytes; ++i) v |= uint64_t{b[at + i]} << (8 * i);
  return v;
}

constexpr uint64_t kUserBase = 0x100000;
constexpr uint32_t kGpuA = 0x1111, kGpuB = 0x2222, kGpuC = 0x3333;

struct Platform final : IKfdProcessPlatform {
  std::mutex m;
  std::vector<uint8_t> user = std::vector<uint8_t>(0x10000);
  std::vector<std::string> log;
  int open_files = 0;
  int init_vm_result = 0, runtime_result = 0, create_result = 0, free_result = 0, sync_result = 0, dma_unmap_result = 0;
  int add_gws_result = 0, remove_gws_result = 0;
  uint32_t fail_map_gpu = 0, fail_unmap_gpu = 0;
  uint64_t doorbells = 0x7000, available = 0, next_memory = 100, freed_bytes = 0;
  bool cache_ok = true;
  KfdMemoryRequest last_request;
  KfdCachePolicy last_policy;
  uint32_t tiles[4] = {1, 2, 3, 4};
  uint32_t macros[2] = {9, 8};
  uint64_t removed_gws = 0;
  int runtime_calls = 0;

  void add(const std::string& s) { std::lock_guard<std::mutex> l(m); log.push_back(s); }
  bool in_user(uint64_t address, uint64_t size) const {
    return address >= kUserBase && size <= user.size() && address - kUserBase <= user.size() - size;
  }
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (!in_user(address, out.size())) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = user[address - kUserBase + i];
    return true;
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    if (!in_user(address, in.size())) return false;
    for (uint64_t i = 0; i < in.size(); ++i) user[address - kUserBase + i] = in[i];
    return true;
  }
  Optional<uint64_t> get_file(uint32_t fd) override {
    if (fd >= 100) return {};
    std::lock_guard<std::mutex> l(m);
    ++open_files;
    return uint64_t{fd} + 1000;
  }
  void put_file(uint64_t) override { std::lock_guard<std::mutex> l(m); --open_files; }
  int init_vm(uint32_t, uint64_t) override { return init_vm_result; }
  int runtime_get(uint32_t) override { std::lock_guard<std::mutex> l(m); ++runtime_calls; return runtime_result; }
  uint64_t process_doorbells(uint32_t) override { return doorbells; }
  int create_memory(const KfdMemoryRequest& request, KfdMemoryCreated* out) override {
    std::lock_guard<std::mutex> l(m);
    last_request = request;
    if (create_result != 0) return create_result;
    out->memory = next_memory++;
    out->mmap_offset = 0xABC000;
    return 0;
  }
  int free_memory(uint32_t, uint64_t memory, uint64_t* vram_freed) override {
    add("free " + std::to_string(memory));
    *vram_freed = freed_bytes;
    return free_result;
  }
  int map_memory(uint32_t gpu_id, uint64_t) override {
    add("map " + std::to_string(gpu_id));
    return gpu_id == fail_map_gpu ? kEnomem : 0;
  }
  int unmap_memory(uint32_t gpu_id, uint64_t) override {
    add("unmap " + std::to_string(gpu_id));
    return gpu_id == fail_unmap_gpu ? kEinval : 0;
  }
  int sync_memory(uint32_t, uint64_t) override { add("sync"); return sync_result; }
  void flush_tlb(uint32_t gpu_id) override { add("flush " + std::to_string(gpu_id)); }
  int dma_unmap(uint32_t gpu_id, uint64_t) override { add("dma " + std::to_string(gpu_id)); return dma_unmap_result; }
  void wait_reset_complete() override { add("reset-wait"); }
  uint64_t available_memory(uint32_t) override { return available; }
  bool set_cache_policy(uint32_t, const KfdCachePolicy& policy) override { last_policy = policy; return cache_ok; }
  void set_scratch_backing(uint32_t gpu_id, uint64_t va) override { add("scratch " + std::to_string(gpu_id) + " " + std::to_string(va)); }
  void set_trap_handler(uint32_t gpu_id, uint64_t, uint64_t) override { add("trap " + std::to_string(gpu_id)); }
  void tile_config(uint32_t, KfdTileConfig* out) override {
    out->tile_config = ArrayView<const uint32_t>(tiles, 4);
    out->macro_tile_config = ArrayView<const uint32_t>(macros, 2);
    out->gb_addr_config = 0x22011003;
    out->num_banks = 16;
    out->num_ranks = 2;
  }
  uint64_t gpu_clock_counter(uint32_t) override { return 777; }
  uint64_t raw_monotonic_ns() override { return 123456789; }
  uint64_t boot_time_ns() override { return 987654321; }
  int add_gws(uint32_t, uint64_t* gws_memory) override { *gws_memory = 0x6505; return add_gws_result; }
  int remove_gws(uint32_t, uint64_t gws_memory) override { removed_gws = gws_memory; return remove_gws_result; }
};

struct Queues final : IKfdQueues {
  uint32_t known_queue = 5, queue_gpu_id = kGpuA;
  KfdQueueUpdate last_update;
  std::vector<uint32_t> last_mask;
  uint32_t last_bits = 0;
  int result = 0;
  bool gws_attached = false;
  uint64_t gws_memory = 0;
  Optional<uint32_t> queue_gpu(uint32_t queue_id) override {
    if (queue_id != known_queue && queue_id != known_queue + 1) return {};
    return queue_gpu_id;
  }
  int destroy(uint32_t queue_id) override { return queue_id == known_queue ? result : kEinval; }
  int update(uint32_t, const KfdQueueUpdate& update) override { last_update = update; return result; }
  int set_cu_mask(uint32_t, ArrayView<const uint32_t> mask, uint32_t bits) override {
    last_mask.assign(mask.begin(), mask.end());
    last_bits = bits;
    return result;
  }
  int wave_state(uint32_t, uint64_t, uint32_t* ctl, uint32_t* save) override {
    *ctl = 0x300;
    *save = 0x5000;
    return result;
  }
  int set_gws(uint32_t, bool gws, uint64_t memory) override { gws_attached = gws; gws_memory = memory; return result; }
};

KfdProcessGpuInfo gpu_info(uint32_t id, IpVersion gc) {
  KfdProcessGpuInfo g;
  g.gpu_id = id;
  g.gc = gc;
  g.gws_size = 64;
  g.doorbell_slice_bytes = 0x2000;
  g.mmio_remap_bus_address = 0xFE000000;
  return g;
}

struct NoSvm final : IKfdSvmRanges {
  bool overlap = false;
  bool overlaps(uint64_t, uint64_t) override { return overlap; }
};

struct Fixture {
  drivertest::DmaArena arena;
  Platform platform;
  Queues queues;
  std::vector<KfdProcessGpuInfo> gpus;
  AmdCoreKfdProcess* process = nullptr;
  alignas(AmdCoreKfdProcess) unsigned char storage[sizeof(AmdCoreKfdProcess)];

  explicit Fixture(bool primary = true) {
    gpus.push_back(gpu_info(kGpuA, IpVersion{9, 4, 2}));
    gpus.push_back(gpu_info(kGpuB, IpVersion{11, 0, 0}));
    gpus.push_back(gpu_info(kGpuC, IpVersion{9, 0, 1}));
    process = new (storage) AmdCoreKfdProcess(arena, platform, queues,
                                              ArrayView<const KfdProcessGpuInfo>(gpus.data(), gpus.size()), primary);
  }
  ~Fixture() { process->~AmdCoreKfdProcess(); }
  AmdCoreKfdProcess& p() { return *process; }

  int acquire(uint32_t gpu_id, uint32_t fd = 3) {
    std::vector<uint8_t> a(8);
    put(a, 0, fd, 4);
    put(a, 4, gpu_id, 4);
    return p().ioctl_acquire_vm(bv(a));
  }
  int alloc(uint32_t gpu_id, uint64_t va, uint64_t size, uint32_t flags, uint64_t* handle = nullptr, uint64_t* offset = nullptr,
            uint64_t mmap_in = 0) {
    std::vector<uint8_t> a(40);
    put(a, 0, va, 8);
    put(a, 8, size, 8);
    put(a, 24, mmap_in, 8);
    put(a, 32, gpu_id, 4);
    put(a, 36, flags, 4);
    NoSvm svm;
    const int r = p().ioctl_alloc_memory(bv(a), svm);
    if (handle) *handle = get(a, 16, 8);
    if (offset) *offset = get(a, 24, 8);
    return r;
  }
  int free_handle(uint64_t handle) {
    std::vector<uint8_t> a(8);
    put(a, 0, handle, 8);
    return p().ioctl_free_memory(bv(a));
  }
  // MAP (map true) or UNMAP of `handle` on `ids` (written to user memory at kUserBase), starting at `n_success`.
  int map(bool do_map, uint64_t handle, const std::vector<uint32_t>& ids, uint32_t n_success, uint32_t* n_out = nullptr) {
    for (size_t i = 0; i < ids.size(); ++i) put(platform.user, i * 4, ids[i], 4);
    std::vector<uint8_t> a(24);
    put(a, 0, handle, 8);
    put(a, 8, kUserBase, 8);
    put(a, 16, ids.size(), 4);
    put(a, 20, n_success, 4);
    const int r = do_map ? p().ioctl_map_memory(bv(a)) : p().ioctl_unmap_memory(bv(a));
    if (n_out) *n_out = static_cast<uint32_t>(get(a, 20, 4));
    return r;
  }
};

constexpr uint32_t kVram = kfd::kKfdIocAllocMemFlagsVram, kGtt = kfd::kKfdIocAllocMemFlagsGtt;

void test_flush_rules() {
  CHECK(kfd_flush_tlb_after_unmap(IpVersion{9, 4, 2}, 0));
  CHECK(kfd_flush_tlb_after_unmap(IpVersion{11, 0, 0}, 0));
  CHECK(kfd_flush_tlb_after_unmap(IpVersion{9, 4, 0}, 0));
  CHECK(kfd_flush_tlb_after_unmap(IpVersion{9, 4, 1}, 18));
  CHECK(!kfd_flush_tlb_after_unmap(IpVersion{9, 4, 1}, 17));
  CHECK(!kfd_flush_tlb_after_unmap(IpVersion{9, 0, 1}, 99));
  CHECK(!kfd_flush_tlb_after_unmap(IpVersion{8, 0, 3}, 99));
  CHECK(kfd_gws_needs_memory(IpVersion{9, 0, 1}, false));
  CHECK(!kfd_gws_needs_memory(IpVersion{9, 0, 1}, true));
  CHECK(!kfd_gws_needs_memory(IpVersion{9, 4, 3}, false));
  CHECK(!kfd_gws_needs_memory(IpVersion{9, 4, 4}, false));
  CHECK(!kfd_gws_needs_memory(IpVersion{9, 5, 0}, false));
}

void test_acquire_vm() {
  Fixture f;
  CHECK(f.acquire(kGpuA, 200) == kEinval);   // not an open descriptor
  CHECK(f.platform.open_files == 0);
  CHECK(f.acquire(0x9999) == kEinval);       // unknown GPU: the reference is dropped
  CHECK(f.platform.open_files == 0);
  f.platform.init_vm_result = kEnomem;
  CHECK(f.acquire(kGpuA) == kEnomem);
  CHECK(f.platform.open_files == 0);
  CHECK(!f.p().gpu_state(kGpuA)->vm_acquired);
  f.platform.init_vm_result = 0;
  CHECK(f.acquire(kGpuA, 3) == 0);
  CHECK(f.platform.open_files == 1);         // kept by the GPU
  CHECK(f.p().gpu_state(kGpuA)->vm_acquired);
  CHECK(f.p().gpu_state(kGpuA)->drm_file == 1003);
  CHECK(f.acquire(kGpuA, 3) == 0);           // the same file again
  CHECK(f.platform.open_files == 1);
  CHECK(f.acquire(kGpuA, 4) == kEbusy);      // another file
  CHECK(f.platform.open_files == 1);
  CHECK(!f.p().gpu_state(0x9999).has_value());
}

void test_alloc_free() {
  Fixture f;
  uint64_t h = 0, off = 0;
  CHECK(f.alloc(kGpuA, 0x10000, 0x1000, kVram, &h) == kEnodev);   // no ACQUIRE_VM yet
  CHECK(f.platform.runtime_calls == 0);
  CHECK(f.acquire(kGpuA) == 0);
  f.platform.runtime_result = kEbusy;
  CHECK(f.alloc(kGpuA, 0x10000, 0x1000, kVram, &h) == kEbusy);
  CHECK(!f.p().gpu_state(kGpuA)->runtime_inuse);
  f.platform.runtime_result = 0;
  CHECK(f.alloc(kGpuA, 0x10000, 0x1000, kVram, &h, &off) == 0);
  CHECK(h == kfd_memory_handle(kGpuA, 0));
  CHECK(off == 0xABC000);
  CHECK(f.p().gpu_state(kGpuA)->runtime_inuse);
  CHECK(f.platform.runtime_calls == 2);   // the failed attempt and the first success, never again
  uint64_t h1 = 0, h2 = 0;
  CHECK(f.alloc(kGpuA, 0x20000, 0x1801, kVram | kfd::kKfdIocAllocMemFlagsAqlQueueMem, &h1) == 0);
  CHECK(f.alloc(kGpuA, 0x30000, 0x5000, kGtt, &h2) == 0);
  CHECK(f.platform.runtime_calls == 2);
  CHECK(h1 == kfd_memory_handle(kGpuA, 1));
  CHECK(h2 == kfd_memory_handle(kGpuA, 2));
  // VRAM usage: one page, then half of 0x1801 rounded up to a page; GTT does not count.
  CHECK(f.p().gpu_state(kGpuA)->vram_usage == 0x1000 + 0x1000);
  CHECK(f.p().memory_count() == 3);
  CHECK(*f.p().memory_of(h1) == 101);

  // Freeing the middle handle makes its index the next one.
  f.platform.freed_bytes = 0x1000;
  CHECK(f.free_handle(h1) == 0);
  CHECK(!f.p().memory_of(h1).has_value());
  CHECK(f.p().gpu_state(kGpuA)->vram_usage == 0x1000);
  CHECK(f.platform.log.size() == 2 && f.platform.log[0] == "reset-wait" && f.platform.log[1] == "free 101");
  uint64_t h3 = 0;
  CHECK(f.alloc(kGpuA, 0x40000, 0x1000, kGtt, &h3) == 0);
  CHECK(h3 == h1);
  // A free that fails keeps the handle; the freed bytes are still accounted, never below zero.
  f.platform.free_result = kEbusy;
  f.platform.freed_bytes = 0x100000;
  CHECK(f.free_handle(h) == kEbusy);
  CHECK(f.p().memory_of(h).has_value());
  CHECK(f.p().gpu_state(kGpuA)->vram_usage == 0);
  f.platform.free_result = 0;
  CHECK(f.free_handle(kfd_memory_handle(kGpuA, 77)) == kEinval);
  CHECK(f.free_handle(kfd_memory_handle(0x4444, 0)) == kEinval);
  // The signal page cannot be freed.
  f.p().set_signal_handle(h);
  CHECK(f.free_handle(h) == kEperm);

  // Doorbell and MMIO offsets.
  CHECK(f.alloc(kGpuA, 0x50000, 0x2000, kfd::kKfdIocAllocMemFlagsDoorbell, &h, &off) == 0);
  CHECK(f.platform.last_request.offset == 0x7000);
  CHECK(off == 0xABC000);
  f.platform.doorbells = 0;
  CHECK(f.alloc(kGpuA, 0x60000, 0x2000, kfd::kKfdIocAllocMemFlagsDoorbell) == kEnomem);
  CHECK(f.alloc(kGpuA, 0x60000, 0x1000, kfd::kKfdIocAllocMemFlagsDoorbell) == kEinval);   // not the slice
  CHECK(f.alloc(kGpuA, 0x70000, 0x1000, kfd::kKfdIocAllocMemFlagsMmioRemap, &h, &off) == 0);
  CHECK(f.platform.last_request.offset == 0xFE000000);
  CHECK(off == kfd_mmap_offset(KfdMmapType::kMmio, kGpuA));
  CHECK(f.alloc(kGpuA, 0x70000, 0x1000, kVram | kGtt) == kEinval);   // two memory types
  // The USERPTR address goes to the memory manager.
  CHECK(f.alloc(kGpuA, 0x80000, 0x1000, kfd::kKfdIocAllocMemFlagsUserptr, &h, nullptr, 0x7F0000) == 0);
  CHECK(f.platform.last_request.offset == 0x7F0000);
  // A failed allocation leaves nothing behind.
  const uint64_t before = f.p().memory_count();
  f.platform.create_result = kEnomem;
  CHECK(f.alloc(kGpuA, 0x90000, 0x1000, kGtt) == kEnomem);
  CHECK(f.p().memory_count() == before);
  f.platform.create_result = 0;
  // Unknown GPU, zero size, SVM overlap.
  CHECK(f.alloc(0x4444, 0x90000, 0x1000, kGtt) == kEinval);
  CHECK(f.alloc(kGpuA, 0x90000, 0, kGtt) == kEinval);
  {
    std::vector<uint8_t> a(40);
    put(a, 0, 0x90000, 8);
    put(a, 8, 0x1000, 8);
    put(a, 32, kGpuA, 4);
    put(a, 36, kGtt, 4);
    NoSvm svm;
    svm.overlap = true;
    CHECK(f.p().ioctl_alloc_memory(bv(a), svm) == kEaddrinuse);
  }
  // PUBLIC VRAM on a small BAR.
  {
    Fixture g;
    g.gpus[0].large_bar = false;
    g.process->~AmdCoreKfdProcess();
    g.process = new (g.storage) AmdCoreKfdProcess(g.arena, g.platform, g.queues,
                                                  ArrayView<const KfdProcessGpuInfo>(g.gpus.data(), g.gpus.size()));
    CHECK(g.acquire(kGpuA) == 0);
    CHECK(g.alloc(kGpuA, 0x10000, 0x1000, kVram | kfd::kKfdIocAllocMemFlagsPublic) == kEinval);
    CHECK(g.alloc(kGpuA, 0x10000, 0x1000, kVram) == 0);
  }
  // A secondary context may not allocate USERPTR memory.
  {
    Fixture g(false);
    CHECK(g.acquire(kGpuA) == 0);
    CHECK(g.alloc(kGpuA, 0x10000, 0x1000, kfd::kKfdIocAllocMemFlagsUserptr, nullptr, nullptr, 0x7F0000) == kEopnotsupp);
    CHECK(g.alloc(kGpuA, 0x10000, 0x1000, kGtt) == 0);
  }
  // A handle that cannot be stored: the memory is freed again and the answer is EFAULT.
  {
    Fixture g;
    CHECK(g.acquire(kGpuA) == 0);
    g.arena.fail_after(0);
    CHECK(g.alloc(kGpuA, 0x10000, 0x1000, kGtt) == kEfault);
    g.arena.clear_failures();
    CHECK(g.p().memory_count() == 0);
    CHECK(!g.platform.log.empty() && g.platform.log.back() == "free 100");
  }
}

void test_map_unmap() {
  Fixture f;
  CHECK(f.acquire(kGpuA) == 0);
  CHECK(f.acquire(kGpuB, 5) == 0);
  uint64_t h = 0;
  CHECK(f.alloc(kGpuA, 0x10000, 0x1000, kVram, &h) == 0);
  uint32_t n = 0;
  CHECK(f.map(true, h, {}, 0) == kEinval);
  CHECK(f.map(true, h, {kGpuA}, 2) == kEinval);
  {
    std::vector<uint8_t> a(24);
    put(a, 0, h, 8);
    put(a, 8, 0x10, 8);   // not user memory
    put(a, 16, 1, 4);
    CHECK(f.p().ioctl_map_memory(bv(a)) == kEfault);
    f.arena.fail_after(0);
    put(a, 8, kUserBase, 8);
    CHECK(f.p().ioctl_map_memory(bv(a)) == kEnomem);
    f.arena.clear_failures();
  }
  CHECK(f.map(true, kfd_memory_handle(0x4444, 0), {kGpuA}, 0) == kEinval);
  CHECK(f.map(true, kfd_memory_handle(kGpuA, 9), {kGpuA}, 0) == kEnomem);
  // The third GPU has no VM: the first two are mapped, n_success says so.
  f.platform.log.clear();
  CHECK(f.map(true, h, {kGpuA, kGpuB, kGpuC}, 0, &n) == kEnodev);
  CHECK(n == 2);
  CHECK(f.platform.log.size() == 2);
  CHECK(f.acquire(kGpuC, 6) == 0);
  // Resuming maps only the rest, then waits for the updates and flushes every GPU of the list.
  f.platform.log.clear();
  CHECK(f.map(true, h, {kGpuA, kGpuB, kGpuC}, 2, &n) == 0);
  CHECK(n == 3);
  const std::vector<std::string> want = {"map 13107", "sync", "flush 4369", "flush 8738", "flush 13107"};
  CHECK(f.platform.log == want);
  // A failed map stops there; an unknown peer is EINVAL.
  f.platform.fail_map_gpu = kGpuB;
  CHECK(f.map(true, h, {kGpuA, kGpuB, kGpuC}, 0, &n) == kEnomem);
  CHECK(n == 1);
  f.platform.fail_map_gpu = 0;
  CHECK(f.map(true, h, {kGpuA, 0x5555}, 0, &n) == kEinval);
  CHECK(n == 1);
  f.platform.sync_result = -4;   // EINTR
  CHECK(f.map(true, h, {kGpuA}, 0) == -4);
  f.platform.sync_result = 0;

  // UNMAP on GC 9.4.2 (the owner): sync, then flush and DMA unmap per GPU, in that order.
  f.platform.log.clear();
  CHECK(f.map(false, h, {kGpuA, kGpuB}, 0, &n) == 0);
  CHECK(n == 2);
  const std::vector<std::string> want_unmap = {"unmap 4369", "unmap 8738", "sync", "flush 4369", "dma 4369", "flush 8738", "dma 8738"};
  CHECK(f.platform.log == want_unmap);
  f.platform.fail_unmap_gpu = kGpuB;
  CHECK(f.map(false, h, {kGpuA, kGpuB}, 0, &n) == kEinval);
  CHECK(n == 1);
  f.platform.fail_unmap_gpu = 0;
  CHECK(f.map(false, h, {kGpuA, 0x5555}, 0, &n) == kEinval);
  CHECK(f.map(false, kfd_memory_handle(kGpuA, 9), {kGpuA}, 0) == kEnomem);
  f.platform.dma_unmap_result = kEfault;
  CHECK(f.map(false, h, {kGpuA}, 0) == kEfault);
  f.platform.dma_unmap_result = 0;
  // An owner on GC 9.0.1 (no flush after unmap): no sync, no flush, the DMA unmap only.
  uint64_t hc = 0;
  CHECK(f.alloc(kGpuC, 0x10000, 0x1000, kGtt, &hc) == 0);
  f.platform.log.clear();
  CHECK(f.map(false, hc, {kGpuC}, 0) == 0);
  const std::vector<std::string> want_no_flush = {"unmap 13107", "dma 13107"};
  CHECK(f.platform.log == want_no_flush);

  // Every bit of a MAP request flipped: the call either succeeds or returns an errno, and never touches outside its buffer.
  std::vector<uint8_t> base(24);
  put(base, 0, h, 8);
  put(base, 8, kUserBase, 8);
  put(base, 16, 2, 4);
  put(f.platform.user, 0, kGpuA, 4);
  put(f.platform.user, 4, kGpuB, 4);
  for (size_t bit = 0; bit < base.size() * 8; ++bit) {
    std::vector<uint8_t> a = base;
    a[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (bit / 8 == 18 || bit / 8 == 19) continue;   // n_devices in the millions: the copy's ENOMEM case above
    const int r = f.p().ioctl_map_memory(bv(a));
    CHECK(r <= 0);
  }
}

void test_settings() {
  Fixture f;
  std::vector<uint8_t> a(16);
  // AVAILABLE_MEMORY: 2 MiB alignment, or pages on an APU that prefers GTT.
  f.platform.available = 0x12345678;
  put(a, 8, kGpuA, 4);
  CHECK(f.p().ioctl_available_memory(bv(a)) == 0);
  CHECK(get(a, 0, 8) == 0x12200000);
  put(a, 8, 0x4444, 4);
  CHECK(f.p().ioctl_available_memory(bv(a)) == kEinval);
  {
    Fixture g;
    g.gpus[0].apu_prefer_gtt = true;
    g.process->~AmdCoreKfdProcess();
    g.process = new (g.storage) AmdCoreKfdProcess(g.arena, g.platform, g.queues,
                                                  ArrayView<const KfdProcessGpuInfo>(g.gpus.data(), g.gpus.size()));
    g.platform.available = 0x12345678;
    std::vector<uint8_t> b(16);
    put(b, 8, kGpuA, 4);
    CHECK(g.p().ioctl_available_memory(bv(b)) == 0);
    CHECK(get(b, 0, 8) == 0x12345000);
  }

  // SET_MEMORY_POLICY.
  std::vector<uint8_t> mp(32);
  put(mp, 0, 0x40000000, 8);
  put(mp, 8, 0x10000, 8);
  put(mp, 16, kGpuA, 4);
  put(mp, 20, 2, 4);
  CHECK(f.p().ioctl_set_memory_policy(bv(mp)) == kEinval);
  put(mp, 20, 1, 4);
  put(mp, 24, 7, 4);
  CHECK(f.p().ioctl_set_memory_policy(bv(mp)) == kEinval);
  put(mp, 24, 0, 4);
  put(mp, 28, 1, 4);
  CHECK(f.p().ioctl_set_memory_policy(bv(mp)) == kEsrch);   // not bound (no VM)
  CHECK(f.acquire(kGpuA) == 0);
  CHECK(f.p().ioctl_set_memory_policy(bv(mp)) == 0);
  CHECK(f.platform.last_policy.default_policy == 1 && f.platform.last_policy.alternate_policy == 0);
  CHECK(f.platform.last_policy.alternate_aperture_base == 0x40000000 && f.platform.last_policy.alternate_aperture_size == 0x10000);
  CHECK(f.platform.last_policy.misc_process_flag == kfd::kKfdProcFlagMfmaHighPrecision);
  f.platform.cache_ok = false;
  CHECK(f.p().ioctl_set_memory_policy(bv(mp)) == kEinval);
  put(mp, 16, 0x4444, 4);
  CHECK(f.p().ioctl_set_memory_policy(bv(mp)) == kEinval);

  // SET_SCRATCH_BACKING_VA: the bind errno itself (ENODEV), then stored and programmed.
  std::vector<uint8_t> sc(16);
  put(sc, 0, 0x7000000, 8);
  put(sc, 8, kGpuB, 4);
  CHECK(f.p().ioctl_set_scratch_backing_va(bv(sc)) == kEnodev);
  put(sc, 8, kGpuA, 4);
  f.platform.log.clear();
  CHECK(f.p().ioctl_set_scratch_backing_va(bv(sc)) == 0);
  CHECK(f.p().gpu_state(kGpuA)->scratch_backing_va == 0x7000000);
  CHECK(f.platform.log.size() == 1 && f.platform.log[0] == "scratch 4369 117440512");
  put(sc, 8, 0x4444, 4);
  CHECK(f.p().ioctl_set_scratch_backing_va(bv(sc)) == kEinval);

  // SET_TRAP_HANDLER: ESRCH when the binding fails.
  std::vector<uint8_t> th(24);
  put(th, 0, 0x1000, 8);
  put(th, 8, 0x2000, 8);
  put(th, 16, kGpuB, 4);
  CHECK(f.p().ioctl_set_trap_handler(bv(th)) == kEsrch);
  put(th, 16, kGpuA, 4);
  CHECK(f.p().ioctl_set_trap_handler(bv(th)) == 0);
  CHECK(f.p().gpu_state(kGpuA)->tba == 0x1000 && f.p().gpu_state(kGpuA)->tma == 0x2000);
  put(th, 16, 0x4444, 4);
  CHECK(f.p().ioctl_set_trap_handler(bv(th)) == kEinval);

  // GET_CLOCK_COUNTERS: a node without a GPU reads 0 and still succeeds.
  std::vector<uint8_t> cc(40);
  put(cc, 32, kGpuA, 4);
  CHECK(f.p().ioctl_get_clock_counters(bv(cc)) == 0);
  CHECK(get(cc, 0, 8) == 777 && get(cc, 8, 8) == 123456789 && get(cc, 16, 8) == 987654321 && get(cc, 24, 8) == 1000000000);
  put(cc, 32, 0, 4);
  CHECK(f.p().ioctl_get_clock_counters(bv(cc)) == 0);
  CHECK(get(cc, 0, 8) == 0 && get(cc, 24, 8) == 1000000000);

  // GET_TILE_CONFIG: the counts lowered to the device's, the tables copied, EFAULT with the count cleared.
  std::vector<uint8_t> tc(40);
  put(tc, 0, kUserBase + 0x100, 8);
  put(tc, 8, kUserBase + 0x200, 8);
  put(tc, 16, 10, 4);
  put(tc, 20, 1, 4);
  put(tc, 24, kGpuA, 4);
  CHECK(f.p().ioctl_get_tile_config(bv(tc)) == 0);
  CHECK(get(tc, 16, 4) == 4 && get(tc, 20, 4) == 1);
  CHECK(get(tc, 28, 4) == 0x22011003 && get(tc, 32, 4) == 16 && get(tc, 36, 4) == 2);
  CHECK(get(f.platform.user, 0x100, 4) == 1 && get(f.platform.user, 0x10C, 4) == 4);
  CHECK(get(f.platform.user, 0x200, 4) == 9 && get(f.platform.user, 0x204, 4) == 0);   // only one macro entry asked for
  put(tc, 16, 2, 4);
  put(tc, 8, 0x10, 8);   // bad macro pointer
  put(tc, 20, 2, 4);
  CHECK(f.p().ioctl_get_tile_config(bv(tc)) == kEfault);
  CHECK(get(tc, 16, 4) == 2 && get(tc, 20, 4) == 0);
  put(tc, 0, 0x10, 8);
  CHECK(f.p().ioctl_get_tile_config(bv(tc)) == kEfault);
  CHECK(get(tc, 16, 4) == 0);
  put(tc, 16, 0, 4);
  put(tc, 20, 0, 4);
  CHECK(f.p().ioctl_get_tile_config(bv(tc)) == 0);   // nothing asked: no copy, so no fault
  put(tc, 24, 0x4444, 4);
  CHECK(f.p().ioctl_get_tile_config(bv(tc)) == kEinval);
}

void test_queues() {
  Fixture f;
  std::vector<uint8_t> d(8);
  put(d, 0, 5, 4);
  CHECK(f.p().ioctl_destroy_queue(bv(d)) == 0);
  put(d, 0, 9, 4);
  CHECK(f.p().ioctl_destroy_queue(bv(d)) == kEinval);

  // UPDATE_QUEUE.
  std::vector<uint8_t> u(24);
  const uint64_t limit = 0x800000000000ull;
  put(u, 0, 0x10000, 8);
  put(u, 8, 5, 4);
  put(u, 12, 256, 4);
  put(u, 16, 0x0365, 4);   // 101 percent
  CHECK(f.p().ioctl_update_queue(bv(u), limit) == kEinval);
  put(u, 16, 0x0364, 4);
  put(u, 20, 16, 4);
  CHECK(f.p().ioctl_update_queue(bv(u), limit) == kEinval);
  put(u, 20, 15, 4);
  put(u, 0, limit - 4, 8);
  CHECK(f.p().ioctl_update_queue(bv(u), limit) == kEfault);
  put(u, 0, 0x10000, 8);
  put(u, 12, 3000, 4);
  CHECK(f.p().ioctl_update_queue(bv(u), limit) == kEinval);
  put(u, 12, 256, 4);
  CHECK(f.p().ioctl_update_queue(bv(u), limit) == 0);
  CHECK(f.queues.last_update.ring_size == 1024 && f.queues.last_update.percentage == 100 && f.queues.last_update.target_xcc == 3);
  CHECK(f.queues.last_update.priority == 15 && f.queues.last_update.ring_address == 0x10000);
  put(u, 0, 0, 8);   // no ring: no address check
  put(u, 12, 0, 4);
  CHECK(f.p().ioctl_update_queue(bv(u), limit) == 0);
  CHECK(f.queues.last_update.ring_size == 1024);

  // SET_CU_MASK.
  std::vector<uint8_t> m(16);
  put(m, 0, 5, 4);
  put(m, 4, 33, 4);
  put(m, 8, kUserBase, 8);
  CHECK(f.p().ioctl_set_cu_mask(bv(m)) == kEinval);
  put(m, 4, 0, 4);
  CHECK(f.p().ioctl_set_cu_mask(bv(m)) == kEinval);
  for (uint32_t i = 0; i < 40; ++i) put(f.platform.user, i * 4, 0x1000 + i, 4);
  put(m, 4, 64, 4);
  CHECK(f.p().ioctl_set_cu_mask(bv(m)) == 0);
  CHECK(f.queues.last_bits == 64 && f.queues.last_mask.size() == 2 && f.queues.last_mask[1] == 0x1001);
  put(m, 4, 1280, 4);   // cut to 1024 bits
  CHECK(f.p().ioctl_set_cu_mask(bv(m)) == 0);
  CHECK(f.queues.last_bits == 1024 && f.queues.last_mask.size() == 32 && f.queues.last_mask[31] == 0x101F);
  put(m, 8, kUserBase + 0x10000 - 8, 8);
  CHECK(f.p().ioctl_set_cu_mask(bv(m)) == kEfault);

  // GET_QUEUE_WAVE_STATE.
  std::vector<uint8_t> w(24);
  put(w, 0, kUserBase, 8);
  put(w, 16, 5, 4);
  CHECK(f.p().ioctl_get_queue_wave_state(bv(w)) == 0);
  CHECK(get(w, 8, 4) == 0x300 && get(w, 12, 4) == 0x5000);

  // ALLOC_QUEUE_GWS.
  std::vector<uint8_t> g(16);
  put(g, 0, 9, 4);
  put(g, 4, 1, 4);
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == kEinval);   // unknown queue
  put(g, 0, 5, 4);
  put(g, 8, 77, 4);
  f.p().set_debug_trap_enabled(true);
  f.gpus[0].debugger_keeps_gws = false;   // (the process keeps its own copy: no effect)
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == 0);
  CHECK(get(g, 8, 4) == 0);
  CHECK(f.queues.gws_attached && f.queues.gws_memory == 0x6505);   // GC 9.4.2 without the MES: a memory object
  CHECK(f.p().gpu_state(kGpuA)->num_gws == 64 && f.p().gpu_state(kGpuA)->gws_queue == 5);
  put(g, 0, 6, 4);
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == kEbusy);   // one holder per GPU
  put(g, 4, 0, 4);
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == 0);       // a non-holder detaching: no object of its own
  CHECK(f.platform.removed_gws == 0);
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == kEinval); // nothing left to detach
  put(g, 0, 5, 4);
  put(g, 4, 1, 4);
  f.platform.add_gws_result = kEnomem;
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == kEnomem);
  CHECK(f.p().gpu_state(kGpuA)->num_gws == 0);
  f.platform.add_gws_result = 0;
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == 0);
  put(g, 4, 0, 4);
  CHECK(f.p().ioctl_alloc_queue_gws(bv(g)) == 0);
  CHECK(f.platform.removed_gws == 0x6505 && !f.queues.gws_attached);
  // GC 11 with the MES: GWS is a formality without an object.
  f.queues.queue_gpu_id = kGpuB;
  {
    Fixture h;
    h.gpus[1].mes = true;
    h.process->~AmdCoreKfdProcess();
    h.process = new (h.storage) AmdCoreKfdProcess(h.arena, h.platform, h.queues,
                                                  ArrayView<const KfdProcessGpuInfo>(h.gpus.data(), h.gpus.size()));
    h.queues.queue_gpu_id = kGpuB;
    std::vector<uint8_t> b(16);
    put(b, 0, 5, 4);
    put(b, 4, 1, 4);
    CHECK(h.p().ioctl_alloc_queue_gws(bv(b)) == 0);
    CHECK(h.queues.gws_attached && h.queues.gws_memory == 0);
    // Debugging on a GPU that loses GWS under the debugger, no GWS, and no HWS.
    h.gpus[0].debugger_keeps_gws = false;
    h.gpus[2].gws_size = 0;
    h.gpus[1].no_hws = true;
    h.process->~AmdCoreKfdProcess();
    h.process = new (h.storage) AmdCoreKfdProcess(h.arena, h.platform, h.queues,
                                                  ArrayView<const KfdProcessGpuInfo>(h.gpus.data(), h.gpus.size()));
    h.p().set_debug_trap_enabled(true);
    h.queues.queue_gpu_id = kGpuA;
    CHECK(h.p().ioctl_alloc_queue_gws(bv(b)) == kEbusy);
    h.p().set_debug_trap_enabled(false);
    CHECK(h.p().ioctl_alloc_queue_gws(bv(b)) == 0);
    h.queues.queue_gpu_id = kGpuC;
    CHECK(h.p().ioctl_alloc_queue_gws(bv(b)) == kEnodev);
    h.queues.queue_gpu_id = kGpuB;
    CHECK(h.p().ioctl_alloc_queue_gws(bv(b)) == kEnodev);
    h.queues.queue_gpu_id = 0x4444;
    CHECK(h.p().ioctl_alloc_queue_gws(bv(b)) == kEinval);
  }
}

void test_short_buffers() {
  Fixture f;
  std::vector<uint8_t> a(3);
  NoSvm svm;
  CHECK(f.p().ioctl_acquire_vm(bv(a)) == kEinval);
  CHECK(f.p().ioctl_alloc_memory(bv(a), svm) == kEinval);
  CHECK(f.p().ioctl_free_memory(bv(a)) == kEinval);
  CHECK(f.p().ioctl_map_memory(bv(a)) == kEinval);
  CHECK(f.p().ioctl_unmap_memory(bv(a)) == kEinval);
  CHECK(f.p().ioctl_available_memory(bv(a)) == kEinval);
  CHECK(f.p().ioctl_set_memory_policy(bv(a)) == kEinval);
  CHECK(f.p().ioctl_set_scratch_backing_va(bv(a)) == kEinval);
  CHECK(f.p().ioctl_get_tile_config(bv(a)) == kEinval);
  CHECK(f.p().ioctl_set_trap_handler(bv(a)) == kEinval);
  CHECK(f.p().ioctl_get_clock_counters(bv(a)) == kEinval);
  CHECK(f.p().ioctl_destroy_queue(bv(a)) == kEinval);
  CHECK(f.p().ioctl_update_queue(bv(a), 1) == kEinval);
  CHECK(f.p().ioctl_set_cu_mask(bv(a)) == kEinval);
  CHECK(f.p().ioctl_get_queue_wave_state(bv(a)) == kEinval);
  CHECK(f.p().ioctl_alloc_queue_gws(bv(a)) == kEinval);
  // One byte short of each structure.
  std::vector<uint8_t> b(39);
  CHECK(f.p().ioctl_alloc_memory(bv(b), svm) == kEinval);
  CHECK(f.p().ioctl_get_clock_counters(bv(b)) == kEinval);
  CHECK(f.p().ioctl_get_tile_config(bv(b)) == kEinval);
}

void test_threads() {
  Fixture f;
  CHECK(f.acquire(kGpuA) == 0);
  CHECK(f.acquire(kGpuB, 5) == 0);
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&f, &errors, t]() {
      for (int i = 0; i < 200; ++i) {
        uint64_t h = 0;
        const uint32_t gpu_id = (t & 1) ? kGpuB : kGpuA;
        if (f.alloc(gpu_id, 0x100000 * (t + 1) + i * 0x1000, 0x1000, kGtt, &h) != 0) { ++errors; continue; }
        if (kfd_handle_gpu_id(h) != gpu_id) ++errors;
        if (f.free_handle(h) != 0) ++errors;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(errors == 0);
  CHECK(f.p().memory_count() == 0);
}

}  // namespace

int main() {
  test_flush_rules();
  test_acquire_vm();
  test_alloc_free();
  test_map_unmap();
  test_settings();
  test_queues();
  test_short_buffers();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreKfdProcessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreKfdProcessTest: all passed\n");
  return 0;
}

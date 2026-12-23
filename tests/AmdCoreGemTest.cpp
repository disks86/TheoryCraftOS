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

// Host test of the render-node GEM layer (AmdgpuCore.md 17.1 GEM_*, 9.1, 9.4, 9.5, 9.10): the range spaces against a byte model,
// GEM_CREATE (every flag and domain combination, TMZ, the special domains, sizes and alignments, placement in visible and invisible
// VRAM, the clear, the CPU_ACCESS_REQUIRED and VRAM-only retries, ENOMEM), GEM_MMAP and the CPU path (mmap lookups, EACCES/EPERM,
// the move out of invisible VRAM with its data), GEM_USERPTR (argument order, pinning, ANONONLY, read-only PTEs, unpinning), GEM_VA
// (the reserved, hole and top checks, flag combinations, MAP/UNMAP/CLEAR/REPLACE with the PTEs read back from the page tables,
// splits, DELAY_UPDATE and commit, PRT, MTYPE and NOALLOC per generation, the GC 9.4 resolver, sync objects in and out),
// GEM_METADATA, GEM_OP (create info, placement and the move it causes, mapping info), GEM_WAIT_IDLE, GEM_LIST_HANDLES, release
// after the fences, BO_LIST through the file, out of memory at every allocation, bit flips of the arguments, and several threads.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <random>
#include <set>
#include <thread>
#include <vector>
#include "FakeAmdCoreGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBoList.hpp"

using namespace hardware::amd_core;
using namespace fakeamdgem;
namespace d = hardware::amd_core::uapi::drm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVram = 16ull << 20;
constexpr uint64_t kVisible = 8ull << 20;
constexpr uint64_t kVramBase = 0x0000008000000000ull;   // PTE address of VRAM offset 0
constexpr uint64_t kBarBus = 0xE0000000ull;
constexpr uint64_t kDoorbellBus = 0xD0000000ull;

IpVersion gc(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

template <size_t N>
struct Args {
  uint8_t b[N] = {};
  ByteView v() { return ByteView(b, N); }
  void put(const uapi::UapiField& f, uint64_t x, uint32_t index = 0) { (void)uapi_put(v(), f, x, index); }
  uint64_t get(const uapi::UapiField& f) const { return uapi_get(ConstByteView(b, N), f).value_or(~0ull); }
};

struct Env {
  drivertest::DmaArena arena{160ull << 20};
  RealTime time;
  DevicePlatform devp{kVram};
  AmdGemDeviceConfig cfg;
  AddressingProfile profile;
  PageTableGeometry geometry;
  std::unique_ptr<AmdCorePageFormat> format;
  std::unique_ptr<AmdCoreVm> vm;
  FilePlatform fp{arena};
  SyncObjects sync;
  std::unique_ptr<AmdCoreGemDevice> device;
  std::unique_ptr<AmdCoreGemFile> file;

  explicit Env(GmcGeneration generation = GmcGeneration::kGc11, IpVersion version = gc(11, 0, 0), bool vm_ready = true,
               uint32_t family = d::kAmdgpuFamilyGc1100) {
    CHECK(addressing_profile(generation, version, &profile));
    CHECK(page_table_geometry(generation, version, 0, &geometry));
    cfg.generation = generation;
    cfg.gc = version;
    cfg.family = family;
    cfg.profile = profile;
    cfg.max_pfn = geometry.max_pfn;
    cfg.tmz = true;
    cfg.vram_start = 0;
    cfg.vram_bytes = kVram;
    cfg.visible_vram_bytes = kVisible;
    cfg.vram_base_offset = kVramBase;
    cfg.fb_bar_bus = kBarBus;
    cfg.gtt_bytes = 64ull << 20;
    cfg.gds_bytes = 4096;
    cfg.gws_count = 64;
    cfg.oa_count = 16;
    cfg.doorbell_bus = kDoorbellBus;
    cfg.doorbell_start = 0x10000;
    cfg.doorbell_bytes = 0x10000;
    format = std::make_unique<AmdCorePageFormat>(generation, profile, geometry, false, false);
    vm = std::make_unique<AmdCoreVm>(arena, *format);
    if (vm_ready) CHECK(vm->initialize() == VmError::kNone);
    device = std::make_unique<AmdCoreGemDevice>(arena, devp, time, cfg);
    CHECK(device->initialize());
    fp.sync = &sync;
    file = std::make_unique<AmdCoreGemFile>(*device, fp, *vm);
  }
  ~Env() {
    file.reset();
    device.reset();
  }

  int create(uint64_t size, uint64_t domains, uint64_t flags, uint32_t* handle, uint64_t alignment = 0) {
    namespace f = d::drm_amdgpu_gem_create;
    Args<f::kSize> a;
    a.put(f::in_bo_size, size);
    a.put(f::in_alignment, alignment);
    a.put(f::in_domains, domains);
    a.put(f::in_domain_flags, flags);
    const int r = file->gem_create(a.v());
    if (r == 0) {
      *handle = static_cast<uint32_t>(a.get(f::out_handle));
      for (uint32_t i = 4; i < f::kSize; ++i) CHECK(a.b[i] == 0);
    }
    return r;
  }
  int va(uint32_t op, uint32_t handle, uint64_t address, uint64_t offset, uint64_t size, uint32_t flags, uint32_t syncobj_out = 0,
         uint64_t point = 0, uint32_t inputs = 0, uint64_t inputs_ptr = 0) {
    namespace f = d::drm_amdgpu_gem_va;
    Args<f::kSize> a;
    a.put(f::handle, handle);
    a.put(f::operation, op);
    a.put(f::flags, flags);
    a.put(f::va_address, address);
    a.put(f::offset_in_bo, offset);
    a.put(f::map_size, size);
    a.put(f::vm_timeline_syncobj_out, syncobj_out);
    a.put(f::vm_timeline_point, point);
    a.put(f::num_syncobj_handles, inputs);
    a.put(f::input_fence_syncobj_handles, inputs_ptr);
    return file->gem_va(a.v());
  }
  int op(uint32_t handle, uint32_t operation, uint64_t value, uint32_t* entries = nullptr, uint32_t padding = 0) {
    namespace f = d::drm_amdgpu_gem_op;
    Args<f::kSize> a;
    a.put(f::handle, handle);
    a.put(f::op, operation);
    a.put(f::value, value);
    a.put(f::num_entries, entries ? *entries : 0);
    a.put(f::padding, padding);
    const int r = file->gem_op(a.v());
    if (entries) *entries = static_cast<uint32_t>(a.get(f::num_entries));
    return r;
  }
  uint64_t entry(uint64_t address) {
    uint64_t e = 0;
    uint32_t level = 0;
    if (!vm->entry_for(address, &e, &level)) return 0;
    return e;
  }
  uint64_t user64(uint64_t address) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t{fp.user[address - FilePlatform::kUserBase + i]} << (8 * i);
    return v;
  }
};

constexpr uint32_t kRw = d::kAmdgpuVmPageReadable | d::kAmdgpuVmPageWriteable;
constexpr uint64_t kGttPte = pte::kValid | pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable;

// --- the range space -------------------------------------------------------------------------------------------------------------

void test_range_space() {
  drivertest::DmaArena arena;
  AmdCoreRangeSpace space(arena);
  CHECK(space.reset(0x1000, 0x10000));
  CHECK(space.free_bytes() == 0x10000 && space.size() == 0x10000);
  CHECK(!space.allocate(0, 1).has_value() && !space.allocate(1, 0).has_value());
  const Optional<uint64_t> a = space.allocate(0x3000, 0x3000);   // a multiple of 0x3000 that is not a power of two
  CHECK(a.has_value() && a.value() == 0x3000);
  const Optional<uint64_t> b = space.allocate(0x1000, 1);
  CHECK(b.has_value() && b.value() == 0x1000);
  CHECK(!space.release(0x1000, 0x2000));                        // runs into free space
  CHECK(!space.release(0x0, 0x1000) && !space.release(0x11000, 0x1000));   // outside
  CHECK(space.release(0x3000, 0x3000) && space.release(0x1000, 0x1000));
  CHECK(space.free_bytes() == 0x10000 && space.live() == 0);
  CHECK(!space.release(0x1000, 0x1000));                        // twice
  CHECK(!space.allocate(0x10001, 1).has_value());
  CHECK(space.reset(0, 0) && !space.allocate(1, 1).has_value());
  CHECK(!space.reset(~0ull - 5, 10));

  // Random allocations and releases against a page model.
  std::mt19937_64 rng(7);
  constexpr uint64_t kPages = 256;
  CHECK(space.reset(0, kPages * 4096));
  std::vector<int> owner(kPages, -1);
  std::vector<std::pair<uint64_t, uint64_t>> live;
  for (int step = 0; step < 4000; ++step) {
    if (live.empty() || rng() % 3 != 0) {
      const uint64_t pages = 1 + rng() % 9;
      const uint64_t align = (1 + rng() % 5) * 4096;
      const Optional<uint64_t> at = space.allocate(pages * 4096, align);
      // Whether a fit exists in the model (first fit).
      bool fits = false;
      for (uint64_t p = 0; p + pages <= kPages && !fits; ++p) {
        if ((p * 4096) % align != 0) continue;
        bool free = true;
        for (uint64_t q = p; q < p + pages; ++q) free = free && owner[q] < 0;
        if (free) {
          fits = true;
          CHECK(at.has_value() && at.value() == p * 4096);
        }
      }
      CHECK(fits == at.has_value());
      if (at.has_value()) {
        for (uint64_t q = at.value() / 4096; q < at.value() / 4096 + pages; ++q) owner[q] = step;
        live.emplace_back(at.value(), pages * 4096);
      }
    } else {
      const size_t i = rng() % live.size();
      CHECK(space.release(live[i].first, live[i].second));
      for (uint64_t q = live[i].first / 4096; q < (live[i].first + live[i].second) / 4096; ++q) owner[q] = -1;
      live.erase(live.begin() + static_cast<long>(i));
    }
    uint64_t free_pages = 0;
    for (int o : owner) free_pages += o < 0;
    CHECK(space.free_bytes() == free_pages * 4096);
  }
  // Out of memory: an allocation that needs room in the list fails without changing anything.
  CHECK(space.reset(0, kPages * 4096));
  arena.fail_after(0);
  const Optional<uint64_t> none = space.allocate(4096, 8192);
  arena.clear_failures();
  CHECK(!none.has_value() || space.free_bytes() == kPages * 4096 - 4096);
}

// --- GEM_CREATE ------------------------------------------------------------------------------------------------------------------

void test_domains_and_flags() {
  // Domain validity for every combination of the eight domain bits (and the NPA bit outside the mask).
  for (uint32_t domains = 0; domains < 0x200; ++domains) {
    const uint32_t normal = domains & 7, special = domains & 0x78;
    const bool model = special == 0 || (normal == 0 && __builtin_popcount(special) == 1);
    CHECK(gem_domains_valid(domains & 0x7F) == model || (domains & 0x80) != 0);
  }
  Env env;
  uint32_t h = 0;
  // Every flag bit outside the settable mask is refused.
  for (uint32_t bit = 0; bit < 64; ++bit) {
    const uint64_t flag = uint64_t{1} << bit;
    const int r = env.create(4096, d::kAmdgpuGemDomainGtt, flag, &h);
    if ((gem::kSettableMask & flag) != 0) {
      CHECK(r == 0);
    } else {
      CHECK(r == uapi_err::kEinval);
    }
  }
  // Domains outside the mask (MMIO_REMAP, NPA, the high half) and mixes of special domains.
  CHECK(env.create(4096, d::kAmdgpuGemDomainMmioRemap, 0, &h) == uapi_err::kEinval);
  CHECK(env.create(4096, d::kAmdgpuGemDomainNpa, 0, &h) == uapi_err::kEinval);
  CHECK(env.create(4096, uint64_t{1} << 32, 0, &h) == uapi_err::kEinval);
  CHECK(env.create(4096, d::kAmdgpuGemDomainGds | d::kAmdgpuGemDomainVram, 0, &h) == uapi_err::kEinval);
  CHECK(env.create(4096, d::kAmdgpuGemDomainGws | d::kAmdgpuGemDomainOa, 0, &h) == uapi_err::kEinval);
  // GDS with VM_ALWAYS_VALID; ENCRYPTED without TMZ.
  CHECK(env.create(4, d::kAmdgpuGemDomainGds, d::kAmdgpuGemCreateVmAlwaysValid, &h) == uapi_err::kEinval);
  Env tmz_off;
  {
    AmdGemDeviceConfig c = tmz_off.cfg;
    c.tmz = false;
    AmdCoreGemDevice device(tmz_off.arena, tmz_off.devp, tmz_off.time, c);
    CHECK(device.initialize());
    AmdCoreGemFile file(device, tmz_off.fp, *tmz_off.vm);
    namespace f = d::drm_amdgpu_gem_create;
    Args<f::kSize> a;
    a.put(f::in_bo_size, 4096);
    a.put(f::in_domains, d::kAmdgpuGemDomainVram);
    a.put(f::in_domain_flags, d::kAmdgpuGemCreateEncrypted);
    CHECK(file.gem_create(a.v()) == uapi_err::kEinval);
    a.put(f::in_domain_flags, 0);
    CHECK(file.gem_create(a.v()) == 0);
  }
}

void test_create_placement() {
  Env env;
  uint32_t h = 0;
  // VRAM: cleared (the model's VRAM starts as 0xA5), CPU-accessible buffers in the visible part, NO_CPU_ACCESS ones above it.
  CHECK(env.create(10000, d::kAmdgpuGemDomainVram, 0, &h) == 0);
  AmdGemRef visible = env.file->lookup(h);
  CHECK(visible && visible->size() == 12288 && visible->place() == GemPlace::kVram && visible->placement().visible);
  CHECK(visible->placement().offset + visible->size() <= kVisible);
  for (uint64_t i = 0; i < visible->size(); ++i) CHECK(env.devp.vram[visible->placement().offset + i] == 0);
  CHECK(visible->preferred_domains() == d::kAmdgpuGemDomainVram);
  CHECK(visible->allowed_domains() == (d::kAmdgpuGemDomainVram | d::kAmdgpuGemDomainGtt));
  CHECK((visible->flags() & (d::kAmdgpuGemCreateVramCleared | d::kAmdgpuGemCreateVramWipeOnRelease)) ==
        (d::kAmdgpuGemCreateVramCleared | d::kAmdgpuGemCreateVramWipeOnRelease));
  uint32_t hidden_h = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateNoCpuAccess, &hidden_h, 65536) == 0);
  const AmdGemRef hidden = env.file->lookup(hidden_h);
  CHECK(hidden->place() == GemPlace::kVram && !hidden->placement().visible && hidden->placement().offset >= kVisible);
  CHECK(hidden->placement().offset % 65536 == 0 && hidden->alignment() == 65536);
  // DISCARDABLE VRAM is not allowed in GTT.
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateDiscardable, &h) == 0);
  CHECK(env.file->lookup(h)->allowed_domains() == d::kAmdgpuGemDomainVram);
  // CPU_ACCESS_REQUIRED is a hint: kept out of the stored flags.
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuAccessRequired, &h) == 0);
  CHECK((env.file->lookup(h)->flags() & d::kAmdgpuGemCreateCpuAccessRequired) == 0 && env.file->lookup(h)->placement().visible);
  // GTT and CPU: system memory, zeroed; the domains 0 case is CPU.
  CHECK(env.create(5 << 20, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
  const AmdGemRef gtt = env.file->lookup(h);
  CHECK(gtt->place() == GemPlace::kGtt && gtt->placement().blocks.count() == 3 && env.device->gtt_used() >= (5u << 20));
  CHECK(env.create(4096, 0, 0, &h) == 0 && env.file->lookup(h)->place() == GemPlace::kCpu && env.file->lookup(h)->preferred_domains() == 0);
  CHECK(env.create(4096, d::kAmdgpuGemDomainCpu, 0, &h) == 0 && env.file->lookup(h)->place() == GemPlace::kCpu);
  // GDS/GWS/OA: one page of size per unit, NO_CPU_ACCESS added, no memory until validated.
  CHECK(env.create(6, d::kAmdgpuGemDomainGds, 0, &h, 2) == 0);
  AmdGemRef gds = env.file->lookup(h);
  CHECK(gds->size() == (8u << 12) && gds->alignment() == (4u << 12) && gds->place() == GemPlace::kNone);
  CHECK((gds->flags() & d::kAmdgpuGemCreateNoCpuAccess) != 0);
  CHECK(env.file->validate(*gds) == 0 && gds->place() == GemPlace::kGds && gds->placement().bytes == 8);
  CHECK(env.create(3, d::kAmdgpuGemDomainGws, 0, &h, 1) == 0);
  CHECK(env.file->lookup(h)->size() == (3u << 12) && env.file->lookup(h)->alignment() == 4096);
  CHECK(env.create(17, d::kAmdgpuGemDomainOa, 0, &h) == 0);   // bigger than the pool: fails at validation
  CHECK(env.file->validate(*env.file->lookup(h)) == uapi_err::kEnomem && env.file->lookup(h)->place() == GemPlace::kNone);
  // A doorbell buffer.
  CHECK(env.create(4096, d::kAmdgpuGemDomainDoorbell, 0, &h) == 0);
  const AmdGemRef bell = env.file->lookup(h);
  CHECK(bell->place() == GemPlace::kDoorbell && bell->placement().offset >= 0x10000);
  // Size limits: 0; at least the GTT size when GTT may hold it; at least the VRAM size for VRAM-only (after the GTT retry).
  CHECK(env.create(0, d::kAmdgpuGemDomainGtt, 0, &h) == uapi_err::kEinval);
  CHECK(env.create(64ull << 20, d::kAmdgpuGemDomainGtt, 0, &h) == uapi_err::kEnomem);
  CHECK(env.create(~0ull - 100, d::kAmdgpuGemDomainVram, 0, &h) == uapi_err::kEnomem);
}

void test_create_retries_and_clear_failure() {
  Env env;
  uint32_t h = 0;
  // Fill the visible part with a pinned buffer (nothing to evict): a CPU_ACCESS_REQUIRED buffer then lands in invisible VRAM (the
  // flag dropped and retried).
  CHECK(env.create(kVisible, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuAccessRequired, &h) == 0);
  CHECK(env.file->pin(*env.file->lookup(h), d::kAmdgpuGemDomainVram) == 0);
  uint32_t second = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuAccessRequired, &second) == 0);
  const AmdGemRef s = env.file->lookup(second);
  CHECK(s->place() == GemPlace::kVram && !s->placement().visible);
  CHECK(env.file->pin(*s, d::kAmdgpuGemDomainVram) == 0);
  // VRAM full of pinned buffers: a VRAM-only buffer is created in VRAM | GTT, and lands in GTT.
  uint32_t rest = 0;
  CHECK(env.create(kVram - kVisible - 8192, d::kAmdgpuGemDomainVram, 0, &rest) == 0);
  CHECK(env.file->pin(*env.file->lookup(rest), d::kAmdgpuGemDomainVram) == 0);
  uint32_t spill = 0;
  CHECK(env.create(8192, d::kAmdgpuGemDomainVram, 0, &spill) == 0);
  const AmdGemRef sp = env.file->lookup(spill);
  CHECK(sp->place() == GemPlace::kGtt && sp->preferred_domains() == (d::kAmdgpuGemDomainVram | d::kAmdgpuGemDomainGtt));
  // A failed clear fails the creation and gives the VRAM back (VRAM | GTT: no retry left). A VRAM-only buffer is retried in
  // VRAM | GTT after any failure, so a clear that fails once still ends in a buffer.
  Env env2;
  const uint64_t before = env2.device->vram_free();
  env2.devp.fail_clear = -5;
  CHECK(env2.create(4096, d::kAmdgpuGemDomainVram | d::kAmdgpuGemDomainGtt, 0, &h) == -5);
  CHECK(env2.device->vram_free() == before && env2.file->handle_count() == 0);
  env2.devp.fail_clear = -5;
  CHECK(env2.create(4096, d::kAmdgpuGemDomainVram, 0, &h) == 0 && env2.devp.clears >= 3);
  CHECK(env2.file->lookup(h)->preferred_domains() == (d::kAmdgpuGemDomainVram | d::kAmdgpuGemDomainGtt));
}

void test_handles_and_list() {
  Env env;
  uint32_t a = 0, b = 0, c = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &a) == 0 && a == 1);
  CHECK(env.create(8192, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuGttUswc, &b, 8192) == 0 && b == 2);
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &c) == 0 && c == 3);
  CHECK(env.file->close_handle(b) == 0 && env.file->close_handle(b) == uapi_err::kEinval && env.file->close_handle(0) == uapi_err::kEinval);
  uint32_t again = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &again) == 0 && again == 2);   // the lowest free handle
  CHECK(env.file->close_handle(again) == 0);
  namespace f = d::drm_amdgpu_gem_list_handles;
  namespace e = d::drm_amdgpu_gem_list_handles_entry;
  Args<f::kSize> l;
  l.put(f::entries, FilePlatform::kUserBase);
  l.put(f::num_entries, 1);
  CHECK(env.file->gem_list_handles(l.v()) == 0 && l.get(f::num_entries) == 2);   // too small: the count only
  l.put(f::num_entries, 5);
  CHECK(env.file->gem_list_handles(l.v()) == 0 && l.get(f::num_entries) == 2);
  const uint64_t base = FilePlatform::kUserBase;
  CHECK(env.user64(base + e::gem_handle.offset) % (1ull << 32) == 1 && env.user64(base + e::size_.offset) == 4096);
  CHECK(env.user64(base + e::preferred_domains.offset) == d::kAmdgpuGemDomainGtt);
  CHECK(env.user64(base + e::alloc_flags.offset) == (d::kAmdgpuGemCreateVramCleared | d::kAmdgpuGemCreateVramWipeOnRelease));
  CHECK(env.user64(base + e::kSize + e::gem_handle.offset) % (1ull << 32) == 3);
  l.put(f::entries, 0x10);   // unreachable
  CHECK(env.file->gem_list_handles(l.v()) == uapi_err::kEfault);
  Env empty;
  Args<f::kSize> z;
  z.put(f::num_entries, 3);
  CHECK(empty.file->gem_list_handles(z.v()) == 0 && z.get(f::num_entries) == 0);
}

// --- GEM_MMAP and the CPU path ---------------------------------------------------------------------------------------------------

void test_mmap_and_cpu() {
  Env env;
  uint32_t h = 0, nocpu = 0;
  CHECK(env.create(8192, d::kAmdgpuGemDomainGtt, d::kAmdgpuGemCreateCpuGttUswc, &h) == 0);
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateNoCpuAccess, &nocpu) == 0);
  namespace f = d::drm_amdgpu_gem_mmap;
  Args<f::kSize> m;
  m.put(f::in_handle, h);
  m.put(f::in_pad, 0x1234);
  CHECK(env.file->gem_mmap(m.v()) == 0);
  const uint64_t offset = m.get(f::out_addr_ptr);
  CHECK(offset >= gem::kMmapOffsetStart && offset % 4096 == 0);
  m.put(f::in_handle, nocpu);
  CHECK(env.file->gem_mmap(m.v()) == uapi_err::kEperm && m.get(f::out_addr_ptr) == 0);
  m.put(f::in_handle, 99);
  CHECK(env.file->gem_mmap(m.v()) == uapi_err::kEnoent);

  AmdGemRef mapped;
  uint64_t inside = 0;
  CHECK(env.file->mmap(offset + 4096, 4096, &mapped, &inside) == 0 && mapped && inside == 4096);
  CHECK(env.file->mmap(offset, 3 * 4096, &mapped, &inside) == uapi_err::kEinval);
  CHECK(env.file->mmap(offset, 0, &mapped, &inside) == uapi_err::kEinval);
  const AmdGemRef nc = env.file->lookup(nocpu);
  CHECK(env.file->mmap(nc->mmap_offset(), 4096, &mapped, &inside) == uapi_err::kEperm);
  AmdCoreGemFile::CpuPage page;
  CHECK(env.file->cpu_fault(*env.file->lookup(h), 4096 + 12, &page) == 0 && page.write_combined && !page.uncached);
  List<GemSegment> segs(env.arena);
  CHECK(env.file->lookup(h)->segments(4096, 4096, segs) && page.bus == segs[0].address);
  CHECK(env.file->cpu_fault(*env.file->lookup(h), 8192, &page) == uapi_err::kEinval);
  CHECK(env.file->cpu_fault(*nc, 0, &page) == uapi_err::kEperm);

  // Another file of the same device: no handle of the buffer, so no mmap and no fault.
  AmdCoreVm vm2(env.arena, *env.format);
  CHECK(vm2.initialize() == VmError::kNone);
  FilePlatform fp2(env.arena);
  {
    AmdCoreGemFile other(*env.device, fp2, vm2);
    CHECK(other.mmap(offset, 4096, &mapped, &inside) == uapi_err::kEacces);
    CHECK(other.cpu_fault(*env.file->lookup(h), 0, &page) == uapi_err::kEacces);
  }

  // A buffer in invisible VRAM moves to visible VRAM on a CPU access, with its data and its GPU mapping.
  uint32_t big = 0;
  CHECK(env.create(kVisible, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuAccessRequired, &big) == 0);   // fills visible
  uint32_t vh = 0;
  CHECK(env.create(8192, d::kAmdgpuGemDomainVram, 0, &vh) == 0);
  AmdGemRef v = env.file->lookup(vh);
  CHECK(!v->placement().visible);
  for (uint64_t i = 0; i < 8192; ++i) env.devp.vram[v->placement().offset + i] = static_cast<uint8_t>(i * 7);
  CHECK(env.va(d::kAmdgpuVaOpMap, vh, 0x400000, 0, 8192, kRw) == 0);
  CHECK((env.entry(0x400000) & pte::kSystem) == 0);
  CHECK(env.file->close_handle(big) == 0);   // room in the visible part again
  const uint32_t generation = v->generation();
  CHECK(env.file->cpu_fault(*v, 4096, &page) == 0);
  CHECK(v->placement().visible && v->generation() != generation && page.write_combined);
  CHECK(page.bus == kBarBus + v->placement().offset + 4096);
  for (uint64_t i = 0; i < 8192; ++i) CHECK(env.devp.vram[v->placement().offset + i] == static_cast<uint8_t>(i * 7));
  CHECK(env.devp.unmaps >= 1 && env.devp.last_unmap_offset == v->mmap_offset());
  CHECK((env.entry(0x400000) & pte::kPdeAddressMask & env.profile.pte_address_mask) == kVramBase + v->placement().offset);
  // No visible room that eviction could make (everything there pinned): the buffer goes to GTT.
  uint32_t fill = 0;
  CHECK(env.create(kVisible - 8192, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuAccessRequired, &fill) == 0);
  CHECK(env.file->pin(*env.file->lookup(fill), d::kAmdgpuGemDomainVram) == 0 && env.file->pin(*v, d::kAmdgpuGemDomainVram) == 0);
  uint32_t wh = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, 0, &wh) == 0 && !env.file->lookup(wh)->placement().visible);
  CHECK(env.file->cpu_fault(*env.file->lookup(wh), 0, &page) == 0 && env.file->lookup(wh)->place() == GemPlace::kGtt);
  // A doorbell page is uncached.
  uint32_t bell = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainDoorbell, 0, &bell) == 0);
  CHECK(env.file->cpu_fault(*env.file->lookup(bell), 0, &page) == 0 && page.uncached && page.bus >= kDoorbellBus + 0x10000);
}

// --- GEM_USERPTR -----------------------------------------------------------------------------------------------------------------

int userptr(Env& env, uint64_t address, uint64_t size, uint32_t flags, uint32_t* handle) {
  namespace f = d::drm_amdgpu_gem_userptr;
  Args<f::kSize> a;
  a.put(f::addr, address);
  a.put(f::size_, size);
  a.put(f::flags, flags);
  const int r = env.file->gem_userptr(a.v());
  if (r == 0) *handle = static_cast<uint32_t>(a.get(f::handle));
  return r;
}

void test_userptr() {
  Env env;
  constexpr uint64_t kVa = 0x7F0000000000ull;
  env.fp.back(kVa, 4 * 4096);
  env.fp.back(kVa + 0x100000, 4096, false);           // read-only memory
  env.fp.back(kVa + 0x200000, 4096, true, false);     // file-backed
  uint32_t h = 0;
  constexpr uint32_t ro = d::kAmdgpuGemUserptrReadonly, reg = d::kAmdgpuGemUserptrRegister, val = d::kAmdgpuGemUserptrValidate,
                     anon = d::kAmdgpuGemUserptrAnononly;
  CHECK(userptr(env, 0, 4096, ro, &h) == uapi_err::kEinval);
  CHECK(userptr(env, kVa + 1, 4096, ro, &h) == uapi_err::kEinval);
  CHECK(userptr(env, kVa, 4095, ro, &h) == uapi_err::kEinval);
  CHECK(userptr(env, FilePlatform::kUserLimit, 4096, 0x100, &h) == uapi_err::kEfault);   // EFAULT before the flags
  CHECK(userptr(env, kVa, 4096, 0x10, &h) == uapi_err::kEinval);
  CHECK(userptr(env, kVa, 4096, 0, &h) == uapi_err::kEacces);
  CHECK(userptr(env, kVa, 4096, val, &h) == uapi_err::kEacces);
  CHECK(userptr(env, kVa, 4096, ro, &h) == 0);
  AmdGemRef u = env.file->lookup(h);
  CHECK(u->userptr() && u->place() == GemPlace::kNone && u->preferred_domains() == d::kAmdgpuGemDomainGtt);
  CHECK(u->allowed_domains() == d::kAmdgpuGemDomainGtt && env.fp.pin_calls == 0);
  // Mapped before it is pinned: nothing is written; commit pins and writes it, read-only (no WRITEABLE).
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x800000, 0, 4096, kRw) == 0);
  CHECK(env.entry(0x800000) == 0);
  CHECK(env.file->commit() == 0 && env.fp.pinned() == 1);
  const uint64_t e = env.entry(0x800000);
  CHECK((e & env.profile.pte_address_mask) == env.fp.bus_of(kVa) && (e & pte::kWriteable) == 0 && (e & kGttPte & ~pte::kWriteable) ==
                                                                                                   (kGttPte & ~pte::kWriteable));
  // VALIDATE pins at once; writable memory needs REGISTER.
  uint32_t w = 0;
  CHECK(userptr(env, kVa + 4096, 3 * 4096, reg | val, &w) == 0 && env.file->lookup(w)->place() == GemPlace::kUserptr);
  CHECK(env.fp.pinned() == 4);
  CHECK(env.va(d::kAmdgpuVaOpMap, w, 0x900000, 4096, 8192, kRw) == 0);
  CHECK((env.entry(0x900000) & env.profile.pte_address_mask) == env.fp.bus_of(kVa + 8192));
  CHECK((env.entry(0x901000) & env.profile.pte_address_mask) == env.fp.bus_of(kVa + 12288) && (env.entry(0x900000) & pte::kWriteable));
  // Writable pins of read-only memory fail; ANONONLY refuses file-backed memory; failures leave no handle.
  const uint32_t handles = env.file->handle_count();
  CHECK(userptr(env, kVa + 0x100000, 4096, reg | val, &h) == -14);
  CHECK(userptr(env, kVa + 0x100000, 4096, ro | val, &h) == 0);
  CHECK(userptr(env, kVa + 0x200000, 4096, ro | val | anon, &h) == uapi_err::kEperm);
  CHECK(userptr(env, kVa + 0x200000, 4096, ro | val, &h) == 0);
  CHECK(env.file->handle_count() == handles + 2);
  // No CPU mmap of user memory, and no placement change.
  namespace f = d::drm_amdgpu_gem_mmap;
  Args<f::kSize> m;
  m.put(f::in_handle, w);
  CHECK(env.file->gem_mmap(m.v()) == uapi_err::kEperm);
  CHECK(env.op(w, d::kAmdgpuGemOpSetPlacement, d::kAmdgpuGemDomainVram) == uapi_err::kEperm);
  // Release: unpinned (dirty for writable memory) when the last reference goes.
  const int dirty = env.fp.dirty_unpins;
  u.reset();
  CHECK(env.file->close_handle(w) == 0);
  CHECK(env.fp.dirty_unpins == dirty + 1);
  env.fp.fail_pin = -12;
  uint32_t late = 0;
  CHECK(userptr(env, kVa, 4096, ro | val, &late) == -12);
}

// --- GEM_VA ----------------------------------------------------------------------------------------------------------------------

void test_va_checks() {
  Env env;
  uint32_t h = 0;
  CHECK(env.create(16384, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
  const uint64_t top = (env.cfg.max_pfn << 12) - gem::kVaReservedTop;
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0xF000, 0, 4096, kRw) == uapi_err::kEinval);       // the reserved bottom
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x0000800000000000ull, 0, 4096, kRw) == uapi_err::kEinval);   // the hole
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0xFFFF7FFFFFFFF000ull, 0, 4096, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, top - 4096, 0, 8192, kRw) == uapi_err::kEinval);    // the reserved top
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0, ~0ull, kRw) == uapi_err::kEinval);      // wraps
  // The top half of the VM is reached through the upper half of the address space (the hole is refused, then folded).
  CHECK(env.va(d::kAmdgpuVaOpMap, h, top - 4096, 0, 4096, kRw) == uapi_err::kEinval);   // in the hole as written
  CHECK(env.va(d::kAmdgpuVaOpMap, h, va_canonical(top - 4096, 48), 0, 4096, kRw) == 0);
  CHECK(env.va(d::kAmdgpuVaOpUnmap, h, va_canonical(top - 4096, 48), 0, 4096, kRw) == 0);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0xFFFF800000000000ull, 0, 4096, kRw) == 0);
  CHECK(env.entry(0xFFFF800000000000ull) != 0);
  CHECK(env.va(d::kAmdgpuVaOpUnmap, h, 0xFFFF800000000000ull, 0, 0, 0) == 0);
  // Flags: PRT may only go with DELAY_UPDATE; the valid flags may not go with PRT.
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0, 4096, kRw | d::kAmdgpuVmPagePrt) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0, 4096, 0x400) == uapi_err::kEinval);
  for (uint32_t op : {0u, 5u, 99u}) CHECK(env.va(op, h, 0x10000, 0, 4096, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0, 4096, kRw | d::kAmdgpuVmDelayUpdate, 5) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, 77, 0x10000, 0, 4096, kRw) == uapi_err::kEnoent);
  // amdgpu_vm_verify_parameters.
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10800, 0, 4096, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0x800, 4096, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0, 0x1800, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 0, 0, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, 8192, 12288, kRw) == uapi_err::kEinval);   // past the buffer
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x10000, ~0ull & ~0xFFFull, 4096, kRw) == uapi_err::kEinval);
  // Overlaps.
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 16384, kRw) == 0);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x103000, 0, 4096, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0xFF000, 0, 8192, kRw) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x104000, 0, 4096, kRw) == 0);
  // UNMAP needs the exact start and the same buffer.
  uint32_t other = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &other) == 0);
  CHECK(env.va(d::kAmdgpuVaOpUnmap, h, 0x101000, 0, 0, 0) == uapi_err::kEnoent);
  CHECK(env.va(d::kAmdgpuVaOpUnmap, other, 0x100000, 0, 0, 0) == uapi_err::kEnoent);
  CHECK(env.va(d::kAmdgpuVaOpUnmap, h, 0x100000, 0, 0, 0) == 0);
}

void test_va_map_unmap_pte() {
  Env env;
  uint32_t g = 0, v = 0;
  CHECK(env.create(3 << 20, d::kAmdgpuGemDomainGtt, 0, &g) == 0);
  CHECK(env.create(16384, d::kAmdgpuGemDomainVram, 0, &v) == 0);
  const AmdGemRef gtt = env.file->lookup(g);
  const AmdGemRef vram = env.file->lookup(v);
  const int flushes = env.fp.flushes;
  // A GTT range that crosses the 2 MiB block boundary of the buffer.
  CHECK(env.va(d::kAmdgpuVaOpMap, g, 0x200000000ull, (2 << 20) - 8192, 16384, kRw | d::kAmdgpuVmPageExecutable) == 0);
  CHECK(env.fp.flushes == flushes + 1);
  List<GemSegment> segs(env.arena);
  CHECK(gtt->segments((2 << 20) - 8192, 16384, segs) && segs.count() == 2);
  for (uint64_t page = 0; page < 4; ++page) {
    const uint64_t e = env.entry(0x200000000ull + page * 4096);
    const uint64_t expect = page < 2 ? segs[0].address + page * 4096 : segs[1].address + (page - 2) * 4096;
    CHECK((e & env.profile.pte_address_mask) == expect);
    CHECK((e & ~env.profile.pte_address_mask) == (kGttPte | pte::kExecutable));
  }
  // VRAM: vram_base_offset plus the offset, not SYSTEM; MTYPE UC from the request; read-only.
  CHECK(env.va(d::kAmdgpuVaOpMap, v, 0x300000000ull, 4096, 8192, d::kAmdgpuVmPageReadable | d::kAmdgpuVmMtypeUc) == 0);
  uint64_t e = env.entry(0x300000000ull);
  CHECK((e & env.profile.pte_address_mask) == kVramBase + vram->placement().offset + 4096);
  CHECK((e & (pte::kSystem | pte::kSnooped | pte::kWriteable)) == 0 && (e & pte::kReadable) && (e & pte::kValid));
  CHECK(mtype_of(GmcGeneration::kGc11, e).value_or(Mtype::kNc) == Mtype::kUc);
  CHECK(env.entry(0x300002000ull) == 0);
  // UNMAP takes the entries out and flushes.
  const int before = env.fp.flushes;
  CHECK(env.va(d::kAmdgpuVaOpUnmap, v, 0x300000000ull, 0, 0, 0) == 0);
  CHECK(env.entry(0x300000000ull) == 0 && env.entry(0x300001000ull) == 0 && env.fp.flushes == before + 1);
  // GET_MAPPING_INFO: count, entries, EFAULT, EINVAL for an absurd room.
  uint32_t room = 0;
  CHECK(env.op(g, d::kAmdgpuGemOpGetMappingInfo, FilePlatform::kUserBase, &room) == 0 && room == 1);
  room = 4;
  CHECK(env.op(g, d::kAmdgpuGemOpGetMappingInfo, FilePlatform::kUserBase, &room) == 0 && room == 1);
  namespace ve = d::drm_amdgpu_gem_vm_entry;
  CHECK(env.user64(FilePlatform::kUserBase + ve::addr.offset) == 0x200000000ull);
  CHECK(env.user64(FilePlatform::kUserBase + ve::size_.offset) == 16384);
  CHECK(env.user64(FilePlatform::kUserBase + ve::offset.offset) == (2u << 20) - 8192);
  CHECK(env.user64(FilePlatform::kUserBase + ve::flags.offset) == (kRw | d::kAmdgpuVmPageExecutable));
  room = 4;
  CHECK(env.op(g, d::kAmdgpuGemOpGetMappingInfo, 0x10, &room) == uapi_err::kEfault && room == 1);
  room = 0x7FFFFFFF;
  CHECK(env.op(g, d::kAmdgpuGemOpGetMappingInfo, FilePlatform::kUserBase, &room) == uapi_err::kEinval);
  // An upper-half address: reported sign-extended.
  CHECK(env.va(d::kAmdgpuVaOpMap, g, 0xFFFF800000010000ull, 0, 4096, kRw) == 0);
  room = 4;
  CHECK(env.op(g, d::kAmdgpuGemOpGetMappingInfo, FilePlatform::kUserBase, &room) == 0 && room == 2);
  CHECK(env.user64(FilePlatform::kUserBase + ve::kSize + ve::addr.offset) == 0xFFFF800000010000ull);
  // Closing the last handle drops the mappings and their entries.
  CHECK(env.file->close_handle(g) == 0);
  CHECK(env.entry(0x200000000ull) == 0);
  List<AmdGemMapping> list(env.arena);
  CHECK(env.file->mappings(list) && list.count() == 0);
}

void test_va_clear_replace_delay() {
  Env env;
  uint32_t a = 0, b = 0;
  CHECK(env.create(64 * 4096, d::kAmdgpuGemDomainGtt, 0, &a) == 0);
  CHECK(env.create(64 * 4096, d::kAmdgpuGemDomainGtt, 0, &b) == 0);
  const AmdGemRef ba = env.file->lookup(a), bb = env.file->lookup(b);
  auto page_of = [&](const AmdGemRef& o, uint64_t offset) {
    List<GemSegment> s(env.arena);
    CHECK(o->segments(offset, 4096, s));
    return s[0].address;
  };
  constexpr uint64_t base = 0x10000000ull;
  CHECK(env.va(d::kAmdgpuVaOpMap, a, base, 0, 16 * 4096, kRw) == 0);
  // CLEAR pages 4 to 7: the mapping splits; the after part's offset moves with it; the cleared entries go.
  CHECK(env.va(d::kAmdgpuVaOpClear, 0, base + 4 * 4096, 0, 4 * 4096, 0) == 0);
  List<AmdGemMapping> list(env.arena);
  CHECK(env.file->mappings(list) && list.count() == 2);
  CHECK(list[0].start == base / 4096 && list[0].last == base / 4096 + 3 && list[0].offset == 0);
  CHECK(list[1].start == base / 4096 + 8 && list[1].last == base / 4096 + 15 && list[1].offset == 8 * 4096);
  CHECK(env.entry(base + 4 * 4096) == 0 && env.entry(base + 7 * 4096) == 0);
  CHECK((env.entry(base + 8 * 4096) & env.profile.pte_address_mask) == page_of(ba, 8 * 4096));
  CHECK((env.entry(base + 3 * 4096) & env.profile.pte_address_mask) == page_of(ba, 3 * 4096));
  // REPLACE pages 2 to 9 with buffer b at offset 32 pages: both neighbours cut, b written.
  CHECK(env.va(d::kAmdgpuVaOpReplace, b, base + 2 * 4096, 32 * 4096, 8 * 4096, kRw) == 0);
  list.clear();
  CHECK(env.file->mappings(list) && list.count() == 3);
  CHECK(list[0].last == base / 4096 + 1 && list[1].bo.get() == bb.get() && list[2].start == base / 4096 + 10 &&
        list[2].offset == 10 * 4096);
  for (uint64_t p = 2; p < 10; ++p) CHECK((env.entry(base + p * 4096) & env.profile.pte_address_mask) == page_of(bb, (30 + p) * 4096));
  CHECK((env.entry(base + 10 * 4096) & env.profile.pte_address_mask) == page_of(ba, 10 * 4096));
  // CLEAR over everything; verify_parameters applies to CLEAR too.
  CHECK(env.va(d::kAmdgpuVaOpClear, 0, base, 0, 4097, 0) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpClear, 0, base - 0x100000, 0, 0x200000 + 16 * 4096, 0) == 0);
  list.clear();
  CHECK(env.file->mappings(list) && list.count() == 0);
  for (uint64_t p = 0; p < 16; ++p) CHECK(env.entry(base + p * 4096) == 0);
  // DELAY_UPDATE: nothing written until a commit (or a later update); an unmap's clear waits as well.
  CHECK(env.va(d::kAmdgpuVaOpMap, a, base, 0, 4096, kRw | d::kAmdgpuVmDelayUpdate) == 0);
  CHECK(env.entry(base) == 0);
  CHECK(env.file->commit() == 0 && env.entry(base) != 0);
  CHECK(env.va(d::kAmdgpuVaOpUnmap, a, base, 0, 0, d::kAmdgpuVmDelayUpdate) == 0);
  CHECK(env.entry(base) != 0 && env.file->pending_frees() == 1);
  CHECK(env.va(d::kAmdgpuVaOpMap, b, base + 0x100000, 0, 4096, kRw) == 0);   // an update clears what was freed before
  CHECK(env.entry(base) == 0 && env.file->pending_frees() == 0);
  // GET_MAPPING_INFO lists written mappings before pending ones.
  CHECK(env.va(d::kAmdgpuVaOpMap, b, base + 0x200000, 0, 4096, kRw | d::kAmdgpuVmDelayUpdate) == 0);
  uint32_t room = 2;
  CHECK(env.op(b, d::kAmdgpuGemOpGetMappingInfo, FilePlatform::kUserBase, &room) == 0 && room == 2);
  CHECK(env.user64(FilePlatform::kUserBase) == base + 0x100000 && env.user64(FilePlatform::kUserBase + 32) == base + 0x200000);
}

void test_va_prt_and_generations() {
  {
    Env env;
    constexpr uint64_t base = 0x20000000ull;
    CHECK(env.va(d::kAmdgpuVaOpMap, 0, base, 0, 3 * 4096, d::kAmdgpuVmPagePrt) == 0);
    for (uint64_t p = 0; p < 3; ++p) CHECK(env.entry(base + p * 4096) == prt_entry(GmcGeneration::kGc11).value());
    CHECK(env.va(d::kAmdgpuVaOpMap, 0, base + 4096, 0, 4096, d::kAmdgpuVmPagePrt) == uapi_err::kEinval);   // overlap
    CHECK(env.va(d::kAmdgpuVaOpUnmap, 0, base + 4096, 0, 0, d::kAmdgpuVmPagePrt) == uapi_err::kEnoent);
    CHECK(env.va(d::kAmdgpuVaOpUnmap, 0, base, 0, 0, d::kAmdgpuVmPagePrt) == 0);
    CHECK(env.entry(base) == 0);
  }
  // GC 10.1: RW is not a type there (NC), NOALLOC is not a bit before 10.3 (dropped); 10.3 keeps NOALLOC.
  {
    Env env(GmcGeneration::kGc10, gc(10, 1, 10), true, d::kAmdgpuFamilyNv);
    uint32_t h = 0;
    CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
    CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw | d::kAmdgpuVmMtypeRw | d::kAmdgpuVmPageNoalloc) == 0);
    const uint64_t e = env.entry(0x100000);
    CHECK(e != 0 && mtype_of(GmcGeneration::kGc10, e).value_or(Mtype::kUc) == Mtype::kNc && (e & pte::kNoAlloc) == 0);
    Env env3(GmcGeneration::kGc10, gc(10, 3, 0), true, d::kAmdgpuFamilyNv);
    CHECK(env3.create(4096, d::kAmdgpuGemDomainGtt, d::kAmdgpuGemCreateCoherent, &h) == 0);
    CHECK(env3.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw | d::kAmdgpuVmMtypeWc | d::kAmdgpuVmPageNoalloc) == 0);
    const uint64_t e3 = env3.entry(0x100000);
    CHECK((e3 & pte::kNoAlloc) != 0 && mtype_of(GmcGeneration::kGc10, e3).value_or(Mtype::kNc) == Mtype::kUc);   // COHERENT: UC
  }
  // GC 9.4.x: the MTYPE comes from the family unit's resolver; without one the entries stay unwritten until there is.
  {
    Env env(GmcGeneration::kGc9, gc(9, 4, 2), true, d::kAmdgpuFamilyAi);
    uint32_t h = 0;
    CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
    env.fp.resolve = false;
    CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw) == 0);   // accepted; writing it failed and stays pending
    CHECK(env.entry(0x100000) == 0 && env.file->commit() == uapi_err::kEinval);
    env.fp.resolve = true;
    env.fp.resolved = Mtype::kRw;
    CHECK(env.file->commit() == 0);
    CHECK(mtype_of(GmcGeneration::kGc9, env.entry(0x100000)).value_or(Mtype::kNc) != Mtype::kNc);
  }
  // GC 12.0: TMZ and DCC from the buffer, IS_PTE on every entry.
  {
    Env env(GmcGeneration::kGc12_0, gc(12, 0, 0), true, d::kAmdgpuFamilyGc1200);
    uint32_t h = 0;
    CHECK(env.create(4096, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateEncrypted | d::kAmdgpuGemCreateGfx12Dcc, &h) == 0);
    CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw) == 0);
    const uint64_t e = env.entry(0x100000);
    CHECK((e & pte::kTmz) && (e & pte::kDccGc12) && (e & pte::kIsPteGc12));
  }
  // No VM tables yet: mappings are kept and written once there are.
  {
    Env env(GmcGeneration::kGc11, gc(11, 0, 0), false);
    uint32_t h = 0;
    CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
    CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw) == 0);
    CHECK(env.vm->initialize() == VmError::kNone && env.entry(0x100000) == 0);
    CHECK(env.file->commit() == 0 && env.entry(0x100000) != 0);
  }
  // A CPU-domain buffer and a GDS buffer get no entries (the GPU does not reach them through the page tables).
  {
    Env env;
    uint32_t h = 0;
    CHECK(env.create(4096, d::kAmdgpuGemDomainCpu, 0, &h) == 0);
    CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw) == 0 && env.entry(0x100000) == 0);
    // Moving it to GTT (SET_PLACEMENT, then validation) writes them.
    CHECK(env.op(h, d::kAmdgpuGemOpSetPlacement, d::kAmdgpuGemDomainGtt) == 0);
    CHECK(env.file->validate(*env.file->lookup(h)) == 0 && env.file->lookup(h)->place() == GemPlace::kGtt);
    CHECK((env.entry(0x100000) & kGttPte) == kGttPte);
  }
}

void test_va_syncobjs() {
  Env env;
  uint32_t h = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
  const uint64_t list = FilePlatform::kUserBase;
  auto put_handles = [&](std::vector<uint32_t> v) {
    for (size_t i = 0; i < v.size(); ++i)
      for (int b = 0; b < 4; ++b) env.fp.user[i * 4 + b] = static_cast<uint8_t>(v[i] >> (8 * b));
  };
  put_handles({7});
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw, 0, 0, 1, list) == uapi_err::kEnoent);
  env.sync.fences[7] = AmdFenceRef();
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw, 0, 0, 1, list) == uapi_err::kEinval);   // no fence
  put_handles({0});
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw, 0, 0, 1, list) == uapi_err::kEinval);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw, 0, 0, 1, 0x10) == uapi_err::kEfault);
  // A count far past the array: EFAULT, read in chunks (never a buffer of the caller's size), before any handle is looked at.
  put_handles({0});
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw, 0, 0, 0xFFFFFFFFu, list) == uapi_err::kEfault);
  // A pending input fence is waited for before the VM changes.
  env.sync.fences[7] = AmdFenceRef::make(env.arena);
  AmdFenceRef pending = env.sync.fences[7];
  put_handles({7});
  std::thread signaller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    pending->signal();
  });
  const auto start = std::chrono::steady_clock::now();
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 4096, kRw, 0, 0, 1, list) == 0);
  CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(15));
  signaller.join();
  // The output: an unknown handle is ENOENT; a known one gets the (signalled) update fence at the point.
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x200000, 0, 4096, kRw, 9) == uapi_err::kEnoent);
  env.sync.fences[9] = AmdFenceRef();
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x200000, 0, 4096, kRw, 9, 42) == 0);
  CHECK(env.sync.signalled.size() == 1 && env.sync.signalled[0].first == 9 && env.sync.signalled[0].second == 42);
  // Without a sync-object layer every handle is unknown.
  env.fp.sync = nullptr;
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x300000, 0, 4096, kRw, 9) == uapi_err::kEnoent);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x300000, 0, 4096, kRw, 0, 0, 1, list) == uapi_err::kEnoent);
}

// --- GEM_METADATA, GEM_OP, GEM_WAIT_IDLE -------------------------------------------------------------------------------------------

void test_metadata() {
  namespace f = d::drm_amdgpu_gem_metadata;
  Env env;
  uint32_t h = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, 0, &h) == 0);
  Args<f::kSize> a;
  a.put(f::handle, h);
  a.put(f::op, d::kAmdgpuGemMetadataOpSetMetadata);
  a.put(f::data_tiling_info, tiling_set(d::kAmdgpuTilingTileSplitShift, d::kAmdgpuTilingTileSplitMask, 7) | 0x8000000000000000ull);
  a.put(f::data_flags, 0x55);
  a.put(f::data_data_size_bytes, 12);
  for (uint32_t i = 0; i < 12; ++i) a.put(f::data_data, 0x100 + i, i);
  CHECK(env.file->gem_metadata(a.v()) == 0);   // GC 11: tile split 7 is fine
  Args<f::kSize> g;
  g.put(f::handle, h);
  g.put(f::op, d::kAmdgpuGemMetadataOpGetMetadata);
  CHECK(env.file->gem_metadata(g.v()) == 0);
  CHECK(g.get(f::data_data_size_bytes) == 12 && g.get(f::data_flags) == 0x55 && g.get(f::data_tiling_info) == a.get(f::data_tiling_info));
  for (uint32_t i = 0; i < 3; ++i) CHECK(uapi_get(ConstByteView(g.b, f::kSize), f::data_data, i).value_or(0) == 0x100 + i);
  CHECK(uapi_get(ConstByteView(g.b, f::kSize), f::data_data, 3).value_or(1) == 0);
  a.put(f::data_data_size_bytes, 257);
  CHECK(env.file->gem_metadata(a.v()) == uapi_err::kEinval);
  a.put(f::handle, 50);
  CHECK(env.file->gem_metadata(a.v()) == uapi_err::kEnoent);
  // Unknown operations do nothing.
  Args<f::kSize> u;
  u.put(f::handle, h);
  u.put(f::op, 9);
  CHECK(env.file->gem_metadata(u.v()) == 0);
  // Size 0 drops the metadata.
  Args<f::kSize> z;
  z.put(f::handle, h);
  z.put(f::op, d::kAmdgpuGemMetadataOpSetMetadata);
  CHECK(env.file->gem_metadata(z.v()) == 0);
  CHECK(env.file->gem_metadata(g.v()) == 0 && g.get(f::data_data_size_bytes) == 0 && g.get(f::data_tiling_info) == 0);
  // Out of memory leaves a buffer without metadata as it was.
  uint32_t fresh = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, 0, &fresh) == 0);
  a.put(f::handle, fresh);
  a.put(f::data_data_size_bytes, 200);
  env.arena.fail_after(0);
  const int r = env.file->gem_metadata(a.v());
  env.arena.clear_failures();
  CHECK(r == uapi_err::kEnomem);
  g.put(f::handle, fresh);
  CHECK(env.file->gem_metadata(g.v()) == 0 && g.get(f::data_data_size_bytes) == 0);
}

void test_metadata_old_family() {
  namespace f = d::drm_amdgpu_gem_metadata;
  // The tiling rule depends on the family only: a GC 11 device configured as Carrizo shows it.
  Env env(GmcGeneration::kGc11, gc(11, 0, 0), true, d::kAmdgpuFamilyCz);
  uint32_t h = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, 0, &h) == 0);
  Args<f::kSize> a;
  a.put(f::handle, h);
  a.put(f::op, d::kAmdgpuGemMetadataOpSetMetadata);
  a.put(f::data_tiling_info, tiling_set(d::kAmdgpuTilingTileSplitShift, d::kAmdgpuTilingTileSplitMask, 7));
  CHECK(env.file->gem_metadata(a.v()) == uapi_err::kEinval);
  a.put(f::data_tiling_info, tiling_set(d::kAmdgpuTilingTileSplitShift, d::kAmdgpuTilingTileSplitMask, 6));
  CHECK(env.file->gem_metadata(a.v()) == 0);
}

void test_gem_op() {
  Env env;
  uint32_t h = 0;
  CHECK(env.create(10000, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuGttUswc | d::kAmdgpuGemCreateExplicitSync, &h, 100) == 0);
  CHECK(env.op(h, 9, 0) == uapi_err::kEinval);
  CHECK(env.op(h, d::kAmdgpuGemOpGetGemCreateInfo, FilePlatform::kUserBase, nullptr, 1) == uapi_err::kEinval);   // padding
  CHECK(env.op(99, d::kAmdgpuGemOpGetGemCreateInfo, FilePlatform::kUserBase) == uapi_err::kEnoent);
  CHECK(env.op(h, d::kAmdgpuGemOpGetGemCreateInfo, FilePlatform::kUserBase) == 0);
  namespace c = d::drm_amdgpu_gem_create_in;
  CHECK(env.user64(FilePlatform::kUserBase + c::bo_size.offset) == 12288);
  CHECK(env.user64(FilePlatform::kUserBase + c::alignment.offset) == 4096);
  CHECK(env.user64(FilePlatform::kUserBase + c::domains.offset) == d::kAmdgpuGemDomainVram);
  CHECK(env.user64(FilePlatform::kUserBase + c::domain_flags.offset) ==
        (d::kAmdgpuGemCreateCpuGttUswc | d::kAmdgpuGemCreateExplicitSync | d::kAmdgpuGemCreateVramCleared |
         d::kAmdgpuGemCreateVramWipeOnRelease));
  CHECK(env.op(h, d::kAmdgpuGemOpGetGemCreateInfo, 0x20) == uapi_err::kEfault);
  // SET_PLACEMENT: only VRAM/GTT/CPU are kept; VRAM alone allows GTT; the move happens at validation, with the data.
  const AmdGemRef o = env.file->lookup(h);
  for (uint64_t i = 0; i < 12288; ++i) env.devp.vram[o->placement().offset + i] = static_cast<uint8_t>(i ^ 0x5A);
  CHECK(env.va(d::kAmdgpuVaOpMap, h, 0x100000, 0, 12288, kRw) == 0);
  CHECK(env.op(h, d::kAmdgpuGemOpSetPlacement, d::kAmdgpuGemDomainGtt | d::kAmdgpuGemDomainGds | (1ull << 40)) == 0);
  CHECK(o->preferred_domains() == d::kAmdgpuGemDomainGtt && o->allowed_domains() == d::kAmdgpuGemDomainGtt);
  CHECK(o->place() == GemPlace::kVram);
  CHECK(env.file->validate(*o) == 0 && o->place() == GemPlace::kGtt);
  List<GemSegment> s(env.arena);
  CHECK(o->segments(0, 12288, s) && s.count() == 1);
  const uint8_t* bytes = hardware::driver::dma_pointer(s[0].address);
  for (uint64_t i = 0; i < 12288; ++i) CHECK(bytes[i] == static_cast<uint8_t>(i ^ 0x5A));
  // The mapping was rewritten: system memory, not snooped (USWC).
  const uint64_t e = env.entry(0x100000);
  CHECK((e & env.profile.pte_address_mask) == s[0].address && (e & pte::kSystem) && !(e & pte::kSnooped));
  CHECK(env.op(h, d::kAmdgpuGemOpSetPlacement, d::kAmdgpuGemDomainVram) == 0);
  CHECK(o->allowed_domains() == (d::kAmdgpuGemDomainVram | d::kAmdgpuGemDomainGtt));
  CHECK(env.file->validate(*o) == 0 && o->place() == GemPlace::kGtt);   // GTT is allowed: it stays
  // A failed copy leaves the buffer where it was.
  CHECK(env.op(h, d::kAmdgpuGemOpSetPlacement, d::kAmdgpuGemDomainCpu) == 0);
  env.devp.fail_copy = -5;
  CHECK(env.file->validate(*o) == -5 && o->place() == GemPlace::kGtt);
  CHECK(env.file->validate(*o) == 0 && o->place() == GemPlace::kCpu && env.entry(0x100000) == 0);
}

void test_wait_idle_and_release() {
  namespace f = d::drm_amdgpu_gem_wait_idle;
  Env env;
  uint32_t h = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainVram, 0, &h) == 0);
  AmdGemRef o = env.file->lookup(h);
  AmdFenceRef fence = AmdFenceRef::make(env.arena);
  CHECK(o->reservation().add(fence, FenceUsage::kWrite));
  AmdFenceRef bookkeep = AmdFenceRef::make(env.arena);
  CHECK(o->reservation().add(bookkeep, FenceUsage::kBookkeep));   // not waited for by WAIT_IDLE
  Args<f::kSize> a;
  a.put(f::in_handle, h);
  a.put(f::in_timeout, 0);
  CHECK(env.file->gem_wait_idle(a.v()) == 0 && a.get(f::out_status) == 1);
  a.put(f::in_handle, h);
  a.put(f::in_timeout, 1000);   // long past
  CHECK(env.file->gem_wait_idle(a.v()) == 0 && a.get(f::out_status) == 1);
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fence->signal();
  });
  a.put(f::in_handle, h);
  a.put(f::in_timeout, ~0ull);   // no limit
  CHECK(env.file->gem_wait_idle(a.v()) == 0 && a.get(f::out_status) == 0);
  t.join();
  a.put(f::in_handle, 42);
  CHECK(env.file->gem_wait_idle(a.v()) == uapi_err::kEnoent);
  // Released while the bookkeeping fence is pending: the VRAM waits for it, then is wiped and given back.
  const uint64_t free_before = env.device->vram_free();
  const int clears = env.devp.clears;
  o.reset();
  CHECK(env.file->close_handle(h) == 0);
  CHECK(env.device->retired() == 1 && env.device->vram_free() == free_before);
  env.device->reap();
  CHECK(env.device->retired() == 1);
  bookkeep->signal();
  env.device->reap();
  CHECK(env.device->retired() == 0 && env.device->vram_free() == free_before + 4096 && env.devp.clears == clears + 1);
  // Reservation rules: a signalled fence is not kept; the same fence keeps the stronger usage.
  AmdCoreReservation r(env.arena);
  AmdFenceRef done = amd_signaled_fence(env.arena);
  CHECK(r.add(done, FenceUsage::kWrite) && r.count() == 0);
  AmdFenceRef p = AmdFenceRef::make(env.arena);
  CHECK(r.add(p, FenceUsage::kBookkeep) && r.add(p, FenceUsage::kKernel) && r.count() == 1 && !r.idle(FenceUsage::kKernel));
  p->signal(-5);
  CHECK(r.idle(FenceUsage::kKernel) && p->error() == -5);
  p->signal(0);
  CHECK(p->error() == -5);
}

void test_bo_list_through_file() {
  Env env;
  uint32_t a = 0, b = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGds, 0, &a) == 0);
  CHECK(env.create(8192, d::kAmdgpuGemDomainGtt, 0, &b) == 0);
  AmdCoreBoListManager lists(env.arena, *env.file);
  for (int i = 0; i < 4; ++i) env.fp.user[i] = 0;
  env.fp.user[0] = static_cast<uint8_t>(a);
  env.fp.user[4] = 3;
  env.fp.user[8] = static_cast<uint8_t>(b);
  env.fp.user[12] = 1;
  namespace f = d::drm_amdgpu_bo_list;
  Args<f::kSize> l;
  l.put(f::in_operation, d::kAmdgpuBoListOpCreate);
  l.put(f::in_bo_number, 2);
  l.put(f::in_bo_info_size, 8);
  l.put(f::in_bo_info_ptr, FilePlatform::kUserBase);
  CHECK(lists.ioctl(l.v()) == 0);
  const uint32_t handle = static_cast<uint32_t>(l.get(f::out_list_handle));
  SharedPointer<AmdCoreBoList> list = lists.get(handle);
  CHECK(list && list->entries().size() == 2 && list->gds() != 0);
  CHECK(env.file->held(list->gds()).get() == env.file->lookup(a).get());
  // The list holds the buffer after its handle is gone.
  CHECK(env.file->close_handle(a) == 0);
  const uint64_t gds = list->gds();
  CHECK(env.file->held(gds));
  Args<f::kSize> del;
  del.put(f::in_operation, d::kAmdgpuBoListOpDestroy);
  del.put(f::in_list_handle, handle);
  CHECK(lists.ioctl(del.v()) == 0);
  list.reset();
  CHECK(!env.file->held(gds));
}

// --- failures, bit flips, threads ------------------------------------------------------------------------------------------------

void test_out_of_memory() {
  Env env;
  uint32_t first = 0;
  CHECK(env.create(4096, d::kAmdgpuGemDomainGtt, 0, &first) == 0);
  bool succeeded = false;
  for (uint32_t i = 0; i < 400 && !succeeded; ++i) {
    const uint32_t handles = env.file->handle_count();
    env.arena.fail_after(i);
    uint32_t h = 0;
    const int r = env.create(5 << 20, d::kAmdgpuGemDomainGtt, 0, &h);
    int m = -1;
    if (r == 0) m = env.va(d::kAmdgpuVaOpMap, h, 0x40000000ull + uint64_t{i} * 0x1000000, 0, 5 << 20, kRw);
    env.arena.clear_failures();
    CHECK(r == 0 || r == uapi_err::kEnomem);
    if (r != 0) CHECK(env.file->handle_count() == handles);
    if (r == 0) {
      CHECK(m == 0 || m == uapi_err::kEnomem);
      // A mapping that could not be written stays pending; commit writes it now that memory is back.
      CHECK(env.file->commit() == 0);
      if (m == 0) {
        CHECK(env.entry(0x40000000ull + uint64_t{i} * 0x1000000) != 0);
        succeeded = true;
      }
      CHECK(env.file->close_handle(h) == 0);
    }
  }
  CHECK(succeeded);
  CHECK(env.device->gtt_used() == 4096);
}

void check_invariants(Env& env) {
  List<AmdGemMapping> list(env.arena);
  CHECK(env.file->mappings(list));
  for (uint64_t i = 0; i < list.count(); ++i) {
    CHECK(list[i].start <= list[i].last);
    if (i > 0) CHECK(list[i - 1].last < list[i].start);
    if (list[i].bo) CHECK(list[i].offset + (list[i].last - list[i].start + 1) * 4096 <= list[i].bo->size());
  }
}

void test_bit_flips() {
  Env env;
  uint32_t h = 0;
  CHECK(env.create(1 << 20, d::kAmdgpuGemDomainGtt, 0, &h) == 0);
  std::mt19937_64 rng(11);
  namespace f = d::drm_amdgpu_gem_va;
  Args<f::kSize> base;
  base.put(f::handle, h);
  base.put(f::operation, d::kAmdgpuVaOpMap);
  base.put(f::flags, kRw);
  base.put(f::va_address, 0x1000000);
  base.put(f::offset_in_bo, 0);
  base.put(f::map_size, 1 << 20);
  for (int round = 0; round < 3000; ++round) {
    Args<f::kSize> a = base;
    const int flips = 1 + static_cast<int>(rng() % 3);
    for (int k = 0; k < flips; ++k) {
      const uint64_t bit = rng() % (f::kSize * 8);
      a.b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    }
    if (rng() % 2) a.put(f::operation, 1 + rng() % 4);
    (void)env.file->gem_va(a.v());
    check_invariants(env);
  }
  // Every mapping that is written has its entries; clearing everything leaves no entry behind in what was mapped.
  List<AmdGemMapping> list(env.arena);
  CHECK(env.file->mappings(list));
  CHECK(env.file->commit() == 0 || true);
  for (const AmdGemMapping& m : list.view()) {
    if (m.written != 0) CHECK(env.entry(va_canonical(m.start << 12, 48)) != 0);
  }
  CHECK(env.va(d::kAmdgpuVaOpClear, 0, 0x10000, 0, (env.cfg.max_pfn << 12) - gem::kVaReservedTop - 0x10000, 0) == 0);
  for (const AmdGemMapping& m : list.view()) CHECK(env.entry(va_canonical(m.start << 12, 48)) == 0);
  // Random GEM_CREATE and GEM_OP arguments.
  for (int round = 0; round < 2000; ++round) {
    namespace c = d::drm_amdgpu_gem_create;
    Args<c::kSize> a;
    a.put(c::in_bo_size, rng() % (1 << 16));
    a.put(c::in_alignment, rng() % 3 == 0 ? rng() : rng() % 65536);
    a.put(c::in_domains, uint64_t{1} << (rng() % 10));
    a.put(c::in_domain_flags, uint64_t{1} << (rng() % 20));
    uint32_t made = 0;
    if (env.file->gem_create(a.v()) == 0) {
      made = static_cast<uint32_t>(a.get(c::out_handle));
      uint32_t room = static_cast<uint32_t>(rng() % 4);
      (void)env.op(made, static_cast<uint32_t>(rng() % 4), FilePlatform::kUserBase + rng() % 128, &room);
      CHECK(env.file->close_handle(made) == 0);
    }
  }
  CHECK(env.file->handle_count() == 1);
}

void test_threads() {
  Env env;
  AmdCoreVm vm2(env.arena, *env.format);
  CHECK(vm2.initialize() == VmError::kNone);
  FilePlatform fp2(env.arena);
  AmdCoreGemFile file2(*env.device, fp2, vm2);
  std::atomic<int> failures{0};
  auto worker = [&](AmdCoreGemFile* file, AmdCoreVm* vm, int id) {
    for (int i = 0; i < 150; ++i) {
      namespace c = d::drm_amdgpu_gem_create;
      Args<c::kSize> a;
      a.put(c::in_bo_size, 8192);
      a.put(c::in_domains, i % 2 ? d::kAmdgpuGemDomainVram : d::kAmdgpuGemDomainGtt);
      if (file->gem_create(a.v()) != 0) {
        ++failures;
        continue;
      }
      const uint32_t h = static_cast<uint32_t>(a.get(c::out_handle));
      const uint64_t va = 0x100000000ull * (id + 1) + uint64_t(i) * 0x10000;
      namespace f = d::drm_amdgpu_gem_va;
      Args<f::kSize> m;
      m.put(f::handle, h);
      m.put(f::operation, d::kAmdgpuVaOpMap);
      m.put(f::flags, kRw);
      m.put(f::va_address, va);
      m.put(f::map_size, 8192);
      if (file->gem_va(m.v()) != 0) ++failures;
      if (!vm->translate(va).has_value()) ++failures;
      m.put(f::operation, d::kAmdgpuVaOpUnmap);
      if (file->gem_va(m.v()) != 0) ++failures;
      if (vm->translate(va).has_value()) ++failures;
      if (file->close_handle(h) != 0) ++failures;
    }
  };
  // Two threads on each file share its VM; each file's VM is its own.
  std::vector<std::thread> threads;
  threads.emplace_back(worker, env.file.get(), env.vm.get(), 0);
  threads.emplace_back(worker, env.file.get(), env.vm.get(), 1);
  threads.emplace_back(worker, &file2, &vm2, 2);
  threads.emplace_back(worker, &file2, &vm2, 3);
  for (auto& t : threads) t.join();
  CHECK(failures.load() == 0);
  CHECK(env.file->handle_count() == 0 && file2.handle_count() == 0 && env.device->gtt_used() == 0);
  CHECK(env.device->vram_free() == kVram);
}

// --- eviction --------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kMiB4 = 4ull << 20;

uint64_t vram_pte_address(Env& env, uint64_t va) { return env.entry(va) & pte::kPdeAddressMask & env.profile.pte_address_mask; }

// The first `bytes` of a buffer read back from wherever it is (VRAM model or system memory).
bool holds_pattern(Env& env, const AmdGemRef& o, uint64_t bytes, uint8_t seed) {
  List<GemSegment> segs(env.arena);
  if (!o->segments(0, bytes, segs)) return false;
  uint64_t i = 0;
  for (const GemSegment& sg : segs.view()) {
    for (uint64_t k = 0; k < sg.bytes; ++k, ++i) {
      const uint8_t want = static_cast<uint8_t>(i * 13 + seed);
      const uint8_t got = sg.place == GemPlace::kVram ? env.devp.vram[sg.address + k] : hardware::driver::dma_pointer(sg.address)[k];
      if (got != want) return false;
    }
  }
  return true;
}

void fill_vram(Env& env, const AmdGemRef& o, uint64_t bytes, uint8_t seed) {
  for (uint64_t i = 0; i < bytes; ++i) env.devp.vram[o->placement().offset + i] = static_cast<uint8_t>(i * 13 + seed);
}

void test_eviction_lru_and_return() {
  Env env;
  uint32_t a[4] = {};
  for (uint32_t& h : a) CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &h) == 0);
  for (uint32_t h : a) CHECK(env.file->lookup(h)->place() == GemPlace::kVram);
  CHECK(env.device->vram_free() == 0 && env.device->evictions() == 0);
  // Validation stamps the LRU: a[0] becomes the newest, a[1] the oldest.
  const AmdGemRef a0 = env.file->lookup(a[0]), a1 = env.file->lookup(a[1]);
  CHECK(env.file->validate(*a0) == 0 && a0->lru() > env.file->lookup(a[3])->lru());
  fill_vram(env, a1, 65536, 3);
  CHECK(env.va(d::kAmdgpuVaOpMap, a[1], 0x400000, 0, 65536, kRw) == 0);
  CHECK(vram_pte_address(env, 0x400000) == kVramBase + a1->placement().offset);
  const uint64_t old_offset = a1->placement().offset;
  const uint32_t generation = a1->generation();
  const int unmaps = env.devp.unmaps;
  const int flushes = env.fp.flushes;
  // A new VRAM buffer: the oldest one goes to GTT with its data, its CPU mappings down and its GPU mapping rewritten at once.
  uint32_t b = 0;
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &b) == 0);
  AmdGemRef bo = env.file->lookup(b);
  CHECK(bo->place() == GemPlace::kVram && bo->placement().offset == old_offset);
  CHECK(a1->place() == GemPlace::kGtt && a1->evicted() && a1->generation() != generation && env.device->evictions() == 1);
  CHECK(env.device->bytes_moved() == kMiB4);
  CHECK(env.fp.suspends == 1 && env.fp.suspended == 0);   // the file's user queues were stopped around the move
  CHECK(holds_pattern(env, a1, 65536, 3));
  CHECK(env.devp.unmaps == unmaps + 1 && env.devp.last_unmap_offset == a1->mmap_offset());
  List<GemSegment> segs(env.arena);
  CHECK(a1->segments(0, 4096, segs) && segs.count() == 1);
  CHECK((env.entry(0x400000) & env.profile.pte_address_mask) == segs[0].address && (env.entry(0x400000) & pte::kSystem) != 0);
  CHECK(env.fp.flushes > flushes);
  for (uint32_t h : {a[0], a[2], a[3]}) CHECK(env.file->lookup(h)->place() == GemPlace::kVram && !env.file->lookup(h)->evicted());
  // Validated with VRAM still full: it stays in GTT (nothing is evicted to bring it back).
  CHECK(env.file->validate(*a1) == 0 && a1->place() == GemPlace::kGtt && a1->evicted() && env.device->evictions() == 1);
  // With room again it goes back at its next validation, with its data, and the mapping follows.
  bo.reset();
  CHECK(env.file->close_handle(b) == 0);
  CHECK(env.file->validate(*a1) == 0 && a1->place() == GemPlace::kVram && !a1->evicted());
  CHECK(holds_pattern(env, a1, 65536, 3));
  CHECK(vram_pte_address(env, 0x400000) == kVramBase + a1->placement().offset);
  // A buffer that is not evicted keeps the old rule: a GTT buffer allowed in GTT stays where it is.
  CHECK(env.device->evictions() == 1);
}

void test_eviction_holds_pins_and_fences() {
  Env env;
  uint32_t a[4] = {};
  for (uint32_t& h : a) CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &h) == 0);
  // Every buffer held by a submission: nothing can go, and a VRAM-only buffer ends in GTT through the ioctl's retry.
  for (uint32_t h : a) CHECK(env.file->validate(*env.file->lookup(h), true) == 0);
  uint32_t c = 0;
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &c) == 0 && env.file->lookup(c)->place() == GemPlace::kGtt);
  CHECK(env.device->evictions() == 0);
  CHECK(env.file->close_handle(c) == 0);
  // Holds nest per submission; pins keep a buffer regardless.
  for (uint32_t h : a) env.device->unhold(*env.file->lookup(h));
  env.device->unhold(*env.file->lookup(a[0]));   // more unholds than holds are harmless
  CHECK(env.file->pin(*env.file->lookup(a[0]), d::kAmdgpuGemDomainVram) == 0 && env.file->lookup(a[0])->pinned());
  CHECK(env.file->pin(*env.file->lookup(a[0]), d::kAmdgpuGemDomainVram) == 0);                     // nested
  CHECK(env.file->pin(*env.file->lookup(a[0]), d::kAmdgpuGemDomainGtt) == uapi_err::kEinval);      // elsewhere than the first
  CHECK(env.file->pin(*env.file->lookup(a[1]), 0) == uapi_err::kEinval);
  CHECK(env.file->unpin(*env.file->lookup(a[1])) == uapi_err::kEinval);
  // The oldest unpinned buffer is a[1]; it has a fence still running: the eviction waits for it before taking its data.
  const AmdGemRef a1 = env.file->lookup(a[1]);
  AmdFenceRef fence = AmdFenceRef::make(env.arena);
  CHECK(a1->reservation().add(fence, FenceUsage::kWrite));
  std::atomic<bool> signalled{false};
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    signalled = true;
    fence->signal();
  });
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &c) == 0);
  CHECK(signalled.load() && a1->place() == GemPlace::kGtt && env.file->lookup(a[0])->place() == GemPlace::kVram);
  t.join();
  // A pinned buffer in invisible VRAM cannot follow a CPU access.
  Env env2;
  uint32_t vis = 0, hid = 0;
  CHECK(env2.create(kVisible, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateCpuAccessRequired, &vis) == 0);
  CHECK(env2.create(4096, d::kAmdgpuGemDomainVram, 0, &hid) == 0);   // the visible part is full: invisible
  const AmdGemRef h2 = env2.file->lookup(hid);
  CHECK(!h2->placement().visible && env2.file->pin(*h2, d::kAmdgpuGemDomainVram) == 0);
  AmdCoreGemFile::CpuPage page;
  CHECK(env2.file->cpu_fault(*h2, 0, &page) == uapi_err::kEfault && !h2->placement().visible);
  CHECK(env2.file->unpin(*h2) == 0 && !h2->pinned());
  // Unpinned, the CPU access evicts the visible buffer to make room (TTM's eviction for the visible placement).
  CHECK(env2.file->cpu_fault(*h2, 0, &page) == 0 && h2->placement().visible);
  CHECK(env2.file->lookup(vis)->place() == GemPlace::kGtt && env2.device->evictions() == 1);
  CHECK(env2.device->vram_cpu_page_faults() == 1 && env2.device->bytes_moved() == kVisible + 4096);
  // User memory cannot be pinned.
  env2.fp.back(0x20000000, 4096);
  uint32_t uh = 0;
  CHECK(userptr(env2, 0x20000000, 4096, d::kAmdgpuGemUserptrRegister | d::kAmdgpuGemUserptrAnononly, &uh) == 0);
  CHECK(env2.file->pin(*env2.file->lookup(uh), d::kAmdgpuGemDomainGtt) == uapi_err::kEperm);
}

void test_eviction_discardable_and_gtt() {
  Env env;
  uint32_t disc = 0, rest = 0, r2 = 0, r3 = 0;
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateDiscardable, &disc) == 0);
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &rest) == 0);
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &r2) == 0 && env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &r3) == 0);
  CHECK(env.device->vram_free() == 0);
  const AmdGemRef dbo = env.file->lookup(disc);
  CHECK(env.va(d::kAmdgpuVaOpMap, disc, 0x400000, 0, 8192, kRw) == 0 && env.entry(0x400000) != 0);
  fill_vram(env, dbo, 8192, 9);
  const int clears = env.devp.clears;
  // The discardable buffer is the oldest: it loses its memory (wiped on release) instead of being copied, and its range unmapped.
  uint32_t n = 0;
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &n) == 0 && env.file->lookup(n)->place() == GemPlace::kVram);
  CHECK(dbo->place() == GemPlace::kNone && dbo->evicted() && env.entry(0x400000) == 0 && env.devp.clears >= clears + 1);
  // Validated again: VRAM is full of newer buffers, so the oldest of them (`rest`) goes to GTT; the buffer comes back cleared.
  CHECK(env.file->validate(*dbo) == 0 && dbo->place() == GemPlace::kVram && !dbo->evicted());
  CHECK(env.file->lookup(rest)->place() == GemPlace::kGtt && env.device->evictions() == 2);
  for (uint64_t i = 0; i < 8192; ++i) CHECK(env.devp.vram[dbo->placement().offset + i] == 0);
  CHECK(vram_pte_address(env, 0x400000) == kVramBase + dbo->placement().offset);

  // GTT full: the oldest GTT buffer goes to system memory the GPU does not reach (its range loses its entries) and comes back to
  // GTT at its next validation, evicting the next oldest.
  Env g;
  uint32_t gh[4] = {};
  for (uint32_t i = 0; i < 3; ++i) CHECK(g.create(20ull << 20, d::kAmdgpuGemDomainGtt, 0, &gh[i]) == 0);
  CHECK(g.va(d::kAmdgpuVaOpMap, gh[0], 0x400000, 0, 4096, kRw) == 0 && (g.entry(0x400000) & pte::kSystem) != 0);
  CHECK(g.create(20ull << 20, d::kAmdgpuGemDomainGtt, 0, &gh[3]) == 0);
  AmdGemRef g0 = g.file->lookup(gh[0]);
  CHECK(g0->place() == GemPlace::kCpu && g0->evicted() && g.entry(0x400000) == 0);
  CHECK(g.device->gtt_used() == (60ull << 20) && g.device->cpu_used() == (20ull << 20) && g.device->evictions() == 1);
  CHECK(g.file->validate(*g0) == 0 && g0->place() == GemPlace::kGtt && !g0->evicted() && (g.entry(0x400000) & pte::kSystem) != 0);
  CHECK(g.file->lookup(gh[1])->place() == GemPlace::kCpu && g.device->cpu_used() == (20ull << 20));
  CHECK(g.device->evictions() == 2);
  g0.reset();
  for (uint32_t h : gh) CHECK(g.file->close_handle(h) == 0);
  CHECK(g.device->gtt_used() == 0 && g.device->cpu_used() == 0);
}

void test_eviction_other_file_and_trylock() {
  Env env;
  AmdCoreVm vm2(env.arena, *env.format);
  CHECK(vm2.initialize() == VmError::kNone);
  FilePlatform fp2(env.arena);
  {
    AmdCoreGemFile file2(*env.device, fp2, vm2);
    namespace c = d::drm_amdgpu_gem_create;
    Args<c::kSize> a;
    a.put(c::in_bo_size, kVram - kVisible);
    a.put(c::in_domains, d::kAmdgpuGemDomainVram);
    a.put(c::in_domain_flags, d::kAmdgpuGemCreateNoCpuAccess);   // all of invisible VRAM
    CHECK(file2.gem_create(a.v()) == 0);
    const uint32_t h2 = static_cast<uint32_t>(a.get(c::out_handle));
    const AmdGemRef other = file2.lookup(h2);
    CHECK(other->place() == GemPlace::kVram);
    namespace f = d::drm_amdgpu_gem_va;
    Args<f::kSize> m;
    m.put(f::handle, h2);
    m.put(f::operation, d::kAmdgpuVaOpMap);
    m.put(f::flags, kRw);
    m.put(f::va_address, 0x400000);
    m.put(f::map_size, 4096);
    CHECK(file2.gem_va(m.v()) == 0);
    uint64_t e = 0;
    uint32_t level = 0;
    CHECK(vm2.entry_for(0x400000, &e, &level) && (e & pte::kSystem) == 0);
    uint32_t mine = 0;
    CHECK(env.create(kVisible, d::kAmdgpuGemDomainVram, 0, &mine) == 0);   // all of visible VRAM: VRAM is full now
    CHECK(env.device->vram_free() == 0);
    // file2's lock is held by a thread parked in its platform: file 1 cannot evict file2's buffer and does not wait for it.
    std::mutex park;
    park.lock();
    std::atomic<bool> parked{false};
    fp2.back(0x20000000, 4096);
    fp2.before_pin = [&] {
      parked = true;
      park.lock();
      park.unlock();
    };
    std::thread t([&] {
      namespace u = d::drm_amdgpu_gem_userptr;
      Args<u::kSize> ua;
      ua.put(u::addr, 0x20000000);
      ua.put(u::size_, 4096);
      ua.put(u::flags, d::kAmdgpuGemUserptrRegister | d::kAmdgpuGemUserptrValidate | d::kAmdgpuGemUserptrAnononly);
      CHECK(file2.gem_userptr(ua.v()) == 0);
    });
    while (!parked.load()) std::this_thread::yield();
    CHECK(env.file->pin(*env.file->lookup(mine), d::kAmdgpuGemDomainVram) == 0);   // only file2's buffer could go
    uint32_t want = 0;
    CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &want) == 0 && env.file->lookup(want)->place() == GemPlace::kGtt);
    CHECK(other->place() == GemPlace::kVram && env.device->evictions() == 0);
    park.unlock();
    t.join();
    fp2.before_pin = nullptr;
    // file2's user queues cannot be stopped: its buffer stays, and the new one goes to GTT.
    CHECK(env.file->close_handle(want) == 0);
    fp2.fail_suspend = -110;
    CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &want) == 0 && env.file->lookup(want)->place() == GemPlace::kGtt);
    CHECK(other->place() == GemPlace::kVram && env.device->evictions() == 0 && fp2.suspended == 0);
    fp2.fail_suspend = 0;
    // Now it can: file2's buffer goes to GTT and file2's own page tables follow it, its queues stopped around the move.
    CHECK(env.file->close_handle(want) == 0);
    CHECK(env.file->validate(*env.file->lookup(mine)) == 0);
    uint32_t again = 0;
    CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, d::kAmdgpuGemCreateNoCpuAccess, &again) == 0);
    CHECK(env.file->lookup(again)->place() == GemPlace::kVram && other->place() == GemPlace::kGtt && other->evicted());
    CHECK(vm2.entry_for(0x400000, &e, &level) && (e & pte::kSystem) != 0);
    List<GemSegment> segs(env.arena);
    CHECK(other->segments(0, 4096, segs) && (e & env.profile.pte_address_mask) == segs[0].address);
    CHECK(fp2.flushes >= 2 && fp2.suspends == 1 && fp2.suspended == 0);
  }
  // The file is gone: its buffers are freed and nothing refers to it (the next eviction scan must not touch it).
  CHECK(env.device->gtt_used() == 0);
  uint32_t last = 0;
  CHECK(env.create(kMiB4, d::kAmdgpuGemDomainVram, 0, &last) == 0);
}

void test_eviction_threads() {
  Env env;
  AmdCoreVm vm2(env.arena, *env.format);
  CHECK(vm2.initialize() == VmError::kNone);
  FilePlatform fp2(env.arena);
  AmdCoreGemFile file2(*env.device, fp2, vm2);
  std::atomic<int> failures{0};
  // Four threads keep VRAM over-committed (each holds up to three 2 MiB buffers of 16 MiB), so every creation and validation can
  // evict another thread's or another file's buffer; every mapping must keep translating to where its buffer is.
  auto worker = [&](AmdCoreGemFile* file, AmdCoreVm* vm, int id) {
    std::mt19937 rng(static_cast<uint32_t>(id) * 977u + 1u);
    uint32_t live[3] = {};
    for (int i = 0; i < 200; ++i) {
      const int slot = static_cast<int>(rng() % 3);
      const uint64_t va = 0x100000000ull * (id + 1) + uint64_t(slot) * 0x400000;
      namespace f = d::drm_amdgpu_gem_va;
      if (live[slot] != 0) {
        const AmdGemRef o = file->lookup(live[slot]);
        if (!o) {
          ++failures;
          continue;
        }
        if (rng() % 2) {
          if (file->validate(*o, true) != 0) ++failures;
          // Held: it stays put until unheld, and the mapping points at it.
          const Optional<uint64_t> where = vm->translate(va);
          if (!where.has_value()) ++failures;
          env.device->unhold(*o);
          continue;
        }
        Args<f::kSize> m;
        m.put(f::handle, live[slot]);
        m.put(f::operation, d::kAmdgpuVaOpUnmap);
        m.put(f::va_address, va);
        m.put(f::map_size, 2ull << 20);
        if (file->gem_va(m.v()) != 0) ++failures;
        if (file->close_handle(live[slot]) != 0) ++failures;
        live[slot] = 0;
        continue;
      }
      namespace c = d::drm_amdgpu_gem_create;
      Args<c::kSize> a;
      a.put(c::in_bo_size, 2ull << 20);
      a.put(c::in_domains, d::kAmdgpuGemDomainVram);
      a.put(c::in_domain_flags, rng() % 4 == 0 ? d::kAmdgpuGemCreateDiscardable : 0);
      if (file->gem_create(a.v()) != 0) {
        ++failures;
        continue;
      }
      live[slot] = static_cast<uint32_t>(a.get(c::out_handle));
      Args<f::kSize> m;
      m.put(f::handle, live[slot]);
      m.put(f::operation, d::kAmdgpuVaOpMap);
      m.put(f::flags, kRw);
      m.put(f::va_address, va);
      m.put(f::map_size, 2ull << 20);
      if (file->gem_va(m.v()) != 0) ++failures;
    }
    for (uint32_t h : live) {
      if (h != 0 && file->close_handle(h) != 0) ++failures;
    }
  };
  std::vector<std::thread> threads;
  threads.emplace_back(worker, env.file.get(), env.vm.get(), 0);
  threads.emplace_back(worker, env.file.get(), env.vm.get(), 1);
  threads.emplace_back(worker, &file2, &vm2, 2);
  threads.emplace_back(worker, &file2, &vm2, 3);
  for (auto& t : threads) t.join();
  CHECK(failures.load() == 0);
  CHECK(env.device->evictions() > 0);
  CHECK(env.file->handle_count() == 0 && file2.handle_count() == 0 && env.device->gtt_used() == 0 && env.device->cpu_used() == 0);
  CHECK(env.device->vram_free() == kVram);
}

}  // namespace

int main() {
  test_range_space();
  test_domains_and_flags();
  test_create_placement();
  test_create_retries_and_clear_failure();
  test_handles_and_list();
  test_mmap_and_cpu();
  test_userptr();
  test_va_checks();
  test_va_map_unmap_pte();
  test_va_clear_replace_delay();
  test_va_prt_and_generations();
  test_va_syncobjs();
  test_metadata();
  test_metadata_old_family();
  test_gem_op();
  test_wait_idle_and_release();
  test_bo_list_through_file();
  test_out_of_memory();
  test_bit_flips();
  test_threads();
  test_eviction_lru_and_return();
  test_eviction_holds_pins_and_fences();
  test_eviction_discardable_and_gtt();
  test_eviction_other_file_and_trylock();
  test_eviction_threads();
  if (g_failed != 0) {
    printf("AmdCoreGemTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreGemTest: all passed\n");
  return 0;
}

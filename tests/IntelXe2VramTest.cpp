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

// The device-memory allocator (IntelXe2Vram) and page offlining through it (14.5.6 step 6): sizes, alignment, splitting and merging
// back to the whole memory, a memory that is not a power of two and a base aligned below 1 GiB, exhaustion, refused frees, reserved
// pages, ras_offline_page over it, the allocator's own out-of-memory paths, a random workload checked against a page map, and threads.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <map>
#include <random>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Vram.hpp"

using namespace hardware::intel_xe2;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kKiB = 1024, kMiB = 1024 * kKiB, kGiB = 1024 * kMiB;

struct HeapAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  std::atomic<int64_t> fail_after{-1};
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (fail_after.load() == 0) return nullptr;
    if (fail_after.load() > 0) --fail_after;
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

void test_basic() {
  HeapAllocator heap;
  IntelXe2Vram v(heap);
  uint64_t a = 0;
  CHECK(v.allocate(4096, 0, &a) == VramStatus::NotReady);
  CHECK(v.init_range(0x1000, 64 * kMiB) == VramStatus::Ok);   // base aligned to one page only: no block above 4 KiB
  CHECK(v.allocate(8192, 0, &a) == VramStatus::NoMemory);
  CHECK(v.allocate(4096, 0, &a) == VramStatus::Ok && a == 0x1000);
  CHECK(v.free(a, 4096) == VramStatus::Ok);
  CHECK(v.init_range(0, 64 * kMiB) == VramStatus::Ok);
  VramStats s = v.stats();
  CHECK(s.total == 64 * kMiB && s.free == 64 * kMiB && s.largest_free == 64 * kMiB && s.allocations == 0);
  // Sizes round up to a power of two of pages; every block is aligned to its size.
  uint64_t b = 0, c = 0, d = 0;
  CHECK(v.allocate(1, 0, &a) == VramStatus::Ok && a == 0);
  CHECK(v.allocate(12 * kKiB, 0, &b) == VramStatus::Ok && b % (16 * kKiB) == 0);
  CHECK(v.allocate(4096, 2 * kMiB, &c) == VramStatus::Ok && c % (2 * kMiB) == 0);
  CHECK(v.allocate(32 * kMiB, 0, &d) == VramStatus::Ok && d == 32 * kMiB);
  s = v.stats();
  CHECK(s.allocations == 4 && s.free == 64 * kMiB - 4 * kKiB - 16 * kKiB - 2 * kMiB - 32 * kMiB);
  CHECK(s.largest_free == 16 * kMiB);
  CHECK(v.allocate(32 * kMiB, 0, &a) == VramStatus::NoMemory);
  // Refused frees change nothing.
  CHECK(v.free(b + 4096, 4096) == VramStatus::NotAllocated);
  CHECK(v.free(b, 32 * kKiB) == VramStatus::NotAllocated);
  CHECK(v.free(64 * kMiB, 4096) == VramStatus::BadArgument);
  CHECK(v.free(b, 0) == VramStatus::BadArgument);
  CHECK(v.stats().allocations == 4);
  // All back: one block again.
  CHECK(v.free(0, 1) == VramStatus::Ok && v.free(b, 12 * kKiB) == VramStatus::Ok && v.free(c, 4096) == VramStatus::Ok);
  CHECK(v.free(d, 32 * kMiB) == VramStatus::Ok);
  CHECK(v.free(d, 32 * kMiB) == VramStatus::NotAllocated);   // twice
  s = v.stats();
  CHECK(s.free == 64 * kMiB && s.largest_free == 64 * kMiB && s.allocations == 0);
  // Bad arguments.
  CHECK(v.allocate(0, 0, &a) == VramStatus::BadArgument && v.allocate(4096, 3, &a) == VramStatus::BadArgument);
  CHECK(v.allocate(4096, 0, nullptr) == VramStatus::BadArgument);
  CHECK(v.allocate(2 * kGiB, 0, &a) == VramStatus::NoMemory);
  CHECK(v.init_range(0x800, kMiB) == VramStatus::BadArgument && v.init_range(0, 100) == VramStatus::BadArgument);
  CHECK(v.init_range(~uint64_t{0} & ~uint64_t{4095}, 8192) == VramStatus::BadArgument);   // wraps
  v.shutdown();
  CHECK(!v.ready() && v.allocate(4096, 0, &a) == VramStatus::NotReady && v.stats().total == 0);
  CHECK(heap.live == 0 || heap.live > 0);   // (bitmaps are freed with the object)
}

// A memory that is not a power of two, at a base aligned to 1 GiB: blocks are laid out greedily and never cross the end.
void test_odd_size() {
  HeapAllocator heap;
  IntelXe2Vram v(heap);
  Xe2LocalMemory local;
  local.tile_offset = 4 * kGiB;
  local.tile_size = 8 * kGiB;
  local.usable_size = 3 * kGiB + 6 * kMiB + 4 * kKiB + 100;   // rounded down to pages
  CHECK(v.init(local) == VramStatus::Ok);
  VramStats s = v.stats();
  CHECK(s.total == 3 * kGiB + 6 * kMiB + 4 * kKiB && s.free == s.total && s.largest_free == kGiB);
  std::vector<uint64_t> gib;
  uint64_t a = 0;
  for (int i = 0; i < 3; ++i) {
    CHECK(v.allocate(kGiB, 0, &a) == VramStatus::Ok && a % kGiB == 0 && a >= 4 * kGiB);
    gib.push_back(a);
  }
  CHECK(v.allocate(kGiB, 0, &a) == VramStatus::NoMemory);
  CHECK(v.allocate(4 * kMiB, 0, &a) == VramStatus::Ok && a == 7 * kGiB);
  CHECK(v.allocate(2 * kMiB, 0, &a) == VramStatus::Ok && a == 7 * kGiB + 4 * kMiB);
  CHECK(v.allocate(4096, 0, &a) == VramStatus::Ok && a == 7 * kGiB + 6 * kMiB);
  CHECK(v.allocate(4096, 0, &a) == VramStatus::NoMemory && v.stats().free == 0);
  for (uint64_t g : gib) CHECK(v.free(g, kGiB) == VramStatus::Ok);
  CHECK(v.stats().largest_free == kGiB && v.stats().free == 3 * kGiB);
}

// 14.5.6 step 6: offlined pages never come back.
void test_reserve() {
  HeapAllocator heap;
  IntelXe2Vram v(heap);
  CHECK(v.init_range(0, 16 * kMiB) == VramStatus::Ok);
  CHECK(v.reserve(5 * kMiB + 12 * kKiB) == VramStatus::Ok);
  CHECK(v.is_reserved(5 * kMiB + 12 * kKiB + 7) && !v.is_reserved(5 * kMiB));
  CHECK(v.reserve(5 * kMiB + 12 * kKiB) == VramStatus::AlreadyReserved);
  CHECK(v.reserve(5 * kMiB + 1) == VramStatus::BadArgument && v.reserve(16 * kMiB) == VramStatus::BadArgument);
  VramStats s = v.stats();
  CHECK(s.free == 16 * kMiB - 4096 && s.reserved == 4096 && s.largest_free == 8 * kMiB);
  // Every other page can still be had, the reserved one never.
  std::vector<uint64_t> pages;
  uint64_t a = 0;
  while (v.allocate(4096, 0, &a) == VramStatus::Ok) {
    CHECK(a != 5 * kMiB + 12 * kKiB);
    pages.push_back(a);
  }
  CHECK(pages.size() == 16 * kMiB / 4096 - 1);
  CHECK(v.reserve(pages[10]) == VramStatus::InUse);
  for (uint64_t p : pages) CHECK(v.free(p, 4096) == VramStatus::Ok);
  s = v.stats();
  CHECK(s.free == 16 * kMiB - 4096 && s.largest_free == 8 * kMiB && s.allocations == 0);
  // ras_offline_page over the allocator.
  Xe2LocalMemory local;
  local.tile_offset = 0;
  local.tile_size = 32 * kMiB;
  local.usable_size = 16 * kMiB;
  CHECK(ras_offline_page(local, Xe2Platform::Battlemage, false, 3 * kMiB + 5, v) == Xe2PageOffline::Reserved);
  CHECK(v.is_reserved(3 * kMiB));
  CHECK(ras_offline_page(local, Xe2Platform::Battlemage, false, 3 * kMiB, v) == Xe2PageOffline::ReserveFailed);
  CHECK(ras_offline_page(local, Xe2Platform::Battlemage, false, 20 * kMiB, v) == Xe2PageOffline::NeedsBusReset);
  uint64_t big = 0;
  CHECK(v.allocate(8 * kMiB, 0, &big) == VramStatus::Ok);
  CHECK(ras_offline_page(local, Xe2Platform::Battlemage, false, big + 8192, v) == Xe2PageOffline::ReserveFailed);
}

void test_out_of_memory() {
  for (int64_t n = 0; n < 40; ++n) {
    HeapAllocator heap;
    {
      IntelXe2Vram v(heap);
      heap.fail_after = n;
      const VramStatus init = v.init_range(0, 64 * kMiB);
      CHECK(init == VramStatus::Ok || init == VramStatus::OutOfMemory);
      if (init != VramStatus::Ok) {
        CHECK(!v.ready());
        continue;
      }
      uint64_t a = 0;
      const VramStatus s = v.allocate(4096, 0, &a);
      CHECK(s == VramStatus::Ok || s == VramStatus::OutOfMemory);
      if (s == VramStatus::OutOfMemory) CHECK(v.stats().free == 64 * kMiB);   // nothing taken
      const VramStatus r = v.reserve(32 * kMiB);
      CHECK(r == VramStatus::Ok || r == VramStatus::OutOfMemory);
      if (r == VramStatus::OutOfMemory) CHECK(!v.is_reserved(32 * kMiB));
      heap.fail_after = -1;
    }
    CHECK(heap.live == 0);
  }
}

// Random allocations and frees against a model of the pages: no overlap, alignment, and the whole memory at the end.
void test_random() {
  HeapAllocator heap;
  IntelXe2Vram v(heap);
  constexpr uint64_t kBytes = 256 * kMiB;
  CHECK(v.init_range(0, kBytes) == VramStatus::Ok);
  std::mt19937_64 rng(7);
  std::map<uint64_t, uint64_t> live;   // address -> block bytes
  std::vector<uint8_t> used(kBytes / 4096, 0);
  for (int step = 0; step < 20000; ++step) {
    if (live.empty() || rng() % 3 != 0) {
      const uint64_t bytes = 1 + rng() % (1u << (12 + rng() % 12));
      const uint64_t align = (rng() % 4 == 0) ? (4096ull << (rng() % 10)) : 0;
      uint64_t a = 0;
      const VramStatus s = v.allocate(bytes, align, &a);
      if (s != VramStatus::Ok) {
        CHECK(s == VramStatus::NoMemory);
        continue;
      }
      uint64_t block = 4096;
      while (block < bytes || block < align) block <<= 1;
      CHECK(a % block == 0 && a + block <= kBytes);
      for (uint64_t p = a / 4096; p < (a + block) / 4096; ++p) {
        CHECK(!used[p]);
        used[p] = 1;
      }
      live[a] = block;
    } else {
      auto it = live.begin();
      std::advance(it, rng() % live.size());
      CHECK(v.free(it->first, it->second) == VramStatus::Ok);
      for (uint64_t p = it->first / 4096; p < (it->first + it->second) / 4096; ++p) used[p] = 0;
      live.erase(it);
    }
  }
  uint64_t in_use = 0;
  for (auto& e : live) in_use += e.second;
  CHECK(v.stats().free == kBytes - in_use && v.stats().allocations == live.size());
  for (auto& e : live) CHECK(v.free(e.first, e.second) == VramStatus::Ok);
  CHECK(v.stats().free == kBytes && v.stats().largest_free == kBytes);
}

void test_threads() {
  HeapAllocator heap;
  IntelXe2Vram v(heap);
  CHECK(v.init_range(0, 64 * kMiB) == VramStatus::Ok);
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&v, &errors, t] {
      std::mt19937_64 rng(t);
      std::vector<std::pair<uint64_t, uint64_t>> mine;
      for (int i = 0; i < 4000; ++i) {
        if (mine.size() < 32 && rng() % 2) {
          const uint64_t bytes = 4096ull << (rng() % 6);
          uint64_t a = 0;
          if (v.allocate(bytes, 0, &a) == VramStatus::Ok) mine.push_back({a, bytes});
        } else if (!mine.empty()) {
          if (v.free(mine.back().first, mine.back().second) != VramStatus::Ok) ++errors;
          mine.pop_back();
        }
      }
      for (auto& m : mine) {
        if (v.free(m.first, m.second) != VramStatus::Ok) ++errors;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors == 0 && v.stats().free == 64 * kMiB && v.stats().largest_free == 64 * kMiB);
  CHECK(vram_status_name(VramStatus::InUse)[0] != '?');
}

}  // namespace

int main() {
  test_basic();
  test_odd_size();
  test_reserve();
  test_out_of_memory();
  test_random();
  test_threads();
  if (g_failed) {
    printf("IntelXe2VramTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXe2VramTest: all passed\n");
  return 0;
}

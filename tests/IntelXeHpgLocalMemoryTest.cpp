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

// Host test of docs/Hardware/Intel/XeHPG.md 9.1 (IntelXeHpgLocalMemory.cpp): the two regions of a small-BAR card, 64 KiB granularity and
// alignment, CPU-visible requests failing early, other buffers kept out of the visible part until the rest is full, page retirement, a
// card whose BAR covers everything, and four threads allocating and freeing at once without two allocations ever overlapping.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgLocalMemory.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

LocalMemoryLayout layout(uint64_t usable, uint64_t visible) {
  LocalMemoryLayout l;
  l.usable_bytes = usable;
  l.cpu_visible_bytes = visible;
  return l;
}

void test_small_bar() {
  auto m = std::make_unique<XeHpgLocalMemory>();
  LocalAllocation a;
  CHECK(m->allocate(4096, 4096, false, &a) == XeHpgStatus::NotReady);
  CHECK(m->initialize(layout(1024 * kMiB, 256 * kMiB), 8 * kMiB) == XeHpgStatus::Ok);
  CHECK(m->usable_bytes() == 1024 * kMiB && m->visible_bytes() == 256 * kMiB);
  CHECK(m->free_bytes() == 1016 * kMiB && m->free_visible_bytes() == 248 * kMiB);
  // A buffer without CPU access goes above the visible part, rounded to 64 KiB.
  CHECK(m->allocate(4096, 4096, false, &a) == XeHpgStatus::Ok);
  CHECK(a.offset == 256 * kMiB && a.bytes == 65536 && !a.cpu_visible);
  // CPU access: the visible region, above the reserve.
  LocalAllocation v;
  CHECK(m->allocate(100000, 2 * kMiB, true, &v) == XeHpgStatus::Ok);
  CHECK(v.cpu_visible && v.offset == 8 * kMiB && v.bytes == 131072 && (v.offset % (2 * kMiB)) == 0);
  // The visible region fails early when too small.
  LocalAllocation big;
  CHECK(m->allocate(249 * kMiB, 65536, true, &big) == XeHpgStatus::NoSpace);
  // Fill the hidden region: the next non-CPU buffer falls back to the visible part.
  LocalAllocation rest;
  CHECK(m->allocate(768 * kMiB - 65536, 65536, false, &rest) == XeHpgStatus::Ok && !rest.cpu_visible);
  LocalAllocation fallback;
  CHECK(m->allocate(65536, 65536, false, &fallback) == XeHpgStatus::Ok && fallback.cpu_visible);
  CHECK(m->release(rest.offset) == XeHpgStatus::Ok);
  CHECK(m->release(rest.offset) == XeHpgStatus::BadArgument);
  CHECK(m->release(12345) == XeHpgStatus::BadArgument);
  // Rules.
  CHECK(m->allocate(0, 65536, false, &a) == XeHpgStatus::BadArgument);
  CHECK(m->allocate(65536, 3 * 65536, false, &a) == XeHpgStatus::BadArgument);
  CHECK(m->initialize(layout(0, 0)) == XeHpgStatus::BadArgument);
  CHECK(m->allocate(65536, 65536, false, &a) == XeHpgStatus::NotReady);
  CHECK(m->initialize(layout(64 * kMiB, 64 * kMiB), 64 * kMiB) == XeHpgStatus::BadArgument);   // the reserve takes everything
}

void test_retire() {
  auto m = std::make_unique<XeHpgLocalMemory>();
  CHECK(m->initialize(layout(64 * kMiB, 16 * kMiB)) == XeHpgStatus::Ok);
  LocalAllocation a;
  CHECK(m->allocate(65536, 65536, true, &a) == XeHpgStatus::Ok && a.offset == 0);
  CHECK(m->retire(0x1234) == XeHpgStatus::Busy);                 // inside a live allocation
  CHECK(m->release(0) == XeHpgStatus::Ok);
  CHECK(m->retire(0x1234) == XeHpgStatus::Ok && m->retired_pages() == 1);
  CHECK(m->retire(0x8000) == XeHpgStatus::Ok && m->retired_pages() == 1);   // the same 64 KiB page
  CHECK(m->free_visible_bytes() == 16 * kMiB - 65536);
  CHECK(m->allocate(65536, 65536, true, &a) == XeHpgStatus::Ok && a.offset == 65536);   // never the retired page again
  CHECK(m->retire(64 * kMiB) == XeHpgStatus::BadArgument);
  CHECK(m->retire(40 * kMiB) == XeHpgStatus::Ok);                // a hidden page
  CHECK(m->free_bytes() == 64 * kMiB - 3 * 65536);
}

void test_large_bar() {
  auto m = std::make_unique<XeHpgLocalMemory>();
  CHECK(m->initialize(layout(512 * kMiB, 16384 * kMiB)) == XeHpgStatus::Ok);
  CHECK(m->visible_bytes() == 512 * kMiB);
  LocalAllocation a;
  CHECK(m->allocate(65536, 65536, false, &a) == XeHpgStatus::Ok && a.cpu_visible);   // no hidden part: everything is visible
}

void test_threads() {
  auto m = std::make_unique<XeHpgLocalMemory>();
  CHECK(m->initialize(layout(256 * kMiB, 64 * kMiB)) == XeHpgStatus::Ok);
  std::atomic<uint32_t> overlap{0}, failures{0};
  std::vector<std::atomic<uint8_t>> owner(256 * kMiB / 65536);
  for (auto& o : owner) o.store(0);
  auto worker = [&](uint32_t id) {
    std::vector<LocalAllocation> mine;
    for (uint32_t round = 0; round < 400; ++round) {
      LocalAllocation a;
      const uint64_t bytes = 65536ull * (1 + (round * 7 + id) % 5);
      const XeHpgStatus st = m->allocate(bytes, 65536, (round & 1) != 0, &a);
      if (st == XeHpgStatus::Ok) {
        for (uint64_t p = a.offset / 65536; p < (a.offset + a.bytes) / 65536; ++p) {
          uint8_t expected = 0;
          if (!owner[p].compare_exchange_strong(expected, static_cast<uint8_t>(id + 1))) overlap.fetch_add(1);
        }
        mine.push_back(a);
      } else if (st != XeHpgStatus::NoSpace) {
        failures.fetch_add(1);
      }
      if (mine.size() > 8) {
        const LocalAllocation f = mine.front();
        mine.erase(mine.begin());
        for (uint64_t p = f.offset / 65536; p < (f.offset + f.bytes) / 65536; ++p) owner[p].store(0);
        if (m->release(f.offset) != XeHpgStatus::Ok) failures.fetch_add(1);
      }
    }
    for (const LocalAllocation& f : mine) {
      for (uint64_t p = f.offset / 65536; p < (f.offset + f.bytes) / 65536; ++p) owner[p].store(0);
      if (m->release(f.offset) != XeHpgStatus::Ok) failures.fetch_add(1);
    }
  };
  std::vector<std::thread> threads;
  for (uint32_t i = 0; i < 4; ++i) threads.emplace_back(worker, i);
  for (auto& t : threads) t.join();
  CHECK(overlap.load() == 0 && failures.load() == 0);
  CHECK(m->free_bytes() == 256 * kMiB);
}

}  // namespace

int main() {
  test_small_bar();
  test_retire();
  test_large_bar();
  test_threads();
  if (g_failed != 0) {
    printf("IntelXeHpgLocalMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgLocalMemoryTest: all passed\n");
  return 0;
}

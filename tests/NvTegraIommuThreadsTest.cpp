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

// Host test of the host1x clients' address spaces from several threads at once (Tegra.md 9.1): threads map and unmap in one shared range (as files
// creating GEM objects and engines loading firmware do), and threads of several "processes" take and drop memory contexts and map into them while
// others share the same context. The locks keep every mapping whole: no two live mappings overlap in a domain (the SMMU model reports it), every
// IOVA translates to the buffer it was made for, a process never holds two contexts, and everything is given back at the end. Real threads
// (tests/HostThreads.cpp).
//
// Run: tests/run_host_tests.sh NvTegraIommuThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSmmu = 9;
constexpr int kThreads = 6;
constexpr int kRounds = 400;

void test_shared_range() {
  FakeNvTegraSmmu smmu;
  NvTegraIovaSpace space;
  CHECK(space.initialize(smmu, kSmmu, 32) == NvTegraIovaSpace::Error::None);
  CHECK(space.attach(nv_tegra_smmu_reference(kSmmu, 0x14)));
  std::atomic<int> mapped{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const NvTegraIovaSpace::Region region = t % 2 ? NvTegraIovaSpace::Region::Carveout : NvTegraIovaSpace::Region::Buffers;
      std::vector<NvTegraIovaMapping> held(8);
      for (int round = 0; round < kRounds; ++round) {
        NvTegraIovaMapping& slot = held[round % held.size()];
        const uint64_t physical = (uint64_t{0x1'0000'0000} * (t + 1)) + uint64_t(round) * 0x10000;
        const uint64_t bytes = 0x1000ull * (1 + (round % 5));
        if (!space.map(region, slot, physical, bytes, kIommuReadWrite)) {
          CHECK(false);
          continue;
        }
        ++mapped;
        uint64_t bus = 0;
        CHECK(smmu.translate(0x14, slot.iova(), &bus) && bus == physical);
        CHECK(smmu.translate(0x14, slot.iova() + bytes - 1, &bus) && bus == physical + bytes - 1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(mapped == kThreads * kRounds);
  CHECK(space.region(NvTegraIovaSpace::Region::Buffers).mappings() == 0 && space.region(NvTegraIovaSpace::Region::Carveout).mappings() == 0);
  CHECK(smmu.mapping_count() == 0);
  space.detach(nv_tegra_smmu_reference(kSmmu, 0x14));
  space.shutdown();
  CHECK(smmu.live_domains() == 0);
  for (const std::string& v : smmu.violations) printf("  smmu: %s\n", v.c_str());
  CHECK(smmu.violations.empty());
}

void test_contexts() {
  DmaArena arena;
  FakeNvTegraSmmu smmu;
  NvTegraMemoryContexts pool;
  std::vector<NvTegraContextDevice> devices;
  for (uint32_t i = 0; i < 4; ++i) devices.push_back({kSmmu, 0x40 + i});
  CHECK(pool.initialize(smmu, arena, ArrayView<const NvTegraContextDevice>(devices.data(), devices.size()), 40));
  // Eight threads of six processes (two processes have two threads each): more processes than devices, so some acquires are EBUSY.
  std::atomic<int> busy{0}, held{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      const uint64_t owner = 100 + static_cast<uint64_t>(t % 6);
      for (int round = 0; round < kRounds; ++round) {
        SharedPointer<NvTegraMemoryContextLease> lease;
        const int e = pool.acquire(owner, &lease);
        if (e == uapi_err::kEbusy) {
          ++busy;
          continue;
        }
        CHECK(e == 0 && lease && lease->context().owner() == owner);
        if (!lease) continue;
        ++held;
        SharedPointer<NvTegraContextMapping> m = SharedPointer<NvTegraContextMapping>::make(arena);
        CHECK(m);
        if (!m) continue;
        m->lease = lease;
        const uint64_t physical = 0x2'0000'0000ull * (t + 1) + uint64_t(round) * 0x1000;
        CHECK(m->mapping.map(lease->context().range(), physical, 0x1000, kIommuRead));
        uint64_t bus = 0;
        CHECK(smmu.translate(lease->stream_id(), m->mapping.iova(), &bus) && bus == physical);
        lease = SharedPointer<NvTegraMemoryContextLease>();   // the mapping still holds the context
        m = SharedPointer<NvTegraContextMapping>();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(held > 0 && held + busy == 8 * kRounds);
  CHECK(pool.in_use() == 0 && smmu.live_domains() == 0 && smmu.mapping_count() == 0);
  pool.shutdown();
  for (const std::string& v : smmu.violations) printf("  smmu: %s\n", v.c_str());
  CHECK(smmu.violations.empty());
}

}  // namespace

int main() {
  test_shared_range();
  test_contexts();
  if (g_failed) {
    printf("NvTegraIommuThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraIommuThreadsTest: all passed\n");
  return 0;
}

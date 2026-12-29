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

// Host test of the Tegra integrated GPU's instance memory from several threads at once (Tegra.md 9.4): four threads allocate objects, write a pattern
// through acquire()/release(), read it back and free them, with a CPU mapping limit of eight pages so that one thread's acquire() recycles mappings
// another thread released; a fifth thread maps and unmaps pages of an address space built in the same memory (allocate_table, tables_written). No
// pattern is lost or mixed with another's, no mapping of a held object is taken away, the IOMMU and the mapper see no violation, and everything is
// given back. Real threads (tests/HostThreads.cpp).
//
// Run: tests/run_host_tests.sh NvTegraGpuMemoryThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;
namespace mf = hardware::nv_memfifo;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void run(NvTegraGpuChip chip, bool mapper) {
  DmaArena arena(256ull << 20);
  FakeNvTegraIommu iommu(chip == NvTegraGpuChip::Gp10b ? 36 : 34, 4096);
  FakeNvTegraCpuMapper cpu;
  FakeNvTegraL2 l2;
  {
    NvTegraGpuMemory memory(arena);
    NvTegraGpuMemory::Config config;
    config.chip = chip;
    config.iommu = &iommu;
    config.cpu = mapper ? &cpu : nullptr;
    config.l2 = &l2;
    config.mapped_limit = 8 * 4096;
    CHECK(memory.initialize(config));
    mf::NvMemFifoAddressSpace space(arena, memory);
    CHECK(space.initialize(memory.memfifo(), memory.space_config(0x100000, uint64_t{1} << 32)));
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        for (uint32_t round = 0; round < 60; ++round) {
          NvTegraGpuObject* objects[3] = {};
          for (uint32_t i = 0; i < 3; ++i) {
            if (memory.allocate(4096 * (1 + i), 4096, &objects[i]) != 0) {
              ++errors;
              continue;
            }
            ByteView view;
            if (memory.acquire(objects[i], NvTegraGpuAccess::Write, &view) != 0) {
              ++errors;
              continue;
            }
            const uint8_t mark = static_cast<uint8_t>((t << 6) | ((round % 16) << 2) | i);
            for (uint64_t at = 0; at < view.size(); at += 512) view[at] = mark;
            if (memory.release(objects[i], NvTegraGpuAccess::Write) != 0) ++errors;
          }
          for (uint32_t i = 0; i < 3; ++i) {
            if (!objects[i]) continue;
            ByteView view;
            if (memory.acquire(objects[i], NvTegraGpuAccess::Read, &view) != 0) {
              ++errors;
              continue;
            }
            const uint8_t mark = static_cast<uint8_t>((t << 6) | ((round % 16) << 2) | i);
            for (uint64_t at = 0; at < view.size(); at += 512) {
              if (view[at] != mark) {
                ++errors;
                break;
              }
            }
            if (memory.release(objects[i], NvTegraGpuAccess::Read) != 0) ++errors;
            if (memory.free(objects[i]) != 0) ++errors;
          }
        }
      });
    }
    threads.emplace_back([&] {
      NvTegraGpuObject* target = nullptr;
      if (memory.allocate(0x10000, 0x10000, &target) != 0) {
        ++errors;
        return;
      }
      for (uint32_t i = 0; i < 100; ++i) {
        mf::NvMemFifoMapRequest request;
        request.va = 0x10000000 + uint64_t{i % 8} * 0x200000;
        request.bytes = 0x4000;
        request.aperture = mf::NvMemFifoAperture::SystemNonCoherent;
        request.physical = target->gpu_address;
        request.page_shift = 12;
        if (space.map(request) != mf::NvMemFifoMapResult::Done) ++errors;
        const Optional<mf::NvMemFifoTranslation> found = space.translate(request.va + 0x1008);
        if (!found.has_value() || found->physical != target->gpu_address + 0x1008) ++errors;
        if (space.unmap(request.va, request.bytes) != mf::NvMemFifoMapResult::Done) ++errors;
      }
      if (memory.free(target) != 0) ++errors;
    });
    for (std::thread& thread : threads) thread.join();
    CHECK(errors.load() == 0);
    space.shutdown();
    CHECK(memory.object_count() == 0 && memory.mapped_bytes() == 0);
    if (mapper) CHECK(memory.recycled() > 0 && cpu.live() == 0);
    CHECK(memory.leaked() == 0 && memory.table_l2_failures() == 0);
  }
  CHECK(iommu.violations.empty() && cpu.violations.empty() && iommu.mapped_pages() == 0);
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  run(NvTegraGpuChip::Gk20a, true);
  run(NvTegraGpuChip::Gm20b, false);
  run(NvTegraGpuChip::Gp10b, true);
  if (g_failed) {
    printf("NvTegraGpuMemoryThreadsTest: %d failure(s)\n", g_failed.load());
    return 1;
  }
  printf("NvTegraGpuMemoryThreadsTest: all passed\n");
  return 0;
}

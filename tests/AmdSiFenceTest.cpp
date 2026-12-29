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

// Host test of the AmdSi fence driver (docs/Hardware/AMD/SouthernSeaIslands.md 10.4, 14.2): the rings per generation, the interrupt sources
// mapped to rings, fence words in the write-back page signalled in order (a word that goes backwards or beyond what was created is ignored),
// abandonment as failed, the semaphore pool (all taken, release, bad release), and threads that create and wait while another thread plays
// the GPU and processes.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFence.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0x100000000ull;

struct Rig {
  explicit Rig(Gen gen) : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), vm(access, Chip::Tahiti),
                          window(0, 4 << 20), vram(window, 0, 1ull << 30), gart(vram, vm) {
    if (!vram.reset(0x10000) || !gart.create(kGartStart, 16 << 20) || !wb.create(arena, gart)) abort();
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  drivertest::DmaArena arena;
  AmdSiWriteback wb;
};

// The GPU's write of a fence word: the slot behind `address`.
void gpu_write(AmdSiWriteback& wb, uint64_t address, uint32_t value) {
  wb.write32(static_cast<uint32_t>(address - wb.gpu()), value);
}

IhEvent event(IhSource source, uint8_t ring, uint8_t engine) {
  IhEvent e;
  e.source = source;
  e.ring = ring;
  e.engine = engine;
  return e;
}

void test_rings_and_sources() {
  CHECK(fence_ring_exists(Generation::Gfx6, FenceRing::Cp2));
  CHECK(!fence_ring_exists(Generation::Gfx6, FenceRing::Compute0));
  CHECK(!fence_ring_exists(Generation::Gfx7, FenceRing::Cp1));
  CHECK(fence_ring_exists(Generation::Gfx7, FenceRing::Compute1));
  CHECK(fence_ring_exists(Generation::Gfx7, FenceRing::Dma1));
  CHECK(!fence_ring_exists(Generation::Gfx7, FenceRing::Count));
  // GFX6: CP_INT and EOP name their ring; DMA traps their engine.
  CHECK_EQ(fence_rings_of(Generation::Gfx6, event(IhSource::EndOfPipe, 2, 0)), 1u << 2);
  CHECK_EQ(fence_rings_of(Generation::Gfx6, event(IhSource::CpRing, 1, 0)), 1u << 1);
  CHECK_EQ(fence_rings_of(Generation::Gfx6, event(IhSource::DmaTrap, 0, 1)), 1u << 6);
  CHECK_EQ(fence_rings_of(Generation::Gfx6, event(IhSource::EndOfPipe, 3, 0)), 0);
  // GFX7: engine 0 the graphics ring, MECs the compute queues.
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::EndOfPipe, 0, 0)), 1u << 0);
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::EndOfPipe, 0, 1)), (1u << 3) | (1u << 4));
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::EndOfPipe, 0, 2)), (1u << 3) | (1u << 4));
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::EndOfPipe, 0, 3)), 0);
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::CpRing, 0, 0)), 1u << 0);
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::DmaTrap, 0, 0)), 1u << 5);
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::DmaTrap, 0, 2)), 0);
  CHECK_EQ(fence_rings_of(Generation::Gfx7, event(IhSource::VmFault, 0, 0)), 0);
}

void test_signal_in_order() {
  Rig rig(Gen::Gfx6);
  AmdSiFences fences;
  CHECK(!fences.ready());
  CHECK_EQ(fences.address(FenceRing::Cp0), 0);
  CHECK_EQ(fences.next(FenceRing::Cp0), 0);
  CHECK(!fences.init(Generation::Gfx6, rig.wb, AmdSiWriteback::kFenceSlots - 4));   // does not fit
  CHECK(fences.init(Generation::Gfx6, rig.wb, 8));
  CHECK_EQ(fences.address(FenceRing::Cp1), rig.wb.fence_gpu(9));
  CHECK_EQ(fences.address(FenceRing::Dma1), rig.wb.fence_gpu(14));
  CHECK_EQ(fences.address(FenceRing::Compute0), 0);   // not on GFX6
  CHECK_EQ(fences.next(FenceRing::Compute0), 0);
  const uint64_t a = fences.next(FenceRing::Cp1), b = fences.next(FenceRing::Cp1), c = fences.next(FenceRing::Cp1);
  CHECK_EQ(a, 1);
  CHECK_EQ(c, 3);
  CHECK(!fences.finished(FenceRing::Cp1, a));
  CHECK(fences.status(FenceRing::Cp1, a) == FenceStatus::TimedOut);
  gpu_write(rig.wb, fences.address(FenceRing::Cp1), AmdSiFences::sequence_word(b));
  CHECK_EQ(fences.process(FenceRing::Cp1), b);
  CHECK(fences.finished(FenceRing::Cp1, a));
  CHECK(fences.finished(FenceRing::Cp1, b));
  CHECK(!fences.finished(FenceRing::Cp1, c));
  // A word beyond what was created is ignored, so is one that went backwards.
  gpu_write(rig.wb, fences.address(FenceRing::Cp1), 9);
  CHECK_EQ(fences.process(FenceRing::Cp1), b);
  gpu_write(rig.wb, fences.address(FenceRing::Cp1), 1);
  CHECK_EQ(fences.process(FenceRing::Cp1), b);
  CHECK(!fences.finished(FenceRing::Cp1, c));
  // Other rings are untouched.
  CHECK_EQ(fences.last_signalled(FenceRing::Cp0), 0);
  // An interrupt mask processes only the named rings.
  gpu_write(rig.wb, fences.address(FenceRing::Cp1), 3);
  fences.process_mask(1u << 0);
  CHECK(!fences.finished(FenceRing::Cp1, c));
  fences.process_mask(1u << 1);
  CHECK(fences.status(FenceRing::Cp1, c) == FenceStatus::Done);
}

void test_abandon() {
  Rig rig(Gen::Gfx7);
  AmdSiFences fences;
  CHECK(fences.init(Generation::Gfx7, rig.wb, 0));
  const uint64_t a = fences.next(FenceRing::Dma0), b = fences.next(FenceRing::Dma0), c = fences.next(FenceRing::Dma0);
  gpu_write(rig.wb, fences.address(FenceRing::Dma0), static_cast<uint32_t>(a));
  fences.abandon(FenceRing::Dma0);
  CHECK(fences.status(FenceRing::Dma0, a) == FenceStatus::Done);   // finished before the abandonment
  CHECK(fences.status(FenceRing::Dma0, c) == FenceStatus::Failed);
  CHECK(fences.finished(FenceRing::Dma0, b));
  // A ring with nothing outstanding stays as it is.
  fences.abandon(FenceRing::Cp0);
  CHECK_EQ(fences.last_signalled(FenceRing::Cp0), 0);
  const uint64_t d = fences.next(FenceRing::Compute1);
  fences.abandon_all();
  CHECK(fences.status(FenceRing::Compute1, d) == FenceStatus::Failed);
  // A fresh fence after the abandonment completes normally.
  const uint64_t e = fences.next(FenceRing::Dma0);
  gpu_write(rig.wb, fences.address(FenceRing::Dma0), static_cast<uint32_t>(e));
  CHECK_EQ(fences.process(FenceRing::Dma0), e);
  CHECK(fences.status(FenceRing::Dma0, e) == FenceStatus::Done);
}

void test_semaphores() {
  Rig rig(Gen::Gfx6);
  AmdSiFences fences;
  CHECK(!fences.acquire_semaphore().has_value());
  CHECK(fences.init(Generation::Gfx6, rig.wb, 4));
  std::vector<AmdSiFences::Semaphore> taken;
  for (uint32_t i = 0; i < AmdSiFences::kSemaphores; ++i) {
    const Optional<AmdSiFences::Semaphore> s = fences.acquire_semaphore();
    CHECK(s.has_value());
    if (!s.has_value()) continue;
    CHECK_EQ(s.value().address & 7, 0);
    CHECK_EQ(s.value().address, rig.wb.fence_gpu(4 + kFenceRingCount + s.value().index));
    CHECK_EQ(rig.wb.read32(static_cast<uint32_t>(s.value().address - rig.wb.gpu())), 0);
    taken.push_back(s.value());
  }
  CHECK_EQ(fences.semaphores_taken(), AmdSiFences::kSemaphores);
  CHECK(!fences.acquire_semaphore().has_value());   // all taken
  // A semaphore word the GPU raised is zero again when the slot is handed out anew.
  gpu_write(rig.wb, taken[3].address, 1);
  CHECK(fences.release_semaphore(taken[3]));
  CHECK(!fences.release_semaphore(taken[3]));   // twice
  AmdSiFences::Semaphore forged = taken[5];
  forged.address += 8;
  CHECK(!fences.release_semaphore(forged));
  forged.index = 99;
  CHECK(!fences.release_semaphore(forged));
  const Optional<AmdSiFences::Semaphore> again = fences.acquire_semaphore();
  CHECK(again.has_value() && again.value().index == taken[3].index);
  if (again.has_value()) CHECK_EQ(rig.wb.read32(static_cast<uint32_t>(again.value().address - rig.wb.gpu())), 0);
}

void test_threads() {
  Rig rig(Gen::Gfx7);
  AmdSiFences fences;
  CHECK(fences.init(Generation::Gfx7, rig.wb, 16));
  constexpr int kThreads = 4, kEach = 200;
  std::atomic<bool> done{false};
  std::atomic<int> failures{0};
  // The "GPU": completes everything created so far, one ring at a time, and processes like the deferred work does.
  std::thread gpu([&] {
    while (!done.load()) {
      for (uint32_t r : {0u, 3u, 5u}) {
        const FenceRing ring = static_cast<FenceRing>(r);
        gpu_write(rig.wb, fences.address(ring), static_cast<uint32_t>(fences.last_created(ring)));
        fences.process(ring);
      }
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const FenceRing ring = static_cast<FenceRing>(t == 0 ? 0 : t == 1 ? 3 : 5);
      for (int i = 0; i < kEach; ++i) {
        const uint64_t f = fences.next(ring);
        if (f == 0) {
          failures.fetch_add(1);
          continue;
        }
        while (!fences.finished(ring, f)) std::this_thread::yield();
        if (fences.status(ring, f) != FenceStatus::Done) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  done.store(true);
  gpu.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(fences.last_created(FenceRing::Dma0), 2 * kEach);
  // Semaphores from several threads: never the same slot twice at once.
  std::atomic<int> clash{0};
  std::atomic<uint32_t> owners{0};
  std::vector<std::thread> takers;
  for (int t = 0; t < kThreads; ++t) {
    takers.emplace_back([&] {
      for (int i = 0; i < 500; ++i) {
        const Optional<AmdSiFences::Semaphore> s = fences.acquire_semaphore();
        if (!s.has_value()) continue;
        const uint32_t mask = 1u << s.value().index;
        if (owners.fetch_or(mask) & mask) clash.fetch_add(1);
        owners.fetch_and(~mask);
        if (!fences.release_semaphore(s.value())) clash.fetch_add(1);
      }
    });
  }
  for (std::thread& t : takers) t.join();
  CHECK_EQ(clash.load(), 0);
  CHECK_EQ(fences.semaphores_taken(), 0);
}

}  // namespace

int main() {
  test_rings_and_sources();
  test_signal_in_order();
  test_abandon();
  test_semaphores();
  test_threads();
  if (g_failed != 0) {
    printf("AmdSiFenceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiFenceTest: all passed\n");
  return 0;
}

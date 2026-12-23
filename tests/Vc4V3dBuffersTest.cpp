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

// GPU buffers (Vc4V3dBufferManager, docs/Hardware/Broadcom/VideoCoreIV.md section 9 and GEM_MADVISE of 17): page rounding, bus addresses through
// the DMA window and memory outside it, the per-size cache (reuse, zeroing, its limits), purgeable buffers under memory pressure, buffers held by a
// job, shader buffers (validation, the four placement offsets), memory running out at every allocation, and several threads at once.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr DmaWindow kWindow{0, 1ull << 32};

std::vector<uint8_t> program(uint32_t extra_nops) {
  std::vector<uint64_t> words(extra_nops, qpu::kNop);
  words.push_back(qpu::encode(qpu::signal_nop(qpu::sig::kProgEnd)).value_or(0));
  words.push_back(qpu::kNop);
  words.push_back(qpu::kNop);
  std::vector<uint8_t> out;
  for (uint64_t word : words)
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(word >> (8 * i)));
  return out;
}

void sizes_and_addresses() {
  drivertest::DmaArena arena;
  {
    Vc4V3dBufferManager manager(arena, kWindow);
    Vc4V3dBuffer* b = nullptr;
    CHECK(manager.create(0, BufferKind::User, &b) == BufferError::BadSize && !b);
    CHECK(manager.create(kMaxBufferBytes + 1, BufferKind::User, &b) == BufferError::BadSize);
    CHECK(manager.create(100, BufferKind::Shader, &b) == BufferError::BadSize);
    CHECK(manager.create(4097, BufferKind::User, &b) == BufferError::None && b && b->size() == 8192 && b->view().size() == 8192);
    CHECK(b->bus() == driver::dma_bus_address(b->view().data()) && b->bus() % kPageBytes == 0 && arena.device_range_ok(b->bus(), 8192));
    bool zero = true;
    for (uint8_t byte : b->view()) zero &= byte == 0;
    CHECK(zero && manager.owns(b) && manager.statistics().live == 1 && manager.statistics().live_bytes == 8192);
    CHECK(manager.destroy(b) == BufferError::None && !manager.owns(b) && manager.destroy(b) == BufferError::NotFound);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  {
    // A window with an offset (the BCM2835's 0x40000000 alias), and one that sees nothing of the arena.
    Vc4V3dBufferManager manager(arena, DmaWindow{0x40000000, 0x80000000});
    Vc4V3dBuffer* b = nullptr;
    CHECK(manager.create(4096, BufferKind::Scanout, &b) == BufferError::None && b->bus() == driver::dma_bus_address(b->view().data()) + 0x40000000);
    bool retained = true;
    CHECK(manager.madvise(b, Madvise::DontNeed, &retained) == BufferError::NotSupported && !retained);
    Vc4V3dBufferManager blind(arena, DmaWindow{0, 4096});
    Vc4V3dBuffer* c = nullptr;
    CHECK(blind.create(4096, BufferKind::User, &c) == BufferError::OutsideWindow && !c);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void cache() {
  drivertest::DmaArena arena;
  Vc4V3dBufferManager manager(arena, kWindow);
  Vc4V3dBuffer* a = nullptr;
  CHECK(manager.create(16384, BufferKind::User, &a) == BufferError::None);
  const uint32_t bus = a->bus();
  a->view().fill(0xab);
  CHECK(manager.destroy(a) == BufferError::None && manager.statistics().cached == 1 && manager.statistics().cached_bytes == 16384);
  // Another size misses; the same size gets the cached memory back, zeroed.
  Vc4V3dBuffer* b = nullptr;
  CHECK(manager.create(8192, BufferKind::User, &b) == BufferError::None && manager.statistics().cache_misses == 2);
  CHECK(manager.create(16000, BufferKind::User, &a) == BufferError::None && a->bus() == bus && manager.statistics().cache_hits == 1);
  bool zero = true;
  for (uint8_t byte : a->view()) zero &= byte == 0;
  CHECK(zero && manager.statistics().cached == 0);
  CHECK(manager.destroy(a) == BufferError::None && manager.destroy(b) == BufferError::None);
  // The cache keeps at most kCacheEntries entries and kCacheBytes bytes: the oldest go first.
  std::vector<Vc4V3dBuffer*> many(Vc4V3dBufferManager::kCacheEntries + 4);
  for (Vc4V3dBuffer*& buffer : many) CHECK(manager.create(4096, BufferKind::User, &buffer) == BufferError::None);
  for (Vc4V3dBuffer* buffer : many) CHECK(manager.destroy(buffer) == BufferError::None);
  CHECK(manager.statistics().cached == Vc4V3dBufferManager::kCacheEntries);
  Vc4V3dBuffer* big = nullptr;
  CHECK(manager.create(static_cast<uint32_t>(Vc4V3dBufferManager::kCacheBytes), BufferKind::User, &big) == BufferError::None);
  CHECK(manager.destroy(big) == BufferError::None && manager.statistics().cached == 1 &&
        manager.statistics().cached_bytes == Vc4V3dBufferManager::kCacheBytes);
  CHECK(manager.purge() == Vc4V3dBufferManager::kCacheBytes && manager.statistics().cached == 0);
  manager.release_all();
  CHECK(arena.live_device_allocations() == 0);
}

void purgeable_and_held() {
  drivertest::DmaArena arena(1u << 20);   // 1 MiB: pressure comes quickly
  Vc4V3dBufferManager manager(arena, kWindow);
  Vc4V3dBuffer* a = nullptr;
  Vc4V3dBuffer* b = nullptr;
  CHECK(manager.create(512u << 10, BufferKind::User, &a) == BufferError::None);
  CHECK(manager.create(256u << 10, BufferKind::User, &b) == BufferError::None);
  bool retained = false;
  CHECK(manager.madvise(a, static_cast<Madvise>(2), &retained) == BufferError::BadAdvice);
  CHECK(manager.madvise(a, Madvise::DontNeed, &retained) == BufferError::None && retained);
  CHECK(manager.madvise(b, Madvise::DontNeed, &retained) == BufferError::None && retained);
  // b is in use by a job: it survives; a is purged to make room.
  CHECK(manager.acquire(b));
  Vc4V3dBuffer* c = nullptr;
  CHECK(manager.create(512u << 10, BufferKind::User, &c) == BufferError::None && manager.statistics().purged == 1);
  CHECK(a->purged() && a->view().empty() && !b->purged());
  CHECK(manager.madvise(a, Madvise::WillNeed, &retained) == BufferError::None && !retained && a->purged());
  CHECK(!manager.acquire(a));
  // Nothing left to purge: out of memory.
  Vc4V3dBuffer* d = nullptr;
  CHECK(manager.create(512u << 10, BufferKind::User, &d) == BufferError::OutOfMemory && !d);
  // Destroying a held buffer waits for the job.
  CHECK(manager.destroy(b) == BufferError::None && manager.owns(b) && !manager.acquire(b));
  CHECK(manager.madvise(b, Madvise::WillNeed, &retained) == BufferError::NotFound);
  manager.release(b);
  CHECK(!manager.owns(b));
  CHECK(manager.destroy(a) == BufferError::None && manager.destroy(c) == BufferError::None);
  CHECK(manager.statistics().live == 0 && manager.statistics().live_bytes == 0);
  manager.release_all();
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void shaders() {
  drivertest::DmaArena arena;
  Vc4V3dBufferManager manager(arena, kWindow);
  const std::vector<uint8_t> code = program(1);
  // The n-th shader goes to (n % 4) * 256, from n = 1.
  const uint32_t offsets[] = {256, 512, 768, 0, 256};
  for (uint32_t expected : offsets) {
    Vc4V3dBuffer* s = nullptr;
    CHECK(manager.create_shader(ConstByteView(code.data(), code.size()), &s) == BufferError::None && s && s->kind() == BufferKind::Shader);
    CHECK(s->shader() && s->shader()->instructions == 4 && s->shader_offset() == expected);
    CHECK(s->view().subview(expected, code.size()).equals(ConstByteView(code.data(), code.size())));
    bool rest_zero = true;
    for (uint64_t i = 0; i < s->size(); ++i) rest_zero &= (i >= expected && i < expected + code.size()) || s->view()[i] == 0;
    CHECK(rest_zero);
    bool retained = true;
    CHECK(manager.madvise(s, Madvise::DontNeed, &retained) == BufferError::NotSupported);
  }
  // Rejected code.
  std::vector<uint8_t> bad = code;
  bad.pop_back();
  Vc4V3dBuffer* s = nullptr;
  CHECK(manager.create_shader(ConstByteView(bad.data(), bad.size()), &s) == BufferError::BadShader && manager.last_shader_error() == ShaderError::BadSize);
  std::vector<uint8_t> no_end(code.begin(), code.begin() + 8);
  CHECK(manager.create_shader(ConstByteView(no_end.data(), no_end.size()), &s) == BufferError::BadShader && !s);
  CHECK(manager.create_shader(ConstByteView(), &s) == BufferError::BadSize);
  manager.release_all();
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void memory_runs_out() {
  const std::vector<uint8_t> code = program(2);
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    bool done = false;
    {
      Vc4V3dBufferManager manager(arena, kWindow);
      arena.fail_after(n);
      Vc4V3dBuffer* a = nullptr;
      Vc4V3dBuffer* s = nullptr;
      const BufferError ea = manager.create(8192, BufferKind::User, &a);
      const BufferError es = ea == BufferError::None ? manager.create_shader(ConstByteView(code.data(), code.size()), &s) : BufferError::OutOfMemory;
      arena.clear_failures();
      CHECK(ea == BufferError::None || ea == BufferError::OutOfMemory);
      CHECK(es == BufferError::None || es == BufferError::OutOfMemory);
      done = ea == BufferError::None && es == BufferError::None;
      if (a) CHECK(manager.destroy(a) == BufferError::None);
      if (s) CHECK(manager.destroy(s) == BufferError::None);
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
    if (done || n > 32) break;
  }
}

void threads() {
  drivertest::DmaArena arena;
  Vc4V3dBufferManager manager(arena, kWindow);
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&manager, t] {
      for (int i = 0; i < 200; ++i) {
        Vc4V3dBuffer* b = nullptr;
        if (manager.create(4096u * static_cast<uint32_t>(1 + (i + t) % 3), BufferKind::User, &b) != BufferError::None) continue;
        b->view()[0] = static_cast<uint8_t>(t);
        if (manager.acquire(b)) {
          (void)manager.destroy(b);
          manager.release(b);
        }
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(manager.statistics().live == 0 && manager.statistics().created == 800 && manager.statistics().destroyed == 800);
  manager.release_all();
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  sizes_and_addresses();
  cache();
  purgeable_and_held();
  shaders();
  memory_runs_out();
  threads();
  if (g_failed) {
    printf("Vc4V3dBuffersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dBuffersTest: all passed\n");
  return 0;
}

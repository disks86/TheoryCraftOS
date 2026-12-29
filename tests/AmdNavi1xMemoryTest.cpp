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

// Host test of the Navi 1x memory layer (Navi1x.md 9.1 to 9.3): the GART table and the scratch page placed in VRAM, the dummy page, the
// HubSetup of 9.3, GTT buffers bound into the GART with the 9.2 GART entry (UC, EXECUTABLE, READABLE, WRITEABLE, VALID, SYSTEM, SNOOPED;
// checked against the literal bits, not the code's constants), VRAM buffers at their MC address, release clearing the entries, the TLB
// flush after every change and a failing flush, every bad argument, memory running out at every allocation index, the record table
// filling up, and four threads allocating and releasing at once.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMemory.hpp"

using namespace hardware::amd_navi1x;
using drivertest::DmaArena;
namespace ac = hardware::amd_core;
namespace fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramStart = 0x0000008000000000ull;   // MC address of VRAM
constexpr uint64_t kVramBytes = 64ull << 20;
constexpr uint64_t kGartStart = 0x0000FFFF00000000ull;
constexpr uint64_t kGartBytes = 512ull << 20;
constexpr uint64_t kGartEntry = 0x0003000000000077ull;   // 9.2: MTYPE UC (3) << 48 | WRITEABLE | READABLE | EXECUTABLE | SNOOPED | SYSTEM | VALID

struct Tlb final : IAmdNavi1xGartTlb {
  std::atomic<int> flushes{0};
  bool fail = false;
  bool flush_gart_tlb() override {
    ++flushes;
    return !fail;
  }
};

struct Rig {
  DmaArena arena{64ull << 20};
  std::vector<uint8_t> vram = std::vector<uint8_t>(16ull << 20, 0xEE);   // the BAR 0 view: 16 MiB visible of 64
  AmdNavi1xMemory memory{arena};
  Tlb tlb;

  MemorySetup setup() {
    MemorySetup s;
    s.windows.vram_start = kVramStart;
    s.windows.vram_end = kVramStart + kVramBytes - 1;
    s.windows.gart_start = kGartStart;
    s.windows.gart_end = kGartStart + kGartBytes - 1;
    s.windows.gart_bytes = kGartBytes;
    s.fb_offset = 0;
    s.vram_cpu = ByteView(vram.data(), vram.size());
    s.reserved_low = 1ull << 20;
    return s;
  }
  uint64_t entry(uint64_t page) const {
    const uint64_t table = memory.gart_table_mc() - kVramStart;
    uint64_t v = 0;
    memcpy(&v, vram.data() + table + page * 8, 8);
    return v;
  }
};

void test_init() {
  Rig r;
  CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk && r.memory.ready());
  // The GART table: 512 MiB / 4 KiB * 8 = 1 MiB, page aligned, above the 1 MiB reservation, zeroed (all entries invalid).
  const uint64_t table = r.memory.gart_table_mc() - kVramStart;
  CHECK(table >= (1ull << 20) && table % 4096 == 0);
  bool zero = true;
  for (uint64_t i = 0; i < (1ull << 20); ++i) zero = zero && r.vram[table + i] == 0;
  CHECK(zero);
  CHECK(r.memory.gart_base_pde() == (r.memory.gart_table_mc() | 1));   // 9.3 step 1: the table address | VALID
  const uint64_t scratch = r.memory.scratch_page_mc() - kVramStart;
  CHECK(scratch % 4096 == 0 && (scratch + 4096 <= table || scratch >= table + (1ull << 20)) && r.vram[scratch] == 0);
  CHECK(r.memory.dummy_page_bus() != 0 && r.memory.dummy_page_bus() % 4096 == 0 && r.arena.device_range_ok(r.memory.dummy_page_bus(), 4096));
  const HubSetup hub = r.memory.hub_setup(false, 1ull << 36);
  CHECK(hub.fb_start == kVramStart && hub.fb_end == kVramStart + kVramBytes - 1);
  CHECK(hub.gart_table == r.memory.gart_table_mc() && hub.gart_start == kGartStart && hub.gart_end == kGartStart + kGartBytes - 1);
  CHECK(hub.scratch_page == r.memory.scratch_page_mc() && hub.dummy_page == r.memory.dummy_page_bus() && hub.max_pfn == (1ull << 36));
  CHECK(!hub.virtual_function && r.memory.hub_setup(true, 1).virtual_function);
  r.memory.shutdown();
  CHECK(!r.memory.ready() && r.arena.live_device_allocations() == 0);
}

void test_bad_arguments() {
  Rig r;
  MemorySetup s = r.setup();
  s.windows.gart_bytes = 0;
  CHECK(r.memory.init(s) == MemoryStatus::kBadArgument);
  s = r.setup();
  s.windows.gart_start += 0x800;                         // not page aligned
  CHECK(r.memory.init(s) == MemoryStatus::kBadArgument);
  s = r.setup();
  s.windows.vram_end = s.windows.vram_start - 1;        // inverted
  CHECK(r.memory.init(s) == MemoryStatus::kBadArgument);
  s = r.setup();
  s.reserved_low = 0x800;
  CHECK(r.memory.init(s) == MemoryStatus::kBadArgument);
  s = r.setup();
  s.vram_cpu = ByteView(r.vram.data(), (1ull << 20) + 4096);   // no room for the 1 MiB table above the reservation
  CHECK(r.memory.init(s) == MemoryStatus::kBadArgument);
  CHECK(!r.memory.ready() && r.arena.live_device_allocations() == 0);
  fw::GpuBuffer b;
  CHECK(!r.memory.allocate(4096, 4096, fw::Placement::Gtt, &b) && !b.valid());   // not initialised
}

void test_gtt() {
  Rig r;
  CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk);
  r.memory.set_tlb(&r.tlb);
  fw::GpuBuffer a, b;
  CHECK(r.memory.allocate(3 * 4096 + 5, 4096, fw::Placement::Gtt, &a));
  CHECK(a.valid() && !a.in_vram && a.cpu.size() == 3 * 4096 + 5 && a.cookie != 0);
  CHECK(a.gpu_address >= kGartStart && a.gpu_address + 4 * 4096 <= kGartStart + kGartBytes && a.gpu_address % 4096 == 0);
  const uint64_t page = (a.gpu_address - kGartStart) / 4096;
  const uint64_t bus = reinterpret_cast<uint64_t>(a.cpu.data());
  for (uint64_t i = 0; i < 4; ++i) CHECK(r.entry(page + i) == ((bus + i * 4096) | kGartEntry));
  CHECK(r.entry(page + 4) == 0);
  CHECK(r.tlb.flushes == 1);
  bool zero = true;
  for (uint8_t byte : a.cpu) zero = zero && byte == 0;
  CHECK(zero);
  // A 64 KiB aligned buffer keeps its alignment in the GART.
  CHECK(r.memory.allocate(4096, 0x10000, fw::Placement::VramOrGtt, &b) && !b.in_vram && b.gpu_address % 0x10000 == 0);
  CHECK(r.memory.live_buffers() == 2 && r.memory.gart_pages_used() == 5);
  r.memory.release(a);
  CHECK(!a.valid() && r.entry(page) == 0 && r.entry(page + 3) == 0 && r.tlb.flushes == 3);
  CHECK(r.memory.live_buffers() == 1);
  r.memory.release(a);                                   // a cleared buffer: ignored
  CHECK(r.memory.live_buffers() == 1);
  // A flush that fails: the allocation is refused, its entries cleared again, nothing kept.
  const uint64_t live = r.arena.live_device_allocations();
  r.tlb.fail = true;
  fw::GpuBuffer c;
  CHECK(!r.memory.allocate(4096, 4096, fw::Placement::Gtt, &c) && !c.valid());
  CHECK(r.arena.live_device_allocations() == live && r.memory.live_buffers() == 1);
  for (uint64_t i = 0; i < 64; ++i) CHECK(r.entry(i) == 0 || i == (b.gpu_address - kGartStart) / 4096);
  r.tlb.fail = false;
  CHECK(!r.memory.allocate(0, 4096, fw::Placement::Gtt, &c) && !r.memory.allocate(4096, 3, fw::Placement::Gtt, &c));
  r.memory.shutdown();
  CHECK(r.arena.live_device_allocations() == 0);
}

void test_vram() {
  Rig r;
  CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk);
  fw::GpuBuffer v;
  CHECK(r.memory.allocate(4 << 20, 1 << 20, fw::Placement::Vram, &v));   // the TMR's shape: 4 MiB, 1 MiB aligned
  CHECK(v.in_vram && v.cpu.size() == (4u << 20) && v.gpu_address == kVramStart + v.vram_physical && v.vram_physical % (1 << 20) == 0);
  CHECK(v.cpu.data() == r.vram.data() + v.vram_physical);
  bool zero = true;
  for (uint8_t byte : v.cpu) zero = zero && byte == 0;
  CHECK(zero);
  CHECK(r.memory.gart_pages_used() == 0);
  // More than the 16 MiB visible window holds: refused.
  fw::GpuBuffer big;
  CHECK(!r.memory.allocate(12 << 20, 4096, fw::Placement::Vram, &big) && !big.valid());
  r.memory.release(v);
  CHECK(r.memory.allocate(12 << 20, 4096, fw::Placement::Vram, &big));   // room again after the release
  r.memory.release(big);
}

void test_allocation_failures() {
  // init: the dummy page is the only system allocation; failing it leaves nothing.
  {
    Rig r;
    r.arena.fail_after(0);
    CHECK(r.memory.init(r.setup()) == MemoryStatus::kNoMemory && !r.memory.ready());
    r.arena.clear_failures();
    CHECK(r.arena.live_device_allocations() == 0);
    CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk);
  }
  // A GTT buffer at every allocation index.
  for (uint32_t n = 0;; ++n) {
    Rig r;
    CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk);
    const uint64_t live = r.arena.live_device_allocations();
    r.arena.fail_after(n);
    fw::GpuBuffer b;
    const bool ok = r.memory.allocate(8192, 4096, fw::Placement::Gtt, &b);
    r.arena.clear_failures();
    if (!ok) {
      CHECK(r.arena.live_device_allocations() == live && r.memory.live_buffers() == 0 && r.memory.gart_pages_used() == 0);
      continue;
    }
    r.memory.release(b);
    CHECK(r.arena.live_device_allocations() == live);
    break;
  }
}

void test_record_table_full() {
  Rig r;
  CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk);
  std::vector<fw::GpuBuffer> buffers(AmdNavi1xMemory::kMaxBuffers);
  bool all = true;
  for (fw::GpuBuffer& b : buffers) all = all && r.memory.allocate(4096, 4096, fw::Placement::Gtt, &b);
  CHECK(all);
  fw::GpuBuffer one_more;
  CHECK(!r.memory.allocate(4096, 4096, fw::Placement::Gtt, &one_more));
  for (fw::GpuBuffer& b : buffers) r.memory.release(b);
  CHECK(r.memory.live_buffers() == 0 && r.memory.allocate(4096, 4096, fw::Placement::Gtt, &one_more));
  r.memory.release(one_more);
}

void test_threads() {
  Rig r;
  CHECK(r.memory.init(r.setup()) == MemoryStatus::kOk);
  r.memory.set_tlb(&r.tlb);
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&r, &bad, t] {
      for (int i = 0; i < 200; ++i) {
        fw::GpuBuffer b;
        if (!r.memory.allocate(4096 * (1 + (i % 3)), 4096, (i + t) % 4 == 0 ? fw::Placement::Vram : fw::Placement::Gtt, &b)) {
          ++bad;
          continue;
        }
        b.cpu[0] = static_cast<uint8_t>(t);
        if (b.cpu[0] != t) ++bad;
        r.memory.release(b);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(bad == 0 && r.memory.live_buffers() == 0 && r.memory.gart_pages_used() == 0);
}

}  // namespace

int main() {
  test_init();
  test_bad_arguments();
  test_gtt();
  test_vram();
  test_allocation_failures();
  test_record_table_full();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xMemoryTest: all passed\n");
  return 0;
}

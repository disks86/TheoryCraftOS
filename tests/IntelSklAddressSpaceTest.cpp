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

// A Gen9 per-process address space (docs/Hardware/Intel/Gen9Skylake.md 9.2) and the caching rules (9.3 to 9.5): the entry bits typed
// from the document's table (present 0, writable 1, PWT 3, PCD 4, PAT 7 of a 4 KiB PTE; bit 11 of a directory entry for 64 KiB pages),
// scratch behind every unused entry, the page sizes Gen9 refuses, and allocation failure at every index.
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAddressSpace.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::PageSize;
using drivertest::DmaArena;

namespace {

constexpr uint64_t MiB = 1ull << 20;
constexpr uint64_t kAddressMask = 0x0000007FFFFFF000ull;   // bits 38:12

IntelSklIdentity identity(uint16_t device, uint8_t revision) {
  IntelSklIdentity id;
  CHECK(identify(device, revision, &id));
  return id;
}

uint64_t leaf(const IntelSklAddressSpace& s, uint64_t address) {
  uint64_t e = 0;
  uint32_t level = 0;
  if (!s.ppgtt().entry_for(address, &e, &level)) return ~uint64_t{0};
  return e;
}

void test_policy() {
  const IntelSklIdentity skl = identity(0x1912, 0x9), bxt = identity(0x5A84, 0xB);
  // PAT index = PAT * 4 + PCD * 2 + PWT; MOCS = table index << 1.
  CachePolicy p = cache_policy(skl, ObjectKind::Default);
  CHECK(p.pat_index == 4 && p.mocs == 0x04 && !p.cpu_flush);
  p = cache_policy(skl, ObjectKind::External);
  CHECK(p.pat_index == 4 && p.mocs == 0x02 && !p.cpu_flush);
  p = cache_policy(skl, ObjectKind::Scanout);
  CHECK(p.pat_index == 3 && p.mocs == 0x02 && !p.cpu_flush);
  p = cache_policy(skl, ObjectKind::Uncached);
  CHECK(p.pat_index == 3 && p.mocs == 0x00 && !p.cpu_flush);
  // LP: no LLC. PAT 4 snoops the CPU caches; the uncached kinds need a CPU flush unless mapped write-combined.
  CHECK(!cache_policy(bxt, ObjectKind::Default).cpu_flush);
  CHECK(cache_policy(bxt, ObjectKind::Scanout).cpu_flush && cache_policy(bxt, ObjectKind::Uncached).cpu_flush);
  CHECK(!cache_policy(bxt, ObjectKind::Uncached, true).cpu_flush);
  CHECK(IntelSklAddressSpace::best_page_size(0x10000, 0x20000, 0x30000) == PageSize::Size64K);
  CHECK(IntelSklAddressSpace::best_page_size(0x10000, 0x21000, 0x30000) == PageSize::Size4K);
  CHECK(IntelSklAddressSpace::best_page_size(0x10000, 0x20000, 0) == PageSize::Size4K);
}

void test_mappings() {
  DmaArena arena;
  const uint64_t heap_before = arena.live_heap_allocations();
  {
    IntelSklAddressSpace s(identity(0x1912, 0x9), arena);
    CHECK(s.map(0, 0x1000, 4096, ObjectKind::Default) == MemStatus::NotReady);
    CHECK(s.initialize() == MemStatus::Ok);
    CHECK(s.ppgtt().levels() == 4 && s.ppgtt().address_bits() == 48 && s.pml4() != 0);
    // Default: present, writable, PAT bit 7 (index 4).
    CHECK(s.map(0x10000000, 0x123456000ull, 4096, ObjectKind::Default) == MemStatus::Ok);
    CHECK(leaf(s, 0x10000000) == (0x123456000ull | 0x1 | 0x2 | (1u << 7)));
    CHECK(s.ppgtt().translate(0x10000123).has_value() && *s.ppgtt().translate(0x10000123) == 0x123456123ull);
    // The other entries of that table point at the scratch page, never non-present.
    CHECK((leaf(s, 0x10003000) & kAddressMask) == s.ppgtt().scratch_page() && (leaf(s, 0x10003000) & 1) == 1);
    // Scanout: PWT and PCD (index 3), read-only clears bit 1.
    CHECK(s.map(0x10001000, 0x200000, 4096, ObjectKind::Scanout, PageSize::Size4K, true) == MemStatus::Ok);
    CHECK(leaf(s, 0x10001000) == (0x200000ull | 0x1 | (1u << 3) | (1u << 4)));
    // 64 KiB pages: the hint (bit 11 of the directory entry) only once the whole 2 MiB is 64 KiB pages.
    CHECK(s.map(4 * MiB, 0x40000000, MiB, ObjectKind::Default, PageSize::Size64K) == MemStatus::Ok);
    CHECK(!s.ppgtt().ips(4 * MiB));
    CHECK(s.map(5 * MiB, 0x40100000, MiB, ObjectKind::Default, PageSize::Size64K) == MemStatus::Ok);
    CHECK(s.ppgtt().ips(4 * MiB) && s.ppgtt().ips(6 * MiB - 1));
    CHECK(*s.ppgtt().translate(4 * MiB + 0x12345) == 0x40000000ull + 0x12345);
    CHECK(s.map(8 * MiB + 0x1000, 0x50000000, 0x10000, ObjectKind::Default, PageSize::Size64K) == MemStatus::BadArgument);
    // Unmapping a 64 KiB page clears the hint again; the range reads scratch.
    CHECK(s.unmap(4 * MiB, 0x10000) == MemStatus::Ok);
    CHECK(!s.ppgtt().ips(4 * MiB));
    // The sizes Gen9 does not use, and an unknown kind.
    CHECK(s.map(16 * MiB, 0x80000000ull, 2 * MiB, ObjectKind::Default, PageSize::Size2M) == MemStatus::Unsupported);
    CHECK(s.map(1ull << 30, 1ull << 30, 1ull << 30, ObjectKind::Default, PageSize::Size1G) == MemStatus::Unsupported);
    CHECK(s.map(20 * MiB, 0x1000, 4096, static_cast<ObjectKind>(9)) == MemStatus::BadArgument);
    // Beyond 48 bits; overlap.
    CHECK(s.map(1ull << 48, 0x1000, 4096, ObjectKind::Default) == MemStatus::BadArgument);
    CHECK(s.map(0x10000000, 0x9000, 4096, ObjectKind::Default) == MemStatus::Busy);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == heap_before);
  // 15.8 rule 2: a vGPU without the huge-page capability maps 4 KiB pages only.
  {
    IntelSklAddressSpace s(identity(0x1912, 0x9), arena, false);
    CHECK(!s.allows_64k());
    CHECK(s.initialize() == MemStatus::Ok);
    CHECK(s.page_size_for(0x10000, 0x20000, 0x30000) == PageSize::Size4K);
    CHECK(s.map(4 * MiB, 0x40000000, MiB, ObjectKind::Default, PageSize::Size64K) == MemStatus::Unsupported);
    CHECK(!s.ppgtt().translate(4 * MiB).has_value() || *s.ppgtt().translate(4 * MiB) != 0x40000000ull);
    CHECK(s.map(4 * MiB, 0x40000000, MiB, ObjectKind::Default) == MemStatus::Ok && !s.ppgtt().ips(4 * MiB));
    IntelSklAddressSpace native(identity(0x1912, 0x9), arena);
    CHECK(native.allows_64k() && native.page_size_for(0x10000, 0x20000, 0x30000) == PageSize::Size64K);
    CHECK(native.page_size_for(0x10000, 0x21000, 0x30000) == PageSize::Size4K);
  }
  CHECK(arena.live_device_allocations() == 0);
  // Not Gen9.
  {
    IntelSklIdentity fake = identity(0x1912, 0x9);
    fake.platform = hardware::intel_mem::Platform::IceLake;
    IntelSklAddressSpace s(fake, arena);
    CHECK(s.initialize() == MemStatus::Unsupported);
  }
}

void test_allocation_failures() {
  // Allocation failure at every index of initialize() and of a first mapping, then nothing left allocated.
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    bool done = false;
    {
      IntelSklAddressSpace s(identity(0x1912, 0x9), arena);
      arena.fail_after(n);
      MemStatus st = s.initialize();
      if (st == MemStatus::Ok) st = s.map(0x7000'0000'0000ull, 0x1000, 4096, ObjectKind::Default);
      CHECK(st == MemStatus::Ok || st == MemStatus::OutOfMemory);
      done = st == MemStatus::Ok;
    }
    CHECK(arena.live_device_allocations() == 0);
    if (done || n > 64) break;
  }
}

}  // namespace

int main() {
  test_policy();
  test_mappings();
  test_allocation_failures();
  if (g_failed) {
    printf("IntelSklAddressSpaceTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklAddressSpaceTest: all passed\n");
  return 0;
}

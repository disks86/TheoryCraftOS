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

// The PPGTT of the Intel memory-and-submission unit (MemoryAndSubmission.md 9.3): the gen 6/7 aliasing PPGTT through the GGTT, and the
// gen 8+ multi-level tables with their entry bits, huge pages, 64 KiB pages (IPS and PS64), null pages and every out-of-memory point.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeIntelMemGtt;
using drivertest::IntelMemRig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB, GiB = 1024 * MiB;

uint32_t read32_at(uint64_t bus) {   // a table entry the unit wrote into DMA memory
  uint32_t v = 0;
  const uint8_t* p = hardware::driver::dma_pointer(bus);
  for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}

struct AliasRig {
  explicit AliasRig(Platform p) : rig(p), window(1u << 19, 4), tlb(rig.uncore), ggtt(window, rig.uncore, tlb, arena), ppgtt(ggtt, rig.uncore, arena) {}
  MemStatus init() {
    GgttConfig c;
    c.entries = 1u << 19;
    c.mappable_bytes = 256 * MiB;
    c.scratch_bus = 0x5000;
    const MemStatus st = ggtt.initialize(c);
    return st != MemStatus::Ok ? st : ppgtt.initialize();
  }
  IntelMemRig rig;
  DmaArena arena;
  FakeIntelMemGtt window;
  IntelMemTlb tlb;
  IntelMemGgtt ggtt;
  IntelMemAliasingPpgtt ppgtt;
};

void test_aliasing() {
  AliasRig a(Platform::IvyBridge);
  CHECK(a.ppgtt.map(0, 0x1000, 4096, CacheLevel::Cached) == MemStatus::NotReady);
  CHECK(a.init() == MemStatus::Ok);
  // The directory: 512 entries in the GGTT, 64 KiB aligned, all pointing at the scratch table; PP_DIR_BASE = (index x 4) << 10.
  const uint64_t dir = a.ppgtt.directory_ggtt_address();
  CHECK(dir % (64 * KiB) == 0 && dir >= 256 * MiB);   // not in the aperture
  CHECK(a.ppgtt.directory_base() == static_cast<uint32_t>((dir / 4096 * 4) << 10));
  const uint64_t scratch_pde = a.window.entry(dir / 4096);
  CHECK((scratch_pde & 1) == 1);
  bool same = true;
  for (uint64_t i = 0; i < 512; ++i) same &= a.window.entry(dir / 4096 + i) == scratch_pde;
  CHECK(same);
  // The scratch table holds 1024 scratch PTEs (uncached: 0x3 with valid).
  const uint64_t scratch_table = gen6_entry_address(static_cast<uint32_t>(scratch_pde));
  const uint32_t scratch_pte = read32_at(scratch_table);
  CHECK((scratch_pte & 0x7) == 0x3);
  CHECK(read32_at(scratch_table + 4 * 1023) == scratch_pte);
  // Map three pages at 4 MiB + 8 KiB: directory entry 1 now points at a new table.
  CHECK(a.ppgtt.map(4 * MiB + 8 * KiB, 0xab12345000ull, 3 * 4096, CacheLevel::Cached) == MemStatus::Ok);
  CHECK(a.ppgtt.needs_reload());
  const uint64_t pde = a.window.entry(dir / 4096 + 1);
  CHECK(pde != scratch_pde && (pde & 1) == 1);
  CHECK(a.window.entry(dir / 4096 + 0) == scratch_pde && a.window.entry(dir / 4096 + 2) == scratch_pde);
  const uint64_t table = gen6_entry_address(static_cast<uint32_t>(pde));
  CHECK(read32_at(table + 4 * 2) == 0x12345ab7u);   // 0xab12345000 cached on Ivy Bridge
  CHECK(read32_at(table + 4 * 3) == 0x12346ab7u);
  CHECK(read32_at(table + 4 * 5) == scratch_pte);
  // A page above 40 bits, a misaligned page, a mapping over another: refused.
  CHECK(a.ppgtt.map(0, 0x10000000000ull, 4096, CacheLevel::Cached) == MemStatus::BadArgument);
  CHECK(a.ppgtt.map(0, 0x1800, 4096, CacheLevel::Cached) == MemStatus::BadArgument);
  CHECK(a.ppgtt.map(4 * MiB + 12 * KiB, 0x1000, 4096, CacheLevel::Cached) == MemStatus::Busy);
  CHECK(a.ppgtt.map(2 * GiB, 0x1000, 4096, CacheLevel::Cached) == MemStatus::BadArgument);   // the space is 2 GiB
  a.ppgtt.clear_reload();
  CHECK(a.ppgtt.unmap(4 * MiB + 8 * KiB, 3 * 4096) == MemStatus::Ok);
  CHECK(read32_at(table + 4 * 2) == scratch_pte);
  CHECK(a.ppgtt.needs_reload());
  // Enable on Ivy Bridge, render and blitter rings.
  a.rig.gt.regs.clear_log();
  a.rig.gt.regs.poke(0x4090, 1u << 4);
  const uint32_t bases[] = {0x2000, 0x22000};
  CHECK(a.ppgtt.enable(ArrayView<const uint32_t>(bases, 2)) == MemStatus::Ok);
  CHECK(a.rig.gt.regs.peek(0x14090) == (3u << 8));
  CHECK(a.rig.gt.regs.peek(0x4090) == (1u << 3));
  CHECK(a.rig.gt.regs.wrote_in_order({{0x229c, 0x02000200}, {0x2229c, 0x02000200}, {0x2220, 0xffffffffu}, {0x2228, a.ppgtt.directory_base()},
                                      {0x22220, 0xffffffffu}, {0x22228, a.ppgtt.directory_base()}}));
  // Sandy Bridge: the ECO bits and GFX_MODE instead of RING_MODE.
  AliasRig s(Platform::SandyBridge);
  CHECK(s.init() == MemStatus::Ok);
  CHECK(s.ppgtt.enable(ArrayView<const uint32_t>(bases, 1)) == MemStatus::Ok);
  CHECK(s.rig.gt.regs.peek(0x14090) == ((1u << 13) | (3u << 8)));
  CHECK(s.rig.gt.regs.peek(0x24000) == (1u << 8));
  CHECK(s.rig.gt.regs.peek(0x4090) == ((1u << 10) | (3u << 3)));
  CHECK(s.rig.gt.regs.writes_to(0x2520) == std::vector<uint64_t>{0x02000200});
  CHECK(s.rig.gt.regs.writes_to(0x229c).empty());
  // Haswell: GAM_ECOCHK bits 4:3 = 3.
  AliasRig h(Platform::Haswell);
  CHECK(h.init() == MemStatus::Ok);
  CHECK(h.ppgtt.enable(ArrayView<const uint32_t>(bases, 1)) == MemStatus::Ok);
  CHECK(h.rig.gt.regs.peek(0x4090) == (3u << 3));
  // A dead device.
  h.rig.gt.regs.set_dead(true);
  CHECK(h.ppgtt.enable(ArrayView<const uint32_t>(bases, 1)) == MemStatus::Dead);
  // Not on gen 8.
  AliasRig b(Platform::Broadwell);
  CHECK(b.ppgtt.initialize() == MemStatus::Unsupported);
}

void test_aliasing_out_of_memory() {
  for (uint32_t k = 0; k < 8; ++k) {
    AliasRig a(Platform::IvyBridge);
    GgttConfig c;
    c.entries = 1u << 19;
    c.mappable_bytes = 256 * MiB;
    c.scratch_bus = 0x5000;
    CHECK(a.ggtt.initialize(c) == MemStatus::Ok);
    const uint64_t before = a.arena.live_device_allocations();
    a.arena.fail_after(k, true);
    MemStatus st = a.ppgtt.initialize();
    if (st == MemStatus::Ok) st = a.ppgtt.map(0, 0x1000, 4096, CacheLevel::Cached);
    CHECK(st == MemStatus::Ok || st == MemStatus::OutOfMemory);
    if (st == MemStatus::OutOfMemory) {
      // Nothing half-built is visible: the directory still reads scratch (or was never placed).
      CHECK(a.arena.live_device_allocations() <= before + 3);
    }
    a.arena.clear_failures();
  }
}

PpgttMapping cached() { return PpgttMapping{}; }

uint64_t leaf(const IntelMemPpgtt& p, uint64_t address, uint32_t* level = nullptr) {
  uint64_t e = 0;
  uint32_t l = 0;
  if (!p.entry_for(address, &e, &l)) return ~uint64_t{0};
  if (level) *level = l;
  return e;
}

void test_full_ppgtt_entries() {
  DmaArena arena;
  {
    IntelMemPpgtt p(make_device(Platform::Skylake), arena);
    CHECK(p.map(0, 0x1000, 4096, cached()) == MemStatus::NotReady);
    CHECK(p.initialize() == MemStatus::Ok);
    CHECK(p.levels() == 4 && p.address_bits() == 48);
    CHECK(p.scratch_page() != 0);
    // A 4 KiB page, cached: gen 8 to 11 PAT index 4 = bit 7 of a 4 KiB entry; present, writable.
    CHECK(p.map(0x7fff00001000ull, 0x123456000ull, 4096, cached()) == MemStatus::Ok);
    uint32_t level = 0;
    CHECK(leaf(p, 0x7fff00001000ull, &level) == (0x123456000ull | 0x3 | (1u << 7)) && level == 3);
    // Uncached: PAT index 3 = bits 3 and 4.
    PpgttMapping uc;
    uc.cache = CacheLevel::Uncached;
    CHECK(p.map(0x2000, 0x8000, 4096, uc) == MemStatus::Ok);
    CHECK(leaf(p, 0x2000) == (0x8000 | 0x3 | 0x18));
    // Read-only clears the writable bit on gen 8 to 10; PAT index 7 at bits 3, 4, 7.
    PpgttMapping ro;
    ro.read_only = true;
    ro.pat_index = 7;
    CHECK(p.map(0x3000, 0x9000, 4096, ro) == MemStatus::Ok);
    CHECK(leaf(p, 0x3000) == (0x9000 | 0x1 | 0x18 | (1u << 7)));
    ro.pat_index = 8;
    CHECK(p.map(0x4000, 0x9000, 4096, ro) == MemStatus::BadArgument);
    // A 2 MiB page: bit 7 is PS, PAT bit 2 moves to bit 12.
    PpgttMapping big;
    big.pat_index = 4;
    CHECK(p.map(2 * GiB, 0x40000000, 2 * MiB, big, PageSize::Size2M) == MemStatus::Ok);
    CHECK(leaf(p, 2 * GiB + 0x1234, &level) == (0x40000000 | 0x3 | (1u << 7) | (1u << 12)) && level == 2);
    CHECK(p.map(2 * GiB + 4 * MiB, 0x40001000, 2 * MiB, big, PageSize::Size2M) == MemStatus::BadArgument);
    // 1 GiB pages only from gen 12.
    CHECK(p.map(4 * GiB, GiB, GiB, cached(), PageSize::Size1G) == MemStatus::Unsupported);
    // Local memory only on discrete parts.
    PpgttMapping local;
    local.local = true;
    CHECK(p.map(0x5000, 0x1000, 4096, local) == MemStatus::BadArgument);
    // Above the address space or above 52 physical bits.
    CHECK(p.map(1ull << 48, 0x1000, 4096, cached()) == MemStatus::BadArgument);
    CHECK(p.map(0x6000, 1ull << 52, 4096, cached()) == MemStatus::BadArgument);
    // Overlap, then unmap back to scratch.
    CHECK(p.map(0x2000, 0x8000, 4096, cached()) == MemStatus::Busy);
    CHECK(p.unmap(0x2000, 4096) == MemStatus::Ok);
    const uint64_t scratch_leaf = leaf(p, 0x2000);
    CHECK((scratch_leaf & 0x000FFFFFFFFFF000ull) == p.scratch_page());
    CHECK(p.map(0x2000, 0x8000, 4096, cached()) == MemStatus::Ok);
    CHECK(p.map_null(0x10000, 4096) == MemStatus::Unsupported);
    CHECK(p.unmap(0x1001, 4096) == MemStatus::BadArgument);
  }
  // Gen 11: read-only refused; Tiger Lake: 1 GiB pages and null pages; directory entries 1 | 2.
  {
    IntelMemPpgtt p(make_device(Platform::IceLake), arena);
    CHECK(p.initialize() == MemStatus::Ok);
    PpgttMapping ro;
    ro.read_only = true;
    CHECK(p.map(0x1000, 0x1000, 4096, ro) == MemStatus::BadArgument);
  }
  {
    IntelMemPpgtt p(make_device(Platform::TigerLake), arena);
    CHECK(p.initialize() == MemStatus::Ok);
    CHECK(p.map(4 * GiB, 3 * GiB, GiB, cached(), PageSize::Size1G) == MemStatus::Ok);
    uint32_t level = 0;
    // Gen 12 cached is PAT index 0; bit 7 is PS.
    CHECK(leaf(p, 4 * GiB + 5 * MiB, &level) == (3 * GiB | 0x3 | (1u << 7)) && level == 1);
    CHECK(p.map_null(0x100000, 8192) == MemStatus::Ok);
    CHECK(leaf(p, 0x101000) == (0x3 | (1u << 9)));
    // The root's entries.
    uint64_t root_entry = 0;
    CHECK(p.entry_for(0x100000, &root_entry, &level));
    CHECK(p.unmap(4 * GiB, GiB) == MemStatus::Ok);
  }
  // Meteor Lake: PAT bit 3 at bit 62. Lunar Lake: bit 4 at 61.
  {
    IntelMemPpgtt p(make_device(Platform::MeteorLake), arena);
    CHECK(p.initialize() == MemStatus::Ok);
    PpgttMapping m;
    m.pat_index = 15;
    CHECK(p.map(0x1000, 0x1000, 4096, m) == MemStatus::Ok);
    CHECK(leaf(p, 0x1000) == (0x1000 | 0x3 | 0x18 | (1u << 7) | (1ull << 62)));
    m.pat_index = 16;
    CHECK(p.map(0x2000, 0x1000, 4096, m) == MemStatus::BadArgument);
    IntelMemPpgtt l(make_device(Platform::LunarLake), arena);
    CHECK(l.initialize() == MemStatus::Ok);
    m.pat_index = 31;
    CHECK(l.map(0x1000, 0x1000, 4096, m) == MemStatus::Ok);
    CHECK(leaf(l, 0x1000) == (0x1000 | 0x3 | 0x18 | (1u << 7) | (1ull << 62) | (1ull << 61)));
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_levels_and_legacy() {
  DmaArena arena;
  {
    IntelMemPpgtt p(make_device(Platform::Cherryview), arena);
    CHECK(p.initialize() == MemStatus::Ok);
    CHECK(p.levels() == 3 && p.address_bits() == 32);
    for (uint32_t i = 0; i < 4; ++i) {
      uint64_t pd = 0;
      CHECK(p.pdp(i, &pd) && pd != 0);
    }
    uint64_t pd = 0;
    CHECK(!p.pdp(4, &pd));
    CHECK(p.map(4 * GiB, 0x1000, 4096, cached()) == MemStatus::BadArgument);
    CHECK(p.map(3 * GiB, 0x1000, 4096, cached()) == MemStatus::Ok);
  }
  {
    IntelMemPpgtt p(make_device(Platform::Broadwell), arena);
    PpgttOptions o;
    o.legacy_32bit = true;
    CHECK(p.initialize(o) == MemStatus::Ok && p.levels() == 3);
    uint64_t pd = 0;
    CHECK(p.pdp(0, &pd));
    PpgttOptions none;
    none.scratch = ScratchKind::None;
    CHECK(p.initialize(none) == MemStatus::Ok && p.levels() == 4);
    CHECK(p.scratch_page() == 0);
    CHECK(!p.pdp(0, &pd));
  }
  {
    IntelMemPpgtt p(make_device(Platform::IceLake), arena);
    PpgttOptions o;
    o.legacy_32bit = true;   // gen 11: always four levels
    CHECK(p.initialize(o) == MemStatus::Ok && p.levels() == 4);
  }
  {
    IntelMemDevice pvc = make_device(Platform::PonteVecchio);
    IntelMemPpgtt p(pvc, arena);
    CHECK(p.initialize() == MemStatus::Ok);
    CHECK(p.levels() == 5 && p.address_bits() == 57);
    // The directory PAT index on PVC is 3: bits 3 and 4 of every directory entry.
    CHECK((p.directory_bits() & 0x18) == 0x18);
  }
  {
    IntelMemPpgtt p(make_device(Platform::Haswell), arena);
    CHECK(p.initialize() == MemStatus::Unsupported);
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_64k_pages() {
  DmaArena arena;
  // Before 12.55: IPS in the directory entry once the whole 2 MiB is 64 KiB pages; cleared when one is taken out.
  {
    IntelMemPpgtt p(make_device(Platform::Skylake), arena);
    CHECK(p.initialize() == MemStatus::Ok);
    CHECK(p.map(0, 0x200000, MiB, cached(), PageSize::Size64K) == MemStatus::Ok);
    CHECK(!p.ips(0));
    CHECK(p.map(MiB, 0x400000, MiB, cached(), PageSize::Size64K) == MemStatus::Ok);
    CHECK(p.ips(0) && p.ips(MiB + 5));
    CHECK(leaf(p, 0x11000) == (0x211000 | 0x83));   // the 4 KiB entries are ordinary, no PS64
    CHECK(p.map(0x1000, 0x1000, 4096, cached(), PageSize::Size64K) == MemStatus::BadArgument);
    CHECK(p.unmap(MiB, 64 * KiB) == MemStatus::Ok);
    CHECK(!p.ips(0));
    // 4 KiB pages filling a 2 MiB range never set IPS.
    CHECK(p.map(2 * MiB, 0x800000, 2 * MiB, cached()) == MemStatus::Ok);
    CHECK(!p.ips(2 * MiB));
  }
  // 12.55 and later: PS64 (bit 8) in all 16 entries, no IPS.
  {
    IntelMemPpgtt p(make_device(Platform::Dg2), arena);
    CHECK(p.initialize() == MemStatus::Ok);
    PpgttMapping local;
    local.local = true;
    CHECK(p.map(0, 0x10000, 2 * MiB, local, PageSize::Size64K) == MemStatus::Ok);
    const uint64_t e = leaf(p, 0xf000);
    CHECK((e & (1u << 8)) != 0 && (e & (1u << 11)) != 0);
    CHECK(e == (0x1f000 | 0x3 | (1u << 8) | (1u << 11) | ((IntelMemPat::index_for(make_device(Platform::Dg2), CacheLevel::Cached) & 3u) << 3)));
    CHECK(!p.ips(0));
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_full_out_of_memory() {
  // Fail every device allocation in turn while building and mapping across several tables: OutOfMemory, never a crash, everything given
  // back when the object goes away.
  for (uint32_t k = 0; k < 16; ++k) {
    DmaArena arena;
    {
      IntelMemPpgtt p(make_device(Platform::TigerLake), arena);
      arena.fail_after(k, true);
      MemStatus st = p.initialize();
      if (st == MemStatus::Ok) st = p.map(0, 0x1000, 4096, cached());
      if (st == MemStatus::Ok) st = p.map(512 * GiB + 2 * MiB, 0x2000, 4096, cached());
      if (st == MemStatus::Ok) st = p.map(4 * MiB, 0x400000, 2 * MiB, cached(), PageSize::Size2M);
      CHECK(st == MemStatus::Ok || st == MemStatus::OutOfMemory);
      if (st == MemStatus::OutOfMemory) CHECK(k < 12);
      arena.clear_failures();
      // A failed map leaves the tables usable.
      if (p.levels() != 0 && p.root() != 0) {
        const MemStatus again = p.map(8 * MiB, 0x8000, 4096, cached());
        CHECK(again == MemStatus::Ok || again == MemStatus::NotReady);
      }
    }
    CHECK(arena.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  test_aliasing();
  test_aliasing_out_of_memory();
  test_full_ppgtt_entries();
  test_levels_and_legacy();
  test_64k_pages();
  test_full_out_of_memory();
  if (g_failed) {
    printf("IntelMemPpgttTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemPpgttTest: all passed\n");
  return 0;
}

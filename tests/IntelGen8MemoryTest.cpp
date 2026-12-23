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

// The memory facts of docs/Hardware/Intel/Gen8Broadwell.md 4.1 and 9 for the Gen8 unit: the GMCH control rows of 4.1 for both
// platforms (GGMS, GMS with the Cherryview three-range code, BDSM, GEN6_STOLEN_RESERVED decoded both ways) through
// intel_mem::probe_stolen, the GGTT configuration, the private PAT values of 9.4 as IntelMemPat programs them, the TLB invalidation of 9.5
// (registers, poll, timeout), the PPGTT of 9.3 per platform (levels, PML4 / four directories, PTE cache bits, read-only pages, scratch,
// canonical addresses, every allocation failing), and the surface and MOCS facts of 9.6 and 9.7.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::IntelGen8Rig;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20;
constexpr uint32_t kReserved = 0x1082c0;

struct Config {
  RegisterModel space{"config", 0x100};
  Config(uint16_t ggc, uint32_t bdsm) {
    space.define(0x50).width(2).reset_value(ggc);
    space.define(0x5c).reset_value(bdsm);
    space.reset();
  }
};

StolenLayout probe(IntelGen8Rig& rig, uint16_t ggc, uint32_t bdsm, uint32_t reserved, MemStatus* status, uint64_t aperture = 256 * MiB) {
  Config config(ggc, bdsm);
  rig.gt.regs.poke(kReserved, reserved);
  StolenLayout layout;
  *status = gen8_probe_stolen(rig.device, rig.uncore, config.space, aperture, false, &layout);
  CHECK(config.space.violations().empty());
  return layout;
}

void test_broadwell_stolen() {
  IntelGen8Rig rig(0x1616);
  MemStatus st = MemStatus::Ok;
  // GGMS 3 (8 MiB of entries: 4 GiB of address space), GMS 2 (64 MiB), base 0x7c000000, nothing reserved (base bits zero).
  StolenLayout l = probe(rig, (2u << 8) | (3u << 6), 0x7c000001u, 0x1u, &st);
  CHECK(st == MemStatus::Ok);
  CHECK(l.gtt_bytes == 8 * MiB);
  CHECK(l.ggtt_entries == 1ull << 20);
  CHECK(l.ggtt_bytes == 4ull << 30);
  CHECK(l.stolen_base == 0x7c000000u);
  CHECK(l.stolen_bytes == 64 * MiB);
  CHECK(l.reserved_bytes == 0);
  CHECK(l.stolen_usable);
  CHECK(l.allocatable_bytes() == 64 * MiB);
  // GGMS 1 (2 MiB: 1 GiB), GMS 1 (32 MiB); reserved from base 0x7d000000 to the end of stolen memory (the size field is not used).
  l = probe(rig, (1u << 8) | (1u << 6), 0x7c000000u, 0x7d000000u | (3u << 7) | 1u, &st);
  CHECK(st == MemStatus::Ok);
  CHECK(l.gtt_bytes == 2 * MiB);
  CHECK(l.ggtt_bytes == 1ull << 30);
  CHECK(l.stolen_bytes == 32 * MiB);
  CHECK(l.reserved_base == 0x7d000000u);
  CHECK(l.reserved_bytes == 16 * MiB);
  CHECK(l.allocatable_bytes() == 16 * MiB);
  // The enable bit clear: nothing reserved, whatever the base says.
  l = probe(rig, (1u << 8) | (1u << 6), 0x7c000000u, 0x7d000000u, &st);
  CHECK(st == MemStatus::Ok);
  CHECK(l.reserved_bytes == 0);
  // GMS 4 (128 MiB), GGMS 2 (4 MiB: 2 GiB).
  l = probe(rig, (4u << 8) | (2u << 6), 0x70000000u, 0, &st);
  CHECK(st == MemStatus::Ok);
  CHECK(l.stolen_bytes == 128 * MiB);
  CHECK(l.ggtt_bytes == 2ull << 30);
  // The GGTT configuration of that layout: the mappable part is BAR 2, write-combining with scratch.
  const GgttConfig g = gen8_ggtt_config(l, 256 * MiB, 0x5000, 0x10000, 0x800000);
  CHECK(g.entries == l.ggtt_entries && g.mappable_bytes == 256 * MiB && g.scratch_bus == 0x5000 && g.wc_mapping && g.use_scratch && !g.guc);
  CHECK(g.preserve_start == 0x10000 && g.preserve_bytes == 0x800000);
  CHECK(gen8_ggtt_config(l, 8ull << 30, 0x5000).mappable_bytes == l.ggtt_bytes);   // never more than the GGTT
  // The VGA disable bit is bit 1 of the same word.
  CHECK(gen8_vga_disabled(0x0002) && !gen8_vga_disabled(0x00c0));
  // A device that does not answer.
  Config dead(0xFFFF, 0xFFFFFFFFu);
  StolenLayout none;
  CHECK(gen8_probe_stolen(rig.device, rig.uncore, dead.space, 256 * MiB, false, &none) == MemStatus::Dead);
  // Assigned to a virtual machine: decoded but not usable.
  Config vm((2u << 8) | (3u << 6), 0x7c000000u);
  rig.gt.regs.poke(kReserved, 0);
  CHECK(gen8_probe_stolen(rig.device, rig.uncore, vm.space, 256 * MiB, true, &none) == MemStatus::Ok);
  CHECK(!none.stolen_usable && none.allocatable_bytes() == 0 && none.stolen_bytes == 64 * MiB);
  // Not a Gen8 device.
  CHECK(gen8_probe_stolen(make_device(Platform::Haswell), rig.uncore, vm.space, 256 * MiB, false, &none) == MemStatus::BadArgument);
}

void test_cherryview_stolen() {
  IntelGen8Rig rig(0x22b0);
  MemStatus st = MemStatus::Ok;
  // GGMS bits 9:8 = 3: 1 << 23 = 8 MiB of entries. GMS bits 7:3 by the three ranges.
  struct Row {
    uint32_t gms;
    uint64_t bytes;
  };
  const Row rows[] = {
      {0x01, 32 * MiB}, {0x02, 64 * MiB}, {0x10, 512 * MiB},           // GMS x 32 MiB below 0x11
      {0x11, 8 * MiB},  {0x12, 12 * MiB}, {0x16, 28 * MiB},            // (GMS - 0x11) x 4 MiB + 8 MiB
      {0x17, 36 * MiB}, {0x18, 40 * MiB}, {0x1f, 68 * MiB},            // (GMS - 0x17) x 4 MiB + 36 MiB
  };
  for (const Row& row : rows) {
    const StolenLayout l = probe(rig, static_cast<uint16_t>((3u << 8) | (row.gms << 3)), 0x3b000000u, 0, &st);
    CHECK(st == MemStatus::Ok);
    CHECK(l.gtt_bytes == 8 * MiB);
    if (l.stolen_bytes != row.bytes) printf("  GMS 0x%x: %llu bytes\n", row.gms, static_cast<unsigned long long>(l.stolen_bytes));
    CHECK(l.stolen_bytes == row.bytes);
  }
  // GGMS 1: 2 MiB of entries (1 GiB).
  StolenLayout l = probe(rig, static_cast<uint16_t>((1u << 8) | (2u << 3)), 0x3b000000u, 0, &st);
  CHECK(st == MemStatus::Ok && l.gtt_bytes == 2 * MiB && l.ggtt_bytes == 1ull << 30);
  // Reserved: base bits 31:20, size bits 8:7 (2 = 4 MiB), enable bit 0: [base, base + size).
  l = probe(rig, static_cast<uint16_t>((3u << 8) | (2u << 3)), 0x3b000000u, 0x3e000000u | (2u << 7) | 1u, &st);
  CHECK(st == MemStatus::Ok);
  CHECK(l.stolen_bytes == 64 * MiB);
  CHECK(l.reserved_base == 0x3e000000u);
  CHECK(l.reserved_bytes == 4 * MiB);
  for (uint32_t code = 0; code < 4; ++code) {
    const uint64_t size = (1ull << code) * MiB;   // 1, 2, 4, 8 MiB
    const uint32_t base = static_cast<uint32_t>(0x3f000000u - size);   // the top of the 64 MiB at 0x3b000000
    l = probe(rig, static_cast<uint16_t>((3u << 8) | (2u << 3)), 0x3b000000u, base | (code << 7) | 1u, &st);
    CHECK(st == MemStatus::Ok);
    CHECK(l.reserved_base == base);
    CHECK(l.reserved_bytes == size);
  }
  // Enable clear: nothing reserved.
  l = probe(rig, static_cast<uint16_t>((3u << 8) | (2u << 3)), 0x3b000000u, 0x3e000000u | (2u << 7), &st);
  CHECK(st == MemStatus::Ok && l.reserved_bytes == 0);
}

void test_pat() {
  for (uint16_t id : {uint16_t{0x1616}, uint16_t{0x22b0}}) {
    IntelGen8Rig rig(id);
    CHECK(IntelMemPat::program(rig.uncore, nullptr) == MemStatus::Ok);
    const Gen8Pat pat = gen8_pat(rig.info.platform);
    CHECK(rig.gt.regs.writes_to(0x40e0).size() == 1 && rig.gt.regs.writes_to(0x40e0).back() == pat.low);
    CHECK(rig.gt.regs.writes_to(0x40e4).size() == 1 && rig.gt.regs.writes_to(0x40e4).back() == pat.high);
    // The index a PTE uses for each cache level is the memory-and-submission unit's too.
    for (CacheLevel c : {CacheLevel::Cached, CacheLevel::Uncached, CacheLevel::DisplayWriteThrough})
      CHECK(IntelMemPat::index_for(rig.device, c) == gen8_pat_index(c));
  }
  // 9.4 entry by entry: Broadwell entry 0 write-back LLC, 3 uncached, 4..7 write-back LLC+eLLC with ages 0..3; Cherryview entry 0 snoops.
  CHECK((kPatBroadwellLow & 0xFF) == 0x07 && ((kPatBroadwellLow >> 24) & 0xFF) == 0x00);
  for (uint32_t age = 0; age < 4; ++age) CHECK(((kPatBroadwellHigh >> (8 * age)) & 0xFF) == (0x0bu | (age << 4)));
  CHECK((kPatCherryviewLow & 0x40) != 0);
  CHECK(gen8_pte_pat_bits(4) == (1u << 7) && gen8_pte_pat_bits(3) == ((1u << 3) | (1u << 4)) && gen8_pte_pat_bits(2) == (1u << 4));
}

void test_tlb() {
  IntelGen8Rig rig(0x1626);   // GT3: VCS1 as well
  const uint32_t regs[] = {0x4260, 0x4264, 0x4268, 0x426c, 0x4270};
  for (uint32_t r : regs) rig.gt.regs.define(r).self_clearing(1u, 2);
  IntelMemTlb tlb(rig.uncore);
  // The registers of 5.2 are the memory-and-submission unit's for every engine.
  for (uint32_t e = 0; e < kGen8EngineCount; ++e) {
    const Gen8EngineInfo& info = gen8_engine_info(static_cast<Gen8Engine>(e));
    uint32_t offset = 0, bit = 0;
    bool masked = true;
    CHECK(tlb.ppgtt_register(EngineInstance{info.engine_class, info.instance}, &offset, &bit, &masked));
    CHECK(offset == info.tlb_control && bit == 1u && !masked);
  }
  const Gen8EngineMask all = gen8_engines(rig.info);
  CHECK(gen8_invalidate_tlbs(tlb, rig.info, all) == MemStatus::Ok);
  for (uint32_t r : regs) CHECK(rig.gt.regs.writes_to(r).size() == 1 && rig.gt.regs.writes_to(r).back() == 1u);
  CHECK(rig.fw.users(Domain::Render) == 0);
  // Only the awake engines are written.
  IntelGen8Rig two(0x1626);
  for (uint32_t r : regs) two.gt.regs.define(r).self_clearing(1u, 1);
  IntelMemTlb tlb2(two.uncore);
  CHECK(gen8_invalidate_tlbs(tlb2, two.info, engine_bit(Gen8Engine::Rcs) | engine_bit(Gen8Engine::Bcs)) == MemStatus::Ok);
  CHECK(two.gt.regs.writes_to(0x4260).size() == 1 && two.gt.regs.writes_to(0x426c).size() == 1 && two.gt.regs.writes_to(0x4264).empty());
  CHECK(gen8_invalidate_tlbs(tlb2, two.info, 0) == MemStatus::Ok);
  // VCS1 does not exist on GT2.
  IntelGen8Rig gt2(0x1616);
  IntelMemTlb tlb3(gt2.uncore);
  CHECK(gen8_invalidate_tlbs(tlb3, gt2.info, engine_bit(Gen8Engine::Vcs1)) == MemStatus::BadArgument);
  CHECK(gt2.gt.regs.writes().empty());
  // A bit that never clears: Timeout after the 4 ms budget, the wells given back.
  gt2.gt.regs.define(0x4260);
  CHECK(gen8_invalidate_tlbs(tlb3, gt2.info, engine_bit(Gen8Engine::Rcs)) == MemStatus::Timeout);
  CHECK(gt2.time.total_delay_us() >= 4000);
  CHECK(gt2.fw.users(Domain::Render) == 0);
}

uint64_t pte_of(IntelGen8AddressSpace& space, uint64_t address) {
  uint64_t e = 0;
  CHECK(space.pte(address, &e));
  return e;
}

void test_ppgtt_broadwell() {
  drivertest::DmaArena arena;
  const Gen8DeviceInfo& info = *gen8_find_device(0x1616);
  const IntelMemDevice dev = gen8_mem_device(info, 0, false);
  {
    IntelGen8AddressSpace space(info, dev, arena);
    CHECK(space.map(0x1000, 0x10000, 0x1000, CacheLevel::Cached) == MemStatus::NotReady);
    CHECK(space.initialize() == MemStatus::Ok);
    CHECK(space.tables().levels() == 4);
    CHECK(space.space_bytes() == 1ull << 48 && !space.legacy_32bit());
    uint64_t pdp[4] = {1, 1, 1, 1};
    CHECK(space.context_pdps(pdp));
    CHECK(pdp[0] == space.tables().root() && pdp[0] != 0 && pdp[1] == 0 && pdp[2] == 0 && pdp[3] == 0);
    // Cache levels: 4 cached (bit 7), 3 uncached (bits 3, 4), 2 display (bit 4); present and writable.
    CHECK(space.map(0x100000, 0x20000000, 0x2000, CacheLevel::Cached) == MemStatus::Ok);
    CHECK(space.map(0x200000, 0x20100000, 0x1000, CacheLevel::Uncached) == MemStatus::Ok);
    CHECK(space.map(0x300000, 0x20200000, 0x1000, CacheLevel::DisplayWriteThrough) == MemStatus::Ok);
    CHECK(space.map(0x400000, 0x20300000, 0x1000, CacheLevel::Cached, true) == MemStatus::Ok);
    CHECK(pte_of(space, 0x100000) == (0x20000000u | 0x3u | (1u << 7)));
    CHECK(pte_of(space, 0x101000) == (0x20001000u | 0x3u | (1u << 7)));
    CHECK(pte_of(space, 0x200000) == (0x20100000u | 0x3u | (1u << 3) | (1u << 4)));
    CHECK(pte_of(space, 0x300000) == (0x20200000u | 0x3u | (1u << 4)));
    CHECK(pte_of(space, 0x400000) == (0x20300000u | 0x1u | (1u << 7)));   // read-only: bit 1 clear
    CHECK(space.translate(0x101234).has_value() && space.translate(0x101234).value() == 0x20001234u);
    // The top half of the 48-bit space, given canonically.
    const uint64_t high = 0xFFFF800000200000ull;
    CHECK(space.map(high, 0x20400000, 0x1000, CacheLevel::Cached) == MemStatus::Ok);
    CHECK(space.translate(high).has_value() && space.translate(high).value() == 0x20400000u);
    CHECK(space.map(0x0000800000001000ull, 0x20400000, 0x1000, CacheLevel::Cached) == MemStatus::BadArgument);   // not canonical
    // Bad ranges.
    CHECK(space.map(0x500000, 0x20500000, 0, CacheLevel::Cached) == MemStatus::BadArgument);
    CHECK(space.map(0x500800, 0x20500000, 0x1000, CacheLevel::Cached) == MemStatus::BadArgument);
    CHECK(space.map(0x500000, 0x20500800, 0x1000, CacheLevel::Cached) == MemStatus::BadArgument);
    CHECK(space.map(0x500000, 1ull << 39, 0x1000, CacheLevel::Cached) == MemStatus::BadArgument);   // beyond the 39-bit page address
    CHECK(space.map(0xFFFFFFFFFFFFF000ull, 0x20500000, 0x2000, CacheLevel::Cached) == MemStatus::BadArgument);   // past the top of the space
    CHECK(space.map(0x00007FFFFFFFF000ull, 0x20500000, 0x2000, CacheLevel::Cached) == MemStatus::Ok);   // across bit 47: one space
    CHECK(space.translate(0xFFFF800000000000ull + 0x10).value() == 0x20501010u);
    CHECK(space.map(0x100000, 0x20600000, 0x1000, CacheLevel::Cached) != MemStatus::Ok);   // already mapped
    CHECK(pte_of(space, 0x100000) == (0x20000000u | 0x3u | (1u << 7)));                   // unchanged
    // Unmapped addresses lead to scratch, never to a not-present entry.
    CHECK(!space.translate(0x700000).has_value());
    CHECK(space.unmap(0x100000, 0x2000) == MemStatus::Ok);
    CHECK(!space.translate(0x100000).has_value());
    CHECK(space.tables().scratch_page() != 0);
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_ppgtt_cherryview() {
  drivertest::DmaArena arena;
  const Gen8DeviceInfo& info = *gen8_find_device(0x22b0);
  const IntelMemDevice dev = gen8_mem_device(info, 0, false);
  {
    IntelGen8AddressSpace space(info, dev, arena);
    CHECK(space.initialize() == MemStatus::Ok);
    CHECK(space.tables().levels() == 3 && space.legacy_32bit() && space.space_bytes() == 1ull << 32);
    uint64_t pdp[4] = {};
    CHECK(space.context_pdps(pdp));
    for (uint32_t i = 0; i < 4; ++i) {
      CHECK(pdp[i] != 0 && (pdp[i] & 0xFFF) == 0);
      for (uint32_t j = 0; j < i; ++j) CHECK(pdp[i] != pdp[j]);
    }
    // Each directory covers 1 GiB (address bits 31:30).
    CHECK(space.map(0xC0000000ull, 0x30000000, 0x1000, CacheLevel::Cached) == MemStatus::Ok);
    uint64_t after[4] = {};
    CHECK(space.context_pdps(after));
    for (uint32_t i = 0; i < 4; ++i) CHECK(after[i] == pdp[i]);   // never reallocated
    CHECK(pte_of(space, 0xC0000000ull) == (0x30000000u | 0x3u | (1u << 7)));   // snooped: PAT 4
    CHECK(space.map(0x100000000ull, 0x30000000, 0x1000, CacheLevel::Cached) == MemStatus::BadArgument);   // beyond 4 GiB
    CHECK(space.map(0xFFFFF000ull, 0x30001000, 0x2000, CacheLevel::Cached) == MemStatus::BadArgument);
  }
  CHECK(arena.live_device_allocations() == 0);
  // Out of memory at every allocation index of initialize(): nothing left behind, and in the end it succeeds.
  for (uint32_t n = 0;; ++n) {
    arena.fail_after(n, true);
    IntelGen8AddressSpace space(info, dev, arena);
    const MemStatus st = space.initialize();
    arena.clear_failures();
    if (st == MemStatus::Ok) {
      CHECK(n >= 7);   // scratch page, two scratch tables, the root, four directories at least
      break;
    }
    CHECK(st == MemStatus::OutOfMemory);
    CHECK(!space.ready());
    CHECK(arena.live_device_allocations() == 0);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_canonical() {
  CHECK(gen8_canonical(0x00007FFFFFFFF000ull) == 0x00007FFFFFFFF000ull);
  CHECK(gen8_canonical(0x0000800000000000ull) == 0xFFFF800000000000ull);
  CHECK(gen8_canonical(0x1234000000000000ull | 0x1000) == 0x1000);
  uint64_t out = 0;
  CHECK(gen8_decanonical(0xFFFF800000001000ull, &out) && out == 0x0000800000001000ull);
  CHECK(!gen8_decanonical(0x0000800000001000ull, &out));
}

void test_surface() {
  Gen8Alignment a{};
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::Depth16, 0, 0, &a) && a.horizontal == 8 && a.vertical == 4);
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::Depth, 0, 0, &a) && a.horizontal == 4 && a.vertical == 4);
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::Stencil, 0, 0, &a) && a.horizontal == 8 && a.vertical == 8);
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::ColorWithAux, 0, 0, &a) && a.horizontal == 16 && a.vertical == 4);
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::Color, 0, 0, &a) && a.horizontal == 4 && a.vertical == 4);
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::Compressed, 4, 4, &a) && a.horizontal == 4 && a.vertical == 4);
  CHECK(gen8_surface_alignment(Gen8SurfaceKind::Compressed, 8, 4, &a) && a.horizontal == 8 && a.vertical == 4);
  CHECK(!gen8_surface_alignment(Gen8SurfaceKind::Compressed, 5, 4, &a));
  uint32_t bits = 0;
  CHECK(gen8_alignment_fields(4, 4, &bits) && bits == ((1u << 14) | (1u << 16)));
  CHECK(gen8_alignment_fields(16, 8, &bits) && bits == ((3u << 14) | (2u << 16)));
  CHECK(!gen8_alignment_fields(2, 4, &bits) && !gen8_alignment_fields(4, 32, &bits));
  CHECK(gen8_ccs_alignment(16, 8, &a) && a.horizontal == 16 && a.vertical == 16);
  CHECK(!gen8_ccs_alignment(3, 8, &a) && !gen8_ccs_alignment(0, 8, &a));
  CHECK(gen8_tile_shape(Gen8Tiling::X).width_bytes == 512 && gen8_tile_shape(Gen8Tiling::X).rows == 8);
  CHECK(gen8_tile_shape(Gen8Tiling::Y).width_bytes == 128 && gen8_tile_shape(Gen8Tiling::Y).rows == 32);
  CHECK(gen8_tile_shape(Gen8Tiling::W).width_bytes * gen8_tile_shape(Gen8Tiling::W).rows == 4096);
  // X/Y offsets: X in units of 4 pixels in bits 31:25, Y in units of 4 rows in 23:21.
  Gen8OffsetView v;
  v.tiling = Gen8Tiling::Y;
  CHECK(gen8_surface_offset(v, 8, 12, &bits) && bits == ((2u << 25) | (3u << 21)));
  CHECK(gen8_surface_offset(v, 0, 0, &bits) && bits == 0);
  CHECK(!gen8_surface_offset(v, 6, 0, &bits));    // not a multiple of 4
  CHECK(!gen8_surface_offset(v, 0, 32, &bits));   // Y beyond the 3-bit field
  CHECK(!gen8_surface_offset(v, 512, 0, &bits));  // X beyond the 7-bit field
  v.bits_per_element = 8;
  CHECK(!gen8_surface_offset(v, 8, 0, &bits) && gen8_surface_offset(v, 16, 0, &bits));
  v.bits_per_element = 16;
  CHECK(!gen8_surface_offset(v, 4, 0, &bits) && gen8_surface_offset(v, 8, 0, &bits));
  v.bits_per_element = 24;
  CHECK(!gen8_surface_offset(v, 8, 0, &bits));
  Gen8OffsetView bad = Gen8OffsetView{};
  bad.tiling = Gen8Tiling::Y;
  CHECK(gen8_surface_offset(bad, 4, 0, &bits));
  bad.tiling = Gen8Tiling::Linear; CHECK(!gen8_surface_offset(bad, 4, 0, &bits)); bad.tiling = Gen8Tiling::Y;
  bad.levels = 2; CHECK(!gen8_surface_offset(bad, 4, 0, &bits)); bad.levels = 1;
  bad.array_slices = 2; CHECK(!gen8_surface_offset(bad, 4, 0, &bits)); bad.array_slices = 1;
  bad.samples = 4; CHECK(!gen8_surface_offset(bad, 4, 0, &bits)); bad.samples = 1;
  bad.has_aux = true; CHECK(!gen8_surface_offset(bad, 4, 0, &bits)); bad.has_aux = false;
  bad.is_2d = false; CHECK(!gen8_surface_offset(bad, 4, 0, &bits));
  // MOCS (9.7).
  CHECK(gen8_mocs(Gen8Platform::Broadwell, Gen8MocsUse::Default) == 0x78 && gen8_mocs(Gen8Platform::Cherryview, Gen8MocsUse::Default) == 0x78);
  CHECK(gen8_mocs(Gen8Platform::Broadwell, Gen8MocsUse::Shared) == 0x18 && gen8_mocs(Gen8Platform::Cherryview, Gen8MocsUse::Shared) == 0x18);
  CHECK(gen8_mocs(Gen8Platform::Broadwell, Gen8MocsUse::Uncached) == 0x20 && gen8_mocs(Gen8Platform::Cherryview, Gen8MocsUse::Uncached) == 0x00);
  const Gen8MocsFields f = gen8_mocs_fields(0x78);
  CHECK(f.memory_type == 3 && f.target_cache == 3 && f.age == 0);
  CHECK(gen8_mocs_fields(0x18).memory_type == 0 && gen8_mocs_fields(0x18).target_cache == 3);
  CHECK(gen8_mocs_fields(0x20).memory_type == 1);
  CHECK(gen8_mocs_encode(3, 3, 0) == 0x78 && gen8_mocs_encode(1, 0, 0) == 0x20);
}

}  // namespace

int main() {
  test_broadwell_stolen();
  test_cherryview_stolen();
  test_pat();
  test_tlb();
  test_ppgtt_broadwell();
  test_ppgtt_cherryview();
  test_canonical();
  test_surface();
  if (g_failed) {
    printf("IntelGen8MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8MemoryTest: all passed\n");
  return 0;
}

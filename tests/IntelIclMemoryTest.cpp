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

// Gen11 bus resources and memory (docs/Hardware/Intel/Gen11IceLake.md 4, 9.1 to 9.3): the GMCH/BDSM/STOLEN_RESERVED probe with its
// Gen11 checks and failures, the 39-bit DMA rule, the GGTT configured and initialised over a GTT window model (plain 64-bit stores, the
// firmware framebuffer kept), the per-process tables with the 48/36-bit limits, the PAT bits of each cache level and the refusals, the
// allocation failures of the tables, the per-engine TLB invalidation registers with their timeout, and the GTT workarounds.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclMemory.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using drivertest::DmaArena;
using drivertest::RegisterModel;
using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t MiB = 1024 * 1024;

IclDevice make(uint16_t id) {
  IclDevice d;
  (void)identify(0x8086, id, id >= 0x8A00 ? 7 : 1, &d);
  return d;
}

// The configuration space of the function: GMCH control (16 bits), BDSM low/high.
struct Config {
  Config(uint16_t control, uint64_t bdsm) : space("config", 256) {
    space.define(0x50).width(2).reset_value(control);
    space.define(0xC0).reset_value(static_cast<uint32_t>(bdsm));
    space.define(0xC4).reset_value(static_cast<uint32_t>(bdsm >> 32));
  }
  RegisterModel space;
};

IclTopology topology_of(IclPlatform platform, uint32_t vv) {
  IclFuses f;
  f.vebox_vdbox_disable = vv;
  f.subslice_disable = platform == IclPlatform::IceLake ? 0 : 0xF0;
  IclTopology t;
  (void)decode_topology(platform, f, &t);
  return t;
}

}  // namespace

static void test_probe() {
  const IclDevice d = make(0x8A52);
  drivertest::FakeIntelIclGt gt(d.mem);
  // GMS 2 = 64 MiB, GGMS 3 = 8 MiB of entries; BDSM with flag bits in the low 20 bits; the top 4 MiB reserved.
  const uint64_t base = 0x7B800000;
  Config c(static_cast<uint16_t>((2u << 8) | (3u << 6)), base | 0x1);
  const uint64_t reserved = (base + 60 * MiB) | (2u << 7) | 1;
  gt.regs().poke(0x1082C0, static_cast<uint32_t>(reserved));
  gt.regs().poke(0x1082C4, static_cast<uint32_t>(reserved >> 32));
  IclBusResources bus;
  bus.bar0_bytes = kBar0Bytes;
  bus.bar2_bytes = 256 * MiB;
  bus.config = &c.space;
  IclMemoryLayout l;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Ok);
  CHECK(l.stolen.stolen_base == base && l.stolen.stolen_bytes == 64 * MiB);
  CHECK(l.stolen.gtt_bytes == 8 * MiB && l.stolen.ggtt_entries == 1024 * 1024 && l.stolen.ggtt_bytes == 4096 * MiB);
  CHECK(l.stolen.reserved_base == base + 60 * MiB && l.stolen.reserved_bytes == 4 * MiB);
  CHECK(l.aperture_bytes == 256 * MiB);
  CHECK(l.stolen_first_usable == base + 4096 && l.stolen_usable_bytes == 60 * MiB - 4096);
  // An aperture larger than the GGTT is clipped to it.
  Config small(static_cast<uint16_t>((2u << 8) | (1u << 6)), base);   // GGMS 1: (1 << 1) MiB of entries, 1 GiB of addresses
  bus.config = &small.space;
  bus.bar2_bytes = 2048 * MiB;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Ok);
  CHECK(l.stolen.gtt_bytes == 2 * MiB && l.stolen.ggtt_bytes == 1024 * MiB && l.aperture_bytes == 1024 * MiB);

  // Failures.
  bus.config = &c.space;
  bus.bar0_bytes = 8 * MiB;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::BadArgument);
  bus.bar0_bytes = kBar0Bytes;
  bus.config = nullptr;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::BadArgument);
  Config none(static_cast<uint16_t>(2u << 8), base);   // GGMS 0: no GGTT
  bus.config = &none.space;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Invalid);
  Config dead_bdsm(static_cast<uint16_t>((2u << 8) | (3u << 6)), ~uint64_t{0});
  bus.config = &dead_bdsm.space;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Dead);
  Config dead(0xFFFF, 0);
  dead.space.set_dead(true);
  bus.config = &dead.space;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Dead);
  // A reserved range outside stolen memory: intel_mem makes stolen memory unusable rather than hand out firmware memory.
  gt.regs().poke(0x1082C0, static_cast<uint32_t>((base + 70 * MiB) | (2u << 7) | 1));
  bus.config = &c.space;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Ok);
  CHECK(!l.stolen.stolen_usable && l.stolen_first_usable == 0 && l.stolen_usable_bytes == 0);
}

static void test_dma_rule() {
  CHECK(dma_range_ok(0, 4096));
  CHECK(dma_range_ok(kDmaLimit - 4096, 4096));
  CHECK(!dma_range_ok(kDmaLimit - 4096, 8192));
  CHECK(!dma_range_ok(kDmaLimit, 1));
  CHECK(!dma_range_ok(0x1000, 0));
  CHECK(!dma_range_ok(~uint64_t{0} - 10, 100));   // wraps
}

static void test_ggtt() {
  const IclDevice d = make(0x8A52);
  drivertest::FakeIntelIclGt gt(d.mem);
  const uint64_t base = 0x7B800000;
  Config c(static_cast<uint16_t>((2u << 8) | (1u << 6)), base);   // 2 MiB of entries: 256 Ki entries, 1 GiB
  IclBusResources bus;
  bus.bar0_bytes = kBar0Bytes;
  bus.bar2_bytes = 256 * MiB;
  bus.config = &c.space;
  IclMemoryLayout l;
  CHECK(probe_memory(d, gt.rig.uncore, bus, &l) == MemStatus::Ok);
  const uint64_t fb = 0x10000, fb_bytes = 8 * 4096;
  intel_mem::GgttConfig cfg = ggtt_config(l, 0x5000, fb, fb_bytes, false);
  CHECK(cfg.entries == 256 * 1024 && cfg.mappable_bytes == 256 * MiB && !cfg.wc_mapping && cfg.use_scratch);
  CHECK(cfg.preserve_start == fb && cfg.preserve_bytes == fb_bytes && !cfg.guc && cfg.wopcm_bytes == 0);
  const intel_mem::GgttConfig with_guc = ggtt_config(l, 0x5000, 0, 0, true);
  CHECK(with_guc.guc && with_guc.wopcm_bytes == 2 * MiB && with_guc.preserve_bytes == 0);

  drivertest::FakeIntelMemGtt window(cfg.entries, 8);
  for (uint64_t i = 0; i < fb_bytes / 4096; ++i) window.poke(fb / 4096 + i, 0xABC000 + (i << 12) + 1);
  DmaArena arena;
  intel_mem::IntelMemTlb tlb(gt.rig.uncore);
  intel_mem::IntelMemGgtt ggtt(window, gt.rig.uncore, tlb, arena);
  CHECK(ggtt.initialize(cfg) == MemStatus::Ok);
  bool scratch = true, kept = true;
  for (uint64_t i = 0; i < cfg.entries; ++i) {
    const bool in_fb = i >= fb / 4096 && i < (fb + fb_bytes) / 4096;
    if (in_fb) kept &= window.entry(i) == 0xABC000 + ((i - fb / 4096) << 12) + 1;
    else scratch &= window.entry(i) == 0x5001;
  }
  CHECK(scratch && kept);
  CHECK(window.violations().empty());   // every store was one aligned 64-bit write
  // The framebuffer's range is reserved: nothing else is placed there.
  CHECK(ggtt.reserve(fb, 4096) == MemStatus::NoSpace);
}

static void test_ppgtt() {
  DmaArena arena;
  {
    IntelIclPpgtt icl(make(0x8A52), arena);
    CHECK(icl.initialize() == MemStatus::Ok && icl.tables().levels() == 4 && icl.pml4() != 0);
    CHECK(icl.limit() == (uint64_t{1} << 48));
    CHECK(icl.map(uint64_t{1} << 47, 0x200000, 4096, CacheLevel::Cached) == MemStatus::Ok);
    CHECK(icl.map((uint64_t{1} << 48) - 4096, 0x201000, 4096, CacheLevel::Cached) == MemStatus::Ok);
    CHECK(icl.map(uint64_t{1} << 48, 0x202000, 4096, CacheLevel::Cached) == MemStatus::BadArgument);
    CHECK(icl.map((uint64_t{1} << 48) - 4096, 0x202000, 8192, CacheLevel::Cached) == MemStatus::BadArgument);
    // 9.1 PAT bits: cached index 4 (bit 7), uncached 3 (bits 3, 4), display 2 (bit 4).
    CHECK(icl.map(0x100000, 0x300000, 4096, CacheLevel::Cached) == MemStatus::Ok);
    CHECK(icl.map(0x101000, 0x301000, 4096, CacheLevel::Uncached) == MemStatus::Ok);
    CHECK(icl.map(0x102000, 0x302000, 4096, CacheLevel::DisplayWriteThrough) == MemStatus::Ok);
    uint64_t e = 0;
    uint32_t level = 0;
    const uint64_t pat_bits = (1u << 7) | (1u << 4) | (1u << 3);
    CHECK(icl.tables().entry_for(0x100000, &e, &level) && (e & pat_bits) == (1u << 7) && (e & 3) == 3 && (e & ~uint64_t{0xFFF}) == 0x300000);
    CHECK(icl.tables().entry_for(0x101000, &e, &level) && (e & pat_bits) == ((1u << 4) | (1u << 3)));
    CHECK(icl.tables().entry_for(0x102000, &e, &level) && (e & pat_bits) == (1u << 4));
    // Read-only mappings and physical pages past 2^39 are refused.
    CHECK(icl.map(0x200000, 0x400000, 4096, CacheLevel::Cached, intel_mem::PageSize::Size4K, true) == MemStatus::BadArgument);
    CHECK(icl.map(0x200000, kDmaLimit, 4096, CacheLevel::Cached) == MemStatus::BadArgument);
    CHECK(icl.map(0x200000, kDmaLimit - 4096, 8192, CacheLevel::Cached) == MemStatus::BadArgument);
    // A 2 MiB leaf.
    CHECK(icl.map(0x40000000, 0x40000000, 2 * MiB, CacheLevel::Cached, intel_mem::PageSize::Size2M) == MemStatus::Ok);
    CHECK(icl.unmap(0x100000, 4096) == MemStatus::Ok && !icl.tables().translate(0x100000).has_value());
    CHECK(icl.unmap(uint64_t{1} << 48, 4096) == MemStatus::BadArgument);
  }
  {
    IntelIclPpgtt ehl(make(0x4571), arena);
    CHECK(ehl.initialize() == MemStatus::Ok && ehl.tables().levels() == 4);
    CHECK(ehl.limit() == 64 * 1024 * MiB);
    CHECK(ehl.map(64 * 1024 * MiB - 4096, 0x200000, 4096, CacheLevel::Cached) == MemStatus::Ok);
    CHECK(ehl.map(64 * 1024 * MiB, 0x200000, 4096, CacheLevel::Cached) == MemStatus::BadArgument);
    CHECK(ehl.map(uint64_t{1} << 47, 0x200000, 4096, CacheLevel::Cached) == MemStatus::BadArgument);
  }
  CHECK(arena.live_device_allocations() == 0);
  // Memory running out at every allocation of initialize() and of a first map.
  const uint64_t heap0 = arena.live_heap_allocations();
  bool reached = false;
  for (uint32_t n = 0; n < 64 && !reached; ++n) {
    IntelIclPpgtt p(make(0x8A52), arena);
    arena.fail_after(n);
    MemStatus s = p.initialize();
    if (s == MemStatus::Ok) s = p.map(0x10000000, 0x300000, 4096, CacheLevel::Cached);
    arena.fail_after(~0u);
    if (s == MemStatus::Ok) reached = true;
    else CHECK(s == MemStatus::OutOfMemory);
  }
  CHECK(reached);
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == heap0);
}

static void test_tlb() {
  // Ice Lake with every engine: one write of bit 0 to each of the five registers of 9.3, then the bits clear.
  {
    const IclDevice d = make(0x8A52);
    drivertest::FakeIntelIclGt gt(d.mem);
    const IclTopology t = topology_of(IclPlatform::IceLake, 0);
    for (uint32_t r : {0x4260u, 0x4264u, 0x4268u, 0x426Cu, 0x4270u}) gt.regs().define(r).self_clearing(1u, 2);
    uint32_t offset = 0;
    CHECK(tlb_register(t, IclEngine::Vcs0, &offset) && offset == 0x4264);
    CHECK(tlb_register(t, IclEngine::Vcs2, &offset) && offset == 0x4268);
    CHECK(tlb_register(t, IclEngine::Rcs0, &offset) && offset == 0x4260);
    CHECK(tlb_register(t, IclEngine::Bcs0, &offset) && offset == 0x426C);
    CHECK(tlb_register(t, IclEngine::Vecs0, &offset) && offset == 0x4270);
    intel_mem::IntelMemTlb tlb(gt.rig.uncore);
    CHECK(invalidate_tlbs(tlb, t) == MemStatus::Ok);
    for (uint32_t r : {0x4260u, 0x4264u, 0x4268u, 0x426Cu, 0x4270u}) {
      CHECK(gt.regs().writes_to(r).size() == 1 && gt.regs().writes_to(r)[0] == 1);
    }
    CHECK(gt.regs().violations().empty());
  }
  // VCS0 fused off: VCS2 is the only box and takes the first video register.
  {
    const IclDevice d = make(0x8A52);
    drivertest::FakeIntelIclGt gt(d.mem);
    const IclTopology t = topology_of(IclPlatform::IceLake, 0x1);
    for (uint32_t r : {0x4260u, 0x4264u, 0x4268u, 0x426Cu, 0x4270u}) gt.regs().define(r).self_clearing(1u, 1);
    uint32_t offset = 0;
    CHECK(!tlb_register(t, IclEngine::Vcs0, &offset));
    CHECK(tlb_register(t, IclEngine::Vcs2, &offset) && offset == 0x4264);
    intel_mem::IntelMemTlb tlb(gt.rig.uncore);
    CHECK(invalidate_tlbs(tlb, t) == MemStatus::Ok);
    CHECK(gt.regs().writes_to(0x4264).size() == 1 && gt.regs().writes_to(0x4268).empty());
  }
  // Elkhart Lake: VCS0 and VECS0 only.
  {
    const IclDevice d = make(0x4571);
    drivertest::FakeIntelIclGt gt(d.mem);
    const IclTopology t = topology_of(IclPlatform::ElkhartLake, 0);
    for (uint32_t r : {0x4260u, 0x4264u, 0x426Cu, 0x4270u}) gt.regs().define(r).self_clearing(1u, 1);
    intel_mem::IntelMemTlb tlb(gt.rig.uncore);
    CHECK(invalidate_tlbs(tlb, t) == MemStatus::Ok);
    CHECK(gt.regs().writes_to(0x4268).empty() && gt.regs().writes_to(0x4264).size() == 1);
  }
  // A bit that never clears: Timeout after the documented wait.
  {
    const IclDevice d = make(0x8A52);
    drivertest::FakeIntelIclGt gt(d.mem);
    const IclTopology t = topology_of(IclPlatform::IceLake, 0);
    for (uint32_t r : {0x4260u, 0x4264u, 0x4268u, 0x426Cu}) gt.regs().define(r).self_clearing(1u, 1);
    intel_mem::IntelMemTlb tlb(gt.rig.uncore);
    CHECK(invalidate_tlbs(tlb, t) == MemStatus::Timeout);
    CHECK(gt.rig.time.total_delay_us() >= 4'000);
    CHECK(gt.rig.fw.users(intel_mem::Domain::Gt) == 0);   // every well given back
  }
}

static void test_gtt_workarounds() {
  for (uint16_t id : {uint16_t{0x8A52}, uint16_t{0x4571}, uint16_t{0x4E61}}) {
    const IclDevice d = make(id);
    drivertest::FakeIntelIclGt gt(d.mem);
    CHECK(apply_gtt_workarounds(gt.rig.uncore) == MemStatus::Ok);
    CHECK(gt.regs().wrote_in_order({{kL3LraGpgpu, kL3LraGpgpuValue}, {kGttCacheEnable, 0}}));
    CHECK(gt.regs().writes_to(kL3LraGpgpu).size() == 1 && gt.regs().writes_to(kGttCacheEnable).size() == 1);
    CHECK(gt.regs().writes_to(0x4080).empty());   // no 64 KiB GAMW bit on Gen11
  }
  const IclDevice d = make(0x8A52);
  drivertest::FakeIntelIclGt gt(d.mem);
  gt.wedge(intel_mem::Domain::Gt);
  CHECK(apply_gtt_workarounds(gt.rig.uncore) == MemStatus::NoWake);
  CHECK(gt.regs().writes_to(kGttCacheEnable).empty());
}

int main() {
  test_gtt_workarounds();
  test_probe();
  test_dma_rule();
  test_ggtt();
  test_ppgtt();
  test_tlb();
  if (g_failed) {
    printf("IntelIclMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclMemoryTest: all passed\n");
  return 0;
}

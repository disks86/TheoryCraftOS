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

// Bus resources and memory management of docs/Hardware/Intel/Gen12XeLP.md sections 4.1, 9.1 to 9.3 and 9.6, against the GT model, a
// configuration-space model, the GTT window model and DmaArena memory. Expected values are worked out from the document in the test.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"

using namespace hardware::intel_xelp;
using drivertest::DmaArena;
using drivertest::FakeIntelMemGtt;
using drivertest::FakeIntelXeLpGt;
using drivertest::RegisterModel;
using hardware::intel_mem::CacheLevel;
using hardware::intel_mem::IntelMemGgtt;
using hardware::intel_mem::IntelMemPat;
using hardware::intel_mem::IntelMemTlb;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static constexpr uint64_t GiB = 1024ull * kMiB;

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  if (!identify(0x8086, device, 0, &id)) fprintf(stderr, "unknown device %x\n", device);
  return id;
}

static void test_bar_and_gmch() {
  const XeLpBarLayout tgl = bar_layout(features_of(id_of(0x9a49)));
  CHECK(tgl.register_bytes == 2 * kMiB && tgl.ggtt_offset == 8 * kMiB && tgl.ggtt_window_bytes == 8 * kMiB && tgl.ggtt_write_combined);
  CHECK(!tgl.bar2_local_memory && tgl.bar0_bytes == 16 * kMiB);
  const XeLpBarLayout dg1 = bar_layout(features_of(id_of(0x4905)));
  CHECK(dg1.register_bytes == 4 * kMiB && dg1.bar2_local_memory);

  XeLpGmch g;
  // GGMS 1: 2 MiB of entries, 1 GiB of address space; 2: 4 MiB, 2 GiB; 3: 8 MiB, 4 GiB. GMS in bits 15:8.
  CHECK(decode_gmch((0x05u << 8) | (1u << 6), &g) == MemStatus::Ok && g.ggms == 1 && g.gms == 5 && g.gtt_bytes == 2 * kMiB);
  CHECK(g.ggtt_entries == 256 * 1024 && g.ggtt_address_space == 1 * GiB);
  CHECK(decode_gmch(2u << 6, &g) == MemStatus::Ok && g.ggtt_address_space == 2 * GiB);
  CHECK(decode_gmch(3u << 6, &g) == MemStatus::Ok && g.gtt_bytes == 8 * kMiB && g.ggtt_address_space == 4 * GiB);
  CHECK(decode_gmch(0x0100, &g) == MemStatus::Invalid);   // GGMS 0: no GGTT
  CHECK(decode_gmch(0xFFFF, &g) == MemStatus::Dead);
  CHECK(decode_gmch(0x00C0, nullptr) == MemStatus::BadArgument);
}

static void test_dg1_local_memory() {
  XeLpLocalMemory m;
  // A 4 GiB card: GSM 8 MiB below the end, DSM 64 MiB below it; bits 19:0 of both registers are not part of the base.
  const uint64_t bar = 4 * GiB, gsm = bar - 8 * kMiB, dsm = bar - 64 * kMiB;
  CHECK(decode_dg1_local_memory(gsm | 0xABCDE, dsm | 0x5, bar, &m) == MemStatus::Ok);
  CHECK(m.gsm_base == gsm && m.dsm_base == dsm && m.lmem_start == 1 * kMiB && m.lmem_end == gsm);
  CHECK(m.stolen_start == dsm && m.stolen_bytes == 64 * kMiB);
  CHECK(m.allocatable_end() == dsm && m.allocatable_bytes() == dsm - 1 * kMiB);
  // Stolen to the BAR end, rounded down to 1 MiB (the BAR end itself must be a whole MiB).
  CHECK(decode_dg1_local_memory(gsm, dsm, bar + 4096, &m) == MemStatus::Invalid);
  // Refusals.
  CHECK(decode_dg1_local_memory(~0ull, dsm, bar, &m) == MemStatus::Dead);
  CHECK(decode_dg1_local_memory(gsm, ~0ull, bar, &m) == MemStatus::Dead);
  CHECK(decode_dg1_local_memory(1 * kMiB, dsm, bar, &m) == MemStatus::Invalid);       // GSM inside the reserved first MiB
  CHECK(decode_dg1_local_memory(bar + kMiB, dsm, bar, &m) == MemStatus::Invalid);     // GSM past the BAR
  CHECK(decode_dg1_local_memory(gsm, bar, bar, &m) == MemStatus::Invalid);            // DSM at the BAR end: no stolen memory
  CHECK(decode_dg1_local_memory(gsm, 0, bar, &m) == MemStatus::Invalid);              // DSM inside the reserved MiB
  CHECK(decode_dg1_local_memory(gsm, dsm, 1 * kMiB, &m) == MemStatus::Invalid);       // a BAR of only the reserved MiB
  CHECK(decode_dg1_local_memory(gsm, dsm, bar, nullptr) == MemStatus::BadArgument);
  // Every single-bit flip of the two registers either decodes to a consistent layout or is refused.
  for (uint32_t bit = 0; bit < 128; ++bit) {
    uint64_t g = gsm, d = dsm;
    if (bit < 64) g ^= uint64_t{1} << bit;
    else d ^= uint64_t{1} << (bit - 64);
    XeLpLocalMemory f;
    const MemStatus st = decode_dg1_local_memory(g, d, bar, &f);
    if (st == MemStatus::Ok) {
      CHECK(f.lmem_end <= bar && f.stolen_start + f.stolen_bytes <= bar && f.allocatable_end() > f.lmem_start);
      CHECK((f.gsm_base & 0xFFFFF) == 0 && (f.dsm_base & 0xFFFFF) == 0);
    } else {
      CHECK(st == MemStatus::Invalid || st == MemStatus::Dead);
    }
  }
  // Through the uncore: low dword first, then the high dword, GSM then DSM.
  FakeIntelXeLpGt gt(Platform::Dg1);
  gt.regs.poke(kGsmBase, static_cast<uint32_t>(gsm));
  gt.regs.poke(kGsmBase + 4, static_cast<uint32_t>(gsm >> 32));
  gt.regs.poke(kDsmBase, static_cast<uint32_t>(dsm));
  gt.regs.poke(kDsmBase + 4, static_cast<uint32_t>(dsm >> 32));
  CHECK(read_dg1_local_memory(gt.rig.uncore, bar, &m) == MemStatus::Ok && m.gsm_base == gsm && m.dsm_base == dsm);
  gt.regs.set_dead(true);
  CHECK(read_dg1_local_memory(gt.rig.uncore, bar, &m) == MemStatus::Dead);
}

static void test_probe() {
  // Tiger Lake: GGMS 3 (8 MiB, 4 GiB of GGTT), GMS 2 (64 MiB stolen) at a base read from config 0xc0/0xc4.
  {
    FakeIntelXeLpGt gt(Platform::TigerLake);
    RegisterModel config("config", 256);
    config.define(kGmchControl).width(2).reset_value((2u << 8) | (3u << 6));
    config.define(kBdsmLow).reset_value(0x7b800000u | 0x1);   // bit 0 (lock) is not part of the base
    config.define(kBdsmHigh).reset_value(0);
    XeLpMemory m;
    CHECK(probe_memory(id_of(0x9a49), gt.rig.uncore, &config, 256 * kMiB, &m) == MemStatus::Ok);
    CHECK(m.gmch.ggtt_entries == 1024 * 1024 && m.stolen.ggtt_entries == m.gmch.ggtt_entries);
    CHECK(m.stolen.stolen_base == 0x7b800000u && m.stolen.stolen_bytes == 64 * kMiB && !m.has_local);
    CHECK(m.aperture_bytes == 256 * kMiB && m.bar.register_bytes == 2 * kMiB);
    // The GGTT configuration: the aperture is the mappable part, the window is write-combined, scratch everywhere.
    const hardware::intel_mem::GgttConfig c = ggtt_config(m, 0x10000000, false, false, false);
    CHECK(c.entries == 1024 * 1024 && c.mappable_bytes == 256 * kMiB && c.wc_mapping && c.use_scratch && c.scratch_bus == 0x10000000);
    CHECK(!c.guc && c.wopcm_bytes == 0);
    CHECK(probe_memory(id_of(0x9a49), gt.rig.uncore, nullptr, 256 * kMiB, &m) == MemStatus::BadArgument);
    config.define(kGmchControl).width(2).reset_value(0);   // GGMS 0
    CHECK(probe_memory(id_of(0x9a49), gt.rig.uncore, &config, 256 * kMiB, &m) == MemStatus::Invalid);
  }
  // DG1: local memory from MMIO, stolen = DSM to the BAR end; no aperture.
  {
    FakeIntelXeLpGt gt(Platform::Dg1);
    RegisterModel config("config", 256);
    config.define(kGmchControl).width(2).reset_value(3u << 6);
    const uint64_t bar = 4 * GiB, gsm = bar - 8 * kMiB, dsm = bar - 72 * kMiB;
    gt.regs.poke(kGsmBase, static_cast<uint32_t>(gsm));
    gt.regs.poke(kGsmBase + 4, static_cast<uint32_t>(gsm >> 32));
    gt.regs.poke(kDsmBase, static_cast<uint32_t>(dsm));
    gt.regs.poke(kDsmBase + 4, static_cast<uint32_t>(dsm >> 32));
    XeLpMemory m;
    CHECK(probe_memory(id_of(0x4905), gt.rig.uncore, &config, bar, &m) == MemStatus::Ok);
    CHECK(m.has_local && m.local.lmem_end == gsm && m.stolen.stolen_in_local_memory && m.stolen.stolen_base == dsm);
    CHECK(m.stolen.stolen_bytes == 72 * kMiB && m.aperture_bytes == 0 && m.bar.register_bytes == 4 * kMiB);
    CHECK(ggtt_config(m, 0x2000, true, true, true).mappable_bytes == 0);
    CHECK(probe_memory(id_of(0x4905), gt.rig.uncore, &config, 0, &m) == MemStatus::BadArgument);
    gt.regs.poke(kGsmBase, 0);   // GSM 0: inconsistent
    gt.regs.poke(kGsmBase + 4, 0);
    CHECK(probe_memory(id_of(0x4905), gt.rig.uncore, &config, bar, &m) == MemStatus::Invalid);
  }
}

static void test_ggtt() {
  // 9.1: present bit 0, local bit 1 (DG1), address bits 45:12, no cache bits; GFX_FLSH_CNTL after the update.
  uint64_t e = 0;
  CHECK(ggtt_entry(id_of(0x9a49), 0x123456000ull, false, &e) == MemStatus::Ok && e == (0x123456000ull | 1));
  CHECK(ggtt_entry(id_of(0x9a49), 0x1000, true, &e) == MemStatus::BadArgument);   // no local memory on Tiger Lake
  CHECK(ggtt_entry(id_of(0x4905), 0x3FFFFFFFF000ull, true, &e) == MemStatus::Ok && e == (0x3FFFFFFFF000ull | 3));
  CHECK(ggtt_entry(id_of(0x4905), 0x400000000000ull, false, &e) == MemStatus::BadArgument);   // bit 46
  CHECK(ggtt_entry(id_of(0x4905), 0x1800, false, &e) == MemStatus::BadArgument);              // not page aligned

  FakeIntelXeLpGt gt(Platform::TigerLake);
  DmaArena arena;
  FakeIntelMemGtt window(4096, 8);
  IntelMemTlb tlb(gt.rig.uncore);
  IntelMemGgtt ggtt(window, gt.rig.uncore, tlb, arena);
  XeLpMemory m;
  m.gmch.ggtt_entries = 4096;
  m.gmch.ggtt_address_space = 4096 * 4096;
  m.aperture_bytes = 2 * kMiB;
  CHECK(ggtt.initialize(ggtt_config(m, 0x7000, false, false, false)) == MemStatus::Ok);
  // Every entry on the scratch page.
  CHECK(window.entry(0) == (0x7000u | 1) && window.entry(4095) == (0x7000u | 1));
  uint64_t address = 0;
  hardware::intel_mem::GgttPlacement place;
  CHECK(ggtt.allocate(4096, place, &address) == MemStatus::Ok);
  const uint32_t flushes = static_cast<uint32_t>(gt.regs.writes_to(0x101008).size());
  CHECK(ggtt.bind_contiguous(address, 0xABC000, 4096, CacheLevel::Uncached) == MemStatus::Ok);
  CHECK(window.entry(address / 4096) == (0xABC000u | 1));   // uncached: no cache bit exists to set
  const std::vector<uint64_t> flush = gt.regs.writes_to(0x101008);
  CHECK(flush.size() == flushes + 1 && flush.back() == 1);
  CHECK(window.violations().empty());
}

static void test_pat() {
  CHECK(pat_index(CacheLevel::Uncached) == 3 && pat_index(CacheLevel::Cached) == 0 && pat_index(CacheLevel::DisplayWriteThrough) == 2);
  CHECK(mesa_pat_index(false) == 0 && mesa_pat_index(true) == 1);
  // The wave 1 unit agrees with 9.2 for every Xe-LP platform, and programs the eight PAT_INDEX registers with the table's values.
  for (const uint16_t device : {0x9a49, 0x4c8a, 0x4905, 0x4680, 0x46a6, 0xa780}) {
    const XeLpIdentity id = id_of(device);
    const hardware::intel_mem::IntelMemDevice d = mem_device(id);
    for (const CacheLevel c : {CacheLevel::Uncached, CacheLevel::Cached, CacheLevel::DisplayWriteThrough})
      CHECK(IntelMemPat::index_for(d, c) == pat_index(c));
    FakeIntelXeLpGt gt(d.platform);
    CHECK(IntelMemPat::program(gt.rig.uncore, nullptr) == MemStatus::Ok);
    for (uint32_t i = 0; i < 8; ++i) {
      const std::vector<uint64_t> w = gt.regs.writes_to(kPatIndex + 4 * i);
      CHECK(!w.empty() && w.back() == kPatValues[i]);
    }
  }
}

static void test_ppgtt() {
  // Tiger Lake: 48 bits; PTE bits of 9.3.
  {
    DmaArena arena;
    XeLpPpgtt pp(id_of(0x9a49), arena);
    CHECK(pp.address_bits() == 48);
    CHECK(pp.initialize() == MemStatus::Ok);
    XeLpMapping cached;
    CHECK(pp.map(0x10000, 0x200000, 4096, cached) == MemStatus::Ok);
    uint64_t e = 0;
    uint32_t level = 0;
    CHECK(pp.entry_for(0x10000, &e, &level) && e == (0x200000u | 0x3));   // present, writable, PAT 0
    XeLpMapping uc;
    uc.cache = CacheLevel::Uncached;
    CHECK(pp.map(0x11000, 0x201000, 4096, uc) == MemStatus::Ok);
    CHECK(pp.entry_for(0x11000, &e, &level) && e == (0x201000u | 0x3 | 0x8 | 0x10));   // PAT 3: bits 3 and 4
    XeLpMapping wt;
    wt.cache = CacheLevel::DisplayWriteThrough;
    CHECK(pp.map(0x12000, 0x202000, 4096, wt) == MemStatus::Ok);
    CHECK(pp.entry_for(0x12000, &e, &level) && e == (0x202000u | 0x3 | 0x10));   // PAT 2: bit 4
    XeLpMapping p5;
    p5.pat_index = 5;
    CHECK(pp.map(0x13000, 0x203000, 4096, p5) == MemStatus::Ok);
    CHECK(pp.entry_for(0x13000, &e, &level) && e == (0x203000u | 0x3 | 0x8 | 0x80));   // PAT 5: bits 3 and 7
    p5.pat_index = 8;
    CHECK(pp.map(0x14000, 0x204000, 4096, p5) == MemStatus::BadArgument);
    XeLpMapping local;
    local.local = true;
    CHECK(pp.map(0x14000, 0x204000, 4096, local) == MemStatus::BadArgument);   // no local memory on integrated parts
    // The top of the 48-bit space is usable, above it is not.
    CHECK(pp.map((1ull << 48) - 4096, 0x205000, 4096, cached) == MemStatus::Ok);
    CHECK(pp.map(1ull << 48, 0x205000, 4096, cached) == MemStatus::BadArgument);
    CHECK(pp.map((1ull << 48) - 4096, 0x205000, 8192, cached) == MemStatus::BadArgument);
    CHECK(pp.map(~0ull - 4095, 0x205000, 8192, cached) == MemStatus::BadArgument);   // wraps
    // 2 MiB: a leaf in the directory with bit 7.
    CHECK(pp.map(0x40000000, 0x40000000, 2 * kMiB, cached, XeLpPageSize::Size2M) == MemStatus::Ok);
    CHECK(pp.entry_for(0x40001000, &e, &level) && (e & 0x80) != 0 && (e & ~0xFFFull) == 0x40000000);
    // 64 KiB: a whole directory of 64 KiB blocks gets bit 6 in its directory entry.
    CHECK(pp.map(0x80000000, 0x80000000, 2 * kMiB, cached, XeLpPageSize::Size64K) == MemStatus::Ok);
    CHECK(pp.tables().ips(0x80000000));
    CHECK(pp.unmap(0x80000000, 2 * kMiB) == MemStatus::Ok && !pp.tables().ips(0x80000000));
    CHECK(!pp.translate(0x80000000).has_value());
    CHECK(pp.unmap(1ull << 48, 4096) == MemStatus::BadArgument);
  }
  // DG1: 47 bits (Wa_16011227922); local memory sets bit 11.
  {
    DmaArena arena;
    XeLpPpgtt pp(id_of(0x4905), arena);
    CHECK(pp.address_bits() == 47 && pp.limit() == (1ull << 47));
    CHECK(pp.initialize() == MemStatus::Ok);
    XeLpMapping local;
    local.local = true;
    CHECK(pp.map((1ull << 47) - 4096, 0x1000000, 4096, local) == MemStatus::Ok);
    uint64_t e = 0;
    uint32_t level = 0;
    CHECK(pp.entry_for((1ull << 47) - 4096, &e, &level) && e == (0x1000000u | 0x3 | 0x800));
    CHECK(pp.map(1ull << 47, 0x1000000, 4096, local) == MemStatus::BadArgument);
  }
  // Memory running out at every allocation of initialize() and of a first map: an error, and nothing left behind.
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    const uint64_t before = arena.live_device_allocations();
    MemStatus st = MemStatus::Ok;
    {
      XeLpPpgtt pp(id_of(0x9a49), arena);
      arena.fail_after(n);
      st = pp.initialize();
      if (st == MemStatus::Ok) st = pp.map(0x7f0000000000ull, 0x1000, 4096, XeLpMapping{});
      arena.clear_failures();
    }
    CHECK(arena.live_device_allocations() == before);
    if (st == MemStatus::Ok) break;
    CHECK(st == MemStatus::OutOfMemory);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

static void test_tlb() {
  FakeIntelXeLpGt gt(Platform::TigerLake);
  for (const uint32_t r : {0xced8u, 0xcedcu, 0xcee0u, 0xcee4u, 0xceecu}) gt.regs.define(r).self_clearing(0xffffffffu, 1);
  IntelMemTlb tlb(gt.rig.uncore);
  XeLpTopology topology;
  topology.video = 0x5;          // VCS0 and VCS2
  topology.video_enhance = 0x1;  // VECS0
  hardware::intel_mem::EngineInstance list[8];
  const uint32_t all = kAwakeRender | kAwakeCopy | awake_video(0) | awake_video(2) | awake_video_enhance(0);
  CHECK(tlb_engines(topology, all, list) == 5);
  CHECK(invalidate_tlbs(tlb, topology, all) == MemStatus::Ok);
  // 9.6: render 1 << n, video and enhancement masked, blitter 1 << n; the OA TLB (Wa_2207587034) after every request.
  CHECK(gt.regs.wrote_in_order({{0xced8, 1}, {0xcee4, 1}, {0xcedc, (1u << 16) | 1u}, {0xcedc, (4u << 16) | 4u}, {0xcee0, (1u << 16) | 1u},
                                {0xceec, 1}}));
  // An engine the topology does not have: refused before anything is written.
  const size_t writes = gt.regs.writes().size();
  CHECK(invalidate_tlbs(tlb, topology, awake_video(1)) == MemStatus::BadArgument);
  CHECK(gt.regs.writes().size() == writes);
  CHECK(invalidate_tlbs(tlb, topology, 0) == MemStatus::Ok && gt.regs.writes().size() == writes);
  // A request that never completes: the 100 us busy poll, then up to 4 ms.
  FakeIntelXeLpGt stuck(Platform::TigerLake);
  stuck.regs.define(0xceec).self_clearing(0xffffffffu, 1);
  stuck.regs.define(0xced8).read_only(0).on_read([](uint64_t) -> uint64_t { return 1; });
  IntelMemTlb t2(stuck.rig.uncore);
  CHECK(invalidate_tlbs(t2, topology, kAwakeRender) == MemStatus::Timeout);
  CHECK(stuck.rig.time.total_delay_us() >= 4000);
}

static void test_timestamp_clock() {
  using hardware::intel_mem::GtClock;
  // Crystal path: CTC_MODE bit 0 clear, RPM_CONFIG0 bits 5:3 the crystal, bits 2:1 the shift (3 - value).
  struct Crystal {
    uint32_t index, shift_field;
    uint64_t hz;
  };
  const Crystal crystals[] = {{0, 3, 24'000'000}, {1, 3, 19'200'000}, {2, 3, 38'400'000}, {3, 3, 25'000'000}, {2, 2, 19'200'000},
                              {0, 0, 3'000'000}};
  for (const Crystal& c : crystals) {
    FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.regs.poke(0xa26c, 0);
    gt.regs.poke(0xd00, (c.index << 3) | (c.shift_field << 1));
    GtClock clock;
    CHECK(timestamp_clock(gt.rig.uncore, &clock) == MemStatus::Ok && clock.hz() == c.hz);
  }
  // Divide logic: 0x44074 bits 9:0 = 18, bits 15:12 = 4: 19 MHz + 1 MHz / 5 = 19.2 MHz.
  {
    FakeIntelXeLpGt gt(Platform::AlderLake);
    gt.regs.poke(0xa26c, 1);
    gt.regs.poke(0x44074, (4u << 12) | 18u);
    gt.regs.poke(0xd00, 0x3fu);   // not read on this path
    GtClock clock;
    CHECK(timestamp_clock(gt.rig.uncore, &clock) == MemStatus::Ok && clock.millihertz == 19'200'000'000ull);
  }
  // An unlisted crystal, all-ones registers.
  {
    FakeIntelXeLpGt gt(Platform::Dg1);
    gt.regs.poke(0xa26c, 0);
    gt.regs.poke(0xd00, 4u << 3);
    GtClock clock;
    CHECK(timestamp_clock(gt.rig.uncore, &clock) == MemStatus::Invalid && !clock.valid());
    gt.regs.poke(0xa26c, 0xFFFFFFFFu);
    CHECK(timestamp_clock(gt.rig.uncore, &clock) == MemStatus::Dead);
    CHECK(timestamp_clock(gt.rig.uncore, nullptr) == MemStatus::BadArgument);
  }
}

int main() {
  test_bar_and_gmch();
  test_dg1_local_memory();
  test_probe();
  test_ggtt();
  test_pat();
  test_ppgtt();
  test_tlb();
  test_timestamp_clock();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpMemoryTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXeLpMemoryTest: all passed\n");
  return 0;
}

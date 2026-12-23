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

// Host test of docs/Hardware/Intel/XeHPG.md 9.3, 9.4, 9.5 and 9.8 (IntelXeHpgGtt.cpp): the GGTT configuration, placement and entry bits,
// the GGTT invalidation without and with the GuC, the PPGTT options and the 64 KiB rule for local memory, the PAT tables programmed and
// read back on DG2 and on both Meteor Lake GTs (with a register that does not hold its value and a dead device), and the TLB invalidation
// by register for awake engines (exact writes, the masked forms, the media GT's GSC, the 4 ms timeout).
#include <stdio.h>
#include <memory>
#define XEHPG_TEST_RIG
#include "DmaArena.hpp"
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::CacheLevel;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::PageSize;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0) {
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgTopology topo(const XeHpgIdentity& id, GtKind gt, uint32_t dss) {
  FuseRegisters f;
  f.vebox_vdbox = gt == GtKind::Media ? 0x00010005 : 0x00030005;
  f.geometry_dss = dss;
  f.compute_dss = dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 1;
  f.fuse4 = 1u << 4;
  XeHpgTopology t;
  if (decode_topology(id, gt, f, true, &t) != XeHpgStatus::Ok) printf("decode failed\n");
  return t;
}

struct FakeGuc final : IXeHpgGucTlb {
  uint32_t primary = 0, media = 0;
  XeHpgStatus answer = XeHpgStatus::Ok;
  XeHpgStatus invalidate_ggtt(GtKind gt) override {
    (gt == GtKind::Primary ? primary : media) += 1;
    return answer;
  }
};

void test_ggtt() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity d = dg2();
  const XeHpgIdentity m = mtl(bar0);
  hardware::intel_mem::GgttConfig c;
  CHECK(ggtt_config(d, 0x10000, &c) == XeHpgStatus::Ok);
  CHECK(c.entries == (1u << 20) && c.mappable_bytes == 0 && c.scratch_local && c.use_scratch && c.guc && c.wopcm_bytes == (4u << 20));
  CHECK(!c.wc_mapping);
  CHECK(ggtt_config(d, 0x11000, &c) == XeHpgStatus::BadArgument);   // local scratch: 64 KiB aligned
  CHECK(ggtt_config(m, 0x11000, &c) == XeHpgStatus::Ok && !c.scratch_local);
  CHECK(ggtt_config(m, 0x11800, &c) == XeHpgStatus::BadArgument);
  CHECK(ggtt_config(m, 1ull << 46, &c) == XeHpgStatus::BadArgument);
  CHECK(ggtt_config(XeHpgIdentity{}, 0, &c) == XeHpgStatus::BadArgument);

  hardware::intel_mem::GgttPlacement p;
  uint64_t rounded = 0;
  CHECK(ggtt_placement(d, 4096, true, &p, &rounded) == XeHpgStatus::Ok && p.alignment == 65536 && rounded == 65536 && p.guc && !p.mappable);
  CHECK(ggtt_placement(d, 4096, false, &p, &rounded) == XeHpgStatus::Ok && p.alignment == 4096 && rounded == 4096);
  CHECK(ggtt_placement(m, 4096, true, &p, &rounded) == XeHpgStatus::BadArgument);
  CHECK(ggtt_placement(d, 0, false, &p, &rounded) == XeHpgStatus::BadArgument);

  uint64_t e = 0;
  CHECK(ggtt_entry(d, 0x12340000, true, CacheLevel::Cached, &e) == XeHpgStatus::Ok);
  CHECK(e == (0x12340000ull | 3u));                             // present, device memory
  CHECK(ggtt_entry(m, 0x5000, false, CacheLevel::Cached, &e) == XeHpgStatus::Ok);
  CHECK((e & 1) == 1 && (e & 2) == 0 && ((e >> 52) & 3) == 3);  // Meteor Lake: PAT index 3 (one-way coherent) for cached
  CHECK(ggtt_entry(m, 0x5000, false, CacheLevel::Uncached, &e) == XeHpgStatus::Ok && ((e >> 52) & 3) == 2);
  CHECK(ggtt_entry(m, 0x5000, true, CacheLevel::Cached, &e) == XeHpgStatus::BadArgument);
  CHECK(ggtt_entry(d, 0x5001, false, CacheLevel::Cached, &e) == XeHpgStatus::BadArgument);
  CHECK(ggtt_entry(d, 1ull << 46, false, CacheLevel::Cached, &e) == XeHpgStatus::BadArgument);

  // Invalidation: GUC_TLB_INV_CR on each GT before the GuC runs, the GuC's request afterwards.
  xehpgtest::GtRig primary(bar0, time, m, false, {0xFF, 0x1, 0x1u << 4, 0, 4});
  xehpgtest::GtRig media(bar0, time, m, true, {}, {0x05, 0x01});
  bar0.regs.clear_log();
  CHECK(invalidate_ggtt(primary.uncore, &media.uncore, nullptr) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(0xcee8).size() == 1 && bar0.regs.writes_to(0xcee8).back() == 1);
  CHECK(bar0.regs.writes_to(0x38cee8).size() == 1 && bar0.regs.writes_to(0x38cee8).back() == 1);
  CHECK(bar0.regs.writes_to(0x101008).empty());                 // GFX_FLSH_CNTL is not used on this family
  FakeGuc guc;
  bar0.regs.clear_log();
  CHECK(invalidate_ggtt(primary.uncore, &media.uncore, &guc) == XeHpgStatus::Ok);
  CHECK(guc.primary == 1 && guc.media == 1 && bar0.regs.writes_to(0xcee8).empty());
  guc.answer = XeHpgStatus::Timeout;
  CHECK(invalidate_ggtt(primary.uncore, nullptr, &guc) == XeHpgStatus::Timeout);
}

void test_ggtt_through_mem() {
  // The configuration drives the memory-and-submission unit's GGTT: every entry on the local scratch page, objects in [4 MiB, 0xfee00000),
  // 64 KiB local placement, the device-memory bit in the bound entries.
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  xehpgtest::GtRig rig(bar0, time, d, false, {0xFFFFFFFF, 0xF, 0, 0, 4});
  hardware::intel_mem::IntelMemTlb tlb(rig.uncore, &rig.mcr);
  drivertest::RegisterModel gtt("gtt", kGgttEntries * 8);
  drivertest::DmaArena arena;
  auto ggtt = std::make_unique<hardware::intel_mem::IntelMemGgtt>(gtt, rig.uncore, tlb, arena);
  hardware::intel_mem::GgttConfig c;
  CHECK(ggtt_config(d, 0x7fff0000, &c) == XeHpgStatus::Ok);
  CHECK(ggtt->initialize(c) == hardware::intel_mem::MemStatus::Ok);
  CHECK(ggtt->scratch_entry() == (0x7fff0000ull | 3u));
  CHECK(gtt.peek(8 * 4096) == ggtt->scratch_entry());
  hardware::intel_mem::GgttPlacement p;
  uint64_t rounded = 0;
  CHECK(ggtt_placement(d, 4096, true, &p, &rounded) == XeHpgStatus::Ok);
  uint64_t address = 0;
  CHECK(ggtt->allocate(rounded, p, &address) == hardware::intel_mem::MemStatus::Ok);
  CHECK(address >= kWopcmBytes && address + rounded <= kGgttGucTop && (address & 0xffff) == 0);
  CHECK(ggtt->bind_contiguous(address, 0x100000, rounded, CacheLevel::Cached, true) == hardware::intel_mem::MemStatus::Ok);
  CHECK(gtt.peek((address >> 12) * 8) == (0x100000ull | 3u));
  CHECK(gtt.peek(((address >> 12) + 15) * 8) == (0x10f000ull | 3u));
  // The family's invalidation after the change (the GuC is not up yet).
  bar0.regs.clear_log();
  CHECK(invalidate_ggtt(rig.uncore, nullptr, nullptr) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(0xcee8).size() == 1);
}

void test_ppgtt() {
  const XeHpgIdentity d = dg2();
  CHECK(ppgtt_options(d).scratch == hardware::intel_mem::ScratchKind::Page && !ppgtt_options(d).legacy_32bit);
  CHECK(!ppgtt_page_size_ok(d, PageSize::Size4K, true));
  CHECK(ppgtt_page_size_ok(d, PageSize::Size64K, true) && ppgtt_page_size_ok(d, PageSize::Size2M, true));
  CHECK(ppgtt_page_size_ok(d, PageSize::Size4K, false));
  drivertest::DmaArena arena;
  hardware::intel_mem::IntelMemPpgtt ppgtt(d.mem(), arena);
  CHECK(ppgtt.initialize(ppgtt_options(d)) == hardware::intel_mem::MemStatus::Ok);
  CHECK(ppgtt.address_bits() == 48 && ppgtt.levels() == 4);
  hardware::intel_mem::PpgttMapping local;
  local.local = true;
  CHECK(ppgtt_map(d, ppgtt, 0x100000, 0x20000, 0x10000, local, PageSize::Size4K) == XeHpgStatus::BadArgument);
  CHECK(ppgtt_map(d, ppgtt, 0x100000, 0x20000, 0x10000, local, PageSize::Size64K) == XeHpgStatus::Ok);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(ppgtt.entry_for(0x100000, &entry, &level));
  CHECK((entry & (1ull << 8)) != 0 && (entry & (1ull << 11)) != 0);   // PS64, device memory
  // The page directory above is a normal table (no compact 64K bit 6).
  CHECK(ppgtt.entry_for(0x100000 + 0x1000, &entry, &level) && (entry & (1ull << 8)) != 0);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(bar0);
  CHECK(!ppgtt_page_size_ok(m, PageSize::Size64K, true));
  hardware::intel_mem::IntelMemPpgtt mp(m.mem(), arena);
  CHECK(mp.initialize(ppgtt_options(m)) == hardware::intel_mem::MemStatus::Ok);
  CHECK(ppgtt_map(m, mp, 0x100000, 0x20000, 0x10000, local, PageSize::Size64K) == XeHpgStatus::BadArgument);
}

void test_pat() {
  const XeHpgIdentity d = dg2();
  const PatTable t = expected_pat(d);
  CHECK(t.count == 4 && t.values[0] == 3 && t.values[1] == 1 && t.values[2] == 2 && t.values[3] == 0);
  CHECK(pat_index(d, PatUse::Normal) == 0 && pat_index(d, PatUse::Scanout) == 1 && pat_index(d, PatUse::Uncached) == 3);
  {
    drivertest::FakeDriverTime time;
    xehpgtest::FakeXeHpgBar0 bar0(time);
    bar0.configure_dg2_g10();
    xehpgtest::GtRig rig(bar0, time, d, false, {0xFFFFFFFF, 0xF, 0, 0, 4});
    CHECK(program_pat(d, rig.uncore, rig.mcr) == XeHpgStatus::Ok);
    for (uint32_t i = 0; i < 4; ++i) CHECK(bar0.regs.peek(0x4800 + 4 * i) == t.values[i]);
    bar0.regs.define(0x4804).read_only();
    bar0.regs.poke(0x4804, 0);
    CHECK(program_pat(d, rig.uncore, rig.mcr) == XeHpgStatus::Invalid);
    bar0.regs.set_dead(true);
    CHECK(program_pat(d, rig.uncore, rig.mcr) != XeHpgStatus::Ok);
    CHECK(program_pat(XeHpgIdentity{}, rig.uncore, rig.mcr) == XeHpgStatus::BadArgument);
  }
  {
    drivertest::FakeDriverTime time;
    xehpgtest::FakeXeHpgBar0 bar0(time);
    const XeHpgIdentity m = mtl(bar0);
    const PatTable mt = expected_pat(m);
    CHECK(mt.count == 5 && mt.values[1] == 4 && mt.values[2] == 0xc && mt.values[4] == 3);
    CHECK(pat_index(m, PatUse::CpuCached) == 3 && pat_index(m, PatUse::Scanout) == 1 && pat_index(m, PatUse::Uncached) == 2);
    xehpgtest::GtRig primary(bar0, time, m, false, {0xFF, 0x1, 0x1u << 4, 0, 4});
    CHECK(program_pat(m, primary.uncore, primary.mcr) == XeHpgStatus::Ok);
    for (uint32_t i = 0; i < 5; ++i) CHECK(bar0.regs.peek(0x4800 + 4 * i) == mt.values[i]);
    xehpgtest::GtRig media(bar0, time, m, true, {}, {0x05, 0x01});
    CHECK(program_pat(m, media.uncore, media.mcr) == XeHpgStatus::Ok);
    for (uint32_t i = 0; i < 5; ++i) CHECK(bar0.regs.peek(xehpgtest::kMedia + 0x4800 + 4 * i) == mt.values[i]);
  }
}

void test_tlb() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topo(d, GtKind::Primary, 0xFFFFFFFF);
  XeHpgEngineList engines;
  CHECK(list_engines(t, nullptr, &engines) == XeHpgStatus::Ok);
  xehpgtest::GtRig rig(bar0, time, d, false, steer_topology(t, true));
  for (uint32_t offset : {0xced8u, 0xcedcu, 0xcee0u, 0xcee4u, 0xcf04u}) bar0.regs.define(offset).self_clearing(0xFFFF, 2);
  hardware::intel_mem::IntelMemTlb tlb(rig.uncore, &rig.mcr);
  uint32_t awake = 0;
  for (uint32_t i = 0; i < engines.count; ++i) {
    const XeHpgEngine& e = engines.engines[i];
    const bool pick = (e.engine_class == EngineClass::Render) || (e.engine_class == EngineClass::Video && e.instance == 2) ||
                      (e.engine_class == EngineClass::Compute && e.instance == 1) || e.engine_class == EngineClass::Copy;
    if (pick) awake |= 1u << i;
  }
  bar0.regs.clear_log();
  CHECK(invalidate_engine_tlbs(engines, awake, tlb) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(0xced8).size() == 1 && bar0.regs.writes_to(0xced8).back() == 1);            // render: plain
  CHECK(bar0.regs.writes_to(0xcedc).back() == ((1u << 18) | (1u << 2)));                                // VCS2: masked
  CHECK(bar0.regs.writes_to(0xcf04).back() == ((1u << 17) | (1u << 1)));                                // CCS1: masked
  CHECK(bar0.regs.writes_to(0xcee4).back() == 1);                                                       // copy: plain
  CHECK(bar0.regs.writes_to(0xcee0).empty());                                                           // no VECS awake
  CHECK(rig.forcewake.users(hardware::intel_mem::Domain::Render) == 0);                                 // every well given back
  CHECK(invalidate_engine_tlbs(engines, 0, tlb) == XeHpgStatus::Ok);
  CHECK(invalidate_engine_tlbs(engines, 1u << engines.count, tlb) == XeHpgStatus::BadArgument);
  // A bit that never clears: 4 ms, then Timeout.
  bar0.regs.define(0xced8).self_clearing(0);
  const uint64_t before = time.total_delay_us();
  CHECK(invalidate_engine_tlbs(engines, awake, tlb) == XeHpgStatus::Timeout);
  CHECK(time.total_delay_us() - before >= 4000);

  // The media GT of Meteor Lake: plain registers at +0x380000 and the GSC at 0x38cf04 bit 1.
  drivertest::FakeDriverTime mtime;
  xehpgtest::FakeXeHpgBar0 mbar(mtime);
  const XeHpgIdentity m = mtl(mbar);
  const XeHpgTopology mt = topo(m, GtKind::Media, 0);
  XeHpgEngineList media_engines;
  CHECK(list_engines(mt, nullptr, &media_engines) == XeHpgStatus::Ok);
  xehpgtest::GtRig media(mbar, mtime, m, true, {}, {0x05, 0x01});
  for (uint32_t offset : {0x38cedcu, 0x38cee0u, 0x38cf04u}) mbar.regs.define(offset).self_clearing(0xFFFF, 1);
  hardware::intel_mem::IntelMemTlb mtlb(media.uncore, &media.mcr);
  uint32_t all = (1u << media_engines.count) - 1;
  CHECK(media_engines.find(EngineClass::Other, 0) != nullptr);
  CHECK(invalidate_engine_tlbs(media_engines, all, mtlb) == XeHpgStatus::Ok);
  CHECK(mbar.regs.writes_to(0x38cf04).back() == ((1u << 17) | (1u << 1)));
  CHECK(!mbar.regs.writes_to(0x38cedc).empty() && !mbar.regs.writes_to(0x38cee0).empty());
  CHECK(mbar.regs.writes_to(0xcedc).empty());
}

}  // namespace

int main() {
  test_ggtt();
  test_ggtt_through_mem();
  test_ppgtt();
  test_pat();
  test_tlb();
  if (g_failed != 0) {
    printf("IntelXeHpgGttTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgGttTest: all passed\n");
  return 0;
}

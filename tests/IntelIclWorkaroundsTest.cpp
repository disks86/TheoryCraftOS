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

// The Gen11 register programming (docs/Hardware/Intel/Gen11IceLake.md 16.1-16.3, 10.7, 9.4, 10.6) against the Gen11 GT model: the
// values written (masked registers with their enable bits, the others read-modify-written), the platform/stepping rules, read-back
// verification with steering when instances are fused off and when one differs, the whitelist and MOCS tables per engine, the context
// LRI block and its room check, and the failures (a dead device, a well that never wakes, a fused-off engine).
#include <stdio.h>
#include <vector>
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;

namespace {

// One device on the model, with the masked and multicast registers of the document's lists declared.
struct Rig {
  Rig(uint16_t device_id, uint8_t revision, uint32_t subslice_disable = 0, uint32_t mirror_fuse3 = 0, uint32_t vv = 0)
      : device(make(device_id, revision)), gt(device.mem) {
    gt.fuses(vv, 1, subslice_disable, 0, mirror_fuse3);
    for (uint32_t offset : {0x2090u, 0x20D4u, 0x20ECu, 0x20E0u, 0x2580u, 0x7000u}) gt.masked(offset);
    for (uint32_t offset : {0xE18Cu, 0xE5F4u, 0xE420u, 0xE48Cu}) {
      gt.masked(offset);
      gt.multicast(offset);
    }
    for (uint32_t offset : {0x9524u, 0x9550u}) gt.multicast(offset);
    for (uint32_t offset : {0xB118u, 0xB140u}) gt.multicast(offset, true);
    IclFuses f;
    if (read_fuses(gt.rig.uncore, &f) != MemStatus::Ok || decode_topology(device.platform(), f, &topology) != MemStatus::Ok) ok = false;
    steer = steer_topology(topology, f);
  }
  static IclDevice make(uint16_t device_id, uint8_t revision) {
    IclDevice d;
    (void)identify(0x8086, device_id, revision, &d);
    return d;
  }
  IclDevice device;
  drivertest::FakeIntelIclGt gt;
  IclTopology topology;
  intel_mem::SteerTopology steer;
  bool ok = true;
};

}  // namespace

static void test_gt_list() {
  Rig r(0x8A52, 7, 0x03);   // subslices 0 and 1 fused: default steering to 2
  CHECK(r.ok);
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  r.gt.regs().poke(0xFDC, 0x80000000u | (5u << 24) | 0x3);
  r.gt.regs().poke(0x4B80, 0xFFFFFFFFu & ~0x1u);   // bits that must go
  r.gt.regs().poke(0x9550, 0x00000201u);
  CHECK(wa.apply_gt() == MemStatus::Ok);
  CHECK(r.gt.regs().peek(0xFDC) == (0x80000000u | (2u << 24) | 0x3));
  CHECK(r.gt.regs().peek(0x4B80) == ((0xFFFFFFFEu & ~0x300Fu) | 0x1001u));
  CHECK(r.gt.regs().peek(0xB43C) == 0x280 && r.gt.regs().peek(0x4080) == 0x80 && r.gt.regs().peek(0x4AB8) == 0x80000000u);
  CHECK(r.gt.regs().peek(0x9434) == 0x108 && r.gt.regs().peek(0x94E4) == 0x20 && r.gt.regs().peek(0x9524) == 0x10000);
  CHECK(r.gt.regs().peek(0x94D4) == 0x30000);   // Ice Lake: Wa_1607087056 always
  CHECK(r.gt.regs().peek(0x9550) == 0x1);
  WaReport report;
  CHECK(wa.verify_gt(&report) == MemStatus::Ok && report.mismatches == 0 && report.checked == 10);
  // The multicast reads went to a live subslice.
  CHECK(!r.gt.steered_reads(0x9524).empty() && r.gt.steered_reads(0x9524).back() == 2);
  // One instance did not take the write: the steered read sees it.
  r.gt.poke_instance(0x9524, 2, 0);
  WaReport bad;
  CHECK(wa.verify_gt(&bad) == MemStatus::Invalid && bad.mismatches == 1 && bad.first[0].offset == 0x9524 && bad.first[0].mask == 0x10000);
  CHECK(r.gt.regs().violations().empty());
}

static void test_gt_stepping() {
  {
    Rig r(0x4571, 1);   // Elkhart Lake B0: no Wa_1607087056
    intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
    IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
    CHECK(wa.apply_gt() == MemStatus::Ok);
    CHECK(r.gt.regs().writes_to(0x94D4).empty());
    WaReport report;
    CHECK(wa.verify_gt(&report) == MemStatus::Ok && report.checked == 9);
  }
  {
    Rig r(0x4E71, 0);   // Jasper Lake A0: applied
    intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
    IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
    CHECK(wa.apply_gt() == MemStatus::Ok && r.gt.regs().peek(0x94D4) == 0x30000);
  }
}

static void test_render_list() {
  Rig r(0x8A52, 7, 0x00, 0x1);   // L3 pair 0 fused: L3 bank reads steer to 1
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  CHECK(mcr.start() == MemStatus::Ok);
  r.gt.regs().poke(0xB004, 0x7Fu);
  r.gt.regs().poke(0xB404, 0xFE0u);
  r.gt.regs().poke(0xB140, 0x00080000u | 0x1);
  CHECK(wa.apply_engine(IclEngine::Rcs0) == MemStatus::Ok);
  CHECK(r.gt.regs().writes_to(0x2090) == std::vector<uint64_t>{0x00200020});
  CHECK(r.gt.regs().writes_to(0x20D4) == std::vector<uint64_t>{0x00800080});
  CHECK(r.gt.regs().writes_to(0x20EC) == std::vector<uint64_t>{0x00020002});
  CHECK(r.gt.regs().writes_to(0x20E0) == std::vector<uint64_t>{0x40004000});
  CHECK(r.gt.regs().writes_to(0xE18C) == std::vector<uint64_t>{0x00010001});
  CHECK(r.gt.regs().read_count(0x2090) == 0);   // masked: never read first
  CHECK(r.gt.regs().peek(0xB004) == (0x0FC00000u | 0x1u));   // both GARBCNTL rows
  CHECK(r.gt.regs().peek(0xB404) == 0x20 && r.gt.regs().peek(0xB118) == 0x40 && r.gt.regs().peek(0xB000) == 0x40000000u);
  CHECK(r.gt.regs().peek(0xB140) == 0x1 && r.gt.regs().peek(0x20A0) == 0x80000);
  WaReport report;
  CHECK(wa.verify_engine(IclEngine::Rcs0, &report) == MemStatus::Ok && report.mismatches == 0);
  CHECK(r.gt.steered_reads(0xB118).back() == 1);
  CHECK(report.checked == 12 + kWhitelistSlots + kMocsEntries);
  // A masked bit that went back to 0.
  r.gt.regs().poke(0x20E0, 0);
  WaReport bad;
  CHECK(wa.verify_engine(IclEngine::Rcs0, &bad) == MemStatus::Invalid && bad.mismatches == 1 && bad.first[0].offset == 0x20E0);
  CHECK(bad.first[0].mask == 0x4000 && bad.first[0].expected == 0x4000);
  CHECK(r.gt.regs().violations().empty());
}

static void test_whitelist() {
  uint32_t v = 0;
  CHECK(whitelist_slot({0xE194, WhitelistAccess::ReadWrite, 1}, &v) && v == 0xE194);
  CHECK(whitelist_slot({0x2348, WhitelistAccess::ReadOnly, 4}, &v) && v == (0x2348u | (1u << 28) | 1u));
  CHECK(whitelist_slot({0x1C03A8, WhitelistAccess::WriteOnly, 64}, &v) && v == (0x1C03A8u | (2u << 28) | 3u));
  v = 7;
  CHECK(!whitelist_slot({0x2349, WhitelistAccess::ReadOnly, 1}, &v) && v == 7);
  CHECK(!whitelist_slot({0x2348, WhitelistAccess::ReadOnly, 2}, &v));
  CHECK(!whitelist_slot({0x04000000, WhitelistAccess::ReadOnly, 1}, &v));
  CHECK(!whitelist_slot({0x2348, static_cast<WhitelistAccess>(3), 1}, &v));

  WhitelistEntry entries[kWhitelistSlots];
  CHECK(engine_whitelist(IclEngine::Rcs0, entries) == 4 && entries[3].offset == 0x2348 && entries[3].registers == 4);
  CHECK(engine_whitelist(IclEngine::Vcs2, entries) == 4 && entries[0].offset == 0x1D2000 && entries[2].offset == 0x1D23B0 &&
        entries[3].offset == 0x1D03A8);
  CHECK(engine_whitelist(IclEngine::Bcs0, entries) == 1 && entries[0].offset == 0x223A8 && entries[0].access == WhitelistAccess::ReadOnly);
  CHECK(engine_whitelist(IclEngine::Vecs0, entries) == 1 && entries[0].offset == 0x1C83A8);

  Rig r(0x8A52, 7);
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  CHECK(wa.program_whitelist(IclEngine::Vecs0) == MemStatus::Ok);
  CHECK(r.gt.regs().peek(0x1C8000 + 0x4D0) == (0x1C83A8u | (1u << 28)));
  for (uint32_t slot = 1; slot < kWhitelistSlots; ++slot) CHECK(r.gt.regs().peek(0x1C8000 + 0x4D0 + 4 * slot) == 0x1C8094);
  CHECK(r.gt.regs().writes().size() >= kWhitelistSlots);
}

static void test_mocs() {
  CHECK(mocs_entry(0).control == 0x5 && mocs_entry(0).l3cc == 0x10);
  CHECK(mocs_entry(2).control == 0x37 && mocs_entry(2).l3cc == 0x30);
  CHECK(mocs_entry(18).control == 0x00060037 && mocs_entry(23).control == 0x7B7);
  CHECK(mocs_entry(24).control == 0 && mocs_entry(24).l3cc == 0x30 && mocs_entry(61).control == mocs_entry(1).control);
  CHECK(mocs_entry(62).control == 0x37 && mocs_entry(63).l3cc == 0x10);
  CHECK(l3cc_register_value(0) == 0x00300010 && l3cc_register_value(1) == 0x00100030 && l3cc_register_value(31) == 0x00100010);
  CHECK(mocs_table_base(IclEngine::Rcs0) == 0xC800 && mocs_table_base(IclEngine::Vcs0) == 0xC900 && mocs_table_base(IclEngine::Vecs0) == 0xCB00);
  CHECK(mocs_table_base(IclEngine::Bcs0) == 0xCC00 && mocs_table_base(IclEngine::Vcs2) == 0x10000);
  CHECK(kMocsExternal == 2 && kMocsInternal == 4 && kMocsUncached == 6);

  Rig r(0x8A52, 7);
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  CHECK(wa.program_mocs(IclEngine::Vcs2) == MemStatus::Ok);
  CHECK(r.gt.regs().peek(0x10000) == 0x5 && r.gt.regs().peek(0x10000 + 4 * 63) == 0x37 && r.gt.regs().peek(0x10000 + 4 * 40) == 0);
  CHECK(wa.program_l3cc() == MemStatus::Ok);
  CHECK(r.gt.regs().peek(0xB020) == 0x00300010 && r.gt.regs().peek(0xB09C) == 0x00100010);
  WaReport report;
  CHECK(wa.verify_l3cc(&report) == MemStatus::Ok && report.checked == 32);
  r.gt.regs().poke(0xB030, 0);
  WaReport bad;
  CHECK(wa.verify_l3cc(&bad) == MemStatus::Invalid && bad.mismatches == 1 && bad.first[0].offset == 0xB030);
  CHECK(wa.apply_engine(IclEngine::Bcs0) == MemStatus::Ok && r.gt.regs().peek(0xCC00) == 0x5);
  WaReport bcs;
  CHECK(wa.verify_engine(IclEngine::Bcs0, &bcs) == MemStatus::Ok && bcs.checked == kWhitelistSlots + kMocsEntries);
}

static void test_fused_engine() {
  Rig r(0x8A52, 7, 0, 0, 0x4);   // VCS2 fused off
  CHECK(!r.topology.has(IclEngine::Vcs2));
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  const uint64_t before = r.gt.regs().write_count();
  CHECK(wa.apply_engine(IclEngine::Vcs2) == MemStatus::Unsupported);
  CHECK(wa.program_mocs(IclEngine::Vcs2) == MemStatus::Unsupported && wa.program_whitelist(IclEngine::Vcs2) == MemStatus::Unsupported);
  WaReport report;
  CHECK(wa.verify_engine(IclEngine::Vcs2, &report) == MemStatus::Unsupported);
  CHECK(r.gt.regs().write_count() == before);
  Rig ehl(0x4571, 1);
  CHECK(!ehl.topology.has(IclEngine::Vcs2));
}

static void test_failures() {
  {
    Rig r(0x8A52, 7);
    intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
    IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
    r.gt.regs().set_dead(true);
    CHECK(wa.apply_gt() != MemStatus::Ok);
    WaReport report;
    CHECK(wa.verify_gt(&report) != MemStatus::Ok);
  }
  {
    Rig r(0x8A52, 7);
    intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
    IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
    r.gt.wedge(intel_mem::Domain::Render);
    r.gt.wedge(intel_mem::Domain::Gt);
    CHECK(wa.apply_gt() == MemStatus::NoWake);
    CHECK(wa.program_l3cc() == MemStatus::NoWake);
  }
}

static void test_context_block() {
  Rig r(0x8A52, 7);
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, r.steer);
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  const uint32_t dwords = IntelIclWorkarounds::context_workaround_dwords(r.device);
  CHECK(dwords == 6 + 1 + 2 * 8 + 1 + 6);   // Ice Lake: 8 rows (no CACHE_MODE_0)
  uint32_t space[64] = {};
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 64));
  CHECK(wa.emit_context_workarounds(w) == MemStatus::Ok && w.count() == dwords);
  CHECK(space[0] == 0x7A000004u && space[1] == render_invalidate_flags() && space[2] == kPphwspScratch && space[3] == 0);
  CHECK((space[1] & intel_mem::cmd::kPipeControlGlobalGttIvb) == 0);   // store-data-index: not a GGTT address
  const uint32_t lri = space[6];
  CHECK((lri & 0xFF) == 2 * 8 - 1 && (lri & 0xFF800000u) == (intel_mem::cmd::kXeMiLoadRegisterImm & 0xFF800000u));
  const uint32_t want[16] = {0x7034, 0x200, 0xE5F4, 0x00100010, 0xE420, 0x00100010, 0x2580, 0x00060002,
                             0xE18C, 0x00200020, 0x7020, 0xFFFFFFFE, 0x7024, 0xFFFFFFFF, 0xE48C, 0x00800080};
  for (uint32_t i = 0; i < 16; ++i) CHECK(space[7 + i] == want[i]);
  CHECK(space[23] == intel_mem::cmd::kMiNoop && space[24] == 0x7A000004u && space[25] == render_invalidate_flags());

  // Elkhart Lake adds CACHE_MODE_0.
  Rig e(0x4571, 1);
  intel_mem::IntelMemMcr emcr(e.gt.rig.uncore, e.steer);
  IntelIclWorkarounds ewa(e.gt.rig.uncore, emcr, e.device, e.topology);
  uint32_t espace[64] = {};
  intel_mem::IntelMemCommandWriter ew(ArrayView<uint32_t>(espace, 64));
  CHECK(ewa.emit_context_workarounds(ew) == MemStatus::Ok && ew.count() == IntelIclWorkarounds::context_workaround_dwords(e.device));
  CHECK((espace[6] & 0xFF) == 2 * 9 - 1 && espace[7 + 16] == 0x7000 && espace[7 + 17] == 0x80008000u);

  // No room: nothing written, writer failed.
  uint32_t small[20] = {};
  intel_mem::IntelMemCommandWriter sw(ArrayView<uint32_t>(small, 20));
  CHECK(wa.emit_context_workarounds(sw) == MemStatus::NoSpace && sw.count() == 0 && !sw.ok());

  // Verification against a saved context: CACHE_MODE_SS (write-only) is not checked.
  auto image = [&](uint32_t offset, uint32_t* value) {
    for (uint32_t i = 0; i < 16; i += 2) {
      if (want[i] == offset) {
        *value = (wa.verify_mask(context_workarounds()[i / 2]) == 0xFFFFFFFFu) ? want[i + 1] : (want[i + 1] & 0xFFFFu);
        return true;
      }
    }
    return false;
  };
  WaReport report;
  CHECK(wa.verify_context(image, &report) == MemStatus::Ok && report.checked == 7 && report.mismatches == 0);
  auto wrong = [&](uint32_t offset, uint32_t* value) {
    if (!image(offset, value)) return false;
    if (offset == 0x2580) *value = 0x4;   // bits 2:1 = 2 instead of 1
    return true;
  };
  WaReport bad;
  CHECK(wa.verify_context(wrong, &bad) == MemStatus::Invalid && bad.mismatches == 1 && bad.first[0].offset == 0x2580 && bad.first[0].mask == 0x6);
  auto missing = [&](uint32_t, uint32_t*) { return false; };
  WaReport none;
  CHECK(wa.verify_context(missing, &none) == MemStatus::BadArgument);
}

static void test_flushes() {
  using namespace intel_mem::cmd;
  const uint32_t inv = render_invalidate_flags();
  CHECK((inv & kPipeControlCsStall) && (inv & kPipeControlCommandCacheInvalidate) && (inv & kPipeControlTlbInvalidate));
  CHECK((inv & kPipeControlInstructionCacheInvalidate) && (inv & kPipeControlTextureCacheInvalidate) && (inv & kPipeControlVfCacheInvalidate));
  CHECK((inv & kPipeControlConstCacheInvalidate) && (inv & kPipeControlStateCacheInvalidate) && (inv & kPipeControlStoreDataIndex));
  CHECK((inv & kPipeControlPostSyncOpMask) == kPipeControlQwWrite && (inv & kPipeControlRenderTargetCacheFlush) == 0);
  const uint32_t fl = render_flush_flags();
  CHECK((fl & kPipeControlTileCacheFlush) && (fl & kPipeControlRenderTargetCacheFlush) && (fl & kPipeControlDepthCacheFlush));
  CHECK((fl & kPipeControlDcFlushEnable) && (fl & kPipeControlFlushEnable) && (fl & kPipeControlCsStall) && (fl & kPipeControlStoreDataIndex));
  CHECK((fl & kPipeControlTlbInvalidate) == 0);
  uint32_t space[6] = {};
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 6));
  CHECK(emit_render_flush(w) == MemStatus::Ok && space[1] == fl && space[2] == 0xD0);
  CHECK(emit_render_flush(w) == MemStatus::NoSpace);
}

int main() {
  test_gt_list();
  test_gt_stepping();
  test_render_list();
  test_whitelist();
  test_mocs();
  test_fused_engine();
  test_failures();
  test_context_block();
  test_flushes();
  if (g_failed) {
    printf("IntelIclWorkaroundsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclWorkaroundsTest: all passed\n");
  return 0;
}

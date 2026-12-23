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

// The workaround lists of docs/Hardware/Intel/Gen9Skylake.md section 16 and the MOCS tables of 9.4, per platform and stepping, applied
// to the GT model and read back. Expected values are worked out by hand from the document's tables.
#include <stdio.h>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ForcewakeStatus;
using hardware::intel_mem::MemStatus;
using drivertest::skl_identity;

namespace {

IntelSklTopology topology_of(const IntelSklIdentity& id, uint32_t fuse2, uint32_t eu0 = 0, uint32_t eu1 = 0, uint32_t eu2 = 0) {
  const uint32_t eu[3] = {eu0, eu1, eu2};
  IntelSklTopology t;
  CHECK(decode_topology(id, fuse2, eu, &t) == MemStatus::Ok);
  return t;
}

constexpr uint32_t kOneSlice = 1u << 25;

bool has(const IntelSklWaList& list, uint32_t reg, WaKind kind, uint32_t clear, uint32_t set) {
  const WaEntry* e = list.find(reg);
  return e && e->kind == kind && e->clear == clear && e->set == set;
}

void test_gt_lists() {
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);   // SKL GT2 G0 (before H0)
    IntelSklWaList list;
    gt_workarounds(id, topology_of(id, kOneSlice | (0x8u << 20)), list);
    CHECK(list.ok() && list.size() == 5);
    CHECK(has(list, wa::kMcrSelector, WaKind::ReadModifyWrite, 0x0F000000u, 0));
    CHECK(has(list, wa::kGamEcochk, WaKind::ReadModifyWrite, 0, (1u << 8) | (1u << 25)));
    CHECK(has(list, wa::kMmcdMiscCtrl, WaKind::ReadModifyWrite, 0, 0x88000000u));
    CHECK(has(list, wa::kUcgctl4, WaKind::ReadModifyWrite, 0, 1u << 14));
    CHECK(has(list, wa::kGamtEcoRegRwIa, WaKind::ReadModifyWrite, 0, 1u << 18));
  }
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x7);   // SKL H0: no in-place decompression bit
    IntelSklWaList list;
    gt_workarounds(id, topology_of(id, kOneSlice), list);
    CHECK(list.find(wa::kGamtEcoRegRwIa) == nullptr && list.size() == 4);
  }
  {
    const IntelSklIdentity id = skl_identity(0x5916, 0x1);   // KBL GT2 B0
    IntelSklWaList list;
    gt_workarounds(id, topology_of(id, kOneSlice), list);
    CHECK(list.size() == 6 && has(list, wa::kGamtChknBitReg, WaKind::ReadModifyWrite, 0, 1u << 28));
    IntelSklWaList later;
    gt_workarounds(skl_identity(0x5916, 0x2), topology_of(id, kOneSlice), later);   // C0
    CHECK(later.find(wa::kGamtChknBitReg) == nullptr && later.find(wa::kGamtEcoRegRwIa) != nullptr);
  }
  {
    const IntelSklIdentity id = skl_identity(0x3E92, 0);   // CFL: no ECOCHK_DIS_TLB
    IntelSklWaList list;
    gt_workarounds(id, topology_of(id, kOneSlice), list);
    CHECK(has(list, wa::kGamEcochk, WaKind::ReadModifyWrite, 0, 1u << 25) && list.find(wa::kGamtEcoRegRwIa) != nullptr);
  }
  {
    const IntelSklIdentity id = skl_identity(0x5A84, 0xC);   // BXT: no LLC entries
    IntelSklWaList list;
    gt_workarounds(id, topology_of(id, kOneSlice), list);
    CHECK(list.size() == 2 && list.find(wa::kMmcdMiscCtrl) == nullptr && list.find(wa::kUcgctl4) == nullptr);
    CHECK(has(list, wa::kGamEcochk, WaKind::ReadModifyWrite, 0, (1u << 8) | (1u << 25)));
  }
  {
    // The MCR selector names the first enabled slice and subslice: slice 1, subslice 2.
    const IntelSklIdentity id = skl_identity(0x1926, 0);
    IntelSklWaList list;
    gt_workarounds(id, topology_of(id, (0x2u << 25) | (0xBu << 20)), list);
    CHECK(has(list, wa::kMcrSelector, WaKind::ReadModifyWrite, 0x0F000000u, (1u << 26) | (2u << 24)));
  }
}

void test_clock_gating_lists() {
  IntelSklWaList skl;
  clock_gating_workarounds(skl_identity(0x1912, 0x9), skl);
  CHECK(skl.size() == 2 && has(skl, wa::kMisccpctl, WaKind::ReadModifyWrite, 1, 0) && has(skl, wa::kFbcLlcReadCtrl, WaKind::ReadModifyWrite, 0, 1u << 30));
  IntelSklWaList kbl;
  clock_gating_workarounds(skl_identity(0x5912, 0x1), kbl);
  CHECK(kbl.size() == 3 && has(kbl, wa::kUcgctl6, WaKind::ReadModifyWrite, 0, 1u << 14) && has(kbl, wa::kUcgctl1, WaKind::ReadModifyWrite, 0, 1u << 22));
  IntelSklWaList kbl_c0;
  clock_gating_workarounds(skl_identity(0x5912, 0x2), kbl_c0);
  CHECK(kbl_c0.size() == 1);
  IntelSklWaList bxt;
  clock_gating_workarounds(skl_identity(0x5A84, 0xC), bxt);
  CHECK(bxt.size() == 1 && has(bxt, wa::kUcgctl6, WaKind::ReadModifyWrite, 0, (1u << 14) | (1u << 28)));
  IntelSklWaList glk;
  clock_gating_workarounds(skl_identity(0x3184, 0x3), glk);
  CHECK(glk.size() == 0);
  IntelSklWaList cml;
  clock_gating_workarounds(skl_identity(0x9BC5, 0), cml);
  CHECK(cml.size() == 1 && cml.find(wa::kFbcLlcReadCtrl) != nullptr);
}

void test_engine_lists() {
  IntelSklWaList skl;
  engine_workarounds(skl_identity(0x1912, 0x9), Engine::Rcs0, skl);
  CHECK(skl.ok() && skl.size() == 6);
  CHECK(has(skl, wa::kFfSliceCsChicken1, WaKind::Masked, 0, 1u << 14));
  CHECK(has(skl, wa::kGarbcntl, WaKind::ReadModifyWrite, 0, 1u << 7));
  CHECK(has(skl, wa::kCsfeChicken1, WaKind::Masked, 0, 1u << 2));
  CHECK(has(skl, wa::kScratch1, WaKind::ReadModifyWrite, 1u << 8, 1u << 2));
  CHECK(has(skl, wa::kL3sqcreg4, WaKind::ReadModifyWrite, 1u << 22, 1u << 21));
  CHECK(has(skl, wa::kScratchLncf1, WaKind::ReadModifyWrite, 1u << 0, 0));
  IntelSklWaList bxt;
  engine_workarounds(skl_identity(0x5A84, 0xC), Engine::Rcs0, bxt);
  CHECK(bxt.find(wa::kGarbcntl) == nullptr && has(bxt, wa::kFfSliceCsChicken2, WaKind::Masked, 0, 1u << 10));
  CHECK(has(bxt, wa::kL3sqcreg1, WaKind::ReadModifyWrite, 0x00FFC000u, (31u << 19) | (1u << 14)));
  IntelSklWaList glk;
  engine_workarounds(skl_identity(0x3184, 0x3), Engine::Rcs0, glk);
  CHECK(glk.find(wa::kFfSliceCsChicken2) == nullptr && glk.find(wa::kL3sqcreg1) != nullptr);
  IntelSklWaList vcs;
  engine_workarounds(skl_identity(0x5916, 0x3), Engine::Vcs0, vcs);   // KBL D0, before F0
  CHECK(vcs.size() == 1 && has(vcs, 0x12000 + wa::kSemaWaitPoll, WaKind::Write, 0, 1));
  IntelSklWaList bcs;
  engine_workarounds(skl_identity(0x5916, 0x4), Engine::Bcs0, bcs);   // KBL F0
  CHECK(bcs.size() == 0);
  IntelSklWaList vecs_skl;
  engine_workarounds(skl_identity(0x1912, 0x6), Engine::Vecs0, vecs_skl);
  CHECK(vecs_skl.size() == 0);
}

void test_context_lists() {
  {
    // SKL GT2 with a 7-EU subslice 1: IZ hashing field 1:0 = 3 - 1 = 2.
    const IntelSklIdentity id = skl_identity(0x1912, 0x9);
    IntelSklWaList list;
    context_workarounds(id, topology_of(id, kOneSlice | (0x8u << 20), 0x0100u), list);
    CHECK(list.ok());
    for (uint32_t i = 0; i < list.size(); ++i) CHECK(list[i].kind == WaKind::Masked);
    CHECK(list.find(wa::kGtMode) && list.find(wa::kGtMode)->masked_value() == 0x00030002u);
    CHECK(list.find(wa::kCsChicken1)->masked_value() == 0x00070004u);
    CHECK(list.find(wa::kHdcChicken0)->masked_value() == 0x80308030u);
    CHECK(list.find(wa::kCommonSliceChicken2)->masked_value() == 0x20002000u);
    CHECK(list.find(wa::kHalfSliceChicken7)->masked_value() == 0x01140114u);
    CHECK(list.find(wa::kRowChicken)->masked_value() == 0x81008100u);
    CHECK(list.find(wa::kCacheMode1)->masked_value() == 0x00420042u);
    CHECK(list.find(wa::kHalfSliceChicken5)->masked_value() == 0x00080000u);
    CHECK(list.find(wa::kHalfSliceChicken3)->masked_value() == 0x00020002u);
    CHECK(list.find(wa::kHalfSliceChicken2)->masked_value() == 0x20002000u);
    CHECK(list.find(wa::kWmChicken3) == nullptr && list.find(wa::kHalfSliceChicken1) == nullptr);
    CHECK(list.size() == 10);
    // Without a 7-EU subslice there is no GT_MODE entry; two 7-EU subslices in one slice do not qualify either.
    IntelSklWaList none;
    context_workarounds(id, topology_of(id, kOneSlice | (0x8u << 20), 0x010100u), none);
    CHECK(none.find(wa::kGtMode) == nullptr);
    // GT3: slice 0 subslice 0 and slice 1 subslice 2 have 7 EUs: fields 1:0 = 3 and 3:2 = 1.
    const IntelSklIdentity gt3 = skl_identity(0x1926, 0);
    IntelSklWaList two;
    context_workarounds(gt3, topology_of(gt3, (0x3u << 25) | (0x8u << 20), 0x01u, 0x010000u), two);
    CHECK(two.find(wa::kGtMode) && two.find(wa::kGtMode)->masked_value() == ((0xFu << 16) | 0x7u));
  }
  {
    const IntelSklIdentity kbl = skl_identity(0x5916, 0x2);   // KBL C0: SBE replay optimisation off, HSC1 bit 4
    IntelSklWaList list;
    context_workarounds(kbl, topology_of(kbl, kOneSlice, 0x0100u), list);
    CHECK(list.find(wa::kCommonSliceChicken2)->masked_value() == 0x21002100u);
    CHECK(list.find(wa::kHalfSliceChicken1)->masked_value() == 0x00100010u);
    CHECK(list.find(wa::kGtMode) == nullptr);   // IZ hashing is Skylake only
    IntelSklWaList b0;
    context_workarounds(skl_identity(0x5916, 0x1), topology_of(kbl, kOneSlice), b0);
    CHECK(b0.find(wa::kCommonSliceChicken2)->masked_value() == 0x20002000u);
  }
  {
    const IntelSklIdentity bxt = skl_identity(0x5A84, 0xC);
    IntelSklWaList list;
    context_workarounds(bxt, topology_of(bxt, kOneSlice), list);
    CHECK(list.find(wa::kCommonSliceChicken2)->masked_value() == 0x01000100u);
    CHECK(list.find(wa::kRowChicken)->masked_value() == 0x81208120u);
    CHECK(list.find(wa::kWmChicken3)->masked_value() == 0x02000200u);
    CHECK(list.find(wa::kHalfSliceChicken7)->masked_value() == 0x00140014u);
    CHECK(list.find(wa::kHalfSliceChicken3) == nullptr && list.find(wa::kCsChicken1) == nullptr);
    IntelSklWaList glk;
    context_workarounds(skl_identity(0x3184, 0x3), topology_of(bxt, kOneSlice), glk);
    CHECK(glk.find(wa::kRowChicken)->masked_value() == 0x81008100u && glk.find(wa::kCommonSliceChicken2)->masked_value() == 0x01000100u);
  }
}

void test_list_rules() {
  IntelSklWaList list;
  list.rmw_set(0x100, 0x1);
  list.rmw_clear(0x100, 0x1);   // the later entry wins
  CHECK(has(list, 0x100, WaKind::ReadModifyWrite, 0x1, 0));
  list.masked_set(0x200, 0x1);
  CHECK(list.ok());
  list.rmw_set(0x200, 0x2);     // two kinds for one register: a contradiction
  CHECK(!list.ok());
  IntelSklWaList big;
  big.masked_set(0x300, 0x10000);   // a masked register has 16 value bits
  CHECK(!big.ok());
  IntelSklWaList full;
  for (uint32_t i = 0; i < IntelSklWaList::kCapacity; ++i) full.rmw_set(0x1000 + 4 * i, 1);
  CHECK(full.ok());
  full.rmw_set(0x2000, 1);
  CHECK(!full.ok() && full.size() == IntelSklWaList::kCapacity);
  IntelSklWaList writes;
  writes.write(0x400, 1);
  writes.write(0x400, 2);
  CHECK(!writes.ok());
  drivertest::FakeIntelSklGt gt(skl_identity(0x1912, 0));
  CHECK(apply_workarounds(gt.uncore(), full) == MemStatus::BadArgument);
  CHECK(verify_workarounds(gt.uncore(), full) == MemStatus::BadArgument);
}

void declare_masked(drivertest::FakeIntelSklGt& gt) {
  const uint32_t masked[] = {wa::kFfSliceCsChicken1, wa::kFfSliceCsChicken2, wa::kCsfeChicken1, wa::kCommonSliceChicken2, wa::kHalfSliceChicken7,
                             wa::kRowChicken, wa::kCacheMode1, wa::kHalfSliceChicken5, wa::kHdcChicken0, wa::kHalfSliceChicken3,
                             wa::kHalfSliceChicken2, wa::kCsChicken1, wa::kWmChicken3, wa::kGtMode, wa::kHalfSliceChicken1};
  for (uint32_t offset : masked) gt.masked(offset);
}

void test_apply_and_verify() {
  drivertest::FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
  declare_masked(gt);
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  const IntelSklIdentity& id = gt.identity();
  const IntelSklTopology t = topology_of(id, kOneSlice | (0x8u << 20));
  IntelSklWaList list;
  gt_workarounds(id, t, list);
  clock_gating_workarounds(id, list);
  engine_workarounds(id, Engine::Rcs0, list);
  CHECK(list.ok());
  // Bits the firmware left are kept by the read-modify-writes.
  gt.bar0().poke(wa::kGamEcochk, 0x1);
  gt.bar0().poke(wa::kMcrSelector, 0x0300000Fu);
  gt.bar0().poke(wa::kMisccpctl, 0x11);
  gt.bar0().poke(wa::kScratch1, 0x100);
  gt.bar0().clear_log();
  CHECK(apply_workarounds(gt.uncore(), list) == MemStatus::Ok);
  CHECK(gt.bar0().wrote_in_order({{wa::kMcrSelector, 0x0000000Fu}, {wa::kGamEcochk, 0x02000101u}, {wa::kMmcdMiscCtrl, 0x88000000u},
                                  {wa::kUcgctl4, 0x4000u}, {wa::kGamtEcoRegRwIa, 1u << 18}, {wa::kMisccpctl, 0x10u},
                                  {wa::kFbcLlcReadCtrl, 1u << 30}, {wa::kFfSliceCsChicken1, 0x40004000u}, {wa::kGarbcntl, 0x80u},
                                  {wa::kCsfeChicken1, 0x00040004u}, {wa::kScratch1, 0x4u}, {wa::kL3sqcreg4, 1u << 21}, {wa::kScratchLncf1, 0}}));
  uint32_t bad = 0;
  CHECK(verify_workarounds(gt.uncore(), list, &bad) == MemStatus::Ok);
  // A bit that does not stick is found (6.2), and its register named.
  gt.stuck(wa::kGarbcntl, 1u << 7);
  CHECK(apply_workarounds(gt.uncore(), list) == MemStatus::Ok);
  CHECK(verify_workarounds(gt.uncore(), list, &bad) == MemStatus::Invalid && bad == wa::kGarbcntl);
  // A masked register whose bit does not stick.
  gt.stuck(wa::kCsfeChicken1, 1u << 2);
  CHECK(apply_workarounds(gt.uncore(), list) == MemStatus::Ok);
  bad = 0;
  CHECK(verify_workarounds(gt.uncore(), list, &bad) == MemStatus::Invalid && (bad == wa::kGarbcntl || bad == wa::kCsfeChicken1));
  // A device that does not answer.
  gt.bar0().set_dead(true);
  CHECK(apply_workarounds(gt.uncore(), list) != MemStatus::Ok);
  CHECK(verify_workarounds(gt.uncore(), list) != MemStatus::Ok);
}

void test_rmw_dead_register() {
  drivertest::FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  IntelSklWaList list;
  list.rmw_set(wa::kGamEcochk, 1u << 25);
  gt.bar0().poke(wa::kGamEcochk, 0xFFFFFFFFu);   // one register reads all-ones: nothing is written over it
  gt.bar0().clear_log();
  CHECK(apply_workarounds(gt.uncore(), list) == MemStatus::Dead);
  CHECK(gt.bar0().writes_to(wa::kGamEcochk).empty());
  // A well that does not wake: nothing accessed.
  drivertest::FakeIntelSklGt cold(skl_identity(0x1912, 0x6));
  CHECK(cold.forcewake().reset() == ForcewakeStatus::Ok);
  cold.refuse_wake(true);
  CHECK(apply_workarounds(cold.uncore(), list) == MemStatus::NoWake);
}

void test_whitelist() {
  IntelSklWhitelist w;
  CHECK(whitelist(skl_identity(0x1912, 0), Engine::Rcs0, &w));
  const uint32_t skl[12] = {0x2248, 0x2580, 0x7304, 0x7014, 0xB118, 0x2094, 0x2094, 0x2094, 0x2094, 0x2094, 0x2094, 0x2094};
  CHECK(w.used == 5);
  for (uint32_t i = 0; i < 12; ++i) CHECK(w.slots[i] == skl[i]);
  CHECK(whitelist(skl_identity(0x3E92, 0), Engine::Rcs0, &w));   // CFL: PS_INVOCATION_COUNT read only, 4 registers
  CHECK(w.used == 5 && w.slots[4] == (0x2348u | kNonPrivReadOnly | kNonPrivRange4) && w.slots[4] == 0x10002349u && w.slots[5] == 0x2094);
  CHECK(whitelist(skl_identity(0x3184, 0x3), Engine::Rcs0, &w));  // GLK: barrier mode
  CHECK(w.used == 5 && w.slots[4] == 0x731C);
  CHECK(whitelist(skl_identity(0x5A84, 0xC), Engine::Rcs0, &w));  // BXT: the four common entries
  CHECK(w.used == 4 && w.slots[4] == 0x2094);
  CHECK(whitelist(skl_identity(0x9BC5, 0), Engine::Vcs0, &w));    // CML: CTX_TIMESTAMP read only on the other engines
  CHECK(w.used == 1 && w.slots[0] == (0x123A8u | kNonPrivReadOnly) && w.slots[1] == 0x12094);
  CHECK(whitelist(skl_identity(0x3E92, 0), Engine::Bcs0, &w));
  CHECK(w.used == 0 && w.slots[0] == 0x22094 && w.slots[11] == 0x22094);
  CHECK(!whitelist(skl_identity(0x1912, 0), Engine::Rcs0, nullptr));

  drivertest::FakeIntelSklGt gt(skl_identity(0x1912, 0));
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  CHECK(whitelist(gt.identity(), Engine::Rcs0, &w));
  gt.bar0().clear_log();
  CHECK(apply_whitelist(gt.uncore(), Engine::Rcs0, w) == MemStatus::Ok);
  for (uint32_t n = 0; n < 12; ++n) CHECK(gt.bar0().peek(0x24D0 + 4 * n) == skl[n]);
  CHECK(gt.bar0().wrote_in_order({{0x24D0, 0x2248}, {0x24D4, 0x2580}, {0x24FC, 0x2094}}));
  gt.stuck(0x24D8, 0xFFFFFFFFu);
  CHECK(apply_whitelist(gt.uncore(), Engine::Rcs0, w) == MemStatus::Invalid);
}

void test_mocs() {
  const IntelSklIdentity big = skl_identity(0x1912, 0);
  const IntelSklIdentity lp = skl_identity(0x3184, 0x3);
  CHECK(mocs_control(big, 0) == 0x09 && mocs_control(big, 1) == 0x30 && mocs_control(big, 2) == 0x3B && mocs_control(big, 63) == 0x37);
  CHECK(mocs_control(big, 3) == 0x30 && mocs_control(big, 62) == 0x30);
  CHECK(mocs_control(lp, 2) == 0x39 && mocs_control(lp, 63) == 0x30 && mocs_control(lp, 0) == 0x09);
  CHECK(mocs_l3(big, 0) == 0x10 && mocs_l3(big, 1) == 0x30 && mocs_l3(big, 2) == 0x30 && mocs_l3(big, 63) == 0x10 && mocs_l3(lp, 63) == 0x30);
  CHECK(mocs_field(kMocsIndexCached) == 0x04 && mocs_field(kMocsIndexPageTable) == 0x02);

  drivertest::FakeIntelSklGt gt(big);
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  gt.bar0().clear_log();
  const EngineMask all = features_of(big).engines;
  CHECK(program_mocs(gt.uncore(), big, all) == MemStatus::Ok);
  CHECK(gt.bar0().peek(0xC800) == 0x09 && gt.bar0().peek(0xC808) == 0x3B && gt.bar0().peek(0xC8FC) == 0x37);
  CHECK(gt.bar0().peek(0xC900 + 4 * 2) == 0x3B && gt.bar0().peek(0xCB00 + 4 * 5) == 0x30 && gt.bar0().peek(0xCC00 + 4 * 63) == 0x37);
  CHECK(gt.bar0().peek(0xCA00) == 0);   // VCS1 is not on a GT2
  CHECK(gt.bar0().peek(0xB020) == 0x00300010u && gt.bar0().peek(0xB024) == 0x00300030u && gt.bar0().peek(0xB09C) == 0x00100030u);
  CHECK(gt.bar0().writes_to(0xB020).size() == 1 && gt.bar0().writes_to(0xC800).size() == 1);
  // Without the render engine the L3 table is not written.
  drivertest::FakeIntelSklGt video(lp);
  CHECK(video.forcewake().reset() == ForcewakeStatus::Ok);
  CHECK(program_mocs(video.uncore(), lp, engine_bit(Engine::Vcs0)) == MemStatus::Ok);
  CHECK(video.bar0().writes_to(0xB020).empty() && video.bar0().peek(0xC908) == 0x39);
  CHECK(program_mocs(video.uncore(), lp, engine_bit(Engine::Rcs0)) == MemStatus::Ok);
  CHECK(video.bar0().peek(0xB09C) == 0x00300030u);
  // A value that does not stick, and a dead device.
  gt.stuck(0xCC08, 0x2);
  CHECK(program_mocs(gt.uncore(), big, all) == MemStatus::Invalid);
  gt.bar0().set_dead(true);
  CHECK(program_mocs(gt.uncore(), big, all) != MemStatus::Ok);
}

}  // namespace

int main() {
  test_gt_lists();
  test_clock_gating_lists();
  test_engine_lists();
  test_context_lists();
  test_list_rules();
  test_apply_and_verify();
  test_rmw_dead_register();
  test_whitelist();
  test_mocs();
  if (g_failed) {
    printf("IntelSklWorkaroundsTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklWorkaroundsTest: all passed\n");
  return 0;
}

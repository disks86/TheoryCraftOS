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
// The generated workaround, tuning and whitelist tables of Xe2Xe3.Workarounds.md (IntelXe2WorkaroundTables.hpp) and their
// evaluation into the saved register lists of 6.4 (IntelXe2Workarounds). The expected lists are worked out here by hand from the
// companion's rows for each part; the GT list of Battlemage is also applied to the steering model and read back.
#include <stdio.h>
#include <set>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2WorkaroundTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Workarounds.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media, uint8_t graphics_rev = 0, uint8_t media_rev = 0) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, graphics_rev),
                 FakeIntelXe2Device::gmd(media / 100, media % 100, media_rev), &id) == IdentifyStatus::Ok);
  return id;
}

std::set<uint32_t> offsets(const Xe2RegisterList& list) {
  std::set<uint32_t> out;
  for (const Xe2SavedRegister& e : list.entries()) out.insert(e.offset);
  return out;
}

std::set<uint32_t> offsets(const Xe2Whitelist& list) {
  std::set<uint32_t> out;
  for (const Xe2WhitelistEntry& e : list.entries()) out.insert(e.offset);
  return out;
}

const Xe2WhitelistEntry* find_entry(const Xe2Whitelist& list, uint32_t offset) {
  for (const Xe2WhitelistEntry& e : list.entries()) {
    if (e.offset == offset) return &e;
  }
  return nullptr;
}

constexpr EngineMask kPrimaryEngines = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Ccs0) |
                                       engine_bit(EngineId::Ccs1);
constexpr EngineMask kMediaEngines = engine_bit(EngineId::Vcs0) | engine_bit(EngineId::Vcs2) | engine_bit(EngineId::Vecs0) |
                                     engine_bit(EngineId::Gsccs0);

// --- the generated tables

void test_tables() {
  const auto rules = wa::rules();
  CHECK(rules.size() == 81);
  uint32_t per_table[8] = {};
  for (const wa::Rule& rule : rules) {
    ++per_table[static_cast<uint32_t>(rule.table)];
    CHECK(rule.alternatives >= 1 && rule.actions >= 1);
    for (const wa::Alternative& alt : wa::alternatives(rule)) CHECK(alt.count >= 1);
    for (const wa::Action& a : wa::actions(rule)) {
      const bool whitelist_table = rule.table == wa::Table::Whitelist || rule.table == wa::Table::OaWhitelist;
      CHECK(whitelist_table == (a.kind != wa::Act::Modify));
      CHECK((a.offset & 3u) == 0);
      if (a.kind == wa::Act::Modify) {
        CHECK((a.set & ~a.clear) == 0);                                    // every set bit is inside the bits changed
        if ((a.flags & kSaveMasked) != 0) CHECK(((a.clear | a.set) >> 16) == 0);
      }
      // Context entries go into an image through MI_LOAD_REGISTER_IMM at fixed offsets: never engine-relative.
      if (rule.table == wa::Table::ContextWorkaround || rule.table == wa::Table::ContextTuning) CHECK(!a.engine_relative);
    }
  }
  // Rows per table of the companion: 13 GT, 23 engine, 16 context workarounds; 14 GT, 3 engine, 2 context tunings; 4 whitelist rows,
  // 6 performance-counter trigger rows.
  CHECK(per_table[0] == 13 && per_table[1] == 23 && per_table[2] == 16 && per_table[3] == 14 && per_table[4] == 3 &&
        per_table[5] == 2 && per_table[6] == 4 && per_table[7] == 6);

  // Spot checks of resolved bit names (worked out from the register companion).
  const wa::Rule* lsn = wa::find(wa::Table::GtWorkaround, "16025250150");
  CHECK(lsn != nullptr && lsn->actions == 2);
  if (lsn) {
    const wa::Action& a = wa::actions(*lsn)[0];
    // Five 4-bit weights in bits 31:12, each replaced with 1.
    CHECK(a.offset == 0xB0C8 && a.clear == 0xFFFFF000u && a.set == 0x11111000u && a.flags == kSaveMcr && !a.engine_relative);
    const wa::Action& b = wa::actions(*lsn)[1];
    CHECK(b.offset == 0xE7CC && b.clear == (1u << 8) && b.set == (1u << 8));   // L3_128B_256B_WRT_DIS = bit 40 - 32
    CHECK(wa::alternatives(*lsn).size() == 1 && wa::conditions(wa::alternatives(*lsn)[0])[0].kind == wa::Cond::GraphicsVersion);
  }
  const wa::Rule* vs = wa::find(wa::Table::ContextTuning, "vs hit max value");
  CHECK(vs && wa::actions(*vs)[0].offset == 0x6210 && wa::actions(*vs)[0].clear == 0x3F00000u && wa::actions(*vs)[0].set == 0x3F00000u);
  const wa::Rule* smp = wa::find(wa::Table::EngineWorkaround, "16024792527");
  CHECK(smp && wa::actions(*smp)[0].clear == 0xC00u && wa::actions(*smp)[0].set == 0x400u &&
        wa::actions(*smp)[0].flags == (kSaveMasked | kSaveMcr));
  const wa::Rule* hash = wa::find(wa::Table::GtTuning, "Set STLB Bank Hash Mode to 4KB");
  CHECK(hash && wa::actions(*hash)[0].offset == 0x477C && wa::actions(*hash)[0].clear == 0xC000000u && wa::actions(*hash)[0].set == 0xC000000u);
  const wa::Rule* ccs = wa::find(wa::Table::GtTuning, "Compression Overfetch");
  CHECK(ccs && ccs->actions == 2 && wa::actions(*ccs)[0].clear == (1u << 18) && wa::actions(*ccs)[0].set == 0 &&
        wa::actions(*ccs)[1].set == (1u << 23));
  const wa::Rule* vdbox = wa::find(wa::Table::GtWorkaround, "16021867713");
  CHECK(vdbox && wa::actions(*vdbox)[0].engine_relative && wa::actions(*vdbox)[0].offset == 0x3F1C && wa::actions(*vdbox)[0].set == 0x8u);
  const wa::Rule* step = wa::find(wa::Table::GtWorkaround, "14021871409");
  CHECK(step && wa::conditions(wa::alternatives(*step)[0]).size() == 2);
  if (step) {
    const wa::Condition& c = wa::conditions(wa::alternatives(*step)[0])[1];
    CHECK(c.kind == wa::Cond::GraphicsStep && c.first == kStepA0 && c.last == kStepB0);
  }
  const wa::Rule* later = wa::find(wa::Table::GtTuning, "Stateless compression control");
  CHECK(later && wa::conditions(wa::alternatives(*later)[0])[0].first == 2001 && wa::conditions(wa::alternatives(*later)[0])[0].last == 0xFFFF);
  const wa::Rule* ts = wa::find(wa::Table::Whitelist, "allow_read_queue_timestamp");
  CHECK(ts && wa::actions(*ts)[0].kind == wa::Act::Whitelist && wa::actions(*ts)[0].access == WhitelistAccess::ReadOnly &&
        wa::actions(*ts)[0].engine_relative && wa::actions(*ts)[0].offset == 0x4C0);
  CHECK(wa::find(wa::Table::GtWorkaround, "no such rule") == nullptr);
  CHECK(wa::find(wa::Table::EngineWorkaround, "16025250150") == nullptr);   // in another table
}

// --- 6.3: steering groups

void test_discontiguous_dss() {
  Xe2Topology t;
  CHECK(!discontiguous_dss_groups(t, 4));                     // no Xe-core at all
  t.geometry_dss[0] = 0xF;                                     // groups {0}
  CHECK(!discontiguous_dss_groups(t, 4));
  t.compute_dss[0] = 0xF0;                                     // groups {0, 1}
  CHECK(!discontiguous_dss_groups(t, 4));
  t.geometry_dss[0] = 0;
  t.compute_dss[0] = 0xF0;                                     // group 1 without group 0
  CHECK(discontiguous_dss_groups(t, 4));
  t.compute_dss[0] = 0x101;                                    // Xe-cores 0 and 8: groups {0, 2}
  CHECK(discontiguous_dss_groups(t, 4));
  CHECK(!discontiguous_dss_groups(t, 8));                      // groups {0, 1} with 8 per group: contiguous
  t.compute_dss[0] = 0;
  t.compute_dss[3] = 1u << 31;                                 // Xe-core 127 alone
  CHECK(discontiguous_dss_groups(t, 4));
  CHECK(!discontiguous_dss_groups(t, 0));                      // a zero group size is refused, not divided by
}

void test_first_render_or_compute() {
  CHECK(first_render_or_compute(kPrimaryEngines) == EngineId::Rcs0);
  CHECK(first_render_or_compute(engine_bit(EngineId::Ccs2) | engine_bit(EngineId::Ccs3) | engine_bit(EngineId::Bcs1)) == EngineId::Ccs2);
  CHECK(first_render_or_compute(engine_bit(EngineId::Bcs0)) == EngineId::Count);
  CHECK(first_render_or_compute(0) == EngineId::Count);
}

// --- GT lists

void test_gt_lists() {
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  Xe2RegisterList list;
  Xe2WaTarget t{&bmg, Gt::Primary, kPrimaryEngines, true, false};
  Xe2WaBuild b = build_gt_list(t, list);
  CHECK(b.status == ListStatus::Ok);
  // 16025250150 (two registers), then the tunings: L3 cache, compression overfetch, partial-write overfetch, L2 overfetch, stateless
  // compression.
  CHECK(offsets(list) == std::set<uint32_t>({0xB0C8, 0xE7CC, 0xB158, 0x8828, 0xB108, 0xB104, 0x4148}));
  CHECK(b.matched == 6 && list.size() == 7);
  CHECK(list.entries()[0].offset == 0xB0C8 && list.entries()[1].offset == 0xE7CC);   // workarounds before tunings
  const Xe2SavedRegister* cc = list.find(0x8828);
  CHECK(cc && cc->clear == ((1u << 18) | (1u << 23)) && cc->set == (1u << 23) && cc->read_mask == cc->clear && cc->flags == kSaveMcr);
  const Xe2SavedRegister* l3 = list.find(0xB158);
  CHECK(l3 && l3->clear == 0x3FF && l3->set == 0x7F);

  // Without flat CCS (the firmware disabled it, 7.1 step 15) the two compression entries go.
  t.flat_ccs = false;
  CHECK(build_gt_list(t, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0xB0C8, 0xE7CC, 0xB158, 0xB108, 0x4148}));

  // The media GT of Battlemage (13.01): the two video-decode clock-gating workarounds at each vcs engine's base, the GuC interrupt
  // chicken bit, and the media stateless-compression tuning (the other media tunings start at 20.00).
  Xe2WaTarget m{&bmg, Gt::Media, kMediaEngines, true, false};
  b = build_gt_list(m, list);
  CHECK(b.status == ListStatus::Ok && b.matched == 6);
  CHECK(offsets(list) == std::set<uint32_t>({0x1C3F1C, 0x1C3F08, 0x1D3F1C, 0x1D3F08, 0xC50C, 0x4148}));
  const Xe2SavedRegister* v = list.find(0x1D3F1C);
  CHECK(v && v->set == 0x8 && v->flags == 0);

  // Lunar Lake media 20.00: the three video-decode workarounds (14019449301 still covers 20.00, 14017421178 adds base + 0x3f10), the
  // GuC interrupt chicken bit, and the media tunings that start at 20.00.
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  Xe2WaTarget lm{&lnl, Gt::Media, engine_bit(EngineId::Vcs0), true, false};
  CHECK(build_gt_list(lm, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x1C3F1C, 0x1C3F08, 0x1C3F10, 0xC50C, 0xB658, 0x82A8, 0xB608, 0xB604, 0x4148, 0xB654}));
  // Lunar Lake is integrated without flat CCS here: the "L2 overfetch - media" tuning needs it.
  lm.flat_ccs = false;
  CHECK(build_gt_list(lm, list).status == ListStatus::Ok);
  CHECK(list.find(0xB604) == nullptr && list.find(0xB608) != nullptr);
  // Lunar Lake primary (20.04): L3 RW flush all.
  Xe2WaTarget lp{&lnl, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_gt_list(lp, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0xB158, 0xB108, 0x4148, 0xB154}));

  // Panther Lake graphics 30.00 A0: 16028005424 and 14021871409; B0: only 16028005424.
  const Xe2Identity ptl_a = identity_of(0xB080, 3000, 3000, kStepA0, kStepA0);
  const Xe2Identity ptl_b = identity_of(0xB080, 3000, 3000, kStepB0, kStepB0);
  Xe2WaTarget pa{&ptl_a, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_gt_list(pa, list).status == ListStatus::Ok && list.find(0x9454) != nullptr && list.find(0xC50C) != nullptr);
  Xe2WaTarget pb{&ptl_b, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_gt_list(pb, list).status == ListStatus::Ok && list.find(0x9454) == nullptr && list.find(0xC50C) != nullptr);
  // Its media 30.00 A0: 14021486841 (RAMDFT) joins 16021865536 (IECPU) in the same register, merged into one entry.
  Xe2WaTarget pm{&ptl_a, Gt::Media, engine_bit(EngineId::Vcs0), false, false};
  CHECK(build_gt_list(pm, list).status == ListStatus::Ok);
  const Xe2SavedRegister* f10 = list.find(0x1C3F10);
  CHECK(f10 && f10->set == ((1u << 22) | (1u << 9)));

  // Nova Lake P 35.10, integrated: the STLB bank hash tuning and the 256-byte overfetch; at A0 also the four stepping workarounds.
  const Xe2Identity nvlp = identity_of(0xD750, 3510, 3500, kStepA0, 0);
  Xe2WaTarget n{&nvlp, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_gt_list(n, list).status == ListStatus::Ok);
  const Xe2SavedRegister* stlb = list.find(0x477C);   // 14026578760 (bit 13) merged with the bank hash field
  CHECK(stlb && stlb->set == ((1u << 13) | 0xC000000u) && stlb->clear == ((1u << 13) | 0xC000000u));
  const Xe2SavedRegister* sq2 = list.find(0xB104);    // the coherency workarounds merged with NONCOMPMEMRD256BOVRFETCHEN
  CHECK(sq2 && sq2->set == ((1u << 30) | (1u << 22) | (1u << 14)));
  CHECK(list.find(0x47F8) != nullptr && list.find(0x4788) != nullptr && list.find(0xC50C) != nullptr);

  // A target without an identity matches nothing.
  Xe2WaTarget none{};
  b = build_gt_list(none, list);
  CHECK(b.status == ListStatus::Ok && b.matched == 0 && list.size() == 0);
}

// --- engine lists

void test_engine_lists() {
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  Xe2RegisterList list;
  Xe2WaTarget t{&lnl, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_engine_list(t, EngineId::Rcs0, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x20E0, 0xE7C8, 0xE7CC, 0xE49C, 0x20D4, 0xE194, 0xE4C4, 0xE48C, 0xE4F0, 0x2050, 0xE530}));
  const Xe2SavedRegister* tsl = list.find(0xE4C4);    // 13012615864 and 16018610683 merged
  CHECK(tsl && tsl->set == ((1u << 6) | (1u << 11)) && tsl->flags == (kSaveMasked | kSaveMcr));
  const Xe2SavedRegister* udw = list.find(0xE7CC);    // 16018712365 and 14018471104
  CHECK(udw && udw->set == ((1u << 15) | (1u << 12)) && udw->flags == kSaveMcr);
  const Xe2SavedRegister* csfe = list.find(0x20D4);
  CHECK(csfe && csfe->set == 0xC000 && csfe->flags == kSaveMasked);
  CHECK(list.find(0xE5F4) == nullptr);                // 18041344222 needs discontiguous groups

  t.discontiguous_dss = true;
  CHECK(build_engine_list(t, EngineId::Rcs0, list).status == ListStatus::Ok && list.find(0xE5F4) != nullptr);
  t.discontiguous_dss = false;

  // ccs0 is not the first render or compute engine while rcs0 exists: only the per-engine entries.
  CHECK(build_engine_list(t, EngineId::Ccs0, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x1A0D4, 0x1A050}));
  // Without rcs0 the once-only entries move to ccs0.
  Xe2WaTarget no_rcs = t;
  no_rcs.engines = kPrimaryEngines & ~engine_bit(EngineId::Rcs0);
  CHECK(build_engine_list(no_rcs, EngineId::Ccs0, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0xE7C8, 0xE7CC, 0xE49C, 0x1A0D4, 0xE4C4, 0xE48C, 0xE4F0, 0x1A050}));
  CHECK(build_engine_list(no_rcs, EngineId::Ccs1, list).status == ListStatus::Ok && list.size() == 2);

  // The media GT of Lunar Lake (20.00): CSFE_CHICKEN1 (16021639441) and RING_PSMI_CTL (16023105232) at the engine's base.
  Xe2WaTarget m{&lnl, Gt::Media, kMediaEngines, false, false};
  CHECK(build_engine_list(m, EngineId::Vcs2, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x1D00D4, 0x1D0050}));

  // Nova Lake P 35.10 A0, rcs0: GHWSP tuning and TileY walk; the 35.10 A0 workarounds.
  const Xe2Identity nvlp = identity_of(0xD750, 3510, 3500, kStepA0, 0);
  Xe2WaTarget n{&nvlp, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_engine_list(n, EngineId::Rcs0, list).status == ListStatus::Ok);
  const Xe2SavedRegister* g = list.find(0x20D4);
  CHECK(g && g->set == (1u << 15));
  CHECK(list.find(0xE4CC) != nullptr && list.find(0xE7F0) != nullptr && list.find(0xE5F4) != nullptr && list.find(0x20E0) != nullptr);
  CHECK(list.find(0x2050) == nullptr);   // 16023105232 ends at 30.05

  // Failure: an engine of the other GT, an engine the fuses removed, an engine id out of range. The list is left empty.
  CHECK(build_engine_list(t, EngineId::Vcs0, list).status == ListStatus::BadEntry && list.size() == 0);
  CHECK(build_engine_list(t, EngineId::Ccs3, list).status == ListStatus::BadEntry && list.size() == 0);
  CHECK(build_engine_list(t, EngineId::Count, list).status == ListStatus::BadEntry && list.size() == 0);
}

// --- context lists

void test_context_lists() {
  Xe2RegisterList list;
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  Xe2WaTarget t{&lnl, Gt::Primary, kPrimaryEngines, false, false};
  Xe2WaBuild b = build_context_list(t, EngineClass::Render, list);
  CHECK(b.status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x7044, 0x83A8, 0x7010, 0x6204, 0x6208, 0x5588, 0x6210, 0x62A8}));
  const Xe2SavedRegister* pss = list.find(0x7044);
  CHECK(pss && pss->set == ((1u << 5) | (1u << 10)) && pss->flags == (kSaveMasked | kSaveMcr));
  CHECK(build_context_list(t, EngineClass::Compute, list).status == ListStatus::Ok && list.size() == 0);

  // Battlemage 20.01: the 20.01 rows of 14020756599 and 14021490052, 22021007897, and the VS hit tuning merged into FF_MODE.
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  Xe2WaTarget bt{&bmg, Gt::Primary, kPrimaryEngines, true, false};
  CHECK(build_context_list(bt, EngineClass::Render, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x7044, 0x83A8, 0x7010, 0x6204, 0x6208, 0x5588, 0x6210, 0x62A8, 0x7300}));
  const Xe2SavedRegister* ff = list.find(0x6210);
  CHECK(ff && ff->clear == 0x3F18000u && ff->set == 0x3F18000u && ff->flags == kSaveMcr);

  // Panther Lake 30.00 B0: TE patch control, TBIMR fast clip, 22021007897, 14024681466 and the windower tuning.
  const Xe2Identity ptl = identity_of(0xB080, 3000, 3000, kStepB0, kStepB0);
  Xe2WaTarget pt{&ptl, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_context_list(pt, EngineClass::Render, list).status == ListStatus::Ok);
  CHECK(offsets(list) == std::set<uint32_t>({0x6210, 0x6208, 0x7300, 0x731C}));
  const Xe2SavedRegister* c4 = list.find(0x7300);
  CHECK(c4 && c4->set == ((1u << 12) | (1u << 5)));
  // The media GT never matches a graphics row.
  Xe2WaTarget pm{&ptl, Gt::Media, kMediaEngines, false, false};
  CHECK(build_context_list(pm, EngineClass::Render, list).status == ListStatus::Ok && list.size() == 0);
}

// --- whitelists

void test_whitelists() {
  Xe2Whitelist wl;
  const Xe2Identity lnl_a = identity_of(0x64A0, 2004, 2000, kStepA0, 0);
  Xe2WaTarget t{&lnl_a, Gt::Primary, kPrimaryEngines, false, false};
  Xe2WaBuild b = build_whitelist(t, EngineId::Rcs0, wl);
  CHECK(b.status == ListStatus::Ok && b.matched == 3);
  CHECK(wl.size() == 6);
  CHECK(wl.entries()[0].offset == 0x23FC);   // register whitelist first, then the OA trigger entries
  CHECK(offsets(wl) == std::set<uint32_t>({0x23FC, 0x6210, 0x62A8, 0xDB1C, 0xDAFC, 0xDB00}));
  const Xe2WhitelistEntry* trg = find_entry(wl, 0xDB1C);
  CHECK(trg && trg->deny && trg->access == WhitelistAccess::ReadWrite && trg->range == WhitelistRange::One);
  const Xe2WhitelistEntry* head = find_entry(wl, 0xDB00);
  CHECK(head && head->deny && head->access == WhitelistAccess::ReadOnly && head->range == WhitelistRange::Four);
  const Xe2WhitelistEntry* ff = find_entry(wl, 0x6210);
  CHECK(ff && !ff->deny && ff->access == WhitelistAccess::ReadWrite);
  // The slot values (6.4): deny bit 30, access in 29:28, range in 1:0; empty slots point at RING_NOPID.
  CHECK(whitelist_value(*head) == (0xDB00u | (1u << 30) | (1u << 28) | 1u));
  CHECK(wl.slot_value(11, 0x2000) == 0x2000u + 0x94u);

  const Xe2Identity lnl_b = identity_of(0x64A0, 2004, 2000, kStepB0, 0);
  Xe2WaTarget tb{&lnl_b, Gt::Primary, kPrimaryEngines, false, false};
  CHECK(build_whitelist(tb, EngineId::Rcs0, wl).status == ListStatus::Ok && wl.size() == 5 && find_entry(wl, 0x23FC) == nullptr);
  // A compute engine: the OAG triggers only; a copy engine: nothing.
  CHECK(build_whitelist(tb, EngineId::Ccs1, wl).status == ListStatus::Ok && wl.size() == 3);
  CHECK(build_whitelist(tb, EngineId::Bcs0, wl).status == ListStatus::Ok && wl.size() == 0);

  // Media engines: the OAM triggers of the three units (SAG, SCMI 0, SCMI 1).
  Xe2WaTarget m{&lnl_b, Gt::Media, kMediaEngines, false, false};
  CHECK(build_whitelist(m, EngineId::Vecs0, wl).status == ListStatus::Ok && wl.size() == 9);
  CHECK(offsets(wl) == std::set<uint32_t>({0x3931D0, 0x39319C, 0x3931A0, 0x3941D0, 0x39419C, 0x3941A0, 0x3949D0, 0x39499C, 0x3949A0}));
  CHECK(build_whitelist(m, EngineId::Gsccs0, wl).status == ListStatus::Ok && wl.size() == 0);

  // Crescent Island 35.11: multi-queue classes read the queue timestamp; the MERT triggers on copy and compute.
  const Xe2Identity cri = identity_of(0x674C, 3511, 3503);
  const EngineMask cri_engines = engine_bit(EngineId::Bcs1) | engine_bit(EngineId::Ccs0);
  Xe2WaTarget c{&cri, Gt::Primary, cri_engines, true, false};
  CHECK(build_whitelist(c, EngineId::Bcs1, wl).status == ListStatus::Ok);
  CHECK(offsets(wl) == std::set<uint32_t>({0x3E04C0, 0x1453CC, 0x1453A8, 0x1453B0}));
  const Xe2WhitelistEntry* q = find_entry(wl, 0x3E04C0);
  CHECK(q && q->access == WhitelistAccess::ReadOnly && !q->deny);
  CHECK(build_whitelist(c, EngineId::Ccs0, wl).status == ListStatus::Ok && wl.size() == 7);
  CHECK(find_entry(wl, 0x1A4C0) != nullptr && find_entry(wl, 0xDB1C) != nullptr);

  // The OA sets themselves.
  CHECK(oa_trigger_entries(wa::OaTrigger::Oag).count == 3 && oa_trigger_entries(wa::OaTrigger::Oam).count == 9 &&
        oa_trigger_entries(wa::OaTrigger::Mert).count == 3 && oa_trigger_entries(wa::OaTrigger::None).count == 0);

  // Failure: an engine of the other GT; the list is left empty.
  CHECK(build_whitelist(t, EngineId::Vcs0, wl).status == ListStatus::BadEntry && wl.size() == 0);
}

// --- applying a built list (6.4) to the steering model

void test_apply_built_list() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Steering steering(mmio, time, 2001, 1301);
  dev.add_steering(0);
  dev.add_steering(0x380000);
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  Xe2RegisterList list;
  Xe2WaTarget t{&bmg, Gt::Primary, kPrimaryEngines, true, false};
  CHECK(build_gt_list(t, list).status == ListStatus::Ok);
  for (const Xe2SavedRegister& e : list.entries()) {
    if ((e.flags & kSaveMcr) != 0) dev.add_replicated(0, e.offset, {{0, 0}, {0, 1}, {1, 0}}, 0xFFFFFFFFu);
  }
  list.apply(mmio, steering, Gt::Primary);
  CHECK(list.verify(mmio, steering, Gt::Primary) == 0);
  uint32_t v = 0;
  CHECK(dev.instance_value(0xB0C8, 1, 0, &v) && v == 0x11111FFFu);   // the weights replaced, the low bits kept
  CHECK(dev.instance_value(0x8828, 0, 1, &v) && v == (0xFFFFFFFFu & ~(1u << 18)));
  CHECK(dev.protocol_errors() == 0);
}

}  // namespace

int main() {
  test_tables();
  test_discontiguous_dss();
  test_first_render_or_compute();
  test_gt_lists();
  test_engine_lists();
  test_context_lists();
  test_whitelists();
  test_apply_built_list();
  if (g_failed != 0) {
    printf("IntelXe2WorkaroundsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2WorkaroundsTest: all passed\n");
  return 0;
}

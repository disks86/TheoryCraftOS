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

// Host test of docs/Hardware/Intel/XeHPG.md 7.2, 7.3, 16 and XeHPG.Workarounds.md (IntelXeHpgWorkarounds.cpp and the generated tables):
// the shape of every generated rule, the lists of every device ID at several steppings on every GT and engine without a conflict, the
// expected entries of DG2 G10 / G11, early and later Meteor Lake and Arrow Lake (values worked out by hand from the companion), merging
// and its failure cases, the whitelist slots, applying the lists by MMIO through the memory-and-submission unit (exact values, the
// read-modify-write, multicast, read-back failures, a dead device, a well that does not wake) on DG2 and on both Meteor Lake GTs, the
// GuC save/restore list, and the user-space facts.
#include <stdio.h>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity discrete(uint16_t id, uint8_t revision = 8) {
  XeHpgIdentity out;
  if (identify(id, revision, nullptr, &out) != XeHpgStatus::Ok) printf("identify %04x failed\n", id);
  return out;
}

XeHpgIdentity integrated(xehpgtest::FakeXeHpgBar0& bar0, uint16_t id, uint32_t release, uint32_t revision) {
  bar0.configure_mtl(release, revision);
  XeHpgIdentity out;
  if (identify(id, 0, &bar0.regs, &out) != XeHpgStatus::Ok) printf("identify %04x failed\n", id);
  return out;
}

XeHpgTopology topology_of(const XeHpgIdentity& id, GtKind gt, uint32_t video_fuse = 0x00030005) {
  FuseRegisters f;
  f.vebox_vdbox = gt == GtKind::Media ? 0x00010005 : video_fuse;
  f.geometry_dss = id.dg2_class() ? 0xFFFFFFFF : 0xFF;
  f.compute_dss = f.geometry_dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 0x1;
  f.fuse4 = id.dg2_class() ? 0 : (1u << 4);
  XeHpgTopology t;
  if (decode_topology(id, gt, f, gt == GtKind::Media, &t) != XeHpgStatus::Ok) printf("decode_topology failed\n");
  return t;
}

XeHpgEngineList engines_of(const XeHpgTopology& t) {
  XeHpgEngineList list;
  if (list_engines(t, nullptr, &list) != XeHpgStatus::Ok) printf("list_engines failed\n");
  return list;
}

const XeHpgEngine& engine(const XeHpgEngineList& list, EngineClass c, uint32_t instance) {
  static XeHpgEngine none;
  const XeHpgEngine* e = list.find(c, instance);
  if (!e) printf("no engine %d/%u\n", static_cast<int>(c), instance);
  return e ? *e : none;
}

bool has(const WaRegisterList& list, uint32_t offset, uint32_t clear, uint32_t set) {
  const WaEntry* e = list.find(offset);
  return e && (e->clear & clear) == clear && (e->set & clear) == set;
}

void test_table_shape() {
  CHECK(kWaRuleCount == 73);
  uint32_t i915 = 0;
  for (const WaRule& r : kWaRules) {
    const WaCondition& c = r.when;
    CHECK(c.graphics_max != 0 || c.media_max != 0 || c.platform != kWaPlatformAny);   // every rule is bounded to this family
    CHECK(c.graphics_min <= c.graphics_max && c.media_min <= c.media_max);
    CHECK((r.set & ~r.clear) == 0 || r.list == WaList::Whitelist);
    if (r.reg_flags & kWaRegMasked) CHECK(r.clear <= 0xFFFF);
    CHECK((r.read_mask & ~r.clear) == 0);
    if ((r.reg_flags & kWaRegEngineBase) && r.list != WaList::Whitelist) CHECK(c.engine_classes != 0);
    if (r.list == WaList::Whitelist) CHECK(r.clear == 0 && (r.set & ~(3u << 28)) == 0);
    i915 += r.source == WaSource::I915;
  }
  CHECK(i915 == 28);
  CHECK(kDefaultContextHeaderCount == 50);
  CHECK(kDefaultContextHeaders[0].dwords == 11 && kDefaultContextHeaders[4].dwords == 69);
  uint32_t total = 0;
  for (const DefaultContextHeader& h : kDefaultContextHeaders) total += h.dwords;
  CHECK(total == 322);
  CHECK(kUserWorkaroundCount == 70);
}

// Every device, a spread of steppings, every GT and engine: the lists build with no conflict and fit.
void test_every_device_builds() {
  uint32_t lists = 0;
  for (const DeviceEntry& d : kDevices) {
    std::vector<XeHpgIdentity> ids;
    drivertest::FakeDriverTime time;
    xehpgtest::FakeXeHpgBar0 bar0(time);
    if (d.family == Family::Dg2 || d.family == Family::AtsM) {
      for (uint8_t rev : {0, 1, 4, 5, 8, 0x40}) ids.push_back(discrete(d.id, rev));
    } else {
      const uint32_t releases[2] = {d.family == Family::MeteorLake ? 70u : 71u, d.family == Family::MeteorLake ? 71u : 74u};
      for (uint32_t release : releases) {
        for (uint32_t rev : {0u, 1u, 4u, 8u}) ids.push_back(integrated(bar0, d.id, release, rev));
      }
    }
    for (const XeHpgIdentity& id : ids) {
      for (GtKind gt : {GtKind::Primary, GtKind::Media}) {
        if (gt == GtKind::Media && !id.mtl_class()) continue;
        const XeHpgTopology t = topology_of(id, gt);
        const XeHpgEngineList engines = engines_of(t);
        WaRegisterList list;
        CHECK(build_gt_workarounds(id, gt, engines, &list) == XeHpgStatus::Ok);
        ++lists;
        for (const XeHpgEngine& e : engines.view()) {
          CHECK(build_engine_workarounds(id, engines, e, &list) == XeHpgStatus::Ok);
          CHECK(list.size() >= kNonprivSlots);
          CHECK(build_context_workarounds(id, e, &list) == XeHpgStatus::Ok);
          lists += 2;
          for (uint32_t i = 1; i < list.size(); ++i) CHECK(list.entries()[i - 1].offset < list.entries()[i].offset);
        }
      }
    }
  }
  CHECK(lists > 500);
}

void test_dg2_lists() {
  const XeHpgIdentity g10 = discrete(0x56A0), g11 = discrete(0x5693);
  const XeHpgTopology t = topology_of(g10, GtKind::Primary);
  const XeHpgEngineList engines = engines_of(t);
  WaRegisterList gt;
  CHECK(build_gt_workarounds(g10, GtKind::Primary, engines, &gt) == XeHpgStatus::Ok);
  CHECK(has(gt, 0x9434, 1u << 17, 1u << 17));                     // 22010523718
  CHECK(has(gt, 0x9524, 1u << 28, 1u << 28));                     // 14011006942
  CHECK(has(gt, 0x9424, 1u << 1, 0));                             // 14015795083 (clear)
  CHECK(gt.find(0x9424)->read_mask == 2);                         // xe checks it on DG2
  CHECK(has(gt, 0xe90c, 3u << 29, 0));                            // 14014830051
  for (uint32_t r : {0xcf2cu, 0xcf30u, 0xcf34u, 0xcf38u}) CHECK(has(gt, r, 8, 8));   // 18018781329
  CHECK(has(gt, 0xcf54, 0x1004, 0x1004));                         // 1509235366
  CHECK(has(gt, 0xb0b4, 1u << 19, 1u << 19));                     // 14010648519 (i915)
  CHECK(has(gt, 0xb188, 8, 8) && has(gt, 0x8724, 1u << 30, 1u << 30));   // tunings
  // 14011060649: even VCS only (the fuses give VCS0 and VCS2).
  CHECK(has(gt, 0x1c0000 + 0x3f10, 1u << 22, 1u << 22));
  CHECK(has(gt, 0x1d0000 + 0x3f10, 1u << 22, 1u << 22));
  CHECK(gt.find(0x1c4000 + 0x3f10) == nullptr);
  CHECK(gt.find(0x1c0000 + 0x3f1c) == nullptr);                   // 16021867713 is media 13.00 only
  CHECK(gt.find(0x8718) == nullptr);                              // 22016670082 is 12.70+
  WaRegisterList gt11;
  CHECK(build_gt_workarounds(g11, GtKind::Primary, engines, &gt11) == XeHpgStatus::Ok);
  CHECK(gt11.find(0x9434) == nullptr && gt11.find(0x9524) == nullptr);

  WaRegisterList rcs;
  CHECK(build_engine_workarounds(g10, engines, engine(engines, EngineClass::Render, 0), &rcs) == XeHpgStatus::Ok);
  const WaEntry* debug = rcs.find(0x20ec);
  CHECK(debug && debug->reg_flags == kWaRegMasked && debug->masked_value() == 0x00020002);
  // LSC_CHICKEN_BIT_0_UDW merged from 22013037850, 18028616096, 22015475538 on G10.
  CHECK(has(rcs, 0xe7cc, (1u << 4) | (1u << 23) | (1u << 26), (1u << 4) | (1u << 23) | (1u << 26)));
  CHECK(has(rcs, 0xe18c, 0x201, 0x201));                          // SAMPLER_MODE: 1509727124 and the indirect state tuning
  CHECK(has(rcs, 0xe530, 0x60, 0x40));                            // RT_CTRL 512 stack IDs (i915 tuning)
  CHECK(has(rcs, 0xe5f0, 0x3808, 0x8));                           // HDC_CHICKEN0: flush control cleared, typed-write chaining off
  CHECK(rcs.find(0xe5f0)->read_mask == 0x3800);                   // 14015150844 is NOCHECK
  CHECK(rcs.find(0x2000 + 0x4d0)->set == 0x7304);                 // the i915 whitelist, read-write
  CHECK(rcs.find(0x2000 + 0x4d4)->set == 0x7010);
  for (uint32_t i = 2; i < kNonprivSlots; ++i) CHECK(rcs.find(0x2000 + 0x4d0 + 4 * i)->set == ((0x2000u + 0x94) | kNonprivReadOnly));
  WaRegisterList rcs11;
  CHECK(build_engine_workarounds(g11, engines, engine(engines, EngineClass::Render, 0), &rcs11) == XeHpgStatus::Ok);
  // G11: MAXREQS_PER_BANK = 2 (bits 7:5) joins the same register; CACHE_MODE_SS prefetch enable is write-only.
  CHECK(has(rcs11, 0xe7cc, 0xE0, 0x40));
  CHECK(has(rcs11, 0xe420, 8, 8) && rcs11.find(0xe420)->read_mask == 0);
  CHECK(has(rcs11, 0xe7c8, (1u << 30) | (1u << 15), (1u << 30) | (1u << 15)));

  // CCS0: "first render or compute" rules stay on RCS0; the context-timestamp whitelist (not the render class, 12.00-12.60).
  WaRegisterList ccs;
  CHECK(build_engine_workarounds(g10, engines, engine(engines, EngineClass::Compute, 0), &ccs) == XeHpgStatus::Ok);
  CHECK(ccs.find(0xe7cc) == nullptr && ccs.find(0xe530) == nullptr);
  CHECK(ccs.find(0x1a000 + 0x4d0)->set == ((0x1a000u + 0x3a8) | kNonprivReadOnly));
  CHECK(ccs.size() == kNonprivSlots);
  // BCS0: round-robin blitter scheduling (16018031267, i915).
  WaRegisterList bcs;
  CHECK(build_engine_workarounds(g10, engines, engine(engines, EngineClass::Copy, 0), &bcs) == XeHpgStatus::Ok);
  const WaEntry* eco = bcs.find(0x22000 + 0x1d0);
  CHECK(eco && eco->masked_value() == 0x18000800);

  WaRegisterList ctx;
  CHECK(build_context_workarounds(g10, engine(engines, EngineClass::Render, 0), &ctx) == XeHpgStatus::Ok);
  CHECK(has(ctx, 0x7044, 0x20, 0x20) && has(ctx, 0x731c, 0x4000, 0x4000) && has(ctx, 0x703c, 0x20, 0x20) && has(ctx, 0x7004, 0x800, 0x800));
  CHECK(ctx.find(0x83a4)->masked_value() == 0xFFFF4000);         // 14014947963
  CHECK(has(ctx, 0xb158, 0x3FF, 0x7F));                           // L3 tuning
  CHECK(has(ctx, 0x6604, 0xFF0000, 0x40000) && ctx.find(0x6604)->read_mask == 0);
  CHECK(has(ctx, 0x6208, 0x20, 0x20));
  CHECK(ctx.find(0x26c0) == nullptr);                             // DG2: DRAW_WATERMARK from the indirect context batch instead
  WaRegisterList bctx;
  CHECK(build_context_workarounds(g10, engine(engines, EngineClass::Copy, 0), &bctx) == XeHpgStatus::Ok);
  CHECK(has(bctx, 0x22204, 0x7E7E, (1u << 9) | (1u << 1)));       // BLIT_CCTL, uncached MOCS 1
  CHECK(bctx.find(0x7044) == nullptr);                            // 14019877138 is render only
  CHECK(bctx.find(0x731c) != nullptr);                            // a context rule without a class: every class
}

void test_mtl_lists() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity a0 = integrated(bar0, 0x7D55, 70, 0);
  const XeHpgIdentity b0 = integrated(bar0, 0x7D55, 70, 4);
  const XeHpgIdentity arl = integrated(bar0, 0x7D51, 74, 0);
  const XeHpgTopology pt = topology_of(a0, GtKind::Primary), mt = topology_of(a0, GtKind::Media);
  const XeHpgEngineList pe = engines_of(pt), me = engines_of(mt);

  WaRegisterList early, later, media;
  CHECK(build_gt_workarounds(a0, GtKind::Primary, pe, &early) == XeHpgStatus::Ok);
  CHECK(build_gt_workarounds(b0, GtKind::Primary, pe, &later) == XeHpgStatus::Ok);
  CHECK(has(early, 0x9424, 2, 0) && early.find(0x9424)->read_mask == 0);   // early MTL, i915: no read-back
  CHECK(later.find(0x9424) == nullptr && later.find(0xe90c) == nullptr);
  CHECK(has(later, 0xcf2c, 8, 8) && has(later, 0xcf30, 8, 8));
  CHECK(has(later, 0x8718, 1u << 23, 1u << 23) && (later.find(0x8718)->reg_flags & kWaRegMcr));
  CHECK(later.find(0xb0b4) == nullptr);                           // DG2 only
  CHECK(build_gt_workarounds(a0, GtKind::Media, me, &media) == XeHpgStatus::Ok);
  CHECK(has(media, 0x8718, 1u << 23, 1u << 23) && media.find(0x8718)->reg_flags == 0);   // XELPMP_SQCNT1
  CHECK(has(media, 0xcf30, 8, 8) && has(media, 0xcf34, 8, 8));    // 14018778641, 14018575942
  CHECK(has(media, 0x1c0000 + 0x3f1c, 8, 8) && has(media, 0x1d0000 + 0x3f1c, 8, 8));   // 16021867713, every VCS
  CHECK(media.find(0x9424) == nullptr && media.find(0xcf2c) == nullptr);   // graphics rules stay on the primary GT
  CHECK(media.size() == 5);

  WaRegisterList rcs_a0, rcs_b0, rcs_arl;
  const XeHpgEngine& rcs = engine(pe, EngineClass::Render, 0);
  CHECK(build_engine_workarounds(a0, pe, rcs, &rcs_a0) == XeHpgStatus::Ok);
  CHECK(build_engine_workarounds(b0, pe, rcs, &rcs_b0) == XeHpgStatus::Ok);
  CHECK(build_engine_workarounds(arl, pe, rcs, &rcs_arl) == XeHpgStatus::Ok);
  CHECK(has(rcs_a0, 0xe18c, 0x209, 0x209));                       // SAMPLER_MODE: out-of-order off, EBB, indirect state
  CHECK(has(rcs_a0, 0xe4f4, 0x8002, 0x8002));                     // 22012856258 (12.70 A0) and 14020495402
  CHECK(has(rcs_b0, 0xe18c, 0x1, 0x1) && !has(rcs_b0, 0xe18c, 0x200, 0x200));
  CHECK(has(rcs_b0, 0xe49c, 0x200, 0x200));                       // 14017856879
  CHECK(has(rcs_b0, 0xe5f0, 8, 8));                               // 14015150844 on 12.70-12.71
  CHECK(!has(rcs_arl, 0xe5f0, 8, 8));                             // ... not on 12.74
  CHECK(rcs_b0.find(0x2000 + 0x4d0)->set == 0x7304);
  WaRegisterList ctx_a0, ctx_b0, ctx_arl;
  CHECK(build_context_workarounds(a0, rcs, &ctx_a0) == XeHpgStatus::Ok);
  CHECK(build_context_workarounds(b0, rcs, &ctx_b0) == XeHpgStatus::Ok);
  CHECK(build_context_workarounds(arl, rcs, &ctx_arl) == XeHpgStatus::Ok);
  CHECK(ctx_a0.find(0x26c0) == nullptr && has(ctx_a0, 0x62a8, 0x20, 0x20) && has(ctx_a0, 0x731c, 0x4000, 0x4000));
  CHECK(has(ctx_b0, 0x26c0, 0x3FF, 0x3FF) && ctx_b0.find(0x62a8) == nullptr && ctx_b0.find(0x731c) == nullptr);
  CHECK(has(ctx_arl, 0x26c0, 0x3FF, 0x3FF));
  CHECK(has(ctx_b0, 0x6208, 0x20, 0x20) && has(ctx_b0, 0x7044, 0x20, 0x20) && has(ctx_b0, 0x7004, 0x800, 0x800));
  WaRegisterList bctx;
  CHECK(build_context_workarounds(b0, engine(pe, EngineClass::Copy, 0), &bctx) == XeHpgStatus::Ok);
  CHECK(has(bctx, 0x22204, 0x7E7E, (9u << 9) | (9u << 1)));       // uncached MOCS 9
  WaRegisterList bcs_arl;
  CHECK(build_engine_workarounds(arl, pe, engine(pe, EngineClass::Copy, 0), &bcs_arl) == XeHpgStatus::Ok);
  CHECK(bcs_arl.find(0x221d0) == nullptr);                        // 16018031267 ends at 12.71
  // The media GT's engines: no whitelist entries but the unused slots; the GSC engine likewise.
  WaRegisterList vcs;
  CHECK(build_engine_workarounds(a0, me, engine(me, EngineClass::Video, 0), &vcs) == XeHpgStatus::Ok);
  CHECK(vcs.size() == kNonprivSlots);
  CHECK(vcs.find(0x1c0000 + 0x4d0)->set == ((0x1c0000u + 0x94) | kNonprivReadOnly));
}

void test_list_rules() {
  WaRegisterList list;
  WaEntry a{0x100, 0x3, 0x1, 0x3, 0};
  CHECK(list.add(a) == XeHpgStatus::Ok);
  CHECK(list.add(WaEntry{0x100, 0xC, 0x8, 0xC, 0}) == XeHpgStatus::Ok);       // disjoint bits merge
  CHECK(list.size() == 1 && list.find(0x100)->clear == 0xF && list.find(0x100)->set == 0x9 && list.find(0x100)->read_mask == 0xF);
  CHECK(list.add(WaEntry{0x100, 0x1, 0x1, 0x1, 0}) == XeHpgStatus::Ok);       // the same value again
  CHECK(list.add(WaEntry{0x100, 0x1, 0x0, 0x1, 0}) == XeHpgStatus::Invalid);  // bit 0 wanted 0 and 1
  CHECK(list.find(0x100)->set == 0x9);                                        // unchanged by the refused entry
  CHECK(list.add(WaEntry{0x100, 0x10, 0x10, 0, kWaRegMasked}) == XeHpgStatus::Invalid);   // masked and plain
  CHECK(list.add(WaEntry{0x200, 0x1, 0x2, 0, 0}) == XeHpgStatus::BadArgument);            // set outside clear
  CHECK(list.add(WaEntry{0x200, 0x10000, 0x10000, 0, kWaRegMasked}) == XeHpgStatus::BadArgument);
  CHECK(list.add(WaEntry{0x200, 0x1, 0x1, 0, kWaRegEngineBase}) == XeHpgStatus::BadArgument);
  CHECK(list.add(WaEntry{0x50, 1, 1, 1, 0}) == XeHpgStatus::Ok);
  CHECK(list.entries()[0].offset == 0x50 && list.entries()[1].offset == 0x100);
  WaRegisterList full;
  for (uint32_t i = 0; i < WaRegisterList::kCapacity; ++i) CHECK(full.add(WaEntry{4 * (WaRegisterList::kCapacity - i), 1, 1, 1, 0}) == XeHpgStatus::Ok);
  CHECK(full.add(WaEntry{0x1000, 1, 1, 1, 0}) == XeHpgStatus::NoSpace);
  CHECK(full.add(WaEntry{4, 2, 2, 2, 0}) == XeHpgStatus::Ok);                 // a merge still fits
  for (uint32_t i = 1; i < full.size(); ++i) CHECK(full.entries()[i - 1].offset < full.entries()[i].offset);
  CHECK(build_gt_workarounds(XeHpgIdentity{}, GtKind::Primary, XeHpgEngineList{}, &list) == XeHpgStatus::BadArgument);
  CHECK(build_gt_workarounds(discrete(0x56A0), GtKind::Media, XeHpgEngineList{}, &list) == XeHpgStatus::BadArgument);
  CHECK(nonpriv_slot(0x1a3a8, kNonprivReadOnly) == 0x1001a3a8 && nonpriv_slot(0x7307, kNonprivReadWrite) == 0x7304);
}

void test_apply_dg2() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = discrete(0x56A0);
  const XeHpgTopology t = topology_of(id, GtKind::Primary);
  const XeHpgEngineList engines = engines_of(t);
  xehpgtest::GtRig rig(bar0, time, id, false, steer_topology(t, true));
  WaRegisterList gt;
  CHECK(build_gt_workarounds(id, GtKind::Primary, engines, &gt) == XeHpgStatus::Ok);
  bar0.regs.poke(0x9434, 0x1);            // bits the workaround does not own are kept
  bar0.regs.poke(0x9424, 0x3);
  bar0.regs.poke(0xe90c, 0x60000005);
  WaApplyResult r;
  CHECK(apply_workarounds(id, GtKind::Primary, gt, rig.uncore, rig.mcr, &r) == XeHpgStatus::Ok);
  CHECK(r.written == gt.size() && r.verified == gt.size());
  CHECK(bar0.regs.peek(0x9434) == 0x20001);
  CHECK(bar0.regs.peek(0x9424) == 0x1);
  CHECK(bar0.regs.peek(0xe90c) == 0x5);
  CHECK(bar0.regs.peek(0x1c3f10) == (1u << 22) && bar0.regs.peek(0x1d3f10) == (1u << 22));
  CHECK(bar0.regs.writes_to(0x1c7f10).empty());   // VCS1 (0x1c4000) not touched
  CHECK(bar0.regs.peek(0xcf54) == 0x1004);
  // The engine list of RCS0 with its masked registers and whitelist.
  WaRegisterList rcs;
  CHECK(build_engine_workarounds(id, engines, engine(engines, EngineClass::Render, 0), &rcs) == XeHpgStatus::Ok);
  CHECK(apply_workarounds(id, GtKind::Primary, rcs, rig.uncore, rig.mcr, &r) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(0x20ec).back() == 0x00020002);
  CHECK(bar0.regs.writes_to(0xe18c).back() == 0x02010201);
  CHECK(bar0.regs.peek(0x24d0) == 0x7304 && bar0.regs.peek(0x24dc) == (0x2094u | kNonprivReadOnly));
  // A register that does not keep the value: Invalid, naming it.
  bar0.regs.poke(0xcf54, 0);
  bar0.regs.define(0xcf54).read_only();
  CHECK(apply_workarounds(id, GtKind::Primary, gt, rig.uncore, rig.mcr, &r) == XeHpgStatus::Invalid);
  CHECK(r.failed_offset == 0xcf54);
  // A dead device.
  bar0.regs.set_dead(true);
  CHECK(apply_workarounds(id, GtKind::Primary, gt, rig.uncore, rig.mcr, &r) != XeHpgStatus::Ok);
  bar0.regs.set_dead(false);
  CHECK(apply_workarounds(id, GtKind::Media, gt, rig.uncore, rig.mcr, &r) == XeHpgStatus::BadArgument);
}

void test_apply_dead_source() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = discrete(0x56A0);
  const XeHpgTopology t = topology_of(id, GtKind::Primary);
  xehpgtest::GtRig rig(bar0, time, id, false, steer_topology(t, true));
  WaRegisterList list;
  CHECK(list.add(WaEntry{0x9434, 1u << 17, 1u << 17, 1u << 17, 0}) == XeHpgStatus::Ok);
  bar0.regs.poke(0x9434, 0xFFFFFFFF);
  WaApplyResult r;
  CHECK(apply_workarounds(id, GtKind::Primary, list, rig.uncore, rig.mcr, &r) == XeHpgStatus::Dead);
  CHECK(r.failed_offset == 0x9434 && r.written == 0);
  CHECK(bar0.regs.writes_to(0x9434).empty());
  CHECK(bar0.regs.violations().empty());
}

// A well that never acknowledges, from a cold start: the read fails and nothing is written.
void test_apply_no_wake() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  bar0.deaf.insert(0x130044);
  const XeHpgIdentity id = discrete(0x56A0);
  const XeHpgTopology t = topology_of(id, GtKind::Primary);
  xehpgtest::GtRig rig(bar0, time, id, false, steer_topology(t, true));
  WaRegisterList gam;
  CHECK(gam.add(WaEntry{0x9434, 1u << 17, 1u << 17, 1u << 17, 0}) == XeHpgStatus::Ok);
  WaApplyResult r;
  CHECK(apply_workarounds(id, GtKind::Primary, gam, rig.uncore, rig.mcr, &r) == XeHpgStatus::NoWake);
  CHECK(r.failed_offset == 0x9434 && r.written == 0);
  CHECK(bar0.regs.writes_to(0x9434).empty());
}

void test_apply_mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity id = integrated(bar0, 0x7D55, 70, 4);
  const XeHpgTopology pt = topology_of(id, GtKind::Primary), mt = topology_of(id, GtKind::Media);
  const XeHpgEngineList pe = engines_of(pt), me = engines_of(mt);
  {
    xehpgtest::GtRig primary(bar0, time, id, false, steer_topology(pt, true));
    WaRegisterList gt;
    CHECK(build_gt_workarounds(id, GtKind::Primary, pe, &gt) == XeHpgStatus::Ok);
    WaApplyResult r;
    CHECK(apply_workarounds(id, GtKind::Primary, gt, primary.uncore, primary.mcr, &r) == XeHpgStatus::Ok);
    CHECK(bar0.regs.peek(0x8718) == (1u << 23) && bar0.regs.peek(0xcf2c) == 8 && bar0.regs.peek(0xcf30) == 8);
    CHECK(bar0.regs.writes_to(0xfd4).size() > 0);      // the 12.70 steering selector was used for the replicated registers
    CHECK(bar0.regs.peek(xehpgtest::kMedia + 0x8718) == 0);
  }
  {
    xehpgtest::GtRig media(bar0, time, id, true, steer_topology(mt, true), {0x05, 0x01});
    WaRegisterList gt;
    CHECK(build_gt_workarounds(id, GtKind::Media, me, &gt) == XeHpgStatus::Ok);
    WaApplyResult r;
    CHECK(apply_workarounds(id, GtKind::Media, gt, media.uncore, media.mcr, &r) == XeHpgStatus::Ok);
    CHECK(bar0.regs.peek(xehpgtest::kMedia + 0x8718) == (1u << 23));
    CHECK(bar0.regs.peek(xehpgtest::kMedia + 0xcf30) == 8 && bar0.regs.peek(xehpgtest::kMedia + 0xcf34) == 8);
    CHECK(bar0.regs.peek(0x1c3f1c) == 8 && bar0.regs.peek(0x1d3f1c) == 8);   // engine registers are not moved by 0x380000
    CHECK(bar0.regs.peek(xehpgtest::kMedia + 0x1c3f1c) == 0);
  }
}

void test_guc_list() {
  const XeHpgIdentity id = discrete(0x56A0);
  const XeHpgTopology t = topology_of(id, GtKind::Primary);
  const XeHpgEngineList engines = engines_of(t);
  WaRegisterList rcs;
  CHECK(build_engine_workarounds(id, engines, engine(engines, EngineClass::Render, 0), &rcs) == XeHpgStatus::Ok);
  WaGucRegister small[2];
  CHECK(guc_save_restore_list(id, t, rcs, ArrayView<WaGucRegister>(small, 2)) == rcs.size());
  CHECK(small[0].offset == 0);   // nothing written into a short list
  std::vector<WaGucRegister> out(rcs.size());
  CHECK(guc_save_restore_list(id, t, rcs, ArrayView<WaGucRegister>(out.data(), out.size())) == rcs.size());
  bool saw_debug = false, saw_lsc = false;
  for (const WaGucRegister& r : out) {
    if (r.offset == 0x20ec) {
      saw_debug = true;
      CHECK(r.masked && !r.steered);
    }
    if (r.offset == 0xe7cc) {   // a DSS register (0xde80-0xe8ff): steered to the first DSS (group 0, instance 0)
      saw_lsc = true;
      CHECK(!r.masked && r.steered && r.group == 0 && r.instance == 0);
    }
  }
  CHECK(saw_debug && saw_lsc);
}

void test_user_workarounds() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity g10 = discrete(0x56A0), atsm = discrete(0x56C1);
  const XeHpgIdentity mtl_u = integrated(bar0, 0x7D45, 70, 4);
  const XeHpgIdentity arl_u = integrated(bar0, 0x7D41, 74, 4), arl_h = integrated(bar0, 0x7D51, 74, 4);
  CHECK(mesa_platform(g10) == kMesaDg2G10 && mesa_platform(atsm) == kMesaAtsmG11);
  CHECK(mesa_platform(mtl_u) == kMesaMtlU && mesa_platform(arl_u) == kMesaArlU && mesa_platform(arl_h) == kMesaArlH);
  CHECK(mesa_platform(XeHpgIdentity{}) == 0);
  const UserWorkaround* lsc = find_user_workaround(14012437816);
  CHECK(lsc && lsc->arl_u_early_only && user_workaround_applies(*lsc, g10) && !user_workaround_applies(*lsc, arl_u));
  const UserWorkaround* depth = find_user_workaround(22019225126);
  CHECK(depth && user_workaround_applies(*depth, mtl_u) && user_workaround_applies(*depth, arl_h) && !user_workaround_applies(*depth, g10));
  const UserWorkaround* plain = find_user_workaround(1509820217);
  CHECK(plain && plain->action[0] == '\0' && user_workaround_applies(*plain, arl_u) && !plain->arl_u_early_only);
  CHECK(find_user_workaround(1) == nullptr);
}

}  // namespace

int main() {
  test_table_shape();
  test_every_device_builds();
  test_dg2_lists();
  test_mtl_lists();
  test_list_rules();
  test_apply_dg2();
  test_apply_dead_source();
  test_apply_no_wake();
  test_apply_mtl();
  test_guc_list();
  test_user_workarounds();
  if (g_failed) {
    printf("IntelXeHpgWorkaroundsTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgWorkaroundsTest: all passed\n");
  return 0;
}

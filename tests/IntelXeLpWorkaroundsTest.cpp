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

// The workarounds and the whitelist of docs/Hardware/Intel/Gen12XeLP.md section 16 (16.1 to 16.4), against the GT model.
#include <stdio.h>
#include <string.h>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::EngineClass;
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

static constexpr uint32_t kRender = 0x2000, kBlitter = 0x22000, kVcs0 = 0x1c0000, kVcs2 = 0x1d0000;

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

static XeLpTopology topology(uint8_t dss, uint8_t video) {
  XeLpTopology t;
  t.slice_mask = 1, t.dss_mask = dss, t.eus_per_dss = 16, t.eu_mask = 0xFFFF, t.video = video, t.video_enhance = 1;
  return t;
}

static void test_list() {
  XeLpWorkaroundList list;
  XeLpWorkaround a;
  a.offset = 0x7304, a.set = 1u << 9, a.verify = 1u << 9;
  XeLpWorkaround b;
  b.offset = 0x7304, b.clear = 1u << 12, b.verify = 1u << 12;
  CHECK(list.add(a) && list.add(b) && list.count() == 1);
  const XeLpWorkaround* m = list.find(0x7304);
  CHECK(m && m->set == (1u << 9) && m->clear == (1u << 12) && m->write_value() == (((1u << 9 | 1u << 12) << 16) | (1u << 9)));
  // Contradiction: clearing a bit another entry sets.
  XeLpWorkaround c;
  c.offset = 0x7304, c.clear = 1u << 9;
  CHECK(!list.add(c) && list.find(0x7304)->set == (1u << 9));
  // A masked entry above bit 15.
  XeLpWorkaround d;
  d.offset = 0x7000, d.set = 1u << 16;
  CHECK(!list.add(d));
  // Different kinds of one register.
  XeLpWorkaround e;
  e.offset = 0x7304, e.kind = WaKind::ReadModifyWrite, e.set = 1;
  CHECK(!list.add(e));
  // Full.
  XeLpWorkaroundList full;
  for (uint32_t i = 0; i < XeLpWorkaroundList::kCapacity; ++i) {
    XeLpWorkaround w;
    w.offset = 0x100 + 4 * i, w.set = 1;
    CHECK(full.add(w));
  }
  XeLpWorkaround one_more;
  one_more.offset = 0x900, one_more.set = 1;
  CHECK(!full.add(one_more) && full.count() == XeLpWorkaroundList::kCapacity);
}

static void test_gt_lists() {
  // Tiger Lake with VCS0 and VCS2: both even boxes get Wa_14011060649; no DG1 entries.
  XeLpWorkaroundList list;
  CHECK(gt_workarounds(id_of(0x9a49), topology(0x3f, 0x5), &list));
  CHECK(list.count() == 4);
  CHECK(list.find(kVcs0 + 0x3f10) && list.find(kVcs0 + 0x3f10)->set == (1u << 22));
  CHECK(list.find(kVcs2 + 0x3f10) && list.find(0x9550)->steered && list.find(0x9550)->set == (1u << 9));
  CHECK(list.find(0x9424)->clear == 2u && list.find(0x9424)->verify == 0);
  CHECK(!list.find(0x9528) && !list.find(0x94e4));
  // VCS0 fused off: only VCS2.
  CHECK(gt_workarounds(id_of(0x9a49), topology(0x3f, 0x4), &list) && !list.find(kVcs0 + 0x3f10) && list.find(kVcs2 + 0x3f10));
  // DG1: the two clock-gate entries.
  CHECK(gt_workarounds(id_of(0x4905), topology(0x3f, 0x5), &list) && list.count() == 6);
  CHECK(list.find(0x9528)->steered && list.find(0x9528)->set == (1u << 9) && list.find(0x94e4)->set == (1u << 19));
  CHECK(!gt_workarounds(XeLpIdentity{}, topology(1, 1), &list) && !gt_workarounds(id_of(0x9a49), topology(1, 1), nullptr));
}

static void test_engine_lists() {
  XeLpWorkaroundList list;
  // Every engine: CMD_CCTL with the uncached index 3 << 1 in read (6:0) and write (13:7).
  CHECK(engine_workarounds(id_of(0x9a49), EngineClass::Copy, kBlitter, 3, &list) && list.count() == 1);
  const XeLpWorkaround* cctl = list.find(kBlitter + 0xc4);
  CHECK(cctl && cctl->kind == WaKind::Masked && cctl->write_value() == ((0x3FFFu << 16) | 6u | (6u << 7)));
  // Render on Tiger Lake.
  CHECK(engine_workarounds(id_of(0x9a49), EngineClass::Render, kRender, 3, &list));
  CHECK(list.find(0xb004)->kind == WaKind::ReadModifyWrite && list.find(0xb004)->clear == (1u << 7));
  CHECK(list.find(0xe18c)->set == (1u | (1u << 15)) && list.find(0xe18c)->steered);
  CHECK(list.find(0x20ec)->set == 2u && list.find(0xe4f4)->set == ((1u << 14) | (1u << 8)) && list.find(0xe48c)->set == (1u << 9));
  CHECK(list.find(0x20a0)->set == (1u << 19) && list.find(0x2050)->set == ((1u << 7) | (1u << 12)) && list.find(0x20e0)->set == (1u << 14));
  CHECK(list.count() == 9);
  // DG1: no push-constant hold, no TDL push, no PSMI; uncached 1.
  CHECK(engine_workarounds(id_of(0x4905), EngineClass::Render, kRender, 1, &list));
  CHECK(list.find(0xe4f4)->set == (1u << 14) && !list.find(0xe48c) && !list.find(0x2050));
  CHECK(list.find(kRender + 0xc4)->write_value() == ((0x3FFFu << 16) | 2u | (2u << 7)));
  // PSMI: TGL, RKL and the Alder Lake P family, not Alder Lake S or Raptor Lake S.
  CHECK(engine_workarounds(id_of(0x4c8a), EngineClass::Render, kRender, 3, &list) && list.find(0x2050));
  CHECK(engine_workarounds(id_of(0x46a6), EngineClass::Render, kRender, 3, &list) && list.find(0x2050));
  CHECK(engine_workarounds(id_of(0xa7a0), EngineClass::Render, kRender, 3, &list) && list.find(0x2050));
  CHECK(engine_workarounds(id_of(0x4680), EngineClass::Render, kRender, 3, &list) && !list.find(0x2050));
  CHECK(engine_workarounds(id_of(0xa780), EngineClass::Render, kRender, 3, &list) && !list.find(0x2050));
  CHECK(!engine_workarounds(id_of(0x9a49), EngineClass::Render, kRender, 64, &list));
}

static void test_context_lists() {
  XeLpWorkaroundList list;
  CHECK(context_workarounds(id_of(0x9a49), EngineClass::Copy, kBlitter, 3, &list) && list.count() == 1);
  const XeLpWorkaround* blit = list.find(kBlitter + 0x204);
  CHECK(blit && blit->kind == WaKind::ReadModifyWrite && blit->clear == 0x7F7Fu && blit->set == (6u | (6u << 8)));
  CHECK(context_workarounds(id_of(0x9a49), EngineClass::Render, kRender, 3, &list) && list.count() == 6);
  CHECK(list.find(0x7304)->write_value() == ((1u << 9) << 16 | (1u << 9)));
  CHECK(list.find(0x2580)->write_value() == ((6u << 16) | 2u));
  CHECK(list.find(0x6604)->kind == WaKind::Write && list.find(0x6604)->write_value() == ((224u << 24) | (4u << 16)) && list.find(0x6604)->verify == 0);
  CHECK(list.find(0x7018)->set == (1u << 13) && list.find(0x7300)->set == (1u << 6) && list.find(0x5584)->set == (1u << 5));
  // DG1: COMMON_SLICE_CHICKEN3 also clears bit 12, HIZ_CHICKEN bit 14 only, no COMMON_SLICE_CHICKEN4.
  CHECK(context_workarounds(id_of(0x4905), EngineClass::Render, kRender, 1, &list));
  CHECK(list.find(0x7304)->write_value() == ((((1u << 9) | (1u << 12)) << 16) | (1u << 9)));
  CHECK(list.find(0x7018)->set == (1u << 14) && !list.find(0x7300));
  CHECK(context_workarounds(id_of(0x9a49), EngineClass::Video, kVcs0, 3, &list) && list.count() == 0);
}

static void test_apply() {
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  // DSS 1 and 2 present (DSS 0 fused): reads must come from DSS 1.
  gt.steered(0x9550, 0x06, false, 0x10);
  gt.masked(0x20ec);
  gt.plain(kVcs0 + 0x3f10, 0x3);
  gt.plain(kVcs2 + 0x3f10, 0x0);
  gt.plain(0x9424, 0x3);
  XeLpTopology topo = topology(0x06, 0x5);
  hardware::intel_mem::IntelMemMcr mcr(gt.rig.uncore, topo.steering());
  CHECK(apply_gt_workarounds(gt.rig.uncore, mcr, id_of(0x9a49), topo) == MemStatus::Ok);
  // The default steering: DSS 1, multicast kept.
  CHECK(gt.regs.peek(0xfdc) == (0x80000000u | (1u << 24)));
  CHECK(gt.regs.peek(kVcs0 + 0x3f10) == (0x3u | (1u << 22)) && gt.regs.peek(kVcs2 + 0x3f10) == (1u << 22));
  CHECK(gt.regs.peek(0x9424) == 0x1);
  CHECK(gt.copy(0x9550, 1) == (0x10u | (1u << 9)) && gt.copy(0x9550, 2) == (0x10u | (1u << 9)) && gt.copy(0x9550, 0) == 0);
  CHECK(gt.copy_reads(0x9550, 1) > 0 && gt.copy_reads(0x9550, 0) == 0);
  CHECK(gt.regs.violations().empty());
  // Wa_14015795083 is not verified: a locked MISCCPCTL does not fail the list.
  {
    drivertest::FakeIntelXeLpGt g2(Platform::TigerLake);
    g2.steered(0x9550, 0x01, false);
    g2.locked(0x9424, 0x3);
    XeLpTopology t2 = topology(0x01, 0x1);
    hardware::intel_mem::IntelMemMcr m2(g2.rig.uncore, t2.steering());
    CHECK(apply_gt_workarounds(g2.rig.uncore, m2, id_of(0x9a49), t2) == MemStatus::Ok && g2.regs.peek(0x9424) == 0x3);
    // A verified register that does not take its value.
    g2.locked(kVcs0 + 0x3f10, 0);
    CHECK(apply_gt_workarounds(g2.rig.uncore, m2, id_of(0x9a49), t2) == MemStatus::Invalid);
  }
  // Engine list for the render engine, applied and verified (masked registers keep the other bits).
  {
    drivertest::FakeIntelXeLpGt g3(Platform::TigerLake);
    const uint32_t masked_regs[] = {kRender + 0xc4, 0x20ec, 0x2050, 0x20e0};
    for (uint32_t r : masked_regs) g3.masked(r, 0x0001);
    g3.steered(0xe18c, 0x3f, true, 0x0040);
    g3.steered(0xe4f4, 0x3f, true);
    g3.steered(0xe48c, 0x3f, true);
    g3.plain(0xb004, 0xff);
    g3.plain(0x20a0, 0x1);
    XeLpTopology t3 = topology(0x3f, 0x5);
    hardware::intel_mem::IntelMemMcr m3(g3.rig.uncore, t3.steering());
    CHECK(m3.start() == MemStatus::Ok);
    XeLpWorkaroundList list;
    CHECK(engine_workarounds(id_of(0x9a49), EngineClass::Render, kRender, 3, &list));
    uint32_t failed = 99;
    CHECK(apply_workarounds(g3.rig.uncore, &m3, list, &failed) == MemStatus::Ok && failed == 99);
    CHECK(verify_workarounds(g3.rig.uncore, &m3, list) == MemStatus::Ok);
    CHECK(g3.regs.peek(0xb004) == 0x7f && g3.regs.peek(0x20a0) == (0x1u | (1u << 19)));
    CHECK(g3.masked_value(0x20ec) == 0x3 && g3.masked_value(kRender + 0xc4) == (6u | (6u << 7)));
    for (uint32_t i = 0; i < 6; ++i) CHECK(g3.copy(0xe18c, i) == (0x40u | 1u | (1u << 15)) && g3.copy(0xe4f4, i) == ((1u << 14) | (1u << 8)));
    // The masked entries were plain writes (no read first).
    CHECK(g3.regs.read_count(0x20ec) == 1);   // the verify read only
    // A steered copy that lost its value: Invalid, with the entry's index.
    g3.set_copy(0xe48c, 0, 0);
    CHECK(verify_workarounds(g3.rig.uncore, &m3, list, &failed) == MemStatus::Invalid && list.view()[failed].offset == 0xe48c);
    // A steered list without the MCR object.
    CHECK(apply_workarounds(g3.rig.uncore, nullptr, list, &failed) == MemStatus::BadArgument);
    // A dead device: a read-modify-write reads all-ones.
    g3.regs.set_dead(true);
    CHECK(apply_workarounds(g3.rig.uncore, &m3, list) != MemStatus::Ok);
    CHECK(verify_workarounds(g3.rig.uncore, &m3, list) != MemStatus::Ok);
  }
}

static void test_context_commands() {
  const hardware::intel_mem::IntelMemCommands commands(1200);
  XeLpWorkaroundList list;
  CHECK(context_workarounds(id_of(0x9a49), EngineClass::Copy, kBlitter, 3, &list));
  uint32_t space[128] = {};
  hardware::intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_context_workarounds(w, commands, list, kBlitter) == MemStatus::Ok);
  CHECK(w.count() == context_workaround_dwords(list) && w.count() == 13 + 3 + 9 + 3 + 13);
  const uint32_t gpr0 = kBlitter + 0x600, gpr1 = gpr0 + 8, gpr2 = gpr0 + 16;
  // LRI of six registers: GPR0 = 0, GPR1 = ~clear, GPR2 = set.
  CHECK(space[0] == (0x11000000u | (2 * 6 - 1)));
  CHECK(space[1] == gpr0 && space[2] == 0 && space[3] == gpr0 + 4 && space[5] == gpr1 && space[6] == ~0x7F7Fu);
  CHECK(space[9] == gpr2 && space[10] == (6u | (6u << 8)) && space[11] == gpr2 + 4);
  // LRR BLIT_CCTL -> GPR0.
  CHECK(space[13] == 0x15000001u && space[14] == kBlitter + 0x204 && space[15] == gpr0);
  // MI_MATH with 8 instructions: R0 = (R0 & R1) | R2.
  CHECK(space[16] == (0x0D000000u | 7u));
  CHECK(space[17] == 0x08008000u && space[18] == 0x08008401u && space[19] == 0x10200000u && space[20] == 0x18000031u);
  CHECK(space[21] == 0x08008000u && space[22] == 0x08008402u && space[23] == 0x10300000u && space[24] == 0x18000031u);
  // LRR GPR0 -> BLIT_CCTL, then the GPRs cleared.
  CHECK(space[25] == 0x15000001u && space[26] == gpr0 && space[27] == kBlitter + 0x204);
  CHECK(space[28] == (0x11000000u | 11u) && space[29] == gpr0 && space[30] == 0 && space[33] == gpr1 && space[34] == 0 && space[38] == 0);
  // The render list: one LRI of the five masked/plain entries, then WM_CHICKEN2's read-modify-write.
  CHECK(context_workarounds(id_of(0x9a49), EngineClass::Render, kRender, 3, &list));
  uint32_t big[128] = {};
  hardware::intel_mem::IntelMemCommandWriter w2{ArrayView<uint32_t>(big)};
  CHECK(emit_context_workarounds(w2, commands, list, kRender) == MemStatus::Ok);
  CHECK(big[0] == (0x11000000u | (2 * 5 - 1)) && big[1] == 0x7304 && big[3] == 0x2580 && big[5] == 0x6604 && big[6] == ((224u << 24) | (4u << 16)));
  CHECK(big[11] == (0x11000000u | 11u) && big[24] == 0x15000001u && big[25] == 0x5584);
  CHECK(w2.count() == context_workaround_dwords(list));
  // Too small a writer: NoSpace, nothing written.
  uint32_t small[20] = {};
  hardware::intel_mem::IntelMemCommandWriter w3{ArrayView<uint32_t>(small)};
  CHECK(emit_context_workarounds(w3, commands, list, kRender) == MemStatus::NoSpace && w3.count() == 0);
  // An empty list writes nothing.
  XeLpWorkaroundList empty;
  hardware::intel_mem::IntelMemCommandWriter w4{ArrayView<uint32_t>(small)};
  CHECK(emit_context_workarounds(w4, commands, empty, kRender) == MemStatus::Ok && w4.count() == 0);
}

static void test_whitelist() {
  const XeLpWhitelist render = whitelist(EngineClass::Render, kRender);
  CHECK(render.used == 4 && render.slot[0] == (0x2348u | (1u << 28) | 1u) && render.slot[1] == 0x7010 && render.slot[2] == 0x7018 && render.slot[3] == 0x7304);
  for (uint32_t i = 4; i < 12; ++i) CHECK(render.slot[i] == kRender + 0x94);
  const XeLpWhitelist vcs = whitelist(EngineClass::Video, kVcs2);
  CHECK(vcs.used == 1 && vcs.slot[0] == ((kVcs2 + 0x3a8) | (1u << 28)) && vcs.slot[11] == kVcs2 + 0x94);
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  CHECK(write_whitelist(gt.rig.uncore, kRender, render) == MemStatus::Ok);
  std::vector<drivertest::RegisterModel::Write> want;
  for (uint32_t i = 0; i < 12; ++i) want.push_back({kRender + 0x4d0 + 4 * i, render.slot[i]});
  CHECK(gt.regs.wrote_in_order(want));
  gt.locked(kRender + 0x4d0 + 4 * 5, 0);
  CHECK(write_whitelist(gt.rig.uncore, kRender, render) == MemStatus::Invalid);
}

int main() {
  test_list();
  test_gt_lists();
  test_engine_lists();
  test_context_lists();
  test_apply();
  test_context_commands();
  test_whitelist();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpWorkaroundsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpWorkaroundsTest: all passed\n");
  return 0;
}

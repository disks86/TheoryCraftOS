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

// The code-generation rules of GcnShaderIsa.md: the wait-counter tracker (3.3, 6.2, 5.9.8), the hazard pass (section 16 per level, the
// CDNA matrix table of 5.8, the GFX12.5 MSB rule of 5.9.5), the GFX10 branch-offset fix and the GFX11.5 export priority sequence.
// Every expectation is worked out from the document's tables by hand; the comments name the row.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaSchedule.hpp"

using namespace hardware::amd_isa;
using namespace hardware::amd_isa::sched_flag;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

constexpr uint32_t kMax = 32;

// A small program builder.
struct Program {
  SchedInstr code[kMax];
  uint32_t count = 0;
  SchedInstr& add(InstrClass cls, uint32_t flags = 0) {
    SchedInstr& in = code[count++];
    in = SchedInstr{};
    in.cls = cls;
    in.flags = flags;
    return in;
  }
  ArrayView<const SchedInstr> view() const { return ArrayView<const SchedInstr>(code, count); }
};

void def(SchedInstr& in, RegFile f, uint16_t first, uint8_t count = 1, RegRole role = RegRole::Plain) { (void)in.add_def(f, first, count, role); }
void use(SchedInstr& in, RegFile f, uint16_t first, uint8_t count = 1, RegRole role = RegRole::Plain) { (void)in.add_use(f, first, count, role); }

// Instruction shapes used throughout.
SchedInstr& valu(Program& p, int dst_v, int src_v, uint32_t flags = 0) {
  SchedInstr& in = p.add(InstrClass::Valu, flags);
  if (dst_v >= 0) def(in, RegFile::Vgpr, static_cast<uint16_t>(dst_v));
  if (src_v >= 0) use(in, RegFile::Vgpr, static_cast<uint16_t>(src_v));
  return in;
}
SchedInstr& salu(Program& p, int dst_s, int src_s) {
  SchedInstr& in = p.add(InstrClass::Salu);
  if (dst_s >= 0) def(in, RegFile::Sgpr, static_cast<uint16_t>(dst_s));
  if (src_s >= 0) use(in, RegFile::Sgpr, static_cast<uint16_t>(src_s));
  return in;
}
SchedInstr& buffer_load(Program& p, uint16_t dst_v, uint16_t rsrc = 0) {
  SchedInstr& in = p.add(InstrClass::Vmem, kLoad);
  def(in, RegFile::Vgpr, dst_v);
  use(in, RegFile::Sgpr, rsrc, 4, RegRole::Address);
  return in;
}
SchedInstr& buffer_store(Program& p, uint16_t data_v, uint8_t dwords = 1, uint16_t rsrc = 0) {
  SchedInstr& in = p.add(InstrClass::Vmem, kStore);
  use(in, RegFile::Vgpr, data_v, dwords, RegRole::Data);
  use(in, RegFile::Sgpr, rsrc, 4, RegRole::Address);
  return in;
}
SchedInstr& s_load(Program& p, uint16_t dst_s, uint8_t count = 1, uint16_t base = 0) {
  SchedInstr& in = p.add(InstrClass::Smem, kLoad);
  def(in, RegFile::Sgpr, dst_s, count);
  use(in, RegFile::Sgpr, base, 2, RegRole::Address);
  return in;
}
SchedInstr& ds_read(Program& p, uint16_t dst_v) {
  SchedInstr& in = p.add(InstrClass::Ds, kLoad);
  def(in, RegFile::Vgpr, dst_v);
  use(in, RegFile::Vgpr, 100);
  return in;
}

// ---------------------------------------------------------------- the wait tracker

struct Waits {
  WaitCounts w[kMax];
};

SchedStatus waits(const IsaTarget& t, const Program& p, Waits& out) {
  TestAllocator alloc;
  const SchedStatus st = compute_waits(alloc, t, p.view(), ArrayView<WaitCounts>(out.w, p.count));
  CHECK(alloc.live == 0);
  return st;
}

bool no_wait(const WaitCounts& c) {
  return c.vm == kNoWait && c.exp == kNoWait && c.lgkm == kNoWait && c.vs == kNoWait && c.load == kNoWait && c.store == kNoWait &&
         c.sample == kNoWait && c.bvh == kNoWait && c.ds == kNoWait && c.km == kNoWait && c.x == kNoWait;
}

void test_waits_in_order() {
  // GFX9: two loads; reading the first waits for all but the one after it (vmcnt(1)), then the second needs vmcnt(0).
  Program p;
  buffer_load(p, 0);
  buffer_load(p, 1);
  valu(p, 2, 0);
  valu(p, 3, 1);
  Waits w;
  CHECK(waits(level(GfxLevel::Gfx9), p, w) == SchedStatus::Ok);
  CHECK(no_wait(w.w[0]) && no_wait(w.w[1]));
  CHECK(w.w[2].vm == 1 && w.w[2].lgkm == kNoWait && w.w[2].exp == kNoWait);
  CHECK(w.w[3].vm == 0);
  // Read again: nothing more.
  valu(p, 4, 0);
  CHECK(waits(level(GfxLevel::Gfx9), p, w) == SchedStatus::Ok && no_wait(w.w[4]));

  // GFX12: loadcnt instead of vmcnt.
  CHECK(waits(level(GfxLevel::Gfx12), p, w) == SchedStatus::Ok);
  CHECK(w.w[2].load == 1 && w.w[2].vm == kNoWait && w.w[3].load == 0);

  // An explicit wait in the program is taken into account.
  Program q;
  buffer_load(q, 0);
  q.add(InstrClass::Wait).wait.vm = 0;
  valu(q, 2, 0);
  CHECK(waits(level(GfxLevel::Gfx8), q, w) == SchedStatus::Ok && no_wait(w.w[2]));

  // Writing a register a load has not filled yet (WAW) waits too.
  Program r;
  buffer_load(r, 5);
  valu(r, 5, 9);
  CHECK(waits(level(GfxLevel::Gfx10), r, w) == SchedStatus::Ok && w.w[1].vm == 0);

  // The count is clamped below the field maximum (which would mean "no wait"): GFX8 vmcnt is 4 bits.
  Program c;
  buffer_load(c, 0);
  for (uint32_t i = 1; i < 20; ++i) buffer_load(c, static_cast<uint16_t>(i));
  valu(c, 30, 0);
  CHECK(waits(level(GfxLevel::Gfx8), c, w) == SchedStatus::Ok && w.w[20].vm == 14);
  CHECK(waits(level(GfxLevel::Gfx9), c, w) == SchedStatus::Ok && w.w[20].vm == 19);
}

void test_waits_out_of_order() {
  Waits w;
  // SMEM returns out of order: the only safe wait is lgkmcnt(0) (6.2).
  Program p;
  s_load(p, 4);
  s_load(p, 5);
  salu(p, 6, 4);
  CHECK(waits(level(GfxLevel::Gfx9), p, w) == SchedStatus::Ok && w.w[2].lgkm == 0);
  CHECK(waits(level(GfxLevel::Gfx12), p, w) == SchedStatus::Ok && w.w[2].km == 0 && w.w[2].lgkm == kNoWait);
  // LDS alone is in order: lgkmcnt(1) for the first of two.
  Program q;
  ds_read(q, 0);
  ds_read(q, 1);
  valu(q, 2, 0);
  CHECK(waits(level(GfxLevel::Gfx9), q, w) == SchedStatus::Ok && w.w[2].lgkm == 1);
  CHECK(waits(level(GfxLevel::Gfx12), q, w) == SchedStatus::Ok && w.w[2].ds == 1);
  // LDS and SMEM mixed on lgkmcnt: 0.
  Program m;
  ds_read(m, 0);
  s_load(m, 4);
  valu(m, 2, 0);
  CHECK(waits(level(GfxLevel::Gfx10), m, w) == SchedStatus::Ok && w.w[2].lgkm == 0);
  // On GFX12 they are separate counters: dscnt(0) only (the one DS is the last DS).
  CHECK(waits(level(GfxLevel::Gfx12), m, w) == SchedStatus::Ok && w.w[2].ds == 0 && w.w[2].km == kNoWait);
  // FLAT counts on both vmcnt and lgkmcnt (3.3).
  Program f;
  SchedInstr& fl = f.add(InstrClass::Flat, kLoad);
  def(fl, RegFile::Vgpr, 0);
  use(fl, RegFile::Vgpr, 10, 2);
  valu(f, 1, 0);
  CHECK(waits(level(GfxLevel::Gfx9), f, w) == SchedStatus::Ok && w.w[1].vm == 0 && w.w[1].lgkm == 0);
  CHECK(waits(level(GfxLevel::Gfx12), f, w) == SchedStatus::Ok && w.w[1].load == 0 && w.w[1].ds == 0);
  // GFX12 sample and BVH have their own counters.
  Program s;
  SchedInstr& smp = s.add(InstrClass::Vmem, kLoad | kSample);
  def(smp, RegFile::Vgpr, 0, 4);
  SchedInstr& bvh = s.add(InstrClass::Vmem, kLoad | kBvh);
  def(bvh, RegFile::Vgpr, 4, 4);
  valu(s, 9, 1);
  valu(s, 9, 5);
  CHECK(waits(level(GfxLevel::Gfx12), s, w) == SchedStatus::Ok);
  CHECK(w.w[2].sample == 0 && w.w[2].bvh == kNoWait && w.w[2].load == kNoWait);
  CHECK(w.w[3].bvh == 0);
  // Before GFX12 they share vmcnt and are of different kinds: 0.
  CHECK(waits(level(GfxLevel::Gfx11), s, w) == SchedStatus::Ok && w.w[2].vm == 0);
  // s_sendmsg_rtn results come through lgkmcnt / kmcnt.
  Program r;
  SchedInstr& rtn = r.add(InstrClass::Salu, kSendmsg);
  def(rtn, RegFile::Sgpr, 8, 2);
  salu(r, 10, 8);
  CHECK(waits(level(GfxLevel::Gfx11), r, w) == SchedStatus::Ok && w.w[1].lgkm == 0);
  CHECK(waits(level(GfxLevel::Gfx12), r, w) == SchedStatus::Ok && w.w[1].km == 0);
}

void test_waits_stores_and_exports() {
  Waits w;
  // GFX6: a store's data VGPRs are released through expcnt; overwriting them waits.
  Program p;
  buffer_store(p, 3, 2);
  valu(p, 5, 9);
  valu(p, 4, 9);
  CHECK(waits(level(GfxLevel::Gfx6), p, w) == SchedStatus::Ok && no_wait(w.w[1]) && w.w[2].exp == 0);
  CHECK(waits(level(GfxLevel::Gfx7), p, w) == SchedStatus::Ok && no_wait(w.w[2]));
  // An export's VGPRs (every level with exports).
  Program e;
  SchedInstr& ex = e.add(InstrClass::Export);
  use(ex, RegFile::Vgpr, 0, 4, RegRole::Data);
  valu(e, 1, 9);
  CHECK(waits(level(GfxLevel::Gfx10_3), e, w) == SchedStatus::Ok && w.w[1].exp == 0);
  CHECK(waits(level(GfxLevel::Gfx12), e, w) == SchedStatus::Ok && w.w[1].exp == 0);
  // GFX11 LDSDIR results come through expcnt.
  Program l;
  def(l.add(InstrClass::Ldsdir), RegFile::Vgpr, 7);
  valu(l, 8, 7);
  CHECK(waits(level(GfxLevel::Gfx11), l, w) == SchedStatus::Ok && w.w[1].exp == 0);
  // Stores count on vmcnt before GFX10 and on vscnt from GFX10; a load after them is in order with them only before GFX10.
  Program s;
  buffer_store(s, 1);
  buffer_load(s, 2);
  valu(s, 3, 2);
  CHECK(waits(level(GfxLevel::Gfx9), s, w) == SchedStatus::Ok && w.w[2].vm == 0);   // kinds mixed on vmcnt
  CHECK(waits(level(GfxLevel::Gfx10), s, w) == SchedStatus::Ok && w.w[2].vm == 0 && w.w[2].vs == kNoWait);
  // Load to LDS, then a DS read of it.
  Program d;
  SchedInstr& dma = d.add(InstrClass::Vmem, kLoad | kLdsDma);
  use(dma, RegFile::Sgpr, 0, 4, RegRole::Address);
  buffer_load(d, 1);
  ds_read(d, 2);
  CHECK(waits(level(GfxLevel::Gfx9), d, w) == SchedStatus::Ok && w.w[2].vm == 1);
}

void test_waits_gfx125_and_flow() {
  Waits w;
  // GFX12.5: xcnt = 0 before a flat or global atomic while memory instructions are in flight (5.9.8).
  Program p;
  buffer_load(p, 0);
  SchedInstr& at = p.add(InstrClass::Global, kAtomic | kStore);
  use(at, RegFile::Vgpr, 4, 2);
  use(at, RegFile::Vgpr, 6, 1, RegRole::Data);
  CHECK(waits(level(GfxLevel::Gfx12_5), p, w) == SchedStatus::Ok && w.w[1].x == 0 && w.w[1].load == kNoWait);
  CHECK(waits(level(GfxLevel::Gfx12), p, w) == SchedStatus::Ok && w.w[1].x == kNoWait);
  // s_set_vgpr_msb waits for xcnt = 0 itself.
  Program q;
  buffer_load(q, 0);
  q.add(InstrClass::Sopp, kSetVgprMsb);
  SchedInstr& at2 = q.add(InstrClass::Flat, kAtomic | kStore);
  use(at2, RegFile::Vgpr, 4, 2);
  CHECK(waits(level(GfxLevel::Gfx12_5), q, w) == SchedStatus::Ok && w.w[2].x == kNoWait);
  // Waiting for loadcnt(0) also drains xcnt to 0.
  Program r;
  buffer_load(r, 0);
  valu(r, 1, 0);
  SchedInstr& at3 = r.add(InstrClass::Global, kAtomic | kStore);
  use(at3, RegFile::Vgpr, 4, 2);
  CHECK(waits(level(GfxLevel::Gfx12_5), r, w) == SchedStatus::Ok && w.w[1].load == 0 && w.w[2].x == kNoWait);

  // Control flow: everything outstanding is drained before a branch and at a branch target.
  Program b;
  buffer_load(b, 0);
  SchedInstr& br = b.add(InstrClass::Sopp, kCondBranch);
  br.branch_target = 3;
  buffer_load(b, 1);
  valu(b, 2, 9);   // index 3: a branch target
  CHECK(waits(level(GfxLevel::Gfx9), b, w) == SchedStatus::Ok);
  CHECK(w.w[1].vm == 0 && w.w[3].vm == 0 && no_wait(w.w[2]));
  // s_endpgm needs nothing.
  Program e;
  buffer_load(e, 0);
  e.add(InstrClass::Sopp, kEndpgm);
  CHECK(waits(level(GfxLevel::Gfx9), e, w) == SchedStatus::Ok && no_wait(w.w[1]));
}

void test_waits_refusals_and_memory() {
  Waits w;
  Program p;
  SchedInstr& bad = valu(p, 0, 1);
  bad.defs[0].first = 1024;
  CHECK(waits(level(GfxLevel::Gfx9), p, w) == SchedStatus::BadInstruction);
  bad.defs[0].first = 0;
  bad.defs[0].count = 0;
  CHECK(waits(level(GfxLevel::Gfx9), p, w) == SchedStatus::BadInstruction);
  Program m;
  m.add(InstrClass::Mfma);
  CHECK(waits(level(GfxLevel::Gfx9), m, w) == SchedStatus::NotOnTarget);
  CHECK(waits(cdna_target(Cdna::Gfx90a), m, w) == SchedStatus::Ok);
  Program l;
  l.add(InstrClass::Ldsdir);
  CHECK(waits(level(GfxLevel::Gfx10_3), l, w) == SchedStatus::NotOnTarget);
  Program x;
  x.add(InstrClass::Export);
  CHECK(waits(level(GfxLevel::Gfx12_5), x, w) == SchedStatus::NotOnTarget);
  Program g;
  g.add(InstrClass::Ds, kGds);
  CHECK(waits(level(GfxLevel::Gfx12), g, w) == SchedStatus::NotOnTarget);
  Program br;
  br.add(InstrClass::Sopp, kJump).branch_target = 5;
  CHECK(waits(level(GfxLevel::Gfx9), br, w) == SchedStatus::BadInstruction);
  {
    TestAllocator alloc;
    Program q;
    buffer_load(q, 0);
    CHECK(compute_waits(alloc, level(GfxLevel::Gfx9), q.view(), ArrayView<WaitCounts>(w.w, 2)) == SchedStatus::SizeMismatch);
  }
  // Allocation failure at every index.
  Program big;
  for (uint32_t i = 0; i < 12; ++i) buffer_load(big, static_cast<uint16_t>(i));
  valu(big, 20, 0);
  for (int64_t n = 0;; ++n) {
    TestAllocator alloc;
    alloc.fail_after = n;
    const SchedStatus st = compute_waits(alloc, level(GfxLevel::Gfx9), big.view(), ArrayView<WaitCounts>(w.w, big.count));
    CHECK(alloc.live == 0);
    if (st == SchedStatus::Ok) break;
    CHECK(st == SchedStatus::OutOfMemory);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

// The counts computed by the tracker encode through emit_wait on every level.
void test_waits_encode() {
  for (const GfxLevel lv : amdisatest::kAllLevels) {
    Program p;
    buffer_load(p, 0);
    buffer_load(p, 1);
    valu(p, 2, 0);
    Waits w;
    CHECK(waits(level(lv), p, w) == SchedStatus::Ok);
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(lv));
    emit_wait(a, w.w[2]);
    CHECK(a.finish() == EncodeStatus::Ok);
    CHECK(a.size() == 1);
    DecodedInstruction d;
    CHECK(decode_instruction(level(lv), a.words(), &d) == DecodeStatus::Ok);
  }
}

// ---------------------------------------------------------------- the hazard pass

IsaTarget gfx7_level() { return level(GfxLevel::Gfx7); }

struct Fixes {
  HazardFix f[kMax];
};

SchedStatus hazards(const IsaTarget& t, const Program& p, Fixes& out, bool wave64 = true) {
  TestAllocator alloc;
  HazardOptions o;
  o.wave64 = wave64;
  const SchedStatus st = compute_hazards(alloc, t, o, p.view(), ArrayView<HazardFix>(out.f, p.count));
  CHECK(alloc.live == 0);
  return st;
}

uint32_t nops_at(const IsaTarget& t, const Program& p, uint32_t index) {
  Fixes f;
  if (hazards(t, p, f) != SchedStatus::Ok) return 0xFF;
  return f.f[index].nops;
}

void test_hazards_gfx6_9() {
  const IsaTarget gfx6 = level(GfxLevel::Gfx6), gfx8 = level(GfxLevel::Gfx8), gfx9 = level(GfxLevel::Gfx9), gfx10 = level(GfxLevel::Gfx10);
  // VALU writes an SGPR, then SMRD uses it as address (GFX6): 4 wait states; one instruction between leaves 3.
  {
    Program p;
    SchedInstr& rl = p.add(InstrClass::Valu, kReadlane);
    def(rl, RegFile::Sgpr, 4);
    s_load(p, 10, 1, 4);
    CHECK(nops_at(gfx6, p, 1) == 4);
    CHECK(nops_at(gfx8, p, 1) == 0);
    Program q;
    def(q.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 4);
    salu(q, 20, 21);
    s_load(q, 10, 1, 4);
    CHECK(nops_at(gfx6, q, 2) == 3);
    // An s_nop in the program counts its wait states (s_nop 1 = 2).
    Program r;
    def(r.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 4);
    r.add(InstrClass::Nop).nop_states = 2;
    s_load(r, 10, 1, 4);
    CHECK(nops_at(gfx6, r, 2) == 2);
  }
  // SALU writes a descriptor SGPR, then SMEM uses it (GFX6): 4.
  {
    Program p;
    salu(p, 4, 30);
    s_load(p, 10, 1, 4);
    CHECK(nops_at(gfx6, p, 1) == 4);
    CHECK(nops_at(gfx9, p, 1) == 0);
  }
  // VALU writes an SGPR, then VMEM reads it: 5 (GFX6-9), nothing from GFX10.
  {
    Program p;
    def(p.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 2);
    buffer_load(p, 0, 0);
    CHECK(nops_at(gfx9, p, 1) == 5);
    CHECK(nops_at(gfx10, p, 1) == 0);
  }
  // s_setreg then s_getreg of the same register: 2; another register: 0.
  {
    Program p;
    SchedInstr& sr = p.add(InstrClass::Salu, kSetreg);
    sr.hwreg = HwregField{hwreg::kMode, 0, 4};
    use(sr, RegFile::Sgpr, 0);
    SchedInstr& gr = p.add(InstrClass::Salu, kGetreg);
    gr.hwreg = HwregField{hwreg::kMode, 0, 32};
    def(gr, RegFile::Sgpr, 1);
    CHECK(nops_at(gfx8, p, 1) == 2);
    p.code[1].hwreg.id = hwreg::kTrapsts;
    CHECK(nops_at(gfx8, p, 1) == 0);
    // MODE.vskip, then a vector instruction: 2.
    p.code[0].hwreg = HwregField{hwreg::kMode, 28, 1};
    p.count = 1;
    valu(p, 0, 1);
    CHECK(nops_at(gfx8, p, 1) == 2);
  }
  // SALU writes M0, then s_sendmsg / GDS: 1. VINTRP reads M0 with the hazard only on GFX9.
  {
    Program p;
    salu(p, sched_reg::kM0, 3);
    p.add(InstrClass::Sopp, kSendmsg);
    CHECK(nops_at(gfx8, p, 1) == 1);
    Program q;
    salu(q, sched_reg::kM0, 3);
    def(q.add(InstrClass::Vintrp), RegFile::Vgpr, 0);
    CHECK(nops_at(gfx9, q, 1) == 1);
    CHECK(nops_at(gfx8, q, 1) == 0);
    Program g;
    salu(g, sched_reg::kM0, 3);
    def(g.add(InstrClass::Ds, kGds | kLoad), RegFile::Vgpr, 0);
    CHECK(nops_at(gfx6, g, 1) == 1);
  }
  // VALU writes EXEC, then DPP: 5. VALU writes a VGPR, then DPP reads it: 2.
  {
    Program p;
    def(p.add(InstrClass::Valu, kVcmpx), RegFile::Sgpr, sched_reg::kExec, 2);
    valu(p, 1, 2, kDpp);
    CHECK(nops_at(gfx9, p, 1) == 5);
    Program q;
    valu(q, 1, 2);
    valu(q, 3, 1, kDpp);
    CHECK(nops_at(gfx8, q, 1) == 2);
    valu(q, 4, 9, kDpp);
    CHECK(nops_at(gfx8, q, 2) == 0);
  }
  // VALU writes VCC, then v_div_fmas: 4. VALU writes an SGPR, then readlane's lane select: 4.
  {
    Program p;
    SchedInstr& c = p.add(InstrClass::Valu);
    def(c, RegFile::Sgpr, sched_reg::kVcc, 2);
    SchedInstr& f = valu(p, 0, 1, kDivFmas);
    use(f, RegFile::Sgpr, sched_reg::kVcc, 2, RegRole::LaneMask);
    CHECK(nops_at(gfx9, p, 1) == 4);
    Program q;
    def(q.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 7);
    SchedInstr& rl = q.add(InstrClass::Valu, kReadlane);
    def(rl, RegFile::Sgpr, 8);
    use(rl, RegFile::Vgpr, 0);
    use(rl, RegFile::Sgpr, 7, 1, RegRole::LaneSelect);
    CHECK(nops_at(gfx7_level(), q, 1) == 4);
  }
  // A store of more than 64 bits, then a VALU overwrites its data: 1; a 64-bit store: 0.
  {
    Program p;
    buffer_store(p, 4, 3);
    valu(p, 5, 9);
    CHECK(nops_at(gfx9, p, 1) == 1);
    Program q;
    buffer_store(q, 4, 2);
    valu(q, 5, 9);
    CHECK(nops_at(gfx9, q, 1) == 0);
  }
  // VINTRP then v_readfirstlane (GFX6): 1.
  {
    Program p;
    def(p.add(InstrClass::Vintrp), RegFile::Vgpr, 0);
    SchedInstr& rl = p.add(InstrClass::Valu, kReadlane);
    def(rl, RegFile::Sgpr, 3);
    use(rl, RegFile::Vgpr, 9);
    CHECK(nops_at(gfx6, p, 1) == 1);
    CHECK(nops_at(level(GfxLevel::Gfx7), p, 1) == 0);
  }
  // SMEM clauses (GFX8+): a store in the clause breaks it; with XNACK a dependency inside does.
  {
    Program p;
    SchedInstr& st = p.add(InstrClass::Smem, kStore);
    use(st, RegFile::Sgpr, 4, 2, RegRole::Data);
    use(st, RegFile::Sgpr, 0, 2, RegRole::Address);
    s_load(p, 10);
    CHECK(nops_at(gfx8, p, 1) == 1);
    CHECK(nops_at(gfx6, p, 1) == 0);
    Program q;
    s_load(q, 10, 2);
    s_load(q, 12, 1, 10);   // uses the first load's result as base
    IsaTarget xnack = gfx9;
    xnack.quirks |= kQuirkXnack;
    CHECK(nops_at(gfx9, q, 1) == 0);
    CHECK(nops_at(xnack, q, 1) == 1);
  }
}

void test_hazards_gfx10() {
  const IsaTarget gfx10 = level(GfxLevel::Gfx10), gfx103 = level(GfxLevel::Gfx10_3);
  Fixes f;
  // VMEMtoScalarWriteHazard: buffer_load reads s[0:3], then s_mov s0: depctr vm_vsrc = 0 (0xFFE3).
  {
    Program p;
    buffer_load(p, 0, 0);
    salu(p, 0, 30);
    CHECK(hazards(gfx10, p, f) == SchedStatus::Ok && f.f[1].depctr == 0xFFE3);
    Program q;
    buffer_load(q, 0, 0);
    valu(q, 5, 6);
    salu(q, 0, 30);
    CHECK(hazards(gfx10, q, f) == SchedStatus::Ok && f.f[2].depctr == 0xFFFF);
    Program r;
    buffer_load(r, 0, 0);
    r.add(InstrClass::Wait).wait.vm = 0;
    salu(r, 0, 30);
    CHECK(hazards(gfx103, r, f) == SchedStatus::Ok && f.f[2].empty());
  }
  // VcmpxPermlaneHazard: v_mov_b32 v0, v0 on GFX10, v_nop on GFX11.
  {
    Program p;
    def(p.add(InstrClass::Valu, kVcmpx), RegFile::Sgpr, sched_reg::kExec, 1);
    valu(p, 1, 2, kPermlane);
    CHECK(hazards(gfx10, p, f) == SchedStatus::Ok && f.f[1].v_mov_v0 && f.f[1].v_nops == 0);
    CHECK(hazards(level(GfxLevel::Gfx11), p, f) == SchedStatus::Ok && f.f[1].v_nops == 1 && !f.f[1].v_mov_v0);
    Program q;
    def(q.add(InstrClass::Valu, kVcmpx), RegFile::Sgpr, sched_reg::kExec, 1);
    valu(q, 3, 4);
    valu(q, 1, 2, kPermlane);
    CHECK(hazards(gfx10, q, f) == SchedStatus::Ok && f.f[2].empty());
  }
  // VcmpxExecWARHazard: a SALU reads EXEC, then v_cmpx writes it: depctr sa_sdst = 0 (0xFFFE); a VALU writing an SGPR between mitigates.
  {
    Program p;
    salu(p, 4, sched_reg::kExec);
    def(p.add(InstrClass::Valu, kVcmpx), RegFile::Sgpr, sched_reg::kExec, 1);
    CHECK(hazards(gfx10, p, f) == SchedStatus::Ok && f.f[1].depctr == 0xFFFE);
    Program q;
    salu(q, 4, sched_reg::kExec);
    def(q.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 9);
    def(q.add(InstrClass::Valu, kVcmpx), RegFile::Sgpr, sched_reg::kExec, 1);
    CHECK(hazards(gfx10, q, f) == SchedStatus::Ok && f.f[2].depctr == 0xFFFF);
  }
  // SMEMtoVectorWriteHazard: s_load reads s[0:1], then a VALU writes s0: s_mov_b32 null, 0; a SALU with a destination mitigates.
  {
    Program p;
    s_load(p, 10, 1, 0);
    def(p.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 0);
    CHECK(hazards(gfx10, p, f) == SchedStatus::Ok && f.f[1].s_mov_null);
    Program q;
    s_load(q, 10, 1, 0);
    salu(q, 20, 21);
    def(q.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 0);
    CHECK(hazards(gfx10, q, f) == SchedStatus::Ok && !f.f[2].s_mov_null);
  }
  // LdsBranchVmemWARHazard: VMEM, branch, DS (and DS, branch, VMEM): s_waitcnt_vscnt null, 0.
  {
    Program p;
    buffer_store(p, 1);
    p.add(InstrClass::Sopp, kCondBranch).branch_target = 2;
    ds_read(p, 2);
    CHECK(hazards(gfx10, p, f) == SchedStatus::Ok && f.f[2].vscnt0);
    Program q;
    ds_read(q, 2);
    q.add(InstrClass::Sopp, kCondBranch).branch_target = 2;
    buffer_load(q, 3);
    CHECK(hazards(gfx103, q, f) == SchedStatus::Ok && f.f[2].vscnt0);
    CHECK(hazards(level(GfxLevel::Gfx11), q, f) == SchedStatus::Ok && !f.f[2].vscnt0);
  }
  // NSA rules: after a SALU write of EXEC (4+ dwords), before a MUBUF with offset bits 1-2, after v_writelane.
  {
    Program p;
    salu(p, sched_reg::kExec, 4);
    SchedInstr& img = p.add(InstrClass::Vmem, kLoad | kSample);
    img.nsa_dwords = 2;
    def(img, RegFile::Vgpr, 0, 4);
    CHECK(nops_at(gfx10, p, 1) == 1);
    p.code[1].nsa_dwords = 1;
    CHECK(nops_at(gfx10, p, 1) == 0);
    Program q;
    SchedInstr& n = q.add(InstrClass::Vmem, kLoad);
    n.nsa_dwords = 1;
    def(n, RegFile::Vgpr, 0, 4);
    SchedInstr& b = buffer_load(q, 8);
    b.offset = 2;
    CHECK(nops_at(gfx10, q, 1) == 1);
    q.code[1].offset = 8;
    CHECK(nops_at(gfx10, q, 1) == 0);
    Program w;
    SchedInstr& wl = w.add(InstrClass::Valu, kWritelane);
    def(wl, RegFile::Vgpr, 3);
    SchedInstr& n2 = w.add(InstrClass::Vmem, kLoad);
    n2.nsa_dwords = 1;
    def(n2, RegFile::Vgpr, 0);
    CHECK(nops_at(gfx103, w, 1) == 1);
  }
  // A floating-point atomic, then a denormal-mode change: 3.
  {
    Program p;
    SchedInstr& at = p.add(InstrClass::Global, kAtomic | kStore | kFpAtomic);
    use(at, RegFile::Vgpr, 0, 2);
    p.add(InstrClass::Sopp, kDenormMode);
    CHECK(nops_at(gfx10, p, 1) == 3);
    Program q;
    SchedInstr& at2 = q.add(InstrClass::Global, kAtomic | kStore | kFpAtomic);
    use(at2, RegFile::Vgpr, 0, 2);
    SchedInstr& sr = q.add(InstrClass::Salu, kSetreg);
    sr.hwreg = HwregField{hwreg::kMode, 4, 4};
    CHECK(nops_at(gfx103, q, 1) == 3);
    CHECK(nops_at(level(GfxLevel::Gfx11), q, 1) == 0);
  }
}

void test_hazards_gfx11_12() {
  const IsaTarget gfx11 = level(GfxLevel::Gfx11), gfx115 = level(GfxLevel::Gfx11_5), gfx12 = level(GfxLevel::Gfx12);
  Fixes f;
  // s_sendmsg DEALLOC_VGPRS: s_nop 0 before it unless an s_nop precedes.
  {
    Program p;
    valu(p, 0, 1);
    p.add(InstrClass::Sopp, kSendmsg | kDeallocVgprs);
    CHECK(nops_at(gfx11, p, 1) == 1);
    CHECK(nops_at(gfx12, p, 1) == 1);
    Program q;
    q.add(InstrClass::Nop);
    q.add(InstrClass::Sopp, kSendmsg | kDeallocVgprs);
    CHECK(nops_at(gfx11, q, 1) == 0);
  }
  // Transcendental result read too early (GFX11, not 11.5): depctr va_vdst = 0 (0x0FFF).
  {
    Program p;
    valu(p, 1, 2, kTrans);
    valu(p, 3, 1);
    CHECK(hazards(gfx11, p, f) == SchedStatus::Ok && f.f[1].depctr == 0x0FFF);
    CHECK(hazards(gfx115, p, f) == SchedStatus::Ok && f.f[1].depctr == 0xFFFF);
    Program q;
    valu(q, 1, 2, kTrans);
    for (uint32_t i = 0; i < 6; ++i) valu(q, static_cast<int>(10 + i), 20);
    valu(q, 3, 1);
    CHECK(hazards(gfx11, q, f) == SchedStatus::Ok && f.f[7].depctr == 0xFFFF);
    Program r;
    valu(r, 1, 2, kTrans);
    valu(r, 10, 20, kTrans);
    valu(r, 11, 20, kTrans);
    valu(r, 3, 1);
    CHECK(hazards(gfx11, r, f) == SchedStatus::Ok && f.f[3].depctr == 0xFFFF);
  }
  // VALU partial forwarding (wave64, before GFX12).
  {
    Program p;
    valu(p, 0, 9);
    salu(p, sched_reg::kExec, 4);
    valu(p, 1, 9);
    SchedInstr& r = valu(p, 2, 0);
    use(r, RegFile::Vgpr, 1);
    CHECK(hazards(gfx11, p, f, true) == SchedStatus::Ok && f.f[3].depctr == 0x0FFF);
    CHECK(hazards(gfx11, p, f, false) == SchedStatus::Ok && f.f[3].depctr == 0xFFFF);
    CHECK(hazards(gfx12, p, f, true) == SchedStatus::Ok && f.f[3].depctr == 0xFFFF);
  }
  // VALUMaskWriteHazard (GFX11 wave64): v_cndmask reads s[4:5] as a lane mask, a SALU writes s4, a SALU reads it: 0xFFFE.
  {
    Program p;
    SchedInstr& c = valu(p, 0, 1);
    use(c, RegFile::Sgpr, 4, 2, RegRole::LaneMask);
    salu(p, 4, 20);
    salu(p, 21, 4);
    CHECK(hazards(gfx11, p, f) == SchedStatus::Ok && f.f[2].depctr == 0xFFFE);
    CHECK(hazards(gfx11, p, f, false) == SchedStatus::Ok && f.f[2].depctr == 0xFFFF);
    // Written by a VALU (not VCC): va_sdst = 0 (0xF1FF); VCC: va_vcc = 0 (0xFFFD).
    Program q;
    SchedInstr& c2 = valu(q, 0, 1);
    use(c2, RegFile::Sgpr, 4, 2, RegRole::LaneMask);
    def(q.add(InstrClass::Valu), RegFile::Sgpr, 4, 2);
    salu(q, 21, 4);
    CHECK(hazards(gfx11, q, f) == SchedStatus::Ok && f.f[2].depctr == 0xF1FF);
    Program v;
    SchedInstr& c3 = valu(v, 0, 1);
    use(c3, RegFile::Sgpr, sched_reg::kVcc, 2, RegRole::LaneMask);
    def(v.add(InstrClass::Valu), RegFile::Sgpr, sched_reg::kVcc, 2);
    salu(v, 21, sched_reg::kVcc);
    CHECK(hazards(gfx11, v, f) == SchedStatus::Ok && f.f[2].depctr == 0xFFFD);
  }
  // VALUReadSGPRHazard (GFX12): any SGPR read by a VALU; a SALU write is tracked for 10 SALU instructions.
  {
    Program p;
    SchedInstr& r = valu(p, 0, 1);
    use(r, RegFile::Sgpr, 2);
    salu(p, 2, 20);
    salu(p, 21, 2);
    CHECK(hazards(gfx12, p, f) == SchedStatus::Ok && f.f[2].depctr == 0xFFFE);
    CHECK(hazards(level(GfxLevel::Gfx12_5), p, f) == SchedStatus::Ok && f.f[2].depctr == 0xFFFF);
    Program q;
    SchedInstr& r2 = valu(q, 0, 1);
    use(r2, RegFile::Sgpr, 2);
    salu(q, 2, 20);
    for (uint32_t i = 0; i < 10; ++i) salu(q, 30, 31);
    salu(q, 21, 2);
    CHECK(hazards(gfx12, q, f) == SchedStatus::Ok && f.f[12].depctr == 0xFFFF);
  }
  // LDSDIR overwriting a VGPR a VMEM instruction reads: depctr vm_vsrc = 0 on GFX11, the instruction's wait_vsrc on GFX12.
  {
    Program p;
    buffer_store(p, 2);
    def(p.add(InstrClass::Ldsdir), RegFile::Vgpr, 2);
    CHECK(hazards(gfx11, p, f) == SchedStatus::Ok && f.f[1].depctr == 0xFFE3 && !f.f[1].ldsdir_wait_vsrc);
    CHECK(hazards(gfx12, p, f) == SchedStatus::Ok && f.f[1].depctr == 0xFFFF && f.f[1].ldsdir_wait_vsrc);
    p.code[1].defs[0].first = 3;
    CHECK(hazards(gfx12, p, f) == SchedStatus::Ok && f.f[1].empty());
  }
  // A WMMA right after a WMMA, reading its result as matrix A: v_nop; a VALU in between: nothing.
  {
    Program p;
    SchedInstr& w1 = p.add(InstrClass::Wmma);
    def(w1, RegFile::Vgpr, 16, 8);
    SchedInstr& w2 = p.add(InstrClass::Wmma);
    def(w2, RegFile::Vgpr, 32, 8);
    use(w2, RegFile::Vgpr, 16, 4, RegRole::SrcA);
    CHECK(hazards(gfx11, p, f) == SchedStatus::Ok && f.f[1].v_nops == 1);
    p.code[1].uses[0].role = RegRole::Plain;   // reading it as the accumulator is interlocked
    CHECK(hazards(gfx11, p, f) == SchedStatus::Ok && f.f[1].v_nops == 0);
  }
  // GFX12.5: s_set_vgpr_msb directly after an s_setreg of MODE needs an s_nop (5.9.5).
  {
    Program p;
    SchedInstr& sr = p.add(InstrClass::Salu, kSetreg);
    sr.hwreg = HwregField{hwreg::kMode, 0, 4};
    p.add(InstrClass::Sopp, kSetVgprMsb);
    CHECK(nops_at(level(GfxLevel::Gfx12_5), p, 1) == 1);
    p.code[0].hwreg.id = hwreg::kTrapsts;
    CHECK(nops_at(level(GfxLevel::Gfx12_5), p, 1) == 0);
  }
}

// Section 5.8 on CDNA.
void test_hazards_cdna() {
  const IsaTarget g908 = cdna_target(Cdna::Gfx908), g90a = cdna_target(Cdna::Gfx90a), g942 = cdna_target(Cdna::Gfx942),
                  g950 = cdna_target(Cdna::Gfx950);
  // The matrix facts come from the generated table.
  SchedInstr info;
  CHECK(mfma_sched_info(g90a, 0x40, false, &info) && info.mfma_kind == MatrixKind::SGEMM && info.mfma_passes == 16);
  CHECK(mfma_sched_info(g90a, 0x6e, false, &info) && info.mfma_kind == MatrixKind::DGEMM && info.mfma_passes == 16);
  CHECK(!mfma_sched_info(level(GfxLevel::Gfx9), 0x40, false, &info));
  CHECK(!mfma_sched_info(g908, 0x6e, false, &info));

  const auto mfma = [](Program& p, MatrixKind kind, uint8_t passes, uint16_t dst, uint16_t a, uint16_t c, RegFile file = RegFile::Vgpr) -> SchedInstr& {
    SchedInstr& in = p.add(InstrClass::Mfma);
    in.mfma_kind = kind;
    in.mfma_passes = passes;
    def(in, file, dst, 4);
    use(in, RegFile::Vgpr, a, 2, RegRole::SrcA);
    use(in, RegFile::Vgpr, static_cast<uint16_t>(a + 2), 2, RegRole::SrcB);
    use(in, file, c, 4, RegRole::SrcC);
    return in;
  };
  // gfx90a, SGEMM 32x32 (16 passes): a VALU reading the result 19, an MFMA reading it as srcC 16, as srcA 19, a DGEMM as srcC 17.
  {
    Program p;
    mfma(p, MatrixKind::SGEMM, 16, 0, 40, 60);
    valu(p, 50, 1);
    CHECK(nops_at(g90a, p, 1) == 19);
    Program q;
    mfma(q, MatrixKind::SGEMM, 16, 0, 40, 60);
    mfma(q, MatrixKind::SGEMM, 16, 8, 40, 0);
    CHECK(nops_at(g90a, q, 1) == 16);
    Program r;
    mfma(r, MatrixKind::SGEMM, 16, 0, 40, 60);
    mfma(r, MatrixKind::SGEMM, 16, 8, 0, 60);
    CHECK(nops_at(g90a, r, 1) == 19);
    Program d;
    mfma(d, MatrixKind::SGEMM, 2, 0, 40, 60);
    mfma(d, MatrixKind::DGEMM, 4, 8, 40, 0);
    CHECK(nops_at(g90a, d, 1) == 3);
    // Independent instructions count as wait states.
    Program i;
    mfma(i, MatrixKind::SGEMM, 8, 0, 40, 60);
    valu(i, 70, 71);
    valu(i, 72, 73);
    valu(i, 50, 1);
    CHECK(nops_at(g90a, i, 3) == 11 - 2);
  }
  // gfx942 / gfx950, XDL 8 passes: srcA N + 3 = 11 (gfx950 N + 4 = 12); srcC N + 1 = 9 (gfx950 N + 2 = 10); non-XDL: srcA N + 2, srcC N.
  {
    Program p;
    mfma(p, MatrixKind::XDL, 8, 0, 40, 60);
    mfma(p, MatrixKind::XDL, 8, 8, 0, 60);
    CHECK(nops_at(g942, p, 1) == 11);
    CHECK(nops_at(g950, p, 1) == 12);
    Program q;
    mfma(q, MatrixKind::XDL, 8, 0, 40, 60);
    mfma(q, MatrixKind::XDL, 8, 8, 40, 0);
    CHECK(nops_at(g942, q, 1) == 9);
    CHECK(nops_at(g950, q, 1) == 10);
    Program s;
    mfma(s, MatrixKind::SGEMM, 8, 0, 40, 60);
    mfma(s, MatrixKind::SGEMM, 8, 8, 40, 0);
    CHECK(nops_at(g942, s, 1) == 8);
    s.code[1].uses[2].role = RegRole::Plain;
    s.code[1].uses[0] = RegRange{0, 2, RegFile::Vgpr, RegRole::SrcA};
    CHECK(nops_at(g942, s, 1) == 10);
    // gfx950 with N = 2: N + 3.
    Program t;
    mfma(t, MatrixKind::XDL, 2, 0, 40, 60);
    valu(t, 50, 1);
    CHECK(nops_at(g950, t, 1) == 5);
  }
  // gfx908: v_accvgpr_read of an MFMA result 4 / 10 / 18; v_accvgpr_write then MFMA srcC 1, srcA 3.
  {
    Program p;
    mfma(p, MatrixKind::SGEMM, 8, 0, 40, 60, RegFile::Agpr);
    SchedInstr& rd = p.add(InstrClass::Valu, kAccRead);
    def(rd, RegFile::Vgpr, 5);
    use(rd, RegFile::Agpr, 1);
    CHECK(nops_at(g908, p, 1) == 10);
    Program q;
    SchedInstr& wr = q.add(InstrClass::Valu, kAccWrite);
    def(wr, RegFile::Agpr, 60);
    use(wr, RegFile::Vgpr, 5);
    mfma(q, MatrixKind::SGEMM, 8, 0, 40, 60, RegFile::Agpr);
    CHECK(nops_at(g908, q, 1) == 1);
    // MFMA reads srcC, then v_accvgpr_write overwrites it: 16x16 5.
    Program w;
    mfma(w, MatrixKind::SGEMM, 8, 0, 40, 60, RegFile::Agpr);
    SchedInstr& wr2 = w.add(InstrClass::Valu, kAccWrite);
    def(wr2, RegFile::Agpr, 61);
    CHECK(nops_at(g908, w, 1) == 5);
  }
  // DGEMM 16x16: VALU read 11 (gfx950 19), memory read 18, MFMA srcC 9 / srcA 11; any DGEMM then v_fma_f64: 2.
  {
    Program p;
    mfma(p, MatrixKind::DGEMM, 16, 0, 40, 60);
    valu(p, 50, 1);
    CHECK(nops_at(g90a, p, 1) == 11);
    CHECK(nops_at(g950, p, 1) == 19);
    Program m;
    mfma(m, MatrixKind::DGEMM, 16, 0, 40, 60);
    buffer_store(m, 1);
    CHECK(nops_at(g942, m, 1) == 18);
    Program f;
    mfma(f, MatrixKind::DGEMM, 4, 0, 40, 60);
    valu(f, 90, 91, kFma64);
    CHECK(nops_at(g90a, f, 1) == 2);
  }
  // VALU writes EXEC, then MFMA: 4. VALU writes a VGPR, then MFMA reads it: 2.
  {
    Program p;
    def(p.add(InstrClass::Valu, kVcmpx), RegFile::Sgpr, sched_reg::kExec, 2);
    mfma(p, MatrixKind::XDL, 4, 0, 40, 60);
    CHECK(nops_at(g942, p, 1) == 4);
    Program q;
    valu(q, 41, 9);
    mfma(q, MatrixKind::XDL, 4, 0, 40, 60);
    CHECK(nops_at(g90a, q, 1) == 2);
  }
  // gfx90a DMFMABetweenVALUWriteVMEMRead: VALU writes v5, an unrelated DGEMM, a VMEM reads v5: 2 - 1.
  {
    Program p;
    valu(p, 5, 9);
    mfma(p, MatrixKind::DGEMM, 4, 100, 140, 160);
    buffer_store(p, 5);
    CHECK(nops_at(g90a, p, 2) == 1);
    CHECK(nops_at(g942, p, 2) == 0);
  }
  // gfx90a: an MFMA reading srcC, then a VALU overwriting it: 4x4 1; gfx942 XDL 4 passes 3; SGEMM nothing.
  {
    Program p;
    mfma(p, MatrixKind::SGEMM, 2, 0, 40, 60);
    valu(p, 61, 9);
    CHECK(nops_at(g90a, p, 1) == 1);
    CHECK(nops_at(g942, p, 1) == 0);
    p.code[0].mfma_kind = MatrixKind::XDL;
    p.code[0].mfma_passes = 4;
    CHECK(nops_at(g942, p, 1) == 3);
  }
}

void test_hazards_flow() {
  const IsaTarget gfx9 = level(GfxLevel::Gfx9);
  Fixes f;
  // A loop: the VMEM at the head reads s4, which the end of the body writes with a VALU. The back edge brings the write in.
  {
    Program p;
    buffer_load(p, 0, 4);                                         // 0: head
    def(p.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 4);   // 1
    p.add(InstrClass::Sopp, kCondBranch).branch_target = 0;       // 2
    p.add(InstrClass::Sopp, kEndpgm);
    CHECK(hazards(gfx9, p, f) == SchedStatus::Ok);
    CHECK(f.f[0].nops == 4);   // 5 wait states minus the branch
    CHECK(f.f[2].empty());
  }
  // A forward branch over the writer: the join sees the write from the fall-through path.
  {
    Program p;
    p.add(InstrClass::Sopp, kCondBranch).branch_target = 2;
    def(p.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 4);
    buffer_load(p, 0, 4);
    CHECK(hazards(gfx9, p, f) == SchedStatus::Ok && f.f[2].nops == 5);
    // An unconditional jump over it: the write is not on any path to the target.
    p.code[0].flags = kJump;
    CHECK(hazards(gfx9, p, f) == SchedStatus::Ok && f.f[2].nops == 0);
  }
  // An entry reached from elsewhere: every wait-state hazard is waited out.
  {
    Program p;
    valu(p, 0, 1);
    SchedInstr& e = valu(p, 2, 3);
    e.flags |= kEntry;
    CHECK(hazards(gfx9, p, f) == SchedStatus::Ok && f.f[1].nops == 5);
    CHECK(hazards(cdna_target(Cdna::Gfx942), p, f) == SchedStatus::Ok && f.f[1].nops == 20);
  }
  // More writers in flight than the pass tracks (CDNA keeps them for 20 wait states): it waits all of them out instead.
  {
    Program p;
    for (uint16_t i = 0; i < 20; ++i) {
      SchedInstr& in = p.add(InstrClass::Valu);
      for (uint16_t k = 0; k < 4; ++k) def(in, RegFile::Vgpr, static_cast<uint16_t>(i * 8 + k * 2));
    }
    CHECK(hazards(cdna_target(Cdna::Gfx90a), p, f) == SchedStatus::Ok);
    uint32_t drains = 0;
    for (uint32_t i = 0; i < p.count; ++i) drains += f.f[i].nops == 20;
    CHECK(drains == 1);
    CHECK(hazards(level(GfxLevel::Gfx9), p, f) == SchedStatus::Ok);
    for (uint32_t i = 0; i < p.count; ++i) CHECK(f.f[i].nops == 0);
  }
  // Refusals and memory.
  {
    Program p;
    p.add(InstrClass::Wmma);
    CHECK(hazards(gfx9, p, f) == SchedStatus::NotOnTarget);
    TestAllocator alloc;
    CHECK(compute_hazards(alloc, gfx9, HazardOptions(), p.view(), ArrayView<HazardFix>(f.f, 3)) == SchedStatus::SizeMismatch);
    Program e;
    CHECK(hazards(gfx9, e, f) == SchedStatus::Ok);
  }
  {
    Program p;
    buffer_load(p, 0, 4);
    def(p.add(InstrClass::Valu, kReadlane), RegFile::Sgpr, 4);
    p.add(InstrClass::Sopp, kCondBranch).branch_target = 0;
    for (int64_t n = 0;; ++n) {
      TestAllocator alloc;
      alloc.fail_after = n;
      const SchedStatus st = compute_hazards(alloc, gfx9, HazardOptions(), p.view(), ArrayView<HazardFix>(f.f, p.count));
      CHECK(alloc.live == 0);
      if (st == SchedStatus::Ok) break;
      CHECK(st == SchedStatus::OutOfMemory);
      if (n > 16) {
        CHECK(false);
        break;
      }
    }
  }
}

// ---------------------------------------------------------------- emitting fixes, the branch offset bug, export priority

const char* name_at(const IsaTarget& t, ArrayView<const uint32_t> words, uint32_t* at) {
  DecodedInstruction d;
  if (decode_instruction(t, words.subview(*at), &d) != DecodeStatus::Ok) return "<bad>";
  *at += d.dwords;
  return d.name;
}

bool same(const char* a, const char* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

void test_emit_fix() {
  TestAllocator alloc;
  const IsaTarget gfx10 = level(GfxLevel::Gfx10);
  {
    AmdIsaAssembler a(alloc, gfx10);
    HazardFix fix;
    fix.nops = 18;
    fix.depctr = 0xFFE3;
    fix.v_mov_v0 = true;
    fix.s_mov_null = true;
    fix.vscnt0 = true;
    emit_hazard_fix(a, fix);
    CHECK(a.finish() == EncodeStatus::Ok);
    uint32_t at = 0;
    const ArrayView<const uint32_t> w = a.words();
    CHECK(same(name_at(gfx10, w, &at), "s_nop") && (w[0] & 0xFFFF) == 15);
    CHECK(same(name_at(gfx10, w, &at), "s_nop") && (w[1] & 0xFFFF) == 1);
    CHECK(same(name_at(gfx10, w, &at), "s_waitcnt_depctr") && (w[2] & 0xFFFF) == 0xFFE3);
    CHECK(same(name_at(gfx10, w, &at), "v_mov_b32"));
    CHECK(same(name_at(gfx10, w, &at), "s_mov_b32"));
    CHECK(same(name_at(gfx10, w, &at), "s_waitcnt_vscnt"));
    CHECK(at == a.size());
  }
  {
    const IsaTarget gfx11 = level(GfxLevel::Gfx11);
    AmdIsaAssembler a(alloc, gfx11);
    HazardFix fix;
    fix.v_nops = 1;
    emit_hazard_fix(a, fix);
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 1 && a.words()[0] == 0x7E000000u);
  }
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx9));
    HazardFix fix;
    fix.depctr = 0xFFFE;
    emit_hazard_fix(a, fix);
    CHECK(a.finish() == EncodeStatus::NotOnTarget);
  }
  CHECK(alloc.live == 0);
}

void test_branch_offset_bug() {
  TestAllocator alloc;
  const IsaTarget gfx10 = level(GfxLevel::Gfx10);
  // s_cbranch_scc0 over 63 s_nop, then s_endpgm; and a backward s_branch at the end to the start.
  AmdIsaAssembler a(alloc, gfx10);
  const uint32_t fwd = a.branch_forward(Sopp::s_cbranch_scc0);
  for (uint32_t i = 0; i < 63; ++i) a.sopp(Sopp::s_nop, 0);
  a.patch_branch(fwd, a.size());
  a.branch(Sopp::s_branch, 0);
  a.sopp(Sopp::s_endpgm);
  CHECK(a.finish() == EncodeStatus::Ok);
  CHECK((a.words()[0] & 0xFFFF) == 0x3F);
  List<uint32_t> out(alloc);
  CHECK(fix_branch_offset_bug(gfx10, a.words(), out) == SchedStatus::Ok);
  CHECK(out.count() == a.size() + 1);
  CHECK((out[0] & 0xFFFF) == 0x40);                         // now jumps over the inserted s_nop as well
  CHECK(out[1] == 0xBF800000u);                             // s_nop 0 right after the branch
  // The backward branch (at 64 -> 65) still reaches dword 0: 0 - (65 + 1) = -66.
  CHECK(static_cast<int16_t>(out[65] & 0xFFFF) == -66);
  CHECK(validate_code(gfx10, out.view()).status == DecodeStatus::Ok);
  // Other levels: a copy.
  AmdIsaAssembler b(alloc, level(GfxLevel::Gfx11));
  const uint32_t fwd11 = b.branch_forward(Sopp::s_cbranch_scc0);
  for (uint32_t i = 0; i < 63; ++i) b.sopp(Sopp::s_nop, 0);
  b.patch_branch(fwd11, b.size());
  b.sopp(Sopp::s_endpgm);
  CHECK(fix_branch_offset_bug(level(GfxLevel::Gfx11), b.words(), out) == SchedStatus::Ok && out.count() == b.size());
  // PC-relative code is refused; undecodable code too.
  AmdIsaAssembler c(alloc, gfx10);
  c.sop1(Sop1::s_getpc_b64, sgpr(0), Operand());
  c.sopp(Sopp::s_endpgm);
  CHECK(c.finish() == EncodeStatus::Ok);
  CHECK(fix_branch_offset_bug(gfx10, c.words(), out) == SchedStatus::PcRelative);
  const uint32_t garbage[1] = {0xFFFFFFFFu};
  CHECK(fix_branch_offset_bug(gfx10, ArrayView<const uint32_t>(garbage, 1), out) == SchedStatus::BadCode);
  // A 0x3F branch that leaves the code.
  AmdIsaAssembler e(alloc, gfx10);
  e.sopp(Sopp::s_cbranch_scc0, 0x3F);
  e.sopp(Sopp::s_endpgm);
  CHECK(fix_branch_offset_bug(gfx10, e.words(), out) == SchedStatus::BadCode);
  // Memory failure at every allocation index.
  for (int64_t n = 0;; ++n) {
    TestAllocator fail;
    fail.fail_after = n;
    List<uint32_t> o(fail);
    const SchedStatus st = fix_branch_offset_bug(gfx10, a.words(), o);
    if (st == SchedStatus::Ok) break;
    CHECK(st == SchedStatus::OutOfMemory);
    if (n > 16) {
      CHECK(false);
      break;
    }
  }
}

void test_export_priority() {
  TestAllocator alloc;
  const IsaTarget gfx115 = level(GfxLevel::Gfx11_5);
  CHECK(export_priority_required(gfx115) && !export_priority_required(level(GfxLevel::Gfx11)));
  AmdIsaAssembler a(alloc, gfx115);
  emit_export_priority_prologue(a);
  emit_export_priority_epilogue(a);
  CHECK(a.finish() == EncodeStatus::Ok && a.size() == 6);
  uint32_t at = 0;
  const ArrayView<const uint32_t> w = a.words();
  CHECK(same(name_at(gfx115, w, &at), "s_setprio") && (w[0] & 0xFFFF) == 2);
  CHECK(same(name_at(gfx115, w, &at), "s_setprio") && (w[1] & 0xFFFF) == 0);
  CHECK(same(name_at(gfx115, w, &at), "s_waitcnt") && decode_waitcnt(gfx115, static_cast<uint16_t>(w[2])).exp == 0);
  CHECK(same(name_at(gfx115, w, &at), "s_nop"));
  CHECK(same(name_at(gfx115, w, &at), "s_nop"));
  CHECK(same(name_at(gfx115, w, &at), "s_setprio") && (w[5] & 0xFFFF) == 2);
  AmdIsaAssembler b(alloc, level(GfxLevel::Gfx11));
  emit_export_priority_prologue(b);
  CHECK(b.finish() == EncodeStatus::NotOnTarget);
}

}  // namespace

int main() {
  test_waits_in_order();
  test_waits_out_of_order();
  test_waits_stores_and_exports();
  test_waits_gfx125_and_flow();
  test_waits_refusals_and_memory();
  test_waits_encode();
  test_hazards_gfx6_9();
  test_hazards_gfx10();
  test_hazards_gfx11_12();
  test_hazards_cdna();
  test_hazards_flow();
  test_emit_fix();
  test_branch_offset_bug();
  test_export_priority();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaScheduleTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaScheduleTest: all passed\n");
  return 0;
}

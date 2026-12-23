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

// Host test of the latency model (NvIsaLatency): the fixed rules of Kepler, Maxwell/Pascal and Volta/Hopper and the generated Turing,
// Ampere and Blackwell tables (NvIsaLatencyTables.inc), against values read off docs/Hardware/Nvidia/ShaderIsa.md 6.6 and
// ShaderIsa.Latencies.md by hand.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaLatency.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

SchedInstr op(SchedOp o) {
  SchedInstr i;
  i.op = o;
  i.dst[0] = SchedReg::gpr(0);
  i.src[0] = SchedReg::gpr(1);
  i.src[1] = SchedReg::gpr(2);
  return i;
}

bool named(const char* got, const char* want) { return got != nullptr && strcmp(got, want) == 0; }

void test_families() {
  CHECK(LatencyModel(gen(0x50)).family() == LatencyFamily::None && !LatencyModel(gen(0xc0)).scheduled());
  CHECK(LatencyModel(gen(0xe4)).family() == LatencyFamily::Kepler && LatencyModel(gen(0xf0)).family() == LatencyFamily::Kepler);
  CHECK(LatencyModel(gen(0x120)).family() == LatencyFamily::Maxwell && LatencyModel(gen(0x134)).family() == LatencyFamily::Maxwell);
  CHECK(LatencyModel(gen(0x140)).family() == LatencyFamily::Volta && LatencyModel(gen(0x180)).family() == LatencyFamily::Volta);
  CHECK(LatencyModel(gen(0x164)).family() == LatencyFamily::Turing);
  CHECK(LatencyModel(gen(0x172)).family() == LatencyFamily::Ampere && LatencyModel(gen(0x194)).family() == LatencyFamily::Ampere);
  CHECK(LatencyModel(gen(0x1a0)).family() == LatencyFamily::Blackwell && LatencyModel(gen(0x1b0)).family() == LatencyFamily::Blackwell);
  CHECK(LatencyModel(gen(0xe4)).max_stall() == 32 && LatencyModel(gen(0x120)).max_stall() == 15);
  CHECK(LatencyModel(gen(0xe4)).upper_bound() == 24 && LatencyModel(gen(0x120)).upper_bound() == 14 && LatencyModel(gen(0x140)).upper_bound() == 15);
  CHECK(LatencyModel(gen(0x164)).upper_bound() == 25 && LatencyModel(gen(0x172)).upper_bound() == 30 && LatencyModel(gen(0x1b0)).upper_bound() == 30);
  CHECK(!LatencyModel(gen(0xe4)).uses_scoreboards() && LatencyModel(gen(0x120)).uses_scoreboards());
}

void test_kepler() {
  const LatencyModel k(gen(0xe4));
  CHECK(k.raw(op(SchedOp::FAdd), 0, SchedFile::Gpr, nullptr, 0) == 9);
  CHECK(k.raw(op(SchedOp::Ipa), 0, SchedFile::Gpr, nullptr, 0) == 15 && k.raw(op(SchedOp::IMul), 0, SchedFile::Gpr, nullptr, 0) == 15);
  CHECK(k.raw(op(SchedOp::Ld), 0, SchedFile::Gpr, nullptr, 0) == 24 && k.raw(op(SchedOp::ALd), 0, SchedFile::Gpr, nullptr, 0) == 24);
  CHECK(k.raw(op(SchedOp::Tex), 0, SchedFile::Gpr, nullptr, 0) == 17 && k.raw(op(SchedOp::DFma), 0, SchedFile::Gpr, nullptr, 0) == 20);
  SchedInstr iadd = op(SchedOp::IAdd2);
  CHECK(k.raw(iadd, 0, SchedFile::Gpr, &iadd, 0) == 9);
  iadd.carry_out = true;
  CHECK(k.raw(iadd, 0, SchedFile::Carry, &iadd, 0) == 13);
  SchedInstr fadd = op(SchedOp::FAdd);
  CHECK(k.raw(fadd, 0, SchedFile::Pred, nullptr, 0) == 13 && k.raw(fadd, 0, SchedFile::Pred, &fadd, 0) == 9);   // guard 13, as a source 9
  CHECK(k.raw(op(SchedOp::ISetP), 0, SchedFile::Pred, &fadd, 0) == 13);
  CHECK(k.war(fadd, 0, fadd, 0, SchedFile::Gpr) == 4 && k.waw(op(SchedOp::Ld), 0, fadd, 0, SchedFile::Gpr) == 24);
  CHECK(!k.variable_latency(op(SchedOp::Ld)) && !k.needs_scoreboards(op(SchedOp::Ld)));
  CHECK(k.exec_latency(op(SchedOp::Tex)) == 17 && k.exec_latency(op(SchedOp::MemBar)) == 16 && k.exec_latency(op(SchedOp::Exit)) == 15);
  CHECK(k.exec_latency(op(SchedOp::Cont)) == 5 && LatencyModel(gen(0xf0)).exec_latency(op(SchedOp::Brk)) == 1);   // CONT/BRK: SM 3.0 only
  CHECK(!k.needs_trailing_nop(op(SchedOp::Tex)));   // Kepler has no trailing NOP rule
}

void test_maxwell_volta() {
  const LatencyModel m(gen(0x124));
  const SchedInstr fadd = op(SchedOp::FAdd);
  CHECK(m.raw(fadd, 0, SchedFile::Gpr, &fadd, 0) == 6 && m.raw(op(SchedOp::HFma2), 0, SchedFile::Gpr, &fadd, 0) == 13);
  CHECK(m.raw(op(SchedOp::FSetP), 0, SchedFile::Pred, &fadd, 0) == 13 && m.raw(op(SchedOp::HSetP2), 0, SchedFile::Pred, &fadd, 0) == 14);
  CHECK(m.raw(op(SchedOp::FSetP), 0, SchedFile::Pred, nullptr, 0) == 13);
  CHECK(m.raw(op(SchedOp::IAdd2), 0, SchedFile::Carry, &fadd, 0) == 6);
  CHECK(m.raw(op(SchedOp::Ld), 0, SchedFile::Gpr, &fadd, 0) == 1);   // scoreboarded
  CHECK(m.war(fadd, 0, fadd, 0, SchedFile::Gpr) == 4 && m.waw(op(SchedOp::HAdd2), 0, fadd, 0, SchedFile::Gpr) == 13);
  CHECK(m.variable_latency(op(SchedOp::Ld)) && m.variable_latency(op(SchedOp::MuFu)) && m.variable_latency(op(SchedOp::DAdd)));
  CHECK(m.variable_latency(op(SchedOp::IMul)) && m.variable_latency(op(SchedOp::PopC)) && m.variable_latency(op(SchedOp::S2R)));
  CHECK(!m.variable_latency(fadd) && !m.variable_latency(op(SchedOp::Xmad)) && !m.variable_latency(op(SchedOp::Mov)));
  CHECK(!m.variable_latency(op(SchedOp::Vote)) && !m.variable_latency(op(SchedOp::Sel)) && !m.variable_latency(op(SchedOp::PLop3)));
  CHECK(m.variable_latency(op(SchedOp::Bra)) && !m.needs_scoreboards(op(SchedOp::Bra)) && !m.needs_scoreboards(op(SchedOp::Exit)));
  CHECK(m.needs_scoreboards(op(SchedOp::Ld)));
  SchedInstr dfma_flag = op(SchedOp::FFma);
  dfma_flag.fp64 = true;
  CHECK(m.variable_latency(dfma_flag));
  CHECK(m.exec_latency(op(SchedOp::Bar)) == 13 && m.exec_latency(op(SchedOp::Ssy)) == 13 && m.exec_latency(op(SchedOp::OutFinal)) == 13);
  CHECK(m.exec_latency(fadd) == 1 && m.needs_trailing_nop(op(SchedOp::Exit)) && !m.needs_trailing_nop(fadd));

  const LatencyModel v(gen(0x140)), h(gen(0x180));
  CHECK(!v.variable_latency(op(SchedOp::IMad)) && !v.variable_latency(op(SchedOp::IMul)));   // fixed from SM 7.0
  CHECK(v.raw(op(SchedOp::HFma2), 0, SchedFile::Gpr, &fadd, 0) == 13 && h.raw(op(SchedOp::HFma2), 0, SchedFile::Gpr, &fadd, 0) == 6);
  CHECK(v.raw(op(SchedOp::HSetP2), 0, SchedFile::Pred, &fadd, 0) == 15 && h.raw(op(SchedOp::HSetP2), 0, SchedFile::Pred, &fadd, 0) == 13);
  CHECK(v.raw(op(SchedOp::DSetP), 0, SchedFile::Pred, nullptr, 0) == 15 && h.raw(op(SchedOp::DSetP), 0, SchedFile::Pred, nullptr, 0) == 13);
  CHECK(v.raw(op(SchedOp::ISetP), 0, SchedFile::Pred, nullptr, 0) == 13);
  CHECK(h.raw(op(SchedOp::IAdd3), 0, SchedFile::UGpr, &fadd, 0) == 12 && h.raw(op(SchedOp::ISetP), 0, SchedFile::UPred, &fadd, 0) == 11);
  CHECK(v.exec_latency(op(SchedOp::Bar)) == 5 && v.exec_latency(op(SchedOp::Nanosleep)) == 5 && v.exec_latency(op(SchedOp::CCtl)) == 11);
  CHECK(LatencyModel(gen(0x172)).exec_latency(op(SchedOp::MemBar)) == 6 && v.exec_latency(op(SchedOp::Bra)) == 1);
  CHECK(v.needs_trailing_nop(op(SchedOp::Bar)) && !v.needs_trailing_nop(op(SchedOp::Exit)) && !v.needs_trailing_nop(op(SchedOp::TtuMacroFuse)));
  CHECK(v.needs_trailing_nop(op(SchedOp::TtuGo)));
  CHECK(LatencyModel::sets_yield(SchedOp::Bar) && LatencyModel::sets_yield(SchedOp::BSync) && LatencyModel::sets_yield(SchedOp::Nanosleep));
  CHECK(!LatencyModel::sets_yield(SchedOp::Bra));
  CHECK(LatencyModel::scoreboard_exempt(SchedOp::TtuOpen) && LatencyModel::scoreboard_exempt(SchedOp::Pcnt) && !LatencyModel::scoreboard_exempt(SchedOp::TtuLd));
}

void test_turing() {
  const LatencyModel t(gen(0x164));
  const SchedInstr fadd = op(SchedOp::FAdd), iadd = op(SchedOp::IAdd3), dadd = op(SchedOp::DAdd);
  CHECK(named(t.category_name(fadd, SchedFile::Gpr, false, 0), "CoupledFMA") && named(t.category_name(iadd, SchedFile::Gpr, true, 0), "CoupledAlu"));
  CHECK(t.raw(fadd, 0, SchedFile::Gpr, &iadd, 0) == 5);    // reader CoupledAlu, writer CoupledFMA
  CHECK(t.raw(dadd, 0, SchedFile::Gpr, &iadd, 0) == 9);    // writer RedirectedFP64
  CHECK(t.raw(fadd, 0, SchedFile::Gpr, nullptr, 0) == 6);  // stand-in reader RedirectedFP64
  CHECK(t.raw(dadd, 0, SchedFile::Gpr, nullptr, 0) == 8);
  SchedInstr imad = op(SchedOp::IMad64);
  imad.src[2] = SchedReg::gpr(4, 2);
  CHECK(named(t.category_name(imad, SchedFile::Gpr, true, 0), "IMADWideAB") && named(t.category_name(imad, SchedFile::Gpr, true, 2), "IMADWideLower"));
  CHECK(named(t.category_name(imad, SchedFile::Gpr, false, 0), "IMADWideUpper") && t.category_name(imad, SchedFile::Gpr, true, 3) == nullptr);
  SchedInstr cs2r = op(SchedOp::CS2R);
  CHECK(named(t.category_name(cs2r, SchedFile::Gpr, false, 0), "CoupledAlu"));
  cs2r.dst[0] = SchedReg::gpr(0, 2);
  CHECK(named(t.category_name(cs2r, SchedFile::Gpr, false, 0), "CoupledDisp64"));
  SchedInstr hmma = op(SchedOp::Hmma);
  hmma.mma_shape = MmaShape::M16N8K16;
  CHECK(named(t.category_name(hmma, SchedFile::Gpr, false, 0), "RedirectedHMMA_16816") && t.needs_scoreboards(hmma));
  CHECK(t.raw(hmma, 0, SchedFile::Gpr, &iadd, 0) == 22);
  hmma.mma_shape = MmaShape::M8N8K4;
  CHECK(t.category_name(hmma, SchedFile::Gpr, false, 0) == nullptr && t.raw(hmma, 0, SchedFile::Gpr, &iadd, 0) == 25);   // not allowed: the bound
  SchedInstr imma = op(SchedOp::Imma);
  CHECK(t.raw(imma, 0, SchedFile::Gpr, &imma, 2) == 4 && t.raw(imma, 0, SchedFile::Gpr, &imma, 0) == 10);   // the read_idx == 2 row
  SchedInstr bmov = op(SchedOp::BMov);
  CHECK(named(t.category_name(bmov, SchedFile::Gpr, false, 0), "BMov"));
  bmov.dst[0] = SchedReg::barrier(1);
  CHECK(named(t.category_name(bmov, SchedFile::Gpr, false, 0), "Decoupled"));
  SchedInstr r2ur = op(SchedOp::R2UR);
  CHECK(named(t.category_name(r2ur, SchedFile::Gpr, true, 0), "Decoupled") && t.category_name(r2ur, SchedFile::Gpr, false, 0) == nullptr);
  // Scoreboards (SM75Latency::needs_scoreboards).
  CHECK(t.needs_scoreboards(dadd) && t.needs_scoreboards(op(SchedOp::Ld)) && !t.needs_scoreboards(fadd) && !t.needs_scoreboards(iadd));
  SchedInstr uiadd = iadd;
  uiadd.uniform = true;
  uiadd.dst[0] = SchedReg::ugpr(0);
  CHECK(!t.needs_scoreboards(uiadd) && named(t.category_name(uiadd, SchedFile::UGpr, false, 0), "Udp"));
  SchedInstr ur2ur = r2ur;
  ur2ur.uniform = true;
  CHECK(t.needs_scoreboards(ur2ur) && named(t.category_name(ur2ur, SchedFile::UGpr, false, 0), "R2UR"));
  // The uniform placeholders: a vector instruction reading a UGPR, bindless or not.
  SchedInstr mov = op(SchedOp::Mov);
  mov.src[0] = SchedReg::ugpr(3);
  CHECK(named(t.category_name(mov, SchedFile::UGpr, true, 0), "VectorCoupled"));
  mov.bindless_sources = 1;
  CHECK(named(t.category_name(mov, SchedFile::UGpr, true, 0), "VectorCoupledBindless"));
  SchedInstr ld = op(SchedOp::Ld);
  CHECK(named(t.category_name(ld, SchedFile::UGpr, true, 0), "VectorDecoupled"));
  // Uniform RAW: Udp -> VectorCoupled 6 (URegLatencySM75::read_after_write).
  mov.bindless_sources = 0;
  CHECK(t.raw(uiadd, 0, SchedFile::UGpr, &mov, 0) == 6);
  CHECK(t.raw(uiadd, 0, SchedFile::UGpr, nullptr, 0) == 12);   // stand-in Uldc reader of a Udp write
  // Predicates: RegLatencySM75::pred_read_after_write; guard reads use GuardPredicate.
  SchedInstr isetp = op(SchedOp::ISetP);
  CHECK(t.raw(isetp, 0, SchedFile::Pred, nullptr, 0) == 12);   // reader GuardPredicate (Decoupled | GuardPredicate row), writer CoupledAlu
  CHECK(t.raw(isetp, 0, SchedFile::Pred, &iadd, 0) == 4);
  // WAW with pred(has_pred, a, b): RegLatencySM75::pred_write_after_write, writer2 IMADWide*, writer1 CoupledAlu: 1 + 2 when predicated.
  SchedInstr imad_w = op(SchedOp::IMad64);
  CHECK(t.waw(isetp, 0, imad_w, 0, SchedFile::Pred) == 2);
  isetp.guard = 1;
  CHECK(t.waw(isetp, 0, imad_w, 0, SchedFile::Pred) == 3);
  CHECK(t.war_bound(fadd, 0, SchedFile::Gpr) >= t.war(fadd, 0, iadd, 0, SchedFile::Gpr));
  CHECK(t.waw_bound(dadd, 0, SchedFile::Gpr) >= t.waw(dadd, 0, fadd, 0, SchedFile::Gpr));
}

void test_ampere_blackwell() {
  const LatencyModel a(gen(0x172));
  const SchedInstr fadd = op(SchedOp::FAdd), iadd = op(SchedOp::IAdd3);
  CHECK(a.raw(fadd, 0, SchedFile::Gpr, &iadd, 0) == 5);
  SchedInstr hadd = op(SchedOp::HAdd2);
  CHECK(named(a.category_name(hadd, SchedFile::Gpr, false, 0), "FP16"));
  hadd.f32 = true;
  CHECK(named(a.category_name(hadd, SchedFile::Gpr, false, 0), "FP16_F32"));
  SchedInstr imma = op(SchedOp::Imma);
  imma.mma_shape = MmaShape::M16N8K32;
  imma.mma_src = MmaType::I8;
  CHECK(named(a.category_name(imma, SchedFile::Gpr, false, 0), "MMA_2x_collect"));
  imma.mma_src = MmaType::I4;
  CHECK(a.category_name(imma, SchedFile::Gpr, false, 0) == nullptr);
  imma.mma_shape = MmaShape::M8N8K16;
  CHECK(named(a.category_name(imma, SchedFile::Gpr, false, 0), "IMMA_88"));
  SchedInstr hmma = op(SchedOp::Hmma);
  hmma.mma_shape = MmaShape::M16N8K8;
  hmma.mma_dst = MmaType::F32;
  hmma.mma_src = MmaType::F16;
  CHECK(named(a.category_name(hmma, SchedFile::Gpr, false, 0), "MMA_1x_collect"));
  hmma.mma_src = MmaType::BF16;
  CHECK(a.category_name(hmma, SchedFile::Gpr, false, 0) == nullptr);
  SchedInstr mov = op(SchedOp::Mov);
  mov.src[0] = SchedReg::ugpr(3);
  CHECK(named(a.category_name(mov, SchedFile::UGpr, true, 0), "Coupled"));
  mov.uniform = true;
  CHECK(named(a.category_name(mov, SchedFile::UGpr, true, 0), "Umov"));
  SchedInstr vote = op(SchedOp::Vote);
  CHECK(a.category_name(vote, SchedFile::UPred, false, 0) == nullptr);
  vote.uniform = true;
  CHECK(named(a.category_name(vote, SchedFile::UPred, false, 0), "VoteU"));
  // UPred guard (stand-in UGuard) after a Udp write: 11.
  SchedInstr uisetp = op(SchedOp::ISetP);
  uisetp.uniform = true;
  CHECK(a.raw(uisetp, 0, SchedFile::UPred, nullptr, 0) == 11);
  // PredLatencySM80: FSETP (Coupled) to a Coupled reader 4.
  CHECK(a.raw(op(SchedOp::FSetP), 0, SchedFile::Pred, &iadd, 0) == 4);

  const LatencyModel b(gen(0x1b0));
  CHECK(named(b.category_name(fadd, SchedFile::Gpr, false, 0), "Fma") && named(b.category_name(iadd, SchedFile::Gpr, true, 0), "Alu"));
  CHECK(b.raw(fadd, 0, SchedFile::Gpr, &iadd, 0) == 6);           // 5 from the matrix + max(0, 0, 1)
  SchedInstr bh = op(SchedOp::Hmma);
  CHECK(named(b.category_name(bh, SchedFile::Gpr, false, 0), "Hmma"));
  CHECK(b.raw(bh, 0, SchedFile::Gpr, &iadd, 0) == 28);            // 19 + 9
  CHECK(b.needs_scoreboards(bh) && b.needs_scoreboards(op(SchedOp::Ld)) && !b.needs_scoreboards(fadd));
  CHECK(b.waw(bh, 0, fadd, 0, SchedFile::Gpr) >= 9);              // + max(adjust) = 9 on top of the matrix
  // Uniform RAW: Udp writer to a Udp reader 4 + 1.
  SchedInstr uiadd = iadd;
  uiadd.uniform = true;
  CHECK(b.raw(uiadd, 0, SchedFile::UGpr, &uiadd, 0) == 5);
  CHECK(LatencyModel(gen(0x1a0)).raw(fadd, 0, SchedFile::Gpr, &iadd, 0) == 6);   // SM 10.x uses the same tables and correction
}

}  // namespace

int main() {
  test_families();
  test_kepler();
  test_maxwell_volta();
  test_turing();
  test_ampere_blackwell();
  if (g_failed != 0) {
    printf("NvIsaLatencyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaLatencyTest: all passed\n");
  return 0;
}

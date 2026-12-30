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

// The Evergreen / Cayman assembler (AMD/EvergreenNorthernIslands/AmdEvergreenIsa) against docs/Hardware/AMD/EvergreenNorthernIslands.md
// 11.10 and the Opcodes companion: whole programs whose words were worked out by hand from the field tables (CF list, ALU clause,
// export, END_OF_PROGRAM on Evergreen and CF_END on Cayman), the trans slot, literals, kcache locking, bank swizzles, fetch clauses
// (4-word alignment, 16 instructions, a read of what the clause writes), IF / ELSE / ENDIF with their targets, pop counts and stack
// size, and every refusal. Programs are also run on the shader-core model (tests/FakeAmdEvergreenShaderCore.hpp), which checks the
// slot, port and constant rules independently.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenShaderCore.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenIsa.hpp"

using namespace hardware::amd_evergreen::isa;
using drivertest::DmaArena;
using drivertest::EvergreenShaderCore;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint32_t> words_of(const ByteBuffer& b) {
  std::vector<uint32_t> w(b.size() / 4);
  const ConstByteView v = b.view();
  for (size_t i = 0; i < w.size(); ++i)
    w[i] = uint32_t{v[4 * i]} | uint32_t{v[4 * i + 1]} << 8 | uint32_t{v[4 * i + 2]} << 16 | uint32_t{v[4 * i + 3]} << 24;
  return w;
}

bool same(const std::vector<uint32_t>& got, const std::vector<uint32_t>& want) {
  bool ok = got.size() == want.size();
  if (!ok) printf("  %zu words, expected %zu\n", got.size(), want.size());
  for (size_t i = 0; i < got.size() && i < want.size(); ++i)
    if (got[i] != want[i]) {
      printf("  word %zu: 0x%08X, expected 0x%08X\n", i, got[i], want[i]);
      ok = false;
    }
  return ok;
}

AluInst inst(AluOp op, uint32_t gpr, uint32_t chan, AluSrc a = AluSrc::zero(), AluSrc b = AluSrc::zero(), AluSrc c = AluSrc::zero()) {
  AluInst in;
  in.op = op;
  in.dst_gpr = static_cast<uint8_t>(gpr);
  in.dst_chan = static_cast<uint8_t>(chan);
  in.src[0] = a;
  in.src[1] = b;
  in.src[2] = c;
  return in;
}

IsaStatus alu1(AmdEvergreenAssembler& a, const AluInst& in) { return a.alu(ArrayView<const AluInst>(&in, 1)); }
template <size_t N>
IsaStatus aluN(AmdEvergreenAssembler& a, const AluInst (&g)[N]) { return a.alu(ArrayView<const AluInst>(g, N)); }

constexpr uint8_t kXyzw[4] = {0, 1, 2, 3};

// MOV R1.x, R0.y; export R1 to colour 0. Worked out from the Opcodes companion section 1:
//   CF0 ALU: ADDR 2 (word 4 in 2-word units), COUNT-1 0, CF_INST ALU (8) at [29:26], BARRIER.
//   CF1 EXPORT_DONE (0x54) at [29:22], RW_GPR 1 at [21:15], ELEM_SIZE 3 at [31:30], SEL 0,1,2,3, BARRIER, END_OF_PROGRAM [21].
//   ALU: SRC0 GPR 0 CHAN 1 [11:10], SRC1 0, LAST; MOV 0x19 at [17:7], WRITE_MASK [4], DST_GPR 1 [27:21].
void simple_program() {
  DmaArena arena;
  {
    AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
    CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::gpr(0, 1))) == IsaStatus::Ok);
    CHECK(a.exp(ExportType::Pixel, 0, 1, kXyzw) == IsaStatus::Ok);
    ByteBuffer code(arena);
    IsaProgramInfo info;
    CHECK(a.finish(code, &info) == IsaStatus::Ok);
    CHECK(same(words_of(code), {0x00000002u, 0xA0000000u, 0xC0008000u, 0x95200688u, 0x80000400u, 0x00200C90u}));
    CHECK(info.num_gprs == 2);
    CHECK(info.stack_size == 0);
    CHECK(info.cf_count == 2);
    CHECK(info.code_words == 6);
  }
  {
    // Cayman: no END_OF_PROGRAM, CF_END (0x20) after the export, so the clause starts at word 6 (ADDR 3).
    AmdEvergreenAssembler a(arena, IsaGeneration::Cayman, false, false);
    CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::gpr(0, 1))) == IsaStatus::Ok);
    CHECK(a.exp(ExportType::Pixel, 0, 1, kXyzw) == IsaStatus::Ok);
    ByteBuffer code(arena);
    IsaProgramInfo info;
    CHECK(a.finish(code, &info) == IsaStatus::Ok);
    CHECK(same(words_of(code), {0x00000003u, 0xA0000000u, 0xC0008000u, 0x95000688u, 0u, 0x88000000u, 0x80000400u, 0x00200C90u}));
    CHECK(info.cf_count == 3);
  }
  {
    // A vertex shader without flow still needs one stack entry (11.10).
    AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, true);
    CHECK(a.exp(ExportType::Position, 60, 0, kXyzw) == IsaStatus::Ok);
    ByteBuffer code(arena);
    IsaProgramInfo info;
    CHECK(a.finish(code, &info) == IsaStatus::Ok);
    CHECK(info.stack_size == 1);
    // POS export: TYPE 1 [14:13], ARRAY_BASE 60.
    CHECK(same(words_of(code), {0xC000203Cu, 0x95200688u}));
  }
}

// The trans slot, literals, constants.
void groups() {
  DmaArena arena;
  AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
  // x, y, and a trans-only RECIP of a literal; the trans instruction comes last and carries LAST.
  const AluInst g[3] = {inst(AluOp::Mov, 2, 0, AluSrc::literal(0x3F800000)), inst(AluOp::Mov, 2, 1, AluSrc::literal(0x40000000)),
                        inst(AluOp::RecipIeee, 2, 2, AluSrc::literal(0x40800000))};
  CHECK(aluN(a, g) == IsaStatus::Ok);
  // Three instructions on channel x of the vector unit: the second goes to the trans slot, the third finds no slot.
  const AluInst xxx[3] = {inst(AluOp::Mov, 3, 0, AluSrc::gpr(1, 0)), inst(AluOp::Mov, 4, 0, AluSrc::gpr(1, 1)),
                          inst(AluOp::Mov, 5, 0, AluSrc::gpr(1, 2))};
  CHECK(aluN(a, xxx) == IsaStatus::SlotTaken);
  CHECK(a.status() == IsaStatus::Ok);   // a refused group leaves the program as it was
  const AluInst xx[2] = {inst(AluOp::Mov, 3, 0, AluSrc::gpr(1, 0)), inst(AluOp::Mov, 4, 0, AluSrc::gpr(1, 1))};
  CHECK(aluN(a, xx) == IsaStatus::Ok);
  // Five literals.
  const AluInst lits[5] = {inst(AluOp::Mov, 3, 0, AluSrc::literal(1)), inst(AluOp::Mov, 3, 1, AluSrc::literal(2)),
                           inst(AluOp::Mov, 3, 2, AluSrc::literal(3)), inst(AluOp::Mov, 3, 3, AluSrc::literal(4)),
                           inst(AluOp::Mov, 4, 0, AluSrc::literal(5))};
  CHECK(aluN(a, lits) == IsaStatus::TooManyLiterals);
  // Three (constant, channel pair) reads.
  const AluInst consts[3] = {inst(AluOp::Mov, 3, 0, AluSrc::constant(0, 0, 0)), inst(AluOp::Mov, 3, 1, AluSrc::constant(0, 1, 0)),
                             inst(AluOp::Mov, 3, 2, AluSrc::constant(0, 2, 0))};
  CHECK(aluN(a, consts) == IsaStatus::ConstantReads);
  // The same constant pair twice is one read.
  const AluInst pair[2] = {inst(AluOp::Mov, 3, 0, AluSrc::constant(0, 5, 0)), inst(AluOp::Mov, 3, 1, AluSrc::constant(0, 5, 1))};
  CHECK(aluN(a, pair) == IsaStatus::Ok);
  // Four different GPRs on channel x, read by the three sources of one MULADD and another one: every swizzle has a cycle with two.
  const AluInst ports[2] = {inst(AluOp::MuladdIeee, 6, 0, AluSrc::gpr(1, 0), AluSrc::gpr(2, 0), AluSrc::gpr(3, 0)),
                            inst(AluOp::MuladdIeee, 6, 1, AluSrc::gpr(4, 0), AluSrc::gpr(5, 0), AluSrc::gpr(7, 0))};
  CHECK(aluN(a, ports) == IsaStatus::ReadPorts);
  // A DOT4 without its four slots.
  const AluInst dot[3] = {inst(AluOp::Dot4Ieee, 6, 0, AluSrc::gpr(1, 0), AluSrc::gpr(2, 0)),
                          inst(AluOp::Dot4Ieee, 6, 1, AluSrc::gpr(1, 1), AluSrc::gpr(2, 1)),
                          inst(AluOp::Dot4Ieee, 6, 2, AluSrc::gpr(1, 2), AluSrc::gpr(2, 2))};
  CHECK(aluN(a, dot) == IsaStatus::BadGroup);
  // Cayman-only on Evergreen, a GPR above 123, abs on a three-operand source, a predicate without its update bits.
  CHECK(alu1(a, inst(AluOp::MulInt24, 3, 0, AluSrc::gpr(1, 0), AluSrc::gpr(1, 1))) == IsaStatus::NotOnFamily);
  AluInst absolute = inst(AluOp::MuladdIeee, 3, 0, AluSrc::gpr(1, 0), AluSrc::gpr(1, 1), AluSrc::gpr(1, 2).absolute());
  CHECK(alu1(a, absolute) == IsaStatus::BadOperand);
  AluInst pred = inst(AluOp::PredSetne, 3, 0, AluSrc::gpr(1, 0));
  CHECK(a.if_begin(pred) == IsaStatus::BadOperand);
  CHECK(a.status() == IsaStatus::BadOperand);
  CHECK(alu1(a, inst(AluOp::Mov, 3, 0, AluSrc::gpr(1, 0))) == IsaStatus::BadOperand);   // a failed assembler stays failed
}

void gpr_limit() {
  DmaArena arena;
  AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
  CHECK(alu1(a, inst(AluOp::Mov, 124, 0, AluSrc::gpr(1, 0))) == IsaStatus::TooLarge);
  CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::gpr(124, 0))) == IsaStatus::TooLarge);
  CHECK(alu1(a, inst(AluOp::Mov, 123, 0, AluSrc::gpr(123, 0))) == IsaStatus::Ok);
}

// Literal words follow the group, padded to an even count; the model checks the encoding and runs it.
void literals_and_trans_run() {
  DmaArena arena;
  for (const IsaGeneration gen : {IsaGeneration::Evergreen, IsaGeneration::Cayman}) {
    const bool cayman = gen == IsaGeneration::Cayman;
    AmdEvergreenAssembler a(arena, gen, !cayman, false);
    const AluInst g[3] = {inst(AluOp::Mov, 2, 0, AluSrc::literal(0x3F800000)), inst(AluOp::Mov, 2, 1, AluSrc::literal(0x40000000)),
                          inst(AluOp::Add, 2, 3, AluSrc::literal(0x40400000), AluSrc::one())};
    CHECK(aluN(a, g) == IsaStatus::Ok);
    if (!cayman) {
      CHECK(alu1(a, inst(AluOp::RecipIeee, 3, 0, AluSrc::literal(0x40800000))) == IsaStatus::Ok);
    } else {
      // Cayman: RECIP in x, y and z with the same sources.
      AluInst r[3] = {inst(AluOp::RecipIeee, 3, 0, AluSrc::literal(0x40800000)), inst(AluOp::RecipIeee, 3, 1, AluSrc::literal(0x40800000)),
                      inst(AluOp::RecipIeee, 3, 2, AluSrc::literal(0x40800000))};
      r[1].write = r[2].write = false;
      CHECK(aluN(a, r) == IsaStatus::Ok);
      const AluInst lone = inst(AluOp::RecipIeee, 3, 0, AluSrc::literal(0x40800000));
      CHECK(alu1(a, lone) == IsaStatus::BadGroup);
      AluInst differ[3] = {r[0], r[1], r[2]};
      differ[2].src[0] = AluSrc::literal(0x40000000);
      CHECK(aluN(a, differ) == IsaStatus::BadGroup);
    }
    CHECK(a.exp(ExportType::Pixel, 0, 2, kXyzw) == IsaStatus::Ok);
    ByteBuffer code(arena);
    IsaProgramInfo info;
    CHECK(a.finish(code, &info) == IsaStatus::Ok);
    const std::vector<uint32_t> w = words_of(code);
    EvergreenShaderCore core(cayman);
    CHECK(core.run(w));
    CHECK(core.problems == 0);
    for (const std::string& n : core.notes) printf("  model: %s\n", n.c_str());
    const EvergreenShaderCore::Export* e = core.find_export(0, 0);
    CHECK(e != nullptr);
    if (e) {
      CHECK(e->lane[0].v[0] == 0x3F800000u);
      CHECK(e->lane[0].v[1] == 0x40000000u);
      CHECK(e->lane[0].v[3] == 0x40800000u);
      CHECK(e->done);
    }
    CHECK(core.reg(0, 3).v[0] == 0x3E800000u);
    CHECK(core.groups == 2);
    if (!cayman) {
      // Evergreen layout: CF ALU, EXPORT_DONE (EOP); group 1 = 3 instructions + 4 literal words (3 literals padded to 4), group 2 =
      // 1 instruction + 2 literal words.
      CHECK(w.size() == 4 + 6 + 4 + 2 + 2);
      CHECK(w[4 + 6] == 0x3F800000u && w[4 + 7] == 0x40000000u && w[4 + 8] == 0x40400000u && w[4 + 9] == 0u);
      CHECK((w[1] >> 18 & 0x7F) == 3 + 2 + 1 + 1 - 1);   // slots: instructions plus literal pairs
    }
  }
}

// Constants through the kcache: two lines of one bank lock in one set, a third line in the second.
void kcache() {
  DmaArena arena;
  AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
  CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::constant(0, 3, 0))) == IsaStatus::Ok);
  CHECK(alu1(a, inst(AluOp::Mov, 1, 1, AluSrc::constant(0, 17, 1))) == IsaStatus::Ok);
  CHECK(alu1(a, inst(AluOp::Mov, 1, 2, AluSrc::constant(1, 40, 2))) == IsaStatus::Ok);
  CHECK(alu1(a, inst(AluOp::Mov, 1, 3, AluSrc::constant(2, 0, 3))) == IsaStatus::Ok);   // a third bank: a new clause
  CHECK(a.exp(ExportType::Pixel, 0, 1, kXyzw) == IsaStatus::Ok);
  ByteBuffer code(arena);
  IsaProgramInfo info;
  CHECK(a.finish(code, &info) == IsaStatus::Ok);
  const std::vector<uint32_t> w = words_of(code);
  CHECK(info.cf_count == 3);
  // Clause 1: set 0 bank 0 lines 0-1 (mode LOCK_2), set 1 bank 1 line 2 (mode LOCK_1).
  CHECK((w[0] >> 22 & 0xF) == 0 && (w[0] >> 30) == 2 && (w[1] >> 2 & 0xFF) == 0);
  CHECK((w[0] >> 26 & 0xF) == 1 && (w[1] & 3) == 1 && (w[1] >> 10 & 0xFF) == 2);
  CHECK((w[2] >> 22 & 0xF) == 2 && (w[2] >> 30) == 1);
  EvergreenShaderCore core(false);
  core.constants.resize(3);
  for (auto& b : core.constants) b.resize(64);
  core.constants[0][3].v[0] = 11;
  core.constants[0][17].v[1] = 22;
  core.constants[1][40].v[2] = 33;
  core.constants[2][0].v[3] = 44;
  CHECK(core.run(w));
  CHECK(core.problems == 0);
  const EvergreenShaderCore::Export* e = core.find_export(0, 0);
  CHECK(e && e->lane[1].v[0] == 11 && e->lane[1].v[1] == 22 && e->lane[1].v[2] == 33 && e->lane[1].v[3] == 44);
}

// Fetch clauses: alignment, 16 per clause, a read of a register the clause writes starts another; VTX only with a vertex cache.
void fetches() {
  DmaArena arena;
  for (const bool vertex_cache : {true, false}) {
    AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, vertex_cache, true);
    for (uint32_t i = 0; i < 17; ++i) {
      VtxInst v;
      v.buffer = static_cast<uint8_t>(144 + i);
      v.dst_gpr = static_cast<uint8_t>(1 + i);
      CHECK(a.vtx(v) == IsaStatus::Ok);
    }
    TexInst t;
    t.src_gpr = 1;
    t.dst_gpr = 20;
    CHECK(a.tex(t) == IsaStatus::Ok);
    TexInst raw;
    raw.src_gpr = 20;   // written by the clause before: a new clause
    raw.dst_gpr = 21;
    CHECK(a.tex(raw) == IsaStatus::Ok);
    CHECK(a.exp(ExportType::Position, 60, 21, kXyzw) == IsaStatus::Ok);
    ByteBuffer code(arena);
    IsaProgramInfo info;
    CHECK(a.finish(code, &info) == IsaStatus::Ok);
    const std::vector<uint32_t> w = words_of(code);
    EvergreenShaderCore core(false);
    core.vertex_buffers.resize(17, std::vector<EvergreenShaderCore::Vec>(4));
    for (uint32_t i = 0; i < 17; ++i)
      for (uint32_t l = 0; l < 4; ++l) core.vertex_buffers[i][l] = EvergreenShaderCore::fvec(float(i), float(l), 0, 1);
    for (uint32_t l = 0; l < 4; ++l) core.gpr0[l].v[0] = l;
    CHECK(core.run(w));
    for (const std::string& n : core.notes) printf("  model: %s\n", n.c_str());
    CHECK(core.problems == 0);
    // Without a vertex cache the fetches go in TEX clauses (and VTX then joins the texture clause: 16 + 1+1, then 1).
    if (vertex_cache) {
      CHECK(core.vtx_clauses == 2 && core.tex_clauses == 2);
    } else {
      CHECK(core.vtx_clauses == 0 && core.tex_clauses == 3);
    }
    CHECK(core.reg(2, 17).v[0] == EvergreenShaderCore::fbits(16.f));
    CHECK(core.reg(2, 17).v[1] == EvergreenShaderCore::fbits(2.f));
  }
  // Cayman: no VTX clause and no mega-fetch.
  AmdEvergreenAssembler c(arena, IsaGeneration::Cayman, false, true);
  VtxInst v;
  v.buffer = 144;
  v.dst_gpr = 1;
  CHECK(c.vtx(v) == IsaStatus::Ok);
  CHECK(c.exp(ExportType::Position, 60, 1, kXyzw) == IsaStatus::Ok);
  ByteBuffer code(arena);
  IsaProgramInfo info;
  CHECK(c.finish(code, &info) == IsaStatus::Ok);
  EvergreenShaderCore core(true);
  core.vertex_buffers.resize(1, std::vector<EvergreenShaderCore::Vec>(4, EvergreenShaderCore::fvec(5, 6, 7, 8)));
  CHECK(core.run(words_of(code)));
  CHECK(core.problems == 0);
  CHECK(core.tex_clauses == 1);
  // Bad fetch operands.
  AmdEvergreenAssembler bad(arena, IsaGeneration::Evergreen, true, false);
  TexInst t;
  t.dst_sel[0] = 6;
  CHECK(bad.tex(t) == IsaStatus::BadOperand);
  AmdEvergreenAssembler bad2(arena, IsaGeneration::Evergreen, true, false);
  TexInst t2;
  t2.src_gpr = 124;
  CHECK(bad2.tex(t2) == IsaStatus::TooLarge);
}

// IF / ELSE / ENDIF: ALU_PUSH_BEFORE with the predicate, JUMP to the ELSE, ELSE to after the POP; run on the model with a mixed
// condition.
void flow() {
  DmaArena arena;
  for (const IsaGeneration gen : {IsaGeneration::Evergreen, IsaGeneration::Cayman}) {
    const bool cayman = gen == IsaGeneration::Cayman;
    AmdEvergreenAssembler a(arena, gen, !cayman, false);
    AluInst p = inst(AluOp::PredSetne, 2, 0, AluSrc::gpr(0, 0), AluSrc::zero());
    p.write = false;
    p.update_exec_mask = p.update_pred = true;
    CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::zero())) == IsaStatus::Ok);
    CHECK(a.if_begin(p) == IsaStatus::Ok);
    CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::literal(0x3F800000))) == IsaStatus::Ok);
    CHECK(a.if_begin(p) == IsaStatus::Ok);   // nested, same condition
    CHECK(alu1(a, inst(AluOp::Mov, 1, 1, AluSrc::literal(0x40000000))) == IsaStatus::Ok);
    CHECK(a.if_end() == IsaStatus::Ok);
    CHECK(a.exp(ExportType::Pixel, 0, 1, kXyzw) == IsaStatus::BadFlow);   // not inside IF
    AmdEvergreenAssembler b(arena, gen, !cayman, false);
    CHECK(alu1(b, inst(AluOp::Mov, 1, 0, AluSrc::zero())) == IsaStatus::Ok);
    CHECK(b.if_begin(p) == IsaStatus::Ok);
    CHECK(alu1(b, inst(AluOp::Mov, 1, 0, AluSrc::literal(0x3F800000))) == IsaStatus::Ok);
    CHECK(b.if_begin(p) == IsaStatus::Ok);
    CHECK(alu1(b, inst(AluOp::Mov, 1, 1, AluSrc::literal(0x40000000))) == IsaStatus::Ok);
    CHECK(b.if_end() == IsaStatus::Ok);
    CHECK(b.if_else() == IsaStatus::Ok);
    CHECK(alu1(b, inst(AluOp::Mov, 1, 2, AluSrc::literal(0x40400000))) == IsaStatus::Ok);
    CHECK(b.if_end() == IsaStatus::Ok);
    CHECK(b.exp(ExportType::Pixel, 0, 1, kXyzw) == IsaStatus::Ok);
    ByteBuffer code(arena);
    IsaProgramInfo info;
    CHECK(b.finish(code, &info) == IsaStatus::Ok);
    // Two pushes: Evergreen 2 + 1 elements, Cayman 2 + 3; four elements per entry.
    CHECK(info.stack_size == (cayman ? 2u : 1u));
    const std::vector<uint32_t> w = words_of(code);
    EvergreenShaderCore core(cayman);
    core.gpr0[0].v[0] = EvergreenShaderCore::fbits(1.f);
    core.gpr0[1].v[0] = 0;
    core.gpr0[2].v[0] = EvergreenShaderCore::fbits(-3.f);
    core.gpr0[3].v[0] = 0;
    CHECK(core.run(w));
    for (const std::string& n : core.notes) printf("  model: %s\n", n.c_str());
    CHECK(core.problems == 0);
    const EvergreenShaderCore::Export* e = core.find_export(0, 0);
    CHECK(e != nullptr);
    if (e) {
      for (const uint32_t l : {0u, 2u}) {
        CHECK(e->lane[l].v[0] == 0x3F800000u);
        CHECK(e->lane[l].v[1] == 0x40000000u);
        CHECK(e->lane[l].v[2] == 0u);
      }
      for (const uint32_t l : {1u, 3u}) {
        CHECK(e->lane[l].v[0] == 0u);
        CHECK(e->lane[l].v[1] == 0u);
        CHECK(e->lane[l].v[2] == 0x40400000u);
      }
    }
    // All lanes false: the JUMP skips the THEN part; all true: the ELSE jumps over its part.
    for (const float value : {0.f, 5.f}) {
      EvergreenShaderCore all(cayman);
      for (auto& g : all.gpr0) g.v[0] = EvergreenShaderCore::fbits(value);
      CHECK(all.run(w));
      CHECK(all.problems == 0);
      const EvergreenShaderCore::Export* x = all.find_export(0, 0);
      CHECK(x && x->lane[3].v[0] == (value != 0.f ? 0x3F800000u : 0u) && x->lane[3].v[2] == (value != 0.f ? 0u : 0x40400000u));
    }
  }
  // Refusals.
  AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
  CHECK(a.if_else() == IsaStatus::BadFlow);
  AmdEvergreenAssembler b(arena, IsaGeneration::Evergreen, true, false);
  CHECK(b.if_end() == IsaStatus::BadFlow);
  AmdEvergreenAssembler c(arena, IsaGeneration::Evergreen, true, false);
  AluInst p = inst(AluOp::PredSetne, 2, 0, AluSrc::gpr(0, 0), AluSrc::zero());
  p.write = false;
  p.update_exec_mask = p.update_pred = true;
  CHECK(c.if_begin(p) == IsaStatus::Ok);
  CHECK(c.if_else() == IsaStatus::Ok);
  CHECK(c.if_else() == IsaStatus::BadFlow);
  AmdEvergreenAssembler d(arena, IsaGeneration::Evergreen, true, false);
  CHECK(d.if_begin(p) == IsaStatus::Ok);
  ByteBuffer code(arena);
  IsaProgramInfo info;
  CHECK(d.finish(code, &info) == IsaStatus::BadFlow);
  CHECK(code.size() == 0);
  AmdEvergreenAssembler e(arena, IsaGeneration::Evergreen, true, false);
  uint32_t opened = 0;
  while (e.if_begin(p) == IsaStatus::Ok) ++opened;
  CHECK(opened == kMaxFlowDepth);
  CHECK(e.status() == IsaStatus::TooLarge);
}

// A clause holds 128 slots: the 129th instruction opens another.
void clause_limit() {
  DmaArena arena;
  AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
  for (uint32_t i = 0; i < 129; ++i) CHECK(alu1(a, inst(AluOp::Mov, 1, i & 3, AluSrc::gpr(0, 0))) == IsaStatus::Ok);
  CHECK(a.exp(ExportType::Pixel, 0, 1, kXyzw) == IsaStatus::Ok);
  ByteBuffer code(arena);
  IsaProgramInfo info;
  CHECK(a.finish(code, &info) == IsaStatus::Ok);
  CHECK(info.cf_count == 3);
  const std::vector<uint32_t> w = words_of(code);
  CHECK((w[1] >> 18 & 0x7F) == 127);
  CHECK((w[3] >> 18 & 0x7F) == 0);
  EvergreenShaderCore core(false);
  CHECK(core.run(w));
  CHECK(core.problems == 0);
  CHECK(core.groups == 129);
}

// An out-of-memory allocator fails the assembler cleanly.
void out_of_memory() {
  DmaArena arena;
  arena.fail_after(0);
  AmdEvergreenAssembler a(arena, IsaGeneration::Evergreen, true, false);
  CHECK(alu1(a, inst(AluOp::Mov, 1, 0, AluSrc::gpr(0, 0))) == IsaStatus::OutOfMemory);
  CHECK(a.status() == IsaStatus::OutOfMemory);
}

}  // namespace

int main() {
  simple_program();
  groups();
  gpr_limit();
  literals_and_trans_run();
  kcache();
  fetches();
  flow();
  clause_limit();
  out_of_memory();
  if (g_failed != 0) {
    printf("AmdEvergreenIsaTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenIsaTest: passed\n");
  return 0;
}

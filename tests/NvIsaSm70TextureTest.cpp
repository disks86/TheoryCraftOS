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

// Host test of the SM 7.0+ texture, surface, ray-tracing and matrix instructions (NvIsaSm70Texture.cpp): TEX, TLD, TLD4, TMML, TXD, TXQ,
// SULD, SUST, SUATOM, LDSM, MOVM, the TTU operations, HMMA and IMMA of docs/Hardware/Nvidia/ShaderIsa.Sm70Volta.md, on Volta, Turing,
// Ampere, Hopper and Blackwell A and B. Expected words are worked out by hand from the tables; every refusal path is tried.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kVolta = gen(0x140);      // SM 7.0
static const Generation kTuring = gen(0x162);     // SM 7.5
static const Generation kAmpere = gen(0x172);     // SM 8.6
static const Generation kHopper = gen(0x180);     // SM 9.0
static const Generation kBlackwellA = gen(0x1a0); // SM 10.0
static const Generation kBlackwellB = gen(0x1b0); // SM 12.0
static const Generation kPascal = gen(0x134);     // SM 6.x: not this encoder

static uint64_t f(const InstructionBits& i, uint32_t lo, uint32_t width) { return i.get(lo, width); }

template <typename Op>
static Sm70Status enc(const Generation& g, const Op& op, InstructionBits* out) {
  *out = InstructionBits(128);
  return Sm70Encoder(g).encode(op, out);
}
template <typename Op>
static InstructionBits ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(128);
  const Sm70Status status = Sm70Encoder(g).encode(op, &out);
  if (status != Sm70Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  if (out.overlapped()) {
    printf("FAILED line %d: a field was written twice\n", line);
    ++g_failed;
  }
  if (f(out, 105, 23) != 0) {
    printf("FAILED line %d: control fields written\n", line);
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm70Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
  return out;
}
#define OK(g, op) ok(g, op, __LINE__)

static void test_tex() {
  // TEX.B R4, R2, RZ, 2D, RGBA on Turing, worked out in full: opcode 0x361, guard PT (14:12 = 7), dst0 4, src0 2, src1 RZ, bit 59 (.B),
  // dim 2D = 1 at 63:61; dst1 none = 255 at 71:64, mask 0xf at 75:72, fault PT = 7 at 83:81, eviction Normal = 1 at 86:84.
  Sm70Tex tex;
  tex.dst0 = Sm70Dst::r(4);
  tex.src0 = Sm70Src::r(2);
  InstructionBits i = OK(kTuring, tex);
  CHECK(i.low() == 0x280000ff02047361ull && i.high() == 0x1e0fffull);
  CHECK(OK(kVolta, tex).low() == i.low());   // the same on Volta
  // Every modifier on Turing.
  tex.dst1 = Sm70Dst::r(5);
  tex.src1 = Sm70Src::r(3);
  tex.fault = 3;
  tex.scalar = true;
  tex.dim = Sm70TexDim::ArrayCube;
  tex.channel_mask = 0x5;
  tex.lod = Sm70LodMode::BiasClamp;
  tex.deriv = Sm70DerivMode::NonDivergent;
  tex.offset = Sm70TexOffset::AddOffI;
  tex.z_cmpr = true;
  tex.nodep = true;
  tex.eviction = Sm70Eviction::Last;
  i = OK(kTuring, tex);
  CHECK(f(i, 64, 8) == 5 && f(i, 32, 8) == 3 && f(i, 81, 3) == 3 && f(i, 60, 1) == 1 && f(i, 61, 3) == 7 && f(i, 72, 4) == 5 &&
        f(i, 87, 3) == 5 && f(i, 77, 1) == 1 && f(i, 76, 1) == 1 && f(i, 78, 1) == 1 && f(i, 90, 1) == 1 && f(i, 84, 3) == 2 &&
        f(i, 91, 1) == 0);
  // Blackwell A: opcode 0xd61 with bit 91, URZ (255, 8 bits) at 47:40 and 55:48, offset mode 57:56, derivative mode 77:76, the LOD mode
  // split: bit 0 in 59, bits 3:1 in 89:87 (BiasClamp 5: 1 and 2).
  tex.deriv = Sm70DerivMode::ForceDivergent;
  i = OK(kBlackwellA, tex);
  CHECK(f(i, 0, 12) == 0xd61 && f(i, 91, 1) == 1 && f(i, 40, 8) == 255 && f(i, 48, 8) == 255 && f(i, 56, 2) == 1 && f(i, 76, 2) == 2 &&
        f(i, 59, 1) == 1 && f(i, 87, 3) == 2 && f(i, 78, 1) == 1);
  tex.lod = Sm70LodMode::Lod;   // 3: bit 59 = 1, 89:87 = 1
  CHECK(f(OK(kBlackwellA, tex), 59, 1) == 1 && f(OK(kBlackwellA, tex), 87, 3) == 1);
  tex.lod = Sm70LodMode::Bias;  // 2: bit 59 = 0, 89:87 = 1
  CHECK(f(OK(kBlackwellA, tex), 59, 1) == 0 && f(OK(kBlackwellA, tex), 87, 3) == 1);
  // ForceDivergent exists only on SM 10.x, DerivXY only from SM 12.0, neither before SM 10.0.
  CHECK(enc(kBlackwellB, tex, &i) == Sm70Status::WrongGeneration);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::WrongGeneration);
  tex.deriv = Sm70DerivMode::DerivXY;
  CHECK(enc(kBlackwellA, tex, &i) == Sm70Status::WrongGeneration);
  CHECK(f(OK(kBlackwellB, tex), 76, 2) == 3);
  tex.deriv = Sm70DerivMode::Auto;
  // PerPx is not encodable for TEX.
  tex.offset = Sm70TexOffset::PerPx;
  CHECK(enc(kTuring, tex, &i) == Sm70Status::BadOperand);
  CHECK(enc(kBlackwellA, tex, &i) == Sm70Status::BadOperand);
  tex.offset = Sm70TexOffset::None;
  // Constant-buffer handle c[2][0x30]: opcode 0xb60, offset / 4 = 12 in 53:40, buffer 2 in 58:54; no bit 59.
  tex.tex = Sm70TexRef::cbuf(2, 0x30);
  i = OK(kVolta, tex);
  CHECK(f(i, 0, 12) == 0xb60 && f(i, 40, 14) == 12 && f(i, 54, 5) == 2 && f(i, 59, 1) == 0);
  CHECK(enc(kBlackwellA, tex, &i) == Sm70Status::WrongGeneration);   // the SM 10.0 fields overlap the reference
  tex.tex = Sm70TexRef::cbuf(2, 0x32);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::OutOfRange);
  tex.tex = Sm70TexRef::cbuf(32, 0x30);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::OutOfRange);
  tex.tex = Sm70TexRef::cbuf(31, 0xfffc);
  i = OK(kTuring, tex);
  CHECK(f(i, 40, 14) == 0x3fff && f(i, 54, 5) == 31);
  tex.tex = Sm70TexRef::handle_in_register();
  // Operand refusals.
  tex.channel_mask = 0;
  CHECK(enc(kTuring, tex, &i) == Sm70Status::OutOfRange);
  tex.channel_mask = 0x10;
  CHECK(enc(kTuring, tex, &i) == Sm70Status::OutOfRange);
  tex.channel_mask = 0xf;
  tex.dim = static_cast<Sm70TexDim>(6);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::OutOfRange);
  tex.dim = Sm70TexDim::D3;
  tex.fault = 8;
  CHECK(enc(kTuring, tex, &i) == Sm70Status::BadRegister);
  tex.fault = kSm70True;
  tex.src0 = Sm70Src::ur(1);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::BadOperand);
  tex.src0 = Sm70Src::r(2).negated();
  CHECK(enc(kTuring, tex, &i) == Sm70Status::BadModifier);
  tex.src0 = Sm70Src::r(254);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::BadRegister);
  tex.src0 = Sm70Src::r(2);
  tex.lod = static_cast<Sm70LodMode>(6);
  CHECK(enc(kTuring, tex, &i) == Sm70Status::OutOfRange);
  tex.lod = Sm70LodMode::Auto;
  CHECK(enc(kPascal, tex, &i) == Sm70Status::WrongGeneration);
}

static void test_tld_tld4() {
  // TLD.B.LZ R0, R2, R3 (2D, multisample) on Turing: 0x367, LOD Zero = 1 at 89:87, multisample at 78.
  Sm70Tld tld;
  tld.dst0 = Sm70Dst::r(0);
  tld.src0 = Sm70Src::r(2);
  tld.src1 = Sm70Src::r(3);
  tld.multisample = true;
  InstructionBits i = OK(kTuring, tld);
  CHECK(f(i, 0, 12) == 0x367 && f(i, 59, 1) == 1 && f(i, 87, 3) == 1 && f(i, 78, 1) == 1 && f(i, 77, 1) == 0 && f(i, 32, 8) == 3 &&
        f(i, 64, 8) == 255 && f(i, 81, 3) == 7);
  // SM 12.0 moves the multisample bit to 77; SM 10.0 keeps 78; both use 0xd67 and the LOD split (Zero: bit 59 = 1, 89:87 = 0).
  i = OK(kBlackwellB, tld);
  CHECK(f(i, 0, 12) == 0xd67 && f(i, 77, 1) == 1 && f(i, 78, 1) == 0 && f(i, 59, 1) == 1 && f(i, 87, 3) == 0 && f(i, 91, 1) == 1);
  i = OK(kBlackwellA, tld);
  CHECK(f(i, 78, 1) == 1 && f(i, 77, 1) == 0);
  tld.offset = Sm70TexOffset::AddOffI;
  CHECK(f(OK(kAmpere, tld), 76, 1) == 1 && f(OK(kBlackwellA, tld), 56, 2) == 1);
  tld.tex = Sm70TexRef::cbuf(1, 8);
  i = OK(kAmpere, tld);
  CHECK(f(i, 0, 12) == 0xb66 && f(i, 40, 14) == 2 && f(i, 54, 5) == 1);
  tld.offset = Sm70TexOffset::PerPx;
  CHECK(enc(kAmpere, tld, &i) == Sm70Status::BadOperand);

  // TLD4 (gather of component 2, per-pixel offsets, depth compare) on Ampere: 0x364, PerPx = 2 at 77:76, comp at 88:87.
  Sm70Tld4 tld4;
  tld4.dst0 = Sm70Dst::r(8);
  tld4.dst1 = Sm70Dst::r(10);
  tld4.src0 = Sm70Src::r(2);
  tld4.src1 = Sm70Src::r(4);
  tld4.component = 2;
  tld4.offset = Sm70TexOffset::PerPx;
  tld4.z_cmpr = true;
  i = OK(kAmpere, tld4);
  CHECK(f(i, 0, 12) == 0x364 && f(i, 76, 2) == 2 && f(i, 87, 2) == 2 && f(i, 78, 1) == 1 && f(i, 64, 8) == 10 && f(i, 16, 8) == 8);
  i = OK(kBlackwellA, tld4);
  CHECK(f(i, 0, 12) == 0xd64 && f(i, 91, 1) == 1 && f(i, 76, 2) == 2 && f(i, 40, 8) == 255);
  tld4.component = 4;
  CHECK(enc(kAmpere, tld4, &i) == Sm70Status::OutOfRange);
  tld4.component = 0;
  tld4.offset = static_cast<Sm70TexOffset>(3);
  CHECK(enc(kAmpere, tld4, &i) == Sm70Status::OutOfRange);
  tld4.offset = Sm70TexOffset::None;
  tld4.tex = Sm70TexRef::cbuf(0, 0x40);
  CHECK(f(OK(kVolta, tld4), 0, 12) == 0xb63);
}

static void test_tmml_txd_txq() {
  // TMML.B R2, R4 (LOD query, 2D, mask RG) on Turing: 0x36a, NDV at 77, no fault field.
  Sm70Tmml tmml;
  tmml.dst0 = Sm70Dst::r(2);
  tmml.src0 = Sm70Src::r(4);
  tmml.deriv = Sm70DerivMode::NonDivergent;
  InstructionBits i = OK(kTuring, tmml);
  CHECK(f(i, 0, 12) == 0x36a && f(i, 59, 1) == 1 && f(i, 72, 4) == 3 && f(i, 77, 1) == 1 && f(i, 81, 3) == 0 && f(i, 84, 3) == 0);
  // SM 10.0: the same opcode and bit 59, one uniform register at 47:40, the derivative mode at 77:76.
  i = OK(kBlackwellA, tmml);
  CHECK(f(i, 0, 12) == 0x36a && f(i, 59, 1) == 1 && f(i, 40, 8) == 255 && f(i, 48, 8) == 0 && f(i, 76, 2) == 1 && f(i, 91, 1) == 0);
  tmml.tex = Sm70TexRef::cbuf(3, 4);
  CHECK(f(OK(kTuring, tmml), 0, 12) == 0xb69);

  // TXD.B with an immediate offset: 0x36d; SM 10.0 0xd6d with the offset mode at 57:56.
  Sm70Txd txd;
  txd.dst0 = Sm70Dst::r(0);
  txd.src0 = Sm70Src::r(4);
  txd.src1 = Sm70Src::r(8);
  txd.offset = Sm70TexOffset::AddOffI;
  txd.fault = 1;
  i = OK(kHopper, txd);
  CHECK(f(i, 0, 12) == 0x36d && f(i, 76, 1) == 1 && f(i, 81, 3) == 1 && f(i, 32, 8) == 8);
  i = OK(kBlackwellB, txd);
  CHECK(f(i, 0, 12) == 0xd6d && f(i, 56, 2) == 1 && f(i, 76, 1) == 0 && f(i, 91, 1) == 1 && f(i, 48, 8) == 255);
  txd.tex = Sm70TexRef::cbuf(0, 0);
  CHECK(f(OK(kHopper, txd), 0, 12) == 0xb6c);
  CHECK(enc(kBlackwellB, txd, &i) == Sm70Status::WrongGeneration);

  // TXQ.B R0, R2, TEX_HEADER_TEXTURE_TYPE: 0x370, query 1 at 63:62.
  Sm70Txq txq;
  txq.dst0 = Sm70Dst::r(0);
  txq.src = Sm70Src::r(2);
  txq.query = Sm70TexQuery::TextureType;
  txq.channel_mask = 0x1;
  i = OK(kAmpere, txq);
  CHECK(f(i, 0, 12) == 0x370 && f(i, 59, 1) == 1 && f(i, 62, 2) == 1 && f(i, 24, 8) == 2 && f(i, 72, 4) == 1 && f(i, 64, 8) == 255);
  i = OK(kBlackwellA, txq);
  CHECK(f(i, 0, 12) == 0x370 && f(i, 40, 8) == 255);
  txq.tex = Sm70TexRef::cbuf(4, 0x100);
  i = OK(kAmpere, txq);
  CHECK(f(i, 0, 12) == 0xb6f && f(i, 40, 14) == 0x40 && f(i, 54, 5) == 4 && f(i, 59, 1) == 0);
  CHECK(enc(kBlackwellA, txq, &i) == Sm70Status::WrongGeneration);
  txq.tex = Sm70TexRef::cbuf(4, 0x101);
  CHECK(enc(kAmpere, txq, &i) == Sm70Status::OutOfRange);
  txq.tex = Sm70TexRef::handle_in_register();
  txq.query = static_cast<Sm70TexQuery>(3);
  CHECK(enc(kAmpere, txq, &i) == Sm70Status::OutOfRange);
  txq.query = Sm70TexQuery::SamplerPos;
  txq.channel_mask = 0;
  CHECK(enc(kAmpere, txq, &i) == Sm70Status::OutOfRange);
}

static void test_surfaces() {
  // SULD.P.2D.RGBA R4, [R2], R3 on Turing: 0x998, mask 0xf at 75:72, dim 2D = 3 at 63:61, weak: scope CTA 0 (78:77), order weak 1 (80:79).
  Sm70SuLd suld;
  suld.dst = Sm70Dst::r(4);
  suld.coord = Sm70Src::r(2);
  suld.handle = Sm70Src::r(3);
  InstructionBits i = OK(kTuring, suld);
  CHECK(f(i, 0, 12) == 0x998 && f(i, 16, 8) == 4 && f(i, 24, 8) == 2 && f(i, 64, 8) == 3 && f(i, 72, 4) == 0xf && f(i, 61, 3) == 3 &&
        f(i, 77, 2) == 0 && f(i, 79, 2) == 1 && f(i, 84, 3) == 1 && f(i, 81, 3) == 7);
  // Binary B64, strong GPU on Ampere (combined 0x7), with a fault predicate; SM 12.0 adds URZ at 55:48.
  suld.access.formatted = false;
  suld.access.type = Sm70MemType::B64;
  suld.order = Sm70MemOrder::Strong;
  suld.scope = Sm70MemScope::Gpu;
  suld.fault = 0;
  i = OK(kAmpere, suld);
  CHECK(f(i, 0, 12) == 0x99a && f(i, 73, 3) == 5 && f(i, 72, 1) == 0 && f(i, 77, 4) == 7 && f(i, 81, 3) == 0);
  i = OK(kBlackwellB, suld);
  CHECK(f(i, 48, 8) == 255 && f(i, 0, 12) == 0x99a);
  CHECK(f(OK(kBlackwellA, suld), 48, 8) == 0);   // only from SM 12.0
  suld.access.formatted = true;
  suld.access.channel_mask = 0x7;   // RGB: not a surface mask
  CHECK(enc(kTuring, suld, &i) == Sm70Status::OutOfRange);
  suld.access.channel_mask = 0x3;
  CHECK(f(OK(kTuring, suld), 72, 4) == 3);
  suld.dim = static_cast<Sm70ImageDim>(6);
  CHECK(enc(kTuring, suld, &i) == Sm70Status::OutOfRange);
  suld.dim = Sm70ImageDim::D1Buffer;
  suld.handle = Sm70Src::unused();
  CHECK(enc(kTuring, suld, &i) == Sm70Status::BadOperand);
  suld.handle = Sm70Src::r(3);
  suld.access.formatted = false;
  suld.access.type = static_cast<Sm70MemType>(7);
  CHECK(enc(kTuring, suld, &i) == Sm70Status::OutOfRange);

  // SUST.D.3D.B128 [R2], R8, R3: 0x99e, data at 39:32.
  Sm70SuSt sust;
  sust.coord = Sm70Src::r(2);
  sust.data = Sm70Src::r(8);
  sust.handle = Sm70Src::r(3);
  sust.dim = Sm70ImageDim::D3;
  sust.access.formatted = false;
  sust.access.type = Sm70MemType::B128;
  i = OK(kVolta, sust);
  CHECK(f(i, 0, 12) == 0x99e && f(i, 32, 8) == 8 && f(i, 73, 3) == 6 && f(i, 61, 3) == 5 && f(i, 16, 8) == 0);
  sust.access.formatted = true;
  CHECK(f(OK(kVolta, sust), 0, 12) == 0x99c);
  sust.data = Sm70Src::unused();
  CHECK(enc(kVolta, sust, &i) == Sm70Status::BadOperand);

  // SURED.ADD (no destination): 0x3a0, the operation in 89:87; type I64 = 5 in 75:73 (3-bit table); .BA (72) clear.
  Sm70SuAtom atom;
  atom.coord = Sm70Src::r(2);
  atom.data = Sm70Src::r(4);
  atom.handle = Sm70Src::r(3);
  atom.op = Sm70AtomOp::Max;
  atom.type = Sm70AtomType::I64;
  i = OK(kAmpere, atom);
  CHECK(f(i, 0, 12) == 0x3a0 && f(i, 87, 3) == 2 && f(i, 73, 3) == 5 && f(i, 72, 1) == 0 && f(i, 16, 8) == 255 && f(i, 77, 4) == 7);
  atom.op = Sm70AtomOp::Exch;   // 8 does not fit the reduction's 3-bit field
  CHECK(enc(kAmpere, atom, &i) == Sm70Status::OutOfRange);
  atom.op = Sm70AtomOp::CmpExch;
  CHECK(enc(kAmpere, atom, &i) == Sm70Status::BadOperand);
  // SUATOM.CAS R6: 0x396, no operation field.
  atom.dst = Sm70Dst::r(6);
  atom.type = Sm70AtomType::U32;
  i = OK(kAmpere, atom);
  CHECK(f(i, 0, 12) == 0x396 && f(i, 87, 4) == 0 && f(i, 16, 8) == 6 && f(i, 73, 3) == 0);
  // SUATOM.EXCH.F32 with a result: 0x394, 4-bit operation 8 at 90:87, F32 = 3 even on Hopper (surface: always the 3-bit table).
  atom.op = Sm70AtomOp::Exch;
  atom.type = Sm70AtomType::F32;
  i = OK(kHopper, atom);
  CHECK(f(i, 0, 12) == 0x394 && f(i, 87, 4) == 8 && f(i, 73, 3) == 3);
  atom.type = Sm70AtomType::F16x2;
  CHECK(f(OK(kHopper, atom), 73, 3) == 4);
  atom.type = Sm70AtomType::F64;
  CHECK(f(OK(kHopper, atom), 73, 3) == 6);
  atom.op = static_cast<Sm70AtomOp>(10);
  CHECK(enc(kHopper, atom, &i) == Sm70Status::OutOfRange);
}

static void test_ldsm_movm() {
  // LDSM.16.MT88.4 R4, [R2+UR5+0x40] on Turing: 0x83b, UR5 at 37:32, offset 63:40, count 4 = 2 at 73:72, MT8N8 = 1 at 79:78, bit 91.
  Sm70Ldsm ldsm;
  ldsm.dst = Sm70Dst::r(4);
  ldsm.addr = Sm70Src::r(2);
  ldsm.uniform_addr = Sm70Src::ur(5);
  ldsm.offset = 0x40;
  ldsm.mat_count = 4;
  ldsm.transposed = true;
  InstructionBits i = OK(kTuring, ldsm);
  CHECK(f(i, 0, 12) == 0x83b && f(i, 16, 8) == 4 && f(i, 24, 8) == 2 && f(i, 32, 6) == 5 && f(i, 40, 24) == 0x40 && f(i, 72, 2) == 2 &&
        f(i, 78, 2) == 1 && f(i, 91, 1) == 1);
  ldsm.uniform_addr = Sm70Src::zero();
  ldsm.mat_count = 2;
  ldsm.transposed = false;
  ldsm.offset = -16;
  i = OK(kAmpere, ldsm);
  CHECK(f(i, 32, 6) == 63 && f(i, 91, 1) == 0 && f(i, 72, 2) == 1 && f(i, 78, 2) == 0 && f(i, 40, 24) == 0xfffff0);
  // SM 10.0: 8-bit uniform register, URZ = 255.
  i = OK(kBlackwellA, ldsm);
  CHECK(f(i, 32, 8) == 255);
  ldsm.uniform_addr = Sm70Src::ur(70);
  CHECK(f(OK(kBlackwellA, ldsm), 32, 8) == 70);
  CHECK(enc(kAmpere, ldsm, &i) == Sm70Status::BadRegister);   // UR70 does not exist before SM 10.0
  ldsm.uniform_addr = Sm70Src::zero();
  ldsm.mat_count = 3;
  CHECK(enc(kAmpere, ldsm, &i) == Sm70Status::OutOfRange);
  ldsm.mat_count = 1;
  CHECK(f(OK(kAmpere, ldsm), 72, 2) == 0);
  ldsm.offset = 0x800000;
  CHECK(enc(kAmpere, ldsm, &i) == Sm70Status::OutOfRange);
  ldsm.offset = 0;
  CHECK(enc(kVolta, ldsm, &i) == Sm70Status::WrongGeneration);

  Sm70Movm movm;
  movm.dst = Sm70Dst::r(9);
  movm.src = Sm70Src::r(7);
  i = OK(kAmpere, movm);
  CHECK(i.low() == 0x0000000007097000ull + 0x23a && i.high() == 0);
  CHECK(enc(kVolta, movm, &i) == Sm70Status::WrongGeneration);
  movm.src = Sm70Src::unused();
  CHECK(enc(kAmpere, movm, &i) == Sm70Status::BadOperand);
}

static void test_ttu() {
  Sm70TtuOpen open;
  open.dual = true;
  InstructionBits i = OK(kTuring, open);
  CHECK(i.low() == 0x73d0 && i.high() == 0x100);
  Sm70TtuSt st;
  st.src0 = Sm70Src::r(8);
  st.src1 = Sm70Src::r(9);
  st.offset = 0x1234;
  i = OK(kAmpere, st);
  CHECK(f(i, 0, 12) == 0x3d1 && f(i, 64, 8) == 8 && f(i, 32, 8) == 9 && f(i, 40, 16) == 0x1234);
  st.src1 = Sm70Src::unused();
  CHECK(enc(kAmpere, st, &i) == Sm70Status::BadOperand);
  Sm70TtuLd ld;
  ld.dst0 = Sm70Dst::r(2);
  ld.offset = 0xffff;
  ld.close = true;
  i = OK(kAmpere, ld);
  CHECK(f(i, 0, 12) == 0x3d2 && f(i, 16, 8) == 2 && f(i, 64, 8) == 255 && f(i, 81, 3) == 7 && f(i, 40, 16) == 0xffff && f(i, 74, 1) == 1);
  ld.dst1 = Sm70Dst::r(3);
  CHECK(f(OK(kAmpere, ld), 64, 8) == 3);
  Sm70TtuGo go;
  go.guard = Sm70Pred::p(1, true);
  i = OK(kAmpere, go);
  CHECK(i.low() == 0x93d3 && i.high() == 0);
  Sm70TtuMacroFuse fuse;
  fuse.imm = 31;
  i = OK(kAmpere, fuse);
  CHECK(f(i, 0, 12) == 0x9d4 && f(i, 40, 5) == 31);
  fuse.imm = 32;
  CHECK(enc(kAmpere, fuse, &i) == Sm70Status::OutOfRange);
  CHECK(enc(kPascal, go, &i) == Sm70Status::WrongGeneration);
}

static void test_mma() {
  // HMMA.16816.F32 R0, R4, R8, R12 on Ampere: 0x23c; M16N8K16 = 1 split as bit 0 in 75, bit 1 in 78; F32 accumulator at 76; F16 = 0 at 83:82.
  Sm70Hmma hmma;
  hmma.dst = Sm70Dst::r(0);
  hmma.src0 = Sm70Src::r(4);
  hmma.src1 = Sm70Src::r(8);
  hmma.src2 = Sm70Src::r(12);
  hmma.size = Sm70HmmaSize::M16N8K16;
  InstructionBits i = OK(kAmpere, hmma);
  CHECK(i.low() == 0x000000080400723cull && i.high() == ((1ull << 11) | (1ull << 12) | 12));
  hmma.size = Sm70HmmaSize::M16N8K4;   // 2: bit 75 = 0, bit 78 = 1
  hmma.dst_type = Sm70MmaFloat::F16;
  i = OK(kAmpere, hmma);
  CHECK(f(i, 75, 1) == 0 && f(i, 78, 1) == 1 && f(i, 76, 1) == 0);
  CHECK(enc(kTuring, hmma, &i) == Sm70Status::WrongGeneration);   // M16N8K4 from SM 8.0
  hmma.size = Sm70HmmaSize::M16N8K8;
  i = OK(kTuring, hmma);
  CHECK(f(i, 75, 1) == 0 && f(i, 78, 1) == 0);
  // Hopper: the uniform predicate UPT stored as 7 - 7 = 0 at 89:87, not inverted.
  i = OK(kHopper, hmma);
  CHECK(f(i, 87, 4) == 0);
  CHECK(enc(kVolta, hmma, &i) == Sm70Status::WrongGeneration);
  hmma.src_type = Sm70MmaFloat::BF16;
  CHECK(enc(kAmpere, hmma, &i) == Sm70Status::BadOperand);
  hmma.src_type = Sm70MmaFloat::F16;
  hmma.dst_type = Sm70MmaFloat::TF32;
  CHECK(enc(kAmpere, hmma, &i) == Sm70Status::BadOperand);
  hmma.dst_type = Sm70MmaFloat::F32;
  hmma.src2 = Sm70Src::unused();
  CHECK(enc(kAmpere, hmma, &i) == Sm70Status::BadOperand);
  hmma.src2 = Sm70Src::r(12);
  hmma.size = static_cast<Sm70HmmaSize>(3);
  CHECK(enc(kAmpere, hmma, &i) == Sm70Status::OutOfRange);

  // IMMA.16832.S4.U8.SAT on Ampere: 0x237, bit 74 set; M16N8K32 = 5: bit 0 in 75, bits 2:1 = 2 in 86:85; A signed (76), A 4-bit (83).
  Sm70Imma imma;
  imma.dst = Sm70Dst::r(16);
  imma.src0 = Sm70Src::r(4);
  imma.src1 = Sm70Src::r(6);
  imma.src2 = Sm70Src::r(16);
  imma.size = Sm70ImmaSize::M16N8K32;
  imma.a = Sm70ImmaType{4, true};
  imma.b = Sm70ImmaType{8, false};
  imma.saturate = true;
  i = OK(kAmpere, imma);
  CHECK(f(i, 0, 12) == 0x237 && f(i, 74, 1) == 1 && f(i, 75, 1) == 1 && f(i, 85, 2) == 2 && f(i, 76, 1) == 1 && f(i, 78, 1) == 0 &&
        f(i, 82, 1) == 1 && f(i, 83, 1) == 1 && f(i, 84, 1) == 0 && f(i, 16, 8) == 16 && f(i, 64, 8) == 16);
  CHECK(enc(kTuring, imma, &i) == Sm70Status::WrongGeneration);   // only M8N8K16 before SM 8.0
  imma.size = Sm70ImmaSize::M8N8K32;
  CHECK(enc(kAmpere, imma, &i) == Sm70Status::BadOperand);        // K32 of M8N8 takes 4-bit elements only
  imma.b.bits = 4;
  i = OK(kAmpere, imma);
  CHECK(f(i, 75, 1) == 0 && f(i, 85, 2) == 1 && f(i, 84, 1) == 1);
  imma.size = Sm70ImmaSize::M16N8K64;
  i = OK(kHopper, imma);
  CHECK(f(i, 75, 1) == 0 && f(i, 85, 2) == 3 && f(i, 87, 4) == 0);
  imma.size = Sm70ImmaSize::M8N8K16;
  CHECK(enc(kTuring, imma, &i) == Sm70Status::BadOperand);        // K16: 8-bit elements
  imma.a.bits = 8;
  imma.b.bits = 8;
  i = OK(kTuring, imma);
  CHECK(f(i, 75, 1) == 0 && f(i, 85, 2) == 0 && f(i, 83, 2) == 0);
  imma.size = Sm70ImmaSize::M16N8K16;
  CHECK(f(OK(kAmpere, imma), 85, 2) == 2);
  imma.a.bits = 2;
  CHECK(enc(kAmpere, imma, &i) == Sm70Status::BadOperand);
  imma.a.bits = 8;
  imma.size = static_cast<Sm70ImmaSize>(5);
  CHECK(enc(kAmpere, imma, &i) == Sm70Status::OutOfRange);
  CHECK(enc(kVolta, imma, &i) == Sm70Status::WrongGeneration);
}

// A refused encode must leave the caller's instruction as it was.
static void test_refusal_leaves_output() {
  InstructionBits i(128);
  CHECK(i.set(0, 64, 0xabcd));
  Sm70Tex tex;
  tex.channel_mask = 0;
  CHECK(Sm70Encoder(kTuring).encode(tex, &i) == Sm70Status::OutOfRange);
  CHECK(i.low() == 0xabcd && i.high() == 0);
  Sm70Imma imma;
  CHECK(Sm70Encoder(kTuring).encode(imma, &i) == Sm70Status::BadOperand);
  CHECK(i.low() == 0xabcd && i.high() == 0);
}

int main() {
  test_tex();
  test_tld_tld4();
  test_tmml_txd_txq();
  test_surfaces();
  test_ldsm_movm();
  test_ttu();
  test_mma();
  test_refusal_leaves_output();
  if (g_failed) {
    printf("NvIsaSm70TextureTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSm70TextureTest: all passed\n");
  return 0;
}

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

// Host test of the SM 5.x / 6.x texture and surface instructions (NvIsaSm50Texture.cpp): TEX, TLD, TLD4, TMML, TXD, TXQ in their bound and
// bindless forms, SULD, SUST and SUATOM. Expected words are worked out by hand from the tables of docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md
// (the bound TEX opcode from the codegen table); every refusal path is tried.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGm107 = gen(0x117);   // SM 5.0
static const Generation kGp100 = gen(0x130);   // SM 6.0
static const Generation kGk104 = gen(0x0e4);   // SM 3.0: not this encoder

static uint64_t f(const InstructionBits& i, uint32_t lo, uint32_t width) { return i.get(lo, width); }

template <typename Op>
static Sm50Status enc(const Generation& g, const Op& op) {
  InstructionBits out(64);
  return Sm50Encoder(g).encode(op, &out);
}
template <typename Op>
static uint64_t ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(64);
  const Sm50Status status = Sm50Encoder(g).encode(op, &out);
  if (status != Sm50Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm50Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
  return out.low();
}
#define OK(g, op) ok(g, op, __LINE__)
template <typename Op>
static InstructionBits okb(const Generation& g, const Op& op) {
  InstructionBits out(64);
  CHECK(Sm50Encoder(g).encode(op, &out) == Sm50Status::Ok);
  return out;
}

static const Sm70Src R2 = Sm70Src::r(2), R3 = Sm70Src::r(3), R4 = Sm70Src::r(4), R6 = Sm70Src::r(6);

static void test_tex() {
  Sm50Tex tex;
  tex.dst = Sm70Dst::r(4);
  tex.src0 = R2;
  tex.src1 = R3;
  CHECK(OK(kGm107, tex) == 0xdeb80007a0370204ull);   // TEX.B R4, R2, R3, 2D, 0xf
  tex.lod = Sm50LodMode::Lod;
  tex.offset = Sm50TexOffset::AddOffI;
  tex.non_divergent = true;
  tex.z_cmpr = true;
  tex.nodep = true;
  CHECK(OK(kGp100, tex) == 0xdebe007fa0370204ull);

  Sm50Tex bound;
  bound.tex = Sm50TexRef::bound(5);
  bound.dst = Sm70Dst::r(1);
  bound.channel_mask = 0x1;
  bound.src0 = R2;
  bound.dim = Sm50TexDim::D1;
  bound.lod = Sm50LodMode::Bias;
  bound.offset = Sm50TexOffset::AddOffI;
  CHECK(OK(kGm107, bound) == 0xc17800508ff70201ull);   // the codegen opcode 0xc038
  bound.tex = Sm50TexRef::bound(0x1fff);
  const InstructionBits i = okb(kGm107, bound);
  CHECK(f(i, 36, 13) == 0x1fff && f(i, 58, 6) == 0x30 && f(i, 51, 3) == 7);   // the index reaches bit 48; the opcode bits stay
  bound.tex = Sm50TexRef::bound(0x2000);
  CHECK(enc(kGm107, bound) == Sm50Status::OutOfRange);

  Sm50Tex bad = tex;
  bad.channel_mask = 0;
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad.channel_mask = 0x10;
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = tex;
  bad.dst = Sm70Dst::r(2);
  CHECK(enc(kGm107, bad) == Sm50Status::BadRegister);   // four components from a multiple of 4
  bad.channel_mask = 0x7;
  CHECK(enc(kGm107, bad) == Sm50Status::BadRegister);   // three as well
  bad.channel_mask = 0x5;
  CHECK(enc(kGm107, bad) == Sm50Status::Ok);
  bad = tex;
  bad.dim = static_cast<Sm50TexDim>(5);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad.dim = Sm50TexDim::ArrayCube;
  CHECK(f(okb(kGm107, bad), 28, 3) == 7);
  bad = tex;
  bad.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGm107, bad) == Sm50Status::BadModifier);
  bad.offset = static_cast<Sm50TexOffset>(3);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = tex;
  bad.lod = static_cast<Sm50LodMode>(4);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = tex;
  bad.src0 = Sm70Src::immediate(0);
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);
  bad = tex;
  bad.src1 = R3.negated();
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);
  bad = tex;
  bad.dst = Sm70Dst::discard();
  CHECK(f(okb(kGm107, bad), 0, 8) == 255);
}

static void test_tld_tld4() {
  Sm50Tld tld;
  tld.tex = Sm50TexRef::bound(1);
  tld.dst = Sm70Dst::r(0);
  tld.channel_mask = 0x3;
  tld.src0 = R2;
  tld.src1 = R3;
  tld.lod = Sm50LodMode::Lod;
  tld.multisample = true;
  tld.offset = Sm50TexOffset::AddOffI;
  CHECK(OK(kGm107, tld) == 0xdcbc0019a0370200ull);
  tld.tex = Sm50TexRef::handle_in_register();
  tld.lod = Sm50LodMode::Zero;
  const InstructionBits i = okb(kGm107, tld);
  CHECK(f(i, 48, 16) == 0xdd3c && f(i, 36, 12) == 0x0 && f(i, 55, 1) == 0);
  tld.lod = Sm50LodMode::Auto;
  CHECK(enc(kGm107, tld) == Sm50Status::BadModifier);   // TLD fetches level zero or a given level
  tld.lod = Sm50LodMode::Bias;
  CHECK(enc(kGm107, tld) == Sm50Status::BadModifier);
  tld.lod = Sm50LodMode::Zero;
  tld.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGm107, tld) == Sm50Status::BadModifier);

  Sm50Tld4 tld4;
  tld4.dst = Sm70Dst::r(4);
  tld4.src0 = R2;
  tld4.component = 2;
  tld4.offset = Sm50TexOffset::PerPx;
  tld4.z_cmpr = true;
  CHECK(OK(kGm107, tld4) == 0xdefc00a7aff70204ull);
  tld4.tex = Sm50TexRef::bound(2);
  tld4.component = 3;
  tld4.offset = Sm50TexOffset::AddOffI;
  tld4.z_cmpr = false;
  const InstructionBits b = okb(kGm107, tld4);
  CHECK(f(b, 48, 16) == 0xcb78 && f(b, 36, 12) == 2 && f(b, 35, 1) == 0);
  tld4.component = 4;
  CHECK(enc(kGm107, tld4) == Sm50Status::OutOfRange);
  tld4.component = 0;
  tld4.offset = static_cast<Sm50TexOffset>(3);
  CHECK(enc(kGm107, tld4) == Sm50Status::OutOfRange);
}

static void test_tmml_txd_txq() {
  Sm50Tmml tmml;
  tmml.dst = Sm70Dst::r(0);
  tmml.src0 = R2;
  tmml.non_divergent = true;
  CHECK(OK(kGm107, tmml) == 0xdf600009aff70200ull);
  tmml.tex = Sm50TexRef::bound(9);
  CHECK(f(okb(kGm107, tmml), 48, 16) == 0xdf58);
  tmml.dst = Sm70Dst::r(1);
  CHECK(enc(kGm107, tmml) == Sm50Status::BadRegister);

  Sm50Txd txd;
  txd.tex = Sm50TexRef::bound(3);
  txd.dst = Sm70Dst::r(4);
  txd.src0 = Sm70Src::r(8);
  txd.src1 = Sm70Src::r(12);
  txd.dim = Sm50TexDim::Array2D;
  txd.offset = Sm50TexOffset::AddOffI;
  txd.nodep = true;
  CHECK(OK(kGm107, txd) == 0xde3a003fb0c70804ull);
  txd.tex = Sm50TexRef::handle_in_register();
  CHECK(f(okb(kGm107, txd), 48, 16) == 0xde7a);
  txd.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGm107, txd) == Sm50Status::BadModifier);

  Sm50Txq txq;
  txq.dst = Sm70Dst::r(0);
  txq.channel_mask = 0x3;
  txq.src = R2;
  txq.query = Sm50TexQuery::TextureType;
  CHECK(OK(kGm107, txq) == 0xdf50000180870200ull);
  txq.tex = Sm50TexRef::bound(4);
  txq.query = Sm50TexQuery::SamplerPos;
  const InstructionBits i = okb(kGm107, txq);
  CHECK(f(i, 48, 16) == 0xdf48 && f(i, 22, 6) == 5 && f(i, 36, 12) == 4);
  txq.query = static_cast<Sm50TexQuery>(3);
  CHECK(enc(kGm107, txq) == Sm50Status::OutOfRange);
  txq.query = Sm50TexQuery::Dimension;
  txq.channel_mask = 0;
  CHECK(enc(kGm107, txq) == Sm50Status::OutOfRange);
  txq.channel_mask = 0xf;
  CHECK(enc(kGm107, txq) == Sm50Status::Ok);
  txq.src = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, txq) == Sm50Status::BadOperand);
}

static void test_surfaces() {
  Sm50SuLd suld;
  suld.dst = Sm70Dst::r(2);
  suld.coord = R4;
  suld.handle = R6;
  suld.access.formatted = false;
  suld.access.type = Sm70MemType::B64;
  suld.cache = Sm50LdCache::CacheGlobal;
  CHECK(OK(kGm107, suld) == 0xeb10030601570402ull);   // SULD.D.CG.64 R2, [R4], R6
  Sm50SuLd fmt;
  fmt.dst = Sm70Dst::r(4);
  fmt.coord = R2;
  fmt.handle = Sm70Src::immediate(7);
  fmt.dim = Sm70ImageDim::D1;
  CHECK(OK(kGm107, fmt) == 0xeb08007000f70204ull);   // SULD.P.RGBA, the immediate handle slot
  fmt.access.channel_mask = 0x7;
  CHECK(enc(kGm107, fmt) == Sm50Status::OutOfRange);
  fmt.access.channel_mask = 0x3;
  fmt.dst = Sm70Dst::r(1);
  CHECK(enc(kGm107, fmt) == Sm50Status::BadRegister);
  fmt.dst = Sm70Dst::r(2);
  CHECK(f(okb(kGm107, fmt), 20, 4) == 0x3);
  fmt.handle = Sm70Src::immediate(0x2000);
  CHECK(enc(kGm107, fmt) == Sm50Status::OutOfRange);
  fmt.handle = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, fmt) == Sm50Status::BadOperand);
  fmt.handle = R6.negated();
  CHECK(enc(kGm107, fmt) == Sm50Status::BadModifier);
  fmt.handle = R6;
  fmt.dim = static_cast<Sm70ImageDim>(6);
  CHECK(enc(kGm107, fmt) == Sm50Status::OutOfRange);
  fmt.dim = Sm70ImageDim::D3;
  fmt.cache = static_cast<Sm50LdCache>(4);
  CHECK(enc(kGm107, fmt) == Sm50Status::OutOfRange);
  Sm50SuLd b128 = suld;
  b128.access.type = Sm70MemType::B128;
  CHECK(enc(kGm107, b128) == Sm50Status::BadRegister);
  b128.access.type = static_cast<Sm70MemType>(7);
  CHECK(enc(kGm107, b128) == Sm50Status::OutOfRange);

  Sm50SuSt sust;
  sust.data = R3;
  sust.coord = R2;
  sust.handle = R6;
  sust.access.channel_mask = 0x1;
  sust.cache = Sm50StCache::WriteThrough;
  CHECK(OK(kGm107, sust) == 0xeb20030603170203ull);
  sust.access.channel_mask = 0xf;
  CHECK(enc(kGm107, sust) == Sm50Status::BadRegister);   // RGBA data from a multiple of 4
  sust.data = Sm70Src::immediate(0);
  CHECK(enc(kGm107, sust) == Sm50Status::BadOperand);

  Sm50SuAtom atom;
  atom.dst = Sm70Dst::r(1);
  atom.data = R2;
  atom.coord = R3;
  atom.handle = R4;
  CHECK(OK(kGm107, atom) == 0xea70020600270301ull);
  atom.op = Sm70AtomOp::Max;
  atom.type = Sm70AtomType::I64;
  atom.dst = Sm70Dst::r(2);
  atom.data = R4;
  CHECK(OK(kGm107, atom) == 0xea70025640470302ull);
  Sm50SuAtom cas;
  cas.op = Sm70AtomOp::CmpExch;
  cas.dst = Sm70Dst::r(1);
  cas.data = R2;
  cas.coord = R3;
  cas.handle = R4;
  CHECK(OK(kGm107, cas) == 0xead0020600270301ull);
  cas.data = R3;
  CHECK(enc(kGm107, cas) == Sm50Status::BadRegister);
  cas.data = R2;
  cas.dst = Sm70Dst::discard();
  CHECK(enc(kGm107, cas) == Sm50Status::BadOperand);
  Sm50SuAtom red = atom;
  red.op = Sm70AtomOp::Add;
  red.type = Sm70AtomType::F32;
  red.dst = Sm70Dst::discard();
  red.data = R2;
  const InstructionBits i = okb(kGm107, red);
  CHECK(f(i, 0, 8) == 255 && f(i, 36, 3) == 3);
  red.op = Sm70AtomOp::Min;
  CHECK(enc(kGm107, red) == Sm50Status::BadOperand);
  red.op = Sm70AtomOp::Add;
  red.type = Sm70AtomType::F64;
  CHECK(enc(kGm107, red) == Sm50Status::BadOperand);
  red.type = Sm70AtomType::U32;
  red.handle = Sm70Src::immediate(1);
  CHECK(enc(kGm107, red) == Sm50Status::BadOperand);   // the immediate slot would cover the type field
  red.handle = R4;
  red.op = static_cast<Sm70AtomOp>(10);
  CHECK(enc(kGm107, red) == Sm50Status::OutOfRange);
  red.op = Sm70AtomOp::Exch;
  CHECK(f(okb(kGm107, red), 29, 4) == 8);
}

static void test_wrong_generation() {
  InstructionBits i(64);
  CHECK(i.set(0, 64, 0x55));
  CHECK(Sm50Encoder(kGk104).encode(Sm50Tex{}, &i) == Sm50Status::WrongGeneration);
  Sm50SuSt st;
  st.data = R2;
  CHECK(Sm50Encoder(kGk104).encode(st, &i) == Sm50Status::WrongGeneration);
  Sm50Tex bad;
  bad.channel_mask = 0;
  CHECK(Sm50Encoder(kGm107).encode(bad, &i) == Sm50Status::OutOfRange);
  CHECK(i.low() == 0x55);
}

int main() {
  test_tex();
  test_tld_tld4();
  test_tmml_txd_txq();
  test_surfaces();
  test_wrong_generation();
  if (g_failed) {
    printf("NvIsaSm50TextureTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSm50TextureTest: all passed\n");
  return 0;
}

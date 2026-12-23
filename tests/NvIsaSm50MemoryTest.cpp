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

// Host test of the SM 5.x / 6.x memory, attribute, interpolation and system-value instructions (NvIsaSm50Memory.cpp): LD, ST, ATOM / RED /
// ATOMS (and their compare-and-swap forms), LDC, CCTL, MEMBAR, AL2P, ALD, AST, IPA, ISBERD, PIXLD, S2R, CS2R and OUT. Expected words are
// worked out by hand from the NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md (opcode 63:48, guard 19:16 = 7 for PT, and each
// row's field); every refusal path is tried, and a refused encode leaves the output untouched.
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
static const Generation kGp104 = gen(0x134);   // SM 6.1
static const Generation kGk110 = gen(0x0f0);   // SM 3.5: not this encoder
static const Generation kGv100 = gen(0x140);   // SM 7.0: not this encoder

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

static void test_ld_st() {
  Sm50Ld ld;
  ld.dst = Sm70Dst::r(1);
  ld.address.addr = R2;
  ld.address.offset = 0x10;
  CHECK(OK(kGm107, ld) == 0xeed4000001070201ull);   // LDG.E.32 R1, [R2+0x10]
  ld.type = Sm70MemType::B64;
  ld.dst = Sm70Dst::r(4);
  ld.address.addr_64 = true;
  ld.address.offset = -8;
  ld.cache = Sm50LdCache::CacheGlobal;
  CHECK(OK(kGp104, ld) == 0xeed56fffff870204ull);   // LDG.E.CG.64 R4, [R2.64-0x8]
  ld.guard = Sm70Pred::p(2, true);
  CHECK(f(okb(kGm107, ld), 16, 4) == 0xa);
  ld.guard = Sm70Pred::always();

  Sm50Ld bad = ld;
  bad.dst = Sm70Dst::r(5);
  CHECK(enc(kGm107, bad) == Sm50Status::BadRegister);   // a 64-bit value starts on an even register
  bad = ld;
  bad.type = Sm70MemType::B128;
  bad.dst = Sm70Dst::r(2);
  CHECK(enc(kGm107, bad) == Sm50Status::BadRegister);   // 128 bits: a multiple of 4
  bad.dst = Sm70Dst::r(252);
  CHECK(enc(kGm107, bad) == Sm50Status::BadRegister);   // R252-R255 runs past the file
  bad = ld;
  bad.address.addr = Sm70Src::r(3);
  CHECK(enc(kGm107, bad) == Sm50Status::BadRegister);   // the 64-bit address pair is aligned
  bad = ld;
  bad.address.offset = 0x800000;
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad.address.offset = -0x800000;
  CHECK(enc(kGm107, bad) == Sm50Status::Ok);
  bad = ld;
  bad.type = static_cast<Sm70MemType>(7);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = ld;
  bad.cache = static_cast<Sm50LdCache>(4);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = ld;
  bad.address.addr = Sm70Src::immediate(0);
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);
  bad = ld;
  bad.address.addr = R2.negated();
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);

  Sm50Ld local;
  local.space = Sm70MemSpace::Local;
  local.dst = Sm70Dst::r(1);
  local.address.addr = R2;
  CHECK(OK(kGm107, local) == 0xef44000000070201ull);
  local.address.addr_64 = true;
  CHECK(enc(kGm107, local) == Sm50Status::BadOperand);   // local addresses are 32-bit
  local.address.addr_64 = false;
  local.cache = Sm50LdCache::CacheGlobal;
  CHECK(enc(kGm107, local) == Sm50Status::BadModifier);
  Sm50Ld shared;
  shared.space = Sm70MemSpace::Shared;
  shared.type = Sm70MemType::U8;
  shared.dst = Sm70Dst::r(1);
  shared.address.addr = R2;
  shared.address.offset = 4;
  CHECK(OK(kGm107, shared) == 0xef48000000470201ull);
  shared.dst = Sm70Dst::discard();
  CHECK(f(okb(kGm107, shared), 0, 8) == 255);

  Sm50St st;
  st.type = Sm70MemType::B128;
  st.data = R4;
  st.address.addr = R6;
  st.address.addr_64 = true;
  st.cache = Sm50StCache::WriteThrough;
  CHECK(OK(kGm107, st) == 0xeedee00000070604ull);   // STG.E.WT.128 [R6.64], R4
  st.data = R6;
  CHECK(enc(kGm107, st) == Sm50Status::BadRegister);
  st.data = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, st) == Sm50Status::BadOperand);
  Sm50St sts;
  sts.space = Sm70MemSpace::Shared;
  sts.data = R3;
  sts.address.addr = R2;
  CHECK(OK(kGm107, sts) == 0xef5c000000070203ull);
  sts.cache = Sm50StCache::CacheStreaming;
  CHECK(enc(kGm107, sts) == Sm50Status::BadModifier);
  Sm50St stl;
  stl.space = Sm70MemSpace::Local;
  stl.data = R3;
  stl.address.addr = R2;
  CHECK(OK(kGm107, stl) >> 48 == 0xef54);
}

static void test_atomics() {
  Sm50Atom atom;
  atom.dst = Sm70Dst::r(1);
  atom.address.addr = R2;
  atom.address.offset = 0x10;
  atom.data = R3;
  CHECK(OK(kGm107, atom) == 0xed00000100370201ull);   // ATOM.E.ADD R1, [R2+0x10], R3
  atom.op = Sm70AtomOp::Max;
  atom.type = Sm70AtomType::I64;
  atom.address.addr_64 = true;
  atom.address.offset = -4;
  atom.dst = Sm70Dst::r(4);
  atom.data = R6;
  CHECK(OK(kGm107, atom) == 0xed2bffffc0670204ull);   // ATOM.E.MAX.S64 R4, [R2.64-0x4], R6
  atom.data = Sm70Src::r(5);
  CHECK(enc(kGm107, atom) == Sm50Status::BadRegister);
  atom.data = R6;
  atom.address.offset = 0x80000;
  CHECK(enc(kGm107, atom) == Sm50Status::OutOfRange);   // 20 signed bits
  atom.address.offset = 0;
  atom.type = Sm70AtomType::F32;
  CHECK(enc(kGm107, atom) == Sm50Status::BadOperand);   // a float atomic is an add
  atom.op = Sm70AtomOp::Add;
  atom.dst = Sm70Dst::r(1);
  atom.data = R3;
  atom.address.addr_64 = false;
  CHECK(OK(kGm107, atom) >> 48 == 0xed06);   // type 3 at 51:49
  atom.type = Sm70AtomType::F64;
  CHECK(enc(kGm107, atom) == Sm50Status::BadOperand);
  atom.type = Sm70AtomType::F16x2;
  CHECK(enc(kGm107, atom) == Sm50Status::BadOperand);
  atom.type = static_cast<Sm70AtomType>(9);
  CHECK(enc(kGm107, atom) == Sm50Status::OutOfRange);
  atom.type = Sm70AtomType::U32;
  atom.op = static_cast<Sm70AtomOp>(10);
  CHECK(enc(kGm107, atom) == Sm50Status::OutOfRange);
  atom.op = Sm70AtomOp::Exch;
  CHECK(f(okb(kGm107, atom), 52, 4) == 8);
  atom.data = Sm70Src::immediate(1);
  CHECK(enc(kGm107, atom) == Sm50Status::BadOperand);

  // RED: no destination.
  Sm50Atom red;
  red.address.addr = R2;
  red.data = R3;
  CHECK(OK(kGm107, red) == 0xebf8000000070203ull);
  red.op = Sm70AtomOp::Or;
  red.type = Sm70AtomType::I32;
  CHECK(OK(kGm107, red) == 0xebf8000003170203ull);
  red.op = Sm70AtomOp::Add;
  red.type = Sm70AtomType::F32;
  CHECK(OK(kGm107, red) == 0xebf8000000370203ull);
  red.op = Sm70AtomOp::Exch;
  red.type = Sm70AtomType::U32;
  CHECK(enc(kGm107, red) == Sm50Status::BadOperand);
  red.op = Sm70AtomOp::CmpExch;
  CHECK(enc(kGm107, red) == Sm50Status::BadOperand);   // a compare-and-swap needs a destination

  // Global compare-and-swap: compare and new value packed from data.
  Sm50Atom cas;
  cas.op = Sm70AtomOp::CmpExch;
  cas.dst = Sm70Dst::r(1);
  cas.data = R2;
  cas.address.addr = R4;
  CHECK(OK(kGm107, cas) == 0xeef0000000270401ull);
  cas.type = Sm70AtomType::U64;
  cas.dst = Sm70Dst::r(2);
  cas.data = R4;
  cas.address.addr = R6;
  cas.address.addr_64 = true;
  CHECK(OK(kGm107, cas) == 0xeef3000000470602ull);
  cas.data = R6;
  CHECK(enc(kGm107, cas) == Sm50Status::BadRegister);   // four registers from a multiple of 4
  cas.type = Sm70AtomType::U32;
  cas.data = R3;
  CHECK(enc(kGm107, cas) == Sm50Status::BadRegister);
  cas.data = R2;
  cas.type = Sm70AtomType::F32;
  CHECK(enc(kGm107, cas) == Sm50Status::BadOperand);

  // Shared.
  Sm50Atom shared;
  shared.space = Sm70MemSpace::Shared;
  shared.dst = Sm70Dst::r(1);
  shared.data = R3;
  shared.address.addr = R2;
  shared.address.offset = 8;
  CHECK(OK(kGm107, shared) == 0xec00000080370201ull);
  shared.op = Sm70AtomOp::Exch;
  shared.type = Sm70AtomType::U64;
  shared.dst = Sm70Dst::r(2);
  shared.data = R4;
  shared.address.addr = R6;
  shared.address.offset = 0;
  CHECK(OK(kGm107, shared) == 0xec80000020470602ull);
  shared.address.offset = -4;
  CHECK(f(okb(kGm107, shared), 30, 22) == 0x3fffff);
  shared.address.offset = 2;
  CHECK(enc(kGm107, shared) == Sm50Status::OutOfRange);
  shared.address.offset = 0;
  shared.address.addr_64 = true;
  CHECK(enc(kGm107, shared) == Sm50Status::BadOperand);
  shared.address.addr_64 = false;
  shared.type = Sm70AtomType::F32;
  shared.op = Sm70AtomOp::Add;
  CHECK(enc(kGm107, shared) == Sm50Status::BadOperand);
  Sm50Atom scas;
  scas.space = Sm70MemSpace::Shared;
  scas.op = Sm70AtomOp::CmpExch;
  scas.dst = Sm70Dst::r(1);
  scas.data = R2;
  scas.address.addr = R4;
  CHECK(OK(kGm107, scas) == 0xee40000000270401ull);
  scas.type = Sm70AtomType::I64;
  scas.dst = Sm70Dst::r(2);
  scas.data = R4;
  scas.address.addr = R6;
  CHECK(OK(kGm107, scas) == 0xee50000000470602ull);
  Sm50Atom local = atom;
  local.space = Sm70MemSpace::Local;
  CHECK(enc(kGm107, local) == Sm50Status::BadOperand);
}

static void test_ldc_cctl_membar() {
  Sm50Ldc ldc;
  ldc.dst = Sm70Dst::r(1);
  ldc.cb = Sm70Src::cbuf(3, 0x20);
  ldc.offset = R2;
  CHECK(OK(kGm107, ldc) == 0xef94003002070201ull);
  ldc.type = Sm70MemType::B64;
  ldc.dst = Sm70Dst::r(2);
  ldc.mode = Sm70LdcMode::IndexedLinear;
  ldc.cb = Sm70Src::cbuf(1, 8);
  ldc.offset = Sm70Src::zero();
  CHECK(OK(kGm107, ldc) == 0xef9510100087ff02ull);
  ldc.cb = Sm70Src::cbuf(1, 4);
  CHECK(enc(kGm107, ldc) == Sm50Status::OutOfRange);   // a 64-bit load is 8-byte aligned
  ldc.cb = Sm70Src::cbuf(32, 8);
  CHECK(enc(kGm107, ldc) == Sm50Status::OutOfRange);
  ldc.cb = R2;
  CHECK(enc(kGm107, ldc) == Sm50Status::BadOperand);
  ldc.cb = Sm70Src::cbuf(1, 8);
  ldc.mode = static_cast<Sm70LdcMode>(4);
  CHECK(enc(kGm107, ldc) == Sm50Status::OutOfRange);
  ldc.mode = Sm70LdcMode::IndexedSegmentedLinear;
  CHECK(f(okb(kGm107, ldc), 44, 2) == 3);
  ldc.offset = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, ldc) == Sm50Status::BadOperand);

  Sm50Cctl cctl;
  cctl.address.addr = R2;
  cctl.address.addr_64 = true;
  cctl.address.offset = 0x40;
  CHECK(OK(kGm107, cctl) == 0xef70000004070206ull);
  Sm50Cctl scctl;
  scctl.space = Sm70MemSpace::Shared;
  scctl.op = Sm50CctlOp::Iv;
  scctl.address.addr = R2;
  scctl.address.offset = -4;
  CHECK(OK(kGm107, scctl) == 0xef800fffffc70205ull);
  scctl.address.addr_64 = true;
  CHECK(enc(kGm107, scctl) == Sm50Status::BadOperand);
  scctl.address.addr_64 = false;
  scctl.address.offset = 2;
  CHECK(enc(kGm107, scctl) == Sm50Status::OutOfRange);
  scctl.address.offset = 0;
  scctl.op = static_cast<Sm50CctlOp>(8);
  CHECK(enc(kGm107, scctl) == Sm50Status::OutOfRange);
  scctl.op = Sm50CctlOp::Pf1_5;
  scctl.space = Sm70MemSpace::Local;
  CHECK(enc(kGm107, scctl) == Sm50Status::BadOperand);

  Sm50MemBar bar;
  CHECK(OK(kGm107, bar) == 0xef98000000070100ull);
  bar.scope = Sm70MemScope::System;
  CHECK(OK(kGm107, bar) == 0xef98000000070200ull);
  bar.scope = Sm70MemScope::Cta;
  CHECK(OK(kGm107, bar) == 0xef98000000070000ull);
  bar.scope = static_cast<Sm70MemScope>(3);
  CHECK(enc(kGm107, bar) == Sm50Status::OutOfRange);
}

static void test_attributes() {
  Sm50AL2P al2p;
  al2p.dst = Sm70Dst::r(1);
  al2p.offset = R2;
  al2p.addr = 0x80;
  al2p.output = true;
  CHECK(OK(kGm107, al2p) == 0xefa0700108070201ull);
  al2p.addr = 0x7fc;
  CHECK(f(okb(kGm107, al2p), 20, 11) == 0x7fc);
  al2p.addr = 0x800;
  CHECK(enc(kGm107, al2p) == Sm50Status::OutOfRange);
  al2p.addr = 2;
  CHECK(enc(kGm107, al2p) == Sm50Status::OutOfRange);

  Sm50ALd ald;
  ald.dst = Sm70Dst::r(4);
  ald.comps = 4;
  ald.vertex = R2;
  ald.addr = 0x70;
  ald.patch = true;
  ald.output = true;
  CHECK(OK(kGm107, ald) == 0xefd981018707ff04ull);
  ald.comps = 3;
  ald.dst = Sm70Dst::r(2);
  CHECK(enc(kGm107, ald) == Sm50Status::BadRegister);   // three components from a multiple of 4
  ald.comps = 0;
  CHECK(enc(kGm107, ald) == Sm50Status::OutOfRange);
  ald.comps = 5;
  CHECK(enc(kGm107, ald) == Sm50Status::OutOfRange);
  ald.comps = 1;
  ald.addr = 0x400;
  CHECK(enc(kGm107, ald) == Sm50Status::OutOfRange);   // 10 bits
  ald.addr = 0x3fc;
  CHECK(f(okb(kGm107, ald), 20, 10) == 0x3fc);
  ald.vertex = Sm70Src::immediate(0);
  CHECK(enc(kGm107, ald) == Sm50Status::BadOperand);

  Sm50ASt ast;
  ast.data = Sm70Src::r(8);
  ast.comps = 2;
  ast.offset = R3;
  ast.addr = 0x84;
  CHECK(OK(kGm107, ast) == 0xeff0ff8108470308ull);
  ast.data = Sm70Src::r(9);
  CHECK(enc(kGm107, ast) == Sm50Status::BadRegister);
  ast.data = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, ast) == Sm50Status::BadOperand);
}

static void test_ipa() {
  Sm50Ipa ipa;
  ipa.dst = Sm70Dst::r(1);
  ipa.addr = 0x80;
  CHECK(OK(kGm107, ipa) == 0xe003ff880ff7ff01ull);   // IPA.PASS R1, a[0x80]
  ipa.freq = Sm50IpaFreq::PassMulW;
  ipa.inv_w = R3;
  ipa.loc = Sm70IpaLoc::Centroid;
  ipa.saturate = true;
  ipa.index = R2;
  ipa.addr = 0x84;
  CHECK(OK(kGm107, ipa) == 0xe05bffc840370201ull);   // IPA.MUL.CENTROID.SAT R1, a[R2+0x84], R3
  Sm50Ipa off = ipa;
  off.loc = Sm70IpaLoc::Offset;
  off.offset = R4;
  const InstructionBits i = okb(kGm107, off);
  CHECK(f(i, 39, 8) == 4 && f(i, 52, 2) == 2);
  off.offset = Sm70Src::zero();
  CHECK(enc(kGm107, off) == Sm50Status::BadOperand);   // the Offset location needs the offset register
  Sm50Ipa bad = ipa;
  bad.offset = R4;
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);   // an offset without the Offset location
  bad = ipa;
  bad.inv_w = Sm70Src::zero();
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);   // PassMulW multiplies by a register
  bad = ipa;
  bad.freq = Sm50IpaFreq::Constant;
  CHECK(enc(kGm107, bad) == Sm50Status::BadOperand);   // 1/w only for PassMulW
  bad.inv_w = Sm70Src::zero();
  CHECK(f(okb(kGm107, bad), 54, 2) == 2);
  bad.freq = static_cast<Sm50IpaFreq>(4);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = ipa;
  bad.loc = static_cast<Sm70IpaLoc>(3);
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad = ipa;
  bad.addr = 0x82;
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
  bad.addr = 0x400;
  CHECK(enc(kGm107, bad) == Sm50Status::OutOfRange);
}

static void test_system_values_out() {
  Sm50Isberd isberd;
  isberd.dst = Sm70Dst::r(1);
  isberd.offset = R2;
  CHECK(OK(kGm107, isberd) == 0xefd0000000070201ull);
  isberd.offset = Sm70Src::immediate(4);
  CHECK(enc(kGm107, isberd) == Sm50Status::BadOperand);

  Sm50PixLd pix;
  pix.dst = Sm70Dst::r(1);
  CHECK(OK(kGm107, pix) == 0xefe8e0008007ff01ull);
  pix.val = Sm50PixVal::MyIndex;
  CHECK(f(okb(kGm107, pix), 31, 3) == 5);
  pix.val = static_cast<Sm50PixVal>(0);
  CHECK(enc(kGm107, pix) == Sm50Status::OutOfRange);
  pix.val = static_cast<Sm50PixVal>(6);
  CHECK(enc(kGm107, pix) == Sm50Status::OutOfRange);

  Sm50S2R s2r;
  s2r.dst = Sm70Dst::r(1);
  s2r.index = 0x21;   // SR_TID.X
  CHECK(OK(kGm107, s2r) == 0xf0c8000002170001ull);
  Sm50CS2R cs2r;
  cs2r.dst = Sm70Dst::r(1);
  cs2r.index = 0x50;   // SR_CLOCKLO
  CHECK(OK(kGp104, cs2r) == 0x50c8000005070001ull);
  cs2r.dst = Sm70Dst::r(255);
  CHECK(enc(kGm107, cs2r) == Sm50Status::BadRegister);

  Sm50Out out;
  out.dst = Sm70Dst::r(1);
  out.handle = R2;
  out.stream = R3;
  CHECK(OK(kGm107, out) == 0xfbe0008000370201ull);   // OUT.EMIT R1, R2, R3
  out.stream = Sm70Src::immediate(1);
  out.type = Sm70OutType::EmitThenCut;
  CHECK(OK(kGm107, out) == 0xf6e0018000170201ull);
  out.stream = Sm70Src::cbuf(1, 8);
  out.type = Sm70OutType::Cut;
  CHECK(OK(kGm107, out) == 0xebe0010400270201ull);
  out.stream = Sm70Src::immediate(0x80000);
  CHECK(enc(kGm107, out) == Sm50Status::OutOfRange);
  out.stream = R3;
  out.type = static_cast<Sm70OutType>(0);
  CHECK(enc(kGm107, out) == Sm50Status::OutOfRange);
  out.type = Sm70OutType::Emit;
  out.handle = Sm70Src::immediate(0);
  CHECK(enc(kGm107, out) == Sm50Status::BadOperand);
}

// A refused encode leaves the caller's instruction as it was; another generation's encoder refuses everything.
static void test_refusal_leaves_output() {
  InstructionBits i(64);
  CHECK(i.set(0, 64, 0x1234));
  Sm50Ld ld;
  ld.type = Sm70MemType::B64;
  ld.dst = Sm70Dst::r(3);
  CHECK(Sm50Encoder(kGm107).encode(ld, &i) == Sm50Status::BadRegister);
  CHECK(i.low() == 0x1234);
  CHECK(Sm50Encoder(kGk110).encode(Sm50MemBar{}, &i) == Sm50Status::WrongGeneration);
  CHECK(Sm50Encoder(kGv100).encode(Sm50S2R{}, &i) == Sm50Status::WrongGeneration);
  CHECK(i.low() == 0x1234);
}

int main() {
  test_ld_st();
  test_atomics();
  test_ldc_cctl_membar();
  test_attributes();
  test_ipa();
  test_system_values_out();
  test_refusal_leaves_output();
  if (g_failed) {
    printf("NvIsaSm50MemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSm50MemoryTest: all passed\n");
  return 0;
}

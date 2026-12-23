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

// Host test of the SM 2.x / 3.0 memory, attribute, surface and texture encoders (NvIsaSm20Memory.cpp, NvIsaSm20Texture.cpp). The expected
// words are worked out by hand from the tables of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md (NAK rows, and the NVC0 codegen LOAD, STORE,
// ATOM, CCTL and TEX words where NAK leaves a value out) and ShaderIsa.md 6.2. The SM 2.x / 3.0 differences and the refusals are tried.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGf100 = gen(0x0c0);   // SM 2.0
static const Generation kGk104 = gen(0x0e4);   // SM 3.0
static const Generation kGk110 = gen(0x0f0);   // SM 3.5: not this encoder

template <typename Op>
static Sm20Status enc(const Generation& g, const Op& op) {
  InstructionBits out(64);
  return Sm20Encoder(g).encode(op, &out);
}
template <typename Op>
static uint64_t ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(64);
  const Sm20Status status = Sm20Encoder(g).encode(op, &out);
  if (status != Sm20Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm20Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
  return out.low();
}
#define OK(g, op) ok(g, op, __LINE__)
#define EXPECT_WORD(actual, expected)                                                                                              \
  do {                                                                                                                             \
    const uint64_t a_ = (actual), e_ = (expected);                                                                                 \
    if (a_ != e_) {                                                                                                                \
      printf("FAILED line %d: %016llx != %016llx\n", __LINE__, (unsigned long long)a_, (unsigned long long)e_);                   \
      ++g_failed;                                                                                                                  \
    }                                                                                                                              \
  } while (0)

enum : uint64_t { kFloat = 0, kInt = 3, kMove = 4, kMem = 5, kTex = 6 };
static constexpr uint64_t op(uint64_t unit, uint64_t opcode) { return unit | (opcode << 58); }
static constexpr uint64_t kPt = 7ull << 10;
static constexpr uint64_t dst(uint64_t r) { return r << 14; }
static constexpr uint64_t s0(uint64_t r) { return r << 20; }
static constexpr uint64_t s1(uint64_t r) { return r << 26; }
static constexpr uint64_t s2(uint64_t r) { return r << 49; }
static constexpr uint64_t kRz = 63;
static constexpr uint64_t type(Sm70MemType t) { return uint64_t(t) << 5; }
static constexpr uint64_t bit(uint32_t n) { return 1ull << n; }

static Sm20Address addr(uint8_t reg, int32_t offset, bool a64 = false) {
  Sm20Address a;
  a.addr = Sm70Src::r(reg);
  a.offset = offset;
  a.addr_64 = a64;
  return a;
}

static void test_ld_st() {
  Sm20Ld l;
  l.dst = Sm70Dst::r(1);
  l.address = addr(2, 0x10);
  EXPECT_WORD(OK(kGf100, l), op(kMem, 0x20) | kPt | dst(1) | s0(2) | (0x10ull << 26) | type(Sm70MemType::B32));
  // A 64-bit address: a register pair, the A64 bit at 58; a B64 value in an aligned pair; the cache operation at 9:8.
  l.address = addr(2, -4, true);
  l.type = Sm70MemType::B64;
  l.dst = Sm70Dst::r(4);
  l.cache = Sm32LdCache::CacheGlobal;
  EXPECT_WORD(OK(kGf100, l), op(kMem, 0x21) | kPt | dst(4) | s0(2) | (0xfffffffcull << 26) | type(Sm70MemType::B64) | (1ull << 8));
  l.address = addr(3, 0, true);
  CHECK(enc(kGf100, l) == Sm20Status::BadRegister);
  l.address = addr(2, 0);
  l.dst = Sm70Dst::r(5);
  CHECK(enc(kGf100, l) == Sm20Status::BadRegister);
  // Shared (bit 56) and local: opcode 0x30, a 24-bit signed offset at 49:26, no 64-bit address.
  l.dst = Sm70Dst::r(1);
  l.type = Sm70MemType::U16;
  l.cache = Sm32LdCache::CacheAll;
  l.space = Sm70MemSpace::Shared;
  l.address = addr(2, 0x20);
  EXPECT_WORD(OK(kGf100, l), op(kMem, 0x30) | kPt | dst(1) | s0(2) | (0x20ull << 26) | bit(56) | type(Sm70MemType::U16));
  l.space = Sm70MemSpace::Local;
  l.address = addr(2, -8);
  EXPECT_WORD(OK(kGf100, l), op(kMem, 0x30) | kPt | dst(1) | s0(2) | (0xfffff8ull << 26) | type(Sm70MemType::U16));
  l.address = addr(2, 1 << 23);
  CHECK(enc(kGf100, l) == Sm20Status::OutOfRange);
  l.address = addr(2, 0, true);
  CHECK(enc(kGf100, l) == Sm20Status::BadOperand);
  l.address = addr(2, 0);
  CHECK(enc(kGk110, l) == Sm20Status::WrongGeneration);

  Sm20St s;
  s.data = Sm70Src::r(4);
  s.type = Sm70MemType::B128;
  s.address = addr(2, 0);
  s.cache = Sm32StCache::WriteThrough;
  EXPECT_WORD(OK(kGf100, s), op(kMem, 0x24) | kPt | dst(4) | s0(2) | type(Sm70MemType::B128) | (3ull << 8));
  s.space = Sm70MemSpace::Shared;
  s.cache = Sm32StCache::WriteBack;
  EXPECT_WORD(OK(kGk104, s), op(kMem, 0x32) | kPt | dst(4) | s0(2) | type(Sm70MemType::B128) | bit(56));
  s.data = Sm70Src::r(6);   // B128 needs four aligned registers
  CHECK(enc(kGf100, s) == Sm20Status::BadRegister);
  s.data = Sm70Src::immediate(1);
  CHECK(enc(kGf100, s) == Sm20Status::BadOperand);
}

static void test_locks() {
  Sm20LdSharedLock l;
  l.dst = Sm70Dst::r(1);
  l.address = addr(2, 0);
  l.locked = 1;
  // SM 2.x (codegen below GK104): opcode 0x31, the lock predicate at 52:50.
  EXPECT_WORD(OK(kGf100, l), op(kMem, 0x31) | kPt | dst(1) | s0(2) | type(Sm70MemType::B32) | (1ull << 50));
  // SM 3.0 (NAK, codegen from GK104): opcode 0x2a, the predicate split over 9:8 and 58: P5 = 1 at 9:8, 1 at 58.
  l.locked = 5;
  EXPECT_WORD(OK(kGk104, l), op(kMem, 0x2b) | kPt | dst(1) | s0(2) | type(Sm70MemType::B32) | (1ull << 8));
  l.locked = 8;
  CHECK(enc(kGk104, l) == Sm20Status::BadRegister);

  Sm20StSCheckUnlock u;
  u.data = Sm70Src::r(1);
  u.address = addr(2, 4);
  EXPECT_WORD(OK(kGf100, u), op(kMem, 0x33) | kPt | dst(1) | s0(2) | (4ull << 26) | type(Sm70MemType::B32));
  u.locked = 3;   // SM 2.x's STS.UNLOCK reports nothing
  CHECK(enc(kGf100, u) == Sm20Status::BadOperand);
  EXPECT_WORD(OK(kGk104, u), op(kMem, 0x2e) | kPt | dst(1) | s0(2) | (4ull << 26) | type(Sm70MemType::B32) | (3ull << 8));
}

static void test_atom() {
  // ATOM.ADD.U32: NAK's opcode 0x11 with the type (U32 = 4: 0 at 9, 2 at 61:59) and A64 (58) written over it gives codegen's 0x14.
  Sm20Atom a;
  a.dst = Sm70Dst::r(1);
  a.address = addr(2, 0x10);
  a.data = Sm70Src::r(3);
  EXPECT_WORD(OK(kGf100, a), op(kMem, 0x14) | kPt | dst(3) | s0(2) | (0x10ull << 26) | (1ull << 43) | s2(kRz));
  // With a 64-bit address the A64 bit at 58 (NAK's form; I32 gives codegen's 0x16 plus A64); a negative offset spills into 57:55.
  a.address = addr(4, -4, true);
  a.op = Sm70AtomOp::Max;
  a.type = Sm70AtomType::I32;   // 7: 1 at 9, 3 at 61:59
  EXPECT_WORD(OK(kGk104, a), op(kMem, 0x17) | kPt | (2ull << 5) | bit(9) | dst(3) | s0(4) | (0x1fffcull << 26) | (1ull << 43) | (7ull << 55) |
                                 s2(kRz));
  a.address = addr(2, 1 << 19);
  CHECK(enc(kGf100, a) == Sm20Status::OutOfRange);
  // RED (no result): opcode 0x1 → 0x4 with the U32 type, the offset in 32 bits at 57:26.
  Sm20Atom r;
  r.address = addr(2, 0x100000);
  r.data = Sm70Src::r(3);
  r.op = Sm70AtomOp::Or;
  EXPECT_WORD(OK(kGf100, r), op(kMem, 0x04) | kPt | (6ull << 5) | dst(3) | s0(2) | (0x100000ull << 26));
  r.op = Sm70AtomOp::Exch;   // returns the old value: needs a destination
  CHECK(enc(kGf100, r) == Sm20Status::BadOperand);
  // CAS: the compare value in data, the new value in the next register at 54:49 (codegen: SDATA(src1).id + 1).
  Sm20Atom c;
  c.dst = Sm70Dst::r(1);
  c.op = Sm70AtomOp::CmpExch;
  c.address = addr(4, 0);
  c.data = Sm70Src::r(2);
  EXPECT_WORD(OK(kGf100, c), op(kMem, 0x14) | kPt | (9ull << 5) | dst(2) | s0(4) | (1ull << 43) | s2(3));
  c.data = Sm70Src::r(3);   // the pair starts at an even register
  CHECK(enc(kGf100, c) == Sm20Status::BadRegister);
  // 64-bit Add, Exch and CAS on SM 2.x (U64 = 5: 1 at 9, 2 at 61:59); refused on Kepler A and for the other operations.
  Sm20Atom w;
  w.dst = Sm70Dst::r(4);
  w.type = Sm70AtomType::U64;
  w.address = addr(2, 0);
  w.data = Sm70Src::r(6);
  EXPECT_WORD(OK(kGf100, w), op(kMem, 0x14) | kPt | bit(9) | dst(6) | s0(2) | (4ull << 43) | s2(kRz));
  CHECK(enc(kGk104, w) == Sm20Status::BadOperand);
  w.op = Sm70AtomOp::Min;
  CHECK(enc(kGf100, w) == Sm20Status::BadOperand);
  // F32 (the document's two values disagree), I64, shared memory: refused.
  Sm20Atom f;
  f.dst = Sm70Dst::r(1);
  f.address = addr(2, 0);
  f.data = Sm70Src::r(3);
  f.type = Sm70AtomType::F32;
  CHECK(enc(kGf100, f) == Sm20Status::BadOperand);
  f.type = Sm70AtomType::I64;
  CHECK(enc(kGf100, f) == Sm20Status::BadOperand);
  f.type = Sm70AtomType::U32;
  f.space = Sm70MemSpace::Shared;
  CHECK(enc(kGf100, f) == Sm20Status::BadOperand);
}

static void test_ldc_cctl_membar() {
  Sm20Ldc l;
  l.dst = Sm70Dst::r(1);
  l.cb = Sm70Src::cbuf(2, 0x40);
  l.offset = Sm70Src::r(2);
  l.mode = Sm70LdcMode::IndexedLinear;
  EXPECT_WORD(OK(kGf100, l), op(kTex, 0x5) | kPt | dst(1) | s0(2) | (0x40ull << 26) | (2ull << 42) | type(Sm70MemType::B32) | (1ull << 8));
  l.cb = Sm70Src::cbuf(16, 0);   // 16 buffers on Fermi, 32 on Kepler
  CHECK(enc(kGf100, l) == Sm20Status::OutOfRange);
  EXPECT_WORD(OK(kGk104, l), op(kTex, 0x5) | kPt | dst(1) | s0(2) | (16ull << 42) | type(Sm70MemType::B32) | (1ull << 8));
  l.cb = Sm70Src::cbuf(0, 4);
  l.type = Sm70MemType::B64;
  l.dst = Sm70Dst::r(2);
  CHECK(enc(kGf100, l) == Sm20Status::OutOfRange);   // a B64 load is 8-byte aligned

  Sm20Cctl c;
  c.op = Sm20CctlOp::IvAll;
  c.address = addr(2, 8);
  // CCTL global: codegen's opcode 0x26 (word 1 0x98000000), the offset / 4 at 57:28.
  EXPECT_WORD(OK(kGf100, c), op(kMem, 0x26) | kPt | (6ull << 5) | dst(kRz) | s0(2) | (2ull << 28));
  c.space = Sm70MemSpace::Shared;
  c.op = Sm20CctlOp::Rslb;
  EXPECT_WORD(OK(kGf100, c), op(kMem, 0x34) | kPt | (9ull << 5) | dst(kRz) | s0(2) | (2ull << 28));
  c.space = Sm70MemSpace::Local;
  CHECK(enc(kGf100, c) == Sm20Status::BadOperand);
  c.space = Sm70MemSpace::Global;
  c.address = addr(2, 6);
  CHECK(enc(kGf100, c) == Sm20Status::OutOfRange);

  Sm20MemBar m;
  m.scope = Sm70MemScope::Gpu;
  EXPECT_WORD(OK(kGf100, m), op(kMem, 0x38) | kPt | (1ull << 5));
  m.scope = Sm70MemScope::System;
  EXPECT_WORD(OK(kGk104, m), op(kMem, 0x38) | kPt | (2ull << 5));
}

static void test_attributes() {
  Sm20AL2P p;
  p.dst = Sm70Dst::r(1);
  p.offset = Sm70Src::r(2);
  p.addr = 0x80;
  p.comps = 4;
  p.output = true;
  EXPECT_WORD(OK(kGf100, p), op(kTex, 0x3) | kPt | dst(1) | s0(2) | (2ull << 5) | bit(9) | (0x80ull << 32));
  p.addr = 0x82;
  CHECK(enc(kGf100, p) == Sm20Status::OutOfRange);

  Sm20ALd l;
  l.dst = Sm70Dst::r(4);
  l.vertex = Sm70Src::r(2);
  l.addr = 0x70;
  l.comps = 4;
  EXPECT_WORD(OK(kGf100, l), op(kTex, 0x1) | kPt | dst(4) | s0(kRz) | s1(2) | (3ull << 5) | (0x70ull << 32));
  l.dst = Sm70Dst::r(2);   // four components start at a multiple of 4
  CHECK(enc(kGf100, l) == Sm20Status::BadRegister);

  Sm20ASt s;
  s.data = Sm70Src::r(4);
  s.vertex = Sm70Src::r(1);
  s.addr = 0x10;
  s.comps = 2;
  s.patch = true;
  EXPECT_WORD(OK(kGf100, s), op(kTex, 0x2) | kPt | s0(kRz) | s1(4) | (1ull << 5) | bit(8) | (0x10ull << 32) | s2(1));

  Sm20Ipa i;
  i.dst = Sm70Dst::r(1);
  i.addr = 0x40;
  EXPECT_WORD(OK(kGf100, i), op(kFloat, 0x30) | kPt | dst(1) | s0(kRz) | s1(kRz) | s2(kRz) | (0x40ull << 32));
  i.freq = Sm50IpaFreq::PassMulW;
  i.inv_w = Sm70Src::r(3);
  i.loc = Sm70IpaLoc::Centroid;
  i.saturate = true;
  EXPECT_WORD(OK(kGf100, i), op(kFloat, 0x30) | kPt | bit(5) | (1ull << 6) | (1ull << 8) | dst(1) | s0(kRz) | s1(3) | s2(kRz) | (0x40ull << 32));
  i.inv_w = Sm70Src::zero();   // PassMulW needs the 1/w register
  CHECK(enc(kGf100, i) == Sm20Status::BadOperand);

  Sm20PixLd x;
  x.dst = Sm70Dst::r(1);
  x.val = Sm32PixVal::MyIndex;
  EXPECT_WORD(OK(kGf100, x), op(kTex, 0x4) | kPt | (5ull << 5) | dst(1) | s0(kRz) | (7ull << 53));
  x.val = Sm32PixVal::MsCount;
  CHECK(enc(kGf100, x) == Sm20Status::BadOperand);

  Sm20S2R r;
  r.dst = Sm70Dst::r(1);
  r.index = 0x21;
  EXPECT_WORD(OK(kGf100, r), op(kMove, 0xb) | kPt | dst(1) | (0x21ull << 26));

  Sm20Out o;
  o.dst = Sm70Dst::r(1);
  o.handle = Sm70Src::r(2);
  o.stream = Sm70Src::immediate(0);
  o.type = Sm70OutType::EmitThenCut;
  EXPECT_WORD(OK(kGf100, o), op(kTex, 0x7) | kPt | dst(1) | s0(2) | (3ull << 46) | (3ull << 5));
  o.type = static_cast<Sm70OutType>(0);
  CHECK(enc(kGf100, o) == Sm20Status::OutOfRange);

  Sm20ViLd v;
  v.dst = Sm70Dst::r(1);
  v.index = Sm70Src::r(2);
  v.offset = 0x100;
  EXPECT_WORD(OK(kGf100, v), op(kTex, 0x0) | kPt | dst(1) | s0(2) | (0x100ull << 26));
}

static void test_surfaces() {
  Sm20SuClamp c;
  c.dst = Sm70Dst::r(1);
  c.coords = Sm70Src::r(2);
  c.params = Sm70Src::r(3);
  c.mode = Sm32SuClampMode::PitchLinear;
  c.round = Sm32SuClampRound::R4;
  c.is_2d = true;
  c.imm = 3;
  // (PitchLinear, R4) = 5 + 2 at 8:5; the out-of-bounds predicate PT at 57:55.
  EXPECT_WORD(OK(kGf100, c), op(kMove, 0x16) | kPt | dst(1) | s0(2) | s1(3) | (7ull << 5) | bit(48) | (3ull << 49) | (7ull << 55));
  c.imm = 64;
  CHECK(enc(kGf100, c) == Sm20Status::OutOfRange);

  Sm20SuBfm b;
  b.dst = Sm70Dst::r(1);
  b.src0 = Sm70Src::r(2);
  b.src1 = Sm70Src::r(3);
  b.src2 = Sm70Src::r(4);
  b.pdst = 2;
  EXPECT_WORD(OK(kGf100, b), op(kMove, 0x17) | kPt | dst(1) | s0(2) | s1(3) | s2(4) | (2ull << 55));

  Sm20IMadSp m;
  m.dst = Sm70Dst::r(1);
  m.src0 = Sm70Src::r(2);
  m.src1 = Sm70Src::r(3);
  m.src2 = Sm70Src::r(4);
  m.from_src1 = true;
  EXPECT_WORD(OK(kGf100, m), op(kInt, 0x0) | kPt | dst(1) | s0(2) | s1(3) | s2(4) | (3ull << 55));
  m.from_src1 = false;
  m.type0 = Sm32MadSpType::S24;
  m.type1 = Sm32MadSpType::U16Lo;
  m.type2 = Sm32MadSpType::U24;
  EXPECT_WORD(OK(kGf100, m), op(kInt, 0x0) | kPt | dst(1) | s0(2) | s1(3) | s2(4) | bit(7) | (1ull << 8) | (1ull << 55));
  m.type2 = Sm32MadSpType::U16Hi;   // not encodable for src2
  CHECK(enc(kGf100, m) == Sm20Status::BadModifier);

  Sm20SuLdGa l;
  l.dst = Sm70Dst::r(1);
  l.addr = Sm70Src::r(2);
  l.format = Sm70Src::r(4);
  EXPECT_WORD(OK(kGk104, l), op(kMem, 0x35) | kPt | type(Sm70MemType::B32) | dst(1) | s0(2) | s1(4) | (7ull << 49) | bit(52));
  l.format = Sm70Src::cbuf(1, 0x20);
  l.offset_mode = Sm32SuGaOffset::S8;
  l.out_of_bounds = Sm70Pred::p(1);
  EXPECT_WORD(OK(kGk104, l), op(kMem, 0x35) | kPt | type(Sm70MemType::B32) | dst(1) | s0(2) | (8ull << 26) | (1ull << 40) | bit(53) | (3ull << 45) |
                                 (1ull << 49));
  l.addr = Sm70Src::r(3);   // the address pair
  CHECK(enc(kGk104, l) == Sm20Status::BadRegister);
  l.addr = Sm70Src::r(2);
  l.format = Sm70Src::immediate(0);
  CHECK(enc(kGk104, l) == Sm20Status::BadOperand);

  Sm20SuStGa s;
  s.data = Sm70Src::r(4);
  s.addr = Sm70Src::r(2);
  s.format = Sm70Src::r(6);
  EXPECT_WORD(OK(kGk104, s), op(kMem, 0x37) | kPt | (0xfull << 54) | dst(4) | s0(2) | s1(6) | (7ull << 49) | bit(52));
  s.access.formatted = false;
  s.access.type = Sm70MemType::B64;
  EXPECT_WORD(OK(kGk104, s), op(kMem, 0x37) | kPt | type(Sm70MemType::B64) | dst(4) | s0(2) | s1(6) | (7ull << 49) | bit(52));
  s.access.formatted = true;
  s.access.channel_mask = 0x5;
  CHECK(enc(kGk104, s) == Sm20Status::OutOfRange);
}

static void test_textures() {
  Sm20Tex t;
  t.tex.bindless = false;
  t.tex.index = 3;
  t.dst = Sm70Dst::r(4);
  t.src0 = Sm70Src::r(0);
  t.src1 = Sm70Src::r(1);
  const uint64_t base = op(kTex, 0x20) | kPt | (3ull << 32) | (2ull << 7) | dst(4) | s0(0) | s1(1) | (0xfull << 46) | (2ull << 51);
  EXPECT_WORD(OK(kGf100, t), base);
  // The level-of-detail mode at 58:57 (over the opcode's lowest bit): Lod = 3, as codegen's TXL 0x86000000.
  t.lod = Sm50LodMode::Lod;
  t.z_cmpr = true;
  t.nodep = true;
  EXPECT_WORD(OK(kGf100, t), base | (3ull << 57) | bit(56) | bit(9));
  // Bindless: index 0xff, bit 50.
  t.lod = Sm50LodMode::Auto;
  t.z_cmpr = false;
  t.nodep = false;
  t.tex = Sm50TexRef::handle_in_register();
  EXPECT_WORD(OK(kGf100, t), (base & ~(0xffull << 32)) | (0xffull << 32) | bit(50));
  t.tex.bindless = false;
  t.tex.index = 0xff;
  CHECK(enc(kGf100, t) == Sm20Status::OutOfRange);
  t.tex.index = 3;
  t.dst = Sm70Dst::r(2);   // four results start at a multiple of 4
  CHECK(enc(kGf100, t) == Sm20Status::BadRegister);
  t.dst = Sm70Dst::r(4);
  t.dim = static_cast<Sm50TexDim>(5);
  CHECK(enc(kGf100, t) == Sm20Status::OutOfRange);
  t.dim = Sm50TexDim::D2;
  t.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGf100, t) == Sm20Status::BadModifier);

  Sm20Tld l;
  l.tex.bindless = false;
  l.tex.index = 1;
  l.dst = Sm70Dst::r(1);
  l.channel_mask = 0x1;
  l.lod = Sm50LodMode::Lod;
  l.dim = Sm50TexDim::D1;
  EXPECT_WORD(OK(kGf100, l), op(kTex, 0x24) | kPt | (1ull << 32) | (2ull << 7) | dst(1) | s0(kRz) | s1(kRz) | (1ull << 46) | bit(57));
  l.lod = Sm50LodMode::Bias;
  CHECK(enc(kGf100, l) == Sm20Status::BadModifier);

  Sm20Tld4 g;
  g.tex.bindless = false;
  g.dst = Sm70Dst::r(4);
  g.src0 = Sm70Src::r(0);
  g.src1 = Sm70Src::r(1);
  g.component = 2;
  g.offset = Sm50TexOffset::PerPx;
  EXPECT_WORD(OK(kGk104, g), op(kTex, 0x28) | kPt | (2ull << 5) | (2ull << 7) | dst(4) | s0(0) | s1(1) | (0xfull << 46) | (2ull << 51) | (2ull << 54));
  g.component = 4;
  CHECK(enc(kGk104, g) == Sm20Status::OutOfRange);

  Sm20Tmml m;
  m.tex.bindless = false;
  m.dst = Sm70Dst::r(2);
  m.src0 = Sm70Src::r(0);
  m.non_divergent = true;
  EXPECT_WORD(OK(kGf100, m), op(kTex, 0x2c) | kPt | (2ull << 7) | dst(2) | s0(0) | s1(kRz) | bit(45) | (0x3ull << 46) | (2ull << 51));

  Sm20Txd d;
  d.tex.bindless = false;
  d.dst = Sm70Dst::r(4);
  d.src0 = Sm70Src::r(0);
  d.src1 = Sm70Src::r(4);
  d.offset = Sm50TexOffset::AddOffI;
  EXPECT_WORD(OK(kGf100, d), op(kTex, 0x38) | kPt | (2ull << 7) | dst(4) | s0(0) | s1(4) | (0xfull << 46) | (2ull << 51) | bit(54));

  Sm20Txq q;
  q.tex.bindless = false;
  q.tex.index = 1;
  q.dst = Sm70Dst::r(1);
  q.src = Sm70Src::r(2);
  q.channel_mask = 0x1;
  q.query = Sm50TexQuery::TextureType;
  // The SM 2.x query values: Dimension 0, TextureType 1, SamplerPos 2 at 56:54.
  EXPECT_WORD(OK(kGf100, q), op(kTex, 0x30) | kPt | (1ull << 32) | (2ull << 7) | dst(1) | s0(2) | s1(kRz) | (1ull << 46) | (1ull << 54));
  q.query = Sm50TexQuery::SamplerPos;
  EXPECT_WORD(OK(kGf100, q), op(kTex, 0x30) | kPt | (1ull << 32) | (2ull << 7) | dst(1) | s0(2) | s1(kRz) | (1ull << 46) | (2ull << 54));
  q.query = static_cast<Sm50TexQuery>(3);
  CHECK(enc(kGf100, q) == Sm20Status::OutOfRange);
  q.query = Sm50TexQuery::Dimension;
  q.channel_mask = 0;
  CHECK(enc(kGf100, q) == Sm20Status::OutOfRange);
}

int main() {
  test_ld_st();
  test_locks();
  test_atom();
  test_ldc_cctl_membar();
  test_attributes();
  test_surfaces();
  test_textures();
  if (g_failed != 0) {
    printf("NvIsaSm20MemoryTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm20MemoryTest: all passed\n");
  return 0;
}

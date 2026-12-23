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

// Host test of the SM 3.2 - 3.7 memory, attribute and surface-helper encoder (NvIsaSm32Memory.cpp). The expected words are worked out by
// hand from the tables of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md (NAK; the local / shared LD and ST opcodes, the SUCLAMP mode bases
// and IPA's index and saturation from the GK110 codegen tables): opcode at 63:52, form selector 1:0, guard 20:18 (PT = 7), dst 9:2, address
// 17:10. Every refusal path is tried.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGk110 = gen(0x0f0);   // SM 3.5
static const Generation kGk208 = gen(0x108);   // SM 3.5
static const Generation kGm107 = gen(0x117);   // SM 5.0: not this encoder

template <typename Op>
static Sm32Status enc(const Generation& g, const Op& op) {
  InstructionBits out(64);
  return Sm32Encoder(g).encode(op, &out);
}
template <typename Op>
static uint64_t ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(64);
  const Sm32Status status = Sm32Encoder(g).encode(op, &out);
  if (status != Sm32Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm32Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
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

// The fields every instruction here shares.
static constexpr uint64_t op12(uint64_t opcode) { return opcode << 52; }
static constexpr uint64_t order(uint64_t o) { return o << 62; }
static constexpr uint64_t kPt = 7ull << 18;
static constexpr uint64_t dst(uint64_t r) { return r << 2; }
static constexpr uint64_t s0(uint64_t r) { return r << 10; }
static constexpr uint64_t s1(uint64_t r) { return r << 23; }
static constexpr uint64_t s2(uint64_t r) { return r << 42; }
static constexpr uint64_t cb(uint64_t index, uint64_t offset) { return ((offset / 4) << 23) | (index << 37); }
static constexpr uint64_t bit(uint32_t n) { return 1ull << n; }


static Sm32Address at(uint8_t reg, int32_t offset, bool wide = false) {
  Sm32Address a;
  a.addr = Sm70Src::r(reg);
  a.offset = offset;
  a.addr_64 = wide;
  return a;
}

static void test_ld_st() {
  Sm32Ld ld;
  ld.dst = Sm70Dst::r(2);
  ld.type = Sm70MemType::B64;
  ld.address = at(4, 0x10, true);
  ld.cache = Sm32LdCache::CacheGlobal;
  // LD.E.CG.64 R2, [R4+0x10]: opcode 0xc00 form 0, offset 54:23, A64 55, type 58:56, cache 60:59.
  EXPECT_WORD(OK(kGk110, ld), op12(0xc00) | kPt | dst(2) | s0(4) | (0x10ull << 23) | bit(55) | (5ull << 56) | (1ull << 59));
  // A negative offset in all 32 bits.
  ld.address = at(4, -4);
  ld.type = Sm70MemType::B32;
  ld.dst = Sm70Dst::r(1);
  ld.cache = Sm32LdCache::CacheStreaming;
  EXPECT_WORD(OK(kGk110, ld), op12(0xc00) | kPt | dst(1) | s0(4) | (0xfffffffcull << 23) | (4ull << 56) | (2ull << 59));
  // LDL.CV.U8 R1, [R2-8]: codegen's local opcode 0x7a0, form 2, offset 46:23, cache 48:47, A32 at 50, type 53:51.
  ld.space = Sm70MemSpace::Local;
  ld.type = Sm70MemType::U8;
  ld.address = at(2, -8);
  ld.cache = Sm32LdCache::CacheInvalidate;
  EXPECT_WORD(OK(kGk110, ld), op12(0x7a0) | kPt | 2 | dst(1) | s0(2) | (0xfffff8ull << 23) | (3ull << 47));
  // LDS.128 R4, [R2+0x100]: shared opcode 0x7a4.
  ld.space = Sm70MemSpace::Shared;
  ld.type = Sm70MemType::B128;
  ld.dst = Sm70Dst::r(4);
  ld.address = at(2, 0x100);
  ld.cache = Sm32LdCache::CacheAll;
  EXPECT_WORD(OK(kGk110, ld), op12(0x7a4) | kPt | 2 | dst(4) | s0(2) | (0x100ull << 23) | (6ull << 51));
  // Refusals.
  ld.dst = Sm70Dst::r(2);   // B128 needs a 4-aligned vector
  CHECK(enc(kGk110, ld) == Sm32Status::BadRegister);
  ld.dst = Sm70Dst::r(4);
  ld.cache = Sm32LdCache::CacheGlobal;   // shared: default cache only
  CHECK(enc(kGk110, ld) == Sm32Status::BadModifier);
  ld.cache = Sm32LdCache::CacheAll;
  ld.address = at(2, 0, true);   // shared and local addresses are 32-bit
  CHECK(enc(kGk110, ld) == Sm32Status::BadOperand);
  ld.address = at(2, 1 << 23);   // 24-bit offset
  CHECK(enc(kGk110, ld) == Sm32Status::OutOfRange);
  ld.address = at(2, -(1 << 23));
  CHECK(enc(kGk110, ld) == Sm32Status::Ok);
  ld.address.addr = Sm70Src::immediate(0);
  CHECK(enc(kGk110, ld) == Sm32Status::BadOperand);
  ld.address = at(3, 0, true);
  ld.space = Sm70MemSpace::Global;   // a 64-bit address is an aligned pair
  CHECK(enc(kGk110, ld) == Sm32Status::BadRegister);
  ld.address = at(2, 0);
  ld.type = static_cast<Sm70MemType>(7);
  CHECK(enc(kGk110, ld) == Sm32Status::OutOfRange);
  ld.type = Sm70MemType::B32;
  ld.space = static_cast<Sm70MemSpace>(3);
  CHECK(enc(kGk110, ld) == Sm32Status::OutOfRange);

  Sm32St st;
  st.data = Sm70Src::r(1);
  st.address = at(4, 0);
  st.cache = Sm32StCache::WriteThrough;
  // ST.WT [R4], R1: opcode 0xe00 form 0, data 9:2, type 4, cache 3.
  EXPECT_WORD(OK(kGk110, st), op12(0xe00) | kPt | dst(1) | s0(4) | (4ull << 56) | (3ull << 59));
  // STL.64 [R2+4], R6: 0x7a8. STS.U16 [R2], R1: 0x7ac.
  st.space = Sm70MemSpace::Local;
  st.cache = Sm32StCache::CacheStreaming;
  st.type = Sm70MemType::B64;
  st.data = Sm70Src::r(6);
  st.address = at(2, 4);
  EXPECT_WORD(OK(kGk110, st), op12(0x7a8) | kPt | 2 | dst(6) | s0(2) | (4ull << 23) | (2ull << 47) | (5ull << 51));
  st.space = Sm70MemSpace::Shared;
  st.cache = Sm32StCache::WriteBack;
  st.type = Sm70MemType::U16;
  st.data = Sm70Src::r(1);
  st.address = at(2, 0);
  EXPECT_WORD(OK(kGk110, st), op12(0x7ac) | kPt | 2 | dst(1) | s0(2) | (2ull << 51));
  st.cache = Sm32StCache::CacheGlobal;
  CHECK(enc(kGk110, st) == Sm32Status::BadModifier);
  st.cache = Sm32StCache::WriteBack;
  st.data = Sm70Src::immediate(1);
  CHECK(enc(kGk110, st) == Sm32Status::BadOperand);
  st.data = Sm70Src::r(7);
  st.type = Sm70MemType::B64;
  CHECK(enc(kGk110, st) == Sm32Status::BadRegister);
}

static void test_shared_lock() {
  Sm32LdSharedLock ld;
  ld.dst = Sm70Dst::r(1);
  ld.locked = 1;
  ld.address = at(2, 0x40);
  // LDS.LOCK P1, R1, [R2+0x40]: opcode 0x774, offset 46:23, locked 50:48, type 53:51.
  EXPECT_WORD(OK(kGk110, ld), op12(0x774) | kPt | 2 | dst(1) | s0(2) | (0x40ull << 23) | (1ull << 48) | (4ull << 51));
  ld.address = at(2, 0, true);
  CHECK(enc(kGk110, ld) == Sm32Status::BadOperand);
  ld.address = at(2, 0);
  ld.locked = 8;
  CHECK(enc(kGk110, ld) == Sm32Status::BadRegister);

  Sm32StSCheckUnlock st;
  st.data = Sm70Src::r(1);
  st.locked = 2;
  st.type = Sm70MemType::B64;
  st.data = Sm70Src::r(4);
  st.address = at(2, -4);
  // STS.UNLOCK P2, [R2-4], R4: opcode 0x784, WriteBack 0 at 48:47 then the predicate 50:48, type 53:51.
  EXPECT_WORD(OK(kGk110, st), op12(0x784) | kPt | 2 | dst(4) | s0(2) | (0xfffffcull << 23) | (2ull << 48) | (5ull << 51));
  st.locked = 3;   // bit 48 is the predicate's low bit
  EXPECT_WORD(OK(kGk110, st), op12(0x784) | kPt | 2 | dst(4) | s0(2) | (0xfffffcull << 23) | (3ull << 48) | (5ull << 51));
  st.data = Sm70Src::r(5);
  CHECK(enc(kGk110, st) == Sm32Status::BadRegister);
}

static void test_atom() {
  Sm32Atom op;
  op.dst = Sm70Dst::r(1);
  op.address = at(2, 4);
  op.data = Sm70Src::r(3);
  // ATOM.ADD R1, [R2+4], R3: opcode 0x680, data 30:23, type 54:52 = 0, op 58:55 = 0, offset 50:31, A32 at 51.
  EXPECT_WORD(OK(kGk110, op), op12(0x680) | kPt | 2 | dst(1) | s0(2) | s1(3) | (4ull << 31));
  // ATOM.E.MAX.S64 R6, [R2-8], R4: type 5, op 2, A64.
  op.type = Sm70AtomType::I64;
  op.op = Sm70AtomOp::Max;
  op.dst = Sm70Dst::r(6);
  op.data = Sm70Src::r(4);
  op.address = at(2, -8, true);
  EXPECT_WORD(OK(kGk110, op), op12(0x680) | kPt | 2 | dst(6) | s0(2) | s1(4) | (5ull << 52) | (2ull << 55) | (0xffff8ull << 31) | bit(51));
  // ATOM.EXCH R1, [R2], R3 (op 8 at 58), ATOM.ADD.F32, and the reduction (RZ result).
  op = Sm32Atom{};
  op.dst = Sm70Dst::r(1);
  op.address = at(2, 0);
  op.data = Sm70Src::r(3);
  op.op = Sm70AtomOp::Exch;
  EXPECT_WORD(OK(kGk110, op), op12(0x680) | kPt | 2 | dst(1) | s0(2) | s1(3) | (8ull << 55));
  op.op = Sm70AtomOp::Add;
  op.type = Sm70AtomType::F32;
  EXPECT_WORD(OK(kGk110, op), op12(0x680) | kPt | 2 | dst(1) | s0(2) | s1(3) | (3ull << 52));
  op.type = Sm70AtomType::I32;
  op.op = Sm70AtomOp::Xor;
  op.dst = Sm70Dst::discard();
  EXPECT_WORD(OK(kGk110, op), op12(0x680) | kPt | 2 | dst(255) | s0(2) | s1(3) | (1ull << 52) | (7ull << 55));
  // ATOM.CAS.64 R2, [R6], R4 (compare R4:R5, new R6:R7 packed): opcode 0x778, type bit 52 = 1, layout 54:53 = 0.
  op = Sm32Atom{};
  op.op = Sm70AtomOp::CmpExch;
  op.type = Sm70AtomType::U64;
  op.dst = Sm70Dst::r(2);
  op.data = Sm70Src::r(4);
  op.address = at(8, 0x10, true);
  EXPECT_WORD(OK(kGk110, op), op12(0x778) | kPt | 2 | dst(2) | s0(8) | s1(4) | bit(52) | (0x10ull << 31) | bit(51));
  op.type = Sm70AtomType::U32;
  op.dst = Sm70Dst::r(1);
  op.data = Sm70Src::r(2);
  op.address = at(8, 0);
  EXPECT_WORD(OK(kGk110, op), (op12(0x778) & ~bit(52)) | kPt | 2 | dst(1) | s0(8) | s1(2));
  // Refusals.
  op.data = Sm70Src::r(3);   // the packed pair is 2-aligned
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
  op.data = Sm70Src::r(2);
  op.type = Sm70AtomType::I32;   // CAS: U32 or U64 only
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.type = Sm70AtomType::U32;
  op.dst = Sm70Dst::discard();   // CAS needs its result
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op = Sm32Atom{};
  op.address = at(2, 0);
  op.data = Sm70Src::r(3);
  op.op = Sm70AtomOp::Exch;   // no exchange without a result
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.dst = Sm70Dst::r(1);
  op.space = Sm70MemSpace::Shared;   // Kepler has no shared atomics
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.space = Sm70MemSpace::Global;
  op.type = Sm70AtomType::F32;
  op.op = Sm70AtomOp::Min;
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.type = Sm70AtomType::F64;
  op.op = Sm70AtomOp::Add;
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.type = Sm70AtomType::U32;
  op.address = at(2, 1 << 19);   // 20-bit offset
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.address = at(2, 0);
  op.op = static_cast<Sm70AtomOp>(10);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.op = Sm70AtomOp::Add;
  op.data = Sm70Src::immediate(1);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
}

static void test_ldc_cctl_membar() {
  Sm32Ldc ldc;
  ldc.dst = Sm70Dst::r(1);
  ldc.cb = Sm70Src::cbuf(2, 0x100);
  ldc.offset = Sm70Src::r(3);
  // LDC R1, c[2][R3+0x100]: opcode 0x7c8, offset 38:23, buffer 43:39, mode 48:47, type 53:51.
  EXPECT_WORD(OK(kGk110, ldc), op12(0x7c8) | kPt | 2 | dst(1) | s0(3) | (0x100ull << 23) | (2ull << 39) | (4ull << 51));
  ldc.type = Sm70MemType::B64;
  ldc.dst = Sm70Dst::r(2);
  ldc.mode = Sm70LdcMode::IndexedSegmented;
  ldc.cb = Sm70Src::cbuf(31, 0xfff8);
  EXPECT_WORD(OK(kGk110, ldc), op12(0x7c8) | kPt | 2 | dst(2) | s0(3) | (0xfff8ull << 23) | (31ull << 39) | (2ull << 47) | (5ull << 51));
  ldc.cb = Sm70Src::cbuf(1, 4);   // not a multiple of 8
  CHECK(enc(kGk110, ldc) == Sm32Status::OutOfRange);
  ldc.cb = Sm70Src::cbuf(32, 8);
  CHECK(enc(kGk110, ldc) == Sm32Status::OutOfRange);
  ldc.cb = Sm70Src::r(1);
  CHECK(enc(kGk110, ldc) == Sm32Status::BadOperand);

  Sm32Cctl cctl;
  cctl.address = at(2, 8, true);
  // CCTL.E.IVALL [R2+8]: opcode 0x7b0, op 5:2, offset / 4 54:25, A64 55.
  EXPECT_WORD(OK(kGk110, cctl), op12(0x7b0) | kPt | 2 | (6ull << 2) | s0(2) | (2ull << 25) | bit(55));
  cctl.space = Sm70MemSpace::Shared;
  cctl.op = Sm50CctlOp::Wb;
  cctl.address = at(2, -4);
  EXPECT_WORD(OK(kGk110, cctl), op12(0x7c0) | kPt | 2 | (4ull << 2) | s0(2) | (0x3fffffull << 25));
  cctl.address = at(2, 2);
  CHECK(enc(kGk110, cctl) == Sm32Status::OutOfRange);
  cctl.address = at(2, 0, true);   // shared: 32-bit only
  CHECK(enc(kGk110, cctl) == Sm32Status::BadOperand);
  cctl.address = at(2, 0);
  cctl.space = Sm70MemSpace::Local;
  CHECK(enc(kGk110, cctl) == Sm32Status::BadOperand);

  Sm32MemBar mb;
  EXPECT_WORD(OK(kGk110, mb), op12(0x7cc) | kPt | 2 | (1ull << 10));   // MEMBAR.GL: scope 11:10
  mb.scope = Sm70MemScope::System;
  EXPECT_WORD(OK(kGk110, mb), op12(0x7cc) | kPt | 2 | (2ull << 10));
  mb.scope = static_cast<Sm70MemScope>(3);
  CHECK(enc(kGk110, mb) == Sm32Status::OutOfRange);
}

static void test_attributes() {
  Sm32AL2P al2p;
  al2p.dst = Sm70Dst::r(1);
  al2p.offset = Sm70Src::r(2);
  al2p.addr = 0x40;
  al2p.output = true;
  EXPECT_WORD(OK(kGk110, al2p), op12(0x7d0) | kPt | 2 | dst(1) | s0(2) | (0x40ull << 23) | bit(35));
  al2p.addr = 0x42;
  CHECK(enc(kGk110, al2p) == Sm32Status::OutOfRange);
  al2p.addr = 0x800;   // 11 bits
  CHECK(enc(kGk110, al2p) == Sm32Status::OutOfRange);

  Sm32ALd ald;
  ald.dst = Sm70Dst::r(4);
  ald.vertex = Sm70Src::r(3);
  ald.offset = Sm70Src::r(2);
  ald.addr = 0x80;
  ald.comps = 4;
  ald.patch = true;
  // ALD.P.128 R4, a[R3][R2+0x80]: opcode 0x7ec, addr 33:23, patch 34, vertex 49:42, comps - 1 at 51:50.
  EXPECT_WORD(OK(kGk110, ald), op12(0x7ec) | kPt | 2 | dst(4) | s0(2) | (0x80ull << 23) | bit(34) | s2(3) | (3ull << 50));
  ald.patch = false;
  ald.output = true;
  ald.comps = 2;
  ald.dst = Sm70Dst::r(6);
  EXPECT_WORD(OK(kGk110, ald), op12(0x7ec) | kPt | 2 | dst(6) | s0(2) | (0x80ull << 23) | bit(35) | s2(3) | (1ull << 50));
  ald.dst = Sm70Dst::r(5);
  CHECK(enc(kGk110, ald) == Sm32Status::BadRegister);
  ald.dst = Sm70Dst::r(6);
  ald.comps = 5;
  CHECK(enc(kGk110, ald) == Sm32Status::OutOfRange);

  Sm32ASt ast;
  ast.data = Sm70Src::r(8);
  ast.vertex = Sm70Src::r(3);
  ast.offset = Sm70Src::zero();
  ast.addr = 0x70;
  ast.comps = 4;
  EXPECT_WORD(OK(kGk110, ast), op12(0x7f0) | kPt | 2 | dst(8) | s0(255) | (0x70ull << 23) | s2(3) | (3ull << 50));
  ast.data = Sm70Src::r(9);
  CHECK(enc(kGk110, ast) == Sm32Status::BadRegister);
  ast.data = Sm70Src::immediate(0);
  CHECK(enc(kGk110, ast) == Sm32Status::BadOperand);

  Sm32Ipa ipa;
  ipa.dst = Sm70Dst::r(1);
  ipa.addr = 0x84;
  ipa.freq = Sm50IpaFreq::PassMulW;
  ipa.inv_w = Sm70Src::r(5);
  ipa.loc = Sm70IpaLoc::Centroid;
  ipa.saturate = true;
  // IPA.MUL.CENTROID.SAT R1, a[0x84], R5: opcode 0x748, offset 49:42 RZ, 1/w 30:23, addr 41:31, index 17:10 RZ, sat 50, loc 52:51,
  // freq 54:53.
  EXPECT_WORD(OK(kGk110, ipa), op12(0x748) | kPt | 2 | dst(1) | s2(255) | s1(5) | (0x84ull << 31) | s0(255) | bit(50) | (1ull << 51) | (1ull << 53));
  // IPA.CONSTANT.OFFSET R1, a[R3 + 0x7fc], R6.
  ipa = Sm32Ipa{};
  ipa.dst = Sm70Dst::r(1);
  ipa.addr = 0x7fc;
  ipa.index = Sm70Src::r(3);
  ipa.loc = Sm70IpaLoc::Offset;
  ipa.offset = Sm70Src::r(6);
  ipa.freq = Sm50IpaFreq::Constant;
  EXPECT_WORD(OK(kGk110, ipa), op12(0x748) | kPt | 2 | dst(1) | s2(6) | s1(255) | (0x7fcull << 31) | s0(3) | (2ull << 51) | (2ull << 53));
  ipa.offset = Sm70Src::zero();   // the Offset location needs its register
  CHECK(enc(kGk110, ipa) == Sm32Status::BadOperand);
  ipa.offset = Sm70Src::r(6);
  ipa.inv_w = Sm70Src::r(5);   // 1/w only with PassMulW
  CHECK(enc(kGk110, ipa) == Sm32Status::BadOperand);
  ipa.inv_w = Sm70Src::zero();
  ipa.addr = 0x802;
  CHECK(enc(kGk110, ipa) == Sm32Status::OutOfRange);
  ipa.addr = 0x800;
  CHECK(enc(kGk110, ipa) == Sm32Status::OutOfRange);
}

static void test_system_values() {
  Sm32PixLd pix;
  pix.dst = Sm70Dst::r(1);
  pix.val = Sm32PixVal::MsCount;
  // PIXLD.COUNT R1: opcode 0x7f4, 17:10 RZ, val 36:34, the unused predicate 50:48 PT.
  EXPECT_WORD(OK(kGk110, pix), op12(0x7f4) | kPt | 2 | dst(1) | s0(255) | (7ull << 48));
  pix.val = Sm32PixVal::MyIndex;
  EXPECT_WORD(OK(kGk110, pix), op12(0x7f4) | kPt | 2 | dst(1) | s0(255) | (5ull << 34) | (7ull << 48));
  pix.val = static_cast<Sm32PixVal>(6);
  CHECK(enc(kGk110, pix) == Sm32Status::OutOfRange);

  Sm32S2R s2r;
  s2r.dst = Sm70Dst::r(1);
  s2r.index = 0x21;
  EXPECT_WORD(OK(kGk110, s2r), op12(0x864) | kPt | 2 | dst(1) | (0x21ull << 23));

  Sm32Out out;
  out.dst = Sm70Dst::r(1);
  out.handle = Sm70Src::r(2);
  out.stream = Sm70Src::r(3);
  // OUT.EMIT R1, R2, R3: register form 0x1f0 order 3, type 43:42.
  EXPECT_WORD(OK(kGk110, out), op12(0x1f0) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | (1ull << 42));
  out.stream = Sm70Src::immediate(1);
  out.type = Sm70OutType::EmitThenCut;
  EXPECT_WORD(OK(kGk110, out), op12(0xb70) | kPt | 1 | dst(1) | s0(2) | s1(1) | (3ull << 42));
  out.stream = Sm70Src::cbuf(0, 0x20);
  out.type = Sm70OutType::Cut;
  EXPECT_WORD(OK(kGk110, out), op12(0x1f0) | order(1) | kPt | 2 | dst(1) | s0(2) | cb(0, 0x20) | (2ull << 42));
  out.type = static_cast<Sm70OutType>(0);
  CHECK(enc(kGk110, out) == Sm32Status::OutOfRange);
  out.type = Sm70OutType::Emit;
  out.stream = Sm70Src::r(3).negated();
  CHECK(enc(kGk110, out) == Sm32Status::BadModifier);

  Sm32ViLd vild;
  vild.dst = Sm70Dst::r(1);
  vild.index = Sm70Src::r(2);
  vild.offset = 8;
  EXPECT_WORD(OK(kGk110, vild), op12(0x7f8) | kPt | 2 | dst(1) | s0(2) | (8ull << 23));
  vild.index = Sm70Src::immediate(2);
  CHECK(enc(kGk110, vild) == Sm32Status::BadOperand);
}

static void test_surface_helpers() {
  Sm32SuClamp clamp;
  clamp.dst = Sm70Dst::r(1);
  clamp.out_of_bounds = 2;
  clamp.coords = Sm70Src::r(2);
  clamp.params = Sm70Src::r(3);
  clamp.imm = 5;
  clamp.mode = Sm32SuClampMode::BlockLinear;
  clamp.round = Sm32SuClampRound::R4;
  clamp.is_s32 = clamp.is_2d = true;
  // SUCLAMP.BL.R4.S32.2D P2, R1, R2, R3, 5: register form 0x180 order 3, imm 47:42, predicate 50:48, s32 51, 10 + 2 at 55:52, 2D 56.
  EXPECT_WORD(OK(kGk110, clamp), op12(0x180) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | (5ull << 42) | (2ull << 48) | bit(51) | (12ull << 52) |
                                     bit(56));
  clamp.mode = Sm32SuClampMode::PitchLinear;
  clamp.round = Sm32SuClampRound::R16;
  clamp.is_s32 = clamp.is_2d = false;
  clamp.out_of_bounds = kSm70True;
  clamp.params = Sm70Src::immediate(0x1234);
  clamp.imm = 63;
  EXPECT_WORD(OK(kGk110, clamp), op12(0xb00) | kPt | 1 | dst(1) | s0(2) | s1(0x1234) | (63ull << 42) | (7ull << 48) | (9ull << 52));
  clamp.mode = Sm32SuClampMode::StoredInDescriptor;
  clamp.round = Sm32SuClampRound::R1;
  clamp.imm = 0;
  clamp.params = Sm70Src::cbuf(1, 0x30);
  EXPECT_WORD(OK(kGk110, clamp), op12(0x180) | order(1) | kPt | 2 | dst(1) | s0(2) | cb(1, 0x30) | (7ull << 48));
  clamp.imm = 64;
  CHECK(enc(kGk110, clamp) == Sm32Status::OutOfRange);
  clamp.imm = 0;
  clamp.round = static_cast<Sm32SuClampRound>(5);
  CHECK(enc(kGk110, clamp) == Sm32Status::OutOfRange);
  clamp.round = Sm32SuClampRound::R1;
  clamp.mode = static_cast<Sm32SuClampMode>(3);
  CHECK(enc(kGk110, clamp) == Sm32Status::OutOfRange);

  Sm32SuBfm bfm;
  bfm.dst = Sm70Dst::r(1);
  bfm.pdst = 1;
  bfm.src0 = Sm70Src::r(2);
  bfm.src1 = Sm70Src::r(3);
  bfm.src2 = Sm70Src::r(4);
  bfm.is_3d = true;
  // SUBFM.3D P1, R1, R2, R3, R4: register form 0x1e8 order 3, 3D 50, predicate 53:51.
  EXPECT_WORD(OK(kGk110, bfm), op12(0x1e8) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4) | bit(50) | (1ull << 51));
  bfm.src1 = Sm70Src::immediate(7);
  bfm.is_3d = false;
  EXPECT_WORD(OK(kGk110, bfm), op12(0xb68) | kPt | 1 | dst(1) | s0(2) | s1(7) | s2(4) | (1ull << 51));
  bfm.src2 = Sm70Src::r(4).negated();
  CHECK(enc(kGk110, bfm) == Sm32Status::BadModifier);

  Sm32SuEau eau;
  eau.dst = Sm70Dst::r(1);
  eau.off = Sm70Src::r(2);
  eau.bit_field = Sm70Src::r(3);
  eau.addr = Sm70Src::r(4);
  EXPECT_WORD(OK(kGk110, eau), op12(0x1ec) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4));
  eau.bit_field = Sm70Src::cbuf(2, 0x14);
  EXPECT_WORD(OK(kGk110, eau), op12(0x1ec) | order(1) | kPt | 2 | dst(1) | s0(2) | cb(2, 0x14) | s2(4));
  eau.addr = Sm70Src::cbuf(2, 0x14);
  CHECK(enc(kGk110, eau) == Sm32Status::BadOperand);

  Sm32IMadSp mad;
  mad.dst = Sm70Dst::r(1);
  mad.src0 = Sm70Src::r(2);
  mad.src1 = Sm70Src::r(3);
  mad.src2 = Sm70Src::r(4);
  mad.type0 = Sm32MadSpType::S24;
  mad.type1 = Sm32MadSpType::U24;
  mad.type2 = Sm32MadSpType::U32;
  // IMADSP.S24.U24.U32 R1, R2, R3, R4: register form 0x140 order 3; src0 sign 51, U24 = 1 at 53:52, src2 0 at 55:54, src1 sign 56, U24 = 1 at 57.
  EXPECT_WORD(OK(kGk110, mad), op12(0x140) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4) | bit(51) | (1ull << 52) | bit(57));
  mad.type0 = Sm32MadSpType::U16Hi;
  mad.type1 = Sm32MadSpType::S16Lo;
  mad.type2 = Sm32MadSpType::U16Lo;
  EXPECT_WORD(OK(kGk110, mad), op12(0x140) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4) | (3ull << 52) | (2ull << 54) | bit(56));
  mad.type2 = Sm32MadSpType::S32;   // the sign of a 32-bit addend does not change the sum
  EXPECT_WORD(OK(kGk110, mad), op12(0x140) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4) | (3ull << 52) | bit(56));
  mad.from_src1 = true;
  EXPECT_WORD(OK(kGk110, mad), op12(0x140) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4) | (3ull << 54));
  mad.from_src1 = false;
  mad.type2 = Sm32MadSpType::S24;   // src2 has no sign bit
  CHECK(enc(kGk110, mad) == Sm32Status::BadModifier);
  mad.type2 = Sm32MadSpType::U16Hi;   // not encodable for src2
  CHECK(enc(kGk110, mad) == Sm32Status::BadModifier);
  mad.type2 = Sm32MadSpType::U32;
  mad.type1 = Sm32MadSpType::U32;   // src1 is 24 or 16 (low) bits only
  CHECK(enc(kGk110, mad) == Sm32Status::BadModifier);
  mad.type1 = Sm32MadSpType::U16Hi;
  CHECK(enc(kGk110, mad) == Sm32Status::BadModifier);
  mad.type1 = static_cast<Sm32MadSpType>(8);
  CHECK(enc(kGk110, mad) == Sm32Status::OutOfRange);
}

static void test_surface_access() {
  Sm32SuLdGa ld;
  ld.dst = Sm70Dst::r(4);
  ld.type = Sm70MemType::B64;
  ld.offset_mode = Sm32SuGaOffset::U8;
  ld.cache = Sm32LdCache::CacheGlobal;
  ld.format = Sm70Src::r(3);
  ld.addr = Sm70Src::r(2);
  ld.out_of_bounds = Sm70Pred::p(1);
  // SULDGA.CG.64.U8 R4, [R2], R3, P1: opcode 0x798, type 35:33, cache 32:31, format 30:23, predicate 44:42 / 45, 0 at 47:46, offset mode 53:52.
  EXPECT_WORD(OK(kGk110, ld), op12(0x798) | kPt | 2 | dst(4) | s0(2) | s1(3) | (5ull << 33) | (1ull << 31) | (1ull << 42) | (2ull << 52));
  // The format from c[1][0x40]: opcode 0x300, type 58:56, cache 55:54. The default predicate is !PT (never out of bounds).
  ld.format = Sm70Src::cbuf(1, 0x40);
  ld.out_of_bounds = Sm70Pred::never();
  ld.type = Sm70MemType::B32;
  ld.dst = Sm70Dst::r(1);
  ld.offset_mode = Sm32SuGaOffset::S32;
  EXPECT_WORD(OK(kGk110, ld), op12(0x300) | kPt | 2 | dst(1) | s0(2) | cb(1, 0x40) | (4ull << 56) | (1ull << 54) | (7ull << 42) | bit(45) |
                                  (1ull << 52));
  ld.addr = Sm70Src::r(3);   // the address is a pair
  CHECK(enc(kGk110, ld) == Sm32Status::BadRegister);
  ld.addr = Sm70Src::r(2);
  ld.format = Sm70Src::immediate(0);
  CHECK(enc(kGk110, ld) == Sm32Status::BadOperand);
  ld.format = Sm70Src::r(3);
  ld.offset_mode = static_cast<Sm32SuGaOffset>(4);
  CHECK(enc(kGk110, ld) == Sm32Status::OutOfRange);

  Sm32SuStGa st;
  st.format = Sm70Src::r(3);
  st.addr = Sm70Src::r(2);
  st.data = Sm70Src::r(4);
  st.cache = Sm32StCache::WriteThrough;
  st.out_of_bounds = Sm70Pred::p(1, true);
  // SUSTGA.P.RGBA.WT [R2], R3, R4..R7, !P1: opcode 0x79c, format 9:2, 0 at 24:23, mask 28:25, type 35:33 = 0, offset mode 30:29,
  // cache 32:31, predicate 52:50 / 53, data 49:42.
  EXPECT_WORD(OK(kGk110, st), op12(0x79c) | kPt | 2 | dst(3) | s0(2) | (0xfull << 25) | (3ull << 31) | (1ull << 50) | bit(53) | s2(4));
  // Binary B32 with the format in c[2][8]: opcode 0x380, 0 at 3:2, 0 at 7:4, type 58:56, offset mode 9:8, cache 55:54.
  st.format = Sm70Src::cbuf(2, 8);
  st.access.formatted = false;
  st.access.type = Sm70MemType::B32;
  st.offset_mode = Sm32SuGaOffset::S8;
  st.cache = Sm32StCache::CacheGlobal;
  st.out_of_bounds = Sm70Pred::never();
  st.data = Sm70Src::r(5);
  EXPECT_WORD(OK(kGk110, st), op12(0x380) | kPt | 2 | (3ull << 8) | cb(2, 8) | (4ull << 56) | (1ull << 54) | (7ull << 50) | bit(53) | s0(2) | s2(5));
  st.access.type = Sm70MemType::B64;   // R5 is not a pair
  CHECK(enc(kGk110, st) == Sm32Status::BadRegister);
  st.access.formatted = true;
  st.access.channel_mask = 0x5;
  CHECK(enc(kGk110, st) == Sm32Status::OutOfRange);
  st.access.channel_mask = 0x3;
  st.data = Sm70Src::r(4);
  EXPECT_WORD(OK(kGk110, st), op12(0x380) | kPt | 2 | (3ull << 4) | (3ull << 8) | cb(2, 8) | (1ull << 54) | (7ull << 50) | bit(53) | s0(2) | s2(4));
  st.data = Sm70Src::immediate(0);
  CHECK(enc(kGk110, st) == Sm32Status::BadOperand);
}

int main() {
  test_ld_st();
  test_shared_lock();
  test_atom();
  test_ldc_cctl_membar();
  test_attributes();
  test_system_values();
  test_surface_helpers();
  test_surface_access();
  if (g_failed != 0) {
    printf("NvIsaSm32MemoryTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm32MemoryTest: all passed\n");
  return 0;
}

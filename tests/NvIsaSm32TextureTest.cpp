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

// Host test of the SM 3.2 - 3.7 texture encoder (NvIsaSm32Texture.cpp). The expected words are worked out by hand from the Tex, Tld, Tld4,
// Tmml, Txd and Txq tables of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md (the bound TLD, TMML and TXD forms from the GK110 codegen TEX
// table): opcode 63:52, form selector 1:0, guard 20:18 (PT = 7), dst 9:2, src0 17:10, src1 30:23, nodep 31, 0x2 at 33:32, channel mask
// 37:34, dimension 40:38. Every refusal path is tried.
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


static constexpr uint64_t kCommon = 2ull << 32;
static constexpr uint64_t mask(uint64_t m) { return m << 34; }
static constexpr uint64_t dim(Sm50TexDim d) { return uint64_t(d) << 38; }

static void test_tex() {
  Sm32Tex op;
  op.tex = Sm50TexRef::bound(5);
  op.dst = Sm70Dst::r(0);
  op.src0 = Sm70Src::r(4);
  op.src1 = Sm70Src::r(5);
  op.lod = Sm50LodMode::Bias;
  // TEX.B R0..R3, R4, R5, 0x5, 2D: bound opcode 0x600 form 1, index 59:47, lod 46:44.
  EXPECT_WORD(OK(kGk110, op), op12(0x600) | kPt | 1 | dst(0) | s0(4) | s1(5) | kCommon | mask(0xf) | dim(Sm50TexDim::D2) | (2ull << 44) | (5ull << 47));
  // Bindless, shadow, non-divergent, offsets, nodep, cube array, two components.
  op.tex = Sm50TexRef::handle_in_register();
  op.lod = Sm50LodMode::Lod;
  op.z_cmpr = op.non_divergent = op.nodep = true;
  op.offset = Sm50TexOffset::AddOffI;
  op.dim = Sm50TexDim::ArrayCube;
  op.channel_mask = 0x9;
  op.dst = Sm70Dst::r(2);
  EXPECT_WORD(OK(kGk110, op), op12(0x7d8) | kPt | 2 | dst(2) | s0(4) | s1(5) | bit(31) | kCommon | mask(0x9) | dim(Sm50TexDim::ArrayCube) | bit(41) |
                                  bit(42) | bit(43) | (3ull << 44));
  op.dst = Sm70Dst::r(3);   // two components: an aligned pair
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
  op.dst = Sm70Dst::r(2);
  op.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.offset = Sm50TexOffset::None;
  op.channel_mask = 0;
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.channel_mask = 0xf;
  op.dst = Sm70Dst::r(4);
  op.dim = static_cast<Sm50TexDim>(5);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.dim = Sm50TexDim::D2;
  op.tex = Sm50TexRef::bound(8192);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.tex = Sm50TexRef::bound(8191);
  EXPECT_WORD(OK(kGk110, op), op12(0x600) | kPt | 1 | dst(4) | s0(4) | s1(5) | kCommon | mask(0xf) | dim(Sm50TexDim::D2) | bit(41) | bit(42) |
                                  (3ull << 44) | (8191ull << 47) | bit(31));
  op.src1 = Sm70Src::immediate(0);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.src1 = Sm70Src::r(5);
  op.lod = static_cast<Sm50LodMode>(4);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.lod = Sm50LodMode::Auto;
  CHECK(enc(kGm107, op) == Sm32Status::WrongGeneration);
}

static void test_tld_tld4() {
  Sm32Tld op;
  op.tex = Sm50TexRef::bound(3);
  op.dst = Sm70Dst::r(0);
  op.src0 = Sm70Src::r(4);
  op.src1 = Sm70Src::r(6);
  op.lod = Sm50LodMode::Lod;
  op.multisample = true;
  op.offset = Sm50TexOffset::AddOffI;
  // TLD.LL.MS.AOFFI bound 3: codegen's TXF form (opcode 0x700, form 2, index from 45), offsets 41, MS 43, level 44.
  EXPECT_WORD(OK(kGk110, op), op12(0x700) | kPt | 2 | dst(0) | s0(4) | s1(6) | kCommon | mask(0xf) | dim(Sm50TexDim::D2) | bit(41) | bit(43) | bit(44) |
                                  (3ull << 45));
  op.tex = Sm50TexRef::handle_in_register();
  op.lod = Sm50LodMode::Zero;
  op.multisample = false;
  op.offset = Sm50TexOffset::None;
  op.dim = Sm50TexDim::D3;
  op.channel_mask = 0x1;
  op.dst = Sm70Dst::r(9);
  EXPECT_WORD(OK(kGk110, op), op12(0x780) | kPt | 2 | dst(9) | s0(4) | s1(6) | kCommon | mask(0x1) | dim(Sm50TexDim::D3));
  op.tex = Sm50TexRef::bound(8191);
  EXPECT_WORD(OK(kGk110, op), op12(0x700) | kPt | 2 | dst(9) | s0(4) | s1(6) | kCommon | mask(0x1) | dim(Sm50TexDim::D3) | (8191ull << 45));
  op.lod = Sm50LodMode::Auto;   // TLD reads level zero or a given level
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.lod = Sm50LodMode::Zero;
  op.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);

  Sm32Tld4 g;
  g.tex = Sm50TexRef::bound(2);
  g.dst = Sm70Dst::r(0);
  g.src0 = Sm70Src::r(4);
  g.src1 = Sm70Src::zero();
  g.offset = Sm50TexOffset::PerPx;
  g.component = 2;
  g.z_cmpr = true;
  // TLD4.B.PTP.DC bound 2: opcode 0x700 form 1, shadow 42, offsets 44:43, component 46:45, index 59:47.
  EXPECT_WORD(OK(kGk110, g), op12(0x700) | kPt | 1 | dst(0) | s0(4) | s1(255) | kCommon | mask(0xf) | dim(Sm50TexDim::D2) | bit(42) | (2ull << 43) |
                                 (2ull << 45) | (2ull << 47));
  g.tex = Sm50TexRef::handle_in_register();
  g.offset = Sm50TexOffset::AddOffI;
  g.component = 3;
  g.z_cmpr = false;
  EXPECT_WORD(OK(kGk110, g), op12(0x7dc) | kPt | 2 | dst(0) | s0(4) | s1(255) | kCommon | mask(0xf) | dim(Sm50TexDim::D2) | (1ull << 43) | (3ull << 45));
  g.component = 4;
  CHECK(enc(kGk110, g) == Sm32Status::OutOfRange);
  g.component = 0;
  g.offset = static_cast<Sm50TexOffset>(3);
  CHECK(enc(kGk110, g) == Sm32Status::OutOfRange);
}

static void test_tmml_txd_txq() {
  Sm32Tmml m;
  m.tex = Sm50TexRef::bound(7);
  m.dst = Sm70Dst::r(0);
  m.src0 = Sm70Src::r(2);
  m.src1 = Sm70Src::zero();
  // TMML bound 7: codegen's TXLQ form (opcode 0x768, form 2, index from 41).
  EXPECT_WORD(OK(kGk110, m), op12(0x768) | kPt | 2 | dst(0) | s0(2) | s1(255) | kCommon | mask(0x3) | dim(Sm50TexDim::D2) | (7ull << 41));
  m.non_divergent = true;   // the index starts at the NDV bit
  CHECK(enc(kGk110, m) == Sm32Status::BadModifier);
  m.tex = Sm50TexRef::handle_in_register();
  EXPECT_WORD(OK(kGk110, m), op12(0x7e8) | kPt | 2 | dst(0) | s0(2) | s1(255) | kCommon | mask(0x3) | dim(Sm50TexDim::D2) | bit(41));

  Sm32Txd d;
  d.tex = Sm50TexRef::bound(1);
  d.dst = Sm70Dst::r(0);
  d.src0 = Sm70Src::r(4);
  d.src1 = Sm70Src::r(8);
  d.offset = Sm50TexOffset::AddOffI;
  // TXD.AOFFI bound 1: codegen's form (opcode 0x760, form 2, index from 41), offsets at 54.
  EXPECT_WORD(OK(kGk110, d), op12(0x760) | kPt | 2 | dst(0) | s0(4) | s1(8) | kCommon | mask(0xf) | dim(Sm50TexDim::D2) | (1ull << 41) | bit(54));
  d.tex = Sm50TexRef::handle_in_register();
  d.dim = Sm50TexDim::Array2D;
  EXPECT_WORD(OK(kGk110, d), op12(0x7e0) | kPt | 2 | dst(0) | s0(4) | s1(8) | kCommon | mask(0xf) | dim(Sm50TexDim::Array2D) | bit(54));
  d.offset = Sm50TexOffset::PerPx;
  CHECK(enc(kGk110, d) == Sm32Status::BadModifier);

  Sm32Txq q;
  q.tex = Sm50TexRef::bound(9);
  q.dst = Sm70Dst::r(4);
  q.src = Sm70Src::r(1);
  q.query = Sm50TexQuery::TextureType;
  // TXQ.TYPE bound 9: opcode 0x754 form 2, query 30:25, index 53:41.
  EXPECT_WORD(OK(kGk110, q), op12(0x754) | kPt | 2 | dst(4) | s0(1) | (2ull << 25) | kCommon | mask(0xf) | (9ull << 41));
  q.tex = Sm50TexRef::handle_in_register();
  q.query = Sm50TexQuery::SamplerPos;
  q.channel_mask = 0x3;
  q.nodep = true;
  EXPECT_WORD(OK(kGk110, q), op12(0x7d4) | kPt | 2 | dst(4) | s0(1) | (5ull << 25) | bit(31) | kCommon | mask(0x3));
  q.query = static_cast<Sm50TexQuery>(3);
  CHECK(enc(kGk110, q) == Sm32Status::OutOfRange);
  q.query = Sm50TexQuery::Dimension;
  q.src = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGk110, q) == Sm32Status::BadOperand);
  q.src = Sm70Src::r(1);
  q.channel_mask = 0x10;
  CHECK(enc(kGk110, q) == Sm32Status::OutOfRange);
}

int main() {
  test_tex();
  test_tld_tld4();
  test_tmml_txd_txq();
  if (g_failed != 0) {
    printf("NvIsaSm32TextureTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm32TextureTest: all passed\n");
  return 0;
}

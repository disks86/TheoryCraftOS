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

// Host test of the SM 3.2 - 3.7 control encoder (NvIsaSm32Control.cpp). The expected words are worked out by hand from the Bra, SSy, Sync,
// Brk, PBk, Cont, PCnt, Exit, Kill, Nop, Bar, TexDepBar and Vote tables of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md (the BAR arrive,
// reduction and immediate forms from the GK110 codegen BAR table): opcode 63:52, form selector 1:0, guard 20:18 (PT = 7), relative offset
// 46:23. Every refusal path is tried.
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


static void test_branches() {
  Sm32Branch op;
  op.offset = 0x40;
  // BRA 0x40: opcode 0x120 form 0, condition 0xf at 5:2, offset 46:23.
  EXPECT_WORD(OK(kGk110, op), op12(0x120) | kPt | (0xfull << 2) | (0x40ull << 23));
  // A predicated backward branch: -8 in 24 bits.
  op.guard = Sm70Pred::p(2, true);
  op.offset = -8;
  EXPECT_WORD(OK(kGk110, op), op12(0x120) | (2ull << 18) | bit(21) | (0xfull << 2) | (0xfffff8ull << 23));
  // SSY / PBK / PCNT: 0x148 / 0x150 / 0x158, condition 0xf at 7:2.
  op.guard = Sm70Pred::always();
  op.offset = 0x7ffff8;
  op.op = Sm50BranchOp::Ssy;
  EXPECT_WORD(OK(kGk110, op), op12(0x148) | kPt | (0xfull << 2) | (0x7ffff8ull << 23));
  op.op = Sm50BranchOp::PBk;
  EXPECT_WORD(OK(kGk110, op), op12(0x150) | kPt | (0xfull << 2) | (0x7ffff8ull << 23));
  op.op = Sm50BranchOp::PCnt;
  op.offset = -0x800000;
  EXPECT_WORD(OK(kGk110, op), op12(0x158) | kPt | (0xfull << 2) | (0x800000ull << 23));
  // Refusals: a guarded stack push, an offset that is not a multiple of 8 or does not fit 24 bits, a bad operation.
  op.guard = Sm70Pred::p(0);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.guard = Sm70Pred::always();
  op.offset = 4;
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.offset = 0x800000;
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.offset = 0;
  op.op = static_cast<Sm50BranchOp>(4);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
}

static void test_flow() {
  Sm32Flow op;
  op.op = Sm50FlowOp::Exit;
  EXPECT_WORD(OK(kGk110, op), op12(0x180) | kPt | (0xfull << 2));
  op.op = Sm50FlowOp::Brk;
  EXPECT_WORD(OK(kGk110, op), op12(0x1a0) | kPt | (0xfull << 2));
  op.op = Sm50FlowOp::Cont;
  EXPECT_WORD(OK(kGk110, op), op12(0x1a8) | kPt | (0xfull << 2));
  op.op = Sm50FlowOp::Kill;
  op.guard = Sm70Pred::p(1);
  EXPECT_WORD(OK(kGk110, op), op12(0x198) | (1ull << 18) | (0xfull << 2));
  // SYNC: NOP's opcode 0x858 (form 2) with the condition at 13:10 and bit 22.
  op.op = Sm50FlowOp::Sync;
  op.guard = Sm70Pred::always();
  EXPECT_WORD(OK(kGk110, op), op12(0x858) | kPt | 2 | (0xfull << 10) | bit(22));
  op.op = static_cast<Sm50FlowOp>(5);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);

  Sm32Nop nop;
  EXPECT_WORD(OK(kGk110, nop), op12(0x858) | kPt | 2 | (0xfull << 10));
  CHECK(enc(kGm107, nop) == Sm32Status::WrongGeneration);

  Sm32TexDepBar bar;
  bar.textures_left = 62;
  EXPECT_WORD(OK(kGk110, bar), op12(0x770) | kPt | 2 | (62ull << 23));
  bar.textures_left = 63;
  EXPECT_WORD(OK(kGk110, bar), op12(0x770) | kPt | 2 | (63ull << 23));
  bar.textures_left = 64;
  CHECK(enc(kGk110, bar) == Sm32Status::OutOfRange);
}

static void test_bar() {
  Sm32Bar op;
  // NAK's BAR.SYNC 0: opcode 0x854 form 2, RZ at 17:10 and 30:23, zeros at 37:35 and 39:38, PT at 44:42.
  EXPECT_WORD(OK(kGk110, op), op12(0x854) | kPt | 2 | s0(255) | s1(255) | (7ull << 42));
  // BAR.SYNC 3, 64 (immediates: id flag 47, count flag 46).
  op.id = Sm70Src::immediate(3);
  op.count = Sm70Src::immediate(64);
  EXPECT_WORD(OK(kGk110, op), op12(0x854) | kPt | 2 | s0(3) | bit(47) | s1(64) | bit(46) | (7ull << 42));
  // BAR.ARV R1, R2 (arrive 35).
  op.op = Sm50BarOp::Arrive;
  op.id = Sm70Src::r(1);
  op.count = Sm70Src::r(2);
  EXPECT_WORD(OK(kGk110, op), op12(0x854) | kPt | 2 | s0(1) | s1(2) | bit(35) | (7ull << 42));
  // BAR.RED.POPC / AND / OR with a predicate (36; 36 + 38; 36 + 39), the count 4095 (12 bits).
  op.op = Sm50BarOp::RedPopc;
  op.id = Sm70Src::immediate(15);
  op.count = Sm70Src::immediate(4095);
  op.pred = Sm70Pred::p(2, true);
  EXPECT_WORD(OK(kGk110, op), op12(0x854) | kPt | 2 | s0(15) | bit(47) | (4095ull << 23) | bit(46) | bit(36) | (2ull << 42) | bit(45));
  op.op = Sm50BarOp::RedAnd;
  EXPECT_WORD(OK(kGk110, op), op12(0x854) | kPt | 2 | s0(15) | bit(47) | (4095ull << 23) | bit(46) | bit(36) | bit(38) | (2ull << 42) | bit(45));
  op.op = Sm50BarOp::RedOr;
  op.count = Sm70Src::unused();   // all threads: RZ
  EXPECT_WORD(OK(kGk110, op), op12(0x854) | kPt | 2 | s0(15) | bit(47) | s1(255) | bit(36) | bit(39) | (2ull << 42) | bit(45));
  // Refusals.
  op.count = Sm70Src::immediate(4096);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.count = Sm70Src::unused();
  op.id = Sm70Src::immediate(16);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.id = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.id = Sm70Src::r(1).negated();
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.id = Sm70Src::r(1);
  op.op = Sm50BarOp::Sync;   // only reductions read a predicate
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.pred = Sm70Pred::always();
  op.op = static_cast<Sm50BarOp>(5);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
}

static void test_vote() {
  Sm32Vote op;
  op.ballot = Sm70Dst::r(1);
  op.vote = 2;
  op.pred = Sm70Pred::p(3, true);
  op.op = Sm50VoteOp::Any;
  // VOTE.ANY R1, P2, !P3: opcode 0x86c form 2, ballot 9:2, vote 50:48, pred 44:42 / 45, op 52:51.
  EXPECT_WORD(OK(kGk110, op), op12(0x86c) | kPt | 2 | dst(1) | (2ull << 48) | (3ull << 42) | bit(45) | (1ull << 51));
  op.ballot = Sm70Dst::discard();
  op.vote = kSm70True;
  op.pred = Sm70Pred::always();
  op.op = Sm50VoteOp::Eq;
  EXPECT_WORD(OK(kGk110, op), op12(0x86c) | kPt | 2 | dst(255) | (7ull << 48) | (7ull << 42) | (2ull << 51));
  op.op = static_cast<Sm50VoteOp>(3);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
}

int main() {
  test_branches();
  test_flow();
  test_bar();
  test_vote();
  if (g_failed != 0) {
    printf("NvIsaSm32ControlTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm32ControlTest: all passed\n");
  return 0;
}

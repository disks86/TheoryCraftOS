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

// Host test of the SM 2.x / 3.0 control encoder (NvIsaSm20Control.cpp). The expected words are worked out by hand from the tables of
// docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md (NAK rows, the NVC0 codegen Flow, NOP, BAR and TEXBAR words) and ShaderIsa.md 6.2.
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

enum : uint64_t { kMove = 4, kTex = 6, kExec = 7 };
static constexpr uint64_t op(uint64_t unit, uint64_t opcode) { return unit | (opcode << 58); }
static constexpr uint64_t kPt = 7ull << 10;
static constexpr uint64_t kAlways = 0xfull << 5;   // the condition-code test "always" at 8:5
static constexpr uint64_t kRz = 63;
static constexpr uint64_t bit(uint32_t n) { return 1ull << n; }
static constexpr uint64_t offset(int64_t o) { return (uint64_t(o) & 0xffffff) << 26; }

static void test_branches() {
  Sm20Branch b;
  b.guard = Sm70Pred::p(1);
  b.offset = 0x40;
  // codegen's relative BRA: word 0 0x7 (unit Exec) | 0x1e0, word 1 0x40000000 (opcode 0x10), the offset at 49:26.
  EXPECT_WORD(OK(kGf100, b), op(kExec, 0x10) | (1ull << 10) | kAlways | offset(0x40));
  b.offset = -8;
  EXPECT_WORD(OK(kGk104, b), op(kExec, 0x10) | (1ull << 10) | kAlways | offset(-8));
  b.offset = 4;   // a multiple of 8
  CHECK(enc(kGf100, b) == Sm20Status::OutOfRange);
  b.offset = 1 << 23;   // 24 signed bits
  CHECK(enc(kGf100, b) == Sm20Status::OutOfRange);
  b.offset = 0;
  CHECK(enc(kGk110, b) == Sm20Status::WrongGeneration);

  Sm20Branch s;
  s.op = Sm50BranchOp::Ssy;
  s.offset = 0x20;
  EXPECT_WORD(OK(kGf100, s), op(kExec, 0x18) | kPt | offset(0x20));
  s.op = Sm50BranchOp::PBk;
  EXPECT_WORD(OK(kGf100, s), op(kExec, 0x1a) | kPt | offset(0x20));
  s.op = Sm50BranchOp::PCnt;
  EXPECT_WORD(OK(kGf100, s), op(kExec, 0x1c) | kPt | offset(0x20));
  s.guard = Sm70Pred::p(0);   // the stack pushes are not predicable
  CHECK(enc(kGf100, s) == Sm20Status::BadOperand);
}

static void test_flow() {
  Sm20Flow f;
  f.op = Sm50FlowOp::Exit;
  EXPECT_WORD(OK(kGf100, f), op(kExec, 0x20) | kPt | kAlways);
  f.op = Sm50FlowOp::Kill;
  f.guard = Sm70Pred::p(2, true);
  EXPECT_WORD(OK(kGf100, f), op(kExec, 0x26) | (2ull << 10) | bit(13) | kAlways);
  f.guard = Sm70Pred::always();
  f.op = Sm50FlowOp::Brk;
  EXPECT_WORD(OK(kGf100, f), op(kExec, 0x2a) | kPt | kAlways);
  f.op = Sm50FlowOp::Cont;
  EXPECT_WORD(OK(kGf100, f), op(kExec, 0x2c) | kPt | kAlways);
  // SYNC is NOP (unit Move, opcode 0x10) with bit 4.
  f.op = Sm50FlowOp::Sync;
  EXPECT_WORD(OK(kGf100, f), op(kMove, 0x10) | kPt | kAlways | bit(4));
  f.op = static_cast<Sm50FlowOp>(5);
  CHECK(enc(kGf100, f) == Sm20Status::OutOfRange);

  // codegen's NOP: word 0 0x1e4 plus the guard, word 1 0x40000000.
  Sm20Nop n;
  EXPECT_WORD(OK(kGf100, n), 0x40000000000001e4ull | kPt);
}

static void test_bar() {
  Sm20Bar b;
  // NAK's BAR.SYNC 0: the id and count from RZ, the predicate PT, no results (RZ, PT).
  EXPECT_WORD(OK(kGf100, b), op(kMove, 0x14) | kPt | (kRz << 14) | (kRz << 20) | (kRz << 26) | (7ull << 49) | (7ull << 53));
  // BAR.ARRIVE 1, 64 threads: codegen word 0 0x84, the id immediate with flag 47, the 12-bit count from 26 with flag 46.
  b.op = Sm50BarOp::Arrive;
  b.id = Sm70Src::immediate(1);
  b.count = Sm70Src::immediate(64);
  EXPECT_WORD(OK(kGf100, b), op(kMove, 0x14) | kPt | bit(7) | (kRz << 14) | (1ull << 20) | bit(47) | (64ull << 26) | bit(46) | (7ull << 49) |
                                 (7ull << 53));
  b.count = Sm70Src::immediate(0x1000);
  CHECK(enc(kGf100, b) == Sm20Status::OutOfRange);
  b.id = Sm70Src::immediate(16);
  b.count = Sm70Src::immediate(64);
  CHECK(enc(kGf100, b) == Sm20Status::OutOfRange);
  // BAR.RED.POPC 0 into R1 under P2; the count all threads (RZ).
  Sm20Bar p;
  p.op = Sm50BarOp::RedPopc;
  p.id = Sm70Src::immediate(0);
  p.pred = Sm70Pred::p(2);
  p.dst = Sm70Dst::r(1);
  EXPECT_WORD(OK(kGk104, p), op(kMove, 0x14) | kPt | (1ull << 14) | bit(47) | (kRz << 26) | (2ull << 49) | (7ull << 53));
  p.dst = Sm70Dst::discard();   // a POPC without its result is a SYNC
  CHECK(enc(kGk104, p) == Sm20Status::BadOperand);
  // BAR.RED.AND on the barrier in R2 under !P1 into P3: codegen word 0 0x24.
  Sm20Bar a;
  a.op = Sm50BarOp::RedAnd;
  a.id = Sm70Src::r(2);
  a.pred = Sm70Pred::p(1, true);
  a.pdst = 3;
  EXPECT_WORD(OK(kGf100, a), op(kMove, 0x14) | kPt | bit(5) | (kRz << 14) | (2ull << 20) | (kRz << 26) | (1ull << 49) | bit(52) | (3ull << 53));
  a.op = Sm50BarOp::RedOr;
  EXPECT_WORD(OK(kGf100, a), op(kMove, 0x14) | kPt | bit(6) | (kRz << 14) | (2ull << 20) | (kRz << 26) | (1ull << 49) | bit(52) | (3ull << 53));
  // Only a reduction reads a predicate; only AND / OR write one; only POPC writes a GPR.
  Sm20Bar s;
  s.pred = Sm70Pred::p(1);
  CHECK(enc(kGf100, s) == Sm20Status::BadOperand);
  s.pred = Sm70Pred::always();
  s.pdst = 1;
  CHECK(enc(kGf100, s) == Sm20Status::BadOperand);
  s.pdst = kSm70True;
  s.dst = Sm70Dst::r(1);
  CHECK(enc(kGf100, s) == Sm20Status::BadOperand);
  s.dst = Sm70Dst::discard();
  s.id = Sm70Src::r(1).negated();
  CHECK(enc(kGf100, s) == Sm20Status::BadModifier);
}

static void test_texdepbar_and_vote() {
  Sm20TexDepBar t;
  t.textures_left = 2;
  // codegen's TEXBAR: word 0 0x6 | count << 26 with the condition 0xf at 5, word 1 0xf0000000.
  EXPECT_WORD(OK(kGk104, t), op(kTex, 0x3c) | kPt | kAlways | (2ull << 26));
  CHECK(enc(kGf100, t) == Sm20Status::WrongGeneration);   // Fermi interlocks texture results
  t.textures_left = 64;
  CHECK(enc(kGk104, t) == Sm20Status::OutOfRange);

  Sm20Vote v;
  v.op = Sm50VoteOp::Any;
  v.ballot = Sm70Dst::r(1);
  v.vote = 2;
  v.pred = Sm70Pred::p(3, true);
  EXPECT_WORD(OK(kGf100, v), op(kMove, 0x12) | kPt | (1ull << 5) | (1ull << 14) | (3ull << 20) | bit(23) | (2ull << 54));
  Sm20Vote n;   // no results: RZ and PT
  EXPECT_WORD(OK(kGf100, n), op(kMove, 0x12) | kPt | (kRz << 14) | (7ull << 20) | (7ull << 54));
  n.op = static_cast<Sm50VoteOp>(3);
  CHECK(enc(kGf100, n) == Sm20Status::OutOfRange);
}

int main() {
  test_branches();
  test_flow();
  test_bar();
  test_texdepbar_and_vote();
  if (g_failed != 0) {
    printf("NvIsaSm20ControlTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm20ControlTest: all passed\n");
  return 0;
}

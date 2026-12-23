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

// Host test of the IntelEu scoreboard pass (docs/Hardware/Intel/ExecutionUnitIsa.md 11.9.3; checklist item F3): small programs whose
// SWSB fields and SYNC.nop insertions follow from the nine rules, every emitted instruction checked to encode, and the refusals
// (no scoreboard, malformed blocks).
#include <initializer_list>
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuScoreboard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

Instruction op3(Mnemonic op, Type t, uint16_t dst, uint16_t a, uint16_t b) {
  Instruction i;
  i.op = op;
  i.dst = grf_dst(dst, 0, t);
  i.src[0] = grf(a, 0, t);
  i.src[1] = grf(b, 0, t);
  return i;
}
Instruction fadd(uint16_t d, uint16_t a, uint16_t b) { return op3(Mnemonic::Add, Type::F, d, a, b); }
Instruction iadd(uint16_t d, uint16_t a, uint16_t b) { return op3(Mnemonic::Add, Type::D, d, a, b); }

// A sampler message: two payload registers from `src`, `rlen` response registers at `dst` (0: none).
Instruction send(const DeviceTraits& d, uint16_t dst, uint16_t src, uint8_t rlen, bool eot = false) {
  SendRequest r;
  r.sfid = static_cast<uint8_t>(enums::kSfidSampler);
  r.desc = Descriptor{2, rlen, true, 0};
  r.payload.src0 = grf(src, 0, Type::UD);
  r.response = rlen ? grf_dst(dst, 0, Type::UW) : null_operand(Type::UW);
  r.exec_size = d.generation >= Generation::Xe2 ? 16 : 8;
  r.eot = eot;
  const Optional<Instruction> s = build_send(d, r);
  CHECK(s.has_value());
  return s.has_value() ? s.value() : Instruction{};
}

struct Run {
  drivertest::DmaArena& arena;
  List<Instruction> out;
  List<uint32_t> index;
  ScoreboardStatus status = ScoreboardStatus::Ok;
  explicit Run(drivertest::DmaArena& a) : arena(a), out(a), index(a) {}

  void go(const DeviceTraits& d, std::initializer_list<Instruction> code, ArrayView<const ScoreboardBlock> blocks = {},
          const ScoreboardOptions& o = {}) {
    status = assign_scoreboard(d, ArrayView<const Instruction>(code.begin(), code.size()), blocks, arena, out, index, o);
    if (status != ScoreboardStatus::Ok) return;
    // Everything the pass emits assembles, and an input instruction keeps its operands.
    for (const Instruction& i : out.view()) {
      Word128 w;
      const EncodeStatus e = encode(d, i, w);
      CHECK(e == EncodeStatus::Ok);
      if (e != EncodeStatus::Ok) printf("  %s: %s swsb %#x\n", mnemonic_name(i.op), encode_status_name(e), i.swsb);
    }
    // index[n] is where instruction n's SYNC.nops start (a branch to n lands there); the instruction itself is the last one emitted before
    // instruction n + 1's.
    uint32_t n = 0;
    for (const Instruction& i : code) {
      const uint64_t end = n + 1 < code.size() ? index[n + 1] : out.count();
      CHECK(index[n] < end && end <= out.count());
      Instruction o = out[end - 1];
      o.swsb = i.swsb;
      CHECK(o == i);
      ++n;
    }
  }
  Swsb field(const DeviceTraits& d, uint32_t at) const {
    const Optional<Swsb> s = decode_swsb(d.generation, out[at].swsb, swsb_class(d, out[at]));
    CHECK(s.has_value());
    return s.has_value() ? s.value() : Swsb{};
  }
};

bool is_sync_nop(const Instruction& i) { return i.op == Mnemonic::Sync && i.sync_function == enums::kSyncNop; }

void test_regdist(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen12_5);
  // Float result read by the next float instruction: F@1.
  {
    Run r(arena);
    r.go(d, {fadd(10, 1, 2), fadd(11, 10, 3)});
    CHECK(r.status == ScoreboardStatus::Ok && r.out.count() == 2);
    CHECK(r.out[0].swsb == 0);
    CHECK(r.field(d, 1) == swsb_regdist(1, Pipe::Float));
  }
  // An integer result read two float instructions later: I@1 (one integer instruction issued since).
  {
    Run r(arena);
    r.go(d, {iadd(10, 1, 2), fadd(20, 3, 4), fadd(21, 3, 4), op3(Mnemonic::Mov, Type::D, 12, 10, 10)});
    CHECK(r.out.count() == 4 && r.field(d, 3) == swsb_regdist(1, Pipe::Int));
  }
  // Distances count per pipe: F@3 after two more float instructions, nothing after seven.
  {
    Run r(arena);
    r.go(d, {fadd(10, 1, 2), fadd(20, 3, 4), fadd(21, 3, 4), fadd(22, 10, 4)});
    CHECK(r.field(d, 3) == swsb_regdist(3, Pipe::Float));
    Run far(arena);
    far.go(d, {fadd(10, 1, 2), fadd(20, 3, 4), fadd(21, 3, 4), fadd(22, 3, 4), fadd(23, 3, 4), fadd(24, 3, 4), fadd(25, 3, 4),
               fadd(26, 3, 4), fadd(27, 10, 4)});
    CHECK(far.out.count() == 9 && far.out[8].swsb == 0);
  }
  // Two pipes: the nearer RegDist in the field, the other on a SYNC.nop before it; the index map follows the shift.
  {
    Run r(arena);
    r.go(d, {fadd(10, 1, 2), iadd(11, 1, 2), fadd(12, 10, 11), fadd(13, 1, 2)});
    CHECK(r.out.count() == 5);
    CHECK(r.index[2] == 2 && r.index[3] == 4);
    CHECK(is_sync_nop(r.out[2]) && r.out[3].op == Mnemonic::Add);
    const Swsb a = r.field(d, 2), b = r.field(d, 3);
    CHECK((a == swsb_regdist(1, Pipe::Float) && b == swsb_regdist(1, Pipe::Int)) ||
          (a == swsb_regdist(1, Pipe::Int) && b == swsb_regdist(1, Pipe::Float)));
  }
  // Write after write in another pipe needs RegDist; in the same pipe it does not.
  {
    Run r(arena);
    r.go(d, {fadd(10, 1, 2), iadd(10, 3, 4), iadd(10, 3, 4)});
    CHECK(r.field(d, 1) == swsb_regdist(1, Pipe::Float) && r.out[2].swsb == 0);
  }
  // Byte ranges: a write of r10 is not a dependency for a read of r11, a SIMD16 float write covers r10 and r11.
  {
    Run r(arena);
    Instruction wide = fadd(10, 1, 2);
    wide.exec_size = 16;
    wide.src[0] = grf(1, 0, Type::F, Region{16, 16, 1});
    wide.src[1] = grf(3, 0, Type::F, Region{16, 16, 1});
    r.go(d, {fadd(10, 1, 2), fadd(12, 11, 11), wide, fadd(13, 11, 11)});
    CHECK(r.out[1].swsb == 0 && r.field(d, 3) == swsb_regdist(1, Pipe::Float));
  }
  // Flags: a condition modifier then a predicated instruction.
  {
    Run r(arena);
    Instruction cmp = iadd(10, 1, 2);
    cmp.op = Mnemonic::Cmp;
    cmp.cond_modifier = 2;
    cmp.dst = null_operand(Type::D);
    Instruction sel = fadd(12, 3, 4);
    sel.pred_control = 1;
    r.go(d, {cmp, sel});
    CHECK(r.field(d, 1) == swsb_regdist(1, Pipe::Int));
  }
  // Gen12.0: one pipe, plain distances.
  {
    const DeviceTraits g12 = default_device_traits(Generation::Gen12);
    Run r(arena);
    r.go(g12, {iadd(10, 1, 2), fadd(11, 3, 4), fadd(12, 10, 4)});
    CHECK(r.field(g12, 2) == swsb_regdist(2, Pipe::None));
  }
}

void test_tokens(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen12_5);
  // A send's response read by an ALU instruction: SET $0 then $0.dst.
  {
    Run r(arena);
    r.go(d, {send(d, 20, 4, 2), fadd(30, 21, 21)});
    CHECK(r.field(d, 0) == swsb_token(SbidMode::Set, 0));
    CHECK(r.field(d, 1) == swsb_token(SbidMode::Dst, 0));
  }
  // Overwriting the payload of a send in flight: $0.src; reading it is free.
  {
    Run r(arena);
    r.go(d, {send(d, 20, 4, 1), fadd(30, 4, 5), fadd(5, 1, 2)});
    CHECK(r.out[1].swsb == 0 && r.field(d, 2) == swsb_token(SbidMode::Src, 0));
  }
  // A wait clears the token: the second reader needs nothing.
  {
    Run r(arena);
    r.go(d, {send(d, 20, 4, 1), fadd(30, 20, 20), fadd(31, 20, 20)});
    CHECK(r.field(d, 1) == swsb_token(SbidMode::Dst, 0) && r.out[2].swsb == 0);
  }
  // RegDist and a token together in the combined form, when the RegDist pipe is the instruction's inferred pipe.
  {
    Run r(arena);
    r.go(d, {send(d, 20, 4, 1), fadd(10, 1, 2), fadd(30, 20, 10)});
    CHECK(r.out.count() == 3);
    CHECK(r.field(d, 2) == (Swsb{1, Pipe::None, 0, SbidMode::Dst, false}));
  }
  // Tokens are handed out round robin: the seventeenth send waits for the first token before taking it again.
  {
    Run r(arena);
    List<Instruction> code(arena);
    for (uint16_t i = 0; i < 17; ++i) CHECK(code.push_back(send(d, static_cast<uint16_t>(40 + i), 4, 1)));
    const ScoreboardStatus s = assign_scoreboard(d, code.view(), {}, arena, r.out, r.index);
    CHECK(s == ScoreboardStatus::Ok && r.out.count() == 18);
    CHECK(r.field(d, 15) == swsb_token(SbidMode::Set, 15));
    CHECK(is_sync_nop(r.out[16]) && r.field(d, 16) == swsb_token(SbidMode::Dst, 0));
    CHECK(r.field(d, 17) == swsb_token(SbidMode::Set, 0));
  }
  // Math is unordered before Xe2: it takes a token.
  {
    Run r(arena);
    Instruction m = fadd(10, 1, 2);
    m.op = Mnemonic::Math;
    m.math_function = 1;   // INV
    m.src[1] = null_operand(Type::F);
    r.go(d, {m, fadd(11, 10, 10)});
    CHECK(r.field(d, 0) == swsb_token(SbidMode::Set, 0) && r.field(d, 1) == swsb_token(SbidMode::Dst, 0));
  }
}

void test_xe2(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Xe2);
  // Rule 6: a SEND cannot wait on a token in its own field; the wait goes on a SYNC.nop.
  Run r(arena);
  r.go(d, {send(d, 20, 4, 1), send(d, 30, 20, 1)});
  CHECK(r.out.count() == 3 && is_sync_nop(r.out[1]));
  CHECK(r.field(d, 1) == swsb_token(SbidMode::Dst, 0) && r.field(d, 2) == swsb_token(SbidMode::Set, 1));
  // A SEND may carry SET together with a RegDist in the float, integer or all pipe.
  Run c(arena);
  c.go(d, {iadd(4, 1, 2), send(d, 30, 4, 1)});
  CHECK(c.out.count() == 2 && c.field(d, 1) == (Swsb{1, Pipe::Int, 0, SbidMode::Set, false}));
  // Math is ordered from Xe2, in its own pipe.
  Instruction m = fadd(10, 1, 2);
  m.op = Mnemonic::Math;
  m.math_function = 1;
  m.src[1] = null_operand(Type::F);
  Run p(arena);
  p.go(d, {m, fadd(11, 10, 10)});
  CHECK(p.out[0].swsb == 0 && p.field(d, 1) == swsb_regdist(1, Pipe::Math));
}

void test_untracked_and_eot(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen12_5);
  // Rule 7: the instruction after an access to sr0 waits on all pipes; the one after that does not.
  Instruction rd;
  rd.op = Mnemonic::Mov;
  rd.exec_size = 1;
  rd.dst = grf_dst(10, 0, Type::UD);
  rd.src[0] = arf_reg(arf::kState, 0, Type::UD);
  Run r(arena);
  r.go(d, {rd, fadd(20, 1, 2), fadd(21, 1, 2)});
  CHECK(r.field(d, 1) == swsb_regdist(1, Pipe::All) && r.out[2].swsb == 0);
  // Rule 8, optional: SYNC.allwr before the end-of-thread message while a token is live.
  ScoreboardOptions o;
  o.sync_before_eot = true;
  Run e(arena);
  e.go(d, {send(d, 20, 4, 1), send(d, 0, 112, 0, true)}, {}, o);
  CHECK(e.out.count() == 3 && e.out[1].op == Mnemonic::Sync && e.out[1].sync_function == enums::kSyncAllwr);
  Run plain(arena);
  plain.go(d, {send(d, 20, 4, 1), send(d, 0, 112, 0, true)});
  CHECK(plain.out.count() == 2);
}

void test_blocks(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen12_5);
  // B0: r11 written three float instructions before the loop. B1 (loop body, back edge to itself): reads r11, then writes it. Across
  // the back edge the writer is one instruction away, so the read needs F@1, not F@3.
  ScoreboardBlock blocks[3];
  blocks[0] = ScoreboardBlock{0, 3, {1, 0}, 1};
  blocks[1] = ScoreboardBlock{3, 2, {1, 2}, 2};
  blocks[2] = ScoreboardBlock{5, 1, {0, 0}, 0};
  Run r(arena);
  r.go(d, {fadd(11, 1, 2), fadd(14, 1, 2), fadd(15, 1, 2), fadd(12, 11, 11), fadd(11, 13, 13), fadd(16, 1, 2)},
       ArrayView<const ScoreboardBlock>(blocks, 3));
  CHECK(r.status == ScoreboardStatus::Ok && r.field(d, 3) == swsb_regdist(1, Pipe::Float));
  // Without the back edge the same read needs F@3.
  blocks[1].successors[0] = 2;
  blocks[1].successor_count = 1;
  Run s(arena);
  s.go(d, {fadd(11, 1, 2), fadd(14, 1, 2), fadd(15, 1, 2), fadd(12, 11, 11), fadd(11, 13, 13), fadd(16, 1, 2)},
       ArrayView<const ScoreboardBlock>(blocks, 3));
  CHECK(s.field(d, 3) == swsb_regdist(3, Pipe::Float));
  // A token set in one branch is still outstanding at the join.
  ScoreboardBlock diamond[4];
  diamond[0] = ScoreboardBlock{0, 1, {1, 2}, 2};
  diamond[1] = ScoreboardBlock{1, 1, {3, 0}, 1};
  diamond[2] = ScoreboardBlock{2, 1, {3, 0}, 1};
  diamond[3] = ScoreboardBlock{3, 1, {0, 0}, 0};
  Run j(arena);
  j.go(d, {fadd(1, 1, 2), send(d, 20, 4, 1), fadd(5, 1, 2), fadd(30, 20, 20)}, ArrayView<const ScoreboardBlock>(diamond, 4));
  CHECK(j.field(d, 3) == swsb_token(SbidMode::Dst, 0));
}

void test_refusals(drivertest::DmaArena& arena) {
  List<Instruction> out(arena);
  List<uint32_t> index(arena);
  const Instruction code[2] = {fadd(10, 1, 2), fadd(11, 10, 10)};
  const ArrayView<const Instruction> view(code, 2);
  CHECK(assign_scoreboard(default_device_traits(Generation::Gen11), view, {}, arena, out, index) == ScoreboardStatus::NoScoreboard);
  const DeviceTraits d = default_device_traits(Generation::Gen12_5);
  ScoreboardBlock gap[2] = {ScoreboardBlock{0, 1, {1, 0}, 1}, ScoreboardBlock{2, 0, {0, 0}, 0}};
  CHECK(assign_scoreboard(d, view, ArrayView<const ScoreboardBlock>(gap, 2), arena, out, index) == ScoreboardStatus::BadBlocks);
  ScoreboardBlock shortfall[1] = {ScoreboardBlock{0, 1, {0, 0}, 0}};
  CHECK(assign_scoreboard(d, view, ArrayView<const ScoreboardBlock>(shortfall, 1), arena, out, index) == ScoreboardStatus::BadBlocks);
  ScoreboardBlock over[1] = {ScoreboardBlock{0, 3, {0, 0}, 0}};
  CHECK(assign_scoreboard(d, view, ArrayView<const ScoreboardBlock>(over, 1), arena, out, index) == ScoreboardStatus::BadBlocks);
  ScoreboardBlock bad_edge[1] = {ScoreboardBlock{0, 2, {5, 0}, 1}};
  CHECK(assign_scoreboard(d, view, ArrayView<const ScoreboardBlock>(bad_edge, 1), arena, out, index) == ScoreboardStatus::BadBlocks);
  ScoreboardBlock many[1] = {ScoreboardBlock{0, 2, {0, 0}, 3}};
  CHECK(assign_scoreboard(d, view, ArrayView<const ScoreboardBlock>(many, 1), arena, out, index) == ScoreboardStatus::BadBlocks);
  // An empty program is fine.
  CHECK(assign_scoreboard(d, ArrayView<const Instruction>(), {}, arena, out, index) == ScoreboardStatus::Ok && out.count() == 0);
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  test_regdist(arena);
  test_tokens(arena);
  test_xe2(arena);
  test_untracked_and_eot(arena);
  test_blocks(arena);
  test_refusals(arena);
  if (g_failed) {
    printf("IntelEuScoreboardPassTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuScoreboardPassTest: all passed\n");
  return 0;
}

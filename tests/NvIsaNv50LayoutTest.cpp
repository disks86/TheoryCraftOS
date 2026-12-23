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

// Host test of the NV50 program layout (NvIsaNv50Layout): short/long pairing, block alignment, the exit bit, EXIT folding and its
// refusals (docs/Hardware/Nvidia/ShaderIsa.md 6.1), the exit and join bits, out-of-memory at every allocation, and a random program
// checked against the invariants (every long instruction 8-byte aligned, blocks 8-byte aligned, shorts only in pairs).
#include <stdio.h>
#include <stdlib.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Layout.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Run {
  drivertest::DmaArena arena{1ull << 20};
  List<Nv50Placed> out{arena};
  List<uint32_t> offsets{arena};
  Nv50LayoutError error = Nv50LayoutError::None;
};

Nv50LayoutInstr S() { Nv50LayoutInstr i; i.short_form = true; return i; }
Nv50LayoutInstr L() { return Nv50LayoutInstr(); }
Nv50LayoutInstr Exit() { Nv50LayoutInstr i; i.exit = true; return i; }

void layout(Run& r, ArrayView<const Nv50LayoutInstr> program, ArrayView<const SchedBlock> blocks) {
  r.error = nv50_layout(program, blocks, r.out, r.offsets);
}
void layout1(Run& r, ArrayView<const Nv50LayoutInstr> program) {
  SchedBlock b;
  b.count = static_cast<uint32_t>(program.size());
  layout(r, program, ArrayView<const SchedBlock>(&b, 1));
}

void test_pairing() {
  // S S L S L S S S EXIT: pairs (0,1), 2 long, 3 lengthened (its neighbour is long), 4 long, (5,6), 7 lengthened, EXIT folds into 7.
  const Nv50LayoutInstr p[] = {S(), S(), L(), S(), L(), S(), S(), S(), Exit()};
  Run r;
  layout1(r, ArrayView<const Nv50LayoutInstr>(p, 9));
  CHECK(r.error == Nv50LayoutError::None && r.out.count() == 8);
  struct Want { uint32_t instruction, offset; bool long_form, exit; };
  static constexpr Want kWant[] = {{0, 0, false, false}, {1, 4, false, false}, {2, 8, true, false}, {3, 16, true, false},
                                   {4, 24, true, false}, {5, 32, false, false}, {6, 36, false, false}, {7, 40, true, true}};
  for (uint32_t k = 0; k < 8 && k < r.out.count(); ++k) {
    CHECK(r.out[k].instruction == kWant[k].instruction && r.out[k].offset == kWant[k].offset && r.out[k].long_form == kWant[k].long_form &&
          r.out[k].exit_bit == kWant[k].exit);
  }
  CHECK(nv50_code_size(r.out.view()) == 48);
  CHECK(r.offsets.count() == 1 && r.offsets[0] == 0);
}

void test_blocks() {
  // Block 0: S (alone in its block: lengthened); block 1: S S S (one pair, then a lengthened one); block 2: S S then EXIT folded.
  const Nv50LayoutInstr p[] = {S(), S(), S(), S(), S(), S(), Exit()};
  const SchedBlock b[] = {{0, 1, {1, kNoBlock}}, {1, 3, {2, kNoBlock}}, {4, 3, {kNoBlock, kNoBlock}}};
  Run r;
  layout(r, ArrayView<const Nv50LayoutInstr>(p, 7), ArrayView<const SchedBlock>(b, 3));
  CHECK(r.error == Nv50LayoutError::None);
  CHECK(r.offsets.count() == 3 && r.offsets[0] == 0 && r.offsets[1] == 8 && r.offsets[2] == 24);
  CHECK(r.out.count() == 6);
  CHECK(r.out[0].long_form && r.out[0].offset == 0);
  CHECK(!r.out[1].long_form && r.out[1].offset == 8 && !r.out[2].long_form && r.out[2].offset == 12);
  CHECK(r.out[3].long_form && r.out[3].offset == 16);
  // Block 2: instruction 4 pairs with nothing (5 takes the exit bit and is long): 4 long at 24, 5 long + exit at 32.
  CHECK(r.out[4].instruction == 4 && r.out[4].long_form && r.out[4].offset == 24);
  CHECK(r.out[5].instruction == 5 && r.out[5].long_form && r.out[5].exit_bit && r.out[5].offset == 32);
  CHECK(nv50_code_size(r.out.view()) == 40);

  // An empty block takes the offset of what follows.
  const SchedBlock e[] = {{0, 2, {1, kNoBlock}}, {2, 0, {2, kNoBlock}}, {2, 1, {kNoBlock, kNoBlock}}};
  const Nv50LayoutInstr q[] = {S(), S(), Exit()};
  Run r2;
  layout(r2, ArrayView<const Nv50LayoutInstr>(q, 3), ArrayView<const SchedBlock>(e, 3));
  CHECK(r2.error == Nv50LayoutError::None && r2.offsets[1] == 8 && r2.offsets[2] == 8);
  CHECK(r2.out.count() == 3 && r2.out[2].instruction == 2 && r2.out[2].exit_bit && r2.out[2].long_form);   // EXIT starts a block: kept
}

void test_exit_folding_refusals() {
  // Predecessor flow control, with an immediate, predicated, or itself an EXIT; the EXIT predicated; the EXIT first in its block.
  for (int which = 0; which < 4; ++which) {
    Nv50LayoutInstr prev = S();
    prev.flow = which == 0;
    prev.immediate = which == 1;
    prev.predicated = which == 2;
    if (which == 3) {
      prev = Exit();
      prev.predicated = true;
    }
    const Nv50LayoutInstr p[] = {prev, Exit()};
    Run r;
    layout1(r, ArrayView<const Nv50LayoutInstr>(p, 2));
    CHECK(r.error == Nv50LayoutError::None && r.out.count() == 2);
    CHECK(r.out[0].long_form && r.out[0].exit_bit == (which == 3));
    CHECK(r.out[1].instruction == 1 && r.out[1].exit_bit && r.out[1].long_form && r.out[1].offset == 8);
  }
  Nv50LayoutInstr pe = Exit();
  pe.predicated = true;
  const Nv50LayoutInstr p[] = {L(), pe};
  Run r;
  layout1(r, ArrayView<const Nv50LayoutInstr>(p, 2));
  // A predicated EXIT keeps its own instruction; it is the last and has the exit bit, so nothing is appended.
  CHECK(r.out.count() == 2 && !r.out[0].exit_bit && r.out[1].exit_bit);
  // Two EXITs in a row: the first folds, the second cannot fold into an instruction that already exits.
  const Nv50LayoutInstr q[] = {L(), Exit(), Exit()};
  Run r2;
  layout1(r2, ArrayView<const Nv50LayoutInstr>(q, 3));
  CHECK(r2.out.count() == 2 && r2.out[0].exit_bit && r2.out[1].instruction == 2 && r2.out[1].exit_bit);
}

void test_last_instruction() {
  // No EXIT: the last instruction takes the exit bit (and becomes long, breaking its pair).
  const Nv50LayoutInstr p[] = {S(), S()};
  Run r;
  layout1(r, ArrayView<const Nv50LayoutInstr>(p, 2));
  CHECK(r.out.count() == 2 && r.out[0].long_form && r.out[1].long_form && r.out[1].exit_bit && r.out[1].offset == 8);
  // A last instruction that cannot carry it (a branch, an immediate): an EXIT is appended.
  Nv50LayoutInstr bra = L();
  bra.flow = true;
  Nv50LayoutInstr imm = L();
  imm.immediate = true;
  for (const Nv50LayoutInstr& last : {bra, imm}) {
    const Nv50LayoutInstr q[] = {S(), S(), last};
    Run r2;
    layout1(r2, ArrayView<const Nv50LayoutInstr>(q, 3));
    CHECK(r2.out.count() == 4 && !r2.out[0].long_form && !r2.out[2].exit_bit);
    CHECK(r2.out[3].instruction == Nv50Placed::kAddedExit && r2.out[3].exit_bit && r2.out[3].long_form && r2.out[3].offset == 16);
  }
  // A join-flag instruction is long.
  Nv50LayoutInstr join = S();
  join.join = true;
  const Nv50LayoutInstr j[] = {S(), join, Exit()};
  Run r3;
  layout1(r3, ArrayView<const Nv50LayoutInstr>(j, 3));
  CHECK(r3.out.count() == 2 && r3.out[0].long_form && r3.out[1].long_form && r3.out[1].exit_bit);
}

void test_errors() {
  Run r;
  const Nv50LayoutInstr p[] = {S(), Exit()};
  layout(r, ArrayView<const Nv50LayoutInstr>(), ArrayView<const SchedBlock>());
  CHECK(r.error == Nv50LayoutError::BadProgram);
  const SchedBlock gap[] = {{0, 1, {kNoBlock, kNoBlock}}, {2, 0, {kNoBlock, kNoBlock}}};
  layout(r, ArrayView<const Nv50LayoutInstr>(p, 2), ArrayView<const SchedBlock>(gap, 2));
  CHECK(r.error == Nv50LayoutError::BadProgram && r.out.count() == 0 && r.offsets.count() == 0);
  const SchedBlock longer[] = {{0, 3, {kNoBlock, kNoBlock}}};
  layout(r, ArrayView<const Nv50LayoutInstr>(p, 2), ArrayView<const SchedBlock>(longer, 1));
  CHECK(r.error == Nv50LayoutError::BadProgram);
  const SchedBlock shorter[] = {{0, 1, {kNoBlock, kNoBlock}}};
  layout(r, ArrayView<const Nv50LayoutInstr>(p, 2), ArrayView<const SchedBlock>(shorter, 1));
  CHECK(r.error == Nv50LayoutError::BadProgram);
  const SchedBlock wrap[] = {{0, 1, {kNoBlock, kNoBlock}}, {1, 0xffffffffu, {kNoBlock, kNoBlock}}};
  layout(r, ArrayView<const Nv50LayoutInstr>(p, 2), ArrayView<const SchedBlock>(wrap, 2));
  CHECK(r.error == Nv50LayoutError::BadProgram);

  // Out of memory at every allocation: an error, both lists empty, nothing left allocated.
  const Nv50LayoutInstr q[] = {S(), S(), L(), S(), Exit()};
  const SchedBlock b[] = {{0, 2, {1, kNoBlock}}, {2, 3, {kNoBlock, kNoBlock}}};
  bool reached_success = false;
  for (uint32_t n = 0; n < 16 && !reached_success; ++n) {
    drivertest::DmaArena arena(1ull << 20);
    const uint64_t before = arena.live_heap_allocations();
    {
      List<Nv50Placed> out(arena);
      List<uint32_t> offsets(arena);
      arena.fail_after(n);
      const Nv50LayoutError e = nv50_layout(ArrayView<const Nv50LayoutInstr>(q, 5), ArrayView<const SchedBlock>(b, 2), out, offsets);
      arena.clear_failures();
      if (e == Nv50LayoutError::None) {
        reached_success = true;
      } else {
        CHECK(e == Nv50LayoutError::OutOfMemory && out.count() == 0 && offsets.count() == 0);
      }
    }
    CHECK(arena.live_heap_allocations() == before);
  }
  CHECK(reached_success);
}

void test_flag_bits() {
  InstructionBits i(64);
  CHECK(i.set(0, 1, 1));
  CHECK(nv50_set_exit(i) && i.get(32, 1) == 1);
  CHECK(nv50_set_join(i) && i.get(33, 1) == 1);
  InstructionBits imm(64);
  CHECK(imm.set(32, 2, 3));
  CHECK(!nv50_set_exit(imm));
  InstructionBits short_form(32);
  CHECK(!nv50_set_exit(short_form) && !nv50_set_join(short_form));
  CHECK(nv50_is_long(0x10000001u) && !nv50_is_long(0x10000000u));
}

// Random programs: the invariants of 6.1.
void test_random() {
  srand(12345);
  for (int round = 0; round < 300; ++round) {
    Nv50LayoutInstr p[40];
    SchedBlock b[8];
    const uint32_t n = 1 + static_cast<uint32_t>(rand() % 40);
    for (uint32_t k = 0; k < n; ++k) {
      const int kind = rand() % 10;
      p[k] = kind < 5 ? S() : (kind < 8 ? L() : Exit());
      p[k].predicated = rand() % 6 == 0;
      p[k].flow = !p[k].exit && rand() % 8 == 0;
      p[k].immediate = !p[k].exit && !p[k].short_form && rand() % 5 == 0;
      p[k].join = rand() % 12 == 0;
    }
    uint32_t blocks = 0, first = 0;
    while (first < n && blocks < 7) {
      const uint32_t count = blocks == 6 ? n - first : static_cast<uint32_t>(rand() % (n - first + 1));
      b[blocks++] = {first, count, {kNoBlock, kNoBlock}};
      first += count;
    }
    if (first < n) b[blocks++] = {first, n - first, {kNoBlock, kNoBlock}};
    Run r;
    layout(r, ArrayView<const Nv50LayoutInstr>(p, n), ArrayView<const SchedBlock>(b, blocks));
    CHECK(r.error == Nv50LayoutError::None);
    if (r.error != Nv50LayoutError::None) continue;
    CHECK(r.offsets.count() == blocks);
    for (uint32_t k = 0; k < r.offsets.count(); ++k) CHECK(r.offsets[k] % 8 == 0);
    uint32_t expect = 0, shorts_pending = 0;
    bool last_exit = false;
    for (uint32_t k = 0; k < r.out.count(); ++k) {
      const Nv50Placed& e = r.out[k];
      CHECK(e.offset == expect);
      if (e.long_form) {
        CHECK(e.offset % 8 == 0 && shorts_pending == 0);
        expect += 8;
      } else {
        CHECK(e.instruction != Nv50Placed::kAddedExit && p[e.instruction].short_form && !p[e.instruction].join && !e.exit_bit);
        shorts_pending ^= 1;
        expect += 4;
      }
      if (e.exit_bit && e.instruction != Nv50Placed::kAddedExit && !p[e.instruction].exit) CHECK(!p[e.instruction].immediate && !p[e.instruction].flow);
      last_exit = e.exit_bit;
    }
    CHECK(shorts_pending == 0 && last_exit);
    // Every unpredicated EXIT is either placed or folded; every predicated one is placed.
    for (uint32_t k = 0; k < n; ++k) {
      if (!p[k].exit || !p[k].predicated) continue;
      bool found = false;
      for (uint32_t m = 0; m < r.out.count(); ++m) found |= r.out[m].instruction == k;
      CHECK(found);
    }
  }
}

}  // namespace

int main() {
  test_pairing();
  test_blocks();
  test_exit_folding_refusals();
  test_last_instruction();
  test_errors();
  test_flag_bits();
  test_random();
  if (g_failed) {
    printf("NvIsaNv50LayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaNv50LayoutTest: all passed\n");
  return 0;
}

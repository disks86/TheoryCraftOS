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

// Host test of Nv50ProgramBuilder and nv50_relocate (NvIsaNv50Program.hpp): forward and backward branches resolved to block starts, PRERET
// native on GT21x and emulated with BRA / CALL before it (run end to end on the NV50 thread model, FakeNvIsaNv50Machine.hpp, so a RET after
// the PRERET lands where the native instruction would send it), every emitted word checked with the envydis-table decoder, open-ended
// pieces without an exit bit, relocation (with its truncation and range cases), the misuse errors, and out of memory at every allocation.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvIsaNv50Machine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Program.hpp"

using namespace hardware::nv_isa;
using fakenvisa::Nv50Machine;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{64ull << 20};

Generation gen_for(uint32_t chipset) {
  Generation g;
  if (!generation_for_chipset(chipset, &g)) printf("no generation for chipset %#x\n", chipset);
  return g;
}

constexpr uint32_t kChipsets[] = {0x50, 0x84, 0xa0, 0xa3};

constexpr Nv50ProgramType V = Nv50ProgramType::Vertex;

Nv50Instr mov_imm(uint8_t r, uint32_t v) {
  Nv50Instr i;
  i.op = Nv50Op::Mov;
  i.dst = Nv50Operand::gpr(r);
  i.src[0] = Nv50Operand::immediate(v);
  return i;
}
Nv50Instr add(uint8_t d, uint8_t a, uint8_t b) {
  Nv50Instr i;
  i.op = Nv50Op::Add;
  i.dst = Nv50Operand::gpr(d);
  i.src[0] = Nv50Operand::gpr(a);
  i.src[1] = Nv50Operand::gpr(b);
  return i;
}
Nv50Instr flow(Nv50Op op) {
  Nv50Instr i;
  i.op = op;
  return i;
}

std::vector<Nv50Listed> to_vector(const List<Nv50Listed>& l) {
  std::vector<Nv50Listed> v;
  for (const Nv50Listed& x : l) v.push_back(x);
  return v;
}

bool valid(const Generation& g, const List<uint32_t>& words) {
  uint32_t offset = 0;
  bool unused = false;
  const Nv50DecodeStatus s = nv50_validate(words.view(), g, V, &offset, &unused);
  if (s != Nv50DecodeStatus::Ok || unused) printf("  chipset %#x: word at %#x does not validate (status %u, unused %d)\n", g.chipset, offset,
                                                  static_cast<unsigned>(s), unused ? 1 : 0);
  return s == Nv50DecodeStatus::Ok && !unused;
}

// A loop: r0 = 0; r1 = 1; r2 = 5 (the trip count as a down counter in r3 via SET); top: r0 += r1; r2 -= 1 (r2 + r4 with r4 = -1);
// SET $c0 = r2 != 0; @ne BRA top. Then a forward BRA over a MOV that must not run.
void test_branches() {
  for (const uint32_t chipset : kChipsets) {
    const Generation g = gen_for(chipset);
    Nv50ProgramBuilder b(g_arena, g, V);
    uint32_t top = 0, skip = 0;
    CHECK(b.new_label(&top) && b.new_label(&skip));
    CHECK(b.add(mov_imm(0, 0)) == Nv50Status::Ok);
    CHECK(b.add(mov_imm(1, 1)) == Nv50Status::Ok);
    CHECK(b.add(mov_imm(2, 5)) == Nv50Status::Ok);
    CHECK(b.add(mov_imm(4, 0xffffffffu)) == Nv50Status::Ok);
    CHECK(b.bind(top) == Nv50Status::Ok);
    CHECK(b.add(add(0, 0, 1)) == Nv50Status::Ok);
    CHECK(b.add(add(2, 2, 4)) == Nv50Status::Ok);
    Nv50Instr set;
    set.op = Nv50Op::Set;
    set.cond = Nv50Condition::Ne;
    set.dst = Nv50Operand::none();
    set.flags_write = true;
    set.src[0] = Nv50Operand::gpr(2);
    set.src[1] = Nv50Operand::gpr(5);   // r5 stays 0
    CHECK(b.add(set) == Nv50Status::Ok);
    Nv50Instr back = flow(Nv50Op::Bra);
    back.guard = Nv50Guard::when(Nv50Condition::Ne, 0);
    CHECK(b.branch(back, top) == Nv50Status::Ok);
    CHECK(b.branch(flow(Nv50Op::Bra), skip) == Nv50Status::Ok);
    CHECK(b.add(mov_imm(6, 99)) == Nv50Status::Ok);
    CHECK(b.bind(skip) == Nv50Status::Ok);
    CHECK(b.add(mov_imm(7, 7)) == Nv50Status::Ok);
    List<uint32_t> words(g_arena);
    List<Nv50Listed> listing(g_arena);
    Nv50ProgramStats stats;
    bool oom = true;
    CHECK(b.finish(true, words, &listing, &stats, &oom) == Nv50Status::Ok && !oom);
    CHECK(stats.targets == 2 && stats.code_bytes == words.count() * 4 && stats.instructions == listing.count());
    CHECK(valid(g, words));
    const std::vector<Nv50Listed> code = to_vector(listing);
    // The backward BRA names the ADD at `top`, the forward one the MOV after the skipped one.
    uint32_t top_offset = 0xffffffffu, skip_offset = 0xffffffffu;
    for (const Nv50Listed& l : code) {
      if (l.instr.op == Nv50Op::Add && l.instr.src[1].reg == 1 && top_offset == 0xffffffffu) top_offset = l.offset;
      if (l.instr.op == Nv50Op::Mov && l.instr.dst.reg == 7) skip_offset = l.offset;
    }
    uint32_t seen = 0;
    for (const Nv50Listed& l : code) {
      if (l.instr.op != Nv50Op::Bra) continue;
      CHECK(l.instr.target == (l.instr.guard.is_always() ? skip_offset : top_offset));
      CHECK(l.long_form);
      ++seen;
    }
    CHECK(seen == 2);
    CHECK(code.back().exit_bit);
    Nv50Machine m(code);
    CHECK(m.run());
    CHECK(m.error == nullptr && m.regs[0] == 5 && m.regs[2] == 0 && m.regs[6] == 0 && m.regs[7] == 7);
  }
}

// PRERET L; r1 = 5; RET (to L); r1 = 99 (skipped); L: r2 = 7; then the fall-through into L is checked too: a second program that enters L
// without a RET runs the instruction after the emulation pair once.
void test_preret() {
  for (const uint32_t chipset : kChipsets) {
    const Generation g = gen_for(chipset);
    const bool native = g.sm == 12;
    for (uint32_t variant = 0; variant < 2; ++variant) {
      Nv50ProgramBuilder b(g_arena, g, V);
      uint32_t l = 0;
      CHECK(b.new_label(&l));
      CHECK(b.add(mov_imm(3, 1)) == Nv50Status::Ok);
      CHECK(b.preret(l) == Nv50Status::Ok);
      CHECK(b.preret(l) == Nv50Status::BadOperand);   // one PRERET per target
      CHECK(b.add(mov_imm(1, 5)) == Nv50Status::Ok);
      if (variant == 0) {
        CHECK(b.add(flow(Nv50Op::Ret)) == Nv50Status::Ok);
        CHECK(b.add(mov_imm(1, 99)) == Nv50Status::Ok);
      } else {
        CHECK(b.add(add(3, 3, 3)) == Nv50Status::Ok);   // falls into L
      }
      CHECK(b.bind(l) == Nv50Status::Ok);
      CHECK(b.add(mov_imm(2, 7)) == Nv50Status::Ok);
      CHECK(b.add(add(2, 2, 3)) == Nv50Status::Ok);
      List<uint32_t> words(g_arena);
      List<Nv50Listed> listing(g_arena);
      Nv50ProgramStats stats;
      bool oom = false;
      CHECK(b.finish(true, words, &listing, &stats, &oom) == Nv50Status::Ok);
      CHECK(valid(g, words));
      const std::vector<Nv50Listed> code = to_vector(listing);
      uint32_t prerets = 0, calls = 0, bras = 0;
      for (const Nv50Listed& x : code) {
        prerets += x.instr.op == Nv50Op::PreRet;
        calls += x.instr.op == Nv50Op::Call;
        bras += x.instr.op == Nv50Op::Bra;
      }
      CHECK(native ? (prerets == 1 && calls == 0 && bras == 0) : (prerets == 0 && calls == 1 && bras == 2));
      CHECK(stats.targets == (native ? 1u : 3u));
      Nv50Machine m(code);
      CHECK(m.run());
      CHECK(m.error == nullptr && m.regs[1] == 5 && m.regs[2] == 7u + m.regs[3]);
      // The RET variant leaves r3 = 1; the fall-through doubles it once.
      CHECK(m.regs[3] == (variant == 0 ? 1u : 2u));
      if (!native) {
        // The emulation pair: at L a BRA to L + 16 then a CALL to the PRERET site + 8; at the site a BRA to L + 8.
        for (size_t k = 0; k < code.size(); ++k) {
          if (code[k].instr.op != Nv50Op::Call) continue;
          CHECK(k > 0 && code[k - 1].instr.op == Nv50Op::Bra && code[k - 1].instr.target == code[k - 1].offset + 16);
          CHECK(code[k].offset == code[k - 1].offset + 8);
          const uint32_t site = code[k].instr.target - 8;
          bool found = false;
          for (const Nv50Listed& x : code) found |= x.offset == site && x.instr.op == Nv50Op::Bra && x.instr.target == code[k].offset;
          CHECK(found);
        }
      }
    }
  }
}

void test_open_ended_and_relocation() {
  const Generation g = gen_for(0x84);
  Nv50ProgramBuilder b(g_arena, g, V);
  uint32_t l = 0;
  CHECK(b.new_label(&l));
  CHECK(b.add(mov_imm(1, 2)) == Nv50Status::Ok);
  CHECK(b.branch(flow(Nv50Op::Bra), l) == Nv50Status::Ok);
  CHECK(b.add(mov_imm(1, 3)) == Nv50Status::Ok);
  CHECK(b.bind(l) == Nv50Status::Ok);   // bound after the last instruction: a NOP is placed for it
  List<uint32_t> words(g_arena);
  List<Nv50Listed> listing(g_arena);
  Nv50ProgramStats stats;
  bool oom = false;
  CHECK(b.finish(false, words, &listing, &stats, &oom) == Nv50Status::Ok);
  CHECK(valid(g, words));
  bool any_exit = false;
  for (const Nv50Listed& x : listing) any_exit |= x.exit_bit || x.appended_exit;
  CHECK(!any_exit);
  CHECK(listing[listing.count() - 1].instr.op == Nv50Op::Nop);
  const uint32_t bra_target = listing[1].instr.target;
  CHECK(listing[1].instr.op == Nv50Op::Bra && bra_target == listing[listing.count() - 1].offset);
  CHECK(b.finish(false, words, &listing, &stats, &oom) == Nv50Status::BadOperand && words.count() == 0);   // a second finish

  // Relocation: the BRA's target moves by the base, nothing else changes.
  Nv50ProgramBuilder c(g_arena, g, V);
  uint32_t m = 0;
  CHECK(c.new_label(&m));
  CHECK(c.add(mov_imm(1, 2)) == Nv50Status::Ok);
  CHECK(c.branch(flow(Nv50Op::Bra), m) == Nv50Status::Ok);
  Nv50Instr call = flow(Nv50Op::Call);
  CHECK(c.branch(call, m) == Nv50Status::Ok);
  CHECK(c.add(add(1, 1, 1)) == Nv50Status::Ok);
  CHECK(c.bind(m) == Nv50Status::Ok);
  CHECK(c.add(add(2, 1, 1)) == Nv50Status::Ok);
  CHECK(c.finish(true, words, &listing, &stats, &oom) == Nv50Status::Ok);
  std::vector<uint32_t> before;
  for (const uint32_t w : words) before.push_back(w);
  std::vector<uint32_t> after = before;
  CHECK(nv50_relocate(ArrayView<uint32_t>(after.data(), after.size()), 0x1000));
  uint32_t changed = 0;
  for (size_t k = 0; k < before.size(); ++k) changed += before[k] != after[k];
  CHECK(changed == 2 || changed == 3 || changed == 4);   // word 0 of each flow instruction, word 1 only if the high bits move
  List<uint32_t> relocated(g_arena);
  for (const uint32_t w : after) CHECK(relocated.push_back(w));
  CHECK(valid(g, relocated));
  // Decoded targets: each moved by exactly 0x1000.
  for (const Nv50Listed& x : listing) {
    if (x.instr.op != Nv50Op::Bra && x.instr.op != Nv50Op::Call) continue;
    const uint32_t w0 = after[x.offset / 4], w1 = after[x.offset / 4 + 1];
    const uint32_t units = ((w0 >> 11) & 0xffffu) | (((w1 >> 14) & 0x3fu) << 16);
    CHECK(units * 4 == x.instr.target + 0x1000);
  }
  // Moving back restores the words; a misaligned base, a cut-off instruction and a target past 22 bits leave them alone.
  CHECK(nv50_relocate(ArrayView<uint32_t>(after.data(), after.size()), 0u - 0x1000u) == false);   // wraps past 22 bits of units
  std::vector<uint32_t> copy = after;
  CHECK(!nv50_relocate(ArrayView<uint32_t>(copy.data(), copy.size()), 2));
  CHECK(copy == after);
  CHECK(!nv50_relocate(ArrayView<uint32_t>(copy.data(), copy.size()), (1u << 24)));
  CHECK(copy == after);
  // Truncation: cut the code after word 0 of the first long instruction (after the MOV, if it is short, the BRA).
  for (size_t cut = 1; cut < copy.size(); ++cut) {
    std::vector<uint32_t> piece(copy.begin(), copy.begin() + static_cast<long>(cut));
    const std::vector<uint32_t> saved = piece;
    const bool ok = nv50_relocate(ArrayView<uint32_t>(piece.data(), piece.size()), 0x40);
    if (!ok) CHECK(piece == saved);
  }
  // Bit flips: relocation never writes outside a flow instruction's target field, and never crashes.
  for (size_t k = 0; k < before.size(); ++k) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped = before;
      flipped[k] ^= 1u << bit;
      std::vector<uint32_t> out = flipped;
      if (nv50_relocate(ArrayView<uint32_t>(out.data(), out.size()), 0x80)) {
        for (size_t j = 0; j < out.size(); ++j) {
          // Only the target bits: 26:11 of word 0, 19:14 of word 1.
          CHECK(((out[j] ^ flipped[j]) & ~(0x07fff800u | 0x000fc000u)) == 0);
        }
      } else {
        CHECK(out == flipped);
      }
    }
  }
}

void test_misuse() {
  const Generation g = gen_for(0x50);
  Nv50ProgramBuilder b(g_arena, g, V);
  uint32_t l = 0, unbound = 0;
  CHECK(b.new_label(&l) && b.new_label(&unbound));
  CHECK(b.add(flow(Nv50Op::Bra)) == Nv50Status::BadOperand);              // targets go through branch()
  CHECK(b.branch(mov_imm(1, 1), l) == Nv50Status::BadOperand);            // not a flow instruction
  CHECK(b.branch(flow(Nv50Op::Bra), 77) == Nv50Status::BadOperand);       // no such label
  Nv50Instr preset = flow(Nv50Op::Bra);
  preset.target = 8;
  CHECK(b.branch(preset, l) == Nv50Status::BadOperand);                   // a target already set
  CHECK(b.branch(flow(Nv50Op::PreRet), l) == Nv50Status::WrongGeneration);   // PRERET itself is GT21x only
  CHECK(b.preret(99) == Nv50Status::BadOperand);
  CHECK(b.bind(l) == Nv50Status::Ok);
  CHECK(b.bind(l) == Nv50Status::BadOperand);
  CHECK(b.bind(42) == Nv50Status::BadOperand);
  CHECK(b.add(mov_imm(1, 1)) == Nv50Status::Ok);
  CHECK(b.branch(flow(Nv50Op::Bra), unbound) == Nv50Status::Ok);
  List<uint32_t> words(g_arena);
  Nv50ProgramStats stats;
  bool oom = true;
  CHECK(b.finish(true, words, nullptr, &stats, &oom) == Nv50Status::BadOperand && !oom && words.count() == 0);
  CHECK(b.add(mov_imm(1, 1)) == Nv50Status::BadOperand);   // after finish
  // A PRERET to a label never bound.
  Nv50ProgramBuilder c(g_arena, g, V);
  uint32_t m = 0;
  CHECK(c.new_label(&m));
  CHECK(c.preret(m) == Nv50Status::Ok);
  CHECK(c.finish(true, words, nullptr, &stats, &oom) == Nv50Status::BadOperand);
  // An empty program is one EXIT.
  Nv50ProgramBuilder e(g_arena, g, V);
  List<Nv50Listed> listing(g_arena);
  CHECK(e.finish(true, words, &listing, &stats, &oom) == Nv50Status::Ok && listing.count() == 1 && words.count() >= 1);
  CHECK(valid(g, words));
}

struct Failing final : allocators::IAllocator {
  uint64_t left = 0;
  void* allocate(uint64_t size) override { return left-- > 0 ? g_arena.allocate(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return left-- > 0 ? g_arena.allocate_aligned(size, alignment) : nullptr; }
  void deallocate(void* p) override { g_arena.deallocate(p); }
};

void test_out_of_memory() {
  for (const uint32_t chipset : {0x50u, 0xa3u}) {
    const Generation g = gen_for(chipset);
    bool succeeded = false;
    uint32_t budget = 0;
    for (; budget < 2000 && !succeeded; ++budget) {
      Failing failing;
      failing.left = budget;
      Nv50ProgramBuilder b(failing, g, V);
      uint32_t l = 0, k = 0;
      bool ok = b.new_label(&l) && b.new_label(&k);
      ok = ok && b.add(mov_imm(1, 1)) == Nv50Status::Ok;
      ok = ok && b.preret(l) == Nv50Status::Ok;
      ok = ok && b.branch(flow(Nv50Op::Bra), k) == Nv50Status::Ok;
      ok = ok && b.bind(l) == Nv50Status::Ok;
      ok = ok && b.add(add(1, 1, 1)) == Nv50Status::Ok;
      ok = ok && b.bind(k) == Nv50Status::Ok;
      ok = ok && b.add(add(2, 1, 1)) == Nv50Status::Ok;
      List<uint32_t> words(failing);
      List<Nv50Listed> listing(failing);
      Nv50ProgramStats stats;
      bool oom = false;
      if (ok) {
        const Nv50Status s = b.finish(true, words, &listing, &stats, &oom);
        succeeded = s == Nv50Status::Ok;
        CHECK(succeeded || (s == Nv50Status::BadOperand && oom && words.count() == 0 && listing.count() == 0));
        if (succeeded) CHECK(valid(g, words));
      } else {
        CHECK(b.out_of_memory());
        CHECK(b.finish(true, words, &listing, &stats, &oom) == Nv50Status::BadOperand && oom);
      }
    }
    CHECK(succeeded && budget > 5);
  }
}

}  // namespace

int main() {
  test_branches();
  test_preret();
  test_open_ended_and_relocation();
  test_misuse();
  test_out_of_memory();
  if (g_failed == 0) {
    printf("NvIsaNv50ProgramTest: all passed\n");
    return 0;
  }
  printf("NvIsaNv50ProgramTest: %d failed\n", g_failed);
  return 1;
}

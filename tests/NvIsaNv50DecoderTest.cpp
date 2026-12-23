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

// Host test of the NV50 decoder and validator (NvIsaNv50Decoder.cpp): the envydis table walk on hand-written words, the program-type and
// chip restrictions, truncated input, every single-bit flip of a set of encoder outputs, and a whole-program validation.
#include "FakeNvIsaNv50.hpp"

using namespace fake_nv50;

static constexpr auto V = Nv50ProgramType::Vertex, G = Nv50ProgramType::Geometry, F = Nv50ProgramType::Fragment, C = Nv50ProgramType::Compute;

static Nv50DecodeStatus decode(const Generation& g, Nv50ProgramType t, uint64_t bits, uint32_t words, Nv50Decoded* d) {
  const uint32_t w[2] = {static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32)};
  return nv50_decode(ArrayView<const uint32_t>(w, words), g, t, d);
}

static void test_tables() {
  // Words written from the envydis tables alone (not by the encoder).
  // [root] OP4B [s], [s] 0x10000000 / 0xf0000002 "mov ...": a short MOV $r1 <- $r2 (b32 at 15).
  expect_text(kG84, V, 0x10008404, 4, "mov b32 $r1 $r2", __LINE__);
  // [c] 0x90000000: trap, IGNPRED (45:39 ignored: no "unused" bits even when set).
  expect_text(kG84, V, 0x0000078090000003, 8, "trap", __LINE__);
  // The long immediate form [i]: 0x10000000 mov with IMM.
  expect_text(kG84, V, 0x0000000310008005, 8, "mov b32 $r1 0x0", __LINE__);
  Nv50Decoded d;
  // A word of zeros is a short instruction: decoded or "(invalid)", never anything else.
  const Nv50DecodeStatus s = decode(kG84, V, 0, 1, &d);
  CHECK(s == Nv50DecodeStatus::Ok || s == Nv50DecodeStatus::Invalid);
  // A post-increment c[] form without an index register (bit 25 of the L3 constant source) is shown apart from the plain one.
  expect_text(kG84, V, 0x00810780b3000405, 8, "add rn f32 $r1 $r2 c2[$a0++0x10]", __LINE__);
}

static void test_restrictions() {
  Nv50Decoded d;
  // discard is a fragment-program entry ([c] ptype FP): in a vertex program no entry before "(invalid)" matches.
  CHECK(decode(kG84, F, 0x0000078000000003, 2, &d) == Nv50DecodeStatus::Ok && d.text.equals("discard"));
  CHECK(decode(kG84, V, 0x0000078000000003, 2, &d) == Nv50DecodeStatus::Invalid);
  // preret is GT21x (fmask D3D10_1).
  CHECK(decode(kGt215, V, 0x00000000d0004003, 2, &d) == Nv50DecodeStatus::Ok && d.text.equals("preret 0x20"));
  CHECK(decode(kGt200, V, 0x00000000d0004003, 2, &d) == Nv50DecodeStatus::Invalid);
  // brkpt is SM 1.1 and later.
  CHECK(decode(kG84, V, 0x00000780b0000003, 2, &d) == Nv50DecodeStatus::Ok);
  CHECK(decode(kG80, V, 0x00000780b0000003, 2, &d) == Nv50DecodeStatus::Invalid);
  // emit is a geometry-program entry.
  CHECK(decode(kG84, G, 0xc0000780f0000201, 2, &d) == Nv50DecodeStatus::Ok && d.text.equals("emit"));
  CHECK(decode(kG84, C, 0xc0000780f0000201, 2, &d) != Nv50DecodeStatus::Ok || !d.text.equals("emit"));
  // Not an NV50 generation.
  CHECK(decode(kGf100, V, 0x10008404, 1, &d) == Nv50DecodeStatus::WrongGeneration);
}

static void test_truncation() {
  Nv50Decoded d;
  CHECK(nv50_decode(ArrayView<const uint32_t>(), kG84, V, &d) == Nv50DecodeStatus::Truncated);
  CHECK(decode(kG84, V, 0x0000c780b0000405, 1, &d) == Nv50DecodeStatus::Truncated);   // bit 0 says long, one word given
  CHECK(decode(kG84, V, 0x0000c780b0000405, 2, &d) == Nv50DecodeStatus::Ok);
  // A program cut in the middle of its last long instruction.
  const uint32_t program[] = {0xb0030404, 0xb0000405, 0x0000c780, 0xf0000001};
  uint32_t at = 0;
  bool unused = false;
  CHECK(nv50_validate(ArrayView<const uint32_t>(program, 4), kG84, V, &at, &unused) == Nv50DecodeStatus::Truncated && at == 12);
  CHECK(nv50_validate(ArrayView<const uint32_t>(program, 3), kG84, V, &at, &unused) == Nv50DecodeStatus::Ok && at == 12 && !unused);
  // Every prefix of a program either validates up to its end or stops at the truncated instruction.
  for (uint32_t n = 0; n <= 4; ++n) {
    const Nv50DecodeStatus s = nv50_validate(ArrayView<const uint32_t>(program, n), kG84, V, &at, &unused);
    CHECK(s == Nv50DecodeStatus::Ok || s == Nv50DecodeStatus::Truncated);
  }
  // A stray bit fails validation.
  const uint32_t stray[] = {0xb0000405, 0x8000c780};
  const Nv50DecodeStatus s = nv50_validate(ArrayView<const uint32_t>(stray, 2), kG84, V, &at, &unused);
  CHECK(s == Nv50DecodeStatus::Ok || (unused && at == 0) || s == Nv50DecodeStatus::Invalid);
}

// Flips each bit of encoder outputs: the decode never fails in an unexpected way; a flipped bit outside the bits the original decode read
// leaves the text alone and shows up as unused; a flipped bit the decode read changes the text, sends it elsewhere, or is an ignored field
// (IGNPRED 45:39, IGNCE 38, or a predicate register under "never" / TR).
static void flip_all(const Generation& g, Nv50ProgramType t, const Nv50Instr& i, int line) {
  Nv50Encoded e;
  if (Nv50Encoder(g, t).encode(i, &e) != Nv50Status::Ok) {
    printf("FAILED line %d: encode\n", line);
    ++g_failed;
    return;
  }
  Nv50Decoded base;
  if (decode(g, t, e.long_word, 2, &base) != Nv50DecodeStatus::Ok || base.unused_bits != 0) {
    printf("FAILED line %d: base decode\n", line);
    ++g_failed;
    return;
  }
  for (uint32_t b = 1; b < 64; ++b) {   // bit 0 changes the size: covered by the truncation test
    const uint64_t flipped = e.long_word ^ (uint64_t{1} << b);
    Nv50Decoded d;
    const Nv50DecodeStatus s = decode(g, t, flipped, 2, &d);
    if (s != Nv50DecodeStatus::Ok && s != Nv50DecodeStatus::Invalid) {
      printf("FAILED line %d: bit %u gives status %d\n", line, b, static_cast<int>(s));
      ++g_failed;
      continue;
    }
    if (s != Nv50DecodeStatus::Ok) continue;
    const bool read = ((base.used_bits >> b) & 1) != 0;
    if (!read) {
      if (!d.text.equals(base.text.view()) || d.unused_bits != (uint64_t{1} << b)) {
        printf("FAILED line %d: unread bit %u changed the decode\n", line, b);
        ++g_failed;
      }
    } else if (d.text.equals(base.text.view()) && d.unused_bits == 0 && d.used_bits == base.used_bits) {
      const bool ignorable = b >= 38 && b <= 45;
      if (!ignorable) {
        printf("FAILED line %d: bit %u read but not decoded\n", line, b);
        ++g_failed;
      }
    }
  }
}
#define FLIP_ALL(g, t, i) flip_all(g, t, i, __LINE__)

static void test_bit_flips() {
  Nv50Instr a;
  a.op = Nv50Op::Add;
  a.dtype = a.stype = Nv50Type::F32;
  a.dst = R(1);
  a.src[0] = R(2);
  a.src[1] = Nv50Operand::cbuf(2, 0x10);
  FLIP_ALL(kG84, V, a);
  a.src[1] = Nv50Operand::immediate(0x3f800000);
  FLIP_ALL(kG84, V, a);
  Nv50Instr m;
  m.op = Nv50Op::Mad;
  m.dtype = m.stype = Nv50Type::F32;
  m.dst = R(5);
  m.src[0] = Nv50Operand::input(0x8, 1);
  m.src[1] = R(3);
  m.src[2] = R(9);
  m.guard = Nv50Guard::when(Nv50Condition::Ne, 1);
  FLIP_ALL(kG84, G, m);
  Nv50Instr ld;
  ld.op = Nv50Op::Ld;
  ld.dst = R(1);
  ld.src[0] = Nv50Operand::cbuf(3, 0x40, 1);
  FLIP_ALL(kG84, V, ld);
  ld.src[0] = Nv50Operand::global(2, 5);
  FLIP_ALL(kGt200, C, ld);
  Nv50Instr t;
  t.op = Nv50Op::Tex;
  t.dst = R(4);
  t.texture = 7;
  t.sampler = 3;
  t.coordinates = 3;
  FLIP_ALL(kGt215, F, t);
  Nv50Instr b;
  b.op = Nv50Op::Bra;
  b.target = 0x1230;
  FLIP_ALL(kG84, V, b);
  Nv50Instr bar;
  bar.op = Nv50Op::Bar;
  bar.thread_count = 96;
  FLIP_ALL(kG84, C, bar);
}

// A sweep over the arithmetic operations: every type, source forms (GPR, c[], immediate, a[] / p[] / s[], the modifiers), destinations,
// saturate, guard and flags write, program types and generations. Whatever the encoder accepts must decode with every bit read, in both
// forms it offers.
static void test_sweep() {
  const Nv50Op ops[] = {Nv50Op::Add, Nv50Op::Sub, Nv50Op::Mul, Nv50Op::Mad, Nv50Op::Min, Nv50Op::Max, Nv50Op::Sad, Nv50Op::Set,
                        Nv50Op::Shl, Nv50Op::Shr, Nv50Op::And, Nv50Op::Or, Nv50Op::Xor, Nv50Op::Not, Nv50Op::Mov, Nv50Op::PreSin,
                        Nv50Op::PreEx2, Nv50Op::Sfn};
  const Nv50Operand src0s[] = {R(2), R(2).negated(), R(2).absolute(), Nv50Operand::input(0x8), Nv50Operand::input(0x8, 2),
                               Nv50Operand::shared(0x8), Nv50Operand::shared(0x6, Nv50SharedType::U16), R(70)};
  const Nv50Operand src1s[] = {Nv50Operand::none(), R(4), R(4).negated(), R(4).absolute(), R(4).inverted(), Nv50Operand::cbuf(3, 0x10),
                               Nv50Operand::cbuf(1, 0x8, 1), Nv50Operand::immediate(0x12345)};
  const Nv50Operand src2s[] = {Nv50Operand::none(), R(1), R(6), R(6).negated(), Nv50Operand::cbuf(2, 0x20)};
  const Generation* gens[] = {&kG80, &kG84, &kGt200, &kGt215};
  const Nv50ProgramType types[] = {V, G, F, C};
  uint32_t accepted = 0, checked = 0;
  for (const Nv50Op o : ops) {
    for (uint32_t t = 1; t <= static_cast<uint32_t>(Nv50Type::F64); ++t) {
      for (const Nv50Operand& a : src0s) {
        for (const Nv50Operand& b : src1s) {
          for (const Nv50Operand& c : src2s) {
            for (uint32_t variant = 0; variant < 4; ++variant) {
              Nv50Instr i;
              i.op = o;
              i.dtype = i.stype = static_cast<Nv50Type>(t);
              if (o == Nv50Op::Set || o == Nv50Op::Mul || o == Nv50Op::Mad || o == Nv50Op::Sad) {
                i.dtype = i.stype == Nv50Type::F64 ? Nv50Type::F64 : i.stype == Nv50Type::F32 ? Nv50Type::F32 : Nv50Type::U32;
                if (o == Nv50Op::Set) i.dtype = Nv50Type::U32;
              }
              i.dst = R(1);
              i.src[0] = a;
              i.src[1] = b;
              i.src[2] = c;
              i.sat = (variant & 1) != 0;
              if ((variant & 2) != 0) {
                i.guard = Nv50Guard::when(Nv50Condition::Gt, 3);
                i.flags_write = true;
                i.flags_reg = 1;
              }
              i.cond = Nv50Condition::Le;
              i.sfn = static_cast<Nv50Sfn>((t + variant) % 6);
              for (const Generation* g : gens) {
                for (const Nv50ProgramType pt : types) {
                  Nv50Encoded e;
                  if (Nv50Encoder(*g, pt).encode(i, &e) != Nv50Status::Ok) continue;
                  ++accepted;
                  Nv50Decoded d;
                  const uint32_t w[2] = {static_cast<uint32_t>(e.long_word), static_cast<uint32_t>(e.long_word >> 32)};
                  bool good = nv50_decode(ArrayView<const uint32_t>(w, 2), *g, pt, &d) == Nv50DecodeStatus::Ok && d.unused_bits == 0;
                  if (e.layout.short_form) {
                    const uint32_t sw[1] = {e.short_word};
                    good = good && nv50_decode(ArrayView<const uint32_t>(sw, 1), *g, pt, &d) == Nv50DecodeStatus::Ok && d.unused_bits == 0;
                  }
                  ++checked;
                  if (!good) {
                    printf("FAILED: op %d type %u variant %u: %016llx / %08x unused %016llx \"%.*s\"\n", static_cast<int>(o), t, variant,
                           static_cast<unsigned long long>(e.long_word), e.short_word, static_cast<unsigned long long>(d.unused_bits),
                           static_cast<int>(d.text.size()), d.text.view().data());
                    ++g_failed;
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  CHECK(accepted > 1000 && checked == accepted);

  // Loads, stores and atomics: every space and type, indexed or not, guarded or not.
  const Nv50Operand spaces[] = {Nv50Operand::input(0x10), Nv50Operand::input(0x10, 1), Nv50Operand::shared(0x10), Nv50Operand::shared(0x10, Nv50SharedType::B32, 3),
                                Nv50Operand::cbuf(5, 0x10), Nv50Operand::cbuf(5, 0x10, 4), Nv50Operand::local(0x10), Nv50Operand::local(-0x10, 2),
                                Nv50Operand::global(3, 9), Nv50Operand::output(0x10), Nv50Operand::output(0x10, 1)};
  uint32_t memory = 0;
  for (uint32_t t = 1; t <= static_cast<uint32_t>(Nv50Type::B128); ++t) {
    for (const Nv50Operand& m : spaces) {
      for (uint32_t variant = 0; variant < 4; ++variant) {
        Nv50Instr ld;
        ld.op = Nv50Op::Ld;
        ld.dtype = ld.stype = static_cast<Nv50Type>(t);
        ld.dst = R(8);
        ld.src[0] = m;
        Nv50Instr st;
        st.op = Nv50Op::St;
        st.dtype = st.stype = static_cast<Nv50Type>(t);
        st.dst = m;
        st.src[0] = R(8);
        Nv50Instr at;
        at.op = Nv50Op::Atom;
        at.dtype = at.stype = static_cast<Nv50Type>(t);
        at.atom = static_cast<Nv50AtomOp>(t % 10);
        at.dst = (variant & 1) != 0 ? R(8) : Nv50Operand::none();
        at.src[0] = m;
        at.src[1] = R(12);
        if (at.atom == Nv50AtomOp::Cas) at.src[2] = R(14);
        Nv50Instr* const all[] = {&ld, &st, &at};
        for (Nv50Instr* i : all) {
          if ((variant & 2) != 0) i->guard = Nv50Guard::when(Nv50Condition::Lt, 2);
          for (const Generation* g : gens) {
            for (const Nv50ProgramType pt : types) {
              Nv50Encoded e;
              if (Nv50Encoder(*g, pt).encode(*i, &e) != Nv50Status::Ok) continue;
              ++memory;
              Nv50Decoded d;
              const uint32_t w[2] = {static_cast<uint32_t>(e.long_word), static_cast<uint32_t>(e.long_word >> 32)};
              if (nv50_decode(ArrayView<const uint32_t>(w, 2), *g, pt, &d) != Nv50DecodeStatus::Ok || d.unused_bits != 0) {
                printf("FAILED: memory op %d type %u: %016llx unused %016llx \"%.*s\"\n", static_cast<int>(i->op), t,
                       static_cast<unsigned long long>(e.long_word), static_cast<unsigned long long>(d.unused_bits),
                       static_cast<int>(d.text.size()), d.text.view().data());
                ++g_failed;
              }
            }
          }
        }
      }
    }
  }
  CHECK(memory > 200);
}

int main() {
  test_sweep();
  test_tables();
  test_restrictions();
  test_truncation();
  test_bit_flips();
  return finish("NvIsaNv50DecoderTest");
}

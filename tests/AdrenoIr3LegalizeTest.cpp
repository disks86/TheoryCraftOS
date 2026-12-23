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

// Host test of the ir3 legaliser (AdrenoIr3Legalize): the delay slots and sync flags of docs/Hardware/Qualcomm/Ir3ShaderIsa.md 6.1, the
// fragment-shader structure of 6.2/6.3, the preamble rules of 11.5 and the workarounds of section 16, on programs built with the typed
// builders; the branch rewriting; and every refusal (bad input, quirk placements, out of memory, branch range).
#include <stdio.h>
#include <stdlib.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Disasm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Legalize.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const int64_t va = static_cast<int64_t>(a), vb = static_cast<int64_t>(b); if (va != vb) { printf("FAILED line %d: %s = %lld, expected %lld\n", __LINE__, #a, (long long)va, (long long)vb); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t fail_after = -1;
  void* allocate(uint64_t size) override {
    if (size == 0 || fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(64, (size + 63) / 64 * 64);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

TestAllocator g_alloc;

ChipInfo gpu(uint32_t id) { return identify_gpu_id(id).value(); }
ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

// A program under construction.
struct Prog {
  explicit Prog(const ChipInfo& c) : chip(c), words(g_alloc) {}
  const ChipInfo& chip;
  List<uint64_t> words;
  void add(BuildStatus s, uint64_t w, int line) {
    if (s != BuildStatus::Ok) {
      printf("FAILED line %d: building returned %s\n", line, build_status_name(s));
      ++g_failed;
    }
    (void)words.push_back(w);
  }
  ArrayView<const uint64_t> view() const { return ArrayView<const uint64_t>(words.count() ? &words[0] : nullptr, words.count()); }
};

uint64_t g_word = 0;
// (two statements: the builder must run before g_word is read, which one call's argument order would not guarantee)
#define EMIT(p, expr) do { const BuildStatus emit_status = (expr); (p).add(emit_status, g_word, __LINE__); } while (0)

Cat2 alu(Encoding op, uint8_t dst, uint8_t a, uint8_t b) {
  Cat2 s;
  s.op = op;
  s.dst = dst;
  s.src1 = Source::gpr(a);
  s.src2 = Source::gpr(b);
  return s;
}
Cat0 c0(Encoding op, int32_t offset = 0) {
  Cat0 s;
  s.op = op;
  s.offset = offset;
  return s;
}

int64_t field(uint8_t gen, uint64_t word, Field f) {
  const DecodeResult d = decode(word, gen);
  int64_t v = 0;
  if (d.status != DecodeStatus::Ok || !read_field(d.encoding, word, f, &v)) return -1;
  return v;
}
Encoding enc(uint8_t gen, uint64_t word) { return decode(word, gen).encoding; }

[[maybe_unused]] void dump(const ChipInfo& c, const List<uint64_t>& out) {
  char text[160];
  uint32_t length = 0;
  for (uint64_t i = 0; i < out.count(); ++i) {
    (void)disassemble(c.gen(), out[i], ArrayView<char>(text, sizeof(text)), &length);
    printf("    %3llu: %s\n", (unsigned long long)i, text);
  }
}

LegalizeResult run(const ChipInfo& c, const Prog& p, List<uint64_t>& out, ShaderStage stage = ShaderStage::Vertex, bool prefetch = false) {
  LegalizeOptions o;
  o.stage = stage;
  o.texture_prefetch = prefetch;
  const LegalizeResult r = legalize(g_alloc, c, o, p.view(), out);
  if (r.status == LegalizeStatus::Ok) {
    // Every word the legaliser produced decodes on the chip.
    for (uint64_t i = 0; i < out.count(); ++i) CHECK(decode(out[i], c.gen()).status == DecodeStatus::Ok);
  } else if (getenv("IR3_LEGALIZE_VERBOSE")) {
    printf("  legalize: %s at %u\n", legalize_status_name(r.status), r.index);
  }
  return r;
}

// --- 6.1: delays ---------------------------------------------------------------------------------------------------------------------

void test_alu_delay() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530);
  DelayQuery q;
  q.producer = Encoding::AddF;
  q.consumer = Encoding::AddF;
  const uint32_t d6 = required_delay(a630, q), d5 = required_delay(a530, q);
  CHECK(d6 >= 1 && d6 <= 3);
  {
    // add.f r0.x <- ...; add.f r1.x <- r0.x: A6xx puts (nopN) on the producer.
    Prog p(a630);
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 0, 8, 9), &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 4, 0, 9), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    const LegalizeResult r = run(a630, p, out);
    CHECK(r.status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 3);
    CHECK_EQ(nop_modifier(a630, Encoding::AddF, out[0]), d6);
    CHECK_EQ(r.inserted, 0);
  }
  {
    // A5xx has no (nopN): a (rptN)nop fills the slots.
    Prog p(a530);
    EMIT(p, build_cat2(a530, alu(Encoding::AddF, 0, 8, 9), &g_word));
    EMIT(p, build_cat2(a530, alu(Encoding::AddF, 4, 0, 9), &g_word));
    EMIT(p, build_cat0(a530, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    const LegalizeResult r = run(a530, p, out);
    CHECK(r.status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 4);
    CHECK(enc(5, out[1]) == Encoding::Nop);
    CHECK_EQ(field(5, out[1], Field::Repeat), d5 - 1);
    CHECK_EQ(r.inserted, 1);
  }
  {
    // Independent instructions need nothing.
    Prog p(a630);
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 0, 8, 9), &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 4, 12, 9), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 3);
    CHECK_EQ(nop_modifier(a630, Encoding::AddF, out[0]), 0);
    CHECK(out[0] == p.words[0] && out[1] == p.words[1]);
  }
  {
    // An instruction already in between counts towards the delay.
    Prog p(a630);
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 0, 8, 9), &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 12, 8, 9), &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 4, 0, 9), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 4);
    CHECK_EQ(nop_modifier(a630, Encoding::AddF, out[1]), d6 - 1);
  }
  {
    // (rpt1) writes r0.x at cycle 0 and r0.y at cycle 1: the consumer of r0.y waits one slot longer.
    for (uint8_t comp = 0; comp < 2; ++comp) {
      Prog p(a630);
      Cat2 rpt = alu(Encoding::AddF, 0, 8, 12);
      rpt.flags.repeat = 1;
      rpt.src1_r = true;
      EMIT(p, build_cat2(a630, rpt, &g_word));
      EMIT(p, build_cat2(a630, alu(Encoding::AddF, 20, comp, 9), &g_word));
      EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
      List<uint64_t> out(g_alloc);
      CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
      // The (rpt) word cannot take (nopN): a nop of (d - 1 + comp) slots follows it.
      const uint32_t want = d6 - 1 + comp;
      if (want == 0) {
        CHECK_EQ(out.count(), 3);
      } else {
        CHECK_EQ(out.count(), 4);
        CHECK(enc(6, out[1]) == Encoding::Nop);
        CHECK_EQ(field(6, out[1], Field::Repeat), want - 1);
      }
    }
  }
  {
    // Half and full views of one register (merged file on A6xx): hr1.x is half of r0.y; writing r0.y and reading hr1.x is a dependency
    // with the mismatch penalty, writing r0.x and reading hr2.x is not.
    Prog p(a630);
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 1, 8, 9), &g_word));
    Cat2 half = alu(Encoding::AddF, 20, 1, 1);
    half.half = true;
    half.src1 = Source::gpr(2 * 1 + 1);   // hr0.y... the half register whose full register is r0.y
    half.src2 = Source::gpr(2 * 1 + 1);
    EMIT(p, build_cat2(a630, half, &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    DelayQuery mq = q;
    mq.half_full_mismatch = true;
    const uint32_t dm = required_delay(a630, mq);
    CHECK(dm > d6);
    const uint32_t in_modifier = nop_modifier(a630, Encoding::AddF, out[0]);
    if (dm <= 3) {
      CHECK_EQ(in_modifier, dm);
    } else {
      CHECK_EQ(out.count(), 4);
      CHECK(enc(6, out[1]) == Encoding::Nop);
      CHECK_EQ(field(6, out[1], Field::Repeat), dm - 1);
    }
  }
}

void test_scoreboard() {
  const ChipInfo a630 = gpu(630);
  CHECK(result_sync(Encoding::Sam) == Sync::Long);
  CHECK(result_sync(Encoding::Ldl) == Sync::Short);
  {
    // sam -> add: (sy) on the consumer.
    Prog p(a630);
    Cat5 sam;
    sam.dst = 0;
    sam.src1 = 8;
    sam.select.has_samp = sam.select.has_tex = true;
    sam.wrmask = 1;
    EMIT(p, build_cat5(a630, sam, &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 20, 12, 13), &g_word));   // independent
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 24, 0, 13), &g_word));    // reads the sam result
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 28, 0, 13), &g_word));    // already waited
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 5);
    CHECK_EQ(field(6, out[1], Field::Sy), 0);
    CHECK_EQ(field(6, out[2], Field::Sy), 1);
    CHECK_EQ(field(6, out[3], Field::Sy), 0);
  }
  {
    // Write after read: sam reads r8.x late, add then writes r8.x.
    CHECK(write_after_read_sync(Encoding::Sam) != Sync::None);
    Prog p(a630);
    Cat5 sam;
    sam.dst = 0;
    sam.src1 = 8;
    sam.select.has_samp = sam.select.has_tex = true;
    sam.wrmask = 1;
    EMIT(p, build_cat5(a630, sam, &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 8, 12, 13), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    const bool flagged = field(6, out[1], Field::Sy) == 1 || field(6, out[1], Field::Ss) == 1;
    CHECK(flagged);
  }
  {
    // Write after write: an ALU write to the register a sam result is still outstanding for waits with (sy), so the late texture
    // result cannot land on top of it.
    Prog p(a630);
    Cat5 sam;
    sam.dst = 0;
    sam.src1 = 8;
    sam.select.has_samp = sam.select.has_tex = true;
    sam.wrmask = 1;
    EMIT(p, build_cat5(a630, sam, &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 0, 12, 13), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(field(6, out[1], Field::Sy), 1);
  }
  {
    // ldl -> stg: cat6 has no (ss) bit, so an (ss)nop goes in front.
    Prog p(a630);
    EMIT(p, build_local_load(a630, Encoding::Ldl, regid(1, 0), regid(0, 0), 0, kTypeU32, 1, InstrFlags{}, &g_word));
    EMIT(p, build_stg(a630, regid(2, 0), 0, regid(1, 0), kTypeU32, 1, InstrFlags{}, &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 4);
    CHECK(enc(6, out[1]) == Encoding::Nop);
    CHECK_EQ(field(6, out[1], Field::Ss), 1);
    CHECK(enc(6, out[2]) == Encoding::Stg);
  }
  {
    // stc writes constants: a later constant read takes (ss); end waits for the outstanding ldg.
    Prog p(a630);
    EMIT(p, build_stc(a630, ConstDst{false, 8}, regid(2, 0), kTypeU32, 1, InstrFlags{}, &g_word));
    Cat2 cread = alu(Encoding::AddF, 0, 8, 9);
    cread.src2 = Source::constant(regid(8, 0));
    EMIT(p, build_cat2(a630, cread, &g_word));
    EMIT(p, build_ldg(a630, regid(4, 0), regid(2, 0), 0, kTypeU32, 1, InstrFlags{}, &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(field(6, out[1], Field::Ss), 1);
    CHECK_EQ(field(6, out[out.count() - 1], Field::Sy), 1);
  }
}

// --- branches ------------------------------------------------------------------------------------------------------------------------

void test_branches() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530);
  {
    // A forward branch over a dependent pair: the offset is rewritten for the inserted slots, the target takes (jp).
    Prog p(a530);
    Cat0 br = c0(Encoding::Br, 3);
    EMIT(p, build_cat0(a530, br, &g_word));
    EMIT(p, build_cat2(a530, alu(Encoding::AddF, 0, 8, 9), &g_word));
    EMIT(p, build_cat2(a530, alu(Encoding::AddF, 4, 0, 9), &g_word));
    EMIT(p, build_cat2(a530, alu(Encoding::AddF, 12, 8, 9), &g_word));
    EMIT(p, build_cat0(a530, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a530, p, out).status == LegalizeStatus::Ok);
    const int64_t offset = field(5, out[0], Field::Immed);
    CHECK_EQ(offset, 4);   // one (rptN)nop was inserted between the pair
    CHECK(offset > 0 && static_cast<uint64_t>(offset) < out.count());
    if (offset > 0 && static_cast<uint64_t>(offset) < out.count()) {
      CHECK(enc(5, out[offset]) == Encoding::AddF);
      CHECK_EQ(field(5, out[offset], Field::Jp), 1);
    }
  }
  {
    // A5xx: an end that is a branch target takes the (jp) on a nop in front of it.
    Prog p(a530);
    EMIT(p, build_cat0(a530, c0(Encoding::Br, 2), &g_word));
    EMIT(p, build_cat2(a530, alu(Encoding::AddF, 12, 8, 9), &g_word));
    EMIT(p, build_cat0(a530, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a530, p, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 4);
    CHECK(enc(5, out[2]) == Encoding::Nop);
    CHECK_EQ(field(5, out[2], Field::Jp), 1);
    CHECK_EQ(field(5, out[3], Field::Jp), 0);
    CHECK_EQ(field(5, out[0], Field::Immed), 2);
    // A6xx: (jp) on end itself.
    Prog q(a630);
    EMIT(q, build_cat0(a630, c0(Encoding::Br, 2), &g_word));
    EMIT(q, build_cat2(a630, alu(Encoding::AddF, 12, 8, 9), &g_word));
    EMIT(q, build_cat0(a630, c0(Encoding::End), &g_word));
    CHECK(run(a630, q, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 3);
    CHECK_EQ(field(6, out[2], Field::Jp), 1);
  }
  {
    // A loop: the value written at the bottom is read at the top, so the back edge needs the delay at the loop head; the data-flow
    // finds it although the first entry needs none.
    Prog p(a630);
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 4, 0, 0), &g_word));    // L: reads r0.x
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 0, 8, 8), &g_word));    // writes r0.x
    EMIT(p, build_cat0(a630, c0(Encoding::Br, -2), &g_word));            // back to L
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out).status == LegalizeStatus::Ok);
    DelayQuery q;
    q.producer = q.consumer = Encoding::AddF;
    const uint32_t d = required_delay(a630, q);
    // Between the write and the read on the back edge: br (1 slot) + the slots before L.
    if (d > 1) {
      CHECK(enc(6, out[0]) == Encoding::Nop);
      CHECK_EQ(field(6, out[0], Field::Repeat) + 1, d - 1);
      CHECK_EQ(field(6, out[0], Field::Jp), 1);
      CHECK(enc(6, out[1]) == Encoding::AddF);
      const int64_t br_at = 3;
      CHECK(enc(6, out[br_at]) == Encoding::Br);
      CHECK_EQ(field(6, out[br_at], Field::Immed), -3);   // lands on the inserted nop
    }
  }
  {
    // A3xx: offsets are 16 bits; a branch over a long run of dependent instructions no longer fits once the slots are inserted.
    const ChipInfo a320 = gpu(320);
    Prog p(a320);
    const int32_t n = 20000;
    EMIT(p, build_cat0(a320, c0(Encoding::Br, n + 1), &g_word));
    for (int32_t i = 0; i < n; ++i) EMIT(p, build_cat2(a320, alu(Encoding::AddF, 0, 0, 0), &g_word));
    EMIT(p, build_cat0(a320, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    const LegalizeResult r = run(a320, p, out);
    CHECK(r.status == LegalizeStatus::BranchOutOfRange);
  }
}

// --- 6.2 / 6.3: fragment shader structure ---------------------------------------------------------------------------------------------

Cat2 bary(uint8_t dst, int32_t loc) {
  Cat2 s;
  s.op = Encoding::BaryF;
  s.dst = dst;
  s.src1 = Source::immediate(loc);
  s.src2 = Source::gpr(0);
  return s;
}

uint32_t count_ei(uint8_t gen, const List<uint64_t>& out, bool* dummy) {
  uint32_t n = 0;
  *dummy = false;
  for (uint64_t i = 0; i < out.count(); ++i) {
    if (enc(gen, out[i]) != Encoding::BaryF || field(gen, out[i], Field::Ei) != 1) continue;
    ++n;
    *dummy |= field(gen, out[i], Field::Dst) == kRegNotUsed;
  }
  return n;
}

void test_fragment() {
  const ChipInfo a630 = gpu(630), a730 = chip(0x07030001);
  {
    // The last bary.f in uniform flow takes (ei); an earlier (ei) is cleared.
    Prog p(a630);
    Cat2 first = bary(8, 0);
    first.ei = true;
    EMIT(p, build_cat2(a630, first, &g_word));
    EMIT(p, build_cat2(a630, bary(12, 4), &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 20, 8, 12), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out, ShaderStage::Fragment).status == LegalizeStatus::Ok);
    bool dummy = false;
    CHECK_EQ(count_ei(6, out, &dummy), 1);
    CHECK(!dummy);
    CHECK_EQ(field(6, out[1], Field::Ei), 1);
    CHECK_EQ(field(6, out[0], Field::Ei), 0);
    // A vertex shader keeps its words as they are.
    CHECK(run(a630, p, out, ShaderStage::Vertex).status == LegalizeStatus::Ok);
    CHECK_EQ(field(6, out[0], Field::Ei), 1);
  }
  {
    // The last fetch inside a divergent branch: the dummy goes after the join.
    Prog p(a630);
    EMIT(p, build_cat0(a630, c0(Encoding::Br, 2), &g_word));
    EMIT(p, build_cat2(a630, bary(12, 4), &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 20, 8, 9), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out, ShaderStage::Fragment).status == LegalizeStatus::Ok);
    bool dummy = false;
    CHECK_EQ(count_ei(6, out, &dummy), 1);
    CHECK(dummy);
    // The branch now lands on the dummy (inserted at the join, which is the target).
    const int64_t offset = field(6, out[0], Field::Immed);
    CHECK(offset > 0 && static_cast<uint64_t>(offset) < out.count());
    if (offset > 0 && static_cast<uint64_t>(offset) < out.count()) {
      CHECK(enc(6, out[offset]) == Encoding::BaryF);
      CHECK_EQ(field(6, out[offset], Field::Dst), kRegNotUsed);
      CHECK_EQ(field(6, out[offset], Field::Ss), 1);
    }
  }
  {
    // Texture prefetch without any fetch: the dummy first. ENDOFQUAD when nothing needs helpers (not on A7xx).
    Prog p(a630);
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 20, 0, 1), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    const LegalizeResult r = run(a630, p, out, ShaderStage::Fragment, true);
    CHECK(r.status == LegalizeStatus::Ok);
    CHECK(enc(6, out[0]) == Encoding::BaryF && field(6, out[0], Field::Dst) == kRegNotUsed);
    CHECK(r.end_of_quad);
    Prog q(a730);
    EMIT(q, build_cat2(a730, alu(Encoding::AddF, 20, 0, 1), &g_word));
    EMIT(q, build_cat0(a730, c0(Encoding::End), &g_word));
    const LegalizeResult r7 = run(a730, q, out, ShaderStage::Fragment, true);
    CHECK(r7.status == LegalizeStatus::Ok && !r7.end_of_quad);
    // Without prefetch no dummy at all.
    CHECK(run(a630, p, out, ShaderStage::Fragment, false).status == LegalizeStatus::Ok);
    bool dummy = false;
    CHECK_EQ(count_ei(6, out, &dummy), 0);
  }
  {
    // A7xx: flat.b last needs the dummy (QCTDD10204462).
    Prog p(a730);
    Cat2 flat = bary(12, 4);
    flat.op = Encoding::FlatB;
    flat.src1 = Source::immediate(4);
    EMIT(p, build_cat2(a730, flat, &g_word));
    EMIT(p, build_cat0(a730, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a730, p, out, ShaderStage::Fragment).status == LegalizeStatus::Ok);
    bool dummy = false;
    CHECK_EQ(count_ei(7, out, &dummy), 1);
    CHECK(dummy);
  }
  {
    // (eq)nop after the last instruction needing helpers on A6xx+; none on A5xx.
    Prog p(a630);
    Cat5 sam;
    sam.dst = 0;
    sam.src1 = 8;
    sam.select.has_samp = sam.select.has_tex = true;
    sam.wrmask = 1;
    EMIT(p, build_cat5(a630, sam, &g_word));
    EMIT(p, build_cat2(a630, alu(Encoding::AddF, 20, 12, 13), &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    const LegalizeResult r = run(a630, p, out, ShaderStage::Fragment, true);
    CHECK(r.status == LegalizeStatus::Ok && !r.end_of_quad);
    // With prefetch and no varying fetch the dummy (ei) bary.f comes first (6.2), then sam, then the (eq)nop.
    CHECK(out.count() >= 3);
    if (out.count() >= 3) {
      CHECK(enc(6, out[0]) == Encoding::BaryF && field(6, out[0], Field::Dst) == kRegNotUsed);
      CHECK(enc(6, out[1]) == Encoding::Sam);
      CHECK(enc(6, out[2]) == Encoding::Nop);
      CHECK_EQ(field(6, out[2], Field::Eq), 1);
    }
    // Without prefetch: sam, then (eq)nop.
    CHECK(run(a630, p, out, ShaderStage::Fragment, false).status == LegalizeStatus::Ok);
    CHECK(out.count() >= 2 && enc(6, out[1]) == Encoding::Nop && field(6, out[1], Field::Eq) == 1);
    // A5xx has no (eq).
    const ChipInfo a530 = gpu(530);
    Prog q(a530);
    EMIT(q, build_cat5(a530, sam, &g_word));
    EMIT(q, build_cat2(a530, alu(Encoding::AddF, 20, 12, 13), &g_word));
    EMIT(q, build_cat0(a530, c0(Encoding::End), &g_word));
    CHECK(run(a530, q, out, ShaderStage::Fragment, false).status == LegalizeStatus::Ok);
    for (uint64_t i = 0; i < out.count(); ++i) CHECK(enc(5, out[i]) != Encoding::Nop || field(5, out[i], Field::Eq) <= 0);
  }
  {
    // A7xx: (eolm) after the last cat6, (eogm) after the last cat5/cat6, in fragment and compute shaders.
    Prog p(a730);
    EMIT(p, build_ldg(a730, regid(4, 0), regid(2, 0), 0, kTypeU32, 1, InstrFlags{}, &g_word));
    EMIT(p, build_cat2(a730, alu(Encoding::AddF, 20, 12, 13), &g_word));
    EMIT(p, build_cat0(a730, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a730, p, out, ShaderStage::Compute).status == LegalizeStatus::Ok);
    bool eolm = false, eogm = false;
    for (uint64_t i = 0; i < out.count(); ++i) {
      if (enc(7, out[i]) != Encoding::Nop) continue;
      eolm |= field(7, out[i], Field::Eolm) == 1;
      eogm |= field(7, out[i], Field::Eogm) == 1;
    }
    CHECK(eolm && eogm);
    // A7xx gen1 compute ends with (ss)(sy)(jp)lock; unlock; end.
    const uint64_t last = out.count() - 1;
    CHECK(enc(7, out[last]) == Encoding::End);
    CHECK(enc(7, out[last - 1]) == Encoding::Unlock);
    CHECK(enc(7, out[last - 2]) == Encoding::Lock);
    CHECK(field(7, out[last - 2], Field::Ss) == 1 && field(7, out[last - 2], Field::Sy) == 1 && field(7, out[last - 2], Field::Jp) == 1);
    // A vertex shader takes neither.
    CHECK(run(a730, p, out, ShaderStage::Vertex).status == LegalizeStatus::Ok);
    for (uint64_t i = 0; i < out.count(); ++i) CHECK(enc(7, out[i]) != Encoding::Lock && field(7, out[i], Field::Eolm) != 1);
  }
}

// --- section 16 ---------------------------------------------------------------------------------------------------------------------------

void test_workarounds() {
  const ChipInfo a630 = gpu(630), a650 = gpu(650), a660 = gpu(660), a730 = chip(0x07030001), a740 = chip(0x43050a01),
                 a750 = chip(0x43051401);
  {
    // samgq outside FS/CS on A6xx+: samgp0-3, (sy) on 2 and 3.
    Prog p(a630);
    Cat5 g;
    g.op = Encoding::Samgq;
    g.dst = 0;
    g.src1 = 8;
    g.select.has_samp = g.select.has_tex = true;
    EMIT(p, build_cat5(a630, g, &g_word));
    EMIT(p, build_cat0(a630, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a630, p, out, ShaderStage::Vertex).status == LegalizeStatus::Ok);
    CHECK(out.count() >= 5);
    if (out.count() >= 5) {
      static constexpr Encoding kPieces[4] = {Encoding::Samgp0, Encoding::Samgp1, Encoding::Samgp2, Encoding::Samgp3};
      for (uint32_t i = 0; i < 4; ++i) {
        CHECK(enc(6, out[i]) == kPieces[i]);
        CHECK_EQ(field(6, out[i], Field::Sy), i >= 2 ? 1 : 0);
        CHECK_EQ(field(6, out[i], Field::Samp), field(6, p.words[0], Field::Samp));
        CHECK_EQ(field(6, out[i], Field::Wrmask), field(6, p.words[0], Field::Wrmask));
      }
    }
    CHECK(run(a630, p, out, ShaderStage::Fragment).status == LegalizeStatus::Ok);
    CHECK(enc(6, out[0]) == Encoding::Samgq);
  }
  {
    // prede: 6 nop slots after it from A6xx gen3; predf: 4 from gen4.
    for (int which = 0; which < 2; ++which) {
      const ChipInfo& c = which == 0 ? a650 : a660;
      Prog p(c);
      EMIT(p, build_cat0(c, c0(Encoding::Predt), &g_word));
      EMIT(p, build_cat2(c, alu(Encoding::AddF, 20, 12, 13), &g_word));
      EMIT(p, build_cat0(c, c0(Encoding::Predf), &g_word));
      EMIT(p, build_cat2(c, alu(Encoding::AddF, 24, 12, 13), &g_word));
      EMIT(p, build_cat0(c, c0(Encoding::Prede), &g_word));
      EMIT(p, build_cat0(c, c0(Encoding::End), &g_word));
      List<uint64_t> out(g_alloc);
      CHECK(run(c, p, out).status == LegalizeStatus::Ok);
      uint32_t predf_slots = 0, prede_slots = 0;
      for (uint64_t i = 0; i + 1 < out.count(); ++i) {
        const Encoding e = enc(6, out[i]);
        const bool nop_next = enc(6, out[i + 1]) == Encoding::Nop;
        const uint32_t slots = nop_next ? static_cast<uint32_t>(field(6, out[i + 1], Field::Repeat)) + 1 : 0;
        if (e == Encoding::Predf) predf_slots = slots;
        if (e == Encoding::Prede) prede_slots = slots;
      }
      CHECK_EQ(prede_slots, 6);
      CHECK_EQ(predf_slots, which == 0 ? 0 : 4);
    }
  }
  {
    // QCTDD13523866 (750): one ALU instruction that reads a constant: a dummy mov before end.
    Prog p(a750);
    Cat2 a = alu(Encoding::AddF, 0, 8, 9);
    a.src2 = Source::constant(0);
    EMIT(p, build_cat2(a750, a, &g_word));
    EMIT(p, build_cat0(a750, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a750, p, out).status == LegalizeStatus::Ok);
    CHECK(out.count() >= 3);
    CHECK(enc(7, out[out.count() - 2]) == Encoding::MovGpr);
    // Two ALU instructions: no dummy.
    EMIT(p, build_cat2(a750, alu(Encoding::AddF, 4, 8, 9), &g_word));
    p.words[1] = p.words[2];
    p.words[2] = g_word;
    {
      uint64_t end = 0;
      (void)build_cat0(a750, c0(Encoding::End), &end);
      p.words[2] = end;
      p.words[1] = g_word;
    }
    CHECK(run(a750, p, out).status == LegalizeStatus::Ok);
    for (uint64_t i = 0; i < out.count(); ++i) CHECK(category_of(out[i]) != 1);
    // The 740 does not have the quirk.
    Prog q(a740);
    EMIT(q, build_cat2(a740, a, &g_word));
    EMIT(q, build_cat0(a740, c0(Encoding::End), &g_word));
    CHECK(run(a740, q, out).status == LegalizeStatus::Ok);
    CHECK_EQ(out.count(), 2);
  }
  {
    // alias.tex between a mova and its (ul): refused on A7xx (QCTDD11147232).
    Prog p(a730);
    EMIT(p, build_mova(a730, Source::immediate(1), InstrFlags{}, &g_word));
    Alias al;
    al.src = Source::constant(regid(4, 0));
    al.dst = regid(40, 0);
    EMIT(p, build_alias(a730, al, &g_word));
    Cat5 sam;
    sam.dst = 0;
    sam.src1 = 8;
    sam.select.has_samp = sam.select.has_tex = true;
    EMIT(p, build_cat5(a730, sam, &g_word));
    EMIT(p, build_cat0(a730, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    LegalizeResult r = run(a730, p, out);
    CHECK(r.status == LegalizeStatus::QuirkViolation && r.index == 1);
    // With (ul) on an instruction between, it is accepted.
    Prog q(a730);
    InstrFlags ul;
    ul.ul = true;
    EMIT(q, build_mova(a730, Source::immediate(1), InstrFlags{}, &g_word));
    Cat2 user = alu(Encoding::AddF, 20, 12, 13);
    user.src1 = Source::relative_gpr(0);
    user.flags.ul = true;
    EMIT(q, build_cat2(a730, user, &g_word));
    EMIT(q, build_alias(a730, al, &g_word));
    EMIT(q, build_cat5(a730, sam, &g_word));
    EMIT(q, build_cat0(a730, c0(Encoding::End), &g_word));
    r = run(a730, q, out);
    CHECK(r.status == LegalizeStatus::Ok);
    // The alias table and its sam sit in one 16-instruction line.
    for (uint64_t i = 0; i < out.count(); ++i) {
      if (enc(7, out[i]) == Encoding::Alias) {
        uint64_t j = i;
        while (j < out.count() && category_of(out[j]) != 5) ++j;
        CHECK(j < out.count() && i / 16 == j / 16);
      }
    }
    // alias.tex inside predt ... prede (QCTDD11183148).
    Prog pr(a730);
    EMIT(pr, build_cat0(a730, c0(Encoding::Predt), &g_word));
    EMIT(pr, build_alias(a730, al, &g_word));
    EMIT(pr, build_cat5(a730, sam, &g_word));
    EMIT(pr, build_cat0(a730, c0(Encoding::Prede), &g_word));
    EMIT(pr, build_cat0(a730, c0(Encoding::End), &g_word));
    r = run(a730, pr, out);
    CHECK(r.status == LegalizeStatus::QuirkViolation && r.index == 1);
    // A half and a full alias register with the same number in one table (QCTDD07824087, A7xx gen1 only).
    Prog hf(a730);
    Alias first = al;
    first.table_size = 2;
    EMIT(hf, build_alias(a730, first, &g_word));
    Alias half = al;
    half.size32 = false;
    half.src = Source::immediate(0x3c00);
    EMIT(hf, build_alias(a730, half, &g_word));
    EMIT(hf, build_cat5(a730, sam, &g_word));
    EMIT(hf, build_cat0(a730, c0(Encoding::End), &g_word));
    r = run(a730, hf, out);
    CHECK(r.status == LegalizeStatus::QuirkViolation && r.index == 1);
    Prog hf7(a740);
    for (uint64_t i = 0; i < hf.words.count(); ++i) (void)hf7.words.push_back(hf.words[i]);
    CHECK(run(a740, hf7, out).status == LegalizeStatus::Ok);
  }
  {
    // An alias table that would straddle a cache line is moved to the next line.
    Prog p(a730);
    for (int i = 0; i < 14; ++i) EMIT(p, build_cat2(a730, alu(Encoding::AddF, static_cast<uint8_t>(20 + i * 4), 8, 9), &g_word));
    Alias al;
    al.src = Source::constant(regid(4, 0));
    al.dst = regid(40, 0);
    al.table_size = 2;
    EMIT(p, build_alias(a730, al, &g_word));
    al.dst = regid(40, 1);
    EMIT(p, build_alias(a730, al, &g_word));
    Cat5 sam;
    sam.dst = 0;
    sam.src1 = 8;
    sam.select.has_samp = sam.select.has_tex = true;
    EMIT(p, build_cat5(a730, sam, &g_word));
    EMIT(p, build_cat0(a730, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a730, p, out).status == LegalizeStatus::Ok);
    CHECK(enc(7, out[16]) == Encoding::Alias);
    CHECK(enc(7, out[14]) == Encoding::Nop && enc(7, out[15]) == Encoding::Nop);
  }
}

// --- preambles ------------------------------------------------------------------------------------------------------------------------

void test_preamble() {
  const ChipInfo a630 = gpu(630), a650 = gpu(650), a740 = chip(0x43050a01), a750 = chip(0x43051401);
  {
    // shpe always carries (ss)(sy).
    Prog p(a650);
    EMIT(p, build_cat0(a650, c0(Encoding::Shps, 3), &g_word));
    EMIT(p, build_stc(a650, ConstDst{false, 8}, regid(2, 0), kTypeU32, 1, InstrFlags{}, &g_word));
    EMIT(p, build_cat0(a650, c0(Encoding::Shpe), &g_word));
    EMIT(p, build_cat2(a650, alu(Encoding::AddF, 20, 12, 13), &g_word));
    EMIT(p, build_cat0(a650, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a650, p, out).status == LegalizeStatus::Ok);
    bool found = false;
    for (uint64_t i = 0; i < out.count(); ++i) {
      if (enc(6, out[i]) != Encoding::Shpe) continue;
      found = true;
      CHECK(field(6, out[i], Field::Ss) == 1 && field(6, out[i], Field::Sy) == 1);
    }
    CHECK(found);
    // No preamble on A6xx gen1.
    Prog q(a630);
    for (uint64_t i = 0; i < p.words.count(); ++i) (void)q.words.push_back(p.words[i]);
    CHECK(run(a630, q, out).status == LegalizeStatus::EarlyPreamble);
  }
  {
    // A7xx gen2: stsc; (ss)nop; stsc (QCTDD08901551) and the (sy)nop before shpe after ldc.k (QCTDD11168486).
    Prog p(a740);
    EMIT(p, build_cat0(a740, c0(Encoding::Shps, 4), &g_word));
    EMIT(p, build_stsc(a740, 8, regid(2, 0), kTypeU32, 1, InstrFlags{}, &g_word));
    Cat6Ldc ldck;
    ldck.to_constants = true;
    ldck.load_size = 4;
    EMIT(p, build_ldc(a740, ldck, &g_word));
    EMIT(p, build_cat0(a740, c0(Encoding::Shpe), &g_word));
    EMIT(p, build_cat0(a740, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    CHECK(run(a740, p, out).status == LegalizeStatus::Ok);
    uint32_t stsc = 0;
    int64_t shpe = -1;
    for (uint64_t i = 0; i < out.count(); ++i) {
      stsc += enc(7, out[i]) == Encoding::Stsc;
      if (enc(7, out[i]) == Encoding::Shpe) shpe = static_cast<int64_t>(i);
    }
    CHECK_EQ(stsc, 2);
    CHECK(shpe > 0);
    if (shpe > 0) CHECK(enc(7, out[shpe - 1]) == Encoding::Nop && field(7, out[shpe - 1], Field::Sy) == 1);
    // The shps offset follows its target.
    const int64_t off = field(7, out[0], Field::Immed);
    CHECK(off > 0 && static_cast<uint64_t>(off) <= out.count());
  }
  {
    // Early preamble (before shps): GPRs and texture instructions are not allowed; a0.x not on 750.
    Prog p(a650);
    EMIT(p, build_cat2(a650, alu(Encoding::AddF, 20, 12, 13), &g_word));
    EMIT(p, build_cat0(a650, c0(Encoding::Shps, 2), &g_word));
    EMIT(p, build_cat0(a650, c0(Encoding::Shpe), &g_word));
    EMIT(p, build_cat0(a650, c0(Encoding::End), &g_word));
    List<uint64_t> out(g_alloc);
    LegalizeResult r = run(a650, p, out);
    CHECK(r.status == LegalizeStatus::EarlyPreamble && r.index == 0);
    Prog q(a750);
    EMIT(q, build_mova(a750, Source::constant(0), InstrFlags{}, &g_word));
    EMIT(q, build_cat0(a750, c0(Encoding::Shps, 2), &g_word));
    EMIT(q, build_cat0(a750, c0(Encoding::Shpe), &g_word));
    EMIT(q, build_cat0(a750, c0(Encoding::End), &g_word));
    r = run(a750, q, out);
    CHECK(r.status == LegalizeStatus::QuirkViolation && r.index == 0);
    // Shared registers and constants are fine.
    Prog s(a650);
    Cat2 shared = alu(Encoding::AddU, kRegSharedFirst, kRegSharedFirst + 1, kRegSharedFirst + 2);
    EMIT(s, build_cat2(a650, shared, &g_word));
    EMIT(s, build_cat0(a650, c0(Encoding::Shps, 2), &g_word));
    EMIT(s, build_cat0(a650, c0(Encoding::Shpe), &g_word));
    EMIT(s, build_cat0(a650, c0(Encoding::End), &g_word));
    CHECK(run(a650, s, out).status == LegalizeStatus::Ok);
  }
}

// --- failures ---------------------------------------------------------------------------------------------------------------------------

void test_failures() {
  const ChipInfo a630 = gpu(630);
  List<uint64_t> out(g_alloc);
  LegalizeOptions o;
  // Empty and end-less programs.
  CHECK(legalize(g_alloc, a630, o, ArrayView<const uint64_t>(), out).status == LegalizeStatus::NoEnd);
  Prog p(a630);
  EMIT(p, build_cat2(a630, alu(Encoding::AddF, 0, 8, 9), &g_word));
  CHECK(run(a630, p, out).status == LegalizeStatus::NoEnd);
  // A word that does not decode.
  Prog bad(a630);
  (void)bad.words.push_back(0x4000000000000000ull | (8ull << 53));
  EMIT(bad, build_cat0(a630, c0(Encoding::End), &g_word));
  LegalizeResult r = run(a630, bad, out);
  CHECK(r.status == LegalizeStatus::BadInstruction && r.index == 0);
  // A branch out of the program.
  Prog br(a630);
  EMIT(br, build_cat0(a630, c0(Encoding::Br, 5), &g_word));
  EMIT(br, build_cat0(a630, c0(Encoding::End), &g_word));
  r = run(a630, br, out);
  CHECK(r.status == LegalizeStatus::BadBranch && r.index == 0);
  Prog back(a630);
  EMIT(back, build_cat0(a630, c0(Encoding::Br, -1), &g_word));
  EMIT(back, build_cat0(a630, c0(Encoding::End), &g_word));
  CHECK(run(a630, back, out).status == LegalizeStatus::BadBranch);
  // Out of memory at every allocation point: always a clean failure, never a leak.
  Prog ok(a630);
  EMIT(ok, build_cat0(a630, c0(Encoding::Br, 3), &g_word));
  EMIT(ok, build_cat2(a630, alu(Encoding::AddF, 0, 8, 9), &g_word));
  EMIT(ok, build_cat2(a630, alu(Encoding::AddF, 4, 0, 9), &g_word));
  EMIT(ok, build_cat0(a630, c0(Encoding::End), &g_word));
  for (int64_t limit = 0; limit < 64; ++limit) {
    List<uint64_t> o2(g_alloc);
    const int64_t before = g_alloc.live;
    g_alloc.fail_after = limit;
    const LegalizeResult rr = legalize(g_alloc, a630, o, ok.view(), o2);
    g_alloc.fail_after = -1;
    CHECK(rr.status == LegalizeStatus::Ok || rr.status == LegalizeStatus::OutOfMemory);
    o2.clear();
    (void)before;
    if (rr.status == LegalizeStatus::Ok) break;
  }
  // Instruction effects of an invalid word.
  InstrEffects fx;
  CHECK(!instruction_effects(a630, 0x4000000000000000ull | (8ull << 53), &fx));
  CHECK(legalize_status_name(LegalizeStatus::QuirkViolation)[0] != '\0');
}

void test_effects() {
  const ChipInfo a630 = gpu(630);
  InstrEffects fx;
  uint64_t w = 0;
  Cat2 a = alu(Encoding::AddF, 4, 8, 9);
  a.flags.repeat = 2;
  a.src1_r = true;
  CHECK(build_cat2(a630, a, &w) == BuildStatus::Ok);
  CHECK(instruction_effects(a630, w, &fx));
  CHECK_EQ(fx.cycles, 3);
  CHECK_EQ(fx.write_count, 1);
  CHECK(fx.writes[0].reg == 4 && fx.writes[0].count == 3 && fx.writes[0].advance);
  CHECK_EQ(fx.read_count, 2);
  CHECK(fx.reads[0].reg == 8 && fx.reads[0].count == 3 && fx.reads[0].advance);
  CHECK(fx.reads[1].reg == 9 && fx.reads[1].count == 1);
  CHECK(fx.result == Sync::None);
  // Shared-register ALU writes are (ss) producers; the scalar ALU form from A6xx gen3.
  Cat2 s = alu(Encoding::AddU, kRegSharedFirst, kRegSharedFirst + 1, kRegSharedFirst + 2);
  CHECK(build_cat2(a630, s, &w) == BuildStatus::Ok);
  CHECK(instruction_effects(a630, w, &fx));
  CHECK(fx.result == Sync::Short && !fx.scalar_alu);
  CHECK(instruction_effects(gpu(650), w, &fx));
  CHECK(fx.scalar_alu);
  // A relative source reads a0.x and may read any GPR.
  Cat2 rel = alu(Encoding::AddF, 4, 8, 9);
  rel.src1 = Source::relative_gpr(3);
  CHECK(build_cat2(a630, rel, &w) == BuildStatus::Ok);
  CHECK(instruction_effects(a630, w, &fx));
  CHECK(fx.reads_any_gpr);
  bool reads_a0 = false;
  for (uint8_t i = 0; i < fx.read_count; ++i) reads_a0 |= fx.reads[i].reg == kRegA0;
  CHECK(reads_a0);
  // Branch conditions read their predicate components.
  Cat0 braa = c0(Encoding::Braa, 1);
  braa.comp1 = 1;
  braa.comp2 = 3;
  CHECK(build_cat0(a630, braa, &w) == BuildStatus::Ok);
  CHECK(instruction_effects(a630, w, &fx));
  CHECK_EQ(fx.read_count, 2);
  CHECK(fx.reads[0].reg == kRegP0 + 1 && fx.reads[1].reg == kRegP0 + 3);
  // stc writes the constant file and is an (ss) producer.
  CHECK(build_stc(a630, ConstDst{false, 8}, regid(2, 0), kTypeU32, 2, InstrFlags{}, &w) == BuildStatus::Ok);
  CHECK(instruction_effects(a630, w, &fx));
  CHECK(fx.writes_const && fx.result == Sync::Short);
  CHECK(fx.read_count >= 1 && fx.reads[0].reg == regid(2, 0) && fx.reads[0].count == 2);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_effects();
  test_alu_delay();
  test_scoreboard();
  test_branches();
  test_fragment();
  test_workarounds();
  test_preamble();
  test_failures();
  if (g_alloc.live != 0) {
    printf("FAILED: %lld allocations leaked\n", (long long)g_alloc.live);
    ++g_failed;
  }
  if (g_failed) {
    printf("AdrenoIr3LegalizeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3LegalizeTest: all passed\n");
  return 0;
}

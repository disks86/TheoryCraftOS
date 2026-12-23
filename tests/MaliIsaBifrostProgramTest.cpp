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

// Host test of the Bifrost program layer (MaliIsaBifrostProgram.*) against docs/Hardware/Arm/MaliShaderIsa.md sections 4, 8.2 to 8.9, 11.1 and 16:
//
//   - tuple analysis: the selectors and staging use of real instructions, the vecsize/format staging counts;
//   - programs in memory: layout with the 128 bytes of prefetch padding, an empty program, decode back, misaligned input, non-zero padding, bad
//     clauses, every truncation and bit flip of a laid-out program (refused or read back consistently), allocation failure;
//   - the disassembler's text for a hand-built program;
//   - the scheduling rules, each with a program that keeps it and one that breaks it (the error and the clause named);
//   - the first-clause waits and the v7 renderer state bits; the v6 first-clause rule;
//   - per-chip encoding selection for every Bifrost chip of section 1.
#include <stdio.h>
#include <string.h>
#include <string>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostProgram.hpp"

using namespace hardware::mali_isa;
using namespace hardware::mali_isa::bifrost;
using table::Unit;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const Codec kBifrost(table::kBifrostTables);
constexpr uint8_t kG76 = 0x72;   // v7.2
constexpr uint8_t kG72 = 0x62;   // v6.2

uint64_t g_seed = 0x2545F4914F6CDD1DULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

StringView view(const char* s) { return StringView(s, strlen(s)); }

uint32_t half(uint8_t arch, Unit unit, const char* text) {
  const ParsedInstruction p = parse_instruction(kBifrost, arch, Optional<Unit>(unit), view(text));
  if (p.error != ParseError::None) {
    printf("  does not assemble on %02X (%s): %s (%s, %s)\n", arch, unit == Unit::Fma ? "fma" : "add", text, parse_error_name(p.error),
           codec_status_name(p.codec));
    ++g_failed;
    return 0;
  }
  return static_cast<uint32_t>(p.word);
}

uint64_t block(const RegisterBlock& b, bool first) {
  uint64_t bits = 0;
  const BlockError e = encode_block(b, first, &bits);
  if (e != BlockError::None) {
    printf("  block refused: %s\n", block_error_name(e));
    ++g_failed;
  }
  return bits;
}

RegisterBlock reads(uint8_t a = kNoRegister, uint8_t b = kNoRegister, uint8_t c = kNoRegister) {
  RegisterBlock r;
  r.read[0] = a;
  r.read[1] = b;
  r.read[2] = c;
  return r;
}

// A clause builder for the tests: tuples given as (block, FMA text, ADD text).
struct Builder {
  uint8_t arch = kG76;
  Clause c;
  explicit Builder(uint8_t a = kG76) : arch(a) { c.header.flow_control = flow::kContinue; }
  Builder& tuple(const RegisterBlock& b, const char* fma, const char* add) {
    const uint32_t i = c.tuple_count;
    c.tuples[i] = Tuple{block(b, i == 0), half(arch, Unit::Fma, fma), half(arch, Unit::Add, add)};
    c.tuple_count = static_cast<uint8_t>(i + 1);
    return *this;
  }
  Builder& message(uint8_t type, uint8_t slot = 0, uint8_t sr = 0) {
    c.header.message_type = type;
    c.header.dependency_slot = slot;
    c.header.staging_register = sr;
    return *this;
  }
  Builder& wait(uint8_t slots) {
    c.header.dependency_wait = slots;
    return *this;
  }
  Builder& next(uint8_t type) {
    c.header.next_message_type = type;
    return *this;
  }
  Builder& end() {
    c.header.flow_control = flow::kEnd;
    return *this;
  }
  Builder& constants(uint32_t n, const uint64_t* values) {
    c.constant_count = static_cast<uint8_t>(n);
    for (uint32_t i = 0; i < n; ++i) c.constants[i] = values[i];
    return *this;
  }
};

const char* kNopF = "NOP.i32";
const char* kNopA = "NOP.i32";

ScheduleCheck check(const Clause* clauses, uint32_t n, uint8_t arch = kG76, ValidateOptions options = ValidateOptions{}) {
  return validate_program(kBifrost, arch, ArrayView<const Clause>(clauses, n), options);
}

void expect(const ScheduleCheck& got, ScheduleError error, uint32_t clause, int line) {
  if (got.error != error || (error != ScheduleError::None && got.clause != clause)) {
    printf("FAILED line %d: got %s at clause %u, expected %s at clause %u\n", line, schedule_error_name(got.error), got.clause,
           schedule_error_name(error), clause);
    ++g_failed;
  }
}
#define EXPECT(got, error, clause) expect(got, error, clause, __LINE__)

// ---- tuple analysis

void test_analyze() {
  Builder b;
  b.tuple(reads(1, 2, 3), "FADD.f32 s0, s1", "FADD.f32 s2, fr");
  const TupleInfo t = analyze_tuple(kBifrost, kG76, b.c.tuples[0], true);
  CHECK(t.block_error == BlockError::None && t.fma.valid && t.add.valid);
  CHECK(t.fma.source_count == 2 && t.fma.selector[0] == selector::kPort0 && t.fma.selector[1] == selector::kPort1);
  CHECK(t.add.source_count == 2 && t.add.selector[0] == selector::kPort2 && t.add.selector[1] == selector::kZeroOrT);
  CHECK(t.fma.row == nullptr && t.add.row == nullptr);
  CHECK(is_temporary(Unit::Add, selector::kZeroOrT) && !is_temporary(Unit::Fma, selector::kZeroOrT) && is_temporary(Unit::Fma, selector::kT1));
  // Staging counts: LD_VAR_IMM.v4.f16 takes 2 registers, .v3.f32 3; LOAD.i32 1; BLEND from the compiler's sr_count.
  Builder v;
  v.tuple(reads(0), kNopF, "LD_VAR_IMM.v4.f16.center.store @sr, s0, #3");
  TupleInfo lv = analyze_tuple(kBifrost, kG76, v.c.tuples[0], true);
  CHECK(lv.add.valid && lv.add.has_staging && lv.add.format_registers == 2 && staging_count(lv.add, 0) == 2);
  Builder v3;
  v3.tuple(reads(0), kNopF, "LD_VAR_IMM.v3.f32.center.store @sr, s0, #3");
  lv = analyze_tuple(kBifrost, kG76, v3.c.tuples[0], true);
  CHECK(staging_count(lv.add, 0) == 3);
  Builder bl;
  bl.tuple(reads(0, 1), kNopF, "BLEND @sr, s0, s1, ul");
  lv = analyze_tuple(kBifrost, kG76, bl.c.tuples[0], true);
  CHECK(lv.add.row != nullptr && lv.add.row->message_type == message::kBlend && staging_count(lv.add, 4) == 4 && staging_count(lv.add, 0) == 0);
}

// ---- programs in memory

void test_layout(drivertest::DmaArena& arena) {
  // Empty stays empty.
  List<uint8_t> bytes(arena);
  CHECK(layout_program(ArrayView<const Clause>(), bytes) == ProgramStatus::Ok && bytes.count() == 0);
  List<ProgramClause> clauses(arena);
  CHECK(decode_program(ArrayView<const uint8_t>(), clauses).status == ProgramStatus::Ok && clauses.count() == 0);

  const uint64_t k[3] = {0x3F80000000000000ULL, 0x1230, 0x40000000ULL << 4};
  Clause program[3];
  program[0] = Builder().tuple(reads(1, 2), "FADD.f32 s0, s1", kNopA).tuple(reads(3), "FADD.f32 s0, pf", kNopA).c;
  program[1] = Builder().tuple(reads(4), "FADD.f32 s0, ul", kNopA).tuple(reads(), kNopF, kNopA).tuple(reads(), kNopF, kNopA).constants(3, k).c;
  program[2] = Builder().tuple(reads(5), kNopF, kNopA).end().c;
  CHECK(layout_program(ArrayView<const Clause>(program, 3), bytes) == ProgramStatus::Ok);
  // 2 quadwords + 3 + 1 for the constant pair + 1, then 128 bytes after the last clause start.
  const uint64_t last_start = 16 * (2 + 4);
  CHECK(bytes.count() == last_start + kPrefetchPadding);
  for (uint64_t i = last_start + 16; i < bytes.count(); ++i) CHECK(bytes[i] == 0);
  CHECK(decode_program(bytes.view(), clauses).status == ProgramStatus::Ok && clauses.count() == 3);
  for (uint32_t i = 0; i < 3 && i < clauses.count(); ++i) CHECK(clauses[i].clause == program[i]);
  CHECK(clauses.count() == 3 && clauses[1].offset == 32 && clauses[2].offset == 96 && clauses[1].quadwords == 4);

  // Misaligned, non-zero padding, a bad clause.
  CHECK(decode_program(bytes.view().first(bytes.count() - 1), clauses).status == ProgramStatus::Misaligned);
  List<uint8_t> copy(arena);
  CHECK(copy.append(bytes.view()));
  copy[copy.count() - 1] = 1;
  const ProgramDecode nz = decode_program(copy.view(), clauses);
  CHECK(nz.status == ProgramStatus::NonZeroPadding && nz.offset == last_start + 16);
  copy[copy.count() - 1] = 0;
  copy[32] = 0;   // the tag of clause 1's first word
  const ProgramDecode bad = decode_program(copy.view(), clauses);
  CHECK(bad.status == ProgramStatus::BadClause && bad.offset == 32 && bad.clause == ClauseError::BadTag);

  // Every truncation at a quadword boundary inside the clauses, and every bit flip of the clause bytes.
  for (uint64_t cut = 16; cut < last_start + 16; cut += 16) {
    const ProgramDecode d = decode_program(bytes.view().first(cut), clauses);
    const bool boundary = cut == 32 || cut == 96 || cut == 112;
    CHECK(boundary ? d.status == ProgramStatus::Ok : d.status == ProgramStatus::BadClause);
  }
  uint32_t read_back = 0;
  for (uint64_t bit = 0; bit < (last_start + 16) * 8; ++bit) {
    List<uint8_t> f(arena);
    CHECK(f.append(bytes.view()));
    f[bit / 8] = static_cast<uint8_t>(f[bit / 8] ^ (1u << (bit % 8)));
    if (decode_program(f.view(), clauses).status != ProgramStatus::Ok) continue;
    ++read_back;
    List<Clause> again(arena);
    for (const ProgramClause& pc : clauses.view()) CHECK(again.push_back(pc.clause));
    List<uint8_t> relaid(arena);
    CHECK(layout_program(again.view(), relaid) == ProgramStatus::Ok);
    // The relaid program equals the flipped one up to the end of its own padding.
    for (uint64_t i = 0; i < relaid.count() && i < f.count(); ++i) CHECK(relaid[i] == f[i]);
  }
  printf("program bit flips: %llu, %u read back\n", static_cast<unsigned long long>((last_start + 16) * 8), read_back);

  // A clause that does not pack is named.
  Clause broken = program[0];
  broken.tuple_count = 0;
  ClauseError ce = ClauseError::None;
  CHECK(layout_program(ArrayView<const Clause>(&broken, 1), bytes, &ce) == ProgramStatus::BadClause && ce == ClauseError::TupleCount);

  // Allocation failure at every step.
  for (uint64_t limit = 0; limit < 8; ++limit) {
    drivertest::DmaArena small(64 + limit * 64);
    List<uint8_t> out(small);
    const ProgramStatus s = layout_program(ArrayView<const Clause>(program, 3), out);
    CHECK(s == ProgramStatus::Ok || s == ProgramStatus::OutOfMemory);
  }
}

void test_disassembly(drivertest::DmaArena& arena) {
  const uint64_t k[1] = {0x3F80000000000000ULL};
  Clause c = Builder().tuple(reads(1, 2), "FADD.f32 s0, s1", "FADD.f32 fr, ul").tuple(reads(), kNopF, kNopA).tuple(reads(), kNopF, kNopA).end().c;
  RegisterBlock b0 = reads(1, 2);
  b0.fau_idx = encode_fau(FauRef{FauKind::Constant, 0, 0}).value();
  b0.add = RegisterWrite{9, Part::Full};   // the last tuple's ADD result (here a NOP: only the encoding is shown)
  c.tuples[0].regs = block(b0, true);
  RegisterBlock b1;
  b1.fma = RegisterWrite{7, Part::Full};
  b1.add = RegisterWrite{8, Part::High};
  c.tuples[1].regs = block(b1, false);
  c.constant_count = 1;
  c.constants[0] = k[0];
  c.ec0_marker = 0;
  List<uint8_t> bytes(arena);
  CHECK(layout_program(ArrayView<const Clause>(&c, 1), bytes) == ProgramStatus::Ok);
  char buffer[2048];
  TextWriter out(ArrayView<char>(buffer, sizeof(buffer)));
  CHECK(disassemble_program(kBifrost, kG76, bytes.view(), arena, out).status == ProgramStatus::Ok);
  const std::string text(out.text().data(), out.text().size());
  printf("%s", text.c_str());
  CHECK(text.find("@0x0 clause flow=0 slot=0 msg=none next=none wait=0x0 sr=r0\n") == 0);
  CHECK(text.find("  t0 p0=r1 p1=r2 add=r9 fau=k0 : FADD.f32 s0, s1 ; FADD.f32 fr, ul\n") != std::string::npos);
  CHECK(text.find("  t1 fma=r7 add=r8.h1 : NOP.i32 ; NOP.i32\n") != std::string::npos);
  CHECK(text.find("  k0 = 0x3F80000000000000\n") != std::string::npos);
  // A truncated buffer reports overflow, never writes past.
  char tiny[16];
  TextWriter small(ArrayView<char>(tiny, sizeof(tiny)));
  CHECK(!format_clause(kBifrost, kG76, c, small) && small.overflow());
}

// ---- scheduling rules

void test_rules() {
  // A correct program: a load (slot 1) whose result is read two clauses later after a wait, then the end.
  Clause p[4];
  p[0] = Builder().tuple(reads(0, 1), kNopF, "LOAD.i32 @sr, s0, s1").message(message::kLoad, 1, 4).next(0).c;
  p[1] = Builder().tuple(reads(2), "FADD.f32 s0, s0", kNopA).wait(1u << 1).c;
  p[2] = Builder().tuple(reads(4), "FADD.f32 s0, s0", kNopA).end().c;
  EXPECT(check(p, 3), ScheduleError::None, 0);
  // Without the wait the read of r4 is refused; so is a write of r4 through the block.
  p[1].header.dependency_wait = 0;
  EXPECT(check(p, 3), ScheduleError::MissingWait, 2);
  p[1] = Builder().tuple(reads(2), "FADD.f32 s0, s0", kNopA).c;
  RegisterBlock wr = reads(2);
  wr.fma = RegisterWrite{4, Part::Full};
  p[1].tuples[0].regs = block(wr, true);
  EXPECT(check(p, 3), ScheduleError::MissingWait, 1);
  // A store's staging register overwritten while the store may still read it: staging barrier (or a wait) needed.
  Clause s[3];
  s[0] = Builder().tuple(reads(0, 1), kNopF, "STORE.i32 @sr, s0, s1").message(message::kStore, 2, 6).c;
  s[1] = Builder().tuple(reads(), kNopF, kNopA).c;
  wr = RegisterBlock{};
  wr.fma = RegisterWrite{6, Part::Full};
  s[1].tuples[0].regs = block(wr, true);
  s[2] = Builder().tuple(reads(), kNopF, kNopA).end().c;
  EXPECT(check(s, 3), ScheduleError::StagingBarrier, 1);
  s[0].header.staging_barrier = true;
  EXPECT(check(s, 3), ScheduleError::None, 0);
  s[0].header.staging_barrier = false;
  s[0].header.dependency_wait = 1u << 2;
  EXPECT(check(s, 3), ScheduleError::None, 0);
  // The staging range must end by r63.
  s[0].header.staging_register = 63;
  EXPECT(check(s, 3), ScheduleError::None, 0);
  Clause v[2];
  v[0] = Builder().tuple(reads(0), kNopF, "LD_VAR_IMM.v4.f32.center.store @sr, s0, #0").message(message::kVarying, 0, 61).c;
  v[1] = Builder().tuple(reads(), kNopF, kNopA).end().c;
  EXPECT(check(v, 2), ScheduleError::StagingRange, 0);
  v[0].header.staging_register = 60;
  EXPECT(check(v, 2), ScheduleError::None, 0);
  v[0].header.next_message_type = message::kLoad;
  EXPECT(check(v, 2), ScheduleError::NextMessageType, 0);
  v[0].header.next_message_type = 0;
  // Varying loads serialised: a second one while the first is pending.
  Clause vv[3];
  vv[0] = v[0];
  vv[0].header.staging_register = 4;
  vv[0].header.next_message_type = message::kVarying;
  vv[1] = vv[0];
  vv[1].header.staging_register = 8;
  vv[1].header.dependency_slot = 1;
  vv[1].header.next_message_type = 0;
  vv[2] = v[1];
  EXPECT(check(vv, 3), ScheduleError::VaryingOrder, 1);
  vv[0].header.dependency_wait = 1;
  EXPECT(check(vv, 3), ScheduleError::None, 0);

  // Header message type, slots, two messages, DISCARD as a message, last-tuple-only.
  Clause m[2];
  m[0] = Builder().tuple(reads(0, 1), kNopF, "LOAD.i32 @sr, s0, s1").message(message::kStore, 0, 4).c;
  m[1] = Builder().tuple(reads(), kNopF, kNopA).end().c;
  EXPECT(check(m, 2), ScheduleError::MessageType, 0);
  m[0].header.message_type = message::kLoad;
  m[0].header.dependency_slot = 6;
  EXPECT(check(m, 2), ScheduleError::MessageSlot, 0);
  m[0].header.dependency_slot = 5;
  m[0].header.next_message_type = 0;
  EXPECT(check(m, 2), ScheduleError::None, 0);
  m[1].header.dependency_slot = 3;   // a clause without a message uses slot 0
  EXPECT(check(m, 2), ScheduleError::MessageSlot, 1);
  m[1].header.dependency_slot = 0;
  m[1].header.message_type = 11;
  m[0].header.next_message_type = 11;
  EXPECT(check(m, 2), ScheduleError::MessageType, 1);
  Clause two[2];
  two[0] = Builder().tuple(reads(0, 1), kNopF, "LOAD.i32 @sr, s0, s1").tuple(reads(2), kNopF, "DISCARD.f32.eq s0, s0").message(message::kLoad, 1, 4).c;
  two[1] = m[1];
  two[1].header.message_type = 0;
  EXPECT(check(two, 2), ScheduleError::TwoMessages, 0);
  two[0] = Builder().tuple(reads(2), kNopF, "DISCARD.f32.eq s0, s0").tuple(reads(), kNopF, kNopA).c;
  EXPECT(check(two, 2), ScheduleError::None, 0);
  two[0] = Builder().tuple(reads(), kNopF, "BARRIER").tuple(reads(), kNopF, kNopA).message(message::kBarrier, 7).wait(0x80).c;
  EXPECT(check(two, 2), ScheduleError::LastTupleOnly, 0);
  two[0] = Builder().tuple(reads(), kNopF, kNopA).tuple(reads(), kNopF, "BARRIER").message(message::kBarrier, 7).wait(0x80).c;
  EXPECT(check(two, 2), ScheduleError::None, 0);
  two[0].header.dependency_wait = 0;
  EXPECT(check(two, 2), ScheduleError::BarrierWait, 0);
  two[0].header.dependency_wait = 0x80;
  two[0].header.dependency_slot = 0;
  EXPECT(check(two, 2), ScheduleError::MessageSlot, 0);

  // Sources: an unread port, a FAU constant the clause does not hold, a reserved special, T0 in the first tuple, T where it is not allowed.
  Clause src[1];
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, s1", kNopA).end().c;
  EXPECT(check(src, 1), ScheduleError::SelectorPort, 0);
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, ul", kNopA).end().c;
  RegisterBlock fb = reads(1);
  fb.fau_idx = encode_fau(FauRef{FauKind::Constant, 1, 0}).value();
  src[0].tuples[0].regs = block(fb, true);
  EXPECT(check(src, 1), ScheduleError::SelectorPort, 0);
  fb.fau_idx = 7;
  src[0].tuples[0].regs = block(fb, true);
  EXPECT(check(src, 1), ScheduleError::SelectorPort, 0);
  fb.fau_idx = 0x85;
  src[0].tuples[0].regs = block(fb, true);
  EXPECT(check(src, 1), ScheduleError::None, 0);
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, pf", kNopA).end().c;
  EXPECT(check(src, 1), ScheduleError::PassthroughFirst, 0);
  src[0] = Builder().tuple(reads(1), kNopF, kNopA).tuple(reads(1), "FADD.f32 s0, pf", kNopA).end().c;
  EXPECT(check(src, 1), ScheduleError::None, 0);
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", "CLPER.i32.subgroup4.zero s0, fr").end().c;
  EXPECT(check(src, 1), ScheduleError::None, 0);
  src[0] = Builder().tuple(reads(1, 2), kNopF, "ATEST @sr, pf, s1, src2").message(message::kAtest, 0, 4).wait(0).end().c;
  ValidateOptions opt;
  opt.first_clause_waits = 1u << 6;
  EXPECT(check(src, 1, kG76, opt), ScheduleError::AtestCoverage, 0);
  src[0] = Builder().tuple(reads(1, 2), kNopF, kNopA).tuple(reads(1, 2), kNopF, "ATEST @sr, s0, pf, src2").message(message::kAtest, 0, 4).end().c;
  EXPECT(check(src, 1, kG76, opt), ScheduleError::PassthroughSource, 0);   // ATEST takes no passthrough at all
  src[0] = Builder().tuple(reads(1, 2), kNopF, "ATEST @sr, s0, s1, src2").message(message::kAtest, 0, 4).end().c;
  EXPECT(check(src, 1, kG76, opt), ScheduleError::None, 0);
  EXPECT(check(src, 1, kG76), ScheduleError::DepthStencilWait, 0);
  // Table-based instructions take no passthrough.
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", kNopA).tuple(reads(1), kNopF, "FRCP.f32 pa").end().c;
  EXPECT(check(src, 1), ScheduleError::PassthroughSource, 0);
  // A branch may test a passthrough, but its offset (src2) may not come from one.
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", "BRANCHZ.i16.eq fr.h0, ul").end().c;
  EXPECT(check(src, 1), ScheduleError::None, 0);
  src[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", kNopA).tuple(reads(1), kNopF, "BRANCHZ.i16.eq s0.h0, pa").end().c;
  EXPECT(check(src, 1), ScheduleError::PassthroughSource, 0);

  // G72 and later: swizzles on passthroughs. MKVEC.v2i16 reading T must take h0; FADD.f32 must not widen a passthrough.
  Clause sw[1];
  sw[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", "MKVEC.v2i16 fr.h1, s0").end().c;
  ValidateOptions g72;
  g72.quirks = quirk::kTemporarySwizzleLimits;
  EXPECT(check(sw, 1, kG76, g72), ScheduleError::TemporarySwizzle, 0);
  EXPECT(check(sw, 1, kG76), ScheduleError::None, 0);
  sw[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", "MKVEC.v2i16 fr, s0.h1").end().c;
  EXPECT(check(sw, 1, kG76, g72), ScheduleError::None, 0);
  sw[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", "FADD.f32 s0, fr.h1").end().c;
  EXPECT(check(sw, 1, kG76, g72), ScheduleError::TemporarySwizzle, 0);
  sw[0] = Builder().tuple(reads(1), "FADD.f32 s0, s0", "FADD.f32 fr, s0.h1").end().c;
  EXPECT(check(sw, 1, kG76, g72), ScheduleError::None, 0);

  // Slot 6/7 waits: BLEND needs both, ATEST slot 6, ST_TILE slot 7; first clause through the renderer state on v7, refused on v6.
  Clause bl[3];
  bl[0] = Builder().tuple(reads(), kNopF, kNopA).next(message::kBlend).c;
  bl[1] = Builder().tuple(reads(60), kNopF, "BLEND @sr, s0, s0, ul").message(message::kBlend, 2, 0).c;
  bl[2] = Builder().tuple(reads(), kNopF, kNopA).end().c;
  EXPECT(check(bl, 3), ScheduleError::DepthStencilWait, 1);
  bl[0].header.dependency_wait = 1u << 6;
  EXPECT(check(bl, 3), ScheduleError::ColourWait, 1);
  bl[0].header.dependency_wait = 0xC0;
  EXPECT(check(bl, 3), ScheduleError::None, 0);
  ValidateOptions blend;
  blend.blend_shader = true;
  bl[0].header.dependency_wait = 0;
  EXPECT(check(bl, 3, kG76, blend), ScheduleError::None, 0);
  EXPECT(check(bl + 1, 2), ScheduleError::DepthStencilWait, 0);
  CHECK(first_clause_waits(kBifrost, kG76, ArrayView<const Clause>(bl + 1, 2)) == 0xC0);
  ValidateOptions rs;
  rs.first_clause_waits = first_clause_waits(kBifrost, kG76, ArrayView<const Clause>(bl + 1, 2));
  EXPECT(check(bl + 1, 2, kG76, rs), ScheduleError::None, 0);
  CHECK(renderer_state_wait_bits(kG76, 0xC0).value() == 0xC0000000u && renderer_state_wait_bits(0x70, 0x40).value() == (1u << 30));
  CHECK(!renderer_state_wait_bits(kG72, 0xC0).has_value());
  // v6: the first clause cannot have those waits; a NOP clause first carries them.
  Clause v6[3];
  v6[0] = Builder(kG72).tuple(reads(60), kNopF, "BLEND @sr, s0, s0, ul").message(message::kBlend, 2, 0).c;
  v6[1] = Builder(kG72).tuple(reads(), kNopF, kNopA).end().c;
  EXPECT(check(v6, 2, kG72, rs), ScheduleError::FirstClauseWait, 0);
  v6[2] = v6[1];
  v6[1] = v6[0];
  v6[0] = Builder(kG72).tuple(reads(), kNopF, kNopA).wait(0xC0).next(message::kBlend).c;
  EXPECT(check(v6, 3, kG72), ScheduleError::None, 0);
  Clause tile[2];
  tile[0] = Builder().tuple(reads(1, 2), kNopF, "ST_TILE.v4 @sr, s0, s1, ul").message(message::kTile, 0, 0).c;
  tile[1] = Builder().tuple(reads(), kNopF, kNopA).end().c;
  CHECK(first_clause_waits(kBifrost, kG76, ArrayView<const Clause>(tile, 2)) == 0x80);
  EXPECT(check(tile, 2), ScheduleError::ColourWait, 0);

  // The end: the last clause must end the shader; an undecodable half and a bad block are named.
  Clause e[1];
  e[0] = Builder().tuple(reads(), kNopF, kNopA).c;
  EXPECT(check(e, 1), ScheduleError::EndFlow, 0);
  e[0].header.flow_control = flow::kEnd;
  e[0].tuples[0].regs = pack_raw_block(RawBlock{0, 1, 2, 0, 2, 0});   // mode 0
  const ScheduleCheck rb = check(e, 1);
  EXPECT(rb, ScheduleError::RegisterBlock, 0);
  CHECK(rb.block == BlockError::ReservedMode);
}

// Random straight-line programs of loads, stores and arithmetic: the validator's scoreboard against a model written here from section 8.3.
void test_random_scoreboard() {
  uint32_t valid = 0, refused = 0;
  for (uint32_t trial = 0; trial < 3000; ++trial) {
    const uint32_t n = 2 + static_cast<uint32_t>(next_random() % 6);
    Clause p[8];
    uint64_t pending_writes[8] = {}, pending_reads[8] = {};
    bool expect_ok = true;
    uint32_t expect_clause = 0;
    ScheduleError expect_error = ScheduleError::None;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t kind = static_cast<uint32_t>(next_random() % 3);
      const uint8_t a = static_cast<uint8_t>(next_random() % 12), b = static_cast<uint8_t>(next_random() % 12);
      const uint8_t sr = static_cast<uint8_t>(next_random() % 12), slot = static_cast<uint8_t>(next_random() % 6);
      Builder c;
      RegisterBlock blk = reads(a < b ? a : b, a < b ? b : kNoRegister);
      if (kind == 0) c.tuple(blk, kNopF, a < b ? "LOAD.i32 @sr, s0, s1" : "LOAD.i32 @sr, s0, s0").message(message::kLoad, slot, sr);
      if (kind == 1) c.tuple(blk, kNopF, a < b ? "STORE.i32 @sr, s0, s1" : "STORE.i32 @sr, s0, s0").message(message::kStore, slot, sr);
      if (kind == 2) {
        blk.fma = RegisterWrite{sr, Part::Full};
        c.tuple(blk, "FADD.f32 s0, s0", kNopA);
      }
      c.c.header.dependency_wait = static_cast<uint8_t>(next_random() & 0x3F);
      c.c.header.staging_barrier = (next_random() & 3) == 0;
      if (i + 1 == n) c.end();
      p[i] = c.c;
      // The model.
      if (i > 0) {
        for (uint32_t s = 0; s < 8; ++s) {
          if ((p[i - 1].header.dependency_wait >> s) & 1) pending_writes[s] = pending_reads[s] = 0;
          if (p[i - 1].header.staging_barrier) pending_reads[s] = 0;
        }
      }
      uint64_t pw = 0, pr = 0;
      for (uint32_t s = 0; s < 8; ++s) {
        pw |= pending_writes[s];
        pr |= pending_reads[s];
      }
      uint64_t rd = 0, wrt = 0;
      for (uint8_t r : blk.read) rd |= r == kNoRegister ? 0 : uint64_t{1} << r;
      if (kind == 0) wrt |= uint64_t{1} << sr;
      if (kind == 1) rd |= uint64_t{1} << sr;
      if (kind == 2) wrt |= uint64_t{1} << sr;
      if (expect_ok && ((rd | wrt) & pw) != 0) {
        expect_ok = false;
        expect_error = ScheduleError::MissingWait;
        expect_clause = i;
      } else if (expect_ok && (wrt & pr) != 0) {
        expect_ok = false;
        expect_error = ScheduleError::StagingBarrier;
        expect_clause = i;
      }
      if (kind == 0) pending_writes[slot] |= uint64_t{1} << sr;
      if (kind == 1) pending_reads[slot] |= uint64_t{1} << sr;
    }
    for (uint32_t i = 0; i + 1 < n; ++i) p[i].header.next_message_type = p[i + 1].header.message_type;
    const ScheduleCheck got = check(p, n);
    if (expect_ok) {
      ++valid;
      EXPECT(got, ScheduleError::None, 0);
    } else {
      ++refused;
      EXPECT(got, expect_error, expect_clause);
    }
    if (g_failed > 20) return;
  }
  printf("random programs: %u valid, %u refused\n", valid, refused);
  CHECK(valid > 200 && refused > 200);
}

// ---- per-chip selection

void test_chips() {
  struct ChipCase {
    uint32_t gpu_id;
    bool limited_clper, has_clper, fast_fp32;
  };
  // GPU_ID: arch major 31:28, minor 27:24, product major 19:16.
  const ChipCase cases[] = {
      {0x60000000u, true, false, false},    // G71: no CLPER in the tables (gap), no fast FP32 transcendentals
      {0x62010000u, true, true, true},      // G72
      {0x70000000u, true, true, true},      // G51
      {0x70030000u, true, true, true},      // G31
      {0x72010000u, false, true, true},     // G76
      {0x72020000u, false, true, true},     // G52
      {0x74020000u, false, true, true},     // G52 r1
  };
  for (const ChipCase& cc : cases) {
    const GpuId gpu = decode_gpu_id(cc.gpu_id);
    CHECK(gpu.isa == Isa::Bifrost && gpu.known_product);
    const Optional<uint16_t> clper = clper_instruction(kBifrost, gpu);
    CHECK(clper.has_value() == cc.has_clper);
    if (clper.has_value()) CHECK((kBifrost.instruction(clper.value()).match == 0x3F0C0) == cc.limited_clper);
    const Optional<uint16_t> frcp = kBifrost.find("FRCP.f32", 0x74, Optional<Unit>(Unit::Add));
    CHECK(frcp.has_value() && instruction_allowed(kBifrost, gpu, frcp.value()) == cc.fast_fp32);
    const Optional<uint16_t> approx = kBifrost.find("FRCP_APPROX.f32", gpu.table_arch, Optional<Unit>(Unit::Add));
    CHECK(approx.has_value() && instruction_allowed(kBifrost, gpu, approx.value()));
    // Every instruction the chip allows exists on its table architecture.
    for (uint16_t i = 0; i < kBifrost.instruction_count(); ++i) {
      if (instruction_allowed(kBifrost, gpu, i)) CHECK(Codec::exists_on(kBifrost.instruction(i), gpu.table_arch));
    }
  }
  // Not a Bifrost chip.
  CHECK(!instruction_allowed(kBifrost, decode_gpu_id(0x90010000u), 0));
}

}  // namespace

int main() {
  drivertest::DmaArena arena(16u << 20);
  test_analyze();
  test_layout(arena);
  test_disassembly(arena);
  test_rules();
  test_random_scoreboard();
  test_chips();
  if (g_failed != 0) {
    printf("MaliIsaBifrostProgramTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaBifrostProgramTest: all passed\n");
  return 0;
}

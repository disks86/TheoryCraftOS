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

// Host test of the Midgard bundle encoding (MaliIsaMidgardBundle.*) against docs/Hardware/Arm/MaliShaderIsa.md sections 4 and 7.1 to 7.7:
//
//   - field positions of the control word, register word, vector and scalar bodies, sources, branches, load/store and texture words, written
//     against the document's tables bit by bit;
//   - the vector and scalar inline immediates, all 65 536 values both ways, and the document's 1.0 example;
//   - branch forms (compact unconditional and conditional, extended, discard, tile wait, writeout) and their refusals;
//   - ALU bundle sizes and tags (constants present when the bundle is longer than its content), every unit combination with and without branch and
//     constants, random bundles round trip, every single-bit flip refused or read back as a bundle that packs to the flipped bytes, every truncation;
//   - load/store address forms (global, shared, scratch, register base, UBO index split, varying parameters), the texture word with its offset and
//     register-selector rules and the barrier word;
//   - programs: next tags, the break tag, 16 trailing zeros, the shader pointer, and each decode failure.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

using namespace hardware::mali_isa;
using namespace hardware::mali_isa::midgard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x2545F4914F6CDD1DULL;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

constexpr uint8_t kFadd = 0x10, kFmul = 0x14, kFfma = 0x38;

uint64_t read_bits(const uint8_t* bytes, uint32_t pos, uint32_t width) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < width; ++i) v |= uint64_t{(bytes[(pos + i) >> 3] >> ((pos + i) & 7)) & 1u} << i;
  return v;
}

// ---- sources, bodies, immediates

void test_fields() {
  VectorSource vs{2, expand::kExpandHigh, 0x1B};
  CHECK(pack_vector_source(vs).value_or(0xFFFF) == (2 | 5 << 2 | 0x1B << 5));
  CHECK(unpack_vector_source(pack_vector_source(vs).value_or(0)) == vs);
  CHECK(!pack_vector_source(VectorSource{4, 0, 0}).has_value() && !pack_vector_source(VectorSource{0, 8, 0}).has_value());

  ScalarSource ss{1, true, 6};   // component 3 of a 32-bit register
  CHECK(pack_scalar_source(ss).value_or(0xFF) == (1 | 4 | 6 << 3));
  CHECK(!pack_scalar_source(ScalarSource{0, true, 3}).has_value());   // full operand, odd half
  CHECK(pack_scalar_source(ScalarSource{0, false, 3}).has_value());
  uint32_t scalar_ok = 0;
  for (uint32_t b = 0; b < 64; ++b) {
    const Optional<ScalarSource> s = unpack_scalar_source(static_cast<uint8_t>(b));
    scalar_ok += s.has_value();
    if (s.has_value()) CHECK(pack_scalar_source(s.value()).value_or(0xFF) == b);
  }
  CHECK(scalar_ok == 48);   // 16 full with an odd component refused
  CHECK(!unpack_scalar_source(64).has_value());

  RegisterWord rw{3, 17, 24, true};
  CHECK(pack_register_word(rw).value_or(0) == (3 | 17 << 5 | 24 << 10 | 0x8000));
  CHECK(unpack_register_word(pack_register_word(rw).value_or(0)) == rw);
  CHECK(!pack_register_word(RegisterWord{32, 0, 0, false}).has_value());

  VectorAlu va;
  va.op = kFmul;
  va.reg_mode = reg_mode::k16;
  va.src1 = 0x1ABC;
  va.src2 = 0x0123;
  va.shrink_mode = shrink::kUpper;
  va.outmod = 3;
  va.mask = 0x5A;
  const uint64_t vb = pack_vector_alu(va, unit::kVmul).value_or(0);
  CHECK(bits::field(vb, 0, 8) == kFmul && bits::field(vb, 8, 2) == 1 && bits::field(vb, 10, 13) == 0x1ABC && bits::field(vb, 23, 13) == 0x0123);
  CHECK(bits::field(vb, 36, 2) == 1 && bits::field(vb, 38, 2) == 3 && bits::field(vb, 40, 8) == 0x5A && (vb >> 48) == 0);
  CHECK(unpack_vector_alu(vb, unit::kVmul).has_value() && unpack_vector_alu(vb, unit::kVmul).value() == va);
  // The unit lists of the companion: FMUL is not a VADD opcode, FMA only VLUT, FADD not VMUL; a scalar unit takes no vector body.
  CHECK(!pack_vector_alu(va, unit::kVadd).has_value() && pack_vector_alu(va, unit::kVlut).has_value() && !pack_vector_alu(va, unit::kSmul).has_value());
  va.op = kFfma;
  CHECK(pack_vector_alu(va, unit::kVlut).has_value() && !pack_vector_alu(va, unit::kVmul).has_value());
  va.op = 0x00;   // not in the table
  CHECK(!pack_vector_alu(va, unit::kVector).has_value());
  va.op = kFmul;
  va.shrink_mode = 3;
  CHECK(!pack_vector_alu(va, unit::kVmul).has_value());
  CHECK(!unpack_vector_alu(vb | uint64_t{1} << 48, unit::kVmul).has_value());

  ScalarAlu sa;
  sa.op = kFadd;
  sa.src1 = pack_scalar_source(ScalarSource{2, true, 4}).value_or(0);
  sa.src2 = 0x5AB;
  sa.outmod = 2;
  sa.output_full = true;
  sa.output_component = 6;
  const uint32_t sb = pack_scalar_alu(sa, unit::kSadd).value_or(0);
  CHECK(bits::field(sb, 0, 8) == kFadd && bits::field(sb, 8, 6) == sa.src1 && bits::field(sb, 14, 11) == 0x5AB && bits::field(sb, 25, 1) == 0);
  CHECK(bits::field(sb, 26, 2) == 2 && bits::field(sb, 28, 1) == 1 && bits::field(sb, 29, 3) == 6);
  CHECK(unpack_scalar_alu(sb, unit::kSadd).has_value() && unpack_scalar_alu(sb, unit::kSadd).value() == sa);
  CHECK(!unpack_scalar_alu(sb | 1u << 25, unit::kSadd).has_value());   // reserved bit
  CHECK(!pack_scalar_alu(sa, unit::kSmul).has_value());               // FADD is not an SMUL opcode
  sa.output_component = 5;
  CHECK(!pack_scalar_alu(sa, unit::kSadd).has_value());               // odd half of a full result
}

void test_immediates() {
  // The document's formula, and its inverse for every value.
  uint8_t reg = 0;
  uint16_t src2 = 0;
  set_vector_immediate(0x3C00, &reg, &src2);
  CHECK(reg == 7 && src2 == 16 && vector_immediate(reg, src2) == 0x3C00);
  for (uint32_t imm = 0; imm < 65536; ++imm) {
    set_vector_immediate(static_cast<uint16_t>(imm), &reg, &src2);
    CHECK(reg < 32 && (src2 & 3) == 0 && src2 < 0x2000);
    if (vector_immediate(reg, src2) != imm) {
      CHECK(vector_immediate(reg, src2) == imm);
      break;
    }
    // f = src2 >> 2: imm = (reg << 11) | ((f & 7) << 8) | (f >> 3).
    const uint32_t f = src2 >> 2;
    CHECK(((uint32_t{reg} << 11) | (f & 7) << 8 | f >> 3) == imm);
    set_scalar_immediate(static_cast<uint16_t>(imm), &reg, &src2);
    CHECK(reg < 32 && src2 < 0x800);
    const uint32_t g = src2;
    CHECK(((uint32_t{reg} << 11) | (g & 3) << 9 | (g & 4) << 6 | (g & 0x38) << 2 | g >> 6) == imm);
    if (scalar_immediate(reg, src2) != imm) {
      CHECK(scalar_immediate(reg, src2) == imm);
      break;
    }
  }
}

// ---- branches

void test_branches() {
  Branch b;
  b.op = branch_op::kUnconditional;
  b.dest_tag = 5;
  b.call_mode = call_mode::kCall;
  b.offset = -3;
  b.cond = cond::kAlways;
  uint64_t v = pack_branch(b).value_or(0);
  CHECK(bits::field(v, 0, 3) == 1 && bits::field(v, 3, 4) == 5 && bits::field(v, 7, 2) == 2 && bits::sign_extend(bits::field(v, 9, 7), 7) == -3);
  CHECK(unpack_branch(v, false).has_value() && unpack_branch(v, false).value() == b);
  b.cond = cond::kTrue;
  CHECK(!pack_branch(b).has_value());   // the compact unconditional form has no condition

  b = Branch{};
  b.op = branch_op::kConditional;
  b.dest_tag = 9;
  b.offset = 63;
  b.cond = cond::kFalse;
  v = pack_branch(b).value_or(0);
  CHECK(bits::field(v, 0, 3) == 2 && bits::field(v, 3, 4) == 9 && bits::field(v, 7, 7) == 63 && bits::field(v, 14, 2) == 1);
  CHECK(unpack_branch(v, false).value_or(Branch{}) == b);
  b.offset = 64;
  CHECK(!pack_branch(b).has_value());
  b.offset = -64;
  CHECK(pack_branch(b).has_value());
  b.dest_tag = 1;   // the break tag is no target
  CHECK(!pack_branch(b).has_value());

  b = Branch{};
  b.extended = true;
  b.op = branch_op::kConditional;
  b.dest_tag = 0xB;
  b.call_mode = call_mode::kJump;
  b.offset = -(1 << 22);
  b.cond = extended_condition(cond::kTrue);
  CHECK(b.cond == 0xAAAA && extended_condition(cond::kAlways) == 0xFFFF && extended_condition(cond::kFalse) == 0x5555);
  v = pack_branch(b).value_or(0);
  CHECK(bits::field(v, 0, 3) == 2 && bits::field(v, 3, 4) == 0xB && bits::field(v, 7, 2) == 1 && bits::sign_extend(bits::field(v, 9, 23), 23) == -(1 << 22));
  CHECK(bits::field(v, 32, 16) == 0xAAAA && (v >> 48) == 0);
  CHECK(unpack_branch(v, true).value_or(Branch{}) == b);
  b.offset = 1 << 22;
  CHECK(!pack_branch(b).has_value());
  b.offset = 0;
  b.call_mode = 0;
  CHECK(!pack_branch(b).has_value());

  const Branch d = discard_branch(false, cond::kTrue);
  v = pack_branch(d).value_or(0);
  CHECK(bits::field(v, 0, 3) == 4 && bits::field(v, 3, 4) == 0 && bits::field(v, 7, 7) == 2 && bits::field(v, 14, 2) == 2);
  Branch bad = d;
  bad.offset = 3;
  CHECK(!pack_branch(bad).has_value());
  CHECK(pack_branch(discard_branch(true, cond::kAlways)).has_value());

  const Branch t = tile_wait_branch(12);
  v = pack_branch(t).value_or(0);
  CHECK(bits::field(v, 0, 3) == 6 && bits::field(v, 3, 4) == 12 && bits::sign_extend(bits::field(v, 7, 7), 7) == -1);
  CHECK(bits::field(pack_branch(writeout_branch(13)).value_or(0), 0, 3) == 7);

  // Every 16-bit compact value: refused, or packs back to itself.
  uint32_t compact_ok = 0;
  for (uint32_t x = 0; x < 65536; ++x) {
    const Optional<Branch> r = unpack_branch(x, false);
    if (!r.has_value()) continue;
    ++compact_ok;
    CHECK(pack_branch(r.value()).value_or(~0ULL) == x);
  }
  CHECK(compact_ok > 0);
  printf("compact branch words: %u of 65536 valid\n", compact_ok);
}

// ---- ALU bundles

AluBundle random_alu(bool allow_branch) {
  static const uint8_t vector_ops[3] = {kFmul, kFadd, kFfma};   // VMUL, VADD, VLUT
  static const uint8_t scalar_ops[2] = {kFadd, kFmul};          // SADD, SMUL
  AluBundle b;
  const uint64_t r = next_random();
  for (uint32_t u = 0; u < kAluUnits; ++u) b.present[u] = (r >> u) & 1;
  uint32_t vi = 0, si = 0;
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    const uint64_t x = next_random();
    b.regs[u] = RegisterWord{static_cast<uint8_t>(x & 31), static_cast<uint8_t>((x >> 5) & 31), static_cast<uint8_t>((x >> 10) & 31), ((x >> 15) & 1) != 0};
    if (is_vector_unit(u)) {
      VectorAlu& a = b.vector[u];
      a.op = vector_ops[vi++];
      a.reg_mode = static_cast<uint8_t>((x >> 16) & 3);
      a.src1 = static_cast<uint16_t>((x >> 18) & 0x1FFF);
      a.src2 = static_cast<uint16_t>((x >> 31) & 0x1FFF);
      a.shrink_mode = static_cast<uint8_t>(((x >> 44) & 3) % 3);
      a.outmod = static_cast<uint8_t>((x >> 46) & 3);
      a.mask = static_cast<uint8_t>(x >> 48);
    } else {
      ScalarAlu& a = b.scalar[u];
      a.op = scalar_ops[si++];
      a.src1 = static_cast<uint8_t>(((x >> 16) & 0x3B));   // bit 2 clear: a 16-bit operand, any half
      a.src2 = b.regs[u].src2_imm ? static_cast<uint16_t>((x >> 22) & 0x7FF) : static_cast<uint16_t>((x >> 22) & 0x3B);
      a.outmod = static_cast<uint8_t>((x >> 33) & 3);
      a.output_full = ((x >> 35) & 1) != 0;
      a.output_component = static_cast<uint8_t>(((x >> 36) & 7) & (a.output_full ? 6 : 7));
    }
  }
  const uint64_t y = next_random();
  b.has_branch = allow_branch && (y & 1);
  if (b.has_branch) {
    b.branch.extended = (y >> 1) & 1;
    b.branch.op = branch_op::kConditional;
    b.branch.dest_tag = static_cast<uint8_t>(8 + ((y >> 2) & 7));
    b.branch.offset = static_cast<int32_t>((y >> 5) & 63) - 32;
    b.branch.cond = b.branch.extended ? extended_condition(static_cast<uint8_t>((y >> 12) & 3)) : static_cast<uint16_t>((y >> 12) & 3);
  }
  b.has_constants = (y >> 14) & 1;
  for (uint32_t i = 0; i < 4; ++i) b.constants[i] = static_cast<uint32_t>(next_random());
  b.writeout = (y >> 15) & 1;
  b.next_tag = static_cast<uint8_t>((y >> 16) & 1 ? kBreakTag : kLoadStoreTag);
  return b;
}

void test_alu_layout() {
  // One VMUL operation: 2 + 1 + 3 halfwords, one quadword, tag 8.
  AluBundle b;
  b.present[kVmul] = true;
  b.regs[kVmul] = RegisterWord{1, 2, 3, false};
  b.vector[kVmul].op = kFmul;
  b.next_tag = kLoadStoreTag;
  uint8_t out[kMaxBundleBytes] = {};
  uint32_t bytes = 0;
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) == BundleError::None && bytes == 16);
  CHECK(read_bits(out, 0, 32) == (8u | 5u << 4 | 1u << 17));
  CHECK(read_bits(out, 32, 16) == pack_register_word(b.regs[kVmul]).value_or(0));
  CHECK(read_bits(out, 48, 48) == pack_vector_alu(b.vector[kVmul], unit::kVmul).value_or(0));
  CHECK(read_bits(out, 96, 32) == 0);   // padding

  // All five units and an extended branch: 2 + 5 + 9 + 4 + 3 = 23 halfwords (3 quadwords); constants make 4; writeout gives tag 15.
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    b.present[u] = true;
    b.regs[u] = RegisterWord{static_cast<uint8_t>(u), static_cast<uint8_t>(u + 1), static_cast<uint8_t>(u + 2), false};
  }
  b.vector[kVadd].op = kFadd;
  b.vector[kVlut].op = kFfma;
  b.scalar[kSadd].op = kFadd;
  b.scalar[kSmul].op = kFmul;
  b.has_branch = true;
  b.branch = Branch{};
  b.branch.extended = true;
  b.branch.dest_tag = 8;
  b.branch.cond = extended_condition(cond::kAlways);
  CHECK(alu_quadwords(b).value_or(0) == 3 && alu_tag(b).value_or(0) == 10);
  b.has_constants = true;
  b.constants[0] = 0x3F800000;
  b.constants[3] = 0xDEADBEEF;
  b.writeout = true;
  CHECK(alu_quadwords(b).value_or(0) == 4 && alu_tag(b).value_or(0) == 15);
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) == BundleError::None && bytes == 64);
  const uint32_t control = static_cast<uint32_t>(read_bits(out, 0, 32));
  CHECK(control == (15u | 5u << 4 | 1u << 17 | 1u << 19 | 1u << 21 | 1u << 23 | 1u << 25 | 1u << 27));
  for (uint32_t u = 0; u < kAluUnits; ++u) CHECK(read_bits(out, 32 + 16 * u, 16) == pack_register_word(b.regs[u]).value_or(0));
  // Bodies in unit order: VMUL 48, SADD 32, VADD 48, SMUL 32, VLUT 48, then the branch.
  CHECK(read_bits(out, 112, 48) == pack_vector_alu(b.vector[kVmul], unit::kVmul).value_or(0));
  CHECK(read_bits(out, 160, 32) == pack_scalar_alu(b.scalar[kSadd], unit::kSadd).value_or(0));
  CHECK(read_bits(out, 192, 48) == pack_vector_alu(b.vector[kVadd], unit::kVadd).value_or(0));
  CHECK(read_bits(out, 240, 32) == pack_scalar_alu(b.scalar[kSmul], unit::kSmul).value_or(0));
  CHECK(read_bits(out, 272, 48) == pack_vector_alu(b.vector[kVlut], unit::kVlut).value_or(0));
  CHECK(read_bits(out, 320, 48) == pack_branch(b.branch).value_or(0));
  CHECK(read_bits(out, 368, 16) == 0);
  CHECK(read_bits(out, 384, 32) == 0x3F800000 && read_bits(out, 480, 32) == 0xDEADBEEF);
  AluBundle back;
  CHECK(unpack_alu_bundle(ArrayView<const uint8_t>(out, sizeof out), &back, &bytes) == BundleError::None && bytes == 64 && back == b);

  // Both branch forms; a compact branch makes it fit: 21 halfwords, still 3 quadwords.
  b.has_constants = false;
  b.branch.extended = false;
  b.branch.cond = cond::kAlways;
  CHECK(alu_quadwords(b).value_or(0) == 3);
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) == BundleError::None);
  uint8_t both[kMaxBundleBytes];
  memcpy(both, out, sizeof both);
  both[3] |= 1u << 3;   // bit 27 as well as bit 26
  CHECK(unpack_alu_bundle(ArrayView<const uint8_t>(both, sizeof both), &back, &bytes) == BundleError::BadControl);
  for (uint32_t bit : {8u, 15u, 16u, 18u, 20u, 22u, 24u, 28u, 31u}) {
    memcpy(both, out, sizeof both);
    both[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(unpack_alu_bundle(ArrayView<const uint8_t>(both, sizeof both), &back, &bytes) == BundleError::BadControl);
  }
  // A size two quadwords larger than the content is refused; a tag one quadword larger reads as constants.
  memcpy(both, out, sizeof both);
  both[0] = static_cast<uint8_t>((both[0] & 0xF0) | 11);
  CHECK(unpack_alu_bundle(ArrayView<const uint8_t>(both, sizeof both), &back, &bytes) == BundleError::None && back.has_constants && bytes == 64);
  // A scalar register source 2 with bits above 5:0 is refused.
  b.scalar[kSadd].src2 = 0x40;
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) == BundleError::BadWord);
  b.regs[kSadd].src2_imm = true;
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) == BundleError::None);
  // Too large: all units, extended branch and constants with ... nothing more fits, so make the output buffer short instead.
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, 32), &bytes) == BundleError::Truncated);
  b.next_tag = 6;
  CHECK(pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) == BundleError::BadTag);
}

void test_alu_random() {
  uint32_t flips = 0, flips_read = 0;
  for (uint32_t n = 0; n < 4000; ++n) {
    const AluBundle b = random_alu(true);
    uint8_t out[kMaxBundleBytes] = {};
    uint32_t bytes = 0;
    if (pack_alu_bundle(b, ArrayView<uint8_t>(out, sizeof out), &bytes) != BundleError::None) {
      CHECK(!alu_quadwords(b).has_value());
      continue;
    }
    CHECK(bytes == alu_quadwords(b).value_or(0) * 16 && (out[0] & 15) == alu_tag(b).value_or(0));
    AluBundle back;
    uint32_t used = 0;
    CHECK(unpack_alu_bundle(ArrayView<const uint8_t>(out, bytes), &back, &used) == BundleError::None && used == bytes && back == b);
    for (uint32_t cut = 0; cut < bytes; cut += 4) {
      CHECK(unpack_alu_bundle(ArrayView<const uint8_t>(out, cut), &back, &used) == BundleError::Truncated);
    }
    if (n % 8 != 0) continue;
    for (uint32_t bit = 0; bit < bytes * 8; ++bit) {
      uint8_t f[kMaxBundleBytes];
      memcpy(f, out, sizeof f);
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      ++flips;
      AluBundle fb;
      uint32_t fused = 0;
      if (unpack_alu_bundle(ArrayView<const uint8_t>(f, sizeof f), &fb, &fused) != BundleError::None) continue;
      ++flips_read;
      uint8_t again[kMaxBundleBytes] = {};
      uint32_t again_bytes = 0;
      CHECK(pack_alu_bundle(fb, ArrayView<uint8_t>(again, sizeof again), &again_bytes) == BundleError::None && again_bytes == fused);
      CHECK(memcmp(again, f, fused) == 0);
    }
  }
  printf("ALU bundle bit flips: %u, %u read back\n", flips, flips_read);
}

// ---- load/store

void test_load_store() {
  LoadStoreWord w;
  w.op = 0x04;
  w.reg = 21;
  w.mask = 0xA;
  w.swizzle = 0x1B;
  w.arg_comp = 2;
  w.arg_reg = 5;
  w.bitsize_toggle = true;
  w.index_format = 3;
  w.index_comp = 1;
  w.index_reg = 6;
  w.index_shift = 9;
  w.signed_offset = -0x1F001;
  const uint64_t v = pack_load_store(w).value_or(0);
  CHECK(bits::field(v, 0, 8) == 4 && bits::field(v, 8, 5) == 21 && bits::field(v, 13, 4) == 0xA && bits::field(v, 17, 8) == 0x1B);
  CHECK(bits::field(v, 25, 2) == 2 && bits::field(v, 27, 3) == 5 && bits::field(v, 30, 1) == 1 && bits::field(v, 31, 2) == 3);
  CHECK(bits::field(v, 33, 2) == 1 && bits::field(v, 35, 3) == 6 && bits::field(v, 38, 4) == 9 && bits::sign_extend(bits::field(v, 42, 18), 18) == -0x1F001);
  CHECK(unpack_load_store(v).value_or(LoadStoreWord{}) == w);
  CHECK(!unpack_load_store(v | uint64_t{1} << 60).has_value());
  w.signed_offset = 1 << 17;
  CHECK(!pack_load_store(w).has_value());
  w.signed_offset = 0;
  w.op = 0x00;   // not in the table
  CHECK(!pack_load_store(w).has_value());

  // Memory address forms.
  LoadStoreWord m;
  m.op = 0x04;
  MemoryAddress a;
  a.base = MemoryBase::Shared;
  a.offset = -16;
  CHECK(set_memory_address(m, a));
  CHECK(m.arg_reg == 3 && m.arg_comp == 2 && m.bitsize_toggle && m.index_reg == 7 && m.signed_offset == -16);
  a.base = MemoryBase::Scratch;
  CHECK(set_memory_address(m, a) && m.arg_reg == 2 && m.arg_comp == 2);
  a.base = MemoryBase::Global;
  a.indexed = true;
  a.index_reg = 1;
  a.index_comp = 3;
  a.index_format = 3;
  a.index_shift = 2;
  CHECK(set_memory_address(m, a) && m.arg_reg == 7 && m.arg_comp == 0 && m.index_reg == 1 && m.index_format == 3);
  const Optional<MemoryAddress> back = memory_address(m);
  CHECK(back.has_value() && back.value().base == MemoryBase::Global && back.value().indexed && back.value().index_shift == 2 && back.value().offset == -16);
  a.base = MemoryBase::Register;
  a.base_reg = 1;
  a.base_comp = 2;
  a.base_64 = false;
  CHECK(set_memory_address(m, a) && m.arg_reg == 1 && !m.bitsize_toggle);
  CHECK(memory_address(m).has_value() && memory_address(m).value().base == MemoryBase::Register && !memory_address(m).value().base_64);
  a.offset = 1 << 17;
  CHECK(!set_memory_address(m, a));
  a.offset = 0;
  a.index_format = 0;
  CHECK(!set_memory_address(m, a));

  // UBO index split: bits 1:0 arg_comp, 4:2 arg_reg, 5 bitsize_toggle, 7:6 index_format; offset << 2 with bit 0 for an immediate index.
  for (uint32_t index = 0; index < 256; ++index) {
    LoadStoreWord u;
    UboAddress ua;
    ua.index = static_cast<uint8_t>(index);
    ua.byte_offset = 0x1234;
    CHECK(set_ubo_address(u, ua));
    CHECK(u.arg_comp == (index & 3) && u.arg_reg == ((index >> 2) & 7) && u.bitsize_toggle == (((index >> 5) & 1) != 0) && u.index_format == index >> 6);
    CHECK(u.signed_offset == (0x1234 << 2 | 1));
    const UboAddress r = ubo_address(u);
    CHECK(r.immediate_index && r.index == index && r.byte_offset == 0x1234);
  }
  LoadStoreWord u;
  UboAddress ua;
  ua.immediate_index = false;
  ua.index_reg = 1;
  ua.index_comp = 3;
  ua.byte_offset = 0x7FFF;
  CHECK(set_ubo_address(u, ua) && u.signed_offset == 0x7FFF << 2 && pack_load_store(u).has_value());
  CHECK(!ubo_address(u).immediate_index && ubo_address(u).index_reg == 1 && ubo_address(u).byte_offset == 0x7FFF);
  ua.byte_offset = 0x8000;
  CHECK(!set_ubo_address(u, ua));

  // Varying parameters.
  VaryingParameters p;
  p.modifier = 3;
  p.flat = true;
  p.perspective = false;
  p.centroid = true;
  p.sample = true;
  p.position_x = 5;
  p.position_y = 12;
  CHECK(pack_varying_parameters(p).value_or(0) == (3u | 8u | 32u | 64u | 5u << 9 | 12u << 13));
  uint32_t varying_ok = 0;
  for (uint32_t x = 0; x < (1u << 17); ++x) {
    const Optional<VaryingParameters> r = unpack_varying_parameters(x);
    if (!r.has_value()) continue;
    ++varying_ok;
    CHECK(pack_varying_parameters(r.value()).value_or(~0u) == x);
  }
  CHECK(varying_ok == 5u * 16u * 256u);   // modifier 0-4, bits 6:3 free, bit 7 zero, 8 position bits; bit 8 is zero too
  CHECK(atomic_source(3, true) == 7 && atomic_source(1, false) == 1);

  // A bundle: tag 5, next tag, two 60-bit words; an unused word is opcode 3.
  LoadStoreBundle lb;
  lb.next_tag = 8;
  lb.words[0] = w;
  lb.words[0].op = 0x04;
  uint8_t out[16];
  CHECK(pack_load_store_bundle(lb, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  CHECK(read_bits(out, 0, 4) == 5 && read_bits(out, 4, 4) == 8 && read_bits(out, 8, 60) == pack_load_store(lb.words[0]).value_or(0));
  CHECK(read_bits(out, 68, 60) == kLoadStoreNop);
  LoadStoreBundle back_bundle;
  CHECK(unpack_load_store_bundle(ArrayView<const uint8_t>(out, 16), &back_bundle) == BundleError::None && back_bundle == lb);
  CHECK(unpack_load_store_bundle(ArrayView<const uint8_t>(out, 15), &back_bundle) == BundleError::Truncated);
  uint32_t ok = 0;
  for (uint32_t bit = 0; bit < 128; ++bit) {
    uint8_t f[16];
    memcpy(f, out, 16);
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    LoadStoreBundle fb;
    if (unpack_load_store_bundle(ArrayView<const uint8_t>(f, 16), &fb) != BundleError::None) continue;
    ++ok;
    uint8_t again[16];
    CHECK(pack_load_store_bundle(fb, ArrayView<uint8_t>(again, 16)) == BundleError::None && memcmp(again, f, 16) == 0);
  }
  CHECK(ok > 64);
}

// ---- texture

void test_texture() {
  TextureWord t;
  t.tag = 3;
  t.next_tag = 5;
  t.op = tex_op::kNormal;
  t.mode = 5;
  t.exec = 2;
  t.format = 3;
  t.in_reg_select = true;
  t.in_reg_swizzle = 0x1B;
  t.unknown_35 = 2;
  t.sampler_type = 3;
  t.out_reg_select = true;
  t.mask = 0x9;
  t.outmod = 1;
  t.swizzle = 0x4E;
  t.out_of_order = 0xA;
  t.unknown_60 = 0x5C;
  CHECK(set_texel_offsets(t, 7, 0, 3));
  t.bias = 0x80;
  t.bias_int = -2;
  t.sampler_handle = 0xBEEF;
  t.texture_handle = 0x1234;
  uint8_t out[16];
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  CHECK(read_bits(out, 0, 4) == 3 && read_bits(out, 4, 4) == 5 && read_bits(out, 8, 4) == 1 && read_bits(out, 12, 4) == 5 && read_bits(out, 16, 2) == 2);
  CHECK(read_bits(out, 18, 2) == 3 && read_bits(out, 20, 4) == 0 && read_bits(out, 24, 1) == 1 && read_bits(out, 25, 1) == 1 && read_bits(out, 26, 1) == 0);
  CHECK(read_bits(out, 27, 8) == 0x1B && read_bits(out, 35, 2) == 2 && read_bits(out, 37, 1) == 1 && read_bits(out, 38, 2) == 3);
  CHECK(read_bits(out, 40, 1) == 1 && read_bits(out, 41, 1) == 0 && read_bits(out, 42, 4) == 9 && read_bits(out, 46, 2) == 1 && read_bits(out, 48, 8) == 0x4E);
  CHECK(read_bits(out, 56, 4) == 0xA && read_bits(out, 60, 8) == 0x5C && read_bits(out, 68, 4) == 7 && read_bits(out, 72, 4) == 0 && read_bits(out, 76, 4) == 3);
  CHECK(read_bits(out, 80, 8) == 0x80 && read_bits(out, 88, 8) == 0xFE && read_bits(out, 96, 16) == 0xBEEF && read_bits(out, 112, 16) == 0x1234);
  TextureWord back;
  CHECK(unpack_texture(ArrayView<const uint8_t>(out, 16), &back) == BundleError::None && back == t);

  // Offsets: 0 to 7 for filtered sampling, -8 to 7 for fetches.
  CHECK(!set_texel_offsets(t, -1, 0, 0) && !set_texel_offsets(t, 8, 0, 0));
  TextureWord f = t;
  f.op = tex_op::kFetch;
  CHECK(set_texel_offsets(f, -8, -1, 7) && f.offset == (0x8 | 0xF << 4 | 7 << 8));
  CHECK(pack_texture(f, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  t.offset = 0x008;   // x = -8 on filtered sampling
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  // Register forms: offset bit 79 zero, LOD selector with bias_int zero, handles in their low byte with bits 7:5 zero.
  t.offset_register = true;
  t.offset = 0x7FF;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  t.offset = 0x800;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  t.offset = 0;
  t.lod_register = true;
  t.bias = pack_register_selector(RegisterSelector{true, true, false, 3});
  CHECK(t.bias == (1 | 2 | 3 << 3));
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);   // bias_int not zero
  t.bias_int = 0;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  t.bias = 0x20;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  t.bias = 0;
  t.sampler_register = true;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);   // 0xBEEF is no selector
  t.sampler_handle = 0x1F;
  t.texture_register = true;
  t.texture_handle = 0x0100;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  t.texture_handle = 0x0004;
  CHECK(pack_texture(t, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  // Field values the document does not list.
  for (uint32_t mode : {0u, 2u, 3u, 4u, 7u, 12u, 15u}) {
    TextureWord bad = t;
    bad.mode = static_cast<uint8_t>(mode);
    CHECK(pack_texture(bad, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  }
  TextureWord der = t;
  der.op = tex_op::kDerivative;
  der.mode = 1;
  CHECK(pack_texture(der, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  der.mode = 2;
  CHECK(pack_texture(der, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  TextureWord bad = t;
  bad.op = 3;
  CHECK(pack_texture(bad, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  bad = t;
  bad.exec = 0;
  CHECK(pack_texture(bad, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);
  bad = t;
  bad.tag = 5;
  CHECK(pack_texture(bad, ArrayView<uint8_t>(out, 16)) == BundleError::BadWord);

  // The barrier word: bits 13:8 = 11, 16 and 17 set, out_of_order, nothing else.
  const TextureWord bw = barrier_word(8, 6);
  CHECK(pack_texture(bw, ArrayView<uint8_t>(out, 16)) == BundleError::None);
  CHECK(read_bits(out, 0, 4) == 4 && read_bits(out, 4, 4) == 8 && read_bits(out, 8, 6) == 11 && read_bits(out, 14, 2) == 0 && read_bits(out, 16, 2) == 3);
  CHECK(read_bits(out, 18, 38) == 0 && read_bits(out, 56, 4) == 6 && read_bits(out, 60, 64) == 0 && read_bits(out, 124, 4) == 0);
  CHECK(unpack_texture(ArrayView<const uint8_t>(out, 16), &back) == BundleError::None && back == bw);
  for (uint32_t bit = 0; bit < 128; ++bit) {
    if (bit >= 4 && bit < 8) continue;          // next tag
    if (bit >= 56 && bit < 60) continue;        // out_of_order
    uint8_t fb[16];
    memcpy(fb, out, 16);
    fb[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    TextureWord r;
    const BundleError e = unpack_texture(ArrayView<const uint8_t>(fb, 16), &r);
    // Any other bit makes it not a barrier word (or a different op that may be valid on its own); a still-barrier word is refused.
    if (e == BundleError::None) CHECK(r.op != tex_op::kBarrier);
  }
  CHECK(unpack_texture(ArrayView<const uint8_t>(out, 8), &back) == BundleError::Truncated);
}

// ---- programs

Bundle alu_bundle(uint8_t op, bool writeout = false) {
  Bundle b;
  b.kind = BundleKind::Alu;
  b.alu.present[kVmul] = true;
  b.alu.vector[kVmul].op = op;
  b.alu.writeout = writeout;
  return b;
}

void test_program(drivertest::DmaArena& arena) {
  Bundle bundles[4];
  bundles[0] = alu_bundle(kFmul);
  bundles[1].kind = BundleKind::LoadStore;
  bundles[2].kind = BundleKind::Texture;
  bundles[3] = alu_bundle(kFmul, true);
  bundles[3].alu.has_branch = true;
  bundles[3].alu.branch = writeout_branch(13);
  bundles[3].alu.has_constants = true;
  bundles[3].alu.constants[1] = 0x12345678;
  List<uint8_t> bytes(arena);
  MidgardProgramResult r = layout_program(ArrayView<const Bundle>(bundles, 4), bytes);
  CHECK(r.status == MidgardProgramStatus::Ok && r.first_tag == 8);
  // 16 + 16 + 16 + 32 bytes of bundles, then 16 zeros.
  CHECK(bytes.count() == 80 + kTrailingZeros);
  CHECK((bytes[0] & 15) == 8 && (bytes[0] >> 4) == 5 && (bytes[16] & 15) == 5 && (bytes[16] >> 4) == 3 && (bytes[32] & 15) == 3 && (bytes[32] >> 4) == 13);
  CHECK((bytes[48] & 15) == 13 && (bytes[48] >> 4) == kBreakTag);
  for (uint64_t i = 80; i < bytes.count(); ++i) CHECK(bytes[i] == 0);

  List<Bundle> decoded(arena);
  r = decode_program(bytes.view(), decoded);
  CHECK(r.status == MidgardProgramStatus::Ok && r.first_tag == 8 && decoded.count() == 4);
  CHECK(decoded.count() == 4 && decoded[3].kind == BundleKind::Alu && decoded[3].alu.constants[1] == 0x12345678 && decoded[3].alu.branch.op == branch_op::kWriteout);
  CHECK(decoded.count() == 4 && decoded[1].kind == BundleKind::LoadStore && decoded[2].kind == BundleKind::Texture);

  // Each truncation is refused.
  for (uint64_t cut = 0; cut < 64; ++cut) {
    r = decode_program(bytes.view().first(cut), decoded);
    CHECK(r.status != MidgardProgramStatus::Ok);
  }
  CHECK(decode_program(ArrayView<const uint8_t>(), decoded).status == MidgardProgramStatus::Empty);
  // A wrong next tag, a missing break, non-zero bytes after the break.
  List<uint8_t> bad(arena);
  CHECK(bad.append(bytes.view()));
  bad[0] = static_cast<uint8_t>((bad[0] & 15) | 2 << 4);   // announces a texture bundle; a load/store bundle follows
  CHECK(decode_program(bad.view(), decoded).status == MidgardProgramStatus::NextTagMismatch);
  bad[0] = bytes[0];
  bad[48] = static_cast<uint8_t>((bad[48] & 15) | 8 << 4);
  CHECK(decode_program(bad.view().first(80), decoded).status == MidgardProgramStatus::NoBreak);
  CHECK(decode_program(bad.view(), decoded).status == MidgardProgramStatus::NextTagMismatch);   // the zeros are no bundle
  bad[48] = bytes[48];
  bad[90] = 1;
  r = decode_program(bad.view(), decoded);
  CHECK(r.status == MidgardProgramStatus::NonZeroTail && r.offset == 90);
  bad[90] = 0;
  bad[0] = static_cast<uint8_t>((bad[0] & 0xF0) | 6);
  r = decode_program(bad.view(), decoded);
  CHECK(r.status == MidgardProgramStatus::BadBundle && r.bundle == BundleError::BadTag && r.offset == 0);
  bad[0] = bytes[0];
  bad[24] = static_cast<uint8_t>(bad[24] & 0x0F);
  bad[25] = static_cast<uint8_t>(bad[25] & 0xF0);   // word 1 opcode (bits 75:68) = 0, not in the table
  r = decode_program(bad.view(), decoded);
  CHECK(r.status == MidgardProgramStatus::BadBundle && r.bundle == BundleError::BadWord && r.offset == 16);

  CHECK(layout_program(ArrayView<const Bundle>(), bytes).status == MidgardProgramStatus::Empty);
  Bundle invalid = alu_bundle(0);
  r = layout_program(ArrayView<const Bundle>(&invalid, 1), bytes);
  CHECK(r.status == MidgardProgramStatus::BadBundle && r.bundle == BundleError::BadWord);

  CHECK(shader_pointer(0x10000, 8).value_or(0) == 0x10008);
  CHECK(!shader_pointer(0x10008, 8).has_value() && !shader_pointer(0x10000, 1).has_value() && !shader_pointer(0x10000, 6).has_value());

  // Random programs round trip.
  for (uint32_t n = 0; n < 300; ++n) {
    Bundle list[6];
    const uint32_t count = 1 + static_cast<uint32_t>(next_random() % 6);
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t k = next_random() % 3;
      if (k == 0) {
        list[i].kind = BundleKind::Alu;
        list[i].alu = random_alu(true);
      } else if (k == 1) {
        list[i].kind = BundleKind::LoadStore;
        list[i].load_store.words[0].reg = static_cast<uint8_t>(next_random() & 31);
      } else {
        list[i].kind = BundleKind::Texture;
        list[i].texture.out_of_order = static_cast<uint8_t>(next_random() & 15);
      }
    }
    r = layout_program(ArrayView<const Bundle>(list, count), bytes);
    if (r.status != MidgardProgramStatus::Ok) {
      CHECK(r.status == MidgardProgramStatus::BadBundle && r.bundle == BundleError::TooLarge);
      continue;
    }
    r = decode_program(bytes.view(), decoded);
    CHECK(r.status == MidgardProgramStatus::Ok && decoded.count() == count);
    List<uint8_t> again(arena);
    CHECK(layout_program(decoded.view(), again).status == MidgardProgramStatus::Ok && again.count() == bytes.count());
    bool same = again.count() == bytes.count();
    for (uint64_t i = 0; same && i < bytes.count(); ++i) same = again[i] == bytes[i];
    CHECK(same);
  }
}

}  // namespace

int main() {
  test_fields();
  test_immediates();
  test_branches();
  test_alu_layout();
  test_alu_random();
  test_load_store();
  test_texture();
  drivertest::DmaArena arena(16u << 20);
  test_program(arena);
  if (g_failed != 0) {
    printf("MaliIsaMidgardBundleTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaMidgardBundleTest: all passed\n");
  return 0;
}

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

// The PP instruction set of the Mali Utgard unit (docs/Hardware/Arm/MaliUtgard.md 11.4, MaliUtgard.ShaderIsa.md): the generated layouts against bit
// positions typed in from the document, three instructions encoded by hand (a field crossing a word boundary, the constants), encode/decode as exact
// inverses over random instructions and random words, the decode errors, the branch and discard fields, program linking, and check_pp_program on
// every rule, every truncation and every single-bit flip of a valid seven-instruction program.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpIsa.hpp"

using namespace hardware::mali_utgard;
using namespace hardware::mali_utgard::pp_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x2545F4914F6CDD1Dull;
uint32_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}

template <class F>
bool layout_is(F field, uint32_t bit, uint32_t width) {
  const FieldLayout l = layout_of(field);
  return l.bit == bit && l.width == width;
}

std::vector<uint32_t> encoded(const PpInstruction& i) {
  std::vector<uint32_t> words(i.words());
  CHECK(i.encode(ArrayView<uint32_t>(words.data(), words.size())));
  return words;
}

// --- The layouts: bit positions of ShaderIsa.md, typed in here.

void test_layout() {
  const uint32_t sizes[] = {34, 62, 41, 43, 30, 44, 31, 30, 41, 73, 64, 64};
  for (uint32_t s = 0; s < kSlotCount; ++s) CHECK(kSlotBits[s] == sizes[s]);
  CHECK(kPpMaxInstructionWords == 19);
  CHECK(layout_is(Ctrl::Field::Count, 0, 5) && layout_is(Ctrl::Field::Stop, 5, 1) && layout_is(Ctrl::Field::Sync, 6, 1));
  CHECK(layout_is(Ctrl::Field::Fields, 7, 12) && layout_is(Ctrl::Field::NextCount, 19, 6) && layout_is(Ctrl::Field::Prefetch, 25, 1));
  CHECK(layout_is(Ctrl::Field::Unknown, 26, 6));
  CHECK(layout_is(VaryingImm::Field::Perspective, 0, 2) && layout_is(VaryingImm::Field::SourceType, 2, 2) && layout_is(VaryingImm::Field::Alignment, 5, 2));
  CHECK(layout_is(VaryingImm::Field::OffsetVector, 10, 4) && layout_is(VaryingImm::Field::OffsetScalar, 16, 2) && layout_is(VaryingImm::Field::Index, 18, 6));
  CHECK(layout_is(VaryingImm::Field::Dest, 24, 4) && layout_is(VaryingImm::Field::Mask, 28, 4) && layout_is(VaryingImm::Field::Unknown3, 32, 2));
  CHECK(layout_is(VaryingReg::Field::Normalize, 6, 1) && layout_is(VaryingReg::Field::Source, 10, 4) && layout_is(VaryingReg::Field::Negate, 14, 1));
  CHECK(layout_is(VaryingReg::Field::Absolute, 15, 1) && layout_is(VaryingReg::Field::Swizzle, 16, 8));
  CHECK(layout_is(Sampler::Field::LodBias, 0, 6) && layout_is(Sampler::Field::IndexOffset, 6, 6) && layout_is(Sampler::Field::ExplicitLod, 17, 1));
  CHECK(layout_is(Sampler::Field::LodBiasEn, 18, 1) && layout_is(Sampler::Field::Type, 24, 5) && layout_is(Sampler::Field::OffsetEn, 29, 1));
  CHECK(layout_is(Sampler::Field::Index, 30, 12) && layout_is(Sampler::Field::Unknown2, 42, 20));
  CHECK(layout_is(Uniform::Field::Source, 0, 2) && layout_is(Uniform::Field::Alignment, 10, 2) && layout_is(Uniform::Field::OffsetReg, 18, 6));
  CHECK(layout_is(Uniform::Field::OffsetEn, 24, 1) && layout_is(Uniform::Field::Index, 25, 16));
  CHECK(layout_is(Vec4Mul::Field::Arg0Source, 0, 4) && layout_is(Vec4Mul::Field::Arg0Swizzle, 4, 8) && layout_is(Vec4Mul::Field::Arg1Source, 14, 4));
  CHECK(layout_is(Vec4Mul::Field::Dest, 28, 4) && layout_is(Vec4Mul::Field::Mask, 32, 4) && layout_is(Vec4Mul::Field::DestModifier, 36, 2));
  CHECK(layout_is(Vec4Mul::Field::Op, 38, 5) && layout_is(Vec4Acc::Field::Op, 38, 5) && layout_is(Vec4Acc::Field::MulIn, 43, 1));
  CHECK(layout_is(FloatMul::Field::Arg1Source, 8, 6) && layout_is(FloatMul::Field::Dest, 16, 6) && layout_is(FloatMul::Field::OutputEn, 22, 1));
  CHECK(layout_is(FloatMul::Field::Op, 25, 5) && layout_is(FloatAcc::Field::Op, 25, 5) && layout_is(FloatAcc::Field::MulIn, 30, 1));
  CHECK(layout_is(TempWrite::Field::Dest, 0, 2) && layout_is(TempWrite::Field::Source, 4, 6) && layout_is(TempWrite::Field::Index, 25, 16));
  CHECK(layout_is(FbRead::Field::Source, 0, 1) && layout_is(FbRead::Field::Unknown0, 1, 5) && layout_is(FbRead::Field::Dest, 6, 4));
  CHECK(layout_is(FbRead::Field::Unknown1, 10, 31));
  CHECK(layout_is(CombineScalar::Field::Op, 2, 4) && layout_is(CombineScalar::Field::Arg1Src, 8, 6) && layout_is(CombineScalar::Field::Arg0Src, 16, 6));
  CHECK(layout_is(CombineScalar::Field::DestModifier, 22, 2) && layout_is(CombineScalar::Field::Dest, 24, 6));
  CHECK(layout_is(CombineVector::Field::Arg1Swizzle, 2, 8) && layout_is(CombineVector::Field::Arg1Source, 10, 4) && layout_is(CombineVector::Field::Mask, 22, 4));
  CHECK(layout_is(CombineVector::Field::Dest, 26, 4));
  CHECK(layout_is(Branch::Field::Arg1Source, 4, 6) && layout_is(Branch::Field::Arg0Source, 10, 6) && layout_is(Branch::Field::CondGt, 16, 1));
  CHECK(layout_is(Branch::Field::CondLt, 18, 1) && layout_is(Branch::Field::Target, 41, 27) && layout_is(Branch::Field::NextCount, 68, 5));
  CHECK(layout_of(Branch::Field::Target).is_signed && !layout_of(Branch::Field::NextCount).is_signed);
  CHECK(kDiscardWord0 == 0x007F0003u && kDiscardWord1 == 0 && kDiscardWord2 == 0);
  CHECK(slot_of(VaryingReg::Field::Dest) == static_cast<uint32_t>(Slot::Varying) && slot_of(Discard::Field::Word0) == static_cast<uint32_t>(Slot::Branch));
  CHECK(slot_of(FbRead::Field::Dest) == static_cast<uint32_t>(Slot::TempWrite) && slot_of(Ctrl::Field::Stop) == kControl);
}

// --- Encodings worked out by hand from the tables.

void test_hand_encoding() {
  // $2 = $1.xyzw through the vec4 multiplier: arg0 1, swizzle 0xE4 (bits 4-11), dest 2 (28-31), mask 0xF (32-35), op 31 (38-42); 43 bits: 3 words.
  PpInstruction mov;
  bool ok = mov.set(Vec4Mul::Field::Op, vec4_mul_op::kMov);
  ok &= mov.set(Vec4Mul::Field::Arg0Source, 1) && mov.set(Vec4Mul::Field::Arg0Swizzle, 0xE4) && mov.set(Vec4Mul::Field::Dest, 2) && mov.set(Vec4Mul::Field::Mask, 0xF);
  ok &= mov.set(Ctrl::Field::Stop, 1);
  CHECK(ok);
  CHECK(mov.present() == 1u << 3 && mov.field_bits() == 43 && mov.words() == 3);
  std::vector<uint32_t> w = encoded(mov);
  CHECK(w.size() == 3 && w[0] == 0x00000423u && w[1] == 0x20000E41u && w[2] == 0x000007CFu);

  // The varying field (34 bits) first, then the same multiplier from bit 34: across the second and third payload words. 77 bits: 4 words.
  PpInstruction load = mov;
  ok = load.set(Ctrl::Field::Stop, 0);
  ok &= load.set(VaryingImm::Field::Alignment, 2) && load.set(VaryingImm::Field::OffsetVector, kPpVaryingNoOffset) && load.set(VaryingImm::Field::Dest, 1) &&
        load.set(VaryingImm::Field::Mask, 0xF);
  CHECK(ok);
  w = encoded(load);
  CHECK(w.size() == 4 && w[0] == 0x00000484u && w[1] == 0xF1003C40u && w[2] == 0x80003904u && w[3] == 0x00001F3Cu);

  // Constant 0 alone: four float16 values in order, 64 bits.
  PpInstruction constant;
  const uint16_t halves[4] = {0x3C00, 0x4000, 0xBC00, 0x0000};
  CHECK(constant.set_constant(0, ArrayView<const uint16_t>(halves)));
  w = encoded(constant);
  CHECK(w.size() == 3 && w[0] == 0x00020003u && w[1] == 0x40003C00u && w[2] == 0x0000BC00u);
  CHECK(constant.constant(0, 2) == 0xBC00 && constant.constant(1, 0) == 0 && constant.constant(2, 0) == 0);
  const uint16_t five[5] = {};
  CHECK(!constant.set_constant(0, ArrayView<const uint16_t>(five)) && !constant.set_constant(2, ArrayView<const uint16_t>(halves)));
  CHECK(pp_first_instruction_words(ArrayView<const uint32_t>(w.data(), w.size())) == 3 && pp_first_instruction_words({}) == 0);

  // Every field at once: 557 bits, 19 words.
  PpInstruction full;
  for (uint32_t s = 0; s < kSlotCount; ++s) full.add(static_cast<Slot>(s));
  CHECK(full.words() == kPpMaxInstructionWords && full.get(Sampler::Field::Unknown2) == kPpSamplerUnknown2 && full.get(TempWrite::Field::Dest) == 3);
  full.remove(Slot::Sampler);
  CHECK(!full.has(Slot::Sampler) && full.get(Sampler::Field::Unknown2) == 0);
  // Too-wide values change nothing.
  PpInstruction before = mov;
  CHECK(!mov.set(Vec4Mul::Field::Op, 32) && !mov.set(Ctrl::Field::NextCount, 64) && !mov.set(Branch::Field::Target, 1u << 27));
  CHECK(mov == before);
  // Setting a field of an absent slot adds it, even to 0; remove() takes it away again.
  CHECK(mov.set(VaryingImm::Field::Dest, 0) && mov.has(Slot::Varying) && mov.words() == 4 && !(mov == before));
  mov.remove(Slot::Varying);
  CHECK(mov == before);
  std::vector<uint32_t> small(2);
  CHECK(!before.encode(ArrayView<uint32_t>(small.data(), small.size())));
}

// --- Round trips and decode errors.

void test_round_trips() {
  for (uint32_t round = 0; round < 3000; ++round) {
    PpInstruction i;
    const uint32_t present = next_random() & 0xFFF;
    std::vector<uint32_t> raw;
    for (uint32_t s = 0; s < kSlotCount; ++s) {
      if (!(present >> s & 1u)) continue;
      i.add(static_cast<Slot>(s));
    }
    // Random contents through the widest forms: every bit of every slot is reachable through one of them.
    if (i.has(Slot::Varying)) CHECK(i.set(VaryingImm::Field::Perspective, next_random() & 3) && i.set(VaryingImm::Field::Index, next_random() & 63) &&
                                    i.set(VaryingImm::Field::Unknown3, next_random() & 3) && i.set(VaryingImm::Field::Mask, next_random() & 15));
    if (i.has(Slot::Sampler)) CHECK(i.set(Sampler::Field::Index, next_random() & 0xFFF) && i.set(Sampler::Field::Unknown2, next_random() & 0xFFFFF));
    if (i.has(Slot::Uniform)) CHECK(i.set(Uniform::Field::Index, next_random() & 0xFFFF) && i.set(Uniform::Field::Unknown0, next_random() & 0xFF));
    if (i.has(Slot::Vec4Mul)) CHECK(i.set(Vec4Mul::Field::Op, next_random() & 31) && i.set(Vec4Mul::Field::Arg1Swizzle, next_random() & 0xFF));
    if (i.has(Slot::FloatMul)) CHECK(i.set(FloatMul::Field::Op, next_random() & 31) && i.set(FloatMul::Field::Arg0Source, next_random() & 63));
    if (i.has(Slot::Vec4Acc)) CHECK(i.set(Vec4Acc::Field::MulIn, next_random() & 1) && i.set(Vec4Acc::Field::Dest, next_random() & 15));
    if (i.has(Slot::FloatAcc)) CHECK(i.set(FloatAcc::Field::MulIn, next_random() & 1) && i.set(FloatAcc::Field::Arg1Source, next_random() & 63));
    if (i.has(Slot::Combine)) CHECK(i.set(CombineScalar::Field::Dest, next_random() & 63) && i.set(CombineScalar::Field::Op, next_random() & 15));
    if (i.has(Slot::TempWrite)) CHECK(i.set(FbRead::Field::Unknown1, next_random() & 0x7FFFFFFF));
    if (i.has(Slot::Branch)) CHECK(i.set(Discard::Field::Word0, next_random()) && i.set(Discard::Field::Word1, next_random()) &&
                                   i.set(Discard::Field::Word2, next_random() & 0x1FF));
    if (i.has(Slot::Vec4Const0)) {
      const uint16_t h[4] = {static_cast<uint16_t>(next_random()), static_cast<uint16_t>(next_random()), static_cast<uint16_t>(next_random()),
                             static_cast<uint16_t>(next_random())};
      CHECK(i.set_constant(0, ArrayView<const uint16_t>(h)));
    }
    if (i.has(Slot::Vec4Const1)) {
      const uint16_t h[2] = {static_cast<uint16_t>(next_random()), static_cast<uint16_t>(next_random())};
      CHECK(i.set_constant(1, ArrayView<const uint16_t>(h)));
    }
    CHECK(i.set(Ctrl::Field::Stop, next_random() & 1) && i.set(Ctrl::Field::NextCount, next_random() & 63) && i.set(Ctrl::Field::Unknown, next_random() & 63));
    const std::vector<uint32_t> words = encoded(i);
    PpInstruction back;
    CHECK(PpInstruction::decode(ArrayView<const uint32_t>(words.data(), words.size()), &back) == PpDecodeError::None);
    CHECK(back.present() == present && back.words() == words.size());
    CHECK(encoded(back) == words);
  }
  // Random words: whatever decodes encodes back to the same words.
  uint32_t decoded = 0;
  for (uint32_t round = 0; round < 20000; ++round) {
    std::vector<uint32_t> words(kPpMaxInstructionWords);
    for (uint32_t& w : words) w = next_random() ^ (next_random() << 16);
    // Make the count agree with the fields often enough.
    if (round & 1) {
      PpInstruction shape;
      const uint32_t fields = words[0] >> 7 & 0xFFF;
      for (uint32_t s = 0; s < kSlotCount; ++s)
        if (fields >> s & 1u) shape.add(static_cast<Slot>(s));
      words[0] = (words[0] & ~0x1Fu) | shape.words();
      const uint32_t bits = shape.field_bits();
      if (bits % 32 != 0) words[bits / 32 + 1] &= (1u << (bits % 32)) - 1;   // clear the padding
    }
    PpInstruction i;
    if (PpInstruction::decode(ArrayView<const uint32_t>(words.data(), words.size()), &i) != PpDecodeError::None) continue;
    ++decoded;
    const std::vector<uint32_t> again = encoded(i);
    CHECK(std::vector<uint32_t>(words.begin(), words.begin() + again.size()) == again);
  }
  CHECK(decoded > 9000);

  // The decode errors.
  PpInstruction i;
  CHECK(PpInstruction::decode({}, &i) == PpDecodeError::Truncated);
  PpInstruction mov;
  CHECK(mov.set(Vec4Mul::Field::Op, vec4_mul_op::kMov));
  std::vector<uint32_t> w = encoded(mov);
  CHECK(PpInstruction::decode(ArrayView<const uint32_t>(w.data(), 2), &i) == PpDecodeError::Truncated);
  std::vector<uint32_t> bad = w;
  bad[0] += 1;   // count 4 for 43 bits
  CHECK(PpInstruction::decode(ArrayView<const uint32_t>(bad.data(), bad.size()), &i) == PpDecodeError::Count);
  bad = w;
  bad[0] |= 1u << 7;   // the varying field claimed without its words
  CHECK(PpInstruction::decode(ArrayView<const uint32_t>(bad.data(), bad.size()), &i) == PpDecodeError::Count);
  bad = w;
  bad[2] |= 1u << 11;   // bit 43 of the payload: padding
  CHECK(PpInstruction::decode(ArrayView<const uint32_t>(bad.data(), bad.size()), &i) == PpDecodeError::Padding);
  bad[0] = 0;   // count 0
  CHECK(PpInstruction::decode(ArrayView<const uint32_t>(bad.data(), bad.size()), &i) == PpDecodeError::Count);
}

// --- Branch, discard and the forms.

void test_branch_and_forms() {
  PpInstruction b;
  CHECK(b.set_branch(-5, 7, 4, 9, true, false, true));
  CHECK(b.branch_target() == -5 && b.get(Branch::Field::Target) == (1u << 27) - 5 && b.get(Branch::Field::NextCount) == 7);
  CHECK(b.get(Branch::Field::Arg0Source) == 4 && b.get(Branch::Field::Arg1Source) == 9 && b.get(Branch::Field::CondLt) && !b.get(Branch::Field::CondEq));
  CHECK(!b.is_discard());
  CHECK(b.set_branch(kPpBranchTargetMax, 31, 0, 0, false, false, false) && b.branch_target() == kPpBranchTargetMax);
  CHECK(b.set_branch(kPpBranchTargetMin, 1, 0, 0, false, false, false) && b.branch_target() == kPpBranchTargetMin);
  CHECK(!b.set_branch(kPpBranchTargetMax + 1, 1, 0, 0, true, true, true) && !b.set_branch(kPpBranchTargetMin - 1, 1, 0, 0, true, true, true));
  CHECK(!b.set_branch(0, 32, 0, 0, true, true, true) && !b.set_branch(0, 1, 64, 0, true, true, true));
  CHECK(b.branch_target() == kPpBranchTargetMin);   // unchanged by the refusals
  CHECK(b.set_unconditional_branch(12, 3) && b.get(Branch::Field::CondGt) && b.get(Branch::Field::CondEq) && b.get(Branch::Field::CondLt));
  b.set_discard();
  CHECK(b.is_discard() && b.get(Branch::Field::Target) == 0);
  // The discard's encoding: 73 bits, the first word 0x007F0003.
  std::vector<uint32_t> w = encoded(b);
  CHECK(w.size() == 4 && w[0] == (4u | (1u << 9) << 7) && w[1] == 0x007F0003u && w[2] == 0 && w[3] == 0);

  PpInstruction v;
  CHECK(v.set(VaryingImm::Field::SourceType, 0) && v.set(VaryingImm::Field::Perspective, 3));
  CHECK(!v.varying_register_form() && v.varying_source() == pp_varying_source::kVaryingDivideW);
  CHECK(v.set(VaryingReg::Field::SourceType, 1));
  CHECK(v.varying_register_form());
  CHECK(v.set(VaryingImm::Field::SourceType, 2) && v.set(VaryingImm::Field::Perspective, 1) && v.varying_register_form());   // 9: cube from a register
  CHECK(v.set(VaryingImm::Field::Perspective, 0) && !v.varying_register_form());                                          // 8: cube from a varying
  PpInstruction t;
  t.add(Slot::TempWrite);
  CHECK(!t.is_framebuffer_read());
  CHECK(t.set(FbRead::Field::Unknown0, kPpFramebufferReadMarker) && t.is_framebuffer_read());
  PpInstruction c;
  CHECK(c.set(CombineScalar::Field::DestVec, 1) && !c.combine_vector_form() && c.set(CombineScalar::Field::SrcVec, 1) && c.combine_vector_form());
}

// --- Programs.

struct Program {
  std::vector<PpInstruction> code;
  std::vector<uint32_t> branch_to;
  std::vector<uint32_t> words() {
    CHECK(link_pp_program(ArrayView<PpInstruction>(code.data(), code.size()), ArrayView<const uint32_t>(branch_to.data(), branch_to.size())));
    std::vector<uint32_t> out(pp_program_words(ArrayView<const PpInstruction>(code.data(), code.size())));
    CHECK(encode_pp_program(ArrayView<const PpInstruction>(code.data(), code.size()), ArrayView<uint32_t>(out.data(), out.size())));
    return out;
  }
};

// Seven instructions using every slot: a varying load; a texture load; a uniform load multiplied with the texture and added to constant 0; a scalar
// multiply feeding the scalar adder and a reciprocal; a conditional branch over the next instruction; a spill and a discard; a framebuffer read and a
// dFdx into $0, the last.
Program valid_program() {
  Program p;
  p.code.resize(7);
  bool ok = true;
  PpInstruction& v = p.code[0];
  ok &= v.set(VaryingImm::Field::Alignment, 2) && v.set(VaryingImm::Field::OffsetVector, kPpVaryingNoOffset) && v.set(VaryingImm::Field::Dest, 1) &&
        v.set(VaryingImm::Field::Mask, 0xF);
  PpInstruction& s = p.code[1];
  s.add(Slot::Sampler);
  ok &= s.set(Sampler::Field::Index, 0) && s.set(Ctrl::Field::Sync, 1);
  PpInstruction& u = p.code[2];
  ok &= u.set(Uniform::Field::Alignment, 2) && u.set(Uniform::Field::Index, 1);
  ok &= u.set(Vec4Mul::Field::Op, 0) && u.set(Vec4Mul::Field::Arg0Source, vec4_reg::kTexture) && u.set(Vec4Mul::Field::Arg1Source, vec4_reg::kUniform) &&
        u.set(Vec4Mul::Field::Arg0Swizzle, 0xE4) && u.set(Vec4Mul::Field::Arg1Swizzle, 0xE4) && u.set(Vec4Mul::Field::Dest, 2) && u.set(Vec4Mul::Field::Mask, 0xF);
  ok &= u.set(Vec4Acc::Field::Op, vec4_acc_op::kAdd) && u.set(Vec4Acc::Field::MulIn, 1) && u.set(Vec4Acc::Field::Arg1Source, vec4_reg::kConstant0) &&
        u.set(Vec4Acc::Field::Arg1Swizzle, 0xE4) && u.set(Vec4Acc::Field::Dest, 3) && u.set(Vec4Acc::Field::Mask, 0xF);
  const uint16_t half[4] = {0x3C00, 0x3C00, 0x3C00, 0x3C00};
  ok &= u.set_constant(0, ArrayView<const uint16_t>(half));
  PpInstruction& f = p.code[3];
  ok &= f.set(FloatMul::Field::Op, 0) && f.set(FloatMul::Field::Arg0Source, 4) && f.set(FloatMul::Field::Arg1Source, 5) && f.set(FloatMul::Field::OutputEn, 0);
  ok &= f.set(FloatAcc::Field::Op, float_acc_op::kAdd) && f.set(FloatAcc::Field::MulIn, 1) && f.set(FloatAcc::Field::Arg1Source, 8) &&
        f.set(FloatAcc::Field::Dest, 12) && f.set(FloatAcc::Field::OutputEn, 1);
  ok &= f.set(CombineScalar::Field::Op, combine_scalar_op::kRcp) && f.set(CombineScalar::Field::Arg0Src, 12) && f.set(CombineScalar::Field::Dest, 13);
  PpInstruction& b = p.code[4];
  ok &= b.set_branch(0, 0, 4, 5, true, false, false);   // target and next_count filled in by link_pp_program
  PpInstruction& d = p.code[5];
  d.add(Slot::TempWrite);
  ok &= d.set(TempWrite::Field::Source, 8) && d.set(TempWrite::Field::Alignment, 2) && d.set(TempWrite::Field::Index, 0xFFFF);
  d.set_discard();
  PpInstruction& e = p.code[6];
  e.add(Slot::TempWrite);
  ok &= e.set(FbRead::Field::Source, 1) && e.set(FbRead::Field::Unknown0, kPpFramebufferReadMarker) && e.set(FbRead::Field::Dest, 4) &&
        e.set(FbRead::Field::Unknown1, 2);
  ok &= e.set(Vec4Acc::Field::Op, vec4_acc_op::kDFdx) && e.set(Vec4Acc::Field::Arg0Source, 1) && e.set(Vec4Acc::Field::Arg0Swizzle, 0xE4) &&
        e.set(Vec4Acc::Field::Dest, 0) && e.set(Vec4Acc::Field::Mask, 0xF) && e.set(Ctrl::Field::Sync, 1);
  CHECK(ok);
  p.branch_to.assign(7, kPpNoBranch);
  p.branch_to[4] = 6;
  return p;
}

void expect(Program p, PpProgramError error, uint32_t index, int line) {
  const std::vector<uint32_t> words = p.words();
  PpProgramIssue issue;
  const bool ok = check_pp_program(ArrayView<const uint32_t>(words.data(), words.size()), &issue);
  if (ok != (error == PpProgramError::None) || issue.error != error || (error != PpProgramError::None && issue.index != index)) {
    printf("FAILED line %d: got %s at %u, expected %s at %u\n", line, pp_program_error_name(issue.error), issue.index, pp_program_error_name(error), index);
    ++g_failed;
  }
}

void expect_words(const std::vector<uint32_t>& words, PpProgramError error, uint32_t index, int line) {
  PpProgramIssue issue;
  const bool ok = check_pp_program(ArrayView<const uint32_t>(words.data(), words.size()), &issue);
  if (ok != (error == PpProgramError::None) || issue.error != error || (error != PpProgramError::None && issue.index != index)) {
    printf("FAILED line %d: got %s at %u, expected %s at %u\n", line, pp_program_error_name(issue.error), issue.index, pp_program_error_name(error), index);
    ++g_failed;
  }
}

void test_linking() {
  Program p = valid_program();
  const std::vector<uint32_t> words = p.words();
  // Offsets: each instruction's start from its length.
  uint32_t offsets[7] = {};
  for (uint32_t n = 1; n < 7; ++n) offsets[n] = offsets[n - 1] + p.code[n - 1].words();
  CHECK(words.size() == offsets[6] + p.code[6].words());
  for (uint32_t n = 0; n < 7; ++n) {
    const bool last = n == 6;
    CHECK(p.code[n].get(Ctrl::Field::Stop) == (last ? 1u : 0u));
    CHECK(p.code[n].get(Ctrl::Field::Prefetch) == (last ? 0u : 1u));
    CHECK(p.code[n].get(Ctrl::Field::NextCount) == (last ? 0u : p.code[n + 1].words()));
    CHECK((words[offsets[n]] & 0x1F) == p.code[n].words());
  }
  CHECK(p.code[4].branch_target() == static_cast<int32_t>(offsets[6] - offsets[4]) && p.code[4].get(Branch::Field::NextCount) == p.code[6].words());
  // A backward branch.
  Program back = valid_program();
  back.branch_to[4] = 1;
  (void)back.words();
  CHECK(back.code[4].branch_target() == static_cast<int32_t>(offsets[1]) - static_cast<int32_t>(offsets[4]));
  expect(back, PpProgramError::None, 0, __LINE__);
  // The refusals leave the program as it was.
  Program r = valid_program();
  const std::vector<PpInstruction> before = r.code;
  auto refused = [&r, &before](std::vector<uint32_t> targets) {
    const bool ok = link_pp_program(ArrayView<PpInstruction>(r.code.data(), r.code.size()), ArrayView<const uint32_t>(targets.data(), targets.size()));
    bool same = true;
    for (size_t n = 0; n < before.size(); ++n) same &= r.code[n] == before[n];
    return !ok && same;
  };
  std::vector<uint32_t> t(7, kPpNoBranch);
  t[4] = 7;
  CHECK(refused(t));   // outside the program
  t[4] = kPpNoBranch;
  t[3] = 0;
  CHECK(refused(t));   // no branch field
  t[3] = kPpNoBranch;
  t[5] = 0;
  CHECK(refused(t));   // a discard
  CHECK(refused(std::vector<uint32_t>(6, kPpNoBranch)));
  CHECK(!link_pp_program({}, {}));
  std::vector<uint32_t> small(words.size() - 1);
  CHECK(!encode_pp_program(ArrayView<const PpInstruction>(p.code.data(), p.code.size()), ArrayView<uint32_t>(small.data(), small.size())));
}

void test_program_rules() {
  expect(valid_program(), PpProgramError::None, 0, __LINE__);
  PpProgramIssue issue;
  CHECK(!check_pp_program({}, &issue) && issue.error == PpProgramError::Empty);
  Program p;
  // Sync.
  p = valid_program();
  CHECK(p.code[1].set(Ctrl::Field::Sync, 0));
  expect(p, PpProgramError::Sync, 1, __LINE__);
  p = valid_program();
  CHECK(p.code[6].set(Ctrl::Field::Sync, 0));
  expect(p, PpProgramError::Sync, 6, __LINE__);
  p = valid_program();
  CHECK(p.code[3].set(FloatAcc::Field::Op, float_acc_op::kDFdy));
  expect(p, PpProgramError::Sync, 3, __LINE__);
  // The control word.
  p = valid_program();
  CHECK(p.code[2].set(Ctrl::Field::Unknown, 1));
  expect(p, PpProgramError::ControlUnknown, 2, __LINE__);
  // Varying.
  p = valid_program();
  CHECK(p.code[0].set(VaryingImm::Field::Perspective, 1));
  expect(p, PpProgramError::UnknownSource, 0, __LINE__);
  CHECK(p.code[0].set(VaryingImm::Field::Perspective, 2));
  expect(p, PpProgramError::None, 0, __LINE__);
  CHECK(p.code[0].set(VaryingImm::Field::SourceType, 3) && p.code[0].set(VaryingImm::Field::Perspective, 3));
  expect(p, PpProgramError::UnknownSource, 0, __LINE__);
  CHECK(p.code[0].set(VaryingImm::Field::Perspective, 1));   // 13: gl_FrontFacing
  expect(p, PpProgramError::None, 0, __LINE__);
  p = valid_program();
  CHECK(p.code[0].set(VaryingImm::Field::Unknown3, 1));
  expect(p, PpProgramError::UnknownField, 0, __LINE__);
  p = valid_program();
  CHECK(p.code[0].set(VaryingImm::Field::OffsetVector, vec4_reg::kConstant1));
  expect(p, PpProgramError::MissingConstant, 0, __LINE__);
  p = valid_program();
  CHECK(p.code[0].set(VaryingReg::Field::SourceType, 1) && p.code[0].set(VaryingReg::Field::Source, 2) && p.code[0].set(VaryingReg::Field::Swizzle, 0xE4));
  expect(p, PpProgramError::None, 0, __LINE__);
  CHECK(p.code[0].set(VaryingReg::Field::Source, vec4_reg::kConstant0));
  expect(p, PpProgramError::MissingConstant, 0, __LINE__);
  CHECK(p.code[0].set(VaryingReg::Field::Source, 2) && p.code[0].set(VaryingReg::Field::Unknown2, 2));
  expect(p, PpProgramError::UnknownField, 0, __LINE__);
  // Sampler.
  p = valid_program();
  CHECK(p.code[1].set(Sampler::Field::Unknown2, kPpSamplerUnknown2 | 2));   // bit 43: ignore texture unit output
  expect(p, PpProgramError::SamplerPrefetch, 1, __LINE__);
  CHECK(p.code[1].set(Sampler::Field::Unknown2, kPpSamplerUnknown2 & ~1u));   // bit 42 clear
  expect(p, PpProgramError::SamplerPrefetch, 1, __LINE__);
  p = valid_program();
  CHECK(p.code[1].set(Sampler::Field::Type, 1));
  expect(p, PpProgramError::UnknownOpcode, 1, __LINE__);
  CHECK(p.code[1].set(Sampler::Field::Type, sampler_type::kCube));
  expect(p, PpProgramError::None, 0, __LINE__);
  CHECK(p.code[1].set(Sampler::Field::Unknown1, 4));
  expect(p, PpProgramError::UnknownField, 1, __LINE__);
  p = valid_program();
  CHECK(p.code[1].set(Sampler::Field::LodBiasEn, 1) && p.code[1].set(Sampler::Field::LodBias, 4 * vec4_reg::kConstant1 + 2));
  expect(p, PpProgramError::MissingConstant, 1, __LINE__);
  CHECK(p.code[1].set(Sampler::Field::LodBias, 6));
  expect(p, PpProgramError::None, 0, __LINE__);
  // Uniform.
  p = valid_program();
  CHECK(p.code[2].set(Uniform::Field::Source, 1));
  expect(p, PpProgramError::UnknownOpcode, 2, __LINE__);
  CHECK(p.code[2].set(Uniform::Field::Source, uniform_src::kTemporary) && p.code[2].set(Uniform::Field::Alignment, 3));
  expect(p, PpProgramError::UnknownOpcode, 2, __LINE__);
  CHECK(p.code[2].set(Uniform::Field::Alignment, 2) && p.code[2].set(Uniform::Field::OffsetEn, 1) && p.code[2].set(Uniform::Field::OffsetReg, 49));
  expect(p, PpProgramError::None, 0, __LINE__);   // 49 is constant 0's y, and constant 0 is in instruction 2
  CHECK(p.code[2].set(Uniform::Field::OffsetReg, 53));
  expect(p, PpProgramError::MissingConstant, 2, __LINE__);
  CHECK(p.code[2].set(Uniform::Field::OffsetReg, 1) && p.code[2].set(Uniform::Field::Unknown1, 1));
  expect(p, PpProgramError::UnknownField, 2, __LINE__);
  // Multipliers and adders.
  p = valid_program();
  CHECK(p.code[2].set(Vec4Mul::Field::Op, 18));
  expect(p, PpProgramError::UnknownOpcode, 2, __LINE__);
  CHECK(p.code[2].set(Vec4Mul::Field::Op, 5));   // x / 8
  expect(p, PpProgramError::None, 0, __LINE__);
  CHECK(p.code[2].set(Vec4Mul::Field::Op, vec4_mul_op::kMov) && p.code[2].set(Vec4Mul::Field::Arg1Source, vec4_reg::kConstant1));
  expect(p, PpProgramError::None, 0, __LINE__);   // mov does not read arg1
  CHECK(p.code[2].set(Vec4Mul::Field::Op, vec4_mul_op::kMax));
  expect(p, PpProgramError::MissingConstant, 2, __LINE__);
  p = valid_program();
  CHECK(p.code[2].set(Vec4Acc::Field::Op, vec4_acc_op::kSum4));
  expect(p, PpProgramError::None, 0, __LINE__);
  CHECK(p.code[2].set(Vec4Acc::Field::Op, 18));
  expect(p, PpProgramError::UnknownOpcode, 2, __LINE__);
  CHECK(p.code[2].set(Vec4Acc::Field::Op, 22));
  expect(p, PpProgramError::UnknownOpcode, 2, __LINE__);
  p = valid_program();
  p.code[2].remove(Slot::Vec4Mul);
  expect(p, PpProgramError::MissingMultiplier, 2, __LINE__);
  CHECK(p.code[2].set(Vec4Acc::Field::MulIn, 0) && p.code[2].set(Vec4Acc::Field::Op, vec4_acc_op::kSel));
  expect(p, PpProgramError::MissingMultiplier, 2, __LINE__);   // the select's condition is the scalar multiplier's result
  CHECK(p.code[2].set(FloatMul::Field::Op, float_mul_op::kGt) && p.code[2].set(FloatMul::Field::OutputEn, 0));
  expect(p, PpProgramError::None, 0, __LINE__);   // and an unwritten scalar product may feed it
  p = valid_program();
  CHECK(p.code[3].set(FloatAcc::Field::MulIn, 0) && p.code[3].set(FloatAcc::Field::Op, float_acc_op::kSel));
  expect(p, PpProgramError::None, 0, __LINE__);   // the scalar select takes the product as its condition
  p = valid_program();
  p.code[2].remove(Slot::Vec4Const0);
  expect(p, PpProgramError::MissingConstant, 2, __LINE__);
  p = valid_program();
  CHECK(p.code[3].set(FloatAcc::Field::Op, vec4_acc_op::kSum3));
  expect(p, PpProgramError::UnknownOpcode, 3, __LINE__);
  p = valid_program();
  CHECK(p.code[3].set(FloatAcc::Field::MulIn, 0));
  expect(p, PpProgramError::MissingMultiplier, 3, __LINE__);   // the scalar product goes nowhere
  CHECK(p.code[3].set(FloatMul::Field::OutputEn, 1) && p.code[3].set(FloatMul::Field::Dest, 20));
  expect(p, PpProgramError::None, 0, __LINE__);
  p = valid_program();
  p.code[3].remove(Slot::FloatMul);
  expect(p, PpProgramError::MissingMultiplier, 3, __LINE__);
  p = valid_program();
  CHECK(p.code[3].set(FloatMul::Field::Arg0Source, 48));
  expect(p, PpProgramError::MissingConstant, 3, __LINE__);
  CHECK(p.code[3].set(FloatMul::Field::Op, 20) && p.code[3].set(FloatMul::Field::Arg0Source, 0));
  expect(p, PpProgramError::UnknownOpcode, 3, __LINE__);
  // Combiner.
  p = valid_program();
  CHECK(p.code[3].set(CombineScalar::Field::Op, 10));
  expect(p, PpProgramError::UnknownOpcode, 3, __LINE__);
  CHECK(p.code[3].set(CombineScalar::Field::Op, combine_scalar_op::kAtan2) && p.code[3].set(CombineScalar::Field::Arg1Src, 52));
  expect(p, PpProgramError::MissingConstant, 3, __LINE__);
  CHECK(p.code[3].set(CombineScalar::Field::Op, combine_scalar_op::kSqrt));
  expect(p, PpProgramError::None, 0, __LINE__);   // sqrt reads arg0 only
  p = valid_program();
  CHECK(p.code[3].set(CombineVector::Field::DestVec, 1) && p.code[3].set(CombineVector::Field::SrcVec, 1) && p.code[3].set(CombineVector::Field::Arg1Source, 2));
  expect(p, PpProgramError::None, 0, __LINE__);   // scalar x vec4; the op bits are the swizzle there
  CHECK(p.code[3].set(CombineVector::Field::Arg1Source, vec4_reg::kConstant0));
  expect(p, PpProgramError::MissingConstant, 3, __LINE__);
  // Temporary write and framebuffer read.
  p = valid_program();
  CHECK(p.code[5].set(TempWrite::Field::Dest, 2));
  expect(p, PpProgramError::UnknownField, 5, __LINE__);
  p = valid_program();
  CHECK(p.code[5].set(TempWrite::Field::Alignment, 3));
  expect(p, PpProgramError::UnknownOpcode, 5, __LINE__);
  p = valid_program();
  CHECK(p.code[5].set(TempWrite::Field::Unknown1, 1));
  expect(p, PpProgramError::UnknownField, 5, __LINE__);
  p = valid_program();
  CHECK(p.code[6].set(FbRead::Field::Unknown1, 0));
  expect(p, PpProgramError::UnknownField, 6, __LINE__);
  // Branch.
  p = valid_program();
  CHECK(p.code[4].set(Branch::Field::Unknown1, 1));
  expect(p, PpProgramError::UnknownField, 4, __LINE__);
  p = valid_program();
  CHECK(p.code[4].set(Branch::Field::Arg0Source, 50));
  expect(p, PpProgramError::MissingConstant, 4, __LINE__);
  p = valid_program();
  p.code[5].remove(Slot::Branch);
  CHECK(p.code[5].set(Discard::Field::Word0, kDiscardWord0 | 0x100));   // neither a discard nor a branch (unknown_0 = 3)
  expect(p, PpProgramError::UnknownField, 5, __LINE__);
}

// Word-level rules: linking, stop, branch targets, sizes.
void test_program_words() {
  Program p = valid_program();
  const std::vector<uint32_t> good = p.words();
  uint32_t offsets[7] = {};
  for (uint32_t n = 1; n < 7; ++n) offsets[n] = offsets[n - 1] + p.code[n - 1].words();
  std::vector<uint32_t> w = good;
  w[offsets[0]] ^= 1u << 19;   // next_count
  expect_words(w, PpProgramError::Link, 0, __LINE__);
  w = good;
  w[offsets[2]] &= ~(1u << 25);   // prefetch
  expect_words(w, PpProgramError::Link, 2, __LINE__);
  w = good;
  w[offsets[6]] |= 1u << 25;   // prefetch on the last
  expect_words(w, PpProgramError::Link, 6, __LINE__);
  w = good;
  w[offsets[3]] |= 1u << 5;   // stop early
  expect_words(w, PpProgramError::Stop, 3, __LINE__);
  w = good;
  w[offsets[6]] &= ~(1u << 5);   // no stop at the end
  expect_words(w, PpProgramError::Stop, 6, __LINE__);
  w = good;
  w[offsets[1]] |= 1u << 7;   // the sampler instruction claims a varying too, without its words
  expect_words(w, PpProgramError::Count, 1, __LINE__);
  // Branch targets: one word off, past the end, before the start, the wrong next_count.
  auto with_branch = [&p](int32_t target, uint32_t next_count) {
    Program q = p;
    std::vector<uint32_t> words = q.words();
    CHECK(q.code[4].set(Branch::Field::Target, static_cast<uint32_t>(target) & ((1u << 27) - 1)) && q.code[4].set(Branch::Field::NextCount, next_count));
    uint32_t at = 0;
    for (uint32_t n = 0; n < 4; ++n) at += q.code[n].words();
    CHECK(q.code[4].encode(ArrayView<uint32_t>(words.data() + at, words.size() - at)));
    return words;
  };
  const int32_t to_last = static_cast<int32_t>(offsets[6] - offsets[4]);
  expect_words(with_branch(to_last, p.code[6].words()), PpProgramError::None, 0, __LINE__);
  expect_words(with_branch(to_last - 1, p.code[6].words()), PpProgramError::BranchTarget, 4, __LINE__);
  expect_words(with_branch(to_last + static_cast<int32_t>(p.code[6].words()), 1), PpProgramError::BranchTarget, 4, __LINE__);
  expect_words(with_branch(-static_cast<int32_t>(offsets[4]) - 1, 1), PpProgramError::BranchTarget, 4, __LINE__);
  expect_words(with_branch(-static_cast<int32_t>(offsets[4]), p.code[0].words()), PpProgramError::None, 0, __LINE__);
  expect_words(with_branch(to_last, p.code[6].words() + 1), PpProgramError::BranchTarget, 4, __LINE__);
  expect_words(with_branch(0, p.code[4].words()), PpProgramError::None, 0, __LINE__);   // to itself
}

void test_truncation_and_flips() {
  Program p = valid_program();
  const std::vector<uint32_t> words = p.words();
  uint32_t boundaries = 0;
  for (size_t length = 1; length < words.size(); ++length) {
    PpProgramIssue issue;
    const bool ok = check_pp_program(ArrayView<const uint32_t>(words.data(), length), &issue);
    CHECK(!ok);
    // A prefix that ends between instructions has no stop on its last; one that ends inside an instruction is truncated. The branch at 4 reaches past
    // a prefix only once instruction 4 is in it, but stop fails first.
    CHECK(issue.error == PpProgramError::Truncated || issue.error == PpProgramError::Stop);
    boundaries += issue.error == PpProgramError::Stop;
  }
  CHECK(boundaries == 6);
  uint32_t refused = 0;
  for (size_t bit = 0; bit < words.size() * 32; ++bit) {
    std::vector<uint32_t> flipped = words;
    flipped[bit / 32] ^= 1u << (bit % 32);
    PpProgramIssue issue;
    const bool ok = check_pp_program(ArrayView<const uint32_t>(flipped.data(), flipped.size()), &issue);
    CHECK(ok == (issue.error == PpProgramError::None));
    CHECK(issue.index < 7 && issue.offset < flipped.size());
    refused += !ok;
    // Whatever is accepted decodes and encodes back to the same words.
    for (size_t at = 0; ok && at < flipped.size();) {
      PpInstruction i;
      CHECK(PpInstruction::decode(ArrayView<const uint32_t>(flipped.data() + at, flipped.size() - at), &i) == PpDecodeError::None);
      const std::vector<uint32_t> again = encoded(i);
      for (size_t n = 0; n < again.size(); ++n) CHECK(again[n] == flipped[at + n]);
      at += again.size();
    }
  }
  CHECK(refused > 150);   // every control-word flip, the fixed fields, the opcodes and the constants' and branch's links
}

}  // namespace

int main() {
  test_layout();
  test_hand_encoding();
  test_round_trips();
  test_branch_and_forms();
  test_linking();
  test_program_rules();
  test_program_words();
  test_truncation_and_flips();
  if (g_failed) {
    printf("MaliUtgardPpIsaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardPpIsaTest: all passed\n");
  return 0;
}

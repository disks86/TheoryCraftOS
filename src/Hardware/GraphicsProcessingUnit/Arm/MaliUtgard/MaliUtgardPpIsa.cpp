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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpIsa.hpp"

namespace hardware::mali_utgard {

using namespace pp_isa;
using Slot = pp_isa::Slot;

namespace {

constexpr uint32_t slot_index(Slot slot) { return static_cast<uint32_t>(slot); }
constexpr uint64_t low_mask(uint32_t width) { return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1; }

// `width` (at most 32) bits at `bit` of a little-endian word array, across a word boundary if need be. Bits past the end read as 0.
uint32_t read_bits(ArrayView<const uint32_t> words, uint32_t bit, uint32_t width) {
  const uint32_t word = bit >> 5, shift = bit & 31;
  uint64_t pair = 0;
  if (word < words.size()) pair = words[word];
  if (word + 1 < words.size()) pair |= uint64_t{words[word + 1]} << 32;
  return static_cast<uint32_t>((pair >> shift) & low_mask(width));
}

// The caller guarantees that the bits lie inside `words`.
void write_bits(ArrayView<uint32_t> words, uint32_t bit, uint32_t width, uint32_t value) {
  const uint32_t word = bit >> 5, shift = bit & 31;
  const bool two = word + 1 < words.size();
  const uint64_t mask = low_mask(width) << shift;
  uint64_t pair = words[word];
  if (two) pair |= uint64_t{words[word + 1]} << 32;
  pair = (pair & ~mask) | ((uint64_t{value} << shift) & mask);
  words[word] = static_cast<uint32_t>(pair);
  if (two) words[word + 1] = static_cast<uint32_t>(pair >> 32);
}

// Copies `count` bits from `from` at `from_bit` to `to` at `to_bit`, 32 at a time.
void copy_bits(ArrayView<const uint32_t> from, uint32_t from_bit, ArrayView<uint32_t> to, uint32_t to_bit, uint32_t count) {
  for (uint32_t done = 0; done < count; done += 32) {
    const uint32_t chunk = count - done < 32 ? count - done : 32;
    write_bits(to, to_bit + done, chunk, read_bits(from, from_bit + done, chunk));
  }
}

uint32_t bits_of(uint32_t present) {
  uint32_t total = 0;
  for (uint32_t s = 0; s < kSlotCount; ++s) total += (present >> s & 1u) * kSlotBits[s];
  return total;
}

template <class... V>
constexpr uint32_t bit_set(V... values) {
  return (0u | ... | (1u << values));
}

// Opcodes the document defines (11.4, ShaderIsa.md), as bit sets. 0-7 of the multipliers are the scaled multiply; 1-3 and 5-7 of the adders are
// scaled additions (GX525 erratum 654867).
constexpr uint32_t kMulOps = 0x3FFFFu | 1u << vec4_mul_op::kMov;
constexpr uint32_t kVec4AccOps = 0x3FFFFu | bit_set(vec4_acc_op::kDFdx, vec4_acc_op::kDFdy, vec4_acc_op::kSel, vec4_acc_op::kMov);
constexpr uint32_t kFloatAccOps = 0xFFFFu | bit_set(float_acc_op::kDFdx, float_acc_op::kDFdy, float_acc_op::kSel, float_acc_op::kMov);
constexpr uint32_t kCombineOps = 0x3FFu;   // rcp ... atan2
// Operations that read only the first operand.
constexpr uint32_t kUnaryMulOps = bit_set(vec4_mul_op::kNot, vec4_mul_op::kMov);
constexpr uint32_t kUnaryAccOps = bit_set(vec4_acc_op::kFract, vec4_acc_op::kFloor, vec4_acc_op::kCeil, vec4_acc_op::kSum3, vec4_acc_op::kSum4,
                                           vec4_acc_op::kDFdx, vec4_acc_op::kDFdy, vec4_acc_op::kMov);
constexpr uint32_t kImmSources = bit_set(pp_varying_source::kVarying, pp_varying_source::kVaryingDivideZ, pp_varying_source::kVaryingDivideW,
                                          pp_varying_source::kCubeVarying, pp_varying_source::kFragCoord, pp_varying_source::kPointCoord,
                                          pp_varying_source::kFrontFacing);
constexpr uint32_t kRegisterSources = bit_set(pp_varying_source::kRegister, pp_varying_source::kRegisterDivideZ, pp_varying_source::kRegisterDivideW,
                                               pp_varying_source::kCubeRegister, pp_varying_source::kNormalize);

bool in(uint32_t set, uint32_t value) { return value < 32 && (set >> value & 1u) != 0; }

// The per-instruction rules. A register operand of 12 or 13 (vec4) or 48-55 (scalar: register x 4 + component) is a constant of the instruction.
class InstructionCheck {
 public:
  explicit InstructionCheck(const PpInstruction& i) : i_(i) {}

  PpProgramError run() {
    if (i_.get(Ctrl::Field::Unknown) != 0) [[unlikely]] return PpProgramError::ControlUnknown;
    const bool derivative = (i_.has(Slot::Vec4Acc) && (i_.get(Vec4Acc::Field::Op) == vec4_acc_op::kDFdx || i_.get(Vec4Acc::Field::Op) == vec4_acc_op::kDFdy)) ||
                            (i_.has(Slot::FloatAcc) && (i_.get(FloatAcc::Field::Op) == float_acc_op::kDFdx || i_.get(FloatAcc::Field::Op) == float_acc_op::kDFdy));
    if ((i_.has(Slot::Sampler) || derivative) && !i_.get(Ctrl::Field::Sync)) [[unlikely]] return PpProgramError::Sync;
    PpProgramError e = PpProgramError::None;
    if (e == PpProgramError::None && i_.has(Slot::Varying)) e = varying();
    if (e == PpProgramError::None && i_.has(Slot::Sampler)) e = sampler();
    if (e == PpProgramError::None && i_.has(Slot::Uniform)) e = uniform();
    if (e == PpProgramError::None && i_.has(Slot::Vec4Mul)) e = vec4_mul();
    if (e == PpProgramError::None && i_.has(Slot::FloatMul)) e = float_mul();
    if (e == PpProgramError::None && i_.has(Slot::Vec4Acc)) e = vec4_acc();
    if (e == PpProgramError::None && i_.has(Slot::FloatAcc)) e = float_acc();
    if (e == PpProgramError::None && i_.has(Slot::Combine)) e = combine();
    if (e == PpProgramError::None && i_.has(Slot::TempWrite)) e = temp_write();
    if (e == PpProgramError::None && i_.has(Slot::Branch)) e = branch();
    if (e == PpProgramError::None && missing_constant_) [[unlikely]] e = PpProgramError::MissingConstant;
    return e;
  }

 private:
  void vec4_read(uint32_t reg) {
    const bool missing = (reg == vec4_reg::kConstant0 && !i_.has(Slot::Vec4Const0)) || (reg == vec4_reg::kConstant1 && !i_.has(Slot::Vec4Const1));
    missing_constant_ = missing_constant_ || missing;
  }
  void scalar_read(uint32_t reg) { vec4_read(reg >> 2); }

  PpProgramError varying() {
    const uint32_t code = i_.varying_source();
    if (!in(kImmSources | kRegisterSources, code)) [[unlikely]] return PpProgramError::UnknownSource;
    if (i_.varying_register_form()) {
      if (i_.get(VaryingReg::Field::Unknown0) != 0 || i_.get(VaryingReg::Field::Unknown2) != 0) [[unlikely]] return PpProgramError::UnknownField;
      vec4_read(i_.get(VaryingReg::Field::Source));
      return PpProgramError::None;
    }
    if (i_.get(VaryingImm::Field::Unknown0) != 0 || i_.get(VaryingImm::Field::Unknown1) != 0 || i_.get(VaryingImm::Field::Unknown2) != 0 ||
        i_.get(VaryingImm::Field::Unknown3) != 0) [[unlikely]]
      return PpProgramError::UnknownField;
    const uint32_t offset = i_.get(VaryingImm::Field::OffsetVector);
    if (offset != kPpVaryingNoOffset) vec4_read(offset);
    return PpProgramError::None;
  }

  PpProgramError sampler() {
    if (i_.get(Sampler::Field::Unknown2) != kPpSamplerUnknown2) [[unlikely]] return PpProgramError::SamplerPrefetch;
    if (i_.get(Sampler::Field::Unknown0) != 0 || i_.get(Sampler::Field::Unknown1) != 0) [[unlikely]] return PpProgramError::UnknownField;
    const uint32_t type = i_.get(Sampler::Field::Type);
    if (type != sampler_type::kGeneric && type != sampler_type::kCube) [[unlikely]] return PpProgramError::UnknownOpcode;
    if (i_.get(Sampler::Field::LodBiasEn)) scalar_read(i_.get(Sampler::Field::LodBias));
    if (i_.get(Sampler::Field::OffsetEn)) scalar_read(i_.get(Sampler::Field::IndexOffset));
    return PpProgramError::None;
  }

  PpProgramError uniform() {
    if (i_.get(Uniform::Field::Unknown0) != 0 || i_.get(Uniform::Field::Unknown1) != 0) [[unlikely]] return PpProgramError::UnknownField;
    const uint32_t source = i_.get(Uniform::Field::Source);
    if ((source != uniform_src::kUniform && source != uniform_src::kTemporary) || i_.get(Uniform::Field::Alignment) > 2) [[unlikely]]
      return PpProgramError::UnknownOpcode;
    if (i_.get(Uniform::Field::OffsetEn)) scalar_read(i_.get(Uniform::Field::OffsetReg));
    return PpProgramError::None;
  }

  PpProgramError vec4_mul() {
    const uint32_t op = i_.get(Vec4Mul::Field::Op);
    if (!in(kMulOps, op)) [[unlikely]] return PpProgramError::UnknownOpcode;
    vec4_read(i_.get(Vec4Mul::Field::Arg0Source));
    if (!in(kUnaryMulOps, op)) vec4_read(i_.get(Vec4Mul::Field::Arg1Source));
    return PpProgramError::None;
  }

  PpProgramError float_mul() {
    const uint32_t op = i_.get(FloatMul::Field::Op);
    if (!in(kMulOps, op)) [[unlikely]] return PpProgramError::UnknownOpcode;
    scalar_read(i_.get(FloatMul::Field::Arg0Source));
    if (!in(kUnaryMulOps, op)) scalar_read(i_.get(FloatMul::Field::Arg1Source));
    // A result that is not written must feed this instruction: the scalar adder's operand (mul_in) or the condition of a select.
    const bool feeds_float_acc = i_.has(Slot::FloatAcc) && (i_.get(FloatAcc::Field::MulIn) || i_.get(FloatAcc::Field::Op) == float_acc_op::kSel);
    const bool feeds_vec4_select = i_.has(Slot::Vec4Acc) && i_.get(Vec4Acc::Field::Op) == vec4_acc_op::kSel;
    if (!i_.get(FloatMul::Field::OutputEn) && !feeds_float_acc && !feeds_vec4_select) [[unlikely]] return PpProgramError::MissingMultiplier;
    return PpProgramError::None;
  }

  PpProgramError vec4_acc() {
    const uint32_t op = i_.get(Vec4Acc::Field::Op);
    if (!in(kVec4AccOps, op)) [[unlikely]] return PpProgramError::UnknownOpcode;
    const bool mul_in = i_.get(Vec4Acc::Field::MulIn) != 0;
    // The select's condition is the scalar multiplier's result (Mesa's ppir_lower_select: "Utgard PP has only 1 component condition").
    if ((mul_in && !i_.has(Slot::Vec4Mul)) || (op == vec4_acc_op::kSel && !i_.has(Slot::FloatMul))) [[unlikely]] return PpProgramError::MissingMultiplier;
    if (!mul_in) vec4_read(i_.get(Vec4Acc::Field::Arg0Source));
    if (!in(kUnaryAccOps, op)) vec4_read(i_.get(Vec4Acc::Field::Arg1Source));
    return PpProgramError::None;
  }

  PpProgramError float_acc() {
    const uint32_t op = i_.get(FloatAcc::Field::Op);
    if (!in(kFloatAccOps, op)) [[unlikely]] return PpProgramError::UnknownOpcode;
    const bool mul_in = i_.get(FloatAcc::Field::MulIn) != 0;
    if ((mul_in || op == float_acc_op::kSel) && !i_.has(Slot::FloatMul)) [[unlikely]] return PpProgramError::MissingMultiplier;
    if (!mul_in) scalar_read(i_.get(FloatAcc::Field::Arg0Source));
    if (!in(kUnaryAccOps, op)) scalar_read(i_.get(FloatAcc::Field::Arg1Source));
    return PpProgramError::None;
  }

  PpProgramError combine() {
    // Both forms take the scalar operand from arg0_src (bits 16-21); the vector form multiplies it with the vec4 arg1.
    scalar_read(i_.get(CombineScalar::Field::Arg0Src));
    if (i_.combine_vector_form()) {
      vec4_read(i_.get(CombineVector::Field::Arg1Source));
      return PpProgramError::None;
    }
    const uint32_t op = i_.get(CombineScalar::Field::Op);
    if (!in(kCombineOps, op)) [[unlikely]] return PpProgramError::UnknownOpcode;
    if (op == combine_scalar_op::kAtan2) scalar_read(i_.get(CombineScalar::Field::Arg1Src));
    return PpProgramError::None;
  }

  PpProgramError temp_write() {
    if (i_.is_framebuffer_read()) {
      // unknown_1 ends in binary 10 (ShaderIsa.md); its other bits are not described.
      if ((i_.get(FbRead::Field::Unknown1) & 3u) != 2u) [[unlikely]] return PpProgramError::UnknownField;
      return PpProgramError::None;
    }
    if (i_.get(TempWrite::Field::Dest) != kPpTempWriteDest || i_.get(TempWrite::Field::Unknown0) != 0 || i_.get(TempWrite::Field::Unknown1) != 0) [[unlikely]]
      return PpProgramError::UnknownField;
    if (i_.get(TempWrite::Field::Alignment) > 2) [[unlikely]] return PpProgramError::UnknownOpcode;
    if (i_.get(TempWrite::Field::OffsetEn)) scalar_read(i_.get(TempWrite::Field::OffsetReg));
    return PpProgramError::None;
  }

  PpProgramError branch() {
    if (i_.is_discard()) return PpProgramError::None;
    if (i_.get(Branch::Field::Unknown0) != 0 || i_.get(Branch::Field::Unknown1) != 0) [[unlikely]] return PpProgramError::UnknownField;
    scalar_read(i_.get(Branch::Field::Arg0Source));
    scalar_read(i_.get(Branch::Field::Arg1Source));
    return PpProgramError::None;
  }

  const PpInstruction& i_;
  bool missing_constant_ = false;
};

}  // namespace

void PpInstruction::add(Slot slot) {
  if (has(slot)) return;
  present_ = static_cast<uint16_t>(present_ | 1u << slot_index(slot));
  if (slot == Slot::Sampler) (void)set(Sampler::Field::Unknown2, kPpSamplerUnknown2);
  if (slot == Slot::TempWrite) (void)set(TempWrite::Field::Dest, kPpTempWriteDest);
}

void PpInstruction::remove(Slot slot) {
  present_ = static_cast<uint16_t>(present_ & ~(1u << slot_index(slot)));
  for (uint32_t& w : bits_[slot_index(slot)]) w = 0;
}

uint32_t PpInstruction::read(uint32_t slot, FieldLayout layout) const {
  if (slot == kControl) return read_bits(ArrayView<const uint32_t>(&control_, 1), layout.bit, layout.width);
  if (slot >= kSlotCount) [[unlikely]] return 0;
  return read_bits(ArrayView<const uint32_t>(bits_[slot]), layout.bit, layout.width);
}

bool PpInstruction::write(uint32_t slot, FieldLayout layout, uint32_t value) {
  if ((slot >= kSlotCount && slot != kControl) || uint64_t{value} > low_mask(layout.width)) [[unlikely]] return false;
  if (slot == kControl) {
    write_bits(ArrayView<uint32_t>(&control_, 1), layout.bit, layout.width, value);
    return true;
  }
  add(static_cast<Slot>(slot));
  write_bits(ArrayView<uint32_t>(bits_[slot]), layout.bit, layout.width, value);
  return true;
}

int32_t PpInstruction::branch_target() const {
  const FieldLayout layout = layout_of(Branch::Field::Target);
  const uint32_t raw = get(Branch::Field::Target);
  const uint32_t sign = 1u << (layout.width - 1);
  return static_cast<int32_t>(raw ^ sign) - static_cast<int32_t>(sign);   // sign-extend the 27-bit value
}

bool PpInstruction::set_branch(int32_t target, uint32_t next_count, uint32_t arg0, uint32_t arg1, bool lt, bool eq, bool gt) {
  if (target < kPpBranchTargetMin || target > kPpBranchTargetMax || next_count >= (1u << layout_of(Branch::Field::NextCount).width) || arg0 >= 64 ||
      arg1 >= 64) [[unlikely]]
    return false;
  remove(Slot::Branch);
  const uint32_t raw = static_cast<uint32_t>(target) & static_cast<uint32_t>(low_mask(layout_of(Branch::Field::Target).width));
  bool ok = set(Branch::Field::Target, raw);
  ok &= set(Branch::Field::NextCount, next_count);
  ok &= set(Branch::Field::Arg0Source, arg0);
  ok &= set(Branch::Field::Arg1Source, arg1);
  ok &= set(Branch::Field::CondLt, lt);
  ok &= set(Branch::Field::CondEq, eq);
  ok &= set(Branch::Field::CondGt, gt);
  return ok;
}

void PpInstruction::set_discard() {
  remove(Slot::Branch);
  (void)set(Discard::Field::Word0, kDiscardWord0);
  (void)set(Discard::Field::Word1, kDiscardWord1);
  (void)set(Discard::Field::Word2, kDiscardWord2);
}

bool PpInstruction::is_discard() const {
  return has(Slot::Branch) && get(Discard::Field::Word0) == kDiscardWord0 && get(Discard::Field::Word1) == kDiscardWord1 &&
         get(Discard::Field::Word2) == kDiscardWord2;
}

uint32_t PpInstruction::varying_source() const { return get(VaryingImm::Field::SourceType) * 4 + get(VaryingImm::Field::Perspective); }

bool PpInstruction::varying_register_form() const { return has(Slot::Varying) && in(kRegisterSources, varying_source()); }

bool PpInstruction::is_framebuffer_read() const { return has(Slot::TempWrite) && get(FbRead::Field::Unknown0) == kPpFramebufferReadMarker; }

bool PpInstruction::combine_vector_form() const {
  return has(Slot::Combine) && get(CombineScalar::Field::DestVec) != 0 && get(CombineScalar::Field::SrcVec) != 0;
}

bool PpInstruction::set_constant(uint32_t which, ArrayView<const uint16_t> halves) {
  if (which > 1 || halves.size() > 4) [[unlikely]] return false;
  const Slot slot = which == 0 ? Slot::Vec4Const0 : Slot::Vec4Const1;
  remove(slot);
  add(slot);
  uint32_t component = 0;
  for (const uint16_t half : halves) write_bits(ArrayView<uint32_t>(bits_[slot_index(slot)]), 16 * component++, 16, half);
  return true;
}

uint16_t PpInstruction::constant(uint32_t which, uint32_t component) const {
  if (which > 1 || component > 3) [[unlikely]] return 0;
  const Slot slot = which == 0 ? Slot::Vec4Const0 : Slot::Vec4Const1;
  return static_cast<uint16_t>(read_bits(ArrayView<const uint32_t>(bits_[slot_index(slot)]), 16 * component, 16));
}

uint32_t PpInstruction::field_bits() const { return bits_of(present_); }

bool PpInstruction::encode(ArrayView<uint32_t> out) const {
  const uint32_t length = words();
  if (out.size() < length) [[unlikely]] return false;
  uint32_t control = control_;
  write_bits(ArrayView<uint32_t>(&control, 1), layout_of(Ctrl::Field::Count).bit, layout_of(Ctrl::Field::Count).width, length);
  write_bits(ArrayView<uint32_t>(&control, 1), layout_of(Ctrl::Field::Fields).bit, layout_of(Ctrl::Field::Fields).width, present_);
  out[0] = control;
  const ArrayView<uint32_t> payload = out.subview(1, length - 1);
  for (uint32_t& w : payload) w = 0;
  uint32_t at = 0;
  for (uint32_t s = 0; s < kSlotCount; ++s) {
    if (!(present_ >> s & 1u)) continue;
    copy_bits(ArrayView<const uint32_t>(bits_[s]), 0, payload, at, kSlotBits[s]);
    at += kSlotBits[s];
  }
  return true;
}

PpDecodeError PpInstruction::decode(ArrayView<const uint32_t> code, PpInstruction* out) {
  if (code.empty()) [[unlikely]] return PpDecodeError::Truncated;
  const uint32_t control = code[0];
  const uint32_t length = read_bits(ArrayView<const uint32_t>(&control, 1), layout_of(Ctrl::Field::Count).bit, layout_of(Ctrl::Field::Count).width);
  const uint32_t fields = read_bits(ArrayView<const uint32_t>(&control, 1), layout_of(Ctrl::Field::Fields).bit, layout_of(Ctrl::Field::Fields).width);
  const uint32_t bits = bits_of(fields);
  if (length != 1 + (bits + 31) / 32) [[unlikely]] return PpDecodeError::Count;
  if (code.size() < length) [[unlikely]] return PpDecodeError::Truncated;
  const ArrayView<const uint32_t> payload = code.subview(1, length - 1);
  // The padding of the last word.
  if (bits % 32 != 0 && read_bits(payload, bits, 32 - bits % 32) != 0) [[unlikely]] return PpDecodeError::Padding;
  PpInstruction i;
  i.control_ = control;
  i.present_ = static_cast<uint16_t>(fields);
  uint32_t at = 0;
  for (uint32_t s = 0; s < kSlotCount; ++s) {
    if (!(fields >> s & 1u)) continue;
    copy_bits(payload, at, ArrayView<uint32_t>(i.bits_[s]), 0, kSlotBits[s]);
    at += kSlotBits[s];
  }
  *out = i;
  return PpDecodeError::None;
}

bool PpInstruction::operator==(const PpInstruction& other) const {
  if (control_ != other.control_ || present_ != other.present_) return false;
  for (uint32_t s = 0; s < kSlotCount; ++s)
    for (uint32_t w = 0; w < kPpSlotWords; ++w)
      if (bits_[s][w] != other.bits_[s][w]) return false;
  return true;
}

const char* pp_program_error_name(PpProgramError error) {
  switch (error) {
    case PpProgramError::None: return "none";
    case PpProgramError::Empty: return "no instruction";
    case PpProgramError::Truncated: return "an instruction past the end of the code";
    case PpProgramError::Count: return "a count that does not match the fields";
    case PpProgramError::Padding: return "a set padding bit";
    case PpProgramError::ControlUnknown: return "unknown control word bits";
    case PpProgramError::Link: return "a wrong next_count or prefetch";
    case PpProgramError::Stop: return "stop not on the last instruction only";
    case PpProgramError::Sync: return "a texture load or derivative without sync";
    case PpProgramError::SamplerPrefetch: return "a sampler requesting the texture prefetch (GX525 erratum 650468)";
    case PpProgramError::UnknownField: return "an unknown value in a fixed field";
    case PpProgramError::UnknownOpcode: return "an unknown opcode";
    case PpProgramError::UnknownSource: return "an unknown varying source";
    case PpProgramError::MissingConstant: return "a constant register read without the constant";
    case PpProgramError::MissingMultiplier: return "a multiplier result used or produced without its partner";
    case PpProgramError::BranchTarget: return "a bad branch";
  }
  return "?";
}

uint32_t pp_first_instruction_words(ArrayView<const uint32_t> code) {
  if (code.empty()) return 0;
  return code[0] & static_cast<uint32_t>(low_mask(layout_of(Ctrl::Field::Count).width));
}

bool check_pp_program(ArrayView<const uint32_t> code, PpProgramIssue* issue) {
  *issue = PpProgramIssue{};
  auto fail = [issue](PpProgramError error, uint32_t index, uint64_t offset) {
    issue->error = error;
    issue->index = index;
    issue->offset = static_cast<uint32_t>(offset);
    return false;
  };
  if (code.empty()) [[unlikely]] return fail(PpProgramError::Empty, 0, 0);
  if (code.size() > uint64_t{kPpBranchTargetMax}) [[unlikely]] return fail(PpProgramError::Truncated, 0, 0);
  // Pass 1: every instruction by itself and its link to the next.
  uint32_t index = 0;
  for (uint64_t offset = 0; offset < code.size(); ++index) {
    PpInstruction i;
    switch (PpInstruction::decode(code.subview(offset), &i)) {
      case PpDecodeError::None: break;
      case PpDecodeError::Truncated: [[unlikely]] return fail(PpProgramError::Truncated, index, offset);
      case PpDecodeError::Count: [[unlikely]] return fail(PpProgramError::Count, index, offset);
      case PpDecodeError::Padding: [[unlikely]] return fail(PpProgramError::Padding, index, offset);
    }
    const uint32_t length = i.words();
    const uint64_t next = offset + length;
    const bool last = next == code.size();
    const PpProgramError fields = InstructionCheck(i).run();
    if (fields != PpProgramError::None) [[unlikely]] return fail(fields, index, offset);
    if ((i.get(Ctrl::Field::Stop) != 0) != last) [[unlikely]] return fail(PpProgramError::Stop, index, offset);
    // The next instruction's length (its control word's count; a truncated one is caught when it is decoded).
    const uint32_t next_length = last ? 0 : pp_first_instruction_words(code.subview(next));
    if (i.get(Ctrl::Field::NextCount) != next_length || (i.get(Ctrl::Field::Prefetch) != 0) != !last) [[unlikely]]
      return fail(PpProgramError::Link, index, offset);
    offset = next;
  }
  // Pass 2: branch targets are instruction starts inside the program, with their length in next_count.
  index = 0;
  for (uint64_t offset = 0; offset < code.size(); ++index) {
    PpInstruction i;
    (void)PpInstruction::decode(code.subview(offset), &i);   // decoded in pass 1
    if (i.has(Slot::Branch) && !i.is_discard()) {
      const int64_t target = static_cast<int64_t>(offset) + i.branch_target();
      bool found = false;
      uint32_t target_length = 0;
      for (uint64_t at = 0; target >= 0 && at <= static_cast<uint64_t>(target) && at < code.size(); at += pp_first_instruction_words(code.subview(at))) {
        if (at == static_cast<uint64_t>(target)) {
          found = true;
          target_length = pp_first_instruction_words(code.subview(at));
        }
      }
      if (!found || i.get(Branch::Field::NextCount) != target_length) [[unlikely]] return fail(PpProgramError::BranchTarget, index, offset);
    }
    offset += i.words();
  }
  return true;
}

uint32_t pp_program_words(ArrayView<const PpInstruction> program) {
  uint32_t total = 0;
  for (const PpInstruction& i : program) total += i.words();
  return total;
}

bool link_pp_program(ArrayView<PpInstruction> program, ArrayView<const uint32_t> branch_to) {
  if (program.empty() || (!branch_to.empty() && branch_to.size() != program.size())) [[unlikely]] return false;
  // Every relative target must fit the 27-bit signed field.
  if (uint64_t{pp_program_words(ArrayView<const PpInstruction>(program.data(), program.size()))} > uint64_t{kPpBranchTargetMax}) [[unlikely]] return false;
  for (uint64_t n = 0; n < branch_to.size(); ++n) {
    const uint32_t target = branch_to[n];
    if (target == kPpNoBranch) continue;
    if (target >= program.size() || !program[n].has(Slot::Branch) || program[n].is_discard()) [[unlikely]] return false;
  }
  // The word offset of every instruction is needed for the targets; the lengths do not change while linking (only fixed-width fields are written).
  uint64_t offset = 0;
  for (uint64_t n = 0; n < program.size(); ++n) {
    PpInstruction& i = program[n];
    const bool last = n + 1 == program.size();
    (void)i.set(Ctrl::Field::NextCount, last ? 0 : program[n + 1].words());
    (void)i.set(Ctrl::Field::Prefetch, !last);
    (void)i.set(Ctrl::Field::Stop, last);
    if (!branch_to.empty() && branch_to[n] != kPpNoBranch) {
      uint64_t target_offset = 0;
      for (uint64_t t = 0; t < branch_to[n]; ++t) target_offset += program[t].words();
      const int64_t relative = static_cast<int64_t>(target_offset) - static_cast<int64_t>(offset);
      // Within 27 bits: the program is shorter than 2^26 words (checked above).
      (void)i.set(Branch::Field::Target, static_cast<uint32_t>(relative) & static_cast<uint32_t>(low_mask(layout_of(Branch::Field::Target).width)));
      (void)i.set(Branch::Field::NextCount, program[branch_to[n]].words());
    }
    offset += i.words();
  }
  return true;
}

bool encode_pp_program(ArrayView<const PpInstruction> program, ArrayView<uint32_t> out) {
  if (out.size() < pp_program_words(program)) [[unlikely]] return false;
  uint64_t at = 0;
  for (const PpInstruction& i : program) {
    if (!i.encode(out.subview(at))) [[unlikely]] return false;
    at += i.words();
  }
  return true;
}

}  // namespace hardware::mali_utgard

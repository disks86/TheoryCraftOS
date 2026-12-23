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

// Operand and instruction rules (docs/Hardware/Intel/ExecutionUnitIsa.md sections 6, 11.3, 11.4, 11.5, 11.10.1; checklist D1 to D5). The
// rules are checked in the order of the document's sections; the first one broken is reported. Interpretations where the document leaves a
// detail open are listed in the status file (docs/Hardware/Status/Intel/EuIsa.md, "Open gaps").

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuValidate.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

namespace {

using namespace enums;

constexpr Validation fail(Violation v, Where w = Where::Instruction) { return Validation{v, w}; }
constexpr Validation kOk{};

constexpr Where source_where(uint32_t i) { return static_cast<Where>(static_cast<uint8_t>(Where::Source0) + i); }

bool is_null(const Operand& o) { return o.file == RegFile::Arf && o.nr == arf::kNull; }
bool is_register(const Operand& o) { return o.file != RegFile::Immediate && !is_null(o); }
bool is_acc(const Operand& o) { return o.file == RegFile::Arf && (o.nr & 0xF0u) == arf::kAcc0; }
bool is_scalar_reg(Generation g, const Operand& o) { return has_scalar_register(g) && o.file == RegFile::Arf && (o.nr & 0xF0u) == arf::kScalar; }
bool is_byte(Type t) { return t == Type::B || t == Type::UB; }
bool is_dword_int(Type t) { return t == Type::D || t == Type::UD; }
bool is_int(Type t) { return !type_is_float(t); }
bool is_64bit(Type t) { return type_size(t) == 8; }
bool is_scalar_region(const Region& r) { return r.vstride == 0 && r.width == 1 && r.hstride == 0; }
bool is_logic(Mnemonic m) { return m == Mnemonic::And || m == Mnemonic::Or || m == Mnemonic::Xor || m == Mnemonic::Not; }
bool is_mov_like(Mnemonic m) { return m == Mnemonic::Mov || m == Mnemonic::Movi || m == Mnemonic::Smov; }
bool is_int_division(uint8_t f) { return f == kMathIntDivBoth || f == kMathIntDivQuotient || f == kMathIntDivRemainder; }
bool is_math_macro(uint8_t f) { return f == kMathInvm || f == kMathRsqrtm; }

// The number of sources the instruction really reads: a one-operand MATH function has a null source 1.
uint32_t sources_read(Generation g, const Instruction& inst) { return source_count(g, inst); }

// A raw move: MOV with equal source and destination types and no modifier, so bytes are copied unchanged (6.7, 11.4).
bool is_raw_mov(const Instruction& inst) {
  const Operand& s = inst.src[0];
  return inst.op == Mnemonic::Mov && s.type == inst.dst.type && !s.negate && !s.abs && !inst.saturate;
}

// Mixed float mode (6.7): half floats and floats among the destination and the sources of one instruction (Gen8 and later).
bool is_mixed_float(Generation g, const Instruction& inst) {
  if (g < Generation::Gen8) return false;
  bool hf = false, f = false;
  auto note = [&](const Operand& o) {
    if (!is_register(o) && o.file != RegFile::Immediate) return;
    hf |= o.type == Type::HF;
    f |= o.type == Type::F || o.type == Type::VF;
  };
  note(inst.dst);
  const uint32_t n = sources_read(g, inst);
  for (uint32_t i = 0; i < n && i < 3; ++i) note(inst.src[i]);
  return hf && f;
}

uint32_t grf_count_limit(const DeviceTraits& d) { return register_limit(d.generation, d.registers_per_thread); }

// --- 6.1: Align1 source regions --------------------------------------------------------------------------------------------------------

// The byte offset of channel c of a source relative to its register's start. Three-source Align1 operands have no width field: a stride
// selects consecutive elements c * H, a zero horizontal stride steps by the vertical stride per channel (the <V;1,0> form).
uint32_t element_offset(const Operand& o, uint32_t c, bool three_source) {
  const uint32_t ts = type_size(o.type);
  const Region& r = o.region;
  if (three_source) {
    const uint32_t step = r.hstride != 0 ? r.hstride : r.vstride;
    return o.subnr + c * step * ts;
  }
  const uint32_t w = r.width ? r.width : 1;
  const uint32_t row = c / w, col = c % w;
  return o.subnr + (row * r.vstride + col * r.hstride) * ts;
}

Validation check_span(Generation g, const Operand& o, uint32_t exec, bool three_source, Where where) {
  const uint32_t reg = grf_bytes(g);
  const uint32_t ts = type_size(o.type);
  uint32_t lo = ~0u, hi = 0;
  for (uint32_t c = 0; c < exec; ++c) {
    const uint32_t b = element_offset(o, c, three_source);
    lo = b < lo ? b : lo;
    hi = b + ts > hi ? b + ts : hi;
  }
  if ((hi - 1) / reg - lo / reg + 1 > 2) [[unlikely]]
    return fail(Violation::RegionSpansThreeRegisters, where);
  if (three_source) return kOk;
  // Rule 6, second half: the elements of one row stay in one register (rows end where a new row starts, c mod W == 0).
  const uint32_t w = o.region.width ? o.region.width : 1;
  for (uint32_t first = 0; first < exec; first += w) {
    const uint32_t last = (first + w <= exec ? first + w : exec) - 1;
    const uint32_t a = element_offset(o, first, false), b = element_offset(o, last, false) + ts - 1;
    const uint32_t lo_row = a < b ? a : b, hi_row = a < b ? b : a;
    if (lo_row / reg != hi_row / reg) [[unlikely]]
      return fail(Violation::RegionRowCrossesRegister, where);
  }
  return kOk;
}

Validation check_align1_source(const DeviceTraits& d, const Instruction& inst, const Operand& o, Where where, bool three_source) {
  const Generation g = d.generation;
  const Region& r = o.region;
  const uint32_t exec = inst.exec_size;
  if (o.indirect) {
    // 6.3: a 10-bit signed offset (11 bits from Xe2); VxH is one address per channel, with width 1.
    const int32_t lim = g >= Generation::Xe2 ? 1024 : 512;
    if (o.addr_imm < -lim || o.addr_imm >= lim) [[unlikely]]
      return fail(Violation::IndirectOffsetRange, where);
    if (r.vstride == kVxH) {
      if (r.width != 1) [[unlikely]]
        return fail(Violation::IndirectVxHWidth, where);
      return kOk;
    }
  } else if (r.vstride == kVxH) [[unlikely]] {
    return fail(Violation::IndirectVxHWidth, where);
  }
  if (!three_source) {
    const uint32_t w = r.width, h = r.hstride, v = r.vstride;
    if (exec < w) [[unlikely]]
      return fail(Violation::RegionWidthAboveExecSize, where);
    if (exec == w && h != 0 && v != w * h) [[unlikely]]
      return fail(Violation::RegionVstrideNotWidthTimesHstride, where);
    if (w == 1 && h != 0) [[unlikely]]
      return fail(Violation::RegionWidthOneNonzeroHstride, where);
    if (exec == 1 && w == 1 && (v != 0 || h != 0)) [[unlikely]]
      return fail(Violation::RegionScalarNonzeroStride, where);
    if (v == 0 && h == 0 && w != 1) [[unlikely]]
      return fail(Violation::RegionZeroStridesWidth, where);
  }
  if (o.indirect || o.file != RegFile::Grf) return kOk;   // spans are counted for direct GRF operands (the address of the others is not known)
  return check_span(g, o, exec, three_source, where);
}

// --- 6.1 and 6.2: destinations ------------------------------------------------------------------------------------------------------------

Validation check_destination(const DeviceTraits& d, const Instruction& inst) {
  const Generation g = d.generation;
  const Operand& o = inst.dst;
  if (!is_register(o)) return kOk;
  if (o.indirect) {
    const int32_t lim = g >= Generation::Xe2 ? 1024 : 512;
    if (o.addr_imm < -lim || o.addr_imm >= lim) [[unlikely]]
      return fail(Violation::IndirectOffsetRange, Where::Destination);
  }
  if (inst.align16) {
    if (o.hstride != 1) [[unlikely]]
      return fail(Violation::Align16DestinationStride, Where::Destination);
    return kOk;
  }
  if (o.hstride == 0) [[unlikely]]
    return fail(Violation::DestinationZeroStride, Where::Destination);
  const uint32_t exec = inst.exec_size;
  const uint32_t ts = type_size(o.type);
  if (!o.indirect && o.file == RegFile::Grf) {
    const uint32_t reg = grf_bytes(g);
    const uint32_t end = o.subnr + (exec - 1) * o.hstride * ts + ts;
    if ((end - 1) / reg - o.subnr / reg + 1 > 2) [[unlikely]]
      return fail(Violation::DestinationSpansThreeRegisters, Where::Destination);
  }
  if (exec == 1) return kOk;
  // Packed bytes are written only by a raw MOV (6.7).
  if (is_byte(o.type) && o.hstride == 1 && !is_raw_mov(inst)) [[unlikely]]
    return fail(Violation::PackedByteDestination, Where::Destination);
  // The destination stride matches the execution type when the destination is narrower (6.1). Mixed float destinations (packed half
  // floats of a float operation) and raw moves have their own rules.
  const Type et = execution_type(g, inst);
  const uint32_t es = type_size(et);
  const bool mixed_half = o.type == Type::HF && type_is_float(et) && g >= Generation::Gen8;
  if (ts < es && !mixed_half && !is_raw_mov(inst) && o.hstride * ts != es) [[unlikely]]
    return fail(Violation::DestinationStrideNotTypeRatio, Where::Destination);
  return kOk;
}

// --- 6.2: Align16 sources ---------------------------------------------------------------------------------------------------------------

Validation check_align16_source(Generation g, const Operand& o, Where where, bool three_source) {
  if (three_source) {
    // Subregister stored as bytes / 4, plus bit 1 of the offset from Gen8 (11.2.1).
    const uint32_t align = g >= Generation::Gen8 ? 2u : 4u;
    if (o.subnr % align != 0) [[unlikely]]
      return fail(Violation::Align16Subregister, where);
    return kOk;
  }
  const uint32_t v = o.region.vstride;
  const bool v_ok = v == 0 || v == 4 || (v == 2 && is_64bit(o.type) && g >= Generation::Gen7_5);
  if (!v_ok) [[unlikely]]
    return fail(Violation::Align16VerticalStride, where);
  if (o.subnr % 16 != 0) [[unlikely]]
    return fail(Violation::Align16Subregister, where);
  return kOk;
}

// --- 6.8: the scalar register -------------------------------------------------------------------------------------------------------------

Validation check_scalar_register(Generation g, const Instruction& inst, uint32_t nsrc) {
  if (!has_scalar_register(g)) return kOk;
  const bool dst_s0 = is_scalar_reg(g, inst.dst);
  for (uint32_t i = 0; i < nsrc && i < 3; ++i) {
    const Operand& s = inst.src[i];
    if (!is_scalar_reg(g, s)) continue;
    // s0 is read only as source 0 of MOV (scalar region, the destination's type), SEND and SENDC (and SENDG/SENDGC on Xe3P).
    if (is_send(inst.op) && i == 0) continue;
    if (inst.op != Mnemonic::Mov || i != 0 || !is_scalar_region(s.region) || s.type != inst.dst.type || dst_s0 || s.indirect) [[unlikely]]
      return fail(Violation::ScalarSource, source_where(i));
  }
  if (!dst_s0) return kOk;
  const Operand& d = inst.dst;
  const bool type_ok = d.type == Type::W || d.type == Type::UW || d.type == Type::D || d.type == Type::UD || d.type == Type::Q || d.type == Type::UQ;
  if (inst.op != Mnemonic::Mov || !type_ok || d.indirect) [[unlikely]]
    return fail(Violation::ScalarDestination, Where::Destination);
  // Within one half of s0: the lower or the upper eight doublewords.
  const uint32_t ts = type_size(d.type);
  const uint32_t end = d.subnr + (inst.exec_size - 1u) * d.hstride * ts + ts;
  if (end > 64 || d.subnr / 32 != (end - 1) / 32) [[unlikely]]
    return fail(Violation::ScalarDestination, Where::Destination);
  if (inst.src[0].file == RegFile::Immediate && (inst.exec_size != 1 || inst.cond_modifier != 0)) [[unlikely]]
    return fail(Violation::ScalarDestination, Where::Destination);
  return kOk;
}

// --- 11.10.1: SEND --------------------------------------------------------------------------------------------------------------------

Validation check_send(const DeviceTraits& d, const Instruction& inst) {
  const Generation g = d.generation;
  const SendFields& m = inst.send;
  const bool sendg = inst.op == Mnemonic::Sendg || inst.op == Mnemonic::Sendgc;
  if (is_scalar_reg(g, inst.dst)) [[unlikely]]
    return fail(Violation::ScalarDestination, Where::Destination);
  if (is_scalar_reg(g, inst.src[1])) [[unlikely]]
    return fail(Violation::ScalarSource, Where::Source1);
  uint32_t mlen = 0, ex_mlen = 0, rlen = 0;
  bool lengths_known = false;
  if (sendg) {
    mlen = m.src0_len;
    ex_mlen = m.src1_len;
    lengths_known = true;
    if (mlen > kMaxMessageLength || ex_mlen > max_extended_length(g)) [[unlikely]]
      return fail(Violation::SendLength);
  } else if (const Optional<MessageLengths> l = message_lengths(g, inst); l.has_value()) {
    mlen = l.value().mlen;
    ex_mlen = l.value().ex_mlen;
    rlen = l.value().rlen;
    lengths_known = true;
    const uint32_t max_rlen = g == Generation::Gen4 || g == Generation::G45 ? kMaxResponseLengthGen4 : kMaxResponseLength;
    if (mlen > kMaxMessageLength || rlen > max_rlen || ex_mlen > max_extended_length(g)) [[unlikely]]
      return fail(Violation::SendLength);
    // The destination is the first response register, or null when there is no response (rule 2).
    if ((rlen == 0) != is_null(inst.dst)) [[unlikely]]
      return fail(Violation::SendResponse, Where::Destination);
  }
  // Gather send (6.8): s0.K lists the payload registers, one byte each.
  if (is_scalar_reg(g, inst.src[0])) {
    const uint32_t k = inst.src[0].subnr;
    if ((k & 1u) != 0 || !is_null(inst.src[1])) [[unlikely]]
      return fail(Violation::GatherList, Where::Source0);
    if (lengths_known && k + mlen > 64) [[unlikely]]
      return fail(Violation::GatherList, Where::Source0);
  }
  if (!lengths_known) return kOk;
  // Every register of the payload and the response exists (MRFs: m0 to m15).
  const uint32_t grfs = grf_count_limit(d);
  const Operand& s0 = inst.src[0];
  if (s0.file == RegFile::Grf && mlen > grfs - (s0.nr < grfs ? s0.nr : grfs)) [[unlikely]]
    return fail(Violation::SendRegisterRange, Where::Source0);
  if (s0.file == RegFile::Mrf && mlen > 16u - (s0.nr < 16 ? s0.nr : 16u)) [[unlikely]]
    return fail(Violation::SendRegisterRange, Where::Source0);
  if (g <= Generation::Gen5 && mlen > 16u - m.base_mrf) [[unlikely]]
    return fail(Violation::SendRegisterRange, Where::Source0);
  const Operand& s1 = inst.src[1];
  if (s1.file == RegFile::Grf && ex_mlen > grfs - (s1.nr < grfs ? s1.nr : grfs)) [[unlikely]]
    return fail(Violation::SendRegisterRange, Where::Source1);
  if (inst.dst.file == RegFile::Grf && rlen > grfs - (inst.dst.nr < grfs ? inst.dst.nr : grfs)) [[unlikely]]
    return fail(Violation::SendRegisterRange, Where::Destination);
  if (!eot_payload_ok(d, inst)) [[unlikely]]
    return fail(Violation::SendEotPayload, Where::Source0);
  return kOk;
}

// --- 11.5: MATH ------------------------------------------------------------------------------------------------------------------------

bool math_function_exists(Generation g, uint8_t f) {
  if (f >= 1 && f <= 7) return true;
  if (f == kMathFdiv || f == kMathPow || is_int_division(f)) return g < Generation::Gen12_5;
  if (is_math_macro(f)) return g >= Generation::Gen8;
  return false;   // 0, and 8 (SINCOS, the Gen4/5 shared function only)
}

bool math_takes_two(uint8_t f) { return f == kMathFdiv || f == kMathPow || is_int_division(f) || f == kMathInvm; }

Validation check_math(const DeviceTraits& d, const Instruction& inst) {
  const Generation g = d.generation;
  const uint8_t f = inst.math_function;
  if (!math_function_exists(g, f)) [[unlikely]]
    return fail(Violation::MathFunction);
  if (inst.saturate) [[unlikely]]
    return fail(Violation::MathSaturate);
  if (g <= Generation::Gen7_5 && inst.exec_size > 8) [[unlikely]]
    return fail(Violation::MathExecSize);
  const Operand& dst = inst.dst;
  const Operand& s0 = inst.src[0];
  const Operand& s1 = inst.src[1];
  if (dst.file == RegFile::Mrf) [[unlikely]]
    return fail(Violation::MathOperandForm, Where::Destination);
  if (s0.file == RegFile::Immediate) [[unlikely]]
    return fail(Violation::MathOperandForm, Where::Source0);
  // One-operand functions: source 1 is null with source 0's type (rule 1). RSQRTM may carry a second operand that is ignored.
  if (math_takes_two(f)) {
    if (is_null(s1)) [[unlikely]]
      return fail(Violation::MathSecondOperand, Where::Source1);
  } else if (f != kMathRsqrtm && (!is_null(s1) || s1.type != s0.type)) [[unlikely]] {
    return fail(Violation::MathSecondOperand, Where::Source1);
  }
  if (s1.file == RegFile::Immediate && (!is_int_division(f) || g < Generation::Gen8)) [[unlikely]]
    return fail(Violation::MathImmediate, Where::Source1);
  // Types (rule 2, 6.7).
  const bool two = !is_null(s1);
  const Type types[3] = {dst.type, s0.type, s1.type};
  const Where wheres[3] = {Where::Destination, Where::Source0, Where::Source1};
  for (uint32_t i = 0; i < (two ? 3u : 2u); ++i) {
    const Type t = types[i];
    bool ok;
    if (is_int_division(f)) ok = is_dword_int(t);
    else if (is_math_macro(f)) ok = t == Type::F || (t == Type::DF && d.float64);
    else ok = t == Type::F || (t == Type::HF && g >= Generation::Gen9);
    if (!ok) [[unlikely]]
      return fail(Violation::MathTypes, wheres[i]);
    if (g >= Generation::Gen12_5 && t != dst.type) [[unlikely]]
      return fail(Violation::MathTypes, wheres[i]);
  }
  // Gen6: GRF operands with stride 1, no modifiers (rule 3).
  if (g == Generation::Gen6) {
    if (dst.file != RegFile::Grf || dst.hstride != 1) [[unlikely]]
      return fail(Violation::MathOperandForm, Where::Destination);
    for (uint32_t i = 0; i < (two ? 2u : 1u); ++i) {
      const Operand& s = inst.src[i];
      if (s.file != RegFile::Grf || s.region.hstride != 1) [[unlikely]]
        return fail(Violation::MathOperandForm, source_where(i));
    }
  }
  return kOk;
}

// --- 11.4: CSEL ----------------------------------------------------------------------------------------------------------------------

Validation check_csel(const Instruction& inst, Generation g) {
  const Type dt = inst.dst.type;
  bool type_ok;
  if (g == Generation::Gen8) type_ok = dt == Type::F || dt == Type::HF || dt == Type::D || dt == Type::W;
  else if (g == Generation::Gen9) type_ok = dt == Type::F;
  else type_ok = dt == Type::F || dt == Type::HF || dt == Type::D || dt == Type::UD || dt == Type::W || dt == Type::UW;
  if (!type_ok) [[unlikely]]
    return fail(Violation::CselForm, Where::Destination);
  if (g == Generation::Gen8 && !inst.align16) [[unlikely]]
    return fail(Violation::CselForm);
  for (uint32_t i = 0; i < 3; ++i) {
    const Operand& s = inst.src[i];
    const bool same = g <= Generation::Gen9 ? s.type == dt
                                            : (type_is_float(s.type) == type_is_float(dt) && type_size(s.type) == type_size(dt));
    if (!same) [[unlikely]]
      return fail(Violation::CselForm, source_where(i));
    if (g == Generation::Gen11 && s.file == RegFile::Immediate) [[unlikely]]
      return fail(Violation::CselForm, source_where(i));
  }
  return kOk;
}

// --- Conditions and predicates (6.5) ---------------------------------------------------------------------------------------------------

bool condition_allowed(Generation g, const Instruction& inst) {
  switch (inst.op) {
    case Mnemonic::Math:   // the field holds the function
    case Mnemonic::Sync:
    case Mnemonic::Wait:
    case Mnemonic::Nop:
    case Mnemonic::Nenop:
    case Mnemonic::Illegal:
    case Mnemonic::Dpas:
    case Mnemonic::Smov:
      return false;
    case Mnemonic::Sel:
      return g >= Generation::Gen6;
    case Mnemonic::If:
      return g == Generation::Gen6;   // the embedded comparison (11.6.1)
    default:
      return !is_branch(inst.op) && !is_send(inst.op);
  }
}

Validation check_predicate(Generation g, const Instruction& inst) {
  const uint32_t limit = g >= Generation::Xe2 ? 3u : (inst.align16 ? 7u : 13u);
  if (inst.pred_control > limit) [[unlikely]]
    return fail(Violation::PredicateCode);
  return kOk;
}

Validation check_condition(Generation g, const Instruction& inst) {
  const uint8_t cm = inst.cond_modifier;
  const Mnemonic op = inst.op;
  if (op == Mnemonic::Bfn) {
    if (cm > 3) [[unlikely]]
      return fail(Violation::BfnCondition);
    return kOk;
  }
  if ((op == Mnemonic::Cmp || op == Mnemonic::Cmpn || op == Mnemonic::Csel) && cm == 0) [[unlikely]]
    return fail(Violation::ConditionRequired);
  if (op == Mnemonic::Csel && inst.pred_control != 0) [[unlikely]]
    return fail(Violation::PredicateNotAllowed);
  if (cm == 0) return kOk;
  if (!condition_allowed(g, inst) || cm > 9 || (cm == 7 && g > Generation::Gen5)) [[unlikely]]
    return fail(Violation::ConditionNotAllowed);
  if (op == Mnemonic::Sel && inst.pred_control != 0) [[unlikely]]
    return fail(Violation::ConditionWithPredicate);
  if (is_logic(op) && (cm == kConditionOv || cm == kConditionUn)) [[unlikely]]
    return fail(Violation::LogicOverflowUnordered);
  if (g >= Generation::Gen12 && inst.src[0].file == RegFile::Immediate && is_64bit(inst.src[0].type)) [[unlikely]]
    return fail(Violation::ConditionWith64BitImmediate, Where::Source0);
  return kOk;
}

// --- Source modifiers (6.4) -------------------------------------------------------------------------------------------------------------

Validation check_modifiers(Generation g, const Instruction& inst, uint32_t nsrc) {
  for (uint32_t i = 0; i < nsrc && i < 3; ++i) {
    const Operand& s = inst.src[i];
    if (!s.negate && !s.abs) continue;
    const Where w = source_where(i);
    if (s.file == RegFile::Immediate) [[unlikely]]
      return fail(Violation::ModifierOnImmediate, w);
    const bool forbidden = inst.op == Mnemonic::Bfn || inst.op == Mnemonic::Smov || inst.op == Mnemonic::Dpas ||
                           (inst.op == Mnemonic::Math && (is_int_division(inst.math_function) || g == Generation::Gen6));
    if (forbidden) [[unlikely]]
      return fail(Violation::ModifierNotAllowed, w);
    if (is_logic(inst.op) && g >= Generation::Gen8) {
      if (s.abs) [[unlikely]]
        return fail(Violation::AbsOnLogic, w);
      if (is_acc(s)) [[unlikely]]
        return fail(Violation::ModifierOnLogicAccumulator, w);
    }
  }
  return kOk;
}

// --- Accumulator (6.6, 11.4) ------------------------------------------------------------------------------------------------------------

Validation check_accumulator(Generation g, const Instruction& inst, uint32_t nsrc, bool mixed) {
  if (inst.acc_wr_control && !has_acc_wr_control(g)) [[unlikely]]
    return fail(Violation::AccWrControlNotInGeneration);
  // The math macros (INVM, RSQRTM, MADM) name the extended-precision accumulators in any position.
  const bool macro = inst.op == Mnemonic::Madm || (inst.op == Mnemonic::Math && is_math_macro(inst.math_function));
  if (is_acc(inst.dst) && inst.align16 && !macro) [[unlikely]]
    return fail(Violation::AccumulatorPosition, Where::Destination);
  for (uint32_t i = 0; i < nsrc && i < 3; ++i) {
    const Operand& s = inst.src[i];
    if (!is_acc(s)) continue;
    const Where w = source_where(i);
    if (inst.op == Mnemonic::Math) {
      if (!is_math_macro(inst.math_function) || g >= Generation::Xe2) [[unlikely]]
        return fail(Violation::AccumulatorSourceNotAllowed, w);
      continue;
    }
    if (macro) continue;
    if (i != 0 || inst.align16) [[unlikely]]
      return fail(Violation::AccumulatorPosition, w);
    if (inst.op == Mnemonic::Mul && is_int(s.type)) [[unlikely]]
      return fail(Violation::AccumulatorSourceNotAllowed, w);
    if (mixed && inst.align16) [[unlikely]]
      return fail(Violation::AccumulatorSourceNotAllowed, w);
  }
  return kOk;
}

// --- 6.7 --------------------------------------------------------------------------------------------------------------------------------

Validation check_restricted_64bit(const Instruction& inst, uint32_t nsrc) {
  bool wide = is_register(inst.dst) && is_64bit(inst.dst.type);
  for (uint32_t i = 0; i < nsrc && i < 3; ++i) wide |= (is_register(inst.src[i]) || inst.src[i].file == RegFile::Immediate) && is_64bit(inst.src[i].type);
  const bool dword_mul = inst.op == Mnemonic::Mul && is_dword_int(inst.src[0].type) && is_dword_int(inst.src[1].type);
  if (!wide && !dword_mul) return kOk;
  if (inst.no_dd_check || inst.no_dd_clear) [[unlikely]]
    return fail(Violation::Restricted64Bit);
  const Operand& dst = inst.dst;
  if (is_register(dst) && (dst.indirect || dst.file == RegFile::Arf)) [[unlikely]]
    return fail(Violation::Restricted64Bit, Where::Destination);
  for (uint32_t i = 0; i < nsrc && i < 3; ++i) {
    const Operand& s = inst.src[i];
    const Where w = source_where(i);
    if (!is_register(s)) continue;
    if (s.indirect || s.file == RegFile::Arf) [[unlikely]]
      return fail(Violation::Restricted64Bit, w);
    if (inst.align16 || is_scalar_region(s.region)) continue;
    const Region& r = s.region;
    if (r.vstride != r.width * r.hstride) [[unlikely]]
      return fail(Violation::Restricted64Bit, w);
    if (is_register(dst)) {
      // Matching subregister offsets and the same byte stride as the destination ("aligned to the same quadword").
      if (s.subnr != dst.subnr || r.hstride * type_size(s.type) != dst.hstride * type_size(dst.type)) [[unlikely]]
        return fail(Violation::Restricted64Bit, w);
    }
  }
  return kOk;
}

Validation check_mixed_sizes(const DeviceTraits& d, const Instruction& inst, uint32_t nsrc, bool mixed, bool three_source) {
  const Generation g = d.generation;
  const Operand& dst = inst.dst;
  // Integer doubleword MUL: no saturate, no condition modifier.
  if (inst.op == Mnemonic::Mul && (is_dword_int(inst.src[0].type) || is_dword_int(inst.src[1].type)) && is_int(dst.type) &&
      type_size(dst.type) >= 2 && (inst.saturate || inst.cond_modifier != 0)) [[unlikely]]
    return fail(Violation::DwordMulSaturateOrCondition);
  if (mixed && g <= Generation::Gen12_5) {
    // Mixed float mode, 32-byte registers: SIMD8 with a float or packed half-float destination, packed half floats in one aligned
    // 16-byte block, no indirect operand.
    const bool packed_half = dst.type == Type::HF && dst.hstride == 1;
    if ((dst.type == Type::F || packed_half) && inst.exec_size > 8) [[unlikely]]
      return fail(Violation::MixedFloatExecSize);
    if (packed_half && is_register(dst) && !dst.indirect && dst.subnr % 16 != 0) [[unlikely]]
      return fail(Violation::MixedFloatHalfAlignment, Where::Destination);
    if (dst.indirect) [[unlikely]]
      return fail(Violation::IndirectNotAllowed, Where::Destination);
    for (uint32_t i = 0; i < nsrc && i < 3; ++i)
      if (inst.src[i].indirect) [[unlikely]]
        return fail(Violation::IndirectNotAllowed, source_where(i));
  }
  // Conversions between integers and half floats: a doubleword-aligned destination with a doubleword stride.
  if (g >= Generation::Gen8 && is_register(dst) && nsrc >= 1) {
    const Type st = inst.src[0].type;
    const bool conv = (dst.type == Type::HF && is_int(st) && !type_is_vector_immediate(st)) || (st == Type::HF && is_int(dst.type));
    if (conv && type_size(dst.type) < 4 && inst.exec_size > 1 && (dst.subnr % 4 != 0 || dst.hstride * type_size(dst.type) != 4)) [[unlikely]]
      return fail(Violation::IntegerHalfConversion, Where::Destination);
  }
  // Gen12 and later: byte sources 1 (and 2 of a three-source instruction) only as scalars.
  if (g >= Generation::Gen12) {
    for (uint32_t i = 1; i < nsrc && i < 3; ++i) {
      if (i == 2 && !three_source) continue;
      const Operand& s = inst.src[i];
      if (is_register(s) && is_byte(s.type) && !is_scalar_region(s.region)) [[unlikely]]
        return fail(Violation::ByteRegionSource, source_where(i));
    }
  }
  // Xe3P: source 1 has no region, only a scalar bit: a full vector source 1 advances with the destination's byte stride.
  if (g >= Generation::Xe3P && nsrc >= 2 && is_register(dst) && inst.exec_size > 1) {
    const Operand& s = inst.src[1];
    if (is_register(s) && !is_scalar_region(s.region) && type_size(s.type) != dst.hstride * type_size(dst.type)) [[unlikely]]
      return fail(Violation::Xe3pSource1Stride, Where::Source1);
  }
  return kOk;
}

// --- 11.3: immediates ----------------------------------------------------------------------------------------------------------------

Validation check_immediates(const DeviceTraits& d, const Instruction& inst, uint32_t nsrc, bool three_source) {
  const Generation g = d.generation;
  const Format fmt = format_of(inst.op);
  Type vector = Type::UD;
  bool has_vector = false;
  for (uint32_t i = 0; i < nsrc && i < 3; ++i) {
    const Operand& s = inst.src[i];
    if (s.file != RegFile::Immediate) continue;
    const Where w = source_where(i);
    if (is_byte(s.type)) [[unlikely]]
      return fail(Violation::ImmediateType, w);
    bool position;
    if (fmt == Format::OneSource) position = i == 0;
    else if (fmt == Format::TwoSources) position = i == 1;
    else if (three_source) position = !inst.align16 && g >= Generation::Gen11 && (i == 0 || i == 2);
    else position = false;
    if (!position) [[unlikely]]
      return fail(Violation::ImmediatePosition, w);
    if (is_64bit(s.type)) {
      if (g < Generation::Gen8 && inst.op != Mnemonic::Dim) [[unlikely]]
        return fail(Violation::ImmediateType, w);
      if (inst.op != Mnemonic::Mov && inst.op != Mnemonic::Dim) [[unlikely]]
        return fail(Violation::ImmediatePosition, w);
    }
    if (type_is_vector_immediate(s.type)) {
      vector = s.type;
      has_vector = true;
    }
  }
  if (has_vector && is_register(inst.dst)) {
    const Operand& dst = inst.dst;
    const uint32_t stride = vector == Type::VF ? 4u : 2u;
    if (dst.subnr % 16 != 0 || dst.hstride * type_size(dst.type) != stride) [[unlikely]]
      return fail(Violation::VectorImmediateDestination, Where::Destination);
  }
  return kOk;
}

}  // namespace

const char* violation_name(Violation v) {
  static constexpr const char* kNames[kViolationCount] = {
      "none",
      "region: width above execution size",
      "region: vertical stride is not width x horizontal stride",
      "region: width 1 with a nonzero horizontal stride",
      "region: scalar with a nonzero stride",
      "region: zero strides with width above 1",
      "region: spans more than two registers",
      "region: a row crosses a register boundary",
      "destination: zero stride",
      "destination: spans more than two registers",
      "destination: stride is not the execution type ratio",
      "destination: packed bytes outside a raw MOV",
      "Align16 not in this generation",
      "Align16: vertical stride",
      "Align16: subregister",
      "Align16: destination stride",
      "indirect operand not allowed",
      "indirect offset out of range",
      "VxH needs an indirect operand of width 1",
      "modifier on an immediate",
      "absolute value on a logic instruction",
      "source modifier not allowed",
      "modifier on the accumulator source of a logic instruction",
      "condition modifier required",
      "condition modifier not allowed",
      "condition modifier together with a predicate",
      "overflow or unordered condition on a logic instruction",
      "condition modifier with a 64-bit immediate",
      "predicate code",
      "predicate not allowed",
      "accumulator write control not in this generation",
      "accumulator in this position",
      "accumulator source not allowed",
      "MACH without the MUL writing the accumulator",
      "MUL before MACH: source 1 must be a UW view with stride 2",
      "Cherryview/Broxton 64-bit restriction",
      "doubleword MUL with saturate or condition",
      "mixed float: execution size",
      "mixed float: packed half-float alignment",
      "integer/half-float conversion: destination alignment or stride",
      "byte source with a region",
      "Xe3P: source 1 and destination strides differ",
      "scalar register destination",
      "scalar register source",
      "gather list",
      "immediate in this position",
      "immediate type",
      "destination of a vector immediate",
      "MATH: function",
      "MATH: types",
      "MATH: second operand",
      "MATH: immediate",
      "MATH: operand form",
      "MATH: execution size",
      "MATH: saturate",
      "CSEL: form",
      "BFN: condition",
      "SEND: length",
      "SEND: response",
      "SEND: register range",
      "SEND: end-of-thread payload",
  };
  const uint32_t i = static_cast<uint32_t>(v);
  return i < kViolationCount ? kNames[i] : "?";
}

Type execution_type(Generation g, const Instruction& inst) {
  const uint32_t n = sources_read(g, inst);
  bool any = false;
  Type best = inst.dst.type;
  uint32_t best_size = 0;
  bool best_float = false;
  for (uint32_t i = 0; i < n && i < 3; ++i) {
    const Operand& s = inst.src[i];
    if (!is_register(s) && s.file != RegFile::Immediate) continue;
    Type t = s.type;
    switch (t) {
      case Type::V: t = Type::W; break;
      case Type::UV: t = Type::UW; break;
      case Type::VF: t = Type::F; break;
      case Type::B: t = Type::W; break;
      case Type::UB: t = Type::UW; break;
      default: break;
    }
    const uint32_t size = type_size(t);
    const bool fl = type_is_float(t);
    if (!any || size > best_size || (size == best_size && fl && !best_float)) {
      best = t;
      best_size = size;
      best_float = fl;
      any = true;
    }
  }
  return best;
}

Validation validate(const DeviceTraits& device, const Instruction& inst) {
  const Generation g = device.generation;
  const Format fmt = format_of(inst.op);
  if (fmt == Format::Nop || fmt == Format::Illegal) return kOk;
  // An execution size the encoder refuses is left to it: the rules below count channels.
  if (!exec_size_code(inst.exec_size).has_value()) [[unlikely]]
    return kOk;
  Validation v;
  if ((v = check_predicate(g, inst)) != kOk) [[unlikely]]
    return v;
  if (inst.align16 && !has_align16(g)) [[unlikely]]
    return fail(Violation::Align16NotInGeneration);
  if (is_branch(inst.op)) {
    if (inst.cond_modifier != 0 && !condition_allowed(g, inst)) [[unlikely]]
      return fail(Violation::ConditionNotAllowed);
    return kOk;
  }
  if (is_send(inst.op)) return check_send(device, inst);
  const bool three_source = fmt == Format::ThreeSources || fmt == Format::Dpas;
  const uint32_t nsrc = source_count(g, inst);
  const bool mixed = is_mixed_float(g, inst);

  // 6.3: where indirect operands may appear.
  if (inst.dst.indirect && (!is_mov_like(inst.op) || three_source)) [[unlikely]]
    return fail(Violation::IndirectNotAllowed, Where::Destination);
  for (uint32_t i = 0; i < nsrc && i < 3; ++i)
    if (inst.src[i].indirect && three_source) [[unlikely]]
      return fail(Violation::IndirectNotAllowed, source_where(i));

  // 6.1, 6.2: regions.
  if (fmt != Format::Dpas) {
    for (uint32_t i = 0; i < nsrc && i < 3; ++i) {
      const Operand& s = inst.src[i];
      if (!is_register(s)) continue;
      if (inst.op == Mnemonic::Math && i == 1 && is_null(s)) continue;
      v = inst.align16 ? check_align16_source(g, s, source_where(i), three_source)
                       : check_align1_source(device, inst, s, source_where(i), three_source);
      if (v != kOk) [[unlikely]]
        return v;
    }
    if (inst.align16 && three_source && is_register(inst.dst) && inst.dst.subnr % 4 != 0) [[unlikely]]
      return fail(Violation::Align16Subregister, Where::Destination);
    if (inst.align16 && !three_source && is_register(inst.dst) && !inst.dst.indirect && inst.dst.subnr % 16 != 0) [[unlikely]]
      return fail(Violation::Align16Subregister, Where::Destination);
    if ((v = check_destination(device, inst)) != kOk) [[unlikely]]
      return v;
  }
  if ((v = check_modifiers(g, inst, nsrc)) != kOk) [[unlikely]]
    return v;
  if ((v = check_condition(g, inst)) != kOk) [[unlikely]]
    return v;
  if ((v = check_accumulator(g, inst, nsrc, mixed)) != kOk) [[unlikely]]
    return v;
  if (device.restricted_64bit && (v = check_restricted_64bit(inst, nsrc)) != kOk) [[unlikely]]
    return v;
  if ((v = check_mixed_sizes(device, inst, nsrc, mixed, three_source)) != kOk) [[unlikely]]
    return v;
  if ((v = check_scalar_register(g, inst, nsrc)) != kOk) [[unlikely]]
    return v;
  if ((v = check_immediates(device, inst, nsrc, three_source)) != kOk) [[unlikely]]
    return v;
  if (inst.op == Mnemonic::Math && (v = check_math(device, inst)) != kOk) [[unlikely]]
    return v;
  if (inst.op == Mnemonic::Csel && (v = check_csel(inst, g)) != kOk) [[unlikely]]
    return v;
  return kOk;
}

ProgramValidation validate_program(const DeviceTraits& device, ArrayView<const Instruction> code) {
  const Generation g = device.generation;
  for (uint32_t i = 0; i < code.size(); ++i) {
    const Instruction& inst = code[i];
    const Validation v = validate(device, inst);
    if (!v.ok()) [[unlikely]]
      return ProgramValidation{v, i};
    if (inst.op != Mnemonic::Mach) continue;
    // 6.6, 11.4: MACH completes the MUL that wrote the accumulator just before it.
    const Instruction* prev = i > 0 ? &code[i - 1] : nullptr;
    const bool mul_acc = prev && prev->op == Mnemonic::Mul && (is_acc(prev->dst) || prev->acc_wr_control);
    if (!mul_acc) [[unlikely]]
      return ProgramValidation{fail(Violation::MachWithoutAccumulatorMul), i};
    if (g >= Generation::Gen7 && is_dword_int(prev->src[0].type)) {
      const Operand& s1 = prev->src[1];
      const bool word = s1.type == Type::UW || s1.type == Type::W;
      const bool view = s1.file == RegFile::Immediate || is_scalar_region(s1.region) || s1.region.hstride == 2;
      if (!word || !view) [[unlikely]]
        return ProgramValidation{fail(Violation::MulForMachSource1, Where::Source1), i - 1};
    }
  }
  return ProgramValidation{};
}

}  // namespace hardware::intel_eu

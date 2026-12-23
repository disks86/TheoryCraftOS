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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOperands.hpp"

namespace hardware::amd_isa {

namespace {

// 5.1 and 5.3: the float inline constants 240-247 and 248 (1/(2*pi)) in each float size.
constexpr uint32_t kFloat32[9] = {0x3F000000u, 0xBF000000u, 0x3F800000u, 0xBF800000u, 0x40000000u, 0xC0000000u, 0x40800000u, 0xC0800000u, 0x3E22F983u};
constexpr uint16_t kFloat16[9] = {0x3800u, 0xB800u, 0x3C00u, 0xBC00u, 0x4000u, 0xC000u, 0x4400u, 0xC400u, 0x3118u};
// bf16 is the high half of the f32 pattern; the document gives 0.5 = 0x3F00 and 1/(2*pi) = 0x3E22.
constexpr uint16_t kBfloat16[9] = {0x3F00u, 0xBF00u, 0x3F80u, 0xBF80u, 0x4000u, 0xC000u, 0x4080u, 0xC080u, 0x3E22u};
// f64: the doubles of the same values. 1/(2*pi) as a double (0x3FC45F306DC9C882) is the IEEE value of the constant; the document gives
// only its f32 and f16 forms (open gap in the status file).
constexpr uint64_t kFloat64[9] = {0x3FE0000000000000ull, 0xBFE0000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull,
                                  0x4000000000000000ull, 0xC000000000000000ull, 0x4010000000000000ull, 0xC010000000000000ull,
                                  0x3FC45F306DC9C882ull};

constexpr uint16_t kVccLo = 106, kM0Old = 124, kM0New = 125, kExecLo = 126, kInlineZero = 128, kFloatFirst = 240, kInvTwoPi = 248;
constexpr uint16_t kVccz = 251, kExecz = 252, kScc = 253, kLdsDirect = 254;

constexpr bool gfx(const IsaTarget& t, GfxLevel first, GfxLevel last) { return at_least(t, first) && !at_least(t, static_cast<GfxLevel>(static_cast<uint8_t>(last) + 1)); }
constexpr bool after_or_at(const IsaTarget& t, GfxLevel first) { return at_least(t, first); }

uint16_t m0_code(const IsaTarget& t) { return at_least(t, GfxLevel::Gfx11) ? kM0New : kM0Old; }
// NULL: 125 on GFX10/10.3, 124 on GFX11+, none before.
int32_t null_code(const IsaTarget& t) {
  if (below(t, GfxLevel::Gfx10)) return -1;
  return at_least(t, GfxLevel::Gfx11) ? 124 : 125;
}
uint32_t ttmp_base(const IsaTarget& t) { return at_least(t, GfxLevel::Gfx9) ? 108u : 112u; }
uint32_t ttmp_count(const IsaTarget& t) { return at_least(t, GfxLevel::Gfx9) ? 16u : 12u; }
uint32_t sgpr_count(const IsaTarget& t) { return below(t, GfxLevel::Gfx8) ? 104u : 106u; }

uint64_t sign_extend(int32_t value, OperandSize size) {
  const uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(value));
  if (size == OperandSize::Bits16) return v & 0xFFFFu;
  if (size == OperandSize::Bits32) return v & 0xFFFFFFFFu;
  return v;
}

}  // namespace

const char* operand_status_name(OperandStatus status) {
  static constexpr const char* kNames[] = {"ok", "not on this generation", "out of range", "not allowed in this field"};
  const uint32_t i = static_cast<uint8_t>(status);
  return i < 4 ? kNames[i] : "?";
}

uint64_t inline_float_bits(uint32_t which, OperandSize size) {
  if (which > 8) [[unlikely]] return 0;
  if (size == OperandSize::Bits16) return kFloat16[which];
  if (size == OperandSize::Bits32) return kFloat32[which];
  return kFloat64[which];
}

uint16_t inline_bf16_bits(uint32_t which) { return which <= 8 ? kBfloat16[which] : 0; }

OperandStatus encode_operand(const IsaTarget& t, const Operand& op, Slot slot, EncodedOperand* out) {
  out->literal_dwords = 0;
  const bool dst = slot == Slot::ScalarDst;
  const bool vgpr_only = slot == Slot::VgprOnly;
  if (vgpr_only && op.kind != OperandKind::Vgpr) [[unlikely]] return OperandStatus::WrongSlot;
  uint16_t code = 0;
  switch (op.kind) {
    case OperandKind::Vgpr: {
      if (slot == Slot::ScalarDst || slot == Slot::ScalarSrc) [[unlikely]] return OperandStatus::WrongSlot;
      const uint32_t limit = t.level == GfxLevel::Gfx12_5 ? 1024u : 256u;
      if (op.index >= limit) [[unlikely]] return OperandStatus::OutOfRange;
      uint32_t low = op.index & 0xFFu;
      if (op.high) {
        if (below(t, GfxLevel::Gfx11)) [[unlikely]] return OperandStatus::NotOnTarget;
        if (low >= 128) [[unlikely]] return OperandStatus::OutOfRange;
        low |= 0x80u;
      }
      out->code = static_cast<uint16_t>(vgpr_only ? low : kOperandVgpr0 + low);
      return OperandStatus::Ok;
    }
    case OperandKind::Sgpr:
      if (op.index >= sgpr_count(t)) [[unlikely]] return OperandStatus::OutOfRange;
      code = op.index;
      break;
    case OperandKind::Ttmp:
      if (op.index >= ttmp_count(t)) [[unlikely]] return OperandStatus::OutOfRange;
      code = static_cast<uint16_t>(ttmp_base(t) + op.index);
      break;
    case OperandKind::VccLo: code = kVccLo; break;
    case OperandKind::VccHi: code = kVccLo + 1; break;
    case OperandKind::ExecLo: code = kExecLo; break;
    case OperandKind::ExecHi: code = kExecLo + 1; break;
    case OperandKind::M0: code = m0_code(t); break;
    case OperandKind::Null: {
      const int32_t n = null_code(t);
      if (n < 0) [[unlikely]] return OperandStatus::NotOnTarget;
      code = static_cast<uint16_t>(n);
      break;
    }
    case OperandKind::FlatScratchLo:
    case OperandKind::FlatScratchHi:
      if (!gfx(t, GfxLevel::Gfx8, GfxLevel::Gfx9)) [[unlikely]] return OperandStatus::NotOnTarget;
      code = op.kind == OperandKind::FlatScratchLo ? 102 : 103;
      break;
    case OperandKind::XnackMaskLo:
    case OperandKind::XnackMaskHi:
      if (!gfx(t, GfxLevel::Gfx8, GfxLevel::Gfx9)) [[unlikely]] return OperandStatus::NotOnTarget;
      code = op.kind == OperandKind::XnackMaskLo ? 104 : 105;
      break;
    case OperandKind::TbaLo:
    case OperandKind::TbaHi:
    case OperandKind::TmaLo:
    case OperandKind::TmaHi:
      if (at_least(t, GfxLevel::Gfx9)) [[unlikely]] return OperandStatus::NotOnTarget;
      code = static_cast<uint16_t>(108 + (static_cast<uint8_t>(op.kind) - static_cast<uint8_t>(OperandKind::TbaLo)));
      break;
    default:
      break;
  }
  if (code != 0 || op.kind == OperandKind::Sgpr) {
    out->code = code;
    return OperandStatus::Ok;
  }
  // Sources only from here on.
  if (dst) [[unlikely]] return OperandStatus::WrongSlot;
  switch (op.kind) {
    case OperandKind::None: out->code = kInlineZero; return OperandStatus::Ok;
    case OperandKind::Scc: out->code = kScc; return OperandStatus::Ok;
    case OperandKind::Vccz: out->code = kVccz; return OperandStatus::Ok;
    case OperandKind::Execz: out->code = kExecz; return OperandStatus::Ok;
    case OperandKind::SharedBase:
    case OperandKind::SharedLimit:
    case OperandKind::PrivateBase:
    case OperandKind::PrivateLimit: {
      if (below(t, GfxLevel::Gfx9)) [[unlikely]] return OperandStatus::NotOnTarget;
      const bool is_private = op.kind == OperandKind::PrivateBase || op.kind == OperandKind::PrivateLimit;
      if (is_private && at_least(t, GfxLevel::Gfx12_5)) [[unlikely]] return OperandStatus::NotOnTarget;
      out->code = static_cast<uint16_t>(235 + (static_cast<uint8_t>(op.kind) - static_cast<uint8_t>(OperandKind::SharedBase)));
      return OperandStatus::Ok;
    }
    case OperandKind::PopsExitingWaveId:
      if (!gfx(t, GfxLevel::Gfx9, GfxLevel::Gfx10_3)) [[unlikely]] return OperandStatus::NotOnTarget;
      out->code = 239;
      return OperandStatus::Ok;
    case OperandKind::FlatScratchBaseLo:
    case OperandKind::FlatScratchBaseHi:
      if (!after_or_at(t, GfxLevel::Gfx12_5)) [[unlikely]] return OperandStatus::NotOnTarget;
      out->code = op.kind == OperandKind::FlatScratchBaseLo ? 230 : 231;
      return OperandStatus::Ok;
    case OperandKind::LdsDirect:
      if (!gfx(t, GfxLevel::Gfx6, GfxLevel::Gfx10_3) || t.cdna == Cdna::Gfx90a) [[unlikely]] return OperandStatus::NotOnTarget;
      out->code = kLdsDirect;
      return OperandStatus::Ok;
    case OperandKind::InlineInt: {
      const int32_t v = static_cast<int32_t>(op.value);
      if (v < -16 || v > 64) [[unlikely]] return OperandStatus::OutOfRange;
      out->code = static_cast<uint16_t>(v >= 0 ? kInlineZero + v : 192 - v);
      return OperandStatus::Ok;
    }
    case OperandKind::InlineFloat:
      if (op.index > 8) [[unlikely]] return OperandStatus::OutOfRange;
      if (op.index == 8 && below(t, GfxLevel::Gfx8)) [[unlikely]] return OperandStatus::NotOnTarget;
      out->code = static_cast<uint16_t>(op.index == 8 ? kInvTwoPi : kFloatFirst + op.index);
      return OperandStatus::Ok;
    case OperandKind::Literal:
      out->code = kOperandLiteral;
      out->literal_dwords = 1;
      return OperandStatus::Ok;
    case OperandKind::Literal64:
      if (!after_or_at(t, GfxLevel::Gfx12_5)) [[unlikely]] return OperandStatus::NotOnTarget;
      out->code = kOperandLiteral64;
      out->literal_dwords = 2;
      return OperandStatus::Ok;
    default:
      return OperandStatus::WrongSlot;
  }
}

bool decode_operand(const IsaTarget& t, uint16_t code, bool nine_bits, Operand* out) {
  *out = Operand{};
  if (code >= kOperandVgpr0) {
    if (!nine_bits || code >= 2 * kOperandVgpr0) [[unlikely]] return false;
    *out = vgpr(code - kOperandVgpr0);
    return true;
  }
  if (code < sgpr_count(t)) {
    if (gfx(t, GfxLevel::Gfx8, GfxLevel::Gfx9) && code >= 102) {
      static constexpr OperandKind kKinds[] = {OperandKind::FlatScratchLo, OperandKind::FlatScratchHi, OperandKind::XnackMaskLo, OperandKind::XnackMaskHi};
      *out = special(kKinds[code - 102]);
      return true;
    }
    *out = sgpr(code);
    return true;
  }
  if (code == kVccLo || code == kVccLo + 1) {
    *out = special(code == kVccLo ? OperandKind::VccLo : OperandKind::VccHi);
    return true;
  }
  const uint32_t tb = ttmp_base(t);
  if (code >= tb && code < tb + ttmp_count(t)) {
    *out = ttmp(code - tb);
    return true;
  }
  if (below(t, GfxLevel::Gfx9) && code >= 108 && code <= 111) {
    *out = special(static_cast<OperandKind>(static_cast<uint8_t>(OperandKind::TbaLo) + (code - 108)));
    return true;
  }
  if (code == m0_code(t)) {
    *out = m0();
    return true;
  }
  if (static_cast<int32_t>(code) == null_code(t)) {
    *out = null();
    return true;
  }
  if (code == kExecLo || code == kExecLo + 1) {
    *out = special(code == kExecLo ? OperandKind::ExecLo : OperandKind::ExecHi);
    return true;
  }
  if (code >= kInlineZero && code <= 192) {
    *out = inline_int(static_cast<int32_t>(code) - kInlineZero);
    return true;
  }
  if (code >= 193 && code <= 208) {
    *out = inline_int(192 - static_cast<int32_t>(code));
    return true;
  }
  if (code >= kFloatFirst && code < kInvTwoPi) {
    *out = inline_float(code - kFloatFirst);
    return true;
  }
  EncodedOperand probe;
  const OperandKind candidates[] = {OperandKind::InlineFloat, OperandKind::Vccz,          OperandKind::Execz,         OperandKind::Scc,
                                    OperandKind::LdsDirect,   OperandKind::SharedBase,     OperandKind::SharedLimit,   OperandKind::PrivateBase,
                                    OperandKind::PrivateLimit, OperandKind::PopsExitingWaveId, OperandKind::FlatScratchBaseLo,
                                    OperandKind::FlatScratchBaseHi, OperandKind::Literal, OperandKind::Literal64};
  for (const OperandKind kind : candidates) {
    Operand o = special(kind);
    if (kind == OperandKind::InlineFloat) o.index = 8;
    if (encode_operand(t, o, Slot::VectorSrc, &probe) == OperandStatus::Ok && probe.code == code) {
      *out = o;
      return true;
    }
  }
  return false;
}

Optional<Operand> inline_constant(const IsaTarget& t, uint64_t bits, OperandSize size, bool float_operand) {
  for (int32_t n = -16; n <= 64; ++n)
    if (sign_extend(n, size) == bits) return inline_int(n);
  // 16-bit integer operands: only the integer constants (the float forms are defined for packed math only; open gap).
  if (!float_operand && size == OperandSize::Bits16) return {};
  const uint32_t last = at_least(t, GfxLevel::Gfx8) ? 8u : 7u;
  for (uint32_t i = 0; i <= last; ++i)
    if (inline_float_bits(i, size) == bits) return inline_float(i);
  return {};
}

Optional<Operand> constant_operand(const IsaTarget& t, uint64_t bits, OperandSize size, bool float_operand, bool allow_literal64) {
  const Optional<Operand> inl = inline_constant(t, bits, size, float_operand);
  if (inl.has_value()) return inl;
  if (size != OperandSize::Bits64) return literal(static_cast<uint32_t>(bits));
  if (float_operand) {
    if (static_cast<uint32_t>(bits) == 0) return literal(static_cast<uint32_t>(bits >> 32));   // the literal supplies the high half
  } else if (bits <= 0x7FFFFFFFull) {
    // A value both a sign- and a zero-extending reading agree on (which one an instruction applies is not in the document).
    return literal(static_cast<uint32_t>(bits));
  }
  if (allow_literal64 && at_least(t, GfxLevel::Gfx12_5)) return literal64(bits);
  return {};
}

Optional<PackedConstant> packed_constant(const IsaTarget& t, uint32_t bits, PackedType type, bool vop2_fmac) {
  if (below(t, GfxLevel::Gfx9)) [[unlikely]] return {};
  if (vop2_fmac && (type != PackedType::F16 || below(t, GfxLevel::Gfx11))) [[unlikely]] return {};
  const uint32_t lo = bits & 0xFFFFu, hi = bits >> 16;
  // Each candidate: the operand and the 32-bit value it supplies.
  auto try_value = [&](const Operand& operand, uint32_t value, Optional<PackedConstant>* found) {
    if (found->has_value()) return;
    if (vop2_fmac) {
      if (lo == (value & 0xFFFFu) && hi == (value & 0xFFFFu)) *found = PackedConstant{operand, false};
      return;
    }
    if ((value & 0xFFFFu) != lo) return;
    if ((value >> 16) == hi) {
      *found = PackedConstant{operand, false};
    } else if ((value & 0xFFFFu) == hi) {
      *found = PackedConstant{operand, true};
    }
  };
  Optional<PackedConstant> found;
  for (int32_t n = -16; n <= 64 && !found.has_value(); ++n) {
    if (vop2_fmac) break;   // the VOP2 v_pk_fmac_f16 is defined for float constants only
    try_value(inline_int(n), static_cast<uint32_t>(n), &found);
  }
  const uint32_t last = at_least(t, GfxLevel::Gfx8) ? 8u : 7u;
  for (uint32_t i = 0; i <= last && !found.has_value(); ++i) {
    uint32_t value = 0;
    if (type == PackedType::F16) value = kFloat16[i];
    if (type == PackedType::Bf16) value = kBfloat16[i];
    if (type == PackedType::I16) value = kFloat32[i];   // 16-bit integer instructions see the f32 pattern
    try_value(inline_float(i), value, &found);
  }
  return found;
}

}  // namespace hardware::amd_isa

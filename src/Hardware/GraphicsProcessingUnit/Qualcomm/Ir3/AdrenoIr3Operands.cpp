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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

namespace hardware::adreno_ir3 {
namespace {

// 11.1.1, the float lookup table: index, f32 pattern, f16 pattern.
constexpr uint32_t kFlutF32[kFlutCount] = {0x00000000, 0x3f000000, 0x3f800000, 0x40000000, 0x402df854, 0x40490fdb,
                                           0x3ea2f983, 0x3f317218, 0x3fb8aa3b, 0x3e9a209b, 0x40549a78, 0x40800000};
constexpr uint16_t kFlutF16[kFlutCount] = {0x0000, 0x3800, 0x3c00, 0x4000, 0x4170, 0x4248, 0x3518, 0x398c, 0x3dc5, 0x34d1, 0x42a5, 0x4400};

constexpr int32_t sign_extend(uint32_t raw, uint32_t width) {
  const uint32_t sign = 1u << (width - 1);
  return static_cast<int32_t>((raw ^ sign) - sign);
}

// A field the encoding is known to have; 0 when it does not (callers only ask for fields the category has).
int64_t field_or_zero(Encoding e, uint64_t word, Field f) {
  int64_t v = 0;
  if (!read_field(e, word, f, &v)) return 0;
  return v;
}

bool has_field(Encoding e, uint64_t word, Field f) { return find_field(e, f, uses_bindless_layout(e, word)) != nullptr; }

constexpr bool cat3_half_sources(Encoding e) {
  switch (e) {
    case Encoding::MadU16: case Encoding::MadshU16: case Encoding::MadS16: case Encoding::MadF16:
    case Encoding::SelB16: case Encoding::SelS16: case Encoding::SelF16: case Encoding::SadS16:
    case Encoding::MadF16Mul2: case Encoding::MadF16Div2:
      return true;
    default:
      return false;
  }
}

constexpr bool cat3_alternate_bitwise(Encoding e) {
  return e == Encoding::Shrm || e == Encoding::Shlm || e == Encoding::Shrg || e == Encoding::Shlg || e == Encoding::Andg;
}

}  // namespace

bool regid_valid(const ChipInfo& chip, uint8_t id) {
  switch (reg_class(id)) {
    case RegClass::Gpr:
    case RegClass::A0:
      return true;
    case RegClass::Shared:
      return chip.has(kFeatureSharedRegisters);
    case RegClass::A1:
      return chip.generation >= Generation::A5xx;
    case RegClass::Predicate:
      return static_cast<uint32_t>(id - kRegP0) < chip.predicate_count;
    case RegClass::Reserved:
    case RegClass::NotUsed:
      return false;
  }
  return false;
}

// --- multisrc ---------------------------------------------------------------------------------------------------------------------------

bool encode_multisrc(const Source& src, uint16_t* bits) {
  if (src.absneg > 3) [[unlikely]] return false;
  if (src.last && src.kind != SrcKind::Gpr) [[unlikely]] return false;
  uint32_t low = 0;
  uint32_t form = 0;   // bits 13:11
  switch (src.kind) {
    case SrcKind::Gpr:
      if (src.reg > 0xff) [[unlikely]] return false;
      low = src.reg | (src.last ? 1u << 10 : 0u);
      form = 0b000;
      break;
    case SrcKind::Const:
      if (src.reg >= kConstRegidLimit) [[unlikely]] return false;
      low = src.reg;
      form = 0b010;
      break;
    case SrcKind::Immediate:
      if (!fits_signed(src.value, 11)) [[unlikely]] return false;
      low = static_cast<uint32_t>(src.value) & 0x7ff;
      form = 0b100;
      break;
    case SrcKind::FloatLookup:
      if (src.value < 0 || src.value >= static_cast<int32_t>(kFlutCount)) [[unlikely]] return false;
      low = static_cast<uint32_t>(src.value) | (src.half ? 1u << 10 : 0u);
      form = 0b101;
      break;
    case SrcKind::RelativeGpr:
    case SrcKind::RelativeConst:
      if (!fits_signed(src.value, 10)) [[unlikely]] return false;
      low = (static_cast<uint32_t>(src.value) & 0x3ff) | (src.kind == SrcKind::RelativeConst ? 1u << 10 : 0u);
      form = 0b001;
      break;
  }
  *bits = static_cast<uint16_t>(low | (form << 11) | (static_cast<uint32_t>(src.absneg) << 14));
  return true;
}

bool decode_multisrc(uint16_t bits, Source* src) {
  Source out;
  out.absneg = static_cast<uint8_t>(bits >> 14);
  switch ((bits >> 11) & 7) {
    case 0b000:
      if (bits & 0x300) [[unlikely]] return false;   // [9:8] must be 00
      out.kind = SrcKind::Gpr;
      out.reg = bits & 0xff;
      out.last = (bits >> 10) & 1;
      break;
    case 0b010:
    case 0b110:   // [13:11] = x10
      out.kind = SrcKind::Const;
      out.reg = bits & 0x7ff;
      break;
    case 0b100:
      out.kind = SrcKind::Immediate;
      out.value = sign_extend(bits & 0x7ff, 11);
      break;
    case 0b101:
      out.kind = SrcKind::FloatLookup;
      out.value = bits & 0x3ff;
      out.half = (bits >> 10) & 1;
      if (out.value >= static_cast<int32_t>(kFlutCount)) [[unlikely]] return false;
      break;
    case 0b001:
      out.kind = (bits >> 10) & 1 ? SrcKind::RelativeConst : SrcKind::RelativeGpr;
      out.value = sign_extend(bits & 0x3ff, 10);
      break;
    default:   // 011 and 111: no form
      return false;
  }
  *src = out;
  return true;
}

// --- cat3 source ------------------------------------------------------------------------------------------------------------------------

bool encode_cat3_src(uint8_t gen, const Source& src, uint16_t* bits) {
  if (src.absneg != 0) [[unlikely]] return false;   // cat3 negates with SRCn_NEG
  if (src.last && src.kind != SrcKind::Gpr) [[unlikely]] return false;
  uint32_t out = 0;
  switch (src.kind) {
    case SrcKind::Gpr:
      if (src.reg > 0xff) [[unlikely]] return false;
      out = src.reg | (src.last ? 1u << 10 : 0u);
      break;
    case SrcKind::Const:
      if (src.reg >= kConstRegidLimit) [[unlikely]] return false;
      out = src.reg | (1u << 12);
      break;
    case SrcKind::RelativeGpr:
    case SrcKind::RelativeConst:
      if (!fits_signed(src.value, 10)) [[unlikely]] return false;
      out = (static_cast<uint32_t>(src.value) & 0x3ff) | (src.kind == SrcKind::RelativeConst ? 1u << 10 : 0u) | (0b01u << 11);
      break;
    case SrcKind::FloatLookup:
      if (gen < 8 || src.value < 0 || src.value >= static_cast<int32_t>(kFlutCount)) [[unlikely]] return false;
      out = static_cast<uint32_t>(src.value) | (src.half ? 1u << 7 : 0u) | (0b00111u << 8);
      break;
    case SrcKind::Immediate:
      if (gen < 8 || !fits_signed(src.value, 8)) [[unlikely]] return false;
      out = (static_cast<uint32_t>(src.value) & 0xff) | (0b00110u << 8);
      break;
  }
  *bits = static_cast<uint16_t>(out);
  return true;
}

bool decode_cat3_src(uint8_t gen, uint16_t bits, Source* src) {
  if (bits >> 13) [[unlikely]] return false;   // a 13-bit field
  Source out;
  if (bits & (1u << 12)) {
    out.kind = SrcKind::Const;
    out.reg = bits & 0x7ff;
  } else if (((bits >> 11) & 3) == 0b01) {
    out.kind = (bits >> 10) & 1 ? SrcKind::RelativeConst : SrcKind::RelativeGpr;
    out.value = sign_extend(bits & 0x3ff, 10);
  } else if (((bits >> 8) & 3) == 0) {
    out.kind = SrcKind::Gpr;
    out.reg = bits & 0xff;
    out.last = (bits >> 10) & 1;
  } else if (gen >= 8 && ((bits >> 8) & 7) == 0b111) {
    out.kind = SrcKind::FloatLookup;
    out.value = bits & 0xf;
    out.half = (bits >> 7) & 1;
    if (out.value >= static_cast<int32_t>(kFlutCount)) [[unlikely]] return false;
  } else if (gen >= 8 && ((bits >> 8) & 7) == 0b110) {
    out.kind = SrcKind::Immediate;
    out.value = sign_extend(bits & 0xff, 8);
  } else {
    return false;
  }
  *src = out;
  return true;
}

// --- float lookup table -----------------------------------------------------------------------------------------------------------------

uint32_t flut_f32_bits(uint32_t index) { return index < kFlutCount ? kFlutF32[index] : 0; }
uint16_t flut_f16_bits(uint32_t index) { return index < kFlutCount ? kFlutF16[index] : 0; }

Optional<FlutMatch> flut_find_f32(uint32_t bits) {
  for (uint32_t i = 0; i < kFlutCount; ++i) {
    if (bits == kFlutF32[i] || bits == (kFlutF32[i] ^ 0x80000000u)) {
      FlutMatch m;
      m.index = static_cast<uint8_t>(i);
      m.negate = bits != kFlutF32[i];
      return m;
    }
  }
  return {};
}

Optional<FlutMatch> flut_find_f16(uint16_t bits) {
  for (uint32_t i = 0; i < kFlutCount; ++i) {
    if (bits == kFlutF16[i] || bits == (kFlutF16[i] ^ 0x8000u)) {
      FlutMatch m;
      m.index = static_cast<uint8_t>(i);
      m.negate = bits != kFlutF16[i];
      return m;
    }
  }
  return {};
}

// --- operand sizes ----------------------------------------------------------------------------------------------------------------------

OperandSizes operand_sizes(Encoding e, uint64_t word) {
  OperandSizes sizes;
  const uint8_t category = category_of(kEncodingValue[static_cast<uint16_t>(e)]);
  switch (category) {
    case 1:
      if (has_field(e, word, Field::SrcType)) sizes.src_half = type_is_half(static_cast<uint32_t>(field_or_zero(e, word, Field::SrcType)));
      if (has_field(e, word, Field::DstType)) sizes.dst_half = type_is_half(static_cast<uint32_t>(field_or_zero(e, word, Field::DstType)));
      break;
    case 2:
    case 4: {
      const bool full = field_or_zero(e, word, Field::Full) != 0;
      const bool conv = field_or_zero(e, word, Field::DstConv) != 0;
      const uint64_t dst = static_cast<uint64_t>(field_or_zero(e, word, Field::Dst));
      sizes.src_half = !full;
      sizes.dst_half = (full == conv) && dst <= 0xf7;
      break;
    }
    case 3: {
      const uint64_t dst = static_cast<uint64_t>(field_or_zero(e, word, Field::Dst));
      if (e == Encoding::Wmm || e == Encoding::WmmAccu) {
        sizes.src_half = field_or_zero(e, word, Field::Full) == 0;
        sizes.dst_half = field_or_zero(e, word, Field::DstFull) == 0;
        break;
      }
      sizes.src_half = cat3_alternate_bitwise(e) ? field_or_zero(e, word, Field::Full) == 0 : cat3_half_sources(e);
      // Encodings without DST_CONV (mad32.*, dp2acc, dp4acc) write a full register.
      const bool conv = field_or_zero(e, word, Field::DstConv) != 0;
      sizes.dst_half = has_field(e, word, Field::DstConv) && (sizes.src_half != conv) && dst <= 0xf7;
      break;
    }
    case 5:
      if (has_field(e, word, Field::Full)) sizes.src_half = field_or_zero(e, word, Field::Full) == 0;
      if (has_field(e, word, Field::Type)) sizes.dst_half = type_is_half(static_cast<uint32_t>(field_or_zero(e, word, Field::Type)));
      break;
    case 6: {
      const FieldInfo* type = find_field(e, Field::Type, false);
      if (type) {
        const uint32_t t = static_cast<uint32_t>(field_or_zero(e, word, Field::Type));
        // In the atomics' type enumeration 6 is u64, not u8.
        const bool half = type->type == FieldType::TypeAtomic ? (t == 0 || t == 2 || t == 4) : type_is_half(t);
        sizes.dst_half = half;
        sizes.src_half = half;
      }
      break;
    }
    default:
      break;
  }
  return sizes;
}

// --- cat1 ---------------------------------------------------------------------------------------------------------------------------------

Cat1Form cat1_form(Encoding e, uint64_t word) {
  switch (e) {
    case Encoding::MovaRImmed:
    case Encoding::MovaRGpr:
      return Cat1Form::MovaR;
    case Encoding::MovsImmed:
    case Encoding::MovsA0:
      return Cat1Form::Movs;
    case Encoding::Swz: return Cat1Form::Swz;
    case Encoding::Gat: return Cat1Form::Gat;
    case Encoding::Sct: return Cat1Form::Sct;
    case Encoding::Movmsk: return Cat1Form::Movmsk;
    case Encoding::MovImmed:
    case Encoding::MovConst:
    case Encoding::MovGpr:
    case Encoding::MovRelgpr:
    case Encoding::MovRelconst: {
      const int64_t dst = field_or_zero(e, word, Field::Dst);
      const int64_t st = field_or_zero(e, word, Field::SrcType);
      const int64_t dt = field_or_zero(e, word, Field::DstType);
      // The companion's variants: DST 0xf4 with s16/s16 is mova, DST 0xf5 with u16/u16 is mova1.
      if (dst == kRegA0 && st == 4 && dt == 4) return Cat1Form::Mova;
      if (dst == kRegA1 && st == 2 && dt == 2) return Cat1Form::Mova1;
      return st == dt ? Cat1Form::Mov : Cat1Form::Cov;
    }
    default:
      return Cat1Form::NotCat1;
  }
}

bool cat1_source(Encoding e, uint64_t word, Source* src) {
  Source out;
  const int64_t raw = field_or_zero(e, word, Field::Src);
  switch (e) {
    case Encoding::MovGpr:
    case Encoding::MovsImmed:
    case Encoding::MovsA0:
    case Encoding::MovaRGpr:
      out.kind = SrcKind::Gpr;
      out.reg = static_cast<uint16_t>(raw);
      out.last = field_or_zero(e, word, Field::Last) != 0;
      break;
    case Encoding::MovConst:
      out.kind = SrcKind::Const;
      out.reg = static_cast<uint16_t>(raw);
      break;
    case Encoding::MovImmed: {
      const uint32_t type = static_cast<uint32_t>(field_or_zero(e, word, Field::SrcType));
      const uint32_t bits = static_cast<uint32_t>(raw);
      out.kind = SrcKind::Immediate;
      // 16 bits for the half types (s16 sign-extended), 32 bits otherwise (kept as the raw pattern).
      out.value = type == 4 ? sign_extend(bits & 0xffff, 16)
                  : type_is_half(type) ? static_cast<int32_t>(bits & 0xffff)
                                       : static_cast<int32_t>(bits);
      break;
    }
    case Encoding::MovaRImmed:
      out.kind = SrcKind::Immediate;
      out.value = static_cast<int32_t>(raw);
      break;
    case Encoding::MovRelgpr:
    case Encoding::MovRelconst:
      out.kind = e == Encoding::MovRelgpr ? SrcKind::RelativeGpr : SrcKind::RelativeConst;
      out.value = sign_extend(static_cast<uint32_t>(raw) & 0x3ff, 10);
      break;
    default:
      return false;
  }
  *src = out;
  return true;
}

bool cat1_source_field(const Source& src, uint32_t src_type, Encoding* e, int64_t* field_value) {
  if (src.absneg != 0) [[unlikely]] return false;   // cat1 has no source modifiers
  switch (src.kind) {
    case SrcKind::Gpr:
      if (src.reg > 0xff) [[unlikely]] return false;
      *e = Encoding::MovGpr;
      *field_value = src.reg;
      return true;
    case SrcKind::Const:
      if (src.reg >= kConstRegidLimit) [[unlikely]] return false;
      *e = Encoding::MovConst;
      *field_value = src.reg;
      return true;
    case SrcKind::Immediate:
      if (type_is_half(src_type)) {
        if (src.value < -32768 || src.value > 65535) [[unlikely]] return false;
        *field_value = static_cast<uint32_t>(src.value) & 0xffff;
      } else {
        *field_value = static_cast<uint32_t>(src.value);
      }
      *e = Encoding::MovImmed;
      return true;
    case SrcKind::RelativeGpr:
    case SrcKind::RelativeConst:
      if (!fits_signed(src.value, 10)) [[unlikely]] return false;
      *e = src.kind == SrcKind::RelativeGpr ? Encoding::MovRelgpr : Encoding::MovRelconst;
      *field_value = static_cast<uint32_t>(src.value) & 0x3ff;
      return true;
    case SrcKind::FloatLookup:
      return false;   // cat1 has no float-table form: a float immediate is the 32-bit (or 16-bit) pattern
  }
  return false;
}

// --- cat5 ---------------------------------------------------------------------------------------------------------------------------------

bool cat5_texture_select(Encoding e, uint8_t gen, uint64_t word, TextureSelect* out) {
  if (!has_bindless_layout(e)) [[unlikely]] return false;
  TextureSelect s;
  s.s2en = uses_bindless_layout(e, word);
  if (!s.s2en) {
    s.has_samp = find_field(e, Field::Samp, false) != nullptr;
    s.has_tex = find_field(e, Field::Tex, false) != nullptr;
    s.samp = static_cast<uint8_t>(field_or_zero(e, word, Field::Samp));
    s.tex = static_cast<uint8_t>(field_or_zero(e, word, Field::Tex));
    *out = s;
    return true;
  }
  s.mode = static_cast<DescMode>(field_or_zero(e, word, Field::DescMode));
  s.base = static_cast<uint8_t>((field_or_zero(e, word, Field::BaseHi) << 1) | field_or_zero(e, word, Field::Base));
  const uint8_t src3 = static_cast<uint8_t>(field_or_zero(e, word, Field::Src3));
  // The variants of cat5-src3, in their order: a register for modes below 6, then the a1 immediate mode by generation, then the
  // sampler and texture nibbles.
  if (desc_mode_is_register(s.mode)) {
    s.src3_is_register = true;
    s.src3_reg = src3;
  } else if (desc_mode_uses_a1(s.mode) && gen == 6) {
    s.has_samp = true;
    s.samp = src3;
  } else if (desc_mode_uses_a1(s.mode) && gen >= 7) {
    s.has_tex = true;
    s.tex = src3;
  } else {
    s.has_samp = s.has_tex = true;
    s.samp = src3 & 0xf;
    s.tex = src3 >> 4;
  }
  *out = s;
  return true;
}

bool cat5_texture_fields(uint8_t gen, const TextureSelect& select, FieldValue (&out)[5], uint32_t* count) {
  uint32_t n = 0;
  if (!select.s2en) {
    if (select.has_samp) {
      if (select.samp > 0xf) [[unlikely]] return false;
      out[n++] = {Field::Samp, select.samp};
    }
    if (select.has_tex) {
      if (select.tex > 0x7f) [[unlikely]] return false;
      out[n++] = {Field::Tex, select.tex};
    }
    *count = n;
    return true;
  }
  if (select.base > 7 || static_cast<uint8_t>(select.mode) > 7) [[unlikely]] return false;
  uint32_t src3 = 0;
  if (desc_mode_is_register(select.mode)) {
    if (!select.src3_is_register) [[unlikely]] return false;
    src3 = select.src3_reg;
  } else if (desc_mode_uses_a1(select.mode) && gen == 6) {
    if (!select.has_samp) [[unlikely]] return false;
    src3 = select.samp;
  } else if (desc_mode_uses_a1(select.mode) && gen >= 7) {
    if (!select.has_tex) [[unlikely]] return false;
    src3 = select.tex;
  } else {
    if (!select.has_samp || !select.has_tex || select.samp > 0xf || select.tex > 0xf) [[unlikely]] return false;
    src3 = select.samp | (static_cast<uint32_t>(select.tex) << 4);
  }
  out[n++] = {Field::S2enBindless, 1};
  out[n++] = {Field::BaseHi, select.base >> 1};
  out[n++] = {Field::Base, select.base & 1};
  out[n++] = {Field::DescMode, static_cast<uint8_t>(select.mode)};
  out[n++] = {Field::Src3, src3};
  *count = n;
  return true;
}

}  // namespace hardware::adreno_ir3

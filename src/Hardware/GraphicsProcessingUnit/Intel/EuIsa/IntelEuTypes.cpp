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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuTypes.hpp"

namespace hardware::intel_eu {

namespace {

constexpr int8_t N = -1;   // no code

// The four eras of type codes (5.4): Gen4 to Gen7.5, Gen8 and Gen9, Gen11, Gen12 and later. Columns in Type order:
//                                              UB  B UW  W UD  D UQ  Q HF  F DF BF HF8 BF8 V UV VF
constexpr int8_t kRegisterCodes[4][kTypeCount] = {
    /* Gen4 to Gen7.5 */ {4, 5, 2, 3, 0, 1, N, N, N, 7, 6, N, N, N, N, N, N},
    /* Gen8, Gen9     */ {4, 5, 2, 3, 0, 1, 8, 9, 10, 7, 6, N, N, N, N, N, N},
    /* Gen11          */ {4, 5, 2, 3, 0, 1, 6, 7, 8, 9, N, N, N, N, N, N, N},
    /* Gen12 and later*/ {0, 4, 1, 5, 2, 6, 3, 7, 9, 10, 11, 13, 12, 8, N, N, N},
};
constexpr int8_t kImmediateCodes[4][kTypeCount] = {
    /* Gen4 to Gen7.5 */ {N, N, 2, 3, 0, 1, N, N, N, 7, N, N, N, N, 6, 4, 5},
    /* Gen8, Gen9     */ {N, N, 2, 3, 0, 1, 8, 9, 11, 7, 10, N, N, N, 6, 4, 5},
    /* Gen11          */ {N, N, 2, 3, 0, 1, 6, 7, 8, 9, N, N, N, N, 5, 4, 11},
    /* Gen12 and later*/ {N, N, 1, 5, 2, 6, 3, 7, 9, 10, 11, N, N, N, 4, 0, 8},
};

constexpr uint8_t kSizes[kTypeCount] = {1, 1, 2, 2, 4, 4, 8, 8, 2, 4, 8, 2, 1, 1, 2, 2, 4};
constexpr const char* kNames[kTypeCount] = {"UB", "B", "UW", "W", "UD", "D", "UQ", "Q", "HF", "F", "DF", "BF", "HF8", "BF8", "V", "UV", "VF"};

uint32_t era(Generation g) {
  if (g <= Generation::Gen7_5) return 0;
  if (g <= Generation::Gen9) return 1;
  if (g == Generation::Gen11) return 2;
  return 3;
}

constexpr uint32_t index_of(Type t) { return static_cast<uint32_t>(t); }

// Codes that exist only from a later generation inside an era.
bool generation_has(Generation g, Type t, bool immediate) {
  switch (t) {
    case Type::DF:
      return immediate ? g >= Generation::Gen8 && g != Generation::Gen11 : g >= Generation::Gen7 && g != Generation::Gen11;
    case Type::UV:
      return g >= Generation::Gen6;
    case Type::HF8:
    case Type::BF8:
      return g >= Generation::Xe3P;
    default:
      return true;
  }
}

Optional<uint8_t> code_in(const int8_t (&table)[4][kTypeCount], Generation g, Type t, bool immediate) {
  const uint32_t i = index_of(t);
  if (i >= kTypeCount) [[unlikely]]
    return {};
  const int8_t code = table[era(g)][i];
  if (code < 0 || !generation_has(g, t, immediate)) return {};
  return static_cast<uint8_t>(code);
}

Optional<Type> type_in(const int8_t (&table)[4][kTypeCount], Generation g, uint8_t code, bool immediate) {
  for (uint32_t i = 0; i < kTypeCount; ++i) {
    const Type t = static_cast<Type>(i);
    if (table[era(g)][i] == static_cast<int8_t>(code) && generation_has(g, t, immediate)) return t;
  }
  return {};
}

}  // namespace

uint32_t type_size(Type type) {
  const uint32_t i = index_of(type);
  return i < kTypeCount ? kSizes[i] : 0;
}

bool type_is_float(Type type) {
  switch (type) {
    case Type::HF:
    case Type::F:
    case Type::DF:
    case Type::BF:
    case Type::HF8:
    case Type::BF8:
    case Type::VF:
      return true;
    default:
      return false;
  }
}

bool type_is_signed_integer(Type type) { return type == Type::B || type == Type::W || type == Type::D || type == Type::Q || type == Type::V; }
bool type_is_vector_immediate(Type type) { return type == Type::V || type == Type::UV || type == Type::VF; }

const char* type_name(Type type) {
  const uint32_t i = index_of(type);
  return i < kTypeCount ? kNames[i] : "?";
}

bool register_type_supported(const DeviceTraits& device, Type type) {
  if (!register_type_code(device.generation, type).has_value()) return false;
  switch (type) {
    case Type::DF:
      return device.float64;
    case Type::UQ:
    case Type::Q:
      return device.int64;
    case Type::HF:
      return device.half_float;
    case Type::BF:
      return device.bfloat16;
    default:
      return true;
  }
}

bool immediate_type_supported(const DeviceTraits& device, Type type) {
  if (!immediate_type_code(device.generation, type).has_value()) return false;
  switch (type) {
    case Type::DF:
      return device.float64;
    case Type::UQ:
    case Type::Q:
      return device.int64;
    case Type::HF:
      return device.half_float;
    default:
      return true;
  }
}

Optional<uint8_t> register_type_code(Generation g, Type type) { return code_in(kRegisterCodes, g, type, false); }
Optional<Type> register_type_from_code(Generation g, uint8_t code) { return type_in(kRegisterCodes, g, code, false); }
Optional<uint8_t> immediate_type_code(Generation g, Type type) { return code_in(kImmediateCodes, g, type, true); }
Optional<Type> immediate_type_from_code(Generation g, uint8_t code) { return type_in(kImmediateCodes, g, code, true); }

Optional<uint8_t> three_source_type_code(Generation g, Type type) {
  if (g < Generation::Gen7) return {};   // Gen6: float only, no field
  if (g <= Generation::Gen9) {
    switch (type) {
      case Type::F: return uint8_t(0);
      case Type::D: return uint8_t(1);
      case Type::UD: return uint8_t(2);
      case Type::DF: return uint8_t(3);
      case Type::HF:
        if (g >= Generation::Gen8) return uint8_t(4);
        return {};
      default: return {};
    }
  }
  if (g == Generation::Gen11) {
    switch (type) {
      case Type::UD: return uint8_t(0);
      case Type::D: return uint8_t(1);
      case Type::UW: return uint8_t(2);
      case Type::W: return uint8_t(3);
      case Type::UB: return uint8_t(4);
      case Type::B: return uint8_t(5);
      case Type::HF: return uint8_t(0);
      case Type::F: return uint8_t(1);
      default: return {};
    }
  }
  switch (type) {
    case Type::UB: return uint8_t(0);
    case Type::UW: return uint8_t(1);
    case Type::UD: return uint8_t(2);
    case Type::UQ: return uint8_t(3);
    case Type::B: return uint8_t(4);
    case Type::W: return uint8_t(5);
    case Type::D: return uint8_t(6);
    case Type::Q: return uint8_t(7);
    case Type::BF8:
      if (g >= Generation::Xe3P) return uint8_t(0);
      return {};
    case Type::HF: return uint8_t(1);
    case Type::F: return uint8_t(2);
    case Type::DF: return uint8_t(3);
    case Type::HF8:
      if (g >= Generation::Xe3P) return uint8_t(4);
      return {};
    case Type::BF: return uint8_t(5);
    default: return {};
  }
}

Optional<Type> three_source_type_from_code(Generation g, uint8_t code, bool float_exec) {
  if (g < Generation::Gen7) return {};
  if (g <= Generation::Gen9) {
    constexpr Type kAlign16[5] = {Type::F, Type::D, Type::UD, Type::DF, Type::HF};
    if (code > 4 || (code == 4 && g < Generation::Gen8)) [[unlikely]]
      return {};
    return kAlign16[code];
  }
  if (g == Generation::Gen11) {
    constexpr Type kInt[6] = {Type::UD, Type::D, Type::UW, Type::W, Type::UB, Type::B};
    if (float_exec) {
      if (code > 1) [[unlikely]]
        return {};
      return code == 0 ? Type::HF : Type::F;
    }
    if (code > 5) [[unlikely]]
      return {};
    return kInt[code];
  }
  constexpr Type kInt[8] = {Type::UB, Type::UW, Type::UD, Type::UQ, Type::B, Type::W, Type::D, Type::Q};
  constexpr Type kFloat[6] = {Type::BF8, Type::HF, Type::F, Type::DF, Type::HF8, Type::BF};
  if (!float_exec) return code < 8 ? Optional<Type>(kInt[code]) : Optional<Type>();
  if (code > 5) [[unlikely]]
    return {};
  if ((code == 0 || code == 4) && g < Generation::Xe3P) [[unlikely]]
    return {};
  return kFloat[code];
}

// --- Immediates --------------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> pack_v(const int8_t (&values)[8]) {
  uint32_t packed = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (values[i] < -8 || values[i] > 7) [[unlikely]]
      return {};
    packed |= (static_cast<uint32_t>(values[i]) & 0xFu) << (4 * i);
  }
  return packed;
}

Optional<uint32_t> pack_uv(const uint8_t (&values)[8]) {
  uint32_t packed = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (values[i] > 15) [[unlikely]]
      return {};
    packed |= uint32_t(values[i]) << (4 * i);
  }
  return packed;
}

int16_t v_element(uint32_t packed, uint32_t index) {
  const uint32_t nibble = (packed >> (4 * (index & 7))) & 0xFu;
  return static_cast<int16_t>(static_cast<int32_t>(nibble ^ 8u) - 8);   // sign-extend the 4-bit value
}

uint16_t uv_element(uint32_t packed, uint32_t index) { return static_cast<uint16_t>((packed >> (4 * (index & 7))) & 0xFu); }

uint32_t vf_to_f32_bits(uint8_t vf) {
  const uint32_t sign = uint32_t(vf >> 7) << 31;
  if ((vf & 0x7F) == 0) return sign;
  const uint32_t exponent = ((vf >> 4) & 7u) - 3u + 127u;
  const uint32_t mantissa = uint32_t(vf & 0xFu) << 19;
  return sign | (exponent << 23) | mantissa;
}

Optional<uint8_t> vf_from_f32_bits(uint32_t f32) {
  const uint32_t sign = f32 >> 31;
  if ((f32 & 0x7FFFFFFFu) == 0) return static_cast<uint8_t>(sign << 7);
  const uint32_t exponent = (f32 >> 23) & 0xFFu;
  const uint32_t mantissa = f32 & 0x7FFFFFu;
  // Biased by 3 the exponent must land in 0..7, i.e. the IEEE exponent in 124..131, and only the top four mantissa bits may be set.
  if (exponent < 124 || exponent > 131 || (mantissa & 0x7FFFFu) != 0) return {};
  const uint32_t e = exponent - 124, m = mantissa >> 19;
  if (e == 0 && m == 0) return {};   // 0.125: its code would be the zero byte
  return static_cast<uint8_t>((sign << 7) | (e << 4) | m);
}

Optional<uint32_t> pack_vf(const uint32_t (&f32_bits)[4]) {
  uint32_t packed = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const Optional<uint8_t> b = vf_from_f32_bits(f32_bits[i]);
    if (!b.has_value()) return {};
    packed |= uint32_t(b.value()) << (8 * i);
  }
  return packed;
}

// --- Control-field codes -----------------------------------------------------------------------------------------------------------------

namespace {
// log2 of a power of two up to `limit`, or empty.
Optional<uint8_t> log2_exact(uint32_t value, uint32_t limit) {
  if (value == 0 || value > limit || (value & (value - 1)) != 0) [[unlikely]]
    return {};
  return static_cast<uint8_t>(__builtin_ctz(value));
}
}  // namespace

Optional<uint8_t> exec_size_code(uint32_t channels) { return log2_exact(channels, 32); }

Optional<uint8_t> hstride_code(uint32_t stride) {
  if (stride == 0) return uint8_t(0);
  const Optional<uint8_t> l = log2_exact(stride, 4);
  if (!l.has_value()) [[unlikely]]
    return {};
  return static_cast<uint8_t>(l.value() + 1);
}

Optional<uint8_t> width_code(uint32_t width) { return log2_exact(width, 16); }

Optional<uint8_t> vstride_code(Generation g, uint32_t stride) {
  const bool three_bits = g >= Generation::Xe2;
  if (stride == kVxH) return static_cast<uint8_t>(three_bits ? 7 : 15);
  if (stride == 0) return uint8_t(0);
  const Optional<uint8_t> l = log2_exact(stride, three_bits ? 16 : 32);
  if (!l.has_value()) [[unlikely]]
    return {};
  return static_cast<uint8_t>(l.value() + 1);
}

Optional<uint32_t> vstride_from_code(Generation g, uint8_t code) {
  const bool three_bits = g >= Generation::Xe2;
  if (code == (three_bits ? 7 : 15)) return uint32_t(kVxH);
  if (code == 0) return uint32_t(0);
  if (code > (three_bits ? 5 : 6)) [[unlikely]]
    return {};
  return uint32_t(1) << (code - 1);
}

Optional<uint8_t> three_source_vstride_code(Generation g, uint32_t stride, uint32_t type_bytes) {
  const uint32_t one = g >= Generation::Gen12 ? 1u : 2u;
  if (stride == 0) return uint8_t(0);
  if (stride == one) return uint8_t(1);
  if (stride == 4) return uint8_t(2);
  if (stride == 8 || (stride == 16 && type_bytes * 16 == grf_bytes(g))) return uint8_t(3);
  return {};
}

uint32_t three_source_vstride_from_code(Generation g, uint8_t code, uint32_t type_bytes) {
  switch (code & 3) {
    case 0: return 0;
    case 1: return g >= Generation::Gen12 ? 1u : 2u;
    case 2: return 4;
    default:
      // Code 3 is written for 8, and for 16 when 16 elements fill a register; the decoder cannot tell the two apart and reports 8
      // (status file, open gaps).
      (void)type_bytes;
      return 8;
  }
}

}  // namespace hardware::intel_eu

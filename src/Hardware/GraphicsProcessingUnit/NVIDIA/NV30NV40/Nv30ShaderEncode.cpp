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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30ShaderEncode.hpp"

namespace hardware::nv_nv30 {

namespace {

// TGSI write mask (bit 0 X) to the vertex program's order (X the highest bit of the four).
constexpr uint32_t vp_mask(uint8_t m) {
  return ((m & 1u) << 3) | ((m & 2u) << 1) | ((m & 4u) >> 1) | ((m & 8u) >> 3);
}

// An 8-bit vertex-program swizzle: X in bits 7:6, Y 5:4, Z 3:2, W 1:0.
constexpr uint32_t vp_swizzle8(const uint8_t s[4]) {
  return uint32_t(s[0] & 3u) << 6 | uint32_t(s[1] & 3u) << 4 | uint32_t(s[2] & 3u) << 2 | uint32_t(s[3] & 3u);
}

bool swizzle_valid(const uint8_t s[4]) { return ((s[0] | s[1] | s[2] | s[3]) & ~3u) == 0; }

// The 15-bit (Rankine) or 17-bit (Curie) source field.
bool vp_source(Nv30ShaderIsa isa, const Nv30VpSource& s, uint32_t* out) {
  const bool rankine = isa == Nv30ShaderIsa::Rankine;
  const uint32_t temps = rankine ? 16u : kNv30VpCurieTemps;   // the source field holds 4 / 5 bits
  if (s.type < kNv30VpTemp || s.type > kNv30VpConst || s.temp >= temps || !swizzle_valid(s.swizzle)) [[unlikely]] return false;
  if (rankine) {
    *out = uint32_t(s.type) | uint32_t(s.temp) << 2 | vp_swizzle8(s.swizzle) << 6 | uint32_t(s.negate) << 14;
  } else {
    *out = uint32_t(s.type) | uint32_t(s.temp) << 2 | vp_swizzle8(s.swizzle) << 8 | uint32_t(s.negate) << 16;
  }
  return true;
}

constexpr Nv30VpSource kUnusedVpSource{};

}  // namespace

bool nv30_encode_vp(Nv30ShaderIsa isa, const Nv30VpInstruction& in, Nv30ShaderWords* out) {
  const bool rankine = isa == Nv30ShaderIsa::Rankine;
  const bool branch = in.scalar && (in.opcode == kNv30VpScaBra || in.opcode == kNv30VpScaCal);
  if (in.condition > 7 || !swizzle_valid(in.condition_swizzle) || in.input >= kNv30VpInputs || in.constant >= kNv30VpConstants ||
      in.mask > 0xf || in.opcode > 0x1f) [[unlikely]]
    return false;
  if (!in.scalar && in.opcode > kNv30VpVecTxl) [[unlikely]] return false;
  if (rankine && in.saturate) [[unlikely]] return false;
  if (rankine && in.scalar && in.dest == Nv30VpDestKind::Output) [[unlikely]] return false;
  if (in.dest == Nv30VpDestKind::Temp && in.dest_index >= (rankine ? kNv30VpRankineTemps : kNv30VpCurieTemps)) [[unlikely]] return false;
  if (in.dest == Nv30VpDestKind::Output && in.dest_index >= kNv30VpOutputs) [[unlikely]] return false;
  if (branch && (in.src_used[2] || in.branch_target >= 512u)) [[unlikely]] return false;

  uint32_t src[3];
  for (uint32_t i = 0; i < 3; ++i) {
    if (!vp_source(isa, in.src_used[i] ? in.src[i] : kUnusedVpSource, &src[i])) [[unlikely]] return false;
  }
  if (branch) src[2] = 0;
  Nv30ShaderWords w;
  const uint32_t mask = vp_mask(in.mask);
  const uint32_t abs_bits = uint32_t(in.src_used[0] && in.src[0].absolute) << 21 | uint32_t(in.src_used[1] && in.src[1].absolute) << 22 |
                            uint32_t(in.src_used[2] && in.src[2].absolute) << 23;
  if (rankine) {
    w.w0 = (in.scalar ? (uint32_t(in.opcode) >> 4) & 1u : 0u) | vp_swizzle8(in.condition_swizzle) << 3 | uint32_t(in.condition) << 11 |
           uint32_t(in.condition != kNv30CondTr) << 14 | uint32_t(in.condition_update) << 15 | abs_bits;
    switch (in.dest) {
      case Nv30VpDestKind::None: w.w0 |= 0xfu << 16; break;
      case Nv30VpDestKind::Temp: w.w0 |= uint32_t(in.dest_index) << 16; break;
      case Nv30VpDestKind::Output: w.w0 |= 0x1fu << 16; break;
    }
    w.w1 = (src[0] >> 6) | uint32_t(in.input) << 9 | uint32_t(in.constant) << 14 | (in.scalar ? 0u : uint32_t(in.opcode)) << 23 |
           (in.scalar ? uint32_t(in.opcode) & 0xfu : 0u) << 28;
    w.w2 = (src[0] & 0x3fu) << 26 | src[1] << 11 | (src[2] >> 4);
    if (branch) w.w2 |= uint32_t(in.branch_target) << 2;
    w.w3 = (src[2] & 0xfu) << 28 | uint32_t(in.last);
    if (in.dest == Nv30VpDestKind::Output) {
      // Output address bits 10:2 and OUT_TARGET (bit 11) = the output buffer; the vector output mask in bits 15:12.
      w.w3 |= uint32_t(in.dest_index) << 2 | 1u << 11 | mask << 12;
    } else {
      // No output; the mask goes to the temp masks also with no temp (temp 0xf), where it selects the condition components updated.
      w.w3 |= 0x1fu << 2 | mask << (in.scalar ? 24 : 20);
    }
  } else {
    w.w0 = vp_swizzle8(in.condition_swizzle) << 2 | uint32_t(in.condition) << 10 | uint32_t(in.condition != kNv30CondTr) << 13 |
           uint32_t(in.condition_update) << 14 | uint32_t(in.condition_update) << 29 | abs_bits | uint32_t(in.saturate) << 26;
    // The vector destination temp (0x3f none) and the scalar one (0x1f none).
    const bool vec_temp = !in.scalar && in.dest == Nv30VpDestKind::Temp;
    const bool sca_temp = in.scalar && in.dest == Nv30VpDestKind::Temp;
    w.w0 |= (vec_temp ? uint32_t(in.dest_index) : 0x3fu) << 15;
    if (!in.scalar && in.dest == Nv30VpDestKind::Output) w.w0 |= 1u << 30;
    w.w1 = (src[0] >> 9) | uint32_t(in.input) << 8 | uint32_t(in.constant) << 12 | (in.scalar ? 0u : uint32_t(in.opcode)) << 22 |
           (in.scalar ? uint32_t(in.opcode) : 0u) << 27;
    w.w2 = (src[0] & 0x1ffu) << 23 | src[1] << 6 | (src[2] >> 11);
    w.w3 = (src[2] & 0x7ffu) << 21 | uint32_t(in.last);
    w.w3 |= (sca_temp ? uint32_t(in.dest_index) : 0x1fu) << 7;
    if (in.scalar && in.dest == Nv30VpDestKind::Output) w.w3 |= 1u << 12;
    w.w3 |= (in.dest == Nv30VpDestKind::Output ? uint32_t(in.dest_index) : 0x1fu) << 2;
    w.w3 |= mask << (in.scalar ? 17 : 13);   // also with no destination (the condition components updated)
    if (branch) {
      w.w2 |= (uint32_t(in.branch_target) >> 3) & 0x3fu;
      w.w3 |= (uint32_t(in.branch_target) & 7u) << 29;
    }
  }
  *out = w;
  return true;
}

Nv30VpFields nv30_decode_vp(Nv30ShaderIsa isa, const Nv30ShaderWords& in) {
  Nv30VpFields f;
  if (isa == Nv30ShaderIsa::Rankine) {
    f.vector_op = uint8_t((in.w1 >> 23) & 0x1fu);
    f.scalar_op = uint8_t(((in.w1 >> 28) & 0xfu) | (in.w0 & 1u) << 4);
    const uint32_t s0 = (in.w1 & 0x1ffu) << 6 | in.w2 >> 26;
    const uint32_t s1 = (in.w2 >> 11) & 0x7fffu;
    const uint32_t s2 = (in.w2 & 0x7ffu) << 4 | in.w3 >> 28;
    f.src_type[0] = uint8_t(s0 & 3u);
    f.src_type[1] = uint8_t(s1 & 3u);
    f.src_type[2] = uint8_t(s2 & 3u);
    f.constant = uint16_t((in.w1 >> 14) & 0xffu);
    f.branch_target = uint16_t((in.w2 >> 2) & 0x1ffu);
  } else {
    f.vector_op = uint8_t((in.w1 >> 22) & 0x1fu);
    f.scalar_op = uint8_t((in.w1 >> 27) & 0x1fu);
    const uint32_t s0 = (in.w1 & 0xffu) << 9 | in.w2 >> 23;
    const uint32_t s1 = (in.w2 >> 6) & 0x1ffffu;
    const uint32_t s2 = (in.w2 & 0x3fu) << 11 | in.w3 >> 21;
    f.src_type[0] = uint8_t(s0 & 3u);
    f.src_type[1] = uint8_t(s1 & 3u);
    f.src_type[2] = uint8_t(s2 & 3u);
    f.constant = uint16_t((in.w1 >> 12) & 0xffu);
    f.branch_target = uint16_t((in.w2 & 0x3fu) << 3 | in.w3 >> 29);
  }
  f.last = (in.w3 & 1u) != 0;
  return f;
}

bool nv30_vp_set_constant(Nv30ShaderIsa isa, Nv30ShaderWords* words, uint32_t constant) {
  if (constant >= kNv30VpConstants) [[unlikely]] return false;
  const uint32_t shift = isa == Nv30ShaderIsa::Rankine ? 14 : 12;
  words->w1 = (words->w1 & ~(0xffu << shift)) | constant << shift;
  return true;
}

bool nv30_vp_set_branch_target(Nv30ShaderIsa isa, Nv30ShaderWords* words, uint32_t target) {
  if (target >= 512u) [[unlikely]] return false;
  if (isa == Nv30ShaderIsa::Rankine) {
    words->w2 = (words->w2 & ~(0x1ffu << 2)) | target << 2;
  } else {
    words->w2 = (words->w2 & ~0x3fu) | (target >> 3);
    words->w3 = (words->w3 & ~(7u << 29)) | (target & 7u) << 29;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------

bool nv30_fp_opcode_exists(Nv30ShaderIsa isa, uint8_t opcode) {
  // Bit n: opcode n exists on both (section 11 list); the Rankine-only and Curie-only opcodes on top.
  constexpr uint64_t kCommon = 0x7fffffull /* 0x00-0x16 */ | 1ull << 0x17 | 1ull << 0x18 | 1ull << 0x19 | 1ull << 0x1a | 1ull << 0x1c |
                               1ull << 0x1d | 1ull << 0x20 | 1ull << 0x21 | 1ull << 0x22 | 1ull << 0x23 | 1ull << 0x24 | 1ull << 0x25 |
                               1ull << 0x27 | 1ull << 0x28 | 1ull << 0x29 | 1ull << 0x2a | 1ull << 0x2e | 1ull << 0x31 | 1ull << 0x3a;
  constexpr uint64_t kRankine = kCommon | 1ull << 0x1b | 1ull << 0x1e | 1ull << 0x1f | 1ull << 0x26 | 1ull << 0x36;
  constexpr uint64_t kCurie = kCommon | 1ull << 0x2f | 1ull << 0x38 | 1ull << 0x3c;
  if (opcode > 0x3f) return false;
  return (((isa == Nv30ShaderIsa::Rankine ? kRankine : kCurie) >> opcode) & 1u) != 0;
}

namespace {

uint32_t fp_swizzle(const uint8_t s[4]) {
  return uint32_t(s[0] & 3u) | uint32_t(s[1] & 3u) << 2 | uint32_t(s[2] & 3u) << 4 | uint32_t(s[3] & 3u) << 6;
}

bool fp_source(Nv30ShaderIsa isa, const Nv30FpSource& s, uint32_t* out) {
  if (s.type > kNv30FpConst || s.index >= nv30_fp_registers(isa) || !swizzle_valid(s.swizzle)) [[unlikely]] return false;
  *out = uint32_t(s.type) | uint32_t(s.index) << 2 | uint32_t(s.half) << 8 | fp_swizzle(s.swizzle) << 9 | uint32_t(s.negate) << 17;
  return true;
}

uint32_t fp_condition(uint8_t condition, const uint8_t swizzle[4]) { return uint32_t(condition) << 18 | fp_swizzle(swizzle) << 21; }

}  // namespace

bool nv30_encode_fp(Nv30ShaderIsa isa, const Nv30FpInstruction& in, Nv30ShaderWords* out) {
  const bool rankine = isa == Nv30ShaderIsa::Rankine;
  if (!nv30_fp_opcode_exists(isa, in.opcode) || in.dest >= nv30_fp_registers(isa) || in.mask > 0xf || in.input > 0xf ||
      in.texture_unit >= kNv30FpTextureUnits || in.precision > 2 || in.condition > 7 || !swizzle_valid(in.condition_swizzle) ||
      in.scale > 7 || in.scale == 4) [[unlikely]]
    return false;
  if (rankine && (in.no_dest || in.input == kNv30FpAttrFacing)) [[unlikely]] return false;
  uint32_t src[3];
  for (uint32_t i = 0; i < 3; ++i) {
    if (!fp_source(isa, in.src[i], &src[i])) [[unlikely]] return false;
  }
  Nv30ShaderWords w;
  w.w0 = uint32_t(in.end) | uint32_t(in.dest) << 1 | uint32_t(in.dest_half) << 7 | uint32_t(in.condition_update) << 8 |
         uint32_t(in.mask) << 9 | uint32_t(in.input) << 13 | uint32_t(in.texture_unit) << 17 | uint32_t(in.precision) << 22 |
         uint32_t(in.opcode) << 24 | uint32_t(in.no_dest) << 30 | uint32_t(in.saturate) << 31;
  w.w1 = src[0] | fp_condition(in.condition, in.condition_swizzle) | uint32_t(in.src[0].absolute) << 29;
  w.w2 = src[1] | uint32_t(in.src[1].absolute) << 18 | uint32_t(in.scale) << 28;
  w.w3 = src[2] | uint32_t(in.src[2].absolute) << 18;
  *out = w;
  return true;
}

bool nv30_encode_fp_branch(Nv30ShaderIsa isa, const Nv30FpBranch& in, Nv30ShaderWords* out) {
  if (isa == Nv30ShaderIsa::Rankine || in.operation > kNv30FpRet || in.condition > 7 || !swizzle_valid(in.condition_swizzle) ||
      in.target > 0x7fffffffu || in.end_target > 0x7fffffffu) [[unlikely]]
    return false;
  Nv30ShaderWords w;
  w.w0 = uint32_t(in.end) | uint32_t(in.operation) << 24;
  w.w1 = fp_condition(in.condition, in.condition_swizzle);
  w.w2 = 1u << 31;
  switch (in.operation) {
    case kNv30FpLoop:
      w.w2 |= uint32_t(in.count) << 2 | uint32_t(in.initial) << 10 | uint32_t(in.increment) << 19;
      w.w3 = in.end_target;
      break;
    case kNv30FpRep:
      w.w2 |= uint32_t(in.count) << 2 | uint32_t(in.count) << 10 | uint32_t(in.count) << 19;
      w.w3 = in.end_target;
      break;
    case kNv30FpIf:
      w.w2 |= in.target;
      w.w3 = in.end_target;
      break;
    case kNv30FpCal:
      w.w2 |= in.target;
      break;
    default:   // BRK, RET: the condition only
      break;
  }
  *out = w;
  return true;
}

bool nv30_fp_is_branch(Nv30ShaderIsa isa, const Nv30ShaderWords& in) { return isa == Nv30ShaderIsa::Curie && (in.w2 >> 31) != 0; }

bool nv30_fp_has_inline_constant(Nv30ShaderIsa isa, const Nv30ShaderWords& in) {
  if (nv30_fp_is_branch(isa, in)) return false;
  return (in.w1 & 3u) == kNv30FpConst || (in.w2 & 3u) == kNv30FpConst || (in.w3 & 3u) == kNv30FpConst;
}

}  // namespace hardware::nv_nv30

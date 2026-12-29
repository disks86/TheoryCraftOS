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

// The vertex prolog (Agx.md 11.9): attribute fetch and conversion in front of a vertex program. See AgxVertexProlog.hpp.
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxVertexProlog.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"

namespace hardware::agx {
namespace {

constexpr uint32_t kVertexIdReg = 5, kInstanceIdReg = 6, kAttributeBase = 8;
constexpr uint32_t kLoadsPerWait = 8;           // Mesa keeps at most 8 operations outstanding per scoreboard slot (Agx.md 11.9)
constexpr uint32_t kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u, kFloatMinusZero = 0x80000000u;

AgxOperand r32(uint32_t reg) { return AgxOperand::reg(reg * 2, 32); }
AgxOperand r64(uint32_t reg) { return AgxOperand::reg(reg * 2, 64); }
AgxOperand u32(uint32_t half) { return AgxOperand::uniform(half, 32); }

// 1 / (2^k - 1) and 1 / (2^(k-1) - 1) as the single-precision factors of the normalised conversions, for k = 2, 8, 10, 16, 32 bits.
uint32_t unorm_factor(uint32_t bits) {
  switch (bits) {
    case 2: return 0x3EAAAAABu;    // 1/3
    case 8: return 0x3B808081u;    // 1/255
    case 10: return 0x3A802008u;   // 1/1023
    case 16: return 0x37800080u;   // 1/65535
    default: return 0x2F800000u;   // 1/4294967295 rounds to 2^-32
  }
}
uint32_t snorm_factor(uint32_t bits) {
  switch (bits) {
    case 2: return kFloatOne;      // 1/1
    case 8: return 0x3C010204u;    // 1/127
    case 10: return 0x3B004020u;   // 1/511
    case 16: return 0x38000100u;   // 1/32767
    default: return 0x30000000u;   // 1/2147483647 rounds to 2^-31
  }
}

bool type_is_float_like(AgxAttributeType t) { return t != AgxAttributeType::Uint && t != AgxAttributeType::Sint; }
bool type_is_signed(AgxAttributeType t) {
  return t == AgxAttributeType::Snorm || t == AgxAttributeType::Sscaled || t == AgxAttributeType::Sint;
}

class PrologWriter {
 public:
  PrologWriter(ByteBuffer& code, uint32_t scratch) : w_(code), scratch_(scratch) {}

  template <uint64_t N>
  void emit(AgxOp op, const AgxOperand (&operands)[N]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(operands));
  }
  template <uint64_t N, uint64_t M>
  void emit(AgxOp op, const AgxOperand (&operands)[N], const AgxFieldValue (&fields)[M]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(operands), ArrayView<const AgxFieldValue>(fields));
  }
  void ldimm(uint32_t reg, uint32_t bits) { emit(AgxOp::Ldimm32, {r32(reg)}, {{AgxField::Imm, bits}}); }
  void wait() {
    const AgxFieldValue f[] = {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}};
    (void)w_.emit(AgxOp::Wait, ArrayView<const AgxOperand>(), ArrayView<const AgxFieldValue>(f));
  }
  // dest = value << left >> right, the right shift arithmetic when `sign`: extracts and extends a bit field without depending on how
  // a narrower register was extended.
  void field(uint32_t dest, AgxOperand value, uint32_t left, uint32_t right, bool sign) {
    AgxOperand v = value;
    if (left != 0) {
      emit(AgxOp::Shl, {r32(dest), value, AgxOperand::imm(left)});
      v = r32(dest);
    }
    if (sign) emit(AgxOp::Asr, {r32(dest), v, AgxOperand::imm(right), AgxOperand::imm(0)});
    else if (right != 0) emit(AgxOp::Shr, {r32(dest), v, AgxOperand::imm(right)});
    else if (left == 0) emit(AgxOp::Mov, {r32(dest), v});
  }
  // Turns the integer in `reg` (already extended) into the attribute's type; `bits` selects the normalisation factor.
  void convert(uint32_t reg, AgxAttributeType type, uint32_t bits) {
    if (!type_is_float_like(type)) return;
    const AgxFieldValue rte[] = {{AgxField::Round, static_cast<uint32_t>(AgxRound::Rte)}};
    emit(type_is_signed(type) ? AgxOp::S32ToF : AgxOp::U32ToF, {r32(reg), r32(reg)}, rte);
    if (type == AgxAttributeType::Unorm || type == AgxAttributeType::Snorm) {
      ldimm(constant(), type == AgxAttributeType::Unorm ? unorm_factor(bits) : snorm_factor(bits));
      emit(AgxOp::Fmul, {r32(reg), r32(reg), r32(constant())});
    }
    if (type == AgxAttributeType::Snorm) {
      // The most negative value maps below -1 and is clamped to it (the GL and Vulkan rule max(x / (2^(k-1) - 1), -1)).
      ldimm(constant(), kFloatMinusOne);
      const AgxFieldValue lt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxFcond::Flt)}};
      emit(AgxOp::Fcsel, {r32(reg), r32(reg), r32(constant()), r32(constant()), r32(reg)}, lt);
    }
  }

  uint32_t element() const { return scratch_; }        // the element index
  uint32_t address() const { return scratch_ + 2; }    // a 64-bit pair: the base address, then the element's address
  uint32_t product() const { return scratch_ + 4; }    // a 64-bit pair: element * stride, or the high word of the division
  uint32_t constant() const { return scratch_ + 6; }
  uint32_t temporary() const { return scratch_ + 7; }
  uint32_t highest() const { return scratch_ + 7; }

  bool end_check(const char** message, gpu::ShaderError* error) const {
    if (w_.ok()) return true;
    *message = w_.out_of_memory() ? "out of memory" : "a prolog instruction that does not encode";
    *error = w_.out_of_memory() ? gpu::ShaderError::OutOfMemory : gpu::ShaderError::BadArgument;
    return false;
  }

 private:
  AgxProgramWriter w_;
  uint32_t scratch_;
};

// element = instance / divisor for a constant divisor >= 1 (in `p.element()`), by the round-up multiply of Granlund and Montgomery: with
// l = ceil(log2 d) and m = floor(2^32 (2^l - d) / d) + 1, t = mulhi(m, n) and q = (t + ((n - t) >> 1)) >> (l - 1), exact for every
// 32-bit n. Powers of two are a shift.
void divide_instance(PrologWriter& p, uint32_t divisor) {
  const AgxOperand n = r32(kInstanceIdReg);
  if ((divisor & (divisor - 1)) == 0) {
    p.field(p.element(), n, 0, static_cast<uint32_t>(__builtin_ctz(divisor)), false);
    return;
  }
  const uint32_t l = 32u - static_cast<uint32_t>(__builtin_clz(divisor - 1));
  const uint64_t m = ((static_cast<uint64_t>((1ull << l) - divisor) << 32) / divisor) + 1;
  p.ldimm(p.constant(), static_cast<uint32_t>(m));
  p.emit(AgxOp::Imul, {r64(p.product()), n, r32(p.constant())});
  const AgxOperand t = r32(p.product() + 1);
  p.emit(AgxOp::Isub, {r32(p.temporary()), n, t});
  p.emit(AgxOp::Shr, {r32(p.temporary()), r32(p.temporary()), AgxOperand::imm(1)});
  p.emit(AgxOp::Iadd, {r32(p.temporary()), r32(p.temporary()), t});
  p.field(p.element(), r32(p.temporary()), 0, l - 1, false);
}

}  // namespace

uint32_t agx_vertex_attribute_bytes(const AgxVertexAttribute& a) {
  if (a.components < 1 || a.components > 4) [[unlikely]] return 0;
  switch (a.bits) {
    case 8: case 16: return a.type == AgxAttributeType::Float && a.bits == 8 ? 0u : a.components * (a.bits / 8u);
    case 32: return a.components * 4u;
    case 10: return a.type == AgxAttributeType::Float || a.components != 4 ? 0u : 4u;
    default: return 0;
  }
}

gpu::ShaderError agx_vertex_prolog(const AgxVertexPrologKey& key, ByteBuffer& code, uint32_t* general_halves, const char** message) {
  *message = "";
  const uint32_t n = key.attribute_count;
  if (n > kAgxMaxAttributes) [[unlikely]] {
    *message = "more attributes than the convention's registers";
    return gpu::ShaderError::BadArgument;
  }
  for (uint32_t a = 0; a < n; ++a) {
    const AgxVertexAttribute& at = key.attributes[a];
    if (!at.enabled) continue;
    const uint32_t bytes = agx_vertex_attribute_bytes(at);
    if (bytes == 0) [[unlikely]] {
      *message = "an attribute format the prolog does not have";
      return gpu::ShaderError::BadArgument;
    }
    const uint32_t unit = at.bits == 10 ? 4u : at.bits / 8u;
    if (at.stride % unit != 0) [[unlikely]] {
      *message = "an attribute stride that is not a multiple of its component size";
      return gpu::ShaderError::BadArgument;
    }
  }

  PrologWriter p(code, kAttributeBase + 4 * n);
  // The vertex id r5 already includes the base vertex (u(6n) is there for the main program); instance ids start at 0 and the base
  // instance is added after the divisor, as GL and Vulkan define the instanced element.
  const uint32_t base_instance_uniform = 6 * n + 2;
  uint32_t outstanding = 0;

  // Fetch: one load per enabled attribute, its raw components at the start of the attribute's registers.
  for (uint32_t a = 0; a < n; ++a) {
    const AgxVertexAttribute& at = key.attributes[a];
    if (!at.enabled) continue;
    if (!at.per_instance) {
      p.emit(AgxOp::Mov, {r32(p.element()), r32(kVertexIdReg)});
    } else if (at.divisor == 0) {
      p.emit(AgxOp::Mov, {r32(p.element()), u32(base_instance_uniform)});
    } else {
      divide_instance(p, at.divisor);
      p.emit(AgxOp::Iadd, {r32(p.element()), r32(p.element()), u32(base_instance_uniform)});
    }
    // Robustness: an element past the clamp reads the clamp's element.
    const AgxOperand clamp = u32(4 * n + 2 * a);
    const AgxFieldValue ugt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxIcond::Ugt)}};
    p.emit(AgxOp::Icsel, {r32(p.element()), r32(p.element()), clamp, clamp, r32(p.element())}, ugt);
    // address = base + element * stride in 64 bits.
    p.emit(AgxOp::Mov, {r32(p.address()), u32(4 * a)});
    p.emit(AgxOp::Mov, {r32(p.address() + 1), u32(4 * a + 2)});
    if (at.stride < 256) {
      p.emit(AgxOp::Imul, {r64(p.product()), r32(p.element()), AgxOperand::imm(at.stride)});
    } else {
      p.ldimm(p.constant(), at.stride);
      p.emit(AgxOp::Imul, {r64(p.product()), r32(p.element()), r32(p.constant())});
    }
    p.emit(AgxOp::Iadd, {r64(p.address()), r64(p.address()), r64(p.product())});

    const uint32_t reg = kAttributeBase + 4 * a;
    const bool packed = at.bits == 10;
    const uint32_t count = packed ? 1u : at.components;
    const uint32_t mask = (1u << count) - 1;
    AgxOperand dest = packed || at.bits == 32 ? AgxOperand::reg(reg * 2, 32) : AgxOperand::reg(reg * 2, 16);
    dest.count = static_cast<uint8_t>(count);
    dest.mask = static_cast<uint8_t>(mask);
    const AgxFormat format = packed || at.bits == 32 ? AgxFormat::I32 : at.bits == 16 ? AgxFormat::I16 : AgxFormat::I8;
    const AgxOperand base = r64(p.address());
    const AgxFieldValue fields[] = {{AgxField::Format, static_cast<uint32_t>(format)},
                                    {AgxField::Mask, mask},
                                    {AgxField::Shift, 0},
                                    {AgxField::Coherency, static_cast<uint32_t>(AgxCoherent::Incoherent)},
                                    {AgxField::Waitgroup, static_cast<uint32_t>(AgxGroup::A)}};
    p.emit(AgxOp::Load, {dest, base, AgxOperand::imm(0)}, fields);
    if (++outstanding == kLoadsPerWait) {
      p.wait();
      outstanding = 0;
    }
  }
  if (outstanding != 0) p.wait();

  // Conversion, and the defaults of the components the format does not have.
  for (uint32_t a = 0; a < n; ++a) {
    const AgxVertexAttribute& at = key.attributes[a];
    const uint32_t reg = kAttributeBase + 4 * a;
    const bool float_like = !at.enabled || type_is_float_like(at.type);
    const uint32_t have = at.enabled ? at.components : 0u;
    for (uint32_t c = have; c < 4; ++c) p.ldimm(reg + c, c == 3 ? (float_like ? kFloatOne : 1u) : 0u);
    if (!at.enabled) continue;
    const bool sign = type_is_signed(at.type);
    if (at.bits == 10) {
      // One word in r(reg): w from bits 30..31, then z, y and x, the last in place.
      for (uint32_t c = 4; c-- > 0;) {
        const uint32_t width = c == 3 ? 2u : 10u, low = 10u * c;
        p.field(reg + c, r32(reg), 32u - width - low, 32u - width, sign);
        p.convert(reg + c, at.type, width);
      }
      continue;
    }
    if (at.bits == 32) {
      if (at.type != AgxAttributeType::Float) {
        for (uint32_t c = 0; c < at.components; ++c) p.convert(reg + c, at.type, 32);
      }
      continue;
    }
    // 8- or 16-bit components in the halves 2 reg + c, widened into r(reg + c) from the last component down, so that each raw half is
    // read before the register that overlaps it is written.
    for (uint32_t c = at.components; c-- > 0;) {
      const AgxOperand raw = AgxOperand::reg(reg * 2 + c, 16);
      if (at.type == AgxAttributeType::Float) {
        // Half to single precision: an fp16 operand of a 32-bit add of -0.
        p.ldimm(p.constant(), kFloatMinusZero);
        p.emit(AgxOp::Fadd, {r32(reg + c), raw, r32(p.constant())});
        continue;
      }
      const uint32_t shift = 32u - at.bits;
      p.field(reg + c, raw, shift, shift, sign);
      p.convert(reg + c, at.type, at.bits);
    }
  }

  gpu::ShaderError error = gpu::ShaderError::None;
  if (!p.end_check(message, &error)) [[unlikely]] return error;
  *general_halves = (2 * (p.highest() + 1) + 7) & ~7u;
  return gpu::ShaderError::None;
}

}  // namespace hardware::agx

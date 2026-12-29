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

// A model of the Mali Utgard PP shader core for host tests: runs encoded PP programs for one fragment, as docs/Hardware/Arm/MaliUtgard.md 11.4 and
// MaliUtgard.ShaderIsa.md describe them, in float32 on the host. The units of an instruction run in the field order (varying, sampler, uniform,
// multipliers, adders, combiner, branch); every unit reads the registers as they were before the instruction and the writes land together at its
// end; the pipeline results (^discard for the coordinates, ^texture, ^uniform, ^vmul, ^fmul) exist only inside the instruction. The select of both
// adders takes the scalar multiplier's result as its condition (Mesa's ppir_lower_select). gl_FragCoord.w is what the hardware gives (w; Mesa
// inverts it in the shader). The fragment stack (spills): vec4 stores through the temporary-write field and loads through the uniform field with
// source 3, at negative indices from the stack pointer (the stack size), a load of a slot never stored is an error. Anything the model does not
// know (a scalar or offset temporary access, a framebuffer read, offset varying loads, perspective
// division, an unknown opcode) ends the run with an error instead of guessing.
#pragma once
#include <math.h>
#include <stdint.h>
#include <functional>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpIsa.hpp"

namespace drivertest {

struct PpVec4 {
  float v[4] = {0, 0, 0, 0};
  float& operator[](uint32_t i) { return v[i & 3]; }
  float operator[](uint32_t i) const { return v[i & 3]; }
};

struct PpSampleRequest {
  uint32_t sampler = 0;
  bool cube = false;
  PpVec4 coords;
  uint32_t coord_mask = 0;   // the coordinate components loaded
  bool lod_given = false, explicit_lod = false;
  float lod = 0;
};

struct PpFragmentInputs {
  std::vector<PpVec4> varyings;   // by vec4 slot
  std::vector<PpVec4> uniforms;   // by row
  PpVec4 frag_coord;              // x, y, z and the clip w, as the PP gives them
  bool front_facing = true;
  uint32_t stack_slots = 0;       // vec4 slots of the fragment stack (frame word 13): indices -1 .. -slots from the stack pointer
  std::function<PpVec4(const PpSampleRequest&)> sample;
};

struct PpFragmentResult {
  bool ok = false;
  const char* error = "";
  bool discarded = false;
  uint32_t executed = 0;   // instructions
  PpVec4 regs[12];
  uint32_t stack_reads = 0, stack_writes = 0;
};

class PpShaderModel {
 public:
  static float half_to_float(uint16_t h) {
    const uint32_t sign = h >> 15, exponent = h >> 10 & 0x1F, mantissa = h & 0x3FF;
    float magnitude;
    if (exponent == 0) magnitude = ldexpf(static_cast<float>(mantissa), -24);
    else if (exponent == 31) magnitude = mantissa ? NAN : INFINITY;
    else magnitude = ldexpf(static_cast<float>(mantissa | 0x400), static_cast<int>(exponent) - 25);
    return sign ? -magnitude : magnitude;
  }

  static PpFragmentResult run(const std::vector<uint32_t>& code, const PpFragmentInputs& in) {
    using namespace hardware::mali_utgard;
    using namespace hardware::mali_utgard::pp_isa;
    PpFragmentResult r;
    PpVec4 regs[12];
    std::vector<PpVec4> stack(in.stack_slots);
    std::vector<bool> stack_written(in.stack_slots, false);
    // Slot of a 16-bit stack index: -1 .. -slots (two's complement), else -1.
    auto stack_slot = [&](uint32_t index) -> int32_t {
      const int32_t k = -static_cast<int32_t>(static_cast<int16_t>(index & 0xFFFF));
      return k >= 1 && static_cast<uint32_t>(k) <= in.stack_slots ? k - 1 : -1;
    };
    uint64_t pc = 0;
    for (uint32_t step = 0; step < 100000; ++step) {
      PpInstruction i;
      if (pc >= code.size() || PpInstruction::decode(ArrayView<const uint32_t>(code.data() + pc, code.size() - pc), &i) != PpDecodeError::None)
        return fail(r, "decode");
      ++r.executed;
      PpVec4 next[12];
      for (uint32_t k = 0; k < 12; ++k) next[k] = regs[k];
      PpVec4 coords, texture, uniform, vmul, constants[2];
      float fmul = 0;
      uint32_t coord_mask = 0;
      bool coord_cube = false;
      for (uint32_t c = 0; c < 2; ++c)
        for (uint32_t k = 0; k < 4; ++k) constants[c][k] = half_to_float(i.constant(c, k));
      bool bad = false;
      auto read_vec4 = [&](uint32_t reg) -> PpVec4 {
        if (reg < 12) return regs[reg];
        if (reg == 12) return constants[0];
        if (reg == 13) return constants[1];
        if (reg == 14) return texture;
        return uniform;
      };
      auto operand = [&](uint32_t reg, uint32_t swizzle, bool absolute, bool negate) {
        const PpVec4 src = read_vec4(reg);
        PpVec4 o;
        for (uint32_t k = 0; k < 4; ++k) {
          float x = src[swizzle >> (2 * k) & 3];
          if (absolute) x = fabsf(x);
          o[k] = negate ? -x : x;
        }
        return o;
      };
      auto scalar = [&](uint32_t index, bool absolute, bool negate) {
        float x = read_vec4(index >> 2)[index & 3];
        if (absolute) x = fabsf(x);
        return negate ? -x : x;
      };
      auto modify = [](float x, uint32_t mod) {
        switch (mod) {
          case 1: return x < 0 ? 0.0f : x > 1 ? 1.0f : x;
          case 2: return x < 0 ? 0.0f : x;
          case 3: return nearbyintf(x);
        }
        return x;
      };
      auto write_vec4 = [&](uint32_t reg, uint32_t mask, const PpVec4& value) {
        if (reg >= 12) {
          bad |= mask != 0;
          return;
        }
        for (uint32_t k = 0; k < 4; ++k)
          if (mask >> k & 1u) next[reg][k] = value[k];
      };

      // Varying.
      if (i.has(Slot::Varying)) {
        const uint32_t source = i.varying_source();
        PpVec4 value;
        uint32_t dest, mask;
        if (i.varying_register_form()) {
          if (source != pp_varying_source::kRegister && source != pp_varying_source::kCubeRegister) return fail(r, "varying source");
          value = operand(i.get(VaryingReg::Field::Source), i.get(VaryingReg::Field::Swizzle), i.get(VaryingReg::Field::Absolute),
                          i.get(VaryingReg::Field::Negate));
          dest = i.get(VaryingReg::Field::Dest);
          mask = i.get(VaryingReg::Field::Mask);
          if (dest != vec4_reg::kDiscard) return fail(r, "register-form varying not to the coordinates");
          coords = value;
          coord_mask = mask;
          coord_cube = source == pp_varying_source::kCubeRegister;
        } else {
          if (i.get(VaryingImm::Field::OffsetVector) != kPpVaryingNoOffset) return fail(r, "offset varying load");
          const uint32_t alignment = i.get(VaryingImm::Field::Alignment);
          const uint32_t index = i.get(VaryingImm::Field::Index);
          if (source == pp_varying_source::kVarying) {
            const uint32_t first = alignment == 3 ? index << 2 : index << alignment;   // the component index
            const uint32_t count = alignment == 3 ? 3 : 1u << alignment;
            for (uint32_t k = 0; k < count; ++k) {
              const uint32_t component = first + k;
              if (component / 4 >= in.varyings.size()) return fail(r, "varying past the inputs");
              value[k] = in.varyings[component / 4][component % 4];
            }
          } else if (source == pp_varying_source::kFragCoord) {
            value = in.frag_coord;
          } else if (source == pp_varying_source::kFrontFacing) {
            value[0] = in.front_facing ? 1.0f : 0.0f;
          } else {
            return fail(r, "varying source");
          }
          dest = i.get(VaryingImm::Field::Dest);
          mask = i.get(VaryingImm::Field::Mask);
          // The loaded components go to the masked destination components in order.
          PpVec4 placed;
          uint32_t k = 0;
          for (uint32_t c = 0; c < 4; ++c)
            if (mask >> c & 1u) placed[c] = value[k++];
          // The sampler of the instruction takes the varying unit's result as its coordinates whatever the destination (the reload program of
          // MaliUtgard.md 11.10 loads varying 0 into $1 and samples with it in the same instruction); a register destination also keeps it.
          coords = placed;
          coord_mask = mask;
          coord_cube = source == pp_varying_source::kCubeVarying;
          if (dest != vec4_reg::kDiscard) write_vec4(dest, mask, placed);
        }
      }
      // Sampler.
      if (i.has(Slot::Sampler)) {
        if (!i.get(Ctrl::Field::Sync)) return fail(r, "texture load without sync");
        if (i.get(Sampler::Field::Unknown2) != kPpSamplerUnknown2 || i.get(Sampler::Field::OffsetEn)) return fail(r, "sampler fields");
        PpSampleRequest q;
        q.sampler = i.get(Sampler::Field::Index);
        q.cube = i.get(Sampler::Field::Type) == sampler_type::kCube;
        if (q.cube != coord_cube) return fail(r, "cube sampler without cube coordinates");
        q.coords = coords;
        q.coord_mask = coord_mask;
        q.lod_given = i.get(Sampler::Field::LodBiasEn);
        q.explicit_lod = i.get(Sampler::Field::ExplicitLod);
        if (q.lod_given) q.lod = scalar(i.get(Sampler::Field::LodBias), false, false);
        if (!in.sample) return fail(r, "no texture");
        texture = in.sample(q);
      }
      // Uniform.
      if (i.has(Slot::Uniform)) {
        const uint32_t source = i.get(Uniform::Field::Source);
        if ((source != uniform_src::kUniform && source != uniform_src::kTemporary) || i.get(Uniform::Field::Alignment) != 2 || i.get(Uniform::Field::OffsetEn))
          return fail(r, "uniform load");
        if (source == uniform_src::kTemporary) {
          // A vec4 of the fragment stack, as it was before this instruction.
          const int32_t k = stack_slot(i.get(Uniform::Field::Index));
          if (k < 0) return fail(r, "a stack load outside the stack");
          if (!stack_written[k]) return fail(r, "a stack load of a slot never stored");
          uniform = stack[k];
          ++r.stack_reads;
        } else {
          const uint32_t row = i.get(Uniform::Field::Index);
          if (row >= in.uniforms.size()) return fail(r, "uniform past the inputs");
          uniform = in.uniforms[row];
        }
      }
      // Multipliers.
      if (i.has(Slot::Vec4Mul)) {
        const uint32_t op = i.get(Vec4Mul::Field::Op);
        const PpVec4 a = operand(i.get(Vec4Mul::Field::Arg0Source), i.get(Vec4Mul::Field::Arg0Swizzle), i.get(Vec4Mul::Field::Arg0Absolute),
                                 i.get(Vec4Mul::Field::Arg0Negate));
        const PpVec4 b = operand(i.get(Vec4Mul::Field::Arg1Source), i.get(Vec4Mul::Field::Arg1Swizzle), i.get(Vec4Mul::Field::Arg1Absolute),
                                 i.get(Vec4Mul::Field::Arg1Negate));
        for (uint32_t k = 0; k < 4; ++k) {
          float x;
          if (!mul_op(op, a[k], b[k], &x)) return fail(r, "vec4 multiplier op");
          vmul[k] = modify(x, i.get(Vec4Mul::Field::DestModifier));
        }
        write_vec4(i.get(Vec4Mul::Field::Dest), i.get(Vec4Mul::Field::Mask), vmul);
      }
      if (i.has(Slot::FloatMul)) {
        const float a = scalar(i.get(FloatMul::Field::Arg0Source), i.get(FloatMul::Field::Arg0Absolute), i.get(FloatMul::Field::Arg0Negate));
        const float b = scalar(i.get(FloatMul::Field::Arg1Source), i.get(FloatMul::Field::Arg1Absolute), i.get(FloatMul::Field::Arg1Negate));
        float x;
        if (!mul_op(i.get(FloatMul::Field::Op), a, b, &x)) return fail(r, "scalar multiplier op");
        fmul = modify(x, i.get(FloatMul::Field::DestModifier));
        if (i.get(FloatMul::Field::OutputEn)) {
          const uint32_t d = i.get(FloatMul::Field::Dest);
          if (d >= 48) return fail(r, "scalar write to a special register");
          next[d >> 2][d & 3] = fmul;
        }
      }
      // Adders.
      if (i.has(Slot::Vec4Acc)) {
        const uint32_t op = i.get(Vec4Acc::Field::Op);
        PpVec4 a;
        if (i.get(Vec4Acc::Field::MulIn)) {
          const uint32_t swizzle = i.get(Vec4Acc::Field::Arg0Swizzle);
          for (uint32_t k = 0; k < 4; ++k) {
            float x = vmul[swizzle >> (2 * k) & 3];
            if (i.get(Vec4Acc::Field::Arg0Absolute)) x = fabsf(x);
            a[k] = i.get(Vec4Acc::Field::Arg0Negate) ? -x : x;
          }
        } else {
          a = operand(i.get(Vec4Acc::Field::Arg0Source), i.get(Vec4Acc::Field::Arg0Swizzle), i.get(Vec4Acc::Field::Arg0Absolute),
                      i.get(Vec4Acc::Field::Arg0Negate));
        }
        const PpVec4 b = operand(i.get(Vec4Acc::Field::Arg1Source), i.get(Vec4Acc::Field::Arg1Swizzle), i.get(Vec4Acc::Field::Arg1Absolute),
                                 i.get(Vec4Acc::Field::Arg1Negate));
        PpVec4 result;
        for (uint32_t k = 0; k < 4; ++k) {
          float x;
          if (op == vec4_acc_op::kSum3) x = a[0] + a[1] + a[2];
          else if (op == vec4_acc_op::kSum4) x = a[0] + a[1] + a[2] + a[3];
          else if (!acc_op(op, a[k], b[k], fmul, &x)) return fail(r, "vec4 adder op");
          result[k] = modify(x, i.get(Vec4Acc::Field::DestModifier));
        }
        write_vec4(i.get(Vec4Acc::Field::Dest), i.get(Vec4Acc::Field::Mask), result);
      }
      if (i.has(Slot::FloatAcc)) {
        const float a = i.get(FloatAcc::Field::MulIn) ? fmul
                                                       : scalar(i.get(FloatAcc::Field::Arg0Source), i.get(FloatAcc::Field::Arg0Absolute),
                                                                i.get(FloatAcc::Field::Arg0Negate));
        const float b = scalar(i.get(FloatAcc::Field::Arg1Source), i.get(FloatAcc::Field::Arg1Absolute), i.get(FloatAcc::Field::Arg1Negate));
        float x;
        if (!acc_op(i.get(FloatAcc::Field::Op), a, b, fmul, &x)) return fail(r, "scalar adder op");
        const uint32_t d = i.get(FloatAcc::Field::Dest);
        if (d >= 48 || !i.get(FloatAcc::Field::OutputEn)) return fail(r, "scalar adder destination");
        next[d >> 2][d & 3] = modify(x, i.get(FloatAcc::Field::DestModifier));
      }
      // Combiner.
      if (i.has(Slot::Combine)) {
        if (i.combine_vector_form()) return fail(r, "combiner vector form");
        const float a = scalar(i.get(CombineScalar::Field::Arg0Src), i.get(CombineScalar::Field::Arg0Absolute), i.get(CombineScalar::Field::Arg0Negate));
        float x;
        switch (i.get(CombineScalar::Field::Op)) {
          case combine_scalar_op::kRcp: x = 1.0f / a; break;
          case combine_scalar_op::kMov: x = a; break;
          case combine_scalar_op::kSqrt: x = sqrtf(a); break;
          case combine_scalar_op::kRsqrt: x = 1.0f / sqrtf(a); break;
          case combine_scalar_op::kExp2: x = exp2f(a); break;
          case combine_scalar_op::kLog2: x = log2f(a); break;
          case combine_scalar_op::kSin: x = sinf(a); break;
          case combine_scalar_op::kCos: x = cosf(a); break;
          default: return fail(r, "combiner op");
        }
        const uint32_t d = i.get(CombineScalar::Field::Dest);
        if (i.get(CombineScalar::Field::DestVec) || i.get(CombineScalar::Field::SrcVec) || d >= 48) return fail(r, "combiner destination");
        next[d >> 2][d & 3] = modify(x, i.get(CombineScalar::Field::DestModifier));
      }
      if (i.has(Slot::TempWrite)) {
        // A store of a whole register (alignment 2, source = register x 4) to the stack; it reads the register as before the instruction, as
        // every unit does, and lands with the other writes at the end.
        if (i.is_framebuffer_read()) return fail(r, "framebuffer read");
        const uint32_t source = i.get(TempWrite::Field::Source);
        if (i.get(TempWrite::Field::Alignment) != 2 || i.get(TempWrite::Field::OffsetEn) || (source & 3u) || source >= 48) return fail(r, "temporary write");
        const int32_t k = stack_slot(i.get(TempWrite::Field::Index));
        if (k < 0) return fail(r, "a stack store outside the stack");
        stack[k] = regs[source >> 2];
        stack_written[k] = true;
        ++r.stack_writes;
      }
      if (bad) return fail(r, "vec4 write to a special register");
      for (uint32_t k = 0; k < 12; ++k) regs[k] = next[k];
      // Branch.
      if (i.has(Slot::Branch)) {
        if (i.is_discard()) {
          r.ok = true;
          r.discarded = true;
          for (uint32_t k = 0; k < 12; ++k) r.regs[k] = regs[k];
          return r;
        }
        const float a = read_vec4(i.get(Branch::Field::Arg0Source) >> 2)[i.get(Branch::Field::Arg0Source) & 3];
        const float b = read_vec4(i.get(Branch::Field::Arg1Source) >> 2)[i.get(Branch::Field::Arg1Source) & 3];
        const bool taken = (i.get(Branch::Field::CondLt) && a < b) || (i.get(Branch::Field::CondEq) && a == b) || (i.get(Branch::Field::CondGt) && a > b);
        if (taken) {
          if (i.get(Ctrl::Field::Stop)) return fail(r, "branch on the stop instruction");
          pc = static_cast<uint64_t>(static_cast<int64_t>(pc) + i.branch_target());
          continue;
        }
      }
      if (i.get(Ctrl::Field::Stop)) {
        r.ok = true;
        for (uint32_t k = 0; k < 12; ++k) r.regs[k] = regs[k];
        return r;
      }
      pc += i.words();
    }
    return fail(r, "no stop");
  }

 private:
  static PpFragmentResult fail(PpFragmentResult& r, const char* why) {
    r.ok = false;
    r.error = why;
    return r;
  }
  static float scale(uint32_t op) { return ldexpf(1.0f, op < 4 ? static_cast<int>(op) : static_cast<int>(op) - 8); }
  static bool mul_op(uint32_t op, float a, float b, float* out) {
    if (op < 8) *out = a * b * scale(op);
    else if (op == 8) *out = a == 0 ? 1.0f : 0.0f;
    else if (op == 9) *out = (a != 0 && b != 0) ? 1.0f : 0.0f;
    else if (op == 10) *out = (a != 0 || b != 0) ? 1.0f : 0.0f;
    else if (op == 11) *out = ((a != 0) != (b != 0)) ? 1.0f : 0.0f;
    else if (op == 12) *out = a != b ? 1.0f : 0.0f;
    else if (op == 13) *out = a > b ? 1.0f : 0.0f;
    else if (op == 14) *out = a >= b ? 1.0f : 0.0f;
    else if (op == 15) *out = a == b ? 1.0f : 0.0f;
    else if (op == 16) *out = fminf(a, b);
    else if (op == 17) *out = fmaxf(a, b);
    else if (op == 31) *out = a;
    else return false;
    return true;
  }
  static bool acc_op(uint32_t op, float a, float b, float condition, float* out) {
    if (op < 8 && op != 4) *out = (a + b) * scale(op);
    else if (op == 4) *out = a - floorf(a);
    else if (op == 8) *out = a != b ? 1.0f : 0.0f;
    else if (op == 9) *out = a > b ? 1.0f : 0.0f;
    else if (op == 10) *out = a >= b ? 1.0f : 0.0f;
    else if (op == 11) *out = a == b ? 1.0f : 0.0f;
    else if (op == 12) *out = floorf(a);
    else if (op == 13) *out = ceilf(a);
    else if (op == 14) *out = fminf(a, b);
    else if (op == 15) *out = fmaxf(a, b);
    else if (op == 23) *out = condition != 0 ? a : b;
    else if (op == 31) *out = a;
    else return false;
    return true;
  }
};

}  // namespace drivertest

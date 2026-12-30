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

// The fragment epilog and the varying linkage of the AGX shader backend (Agx.md 11.3, 11.5, 11.9).
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSpilledTarget.hpp"

namespace hardware::agx {
namespace {

constexpr uint32_t kCompactBase = kAgxColorRegisterBase + 4 * kAgxMaxRenderTargets;   // r36..r39: a write-masked colour, packed
constexpr uint32_t kKilledHalf = (kCompactBase + 4) * 2;                                // r40l: the samples a discard removed
// Blending and read-modify-write registers.
constexpr uint32_t kDst = 44;        // r44..r47: the tilebuffer's value (ld_tile)
constexpr uint32_t kSrcTerm = 48, kDstTerm = 49, kFactor = 50, kZero = 51, kOne = 52, kMinusOne = 53;
constexpr uint32_t kResult = 56;     // r56..r59: the blended (or merged) colour
constexpr uint32_t kConstant = 60;   // r60..r63: the blend constants, clamped for fixed-point targets
constexpr uint32_t kBlendHighest = 63;
constexpr uint32_t kBlendConstantUniform = 4;   // u4, u6, u8, u10 (Agx.md 11.9 fragment convention)
constexpr uint32_t kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u;

AgxOperand r32(uint32_t reg) { return AgxOperand::reg(reg * 2, 32); }
AgxOperand negated(AgxOperand o) {
  o.neg = !o.neg;
  return o;
}

uint32_t render_format_integer_bits(uint8_t rf) {
  return rf == static_cast<uint8_t>(AgxRenderFormat::kI8) ? 8u : rf == static_cast<uint8_t>(AgxRenderFormat::kI16) ? 16u
       : rf == static_cast<uint8_t>(AgxRenderFormat::kI32) ? 32u : 0u;
}
// An integer render format holds Integer numbers whose channels fit it; integer numbers need an integer render format.
bool integer_target_valid(const AgxEpilogTarget& t) {
  const uint32_t limit = render_format_integer_bits(t.render_format);
  if ((limit != 0) != (t.numbers == AgxTargetNumbers::Integer)) return false;
  if (limit == 0) return true;
  for (uint32_t c = 0; c < t.components && c < 4; ++c)
    if (t.channel_bits[c] == 0 || t.channel_bits[c] > limit) return false;
  return true;
}

bool blends(const AgxEpilogTarget& t) { return t.blend.enabled && t.numbers != AgxTargetNumbers::Integer; }
bool factor_reads_dst(AgxBlendFactor f) {
  return f == AgxBlendFactor::DstColor || f == AgxBlendFactor::OneMinusDstColor || f == AgxBlendFactor::DstAlpha ||
         f == AgxBlendFactor::OneMinusDstAlpha || f == AgxBlendFactor::SrcAlphaSaturate;
}
bool factor_reads_constant(AgxBlendFactor f) {
  return f == AgxBlendFactor::ConstantColor || f == AgxBlendFactor::OneMinusConstantColor || f == AgxBlendFactor::ConstantAlpha ||
         f == AgxBlendFactor::OneMinusConstantAlpha;
}
bool op_uses_factors(AgxBlendOp op) { return op != AgxBlendOp::Min && op != AgxBlendOp::Max; }
bool blend_reads_dst(const AgxBlend& b) {
  const bool rgb = !op_uses_factors(b.rgb_op) || b.rgb_dst != AgxBlendFactor::Zero || factor_reads_dst(b.rgb_src);
  const bool alpha = !op_uses_factors(b.alpha_op) || b.alpha_dst != AgxBlendFactor::Zero || factor_reads_dst(b.alpha_src);
  return rgb | alpha;
}
bool blend_reads_constant(const AgxBlend& b) {
  return (op_uses_factors(b.rgb_op) && (factor_reads_constant(b.rgb_src) || factor_reads_constant(b.rgb_dst))) ||
         (op_uses_factors(b.alpha_op) && (factor_reads_constant(b.alpha_src) || factor_reads_constant(b.alpha_dst)));
}

class EpilogWriter {
 public:
  explicit EpilogWriter(ByteBuffer& code) : w_(code) {}
  AgxProgramWriter& writer() { return w_; }

  template <uint64_t N>
  void emit(AgxOp op, const AgxOperand (&operands)[N]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(operands));
  }
  template <uint64_t N, uint64_t M>
  void emit(AgxOp op, const AgxOperand (&operands)[N], const AgxFieldValue (&fields)[M]) {
    (void)w_.emit(op, ArrayView<const AgxOperand>(operands), ArrayView<const AgxFieldValue>(fields));
  }
  void ldimm(uint32_t reg, uint32_t bits) { emit(AgxOp::Ldimm32, {r32(reg)}, {{AgxField::Imm, bits}}); }
  void fcsel(uint32_t reg, AgxOperand a, AgxOperand b, AgxOperand x, AgxOperand y, AgxFcond cond) {
    const AgxFieldValue f[] = {{AgxField::Condition, static_cast<uint32_t>(cond)}};
    emit(AgxOp::Fcsel, {r32(reg), a, b, x, y}, f);
  }
  // Clamps r(reg) to [0, 1] (unorm) or [-1, 1] (snorm); a NaN becomes 0 for unorm, as the saturating add does.
  void clamp(uint32_t reg, AgxTargetNumbers numbers) {
    if (numbers == AgxTargetNumbers::Unorm) {
      const AgxFieldValue sat[] = {{AgxField::Saturate, 1}};
      emit(AgxOp::Fadd, {r32(reg), r32(reg), negated(r32(kZero))}, sat);
    } else if (numbers == AgxTargetNumbers::Snorm) {
      fcsel(reg, r32(reg), r32(kMinusOne), r32(kMinusOne), r32(reg), AgxFcond::Flt);
      fcsel(reg, r32(reg), r32(kOne), r32(kOne), r32(reg), AgxFcond::Fgt);
    }
  }

  // The term value * factor of component c into `term` (alpha when c == 3). `components`: the target's channels (no destination alpha
  // below 4: it reads as 1).
  void term(uint32_t term, AgxOperand value, AgxBlendFactor f, uint32_t c, uint32_t src, uint32_t components) {
    const AgxOperand dst_alpha = components == 4 ? r32(kDst + 3) : r32(kOne);
    AgxOperand x;
    bool one_minus = false;
    switch (f) {
      case AgxBlendFactor::Zero: emit(AgxOp::Mov, {r32(term), r32(kZero)}); return;
      case AgxBlendFactor::One: emit(AgxOp::Mov, {r32(term), value}); return;
      case AgxBlendFactor::SrcColor: x = r32(src + c); break;
      case AgxBlendFactor::OneMinusSrcColor: x = r32(src + c), one_minus = true; break;
      case AgxBlendFactor::DstColor: x = c == 3 ? dst_alpha : r32(kDst + c); break;
      case AgxBlendFactor::OneMinusDstColor: x = c == 3 ? dst_alpha : r32(kDst + c), one_minus = true; break;
      case AgxBlendFactor::SrcAlpha: x = r32(src + 3); break;
      case AgxBlendFactor::OneMinusSrcAlpha: x = r32(src + 3), one_minus = true; break;
      case AgxBlendFactor::DstAlpha: x = dst_alpha; break;
      case AgxBlendFactor::OneMinusDstAlpha: x = dst_alpha, one_minus = true; break;
      case AgxBlendFactor::ConstantColor: x = r32(kConstant + c); break;
      case AgxBlendFactor::OneMinusConstantColor: x = r32(kConstant + c), one_minus = true; break;
      case AgxBlendFactor::ConstantAlpha: x = r32(kConstant + 3); break;
      case AgxBlendFactor::OneMinusConstantAlpha: x = r32(kConstant + 3), one_minus = true; break;
      case AgxBlendFactor::SrcAlphaSaturate:
        if (c == 3) {
          emit(AgxOp::Mov, {r32(term), value});
          return;
        }
        // min(As, 1 - Ad)
        emit(AgxOp::Fadd, {r32(kFactor), r32(kOne), negated(dst_alpha)});
        fcsel(kFactor, r32(src + 3), r32(kFactor), r32(src + 3), r32(kFactor), AgxFcond::Flt);
        emit(AgxOp::Fmul, {r32(term), value, r32(kFactor)});
        return;
    }
    if (one_minus) {
      emit(AgxOp::Fadd, {r32(kFactor), r32(kOne), negated(x)});
      x = r32(kFactor);
    }
    emit(AgxOp::Fmul, {r32(term), value, x});
  }

  // r(kResult + c) = the blend of component c.
  void blend_component(const AgxBlend& b, uint32_t c, uint32_t src, uint32_t components) {
    const bool alpha = c == 3;
    const AgxBlendOp op = alpha ? b.alpha_op : b.rgb_op;
    const AgxOperand s = r32(src + c), d = r32(kDst + c);
    if (op == AgxBlendOp::Min || op == AgxBlendOp::Max) {
      fcsel(kResult + c, s, d, s, d, op == AgxBlendOp::Min ? AgxFcond::Flt : AgxFcond::Fgt);
      return;
    }
    term(kSrcTerm, s, alpha ? b.alpha_src : b.rgb_src, c, src, components);
    term(kDstTerm, d, alpha ? b.alpha_dst : b.rgb_dst, c, src, components);
    if (op == AgxBlendOp::Add) emit(AgxOp::Fadd, {r32(kResult + c), r32(kSrcTerm), r32(kDstTerm)});
    else if (op == AgxBlendOp::Subtract) emit(AgxOp::Fadd, {r32(kResult + c), r32(kSrcTerm), negated(r32(kDstTerm))});
    else emit(AgxOp::Fadd, {r32(kResult + c), r32(kDstTerm), negated(r32(kSrcTerm))});
  }

  // Clamps the integer channels of r(base + c) in `mask` that are narrower than 32 bits to their range (in place: the colour belongs to
  // this target only). Returns whether anything was emitted.
  bool clamp_integer(uint32_t base, const AgxEpilogTarget& t, uint32_t mask) {
    bool any = false;
    for (uint32_t c = 0; c < t.components; ++c) {
      const uint32_t bits = t.channel_bits[c];
      if (!((mask >> c) & 1) || bits >= 32) continue;
      any = true;
      const AgxOperand v = r32(base + c);
      if (t.integer_signed) {
        ldimm(kSrcTerm, (1u << (bits - 1)) - 1);
        ldimm(kDstTerm, 0u - (1u << (bits - 1)));
        const AgxFieldValue sgt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxIcond::Sgt)}};
        const AgxFieldValue slt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxIcond::Slt)}};
        emit(AgxOp::Icsel, {v, v, r32(kSrcTerm), r32(kSrcTerm), v}, sgt);
        emit(AgxOp::Icsel, {v, v, r32(kDstTerm), r32(kDstTerm), v}, slt);
      } else {
        ldimm(kSrcTerm, (1u << bits) - 1);
        const AgxFieldValue ugt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxIcond::Ugt)}};
        emit(AgxOp::Icsel, {v, v, r32(kSrcTerm), r32(kSrcTerm), v}, ugt);
      }
    }
    return any;
  }

  // st_tile of the channels in `mask` from r(source + c); channels after a hole are packed into r36.. first.
  void store(uint32_t source, uint32_t mask, uint32_t offset, uint8_t format, uint32_t samples) {
    if ((mask & (mask + 1)) != 0) {
      uint32_t k = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        if (!((mask >> c) & 1)) continue;
        emit(AgxOp::Mov, {r32(kCompactBase + k), r32(source + c)});
        ++k;
      }
      source = kCompactBase;
    }
    AgxOperand value = r32(source);
    value.mask = static_cast<uint8_t>(mask);
    const AgxFieldValue fields[] = {{AgxField::Offset, offset}, {AgxField::Format, format}, {AgxField::Mask, mask}};
    emit(AgxOp::StTile, {value, AgxOperand::imm(0), AgxOperand::imm(samples)}, fields);
  }
  void load(uint32_t full, uint32_t offset, uint8_t format, uint32_t samples) {
    AgxOperand dest = r32(kDst);
    dest.mask = static_cast<uint8_t>(full);
    const AgxFieldValue fields[] = {{AgxField::Offset, offset}, {AgxField::Format, format}, {AgxField::Mask, full}};
    emit(AgxOp::LdTile, {dest, AgxOperand::imm(0), AgxOperand::imm(samples)}, fields);
    // Tilebuffer reads complete asynchronously (Agx.md 11.9); ld_tile names no wait group, so both are waited for.
    const AgxFieldValue a[] = {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}};
    const AgxFieldValue b[] = {{AgxField::Group, static_cast<uint32_t>(AgxGroup::B)}};
    (void)w_.emit(AgxOp::Wait, ArrayView<const AgxOperand>(), ArrayView<const AgxFieldValue>(a));
    (void)w_.emit(AgxOp::Wait, ArrayView<const AgxOperand>(), ArrayView<const AgxFieldValue>(b));
  }

 private:
  AgxProgramWriter w_;
};

// The targets the epilog for `key` stores, reads back first, and writes to memory (spilled), after checking the key.
struct EpilogTargets {
  uint32_t stores = 0, reads = 0, memory = 0;
};
gpu::ShaderError epilog_targets(const AgxEpilogKey& key, EpilogTargets* out, const char** message) {
  if (!key.layout || !key.fragment || key.fragment->stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    *message = "the epilog needs the tilebuffer layout and a fragment program's metadata";
    return gpu::ShaderError::BadArgument;
  }
  const gpu::ShaderMetadata& m = *key.fragment;
  const AgxTilebufferLayout& tib = *key.layout;
  const uint32_t colors = m.target[kAgxTargetColorRegisters];
  if (tib.samples != 1 && tib.samples != 2 && tib.samples != 4) [[unlikely]] {
    *message = "a tilebuffer sample count other than 1, 2 or 4";
    return gpu::ShaderError::BadArgument;
  }

  uint32_t stores = 0, reads = 0, memory = 0;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    const AgxEpilogTarget& t = key.targets[i];
    if (!t.bound || !((colors >> i) & 1)) continue;
    const uint32_t mask = t.write_mask & ((1u << (t.components > 4 ? 4 : t.components)) - 1);
    if (mask == 0) continue;
    if (i >= tib.target_count || !tib.present[i] || t.components == 0 || t.components > 4) [[unlikely]] {
      *message = "a bound render target the tilebuffer layout does not have";
      return gpu::ShaderError::BadArgument;
    }
    if (!integer_target_valid(t)) [[unlikely]] {
      *message = "an integer render format without integer numbers, or channel widths it cannot hold";
      return gpu::ShaderError::BadArgument;
    }
    if (!tib.spilled[i] && tib.offset[i] >= 0x200) [[unlikely]] {
      *message = "a tilebuffer offset past the instruction's field";
      return gpu::ShaderError::BadArgument;
    }
    const AgxBlend& b = t.blend;
    if (static_cast<uint32_t>(t.numbers) > static_cast<uint32_t>(AgxTargetNumbers::Integer) ||
        (t.blend.enabled &&
         (static_cast<uint32_t>(b.rgb_op) >= kAgxBlendOpCount || static_cast<uint32_t>(b.alpha_op) >= kAgxBlendOpCount ||
          static_cast<uint32_t>(b.rgb_src) >= kAgxBlendFactorCount || static_cast<uint32_t>(b.rgb_dst) >= kAgxBlendFactorCount ||
          static_cast<uint32_t>(b.alpha_src) >= kAgxBlendFactorCount || static_cast<uint32_t>(b.alpha_dst) >= kAgxBlendFactorCount)))
        [[unlikely]] {
      *message = "a blend factor, operation or number class outside the lists";
      return gpu::ShaderError::BadArgument;
    }
    const uint32_t full = (1u << t.components) - 1;
    // imgw has no write mask: a partial mask on a spilled target is always a read-modify-write.
    const bool merge = mask != full && (tib.spilled[i] || !agx_render_format_masks(t.render_format));
    if ((blends(t) && blend_reads_dst(b)) || merge) reads |= 1u << i;
    stores |= 1u << i;
    if (tib.spilled[i]) {
      memory |= 1u << i;
      if (((reads >> i) & 1) && key.txf_sampler_state > 15) [[unlikely]] {
        *message = "a spilled target read back without the texel-fetch sampler state";
        return gpu::ShaderError::BadArgument;
      }
    }
  }

  out->stores = stores;
  out->reads = reads;
  out->memory = memory;
  return gpu::ShaderError::None;
}

}  // namespace

cs::PassType AgxFragmentFacts::pass_type() const {
  // A program that may be skipped neither reads the tilebuffer nor kills samples (Mesa's linker).
  if (tag_write_disable()) return cs::PassType::kOpaque;
  constexpr cs::PassType kTypes[] = {cs::PassType::kOpaque, cs::PassType::kTranslucent, cs::PassType::kPunchThrough,
                                     cs::PassType::kTranslucentPunchThrough};
  return kTypes[uint32_t{reads_tilebuffer} | uint32_t{writes_sample_mask} << 1];
}

Status agx_fragment_facts(const AgxEpilogKey& key, AgxFragmentFacts* out) {
  EpilogTargets targets;
  const char* message = "";
  if (epilog_targets(key, &targets, &message) != gpu::ShaderError::None) [[unlikely]] return Status::Invalid;
  const gpu::ShaderMetadata& m = *key.fragment;
  AgxFragmentFacts f;
  f.writes_tilebuffer = (targets.stores & ~targets.memory) != 0;
  f.writes_memory = targets.memory != 0;
  f.writes_depth = m.target[kAgxTargetWritesDepth] != 0;
  // zs_emit and sample_mask are one mechanism (Mesa: a depth write counts as a sample mask write).
  f.writes_sample_mask = m.target[kAgxTargetWritesSampleMask] != 0 || f.writes_depth;
  f.reads_tilebuffer = (targets.reads & ~targets.memory) != 0;
  *out = f;
  return Status::Ok;
}

gpu::ShaderError agx_fragment_epilog(const AgxEpilogKey& key, ByteBuffer& code, uint32_t* general_halves, const char** message,
                                     uint32_t* spilled) {
  *message = "";
  if (spilled) *spilled = 0;
  // Check every target before emitting anything.
  EpilogTargets targets;
  if (const gpu::ShaderError error = epilog_targets(key, &targets, message); error != gpu::ShaderError::None) [[unlikely]] {
    return error;
  }
  const gpu::ShaderMetadata& m = *key.fragment;
  const AgxTilebufferLayout& tib = *key.layout;
  const bool sample_mask = m.target[kAgxTargetWritesSampleMask] != 0;
  const bool depth = m.target[kAgxTargetWritesDepth] != 0;
  const uint32_t stores = targets.stores, reads = targets.reads, memory = targets.memory;
  EpilogWriter e(code);
  AgxProgramWriter& w = e.writer();
  uint32_t highest = 3;
  const AgxFieldValue wait_tests[] = {{AgxField::I, 0x1}, {AgxField::J, 0}};
  if (depth) {
    // Kill the discarded samples (which then take no test), then test the rest against the shader's depth: each sample is tested or
    // killed exactly once (Mesa's rule for sample_mask).
    (void)w.emit(AgxOp::Pixwait, ArrayView<const AgxOperand>(), wait_tests);
    if (sample_mask) {
      const AgxOperand xor_ops[] = {AgxOperand::reg(kKilledHalf, 16), AgxOperand::reg(kAgxSampleMaskHalf, 16), AgxOperand::imm(0xFF)};
      (void)w.emit(AgxOp::Xor, xor_ops);
      const AgxOperand kill_ops[] = {AgxOperand::reg(kKilledHalf, 16), AgxOperand::imm(0)};
      (void)w.emit(AgxOp::SampleMask, kill_ops);
      highest = kKilledHalf / 2;
    }
    const AgxOperand zs_ops[] = {AgxOperand::imm(0xFF), r32(kAgxDepthRegister)};
    (void)w.emit(AgxOp::ZsEmit, zs_ops);
  } else if (sample_mask) {
    (void)w.emit(AgxOp::Pixwait, ArrayView<const AgxOperand>(), wait_tests);
    const AgxOperand ops[] = {AgxOperand::imm(0xFF), AgxOperand::reg(kAgxSampleMaskHalf, 16)};
    (void)w.emit(AgxOp::SampleMask, ops);
  }
  if (stores) {
    const AgxFieldValue wait_tile[] = {{AgxField::I, 0xC}, {AgxField::J, 0}};
    (void)w.emit(AgxOp::Pixwait, ArrayView<const AgxOperand>(), wait_tile);
  }
  AgxSpillEmitter spill(w, tib.samples);
  if (memory) {
    // The pixel and its coverage for the image writes: the input coverage, less the discarded samples (one sample: the program's mask).
    spill.begin();
    highest = kAgxSpillLastRegister > highest ? kAgxSpillLastRegister : highest;
    const AgxOperand cover = AgxOperand::reg(kAgxSpillCoverage * 2, 16);
    if (tib.samples > 1) {
      const AgxFieldValue f[] = {{AgxField::Sr, static_cast<uint32_t>(AgxSr::InputSampleMask)}};
      const AgxOperand ops[] = {cover};
      (void)w.emit(AgxOp::Mfsr, ops, f);
      if (sample_mask) {
        const AgxOperand ops2[] = {cover, cover, AgxOperand::reg(kAgxSampleMaskHalf, 16)};
        (void)w.emit(AgxOp::And, ops2);
      }
    } else if (sample_mask) {
      const AgxOperand ops[] = {cover, AgxOperand::reg(kAgxSampleMaskHalf, 16)};
      (void)w.emit(AgxOp::Mov, ops);
    }
  }
  if (spilled) *spilled = memory;
  // Which samples a spilled target's writes must check: with several samples always, with one only when the program discards.
  const bool check_coverage = tib.samples > 1 || sample_mask;
  bool blend_registers = false;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    if (!((stores >> i) & 1)) continue;
    const AgxEpilogTarget& t = key.targets[i];
    const uint32_t mask = t.write_mask & ((1u << t.components) - 1);
    const uint32_t full = (1u << t.components) - 1;
    const uint32_t base = kAgxColorRegisterBase + 4 * i;
    highest = base + 3 > highest ? base + 3 : highest;
    if ((mask & (mask + 1)) != 0) highest = kCompactBase + 3 > highest ? kCompactBase + 3 : highest;
    const bool blend = blends(t);
    const bool read = ((reads >> i) & 1) != 0;
    const bool in_memory = ((memory >> i) & 1) != 0;
    if (t.numbers == AgxTargetNumbers::Integer && e.clamp_integer(base, t, mask)) highest = kDstTerm > highest ? kDstTerm : highest;
    if (!blend && !read && !in_memory) {
      e.store(base, mask, tib.offset[i], t.render_format, 0xFF);
      continue;
    }
    if (!blend_registers && (blend || read)) {
      e.ldimm(kZero, 0);
      e.ldimm(kOne, kFloatOne);
      e.ldimm(kMinusOne, kFloatMinusOne);
      blend_registers = true;
      highest = kBlendHighest > highest ? kBlendHighest : highest;
    }
    if (blend) {
      // Fixed-point targets blend the clamped source and constants (the colour is clamped in place: it belongs to this target only).
      for (uint32_t c = 0; c < 4; ++c) e.clamp(base + c, t.numbers);
      if (blend_reads_constant(t.blend)) {
        for (uint32_t c = 0; c < 4; ++c) {
          e.emit(AgxOp::Mov, {r32(kConstant + c), AgxOperand::uniform(kBlendConstantUniform + 2 * c, 32)});
          e.clamp(kConstant + c, t.numbers);
        }
      }
    }
    // A pixel-wide read-modify-write runs once per sample when the pixel has several: each sample has its own destination.
    const bool merge = mask != full && (in_memory || !agx_render_format_masks(t.render_format));
    if (in_memory) {
      // Spilled: each covered sample of a pixel inside the image, read (when needed), computed and written through the heap.
      spill.begin_target(i);
      for (uint32_t s = 0; s < tib.samples; ++s) {
        spill.begin_sample(s, check_coverage);
        if (read) spill.load(i, s, kDst, full, key.txf_sampler_state);
        uint32_t source = base;
        if (read || blend) {
          for (uint32_t c = 0; c < t.components; ++c) {
            if (!((mask >> c) & 1)) {
              e.emit(AgxOp::Mov, {r32(kResult + c), r32(kDst + c)});
              continue;
            }
            if (blend) e.blend_component(t.blend, c, base, t.components);
            else e.emit(AgxOp::Mov, {r32(kResult + c), r32(base + c)});
          }
          source = kResult;
        }
        spill.store(i, s, source);
        spill.end_sample(check_coverage);
      }
      spill.end_target();
      continue;
    }
    const uint32_t passes = read && tib.samples > 1 ? tib.samples : 1u;
    for (uint32_t s = 0; s < passes; ++s) {
      const uint32_t samples = passes > 1 ? 1u << s : 0xFFu;
      if (read) e.load(full, tib.offset[i], t.render_format, samples);
      for (uint32_t c = 0; c < t.components; ++c) {
        if (!((mask >> c) & 1)) {
          if (merge) e.emit(AgxOp::Mov, {r32(kResult + c), r32(kDst + c)});
          continue;
        }
        if (blend) e.blend_component(t.blend, c, base, t.components);
        else e.emit(AgxOp::Mov, {r32(kResult + c), r32(base + c)});
      }
      e.store(kResult, merge ? full : mask, tib.offset[i], t.render_format, samples);
    }
  }
  (void)w.end();
  if (!w.ok()) [[unlikely]] {
    *message = w.out_of_memory() ? "out of memory" : "an epilog instruction that does not encode";
    return w.out_of_memory() ? gpu::ShaderError::OutOfMemory : gpu::ShaderError::BadArgument;
  }
  *general_halves = (2 * (highest + 1) + 7) & ~7u;
  return gpu::ShaderError::None;
}

Status agx_link_varyings(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment, uint32_t provoking_vertex, AgxVaryingLink* out) {
  *out = AgxVaryingLink{};
  if (provoking_vertex > 2) [[unlikely]] return Status::Invalid;
  static constexpr cs::ShadeModel kFlat[3] = {cs::ShadeModel::kFlatVertex0, cs::ShadeModel::kFlatVertex1, cs::ShadeModel::kFlatVertex2};
  const cs::ShadeModel flat = kFlat[provoking_vertex];
  if (vertex.stage != gpu::ShaderBackendStage::Vertex || fragment.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] return Status::Invalid;
  const uint32_t slots = vertex.target[kAgxTargetVertexOutputs];
  const bool psize = vertex.target[kAgxTargetPointSizeSlot] != kAgxNoSlot;
  if (slots < 4u + psize || vertex.output_count > gpu::ShaderMetadata::kMaxOutputs || fragment.input_count > gpu::ShaderMetadata::kMaxInputs)
      [[unlikely]]
    return Status::Invalid;
  const bool reads_z = fragment.target[kAgxTargetReadsZ] != 0;
  const uint32_t user_first = reads_z ? 2 : 1;
  const uint32_t user_slots = slots - 4 - psize;
  out->slots32 = user_first + user_slots;
  out->coefficient_registers = fragment.target[kAgxTargetCoefficientRegisters];
  if (out->slots32 > 255 || out->coefficient_registers < user_first || out->coefficient_registers > 255) [[unlikely]] return Status::Invalid;

  // W in coefficient register 0 and Z in 1: linear (no perspective division), as Mesa binds them.
  out->bindings[out->binding_count++] = {1, cs::ShadeModel::kLinear, cs::CoefficientSource::kVarying, 0, kAgxWCoefficient};
  if (reads_z) out->bindings[out->binding_count++] = {1, cs::ShadeModel::kLinear, cs::CoefficientSource::kFragcoordZ, 1, kAgxZCoefficient};
  for (uint32_t i = 0; i < fragment.input_count; ++i) {
    const gpu::ShaderLink& in = fragment.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    uint32_t found = gpu::ShaderLink::kNoLocation;
    for (uint32_t o = 0; o < vertex.output_count; ++o) {
      const gpu::ShaderLink& v = vertex.outputs[o];
      if (v.semantic == in.semantic && v.semantic_index == in.semantic_index && v.semantic != gcn::TgsiSemantic::Position &&
          v.semantic != gcn::TgsiSemantic::PointSize && v.location != gpu::ShaderLink::kNoLocation) {
        found = v.location;
        break;
      }
    }
    if (found == gpu::ShaderLink::kNoLocation || found < 4) [[unlikely]] return Status::Invalid;
    const uint32_t count = ((fragment.target[kAgxTargetInputComponents] >> (2 * i)) & 3) + 1;
    const uint32_t slot = found - 4;
    if (slot + count > user_slots || in.location + count > out->coefficient_registers) [[unlikely]] return Status::Invalid;
    AgxCoefficientBinding& b = out->bindings[out->binding_count++];
    b.components = count;
    b.shade = in.flat ? flat : cs::ShadeModel::kPerspective;
    b.source = cs::CoefficientSource::kVarying;
    b.base_slot = user_first + slot;
    b.base_register = in.location;
  }
  return Status::Ok;
}

}  // namespace hardware::agx

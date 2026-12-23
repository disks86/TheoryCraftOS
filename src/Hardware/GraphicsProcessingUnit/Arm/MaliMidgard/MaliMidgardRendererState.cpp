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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRendererState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"

namespace hardware::mali_midgard::rsd {

namespace RP = desc::RendererProperties;
namespace SH = desc::Shader;
namespace FN = desc::enums::Func;
namespace SO = desc::enums::StencilOp;
namespace DS = desc::enums::DepthSource;
namespace MT = mali_isa::midgard_target;

namespace {

constexpr uint32_t kShaderWord = desc::v4::RendererState::kShader.word;           // 0
constexpr uint32_t kPropertiesWord = desc::v4::RendererState::kProperties.word;   // 4
static_assert(desc::v4::RendererState::kProperties.word == desc::v5::RendererState::kProperties.word);
static_assert(desc::v4::RendererState::kMultisampleMisc.word == desc::v5::RendererState::kMultisampleMisc.word);
static_assert(desc::v4::RendererState::kStencilMaskMisc.word == desc::v5::RendererState::kStencilMaskMisc.word);
static_assert(desc::v4::RendererState::kStencilFront.word == desc::v5::RendererState::kStencilFront.word);
static_assert(desc::v4::RendererState::kStencilBack.word == desc::v5::RendererState::kStencilBack.word);
static_assert(desc::v4::RendererState::kAlphaReference.word == desc::v5::RendererState::kAlphaReference.word);
static_assert(desc::v5::RendererState::kBytes == desc::v4::RendererState::kBytes);
static_assert(SH::kBytes == 16 && RP::kBytes == 4);

// The Stencil Op values in StencilOp order.
constexpr uint8_t kStencilOps[] = {SO::kKeep, SO::kZero, SO::kReplace, SO::kIncrSat, SO::kDecrSat, SO::kInvert, SO::kIncrWrap, SO::kDecrWrap};
static_assert(sizeof(kStencilOps) == static_cast<uint32_t>(StencilOp::kDecrementWrap) + 1);

// The API compare functions are in the Func enum's order (Never, Less, Equal, Lequal, Greater, NotEqual, Gequal, Always).
static_assert(FN::kNever == 0 && FN::kLess == 1 && FN::kEqual == 2 && FN::kLequal == 3 && FN::kGreater == 4 && FN::kNotEqual == 5 &&
              FN::kGequal == 6 && FN::kAlways == 7);
constexpr uint32_t func(Compare c) { return static_cast<uint32_t>(c) & 7; }

constexpr uint32_t highest_plus_one(uint32_t mask) { return mask == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(mask)); }

// Packs the Shader section (four words) and the Properties word of `s` into `w` (the RSD).
bool pack_shader(Words w, uint64_t pointer, const ShaderState& s, uint32_t work_registers, bool reads_tilebuffer, bool discard,
                 bool force_early_z) {
  Words sh = w.subview(kShaderWord, SH::kBytes / 4);
  bool ok = pack(sh, SH::kShader, pointer);
  ok &= pack(sh, SH::kSamplerCount, s.samplers);
  ok &= pack(sh, SH::kTextureCount, s.textures);
  ok &= pack(sh, SH::kAttributeCount, s.attributes);
  ok &= pack(sh, SH::kVaryingCount, s.varyings);
  Words p = w.subview(kPropertiesWord, 1);
  ok &= pack(p, RP::kUniformBufferCount, s.uniform_buffers);
  ok &= pack(p, RP::kShaderContainsBarrier, s.barrier ? 1 : 0);
  ok &= pack(p, RP::kShaderContainsDiscard, discard ? 1 : 0);
  ok &= pack(p, RP::kShaderHasSideEffects, s.side_effects ? 1 : 0);
  ok &= pack(p, RP::kShaderReadsTilebuffer, reads_tilebuffer ? 1 : 0);
  ok &= pack(p, RP::kWorkRegisterCount, work_registers);
  ok &= pack(p, RP::kUniformCount, s.uniform_count);
  ok &= pack(p, RP::kFpMode, desc::enums::FpMode::kGlInfNaNAllowed);
  if (s.stage == Stage::kFragment) {
    ok &= pack(p, RP::kDepthSource, s.writes_depth ? DS::kShader : DS::kFixedFunction);
    ok &= pack(p, RP::kStencilFromShader, s.writes_stencil ? 1 : 0);
    ok &= pack(p, RP::kForceEarlyZ, force_early_z ? 1 : 0);
  }
  return ok;
}

bool shader_fields_ok(const ShaderState& s) {
  const bool aligned = s.code != 0 && (s.code & 0xF) == 0;
  const bool tag = s.first_tag != 0 && s.first_tag <= 0xF;
  return aligned & tag & (s.work_registers <= mali_isa::midgard::abi::kMaxWorkRegisters) & (s.uniform_count <= mali_isa::midgard::abi::kMaxUniforms);
}

bool valid_samples(uint32_t n) { return n != 0 && n <= 16 && (n & (n - 1)) == 0; }

bool pack_stencil(Words w, uint32_t word, const StencilFace& f) {
  Words s = w.subview(word, 1);
  bool ok = pack(s, desc::v4::Stencil::kReferenceValue, f.reference);
  ok &= pack(s, desc::v4::Stencil::kMask, f.compare_mask);
  ok &= pack(s, desc::v4::Stencil::kCompareFunction, func(f.compare));
  ok &= pack(s, desc::v4::Stencil::kStencilFail, stencil_op(f.fail));
  ok &= pack(s, desc::v4::Stencil::kDepthFail, stencil_op(f.depth_fail));
  ok &= pack(s, desc::v4::Stencil::kDepthPass, stencil_op(f.pass));
  return ok;
}
static_assert(desc::v4::Stencil::kMask.shift == desc::v5::Stencil::kMask.shift && desc::v4::Stencil::kDepthPass.shift == desc::v5::Stencil::kDepthPass.shift);

}  // namespace

uint32_t stencil_op(StencilOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return i < sizeof(kStencilOps) ? kStencilOps[i] : SO::kKeep;
}

bool shader_from_metadata(const gpu::ShaderMetadata& md, uint64_t code, uint8_t architecture, ShaderState* out) {
  if (md.target[MT::kArchitecture] != architecture || (architecture != 4 && architecture != 5)) [[unlikely]] return false;
  ShaderState s;
  switch (md.stage) {
    case gpu::ShaderBackendStage::Vertex: s.stage = Stage::kVertex; break;
    case gpu::ShaderBackendStage::Fragment: s.stage = Stage::kFragment; break;
    case gpu::ShaderBackendStage::Compute: s.stage = Stage::kCompute; break;
    default: return false;
  }
  if (md.code_alignment == 0 || (md.code_alignment & (md.code_alignment - 1)) != 0) [[unlikely]] return false;
  if ((code & (uint64_t{md.code_alignment} - 1)) != 0) [[unlikely]] return false;
  const uint32_t tag = md.target[MT::kFirstTag];
  const uint32_t work = md.target[MT::kWorkRegisters];
  const uint32_t uniforms = md.target[MT::kUniformCount];
  const uint32_t varyings = md.target[MT::kVaryingCount];
  const uint32_t attributes = md.target[MT::kAttributeCount];
  if (tag > 0xF || work > 0xFF || uniforms > 0xFF || varyings > 0xFFFF || attributes > 0xFFFF) [[unlikely]] return false;
  const uint32_t flags = md.target[MT::kFlags];
  s.code = code;
  s.first_tag = static_cast<uint8_t>(tag);
  s.work_registers = static_cast<uint8_t>(work);
  s.uniform_count = static_cast<uint8_t>(uniforms);
  s.uniform_buffers = (flags & MT::kFlagUbo) != 0 ? 1 : 0;   // the constant buffer midgard_link::kConstantUbo (record 0)
  const uint32_t units = highest_plus_one(md.samplers_used);    // SAMP[n] samples texture n with sampler n
  s.samplers = static_cast<uint16_t>(units);
  s.textures = static_cast<uint16_t>(units);
  s.attributes = s.stage == Stage::kVertex ? static_cast<uint16_t>(attributes) : 0;
  s.varyings = s.stage == Stage::kCompute ? 0 : static_cast<uint16_t>(varyings);
  s.discards = s.stage == Stage::kFragment && ((flags & MT::kFlagDiscards) != 0 || md.discards);
  s.writes_depth = s.stage == Stage::kFragment && ((flags & MT::kFlagWritesDepth) != 0 || md.writes_depth);
  if (!shader_fields_ok(s)) [[unlikely]] return false;
  *out = s;
  return true;
}

bool encode_shader(Words words, uint8_t architecture, const ShaderState& shader) {
  if ((architecture != 4 && architecture != 5) || shader.stage == Stage::kFragment) [[unlikely]] return false;
  if (words.size() < kWords || !shader_fields_ok(shader)) [[unlikely]] return false;
  uint32_t w[kWords] = {};
  Words v(w, kWords);
  if (!pack_shader(v, shader.code | shader.first_tag, shader, shader.work_registers, shader.reads_tilebuffer, false, false)) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < kWords; ++i) words[i] = w[i];
  return true;
}

bool encode_fragment(Words words, uint8_t architecture, const ShaderState* shader, const FragmentState& st) {
  if (architecture != 4 && architecture != 5) [[unlikely]] return false;
  const bool v5 = architecture == 5;
  const uint32_t max_targets = v5 ? kMaxRenderTargets : 1;
  if (st.target_count > max_targets) [[unlikely]] return false;
  const uint32_t total = descriptor_words(architecture, st.target_count);
  if (words.size() < total) [[unlikely]] return false;
  if (shader != nullptr && (shader->stage != Stage::kFragment || !shader_fields_ok(*shader))) [[unlikely]] return false;
  if (!valid_samples(st.multisample.samples)) [[unlikely]] return false;

  // Targets: a blend shader where the fixed-function blender cannot do it; a blend shader address carries its first tag.
  bool any_blend_shader = false;
  bool any_blend_shader_discard = false;
  uint64_t last_blend_shader = 0;
  for (uint32_t i = 0; i < st.target_count; ++i) {
    const Target& t = st.targets[i];
    if (!t.present) continue;
    if (t.blend.needs_shader && t.blend_shader == 0) [[unlikely]] return false;
    if (t.blend_shader != 0 && (t.blend_shader & 0xF) == 0) [[unlikely]] return false;
    any_blend_shader |= t.blend_shader != 0;
    any_blend_shader_discard |= t.blend_shader != 0 && t.blend_shader_discards;
    last_blend_shader = t.blend_shader != 0 ? t.blend_shader : last_blend_shader;
  }

  const DepthStencil& ds = st.depth_stencil;
  const Multisample& ms = st.multisample;
  const bool alpha_always = !st.alpha_test.enable || st.alpha_test.compare == Compare::kAlways;

  uint32_t w[kMaxWords] = {};
  Words v(w, kMaxWords);
  bool ok = true;

  // Shader and Properties.
  if (shader != nullptr) {
    const ShaderState& s = *shader;
    uint32_t work = s.work_registers;
    // The blend shader runs in the fragment shader's registers: raise the count to its 8 (r0 to r7 stay work registers with up to 16
    // pushed uniforms, section 5.1 of the ISA document).
    static_assert(kBlendShaderWorkRegisters == mali_isa::midgard::abi::kBlendMaxRegisters);
    static_assert(kBlendShaderWorkRegisters <= mali_isa::midgard::abi::kRegisterFileRegisters - mali_isa::midgard::abi::kMaxUniforms);
    work = any_blend_shader && work < kBlendShaderWorkRegisters ? kBlendShaderWorkRegisters : work;
    const bool can_early_z = !s.discards && !s.writes_depth && !s.writes_stencil && !s.side_effects;
    const bool force_early_z = s.early_fragment_tests || (can_early_z && !ms.alpha_to_coverage && alpha_always);
    // Without a depth/stencil test or an occlusion query a discarding shader is marked as reading the tile buffer, not as discarding, so
    // that early-z stays usable (the reference's quirk for early-z with discard and no depth buffer).
    const bool zs_used = (ds.depth_test && ds.depth_compare != Compare::kAlways) || ds.stencil_test;
    const bool discard_as_tile_read = !zs_used && !st.occlusion_query;
    const bool reads_tile = s.reads_tilebuffer || (s.discards && discard_as_tile_read);
    const bool discard = s.discards && !discard_as_tile_read;
    ok &= pack_shader(v, s.code | s.first_tag, s, work, reads_tile, discard, force_early_z);
  } else {
    ShaderState none;
    none.stage = Stage::kFragment;
    ok &= pack_shader(v, kNoFragmentShader, none, 1, false, false, true);
  }

  // Depth bias, alpha reference.
  ok &= pack(v, desc::v4::RendererState::kDepthUnits, ds.depth_bias_units);
  ok &= pack(v, desc::v4::RendererState::kDepthFactor, ds.depth_bias_factor);
  ok &= pack(v, desc::v4::RendererState::kDepthBiasClamp, ds.depth_bias_clamp);
  ok &= pack(v, desc::v4::RendererState::kAlphaReference, st.alpha_test.enable ? st.alpha_test.reference : 0);

  // Multisample, Misc (word 8).
  {
    namespace M = desc::v4::MultisampleMisc;
    static_assert(M::kDepthFunction.shift == desc::v5::MultisampleMisc::kDepthFunction.shift &&
                  M::kFragmentFarDiscard.shift == desc::v5::MultisampleMisc::kFragmentFarDiscard.shift);
    Words m = v.subview(desc::v4::RendererState::kMultisampleMisc.word, 1);
    const bool msaa = ms.samples > 1;
    ok &= pack(m, M::kSampleMask, msaa ? ms.sample_mask : 0xFFFF);
    ok &= pack(m, M::kMultisampleEnable, msaa ? 1 : 0);
    ok &= pack(m, M::kEvaluatePerSample, msaa && ms.per_sample ? 1 : 0);
    ok &= pack(m, M::kShaderDepthRangeFixed, 1);
    ok &= pack(m, M::kDepthFunction, ds.depth_test ? func(ds.depth_compare) : FN::kAlways);
    ok &= pack(m, M::kDepthWriteMask, ds.depth_test && ds.depth_write ? 1 : 0);
    ok &= pack(m, M::kFixedFunctionNearDiscard, ds.depth_clip_near ? 1 : 0);
    ok &= pack(m, M::kFixedFunctionFarDiscard, ds.depth_clip_far ? 1 : 0);
    if (!v5 && st.target_count == 1 && st.targets[0].present) {
      const Target& t = st.targets[0];
      ok &= pack(m, M::kLoadDestination, t.blend_shader != 0 || t.blend.reads_destination ? 1 : 0);
      ok &= pack(m, M::kBlendShader, t.blend_shader != 0 ? 1 : 0);
      ok &= pack(m, M::kBlendShaderDiscard, any_blend_shader_discard ? 1 : 0);
    }
  }

  // Stencil Mask, Misc (word 9).
  {
    namespace S4 = desc::v4::StencilMaskMisc;
    static_assert(S4::kAlphaTestCompareFunction.shift == desc::v5::StencilMaskMisc::kAlphaTestCompareFunction.shift &&
                  S4::kPointSnap.shift == desc::v5::StencilMaskMisc::kPointSnap.shift &&
                  S4::kForceSeamlessCubemaps.shift == desc::v5::StencilMaskMisc::kForceSeamlessCubemaps.shift);
    Words m = v.subview(desc::v4::RendererState::kStencilMaskMisc.word, 1);
    ok &= pack(m, S4::kStencilMaskFront, ds.stencil_test ? ds.front.write_mask : 0);
    ok &= pack(m, S4::kStencilMaskBack, ds.stencil_test ? ds.back.write_mask : 0);
    ok &= pack(m, S4::kStencilEnable, ds.stencil_test ? 1 : 0);
    ok &= pack(m, S4::kAlphaToCoverage, ms.alpha_to_coverage ? 1 : 0);
    ok &= pack(m, S4::kAlphaTestCompareFunction, st.alpha_test.enable ? func(st.alpha_test.compare) : FN::kAlways);
    ok &= pack(m, S4::kForceSeamlessCubemaps, st.force_seamless_cubemaps ? 1 : 0);
    ok &= pack(m, S4::kFrontFacingDepthBias, ds.depth_bias_front ? 1 : 0);
    ok &= pack(m, S4::kBackFacingDepthBias, ds.depth_bias_back ? 1 : 0);
    if (!v5) {
      const bool bound = st.target_count == 1 && st.targets[0].present;
      const Target& t = st.targets[0];
      const bool writes = bound && (t.blend_shader != 0 || (t.blend.equation >> desc::v4::BlendEquation::kColorMask.shift) != 0);
      ok &= pack(m, S4::kAlphaToOne, ms.alpha_to_one ? 1 : 0);
      ok &= pack(m, S4::kWriteEnable, writes ? 1 : 0);
      ok &= pack(m, S4::kSRGB, bound && t.srgb ? 1 : 0);
      ok &= pack(m, S4::kDitherDisable, bound && !t.dither ? 1 : 0);
    }
  }

  // Stencil front and back (words 10, 11).
  if (ds.stencil_test) {
    ok &= pack_stencil(v, desc::v4::RendererState::kStencilFront.word, ds.front);
    ok &= pack_stencil(v, desc::v4::RendererState::kStencilBack.word, ds.back);
  } else {
    StencilFace pass_all;   // compare always, keep everything: the test can never fail
    ok &= pack_stencil(v, desc::v4::RendererState::kStencilFront.word, pass_all);
    ok &= pack_stencil(v, desc::v4::RendererState::kStencilBack.word, pass_all);
  }

  if (!v5) {
    // Words 14-15: the blend shader, or the equation and its constant. Without a target the equation is an opaque write (writes are
    // disabled by the write enable above).
    namespace R4 = desc::v4::RendererState;
    const bool bound = st.target_count == 1 && st.targets[0].present;
    const Target& t = st.targets[0];
    if (bound && t.blend_shader != 0) {
      ok &= pack(v, R4::kBlendShader, t.blend_shader);
    } else if (bound) {
      ok &= pack(v, R4::kBlendEquation, t.blend.equation);
      ok &= pack(v, R4::kBlendConstant, t.blend.constant_bits);
    } else {
      const blend::Result opaque = blend::translate_target(blend::TargetState{}, blend::TargetFormat{});
      ok &= pack(v, R4::kBlendEquation, opaque.equation);
    }
  } else {
    // v5: the legacy blend shader word holds the last blend shader of the pass (the reference's choice, section 19), then the Blend array.
    namespace B = desc::v5::Blend;
    ok &= pack(v, desc::v5::RendererState::kLegacyBlendShader, last_blend_shader);
    const uint32_t count = st.target_count == 0 ? 1 : st.target_count;
    for (uint32_t i = 0; i < count; ++i) {
      Words b = v.subview(kWords + i * kBlendWords, kBlendWords);
      const bool bound = i < st.target_count && st.targets[i].present;
      if (!bound) {
        ok &= pack(b, B::kEnable, 0);
        continue;
      }
      const Target& t = st.targets[i];
      const bool shader_blend = t.blend_shader != 0;
      const bool writes = shader_blend || (t.blend.equation >> desc::v5::BlendEquation::kColorMask.shift) != 0;
      ok &= pack(b, B::kEnable, writes ? 1 : 0);
      if (!writes) continue;
      ok &= pack(b, B::kLoadDestination, shader_blend || t.blend.reads_destination ? 1 : 0);
      ok &= pack(b, B::kBlendShader, shader_blend ? 1 : 0);
      ok &= pack(b, B::kBlendShaderContainsDiscard, shader_blend && t.blend_shader_discards ? 1 : 0);
      ok &= pack(b, B::kAlphaToOne, ms.alpha_to_one ? 1 : 0);
      ok &= pack(b, B::kSRGB, t.srgb ? 1 : 0);
      ok &= pack(b, B::kRoundToFbPrecision, t.dither ? 0 : 1);
      if (shader_blend) {
        ok &= pack(b, B::kShaderPc, t.blend_shader);
      } else {
        ok &= pack(b, B::kEquation, t.blend.equation);
        ok &= pack(b, B::kBlendConstant, t.blend.constant_bits);
      }
    }
  }
  if (!ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < total; ++i) words[i] = w[i];
  return true;
}

}  // namespace hardware::mali_midgard::rsd

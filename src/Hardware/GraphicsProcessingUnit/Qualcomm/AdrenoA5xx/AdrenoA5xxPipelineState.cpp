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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPipelineState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
namespace e = enums;
namespace cf = e::adreno_compare_func;

const char* state_error_name(StateError error) {
  switch (error) {
    case StateError::None: return "none";
    case StateError::BadArgument: return "bad argument";
    case StateError::Stream: return "command stream";
  }
  return "?";
}

namespace {

StateError finish(const StreamWriter& out) { return out.ok() ? StateError::None : StateError::Stream; }

bool face_ok(const StencilFace& f) { return f.func <= 7 && f.fail <= 7 && f.zpass <= 7 && f.zfail <= 7; }

uint32_t refmask(const StencilFace& f) {
  return reg::kRbStencilrefmask_Stencilref.place(f.ref) | reg::kRbStencilrefmask_Stencilmask.place(f.mask) |
         reg::kRbStencilrefmask_Stencilwritemask.place(f.write_mask);
}

constexpr uint32_t kMaxBlendFactor = e::adreno_rb_blend_factor::kFactorOneMinusSrc1Alpha;
constexpr uint32_t kMaxBlendOp = e::a3xx_rb_blend_opcode::kBlendMaxDstSrc;

bool target_ok(const BlendTarget& t) {
  return t.rgb_src <= kMaxBlendFactor && t.rgb_dst <= kMaxBlendFactor && t.alpha_src <= kMaxBlendFactor && t.alpha_dst <= kMaxBlendFactor &&
         t.rgb_op <= kMaxBlendOp && t.alpha_op <= kMaxBlendOp && t.write_mask <= 0xF;
}

// RB_BLEND_RED..ALPHA: fp16 in 31:16, snorm8 in 15:8, unorm8 in 7:0 (the field names of the database: FLOAT, SINT, UINT).
uint32_t blend_constant(uint32_t f32) {
  return reg::kRbBlendRed_Float.place(float_to_half(f32)) | reg::kRbBlendRed_Sint.place(static_cast<uint32_t>(float_to_snorm(f32, 8))) |
         reg::kRbBlendRed_Uint.place(float_to_unorm(f32, 8));
}

}  // namespace

uint32_t z_test_mode(const FragmentDepthUse& use) {
  // Late Z whenever the shader decides the depth or the coverage itself, or reads the interpolated depth (11).
  return use.writes_depth || use.kills || use.reads_fragcoord_z ? e::a5xx_ztest_mode::kA5xxLateZ : e::a5xx_ztest_mode::kA5xxEarlyZ;
}

StateError emit_depth_stencil(StreamWriter& out, const DepthStencilDesc& d, const FragmentDepthUse& use) {
  if (d.depth_func > 7 || d.alpha_func > 7 || !face_ok(d.front) || !face_ok(d.back)) [[unlikely]] return StateError::BadArgument;
  uint32_t depth = 0;
  if (d.depth_test) {
    depth = reg::kRbDepthCntl_ZTestEnable.place(1) | reg::kRbDepthCntl_ZReadEnable.place(1) | reg::kRbDepthCntl_Zfunc.place(d.depth_func) |
            reg::kRbDepthCntl_ZWriteEnable.place(d.depth_write ? 1 : 0);
  }
  depth |= reg::kRbDepthCntl_ZClampEnable.place(d.depth_clamp ? 1 : 0);
  out.write_register(reg::kRbDepthCntl, depth);
  const uint32_t z_mode = z_test_mode(use);
  out.write_register(reg::kRbDepthPlaneCntl, reg::kRbDepthPlaneCntl_ZMode.place(z_mode));
  out.write_register(reg::kGrasSuDepthPlaneCntl, reg::kGrasSuDepthPlaneCntl_ZMode.place(z_mode));
  uint32_t stencil = 0;
  const StencilFace& back = d.two_sided ? d.back : d.front;
  if (d.stencil_test) {
    stencil = reg::kRbStencilControl_StencilEnable.place(1) | reg::kRbStencilControl_StencilRead.place(1) |
              reg::kRbStencilControl_Func.place(d.front.func) | reg::kRbStencilControl_Fail.place(d.front.fail) |
              reg::kRbStencilControl_Zpass.place(d.front.zpass) | reg::kRbStencilControl_Zfail.place(d.front.zfail) |
              reg::kRbStencilControl_FuncBf.place(back.func) | reg::kRbStencilControl_FailBf.place(back.fail) |
              reg::kRbStencilControl_ZpassBf.place(back.zpass) | reg::kRbStencilControl_ZfailBf.place(back.zfail) |
              reg::kRbStencilControl_StencilEnableBf.place(d.two_sided ? 1 : 0);
  }
  out.write_register(reg::kRbStencilControl, stencil);
  const uint32_t masks[2] = {refmask(d.front), refmask(back)};
  out.write_registers(reg::kRbStencilrefmask, ArrayView<const uint32_t>(masks, 2));
  out.write_register(reg::kRbAlphaControl, reg::kRbAlphaControl_AlphaTest.place(d.alpha_test ? 1 : 0) |
                                               reg::kRbAlphaControl_AlphaTestFunc.place(d.alpha_func) | reg::kRbAlphaControl_AlphaRef.place(d.alpha_ref));
  return finish(out);
}

// --- LRZ ---

void LrzState::depth_cleared() {
  valid_ = true;
  direction_ = Direction::Unknown;
}

uint32_t LrzState::draw(const DepthStencilDesc& depth, const FragmentDepthUse& fragment, const LrzDrawUse& use, bool binning) {
  if (!depth.depth_test) return 0;
  const uint8_t f = depth.depth_func;
  const Direction direction = f == cf::kFuncLess || f == cf::kFuncLequal ? Direction::Less
                              : f == cf::kFuncGreater || f == cf::kFuncGequal ? Direction::Greater
                                                                              : Direction::Unknown;
  if (depth.depth_write) {
    // A depth write that LRZ cannot follow invalidates the buffer until the next depth clear (11).
    const bool other_direction = direction == Direction::Unknown || (direction_ != Direction::Unknown && direction != direction_);
    if (fragment.writes_depth || other_direction) valid_ = false;
    if (valid_ && direction_ == Direction::Unknown) direction_ = direction;
  }
  if (!valid_ || direction == Direction::Unknown) return 0;
  // A test in the other direction than the buffer was written in would reject visible pixels: LRZ off for that draw.
  if (direction_ != Direction::Unknown && direction != direction_) return 0;
  uint32_t cntl = reg::kGrasLrzCntl_Enable.place(1) | reg::kGrasLrzCntl_Greater.place(direction == Direction::Greater ? 1 : 0);
  const bool may_write = binning && depth.depth_write && !depth.stencil_test && !depth.alpha_test && !use.blending && !use.logic_op_reads_destination &&
                         !fragment.writes_depth && !fragment.kills && !fragment.writes_sample_mask && !use.alpha_to_coverage;
  cntl |= reg::kGrasLrzCntl_LrzWrite.place(may_write ? 1 : 0);
  return cntl;
}

StateError emit_lrz_buffer(StreamWriter& out, uint64_t buffer, const LrzLayout& layout) {
  if (buffer == 0 || (buffer & 63) != 0 || layout.pitch == 0 || (layout.pitch & 31) != 0 || layout.bytes <= layout.data_offset) [[unlikely]]
    return StateError::BadArgument;
  out.write_register64(reg::kGrasLrzBufferBase, buffer + layout.data_offset);
  out.write_register(reg::kGrasLrzBufferPitch, layout.pitch >> 5);
  out.write_register64(reg::kGrasLrzFastClearBufferBase, buffer);
  return finish(out);
}

// --- Blending ---

StateError emit_blend(StreamWriter& out, const BlendDesc& d) {
  if (d.target_count > 8 || d.rop > 0xF) [[unlikely]] return StateError::BadArgument;
  uint32_t enabled = 0;
  for (uint32_t n = 0; n < d.target_count; ++n) {
    const BlendTarget& t = d.independent ? d.target[n] : d.target[0];
    if (!target_ok(t) || !target_ok(d.target[n])) [[unlikely]] return StateError::BadArgument;
    // A logic op replaces blending (GL and Vulkan both disable blending while it is on).
    const bool blend = t.blend && !d.logic_op;
    enabled |= (blend ? 1u : 0u) << n;
    const uint32_t control = reg::kRbMrtControl_Blend.place(blend ? 1 : 0) | reg::kRbMrtControl_Blend2.place(blend ? 1 : 0) |
                             reg::kRbMrtControl_RopEnable.place(d.logic_op ? 1 : 0) |
                             reg::kRbMrtControl_RopCode.place(d.logic_op ? d.rop : e::a3xx_rop_code::kRopCopy) |
                             reg::kRbMrtControl_ComponentEnable.place(d.target[n].write_mask);
    const uint32_t factors = reg::kRbMrtBlendControl_RgbSrcFactor.place(t.rgb_src) | reg::kRbMrtBlendControl_RgbBlendOpcode.place(t.rgb_op) |
                             reg::kRbMrtBlendControl_RgbDestFactor.place(t.rgb_dst) | reg::kRbMrtBlendControl_AlphaSrcFactor.place(t.alpha_src) |
                             reg::kRbMrtBlendControl_AlphaBlendOpcode.place(t.alpha_op) | reg::kRbMrtBlendControl_AlphaDestFactor.place(t.alpha_dst);
    const uint32_t pair[2] = {control, factors};
    out.write_registers(reg::at(reg::kRbMrtControl, reg::kRbMrtArrayStride, n), ArrayView<const uint32_t>(pair, 2));
  }
  out.write_register(reg::kRbBlendCntl, reg::kRbBlendCntl_EnableBlend.place(enabled) | reg::kRbBlendCntl_IndependentBlend.place(d.independent ? 1 : 0) |
                                            reg::kRbBlendCntl_DualColorInEnable.place(d.dual_source ? 1 : 0) |
                                            reg::kRbBlendCntl_AlphaToCoverage.place(d.alpha_to_coverage ? 1 : 0) |
                                            reg::kRbBlendCntl_AlphaToOne.place(d.alpha_to_one ? 1 : 0) |
                                            reg::kRbBlendCntl_SampleMask.place(d.sample_mask));
  out.write_register(reg::kSpBlendCntl, reg::kSpBlendCntl_EnableBlend.place(enabled) | reg::kSpBlendCntl_DualColorInEnable.place(d.dual_source ? 1 : 0) |
                                            reg::kSpBlendCntl_AlphaToCoverage.place(d.alpha_to_coverage ? 1 : 0));
  uint32_t constants[8];
  for (uint32_t i = 0; i < 4; ++i) {
    constants[2 * i] = blend_constant(d.constant[i]);
    constants[2 * i + 1] = d.constant[i];
  }
  out.write_registers(reg::kRbBlendRed, ArrayView<const uint32_t>(constants, 8));
  return finish(out);
}

}  // namespace hardware::adreno_a5xx

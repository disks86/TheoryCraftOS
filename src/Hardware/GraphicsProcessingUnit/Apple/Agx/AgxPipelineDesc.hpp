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

// graphics::GraphicsPipelineDesc and graphics::Viewport to the unit's float-free raster state (AgxPipelineState.hpp). Header only:
// IGraphicsDevice.hpp declares virtual functions with float parameters, which the AArch64 kernel (-mgeneral-regs-only) cannot compile,
// so on AArch64 this file is empty until that header can be built there (integration request in the status file); the host tests and
// any other build use it. The floats are read as bit patterns only.
//
// What the hardware does not draw is refused with Unsupported (a device must then not offer the feature): alpha to coverage (the epilog
// has no coverage from alpha), conservative rasterization, forced sample counts above 1, and different front and back fill modes.
// Alpha-antialiased lines become line_sixteenths 0, refused when lines are drawn.
#pragma once

#if !defined(__aarch64__)
#include <stdint.h>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPipelineState.hpp"

namespace hardware::agx {

namespace pipeline_desc_detail {
inline uint32_t bits_of(const float& value) { return __builtin_bit_cast(uint32_t, value); }
inline bool nonzero(const float& value) { return (bits_of(value) & 0x7FFFFFFFu) != 0; }
// graphics::CompareOp and graphics::StencilOp are in the hardware's order (Agx.md 11.1: ZS Func and the stencil operations).
inline bool compare_valid(graphics::CompareOp op) { return static_cast<uint32_t>(op) < 8; }
inline bool stencil_valid(const graphics::StencilState& s) {
  return compare_valid(s.compare) && static_cast<uint32_t>(s.fail_op) < 8 && static_cast<uint32_t>(s.depth_fail_op) < 8 &&
         static_cast<uint32_t>(s.pass_op) < 8;
}
inline AgxStencilFace face_of(const graphics::StencilState& s) {
  AgxStencilFace f;
  f.compare = static_cast<cs::ZSFunc>(s.compare);
  f.fail = static_cast<cs::StencilOp>(s.fail_op);
  f.depth_fail = static_cast<cs::StencilOp>(s.depth_fail_op);
  f.pass = static_cast<cs::StencilOp>(s.pass_op);
  f.compare_mask = s.compare_mask;
  f.write_mask = s.write_mask;
  f.reference = s.reference;
  return f;
}
static_assert(static_cast<uint32_t>(graphics::CompareOp::LessEqual) == static_cast<uint32_t>(cs::ZSFunc::kLequal) &&
              static_cast<uint32_t>(graphics::CompareOp::NotEqual) == static_cast<uint32_t>(cs::ZSFunc::kNotEqual) &&
              static_cast<uint32_t>(graphics::CompareOp::Always) == static_cast<uint32_t>(cs::ZSFunc::kAlways));
static_assert(static_cast<uint32_t>(graphics::StencilOp::IncrementClamp) == static_cast<uint32_t>(cs::StencilOp::kIncrSat) &&
              static_cast<uint32_t>(graphics::StencilOp::Invert) == static_cast<uint32_t>(cs::StencilOp::kInvert) &&
              static_cast<uint32_t>(graphics::StencilOp::DecrementWrap) == static_cast<uint32_t>(cs::StencilOp::kDecrWrap));
}  // namespace pipeline_desc_detail

// The width of the pipeline's lines in 1/16 pixel, 0 for alpha-antialiased lines (no coverage from the line's area here: Mesa lowers
// smooth lines in the shader) and for a mode outside the list.
inline uint32_t agx_line_sixteenths(graphics::LineMode mode) {
  switch (mode) {
    case graphics::LineMode::Aliased:
    case graphics::LineMode::QuadrilateralNarrow: return 16;
    case graphics::LineMode::QuadrilateralWide: return 22;   // trunc(1.4 x 16)
    case graphics::LineMode::AlphaAntialiased: return 0;
  }
  return 0;
}

// Whether the pipeline biases triangles: the API's DepthBias when it biases, else glPolygonOffset's units and slope when bit 0 of
// depth_bias_modes names triangles.
inline bool agx_pipeline_biases(const graphics::GraphicsPipelineDesc& p) {
  using namespace pipeline_desc_detail;
  const bool api = nonzero(p.depth_bias.constant) || nonzero(p.depth_bias.slope);
  const bool legacy = (p.depth_bias_modes & 1) != 0 && (nonzero(p.depth_bias_units) || nonzero(p.depth_bias_slope));
  return api || legacy;
}

[[nodiscard]] inline Status agx_raster_pipeline(const graphics::GraphicsPipelineDesc& p, AgxRasterPipeline* out) {
  using namespace pipeline_desc_detail;
  if (static_cast<uint32_t>(p.fill_mode) >= graphics::kFillModeCount || static_cast<uint32_t>(p.back_fill_mode) >= graphics::kFillModeCount ||
      !compare_valid(p.depth_compare) || !stencil_valid(p.stencil) || !stencil_valid(p.back_stencil) ||
      static_cast<uint32_t>(p.cull_mode) > 2 || static_cast<uint32_t>(p.front_face) > 1) [[unlikely]] {
    return Status::Invalid;
  }
  if (p.alpha_to_coverage || p.conservative || p.forced_samples > 1) [[unlikely]] return Status::Unsupported;
  if (p.separate_back_fill && p.back_fill_mode != p.fill_mode) [[unlikely]] return Status::Unsupported;
  constexpr cs::PolygonMode kFill[] = {cs::PolygonMode::kFill, cs::PolygonMode::kLine, cs::PolygonMode::kPoint};
  static_assert(sizeof(kFill) / sizeof(kFill[0]) == graphics::kFillModeCount);
  AgxRasterPipeline r;
  r.cull_front = p.cull_mode == graphics::CullMode::Front;
  r.cull_back = p.cull_mode == graphics::CullMode::Back;
  r.front_ccw = p.front_face == graphics::FrontFace::CounterClockwise;
  r.depth_test = p.depth_test;
  r.depth_write = p.depth_write;
  r.depth_function = static_cast<cs::ZSFunc>(p.depth_compare);
  r.stencil_enable = p.stencil.enable;
  r.two_sided_stencil = p.separate_back_stencil;
  r.front = face_of(p.stencil);
  r.back = face_of(p.separate_back_stencil ? p.back_stencil : p.stencil);
  r.front_fill = r.back_fill = kFill[static_cast<uint32_t>(p.fill_mode)];
  r.line_sixteenths = agx_line_sixteenths(p.line_mode);
  r.depth_bias = agx_pipeline_biases(p);
  if (nonzero(p.depth_bias.constant) || nonzero(p.depth_bias.slope)) {
    r.depth_bias_constant = bits_of(p.depth_bias.constant);
    r.depth_bias_slope = bits_of(p.depth_bias.slope);
    r.depth_bias_clamp = bits_of(p.depth_bias.clamp);
  } else if (r.depth_bias) {
    r.depth_bias_constant = bits_of(p.depth_bias_units);
    r.depth_bias_slope = bits_of(p.depth_bias_slope);
  }
  r.depth_clip = p.depth_clip;
  r.provoking_last = p.provoking_last;
  r.points_lower_left = p.points.lower_left;
  *out = r;
  return Status::Ok;
}

inline AgxViewportBits agx_viewport_bits(const graphics::Viewport& v) {
  using pipeline_desc_detail::bits_of;
  return {bits_of(v.x), bits_of(v.y), bits_of(v.width), bits_of(v.height), bits_of(v.min_depth), bits_of(v.max_depth)};
}

}  // namespace hardware::agx
#endif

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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFrameShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

template <uint32_t Bytes>
using Scratch = detail::Scratch<Bytes>;

constexpr bool valid_mode(uint32_t mode) { return mode <= desc::PrePostFrameShaderMode::kEarlyZsAlways; }

// The Draw record of one frame shader (Mesa's frame-shader DCD): late kill and update when it writes depth/stencil, else force early (it skips
// the alpha test); it may always be killed by later fragments, and may kill earlier ones only as a colour preload.
StateError write_frame_draw(ByteView out, const FrameShaderDraw& shader, bool colour_preload, uint32_t samples) {
  DrawDesc draw;
  draw.kill.kill = shader.writes_zs ? desc::PixelKill::kForceLate : desc::PixelKill::kForceEarly;
  draw.kill.update = draw.kill.kill;
  draw.kill.allow_forward_pixel_to_kill = colour_preload;
  draw.kill.allow_forward_pixel_to_be_killed = true;
  draw.kill.shader_modifies_coverage = false;
  draw.sample_mask = 0xFFFF;
  draw.multisample = samples > 1;
  draw.evaluate_per_sample = shader.sample_shading;
  draw.clean_fragment_write = shader.clean_fragment_write;
  draw.render_target_mask = shader.render_target_mask;
  draw.blend = shader.blend;
  draw.blend_count = shader.blend_count;
  draw.depth_stencil = shader.depth_stencil;
  draw.maximum_z = 0x3F800000u;   // 1.0
  draw.has_fragment_shader = true;
  draw.fragment = shader.shader;
  if (shader.render_target_mask != 0 && shader.blend_count == 0) [[unlikely]] return StateError::BadArguments;
  return write_draw(out, draw);
}

}  // namespace

StateError write_frame_shader_draws(ByteView out, uint64_t gpu_address, const FrameShaderSetup& setup, FrameShaders* modes) {
  if (!modes) [[unlikely]] return StateError::BadArguments;
  if (out.size() < kFrameShaderDrawsBytes) [[unlikely]] return StateError::NoSpace;
  if (gpu_address == 0 || (gpu_address & (desc::Draw::kAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  if (setup.samples != 1 && setup.samples != 4 && setup.samples != 8 && setup.samples != 16) [[unlikely]] return StateError::BadArguments;
  const FrameShaderDraw* shaders[kFrameShaderDrawCount] = {setup.colour_preload, setup.zs_preload, setup.post_frame};
  const uint32_t wanted[kFrameShaderDrawCount] = {setup.colour_mode, setup.zs_mode, setup.post_mode};
  uint32_t chosen[kFrameShaderDrawCount] = {};
  for (uint32_t i = 0; i < kFrameShaderDrawCount; ++i) {
    if (!shaders[i]) continue;
    if (!valid_mode(wanted[i]) || wanted[i] == desc::PrePostFrameShaderMode::kNever) [[unlikely]] return StateError::BadArguments;
    chosen[i] = wanted[i];
  }
  if (setup.zs_preload && !setup.zs_preload->writes_zs) [[unlikely]] return StateError::BadArguments;   // a ZS preload writes depth/stencil
  Scratch<kFrameShaderDrawsBytes> s;
  for (uint32_t i = 0; i < kFrameShaderDrawCount; ++i) {
    if (!shaders[i]) continue;
    const StateError error = write_frame_draw(s.view().subview(uint64_t{i} * kDrawBytes, kDrawBytes), *shaders[i], i == 0, setup.samples);
    if (error != StateError::None) [[unlikely]] return error;
  }
  if (!s.commit(out)) [[unlikely]] return StateError::NoSpace;
  modes->pre_frame0 = chosen[0];
  modes->pre_frame1 = chosen[1];
  modes->post_frame = chosen[2];
  modes->draws = (chosen[0] | chosen[1] | chosen[2]) != 0 ? gpu_address : 0;
  return StateError::None;
}

StateError write_preload_depth_stencil(ByteView out, bool depth, bool stencil) {
  if (out.size() < kDepthStencilBytes) [[unlikely]] return StateError::NoSpace;
  Scratch<kDepthStencilBytes> s;
  bool ok = s.put(desc::DepthStencil::kType, desc::DescriptorType::kDepthStencil);
  ok &= s.put(desc::DepthStencil::kDepthFunction, desc::Func::kAlways);
  ok &= s.put(desc::DepthStencil::kDepthWriteEnable, depth ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kDepthSource, depth ? desc::DepthSource::kShader : desc::DepthSource::kMinimum);
  ok &= s.put(desc::DepthStencil::kStencilTestEnable, stencil ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kStencilFromShader, stencil ? 1 : 0);
  ok &= s.put(desc::DepthStencil::kFrontCompareFunction, desc::Func::kAlways);
  ok &= s.put(desc::DepthStencil::kBackCompareFunction, desc::Func::kAlways);
  const uint32_t op = desc::StencilOp::kReplace;
  ok &= s.put(desc::DepthStencil::kFrontStencilFail, op);
  ok &= s.put(desc::DepthStencil::kFrontDepthFail, op);
  ok &= s.put(desc::DepthStencil::kFrontDepthPass, op);
  ok &= s.put(desc::DepthStencil::kBackStencilFail, op);
  ok &= s.put(desc::DepthStencil::kBackDepthFail, op);
  ok &= s.put(desc::DepthStencil::kBackDepthPass, op);
  ok &= s.put(desc::DepthStencil::kFrontWriteMask, 0xFF);
  ok &= s.put(desc::DepthStencil::kBackWriteMask, 0xFF);
  ok &= s.put(desc::DepthStencil::kFrontValueMask, 0xFF);
  ok &= s.put(desc::DepthStencil::kBackValueMask, 0xFF);
  ok &= s.put(desc::DepthStencil::kDepthCullEnable, 0);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

StateError write_preload_blend(ByteView out, formats::PixelFormat format, uint32_t render_target) {
  BlendTarget target;
  target.enabled = true;
  target.format = format;
  target.render_target = render_target;
  target.state = BlendState{};   // blending off, every channel written: a replace, so opaque mode
  return write_blend(out, target);
}

}  // namespace hardware::mali_valhall_jm::state

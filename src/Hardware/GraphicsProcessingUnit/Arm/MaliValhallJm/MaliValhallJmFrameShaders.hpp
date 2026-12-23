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

// Frame shaders of a v9 render pass (docs/Hardware/Arm/MaliValhallJm.md 11.8, 11.6): the array of three Draw records the Framebuffer Parameters
// point at - pre-frame 0 preloads colour from memory, pre-frame 1 depth and stencil, then the post-frame shader - with the Depth/stencil and Blend
// descriptors a preload needs. The fragment job runs these per tile: a pre-frame shader before the tile's draws, the post-frame one after them.
// The preload shaders themselves (read the image through a texture, write the tile) come from the shader compiler.
//
//   state::FrameShaderDraw colour;  colour.shader = preload_environment;  colour.blend = blend_va;  colour.blend_count = 1;
//   colour.render_target_mask = 1;  colour.depth_stencil = zs_va;              // write_preload_depth_stencil(zs_view, false, false)
//   state::FrameShaderSetup setup;  setup.colour_preload = &colour;
//   if (state::write_frame_shader_draws(draws_view, draws_va, setup, &framebuffer.frame_shaders) != StateError::None) [[unlikely]] return false;
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFramebuffer.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_valhall_jm::state {

inline constexpr uint32_t kFrameShaderDrawCount = 3;                                  // pre 0, pre 1, post
inline constexpr uint32_t kFrameShaderDrawsBytes = kFrameShaderDrawCount * kDrawBytes;  // 384, 64-byte aligned

struct FrameShaderDraw {
  ShaderEnvironmentDesc shader{};      // the frame shader (a fragment shader); it gets the framebuffer's frame argument in r62-r63 (11.12)
  uint64_t depth_stencil = 0;          // the Depth/stencil descriptor (32-byte aligned)
  uint64_t blend = 0;                  // the Blend descriptors of the targets it writes (16-byte aligned), with blend_count
  uint32_t blend_count = 0;
  uint8_t render_target_mask = 0;      // the colour targets it writes
  bool writes_zs = false;              // it writes depth or stencil from the shader: kill and update forced late
  bool sample_shading = false;         // evaluate per sample
  bool clean_fragment_write = true;    // its writes leave the tile clean (a preload alone changes nothing, Mesa's choice)
};

struct FrameShaderSetup {
  const FrameShaderDraw* colour_preload = nullptr;   // pre-frame 0
  const FrameShaderDraw* zs_preload = nullptr;       // pre-frame 1
  const FrameShaderDraw* post_frame = nullptr;       // post-frame
  // Modes: colour Intersect (Mesa; write_framebuffer() makes it Always when a target is cleared), depth/stencil Early ZS Always, post Always.
  uint32_t colour_mode = desc::PrePostFrameShaderMode::kIntersect;
  uint32_t zs_mode = desc::PrePostFrameShaderMode::kEarlyZsAlways;
  uint32_t post_mode = desc::PrePostFrameShaderMode::kAlways;
  uint32_t samples = 1;                              // the framebuffer's: multisampling on above 1
};

// Writes the three Draw records at `out` (the GPU sees them at `gpu_address`, 64-byte aligned); a frame shader not given is a zero record and mode
// Never. `modes` receives the modes and the address for FramebufferDesc::frame_shaders. Refused (nothing written): a misaligned address, a mode
// above Early ZS Always or Never for a given shader, a sample count other than 1, 4, 8 or 16, a record the Draw writer refuses.
[[nodiscard]] StateError write_frame_shader_draws(ByteView out, uint64_t gpu_address, const FrameShaderSetup& setup, FrameShaders* modes);

// The Depth/stencil descriptor of a preload (Mesa's): depth function ALWAYS, depth written from the shader when `depth`, the stencil test on with
// ALWAYS and REPLACE from the shader (masks 0xFF) when `stencil`, depth cull off.
[[nodiscard]] StateError write_preload_depth_stencil(ByteView out, bool depth, bool stencil);

// The Blend descriptor of a colour preload into `render_target` of `format`: a plain store of every channel (opaque mode). Unsupported for a RAW
// (non-blendable) target, which fixed function cannot write: its preload shader stores through a blend shader instead.
[[nodiscard]] StateError write_preload_blend(ByteView out, formats::PixelFormat format, uint32_t render_target);

}  // namespace hardware::mali_valhall_jm::state

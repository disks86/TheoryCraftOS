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

// Renderer state descriptors (docs/Hardware/Arm/MaliMidgard.md 11.6; Descriptors companion "Renderer State", "Shader", "Renderer
// Properties", "Multisample, Misc", "Stencil Mask, Misc", "Stencil", "Blend (v5)"): the 64-byte RSD of a vertex, compute or fragment shader,
// with the fragment shader's fixed-function depth, stencil, multisample, alpha-test and blend state, and on v5 the array of 16-byte Blend
// descriptors that follows the RSD in the same allocation (one per render target, at least one).
//
// The shader half comes from the metadata of the MaliIsa Midgard back end (MaliIsaMidgardBackend.hpp, midgard_target words): the first
// bundle's tag in the low 4 bits of the shader pointer, the work register and uniform counts, the record counts, discard and depth writes.
// The blend half comes from blend::translate_target (MaliMidgardBlend.hpp) per render target, or a blend shader address.
//
// Values the document leaves open and that follow the reference driver (see the status file): depth source "shader" when the shader writes
// depth and "fixed function" otherwise; force early-z when the shader cannot change coverage or depth, alpha-to-coverage is off and the
// alpha test passes always; a fragment shader that discards with neither a depth/stencil test nor an occlusion query sets "reads tile
// buffer" in place of "contains discard"; with a blend shader on any target the fragment shader's work register count is raised to the
// blend shader's 8; a draw without a fragment shader uses shader pointer 0x1, one work register, early-z forced; "shader depth range fixed"
// is always set; forward pixel kill and thread balancing are left 0.
//
// Pure encoders: on a refusal nothing is written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::mali_midgard::rsd {

inline constexpr uint32_t kWords = desc::v4::RendererState::kBytes / 4;   // 16
inline constexpr uint32_t kBlendWords = desc::v5::Blend::kBytes / 4;      // 4
inline constexpr uint32_t kMaxRenderTargets = 8;
inline constexpr uint32_t kMaxWords = kWords + kBlendWords * kMaxRenderTargets;
inline constexpr uint32_t kBlendShaderWorkRegisters = 8;                  // MaliIsa midgard kBlendMaxRegisters
inline constexpr uint64_t kNoFragmentShader = 0x1;                        // the shader pointer of a draw without a fragment shader

// The words of the allocation: v4 the RSD alone, v5 the RSD and max(1, render_targets) Blend descriptors.
constexpr uint32_t descriptor_words(uint8_t architecture, uint32_t render_targets) {
  return architecture >= 5 ? kWords + kBlendWords * (render_targets == 0 ? 1 : render_targets) : kWords;
}

enum class Stage : uint8_t { kVertex, kFragment, kCompute };

// The shader half of an RSD.
struct ShaderState {
  Stage stage = Stage::kVertex;
  uint64_t code = 0;                  // GPU address of the first bundle (16-byte aligned)
  uint8_t first_tag = 0;              // the first bundle's tag (1 to 15)
  uint8_t work_registers = 0;         // the Work register count field (registers r0 .. r(n-1))
  uint8_t uniform_count = 0;          // vec4 rows pushed into registers
  uint8_t uniform_buffers = 0;        // uniform-buffer records the shader reads
  uint16_t samplers = 0, textures = 0, attributes = 0, varyings = 0;
  bool discards = false, writes_depth = false, writes_stencil = false;
  bool side_effects = false;          // writes global memory
  bool barrier = false;               // compute: contains a barrier
  bool reads_tilebuffer = false;
  bool early_fragment_tests = false;  // the program asks for early depth/stencil tests
};

// The shader half from the back end's metadata, for the code placed at `code` (its first bundle). Refuses metadata of another architecture or
// back end, a stage other than vertex, fragment or compute, an address that is null, not 16-byte aligned or not aligned as the metadata asks,
// a first tag of 0 or above 15, and counts beyond their fields.
[[nodiscard]] bool shader_from_metadata(const gpu::ShaderMetadata& metadata, uint64_t code, uint8_t architecture, ShaderState* out);

// Vertex and compute RSD: the Shader section and the Properties word; every fixed-function word is 0.
[[nodiscard]] bool encode_shader(Words words, uint8_t architecture, const ShaderState& shader);

// --- Fragment fixed-function state.
using Compare = texture::Compare;   // API (OpenGL / Vulkan) order; the depth, stencil and alpha functions are not reversed

enum class StencilOp : uint8_t {
  kKeep, kZero, kReplace, kIncrementClamp, kDecrementClamp, kInvert, kIncrementWrap, kDecrementWrap,   // API (Vulkan) order
};
// The Stencil Op value of an API operation.
uint32_t stencil_op(StencilOp op);

struct StencilFace {
  Compare compare = Compare::kAlways;
  StencilOp fail = StencilOp::kKeep, depth_fail = StencilOp::kKeep, pass = StencilOp::kKeep;
  uint8_t reference = 0, compare_mask = 0xFF, write_mask = 0xFF;
};

struct DepthStencil {
  bool depth_test = false;
  Compare depth_compare = Compare::kAlways;
  bool depth_write = false;
  bool stencil_test = false;
  StencilFace front, back;           // a one-sided state passes the same face twice
  bool depth_clip_near = true, depth_clip_far = true;   // fixed-function near/far discard
  bool depth_bias_front = false, depth_bias_back = false;   // polygon offset on front-/back-facing triangles
  uint32_t depth_bias_units = 0, depth_bias_factor = 0, depth_bias_clamp = 0;   // IEEE binary32 bits, as the RSD takes them
};

struct Multisample {
  uint32_t samples = 1;              // 1, 2, 4, 8 or 16
  uint16_t sample_mask = 0xFFFF;
  bool per_sample = false;           // evaluate the shader per sample
  bool alpha_to_coverage = false;
  bool alpha_to_one = false;
};

struct AlphaTest {
  bool enable = false;
  Compare compare = Compare::kAlways;
  uint32_t reference = 0;            // IEEE binary32 bits
};

struct Target {
  bool present = false;              // a colour target is bound at this index
  blend::Result blend;               // blend::translate_target for the target's state and format
  uint64_t blend_shader = 0;         // GPU address of a blend shader's first bundle with its tag in bits [3:0]; 0: fixed function
  bool blend_shader_discards = false;
  bool srgb = false;
  bool dither = true;
};

struct FragmentState {
  DepthStencil depth_stencil;
  Multisample multisample;
  AlphaTest alpha_test;
  bool occlusion_query = false;      // an occlusion query counts this draw
  bool force_seamless_cubemaps = false;
  uint32_t target_count = 0;         // render targets of the pass (v4: 0 or 1; v5: 0 to 8)
  Target targets[kMaxRenderTargets];
};

// Fragment RSD (`shader` null: a draw without a fragment shader) and on v5 the Blend array after it: descriptor_words(architecture,
// target_count) words. Refuses a vertex or compute shader, more targets than the architecture has, a target that needs a blend shader
// without one, a blend shader address without a tag, and a sample count that is not a power of two up to 16.
[[nodiscard]] bool encode_fragment(Words words, uint8_t architecture, const ShaderState* shader, const FragmentState& state);

}  // namespace hardware::mali_midgard::rsd

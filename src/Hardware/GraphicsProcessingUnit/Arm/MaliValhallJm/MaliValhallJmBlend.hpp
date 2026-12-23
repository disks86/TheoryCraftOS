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

// Blend descriptors of a v9 draw (docs/Hardware/Arm/MaliValhallJm.md 11.7): the API blend equation mapped onto the hardware's A + B x C form per
// channel group, the opaque (plain store) case, the blend constant in the render target's precision, the RGB1 rule of the fixed-function
// conversion, blend shaders and disabled targets. The fragment shader's BLEND instruction reads these 16-byte records, one per render target.
//
//   state::BlendState blend;  blend.enable = true;
//   blend.rgb = {state::BlendOp::Add, state::BlendFactor::SrcAlpha, state::BlendFactor::OneMinusSrcAlpha};
//   blend.alpha = blend.rgb;
//   state::BlendTarget target;  target.format = formats::PixelFormat::kB8G8R8A8_UNORM;  target.state = blend;
//   const state::StateError error = state::write_blend(view, target);
//   if (error == state::StateError::Unsupported) ...                 // compile a blend shader and use BlendTarget::shader
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::state {

enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class BlendFactor : uint8_t {
  Zero,
  One,
  SrcColor,
  OneMinusSrcColor,
  DstColor,
  OneMinusDstColor,
  SrcAlpha,
  OneMinusSrcAlpha,
  DstAlpha,
  OneMinusDstAlpha,
  ConstantColor,
  OneMinusConstantColor,
  ConstantAlpha,
  OneMinusConstantAlpha,
  SrcAlphaSaturate,
  Src1Color,            // dual-source factors: never fixed function
  OneMinusSrc1Color,
  Src1Alpha,
  OneMinusSrc1Alpha,
};

struct BlendChannel {
  BlendOp op = BlendOp::Add;
  BlendFactor src = BlendFactor::One;
  BlendFactor dst = BlendFactor::Zero;
};

struct BlendState {
  bool enable = false;          // false: the colour replaces the destination
  BlendChannel rgb{}, alpha{};
  uint32_t write_mask = 0xF;    // bit 0 R ... bit 3 A
  // The blend constant in UNORM16 per channel (0 = 0.0, 65535 = 1.0). Fixed function holds one value: every channel the equation reads must
  // agree (Mesa's "homogenous" rule).
  uint16_t constant[4] = {};
};

// The 32-bit Blend Equation word (RGB in bits 11:0, alpha in 23:12, write mask in 31:28) for `state` on a target of `float_target` (a float
// render-target format, which supports fewer factors). Empty: fixed function cannot express it (MIN or MAX, dual source, SRC_ALPHA_SATURATE in
// the colour channels, factors that are neither zero/one, equal, nor a factor and its inverse); a blend shader is needed then.
Optional<uint32_t> blend_equation(const BlendState& state, bool float_target);
// Whether the equation reads the destination (the descriptor's Load Destination): a factor or operand on the destination, or channels left
// unwritten by the mask.
bool blend_reads_destination(const BlendState& state);
// Whether the equation is a plain store of every channel (opaque mode).
bool blend_is_opaque(const BlendState& state);
// The Blend Constant field: the one constant value scaled to the target's channel bits and left-aligned in 16 bits (value x ((2^n - 1) <<
// (16 - n)) / 65535, truncated). Empty for a float or RAW target (fixed function has no float constant).
Optional<uint32_t> blend_constant_field(formats::PixelFormat format, uint16_t constant);

inline constexpr uint32_t kBlendBytes = desc::Blend::kBytes;   // 16

struct BlendTarget {
  bool enabled = true;          // false: a target without colour (mode Off)
  formats::PixelFormat format = formats::PixelFormat::kR8G8B8A8_UNORM;
  uint32_t render_target = 0;   // the target index the fixed-function conversion writes (0..7)
  BlendState state{};
  bool dithered = true;         // false: round to framebuffer precision
  bool alpha_to_one = false;
  // A blend shader instead of fixed function: its address (16-byte aligned) in the same 4 GiB region as the fragment shader that calls it.
  uint64_t shader = 0;
  uint64_t fragment_shader = 0; // the calling fragment shader's binary, for the 4 GiB check (required with a blend shader)
};
// Writes one Blend descriptor. Unsupported: fixed function cannot do the equation and no blend shader is given. BadArguments: a format without
// a render binding, a target index above 7, a mask above 4 bits. Misaligned: a blend shader not 16-byte aligned or in another 4 GiB region than
// the fragment shader.
[[nodiscard]] StateError write_blend(ByteView out, const BlendTarget& target);

}  // namespace hardware::mali_valhall_jm::state

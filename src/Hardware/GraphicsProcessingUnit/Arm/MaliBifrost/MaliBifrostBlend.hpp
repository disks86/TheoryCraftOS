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

// Blending (docs/Hardware/Arm/MaliBifrost.md section 11 "Blending"): the 16-byte Blend descriptor of a render target in mode OFF, OPAQUE or
// FIXED_FUNCTION, with the Blend Equation that the fixed-function unit evaluates per channel group as
//
//     result = (negate A ? -A : A) + (negate B ? -B : B) * (invert C ? 1 - C : C)
//
// (A: zero, source or destination; B: source minus/plus destination, source or destination; C: zero, source, destination, 2 x source, source alpha,
// destination alpha or the constant), the Internal Conversion of the tile buffer (the AU/PU memory formats, RGBA order on v7) and the 16-bit blend
// constant. An equation the unit cannot express (Min, Max, source-alpha-saturate, dual source, two different constants, a format that is not
// blendable) is reported as needing a blend shader and nothing is written.
//
//   BlendTarget target{info, true, {BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, ...}};
//   switch (write_blend(arch, descriptor, target)) { case BlendMode::NeedsShader: ...; }
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

// graphics::BlendFactor and graphics::BlendOp, in their order.
enum class BlendFactor : uint8_t {
  Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstColor, InvDstColor, DstAlpha, InvDstAlpha, SrcAlphaSaturate,
  ConstantColor, InvConstantColor, ConstantAlpha, InvConstantAlpha, Src1Color, InvSrc1Color, Src1Alpha, InvSrc1Alpha,
};
enum class BlendOperation : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };

struct BlendEquationState {
  bool enable = false;
  BlendFactor src_color = BlendFactor::One, dst_color = BlendFactor::Zero, src_alpha = BlendFactor::One, dst_alpha = BlendFactor::Zero;
  BlendOperation color_op = BlendOperation::Add, alpha_op = BlendOperation::Add;
  uint8_t write_mask = 0xF;          // bit 0 red .. bit 3 alpha
  uint32_t constant_bits[4] = {};    // the constant colour as IEEE binary32 bit patterns
};

// One Blend Function (12 bits).
struct BlendFunction {
  uint32_t a = desc::common::blend_operand_a::kSrc;
  bool negate_a = false;
  uint32_t b = desc::common::blend_operand_b::kSrc;
  bool negate_b = false;
  uint32_t c = desc::common::blend_operand_c::kZero;
  bool invert_c = false;
  constexpr uint32_t bits() const {
    return (a & 3) | uint32_t{negate_a} << 3 | (b & 3) << 4 | uint32_t{negate_b} << 7 | (c & 7) << 8 | uint32_t{invert_c} << 11;
  }
};
// The function that passes the source through (A = source, B = source, C = 0).
inline constexpr BlendFunction kBlendReplace{};

// Solves src * S <op> dst * D for one channel group (`alpha`: the alpha equation, where colour factors mean their alpha). False when the fixed-function
// unit cannot express it. `constant_used` is set when C is the constant.
[[nodiscard]] bool blend_function_for(BlendFactor src, BlendFactor dst, BlendOperation op, bool alpha, BlendFunction* out, bool* constant_used);

struct BlendTarget {
  const FormatInfo* format = nullptr;   // null: no render target in this slot
  BlendEquationState state;
  uint32_t rt_index = 0;                // 0 to 7
  bool dithered = false;                // dithering on: the AU conversion, not rounded to framebuffer precision
  bool alpha_to_one = false;
  bool register_format_given = false;   // false: F32 for float and normalised formats, U32 / I32 for integer ones (the shader back end's BLEND colour)
  uint32_t register_format = 0;
};

enum class BlendMode : uint8_t { Off, Opaque, FixedFunction, NeedsShader, Invalid };

// The 16-bit Blend Constant for a format whose widest channel has `bits` bits: trunc(c x (2^bits - 1)) << (16 - bits), c clamped to [0, 1].
uint32_t blend_constant(uint32_t constant_bits, uint32_t bits);
// The mode the target gets (without writing anything).
BlendMode choose_blend_mode(uint32_t arch, const BlendTarget& target);
// Writes the 16-byte Blend descriptor for the chosen mode and returns it. NeedsShader and Invalid (bad arch, rt index above 7, a short view, a format
// that is not a colour target) write nothing.
[[nodiscard]] BlendMode write_blend(uint32_t arch, ByteView descriptor, const BlendTarget& target);
// Whether the target reads the tile buffer's destination (Blend Load Destination): a factor or operand reading it, or a partial write mask.
bool blend_reads_destination(const BlendTarget& target);

}  // namespace hardware::mali_bifrost

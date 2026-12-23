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

// Fixed-function blending (docs/Hardware/Arm/MaliMidgard.md 11.7; Descriptors companion "Blend Function", "Blend Equation"): translation of an
// API blend state `src * Fs (op) dst * Fd` per channel group (RGB, alpha) into the operands A, B, C of `(+-A) + (+-B) * (C or 1 - C)`, the
// colour write mask, the limits of Midgard's blender (when a blend shader is needed instead), the destination-alpha substitution for targets
// without alpha, and whether the result reads the destination. Pure functions; the constant is carried as IEEE binary32 bits.
#pragma once
#include <stdint.h>

namespace hardware::mali_midgard::blend {

enum class Factor : uint8_t {
  kZero, kOne,
  kSrcColor, kOneMinusSrcColor, kDstColor, kOneMinusDstColor,
  kSrcAlpha, kOneMinusSrcAlpha, kDstAlpha, kOneMinusDstAlpha,
  kConstantColor, kOneMinusConstantColor, kConstantAlpha, kOneMinusConstantAlpha,
  kSrcAlphaSaturate,
  kSrc1Color, kOneMinusSrc1Color, kSrc1Alpha, kOneMinusSrc1Alpha,   // dual source
};
enum class Op : uint8_t { kAdd, kSubtract, kReverseSubtract, kMin, kMax };

struct Equation {
  Op op = Op::kAdd;
  Factor src = Factor::kOne;
  Factor dst = Factor::kZero;
};

struct TargetState {
  bool enable = false;            // false: an opaque write (source x 1 + destination x 0)
  Equation rgb, alpha;
  uint8_t write_mask = 0xF;       // bit 0 R .. bit 3 A
  uint32_t constant[4] = {};      // RGBA blend constant, IEEE binary32 bits
  bool logic_op = false;          // any logic op needs a blend shader
};

struct TargetFormat {
  bool blendable = true;          // in the blendable table (formats::find_blendable); otherwise a blend shader always
  bool has_alpha = true;          // false: destination alpha reads as one (11.7)
  bool is_float = false;          // float render targets accept fewer factors
};

struct Result {
  bool needs_shader = false;      // the state is beyond the fixed-function blender: use a blend shader
  uint32_t equation = 0;          // the Blend Equation word: RGB function [11:0], alpha function [23:12], colour mask [31:28]
  uint32_t constant_bits = 0;     // the one float constant (11.7), when a function reads it
  bool uses_constant = false;
  bool reads_destination = false; // load destination (v4 RSD Multisample Misc, v5 Blend): the equation reads it or the mask is partial
  bool opaque = false;            // reduces to source x 1 + destination x 0 with every channel written
};

// The Blend Function (12 bits) of one channel group, or false when it is not fixed-function.
struct Function {
  uint32_t a = 0, b = 0, c = 0;   // desc::enums::BlendOperandA/B/C
  bool negate_a = false, negate_b = false, invert_c = false;
  uint32_t word() const;
};
[[nodiscard]] bool translate(const Equation& equation, Function* out);

// The whole target: substitution, limits, translation, mask, constant.
Result translate_target(const TargetState& state, const TargetFormat& format);

}  // namespace hardware::mali_midgard::blend

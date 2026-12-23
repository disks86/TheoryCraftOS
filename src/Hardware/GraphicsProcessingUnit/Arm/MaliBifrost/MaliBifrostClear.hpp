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

// The clear colour of a render target in the form its Render Target descriptor's RT Clear words hold (docs/Hardware/Arm/MaliBifrost.md section 11
// "Framebuffer descriptor": "render target descriptors and clear colours"), computed without floating-point registers.
//
// The document names the four 32-bit Color words only. The packing follows Mesa's tile-buffer rules (read to settle the gap; see the status file):
// - a blendable format is held in the tile buffer in its Color Buffer Internal Format, R in the low bits: each channel is clamped to [0, 1] (alpha 1
//   for a format without alpha, the sRGB encoding for sRGB formats), converted to fixed point with the layout's integer and fraction bits (round to
//   nearest even of value x (2^int - 1), then shifted up by the fraction bits; dithered targets keep the fraction: value x ((2^int - 1) << frac)), and
//   the 32-bit word is repeated in all four Color words;
// - every other format (float, integer, 16-bit and signed formats; their tile buffer is raw) holds the pixel exactly as memory stores it, repeated to
//   fill 128 bits (a 1- or 2-byte pixel fills a word first, an 8-byte pixel fills two words).
//
//   uint32_t words[4];
//   const uint32_t rgba[4] = {bits_of(0.2f), bits_of(0.4f), bits_of(0.6f), bits_of(1.0f)};
//   if (!pack_clear_color(*find_format(Format::B8G8R8A8Unorm), rgba, false, words)) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"

namespace hardware::mali_bifrost {

// `rgba`: the clear colour as IEEE-754 binary32 bit patterns in channel order R, G, B, A. Integer formats take the values as numbers (rounded toward
// zero and clamped to the channel's range), normalized formats clamp to their range, and float formats round to nearest even (a NaN stays a NaN).
// False for a format that is not a colour target (compressed, depth, not renderable).
[[nodiscard]] bool pack_clear_color(const FormatInfo& format, const uint32_t rgba[4], bool dithered, uint32_t out[4]);

// The binary32 linear value encoded as an 8-bit sRGB code (round to nearest), the value clamped to [0, 1] first (NaN: 0).
uint32_t srgb_encode_8bit(uint32_t linear_bits);
// Round to nearest even of the clamped value v x scale (scale below 2^24). Used for the UNORM channels.
uint32_t unorm_from_float_bits(uint32_t bits, uint32_t scale);
// The unsigned small floats of R11G11B10F (5-bit exponent, 6- or 5-bit mantissa): round to nearest even, negative values and -0 give 0, a NaN gives
// a NaN, values beyond the largest finite give infinity.
uint32_t unsigned_small_float(uint32_t bits, uint32_t mantissa_bits);

}  // namespace hardware::mali_bifrost

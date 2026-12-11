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

// The image effects of EMF+ (MS-EMFPLUS 2.2.3, the EmfPlusSerializableObject record: an effect's GUID and its parameter block, applied to
// the picture of the next EmfPlusDrawImagePoints with its E flag). The specification gives each effect's parameters and their ranges but
// not its arithmetic; these follow what the parameters mean:
//  - Blur: a Gaussian of standard deviation radius / 2 (three box passes), with ExpandEdge growing the picture by the radius on each side.
//  - Sharpen: an unsharp mask, the picture plus amount % of its difference from the blurred picture.
//  - Tint: the colours moved amount % towards the hue's colour at their own luminance (a negative amount towards the opposite hue).
//  - BrightnessContrast: brightness added (-255 to 255), then the distance from mid grey scaled by 1 + contrast / 100.
//  - HueSaturationLightness: the hue turned, the saturation and lightness moved by their percentages in HSL.
//  - ColorMatrix: the 5 x 5 matrix applied to (r, g, b, a, 1) in [0, 1].
//  - ColorLookupTable: a table per channel.
//  - ColorBalance: red, green and blue moved by cyan-red, magenta-green and yellow-blue (percent of full scale).
//  - Levels: the input range from shadow % to highlight % stretched to the full range, the midtone a gamma.
//  - ColorCurve: one of the eight curve adjustments (exposure, density, contrast, highlight, shadow, midtone, white saturation, black
//    saturation) on one channel or all.
//  - RedEyeCorrection: in the given rectangles, red reduced to the mean of green and blue where it dominates.
#pragma once
#include "Graphics/Metafile/Paint.hpp"
#include "Utility/ByteStream.hpp"

namespace graphics::metafile {

enum class EffectKind : uint8_t {
  None, Blur, Sharpen, Tint, BrightnessContrast, HueSaturationLightness, ColorMatrix, ColorLookupTable, ColorBalance, Levels, ColorCurve, RedEyeCorrection
};

// The effect of a GUID (16 bytes in the packet form: Data1, Data2, Data3 little-endian, then Data4); None for an unknown one.
EffectKind effect_from_guid(ConstByteView guid);

// Applies the effect with parameter block `params` to `image` (premultiplied). `*grown` is how many pixels the picture grew by on each side
// (Blur with ExpandEdge). False if the parameters are not valid or memory ran out.
[[nodiscard]] bool apply_effect(EffectKind kind, ConstByteView params, Bitmap* image, uint32_t* grown);

}  // namespace graphics::metafile

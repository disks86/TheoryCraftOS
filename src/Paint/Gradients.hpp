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

// The gradients of the style sheets: placed in a box, and their colour at a place. What has no renderer to draw them with (masks) and the painter share this.
#pragma once
#include "Browser/Css.hpp"
#include "Paint/DisplayList.hpp"

namespace paint {

// A length or a percentage of `base`.
float dimension_px(const browser::Dimension& d, float base);
// The gradient of a box of w by h at (left, top), ready to draw. `ink`: what currentcolor is; `least`: lines and circles are no smaller than that (a pixel).
// False if it has no colours.
[[nodiscard]] bool place_gradient(const browser::Gradient& g, uint32_t ink, float left, float top, float w, float h, float least, GradientData* out);
// Radians, about 1e-4 accurate.
float fast_atan2(float y, float x);
// The colour (0xAARRGGBB) at t of the way along a gradient that does not repeat.
uint32_t gradient_color(const GradientData& g, float t);
// How far along it a place is, with the repeats taken in: what gradient_color() wants.
float gradient_at(const GradientData& g, float x, float y);

}  // namespace paint

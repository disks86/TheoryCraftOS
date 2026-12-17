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
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

// The constant tables of Brotli (RFC 7932), made by scripts/gen_brotli_tables.py.
namespace media::brotli {

constexpr uint32_t kTransformCount = 121;

// Appendix A: the dictionary, all words of 4 bytes, then all of 5, up to 24.
ConstByteView words();
// Appendix B: three bytes for each transform (the place of its prefix in affixes(), what it does to the word, the place of its suffix); texts with their length in front.
ConstByteView transforms();
ConstByteView affixes();
// Section 7.1: 512 bytes for each of the four context modes; the context is [last byte] | [256 + the byte before it].
ConstByteView contexts();

}  // namespace media::brotli

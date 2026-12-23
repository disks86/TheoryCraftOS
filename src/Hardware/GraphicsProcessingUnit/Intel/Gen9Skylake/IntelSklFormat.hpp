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

// Lookups over the generated surface format table (IntelSklFormats.hpp, from docs/Hardware/Intel/Gen9Skylake.Formats.md):
//
//  - find_format: the row of a Surface Format value (binary search over the sorted table);
//  - format_caps: the capabilities of a format on a given part, with the exceptions the table cannot express (Formats companion
//    preamble: ASTC HDR sampling on Broxton and Gemini Lake only; Gen9Skylake.md 11.3: ASTC 5x5 LDR left unexposed);
//  - the layout helpers the surface code uses (bits per block, block size, compressed, depth/stencil, YUV, sRGB, integer).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFormats.hpp"

namespace hardware::intel_skl {

// The row of `value`; null when the value is not a Gen9 format (not in the companion).
const format::FormatInfo* find_format(uint32_t value);

// What `info` can do on a part: the table's capabilities, less ASTC 5x5 LDR (sRGB and linear; 11.3: rendering errors, the reference
// does not expose it). `low_power` (Broxton, Gemini Lake) adds nothing the table lacks: the HDR ASTC formats have no value in the
// companion (status file, Open gaps), so they cannot be named here at all.
uint16_t format_caps(const format::FormatInfo& info, bool low_power);

inline bool format_is_compressed(const format::FormatInfo& info) {
  return (info.block_width | info.block_height | info.block_depth) != 1;
}
inline bool format_is_astc(const format::FormatInfo& info) { return info.value >= 0x200 && info.value < 0x280; }
inline bool format_is_srgb(const format::FormatInfo& info) { return info.colorspace == format::Colorspace::Srgb; }
inline bool format_is_yuv(const format::FormatInfo& info) { return info.colorspace == format::Colorspace::Yuv; }
// Every present colour channel is an integer type (the clear colour is then given as integers, 11.3).
bool format_is_integer(const format::FormatInfo& info);
// Bytes per block for formats whose block is a whole number of bytes; 0 for the sub-byte ones (R1_UNORM, the 2- and 4-bit palettes).
inline uint32_t format_bytes_per_block(const format::FormatInfo& info) { return (info.bpb & 7u) == 0 ? info.bpb / 8u : 0u; }

}  // namespace hardware::intel_skl

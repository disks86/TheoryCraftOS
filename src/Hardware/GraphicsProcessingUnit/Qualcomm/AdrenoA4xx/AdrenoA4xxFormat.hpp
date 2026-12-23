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

// The A4xx format codes (docs/Hardware/Qualcomm/AdrenoA4xx.Formats.md) for the user-side 3D driver: per API format the vertex-fetch, texture and
// render-target codes and the component swap (the generated AdrenoA4xxFormatTable.hpp), plus the rules the table does not hold: the sRGB bit, the
// integer fetch flag, and the depth formats with their separate-stencil case.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormatTable.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a4xx {

// The table entry of a format (always one: the enumeration is the table's).
const formats::FormatEntry& format_entry(formats::ApiFormat format);
// The format of this name ("R8G8B8A8_UNORM"), or empty.
[[nodiscard]] Optional<formats::ApiFormat> find_format(StringView name);

// What a unit takes for a format, with the rules applied.
struct VertexFetch {
  uint8_t format = 0;   // VFD_DECODE_INSTR.FORMAT
  bool integer = false; // VFD_DECODE_INSTR.INT: pure integer formats (USCALED/SSCALED use the same code without it)
  uint8_t swap = 0;
};
struct TextureFormat {
  uint8_t format = 0;   // TEX_CONST_0.FMT
  bool srgb = false;    // TEX_CONST_0.SRGB
  uint8_t swap = 0;
};
struct ColorFormat {
  uint8_t format = 0;   // RB_MRT_BUF_INFO.COLOR_FORMAT, RB_COPY_DEST_INFO.FORMAT
  bool srgb = false;    // RB_MRT_BUF_INFO.COLOR_SRGB
  uint8_t swap = 0;
};
// Empty when the unit cannot use the format ("-" in the table).
[[nodiscard]] Optional<VertexFetch> vertex_format(formats::ApiFormat format);
[[nodiscard]] Optional<TextureFormat> texture_format(formats::ApiFormat format);
[[nodiscard]] Optional<ColorFormat> color_format(formats::ApiFormat format);

// Depth (Formats.md rules): Z16 is DEPTH4_16; Z24X8, Z24S8, X8Z24 and S8Z24 are DEPTH4_24_8; Z32F and Z32F_S8X24 are DEPTH4_32, the latter with its
// stencil in a separate 8-bit surface (RB_STENCIL_INFO). Sampling goes through ordinary texture codes (Z24 as X8Z24_UNORM, Z32F as 32_FLOAT).
struct DepthFormat {
  uint8_t depth = 0;            // a4xx_depth_format (RB_DEPTH_INFO.DEPTH_FORMAT)
  bool stencil = false;         // the format has stencil
  bool separate_stencil = false;
  uint8_t sampled = 0;          // the texture code that samples the depth
};
[[nodiscard]] Optional<DepthFormat> depth_format(StringView name);

}  // namespace hardware::adreno_a4xx

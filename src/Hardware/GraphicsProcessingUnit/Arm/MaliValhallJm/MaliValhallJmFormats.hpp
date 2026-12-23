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

// What the hardware is told about a pixel format (docs/Hardware/Arm/MaliValhallJm.Formats.md, section 11.7 and 11.11 of MaliValhallJm.md): the
// Pixel Format word of texture, attribute and conversion descriptors, whether the GPU can bind it a given way, and the tile-buffer and writeback
// formats of a render target. The tables themselves are generated (MaliValhallJmFormatTables.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormatTables.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_valhall_jm::formats {

// The entry of a format (every PixelFormat value has one).
const FormatInfo& info(PixelFormat format);
// The format of a Gallium name without the PIPE_FORMAT_ prefix ("R8G8B8A8_UNORM"), case sensitive; empty for an unknown name.
Optional<PixelFormat> find(StringView name);

// Whether the GPU supports the format for every binding in `bindings` (kTexture | kRender ...). A compressed format also needs its family's bit in
// TEXTURE_FEATURES_0..3 (bit index = the compressed Format enum value, counted across the four words).
bool supported(PixelFormat format, uint8_t bindings, const uint32_t (&texture_features)[4]);

// The 22-bit Pixel Format word of a texture or attribute descriptor; empty for a RenderOnly format (it has none).
Optional<uint32_t> pixel_format_word(PixelFormat format);
// The word of a YUV format with the view's own Cr siting (bits 11:9; a texture view may override the format's). Empty for a non-YUV format or a siting
// above 7.
Optional<uint32_t> yuv_word_with_siting(PixelFormat format, uint32_t cr_siting);
// The word to give fixed-function blending's register/memory conversion (11.7): an RGB1 component order is told as RGBA. Empty as pixel_format_word.
Optional<uint32_t> blend_conversion_word(PixelFormat format);

// The colour-buffer formats of a render target (11.8, the Blendable table of the companion). A blendable format keeps its colour in `internal`
// (Color Buffer Internal Format) and converts on writeback to `writeback` (a Color Format, or a Float Color Format when `float_writeback`); fixed
// function blending works on it. Any other renderable format is RAW: internal RAWn with n the next power of two of its pixel bits, writeback RAWn
// with n its exact pixel bits; it cannot be blended by fixed function.
struct RenderTargetFormat {
  uint8_t internal = 0;
  uint8_t writeback = 0;
  bool float_writeback = false;
  bool srgb = false;
  bool blendable = false;
  uint16_t bits = 0;   // bits per pixel in memory
};
// Empty: the format cannot be rendered to (no R binding), or a RAW format wider than RAW128 inside the tile buffer.
Optional<RenderTargetFormat> render_target_format(PixelFormat format);

// Bytes of one level of an uncompressed or compressed surface without padding (row of blocks x rows x depth): width, height and depth in texels.
// Empty for a YUV or RenderOnly format, for a zero extent, or when the size overflows 64 bits.
Optional<uint64_t> tight_surface_bytes(PixelFormat format, uint32_t width, uint32_t height, uint32_t depth);

}  // namespace hardware::mali_valhall_jm::formats

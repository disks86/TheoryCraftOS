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

// The surface model of the relocation-path command checker (docs/Hardware/AMD/EvergreenNorthernIslands.CommandChecker.md section 2):
// one rule set for colour buffers, depth and stencil surfaces and textures that gives the pitch and height alignment, the base
// alignment and the size of one layer, and the format table it needs (bytes and block size of every data format).
//
// This is the kernel's envelope, not Mesa's layout (that is AmdEvergreenSurface, 9.5): the checker only asks whether what user space
// programmed fits the buffer it named. Everything is integer arithmetic on values that come from the command stream; products are
// done in 64 bits from operands of at most 32 bits, and no value from the stream is used as a divisor without a check.
#pragma once
#include <stdint.h>

namespace hardware::amd_evergreen {

// Chip geometry decoded from the tile_config dword (9.5; CommandChecker section 1).
struct CsGeometry {
  uint32_t pipes = 1;          // 1, 2, 4, 8
  uint32_t banks = 4;          // 4, 8, 16
  uint32_t group_bytes = 256;  // 256, 512
  uint32_t row_bytes = 1024;   // 1, 2, 4 KiB
};
// False for a code outside the table (the geometry is left alone).
[[nodiscard]] bool cs_geometry_from_tile_config(uint32_t tile_config, CsGeometry* out);
// The NUM_BANKS register code of a bank count (2, 4, 8, 16 -> 0..3); 0 for anything else.
uint32_t cs_bank_count_code(uint32_t banks);

// One data format (the FMT_/COLOR_ list of the StateRegisters companion and R600R700.md 11.14).
struct CsFormat {
  uint8_t block_width = 0;     // pixels per block (4 for the block-compressed formats, 2 for the 4:2:2 formats)
  uint8_t block_height = 0;
  uint8_t bytes = 0;           // bytes per block (bpe); 0: not a format
  bool colour = false;         // a colour-buffer format
  bool evergreen_only = false; // BC6, BC7, 32_AS_32_32_32_32: textures from Evergreen on (all chips of this unit)
};
// The format with code `code` (0..63); null for an unknown code or COLOR_INVALID.
const CsFormat* cs_format(uint32_t code);
inline constexpr uint32_t kCsColour8 = 0x01, kCsColour16 = 0x05, kCsColour8888 = 0x1A;   // the stand-ins for depth and stencil

// Array modes the checker knows (9.5 codes).
inline constexpr uint32_t kCsLinearGeneral = 0, kCsLinearAligned = 1, kCs1dTiled = 2, kCs2dTiled = 4;

enum class CsSurfaceError : uint8_t {
  None,
  Format,        // an unknown format
  ArrayMode,     // an array mode other than 0, 1, 2, 4
  Banks,         // a NUM_BANKS code above 3
  BankWidth,     // a BANK_WIDTH code above 3
  BankHeight,    // a BANK_HEIGHT code above 3
  MacroAspect,   // a MACRO_TILE_ASPECT code above 3
  TileSplit,     // a TILE_SPLIT code above 6
  Samples,       // no samples (0)
  Pitch,         // the pitch in blocks is not a multiple of the pitch alignment
  Height,        // the height in blocks is not a multiple of the height alignment (1D, 2D)
};
const char* cs_surface_error_name(CsSurfaceError error);

// What section 2 takes and gives for one surface.
struct CsSurface {
  // Inputs: size in blocks, format, array mode, samples and the 2D register codes.
  uint32_t nbx = 0, nby = 0;
  uint32_t format = 0;
  uint32_t mode = 0;
  uint32_t nsamples = 1;
  uint32_t bank_code = 0, bank_width_code = 0, bank_height_code = 0, macro_aspect_code = 0, tile_split_code = 0;
  // Outputs.
  uint32_t bpe = 0;
  uint32_t banks = 0, bank_width = 0, bank_height = 0, macro_aspect = 0, tile_split = 0;   // decoded (2D only)
  uint32_t pitch_align = 1, height_align = 1;   // in blocks
  uint64_t base_align = 1;                      // bytes
  uint64_t layer_bytes = 0;                     // one layer (slice) of nsamples samples
};

// The 2D code check of section 2 ("a code outside these ranges rejects the surface"); the other modes need none.
[[nodiscard]] CsSurfaceError cs_surface_decode(CsSurface& surface);
// The alignment and size rules of the table of section 2. `check`: also refuse a pitch or height that is not aligned (false only
// computes the alignments, as the checker does before it rounds a mip level up). Needs cs_surface_decode first.
[[nodiscard]] CsSurfaceError cs_surface_layout(const CsGeometry& geometry, CsSurface& surface, bool check);
// Both, in order.
[[nodiscard]] CsSurfaceError cs_surface_check(const CsGeometry& geometry, CsSurface& surface);

// `offset + layer_bytes * layers <= size`, without overflow.
[[nodiscard]] bool cs_fits(uint64_t offset, uint64_t layer_bytes, uint64_t layers, uint64_t size);

// Pixels to blocks of `format` (rounded up); 0 for an unknown format.
uint32_t cs_blocks_x(uint32_t format, uint32_t pixels);
uint32_t cs_blocks_y(uint32_t format, uint32_t pixels);
// A mip level's size: max(1, size >> level), then rounded up to a power of two (section 2, textures).
uint32_t cs_mip_size(uint32_t size, uint32_t level);

}  // namespace hardware::amd_evergreen

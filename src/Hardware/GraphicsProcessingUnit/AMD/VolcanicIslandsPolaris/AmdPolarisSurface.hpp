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
// The GFX8 surface-layout rules of docs/Hardware/AMD/VolcanicIslandsPolaris.md 9.7: the tile-mode and macro-tile-mode words the kernel
// programs (field encodings of SouthernSeaIslands.md 9.8), the macro-tile size, the macro-tile mode index of a macro-tiled surface, and the
// GFX8 differences from GFX7: DCC sizing, the MSAA DCC pitch padding, Fiji's DCC pipe workaround, the metadata base alignment and the
// texture-compatible HTILE / CMASK nibble address. The fallback pipe counts of 9.7 are ChipInfo::fallback_pipes.
//
// These are pure functions of their arguments (no device access); every one checks its inputs and reports a refusal through its return
// value, so they can be fed sizes that come from user space.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChipId.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_polaris {

// GB_TILE_MODE ARRAY_MODE (SouthernSeaIslands.md 9.8).
enum class ArrayMode : uint8_t {
  LinearGeneral = 0, LinearAligned = 1, Tiled1dThin1 = 2, Tiled1dThick = 3, Tiled2dThin1 = 4, PrtTiledThin1 = 5, Prt2dTiledThin1 = 6,
  Tiled2dThick = 7, Tiled2dXthick = 8, PrtTiledThick = 9, Prt2dTiledThick = 10, Prt3dTiledThin1 = 11, Tiled3dThin1 = 12,
  Tiled3dThick = 13, Tiled3dXthick = 14, Prt3dTiledThick = 15,
};
// MICRO_TILE_MODE_NEW.
enum class MicroTileMode : uint8_t { Display = 0, Thin = 1, Depth = 2, Rotated = 3, Thick = 4 };

inline constexpr bool array_mode_macro_tiled(ArrayMode mode) { return static_cast<uint8_t>(mode) >= 4; }
inline constexpr bool array_mode_prt(ArrayMode mode) {
  const uint8_t m = static_cast<uint8_t>(mode);
  return m == 5 || m == 6 || m == 9 || m == 10 || m == 11 || m == 15;
}
// 1 (thin), 4 (thick) or 8 (xthick).
inline constexpr uint32_t array_mode_thickness(ArrayMode mode) {
  const uint8_t m = static_cast<uint8_t>(mode);
  return (m == 8 || m == 14) ? 8u : (m == 3 || m == 7 || m == 9 || m == 10 || m == 13 || m == 15) ? 4u : 1u;
}

struct TileMode {
  ArrayMode array_mode = ArrayMode::LinearGeneral;
  uint8_t pipe_config = 0;          // the register value (0 = P2)
  uint32_t pipes = 0;               // from pipe_config; 0 for a value no GFX6 to GFX8 table uses
  uint32_t tile_split_bytes = 64;   // 64 << TILE_SPLIT (depth entries)
  MicroTileMode micro_tile_mode = MicroTileMode::Display;
  uint32_t sample_split = 1;        // 1 << SAMPLE_SPLIT (other entries)
};
TileMode decode_tile_mode(uint32_t gb_tile_mode);

struct MacroTileMode {
  uint32_t bank_width = 1, bank_height = 1, macro_aspect = 1, banks = 2;
};
MacroTileMode decode_macro_tile_mode(uint32_t gb_macrotile_mode);

// Pipes of a PIPE_CONFIG register value (P2 2, P4_* 4, P8_* 8, P16_* 16); 0 for an unused encoding.
uint32_t pipes_of_config(uint8_t pipe_config);

struct MacroTileSize {
  uint32_t width = 0, height = 0;   // pixels
};
// width = 8 * bank_width * pipes * macro_aspect; height = 8 * bank_height * banks / macro_aspect. Empty for a zero pipe count or an
// aspect larger than 8 * bank_height * banks.
[[nodiscard]] Optional<MacroTileSize> macro_tile_size(const MacroTileMode& macro, uint32_t pipes);

struct MacroIndexInput {
  uint32_t bits_per_element = 0;   // 1 to 128
  uint32_t samples = 1;            // 1 to 16
  bool fmask = false;
  uint32_t row_size_bytes = 0;     // the memory row size (GB_ADDR_CONFIG ROW_SIZE), 1024 to 4096
};
// The macro-tile mode index (0 to 15) of a macro-tiled surface with tile mode `mode`; empty when the mode is not macro-tiled or an input
// is outside its range.
[[nodiscard]] Optional<uint32_t> macro_tile_mode_index(const TileMode& mode, const MacroIndexInput& input);
// The tile bytes behind that index (before log2): min(tile_split, samples * tile_bytes_1x), at least 64.
[[nodiscard]] Optional<uint32_t> macro_tile_bytes(const TileMode& mode, const MacroIndexInput& input);

// DCC (HwlComputeDccInfo), macro-tiled surfaces only.
struct DccInput {
  uint64_t surface_bytes = 0;
  bool macro_tiled = false;
  uint32_t banks = 0, pipes = 0, pipe_interleave_bytes = 0;
  uint32_t bits_per_element = 0, samples = 1;
  uint32_t tile_split_bytes = 0;   // the tile mode's TILE_SPLIT bytes (for the MSAA split)
};
struct DccInfo {
  uint64_t dcc_bytes = 0;
  uint64_t base_alignment = 0;     // banks * pipes * interleave
  bool levels_compressible = true;   // false when the size had to be rounded to pipes * interleave
  uint64_t fast_clear_bytes = 0;   // the fast-clearable part (the first split's share for split MSAA; 0: no DCC fast clear)
};
[[nodiscard]] Optional<DccInfo> dcc_info(const DccInput& input);
// Samples per tile split: TILE_SPLIT bytes / (bpp * 64 / 8); 0 when one sample is larger than the split.
uint32_t samples_per_split(uint32_t tile_split_bytes, uint32_t bits_per_element);

// MSAA DCC padding (HwlPadDimensions): for a DCC-compatible macro-tiled MSAA base level with more than one tile split, the pitch grows by
// `pitch_alignment` until pitch * height * bpp * samples_per_split / 8 is a multiple of pipes * interleave * 256. Returns the pitch
// unchanged when the rule does not apply; empty when no pitch within 2^20 pixels of growth satisfies it or an input is invalid.
struct DccPadInput {
  uint32_t pitch = 0, height = 0, pitch_alignment = 0;
  uint32_t bits_per_element = 0, samples = 1, samples_per_split = 0;
  uint32_t pipes = 0, pipe_interleave_bytes = 0;
  bool dcc_compatible = false, macro_tiled = false, base_level = false;
};
[[nodiscard]] Optional<uint32_t> dcc_padded_pitch(const DccPadInput& input);

// Fiji's dccPipeWorkaround: a base level that fell back to PRT_TILED_THIN1 and was marked DCC-unsupported gets a pitch alignment of at
// least 256 and DCC allowed again. Other chips, levels and modes are returned as given.
struct DccWorkaround {
  uint32_t pitch_alignment = 0;
  bool dcc_allowed = false;
};
DccWorkaround fiji_dcc_pipe_workaround(Chip chip, ArrayMode mode, bool base_level, bool dcc_allowed, uint32_t pitch_alignment);

// HwlComputeMaxMetaBaseAlignments: the GFX6/7 value times the largest bank count of the macro-tiled modes. Empty on overflow or 0 banks.
[[nodiscard]] Optional<uint64_t> meta_base_alignment(uint64_t gfx7_alignment, uint32_t largest_banks);
// The largest bank count among the macro-tile modes the table writes (`written` bit i: GB_MACROTILE_MODEi programmed).
uint32_t largest_bank_count(const uint32_t (&macro_modes)[16], uint16_t written);

// The texture-compatible metadata address (HwlComputeMetadataNibbleAddress) of the data at `data_address`, in nibbles.
enum class MetadataKind : uint8_t { Htile, Cmask };   // 32 / 4 metadata bits per block
struct NibbleInput {
  uint64_t data_address = 0, data_base = 0, metadata_base = 0;
  uint32_t bits_per_element = 0;     // 8 to 128, a power of two
  uint32_t samples_per_split = 0;    // 0 allowed (position 0)
  uint32_t pipe_interleave_bytes = 0, pipes = 0, banks = 0;   // powers of two
  MetadataKind kind = MetadataKind::Htile;
};
[[nodiscard]] Optional<uint64_t> metadata_nibble_address(const NibbleInput& input);

// 1D thin tiled surfaces of one sample and one slice (SouthernSeaIslands.md 9.8 and 9.9): 8 x 8 micro tiles in row order, the base
// aligned to the 256-byte pipe interleave. Pitch and height are aligned to 8, then the pitch grows by 8 until a slice is a multiple of
// 256 bytes.
struct Tiled1dLayout {
  uint32_t pitch = 0, height = 0;   // elements
  uint32_t bits_per_element = 0;
  uint64_t slice_bytes = 0;
};
inline constexpr uint32_t kTiledBaseAlignment = 256;
// Empty for a zero size, more than 2^14 elements a side, or an element size other than 8, 16, 32, 64 or 128 bits.
[[nodiscard]] Optional<Tiled1dLayout> tiled_1d_thin_layout(uint32_t width, uint32_t height, uint32_t bits_per_element);
// The element index (0 to 63) of (x, y) inside its 8 x 8 micro tile for a thin micro-tile type (9.9's table); empty for the thick type,
// a rotated 128-bit surface (not in the table) or an element size the table does not have.
[[nodiscard]] Optional<uint32_t> micro_tile_thin_index(MicroTileMode mode, uint32_t bits_per_element, uint32_t x, uint32_t y);
// The byte offset of element (x, y) from the surface base: ((y / 8) * (pitch / 8) + x / 8) * micro tile bytes + index * bpp / 8. Empty
// when (x, y) is outside the aligned surface or the micro-tile type has no thin index.
[[nodiscard]] Optional<uint64_t> tiled_1d_thin_offset(const Tiled1dLayout& layout, MicroTileMode mode, uint32_t x, uint32_t y);

// ---------------------------------------------------------------------------------------------------------------- 2D thin (9.8)

// One level and one slice of a 2D macro-tiled thin surface (SouthernSeaIslands.md 9.8, the GFX7 tile parameters): the macro-tile entry
// is the one macro_tile_mode_index() names (the hardware computes the same index from the tile mode, the element size and the samples,
// so the layout must use it), the pitch and height are aligned to the macro tile, the base to pipes * bank width * banks * bank height *
// tile bytes, and the surface holds pitch * height * bits * samples / 8 bytes (a tile split only reorders the samples inside it).
//
// 9.8 lets the address library raise the bank height (to 256 / (tile bytes * bank width)) and, for single-sample surfaces, the macro
// aspect (to 256 / (tile bytes * pipes * bank width)), and halve the bank width and then the bank height while tile bytes * bank width *
// bank height exceeds the memory row (depth of 64 or more bits skipping the bank-height step). The GPU reads the parameters from
// GB_MACROTILE_MODE and nowhere else, so a layout that one of those steps would change cannot be described to it: such a surface is
// refused (empty) rather than laid out differently from how the hardware addresses it.
struct Tiled2dInput {
  uint32_t width = 0, height = 0;   // pixels, 1 to 16384
  uint32_t bits_per_element = 0;    // 8 to 128, a power of two (an FMASK: its bits per pixel)
  uint32_t samples = 1;             // 1, 2, 4, 8 or 16 (an FMASK: 1)
  bool fmask = false;               // the macro index without the sample factor (9.8)
  uint32_t macro_bits = 0;          // FMASK: the GFX7 selection value the macro index is computed from (0: bits_per_element)
  bool depth = false;               // a depth surface (the bank-height reduction is skipped at 64 or more bits)
  uint32_t row_size_bytes = 0;      // GB_ADDR_CONFIG ROW_SIZE: 1024, 2048 or 4096
};
struct Tiled2dLayout {
  uint32_t pitch = 0, height = 0;   // pixels, multiples of the macro tile
  uint32_t macro_index = 0;         // GB_MACROTILE_MODE index
  uint32_t tile_bytes = 0;          // min(tile split, 64 * bits * samples / 8), at least 64
  uint32_t tile_split_bytes = 0;    // the split the entry gives this surface (clamped to the row)
  uint32_t pipes = 0;
  MacroTileMode macro{};
  MacroTileSize macro_size{};
  uint64_t base_alignment = 0;      // bytes
  uint64_t bytes = 0;
};
[[nodiscard]] Optional<Tiled2dLayout> tiled_2d_thin_layout(const TileMode& mode, const uint32_t (&macro_modes)[16], uint16_t macro_written,
                                                           const Tiled2dInput& input);

// The FMASK element of a multisampled colour surface (SouthernSeaIslands.md 9.10 step 1, the GFX6 table GFX7 and GFX8 inherit): bits per
// element and samples of the surface it is laid out as. Unresolved (what Mesa asks for) or resolved; samples 2, 4, 8 or 16, fragments 1,
// 2, 4 or 8 (8 only with 16 samples), equal counts only for 2, 4 and 8. Empty for a pair outside the table.
struct FmaskElement {
  uint32_t bits_per_element = 0, samples = 0;
  uint32_t bits_per_pixel() const { return bits_per_element * samples; }
};
[[nodiscard]] Optional<FmaskElement> fmask_element(uint32_t samples, uint32_t fragments, bool resolved);
// The GFX7 value the FMASK's macro-tile index is chosen by: log2(fragments), plus 1 when samples > fragments, 3 becoming 4, then
// max(8, bits * samples). Empty for a pair fmask_element refuses.
[[nodiscard]] Optional<uint32_t> fmask_macro_bits(uint32_t samples, uint32_t fragments);
// The FMASK surface (9.10 steps 2 and 3): the unresolved element laid out 2D thin with the FMASK tile mode (GFX7: index 14) at the colour
// surface's width and height, the macro index from fmask_macro_bits. `slice_tile_max` = pitch * height / 64 - 1 (CB_COLORn_FMASK_SLICE),
// `pitch_tile_max` = pitch / 8 - 1 (CB_COLORn_PITCH.FMASK_TILE_MAX).
struct FmaskLayout {
  Tiled2dLayout surface{};
  FmaskElement element{};
  uint32_t slice_tile_max = 0, pitch_tile_max = 0;
};
[[nodiscard]] Optional<FmaskLayout> fmask_layout(const TileMode& mode, const uint32_t (&macro_modes)[16], uint16_t macro_written,
                                                 uint32_t width, uint32_t height, uint32_t samples, uint32_t fragments, uint32_t row_size_bytes);

// CMASK of a colour surface (9.10): 4 bits per 8 x 8 tile; the surface's pitch and height aligned to 8 * cl_width and 8 * cl_height
// ((32, 16) for 2 pipes, (32, 32) for 4, (64, 32) for 8, (64, 64) for 16, by the chip's tile pipes); slice bytes = pitch * height / 128
// aligned to pipes * 256; base alignment max(256, pipes * 256); CB_COLORn_CMASK_SLICE.TILE_MAX = slice bytes / 128 - 1. Empty for another
// pipe count, a zero size, or a slice whose TILE_MAX does not fit its 14 bits.
struct CmaskLayout {
  uint32_t pitch = 0, height = 0;   // the aligned surface the CMASK covers
  uint64_t slice_bytes = 0;
  uint64_t base_alignment = 0;
  uint32_t slice_tile_max = 0;
};
[[nodiscard]] Optional<CmaskLayout> cmask_layout(uint32_t pitch, uint32_t height, uint32_t chip_pipes);

// The register codes of a macro-tile parameter (log2: 1, 2, 4, 8 -> 0 .. 3; banks 2, 4, 8, 16 -> 0 .. 3), as DB_DEPTH_INFO takes them.
uint32_t macro_field_code(uint32_t value);
uint32_t bank_count_code(uint32_t banks);

}  // namespace hardware::amd_polaris

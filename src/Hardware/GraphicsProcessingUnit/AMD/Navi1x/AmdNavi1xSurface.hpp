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

// Render targets, surface metadata and format modifiers of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.7 and 11.12): the CB_COLORn and
// DB_* register values of a bound colour or depth-stencil surface, the swizzle-mode codes and their kinds, the metadata block size of
// the address library (GetMetaBlkSize, the GFX10.1 form without RB+), and the 64-bit DRM format modifiers with the lists Mesa and the
// kernel's display planes offer.
//
// Pure functions; a request the registers cannot carry is refused and the output is left untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- 11.7 swizzle modes -----------------------------------------------------------------------------------------------------------------
namespace swizzle {
inline constexpr uint32_t kLinear = 0;
inline constexpr uint32_t k256bS = 1, k256bD = 2, k256bR = 3;
inline constexpr uint32_t k4kbZ = 4, k4kbS = 5, k4kbD = 6, k4kbR = 7;
inline constexpr uint32_t k64kbZ = 8, k64kbS = 9, k64kbD = 10, k64kbR = 11;
inline constexpr uint32_t k64kbZT = 16, k64kbST = 17, k64kbDT = 18, k64kbRT = 19;
inline constexpr uint32_t k4kbZX = 20, k4kbSX = 21, k4kbDX = 22, k4kbRX = 23;
inline constexpr uint32_t k64kbZX = 24, k64kbSX = 25, k64kbDX = 26, k64kbRX = 27;
}  // namespace swizzle
enum class SwizzleKind : uint8_t { kLinear, kStandard, kDisplay, kRender, kDepth };
struct SwizzleInfo {
  SwizzleKind kind;
  uint8_t block_log2;   // 0 (linear), 8, 12 or 16
  bool xor_mode;
};
// The kind and block of a swizzle-mode code, or absent for the reserved codes (12-15, above 27).
[[nodiscard]] Optional<SwizzleInfo> swizzle_info(uint32_t mode);

// --- 11.7 colour targets ------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kColorTargets = 8;
inline constexpr uint32_t kColorTargetStride = 0x3C;   // between CB_COLORn_BASE and CB_COLOR(n+1)_BASE
struct ColorTargetSetup {
  uint32_t index = 0;               // 0..7
  uint64_t address = 0;             // surface address + surface offset, 256-byte aligned
  uint32_t tile_swizzle = 0;        // ORed into the low bits of BASE (below the surface alignment)
  uint32_t first_layer = 0, last_layer = 0, mip_level = 0;
  uint32_t format = 0;              // ColorFormat
  uint32_t number_type = 0;         // SurfaceNumber
  uint32_t comp_swap = 0;           // SurfaceSwap
  uint32_t endian = 0;              // SurfaceEndian
  bool blend_clamp = false, blend_bypass = false;
  bool fmask = false;               // FMASK compression (COMPRESSION = 1)
  bool fast_clear = false;
  bool dcc = false;
  uint32_t samples_log2 = 0, fragments_log2 = 0;
  bool force_dst_alpha_1 = false;
  uint32_t width = 1, height = 1, levels = 1;
  uint32_t depth = 1;               // layers (or depth) as the surface gives it
  uint32_t resource_type = 1;       // ATTRIB3.RESOURCE_TYPE: the address library's dimension (0 1D, 1 2D, 2 3D)
  uint32_t color_sw_mode = 0, fmask_sw_mode = 0;
  bool dcc_pipe_aligned = false;
  // DCC_CONTROL.
  uint32_t dcc_max_compressed_block = 0;   // 0 64 B, 1 128 B, 2 256 B
  uint32_t dcc_min_compressed_block = 0;   // 0 32 B, 1 64 B
  bool dcc_independent_64b = false, dcc_independent_128b = false;
  uint64_t dcc_address = 0;         // surface + DCC offset
  uint64_t dcc_alignment = 256;     // the DCC alignment: the tile swizzle is limited to it
  uint64_t cmask_address = 0;
  uint64_t fmask_address = 0;
  uint32_t fmask_tile_swizzle = 0;
};
using ColorTargetRegisters = RegisterList<14>;
// The 11.7 rows for target `index`: BASE, BASE_EXT, VIEW, INFO, ATTRIB, ATTRIB2, ATTRIB3, DCC_CONTROL, and the DCC, CMASK and FMASK bases
// with their _EXT registers.
[[nodiscard]] bool color_target_registers(const ColorTargetSetup& setup, ColorTargetRegisters* out);
// CB_COLORn_<register>: the register of target n for a CB_COLOR0 register (the base array or the GFX10 extension arrays).
[[nodiscard]] Optional<uint32_t> color_register(uint32_t color0_register, uint32_t index);

// --- 11.7 depth-stencil -------------------------------------------------------------------------------------------------------------
struct DepthTargetSetup {
  uint64_t address = 0;             // depth, 256-byte aligned
  uint64_t stencil_address = 0;     // surface + stencil offset
  uint32_t first_layer = 0, last_layer = 0, mip_level = 0;   // layers 0..8191 (11 + 2 bits)
  bool z_read_only = false, stencil_read_only = false;
  uint32_t z_format = 0;            // ZFormat
  bool stencil = false;             // STENCIL_8 present
  uint32_t samples_log2 = 0;
  uint32_t sw_mode = 0, stencil_sw_mode = 0;
  uint32_t levels = 1;
  uint32_t width = 1, height = 1;
  bool htile = false;
  bool htile_stencil = true;        // HTILE also carries stencil
  bool allow_expclear = false;
  uint64_t htile_address = 0;       // surface + HTILE offset
  uint32_t pipes_log2 = 0;          // log2 of GB_ADDR_CONFIG pipes, for the HTILE alignment
};
using DepthTargetRegisters = RegisterList<16>;
// The 11.7 depth rows. Refused: HTILE on a mipmapped surface with stencil (section 16), an HTILE base below its alignment
// (max(meta block, 1 << (p + 11))), layers above 13 bits.
[[nodiscard]] bool depth_target_registers(const DepthTargetSetup& setup, DepthTargetRegisters* out);

// --- 11.12 metadata block size ----------------------------------------------------------------------------------------------------
enum class MetaKind : uint8_t { kColor, kDepthStencil, kFmask };   // DCC, HTILE, CMASK
struct MetaBlockInput {
  MetaKind kind = MetaKind::kColor;
  uint32_t sw_mode = swizzle::k64kbRX;
  uint32_t element_log2 = 2;        // bytes per element, log2 (0..4)
  uint32_t samples_log2 = 0;        // 0..3
  bool pipe_aligned = true;
  uint32_t pipes_log2 = 0;          // GB_ADDR_CONFIG.NUM_PIPES (effective pipes 1 << NUM_PIPES on GFX10.1)
  uint32_t max_frags_log2 = 0;      // GB_ADDR_CONFIG.MAX_COMPRESSED_FRAGS
  bool thick = false;               // a 3D surface in a thick mode
};
struct MetaBlock {
  uint32_t size_log2 = 0;           // M: the metadata block is 1 << M bytes
  uint32_t width = 0, height = 0, depth = 1;   // pixels it covers
};
[[nodiscard]] bool meta_block(const MetaBlockInput& input, MetaBlock* out);
// The HTILE base alignment of 11.12: max(meta block size, 1 << (p + 11)) bytes.
[[nodiscard]] Optional<uint64_t> htile_alignment(const MetaBlockInput& input);

// --- 11.12 format modifiers ---------------------------------------------------------------------------------------------------------
inline constexpr uint64_t kModifierLinear = 0;
inline constexpr uint64_t kModifierVendorAmd = uint64_t{0x02} << 56;
namespace tile_version {
inline constexpr uint32_t kGfx9 = 1, kGfx10 = 2, kGfx10Rbplus = 3, kGfx11 = 4, kGfx12 = 5;
}
struct Modifier {
  uint32_t tile_version = 0, tile = 0;
  bool dcc = false, dcc_retile = false, dcc_pipe_align = false, dcc_independent_64b = false, dcc_independent_128b = false;
  uint32_t dcc_max_compressed_block = 0;
  bool dcc_constant_encode = false;
  uint32_t pipe_xor_bits = 0, bank_xor_bits = 0, packers = 0, rb = 0, pipe = 0;
};
// The 64-bit value (vendor AMD); refused when a field does not fit.
[[nodiscard]] Optional<uint64_t> encode_modifier(const Modifier& modifier);
// The fields of an AMD modifier, or absent for another vendor or reserved bits set.
[[nodiscard]] Optional<Modifier> decode_modifier(uint64_t value);
// PIPE_XOR_BITS = min(log2 pipes, block log2 - 8).
uint32_t pipe_xor_bits(uint32_t pipes_log2, uint32_t block_log2);
// Whether a modifier is valid for a GFX10.1 surface: version 1 for the non-XOR modes, 2 for XOR modes, no RB+ fields, DCC only with 64 KiB
// R_X; without DCC the modes 5, 6, 9, 10, 17, 18, 21, 22, 25, 26, 27 (Mesa's rule).
bool modifier_supported(uint64_t value, uint32_t pipes_log2);

struct FormatTraits {
  uint32_t bits_per_pixel = 32;
  bool compressed = false, depth_stencil = false;
  bool single_plane = true;
};
inline constexpr uint32_t kMaxModifiers = 8;
struct ModifierList {
  uint64_t values[kMaxModifiers] = {};
  uint32_t count = 0;
  bool contains(uint64_t value) const;
};
// Mesa's list for a GFX10.1 colour format, best first (ac_get_supported_modifiers): 64 KiB R_X with DCC (constant encode, pipe-aligned,
// independent 128 B, 128 B blocks; single-plane formats on a graphics-capable device), 64 KiB R_X, 4 KiB D_X, 64 KiB D v1 (not at 32 bpp),
// 64 KiB S v1, linear; compressed, depth-stencil and formats wider than 64 bits get linear only.
ModifierList mesa_modifiers(const FormatTraits& format, uint32_t pipes_log2, bool graphics_capable);
// The display planes' list for GC 10.1: 64 KiB R_X with DCC (constant encode, independent 64 B, 64 B blocks), the same with DCC_RETILE,
// 64 KiB R_X, 64 KiB S_X, 64 KiB D v1 (64-bit formats only), 64 KiB S v1, then linear (11.7: displayable linear surfaces).
ModifierList display_modifiers(const FormatTraits& format, uint32_t pipes_log2);

}  // namespace hardware::amd_navi1x

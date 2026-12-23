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

// GFX11 surfaces (docs/Hardware/AMD/Navi3x.md 11.3 and Navi3x.Swizzle.md): the swizzle modes and where each is allowed, block extents,
// the in-block address equations of every mode per pipe / packer configuration (generated into AmdNavi3xSwizzleTables.hpp), the
// per-surface pipe/bank XOR, the full element address, the DCC key and HTILE equations, the DCC control rules, and the DRM format
// modifiers offered, encoded, decoded and accepted for import. Pure functions of their arguments: nothing touches the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x::surface {

// The 5-bit SW_MODE values valid on GFX11 (11.3); 1, 3, 4, 7, 8, 11 to 16, 19, 20 and 23 are not.
enum class SwizzleMode : uint8_t {
  kLinear = 0,
  k256B_D = 2,
  k4KB_S = 5,
  k4KB_D = 6,
  k64KB_S = 9,
  k64KB_D = 10,
  k64KB_S_T = 17,
  k64KB_D_T = 18,
  k4KB_S_X = 21,
  k4KB_D_X = 22,
  k64KB_Z_X = 24,
  k64KB_S_X = 25,
  k64KB_D_X = 26,
  k64KB_R_X = 27,
  k256KB_Z_X = 28,
  k256KB_S_X = 29,
  k256KB_D_X = 30,
  k256KB_R_X = 31,
};
enum class ResourceType : uint8_t { k1D, k2D, k3D };

// What a surface is used for, for mode_allowed().
enum SurfaceUse : uint32_t {
  kUseDepthStencil = 1u << 0,   // needs a Z_X mode
  kUseDcc = 1u << 1,            // needs an R_X mode
  kUsePrt = 1u << 2,            // partially resident: 4 KiB or 64 KiB without _X
};

// The mode for a raw SW_MODE value, absent for a value GFX11 does not have.
[[nodiscard]] Optional<SwizzleMode> swizzle_mode(uint32_t raw);
const char* swizzle_mode_name(SwizzleMode mode);
// log2 of the block bytes (8, 12, 16, 18), 0 for LINEAR.
uint32_t block_log2(SwizzleMode mode);
// The pipe/bank XOR modes (_X and the PRT _T modes): their equation row depends on the pipe configuration.
bool is_xor_mode(SwizzleMode mode);
// The 11.3 "valid for" column: the resource types the mode serves, depth only in Z_X modes, DCC only in R_X modes, PRT only in
// 4 KiB / 64 KiB modes without _X.
bool mode_allowed(SwizzleMode mode, ResourceType type, uint32_t uses);
// A 3D resource in an S mode or in 64KB_D_X is laid out thick (blocks of several slices); everything else is thin.
bool is_thick(SwizzleMode mode, ResourceType type);

// The pipe and packer counts of GB_ADDR_CONFIG (log2; pipes up to 64, packers up to 32).
struct PipeConfig {
  uint32_t pipes_log2 = 0;
  uint32_t packers_log2 = 0;
};

// Block extent in elements (11.3). Absent for LINEAR, a bad element size (log2 above 4), a sample count above 8, MSAA in a mode
// other than Z_X / R_X, or a thick layout with samples.
struct BlockExtent {
  uint32_t width_log2 = 0, height_log2 = 0, depth_log2 = 0;
};
[[nodiscard]] Optional<BlockExtent> block_extent(SwizzleMode mode, ResourceType type, uint32_t elem_log2, uint32_t samples_log2);

// One in-block address equation: each offset bit is the parity of its mask and the coordinates (Navi3x.Swizzle.md).
class AddressEquation {
 public:
  AddressEquation() = default;
  AddressEquation(ArrayView<const uint16_t> bits) : bits_(bits) {}
  uint32_t bits() const { return static_cast<uint32_t>(bits_.size()); }
  // The offset for the coordinates (x, y in elements, z the slice, s the sample); only the low 16 bits of x, y, z and 8 of s count.
  uint64_t evaluate(uint32_t x, uint32_t y, uint32_t z, uint32_t s) const;
  // The coordinate mask of offset bit `bit` (x in bits 0..15, y 16..31, z 32..47, s 48..55), 0 for a constant bit.
  uint64_t mask(uint32_t bit) const;

 private:
  ArrayView<const uint16_t> bits_;
};

// The row of a swizzle table: elem_log2 for the non-XOR modes, color_base + elem_log2 for the XOR modes. Absent when the configuration
// is not one the tables have (the row's label must name the same pipes, packers and element size).
[[nodiscard]] Optional<uint32_t> swizzle_row(SwizzleMode mode, uint32_t elem_log2, PipeConfig config);
// The equation of a mode for a resource, element size, sample count and configuration; absent where block_extent() or swizzle_row()
// is absent.
[[nodiscard]] Optional<AddressEquation> swizzle_equation(SwizzleMode mode, ResourceType type, uint32_t elem_log2, uint32_t samples_log2,
                                                         PipeConfig config);
// The per-surface XOR term: (pipe_bank_xor & (pipe_mask | bank_mask)) << 8, masked to the block; 0 for the non-XOR modes.
uint64_t pipe_bank_xor_term(SwizzleMode mode, uint32_t pipe_bank_xor, PipeConfig config);

struct Surface {
  SwizzleMode mode = SwizzleMode::kLinear;
  ResourceType type = ResourceType::k2D;
  uint32_t elem_log2 = 0;       // bytes per element (compressed block for BC formats)
  uint32_t samples_log2 = 0;
  PipeConfig config;
  uint32_t pipe_bank_xor = 0;   // the tile swizzle
};
// One mip level as the surface layout placed it (the mip chain and tail placement are the layout's, not this function's).
struct LevelLayout {
  uint64_t level_offset = 0;    // bytes from the surface base to the level (to its block of the tail)
  uint64_t slice_size = 0;      // bytes of one slice of the whole mip chain (thick: of one block row of slices, i.e. x depth)
  uint32_t pitch = 0;           // elements per row; a multiple of the block width
  uint32_t height = 0;          // rows of the level (0: not checked)
  bool in_tail = false;
  uint32_t tail_x = 0, tail_y = 0, tail_z = 0;   // the level's origin inside the tail block
};
// The byte address (from the surface base) of element (x, y, slice, sample), Navi3x.Swizzle.md "Full address". Absent on a bad
// surface, a coordinate outside the pitch / height, MSAA with a mip tail, or an overflow.
[[nodiscard]] Optional<uint64_t> element_address(const Surface& surface, const LevelLayout& level, uint32_t x, uint32_t y, uint32_t slice,
                                                 uint32_t sample);

// --- DCC and HTILE metadata equations ---------------------------------------------------------------------------------------------
// The DCC index row (11.3: 64KB_R_X and 256KB_R_X only); absent for another mode or a configuration without a row.
[[nodiscard]] Optional<uint32_t> dcc_row(SwizzleMode mode, uint32_t elem_log2, bool pipe_aligned, PipeConfig config);
[[nodiscard]] Optional<AddressEquation> dcc_equation(SwizzleMode mode, uint32_t elem_log2, bool pipe_aligned, PipeConfig config);
struct DccKeyPlace {
  uint32_t slice = 0;
  uint64_t slice_size = 0;          // bytes of DCC per slice
  uint64_t block_index = 0;         // the metadata block that holds the element
  uint32_t meta_block_log2 = 0;     // log2 of the metadata block bytes (at most 20)
  uint32_t pipe_xor_bits = 0;       // the surface's tile swizzle
};
// The byte address (from the DCC base) of the key of element (x, y): slice x slice_size + block_index x meta block +
// ((nibble offset >> 1) ^ pipe_xor), pipe_xor = ((pipe_xor_bits & (pipes - 1)) << 8) & block mask. Absent on a bad argument or overflow.
[[nodiscard]] Optional<uint64_t> dcc_key_address(SwizzleMode mode, uint32_t elem_log2, bool pipe_aligned, PipeConfig config,
                                                 const DccKeyPlace& place, uint32_t x, uint32_t y);
// The HTILE row (htile_base + log2 samples for pipe-aligned HTILE, the sample count's row otherwise) and its equation.
[[nodiscard]] Optional<uint32_t> htile_row(uint32_t samples_log2, bool pipe_aligned, PipeConfig config);
[[nodiscard]] Optional<AddressEquation> htile_equation(uint32_t samples_log2, bool pipe_aligned, PipeConfig config);
// The byte offset of the HTILE word of pixel (x, y) of slice z inside its metadata block (nibble offset >> 1).
[[nodiscard]] Optional<uint64_t> htile_offset(uint32_t samples_log2, bool pipe_aligned, PipeConfig config, uint32_t x, uint32_t y, uint32_t z);

// --- DCC control (11.3) ------------------------------------------------------------------------------------------------------------
enum class DccBlock : uint8_t { k64B = 0, k128B = 1, k256B = 2 };
struct DccSettings {
  bool independent_64b = false;
  bool independent_128b = true;
  DccBlock max_compressed = DccBlock::k128B;
};
// One of the settings shaders and SDMA can write compressed on the chip (the "DCC image stores" table).
bool dcc_image_store_allowed(const ChipInfo& chip, const DccSettings& settings);
// The minimum compressed block in bytes: 32 on discrete chips and Strix Halo, 64 on the other APUs (the DRAM request size).
uint32_t min_compressed_block_bytes(const ChipInfo& chip);
// CB_COLORn_FDCC_CONTROL: the fixed and per-surface fields, DISABLE_CONSTANT_ENCODE_REG and FDCC_ENABLE when DCC is on, and from Phoenix 2
// on the fragment override (MAX_COMP_FRAGS 1 for 4 or more samples).
uint32_t cb_fdcc_control(const ChipInfo& chip, const DccSettings& settings, bool dcc_enabled, uint32_t samples_log2);

// --- DRM format modifiers (11.3) ---------------------------------------------------------------------------------------------------
inline constexpr uint64_t kModifierLinear = 0;
inline constexpr uint64_t kModifierVendorAmd = uint64_t{0x02} << 56;
inline constexpr uint32_t kTileVersionGfx9 = 1, kTileVersionGfx11 = 4;
struct Modifier {
  uint32_t tile_version = kTileVersionGfx11;
  SwizzleMode tile = SwizzleMode::kLinear;
  bool dcc = false, dcc_retile = false, dcc_pipe_align = false;
  DccSettings dcc_settings;          // with dcc only
  uint32_t pipe_xor_bits = 0;        // 3 bits
  uint32_t packers_log2 = 0;         // 3 bits
};
uint64_t encode_modifier(const Modifier& modifier);
// Decodes an AMD modifier (vendor 0x02) of tile version 1 or 4; LINEAR decodes to tile 0. Absent for another vendor, version, an
// invalid tile or reserved DCC block value, or set bits outside the GFX11 fields.
[[nodiscard]] Optional<Modifier> decode_modifier(uint64_t value);
// PIPE_XOR_BITS = min(log2 pipes, log2 block - 8).
uint32_t modifier_pipe_xor_bits(SwizzleMode mode, PipeConfig config);
// The modifiers offered for a single-plane colour format, best first. Returns how many were written (up to the room in `out`); the
// full list is at most kMaxModifiers.
inline constexpr uint32_t kMaxModifiers = 13;
uint32_t supported_modifiers(const ChipInfo& chip, PipeConfig config, ArrayView<uint64_t> out);
// Whether a modifier may be imported: LINEAR; without DCC modes 6, 10, 18, 22, 26, 27, 30, 31; with DCC 27 and 31 for single-plane
// formats only. Tile version 4, or 1 for the non-XOR modes 6 and 10.
bool modifier_importable(uint64_t value, bool single_plane);

}  // namespace hardware::amd_navi3x::surface

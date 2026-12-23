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

// Image layouts of Turing and later (docs/Hardware/Nvidia/TuringAndLater.md 9.8, 9.4, 12): GOB byte arrangement, block-linear
// addressing, NVK's block-size choice, mip levels, layers and image size, multisample layouts, linear pitch, the kernel tile mode, DRM
// format modifiers and the Blackwell scanout rule, and the PTE kind rules (kind per depth/stencil format, the uncompressed fallback,
// Turing COMPTAGLINE, the GA102 post-L2-compression page rule). Pure functions of their arguments: no hardware is touched here.
//
// Units: x and widths of the layout code are in bytes, y and heights in rows of elements, z and depths in slices. An "element" is a
// texel, or a compression block for block-compressed formats.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

inline constexpr uint32_t kGobBytes = 512;
inline constexpr uint32_t kGobWidthBytes = 64;
inline constexpr uint32_t kGobHeightRows = 8;

// 9.8 "GOBs". FermiZS and BlackwellZ24 have no published byte arrangement (19): the CPU cannot address them.
enum class NvTuringGobType : uint8_t { TuringColor2D, FermiZS, Blackwell8Bit, Blackwell16Bit, BlackwellZ24 };

// The depth/stencil classes of 9.4 that choose the PTE kind (and on Blackwell the GOB type). The format table maps every format onto one:
//   Z16        Z16_UNORM
//   Z24S8      X8Z24_UNORM, S8X24_UINT, S8_UINT_Z24_UNORM            (depth low, stencil high)
//   S8Z24      X24S8_UINT, Z24X8_UNORM, Z24_UNORM_S8_UINT            (depth high, stencil low)
//   ZF32X24S8  X32_S8X24_UINT, Z32_FLOAT_S8X24_UINT
//   Z32F       Z32_FLOAT
//   S8         S8_UINT
enum class NvTuringZsClass : uint8_t { None, Z16, Z24S8, S8Z24, ZF32X24S8, Z32F, S8 };

// The GOB type of an image. `blackwell`: the 3D class is BLACKWELL_A or later. On Blackwell the document names the GOB type only for
// colour images (by element size) and for 24-bit depth; the other depth and stencil formats take the colour rule by element size there
// (a decision recorded in the status file).
[[nodiscard]] NvTuringGobType nv_turing_gob_type(bool blackwell, uint32_t element_bytes, NvTuringZsClass zs);

// Byte offset of byte (x, y) inside a GOB, 0 <= x < 64, 0 <= y < 8. Empty for FermiZS and BlackwellZ24 and for x or y out of range.
[[nodiscard]] Optional<uint32_t> nv_turing_gob_offset(NvTuringGobType type, uint32_t x, uint32_t y);

// The length of the contiguous runs of a GOB row: 16 bytes, 8 for Blackwell8Bit.
[[nodiscard]] uint32_t nv_turing_gob_run_bytes(NvTuringGobType type);

// A block-linear block shape, as log2 of its size in GOBs.
struct NvTuringTiling {
  bool block_linear = false;
  uint8_t x_log2 = 0, y_log2 = 0, z_log2 = 0;
  uint32_t width_bytes() const { return kGobWidthBytes << x_log2; }
  uint32_t height_rows() const { return kGobHeightRows << y_log2; }
  uint32_t depth() const { return 1u << z_log2; }
  uint64_t block_bytes() const { return uint64_t{kGobBytes} << (x_log2 + y_log2 + z_log2); }
  bool operator==(const NvTuringTiling&) const = default;
};

// The block-linear offset of byte x of row y of slice z of a level with row pitch `pitch_bytes` (a multiple of the block width) and
// `height_rows` padded to the block height. Empty for a GOB type without a byte arrangement or for arguments out of range.
[[nodiscard]] Optional<uint64_t> nv_turing_block_linear_offset(const NvTuringTiling& tiling, NvTuringGobType type, uint64_t pitch_bytes,
                                                              uint32_t height_rows, uint64_t x, uint32_t y, uint32_t z);

// Where slice z of a level starts (NIL's z-slice offset, 9.8).
[[nodiscard]] uint64_t nv_turing_z_slice_offset(const NvTuringTiling& tiling, uint64_t pitch_bytes, uint32_t height_rows, uint32_t z);

enum class NvTuringImageDim : uint8_t { D1, D2, D3 };

// Inputs of NVK's block-size choice (9.8 "Choosing the block size").
struct NvTuringTilingRequest {
  NvTuringImageDim dim = NvTuringImageDim::D2;
  uint32_t height_pixels = 1;          // for step 1
  uint32_t depth = 1;                  // for step 1 (3D)
  uint64_t level0_width_bytes = 0;     // the level 0 extent for step 3 (width in bytes, height in rows, depth)
  uint32_t level0_height_rows = 1;
  uint32_t level0_depth = 1;
  bool view_as_2d_slices = false;      // step 2
  bool video = false;                  // step 4
  uint64_t max_block_bytes = 0;        // step 5 (0: no limit)
};
[[nodiscard]] NvTuringTiling nv_turing_choose_tiling(const NvTuringTilingRequest& request);

// Step 3 alone: clamp a tiling to a level's extent (also what the hardware does per mip level).
[[nodiscard]] NvTuringTiling nv_turing_clamp_tiling(const NvTuringTiling& tiling, uint64_t width_bytes, uint32_t height_rows, uint32_t depth);

// The sparse block shapes of 9.8 for an element size of 1, 2, 4, 8 or 16 bytes: one 64 KiB block. Empty for another element size.
[[nodiscard]] Optional<NvTuringTiling> nv_turing_sparse_tiling(NvTuringImageDim dim, uint32_t element_bytes);

// 9.8 "Mip levels, layers and size" for one image.
inline constexpr uint32_t kMaxMipLevels = 16;

struct NvTuringImageDesc {
  NvTuringImageDim dim = NvTuringImageDim::D2;
  uint32_t width = 1, height = 1, depth = 1;    // in pixels (depth in slices for 3D)
  uint32_t layers = 1;
  uint32_t levels = 1;
  uint32_t samples = 1;                         // 1, 2, 4, 8 or 16
  uint32_t element_bytes = 4;                   // bytes per element (texel or compression block)
  uint32_t block_width = 1, block_height = 1;   // pixels per element (4 x 4 for BC formats, ASTC footprints)
  bool linear = false;                          // a pitch-linear image (one level, one layer, one sample, 2D)
  bool sparse = false;
  bool view_as_2d_slices = false;
  bool video = false;
  uint64_t explicit_row_pitch = 0;              // 0: computed
  uint64_t max_block_bytes = 0;
};

struct NvTuringLevel {
  uint64_t offset = 0;          // from the start of a layer
  uint64_t row_pitch = 0;       // bytes (the padded width)
  uint32_t width_elements = 0, height_rows = 0, depth = 0;   // the unpadded extent in elements / rows / slices
  uint32_t padded_rows = 0, padded_depth = 0;
  uint64_t size = 0;            // padded size of the level
  NvTuringTiling tiling;        // the level's clamped tiling
};

struct NvTuringImageLayout {
  NvTuringTiling tiling;        // the image's tiling (level 0 before clamping is applied per level)
  uint32_t level_count = 0;
  NvTuringLevel levels[kMaxMipLevels];
  uint32_t mip_tail_first_level = 0;   // sparse only: the first level whose clamped tiling differs; 0 otherwise (9.8 step 1)
  uint64_t layer_stride = 0;
  uint64_t size = 0;
  uint64_t alignment = 0;
  uint32_t sample_width = 1, sample_height = 1;   // pixels each pixel becomes (9.8 step 4)
  uint32_t tile_mode() const { return (uint32_t{tiling.y_log2} << 4) | (uint32_t{tiling.z_log2} << 8); }   // step 5
};

enum class NvTuringLayoutError : uint8_t { None, BadArgument, TooManyLevels, BadSamples, BadPitch, Overflow };
[[nodiscard]] NvTuringLayoutError nv_turing_image_layout(const NvTuringImageDesc& desc, NvTuringImageLayout* out);

// Multisample layouts (9.8 step 4). Direct3D layouts for 2 and 8 samples (what NVK uses), plain for 4; plain 2x1 and 4x2 also exist.
enum class NvTuringSampleLayout : uint8_t { Plain, Direct3D };
struct NvTuringSampleGrid {
  uint8_t width, height;
};
[[nodiscard]] Optional<NvTuringSampleGrid> nv_turing_sample_grid(uint32_t samples);
// The position of sample s inside a pixel's grid. Empty for 16 samples (no source gives the 4x4 arrangement, 19) or bad arguments.
[[nodiscard]] Optional<NvTuringSampleGrid> nv_turing_sample_position(uint32_t samples, NvTuringSampleLayout layout, uint32_t sample);

// Pitch of a linear image (9.8): the width in bytes rounded up to 128 bytes; an explicit pitch must be a multiple of 32 and at least
// the width. Empty for an explicit pitch that breaks the rule.
[[nodiscard]] Optional<uint64_t> nv_turing_linear_pitch(uint64_t width_bytes, uint64_t explicit_pitch);

// DRM format modifiers (9.8).
inline constexpr uint64_t kDrmModLinear = 0;
inline constexpr uint64_t kDrmModInvalid = 0x00ffffffffffffffull;
enum class NvTuringSectorLayout : uint8_t { TegraK1 = 0, Desktop = 1, Blackwell8Bpp = 2, Blackwell16Bpp = 3 };
enum class NvTuringCompression : uint8_t { None = 0, Rop3dOne = 1, Rop3dTwo = 2, CdeHorizontal = 3, CdeVertical = 4 };
enum class NvTuringGobKindVersion : uint8_t { Fermi = 0, G80 = 1, Turing = 2 };
struct NvTuringModifier {
  NvTuringSectorLayout sector_layout = NvTuringSectorLayout::Desktop;
  NvTuringCompression compression = NvTuringCompression::None;
  NvTuringGobKindVersion gob_kind_version = NvTuringGobKindVersion::Turing;
  uint8_t pte_kind = 0x06;
  uint8_t y_log2 = 0;
  bool operator==(const NvTuringModifier&) const = default;
};
[[nodiscard]] uint64_t nv_turing_modifier_encode(const NvTuringModifier& modifier);
// Decodes a block-linear modifier; empty for linear, "invalid", another vendor or a modifier that breaks a must-be-zero rule.
[[nodiscard]] Optional<NvTuringModifier> nv_turing_modifier_decode(uint64_t modifier);

// The scanout modifiers of a plane format (12): Turing to Ada GOB version 2 desktop layout, Blackwell by bytes per pixel (1 for
// 4 bytes or more, 2 for 1 byte, 3 for 2 bytes); kind GENERIC_MEMORY; block heights 0 to 5; plus linear. A 3-byte format on Blackwell
// gets linear only. Returns how many modifiers were written to `out` (at most 7).
[[nodiscard]] uint32_t nv_turing_scanout_modifiers(bool blackwell, uint32_t bytes_per_pixel, ArrayView<uint64_t> out);
// Whether a modifier may be used for a scanout plane of that pixel size.
[[nodiscard]] bool nv_turing_scanout_modifier_ok(bool blackwell, uint32_t bytes_per_pixel, uint64_t modifier);

// PTE kinds (9.4).
// NVK's kind for an image: `zs` from the format, `compressed` asks for the compressible kind, `blackwell` (BLACKWELL_A 3D class and
// later) uses generic memory for every format.
[[nodiscard]] uint8_t nv_turing_image_kind(NvTuringZsClass zs, bool compressed, bool blackwell);
// The nouveau TU102 table: the kind used when compression is not available. Kinds above 0xf answer INVALID (7).
[[nodiscard]] uint8_t nv_turing_uncompressed_kind(uint8_t kind);
[[nodiscard]] bool nv_turing_kind_compressible(uint8_t kind);
// The kind a mapping may carry: SMSKED_MESSAGE and kinds above 0xf are refused (INVALID); a compressible kind without GSP-RM (tags
// not initialised) falls back to its uncompressed kind (16).
[[nodiscard]] uint8_t nv_turing_mapping_kind(uint8_t kind, bool gsp_rm);
// The _DISABLE_PLC kind of a compressible kind (GENERIC_MEMORY_COMPRESSIBLE -> _DISABLE_PLC); other kinds unchanged.
[[nodiscard]] uint8_t nv_turing_disable_plc_kind(uint8_t kind);
// Turing (chipset below 0x170) COMPTAGLINE of a VRAM page at physical address pa: 1 + (pa >> 16); empty from GA100 on.
[[nodiscard]] Optional<uint32_t> nv_turing_comptagline(uint16_t chipset, uint64_t physical);
// GA102-class rule (RM bug 3046774): whether a page must not use post-L2 compression, for the L2 slice count. `page_bytes` is 64 KiB or
// 2 MiB; other slice counts never exclude.
[[nodiscard]] bool nv_turing_page_excluded_from_plc(uint32_t l2_slices, uint64_t physical, uint64_t page_bytes);

// CPU copies between a linear buffer and a block-linear level (2D or one slice of 3D): row `rows` rows of `width_bytes` each, from
// (x, y) of the level. False if the GOB type has no byte arrangement or the region does not lie inside either view.
struct NvTuringTiledSurface {
  NvTuringTiling tiling;
  NvTuringGobType gob = NvTuringGobType::TuringColor2D;
  uint64_t pitch_bytes = 0;     // row pitch of the level (multiple of the block width)
  uint32_t height_rows = 0;     // padded to the block height
  uint32_t depth = 1;           // padded to the block depth
};
[[nodiscard]] bool nv_turing_tile(const NvTuringTiledSurface& surface, ByteView tiled, ConstByteView linear, uint64_t linear_pitch,
                                  uint64_t x, uint32_t y, uint32_t z, uint64_t width_bytes, uint32_t rows);
[[nodiscard]] bool nv_turing_untile(const NvTuringTiledSurface& surface, ConstByteView tiled, ByteView linear, uint64_t linear_pitch,
                                    uint64_t x, uint32_t y, uint32_t z, uint64_t width_bytes, uint32_t rows);

}  // namespace hardware::nv_turing

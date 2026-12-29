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

// Format translation of an R600/R700 (docs/Hardware/AMD/R600R700.md section 11.14 and the Formats companion). Two layers:
//
//   - the tables of the companion (AmdR600Formats.inc, generated): for each of the 282 API formats Mesa knows, its channel layout and
//     swizzle, and the codes it takes as a sampled texture, a colour buffer, a depth buffer and a vertex or buffer-texture element;
//   - the rules of 11.14 as functions of a format description (channels in memory order, swizzle, sRGB, block layout), so that a
//     driver can derive the codes of a format of its own: data format, COMP_SWAP, NUMBER_TYPE, blend and export bits, signedness,
//     number format, the view-swizzle composition and the constant-only switch, the depth-texture views and the big-endian swaps.
//
// The host test checks that the rules give exactly the companion's codes for every row. Everything here is pure: no hardware, no
// allocation; the register words are returned with the fields the format decides, the caller adds the rest (sizes, addresses).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_r600 {

// One channel of a format in memory order (the companion's "Channels" column).
enum class AmdR600ChannelKind : uint8_t { Unused, Unorm, Snorm, Uint, Sint, Uscaled, Sscaled, Float, Fixed };
struct AmdR600Channel {
  AmdR600ChannelKind kind = AmdR600ChannelKind::Unused;
  uint8_t bits = 0;
};
// Plain channels, or a 4 x 4 block-compressed layout (DXT1/3/5 = BC1-BC3, RGTC1/LATC1 = BC4, RGTC2/LATC2 = BC5).
enum class AmdR600FormatLayout : uint8_t { Plain, Bc1, Bc2, Bc3, Bc4, Bc5 };

// Swizzle selects as the hardware codes them (DST_SEL, SEL_X..W): channel X..W = 0..3, constant 0 = 4, constant 1 = 5; 7 = absent.
inline constexpr uint8_t kSelX = 0, kSelY = 1, kSelZ = 2, kSelW = 3, kSel0 = 4, kSel1 = 5, kSelNone = 7;

// A format description: what the rules of 11.14 take.
struct AmdR600FormatRow {
  const char* name;           // Mesa's name without PIPE_FORMAT_
  AmdR600FormatLayout layout;
  uint8_t channel_count;      // 0 for the block-compressed layouts
  AmdR600Channel channels[4];
  uint8_t swizzle[4];         // which memory channel supplies R, G, B, A
  bool srgb;
  bool depth_stencil;         // a depth and/or stencil format (Z*, S8*, X24S8, X32_S8X24, X8Z24)
};

inline constexpr uint32_t kFormatCount = 282;   // checked by generate_tables.py
using AmdR600FormatId = uint16_t;

enum class AmdR600Msaa : uint8_t { No, Yes, R7xxOnly, NotApplicable };

struct AmdR600TextureRow {
  AmdR600FormatId format;
  uint8_t data_format;   // SQ_TEX_RESOURCE_WORD1.DATA_FORMAT
  uint8_t comp_signed;   // FORMAT_COMP_X..W = 1: bit 0 for X ... bit 3 for W
  uint8_t num_format;    // 0 NORM, 1 INT
  bool degamma;
  uint8_t dst_sel[4];
};
struct AmdR600ColourRow {
  AmdR600FormatId format;
  uint8_t format_code;   // CB_COLORn_INFO.FORMAT
  uint8_t comp_swap;
  uint8_t number_type;
  bool blend_clamp;
  bool blend_bypass;
  bool export_norm_r6xx;
  bool export_norm_r7xx;
  bool blendable;
  AmdR600Msaa msaa;
};
struct AmdR600DepthRow {
  AmdR600FormatId format;
  uint8_t code;          // DB_DEPTH_INFO.FORMAT
};
struct AmdR600VertexRow {
  AmdR600FormatId format;
  uint8_t data_format;
  uint8_t num_format;    // 0 NORM, 1 INT, 2 SCALED
  bool comp_signed;
  uint8_t dst_sel[4];
  bool vertex;
  bool buffer_texture;
};

// --- The companion's tables --------------------------------------------------------------------------------------------------
[[nodiscard]] bool find_format(StringView name, AmdR600FormatId* out);
const AmdR600FormatRow& format_row(AmdR600FormatId id);   // id < kFormatCount (bounds-checked: an id past the end gives row 0)
[[nodiscard]] bool texture_row(AmdR600FormatId id, AmdR600TextureRow* out);
[[nodiscard]] bool colour_row(AmdR600FormatId id, AmdR600ColourRow* out);
[[nodiscard]] bool depth_row(AmdR600FormatId id, AmdR600DepthRow* out);
[[nodiscard]] bool vertex_row(AmdR600FormatId id, AmdR600VertexRow* out);
uint32_t texture_row_count();
uint32_t colour_row_count();
uint32_t depth_row_count();
uint32_t vertex_row_count();
[[nodiscard]] bool texture_row_at(uint32_t index, AmdR600TextureRow* out);
[[nodiscard]] bool colour_row_at(uint32_t index, AmdR600ColourRow* out);
[[nodiscard]] bool depth_row_at(uint32_t index, AmdR600DepthRow* out);
[[nodiscard]] bool vertex_row_at(uint32_t index, AmdR600VertexRow* out);

// --- Register words a format decides -----------------------------------------------------------------------------------------
// A sampled texture: DATA_FORMAT for word 1 and the format fields of word 4 (FORMAT_COMP_X..W, NUM_FORMAT_ALL, FORCE_DEGAMMA,
// DST_SEL_X..W; ENDIAN_SWAP 0, REQUEST_SIZE and BASE_LEVEL left to the caller), after composing the API view swizzle (rule 5) and
// applying the constant-only switch (rule 6). False when the format cannot be sampled.
struct AmdR600TextureFormat {
  uint32_t word1 = 0;    // DATA_FORMAT only
  uint32_t word4 = 0;
  uint8_t data_format = 0;
};
inline constexpr uint8_t kIdentitySwizzle[4] = {kSelX, kSelY, kSelZ, kSelW};
[[nodiscard]] bool texture_format(AmdR600FormatId id, const uint8_t view_swizzle[4], AmdR600TextureFormat* out);

// What of a depth/stencil format a texture view reads (11.14 depth-texture table).
enum class AmdR600DepthAspect : uint8_t { Depth, Stencil };
[[nodiscard]] bool depth_texture_format(AmdR600FormatId id, AmdR600DepthAspect aspect, AmdR600TextureFormat* out);

// A colour buffer: the CB_COLORn_INFO bits the format decides (ENDIAN 0, FORMAT, NUMBER_TYPE, COMP_SWAP, BLEND_CLAMP,
// BLEND_BYPASS, SIMPLE_FLOAT = 1, SOURCE_FORMAT = EXPORT_NORM where the generation allows it), with the use limits.
struct AmdR600ColourFormat {
  uint32_t info = 0;
  bool export_norm = false;       // 16-bit shader export (DB_SHADER_CONTROL.DUAL_EXPORT_ENABLE allowed)
  bool blendable = false;
  bool msaa = false;              // may be a 2-, 4- or 8-sample colour buffer on this generation
  bool alpha_test_bypass = false; // UINT/SINT: SX_ALPHA_TEST_CONTROL.ALPHA_TEST_BYPASS when bound as colour buffer 0
  bool integer = false;
};
[[nodiscard]] bool colour_format(AmdR600FormatId id, AmdR600Generation generation, AmdR600ColourFormat* out);

// A depth buffer: DB_DEPTH_INFO.FORMAT and what the format holds.
struct AmdR600DepthFormat {
  uint8_t code = 0;
  bool has_stencil = false;
  bool is_float = false;
  uint8_t depth_bits = 0;   // 16, 24 or 32 (polygon offset scaling, 11.5)
};
[[nodiscard]] bool depth_format(AmdR600FormatId id, AmdR600DepthFormat* out);

// A vertex element (fetch instruction, SQ_VTX_WORD1 fields) or a buffer texture (resource word 2 fields).
struct AmdR600VertexFormat {
  uint8_t data_format = 0;
  uint8_t num_format = 0;
  bool comp_signed = false;
  uint8_t dst_sel[4] = {0, 0, 0, 0};
  uint8_t fetch_bytes = 0;        // bytes the fetch covers (MEGA_FETCH_COUNT + 1)
  uint8_t element_bytes = 0;      // bytes of the element in memory
  uint32_t vtx_word1 = 0;         // SQ_VTX_WORD1: DST_SEL_X..W, DATA_FORMAT, NUM_FORMAT_ALL, FORMAT_COMP_ALL
  uint32_t resource_word2 = 0;    // SQ_VTX_CONSTANT_WORD2: DATA_FORMAT, NUM_FORMAT_ALL, FORMAT_COMP_ALL
};
[[nodiscard]] bool vertex_format(AmdR600FormatId id, AmdR600VertexFormat* out);
[[nodiscard]] bool buffer_texture_format(AmdR600FormatId id, AmdR600VertexFormat* out);

// --- The rules of 11.14 over a description -----------------------------------------------------------------------------------
enum class AmdR600FormatUse : uint8_t { Texture, Colour, Vertex };
// Rule 1 of each use: the data-format / colour FORMAT code of the channel layout (0 = none for that use).
uint8_t derive_data_format(const AmdR600FormatRow& row, AmdR600FormatUse use);
// Colour rules 2 to 5.
uint8_t derive_comp_swap(const AmdR600FormatRow& row);          // 0xFF when the swizzle fits no column of the table
uint8_t derive_number_type(const AmdR600FormatRow& row);
bool derive_blend_clamp(const AmdR600FormatRow& row);
bool derive_blend_bypass(const AmdR600FormatRow& row);
bool derive_export_norm(const AmdR600FormatRow& row, AmdR600Generation generation);
// Texture rules 2 to 4 and the depth table.
uint8_t derive_texture_comp_signed(const AmdR600FormatRow& row);
uint8_t derive_texture_num_format(const AmdR600FormatRow& row);
void derive_texture_dst_sel(const AmdR600FormatRow& row, uint8_t out[4]);
// Vertex rules 2 and 3.
uint8_t derive_vertex_num_format(const AmdR600FormatRow& row);
bool derive_vertex_comp_signed(const AmdR600FormatRow& row);
void derive_vertex_dst_sel(const AmdR600FormatRow& row, uint8_t out[4]);
// Rule 5: result component i = format select at the position the view names (constants kept).
void compose_swizzle(const uint8_t format_sel[4], const uint8_t view[4], uint8_t out[4]);
// Rule 6: the data format to use when the composed swizzle selects only constants.
uint8_t constant_only_data_format(uint8_t data_format);
// Big-endian hosts: ENDIAN / ENDIAN_SWAP of a colour or texture data-format code (0 none, 1 8-in-16, 2 8-in-32, 3 8-in-64), and of a
// vertex fetch by channel width.
uint8_t big_endian_swap(uint8_t data_format);
uint8_t big_endian_vertex_swap(uint32_t channel_bits);
// Bytes of one element of a data-format code (BC: bytes per 4 x 4 block); 0 for a code with no whole-byte element.
uint32_t data_format_bytes(uint8_t data_format);

}  // namespace hardware::amd_r600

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

// Texture headers (TIC) and samplers (TSC) of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 11.4 and the Fermi layouts of
// NVC0Fermi.TextureHeaders.md, generated into NvKeplerTextureHeaders.hpp without the two word-3 bits Kepler reserves):
//
//   - nvk_tic_entry: a block-linear 2D (or 2D array) texture as a version-2 header (TEXHEAD4 bit 31, the form Mesa writes for
//     block-linear textures on Fermi, NVC0Fermi.TextureHeaders.md): component sizes and data types, the swizzle, the 40-bit address,
//     the GOB block height (9.8), width, height, depth and the highest mip level, the view's level range in word 7, sRGB conversion,
//     normalized coordinates and the border taken from the sampler; the quality bits (LOD_ANISO_QUALITY, LOD_ISO_QUALITY high,
//     LOD_ANISO_QUALITY2, SECTOR_PROMOTION PROMOTE_TO_2_V, the anisotropic spread functions TWO and ONE) are the values the document
//     reports Mesa's Fermi path writing for every block-linear texture.
//   - nvk_tsc_entry: the address modes, depth comparison, anisotropy, the three filters, the LOD bias and clamps (signed and unsigned
//     fixed point with 8 fraction bits) and the border colour (float bits, and its sRGB bytes as the caller encoded them).
//   - nvk_texture_handle: the bindless handle the shader backend reads (texture header index in bits 19:0, sampler index in 31:20).
//
// Every value is checked against its field before anything is written; the entry is untouched on failure. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTextureHeaders.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerTicWords = 8;
inline constexpr uint32_t kNvKeplerTscWords = 8;
inline constexpr uint32_t kNvKeplerTicBytes = kNvKeplerTicWords * 4;
inline constexpr uint32_t kNvKeplerTscBytes = kNvKeplerTscWords * 4;
inline constexpr uint32_t kNvKeplerMaxTicIndex = (1u << 20) - 1;   // the handle's 20-bit header index
inline constexpr uint32_t kNvKeplerMaxTscIndex = (1u << 12) - 1;   // the handle's 12-bit sampler index

struct NvKeplerTicEntry {
  uint32_t words[kNvKeplerTicWords] = {};
};
struct NvKeplerTscEntry {
  uint32_t words[kNvKeplerTscWords] = {};
};

struct NvKeplerTextureView {
  uint64_t address = 0;               // GPU VA of level 0, 512-byte aligned (one GOB), below 2^40
  uint32_t components = 0;            // TEXHEAD0 COMPONENT_SIZES
  uint32_t data_type[4] = {2, 2, 2, 2};   // R, G, B, A data types (NUM_UNORM)
  uint32_t source[4] = {2, 3, 4, 5};  // X, Y, Z, W sources (IN_R, IN_G, IN_B, IN_A)
  bool array = false;                 // TWO_D_ARRAY (depth = layers) instead of TWO_D
  uint32_t width = 1, height = 1, depth = 1;   // pixels (width 30 bits, height 16 bits, depth 12 bits)
  uint32_t block_height = 0;          // log2 GOBs (0 .. 5)
  uint32_t levels = 1;                // mip levels in memory (MAX_MIP_LEVEL = levels - 1, at most 15)
  uint32_t first_level = 0, last_level = 0;   // the view's level range (word 7)
  bool srgb = false;
  bool normalized = true;
  bool depth_texture = false;         // TEXHEAD4 DEPTH_TEXTURE (a depth format read for comparison)
};

struct NvKeplerSamplerState {
  uint32_t address[3] = {0, 0, 0};    // U, V, P: WRAP 0 ... MIRROR_ONCE_CLAMP_OGL 7
  bool compare = false;
  uint32_t compare_func = 0;          // ZC_NEVER 0 .. ZC_ALWAYS 7
  uint32_t max_anisotropy = 0;        // ANISO_1_TO_1 0 .. ANISO_16_TO_1 7
  uint32_t mag_filter = 1;            // MAG_POINT 1, MAG_LINEAR 2
  uint32_t min_filter = 1;            // MIN_POINT 1, MIN_LINEAR 2, MIN_ANISO 3
  uint32_t mip_filter = 1;            // MIP_NONE 1, MIP_POINT 2, MIP_LINEAR 3
  int32_t lod_bias = 0;               // 4.8 fixed point, signed (13 bits)
  uint32_t min_lod = 0, max_lod = 0;  // 4.8 fixed point, unsigned (12 bits)
  uint32_t border[4] = {0, 0, 0, 0};  // float bits R, G, B, A
  uint32_t srgb_border[3] = {0, 0, 0};   // the border's R, G, B as sRGB-encoded bytes (read for sRGB textures)
  bool srgb = false;                  // TEXSAMP0 S_R_G_B_CONVERSION
};

[[nodiscard]] NvKeplerStatus nvk_tic_entry(const NvKeplerTextureView& view, NvKeplerTicEntry* out);
[[nodiscard]] NvKeplerStatus nvk_tsc_entry(const NvKeplerSamplerState& sampler, NvKeplerTscEntry* out);
// The bindless handle of header `tic` and sampler `tsc`. False above the handle's fields.
[[nodiscard]] bool nvk_texture_handle(uint32_t tic, uint32_t tsc, uint32_t* out);

}  // namespace hardware::nv_kepler

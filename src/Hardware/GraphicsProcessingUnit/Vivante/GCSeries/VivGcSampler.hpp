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

// Texture samplers of the GC cores (GCSeries.md section 11 "Textures"), all three generations:
//
//   TE           HALTI < 1: 12 samplers (8 fragment, vertex from 8; GC400 none), TE_SAMPLER_* states, 14 LOD addresses each.
//   NTE          HALTI 1-4: 32 samplers (16 + 16, vertex from 16), NTE_SAMPLER_* states with BASELOD.
//   Descriptors  HALTI5: a 256-byte descriptor in memory per texture view (built here into a word buffer the caller places 64-byte
//                aligned), and per hardware slot NTE_DESCRIPTOR_ADDR / TX_CTRL / SAMP_* states, then NTE_DESCRIPTOR_INVALIDATE.
//
// A sampler object (filters, wraps, LOD range and bias, anisotropy, compare, border) and a texture view (format, target, size, levels,
// layout, swizzle) are compiled together into the words of one slot: the shared field rules of section 11 (ROUND_UV, the 5.5 / 8.8 fixed
// point sizes and LODs, the GC3000 MAX >= 1 rule, non-power-of-two clamping, the depth-compare NEAREST rule before HALTI2, which layouts a
// sampler can read) are applied in compile_sampler_slot / build_descriptor. Floats are IEEE-754 bit patterns (VivGcFloat.hpp): the kernels
// have no floating-point registers, so every log2 and conversion here is integer arithmetic. Pure functions: safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcTileStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

// --- Fixed point without an FPU.
// round(log2(value) x 2^frac_bits) for value >= 1 (0 gives 0); frac_bits <= 8.
uint32_t log2_fixed(uint32_t value, uint32_t frac_bits);
// A float in 5.5 fixed point as the LOD and bias fields take it: 511 at or above 15.953125, 512 (-16) below -16, else round(f x 32) in
// 10-bit two's complement. NaN gives 0.
uint32_t float_to_fixp55(uint32_t f);
// The same in 8.8 (16 bits): 32767 at or above 127.99609375, 32768 (-128) below -128, else round(f x 256).
uint32_t float_to_fixp88(uint32_t f);

enum class TexWrap : uint8_t { Repeat = 0, MirroredRepeat = 1, ClampToEdge = 2, ClampToBorder = 3 };
enum class TexFilter : uint8_t { None = 0, Nearest = 1, Linear = 2, Anisotropic = 3 };
enum class TexTarget : uint8_t { Tex1D, Tex2D, Tex3D, Cube, Tex1DArray, Tex2DArray };

struct VivGcSamplerState {
  TexWrap wrap_s = TexWrap::Repeat, wrap_t = TexWrap::Repeat, wrap_r = TexWrap::Repeat;
  TexFilter min = TexFilter::Nearest, mag = TexFilter::Nearest;
  TexFilter mip = TexFilter::None;           // None: no mipmapping (the base level only)
  uint32_t max_anisotropy = 1;               // 1..16
  uint32_t lod_bias = 0;                     // float bits
  uint32_t min_lod = 0, max_lod = 0x447A0000;   // float bits (default 1000.0)
  bool compare = false;
  uint32_t compare_func = 0;                 // TEXTURE_COMPARE_FUNC_* (reg::kTextureCompareFunc*)
  bool seamless_cube_map = false;
  uint32_t border[4] = {0, 0, 0, 0};         // R, G, B, A as float bits (descriptors only)
};

inline constexpr uint32_t kTeMaxLevels = 14;
inline constexpr uint32_t kDescriptorLevels = 16;

struct VivGcTextureView {
  uint32_t format = 0;                       // index into kFormats
  TexTarget target = TexTarget::Tex2D;
  uint32_t width = 1, height = 1;            // of level 0 (sample-scaled for MSAA textures)
  uint32_t depth = 1;                        // 3D depth or array layers
  uint32_t level_count = 1;                  // levels of the resource
  uint32_t first_level = 0, last_level = 0;  // the view's range
  Tiling tiling = Tiling::Linear;
  Halign halign = Halign::Four;
  uint32_t level_address[kDescriptorLevels] = {};
  uint32_t stride = 0;                       // level 0 row stride (linear layouts)
  uint32_t layer_stride = 0;                 // level 0 layer stride (descriptors: SLICE)
  uint32_t samples = 1;
  uint8_t swizzle[4] = {0, 1, 2, 3};         // TEXTURE_SWIZZLE_*: 0..3 channels, 4 zero, 5 one
  bool srgb = false;
  bool pure_integer = false;                 // INT_FILTER
  uint8_t signed_int_bits = 0;               // 8 or 16 for signed integer formats (descriptor CONFIG2)
  bool stencil = false;                      // a stencil view of a depth/stencil format (descriptor DEPTH_STENCIL_MODE)
  bool depth_format = false;                 // a depth format (descriptor border colour)
  bool depth16 = false;                      // Z16 (border depth precision)
  // Tile status read by the sampler (TEXTURE_TILED_READ cores, level 0 only).
  bool ts = false;
  uint32_t ts_address = 0;
  uint64_t ts_clear_value = 0;
  bool ts_compressed = false;
  uint32_t ts_compression_format = 0;
  bool ts_bpp64 = false;
  TsMode ts_mode = TsMode::Mode128B;
};

enum class SamplerStatus : uint8_t {
  Done,
  BadFormat,      // not a texture format on this core (or a YUV format)
  BadLayout,      // a layout this core's sampler cannot read (convert it with the RS or BLT first)
  BadSize,        // zero or beyond the fields
  BadLevels,      // the level range does not fit the resource or the address table
  BadSlot,        // a slot beyond the generation's samplers
  BadArgument,    // a field value out of its range (anisotropy, compare function, swizzle, sample count)
};
const char* sampler_status_name(SamplerStatus status);

// Whether this core's sampler reads the layout: YUV formats never; compressed formats linear only; super-tiled with SUPERTILED_TEXTURE;
// linear with LINEAR_TEXTURE_SUPPORT; tiled with TEXTURE_HALIGN or HALIGN_FOUR; the split layouts with TEXTURE_HALIGN.
bool sampler_reads_layout(const VivGc3dCaps& caps, uint32_t format, Tiling tiling, Halign halign);

// The words of one TE / NTE slot.
struct VivGcSamplerWords {
  uint32_t config0 = 0, size = 0, log_size = 0, lod_config = 0, config_3d = 0, config1 = 0, astc0 = 0, baselod = 0;
  uint32_t linear_stride = 0;
  uint32_t lod_address[kTeMaxLevels] = {};
  uint32_t lod_count = 0;                    // LOD addresses written (the resource's levels)
  bool ts = false;                           // TS_SAMPLER_* states for this slot
  uint32_t ts_config = 0, ts_status_base = 0, ts_clear_value = 0, ts_clear_value2 = 0, ts_surface_base = 0;
};
[[nodiscard]] SamplerStatus compile_sampler_slot(const VivGc3dCaps& caps, const VivGcSamplerState& sampler, const VivGcTextureView& view,
                                                 VivGcSamplerWords* out);

struct VivGcSamplerSlot {
  uint32_t slot = 0;                         // hardware sampler index (fragment from 0, vertex from 8 / 16)
  bool active = false;                       // false: CONFIG0 = 0 disables the slot
  VivGcSamplerWords words;
};
// The fragment and vertex sampler counts of the generation (TE: 8 + 4, none for vertex on GC400; NTE: 16 + 16) and the first vertex slot.
uint32_t sampler_slot_count(const VivGc3dCaps& caps);
uint32_t vertex_sampler_base(const VivGc3dCaps& caps);
// The TE (HALTI < 1) or NTE (HALTI 1-4) states of each slot: CONFIG0, SIZE, LOG_SIZE, LOD_CONFIG, 3D_CONFIG, CONFIG1, ASTC0 (on
// TEXTURE_ASTC cores), BASELOD (NTE), LINEAR_STRIDE (level 0), the LOD addresses, and TS_SAMPLER_* for slots below 8 with TS. Refused:
// HALTI5 (descriptors), a slot beyond the generation, a vertex slot on a core without vertex samplers, TS without TEXTURE_TILED_READ or on
// slot 8 or above.
[[nodiscard]] bool emit_sampler_slots(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcSamplerSlot> slots);

// --- HALTI5 descriptors.
inline constexpr uint32_t kDescriptorWords = 64;   // 256 bytes
inline constexpr uint32_t kDescriptorAlign = 64;
// Fills the 64 words of a view's descriptor (section 11's layout; the sampler supplies CONFIG1.SEAMLESS_CUBE_MAP and the border colour).
[[nodiscard]] SamplerStatus build_descriptor(const VivGc3dCaps& caps, const VivGcSamplerState& sampler, const VivGcTextureView& view,
                                             ArrayView<uint32_t> descriptor);

struct VivGcDescriptorSlot {
  uint32_t slot = 0;                         // 0..127 (pixel samplers from PS_SAMPLER_BASE, vertex from VS_SAMPLER_BASE)
  uint32_t descriptor_address = 0;           // 64-byte aligned
  VivGcSamplerState sampler;
  VivGcTextureView view;                     // for the per-slot sampler bits (sRGB, integer filter, stencil, TS)
};
// The sampler words of a slot: SAMP_CTRL0 (UNK21 set), SAMP_CTRL1 (UNK1 | SRGB), LOD_MINMAX and LOD_BIAS in 8.8, ANISOTROPY.
struct VivGcDescriptorSampWords {
  uint32_t tx_ctrl = 0, ctrl0 = 0, ctrl1 = 0, lod_minmax = 0, lod_bias = 0, anisotropy = 0;
};
[[nodiscard]] SamplerStatus compile_descriptor_slot(const VivGc3dCaps& caps, const VivGcDescriptorSlot& slot, VivGcDescriptorSampWords* out);
// Per slot NTE_DESCRIPTOR_ADDR, TX_CTRL (TS_ENABLE, TS_MODE, TS_INDEX = slot, COMPRESSION, 128B_TILE for 128B), SAMP_CTRL0/1,
// LOD_MINMAX, LOD_BIAS, ANISOTROPY, then NTE_DESCRIPTOR_INVALIDATE = UNK29 | IDX(slot). Refused: a core before HALTI5, a slot beyond 127,
// a misaligned descriptor address, a slot whose words do not compile.
[[nodiscard]] bool emit_descriptor_slots(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcDescriptorSlot> slots);
// PS_SAMPLER_BASE and VS_SAMPLER_BASE: pixel samplers from 0, vertex from 0x20 unless the allocation is unified (then from the pixel count).
[[nodiscard]] bool emit_sampler_bases(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t pixel_samplers);

}  // namespace hardware::viv_gc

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

// The A8xx descriptors (docs/Hardware/Qualcomm/AdrenoA8xx.md section 11 "Descriptors" and the Descriptors companion, whose field table
// AdrenoA8xxDescriptorFields.hpp is generated from):
//
//   set_field() / get_field()   one field of a descriptor, checked against its flavour, its documented right shift (the low bits must be zero)
//                               and its width; 64-bit addresses over two dwords
//   build_sampler()             the 4-dword sampler
//   build_texture()             the 16-dword single-plane texture (base in dwords 0/1 shifted by 6, type and depth in dword 1, width, height and
//                               samples in dword 2, format, swap and the new A8xx swizzle in dword 3, tile mode, FLAG, TILE_ALL, SRGB and the flag
//                               base in dwords 4/5, line offset in bits and minimum line offset and mips in dword 6, the array slice offsets in
//                               dword 7, flag array pitch and LOGW/LOGH in dword 8, the minimum LOD clamp in dword 9)
//   build_multi_plane()         YUV: U plane base in dwords 4/5, V plane base in dwords 8/9 (0 for two planes), UV pitch, the 0.25 chroma offsets
//   build_buffer()              texel and storage buffers: a byte address, NUM_ELEMENTS a full dword, STRUCTSIZETEXELS in dword 1
//   storage_from_texture()      a storage image: the texture descriptor with dwords 1 and 3 replaced (storage type, depth, format)
//   build_ubo()                 the unchanged A6xx UBO descriptor
//
// Values with fractions (LOD, chroma offsets) are passed as the fixed-point integers the hardware stores: the AArch64 kernel has no floating
// point. Every builder returns the first field that did not fit; the words are then incomplete and must not be used.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDescriptorFields.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a8xx {

enum class DescStatus : uint8_t {
  Ok,
  Short,          // the view has fewer dwords than the field needs
  NotInFlavour,   // the field does not exist in the descriptor flavour being built
  Misaligned,     // a value whose low `shr` bits are not zero (a base not 64-byte aligned, a slice offset not 4 KiB aligned)
  OutOfRange,     // the value does not fit the field
};
const char* desc_status_name(DescStatus status);

// `flavour`: the flavour being built (kSinglePlane, ...), which the field must exist in; 0 does not check.
[[nodiscard]] DescStatus set_field(ArrayView<uint32_t> words, const desc::DescField& field, uint64_t value, uint8_t flavour = 0);
// The value as the caller passed it to set_field (shifted back left by `shr`). 0 when the view is too short.
uint64_t get_field(ArrayView<const uint32_t> words, const desc::DescField& field);

// Section 11: the A8xx swizzle enumeration (dword 3 SWIZ_X..W).
enum class TexSwizzle : uint8_t { Identity = 0, Zero = 1, One = 2, X = 3, Y = 4, Z = 5, W = 6 };
struct Swizzle {
  TexSwizzle x = TexSwizzle::X, y = TexSwizzle::Y, z = TexSwizzle::Z, w = TexSwizzle::W;
};

struct SamplerDesc {
  bool mip_filter_linear_near = false, mipmapping_disabled = false;
  uint32_t mag = 0, min = 0;               // a6xx_tex_filter
  uint32_t wrap_s = 0, wrap_t = 0, wrap_r = 0;   // a6xx_tex_clamp
  bool msaa_box_filtering = false;
  int32_t lod_bias = 0;                    // signed fixed point, 8 fraction bits (13-bit field)
  uint32_t aniso = 0;
  uint32_t max_lod = 0, min_lod = 0;       // unsigned fixed point, 8 fraction bits (12-bit fields)
  uint32_t reduction = 0, compare = 0;
  bool chroma_linear = false, cube_seamless_off = false, unnormalized = false;
  bool fast_border = false;
  uint32_t fast_border_color = 0;
  uint32_t border_color_offset = 0;        // BCOLOR (bits 31:7)
};
[[nodiscard]] DescStatus build_sampler(const SamplerDesc& in, uint32_t (&out)[desc::samp::kDwords]);

struct TextureDesc {
  uint64_t base = 0;                       // 64-byte aligned
  uint32_t type = 0;                       // a6xx_tex_type
  uint32_t depth = 1;
  uint32_t width = 1, height = 1;
  uint32_t samples = 0;                    // a3xx_msaa_samples (log2)
  uint32_t format = 0, swap = 0;
  Swizzle swizzle{};
  uint32_t tile_mode = 0;
  bool srgb = false, tile_all = false, mutable_format = false, all_samples_center = false;
  uint64_t flag_base = 0;                  // non-zero: FLAG set and the flag (UBWC metadata) base, 64-byte aligned
  uint32_t flag_pitch = 0;                 // bytes, 64-byte aligned
  uint32_t flag_array_pitch = 0;           // bytes, 4 KiB aligned
  uint32_t flag_logw = 0, flag_logh = 0;
  uint32_t pitch = 0;                      // bytes per row: TEX_LINE_OFFSET = pitch * 8
  uint32_t pitch_align_log2 = 6;           // MIN_LINE_OFFSET = pitchalign - 6
  uint32_t mip_levels = 0;                 // MIPLVLS
  uint32_t array_slice_offset = 0;         // bytes, 4 KiB aligned
  uint32_t min_array_slice_offset = 0;     // bytes, 4 KiB aligned (3D)
  uint32_t min_lod_clamp = 0;              // unsigned fixed point, 8 fraction bits
};
[[nodiscard]] DescStatus build_texture(const TextureDesc& in, uint32_t (&out)[desc::memobj::kDwords]);

struct MultiPlaneDesc {
  uint64_t base_y = 0, base_u = 0, base_v = 0;   // 64-byte aligned; base_v 0 for two-plane formats
  uint32_t type = 0, width = 1, height = 1, format = 0, swap = 0;
  Swizzle swizzle{};
  uint32_t tile_mode = 0;
  bool srgb = false;
  uint32_t pitch = 0, pitch_align_log2 = 6;
  uint32_t uv_pitch = 0;                   // bytes, 64-byte aligned
  uint32_t uv_offset_h = 1, uv_offset_v = 1;   // fixed point with 2 fraction bits: 1 = 0.25 (section 11)
};
[[nodiscard]] DescStatus build_multi_plane(const MultiPlaneDesc& in, uint32_t (&out)[desc::memobj::kDwords]);

struct BufferDesc {
  uint64_t address = 0;                    // a byte address (no texel offset field on A8xx)
  uint32_t elements = 0;                   // NUM_ELEMENTS (a full dword)
  uint32_t struct_size_texels = 0;
  uint32_t type = 0, format = 0, swap = 0;
  Swizzle swizzle{};
};
[[nodiscard]] DescStatus build_buffer(const BufferDesc& in, uint32_t (&out)[desc::memobj::kDwords]);

// Section 11: copy `texture` and replace dword 1 (BASE_HI kept, the storage type and depth) and dword 3 (the storage format, no swap, identity
// swizzle).
[[nodiscard]] DescStatus storage_from_texture(const uint32_t (&texture)[desc::memobj::kDwords], uint32_t type, uint32_t depth, uint32_t format,
                                              uint32_t (&out)[desc::memobj::kDwords]);

// `size`: the SIZE field (bits 31:17) as user space computes it for the A6xx layout.
[[nodiscard]] DescStatus build_ubo(uint64_t address, uint32_t size, uint32_t (&out)[desc::ubo::kDwords]);

}  // namespace hardware::adreno_a8xx

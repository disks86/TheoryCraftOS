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

// Shader-visible descriptors of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.11; field layouts in AdrenoA6xx.CpAndDescriptors.md,
// generated as AdrenoA6xxDescriptorFields.hpp): texture / image descriptors (16 dwords) of a SurfaceLayout or of planar YUV, texel and storage
// buffer descriptors with the optional size emulation, samplers (4 dwords) and UBO descriptors (2 dwords).
//
// Values are integers throughout (the AArch64 kernel has no floating point): LOD values are fixed point with 8 fraction bits, as the fields.
// Each builder writes the whole descriptor (unused dwords zero) or nothing, and refuses a value a field cannot hold.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr uint32_t kTextureDescriptorDwords = 16, kSamplerDescriptorDwords = 4, kUboDescriptorDwords = 2;
inline constexpr uint64_t kGpuAddressLimit = uint64_t{1} << 49;   // BASE_HI is 17 bits

// a6xx_tex_type.
enum class TextureType : uint8_t { Tex1D = 0, Tex2D = 1, Cube = 2, Tex3D = 3, Buffer = 4 };
// a6xx_tex_swiz.
inline constexpr uint8_t kSwizX = 0, kSwizY = 1, kSwizZ = 2, kSwizW = 3, kSwizZero = 4, kSwizOne = 5;

enum class DescriptorError : uint8_t {
  None,
  BadView,        // levels / layers outside the surface, a type the surface cannot be, a view format of another block size, a bad swizzle
  Unsupported,    // the format cannot be sampled on this part, a UBWC planar texture
  Misaligned,     // a base address the descriptor cannot express (64-byte aligned pixels, 32-byte metadata), or above 2^49
  TooLarge,       // a value wider than its field
  ShortBuffer,    // the output view is smaller than the descriptor
};

struct TextureView {
  const SurfaceLayout* layout = nullptr;
  uint64_t iova = 0;               // GPU address of the surface start
  ApiFormat format = ApiFormat::R8G8B8A8_UNORM;   // the view format (same block size as the surface's)
  TextureType type = TextureType::Tex2D;
  uint32_t base_level = 0, level_count = 1;
  uint32_t base_layer = 0, layer_count = 1;       // cube: a multiple of 6
  uint8_t swizzle[4] = {kSwizX, kSwizY, kSwizZ, kSwizW};
  bool mutable_format = false;     // the image was created mutable (MUTABLEEN on TILE6_3 levels, the table's swap kept)
  bool depth_as_color = false;     // D24S8 viewed as colour (Formats.md section 2)
  uint16_t min_lod_clamp = 0;      // absolute, 4.8 fixed point; stored relative to the base level
};
[[nodiscard]] DescriptorError texture_descriptor(const tables::DeviceProperties& device, const TextureView& view, ArrayView<uint32_t> out);

// Planar YUV (DESC_MULTI_PLANE): planes at `iova + layout.plane_offset[i]`; PLANE_PITCH is plane 1's pitch, BASE_U plane 1, BASE_V plane 2.
struct PlanarTextureView {
  const PlanarLayout* layout = nullptr;
  uint64_t iova = 0;
  ApiFormat format = ApiFormat::NV12;
  uint32_t base_level = 0, level_count = 1;
  uint8_t swizzle[4] = {kSwizX, kSwizY, kSwizZ, kSwizW};
  bool chroma_midpoint_x = false, chroma_midpoint_y = false;
  uint16_t min_lod_clamp = 0;
};
[[nodiscard]] DescriptorError planar_texture_descriptor(const tables::DeviceProperties& device, const PlanarTextureView& view,
                                                        ArrayView<uint32_t> out);

// Texel and storage buffers (DESC_BUFFER). 11.11: base aligned down to 64 bytes with STARTOFFSETTEXELS = misalignment / element size; for an
// element size that does not divide the misalignment the base moves down 64 bytes at a time (at most twice) until it does.
enum class BufferRange : uint8_t {
  None,
  SizeEmulation,     // E = byte size << 6 in dwords 7-8 (FLAG_LO / FLAG_HI), the unaligned address in dwords 11-12, WIDTH 1 when empty
  TexelEmulation,    // E = (elements | offset_in_texels << 30) << 6 in dwords 7-8
};
struct BufferView {
  ApiFormat format = ApiFormat::R32_UINT;
  uint64_t iova = 0;
  uint64_t size_bytes = 0;
  uint32_t struct_size_texels = 0;
  uint8_t swizzle[4] = {kSwizX, kSwizY, kSwizZ, kSwizW};
  BufferRange range = BufferRange::None;
};
[[nodiscard]] DescriptorError buffer_descriptor(const tables::DeviceProperties& device, const BufferView& view, ArrayView<uint32_t> out);

// a6xx_tex_filter, a6xx_tex_clamp, a6xx_reduction_mode, a6xx_fast_border_color, adreno_compare_func values.
inline constexpr uint8_t kFilterNearest = 0, kFilterLinear = 1, kFilterAniso = 2, kFilterCubic = 3;
inline constexpr uint8_t kWrapRepeat = 0, kWrapClampToEdge = 1, kWrapMirrorRepeat = 2, kWrapClampToBorder = 3, kWrapMirrorClamp = 4;
struct Sampler {
  uint8_t mag_filter = kFilterNearest, min_filter = kFilterNearest;
  bool mip_linear_near = false, mip_linear_far = false;   // MIPFILTER_LINEAR_NEAR / _FAR
  uint8_t wrap_s = kWrapRepeat, wrap_t = kWrapRepeat, wrap_r = kWrapRepeat;
  uint8_t max_anisotropy = 1;      // 1, 2, 4, 8 or 16
  int16_t lod_bias = 0;            // signed, 8 fraction bits (-16.0 to 15.996)
  uint16_t min_lod = 0, max_lod = 0xfff;   // 4.8 fixed point
  bool clamp_enable = false;
  uint8_t compare_func = 0;        // adreno_compare_func (0: FUNC_NEVER)
  bool cube_seamless_off = false;
  bool unnormalized = false;
  uint8_t reduction = 0;           // a6xx_reduction_mode
  bool fast_border_enable = false;
  uint8_t fast_border = 0;         // a6xx_fast_border_color
  bool chroma_linear = false;
  uint32_t border_color = 0;       // the BCOLOR field value (25 bits)
};
[[nodiscard]] DescriptorError sampler_descriptor(const Sampler& sampler, ArrayView<uint32_t> out);

// UBO: SIZE counts 16-byte vec4s (the size is rounded up).
[[nodiscard]] DescriptorError ubo_descriptor(uint64_t iova, uint64_t size_bytes, ArrayView<uint32_t> out);

}  // namespace hardware::adreno_a6xx

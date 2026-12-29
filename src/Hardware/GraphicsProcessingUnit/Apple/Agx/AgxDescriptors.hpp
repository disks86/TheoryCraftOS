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

// Texture, PBE, Sampler and Border descriptors (Agx.md 11.4) built from an image plan (AgxImage.hpp) and a view, with Mesa's encoding
// rules: the depth/stride overlap, the extended third 8 bytes (acceleration buffer, linear arrays), buffer textures 16384 texels wide,
// the null descriptors, the PBE's 2-bit swizzles, and the Border colour converted to the format's stored channels.
#pragma once
#include <stdint.h>
#include "AgxImage.hpp"
#include "AgxStatus.hpp"
#include "AgxStructures.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxDescriptorBytes = 24;
inline constexpr uint32_t kAgxSamplerBytes = 8;
inline constexpr uint32_t kAgxBorderBytes = 16;
inline constexpr uint32_t kAgxBufferTextureWidth = 16384;

// The swizzle values of the descriptors (enumeration "Channel"): 0 R, 1 G, 2 B, 3 A, 4 one, 5 zero.
inline constexpr uint8_t kAgxSwizzleOne = 4, kAgxSwizzleZero = 5;

struct AgxView {
  cs::TextureDimension dimension = cs::TextureDimension::k2D;
  const AgxFormatInfo* format = nullptr;   // the view's format: must have the image's channel code
  uint32_t first_level = 0, level_count = 1;
  uint32_t first_layer = 0, layer_count = 1;   // cube views: multiples of 6
  uint8_t swizzle[4] = {0, 1, 2, 3};      // the API's component swizzle, composed with the format's
  bool sparse = false;                    // mode 3: `address` is the sparse table entry of the view's first page
};

// A Texture descriptor for `view` of the image at `address` (planned by `plan` from `desc`).
[[nodiscard]] Status agx_texture_descriptor(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address, const AgxView& view,
                                            ByteView out);
// A PBE descriptor for writing level `view.first_level` of the view.
[[nodiscard]] Status agx_pbe_descriptor(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address, const AgxView& view,
                                        ByteView out);
// Buffer textures and buffer images: `elements` texels of `format` at `address` (16-byte aligned) seen as a 2D image 16384 wide.
[[nodiscard]] Status agx_buffer_texture(const AgxFormatInfo& format, uint64_t address, uint32_t elements, ByteView out);
[[nodiscard]] Status agx_buffer_pbe(const AgxFormatInfo& format, uint64_t address, uint32_t elements, ByteView out);
// The null descriptors: a twiddled R8 1x1 texture reading zero (all swizzles 0) at the zero page; a 1x1 twiddled R8 PBE at the scratch page.
[[nodiscard]] Status agx_null_texture(uint64_t zero_page, ByteView out);
[[nodiscard]] Status agx_null_pbe(uint64_t scratch_page, ByteView out);

struct AgxSamplerDesc {
  uint32_t min_lod = 0, max_lod = kAgxLodMaxRaw;   // 4.6 fixed point, clamped to 0..14
  uint32_t max_anisotropy = 1;                     // 1, 2, 4, 8 or 16
  cs::Filter magnify = cs::Filter::kLinear, minify = cs::Filter::kLinear;
  cs::MipFilter mip = cs::MipFilter::kNone;
  cs::Wrap wrap_s = cs::Wrap::kRepeat, wrap_t = cs::Wrap::kRepeat, wrap_r = cs::Wrap::kRepeat;
  bool pixel_coordinates = false;
  bool compare = false;
  cs::CompareFunc compare_func = cs::CompareFunc::kAlways;
  cs::BorderColour border = cs::BorderColour::kTransparentBlack;
  bool seamful_cube_maps = false;
};
[[nodiscard]] Status agx_sampler(const AgxSamplerDesc& desc, ByteView out);
// Mesa's sampler state register 0 for texel fetches: clamp to border, transparent black, nearest mip filter, LOD 0 to the largest.
[[nodiscard]] Status agx_txf_sampler(ByteView out);
// 4.6 fixed point from a LOD in 1/256 units (clamped to 0..14).
constexpr uint32_t agx_lod_raw(int32_t lod_256ths) {
  const int64_t raw = static_cast<int64_t>(lod_256ths) / 4;
  return raw < 0 ? 0 : raw > kAgxLodMaxRaw ? kAgxLodMaxRaw : static_cast<uint32_t>(raw);
}

// The Border record for a custom border colour: `rgba` are fp32 bit patterns (or, for integer formats, the 32-bit integer values) of the
// API colour, converted into the format's stored channel order and widths (11.4).
[[nodiscard]] Status agx_border(const AgxFormatInfo& format, const uint32_t rgba[4], ByteView out);

}  // namespace hardware::agx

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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"

namespace hardware::nv_fermi {
namespace {

namespace tic = cls::tic;
namespace tic2 = cls::tic_v2;
namespace tsc = cls::tsc;
namespace a3d = cls::fermi_a;

bool named(ArrayView<const uint8_t> values, uint32_t value) {
  for (uint8_t v : values) {
    if (v == value) return true;
  }
  return false;
}

constexpr bool fits(cls::Field field, uint64_t value) { return value <= (field.mask() >> field.shift); }

NvFermiStatus emit(ArrayView<NvFermiMethodWrite> out, uint32_t* count, ArrayView<const NvFermiMethodWrite> methods) {
  if (out.size() < methods.size()) [[unlikely]] return NvFermiStatus::NoSpace;
  uint32_t n = 0;
  for (const NvFermiMethodWrite& m : methods) out[n++] = m;
  *count = n;
  return NvFermiStatus::Ok;
}

bool format_ok(const NvFermiTicDesc& d) {
  bool ok = named(tic::k0_ComponentSizes_Values, d.component_sizes);
  ok = ok && named(tic::k0_RDataType_Values, d.data_type[0]) && named(tic::k0_GDataType_Values, d.data_type[1]);
  ok = ok && named(tic::k0_BDataType_Values, d.data_type[2]) && named(tic::k0_ADataType_Values, d.data_type[3]);
  ok = ok && named(tic::k0_XSource_Values, d.swizzle[0]) && named(tic::k0_YSource_Values, d.swizzle[1]);
  ok = ok && named(tic::k0_ZSource_Values, d.swizzle[2]) && named(tic::k0_WSource_Values, d.swizzle[3]);
  ok = ok && named(tic::k6_MaxAnisotropy_Values, d.max_anisotropy);
  return ok;
}

uint32_t word0(const NvFermiTicDesc& d) {
  return tic::k0_ComponentSizes.place(d.component_sizes) | tic::k0_RDataType.place(d.data_type[0]) |
         tic::k0_GDataType.place(d.data_type[1]) | tic::k0_BDataType.place(d.data_type[2]) | tic::k0_ADataType.place(d.data_type[3]) |
         tic::k0_XSource.place(d.swizzle[0]) | tic::k0_YSource.place(d.swizzle[1]) | tic::k0_ZSource.place(d.swizzle[2]) |
         tic::k0_WSource.place(d.swizzle[3]) | tic::k0_PackComponents.place(d.pack_components ? 1 : 0);
}

// Word 2 bits every Fermi header carries in Mesa: LOD_ANISO_QUALITY2 and the border colour taken from the sampler.
uint32_t word2_common(const NvFermiTicDesc& d) {
  return tic::k2_OffsetUpper.place(static_cast<uint32_t>(d.address >> 32)) | tic::k2_LodAnisoQuality2.place(1) |
         tic::k2_BorderSource.place(tic::k2_BorderSource_BORDER_COLOR) | tic::k2_SRGBConversion.place(d.srgb ? 1 : 0) |
         tic::k2_NormalizedCoords.place(d.normalized_coords ? 1 : 0);
}

// The number the depth field holds for a block-linear texture, or 0 when the type and the size do not agree.
uint32_t block_linear_depth(const NvFermiTicDesc& d) {
  switch (d.texture_type) {
    case tic::k2_TextureType_ONE_D:
      return d.height == 1 && d.depth == 1 ? 1 : 0;
    case tic::k2_TextureType_TWO_D:
      return d.depth == 1 ? 1 : 0;
    case tic::k2_TextureType_THREE_D:
      return d.depth <= kNvfMaxSurfaceDepth ? d.depth : 0;
    case tic::k2_TextureType_ONE_D_ARRAY:
      return d.height == 1 && d.depth <= kNvfMaxSurfaceLayers ? d.depth : 0;
    case tic::k2_TextureType_TWO_D_ARRAY:
      return d.depth <= kNvfMaxSurfaceLayers ? d.depth : 0;
    case tic::k2_TextureType_CUBEMAP:
      return d.depth == 6 && d.width == d.height ? 1 : 0;
    case tic::k2_TextureType_CUBEMAP_ARRAY:
      return d.depth % 6 == 0 && d.depth <= kNvfMaxSurfaceLayers && d.width == d.height ? d.depth / 6 : 0;
    default:
      return 0;   // ONE_D_BUFFER and TWO_D_NO_MIPMAP are the linear layouts' types
  }
}

}  // namespace

NvFermiStatus nvf_tic_encode(const NvFermiTicDesc& d, ArrayView<uint32_t> out) {
  if (out.size() < kNvfTicWords) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!format_ok(d) || d.address >= kNvfGpuAddressLimit || d.width == 0 || d.height == 0 || d.depth == 0) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  // A version 1 header has no room for a view mip range, a sample count or a LOD clamp: those must be left at 0.
  const bool v1_clean = d.multisample_mode == 0 && d.view_first_level == 0 && d.view_last_level == 0 && d.min_lod_clamp == 0;
  uint32_t w[kNvfTicWords] = {};
  w[0] = word0(d);
  w[1] = static_cast<uint32_t>(d.address);
  w[2] = word2_common(d);
  switch (d.layout) {
    case NvFermiTexLayout::Buffer: {
      if (d.height != 1 || d.depth != 1 || d.last_level != 0 || d.normalized_coords || d.header_version2 || !v1_clean ||
          !fits(tic::k4_Width, d.width)) [[unlikely]] {
        return NvFermiStatus::BadArgument;
      }
      w[2] |= tic::k2_MemoryLayout.place(tic::k2_MemoryLayout_PITCH) | tic::k2_TextureType.place(tic::k2_TextureType_ONE_D_BUFFER);
      w[4] = tic::k4_Width.place(d.width);
      w[7] = d.color_key;
      break;
    }
    case NvFermiTexLayout::Pitch: {
      if (d.depth != 1 || d.last_level != 0 || d.header_version2 || !v1_clean || d.width > kNvfMaxSurfaceExtent || d.height > kNvfMaxSurfaceExtent ||
          d.pitch == 0 || !fits(tic::k3_Pitch, d.pitch)) [[unlikely]] {
        return NvFermiStatus::BadArgument;
      }
      w[2] |= tic::k2_MemoryLayout.place(tic::k2_MemoryLayout_PITCH) | tic::k2_TextureType.place(tic::k2_TextureType_TWO_D_NO_MIPMAP);
      w[3] = tic::k3_Pitch.place(d.pitch);
      w[4] = tic::k4_Width.place(d.width) | tic::k4_DepthTexture.place(d.depth_texture ? 1 : 0);
      w[5] = tic::k5_Height.place(d.height) | tic::k5_Depth.place(1);
      w[7] = d.color_key;
      break;
    }
    case NvFermiTexLayout::BlockLinear: {
      NvFermiTileMode mode;
      if (!nvf_tile_mode_decode(d.tile_mode, &mode)) [[unlikely]] return NvFermiStatus::BadArgument;
      const uint32_t depth_field = block_linear_depth(d);
      if (depth_field == 0 || d.width > kNvfMaxSurfaceExtent || d.height > kNvfMaxSurfaceExtent || d.last_level >= kNvfMaxLevels)
          [[unlikely]] {
        return NvFermiStatus::BadArgument;
      }
      const bool two_d = d.texture_type == tic::k2_TextureType_TWO_D || d.texture_type == tic::k2_TextureType_TWO_D_ARRAY;
      if (d.header_version2) {
        const bool mip_ok = d.view_first_level <= d.view_last_level && d.view_last_level <= d.last_level;
        const bool ms_ok = named(tic2::k7_MultiSampleCount_Values, d.multisample_mode) &&
                           (d.multisample_mode == tic2::k7_MultiSampleCount_MODE_1X1 || (two_d && d.last_level == 0));
        if (!mip_ok || !ms_ok || !fits(tic2::k7_MinLodClamp, d.min_lod_clamp)) [[unlikely]] return NvFermiStatus::BadArgument;
        w[7] = tic2::k7_ResViewMinMipLevel.place(d.view_first_level) | tic2::k7_ResViewMaxMipLevel.place(d.view_last_level) |
               tic2::k7_MultiSampleCount.place(d.multisample_mode) | tic2::k7_MinLodClamp.place(d.min_lod_clamp);
      } else {
        if (!v1_clean) [[unlikely]] return NvFermiStatus::BadArgument;
        w[7] = d.color_key;
      }
      w[2] |= tic::k2_MemoryLayout.place(tic::k2_MemoryLayout_BLOCKLINEAR) | tic::k2_TextureType.place(d.texture_type) |
              tic::k2_GobsPerBlockHeight.place(mode.log2_height) | tic::k2_GobsPerBlockDepth.place(mode.log2_depth);
      w[3] = tic::k3_LodAnisoQuality.place(tic::k3_LodAnisoQuality_LOD_QUALITY_HIGH) |
             tic::k3_LodIsoQuality.place(tic::k3_LodIsoQuality_LOD_QUALITY_HIGH);
      w[4] = tic::k4_Width.place(d.width) | tic::k4_DepthTexture.place(d.depth_texture ? 1 : 0) |
             tic::k4_UseTextureHeaderVersion2.place(d.header_version2 ? 1 : 0);
      w[5] = tic::k5_Height.place(d.height) | tic::k5_Depth.place(depth_field) | tic::k5_MaxMipLevel.place(d.last_level);
      w[6] = tic::k6_AnisoFineSpreadFunc.place(tic::k6_AnisoFineSpreadFunc_SPREAD_FUNC_TWO) |
             tic::k6_AnisoCoarseSpreadFunc.place(tic::k6_AnisoCoarseSpreadFunc_SPREAD_FUNC_ONE) |
             tic::k6_MaxAnisotropy.place(d.max_anisotropy);
      break;
    }
    default:
      return NvFermiStatus::BadArgument;
  }
  for (uint32_t i = 0; i < kNvfTicWords; ++i) out[i] = w[i];
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_tsc_encode(const NvFermiTscDesc& d, ArrayView<uint32_t> out) {
  if (out.size() < kNvfTscWords) [[unlikely]] return NvFermiStatus::BadArgument;
  bool ok = named(tsc::k0_AddressU_Values, d.address_u) && named(tsc::k0_AddressV_Values, d.address_v) &&
            named(tsc::k0_AddressP_Values, d.address_p) && named(tsc::k0_DepthCompareFunc_Values, d.depth_compare_func) &&
            named(tsc::k0_FontFilterWidth_Values, d.font_filter_width) && named(tsc::k0_FontFilterHeight_Values, d.font_filter_height) &&
            named(tsc::k0_MaxAnisotropy_Values, d.max_anisotropy) && named(tsc::k1_MagFilter_Values, d.mag_filter) &&
            named(tsc::k1_MinFilter_Values, d.min_filter) && named(tsc::k1_MipFilter_Values, d.mip_filter);
  ok = ok && fits(tsc::k1_TrilinOpt, d.trilin_opt) && nvf_lod_bias_fits(d.lod_bias) && nvf_lod_clamp_fits(d.min_lod) &&
        nvf_lod_clamp_fits(d.max_lod);
  if (!ok) [[unlikely]] return NvFermiStatus::BadArgument;
  // MIP_LOD_BIAS is a 13-bit two's complement field: place() keeps the low 13 bits of the sign-extended value.
  const uint32_t bias = static_cast<uint32_t>(static_cast<int32_t>(d.lod_bias));
  uint32_t w[kNvfTscWords];
  w[0] = tsc::k0_AddressU.place(d.address_u) | tsc::k0_AddressV.place(d.address_v) | tsc::k0_AddressP.place(d.address_p) |
         tsc::k0_DepthCompare.place(d.depth_compare ? 1 : 0) | tsc::k0_DepthCompareFunc.place(d.depth_compare_func) |
         tsc::k0_SRGBConversion.place(d.srgb_conversion ? 1 : 0) | tsc::k0_FontFilterWidth.place(d.font_filter_width) |
         tsc::k0_FontFilterHeight.place(d.font_filter_height) | tsc::k0_MaxAnisotropy.place(d.max_anisotropy);
  w[1] = tsc::k1_MagFilter.place(d.mag_filter) | tsc::k1_MinFilter.place(d.min_filter) | tsc::k1_MipFilter.place(d.mip_filter) |
         tsc::k1_MipLodBias.place(bias) | tsc::k1_TrilinOpt.place(d.trilin_opt);
  w[2] = tsc::k2_MinLodClamp.place(d.min_lod) | tsc::k2_MaxLodClamp.place(d.max_lod) | tsc::k2_SRGBBorderColorR.place(d.srgb_border[0]);
  w[3] = tsc::k3_SRGBBorderColorG.place(d.srgb_border[1]) | tsc::k3_SRGBBorderColorB.place(d.srgb_border[2]);
  for (uint32_t i = 0; i < 4; ++i) w[4 + i] = d.border[i];
  for (uint32_t i = 0; i < kNvfTscWords; ++i) out[i] = w[i];
  return NvFermiStatus::Ok;
}

uint8_t nvf_tex_anisotropy(uint32_t ratio) {
  if (ratio >= 16) return tsc::k0_MaxAnisotropy_ANISO_16_TO_1;
  if (ratio >= 12) return tsc::k0_MaxAnisotropy_ANISO_12_TO_1;
  // 2:1 to 10:1 in steps of two: the value is ratio / 2 (3:1 becomes 2:1, 1:1 and 0 stay 1:1).
  return static_cast<uint8_t>(ratio >> 1);
}

NvFermiStatus nvf_tex_pool_methods(uint64_t tic_address, uint32_t tic_entries, uint64_t tsc_address, uint32_t tsc_entries,
                                   ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  const uint64_t tic_bytes = uint64_t{tic_entries} * kNvfTexEntryBytes;
  const uint64_t tsc_bytes = uint64_t{tsc_entries} * kNvfTexEntryBytes;
  const bool sizes_ok = tic_entries != 0 && tsc_entries != 0 && fits(a3d::kSetTexHeaderPoolC_MaximumIndex, tic_entries - 1u) &&
                        fits(a3d::kSetTexSamplerPoolC_MaximumIndex, tsc_entries - 1u);
  if (!sizes_ok) [[unlikely]] return NvFermiStatus::BadArgument;
  const bool placed = tic_address < kNvfGpuAddressLimit && tic_bytes <= kNvfGpuAddressLimit - tic_address &&
                      tsc_address < kNvfGpuAddressLimit && tsc_bytes <= kNvfGpuAddressLimit - tsc_address &&
                      (tic_address % kNvfTexEntryBytes) == 0 && (tsc_address % kNvfTexEntryBytes) == 0;
  const bool apart = tic_address + tic_bytes <= tsc_address || tsc_address + tsc_bytes <= tic_address;
  if (!placed || !apart) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiMethodWrite methods[] = {
      {a3d::kSetTexHeaderPoolA, a3d::kSetTexHeaderPoolA_OffsetUpper.place(static_cast<uint32_t>(tic_address >> 32))},
      {a3d::kSetTexHeaderPoolB, static_cast<uint32_t>(tic_address)},
      {a3d::kSetTexHeaderPoolC, a3d::kSetTexHeaderPoolC_MaximumIndex.place(tic_entries - 1u)},
      {a3d::kSetTexSamplerPoolA, a3d::kSetTexSamplerPoolA_OffsetUpper.place(static_cast<uint32_t>(tsc_address >> 32))},
      {a3d::kSetTexSamplerPoolB, static_cast<uint32_t>(tsc_address)},
      {a3d::kSetTexSamplerPoolC, a3d::kSetTexSamplerPoolC_MaximumIndex.place(tsc_entries - 1u)},
      {a3d::kInvalidateTextureHeaderCache, a3d::kInvalidateTextureHeaderCache_Lines.place(a3d::kInvalidateTextureHeaderCache_Lines_ALL)},
      {a3d::kInvalidateSamplerCache, a3d::kInvalidateSamplerCache_Lines.place(a3d::kInvalidateSamplerCache_Lines_ALL)},
  };
  return emit(out, count, methods);
}

NvFermiStatus nvf_tex_bind_methods(uint32_t group, uint32_t slot, uint32_t tic_index, uint32_t tsc_index,
                                   ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  const bool ok = group < kNvfTexBindGroups && fits(a3d::kBindGroupTextureHeader_TextureSlot, slot) &&
                  fits(a3d::kBindGroupTextureSampler_SamplerSlot, slot) && fits(a3d::kBindGroupTextureHeader_Index, tic_index) &&
                  fits(a3d::kBindGroupTextureSampler_Index, tsc_index);
  if (!ok) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiMethodWrite methods[] = {
      {cls::method_at(a3d::kBindGroupTextureSampler, a3d::kBindGroupTextureSamplerStride, group),
       a3d::kBindGroupTextureSampler_Valid.place(a3d::kBindGroupTextureSampler_Valid_TRUE) |
           a3d::kBindGroupTextureSampler_SamplerSlot.place(slot) | a3d::kBindGroupTextureSampler_Index.place(tsc_index)},
      {cls::method_at(a3d::kBindGroupTextureHeader, a3d::kBindGroupTextureHeaderStride, group),
       a3d::kBindGroupTextureHeader_Valid.place(a3d::kBindGroupTextureHeader_Valid_TRUE) |
           a3d::kBindGroupTextureHeader_TextureSlot.place(slot) | a3d::kBindGroupTextureHeader_Index.place(tic_index)},
  };
  return emit(out, count, methods);
}

NvFermiStatus nvf_tex_invalidate_methods(ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  const NvFermiMethodWrite methods[] = {
      {a3d::kInvalidateTextureHeaderCache, a3d::kInvalidateTextureHeaderCache_Lines.place(a3d::kInvalidateTextureHeaderCache_Lines_ALL)},
      {a3d::kInvalidateSamplerCache, a3d::kInvalidateSamplerCache_Lines.place(a3d::kInvalidateSamplerCache_Lines_ALL)},
  };
  return emit(out, count, methods);
}

}  // namespace hardware::nv_fermi

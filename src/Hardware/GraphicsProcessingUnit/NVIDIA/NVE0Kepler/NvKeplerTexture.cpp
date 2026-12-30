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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTexture.hpp"

namespace hardware::nv_kepler {

namespace t = texhead;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t k40Bits = uint64_t{1} << 40;

bool fits(NvKeplerField f, uint32_t value) { return f.bits >= 32 || (value >> f.bits) == 0; }

}  // namespace

NvKeplerStatus nvk_tic_entry(const NvKeplerTextureView& v, NvKeplerTicEntry* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  if ((v.address & 0x1ff) != 0 || v.address >= k40Bits || v.width == 0 || v.height == 0 || v.depth == 0 || v.levels == 0 || v.levels > 16 ||
      v.first_level > v.last_level || v.last_level >= v.levels || v.block_height > 5 || (!v.array && v.depth != 1)) [[unlikely]] {
    return S::BadArgument;
  }
  if (!fits(t::kTexhead0_ComponentSizes, v.components) || !fits(t::kTexhead4_Width, v.width) || !fits(t::kTexhead5_Height, v.height) ||
      !fits(t::kTexhead5_Depth, v.depth)) [[unlikely]] {
    return S::BadArgument;
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (v.data_type[c] == 0 || v.data_type[c] > t::kTexhead0_RDataType_NumFloat || v.source[c] == 1 || v.source[c] > t::kTexhead0_XSource_InOneFloat) [[unlikely]] {
      return S::BadArgument;
    }
  }
  NvKeplerTicEntry e;
  e.words[0] = t::kTexhead0_ComponentSizes.place(v.components) | t::kTexhead0_RDataType.place(v.data_type[0]) |
               t::kTexhead0_GDataType.place(v.data_type[1]) | t::kTexhead0_BDataType.place(v.data_type[2]) |
               t::kTexhead0_ADataType.place(v.data_type[3]) | t::kTexhead0_XSource.place(v.source[0]) | t::kTexhead0_YSource.place(v.source[1]) |
               t::kTexhead0_ZSource.place(v.source[2]) | t::kTexhead0_WSource.place(v.source[3]);
  e.words[1] = static_cast<uint32_t>(v.address);
  e.words[2] = t::kTexhead2_OffsetUpper.place(static_cast<uint32_t>(v.address >> 32)) | t::kTexhead2_SRGBConversion.place(v.srgb ? 1 : 0) |
               t::kTexhead2_TextureType.place(v.array ? t::kTexhead2_TextureType_TwoDArray : t::kTexhead2_TextureType_TwoD) |
               t::kTexhead2_MemoryLayout.place(t::kTexhead2_MemoryLayout_Blocklinear) |
               t::kTexhead2_GobsPerBlockWidth.place(t::kTexhead2_GobsPerBlockWidth_OneGob) | t::kTexhead2_GobsPerBlockHeight.place(v.block_height) |
               t::kTexhead2_GobsPerBlockDepth.place(t::kTexhead2_GobsPerBlockDepth_OneGob) |
               t::kTexhead2_LodAnisoQuality2.place(1) | t::kTexhead2_SectorPromotion.place(t::kTexhead2_SectorPromotion_PromoteTo2V) |
               t::kTexhead2_BorderSource.place(t::kTexhead2_BorderSource_BorderColor) | t::kTexhead2_NormalizedCoords.place(v.normalized ? 1 : 0);
  e.words[3] = t::kTexhead3_LodAnisoQuality.place(t::kTexhead3_LodAnisoQuality_LodQualityHigh) |
               t::kTexhead3_LodIsoQuality.place(t::kTexhead3_LodIsoQuality_LodQualityHigh);
  e.words[4] = t::kTexhead4_Width.place(v.width) | t::kTexhead4_DepthTexture.place(v.depth_texture ? 1 : 0) | t::kTexhead4_UseTextureHeaderVersion2.place(1);
  e.words[5] = t::kTexhead5_Height.place(v.height) | t::kTexhead5_Depth.place(v.depth) | t::kTexhead5_MaxMipLevel.place(v.levels - 1);
  e.words[6] = t::kTexhead6_AnisoFineSpreadFunc.place(t::kTexhead6_AnisoFineSpreadFunc_SpreadFuncTwo) |
               t::kTexhead6_AnisoCoarseSpreadFunc.place(t::kTexhead6_AnisoCoarseSpreadFunc_SpreadFuncOne);
  e.words[7] = t::kTexheadv27_ResViewMinMipLevel.place(v.first_level) | t::kTexheadv27_ResViewMaxMipLevel.place(v.last_level) |
               t::kTexheadv27_MultiSampleCount.place(t::kTexheadv27_MultiSampleCount_Mode1x1);
  *out = e;
  return S::Ok;
}

NvKeplerStatus nvk_tsc_entry(const NvKeplerSamplerState& s, NvKeplerTscEntry* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  for (const uint32_t a : s.address) {
    if (a > t::kTexsamp0_AddressU_MirrorOnceClampOgl) [[unlikely]] return S::BadArgument;
  }
  if (s.compare_func > t::kTexsamp0_DepthCompareFunc_ZcAlways || s.max_anisotropy > t::kTexsamp0_MaxAnisotropy_Aniso16To1 ||
      s.mag_filter < t::kTexsamp1_MagFilter_MagPoint || s.mag_filter > t::kTexsamp1_MagFilter_MagLinear ||
      s.min_filter < t::kTexsamp1_MinFilter_MinPoint || s.min_filter > t::kTexsamp1_MinFilter_MinAniso ||
      s.mip_filter < t::kTexsamp1_MipFilter_MipNone || s.mip_filter > t::kTexsamp1_MipFilter_MipLinear || s.lod_bias < -4096 || s.lod_bias > 4095 ||
      s.min_lod > 0xfff || s.max_lod > 0xfff || s.min_lod > s.max_lod || s.srgb_border[0] > 0xff || s.srgb_border[1] > 0xff ||
      s.srgb_border[2] > 0xff) [[unlikely]] {
    return S::BadArgument;
  }
  NvKeplerTscEntry e;
  e.words[0] = t::kTexsamp0_AddressU.place(s.address[0]) | t::kTexsamp0_AddressV.place(s.address[1]) | t::kTexsamp0_AddressP.place(s.address[2]) |
               t::kTexsamp0_DepthCompare.place(s.compare ? 1 : 0) | t::kTexsamp0_DepthCompareFunc.place(s.compare_func) |
               t::kTexsamp0_SRGBConversion.place(s.srgb ? 1 : 0) | t::kTexsamp0_MaxAnisotropy.place(s.max_anisotropy);
  e.words[1] = t::kTexsamp1_MagFilter.place(s.mag_filter) | t::kTexsamp1_MinFilter.place(s.min_filter) | t::kTexsamp1_MipFilter.place(s.mip_filter) |
               t::kTexsamp1_MipLodBias.place(static_cast<uint32_t>(s.lod_bias));
  const uint32_t r = s.srgb_border[0], g = s.srgb_border[1], b = s.srgb_border[2];
  e.words[2] = t::kTexsamp2_MinLodClamp.place(s.min_lod) | t::kTexsamp2_MaxLodClamp.place(s.max_lod) | t::kTexsamp2_SRGBBorderColorR.place(r);
  e.words[3] = t::kTexsamp3_SRGBBorderColorG.place(g) | t::kTexsamp3_SRGBBorderColorB.place(b);
  e.words[4] = s.border[0];
  e.words[5] = s.border[1];
  e.words[6] = s.border[2];
  e.words[7] = s.border[3];
  *out = e;
  return S::Ok;
}

bool nvk_texture_handle(uint32_t tic, uint32_t tsc, uint32_t* out) {
  if (out == nullptr || tic > kNvKeplerMaxTicIndex || tsc > kNvKeplerMaxTscIndex) [[unlikely]] return false;
  *out = tic | (tsc << 20);
  return true;
}

}  // namespace hardware::nv_kepler

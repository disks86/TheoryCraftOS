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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiStateRegisters.hpp"

namespace hardware::amd_si {

namespace {

namespace s = state::gfx6;   // the descriptor layouts are the same on GFX7 (the companion's "6,7" rows)
namespace en = state::enums;

static_assert(s::kSqBufRsrcWord1_Stride.shift == 16 && s::kSqBufRsrcWord1_Stride.bits == 14);
static_assert(s::kSqImgRsrcWord1_DataFormat.shift == 20 && s::kSqImgRsrcWord3_TilingIndex.shift == 20 && s::kSqImgRsrcWord3_Type.shift == 28);

bool fits(driver::RegisterField field, uint64_t value) { return value <= (field.mask() >> field.shift); }

bool swizzle_ok(const Swizzle& w) {
  const auto one = [](uint8_t v) { return v <= en::kSqSelXyzw01_SqSelW && v != en::kSqSelXyzw01_SqSelReserved0 && v != en::kSqSelXyzw01_SqSelReserved1; };
  return one(w.x) && one(w.y) && one(w.z) && one(w.w);
}

}  // namespace

DrawStatus encode_buffer_descriptor(const BufferDescriptor& d, uint32_t (&out)[4]) {
  if (d.base >= kGfx7PacketAddressLimit) [[unlikely]] return DrawStatus::BadAddress;
  if (!fits(s::kSqBufRsrcWord1_Stride, d.stride) || !swizzle_ok(d.swizzle) || !fits(s::kSqBufRsrcWord3_NumFormat, d.num_format) ||
      d.data_format == en::kBufDataFormat_BufDataFormatInvalid || d.data_format > en::kBufDataFormat_BufDataFormat32323232 ||
      !fits(s::kSqBufRsrcWord3_ElementSize, d.element_size) || !fits(s::kSqBufRsrcWord3_IndexStride, d.index_stride)) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  out[0] = static_cast<uint32_t>(d.base);
  out[1] = s::kSqBufRsrcWord1_BaseAddressHi.place(static_cast<uint32_t>(d.base >> 32)) | s::kSqBufRsrcWord1_Stride.place(d.stride) |
           s::kSqBufRsrcWord1_CacheSwizzle.place(d.cache_swizzle) | s::kSqBufRsrcWord1_SwizzleEnable.place(d.swizzle_enable);
  out[2] = d.num_records;
  out[3] = s::kSqBufRsrcWord3_DstSelX.place(d.swizzle.x) | s::kSqBufRsrcWord3_DstSelY.place(d.swizzle.y) |
           s::kSqBufRsrcWord3_DstSelZ.place(d.swizzle.z) | s::kSqBufRsrcWord3_DstSelW.place(d.swizzle.w) |
           s::kSqBufRsrcWord3_NumFormat.place(d.num_format) | s::kSqBufRsrcWord3_DataFormat.place(d.data_format) |
           s::kSqBufRsrcWord3_ElementSize.place(d.element_size) | s::kSqBufRsrcWord3_IndexStride.place(d.index_stride) |
           s::kSqBufRsrcWord3_AddTidEnable.place(d.add_tid_enable) | s::kSqBufRsrcWord3_Type.place(en::kSqRsrcBufType_SqRsrcBuf);
  return DrawStatus::Ok;
}

DrawStatus encode_image_descriptor(const ImageDescriptor& d, uint32_t (&out)[8]) {
  if ((d.base & 0xFF) != 0 || d.base >= kGfx6PacketAddressLimit) [[unlikely]] return DrawStatus::BadAddress;
  const bool reserved_data = d.data_format == en::kImgDataFormat_ImgDataFormatInvalid || d.data_format == en::kImgDataFormat_ImgDataFormatReserved15 ||
                             (d.data_format >= en::kImgDataFormat_ImgDataFormatReserved23 && d.data_format <= en::kImgDataFormat_ImgDataFormatReserved31) ||
                             d.data_format == en::kImgDataFormat_ImgDataFormatReserved42 || d.data_format == en::kImgDataFormat_ImgDataFormatReserved43;
  const bool reserved_num = d.num_format == en::kImgNumFormat_ImgNumFormatReserved8 || d.num_format == en::kImgNumFormat_ImgNumFormatReserved14 ||
                            d.num_format == en::kImgNumFormat_ImgNumFormatReserved15;
  const bool bad = reserved_data || !fits(s::kSqImgRsrcWord1_DataFormat, d.data_format) || reserved_num ||
                   !fits(s::kSqImgRsrcWord1_NumFormat, d.num_format) || !fits(s::kSqImgRsrcWord1_MinLod, d.min_lod) || d.width == 0 ||
                   d.height == 0 || d.depth == 0 || d.pitch == 0 || !fits(s::kSqImgRsrcWord2_Width, d.width - 1) ||
                   !fits(s::kSqImgRsrcWord2_Height, d.height - 1) || !fits(s::kSqImgRsrcWord2_PerfMod, d.perf_mod) || !swizzle_ok(d.swizzle) ||
                   !fits(s::kSqImgRsrcWord3_BaseLevel, d.base_level) || !fits(s::kSqImgRsrcWord3_LastLevel, d.last_level) ||
                   d.base_level > d.last_level || !fits(s::kSqImgRsrcWord3_TilingIndex, d.tiling_index) ||
                   d.type < en::kSqRsrcImgType_SqRsrcImg1d || d.type > en::kSqRsrcImgType_SqRsrcImg2dMsaaArray ||
                   !fits(s::kSqImgRsrcWord4_Depth, d.depth - 1) || !fits(s::kSqImgRsrcWord4_Pitch, d.pitch - 1) || d.pitch < d.width ||
                   !fits(s::kSqImgRsrcWord5_BaseArray, d.base_array) || !fits(s::kSqImgRsrcWord5_LastArray, d.last_array) ||
                   d.base_array > d.last_array || !fits(s::kSqImgRsrcWord6_MinLodWarn, d.min_lod_warn);
  if (bad) [[unlikely]] return DrawStatus::BadArgument;
  out[0] = static_cast<uint32_t>(d.base >> 8);
  out[1] = s::kSqImgRsrcWord1_BaseAddressHi.place(static_cast<uint32_t>(d.base >> 40)) | s::kSqImgRsrcWord1_MinLod.place(d.min_lod) |
           s::kSqImgRsrcWord1_DataFormat.place(d.data_format) | s::kSqImgRsrcWord1_NumFormat.place(d.num_format);
  out[2] = s::kSqImgRsrcWord2_Width.place(d.width - 1) | s::kSqImgRsrcWord2_Height.place(d.height - 1) | s::kSqImgRsrcWord2_PerfMod.place(d.perf_mod);
  out[3] = s::kSqImgRsrcWord3_DstSelX.place(d.swizzle.x) | s::kSqImgRsrcWord3_DstSelY.place(d.swizzle.y) |
           s::kSqImgRsrcWord3_DstSelZ.place(d.swizzle.z) | s::kSqImgRsrcWord3_DstSelW.place(d.swizzle.w) |
           s::kSqImgRsrcWord3_BaseLevel.place(d.base_level) | s::kSqImgRsrcWord3_LastLevel.place(d.last_level) |
           s::kSqImgRsrcWord3_TilingIndex.place(d.tiling_index) | s::kSqImgRsrcWord3_Pow2Pad.place(d.pow2_pad) | s::kSqImgRsrcWord3_Type.place(d.type);
  out[4] = s::kSqImgRsrcWord4_Depth.place(d.depth - 1) | s::kSqImgRsrcWord4_Pitch.place(d.pitch - 1);
  out[5] = s::kSqImgRsrcWord5_BaseArray.place(d.base_array) | s::kSqImgRsrcWord5_LastArray.place(d.last_array);
  out[6] = s::kSqImgRsrcWord6_MinLodWarn.place(d.min_lod_warn);
  out[7] = 0;
  return DrawStatus::Ok;
}

DrawStatus encode_sampler_descriptor(const SamplerDescriptor& d, uint32_t (&out)[4]) {
  const bool bad = !fits(s::kSqImgSampWord0_ClampX, d.clamp_x) || !fits(s::kSqImgSampWord0_ClampY, d.clamp_y) ||
                   !fits(s::kSqImgSampWord0_ClampZ, d.clamp_z) || !fits(s::kSqImgSampWord0_MaxAnisoRatio, d.max_aniso_ratio) ||
                   !fits(s::kSqImgSampWord0_DepthCompareFunc, d.depth_compare) || d.filter_mode > en::kSqImgFilterType_SqImgFilterModeMax ||
                   !fits(s::kSqImgSampWord1_MinLod, d.min_lod) || !fits(s::kSqImgSampWord1_MaxLod, d.max_lod) || d.min_lod > d.max_lod ||
                   !fits(s::kSqImgSampWord2_LodBias, d.lod_bias) || d.mag_filter > en::kSqTexXyFilter_SqTexXyFilterAnisoBilinear ||
                   d.min_filter > en::kSqTexXyFilter_SqTexXyFilterAnisoBilinear || d.z_filter > en::kSqTexZFilter_SqTexZFilterLinear ||
                   d.mip_filter > en::kSqTexMipFilter_SqTexMipFilterLinear || !fits(s::kSqImgSampWord3_BorderColorPtr, d.border_color_ptr) ||
                   !fits(s::kSqImgSampWord3_BorderColorType, d.border_color_type);
  if (bad) [[unlikely]] return DrawStatus::BadArgument;
  out[0] = s::kSqImgSampWord0_ClampX.place(d.clamp_x) | s::kSqImgSampWord0_ClampY.place(d.clamp_y) | s::kSqImgSampWord0_ClampZ.place(d.clamp_z) |
           s::kSqImgSampWord0_MaxAnisoRatio.place(d.max_aniso_ratio) | s::kSqImgSampWord0_DepthCompareFunc.place(d.depth_compare) |
           s::kSqImgSampWord0_ForceUnnormalized.place(d.force_unnormalized) | s::kSqImgSampWord0_FilterMode.place(d.filter_mode);
  out[1] = s::kSqImgSampWord1_MinLod.place(d.min_lod) | s::kSqImgSampWord1_MaxLod.place(d.max_lod);
  out[2] = s::kSqImgSampWord2_LodBias.place(d.lod_bias) | s::kSqImgSampWord2_XyMagFilter.place(d.mag_filter) |
           s::kSqImgSampWord2_XyMinFilter.place(d.min_filter) | s::kSqImgSampWord2_ZFilter.place(d.z_filter) |
           s::kSqImgSampWord2_MipFilter.place(d.mip_filter);
  out[3] = s::kSqImgSampWord3_BorderColorPtr.place(d.border_color_ptr) | s::kSqImgSampWord3_BorderColorType.place(d.border_color_type);
  return DrawStatus::Ok;
}

}  // namespace hardware::amd_si

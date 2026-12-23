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

// The descriptor layouts of docs/Hardware/Qualcomm/AdrenoA6xx.CpAndDescriptors.md (sampler, texture / image memory object, UBO): every field
// with its dword, bit position and width. Generated from that document by generate_tables.py beside this file; do not edit by hand.
// value_shift is the register database's "value>>N" note; AdrenoA6xx.md 11.11 says where Mesa stores another unit (the flag-buffer
// array pitch is bytes >> 6), so AdrenoA6xxDescriptors.cpp does not apply it blindly.
#pragma once
#include <stdint.h>

namespace hardware::adreno_a6xx::desc {

struct DescField {
  uint8_t dword;
  uint8_t shift;
  uint8_t bits;
  uint8_t value_shift;
  constexpr uint32_t mask() const { return (bits >= 32 ? 0xffffffffu : ((1u << bits) - 1u)) << shift; }
  constexpr uint32_t max() const { return bits >= 32 ? 0xffffffffu : (1u << bits) - 1u; }
};

namespace samp {
inline constexpr uint32_t kDwords = 4;
inline constexpr DescField kMipfilterLinearNear{0, 0, 1, 0};
inline constexpr DescField kXyMag{0, 1, 2, 0};
inline constexpr DescField kXyMin{0, 3, 2, 0};
inline constexpr DescField kWrapS{0, 5, 3, 0};
inline constexpr DescField kWrapT{0, 8, 3, 0};
inline constexpr DescField kWrapR{0, 11, 3, 0};
inline constexpr DescField kAniso{0, 14, 3, 0};
inline constexpr DescField kLodBias{0, 19, 13, 0};
inline constexpr DescField kClampenable{1, 0, 1, 0};
inline constexpr DescField kCompareFunc{1, 1, 3, 0};
inline constexpr DescField kCubemapseamlessfiltoff{1, 4, 1, 0};
inline constexpr DescField kUnnormCoords{1, 5, 1, 0};
inline constexpr DescField kMipfilterLinearFar{1, 6, 1, 0};
inline constexpr DescField kMaxLod{1, 8, 12, 0};
inline constexpr DescField kMinLod{1, 20, 12, 0};
inline constexpr DescField kReductionMode{2, 0, 2, 0};
inline constexpr DescField kFastbordercolor{2, 2, 2, 0};
inline constexpr DescField kFastbordercoloren{2, 4, 1, 0};
inline constexpr DescField kChromaLinear{2, 5, 1, 0};
inline constexpr DescField kBcolor{2, 7, 25, 0};
}  // namespace samp

namespace memobj {
inline constexpr uint32_t kDwords = 16;
inline constexpr DescField kTileMode{0, 0, 2, 0};
inline constexpr DescField kSrgb{0, 2, 1, 0};
inline constexpr DescField kSwizX{0, 4, 3, 0};
inline constexpr DescField kSwizY{0, 7, 3, 0};
inline constexpr DescField kSwizZ{0, 10, 3, 0};
inline constexpr DescField kSwizW{0, 13, 3, 0};
inline constexpr DescField kMiplvls{0, 16, 4, 0};
inline constexpr DescField kChromaMidpointX{0, 16, 1, 0};
inline constexpr DescField kChromaMidpointY{0, 18, 1, 0};
inline constexpr DescField kSamples{0, 20, 2, 0};
inline constexpr DescField kFmt{0, 22, 8, 0};
inline constexpr DescField kSwap{0, 30, 2, 0};
inline constexpr DescField kWidth{1, 0, 15, 0};
inline constexpr DescField kHeight{1, 15, 15, 0};
inline constexpr DescField kNumElements{1, 0, 30, 0};
inline constexpr DescField kMutableen{1, 31, 1, 0};
inline constexpr DescField kStructsizetexels{2, 4, 12, 0};
inline constexpr DescField kStartoffsettexels{2, 16, 6, 0};
inline constexpr DescField kPitchalign{2, 0, 4, 0};
inline constexpr DescField kPitch{2, 7, 22, 0};
inline constexpr DescField kType{2, 29, 3, 0};
inline constexpr DescField kArrayPitch{3, 0, 23, 12};
inline constexpr DescField kMinLayersz{3, 23, 4, 12};
inline constexpr DescField kTileAll{3, 27, 1, 0};
inline constexpr DescField kFlag{3, 28, 1, 0};
inline constexpr DescField kBaseLo{4, 5, 27, 5};
inline constexpr DescField kBaseHi{5, 0, 17, 0};
inline constexpr DescField kDepth{5, 17, 13, 0};
inline constexpr DescField kMinLodClamp{6, 0, 12, 0};
inline constexpr DescField kPlanePitch{6, 8, 24, 0};
inline constexpr DescField kLog2Phases{6, 0, 3, 0};
inline constexpr DescField kDilation{6, 8, 4, 0};
inline constexpr DescField kFlagLo{7, 5, 27, 5};
inline constexpr DescField kBaseULo{7, 5, 27, 5};
inline constexpr DescField kFlagHi{8, 0, 17, 0};
inline constexpr DescField kBaseUHi{8, 0, 17, 0};
inline constexpr DescField kFilterSizeX{8, 17, 7, 0};
inline constexpr DescField kFilterSizeY{8, 24, 7, 0};
inline constexpr DescField kFlagBufferArrayPitch{9, 0, 17, 4};
inline constexpr DescField kBaseVLo{9, 5, 27, 5};
inline constexpr DescField kFlagBufferPitch{10, 0, 7, 6};
inline constexpr DescField kFlagBufferLogw{10, 8, 4, 0};
inline constexpr DescField kFlagBufferLogh{10, 12, 4, 0};
inline constexpr DescField kBaseVHi{10, 0, 17, 0};
inline constexpr DescField kFilterOffsetX{10, 17, 6, 0};
inline constexpr DescField kFilterOffsetY{10, 23, 6, 0};
}  // namespace memobj

namespace ubo {
inline constexpr uint32_t kDwords = 2;
inline constexpr DescField kBaseLo{0, 0, 32, 0};
inline constexpr DescField kBaseHi{1, 0, 17, 0};
inline constexpr DescField kSize{1, 17, 15, 0};
}  // namespace ubo

}  // namespace hardware::adreno_a6xx::desc

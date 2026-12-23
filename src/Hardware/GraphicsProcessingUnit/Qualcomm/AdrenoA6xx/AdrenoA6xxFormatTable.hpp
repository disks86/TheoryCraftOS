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

// The format table of docs/Hardware/Qualcomm/AdrenoA6xx.Formats.md (hardware format and swap codes, the API-format rows). Generated from
// that document by generate_tables.py beside this file; do not edit by hand. The rules that override the table (tiled swap, the
// per-part limits, depth formats, GMEM) are applied by AdrenoA6xxFormat.cpp.
//
// Block bytes, block size, component count and planes come from the API format names (the bit widths each name spells out; 4 x 4
// blocks of 8 or 16 bytes for ETC, DXT, RGTC/LATC and BPTC, 16 bytes for ASTC) because the document lists only the hardware codes.
#pragma once
#include <stdint.h>

namespace hardware::adreno_a6xx::formats {

// a6xx_format (FMT6_*).
namespace fmt6 {
inline constexpr uint8_t kA8_UNORM = 0x02;
inline constexpr uint8_t k8_UNORM = 0x03;
inline constexpr uint8_t k8_SNORM = 0x04;
inline constexpr uint8_t k8_UINT = 0x05;
inline constexpr uint8_t k8_SINT = 0x06;
inline constexpr uint8_t k4_4_4_4_UNORM = 0x08;
inline constexpr uint8_t k5_5_5_1_UNORM = 0x0a;
inline constexpr uint8_t k1_5_5_5_UNORM = 0x0c;
inline constexpr uint8_t k5_6_5_UNORM = 0x0e;
inline constexpr uint8_t k8_8_UNORM = 0x0f;
inline constexpr uint8_t k8_8_SNORM = 0x10;
inline constexpr uint8_t k8_8_UINT = 0x11;
inline constexpr uint8_t k8_8_SINT = 0x12;
inline constexpr uint8_t kL8_A8_UNORM = 0x13;
inline constexpr uint8_t k16_UNORM = 0x15;
inline constexpr uint8_t k16_SNORM = 0x16;
inline constexpr uint8_t k16_FLOAT = 0x17;
inline constexpr uint8_t k16_UINT = 0x18;
inline constexpr uint8_t k16_SINT = 0x19;
inline constexpr uint8_t k8_8_8_UNORM = 0x21;
inline constexpr uint8_t k8_8_8_SNORM = 0x22;
inline constexpr uint8_t k8_8_8_UINT = 0x23;
inline constexpr uint8_t k8_8_8_SINT = 0x24;
inline constexpr uint8_t k8_8_8_8_UNORM = 0x30;
inline constexpr uint8_t k8_8_8_X8_UNORM = 0x31;
inline constexpr uint8_t k8_8_8_8_SNORM = 0x32;
inline constexpr uint8_t k8_8_8_8_UINT = 0x33;
inline constexpr uint8_t k8_8_8_8_SINT = 0x34;
inline constexpr uint8_t k9_9_9_E5_FLOAT = 0x35;
inline constexpr uint8_t k10_10_10_2_UNORM = 0x36;
inline constexpr uint8_t k10_10_10_2_UNORM_DEST = 0x37;
inline constexpr uint8_t k10_10_10_2_SNORM = 0x39;
inline constexpr uint8_t k10_10_10_2_UINT = 0x3a;
inline constexpr uint8_t k10_10_10_2_SINT = 0x3b;
inline constexpr uint8_t k11_11_10_FLOAT = 0x42;
inline constexpr uint8_t k16_16_UNORM = 0x43;
inline constexpr uint8_t k16_16_SNORM = 0x44;
inline constexpr uint8_t k16_16_FLOAT = 0x45;
inline constexpr uint8_t k16_16_UINT = 0x46;
inline constexpr uint8_t k16_16_SINT = 0x47;
inline constexpr uint8_t k32_UNORM = 0x48;
inline constexpr uint8_t k32_SNORM = 0x49;
inline constexpr uint8_t k32_FLOAT = 0x4a;
inline constexpr uint8_t k32_UINT = 0x4b;
inline constexpr uint8_t k32_SINT = 0x4c;
inline constexpr uint8_t k32_FIXED = 0x4d;
inline constexpr uint8_t k16_16_16_UNORM = 0x58;
inline constexpr uint8_t k16_16_16_SNORM = 0x59;
inline constexpr uint8_t k16_16_16_FLOAT = 0x5a;
inline constexpr uint8_t k16_16_16_UINT = 0x5b;
inline constexpr uint8_t k16_16_16_SINT = 0x5c;
inline constexpr uint8_t k16_16_16_16_UNORM = 0x60;
inline constexpr uint8_t k16_16_16_16_SNORM = 0x61;
inline constexpr uint8_t k16_16_16_16_FLOAT = 0x62;
inline constexpr uint8_t k16_16_16_16_UINT = 0x63;
inline constexpr uint8_t k16_16_16_16_SINT = 0x64;
inline constexpr uint8_t k32_32_UNORM = 0x65;
inline constexpr uint8_t k32_32_SNORM = 0x66;
inline constexpr uint8_t k32_32_FLOAT = 0x67;
inline constexpr uint8_t k32_32_UINT = 0x68;
inline constexpr uint8_t k32_32_SINT = 0x69;
inline constexpr uint8_t k32_32_FIXED = 0x6a;
inline constexpr uint8_t k32_32_32_UNORM = 0x70;
inline constexpr uint8_t k32_32_32_SNORM = 0x71;
inline constexpr uint8_t k32_32_32_UINT = 0x72;
inline constexpr uint8_t k32_32_32_SINT = 0x73;
inline constexpr uint8_t k32_32_32_FLOAT = 0x74;
inline constexpr uint8_t k32_32_32_FIXED = 0x75;
inline constexpr uint8_t k32_32_32_32_UNORM = 0x80;
inline constexpr uint8_t k32_32_32_32_SNORM = 0x81;
inline constexpr uint8_t k32_32_32_32_FLOAT = 0x82;
inline constexpr uint8_t k32_32_32_32_UINT = 0x83;
inline constexpr uint8_t k32_32_32_32_SINT = 0x84;
inline constexpr uint8_t k32_32_32_32_FIXED = 0x85;
inline constexpr uint8_t kG8R8B8R8_422_UNORM = 0x8c;
inline constexpr uint8_t kR8G8R8B8_422_UNORM = 0x8d;
inline constexpr uint8_t kR8_G8B8_2PLANE_420_UNORM = 0x8e;
inline constexpr uint8_t kNV21 = 0x8f;
inline constexpr uint8_t kR8_G8_B8_3PLANE_420_UNORM = 0x90;
inline constexpr uint8_t kZ24_UNORM_S8_UINT_AS_R8G8B8A8 = 0x91;
inline constexpr uint8_t kNV12_Y = 0x94;
inline constexpr uint8_t kNV12_UV = 0x95;
inline constexpr uint8_t kNV12_VU = 0x96;
inline constexpr uint8_t kNV12_4R = 0x97;
inline constexpr uint8_t kNV12_4R_Y = 0x98;
inline constexpr uint8_t kNV12_4R_UV = 0x99;
inline constexpr uint8_t kP010 = 0x9a;
inline constexpr uint8_t kP010_Y = 0x9b;
inline constexpr uint8_t kP010_UV = 0x9c;
inline constexpr uint8_t kTP10 = 0x9d;
inline constexpr uint8_t kTP10_Y = 0x9e;
inline constexpr uint8_t kTP10_UV = 0x9f;
inline constexpr uint8_t kZ24_UNORM_S8_UINT = 0xa0;
inline constexpr uint8_t kETC2_RG11_UNORM = 0xab;
inline constexpr uint8_t kETC2_RG11_SNORM = 0xac;
inline constexpr uint8_t kETC2_R11_UNORM = 0xad;
inline constexpr uint8_t kETC2_R11_SNORM = 0xae;
inline constexpr uint8_t kETC1 = 0xaf;
inline constexpr uint8_t kETC2_RGB8 = 0xb0;
inline constexpr uint8_t kETC2_RGBA8 = 0xb1;
inline constexpr uint8_t kETC2_RGB8A1 = 0xb2;
inline constexpr uint8_t kDXT1 = 0xb3;
inline constexpr uint8_t kDXT3 = 0xb4;
inline constexpr uint8_t kDXT5 = 0xb5;
inline constexpr uint8_t kRGTC1_UNORM = 0xb6;
inline constexpr uint8_t kRGTC1_UNORM_FAST = 0xb7;
inline constexpr uint8_t kRGTC1_SNORM = 0xb8;
inline constexpr uint8_t kRGTC1_SNORM_FAST = 0xb9;
inline constexpr uint8_t kRGTC2_UNORM = 0xba;
inline constexpr uint8_t kRGTC2_UNORM_FAST = 0xbb;
inline constexpr uint8_t kRGTC2_SNORM = 0xbc;
inline constexpr uint8_t kRGTC2_SNORM_FAST = 0xbd;
inline constexpr uint8_t kBPTC_UFLOAT = 0xbe;
inline constexpr uint8_t kBPTC_FLOAT = 0xbf;
inline constexpr uint8_t kBPTC = 0xc0;
inline constexpr uint8_t kASTC_4x4 = 0xc1;
inline constexpr uint8_t kASTC_5x4 = 0xc2;
inline constexpr uint8_t kASTC_5x5 = 0xc3;
inline constexpr uint8_t kASTC_6x5 = 0xc4;
inline constexpr uint8_t kASTC_6x6 = 0xc5;
inline constexpr uint8_t kASTC_8x5 = 0xc6;
inline constexpr uint8_t kASTC_8x6 = 0xc7;
inline constexpr uint8_t kASTC_8x8 = 0xc8;
inline constexpr uint8_t kASTC_10x5 = 0xc9;
inline constexpr uint8_t kASTC_10x6 = 0xca;
inline constexpr uint8_t kASTC_10x8 = 0xcb;
inline constexpr uint8_t kASTC_10x10 = 0xcc;
inline constexpr uint8_t kASTC_12x10 = 0xcd;
inline constexpr uint8_t kASTC_12x12 = 0xce;
inline constexpr uint8_t kZ24_UINT_S8_UINT = 0xea;
inline constexpr uint8_t kNONE = 0xff;
}  // namespace fmt6

// The channels of each plain hardware format, read from its FMT6_* name (widths in name order; X padding has its width but is not
// a component). The 2D engine chooses its internal format class from these (AdrenoA6xx.md 11.9).
enum class ChannelKind : uint8_t { Other, Unorm, Snorm, Uint, Sint, Float, Fixed };
struct HwChannels {
  uint8_t code;
  ChannelKind kind;
  uint8_t channels;      // components that carry data
  uint8_t bits[4];       // width of each component in name order, 0 past the last
  uint8_t total_bits;    // including padding
  bool padded;           // an X component (8_8_8_X8)
};
inline constexpr HwChannels kHwChannels[] = {
    {0x02, ChannelKind::Unorm, 1, {8, 0, 0, 0}, 8, false},   // A8_UNORM
    {0x03, ChannelKind::Unorm, 1, {8, 0, 0, 0}, 8, false},   // 8_UNORM
    {0x04, ChannelKind::Snorm, 1, {8, 0, 0, 0}, 8, false},   // 8_SNORM
    {0x05, ChannelKind::Uint, 1, {8, 0, 0, 0}, 8, false},   // 8_UINT
    {0x06, ChannelKind::Sint, 1, {8, 0, 0, 0}, 8, false},   // 8_SINT
    {0x08, ChannelKind::Unorm, 4, {4, 4, 4, 4}, 16, false},   // 4_4_4_4_UNORM
    {0x0a, ChannelKind::Unorm, 4, {5, 5, 5, 1}, 16, false},   // 5_5_5_1_UNORM
    {0x0c, ChannelKind::Unorm, 4, {1, 5, 5, 5}, 16, false},   // 1_5_5_5_UNORM
    {0x0e, ChannelKind::Unorm, 3, {5, 6, 5, 0}, 16, false},   // 5_6_5_UNORM
    {0x0f, ChannelKind::Unorm, 2, {8, 8, 0, 0}, 16, false},   // 8_8_UNORM
    {0x10, ChannelKind::Snorm, 2, {8, 8, 0, 0}, 16, false},   // 8_8_SNORM
    {0x11, ChannelKind::Uint, 2, {8, 8, 0, 0}, 16, false},   // 8_8_UINT
    {0x12, ChannelKind::Sint, 2, {8, 8, 0, 0}, 16, false},   // 8_8_SINT
    {0x13, ChannelKind::Unorm, 2, {8, 8, 0, 0}, 16, false},   // L8_A8_UNORM
    {0x15, ChannelKind::Unorm, 1, {16, 0, 0, 0}, 16, false},   // 16_UNORM
    {0x16, ChannelKind::Snorm, 1, {16, 0, 0, 0}, 16, false},   // 16_SNORM
    {0x17, ChannelKind::Float, 1, {16, 0, 0, 0}, 16, false},   // 16_FLOAT
    {0x18, ChannelKind::Uint, 1, {16, 0, 0, 0}, 16, false},   // 16_UINT
    {0x19, ChannelKind::Sint, 1, {16, 0, 0, 0}, 16, false},   // 16_SINT
    {0x21, ChannelKind::Unorm, 3, {8, 8, 8, 0}, 24, false},   // 8_8_8_UNORM
    {0x22, ChannelKind::Snorm, 3, {8, 8, 8, 0}, 24, false},   // 8_8_8_SNORM
    {0x23, ChannelKind::Uint, 3, {8, 8, 8, 0}, 24, false},   // 8_8_8_UINT
    {0x24, ChannelKind::Sint, 3, {8, 8, 8, 0}, 24, false},   // 8_8_8_SINT
    {0x30, ChannelKind::Unorm, 4, {8, 8, 8, 8}, 32, false},   // 8_8_8_8_UNORM
    {0x31, ChannelKind::Unorm, 3, {8, 8, 8, 8}, 32, true},   // 8_8_8_X8_UNORM
    {0x32, ChannelKind::Snorm, 4, {8, 8, 8, 8}, 32, false},   // 8_8_8_8_SNORM
    {0x33, ChannelKind::Uint, 4, {8, 8, 8, 8}, 32, false},   // 8_8_8_8_UINT
    {0x34, ChannelKind::Sint, 4, {8, 8, 8, 8}, 32, false},   // 8_8_8_8_SINT
    {0x35, ChannelKind::Other, 4, {9, 9, 9, 5}, 32, false},   // 9_9_9_E5_FLOAT
    {0x36, ChannelKind::Unorm, 4, {10, 10, 10, 2}, 32, false},   // 10_10_10_2_UNORM
    {0x37, ChannelKind::Unorm, 4, {10, 10, 10, 2}, 32, false},   // 10_10_10_2_UNORM_DEST
    {0x39, ChannelKind::Snorm, 4, {10, 10, 10, 2}, 32, false},   // 10_10_10_2_SNORM
    {0x3a, ChannelKind::Uint, 4, {10, 10, 10, 2}, 32, false},   // 10_10_10_2_UINT
    {0x3b, ChannelKind::Sint, 4, {10, 10, 10, 2}, 32, false},   // 10_10_10_2_SINT
    {0x42, ChannelKind::Float, 3, {11, 11, 10, 0}, 32, false},   // 11_11_10_FLOAT
    {0x43, ChannelKind::Unorm, 2, {16, 16, 0, 0}, 32, false},   // 16_16_UNORM
    {0x44, ChannelKind::Snorm, 2, {16, 16, 0, 0}, 32, false},   // 16_16_SNORM
    {0x45, ChannelKind::Float, 2, {16, 16, 0, 0}, 32, false},   // 16_16_FLOAT
    {0x46, ChannelKind::Uint, 2, {16, 16, 0, 0}, 32, false},   // 16_16_UINT
    {0x47, ChannelKind::Sint, 2, {16, 16, 0, 0}, 32, false},   // 16_16_SINT
    {0x48, ChannelKind::Unorm, 1, {32, 0, 0, 0}, 32, false},   // 32_UNORM
    {0x49, ChannelKind::Snorm, 1, {32, 0, 0, 0}, 32, false},   // 32_SNORM
    {0x4a, ChannelKind::Float, 1, {32, 0, 0, 0}, 32, false},   // 32_FLOAT
    {0x4b, ChannelKind::Uint, 1, {32, 0, 0, 0}, 32, false},   // 32_UINT
    {0x4c, ChannelKind::Sint, 1, {32, 0, 0, 0}, 32, false},   // 32_SINT
    {0x4d, ChannelKind::Fixed, 1, {32, 0, 0, 0}, 32, false},   // 32_FIXED
    {0x58, ChannelKind::Unorm, 3, {16, 16, 16, 0}, 48, false},   // 16_16_16_UNORM
    {0x59, ChannelKind::Snorm, 3, {16, 16, 16, 0}, 48, false},   // 16_16_16_SNORM
    {0x5a, ChannelKind::Float, 3, {16, 16, 16, 0}, 48, false},   // 16_16_16_FLOAT
    {0x5b, ChannelKind::Uint, 3, {16, 16, 16, 0}, 48, false},   // 16_16_16_UINT
    {0x5c, ChannelKind::Sint, 3, {16, 16, 16, 0}, 48, false},   // 16_16_16_SINT
    {0x60, ChannelKind::Unorm, 4, {16, 16, 16, 16}, 64, false},   // 16_16_16_16_UNORM
    {0x61, ChannelKind::Snorm, 4, {16, 16, 16, 16}, 64, false},   // 16_16_16_16_SNORM
    {0x62, ChannelKind::Float, 4, {16, 16, 16, 16}, 64, false},   // 16_16_16_16_FLOAT
    {0x63, ChannelKind::Uint, 4, {16, 16, 16, 16}, 64, false},   // 16_16_16_16_UINT
    {0x64, ChannelKind::Sint, 4, {16, 16, 16, 16}, 64, false},   // 16_16_16_16_SINT
    {0x65, ChannelKind::Unorm, 2, {32, 32, 0, 0}, 64, false},   // 32_32_UNORM
    {0x66, ChannelKind::Snorm, 2, {32, 32, 0, 0}, 64, false},   // 32_32_SNORM
    {0x67, ChannelKind::Float, 2, {32, 32, 0, 0}, 64, false},   // 32_32_FLOAT
    {0x68, ChannelKind::Uint, 2, {32, 32, 0, 0}, 64, false},   // 32_32_UINT
    {0x69, ChannelKind::Sint, 2, {32, 32, 0, 0}, 64, false},   // 32_32_SINT
    {0x6a, ChannelKind::Fixed, 2, {32, 32, 0, 0}, 64, false},   // 32_32_FIXED
    {0x70, ChannelKind::Unorm, 3, {32, 32, 32, 0}, 96, false},   // 32_32_32_UNORM
    {0x71, ChannelKind::Snorm, 3, {32, 32, 32, 0}, 96, false},   // 32_32_32_SNORM
    {0x72, ChannelKind::Uint, 3, {32, 32, 32, 0}, 96, false},   // 32_32_32_UINT
    {0x73, ChannelKind::Sint, 3, {32, 32, 32, 0}, 96, false},   // 32_32_32_SINT
    {0x74, ChannelKind::Float, 3, {32, 32, 32, 0}, 96, false},   // 32_32_32_FLOAT
    {0x75, ChannelKind::Fixed, 3, {32, 32, 32, 0}, 96, false},   // 32_32_32_FIXED
    {0x80, ChannelKind::Unorm, 4, {32, 32, 32, 32}, 128, false},   // 32_32_32_32_UNORM
    {0x81, ChannelKind::Snorm, 4, {32, 32, 32, 32}, 128, false},   // 32_32_32_32_SNORM
    {0x82, ChannelKind::Float, 4, {32, 32, 32, 32}, 128, false},   // 32_32_32_32_FLOAT
    {0x83, ChannelKind::Uint, 4, {32, 32, 32, 32}, 128, false},   // 32_32_32_32_UINT
    {0x84, ChannelKind::Sint, 4, {32, 32, 32, 32}, 128, false},   // 32_32_32_32_SINT
    {0x85, ChannelKind::Fixed, 4, {32, 32, 32, 32}, 128, false},   // 32_32_32_32_FIXED
    {0x8c, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // G8R8B8R8_422_UNORM
    {0x8d, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // R8G8R8B8_422_UNORM
    {0x8e, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // R8_G8B8_2PLANE_420_UNORM
    {0x8f, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV21
    {0x90, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // R8_G8_B8_3PLANE_420_UNORM
    {0x91, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // Z24_UNORM_S8_UINT_AS_R8G8B8A8
    {0x94, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV12_Y
    {0x95, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV12_UV
    {0x96, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV12_VU
    {0x97, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV12_4R
    {0x98, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV12_4R_Y
    {0x99, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NV12_4R_UV
    {0x9a, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // P010
    {0x9b, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // P010_Y
    {0x9c, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // P010_UV
    {0x9d, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // TP10
    {0x9e, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // TP10_Y
    {0x9f, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // TP10_UV
    {0xa0, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // Z24_UNORM_S8_UINT
    {0xab, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_RG11_UNORM
    {0xac, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_RG11_SNORM
    {0xad, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_R11_UNORM
    {0xae, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_R11_SNORM
    {0xaf, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC1
    {0xb0, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_RGB8
    {0xb1, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_RGBA8
    {0xb2, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ETC2_RGB8A1
    {0xb3, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // DXT1
    {0xb4, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // DXT3
    {0xb5, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // DXT5
    {0xb6, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC1_UNORM
    {0xb7, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC1_UNORM_FAST
    {0xb8, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC1_SNORM
    {0xb9, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC1_SNORM_FAST
    {0xba, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC2_UNORM
    {0xbb, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC2_UNORM_FAST
    {0xbc, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC2_SNORM
    {0xbd, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // RGTC2_SNORM_FAST
    {0xbe, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // BPTC_UFLOAT
    {0xbf, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // BPTC_FLOAT
    {0xc0, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // BPTC
    {0xc1, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_4x4
    {0xc2, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_5x4
    {0xc3, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_5x5
    {0xc4, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_6x5
    {0xc5, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_6x6
    {0xc6, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_8x5
    {0xc7, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_8x6
    {0xc8, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_8x8
    {0xc9, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_10x5
    {0xca, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_10x6
    {0xcb, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_10x8
    {0xcc, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_10x10
    {0xcd, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_12x10
    {0xce, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // ASTC_12x12
    {0xea, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // Z24_UINT_S8_UINT
    {0xff, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // NONE
};
inline constexpr uint32_t kHwChannelRows = 131;

// a3xx_color_swap.
namespace swap {
inline constexpr uint8_t kWZYX = 0;
inline constexpr uint8_t kWXYZ = 1;
inline constexpr uint8_t kZYXW = 2;
inline constexpr uint8_t kXYZW = 3;
}  // namespace swap

// a6xx_depth_format.
namespace depth {
inline constexpr uint8_t kDEPTH6_NONE = 0;
inline constexpr uint8_t kDEPTH6_16 = 1;
inline constexpr uint8_t kDEPTH6_24_8 = 2;
inline constexpr uint8_t kDEPTH6_32 = 4;
}  // namespace depth

enum class ApiFormat : uint16_t {
  R8_UNORM,
  R8_SNORM,
  R8_UINT,
  R8_SINT,
  R8_USCALED,
  R8_SSCALED,
  R8_SRGB,
  Y8_UNORM,
  A8_UNORM,
  L8_UNORM,
  L8_SRGB,
  L8_SNORM,
  I8_UNORM,
  I8_SNORM,
  A8_UINT,
  A8_SINT,
  L8_UINT,
  L8_SINT,
  I8_UINT,
  I8_SINT,
  S8_UINT,
  R16_UNORM,
  R16_SNORM,
  R16_UINT,
  R16_SINT,
  R16_USCALED,
  R16_SSCALED,
  R16_FLOAT,
  Z16_UNORM,
  A16_UNORM,
  A16_SNORM,
  A16_UINT,
  A16_SINT,
  A16_FLOAT,
  L16_UNORM,
  L16_SNORM,
  L16_UINT,
  L16_SINT,
  L16_FLOAT,
  I16_UNORM,
  I16_SNORM,
  I16_UINT,
  I16_SINT,
  I16_FLOAT,
  R8G8_UNORM,
  R8G8_SNORM,
  R8G8_UINT,
  R8G8_SINT,
  R8G8_USCALED,
  R8G8_SSCALED,
  R8G8_SRGB,
  L8A8_UNORM,
  L8A8_SNORM,
  L8A8_UINT,
  L8A8_SINT,
  R5G6B5_UNORM,
  B5G6R5_UNORM,
  R5G5B5A1_UNORM,
  B5G5R5A1_UNORM,
  B5G5R5X1_UNORM,
  A1R5G5B5_UNORM,
  A1B5G5R5_UNORM,
  R4G4B4A4_UNORM,
  B4G4R4A4_UNORM,
  A4R4G4B4_UNORM,
  A4B4G4R4_UNORM,
  R8G8B8_UNORM,
  R8G8B8_SNORM,
  R8G8B8_UINT,
  R8G8B8_SINT,
  R8G8B8_USCALED,
  R8G8B8_SSCALED,
  B8G8R8_UNORM,
  B8G8R8_SNORM,
  B8G8R8_UINT,
  B8G8R8_SINT,
  R32_UNORM,
  R32_SNORM,
  R32_UINT,
  R32_SINT,
  R32_USCALED,
  R32_SSCALED,
  R32_FLOAT,
  R32_FIXED,
  A32_UINT,
  A32_SINT,
  A32_FLOAT,
  L32_UINT,
  L32_SINT,
  L32_FLOAT,
  I32_UINT,
  I32_SINT,
  I32_FLOAT,
  R16G16_UNORM,
  R16G16_SNORM,
  R16G16_UINT,
  R16G16_SINT,
  R16G16_USCALED,
  R16G16_SSCALED,
  R16G16_FLOAT,
  L16A16_UNORM,
  L16A16_SNORM,
  L16A16_UINT,
  L16A16_SINT,
  L16A16_FLOAT,
  R8G8B8A8_UNORM,
  R8G8B8X8_UNORM,
  R8G8B8A8_SRGB,
  R8G8B8X8_SRGB,
  R8G8B8A8_SNORM,
  R8G8B8X8_SNORM,
  R8G8B8A8_UINT,
  R8G8B8A8_SINT,
  R8G8B8A8_USCALED,
  R8G8B8A8_SSCALED,
  B8G8R8A8_UNORM,
  B8G8R8X8_UNORM,
  B8G8R8A8_SRGB,
  B8G8R8X8_SRGB,
  B8G8R8A8_SNORM,
  B8G8R8A8_UINT,
  B8G8R8A8_SINT,
  B8G8R8A8_USCALED,
  B8G8R8A8_SSCALED,
  A8B8G8R8_UNORM,
  X8B8G8R8_UNORM,
  A8B8G8R8_SRGB,
  X8B8G8R8_SRGB,
  A8B8G8R8_SNORM,
  X8B8G8R8_SNORM,
  A8B8G8R8_UINT,
  X8B8G8R8_SINT,
  A8R8G8B8_UNORM,
  X8R8G8B8_UNORM,
  A8R8G8B8_SRGB,
  X8R8G8B8_SRGB,
  A8R8G8B8_SNORM,
  X8R8G8B8_SNORM,
  A8R8G8B8_UINT,
  X8R8G8B8_SINT,
  R10G10B10A2_UNORM,
  B10G10R10A2_UNORM,
  B10G10R10X2_UNORM,
  R10G10B10A2_SNORM,
  B10G10R10A2_SNORM,
  R10G10B10A2_UINT,
  R10G10B10A2_SINT,
  B10G10R10A2_UINT,
  B10G10R10A2_SINT,
  R10G10B10A2_USCALED,
  B10G10R10A2_USCALED,
  R10G10B10A2_SSCALED,
  B10G10R10A2_SSCALED,
  R11G11B10_FLOAT,
  R9G9B9E5_FLOAT,
  Z24X8_UNORM,
  X24S8_UINT,
  Z24_UNORM_S8_UINT,
  Z32_FLOAT,
  Z32_FLOAT_S8X24_UINT,
  X32_S8X24_UINT,
  Z24_UNORM_S8_UINT_AS_R8G8B8A8,
  R16G16B16_UNORM,
  R16G16B16_SNORM,
  R16G16B16_UINT,
  R16G16B16_SINT,
  R16G16B16_USCALED,
  R16G16B16_SSCALED,
  R16G16B16_FLOAT,
  R16G16B16A16_UNORM,
  R16G16B16X16_UNORM,
  R16G16B16A16_SNORM,
  R16G16B16X16_SNORM,
  R16G16B16A16_UINT,
  R16G16B16X16_UINT,
  R16G16B16A16_SINT,
  R16G16B16X16_SINT,
  R16G16B16A16_USCALED,
  R16G16B16A16_SSCALED,
  R16G16B16A16_FLOAT,
  R16G16B16X16_FLOAT,
  R32G32_UNORM,
  R32G32_SNORM,
  R32G32_UINT,
  R32G32_SINT,
  R32G32_USCALED,
  R32G32_SSCALED,
  R32G32_FLOAT,
  R32G32_FIXED,
  L32A32_UINT,
  L32A32_SINT,
  L32A32_FLOAT,
  R32G32B32_UNORM,
  R32G32B32_SNORM,
  R32G32B32_UINT,
  R32G32B32_SINT,
  R32G32B32_USCALED,
  R32G32B32_SSCALED,
  R32G32B32_FLOAT,
  R32G32B32_FIXED,
  R32G32B32A32_UNORM,
  R32G32B32A32_SNORM,
  R32G32B32A32_UINT,
  R32G32B32X32_UINT,
  R32G32B32A32_SINT,
  R32G32B32X32_SINT,
  R32G32B32A32_USCALED,
  R32G32B32A32_SSCALED,
  R32G32B32A32_FLOAT,
  R32G32B32X32_FLOAT,
  R32G32B32A32_FIXED,
  ETC1_RGB8,
  ETC2_RGB8,
  ETC2_SRGB8,
  ETC2_RGB8A1,
  ETC2_SRGB8A1,
  ETC2_RGBA8,
  ETC2_SRGBA8,
  ETC2_R11_UNORM,
  ETC2_R11_SNORM,
  ETC2_RG11_UNORM,
  ETC2_RG11_SNORM,
  DXT1_RGB,
  DXT1_SRGB,
  DXT1_RGBA,
  DXT1_SRGBA,
  DXT3_RGBA,
  DXT3_SRGBA,
  DXT5_RGBA,
  DXT5_SRGBA,
  BPTC_RGBA_UNORM,
  BPTC_SRGBA,
  BPTC_RGB_FLOAT,
  BPTC_RGB_UFLOAT,
  RGTC1_UNORM,
  RGTC1_SNORM,
  RGTC2_UNORM,
  RGTC2_SNORM,
  LATC1_UNORM,
  LATC1_SNORM,
  LATC2_UNORM,
  LATC2_SNORM,
  ASTC_4x4,
  ASTC_5x4,
  ASTC_5x5,
  ASTC_6x5,
  ASTC_6x6,
  ASTC_8x5,
  ASTC_8x6,
  ASTC_8x8,
  ASTC_10x5,
  ASTC_10x6,
  ASTC_10x8,
  ASTC_10x10,
  ASTC_12x10,
  ASTC_12x12,
  ASTC_4x4_SRGB,
  ASTC_5x4_SRGB,
  ASTC_5x5_SRGB,
  ASTC_6x5_SRGB,
  ASTC_6x6_SRGB,
  ASTC_8x5_SRGB,
  ASTC_8x6_SRGB,
  ASTC_8x8_SRGB,
  ASTC_10x5_SRGB,
  ASTC_10x6_SRGB,
  ASTC_10x8_SRGB,
  ASTC_10x10_SRGB,
  ASTC_12x10_SRGB,
  ASTC_12x12_SRGB,
  ASTC_4x4_FLOAT,
  ASTC_5x4_FLOAT,
  ASTC_5x5_FLOAT,
  ASTC_6x5_FLOAT,
  ASTC_6x6_FLOAT,
  ASTC_8x5_FLOAT,
  ASTC_8x6_FLOAT,
  ASTC_8x8_FLOAT,
  ASTC_10x5_FLOAT,
  ASTC_10x6_FLOAT,
  ASTC_10x8_FLOAT,
  ASTC_10x10_FLOAT,
  ASTC_12x10_FLOAT,
  ASTC_12x12_FLOAT,
  G8B8_G8R8_UNORM,
  B8G8_R8G8_UNORM,
  NV12,
  YUYV,
  R8_G8B8_420_UNORM,
  G8_B8R8_420_UNORM,
  G8_B8_R8_420_UNORM,
  X6R10_X6G10X6B10_420_UNORM,
  Count
};

inline constexpr uint16_t kFlagSrgb = 1u << 0, kFlagCompressed = 1u << 1, kFlagAstc = 1u << 2, kFlagAstcFloat = 1u << 3,
                          kFlagBptc = 1u << 4, kFlagYuv = 1u << 5, kFlagDepth = 1u << 6, kFlagStencil = 1u << 7,
                          kFlagSeparateStencil = 1u << 8, kFlagTwoChannel8 = 1u << 9, kFlagScaled = 1u << 10;
inline constexpr uint8_t kNoFormat = 0xff;   // "-": not supported for that use (also fmt6::kNONE)
struct FormatRow {
  const char* name;
  uint8_t vertex, texture, color;   // fmt6 codes or kNoFormat
  uint8_t swap;
  uint8_t depth;                    // depth:: code; kDEPTH6_NONE for colour formats
  uint8_t block_bytes;              // bytes per block of the first plane
  uint8_t block_w, block_h;         // pixels per block (1 x 1 for uncompressed formats)
  uint8_t components;               // channels that carry data (X padding excluded; 0 for compressed formats)
  uint8_t planes;                   // 1, or 2 / 3 for planar YUV
  uint8_t plane_bytes[3];           // bytes per pixel of each plane (planes after the first are 2 x 2 subsampled)
  uint16_t flags;                   // kFlag*
};
inline constexpr FormatRow kFormatRows[] = {
    {"R8_UNORM", fmt6::k8_UNORM, fmt6::k8_UNORM, fmt6::k8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"R8_SNORM", fmt6::k8_SNORM, fmt6::k8_SNORM, fmt6::k8_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"R8_UINT", fmt6::k8_UINT, fmt6::k8_UINT, fmt6::k8_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"R8_SINT", fmt6::k8_SINT, fmt6::k8_SINT, fmt6::k8_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"R8_USCALED", fmt6::k8_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, kFlagScaled},
    {"R8_SSCALED", fmt6::k8_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, kFlagScaled},
    {"R8_SRGB", kNoFormat, fmt6::k8_UNORM, fmt6::k8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, kFlagSrgb},
    {"Y8_UNORM", kNoFormat, fmt6::kNV12_Y, fmt6::kNV12_Y, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, kFlagYuv},
    {"A8_UNORM", kNoFormat, fmt6::kA8_UNORM, fmt6::kA8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"L8_UNORM", kNoFormat, fmt6::k8_UNORM, fmt6::k8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"L8_SRGB", kNoFormat, fmt6::k8_UNORM, fmt6::k8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, kFlagSrgb},
    {"L8_SNORM", kNoFormat, fmt6::k8_SNORM, fmt6::k8_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"I8_UNORM", kNoFormat, fmt6::k8_UNORM, fmt6::k8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"I8_SNORM", kNoFormat, fmt6::k8_SNORM, fmt6::k8_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"A8_UINT", kNoFormat, fmt6::k8_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"A8_SINT", kNoFormat, fmt6::k8_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"L8_UINT", kNoFormat, fmt6::k8_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"L8_SINT", kNoFormat, fmt6::k8_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"I8_UINT", kNoFormat, fmt6::k8_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"I8_SINT", kNoFormat, fmt6::k8_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, 0},
    {"S8_UINT", kNoFormat, fmt6::k8_UINT, fmt6::k8_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 1, {1, 0, 0}, kFlagStencil},
    {"R16_UNORM", fmt6::k16_UNORM, fmt6::k16_UNORM, fmt6::k16_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"R16_SNORM", fmt6::k16_SNORM, fmt6::k16_SNORM, fmt6::k16_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"R16_UINT", fmt6::k16_UINT, fmt6::k16_UINT, fmt6::k16_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"R16_SINT", fmt6::k16_SINT, fmt6::k16_SINT, fmt6::k16_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"R16_USCALED", fmt6::k16_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, kFlagScaled},
    {"R16_SSCALED", fmt6::k16_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, kFlagScaled},
    {"R16_FLOAT", fmt6::k16_FLOAT, fmt6::k16_FLOAT, fmt6::k16_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"Z16_UNORM", kNoFormat, fmt6::k16_UNORM, fmt6::k16_UNORM, swap::kWZYX, depth::kDEPTH6_16, 2, 1, 1, 1, 1, {2, 0, 0}, kFlagDepth},
    {"A16_UNORM", kNoFormat, fmt6::k16_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"A16_SNORM", kNoFormat, fmt6::k16_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"A16_UINT", kNoFormat, fmt6::k16_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"A16_SINT", kNoFormat, fmt6::k16_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"A16_FLOAT", kNoFormat, fmt6::k16_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"L16_UNORM", kNoFormat, fmt6::k16_UNORM, fmt6::k16_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"L16_SNORM", kNoFormat, fmt6::k16_SNORM, fmt6::k16_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"L16_UINT", kNoFormat, fmt6::k16_UINT, fmt6::k16_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"L16_SINT", kNoFormat, fmt6::k16_SINT, fmt6::k16_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"L16_FLOAT", kNoFormat, fmt6::k16_FLOAT, fmt6::k16_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"I16_UNORM", kNoFormat, fmt6::k16_UNORM, fmt6::k16_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"I16_SNORM", kNoFormat, fmt6::k16_SNORM, fmt6::k16_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"I16_UINT", kNoFormat, fmt6::k16_UINT, fmt6::k16_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"I16_SINT", kNoFormat, fmt6::k16_SINT, fmt6::k16_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"I16_FLOAT", kNoFormat, fmt6::k16_FLOAT, fmt6::k16_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 1, {2, 0, 0}, 0},
    {"R8G8_UNORM", fmt6::k8_8_UNORM, fmt6::k8_8_UNORM, fmt6::k8_8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"R8G8_SNORM", fmt6::k8_8_SNORM, fmt6::k8_8_SNORM, fmt6::k8_8_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"R8G8_UINT", fmt6::k8_8_UINT, fmt6::k8_8_UINT, fmt6::k8_8_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"R8G8_SINT", fmt6::k8_8_SINT, fmt6::k8_8_SINT, fmt6::k8_8_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"R8G8_USCALED", fmt6::k8_8_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagScaled | kFlagTwoChannel8},
    {"R8G8_SSCALED", fmt6::k8_8_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagScaled | kFlagTwoChannel8},
    {"R8G8_SRGB", kNoFormat, fmt6::k8_8_UNORM, fmt6::k8_8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagSrgb | kFlagTwoChannel8},
    {"L8A8_UNORM", kNoFormat, fmt6::k8_8_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"L8A8_SNORM", kNoFormat, fmt6::k8_8_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"L8A8_UINT", kNoFormat, fmt6::k8_8_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"L8A8_SINT", kNoFormat, fmt6::k8_8_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 2, 1, {2, 0, 0}, kFlagTwoChannel8},
    {"R5G6B5_UNORM", kNoFormat, fmt6::k5_6_5_UNORM, fmt6::k5_6_5_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 3, 1, {2, 0, 0}, 0},
    {"B5G6R5_UNORM", kNoFormat, fmt6::k5_6_5_UNORM, fmt6::k5_6_5_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 2, 1, 1, 3, 1, {2, 0, 0}, 0},
    {"R5G5B5A1_UNORM", kNoFormat, fmt6::k5_5_5_1_UNORM, fmt6::k5_5_5_1_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"B5G5R5A1_UNORM", kNoFormat, fmt6::k5_5_5_1_UNORM, fmt6::k5_5_5_1_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"B5G5R5X1_UNORM", kNoFormat, fmt6::k5_5_5_1_UNORM, fmt6::k5_5_5_1_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 2, 1, 1, 3, 1, {2, 0, 0}, 0},
    {"A1R5G5B5_UNORM", kNoFormat, fmt6::k5_5_5_1_UNORM, fmt6::k5_5_5_1_UNORM, swap::kZYXW, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"A1B5G5R5_UNORM", kNoFormat, fmt6::k5_5_5_1_UNORM, fmt6::k5_5_5_1_UNORM, swap::kXYZW, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"R4G4B4A4_UNORM", kNoFormat, fmt6::k4_4_4_4_UNORM, fmt6::k4_4_4_4_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"B4G4R4A4_UNORM", kNoFormat, fmt6::k4_4_4_4_UNORM, fmt6::k4_4_4_4_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"A4R4G4B4_UNORM", kNoFormat, fmt6::k4_4_4_4_UNORM, fmt6::k4_4_4_4_UNORM, swap::kZYXW, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"A4B4G4R4_UNORM", kNoFormat, fmt6::k4_4_4_4_UNORM, fmt6::k4_4_4_4_UNORM, swap::kXYZW, depth::kDEPTH6_NONE, 2, 1, 1, 4, 1, {2, 0, 0}, 0},
    {"R8G8B8_UNORM", fmt6::k8_8_8_UNORM, fmt6::k8_8_8_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"R8G8B8_SNORM", fmt6::k8_8_8_SNORM, fmt6::k8_8_8_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"R8G8B8_UINT", fmt6::k8_8_8_UINT, fmt6::k8_8_8_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"R8G8B8_SINT", fmt6::k8_8_8_SINT, fmt6::k8_8_8_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"R8G8B8_USCALED", fmt6::k8_8_8_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, kFlagScaled},
    {"R8G8B8_SSCALED", fmt6::k8_8_8_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, kFlagScaled},
    {"B8G8R8_UNORM", fmt6::k8_8_8_UNORM, fmt6::k8_8_8_UNORM, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"B8G8R8_SNORM", fmt6::k8_8_8_SNORM, fmt6::k8_8_8_SNORM, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"B8G8R8_UINT", fmt6::k8_8_8_UINT, fmt6::k8_8_8_UINT, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"B8G8R8_SINT", fmt6::k8_8_8_SINT, fmt6::k8_8_8_SINT, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 3, 1, 1, 3, 1, {3, 0, 0}, 0},
    {"R32_UNORM", fmt6::k32_UNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"R32_SNORM", fmt6::k32_SNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"R32_UINT", fmt6::k32_UINT, fmt6::k32_UINT, fmt6::k32_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"R32_SINT", fmt6::k32_SINT, fmt6::k32_SINT, fmt6::k32_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"R32_USCALED", fmt6::k32_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, kFlagScaled},
    {"R32_SSCALED", fmt6::k32_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, kFlagScaled},
    {"R32_FLOAT", fmt6::k32_FLOAT, fmt6::k32_FLOAT, fmt6::k32_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"R32_FIXED", fmt6::k32_FIXED, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"A32_UINT", kNoFormat, fmt6::k32_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"A32_SINT", kNoFormat, fmt6::k32_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"A32_FLOAT", kNoFormat, fmt6::k32_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"L32_UINT", kNoFormat, fmt6::k32_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"L32_SINT", kNoFormat, fmt6::k32_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"L32_FLOAT", kNoFormat, fmt6::k32_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"I32_UINT", kNoFormat, fmt6::k32_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"I32_SINT", kNoFormat, fmt6::k32_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"I32_FLOAT", kNoFormat, fmt6::k32_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 1, 1, {4, 0, 0}, 0},
    {"R16G16_UNORM", fmt6::k16_16_UNORM, fmt6::k16_16_UNORM, fmt6::k16_16_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"R16G16_SNORM", fmt6::k16_16_SNORM, fmt6::k16_16_SNORM, fmt6::k16_16_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"R16G16_UINT", fmt6::k16_16_UINT, fmt6::k16_16_UINT, fmt6::k16_16_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"R16G16_SINT", fmt6::k16_16_SINT, fmt6::k16_16_SINT, fmt6::k16_16_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"R16G16_USCALED", fmt6::k16_16_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, kFlagScaled},
    {"R16G16_SSCALED", fmt6::k16_16_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, kFlagScaled},
    {"R16G16_FLOAT", fmt6::k16_16_FLOAT, fmt6::k16_16_FLOAT, fmt6::k16_16_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"L16A16_UNORM", kNoFormat, fmt6::k16_16_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"L16A16_SNORM", kNoFormat, fmt6::k16_16_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"L16A16_UINT", kNoFormat, fmt6::k16_16_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"L16A16_SINT", kNoFormat, fmt6::k16_16_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"L16A16_FLOAT", kNoFormat, fmt6::k16_16_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"R8G8B8A8_UNORM", fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R8G8B8X8_UNORM", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"R8G8B8A8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagSrgb},
    {"R8G8B8X8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, kFlagSrgb},
    {"R8G8B8A8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R8G8B8X8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"R8G8B8A8_UINT", fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R8G8B8A8_SINT", fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R8G8B8A8_USCALED", fmt6::k8_8_8_8_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"R8G8B8A8_SSCALED", fmt6::k8_8_8_8_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"B8G8R8A8_UNORM", fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B8G8R8X8_UNORM", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"B8G8R8A8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagSrgb},
    {"B8G8R8X8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, kFlagSrgb},
    {"B8G8R8A8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B8G8R8A8_UINT", fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B8G8R8A8_SINT", fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B8G8R8A8_USCALED", fmt6::k8_8_8_8_UINT, kNoFormat, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"B8G8R8A8_SSCALED", fmt6::k8_8_8_8_SINT, kNoFormat, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"A8B8G8R8_UNORM", fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"X8B8G8R8_UNORM", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"A8B8G8R8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagSrgb},
    {"X8B8G8R8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, kFlagSrgb},
    {"A8B8G8R8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"X8B8G8R8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"A8B8G8R8_UINT", fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"X8B8G8R8_SINT", fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, swap::kXYZW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"A8R8G8B8_UNORM", fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"X8R8G8B8_UNORM", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"A8R8G8B8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagSrgb},
    {"X8R8G8B8_SRGB", kNoFormat, fmt6::k8_8_8_8_UNORM, fmt6::k8_8_8_8_UNORM, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, kFlagSrgb},
    {"A8R8G8B8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"X8R8G8B8_SNORM", fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, fmt6::k8_8_8_8_SNORM, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"A8R8G8B8_UINT", fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"X8R8G8B8_SINT", fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, fmt6::k8_8_8_8_SINT, swap::kZYXW, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"R10G10B10A2_UNORM", fmt6::k10_10_10_2_UNORM, fmt6::k10_10_10_2_UNORM, fmt6::k10_10_10_2_UNORM_DEST, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B10G10R10A2_UNORM", fmt6::k10_10_10_2_UNORM, fmt6::k10_10_10_2_UNORM, fmt6::k10_10_10_2_UNORM_DEST, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B10G10R10X2_UNORM", kNoFormat, fmt6::k10_10_10_2_UNORM, fmt6::k10_10_10_2_UNORM_DEST, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"R10G10B10A2_SNORM", fmt6::k10_10_10_2_SNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B10G10R10A2_SNORM", fmt6::k10_10_10_2_SNORM, kNoFormat, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R10G10B10A2_UINT", fmt6::k10_10_10_2_UINT, fmt6::k10_10_10_2_UINT, fmt6::k10_10_10_2_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R10G10B10A2_SINT", fmt6::k10_10_10_2_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B10G10R10A2_UINT", fmt6::k10_10_10_2_UINT, fmt6::k10_10_10_2_UINT, fmt6::k10_10_10_2_UINT, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"B10G10R10A2_SINT", fmt6::k10_10_10_2_SINT, kNoFormat, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"R10G10B10A2_USCALED", fmt6::k10_10_10_2_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"B10G10R10A2_USCALED", fmt6::k10_10_10_2_UINT, kNoFormat, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"R10G10B10A2_SSCALED", fmt6::k10_10_10_2_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"B10G10R10A2_SSCALED", fmt6::k10_10_10_2_SINT, kNoFormat, kNoFormat, swap::kWXYZ, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, kFlagScaled},
    {"R11G11B10_FLOAT", fmt6::k11_11_10_FLOAT, fmt6::k11_11_10_FLOAT, fmt6::k11_11_10_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 3, 1, {4, 0, 0}, 0},
    {"R9G9B9E5_FLOAT", kNoFormat, fmt6::k9_9_9_E5_FLOAT, fmt6::k9_9_9_E5_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 4, 1, {4, 0, 0}, 0},
    {"Z24X8_UNORM", kNoFormat, fmt6::kZ24_UNORM_S8_UINT, fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX, depth::kDEPTH6_24_8, 4, 1, 1, 1, 1, {4, 0, 0}, kFlagDepth},
    {"X24S8_UINT", kNoFormat, fmt6::k8_8_8_8_UINT, fmt6::k8_8_8_8_UINT, swap::kWZYX, depth::kDEPTH6_24_8, 4, 1, 1, 1, 1, {4, 0, 0}, kFlagDepth | kFlagStencil},
    {"Z24_UNORM_S8_UINT", kNoFormat, fmt6::kZ24_UNORM_S8_UINT, fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX, depth::kDEPTH6_24_8, 4, 1, 1, 2, 1, {4, 0, 0}, kFlagDepth | kFlagStencil},
    {"Z32_FLOAT", kNoFormat, fmt6::k32_FLOAT, fmt6::k32_FLOAT, swap::kWZYX, depth::kDEPTH6_32, 4, 1, 1, 1, 1, {4, 0, 0}, kFlagDepth},
    {"Z32_FLOAT_S8X24_UINT", kNoFormat, fmt6::k32_FLOAT, fmt6::k32_FLOAT, swap::kWZYX, depth::kDEPTH6_32, 4, 1, 1, 2, 1, {4, 0, 0}, kFlagDepth | kFlagStencil | kFlagSeparateStencil},
    {"X32_S8X24_UINT", kNoFormat, fmt6::k8_UINT, fmt6::k8_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 2, 1, {1, 0, 0}, kFlagStencil | kFlagSeparateStencil},
    {"Z24_UNORM_S8_UINT_AS_R8G8B8A8", kNoFormat, fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, swap::kWZYX, depth::kDEPTH6_NONE, 4, 1, 1, 2, 1, {4, 0, 0}, 0},
    {"R16G16B16_UNORM", fmt6::k16_16_16_UNORM, fmt6::k16_16_16_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, 0},
    {"R16G16B16_SNORM", fmt6::k16_16_16_SNORM, fmt6::k16_16_16_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, 0},
    {"R16G16B16_UINT", fmt6::k16_16_16_UINT, fmt6::k16_16_16_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, 0},
    {"R16G16B16_SINT", fmt6::k16_16_16_SINT, fmt6::k16_16_16_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, 0},
    {"R16G16B16_USCALED", fmt6::k16_16_16_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, kFlagScaled},
    {"R16G16B16_SSCALED", fmt6::k16_16_16_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, kFlagScaled},
    {"R16G16B16_FLOAT", fmt6::k16_16_16_FLOAT, fmt6::k16_16_16_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 6, 1, 1, 3, 1, {6, 0, 0}, 0},
    {"R16G16B16A16_UNORM", fmt6::k16_16_16_16_UNORM, fmt6::k16_16_16_16_UNORM, fmt6::k16_16_16_16_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, 0},
    {"R16G16B16X16_UNORM", fmt6::k16_16_16_16_UNORM, fmt6::k16_16_16_16_UNORM, fmt6::k16_16_16_16_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 3, 1, {8, 0, 0}, 0},
    {"R16G16B16A16_SNORM", fmt6::k16_16_16_16_SNORM, fmt6::k16_16_16_16_SNORM, fmt6::k16_16_16_16_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, 0},
    {"R16G16B16X16_SNORM", fmt6::k16_16_16_16_SNORM, fmt6::k16_16_16_16_SNORM, fmt6::k16_16_16_16_SNORM, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 3, 1, {8, 0, 0}, 0},
    {"R16G16B16A16_UINT", fmt6::k16_16_16_16_UINT, fmt6::k16_16_16_16_UINT, fmt6::k16_16_16_16_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, 0},
    {"R16G16B16X16_UINT", fmt6::k16_16_16_16_UINT, fmt6::k16_16_16_16_UINT, fmt6::k16_16_16_16_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 3, 1, {8, 0, 0}, 0},
    {"R16G16B16A16_SINT", fmt6::k16_16_16_16_SINT, fmt6::k16_16_16_16_SINT, fmt6::k16_16_16_16_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, 0},
    {"R16G16B16X16_SINT", fmt6::k16_16_16_16_SINT, fmt6::k16_16_16_16_SINT, fmt6::k16_16_16_16_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 3, 1, {8, 0, 0}, 0},
    {"R16G16B16A16_USCALED", fmt6::k16_16_16_16_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, kFlagScaled},
    {"R16G16B16A16_SSCALED", fmt6::k16_16_16_16_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, kFlagScaled},
    {"R16G16B16A16_FLOAT", fmt6::k16_16_16_16_FLOAT, fmt6::k16_16_16_16_FLOAT, fmt6::k16_16_16_16_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 4, 1, {8, 0, 0}, 0},
    {"R16G16B16X16_FLOAT", fmt6::k16_16_16_16_FLOAT, fmt6::k16_16_16_16_FLOAT, fmt6::k16_16_16_16_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 3, 1, {8, 0, 0}, 0},
    {"R32G32_UNORM", fmt6::k32_32_UNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"R32G32_SNORM", fmt6::k32_32_SNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"R32G32_UINT", fmt6::k32_32_UINT, fmt6::k32_32_UINT, fmt6::k32_32_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"R32G32_SINT", fmt6::k32_32_SINT, fmt6::k32_32_SINT, fmt6::k32_32_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"R32G32_USCALED", fmt6::k32_32_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, kFlagScaled},
    {"R32G32_SSCALED", fmt6::k32_32_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, kFlagScaled},
    {"R32G32_FLOAT", fmt6::k32_32_FLOAT, fmt6::k32_32_FLOAT, fmt6::k32_32_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"R32G32_FIXED", fmt6::k32_32_FIXED, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"L32A32_UINT", kNoFormat, fmt6::k32_32_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"L32A32_SINT", kNoFormat, fmt6::k32_32_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"L32A32_FLOAT", kNoFormat, fmt6::k32_32_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 1, 1, 2, 1, {8, 0, 0}, 0},
    {"R32G32B32_UNORM", fmt6::k32_32_32_UNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, 0},
    {"R32G32B32_SNORM", fmt6::k32_32_32_SNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, 0},
    {"R32G32B32_UINT", fmt6::k32_32_32_UINT, fmt6::k32_32_32_UINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, 0},
    {"R32G32B32_SINT", fmt6::k32_32_32_SINT, fmt6::k32_32_32_SINT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, 0},
    {"R32G32B32_USCALED", fmt6::k32_32_32_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, kFlagScaled},
    {"R32G32B32_SSCALED", fmt6::k32_32_32_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, kFlagScaled},
    {"R32G32B32_FLOAT", fmt6::k32_32_32_FLOAT, fmt6::k32_32_32_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, 0},
    {"R32G32B32_FIXED", fmt6::k32_32_32_FIXED, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 12, 1, 1, 3, 1, {12, 0, 0}, 0},
    {"R32G32B32A32_UNORM", fmt6::k32_32_32_32_UNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, 0},
    {"R32G32B32A32_SNORM", fmt6::k32_32_32_32_SNORM, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, 0},
    {"R32G32B32A32_UINT", fmt6::k32_32_32_32_UINT, fmt6::k32_32_32_32_UINT, fmt6::k32_32_32_32_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, 0},
    {"R32G32B32X32_UINT", kNoFormat, fmt6::k32_32_32_32_UINT, fmt6::k32_32_32_32_UINT, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 3, 1, {16, 0, 0}, 0},
    {"R32G32B32A32_SINT", fmt6::k32_32_32_32_SINT, fmt6::k32_32_32_32_SINT, fmt6::k32_32_32_32_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, 0},
    {"R32G32B32X32_SINT", kNoFormat, fmt6::k32_32_32_32_SINT, fmt6::k32_32_32_32_SINT, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 3, 1, {16, 0, 0}, 0},
    {"R32G32B32A32_USCALED", fmt6::k32_32_32_32_UINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, kFlagScaled},
    {"R32G32B32A32_SSCALED", fmt6::k32_32_32_32_SINT, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, kFlagScaled},
    {"R32G32B32A32_FLOAT", fmt6::k32_32_32_32_FLOAT, fmt6::k32_32_32_32_FLOAT, fmt6::k32_32_32_32_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, 0},
    {"R32G32B32X32_FLOAT", kNoFormat, fmt6::k32_32_32_32_FLOAT, fmt6::k32_32_32_32_FLOAT, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 3, 1, {16, 0, 0}, 0},
    {"R32G32B32A32_FIXED", fmt6::k32_32_32_32_FIXED, kNoFormat, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 1, 1, 4, 1, {16, 0, 0}, 0},
    {"ETC1_RGB8", kNoFormat, fmt6::kETC1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"ETC2_RGB8", kNoFormat, fmt6::kETC2_RGB8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"ETC2_SRGB8", kNoFormat, fmt6::kETC2_RGB8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"ETC2_RGB8A1", kNoFormat, fmt6::kETC2_RGB8A1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"ETC2_SRGB8A1", kNoFormat, fmt6::kETC2_RGB8A1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"ETC2_RGBA8", kNoFormat, fmt6::kETC2_RGBA8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"ETC2_SRGBA8", kNoFormat, fmt6::kETC2_RGBA8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"ETC2_R11_UNORM", kNoFormat, fmt6::kETC2_R11_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"ETC2_R11_SNORM", kNoFormat, fmt6::kETC2_R11_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"ETC2_RG11_UNORM", kNoFormat, fmt6::kETC2_RG11_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"ETC2_RG11_SNORM", kNoFormat, fmt6::kETC2_RG11_SNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"DXT1_RGB", kNoFormat, fmt6::kDXT1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"DXT1_SRGB", kNoFormat, fmt6::kDXT1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"DXT1_RGBA", kNoFormat, fmt6::kDXT1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"DXT1_SRGBA", kNoFormat, fmt6::kDXT1, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"DXT3_RGBA", kNoFormat, fmt6::kDXT3, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"DXT3_SRGBA", kNoFormat, fmt6::kDXT3, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"DXT5_RGBA", kNoFormat, fmt6::kDXT5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"DXT5_SRGBA", kNoFormat, fmt6::kDXT5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagSrgb},
    {"BPTC_RGBA_UNORM", kNoFormat, fmt6::kBPTC, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagBptc},
    {"BPTC_SRGBA", kNoFormat, fmt6::kBPTC, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagSrgb | kFlagBptc},
    {"BPTC_RGB_FLOAT", kNoFormat, fmt6::kBPTC_FLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagBptc},
    {"BPTC_RGB_UFLOAT", kNoFormat, fmt6::kBPTC_UFLOAT, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagBptc},
    {"RGTC1_UNORM", kNoFormat, fmt6::kRGTC1_UNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"RGTC1_SNORM", kNoFormat, fmt6::kRGTC1_SNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"RGTC2_UNORM", kNoFormat, fmt6::kRGTC2_UNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"RGTC2_SNORM", kNoFormat, fmt6::kRGTC2_SNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"LATC1_UNORM", kNoFormat, fmt6::kRGTC1_UNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"LATC1_SNORM", kNoFormat, fmt6::kRGTC1_SNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 8, 4, 4, 0, 1, {8, 0, 0}, kFlagCompressed},
    {"LATC2_UNORM", kNoFormat, fmt6::kRGTC2_UNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"LATC2_SNORM", kNoFormat, fmt6::kRGTC2_SNORM_FAST, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed},
    {"ASTC_4x4", kNoFormat, fmt6::kASTC_4x4, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_5x4", kNoFormat, fmt6::kASTC_5x4, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 5, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_5x5", kNoFormat, fmt6::kASTC_5x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 5, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_6x5", kNoFormat, fmt6::kASTC_6x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 6, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_6x6", kNoFormat, fmt6::kASTC_6x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 6, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_8x5", kNoFormat, fmt6::kASTC_8x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_8x6", kNoFormat, fmt6::kASTC_8x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_8x8", kNoFormat, fmt6::kASTC_8x8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 8, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_10x5", kNoFormat, fmt6::kASTC_10x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_10x6", kNoFormat, fmt6::kASTC_10x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_10x8", kNoFormat, fmt6::kASTC_10x8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 8, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_10x10", kNoFormat, fmt6::kASTC_10x10, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 10, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_12x10", kNoFormat, fmt6::kASTC_12x10, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 12, 10, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_12x12", kNoFormat, fmt6::kASTC_12x12, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 12, 12, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc},
    {"ASTC_4x4_SRGB", kNoFormat, fmt6::kASTC_4x4, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_5x4_SRGB", kNoFormat, fmt6::kASTC_5x4, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 5, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_5x5_SRGB", kNoFormat, fmt6::kASTC_5x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 5, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_6x5_SRGB", kNoFormat, fmt6::kASTC_6x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 6, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_6x6_SRGB", kNoFormat, fmt6::kASTC_6x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 6, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_8x5_SRGB", kNoFormat, fmt6::kASTC_8x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_8x6_SRGB", kNoFormat, fmt6::kASTC_8x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_8x8_SRGB", kNoFormat, fmt6::kASTC_8x8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 8, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_10x5_SRGB", kNoFormat, fmt6::kASTC_10x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_10x6_SRGB", kNoFormat, fmt6::kASTC_10x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_10x8_SRGB", kNoFormat, fmt6::kASTC_10x8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 8, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_10x10_SRGB", kNoFormat, fmt6::kASTC_10x10, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 10, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_12x10_SRGB", kNoFormat, fmt6::kASTC_12x10, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 12, 10, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_12x12_SRGB", kNoFormat, fmt6::kASTC_12x12, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 12, 12, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagSrgb},
    {"ASTC_4x4_FLOAT", kNoFormat, fmt6::kASTC_4x4, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 4, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_5x4_FLOAT", kNoFormat, fmt6::kASTC_5x4, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 5, 4, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_5x5_FLOAT", kNoFormat, fmt6::kASTC_5x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 5, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_6x5_FLOAT", kNoFormat, fmt6::kASTC_6x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 6, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_6x6_FLOAT", kNoFormat, fmt6::kASTC_6x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 6, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_8x5_FLOAT", kNoFormat, fmt6::kASTC_8x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_8x6_FLOAT", kNoFormat, fmt6::kASTC_8x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_8x8_FLOAT", kNoFormat, fmt6::kASTC_8x8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 8, 8, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_10x5_FLOAT", kNoFormat, fmt6::kASTC_10x5, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 5, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_10x6_FLOAT", kNoFormat, fmt6::kASTC_10x6, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 6, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_10x8_FLOAT", kNoFormat, fmt6::kASTC_10x8, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 8, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_10x10_FLOAT", kNoFormat, fmt6::kASTC_10x10, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 10, 10, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_12x10_FLOAT", kNoFormat, fmt6::kASTC_12x10, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 12, 10, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"ASTC_12x12_FLOAT", kNoFormat, fmt6::kASTC_12x12, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 16, 12, 12, 0, 1, {16, 0, 0}, kFlagCompressed | kFlagAstc | kFlagAstcFloat},
    {"G8B8_G8R8_UNORM", kNoFormat, fmt6::kR8G8R8B8_422_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 2, 1, 3, 1, {4, 0, 0}, kFlagYuv},
    {"B8G8_R8G8_UNORM", kNoFormat, fmt6::kG8R8B8R8_422_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 4, 2, 1, 3, 1, {4, 0, 0}, kFlagYuv},
    {"NV12", kNoFormat, fmt6::kNV12_4R, fmt6::kNV12_4R, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 2, {1, 2, 0}, kFlagYuv},
    {"YUYV", kNoFormat, fmt6::kR8G8R8B8_422_UNORM, fmt6::kR8G8R8B8_422_UNORM, swap::kWZYX, depth::kDEPTH6_NONE, 4, 2, 1, 3, 1, {4, 0, 0}, kFlagYuv},
    {"R8_G8B8_420_UNORM", kNoFormat, fmt6::kR8_G8B8_2PLANE_420_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 2, {1, 2, 0}, kFlagYuv},
    {"G8_B8R8_420_UNORM", kNoFormat, fmt6::kR8_G8B8_2PLANE_420_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 2, {1, 2, 0}, kFlagYuv},
    {"G8_B8_R8_420_UNORM", kNoFormat, fmt6::kR8_G8_B8_3PLANE_420_UNORM, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 1, 1, 1, 1, 3, {1, 1, 1}, kFlagYuv},
    {"X6R10_X6G10X6B10_420_UNORM", kNoFormat, fmt6::kP010, kNoFormat, swap::kWZYX, depth::kDEPTH6_NONE, 2, 1, 1, 1, 2, {2, 4, 0}, kFlagYuv},
};
static_assert(sizeof(kFormatRows) / sizeof(kFormatRows[0]) == static_cast<unsigned>(ApiFormat::Count));

}  // namespace hardware::adreno_a6xx::formats

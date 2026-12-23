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

// The colour-space converters of the DPU (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.8): one register layout shared by the VIG pipes
// (8-bit CSC of QSEED2-class pipes, 10-bit CSC of QSEED3/3LITE/4 pipes), the CDM and the writeback block, and the default BT.601
// limited-range tables of the document.
//
// Layout from the start of the matrix block: nine S4.9 coefficients, two per register (`c[2i] | c[2i+1] << 16`, each 13 bits) at
// +0x00 .. +0x10; pre-clamps at +0x14 .. +0x1c and post-clamps at +0x20 .. +0x28 (`low << shift | high`, shift 8 for the 8-bit CSC and
// 16 for the 10-bit one); pre-biases at +0x2c .. +0x34 and post-biases at +0x38 .. +0x40.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::qcom_display {

namespace csc_reg {
inline constexpr uint32_t kMatrix = 0x00, kPreClamp = 0x14, kPostClamp = 0x20, kPreBias = 0x2c, kPostBias = 0x38;
inline constexpr uint32_t kBlockBytes = 0x44;
inline constexpr uint32_t kCoefficientMask = 0x1fff;      // 13-bit signed S4.9
inline constexpr uint32_t kClampShift8 = 8, kClampShift10 = 16;
// The 10-bit CSC block of a VIG pipe (pipe + csc_base): its own OP register, the matrix 4 bytes later.
inline constexpr uint32_t kCsc10OpMode = 0x0, kCsc10MatrixOffset = 4;
inline constexpr uint32_t kCsc10Enable = 1u << 0, kCsc10SourceYuv = 1u << 1;
// The 8-bit CSC of a QSEED2-class VIG pipe: enable bits in VIG_OP_MODE at the scaler base (pipe + 0x200).
inline constexpr uint32_t kVigOpCscEnable = 1u << 17, kVigOpCscSourceYuv = 1u << 18, kVigOpCscDestinationYuv = 1u << 19;
inline constexpr uint32_t kVigOpCscMask = kVigOpCscEnable | kVigOpCscSourceYuv | kVigOpCscDestinationYuv;
}  // namespace csc_reg

// One conversion. Coefficients are S4.9 in the low 13 bits (0x200 = 1.0; a negative value such as 0x1f37 is its 13-bit two's
// complement). Clamps are (low, high) per component; biases are written as the table holds them.
struct CscMatrix {
  uint16_t coefficient[9];
  uint16_t pre_clamp[6];
  uint16_t post_clamp[6];
  uint16_t pre_bias[3];
  uint16_t post_bias[3];
};

enum class CscPrecision : uint8_t { Bits8, Bits10 };

// The DPU tables of 5.8.
const CscMatrix& csc_yuv_to_rgb_8bit();     // QSEED2-class VIG pipes
const CscMatrix& csc_yuv_to_rgb_10bit();    // QSEED3/3LITE/4 VIG pipes
const CscMatrix& csc_rgb_to_yuv_10bit();    // CDM (DP YUV output, writeback)

// The S4.9 register value of an S15.16 coefficient (`value >> 7`, cut to 13 bits; an arithmetic shift keeps the sign).
constexpr uint16_t csc_coefficient_from_s15_16(int32_t value) {
  return static_cast<uint16_t>(static_cast<uint32_t>(value >> 7) & csc_reg::kCoefficientMask);
}

// Writes the matrix block (17 registers, in offset order) at `base`.
void write_csc(driver::IRegisterSpace& space, uint32_t base, const CscMatrix& matrix, CscPrecision precision);

}  // namespace hardware::qcom_display

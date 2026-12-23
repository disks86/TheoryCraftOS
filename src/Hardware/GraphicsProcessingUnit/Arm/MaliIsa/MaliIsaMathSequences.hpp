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

#pragma once

#include <stdint.h>

// The constants of the LG2, SIN and COS sequences the Valhall and Bifrost back ends emit.
//
// MaliShaderIsa.md gives the encodings of the table instructions (FLOG_TABLE, FSIN_TABLE, FCOS_TABLE, FLOGD) but not the values they return
// beyond the notes of section 8.9, so the back ends do not use them: both functions are computed from operations whose behaviour the document
// does state (FMA, FADD, FMIN/FMAX, FROUND, FRCP, the integer ALU, CSEL, S32_TO_F32). The values are IEEE-754 single-precision bit patterns, so
// that the kernel (built without floating point on AArch64) needs no float arithmetic to produce them.
//
// log2(x), x > 0 finite: a denormal x is first scaled by 2^24 (and 24 subtracted from the exponent); x = m * 2^e with m in [1, 2) read from the
// bits; m above sqrt(2) is halved (and e incremented), so m is in [sqrt(2)/2, sqrt(2)]; with s = (m - 1) / (m + 1), |s| <= 0.1716,
//   log2(m) = (2 / ln 2) * atanh(s) = s * (c1 + c3 s^2 + c5 s^4 + c7 s^6 + c9 s^8) + O(s^11),   ck = 2 / (k ln 2),
// a truncation error below 2e-9. Zero gives -infinity, a negative number or NaN gives NaN, +infinity gives +infinity.
//
// sin(x) and cos(x): t = x / (2 pi), u = t - round(t) in [-0.5, 0.5]; sin(2 pi u) = sin(2 pi w) with w = max(min(u, 0.5 - u), -0.5 - u) in
// [-0.25, 0.25] (the reflections sin(pi - a) = sin(a) and sin(-pi - a) = sin(a)), cos(2 pi u) = sin(2 pi (0.25 - |u|)); then with y = 2 pi w in
// [-pi/2, pi/2], sin(y) = y + y^3 (s3 + s5 y^2 + s7 y^4 + s9 y^6 + s11 y^8) + O(y^13), the Taylor series, a truncation error below 6e-8.
// An infinite or NaN x gives NaN (infinity - infinity).
namespace hardware::mali_isa::math {

constexpr uint32_t kOne = 0x3F800000u;             // 1.0
constexpr uint32_t kHalf = 0x3F000000u;            // 0.5
constexpr uint32_t kQuarter = 0x3E800000u;         // 0.25
constexpr uint32_t kTwoPow24 = 0x4B800000u;        // 2^24
constexpr uint32_t kMinusTwentyFour = 0xC1C00000u; // -24.0
constexpr uint32_t kSmallestNormal = 0x00800000u;  // 2^-126
constexpr uint32_t kSqrtTwo = 0x3FB504F3u;         // sqrt(2)
constexpr uint32_t kPositiveInfinity = 0x7F800000u;
constexpr uint32_t kNegativeInfinity = 0xFF800000u;
constexpr uint32_t kQuietNan = 0x7FC00000u;
constexpr uint32_t kMantissaMask = 0x007FFFFFu;
constexpr uint32_t kExponentBias = 127;
constexpr uint32_t kMantissaBits = 23;

// 2 / (k ln 2) for k = 9, 7, 5, 3, 1 (the Horner order).
constexpr uint32_t kLog2Coefficients[] = {0x3EA4258Au, 0x3ED30BB1u, 0x3F13BB63u, 0x3F76384Fu, 0x4038AA3Bu};

constexpr uint32_t kInverseTwoPi = 0x3E22F983u;    // 1 / (2 pi)
constexpr uint32_t kTwoPi = 0x40C90FDBu;           // 2 pi
// (-1)^((k - 1) / 2) / k! for k = 11, 9, 7, 5, 3 (the Horner order).
constexpr uint32_t kSineCoefficients[] = {0xB2D7322Bu, 0x3638EF1Du, 0xB9500D01u, 0x3C088889u, 0xBE2AAAABu};

}  // namespace hardware::mali_isa::math

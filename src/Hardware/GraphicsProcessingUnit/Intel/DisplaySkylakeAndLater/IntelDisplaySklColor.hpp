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

// Pipe and plane colour management (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.13):
//
//   encoding       the CSC coefficient format (sign, exponent, 9-bit mantissa), the 13-bit two's complement offsets, the LUT entry
//                  formats (8-bit, 10-bit, 12.4, u0.16/u0.24), the limited-range compression of a gamma LUT
//   matrices       identity, full to limited range, BT.709 RGB to limited YCbCr, the plane input CSCs (BT.601/709/2020), a user CTM
//   plan_color()   the mode choice of 12.13.4 for a pipe: GAMMA_MODE, PIPE_CSC_MODE, the pre-11 bottom-colour and plane bits, which
//                  matrices and LUTs to load and how
//   IntelDisplaySklColor   the register writes: CSC (unarmed), LUTs through their index registers, the 3D LUT, the arming registers,
//                  the version 11 disarm read, the plane input CSC and the plane colour pipeline LUTs
//
// No floating point: a CTM comes as DRM's S31.32 sign-magnitude values. Not synchronised: a pipe's colour state belongs to its commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

struct LutEntry {
  uint16_t red = 0, green = 0, blue = 0;
};

namespace color {
// 12.13.2: a coefficient from an S31.32 sign-magnitude value (|c| >= 4 saturates).
[[nodiscard]] uint16_t csc_coefficient(uint64_t s31_32);
// The same after multiplying by num/den (219/255 for limited range on versions 9-10).
[[nodiscard]] uint16_t csc_coefficient_scaled(uint64_t s31_32, uint32_t num, uint32_t den);
// An offset in 1/4096 of full scale, as 13-bit two's complement (clamped to -4096..4095).
[[nodiscard]] constexpr uint32_t csc_offset(int32_t units) {
  const int32_t clamped = units < -4096 ? -4096 : units > 4095 ? 4095 : units;
  return uint32_t(clamped) & 0x1FFFu;
}
// A 16-bit channel value rounded to `bits` (DRM's extraction rule: round to nearest, saturate).
[[nodiscard]] constexpr uint32_t extract(uint16_t value, uint32_t bits) {
  const uint32_t shift = 16 - bits;
  const uint32_t rounded = (uint32_t(value) + (shift ? 1u << (shift - 1) : 0u)) >> shift;
  const uint32_t top = (1u << bits) - 1;
  return rounded > top ? top : rounded;
}
[[nodiscard]] constexpr uint32_t lut_8bit(const LutEntry& e) { return extract(e.red, 8) << 16 | extract(e.green, 8) << 8 | extract(e.blue, 8); }
[[nodiscard]] constexpr uint32_t lut_10bit(const LutEntry& e) { return extract(e.red, 10) << 20 | extract(e.green, 10) << 10 | extract(e.blue, 10); }
// The 12.4 format: the low 6 bits of each channel, then the high 10.
[[nodiscard]] constexpr uint32_t lut_12p4_low(const LutEntry& e) {
  return uint32_t(e.red & 0x3Fu) << 24 | uint32_t(e.green & 0x3Fu) << 14 | uint32_t(e.blue & 0x3Fu) << 4;
}
[[nodiscard]] constexpr uint32_t lut_12p4_high(const LutEntry& e) { return uint32_t(e.red >> 6) << 20 | uint32_t(e.green >> 6) << 10 | uint32_t(e.blue >> 6); }
// 12.13.4: a value compressed into 16-235 (limited range through the gamma LUT).
[[nodiscard]] constexpr uint16_t limited(uint16_t v) { return uint16_t(uint32_t(v) * (219u << 8) / 0xFFFFu + (16u << 8)); }
// `out.size()` entries picked evenly from `in` (the first and last kept). False when `in` is empty.
[[nodiscard]] bool resample(ArrayView<const LutEntry> in, ArrayView<LutEntry> out);
}  // namespace color

// Coefficients in register order RY, GY, BY, RU, GU, BU, RV, GV, BV; offsets high, medium, low (R, G, B).
struct CscMatrix {
  uint16_t coeff[9] = {};
  uint16_t pre[3] = {};
  uint16_t post[3] = {};
};
namespace csc {
inline constexpr CscMatrix kIdentity{{0x7800, 0, 0, 0, 0x7800, 0, 0, 0, 0x7800}, {0, 0, 0}, {0, 0, 0}};
inline constexpr CscMatrix kFullToLimited{{0xDB0, 0, 0, 0, 0xDB0, 0, 0, 0, 0xDB0}, {0, 0, 0}, {0x100, 0x100, 0x100}};
inline constexpr CscMatrix kBt709ToLimitedYcbcr{{0x1E08, 0x9CC0, 0xB528, 0x2BA8, 0x09D8, 0x37E8, 0xBCE8, 0x9AD8, 0x1E08}, {0, 0, 0}, {0x800, 0x100, 0x800}};
inline constexpr CscMatrix kPlaneBt601{{0x7AF8, 0x7800, 0, 0x8B28, 0x7800, 0x9AC0, 0, 0x7800, 0x7DD8}, {0x1800, 0, 0x1800}, {0, 0, 0}};
inline constexpr CscMatrix kPlaneBt709{{0x7C98, 0x7800, 0, 0x9EF8, 0x7800, 0xAC00, 0, 0x7800, 0x7ED8}, {0x1800, 0, 0x1800}, {0, 0, 0}};
inline constexpr CscMatrix kPlaneBt2020{{0x7BC8, 0x7800, 0, 0x8928, 0x7800, 0xAA88, 0, 0x7800, 0x7F10}, {0x1800, 0, 0x1800}, {0, 0, 0}};
// A user CTM (S31.32 sign-magnitude, row-major R, G, B outputs). `limited`: scaled by 219/255 with the limited-range post-offsets.
[[nodiscard]] CscMatrix from_ctm(const uint64_t (&ctm)[9], bool limited);
}  // namespace csc

// What a pipe's colour state asks for.
struct ColorRequest {
  uint32_t degamma_size = 0;   // 0: none
  uint32_t gamma_size = 0;     // 0: none
  bool ctm = false;
  bool ycbcr_output = false;
  bool limited_range = false;  // RGB output in 16-235
  bool c8_plane = false;       // a palette plane is active
};

enum class GammaLoad : uint8_t { None, Legacy8, Bit10, Split, MultiSegment };
enum class CscLoad : uint8_t { None, Identity, Ctm, CtmLimited, FullToLimited, Bt709 };

struct ColorPlan {
  bool valid = false;
  uint32_t gamma_mode = 0;     // GAMMA_MODE
  uint32_t csc_mode = 0;       // PIPE_CSC_MODE
  uint32_t bottom_bits = 0;    // SKL_BOTTOM_COLOR bits 31/30 (before version 11)
  bool plane_gamma = false, plane_csc = false;   // PLANE_CTL / PLANE_COLOR_CTL bits 30 / 23 (before version 11)
  GammaLoad gamma = GammaLoad::None;
  bool degamma = false;          // load the degamma LUT (10+)
  bool linear_degamma = false;   // version 10: a CSC without degamma loads a linear ramp
  bool gamma_as_degamma = false; // version 10: YCbCr output with only gamma moves it before the CSC
  bool compress_gamma = false;   // limited range through the gamma LUT
  CscLoad pipe_csc = CscLoad::None;
  CscLoad output_csc = CscLoad::None;   // 11+
};

// 12.13.4 for this version; plan.valid false for a combination the hardware cannot do (YCbCr with a CTM, YCbCr with degamma and
// gamma on 9-10) or a LUT size the version does not take.
[[nodiscard]] ColorPlan plan_color(const DisplayInfo& info, const ColorRequest& request);
// The LUT sizes the hardware takes.
[[nodiscard]] uint32_t degamma_entries(const DisplayInfo& info);   // 33 (10-12), 129 (13+), 0 (9)
[[nodiscard]] uint32_t degamma_hw_entries(const DisplayInfo& info);   // with the 1.0 padding: 35, 131
inline constexpr uint32_t kMultiSegmentPoints = 8 * 128 * 256 + 1;
inline constexpr uint32_t kLut3dEntries = 17 * 17 * 17;

enum class [[nodiscard]] ColorStatus : uint8_t { Ok, BadSize, NoSuchUnit, Busy };

class IntelDisplaySklColor {
 public:
  // Registers (pipe A; CSC and 3D LUT +0x100 per pipe, LUTs and GAMMA_MODE +0x800, SKL_BOTTOM_COLOR +0x1000).
  static constexpr uint32_t kCscCoeff = 0x49010, kCscMode = 0x49028, kCscPreoff = 0x49030, kCscPostoff = 0x49040;
  static constexpr uint32_t kOutputCscCoeff = 0x49050, kOutputCscPreoff = 0x49068, kOutputCscPostoff = 0x49074;
  static constexpr uint32_t kLut3dCtl = 0x490A4, kLut3dIndex = 0x490A8, kLut3dData = 0x490AC;
  static constexpr uint32_t kLgcPalette = 0x4A000, kPrecPalIndex = 0x4A400, kPrecPalData = 0x4A404, kMultiSegIndex = 0x4A408,
                            kMultiSegData = 0x4A40C, kGcMax = 0x4A410, kExtGcMax = 0x4A420, kExt2GcMax = 0x4A430, kGammaMode = 0x4A480,
                            kPreCscGamcIndex = 0x4A484, kPreCscGamcData = 0x4A488;
  static constexpr uint32_t kBottomColor = 0x70034;
  static constexpr uint32_t kPlaneInputCscCoeff = 0x701E0, kPlaneInputCscPreoff = 0x701F8, kPlaneInputCscPostoff = 0x70204;
  static constexpr uint32_t kPlanePreCscGamcIndex = 0x701D0, kPlanePreCscGamcData = 0x701D4, kPlanePostCscGamcIndexEnh = 0x701D8,
                            kPlanePostCscGamcDataEnh = 0x701DC, kPlanePostCscGamcIndex = 0x704D8, kPlanePostCscGamcData = 0x704DC;
  static constexpr uint32_t kPlaneCscCoeff = 0x70210, kPlaneCscPreoff = 0x70228, kPlaneCscPostoff = 0x70234;
  // Fields
  static constexpr uint32_t kPalSplit = 1u << 31, kPalAutoIncrement = 1u << 15, kGamcAutoIncrement = 1u << 10, kLut3dAutoIncrement = 1u << 13;
  static constexpr uint32_t kGammaPreCscEnable = 1u << 31, kGammaPostCscEnable = 1u << 30;
  static constexpr uint32_t kGammaMode8 = 0, kGammaMode10 = 1, kGammaMode12 = 2, kGammaModeSplitOrMultiSegment = 3;
  static constexpr uint32_t kCscEnable = 1u << 31, kOutputCscEnable = 1u << 30, kCscBeforeGamma = 1u << 1;
  static constexpr uint32_t kBottomGammaEnable = 1u << 31, kBottomCscEnable = 1u << 30;
  static constexpr uint32_t kLut3dEnable = 1u << 31, kLut3dReady = 1u << 30, kLut3dBindingShift = 22;
  static constexpr uint32_t kOne16 = 1u << 16, kOne24 = 1u << 24;

  IntelDisplaySklColor(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  static constexpr uint32_t csc_reg(uint32_t base, uint8_t pipe) { return base + 0x100u * pipe; }
  static constexpr uint32_t lut_reg(uint32_t base, uint8_t pipe) { return base + 0x800u * pipe; }

  // The pipe CSC and (11+) output CSC, written unarmed.
  [[nodiscard]] ColorStatus write_pipe_csc(uint8_t pipe, const CscMatrix& matrix);
  [[nodiscard]] ColorStatus write_output_csc(uint8_t pipe, const CscMatrix& matrix);
  // The arming registers: GAMMA_MODE, PIPE_CSC_MODE, SKL_BOTTOM_COLOR (the plan's bits and a 10:10:10 background).
  [[nodiscard]] ColorStatus write_arming(uint8_t pipe, const ColorPlan& plan, uint32_t background_10bpc = 0);
  // Version 11: a read of PIPE_CSC_PREOFF_HI disarms the self-arming CSC registers after an update latched (no-op elsewhere).
  void disarm_csc(uint8_t pipe);
  // Version 9 with PSR: the CSC must be written in the arming phase, after PSR exit.
  [[nodiscard]] bool csc_written_when_arming(bool psr) const { return info_.version == 9 && psr; }

  // Pipe LUTs (12.13.3). The index registers end at 0.
  [[nodiscard]] ColorStatus load_legacy(uint8_t pipe, ArrayView<const LutEntry> lut, bool compress, bool through_dsb = false);
  [[nodiscard]] ColorStatus load_10bit(uint8_t pipe, ArrayView<const LutEntry> lut, bool compress);
  // Version 9 split: both halves resampled to 512 entries.
  [[nodiscard]] ColorStatus load_split(uint8_t pipe, ArrayView<const LutEntry> degamma, ArrayView<const LutEntry> gamma, bool compress);
  // Version 10+ degamma: the green channel of degamma_entries() entries, padded with 1.0.
  [[nodiscard]] ColorStatus load_degamma(uint8_t pipe, ArrayView<const LutEntry> lut);
  [[nodiscard]] ColorStatus load_linear_degamma(uint8_t pipe);
  // Versions 11-12: the 262145-point curve as super-fine, fine and coarse segments.
  [[nodiscard]] ColorStatus load_multi_segment(uint8_t pipe, ArrayView<const LutEntry> lut, bool compress);
  // Version 12+, pipes A/B: 4913 entries; Busy while the hardware still loads the previous table. binding: 0 pipe, 1-3 plane 1-3.
  [[nodiscard]] ColorStatus load_3d(uint8_t pipe, ArrayView<const LutEntry> lut, uint8_t binding);

  // Plane input CSC (HDR planes 1-3, version 11+).
  [[nodiscard]] ColorStatus write_plane_input_csc(uint8_t pipe, uint8_t plane, const CscMatrix& matrix);
  // Plane colour pipeline (HDR planes 1-3, version 12+): CSC, pre-CSC LUT (128 u0.24 + 3 extended), post-CSC LUT (32 u0.24 + 3).
  [[nodiscard]] ColorStatus write_plane_csc(uint8_t pipe, uint8_t plane, const CscMatrix& matrix);
  [[nodiscard]] ColorStatus load_plane_pre_csc(uint8_t pipe, uint8_t plane, ArrayView<const uint32_t> u0_24);   // 128 + 3 entries
  // Post-CSC LUT: HDR planes 1-3 take 32 + 3 u0.24 values (the ENH registers), SDR planes 4+ 32 + 3 u0.16 values.
  [[nodiscard]] ColorStatus load_plane_post_csc(uint8_t pipe, uint8_t plane, ArrayView<const uint32_t> values);
  static constexpr uint32_t plane_reg(uint32_t base, uint8_t pipe, uint8_t plane) { return base + 0x100u * (plane - 1u) + 0x1000u * pipe; }

 private:
  void write_matrix(uint32_t coeff, uint32_t pre, uint32_t post, const CscMatrix& m);
  void write_ext_max(uint8_t pipe);
  bool pipe_ok(uint8_t pipe) const { return info_.has_pipe(pipe); }

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl

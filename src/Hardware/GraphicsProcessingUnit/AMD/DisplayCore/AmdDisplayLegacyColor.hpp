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

// Colour management of DCN 1.0 and 2.x (docs/Hardware/AMD/DisplayCore.md section 11.2): the RAM curves with the older register shape
// (degamma CM_DGAM with its built-in sRGB and xvYCC curves, the DCN 1.0 regamma CM_RGAM, the DCN 2.x DPP blend gamma CM_BLNDGAM and MPC
// output gamma MPCC_OGAM), their memory power, and the DCN 1.0 bias and scale. The matrices of these versions (input CSC, gamut remap,
// DCN 1.0 output CSC, DCN 2.x MPC output CSC) go through AmdDisplayColor::program_matrix.
//
// A curve is loaded into the bank not in use (two banks per LUT), then the mode switches to it at the next update. Every point is a base
// value and the delta to the next one, as signed custom floats (amd_display_build_legacy_pwl). No state is kept: one caller per block
// instance at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColorCurve.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

// The instance is the DPP (Dgam, Rgam, Blndgam) or the MPCC (Ogam). In the order of kAmdLegacyPwlPairs.
enum class AmdDisplayLegacyPwlBlock : uint8_t { Dgam, Rgam, Blndgam, Ogam, Count };
// The built-in curves of CM_DGAM_LUT_MODE and CM_RGAM_LUT_MODE (0 bypass, 1 sRGB, 2 xvYCC); the blend and output gamma have bypass only.
enum class AmdDisplayBuiltinCurve : uint8_t { Bypass = 0, Srgb = 1, Xvycc = 2 };

class AmdDisplayLegacyColor {
 public:
  AmdDisplayLegacyColor(AmdDisplayRegisterMap& map, driver::ITimeSource& time) : map_(map), time_(time) {}

  // Whether this version has the block with the DCN 1.0/2.x register shape.
  [[nodiscard]] bool supported(AmdDisplayLegacyPwlBlock block) const;

  // Load a curve into the bank not in use and return it (0 = A, 1 = B): memory powered (FORCE = 0, STATE = 0 waited), the DPP's CM block
  // out of bypass, write mask 7 with the bank's write select, index 0, the bank's start/slope/end registers per channel and the region
  // pairs, then base and delta of every point (red, green, blue, then their deltas). NotSupported without the block, BadArgument for a
  // program with more regions than the block holds (DGAM: 16) or values wider than the fields; nothing is written then.
  [[nodiscard]] AmdDisplayStatus load(AmdDisplayLegacyPwlBlock block, uint32_t instance, const AmdDisplayLegacyPwlProgram& program,
                                      uint32_t* bank);
  // Switch the block to a loaded bank: DGAM/RGAM mode 3 (A) or 4 (B), blend and output gamma 1 (A) or 2 (B).
  [[nodiscard]] AmdDisplayStatus select(AmdDisplayLegacyPwlBlock block, uint32_t instance, uint32_t bank);
  [[nodiscard]] AmdDisplayStatus program(AmdDisplayLegacyPwlBlock block, uint32_t instance, const AmdDisplayLegacyPwlProgram& program);
  // A built-in curve or bypass (DGAM, RGAM); the blend and output gamma take Bypass only (NotSupported otherwise).
  [[nodiscard]] AmdDisplayStatus set_builtin(AmdDisplayLegacyPwlBlock block, uint32_t instance, AmdDisplayBuiltinCurve curve);
  // The bank the block shows as in use (0 = A, 1 = B), or false when it is bypassed or on a built-in curve.
  [[nodiscard]] AmdDisplayStatus bank_in_use(AmdDisplayLegacyPwlBlock block, uint32_t instance, bool* ram, uint32_t* bank);

  // DCN 1.0 bias and scale (CM_BNS_VALUES_R/G/B), red, green, blue; the 16-bit values are the caller's (the document names the stage
  // without the number format). NotSupported where the version has no such registers.
  [[nodiscard]] AmdDisplayStatus set_bias_and_scale(uint32_t dpp, const uint16_t (&bias)[3], const uint16_t (&scale)[3]);

 private:
  [[nodiscard]] bool has(AmdDisplayField f) const;
  [[nodiscard]] AmdDisplayStatus next_bank(AmdDisplayLegacyPwlBlock block, uint32_t instance, uint32_t* bank);
  [[nodiscard]] AmdDisplayStatus write_bank(AmdDisplayLegacyPwlBlock block, uint32_t instance, uint32_t bank,
                                            const AmdDisplayLegacyPwlProgram& program);
  [[nodiscard]] AmdDisplayStatus laid(AmdDisplayReg anchor, uint32_t instance, uint32_t dwords, AmdDisplayReg shape,
                                      const AmdFieldValue* fields, uint32_t count);

  AmdDisplayRegisterMap& map_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::amd_display

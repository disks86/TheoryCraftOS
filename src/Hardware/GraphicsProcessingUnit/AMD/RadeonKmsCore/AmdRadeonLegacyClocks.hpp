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

// The engine and memory clocks of the legacy chips (R100 to RS480; docs/Hardware/AMD/RadeonKmsCore.md 15.1): the read-back of the
// current clocks from the PLL registers, and the engine clock change through the SPLL. All clocks are in units of 10 kHz. The caller
// holds its power-management lock (the clock must not change under a hardware I2C transfer, LegacyDisplay 10.1); the PLL accesses
// take the access's PLL lock one by one.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_radeon {

struct LegacyClocks {
  uint32_t engine = 0, memory = 0;   // 10 kHz
};

struct LegacySpllDividers {
  uint32_t post = 0;        // 1, 2, 4 or 8
  uint32_t feedback = 0;    // 8 bits
  uint32_t source = 0;      // the SCLK_CNTL source code for the post divider (1, 2, 3, 4)
  uint32_t gain = 0;        // SPLL_CNTL bits 13:11
};

class AmdRadeonLegacyClocks {
 public:
  // PLL register numbers (15.1).
  static constexpr uint32_t kClkPinCntl = 0x01, kMSpllRefFbDiv = 0x0a, kSpllCntl = 0x0c, kSclkCntl = 0x0d, kMclkCntl = 0x12;

  explicit AmdRadeonLegacyClocks(AmdRadeonRegisterAccess& access) : access_(access) {}

  // The post divider of a SCLK_CNTL/MCLK_CNTL source code (bits 2:0): 2 → 2, 3 → 4, 4 → 8, otherwise 1.
  static uint32_t post_divider(uint32_t source_bits);
  // 15.1 step 1 for `target`, with the PLL's reference frequency and the shared reference divider. False when the feedback divider does
  // not fit 8 bits or is 0, or the inputs are 0.
  [[nodiscard]] static bool engine_dividers(uint32_t target, uint32_t reference, uint32_t reference_divider, LegacySpllDividers* out);

  // The current clocks. False on a chip that is not legacy or when the reference divider reads 0.
  [[nodiscard]] bool read(uint32_t reference, LegacyClocks* out);
  // 15.1 steps 1 to 8. False (nothing written) on a chip that is not legacy or when engine_dividers() refuses.
  [[nodiscard]] bool set_engine_clock(uint32_t target, uint32_t reference);

 private:
  AmdRadeonRegisterAccess& access_;
};

}  // namespace hardware::amd_radeon

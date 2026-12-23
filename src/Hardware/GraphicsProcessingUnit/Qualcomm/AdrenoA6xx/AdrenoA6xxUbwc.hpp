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

// UBWC programming of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md section 7.5, Tables.md section 4): the per-SoC parameters picked by
// the machine compatible, the derived values, the five register values of hw_init step 19 and the three user-space parameters of section 17.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr uint32_t kUbwcNone = 0, kUbwc10 = 0x10000000, kUbwc20 = 0x20000000, kUbwc30 = 0x30000000, kUbwc31 = 0x30010000,
                          kUbwc40 = 0x40000000;
inline constexpr uint8_t kMinHighestBankBit = 13, kMaxHighestBankBit = 20;   // hbb - 13 must fit hbb_lo (2 bits) and hbb_hi (1 bit)

struct UbwcConfig {
  uint32_t version = kUbwcNone;     // kUbwc*; 0: the SoC has no UBWC
  uint8_t highest_bank_bit = 0;
  uint32_t flags = 0;               // tables::kUbwcFlag*
};

// The SoC's row (Tables.md section 4): the first of the machine compatibles, in their order, that the table lists. `smem_hbb`, when non-zero, is
// the highest bank bit from the SMEM DDR information, which replaces the table's. Empty: the machine has no row (Linux fails the probe then).
Optional<UbwcConfig> ubwc_for_machine(ArrayView<const StringView> machine, uint8_t smem_hbb = 0);

// Swizzle level bits (level 1 = bit 0, level 2 = bit 1, level 3 = bit 2).
inline constexpr uint8_t kSwizzleLevel1 = 1u << 0, kSwizzleLevel2 = 1u << 1, kSwizzleLevel3 = 1u << 2;

struct UbwcProgram {
  uint32_t rb_nc_mode_cntl = 0;
  uint32_t tpl1_nc_mode_cntl = 0;
  uint32_t sp_nc_mode_cntl = 0;
  uint32_t uche_mode_cntl = 0;
  uint32_t rbbm_nc_mode_cntl = 0;
  // Section 17.
  uint8_t highest_bank_bit = 0;     // MSM_PARAM_HIGHEST_BANK_BIT
  uint8_t swizzle = 0;              // MSM_PARAM_UBWC_SWIZZLE
  uint8_t macrotile_mode = 0;       // MSM_PARAM_MACROTILE_MODE
};
// Section 7.5. Empty for a highest bank bit outside [13, 20] or an unknown version.
Optional<UbwcProgram> ubwc_program(const UbwcConfig& config, const ChipEntry& chip);

// Step 19: the five writes, in the order of section 7.5.
void write_ubwc(driver::IRegisterSpace& gpu, const UbwcProgram& program);

}  // namespace hardware::adreno_a6xx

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

// The UBWC configuration of hardware init (docs/Hardware/Qualcomm/AdrenoA8xx.md section 7, "UBWC configuration"): the five NC_MODE_CNTL values
// derived from the platform's UBWC data, with the pipes each goes through. This follows the mainline table of the document; KGSL's reduced form
// (section 7, second table) is not used (decision, as the document says mainline keeps its own values).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"

namespace hardware::adreno_a8xx {

// The platform UBWC data (SoC facts, from the platform layer: SM8750 UBWC 5.0 with highest bank bit 16, Kaanapali 6.0 with 16, Glymur 5.0 with level
// 2/3 swizzling off).
struct UbwcPlatform {
  uint8_t major = 0, minor = 0;      // encoder version
  uint32_t highest_bank_bit = 0;     // hbb_raw; at least 13
  bool level2_swizzle = true;
  bool level3_swizzle = true;
  // 64-byte minimum access (KGSL's `qcom,min-access-length` = 64). The Linux A8xx path never sets it and no A8xx platform is UBWC 1.0.
  bool min_access_64b = false;
};

struct UbwcRegisters {
  uint32_t gras_nc_mode_cntl = 0;     // through BV and BR
  uint32_t rb_ccu_nc_mode_cntl = 0;   // through BR
  uint32_t rb_cmp_nc_mode_cntl = 0;   // through BR
  uint32_t sp_nc_mode_cntl = 0;       // global
  uint32_t tpl1_nc_mode_cntl = 0;     // global
  bool version_out_of_range = false;  // below 3.0 or above 7.0: an error to log; the registers are programmed anyway (section 7)
};

enum class UbwcStatus : uint8_t { Ok, BadBankBit };
// Section 7. BadBankBit when highest_bank_bit is below 13 (hbb would be negative) or above 13 + 7: `hbb_hi` = hbb >> 2 is a one-bit field
// (TPL1_NC_MODE_CNTL.UPPER_BIT is bit 4 alone, RB_CCU_NC_MODE_CNTL has l2dis right above it at bit 4), so a larger hbb would spill into the
// swizzle-disable bits.
inline constexpr uint32_t kMinHighestBankBit = 13, kMaxHighestBankBit = 13 + 7;
[[nodiscard]] UbwcStatus ubwc_registers(const UbwcPlatform& platform, UbwcRegisters* out);
// The version tag of RB_CMP_NC_MODE_CNTL bits 15 and up.
uint32_t ubwc_version_tag(uint8_t major, uint8_t minor);

// Writes the five registers in the document's order: GRAS_NC_MODE_CNTL through BV and BR, RB_CCU_NC_MODE_CNTL and RB_CMP_NC_MODE_CNTL through BR,
// then SP_NC_MODE_CNTL and TPL1_NC_MODE_CNTL with the aperture cleared. The scope is left on the global view.
void program_ubwc(AdrenoA8xxAperture::Scope& scope, const UbwcRegisters& values);

}  // namespace hardware::adreno_a8xx

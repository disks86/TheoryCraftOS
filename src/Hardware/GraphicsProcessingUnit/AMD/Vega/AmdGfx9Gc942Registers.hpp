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

// The GC 9.4.2 (Aldebaran) registers that docs/Hardware/AMD/Vega.md 15.4 names with their index and fields and that no companion table
// lists (Vega.KernelRegisters.md is the GC 9.0 layout, where 0x129A-0x129B are GC_CAC_IND_INDEX / DATA and 0x37A is not defined). They
// are written out here, nine rows, rather than generated: the document gives them in running text, not in a table. GC segment 0. The
// field layouts of SQ_CONFIG1 and SQ_TIMEOUT_CONFIG agree with Vega.Mi300Registers.md (GC 9.4.3).
#pragma once
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"

namespace hardware::amd_gfx9::reg::gc942 {

inline constexpr Reg kGcThrottleCtrl1{0, 0x1292};
inline constexpr Field kGcThrottleCtrl1_PwrbrkStallEn{20, 1};
inline constexpr Reg kGcThrottleCtrl{0, 0x129B};
inline constexpr Field kGcThrottleCtrl_PatternMode{3, 1};
inline constexpr Reg kGcCacIndIndex{0, 0x129C};
inline constexpr Reg kGcCacIndData{0, 0x129D};
inline constexpr uint32_t kIxPwrbrkStallPatternCtrl = 0x143;   // GC CAC indirect index
inline constexpr Field kPwrbrkStallPatternCtrl_PwrbrkEndStep{15, 5};
inline constexpr Reg kSqConfig1{0, 0x037A};
inline constexpr Field kSqConfig1_DisableXnackCheckInRetryDisable{12, 1};
inline constexpr Reg kSqTimeoutConfig{0, 0x030B};
inline constexpr Field kSqTimeoutConfig_PeriodSel{0, 6};
inline constexpr Field kSqTimeoutConfig_TimeoutFatalDisable{6, 1};
inline constexpr Reg kSqTimeoutStatus{0, 0x030C};

}  // namespace hardware::amd_gfx9::reg::gc942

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

// The power-on fixup of A405 and A420 (docs/Hardware/Qualcomm/AdrenoA4xx.md 15, 16): a dummy compute dispatch the vendor kernel runs on the first
// submission after every power-up against shader corruption on the 28 nm parts. The indirect buffer is built once at start-up; the ring calls it between
// CP_SET_PROTECTED_MODE 0 and 1.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kFixupShaderDwords = 224;
inline constexpr uint32_t kFixupShaderUnits = kFixupShaderDwords / 32;   // N of section 15: 7

// The 224-dword shader from the rule of section 15 (six runs of 16 instruction pairs and a closing pair each, then 20 zero dwords).
void power_on_fixup_shader(ArrayView<uint32_t> out);
// The 22 steps of the fixup buffer. Check writer.ok() afterwards.
void write_power_on_fixup(adreno_cs::StreamWriter& writer);

}  // namespace hardware::adreno_a4xx

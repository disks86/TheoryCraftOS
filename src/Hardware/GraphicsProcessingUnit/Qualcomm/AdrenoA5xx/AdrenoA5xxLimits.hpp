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

// Limits shared by the render pass (AdrenoA5xxRender) and program (AdrenoA5xxProgram) emitters, so that a file using both sees one definition.
#pragma once

#include <stdint.h>

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kMaxRenderTargets = 8;   // RB_MRT[8], SP_FS_OUTPUT_REG[8]

}  // namespace hardware::adreno_a5xx

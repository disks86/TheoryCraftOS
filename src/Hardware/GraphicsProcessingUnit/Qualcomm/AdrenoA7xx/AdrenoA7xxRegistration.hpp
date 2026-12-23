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

// The registration of the A7xx unit (AdrenoA7xxRegistration.cpp): the `qcom,adreno` GPU nodes whose chip id is an A7xx (docs/Hardware/Qualcomm/
// AdrenoA7xx.md section 1.2, 1.3).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a7xx {

void register_adreno_a7xx(driver::DriverRegistry& registry);

// The ir3 compiler of the chip, as a running instance offers it through shader_backend(). Null when the Ir3 unit does not know the chip id
// (a catalog inconsistency: start() then fails with "no shader compiler for the chip") or memory ran out.
UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> make_shader_backend(allocators::IAllocator& allocator, uint32_t chip_id);

}  // namespace hardware::adreno_a7xx

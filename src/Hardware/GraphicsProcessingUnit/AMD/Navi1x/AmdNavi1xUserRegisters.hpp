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

// The registers user mode may read by MMIO for hang diagnosis and configuration (docs/Hardware/AMD/Navi1x.md 11.11, listed again in
// 17 as part of what the kernel reports): GRBM status, the SDMA status registers, the CP busy and stall registers and GB_ADDR_CONFIG.
// Every other register is refused, so a read request from user mode cannot reach privileged state.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kUserReadableRegisterCount = 19;
// The registers of 11.11 as register-BAR byte offsets, in ascending order.
ArrayView<const uint32_t> user_readable_registers();
// Whether `byte_offset` is one of them.
bool user_readable_register(uint32_t byte_offset);

}  // namespace hardware::amd_navi1x

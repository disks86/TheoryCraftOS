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

// Clocks and timestamps on GC 11 (Navi3x.md 15.6): the 64-bit GPU timestamp from the SMUIO golden TSC counter (upper, lower, upper
// again), the MES machine timer used instead under SR-IOV, the reference clock with the APU correction, and the registers user space may
// read through the kernel.
//
// Locking: the reads have no side effects and need no lock; a torn 64-bit value is excluded by the upper-lower-upper order.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

// SMUIO 15.0.0 segment 1 (base from IP discovery): GOLDEN_TSC_COUNT_UPPER, GOLDEN_TSC_COUNT_LOWER.
inline constexpr uint32_t kGoldenTscCountUpper = 0x30, kGoldenTscCountLower = 0x31;

// The timestamp; empty when the registers lie past the BAR or the device is gone (all ones in both halves).
[[nodiscard]] Optional<uint64_t> read_gpu_timestamp(driver::IRegisterSpace& mmio, uint32_t smuio_segment1_base);
// Under SR-IOV: CP_MES_MTIME_HI / LO in the same order.
[[nodiscard]] Optional<uint64_t> read_mes_mtime(AmdNavi3xGc& gc);
// The reference clock to report, in kHz: the firmware info value, except an APU's 100 MHz which runs at 99.81 MHz.
uint32_t reference_clock_khz(uint32_t firmware_khz, bool apu);
// True when `dword` (absolute register dword index) is one of the registers AMDGPU_INFO_READ_MMR_REG may read (15.6).
[[nodiscard]] bool user_readable_register(const AmdNavi3xGc& gc, uint32_t dword);
// The register of that dword index on this chip's header (absent when it is not on the list).
[[nodiscard]] Optional<reg::Reg> user_readable_reg(const AmdNavi3xGc& gc, uint32_t dword);

}  // namespace hardware::amd_navi3x

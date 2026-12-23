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

// The IMU and the RLC loads of docs/Hardware/AMD/Navi4x.md: the IMU register RAM (8.5), the IMU direct load, set-up and start (8.3),
// the RLC direct load (8.3), the RLC boot-loader location for backdoor autoload (8.4 step 4) and the start without power management
// (8.4 step 5).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"

namespace hardware::amd_navi4x {

// 8.5: the 77 entries with the video memory range patched in (start and end are byte addresses; the registers take >> 24), then the
// terminator of three zeros and RAM_VALID. False when an entry's register does not resolve (nothing is then written).
[[nodiscard]] bool program_imu_rlc_ram(AmdNavi4xMmio& mmio, uint64_t vram_start, uint64_t vram_end);

// 8.3 IMU step 1: IRAM then DRAM, each: ADDR = 0, every dword to DATA, ADDR = firmware version.
void imu_load(AmdNavi4xMmio& mmio, const ImuImage& image);
// 8.3 IMU step 2: the C2PMSG access masks; in debug mode (discrete cards) also C2PMSG_16 |= 1 and SCRATCH_10 |= 0x20010007.
void imu_setup(AmdNavi4xMmio& mmio, bool debug_mode);
// 8.3 IMU step 3: clear bit 0 of GFX_IMU_CORE_CTRL; poll GFX_IMU_GFX_RESET_CTRL & 0x1F = 0x1F. False on a time-out.
[[nodiscard]] bool imu_start(AmdNavi4xMmio& mmio);

// 8.3 RLC: RLC_GPM_UCODE_ADDR = 0x2000, the code dwords, ADDR = version; with v2.2 also the LX6 IRAM and DRAM, then RLC_LX6_CNTL
// PDEBUG_ENABLE = 1, BRESET = 0.
void rlc_direct_load(AmdNavi4xMmio& mmio, const RlcImage& image);
inline constexpr uint32_t kRlcGpmUcodeStart = 0x2000;

// 8.4 step 4: the RLC_G_UCODE entry's location for the IMU boot loader. `entry_address` is the buffer address + the entry's offset,
// `vram_base` the start of the video memory address space. False when the entry lies below the base or the size does not fit the field.
[[nodiscard]] bool program_rlc_bootloader(AmdNavi4xMmio& mmio, uint64_t entry_address, uint64_t vram_base, uint32_t entry_bytes);
// 8.4 step 5 without DPM: RLC_GPM_THREAD_ENABLE threads 0 and 1, RLC_CNTL.RLC_ENABLE_F32 = 1.
void backdoor_start_without_dpm(AmdNavi4xMmio& mmio);

}  // namespace hardware::amd_navi4x

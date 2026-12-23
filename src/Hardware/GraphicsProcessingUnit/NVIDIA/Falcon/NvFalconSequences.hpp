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

// The sequence tables of docs/Hardware/Nvidia/Falcon.md (8.11 FECS methods, 15.3 GK110/GK208 PGOB writes), generated from the
// document by generate_tables.py beside this file: do not edit.
#pragma once
#include <stdint.h>

namespace hardware::nv_falcon::seq {

// --- FECS methods (8.11): the method numbers written to 0x409504
inline constexpr uint32_t kFecsMethodBindPointer = 0x03;   // Clear 0x409800 bits 5:4; 0x409500 = instance word; done when 0x409800 bit 4, error bit 5
inline constexpr uint32_t kFecsMethodHaltPipeline = 0x04;   // 0x409804 = 0xffffffff, 0x409800 = 0, 0x409500 = 0xffffffff; done when 0x409804 = 1, error 2
inline constexpr uint32_t kFecsMethodWfiAndSaveGoldenContext = 0x09;   // Clear 0x409800 bits 1:0; 0x409500 = instance word; done bit 0, error bit 1
inline constexpr uint32_t kFecsMethodQueryContextImageSize = 0x10;   // 0x409800 = 0, 0x409500 = 0; result = 0x409800 once nonzero
inline constexpr uint32_t kFecsMethodQueryZcullImageSize = 0x16;   // as 0x10
inline constexpr uint32_t kFecsMethodSetWatchdogTimeout = 0x21;   // 0x409800 = 0, 0x409500 = timeout; no wait
inline constexpr uint32_t kFecsMethodQueryPmImageSize = 0x25;   // as 0x10
inline constexpr uint32_t kFecsMethodQueryRegisterListSize = 0x30;   // as 0x10 but argument 1
inline constexpr uint32_t kFecsMethodBindRegisterListInstance = 0x31;   // 0x409810 = instance word, 0x409800 = 0, 0x409500 = 1; done when 0x409800 = 1
inline constexpr uint32_t kFecsMethodSetRegisterListVirtualAddress = 0x32;   // 0x409810 = address >> 8, 0x409800 = 0, 0x409500 = 1; done when 0x409800 = 1
inline constexpr uint32_t kFecsMethodStopContextSwitching = 0x38;   // as 0x04: 0x409804 = 1 ok, 2 error
inline constexpr uint32_t kFecsMethodStartContextSwitching = 0x39;   // as 0x04

// --- GK110/GK208 PGOB (15.3): each register written, then polled until bit 31 is clear
struct PgobWrite {
  uint32_t reg, value;
};
inline constexpr PgobWrite kPgobGk110[16] = {
    {0x020520, 0xfffffffc},
    {0x020524, 0xfffffffe},
    {0x020524, 0xfffffffc},
    {0x020524, 0xfffffff8},
    {0x020524, 0xffffffe0},
    {0x020530, 0xfffffffe},
    {0x02052c, 0xfffffffa},
    {0x02052c, 0xfffffff0},
    {0x02052c, 0xffffffc0},
    {0x02052c, 0xffffff00},
    {0x02052c, 0xfffffc00},
    {0x02052c, 0xfffcfc00},
    {0x02052c, 0xfff0fc00},
    {0x02052c, 0xff80fc00},
    {0x020528, 0xfffffffe},
    {0x020528, 0xfffffffc},
};
}  // namespace hardware::nv_falcon::seq

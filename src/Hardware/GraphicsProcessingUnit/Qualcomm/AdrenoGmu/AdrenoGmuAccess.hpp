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

// Register access patterns that involve the GMU (docs/Hardware/Qualcomm/AdrenoGmu.md section 6.3 and 6.4):
//
// - fenced writes of GX registers that must not be lost while IFPC may collapse GX (CP_RB_WPTR, the context-switch registers), with Linux's
//   two-window retry loop, 64-bit registers as two fenced writes, and a direct write on GMU-wrapper chips (no fence);
// - the power-collapse keepalives and the wait for the AHB fence to be in "allow" mode before GPU interrupt state is read.
//
// The caller serializes these with its other accesses to the same registers (the IRegisterSpace rule).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_gmu {

// AHB_FENCE_STATUS bits (section 6.3): drops of fenced GX writes such as CP_RB_WPTR, and drops in the context-switch range.
inline constexpr uint32_t kFenceDroppedWrite = 0x1;
inline constexpr uint32_t kFenceDroppedContextSwitch = 0x2;
// The polling windows of section 6.3.
inline constexpr uint64_t kFenceWindowUs = 1000;
inline constexpr uint64_t kFenceRetryDelayUs = 10;

enum class FencedWrite : uint8_t {
  Ok,        // landed in the first window
  Delayed,   // landed in the second window (still a success; Linux logs it)
  Lost,      // both windows expired with the drop bit set
};
constexpr bool succeeded(FencedWrite result) { return result != FencedWrite::Lost; }

// Writes GPU register `reg` (a dword offset in the GPU block) through the AHB fence; `mask` is kFenceDroppedWrite or kFenceDroppedContextSwitch.
// `power` Wrapper: a direct write.
[[nodiscard]] FencedWrite fenced_write(AdrenoGmuRegisterMap& map, PowerControl power, driver::ITimeSource& time, uint32_t reg, uint32_t value,
                                       uint32_t mask);
// A 64-bit register: the low dword at `reg`, then the high dword at reg + 1, each through its own loop; the high half is not written when the
// low half was lost. The worse of the two results.
[[nodiscard]] FencedWrite fenced_write64(AdrenoGmuRegisterMap& map, PowerControl power, driver::ITimeSource& time, uint32_t reg, uint64_t value,
                                         uint32_t mask);

// PWR_COL_KEEPALIVE (set while the host handles a GPU interrupt) and PWR_COL_PREEMPT_KEEPALIVE (set around a preemption), at the chip's offsets.
void set_keepalive(AdrenoGmuRegisterMap& map, bool on);
void set_preempt_keepalive(AdrenoGmuRegisterMap& map, bool on);
// Polls AO_AHB_FENCE_CTRL until it reads 0 ("allow"), 1 us interval, 100 us timeout. False on timeout: the caller skips the interrupt
// (section 14) rather than reading a GX register that may not answer.
[[nodiscard]] bool wait_fence_allow(AdrenoGmuRegisterMap& map, driver::ITimeSource& time);

// A full barrier for device writes (the write must not stay posted while the domain may be collapsed).
void device_write_barrier();

}  // namespace hardware::adreno_gmu

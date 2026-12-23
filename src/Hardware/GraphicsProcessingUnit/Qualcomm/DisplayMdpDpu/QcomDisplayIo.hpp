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

// Small register helpers shared by the parts of the Qualcomm display unit.
#pragma once
#include <stdint.h>

namespace hardware::qcom_display {

// The store barrier of DisplayMdpDpu.md 5.4.1 and 14.2: every register write before it reaches the device before any after it (a
// sub-block flush before CTL_FLUSH; an interrupt CLEAR before the handler returns, so the line deasserts). Register accesses are
// already in program order for one device on Device-nGnRE memory; this orders them against the completion the next write relies on.
inline void io_store_barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb st" ::: "memory");
#elif defined(__x86_64__)
  __asm__ volatile("sfence" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// The result of programming one DPU block (TOP, LM, INTF, PINGPONG, MERGE_3D, CWB, VBIF).
enum class BlockError : uint8_t {
  None,
  NoSuchBlock,   // the catalog of this DPU has no such block, or the block lacks the sub-block (no dither, no tear check, ...)
  BadArgument,   // a value outside what the register field or the document allows
  Unsupported,   // the operation does not exist on this DPU version
  Timeout,       // a poll ran out (the operation was undone or left in the documented state)
};

// A field value placed at `shift` and cut to `bits` bits.
constexpr uint32_t field(uint32_t value, uint32_t shift, uint32_t bits) { return (value & ((bits >= 32 ? 0u : (1u << bits)) - 1u)) << shift; }

}  // namespace hardware::qcom_display

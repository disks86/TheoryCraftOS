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

// The result of the memory-management parts of the unit (stolen memory, GGTT, per-process tables, fences, PAT, TLB invalidation,
// steering, chipset flush).
#pragma once
#include <stdint.h>

namespace hardware::intel_mem {

enum class MemStatus : uint8_t {
  Ok,
  Dead,          // a register read all-ones: the device does not answer
  Invalid,       // the hardware reported a value the document gives no meaning (a reserved size code, a range outside its parent)
  Unsupported,   // the platform does not have this (the document's "none" or "not on this generation")
  BadArgument,   // the caller's request breaks a rule of the document (alignment, size, a field out of range)
  Timeout,       // a poll ran out
  OutOfMemory,
  NoSpace,       // the address space (or the fence registers) has no room for the request
  Busy,          // every candidate is pinned or in use
  NotReady,      // initialize() has not run or failed
  NoWake,        // a forcewake domain could not be woken: nothing was accessed
};

const char* mem_status_name(MemStatus status);

}  // namespace hardware::intel_mem

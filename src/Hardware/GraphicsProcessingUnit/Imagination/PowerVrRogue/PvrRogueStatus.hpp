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

// The result of a request from above the PowerVR Rogue driver (docs/Hardware/Imagination/PowerVrRogue.md section 17: buffer objects, VM contexts,
// contexts, free lists, HWRT data sets, job submission), with the errno the Linux driver answers the same request with.
#pragma once
#include <stdint.h>

namespace hardware::pvr_rogue {

enum class GpuStatus : uint8_t {
  Ok,
  Invalid,       // a bad argument (EINVAL)
  NoMemory,      // memory, a page table or firmware-heap space ran out (ENOMEM)
  Exists,        // the range is already mapped (EEXIST)
  NotFound,      // no such mapping or object (ENOENT)
  Busy,          // the firmware still uses the object; try again later (EBUSY)
  TimedOut,      // the firmware did not answer in time (ETIMEDOUT)
  NoSpace,       // a client CCB has no room for the job yet: wait for earlier jobs (EAGAIN)
  Lost,          // the device was lost (EIO)
  Denied,        // high priority without the privilege for it (EACCES)
  Faulted,       // the context had jobs pending at a hard reset; it takes no more (EIO)
};

constexpr int gpu_status_errno(GpuStatus status) {
  switch (status) {
    case GpuStatus::Ok: return 0;
    case GpuStatus::Invalid: return 22;
    case GpuStatus::NoMemory: return 12;
    case GpuStatus::Exists: return 17;
    case GpuStatus::NotFound: return 2;
    case GpuStatus::Busy: return 16;
    case GpuStatus::TimedOut: return 110;
    case GpuStatus::NoSpace: return 11;
    case GpuStatus::Lost: return 5;
    case GpuStatus::Denied: return 13;
    case GpuStatus::Faulted: return 5;
  }
  return 5;
}

const char* gpu_status_name(GpuStatus status);

}  // namespace hardware::pvr_rogue

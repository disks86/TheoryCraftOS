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

// The status codes of the NVE0Kepler unit. Every step that can fail returns one; Ok is the only success.
#pragma once
#include <stdint.h>

namespace hardware::nv_kepler {

enum class NvKeplerStatus : uint8_t {
  Ok,
  DeviceLost,     // a register read all-ones where it cannot: the GPU has fallen off the bus
  UnknownChip,    // PMC_BOOT_0 names no chip of table 1.1
  Timeout,        // a documented wait ran out (6, "Polling and timeouts")
  BadArgument,    // the caller passed something the document does not allow
  BadState,       // the hardware reports a configuration the document does not describe (an encoding outside its table)
  OutOfMemory,
  NoFirmware,     // a firmware image the step needs is not available
  BadFirmware,    // a firmware image failed its checks
  Unsupported,    // the step cannot be done on this chip or in this environment (the status file names why)
};

constexpr const char* nv_kepler_status_name(NvKeplerStatus status) {
  switch (status) {
    case NvKeplerStatus::Ok: return "ok";
    case NvKeplerStatus::DeviceLost: return "device lost";
    case NvKeplerStatus::UnknownChip: return "unknown chip";
    case NvKeplerStatus::Timeout: return "timeout";
    case NvKeplerStatus::BadArgument: return "bad argument";
    case NvKeplerStatus::BadState: return "bad hardware state";
    case NvKeplerStatus::OutOfMemory: return "out of memory";
    case NvKeplerStatus::NoFirmware: return "no firmware";
    case NvKeplerStatus::BadFirmware: return "bad firmware";
    case NvKeplerStatus::Unsupported: return "unsupported";
  }
  return "?";
}

// The polling limits of section 6.
inline constexpr uint64_t kNvKeplerWaitUs = 2'000'000;          // falcons, FECS, CBC, L2 flush, BAR flush, PRIV ring ack
inline constexpr uint64_t kNvKeplerLongWaitUs = 10'000'000;     // channel preemption, runlist updates
inline constexpr uint64_t kNvKeplerTrainingWaitUs = 200'000;    // memory-training waits
inline constexpr uint64_t kNvKeplerPollIntervalUs = 10;

}  // namespace hardware::nv_kepler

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

// The result of every Fermi operation that can fail (docs/Hardware/Nvidia/NVC0Fermi.md).
#pragma once
#include <stdint.h>

namespace hardware::nv_fermi {

enum class NvFermiStatus : uint8_t {
  Ok,
  NoDevice,      // BAR0 answered all-ones: the GPU fell off the bus or is powered down
  NotFermi,      // BOOT0 names a chip that is not one of the nine of section 1.1
  Timeout,       // a wait of the document ran out
  BadArgument,   // a value outside what the document allows
  Unsupported,   // the chip lacks the feature (a second copy engine, 8 GT/s, a PMU on GF117)
  DeviceError,   // the hardware reported a failure (a byte-order switch that did not take)
  NoSpace,       // a fixed-size hardware table is full (the 15 usable ZBC entries)
  NoFirmware,    // a firmware image the operation needs is not installed (NVIDIA's context-switch images)
};

constexpr const char* nvf_status_name(NvFermiStatus status) {
  switch (status) {
    case NvFermiStatus::Ok: return "ok";
    case NvFermiStatus::NoDevice: return "no device";
    case NvFermiStatus::NotFermi: return "not a Fermi chip";
    case NvFermiStatus::Timeout: return "timeout";
    case NvFermiStatus::BadArgument: return "bad argument";
    case NvFermiStatus::Unsupported: return "unsupported";
    case NvFermiStatus::DeviceError: return "device error";
    case NvFermiStatus::NoSpace: return "no space";
    case NvFermiStatus::NoFirmware: return "no firmware";
  }
  return "?";
}

// "Wait for X" in the document: nouveau's 2 s unless a section gives another time.
inline constexpr uint64_t kNvfWaitUs = 2'000'000;
inline constexpr uint64_t kNvfPollIntervalUs = 10;

}  // namespace hardware::nv_fermi

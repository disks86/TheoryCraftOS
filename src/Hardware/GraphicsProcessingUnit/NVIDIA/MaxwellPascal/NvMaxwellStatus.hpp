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

// The result of every operation of the Maxwell/Pascal unit (docs/Hardware/Nvidia/MaxwellPascal.md). One enum for the whole unit, so that a
// failure passes up from a register sequence to the device without being translated on the way.
#pragma once
#include <stdint.h>

namespace hardware::nv_maxwell {

enum class NvMaxwellStatus : uint8_t {
  Ok,
  Timeout,       // a poll ran out (2 s unless the document says otherwise)
  DeviceLost,    // a register read all-ones: the GPU fell off the bus or lost power
  PrivError,     // a register read as a PRI error (0xbadf....): the unit behind the privring is powered down or in reset (6)
  BadArgument,   // a value the hardware cannot take (an index out of range, a count past a field)
  BadTopology,   // the GPC/TPC/PPC counts read from PGRAPH do not fit the chip's maxima
  Unsupported,   // the chip has no such feature, or the document gives no way to do it on this chip
  NoFirmware,    // a firmware file is missing
  BadFirmware,   // a firmware file breaks a rule of section 8
  FirmwareError, // firmware ran and reported a failure
  OutOfMemory,
  InUse,         // the range, slot or object asked for is already taken (nothing was changed)
  ResetFailed,   // an engine could not be reset and brought up again during a recovery
};

constexpr const char* nvmaxwell_status_name(NvMaxwellStatus status) {
  switch (status) {
    case NvMaxwellStatus::Ok: return "ok";
    case NvMaxwellStatus::Timeout: return "timeout";
    case NvMaxwellStatus::DeviceLost: return "device lost";
    case NvMaxwellStatus::PrivError: return "priv ring error";
    case NvMaxwellStatus::BadArgument: return "bad argument";
    case NvMaxwellStatus::BadTopology: return "bad GR topology";
    case NvMaxwellStatus::Unsupported: return "unsupported";
    case NvMaxwellStatus::NoFirmware: return "no firmware";
    case NvMaxwellStatus::BadFirmware: return "bad firmware";
    case NvMaxwellStatus::FirmwareError: return "firmware reported an error";
    case NvMaxwellStatus::OutOfMemory: return "out of memory";
    case NvMaxwellStatus::InUse: return "in use";
    case NvMaxwellStatus::ResetFailed: return "engine reset failed";
  }
  return "unknown";
}

// A register value that is not data: all-ones (the device is gone) or a PRI error pattern (6: "0xbadf...." values).
constexpr bool nvmaxwell_is_dead(uint32_t value) { return value == 0xffffffffu; }
constexpr bool nvmaxwell_is_pri_error(uint32_t value) { return (value & 0xffff0000u) == 0xbadf0000u; }
// Ok for a usable value, else DeviceLost / PrivError.
constexpr NvMaxwellStatus nvmaxwell_check_read(uint32_t value) {
  return nvmaxwell_is_dead(value) ? NvMaxwellStatus::DeviceLost : nvmaxwell_is_pri_error(value) ? NvMaxwellStatus::PrivError : NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell

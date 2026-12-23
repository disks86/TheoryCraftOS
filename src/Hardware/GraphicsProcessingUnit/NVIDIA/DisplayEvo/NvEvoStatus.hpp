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

// The result of every operation of the DisplayEvo unit (docs/Hardware/Nvidia/DisplayEvo.md). One enum for the whole unit, so that a failure
// passes up from a channel or a push buffer through the engine without being translated on the way.
#pragma once
#include <stdint.h>

namespace hardware::nv_evo {

enum class NvEvoStatus : uint8_t {
  Ok,
  Timeout,       // a poll of the document ran out (2 s channel and ownership waits, 100 ms PIO FREE, 2 s push buffer GET)
  BadArgument,   // an index, address or size the engine cannot take (a head or channel it does not have, an unaligned buffer)
  Unsupported,   // the display generation has no such thing (a base channel on NVDisplay, ctxdmas on GB202, no display at all)
  NoSpace,       // a RAMHT with no free entry, an instance block with no room for another object, a method larger than a push buffer
  Truncated,     // a push buffer that ends inside a command (decoder)
  BadCommand,    // a push buffer header the format of 10.1 does not allow (decoder)
  DeviceLost,    // registers read all-ones: the GPU fell off the bus
  GspOwned,      // GSP-RM owns this part of the display (3.3, 14.4): the host must not touch it
  NotFound,      // the VBIOS tables have no such entry (a GPIO function, an I2C port)
  NoDevice,      // nothing answers: no sink on the AUX channel (status bit 28), no slave acknowledging its address
  Nack,          // the sink or slave refused the transfer (AUX NACK or I2C NACK, I2C data NACK)
  BusError,      // the transfer itself failed: AUX timeout or receive error bits (12.11.2 step 10), a DEFER that never ended
  TrainingFailed,  // DP link training ended without clock recovery or channel equalisation (12.7.4); the caller may try a lower rate
};

constexpr const char* nv_evo_status_name(NvEvoStatus status) {
  switch (status) {
    case NvEvoStatus::Ok: return "ok";
    case NvEvoStatus::Timeout: return "timeout";
    case NvEvoStatus::BadArgument: return "bad argument";
    case NvEvoStatus::Unsupported: return "unsupported";
    case NvEvoStatus::NoSpace: return "no space";
    case NvEvoStatus::Truncated: return "truncated push buffer";
    case NvEvoStatus::BadCommand: return "bad push buffer command";
    case NvEvoStatus::DeviceLost: return "device lost";
    case NvEvoStatus::GspOwned: return "owned by GSP-RM";
    case NvEvoStatus::NotFound: return "not in the VBIOS tables";
    case NvEvoStatus::NoDevice: return "no device";
    case NvEvoStatus::Nack: return "not acknowledged";
    case NvEvoStatus::BusError: return "bus error";
    case NvEvoStatus::TrainingFailed: return "link training failed";
  }
  return "unknown";
}

}  // namespace hardware::nv_evo

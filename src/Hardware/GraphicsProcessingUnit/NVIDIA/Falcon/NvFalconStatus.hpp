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

// The result of every falcon operation of the unit (docs/Hardware/Nvidia/Falcon.md). One enum for the whole unit, so that a failure passes
// up through the core, the loaders and the protocols without being translated on the way.
#pragma once
#include <stdint.h>

namespace hardware::nv_falcon {

enum class NvFalconStatus : uint8_t {
  Ok,
  Timeout,          // a poll of the document's table "Polling and timeouts" ran out
  BadArgument,      // an address, size, port or index the falcon cannot take (alignment, range, a port it does not have)
  OutOfRange,       // a transfer that does not fit in IMEM, DMEM or EMEM as HWCFG reports them
  NotProbed,        // the operation needs the capabilities (probe()) first
  BadImage,         // a firmware image that breaks a rule of section 8.2 (truncated, a field that points outside, a size that does not add up)
  NoSignature,      // no signature fits this falcon (fuse version newer than the image, a version the descriptor does not carry)
  NoFirmware,       // the firmware source has none of the image's names
  FirmwareError,    // the firmware ran and answered with a failure (MAILBOX0 not the expected value, an error code in a reply)
  Unsupported,      // the falcon or chip has no such feature (an engine reset on a falcon without one, EMEM on a falcon without it)
  PrivBlocked,      // a register read as a priv-bus error (0xbadf....): the falcon is not reachable from the host yet
  DeviceLost,       // registers read all-ones: the GPU fell off the bus
  OutOfMemory,
  QueueFull,        // no space in a command queue, or no free sequence number
  Protocol,         // a message that breaks the queue protocol (size, unit, sequence)
};

constexpr const char* nv_falcon_status_name(NvFalconStatus status) {
  switch (status) {
    case NvFalconStatus::Ok: return "ok";
    case NvFalconStatus::Timeout: return "timeout";
    case NvFalconStatus::BadArgument: return "bad argument";
    case NvFalconStatus::OutOfRange: return "out of range";
    case NvFalconStatus::NotProbed: return "not probed";
    case NvFalconStatus::BadImage: return "bad firmware image";
    case NvFalconStatus::NoSignature: return "no usable signature";
    case NvFalconStatus::NoFirmware: return "no firmware";
    case NvFalconStatus::FirmwareError: return "firmware reported an error";
    case NvFalconStatus::Unsupported: return "unsupported";
    case NvFalconStatus::PrivBlocked: return "blocked by the priv bus";
    case NvFalconStatus::DeviceLost: return "device lost";
    case NvFalconStatus::OutOfMemory: return "out of memory";
    case NvFalconStatus::QueueFull: return "queue full";
    case NvFalconStatus::Protocol: return "protocol error";
  }
  return "unknown";
}

// A register value that is a priv-bus error report rather than data (Falcon.md 7.1 and 14: 0xbadf...., 0xbadf41xx for a GSP register the
// PRIV target mask still blocks).
constexpr bool nv_falcon_priv_error(uint32_t value) { return (value & 0xffff0000u) == 0xbadf0000u; }

}  // namespace hardware::nv_falcon

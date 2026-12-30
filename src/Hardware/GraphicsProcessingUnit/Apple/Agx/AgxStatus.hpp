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

// The outcome of every fallible operation of the AGX unit. The values follow the error codes the document gives for the reference
// driver (Agx.md 17.1 and the steps of 1.2, 7.2 and 8.1), so that the user interface can hand them on unchanged: errno() is the Linux
// error number of each.
#pragma once
#include <stdint.h>

namespace hardware::agx {

enum class Status : uint8_t {
  Ok,
  NoDevice,      // ENODEV: not a part or firmware this driver can drive, or the coprocessor has crashed
  Io,            // EIO: the hardware contradicts itself (identification against the chip table, a handshake answer out of protocol)
  Invalid,       // EINVAL: a malformed request or property
  NotFound,      // ENOENT
  OutOfMemory,   // ENOMEM
  TimedOut,      // ETIMEDOUT
  Range,         // ERANGE
  Busy,          // EBUSY: the resource is in use (a context the firmware is running)
  Canceled,      // ECANCELED: work killed because another context faulted or timed out (14.4)
  NoData,        // ENODATA: the firmware stopped for a reason the fault registers do not show (14.4 "unknown")
  Fault,         // EFAULT: copying from or to a user pointer failed (17.1)
  Unsupported,   // EOPNOTSUPP: a well-formed request for something the hardware does not do (the device must not offer it)
};

constexpr int status_errno(Status status) {
  constexpr int kErrno[] = {0, 19, 5, 22, 2, 12, 110, 34, 16, 125, 61, 14, 95};
  return kErrno[static_cast<uint8_t>(status)];
}

constexpr const char* status_name(Status status) {
  constexpr const char* kNames[] = {"ok", "no device", "i/o error", "invalid", "not found", "out of memory", "timed out", "out of range", "busy", "canceled", "no data", "bad address", "not supported"};
  return kNames[static_cast<uint8_t>(status)];
}

}  // namespace hardware::agx

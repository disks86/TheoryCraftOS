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

// The result of every NV30/NV40 operation that can fail.
#pragma once
#include <stdint.h>

namespace hardware::nv_nv30 {

enum class Nv30Status : uint8_t {
  Ok,
  NoDevice,       // the chip does not answer (BAR0 reads all-ones) or the endian switch could not be set
  Unsupported,    // a chipset or a request this family does not have
  Timeout,        // a hardware condition did not come within the document's limit (2 s unless stated)
  BadArgument,
  OutOfMemory,
  Busy,           // an engine that only one channel may own is owned by another (the single-context PMPEG)
};

constexpr const char* nv30_status_name(Nv30Status status) {
  switch (status) {
    case Nv30Status::Ok: return "ok";
    case Nv30Status::NoDevice: return "no device";
    case Nv30Status::Unsupported: return "unsupported";
    case Nv30Status::Timeout: return "timeout";
    case Nv30Status::BadArgument: return "bad argument";
    case Nv30Status::OutOfMemory: return "out of memory";
    case Nv30Status::Busy: return "busy";
  }
  return "unknown";
}

// Section 6, "Polling and timeouts": every hardware wait is bounded by 2 seconds.
inline constexpr uint64_t kNv30WaitUs = 2'000'000;

}  // namespace hardware::nv_nv30

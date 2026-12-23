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

// The result of the unit's register sequences (docs/Hardware/Arm/MaliValhallCsf.md). Every sequence returns one; the callers check it.
#pragma once
#include <stdint.h>

namespace hardware::mali_csf {

enum class Status : uint8_t {
  Ok,
  Timeout,           // a poll or an interrupt wait ran out (the sequence says which)
  NotResponding,     // GPU_ID read 0 or all-ones: the block has no power or clock
  NotAllowed,        // v14: PWR_STATUS does not allow the command (ALLOW_* or ALLOW_SOFT_RESET clear)
  Unsupported,       // the GPU or the request is outside what the document supports (arch 15, FLUSH_PA_RANGE before v12, ASN hash before v11)
  InvalidArgument,   // a mask, a range or a value the hardware does not take
  OutOfMemory,
  MmuStuck,          // an AS command did not finish within 100 ms: a full reset is needed (9.4)
  Busy,              // the address space or the slot is in use
  BadFirmware,       // the firmware image or the interface it published breaks a rule of section 8 (layout, version 0, a block outside the section)
  FirmwareFatal,     // the MCU reported a fatal error (MCU_STATUS FATAL, GLB FATAL or a non-zero halt_status): a full reset is needed (8.6)
  NotFound,          // the firmware has no entry of that name (CONFIG, TRACE_BUFFER) or no CORE_DUMP entry
  NoPower,           // a power domain, supply or clock of the devicetree node could not be switched on (MaliCsfResources)
  Lost,              // the slot or queue is gone: terminated, or a request it never answered (10.5)
};

constexpr const char* status_name(Status status) {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::Timeout: return "timeout";
    case Status::NotResponding: return "not responding";
    case Status::NotAllowed: return "not allowed";
    case Status::Unsupported: return "unsupported";
    case Status::InvalidArgument: return "invalid argument";
    case Status::OutOfMemory: return "out of memory";
    case Status::MmuStuck: return "MMU stuck";
    case Status::Busy: return "busy";
    case Status::BadFirmware: return "bad firmware";
    case Status::FirmwareFatal: return "firmware fatal error";
    case Status::NotFound: return "not found";
    case Status::NoPower: return "no power";
    case Status::Lost: return "lost";
  }
  return "unknown status";
}

}  // namespace hardware::mali_csf

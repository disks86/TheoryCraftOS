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

// The result of every operation of the Xe-HPG / Xe-LPG unit (docs/Hardware/Intel/XeHPG.md).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_xehpg {

enum class XeHpgStatus : uint8_t {
  Ok,
  Dead,               // a register read all-ones: the device does not answer (or PCIe containment, 14.2)
  Invalid,            // the hardware reported something the document gives no meaning (a reserved code, an inconsistent layout)
  Unsupported,        // the platform does not have this (DG2 has no aux table, Meteor Lake no local memory, ...)
  BadArgument,        // the caller's request breaks a rule of the document
  Timeout,            // a poll ran out
  OutOfMemory,
  NoSpace,
  Busy,               // a previous operation (FLR, pcode command) is still running
  NotReady,           // a step that must come first has not run
  NoWake,             // a forcewake domain could not be woken
  NoDevice,           // the PCI device ID is not one of this family
  WrongVersion,       // GMD_ID names an IP version this family does not have, or not the one the device ID implies
  LocalMemoryNotReady,// GU_CNTL bit 7 (LMEM_INIT) is clear: the card's firmware did not train local memory (7.1 step 4, 9.1)
  PcodeError,         // the pcode mailbox returned an error code (15.5)
  FirmwareFailed,     // the card's CSC firmware reported a fatal error (14.3): the device cannot be used
  Fault,              // user memory that is not mapped in the calling process (a userptr range, 17.2): EFAULT for the caller
};

const char* xehpg_status_name(XeHpgStatus status);

// The memory-and-submission unit's statuses in this unit's terms.
XeHpgStatus from_mem_status(intel_mem::MemStatus status);

}  // namespace hardware::intel_xehpg

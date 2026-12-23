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

// The interrupt sources of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 14): the firmware interrupt of each firmware processor
// and the safety events of ROGUEXE cores. Register accesses only: everything here may run in the fast interrupt routine.
//
// A device that answers all-ones (power lost, fell off the bus) shows bits outside a status register's valid mask; such a read is taken as "nothing
// pending" (the line is not this device's to claim), and the safety loop is bounded so that it cannot spin on such a device.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"

namespace hardware::pvr_rogue {

// META: every bit but TRIGVECT2 written (section 14: a bit written 0 is cleared, a bit written 1 keeps its state).
inline constexpr uint32_t kMetaIrqClearValue = 0xFFFFFFFBu;

// Whether the firmware interrupt is pending: META MSLVIRQSTATUS.TRIGVECT2, RISC-V IRQ_OS0_EVENT_STATUS.SOURCE, MIPS MIPS_WRAPPER_IRQ_STATUS.EVENT.
bool firmware_irq_pending(driver::IRegisterSpace& registers, FirmwareProcessor processor);
// Acknowledges it. RISC-V: the clear register is read back (DDK) so that the write has arrived before the routine returns.
void firmware_irq_clear(driver::IRegisterSpace& registers, FirmwareProcessor processor);

// Safety events exist on ROGUEXE cores with ECC RAMs or a watchdog timer.
bool safety_events_supported(const PvrRogueDeviceInfo& info);
bool safety_irq_pending(driver::IRegisterSpace& registers);

struct SafetyEvents {
  uint32_t events = 0;            // SAFETY_EVENT_STATUS bits seen (FAULT_FW, WATCHDOG_TIMEOUT)
  uint32_t fault_fw_status = 0;   // FAULT_FW_STATUS seen with FAULT_FW (CPU_DETECT, CPU_CORRECT)
  uint32_t rounds = 0;            // loop passes
};
inline constexpr uint32_t kSafetyEventsHandled = (1u << 2) | (1u << 4);   // FAULT_FW, WATCHDOG_TIMEOUT
inline constexpr uint32_t kSafetyMaxRounds = 16;
// Section 14: while EVENT_STATUS.SAFETY is set (at most kSafetyMaxRounds passes): clear EVENT_CLEAR.SAFETY, read SAFETY_EVENT_STATUS, mask it to FAULT_FW and
// WATCHDOG_TIMEOUT, write that to SAFETY_EVENT_CLEAR; for FAULT_FW read FAULT_FW_STATUS and write it back to FAULT_FW_CLEAR. The events are reported only.
SafetyEvents handle_safety_events(driver::IRegisterSpace& registers);

}  // namespace hardware::pvr_rogue

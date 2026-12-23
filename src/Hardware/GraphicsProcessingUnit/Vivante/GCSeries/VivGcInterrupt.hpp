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

// The interrupt of a GC core (GCSeries.md section 14): one level line; HI_INTR_ACKNOWLEDGE returns and clears every pending cause in one
// read (event bits 0-29, MMU exception 30, AXI bus error 31). On cores with the asynchronous BLT front end HI_BLT_INTR is read as well (its
// bits 30:0 are that FE's events; the read also refreshes FE_DESC_AVAIL), and only then does an empty acknowledge word mean "not ours".
//
// read_interrupt() is the register half of the fast routine: two reads at most, no allocation, no waiting, callable from interrupt context.
// The decoders read the MMU and AXI status registers for the thread half.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"

namespace hardware::viv_gc {

struct VivGcInterruptCause {
  uint32_t events = 0;        // event ids 0..29 that were reached
  uint32_t blt_events = 0;    // HI_BLT_INTR bits 30:0 (asynchronous BLT FE)
  bool mmu_exception = false;
  bool axi_error = false;
  bool any() const { return (events | blt_events) != 0 || mmu_exception || axi_error; }
};

// Reads (and so clears) the causes. A device that answers all-ones (powered off, unclocked) reads as no interrupt: a real acknowledge word
// never has every event and both errors at once, and treating it as one would retire every event.
[[nodiscard]] VivGcInterruptCause read_interrupt(driver::IRegisterSpace& registers, bool async_blt);

// MMU exception codes (4 bits per client).
const char* mmu_exception_name(uint32_t code);

struct VivGcMmuFault {
  uint32_t status = 0;          // MMUv2_STATUS or MMUv2_SEC_STATUS as read
  uint8_t codes[4] = {};        // EXCEPTION0..3
  uint32_t addresses[4] = {};   // the faulting address of each client with a non-zero code
  bool any() const { return status != 0; }
};
// Section 14 "MMU fault decode": MMUv2_STATUS and MMUv2_EXCEPTION_ADDR(i), or in kernel-secure mode MMUv2_SEC_STATUS (same 4-bit fields) and the
// single MMUv2_SEC_EXCEPTION_ADDR. MMUv1 cores report no faults: an empty result without reading anything.
[[nodiscard]] VivGcMmuFault decode_mmu_fault(driver::IRegisterSpace& registers, MmuVersion mmu, SecurityMode security);

struct VivGcAxiError {
  uint32_t status = 0;
  uint8_t write_id = 0, read_id = 0;
  bool write_error = false, read_error = false;
};
[[nodiscard]] VivGcAxiError decode_axi_error(driver::IRegisterSpace& registers);

}  // namespace hardware::viv_gc

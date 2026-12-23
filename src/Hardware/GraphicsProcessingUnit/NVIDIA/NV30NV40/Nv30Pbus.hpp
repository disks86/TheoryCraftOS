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

// PBUS (docs/Hardware/Nvidia/NV30NV40.md sections 5, 6 "PEEPHOLE" and 14 "Display, timer and bus interrupts"): the interrupt set-up of both
// layouts, the interrupt half that reports bus errors, MMIO faults, GPIO edges and thermal alarms, and the PEEPHOLE ports that reach any
// VRAM word without a BAR mapping.
//
// The interrupt half only reads and writes PBUS registers (no allocation, no waits), so it may run in the fast routine; the caller logs the
// report from its thread half. A bit that fires without a handler is acknowledged and taken out of INTR_EN (section 5, PBUS INTR_EN).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv30 {

// INTR = 0xffffffff, then INTR_EN = 0x111 (original layout) or 0x70008 (newer layout). Returns the INTR_EN value written.
uint32_t nv30_pbus_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0);

struct Nv30PbusReport {
  uint32_t pending = 0;            // INTR & INTR_EN as read
  bool bus_error = false;
  bool mmio_fault = false;         // newer layout, NV41 and later
  bool mmio_fault_write = false;   // 0x009084 bit 1
  uint32_t mmio_fault_address = 0; // 0x009084 bits 23:2
  uint32_t mmio_fault_data = 0;    // 0x009088 (writes)
  bool peephole_mismatch = false;  // newer layout bit 12: a PEEPHOLE pair register written twice in a row
  uint32_t gpio_rising = 0;        // one bit per line (13 lines on the newer layout, line 0 only on the original)
  uint32_t gpio_falling = 0;
  uint32_t thermal = 0;            // INTR bits 18:16 (alarm, below low, above high), for the thermal code
  uint32_t disabled = 0;           // bits that had no handler: acknowledged and removed from INTR_EN
  bool any() const { return pending != 0; }
};

// The PBUS half of the interrupt handler: reads INTR & INTR_EN, decodes, writes the handled bits back (and the GPIO status of the newer
// layout), and disables the bits it has no handler for. False when nothing was pending or BAR0 reads all-ones.
[[nodiscard]] bool nv30_pbus_interrupt(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30PbusReport* out);

// The hardware unit mask 0x001540 (Curie: bits 7:0 pixel units, 15:8 vertex units).
struct Nv30HwUnits {
  uint32_t raw = 0;
  uint32_t pixel_mask = 0;
  uint32_t vertex_mask = 0;
  uint32_t vertex_count = 0;     // the set bits of 15:8, the instance-memory sizing input
  Optional<uint32_t> lowest_pixel_unit;   // index of the lowest set bit of 7:0 (PGRAPH init step 6), empty when none is set
};
Nv30HwUnits nv30_read_hw_units(driver::IRegisterSpace& bar0);

// ---- PEEPHOLE (section 6) ----

// Reads `words` 32-bit words of VRAM from `vram_address` through the read/write port (RW_ADDR set once, RW_DATA streamed: the address
// advances by 4 after each access). BadArgument for an address that is not 4-byte aligned or a range past 29 bits (512 MiB).
[[nodiscard]] Nv30Status nv30_peephole_read(driver::IRegisterSpace& bar0, uint32_t vram_address, ArrayView<uint32_t> words);
// Writes through the same port.
[[nodiscard]] Nv30Status nv30_peephole_write(driver::IRegisterSpace& bar0, uint32_t vram_address, ArrayView<const uint32_t> words);
// One word through the paired write port: address then data, back to back (the memory write happens on the second register of the pair).
// Clears W_CTRL bit 8 first (paired mode).
[[nodiscard]] Nv30Status nv30_peephole_write_pair(driver::IRegisterSpace& bar0, uint32_t vram_address, uint32_t value);

}  // namespace hardware::nv_nv30

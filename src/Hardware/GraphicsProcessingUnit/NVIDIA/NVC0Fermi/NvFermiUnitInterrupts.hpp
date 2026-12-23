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

// The interrupt handlers of the small Fermi units (docs/Hardware/Nvidia/NVC0Fermi.md sections 14.6 to 14.10): PBUS, PRIVRING, PTIMER,
// GPIO and AUX, and LTC, plus which PMC bits the driver handles at all (14.1, 14.6, 14.7). Each handler reads its unit's status,
// acknowledges it as the document says and fills a fixed-size report; nothing allocates, so the handlers may run in the deferred half
// of the interrupt. Only the PRIVRING acknowledge waits (through the time source), so it must not run in the fast routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

// ---- PMC bits (14.1) ----

// The stall bits the driver arms in 0x000640: every unit it handles, and only those (an unhandled bit re-fires at once). PTHERM (bit 18,
// 14.7: temperature is polled), PBFB and PFFB (bits 13 and 27, 14.6: their reasons are described by no source) stay masked; CE1 only on
// engines in `copy_engines` (the chip's minus the fused ones), the PMU only on chips with one, PDISP only with `display` (not fused off,
// 7.2), the video bits only with `video` (their firmware loaded, 13.3).
uint32_t nvf_pmc_handled_mask(const NvFermiChip& chip, uint8_t copy_engines, bool display, bool video);

// ---- PBUS (14.9) ----

struct NvFermiPbusReport {
  uint32_t status = 0;            // 0x001100 & 0x001140 as found
  bool mmio_fault = false;        // bits 1-3
  uint32_t fault_causes = 0;      // those bits: 2 no response, 4 PRIVRING error, 8 timeout
  uint32_t fault_address = 0;     // 0x009084 bits 23:2
  bool fault_write = false;       // 0x009084 bit 1
  uint32_t fault_data = 0;        // 0x009088
  uint32_t disabled = 0;          // other bits, now disabled in 0x001140
};
// Handles one PBUS interrupt: for an MMIO fault reads the record, clears it (0x009084 = 0) and writes bits 1-3 back to 0x001100; any
// other pending bit is disabled in 0x001140. False when nothing was pending.
bool nvf_pbus_interrupt(driver::IRegisterSpace& bar0, NvFermiPbusReport* report);

// ---- PRIVRING (14.8) ----

enum class NvFermiStation : uint8_t { Hub, Rop, Gpc };
struct NvFermiPrivringError {
  NvFermiStation station = NvFermiStation::Hub;
  uint8_t index = 0;
  uint32_t address = 0;
  uint32_t data = 0;
  uint32_t status = 0;
};
inline constexpr uint32_t kNvfPrivringMaxRecords = 56;   // 8 hub + 16 ROP + 32 GPC stations, every bit the two status words can name
struct NvFermiPrivringReport {
  uint32_t status0 = 0, status1 = 0;   // 0x121c58, 0x121c5c
  uint32_t count = 0;
  NvFermiPrivringError errors[kNvfPrivringMaxRecords];
  uint32_t beyond_count = 0;           // pending bits of stations past the counts in 0x121c70/74/78 (no record read)
};
// Reads every station record a status bit names (stations below the hub/ROP/GPC counts), then acknowledges all: mask(0x121c4c, 0x3f,
// 2) and wait until 0x121c4c & 0x3f reads 0 (2 s). Timeout when the acknowledge does not finish; Ok also when nothing was pending.
[[nodiscard]] NvFermiStatus nvf_privring_interrupt(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiPrivringReport* report);

// ---- PTIMER (14.10) ----

// Acknowledges the alarm (0x009100 bit 0, write 1). True when the alarm had fired. Any other bit is left and reported in `other`.
bool nvf_ptimer_interrupt(driver::IRegisterSpace& bar0, uint32_t* other);

// ---- GPIO and AUX (14.7, shared PMC bit 21) ----

struct NvFermiGpioReport {
  uint32_t rising = 0;     // line n went high (lines 0-31)
  uint32_t falling = 0;    // line n went low
  uint32_t aux = 0;        // 4 bits per AUX channel: +0 plug, +1 unplug, +2 IRQ, +3 transfer done
};
// pending = status & enable for 0x00e054 (lines 0-15), 0x00e074 (lines 16-31) and 0x00e06c (AUX); each status value read is written back.
// False when nothing was pending.
bool nvf_gpio_interrupt(driver::IRegisterSpace& bar0, NvFermiGpioReport* report);

// ---- LTC (14.6, 9.7) ----

inline constexpr uint32_t kNvfLtcMaxRecords = 32;
struct NvFermiLtcError {
  uint8_t ltc = 0;
  uint8_t slice = 0;
  uint16_t reasons = 0;    // bits 15:0 of the slice status (names: nvf_ltc_reason_name)
};
struct NvFermiLtcReport {
  uint32_t ltc_mask = 0;   // 0x00017c
  uint32_t count = 0;
  NvFermiLtcError errors[kNvfLtcMaxRecords];
  uint32_t dropped = 0;    // records past kNvfLtcMaxRecords (acknowledged all the same)
  uint16_t all_reasons = 0;
};
// For every LTC c in 0x00017c and each slice s below `0x17e8dc >> 28`: read 0x141020 + c*0x2000 + s*0x400 and write the value back.
// False when no LTC was pending.
bool nvf_ltc_interrupt(driver::IRegisterSpace& bar0, NvFermiLtcReport* report);
// The name of LTC reason bit `bit` (0-15), "" for a bit the document does not name (7, 14, 15).
const char* nvf_ltc_reason_name(uint32_t bit);

}  // namespace hardware::nv_fermi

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

// PMC and PBUS of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 5.1, 5.2, 7.1 steps 5-6, 7.3, 14.1 and 14.5): the engine enable and
// reset register, the top-level interrupt (disarm, which units to call, re-arm), and the PBUS and GPIO interrupt handlers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kPmcIntr = 0x000100, kPmcIntrEn = 0x000140, kPmcEnable = 0x000200;
inline constexpr uint32_t kPbusIntr = 0x001100, kPbusIntrEn = 0x001140, kPbusMmioFaultAddr = 0x009084, kPbusMmioFaultData = 0x009088;
inline constexpr uint32_t kPbusIntrMmioFault = 1u << 3, kPbusIntrTherm = 1u << 16, kPbusIntrUser0 = 1u << 26;
inline constexpr uint32_t kPbusIntrEnInit = 0x00010008;
inline constexpr uint32_t kGpioIntrEn0 = 0x00e050, kGpioIntr0 = 0x00e054, kGpioIntrEn1 = 0x00e070, kGpioIntr1 = 0x00e074;

// 7.1 steps 5-6 and 7.3: PMC.ENABLE = all ones, interrupts disarmed while setting up, PBUS interrupts cleared and the init mask enabled.
void nv50_pmc_init(driver::IRegisterSpace& bar0);
// 5.1: resets one engine (clear its bits in 0x200, set them again, read 0x200 back). False (nothing written) for an engine without bits.
[[nodiscard]] bool nv50_engine_reset(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50Engine engine);
// Holds an engine in reset (clears its bits and reads back) or takes it out again; false for an engine without bits.
[[nodiscard]] bool nv50_engine_enable(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50Engine engine, bool enable);

// ---- Top-level interrupt (14.1) ----

// The handlers a pending INTR_0 asks for. Bit positions in Nv50IntrUnits.
enum class Nv50IntrUnit : uint8_t {
  Pmpeg, Msppp, Pfifo, Pgraph, Pcrypt, Sec, Pbsp, Msvld, Pvp, Mspdec, Pmu, Therm, Timer, Gpio, Ce0, Display, Bus, Software, FbFault,
  Count,
};
using Nv50IntrUnits = uint32_t;
constexpr Nv50IntrUnits nv50_intr_bit(Nv50IntrUnit u) { return Nv50IntrUnits{1} << static_cast<uint8_t>(u); }

// Which handlers INTR_0 = `intr0` needs on this chip with these engines present. An engine that is absent is not called (its bit is
// left in `unclaimed`); FbFault is set when any bit of the chip's VM-client mask is pending; on GT215 (which has PMPEG and MSPPP) bit 0
// calls both, each of which checks its own status.
struct Nv50IntrDecode {
  Nv50IntrUnits units = 0;
  uint32_t unclaimed = 0;   // INTR_0 bits no handler on this chip owns (bit 4 PMEDIA, bit 29 PPCI, the unknown GT215 bits, ...)
};
Nv50IntrDecode nv50_intr_decode(const Nv50Chip& chip, Nv50EngineSet engines, uint32_t intr0);

// 14.1 step 1-2: writes 0x140 = 0, reads it back (posting), returns INTR_0.
uint32_t nv50_intr_disarm(driver::IRegisterSpace& bar0);
// 14.1 step 5: 0x140 = 1, then the MSI re-arm when MSI is in use and the chip re-arms through the BAR0 mirror. Returns false when MSI is
// in use and the chip must be re-armed through the real configuration space (the caller does that write).
[[nodiscard]] bool nv50_intr_rearm(const Nv50Chip& chip, driver::IRegisterSpace& bar0, bool msi);

// ---- PBUS (14.5) ----

class INv50ThermalAlarm {
 public:
  // Called for PBUS bit 16 (G84-GT200, MCP7x) before PBUS acknowledges it: the PTHERM handler of 15.4 (hysteresis, 0x20100).
  virtual void thermal_alarm() = 0;

 protected:
  ~INv50ThermalAlarm() = default;
};

struct Nv50PbusReport {
  uint32_t status = 0;              // 0x1100 & 0x1140 as read
  bool mmio_fault = false;
  uint32_t fault_address = 0;       // 0x9084 bits 23:2 (byte address)
  bool fault_write = false;         // 0x9084 bit 1
  uint32_t fault_data = 0;          // 0x9088
  bool thermal = false;             // bit 16 handled
  uint32_t disabled = 0;            // unknown bits now masked off in 0x1140
};
// Handles the PBUS interrupt. Bit 3: reads the fault address and data and acknowledges it. Bit 16: calls `thermal` (if any) and
// acknowledges it. Any other pending bit is cleared from 0x1140. False if PBUS had nothing pending.
[[nodiscard]] bool nv50_pbus_intr(driver::IRegisterSpace& bar0, INv50ThermalAlarm* thermal, Nv50PbusReport* report);

// ---- GPIO (14.5) ----

struct Nv50GpioEvents {
  uint32_t rising = 0;    // one bit per line (0-31) that went high
  uint32_t falling = 0;   // one bit per line that went low
};
// Reads 0xe054 & 0xe050 (and on G94+ 0xe074 & 0xe070), writes the pending bits back to acknowledge, and returns them per line. False
// if nothing was pending.
[[nodiscard]] bool nv50_gpio_intr(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50GpioEvents* events);
// Enables (or disables) the interrupt of `line` going high and going low; false for a line the chip does not have.
[[nodiscard]] bool nv50_gpio_intr_enable(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t line, bool enable);

}  // namespace hardware::nv_nv50

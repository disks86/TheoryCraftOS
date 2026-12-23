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

// GPIO lines of the display (docs/Hardware/Nvidia/DisplayEvo.md 5.9, 12.13, 14.5): driving and sensing a line for every implementation
// (NV10 PCRTC fields, NV50/G94 nibbles, GF119/GK104 per-line registers with the 0xd604 latch, GA102 at 0x021200), the functions of the
// VBIOS GPIO table with their polarity, the reset to the table's defaults, the power-status check of driver init, and the edge interrupts.
//
// Locking: drive(), set(), reset() and set_interrupt() do read-modify-writes and must be serialized by the owner. service_interrupt()
// writes only the status registers (it reads the enables), so it may run in the fast interrupt routine while the owner drives a line.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// Function tags the display uses (12.13.1, VideoBios.md "GPIO table").
namespace gpio_function {
inline constexpr uint8_t kPanelPower = 0x01;
inline constexpr uint8_t kHpd0 = 0x07, kHpd1 = 0x08, kHpd2 = 0x51, kHpd3 = 0x52, kHpd4 = 0x5e, kHpd5 = 0x5f, kHpd6 = 0x60;
inline constexpr uint8_t kTvDac0 = 0x0c, kTvDac1 = 0x2d;
inline constexpr uint8_t kPowerEvent = 0x10, kPowerAlert = 0x4c, kExternalPowerLow = 0x79;   // asserted = external power missing
inline constexpr uint8_t kUnused = 0xff;
// The connector table's HPD index (0 to 6) to its function tag; kUnused past 6.
constexpr uint8_t hpd(uint32_t index) {
  constexpr uint8_t kTags[7] = {kHpd0, kHpd1, kHpd2, kHpd3, kHpd4, kHpd5, kHpd6};
  return index < 7 ? kTags[index] : kUnused;
}
}  // namespace gpio_function

// Edges seen by one service_interrupt() call: bit n = line n.
struct NvEvoGpioEvents {
  uint32_t rising = 0;
  uint32_t falling = 0;
  bool any() const { return (rising | falling) != 0; }
};

class NvEvoGpio {
 public:
  // `gsp_rm`: TU102+ with GSP-RM, where the GK104/GA102 GPIO block is GSP-RM's (1.1): every call answers GspOwned.
  NvEvoGpio(driver::IRegisterSpace& bar0, const NvEvoChip& chip, bool gsp_rm = false);

  // Lines that can be driven, and lines that have edge interrupts (NV10: 14 and 16; NV50: 16; G94 and later: 32; none: 0).
  uint32_t lines() const;
  uint32_t interrupt_lines() const;

  // Drives line `line` with direction flag `input` (D of the VBIOS table: true = input / tristate, 12.13.1) and output value `value`.
  [[nodiscard]] NvEvoStatus drive(uint32_t line, bool input, bool value);
  // The sensed level of the line.
  [[nodiscard]] NvEvoStatus sense(uint32_t line, bool& level);

  // Finds the GPIO table entry of `function` (with line `line`, or any line when `line` is kAnyLine). NotFound when there is none.
  static constexpr uint8_t kAnyLine = 0xff;
  [[nodiscard]] static NvEvoStatus find(const INvEvoBios& bios, uint8_t function, uint8_t line, NvEvoGpioEntry& out);
  // Puts a function into logical state `on` with its entry's polarity (log[on]).
  [[nodiscard]] NvEvoStatus set(const INvEvoBios& bios, uint8_t function, uint8_t line, bool on);
  // Reads a function's logical state: asserted when the sensed level equals bit 0 of log[1].
  [[nodiscard]] NvEvoStatus get(const INvEvoBios& bios, uint8_t function, uint8_t line, bool& on);

  // Puts every function of the table into its default state and writes its special-function routing (12.13.1, VideoBios.md "GPIO
  // reset"): NV50/G94 the 0xe100/0xe28c masks, GF119+ the line register's low byte and the 0xd740 special-input routing. Unsupported on
  // NV10, which has no documented reset. Every valid entry is reset even when one is not; BadArgument then names the bad entry's failure.
  [[nodiscard]] NvEvoStatus reset(const INvEvoBios& bios);

  // Driver init's power check (12.13.1): `missing` is true when any present function 0x10, 0x4c or 0x79 is asserted.
  [[nodiscard]] NvEvoStatus power_missing(const INvEvoBios& bios, bool& missing);

  // Interrupts (12.13.1 table, 14.5). init_interrupts() disables every edge and clears what is pending. set_interrupt() turns the
  // rising and/or falling edge of one line on or off.
  [[nodiscard]] NvEvoStatus init_interrupts();
  [[nodiscard]] NvEvoStatus set_interrupt(uint32_t line, bool rising, bool falling, bool enable);
  // Reads status & enable of every bank, acknowledges by writing the status value read back, and reports the enabled edges. Allocates
  // nothing and never waits. DeviceLost when a status register reads all-ones (nothing is written then).
  [[nodiscard]] NvEvoStatus service_interrupt(NvEvoGpioEvents& out);

 private:
  struct Bank {
    uint32_t status = 0;
    uint32_t enable = 0;
  };
  // The interrupt register pair of lines 16*bank to 16*bank + 15; false for a bank the implementation does not have.
  bool bank(uint32_t index, Bank& out) const;
  [[nodiscard]] NvEvoStatus usable() const;

  driver::IRegisterSpace& bar0_;
  NvEvoGpioImpl impl_;
  bool gsp_rm_;
};

}  // namespace hardware::nv_evo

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

// The GPU's GPIO lines as the VBIOS tables describe them (docs/Hardware/Nvidia/VideoBios.md section 6, "GPIO registers", "GPIO table",
// section 14): drive, sense and interrupt registers of every generation, the logical state of a GPIO function, the GPIO reset of the
// GPIO 4.0 and 4.1 tables, the hot-plug line of a connector and the auxiliary-power check.
//
// The object is not synchronized: its owner serializes calls (the drive registers are read-modify-written).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"

namespace hardware {
namespace nv_vbios {

enum class NvVbiosGpioGeneration : uint8_t {
  None,    // NV04/NV05: no GPIO block described
  Nv10,    // NV10 - NV4x (and the C51 - C7x IGPs)
  Nv50,    // NV50, G84, G86, G92: 16 interrupt lines
  G94,     // G94 - GF11x: 32 interrupt lines
  Gf119,   // GF119: per-line drive registers, G94 interrupts
  Gk104,   // GK104 - Ampere GA100
  Ga102,   // GA102 and later
};
// From the chipset number of PMC_BOOT_0.
NvVbiosGpioGeneration gpio_generation(uint16_t chipset);

// Register offsets of each generation (BAR0).
inline constexpr uint32_t kGpioNv10Lines01 = 0x600818, kGpioNv10Lines29 = 0x60081c, kGpioNv10Lines1013 = 0x600850;
inline constexpr uint32_t kGpioNv10IrqStatus = 0x001104, kGpioNv10IrqEnable = 0x001144;
inline constexpr uint32_t kGpioNv50Drive[4] = {0x00e104, 0x00e108, 0x00e280, 0x00e284};
inline constexpr uint32_t kGpioNv50IrqStatus = 0x00e054, kGpioNv50IrqEnable = 0x00e050, kGpioG94IrqStatusHigh = 0x00e074,
                          kGpioG94IrqEnableHigh = 0x00e070;
inline constexpr uint32_t kGpioNv50Reset[2] = {0x00e100, 0x00e28c};
inline constexpr uint32_t kGpioGf119Line = 0x00d610, kGpioGa102Line = 0x021200, kGpioGf119Latch = 0x00d604, kGpioGf119Input = 0x00d740;
inline constexpr uint32_t kGpioGk104IrqStatus[2] = {0x00dc00, 0x00dc80}, kGpioGk104IrqEnable[2] = {0x00dc08, 0x00dc88};
inline constexpr uint32_t kGpioGa102IrqStatus[2] = {0x021640, 0x02164c}, kGpioGa102IrqEnable[2] = {0x021648, 0x021654};

enum class NvVbiosGpioStatus : uint8_t {
  Ok,
  BadLine,       // a line number outside the generation's range
  Unsupported,   // the generation has no such register (NV04/NV05, GPIO reset on NV10, a table version of another generation)
  Absent,        // the function is not in the GPIO table
  Truncated,     // the GPIO table runs past the image
};

class NvVbiosGpio {
 public:
  NvVbiosGpio(driver::IRegisterSpace& bar0, NvVbiosGpioGeneration generation) : bar0_(bar0), generation_(generation) {}

  NvVbiosGpioGeneration generation() const { return generation_; }
  uint32_t line_count() const;             // lines the drive registers have
  uint32_t interrupt_line_count() const;   // 16 on NV10 and NV50, 32 from G94

  // Drives `line`: `input` = D (1 = input / tristate, 0 = output), `out` = the level driven when it is an output.
  [[nodiscard]] NvVbiosGpioStatus drive(uint8_t line, bool input, bool out);
  // The level the line has.
  [[nodiscard]] NvVbiosGpioStatus sense(uint8_t line, bool* level);

  // A function's logical state: drive log[state] of its entry; read state = (level == (log[1] & 1)).
  [[nodiscard]] NvVbiosGpioStatus set(const NvVbiosGpioEntry& entry, bool state);
  [[nodiscard]] NvVbiosGpioStatus get(const NvVbiosGpioEntry& entry, bool* state);

  // Enables (or disables) the "went high" and "went low" interrupts of `line`.
  [[nodiscard]] NvVbiosGpioStatus set_interrupt(uint8_t line, bool went_high, bool went_low);
  // Reads status & enable of every bank and acknowledges by writing the status value read back. Bit n of each mask = line n.
  void acknowledge(uint32_t* went_high, uint32_t* went_low);

  // Puts one table entry into its default state (section 6, "GPIO reset"): GPIO 4.0 tables on NV50 - GF11x registers, GPIO 4.1 tables
  // from GF119. Unused entries (function 0xff) are left alone (Ok).
  [[nodiscard]] NvVbiosGpioStatus reset_entry(uint8_t table_version, const NvVbiosGpioEntry& entry);
  // Every entry of the table.
  [[nodiscard]] NvVbiosGpioStatus reset(const NvVbiosRom& rom, const NvVbiosGpioTable& table);

 private:
  [[nodiscard]] bool line_valid(uint8_t line) const { return line < line_count(); }
  uint32_t line_register(uint8_t line) const { return (generation_ == NvVbiosGpioGeneration::Ga102 ? kGpioGa102Line : kGpioGf119Line) + 4u * line; }
  // The status and enable registers of interrupt bank `bank` (lines 16 x bank ...); false when the generation has no such bank.
  bool interrupt_bank(uint32_t bank, uint32_t* status, uint32_t* enable) const;

  driver::IRegisterSpace& bar0_;
  NvVbiosGpioGeneration generation_;
};

// The GPIO line of a connector's hot-plug function. Absent when the connector has no hot-plug select or the table has no such function.
[[nodiscard]] NvVbiosGpioStatus connector_hotplug_line(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, const NvVbiosGpioTable& table,
                                                       const NvVbiosPciIds& ids, const NvVbiosConnector& connector, NvVbiosGpioEntry* out);

// GPIO functions 0x10, 0x4c and 0x79 asserted mean the board lacks auxiliary power (section 14). *missing = any of them asserted; Absent
// when the table has none of them.
[[nodiscard]] NvVbiosGpioStatus check_auxiliary_power(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, const NvVbiosGpioTable& table,
                                                      const NvVbiosPciIds& ids, NvVbiosGpio& gpio, bool* missing);

}  // namespace nv_vbios
}  // namespace hardware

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

// GPIO lines and I2C buses of an NV30/NV40-family board (docs/Hardware/Nvidia/NV30NV40.md section 5 "GPIO and I2C", section 6
// "Bit-banged I2C (NV04 style)"), on top of VideoBios:
//   - Nv30Gpio: the functions of the DCB GPIO table (fan, fan sense, VID bits, TV DAC, ...) driven through VideoBios's NV10-generation
//     GPIO registers (0x600818 lines 0-1, 0x60081c lines 2-9, 0x600850 lines 10-13); the "log" value of a function's entry is written
//     unchanged (direction bit 1 = input), an input-only function is set to input before it is read, and a line the DCB does not assign
//     is never touched (line 8 may be the hardware-slowdown input, section 5);
//   - Nv30I2cBus: one CCB bus through VideoBios's bit-bang (NV04 CRTC pins of head 0, or the NV4E register at 0x600800 + port), with the
//     SMBus byte transfers that the thermal code (Nv30Therm.hpp) uses.
//
// The CRTC pins are reached through head 0's CR index/data ports: the bring-up (Nv30Boot, B4) has unlocked CR1F and set the CR44 owner
// to head 0 on two-head Rankine chips before any bus is used. Neither object is synchronized: the owner serializes calls.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Therm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosI2c.hpp"

namespace hardware::nv_nv30 {

// Section 5: the GPIO block of every chip of the family is the NV10 one (14 lines).
inline constexpr nv_vbios::NvVbiosGpioGeneration kNv30GpioGeneration = nv_vbios::NvVbiosGpioGeneration::Nv10;
inline constexpr uint32_t kNv30GpioLines = 14;

// The VBIOS tables a GPIO lookup needs, owned by the caller (the parsed ROM of the board).
struct Nv30GpioTables {
  const nv_vbios::NvVbiosRom* rom = nullptr;
  nv_vbios::NvVbiosDcbHeader dcb{};
  nv_vbios::NvVbiosGpioTable table{};
  nv_vbios::NvVbiosPciIds ids{};
};

// The DCB GPIO functions as the display code drives them (the TV-DAC lines of load detection and TV DPMS). Unsupported when the board's
// table has no such function: the caller then leaves the line alone.
class INv30GpioFunctions {
 public:
  [[nodiscard]] virtual Nv30Status set(uint8_t function, bool state) = 0;
  [[nodiscard]] virtual Nv30Status get(uint8_t function, bool* state) = 0;

 protected:
  ~INv30GpioFunctions() = default;
};

// DCB GPIO function tags of the TV DACs (section 12).
inline constexpr uint8_t kNv30GpioTvDac0 = 0x0c, kNv30GpioTvDac1 = 0x2d;

class Nv30Gpio final : public INv30GpioFunctions {
 public:
  Nv30Gpio(driver::IRegisterSpace& bar0, const Nv30GpioTables& tables) : gpio_(bar0, kNv30GpioGeneration), tables_(tables) {}

  // The table entry of `function` (first match). Unsupported without a GPIO table, Unsupported (Absent in the VBIOS sense) when the
  // function is not in it, NoDevice when the table runs past the image.
  [[nodiscard]] Nv30Status find(uint8_t function, nv_vbios::NvVbiosGpioEntry* out) const;
  // Drives a function to logical state `state` (log[state] of its entry). BadArgument for a line outside 0 - 13.
  [[nodiscard]] Nv30Status set(const nv_vbios::NvVbiosGpioEntry& entry, bool state);
  [[nodiscard]] Nv30Status set(uint8_t function, bool state) override;
  // A function's logical state: the level read equals log[1] bit 0.
  [[nodiscard]] Nv30Status get(const nv_vbios::NvVbiosGpioEntry& entry, bool* state);
  [[nodiscard]] Nv30Status get(uint8_t function, bool* state) override;
  // An input-only function (fan sense, hot-plug, thermal event): the line's direction is set to input (1) first, then its sense bit read.
  [[nodiscard]] Nv30Status prepare_input(const nv_vbios::NvVbiosGpioEntry& entry);
  [[nodiscard]] Nv30Status sense(const nv_vbios::NvVbiosGpioEntry& entry, bool* level);

  nv_vbios::NvVbiosGpio& raw() { return gpio_; }

 private:
  nv_vbios::NvVbiosGpio gpio_;
  Nv30GpioTables tables_;
};

// One I2C bus of the CCB table.
class Nv30I2cBus final : public INv30I2cBus {
 public:
  Nv30I2cBus(driver::IRegisterSpace& bar0, driver::ITimeSource& time) : bus_(bar0, time, kNv30GpioGeneration) {}

  // Binds a CCB entry: the NV04 CRTC pins or the NV4E register. Unsupported for any other kind of entry (these chips have no I2C port
  // registers and no AUX).
  [[nodiscard]] Nv30Status attach(const nv_vbios::NvVbiosCcbEntry& entry);
  bool attached() const { return attached_; }

  [[nodiscard]] nv_vbios::NvVbiosI2cStatus read_byte(uint8_t address7, uint8_t reg, uint8_t* value) override;
  [[nodiscard]] nv_vbios::NvVbiosI2cStatus write_byte(uint8_t address7, uint8_t reg, uint8_t value) override;
  // The bus runs at VideoBios's bit-bang timing (1 us per edge, 5 us hold) whatever is asked here: the shared bit-bang has no slower
  // mode (integration request R5 in the status file). The request is kept so that the caller can see what the part wanted.
  void set_half_period_us(uint32_t us) override { requested_half_period_us_ = us; }
  [[nodiscard]] nv_vbios::NvVbiosI2cStatus probe(uint8_t address7) override;
  uint32_t requested_half_period_us() const { return requested_half_period_us_; }

  // Plain transfers (EDID, the TV encoder and TMDS transmitter registers).
  [[nodiscard]] nv_vbios::NvVbiosI2cStatus write(uint8_t address7, ConstByteView data);
  [[nodiscard]] nv_vbios::NvVbiosI2cStatus write_read(uint8_t address7, ConstByteView data, ByteView out);

 private:
  nv_vbios::NvVbiosI2cBitBang bus_;
  bool attached_ = false;
  uint32_t requested_half_period_us_ = 0;
};

}  // namespace hardware::nv_nv30

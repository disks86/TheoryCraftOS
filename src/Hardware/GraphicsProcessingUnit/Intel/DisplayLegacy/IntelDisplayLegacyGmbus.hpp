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

// The DDC buses of the legacy display (docs/Hardware/Intel/DisplayLegacy.md section 12.15): the GMBUS I2C engine, with I2C driven by
// software over the pin pair's GPIO register where GMBUS cannot be used (i830) or timed out. Each bus is an II2cBus, so the EDID of
// a connector is read with i2c_edid::read() (AMD/I2cEdid.hpp, the vendor-neutral reader the contract names).
//
// Locking: one transfer at a time per display (GMBUS is one engine for every pin). The family unit serialises the calls; the class
// itself keeps no lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

// GMBUS0 pin numbers (section 12.15 table).
enum class GmbusPin : uint8_t { Ssc = 1, Vga = 2, Panel = 3, DpC = 4, DpB = 5, DpD = 6 };

// Whether the platform has the pin, and the GPIO register (GPIO_n) of its pair.
[[nodiscard]] bool gmbus_pin_present(const Chip& chip, GmbusPin pin);
[[nodiscard]] uint32_t gmbus_pin_gpio(GmbusPin pin);

enum class I2cResult : uint8_t {
  Ok,
  NoDevice,     // no acknowledge (GMBUS_SATOER, or a NAK on the lines)
  Timeout,      // GMBUS did not answer in time (the bus falls back to bit-banging), or the clock was held low
  BadMessage,   // an empty transfer, an empty message, or more than the engine can address
  NoPin,
};

class IntelDisplayLegacyGmbus final : public II2cBus {
 public:
  static constexpr uint64_t kWaitUs = 50000;       // each GMBUS wait (HW_RDY, HW_WAIT_PHASE)
  static constexpr uint64_t kIdleUs = 10000;       // GMBUS_ACTIVE clear after the stop
  static constexpr uint64_t kPollUs = 10;
  static constexpr uint32_t kHalfPeriodUs = 5;     // bit-banging at 100 kHz
  static constexpr uint64_t kStretchUs = 2200;     // longest a device may hold the clock low (VESA DDC)

  IntelDisplayLegacyGmbus(const DisplayIo& io, GmbusPin pin);

  [[nodiscard]] bool transfer(ArrayView<Message> messages) override;
  // The same transfer with the reason of a failure.
  [[nodiscard]] I2cResult transfer_result(ArrayView<Message> messages);

  // The IVCH DVO chip's register read (section 12.13.3), always bit-banged: start, the address with the read bit, the register byte
  // sent without a new start, then out.size() bytes read without a new start, stop. NoDevice when a byte is not acknowledged.
  [[nodiscard]] I2cResult read_after_register(uint8_t address, uint8_t reg, ByteView out);

  // Whether the bus now bit-bangs (i830, or after a GMBUS timeout).
  [[nodiscard]] bool bit_banging() const { return force_bit_; }
  // Forces bit-banging on (DVO chip probing, section 12.13.3) or lets GMBUS run again (never on i830, which has no GMBUS).
  void set_bit_banging(bool on) { force_bit_ = on || io_.platform() == Platform::I830; }
  GmbusPin pin() const { return pin_; }

 private:
  enum class Wait : uint8_t { Ok, Nak, Timeout };
  [[nodiscard]] Wait wait_status(uint32_t bit, uint64_t timeout_us);
  [[nodiscard]] I2cResult gmbus_transfer(ArrayView<Message> messages, bool* idle_timeout);
  [[nodiscard]] Wait gmbus_message(const Message& message, uint32_t index_bits, bool index_2byte, uint16_t index16);
  void gmbus_recover_nak();

  // Bit-banging (section 12.15 "GPIO bit-banging").
  [[nodiscard]] I2cResult bit_transfer(ArrayView<Message> messages);
  void drive(bool clock, bool high);
  [[nodiscard]] bool line(bool clock);
  [[nodiscard]] bool clock_high();
  void start();
  void stop();
  [[nodiscard]] bool send_byte(uint8_t value);
  [[nodiscard]] uint8_t receive_byte(bool acknowledge);

  DisplayIo io_;
  GmbusPin pin_;
  bool present_;
  bool force_bit_;
  bool stretched_ = false;
};

}  // namespace hardware::intel_display_legacy

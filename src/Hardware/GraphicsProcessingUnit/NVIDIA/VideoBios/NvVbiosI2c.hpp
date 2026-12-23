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

// Bit-banged I2C over the buses of the CCB table (docs/Hardware/Nvidia/VideoBios.md section 6, "I2C (CCB) table", "Bit-bang registers"):
// the NV04 CRTC-indexed pins, the NV4E register, the NV50 - GT21x port registers and the GF119+ port registers, with the document's
// timing (1 us after each edge, 5 us hold, clock stretching polled every 1 us for up to 2.2 ms) through the ITimeSource. The hardware
// I2C/AUX engines are DisplayEvo's.
//
// One object drives one bus; it is not synchronized (the owner serializes transfers on a bus).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

inline constexpr uint32_t kCrtcIndexHead0 = 0x6013d4, kCrtcDataHead0 = 0x6013d5;
inline constexpr uint32_t kI2cNv50Ports[10] = {0x00e138, 0x00e150, 0x00e168, 0x00e180, 0x00e254, 0x00e274, 0x00e764, 0x00e780, 0x00e79c, 0x00e7b8};
inline constexpr uint32_t kI2cGf119Port = 0x00d014, kI2cGf119PortStride = 0x20;
inline constexpr uint32_t kI2cRiseFallUs = 1, kI2cHoldUs = 5, kI2cStretchTimeoutUs = 2200;

enum class NvVbiosI2cStatus : uint8_t {
  Ok,
  Nack,          // the device did not acknowledge its address or a byte
  Timeout,       // SCL stayed low for 2.2 ms after it was released (clock stretching that never ended)
  Busy,          // the bus could not be brought idle before a start
  Unsupported,   // not a bit-bang entry (an AUX entry, a PMGR entry, an unused one) or a port the generation lacks
};

class NvVbiosI2cBitBang {
 public:
  NvVbiosI2cBitBang(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvVbiosGpioGeneration generation)
      : bar0_(bar0), time_(time), generation_(generation) {}

  // Binds the bus of a CCB entry and puts its pins in the idle state (NV50 / GF119 ports: the initial value 0x7). Unsupported for an entry
  // that is not bit-banged.
  [[nodiscard]] NvVbiosI2cStatus attach(const NvVbiosCcbEntry& entry);

  // A write of `data` to 7-bit `address`.
  [[nodiscard]] NvVbiosI2cStatus write(uint8_t address, ConstByteView data);
  // A read of out.size() bytes.
  [[nodiscard]] NvVbiosI2cStatus read(uint8_t address, ByteView out);
  // A write followed by a repeated start and a read (register reads, EDID).
  [[nodiscard]] NvVbiosI2cStatus write_read(uint8_t address, ConstByteView data, ByteView out);

 private:
  enum class Kind : uint8_t { None, Nv04, Nv4e, Nv50, Gf119 };
  void drive_scl(bool high);
  void drive_sda(bool high);
  bool sense_scl();
  bool sense_sda();
  uint8_t crtc_read(uint8_t index);
  void crtc_write(uint8_t index, uint8_t value);
  [[nodiscard]] bool raise_scl();
  [[nodiscard]] NvVbiosI2cStatus start();
  void stop();
  [[nodiscard]] NvVbiosI2cStatus write_bit(bool bit);
  [[nodiscard]] NvVbiosI2cStatus read_bit(bool* bit);
  [[nodiscard]] NvVbiosI2cStatus write_byte(uint8_t byte);
  [[nodiscard]] NvVbiosI2cStatus read_byte(bool ack, uint8_t* byte);
  [[nodiscard]] NvVbiosI2cStatus transfer(uint8_t address, ConstByteView data, ByteView out);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvVbiosGpioGeneration generation_;
  Kind kind_ = Kind::None;
  uint32_t reg_ = 0;          // the port register (NV4E, NV50, GF119)
  uint8_t drive_ = 0, sense_ = 0;   // NV04 CRTC indexes
  uint32_t shadow_ = 0;       // NV50: the value last written
};

}  // namespace nv_vbios
}  // namespace hardware

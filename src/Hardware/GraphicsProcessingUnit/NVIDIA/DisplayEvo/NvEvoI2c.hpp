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

// Bit-banged I2C of the display (docs/Hardware/Nvidia/DisplayEvo.md 12.10, VideoBios.md "I2C (CCB) table"): the port of a CCB entry for
// the chip's I2C implementation, the line access of each register form (NV04 VGA CRTC registers, NV4E 0x600800 registers, the ten NV50
// port registers with their shadow, the GF119+ 0xd014 ports with sense bits), and the protocol over them (start, repeated start, stop,
// 9-clock bytes with ACK, 7-bit addresses, clock stretching up to 2.2 ms, the 9-pulse bus reset). NvEvoI2cBus is a hardware::II2cBus,
// so the EDID reader (AMD/I2cEdid.hpp) runs on it.
//
// Locking: a bus is used by one thread at a time (its owner serializes the transfers of a port). It waits through ITimeSource between
// line changes, so it must not run in an interrupt routine or under a spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// The line register forms of 12.10.1.
enum class NvEvoI2cPins : uint8_t { None, Nv04Crtc, Nv4e, Nv50, Gf119 };

// What a CCB entry gives on this chip: a bit-bang bus (pins != None), an AUX channel (aux != kNone), and whether the two share a pad.
struct NvEvoI2cPort {
  static constexpr uint8_t kNone = 0x1f;

  NvEvoI2cPins pins = NvEvoI2cPins::None;
  uint32_t drive = 0;      // Nv04Crtc: drive CRTC index; Nv4e: the register 0x600800 + offset; Nv50 / Gf119: the port register
  uint32_t sense = 0;      // Nv04Crtc: sense CRTC index; otherwise the same register as drive
  uint8_t aux = kNone;     // the AUX channel of this entry (an NvioAux or Pmgr entry, or the channel a shared NVIO bit-bang pad belongs to)
  bool shared = false;     // a hybrid pad (12.11.3): its pad index is the AUX channel
};

// Translates a CCB entry for the chip's I2C implementation. Unsupported for an entry type the implementation does not have (an NV04
// entry on an NVIO chip, an AUX entry before G94 or on GF117); BadArgument for a port number past the register table; NotFound for an
// unused entry; GspOwned when GSP-RM drives the GM200 I2C block (1.1).
[[nodiscard]] NvEvoStatus nv_evo_i2c_port(const NvEvoChip& chip, bool gsp_rm, const NvEvoCcbEntry& entry, NvEvoI2cPort& out);
// The same for CCB entry `index` of the VBIOS (NotFound when the table has none).
[[nodiscard]] NvEvoStatus nv_evo_i2c_lookup(const NvEvoChip& chip, bool gsp_rm, const INvEvoBios& bios, uint32_t index, NvEvoI2cPort& out);

// Line access of one bit-bang port (12.10.1). Levels are true = high (released).
class NvEvoI2cLines {
 public:
  NvEvoI2cLines(driver::IRegisterSpace& bar0, const NvEvoI2cPort& port);
  // NV50 and GF119: writes the initial value 7 (both lines released, bit-bang mode). Nothing on NV04 and NV4E.
  void init();
  void set_scl(bool high);
  void set_sda(bool high);
  bool scl();
  bool sda();

 private:
  uint8_t crtc_read(uint32_t index);
  void crtc_write(uint32_t index, uint8_t value);
  void write_shadow();

  driver::IRegisterSpace& bar0_;
  NvEvoI2cPort port_;
  uint32_t shadow_ = 7;   // NV50 / GF119: the last value written (the driver writes both lines each time)
};

class NvEvoI2cBus final : public hardware::II2cBus {
 public:
  // Timing of 12.10.1: 1 us after each rise or fall, 5 us hold, up to 2.2 ms for a slave stretching the clock (polled every 1 us).
  static constexpr uint32_t kRiseFallUs = 1, kHoldUs = 5, kStretchUs = 2200, kResetPulses = 9;

  NvEvoI2cBus(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, const NvEvoI2cPort& port);

  // Prepares the port: Unsupported when it has no bit-bang pins; a shared pad is put into I2C mode; NV50/GF119 lines get their initial
  // value.
  [[nodiscard]] NvEvoStatus init();
  // Runs the messages with repeated starts between them and a stop at the end, also after a failure. NoDevice when an address is not
  // acknowledged, Nack when a written data byte is not, Timeout when a slave holds SCL low past 2.2 ms, BusError when SDA stays low
  // at a start (another master or a stuck slave), BadArgument for an address above 0x7f.
  [[nodiscard]] NvEvoStatus xfer(ArrayView<const II2cBus::Message> messages);
  bool transfer(ArrayView<II2cBus::Message> messages) override;
  // Frees a bus whose slave holds SDA low: 9 SCL pulses with SDA released, then a stop. BusError when SDA is still low afterwards.
  [[nodiscard]] NvEvoStatus reset_bus();

 private:
  [[nodiscard]] NvEvoStatus raise_scl();
  [[nodiscard]] NvEvoStatus start();
  [[nodiscard]] NvEvoStatus stop();
  [[nodiscard]] NvEvoStatus write_bit(bool bit);
  [[nodiscard]] NvEvoStatus read_bit(bool& bit);
  [[nodiscard]] NvEvoStatus write_byte(uint8_t byte, bool& acked);
  [[nodiscard]] NvEvoStatus read_byte(uint8_t& byte, bool ack);
  [[nodiscard]] NvEvoStatus message(const II2cBus::Message& m);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  NvEvoI2cPort port_;
  NvEvoI2cLines lines_;
};

}  // namespace hardware::nv_evo

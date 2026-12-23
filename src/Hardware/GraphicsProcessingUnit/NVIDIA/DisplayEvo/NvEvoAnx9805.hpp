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

// The Analogix ANX9805 DisplayPort transmitter behind a PIOR (docs/Hardware/Nvidia/DisplayEvo.md 12.14.5, 12.14.6): its three I2C register
// blocks on the output's bus (main "pad", DDC, AUX) for DCB external link types 0x0d and 0x0e, the EDID read through the DDC block, AUX
// transfers of up to 16 bytes (native DPCD and I2C over AUX), and the link training the chip does itself. NvEvoAnx9805 is an IDpcdAux;
// NvEvoAnx9805Ddc and NvEvoAnx9805AuxI2c are II2cBus views for the EDID reader (AMD/I2cEdid.hpp): the DDC block for a TMDS output, I2C
// over AUX for a DP one (12.14.4 step 6, 12.14.5 step 1).
//
// Locking: one caller at a time per bus; every poll sleeps 5 ms, so it runs from a context that can.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// The chip's 7-bit I2C addresses for a DCB external link type (12.14.6).
struct NvEvoAnx9805Addresses {
  uint8_t main = 0, ddc = 0, aux = 0;
};
inline constexpr uint8_t kNvEvoAnx9805LinkA = 0x0d, kNvEvoAnx9805LinkB = 0x0e;
// BadArgument for a link type that is not an ANX9805.
[[nodiscard]] NvEvoStatus nv_evo_anx9805_addresses(uint8_t link_type, NvEvoAnx9805Addresses& out);

class NvEvoAnx9805 final : public hardware::IDpcdAux {
 public:
  static constexpr uint64_t kPollUs = 5000;       // every poll of 12.14.6
  static constexpr uint32_t kPolls = 32;          // DDC byte and AUX done
  static constexpr uint32_t kTrainPolls = 100;    // 500 ms of training
  static constexpr uint64_t kDdcSettleUs = 5000;
  static constexpr uint32_t kMaxAuxBytes = 16;
  static constexpr uint32_t kMaxDdcBytes = 255;   // the length register is one byte

  NvEvoAnx9805(hardware::II2cBus& bus, driver::ITimeSource& time) : bus_(bus), time_(time) {}
  // Takes the addresses of the link type. BadArgument for another type.
  [[nodiscard]] NvEvoStatus init(uint8_t link_type);
  const NvEvoAnx9805Addresses& addresses() const { return addr_; }

  // One register of one block. NoDevice when the chip does not answer.
  [[nodiscard]] NvEvoStatus read_reg(uint8_t block, uint8_t reg, uint8_t& value);
  [[nodiscard]] NvEvoStatus write_reg(uint8_t block, uint8_t reg, uint8_t value);

  // The DDC block (12.14.6 "DDC (EDID) read"): reset, settle, then the messages: a one-byte write to 0x50 sets the offset, a one-byte
  // write to 0x30 the segment, a read from 0x50 reads at the current segment and offset (which then moves on by the length). Unsupported
  // for any other message; Timeout when a byte never comes; BadArgument for a read longer than 255 bytes. The block is stopped at the end
  // whatever happened.
  [[nodiscard]] NvEvoStatus ddc_xfer(ArrayView<const II2cBus::Message> messages);

  // One AUX transfer (12.14.6 "AUX transfer"): `type` is the DP request code (aux_request in NvEvoAux.hpp: bit 0 read, bit 3 native,
  // bit 2 MOT), `data` 1 to 16 bytes read into or written from. BusError when the chip flags an error, Timeout when it never finishes,
  // BadArgument for an empty or longer transfer or one that runs past the 20-bit address space.
  [[nodiscard]] NvEvoStatus aux(uint8_t type, uint32_t address, ByteView data);
  // Native DPCD access in chunks of 16 bytes.
  [[nodiscard]] NvEvoStatus read_dpcd(uint32_t address, ByteView out);
  [[nodiscard]] NvEvoStatus write_dpcd(uint32_t address, ConstByteView data);
  bool dpcd_read(uint32_t address, ByteView out) override { return read_dpcd(address, out) == NvEvoStatus::Ok; }
  bool dpcd_write(uint32_t address, ConstByteView data) override { return write_dpcd(address, data) == NvEvoStatus::Ok; }
  // I2C over AUX: each message in chunks of 16 bytes with MOT on every chunk but the last of the transfer. An empty message cannot be
  // sent (the length field has no zero): Unsupported.
  [[nodiscard]] NvEvoStatus aux_i2c_xfer(ArrayView<const II2cBus::Message> messages);

  // Link training by the chip (12.14.6 "Link training"): `link_bw` the DPCD rate code (6, 0x0a, 0x14), `lanes` 1, 2 or 4. TrainingFailed
  // when the result has any of bits 6:4 set, Timeout after 500 ms, BadArgument for another rate or lane count.
  [[nodiscard]] NvEvoStatus train(uint8_t link_bw, uint8_t lanes, bool enhanced_framing);

 private:
  [[nodiscard]] NvEvoStatus pulse(uint8_t bit);   // set then clear a bit of main 0x07 (block reset)
  [[nodiscard]] NvEvoStatus wait_clear(uint8_t block, uint8_t reg, uint8_t mask, uint32_t polls, uint8_t& last);
  [[nodiscard]] NvEvoStatus ddc_read(uint8_t segment, uint8_t offset, ByteView out);
  [[nodiscard]] NvEvoStatus aux_body(uint8_t type, uint32_t address, ByteView data);

  hardware::II2cBus& bus_;
  driver::ITimeSource& time_;
  NvEvoAnx9805Addresses addr_;
  bool ready_ = false;
};

// The DDC block as an I2C bus (EDID of a TMDS output behind the chip).
class NvEvoAnx9805Ddc final : public hardware::II2cBus {
 public:
  explicit NvEvoAnx9805Ddc(NvEvoAnx9805& chip) : chip_(chip) {}
  bool transfer(ArrayView<Message> messages) override {
    return chip_.ddc_xfer(ArrayView<const Message>(messages.data(), messages.size())) == NvEvoStatus::Ok;
  }

 private:
  NvEvoAnx9805& chip_;
};

// I2C over the chip's AUX channel as an I2C bus (EDID of a DP output behind the chip).
class NvEvoAnx9805AuxI2c final : public hardware::II2cBus {
 public:
  explicit NvEvoAnx9805AuxI2c(NvEvoAnx9805& chip) : chip_(chip) {}
  bool transfer(ArrayView<Message> messages) override {
    return chip_.aux_i2c_xfer(ArrayView<const Message>(messages.data(), messages.size())) == NvEvoStatus::Ok;
  }

 private:
  NvEvoAnx9805& chip_;
};

}  // namespace hardware::nv_evo

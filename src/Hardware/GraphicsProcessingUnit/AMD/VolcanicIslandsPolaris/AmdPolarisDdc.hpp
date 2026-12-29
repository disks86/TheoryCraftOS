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

// The DDC and AUX channels of a GFX8 board's connectors (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 12, which hands the display
// to DisplayCore.md and AtomBios.md), driven through the video BIOS as the DCE parts of these chips are:
//
// - DDC (HDMI, DVI): the hardware-assisted I2C of AtomBios.md 12.7 (ProcessI2cChannelTransaction on the connector's DDC line). The table
//   ends every chunk with a STOP, so an E-DDC segment pointer (address 0x30) does not survive to the read that follows it: a non-zero
//   segment is refused, and the EDID blocks from 2 on are not read over DDC (status file, open gaps).
// - AUX (DisplayPort, eDP): ProcessAuxChannelTransaction of AtomBios.md 12.6 on the connector's DDC line id and HPD pin, with I2C over
//   AUX for the EDID and native transactions for the DPCD. The retry policy is DisplayCore.md 12.14's: an AUX DEFER is retried at least
//   7 times and until a 50 ms defer budget is used, an I2C DEFER 7 times, a timeout 3 times and an invalid reply (the table's error
//   statuses) 2 times with 400 us waits; a partly acknowledged I2C write is polled with write-status requests 300 us apart. Every I2C
//   message is sent with MOT and the transfer is closed by an address-only transaction without MOT, also after a failure.
//
// The channels reach the tables through IPolarisChannelTables, so the retry, chunking and EDID logic can be checked against a sink model;
// AmdPolarisBiosChannels runs them on this unit's BIOS interpreter (whose context lock serialises the FB scratch between channels).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBios.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// AUX request codes (the request nibble; DisplayCore.md 12.14) and reply codes (the reply byte >> 4).
inline constexpr uint8_t kAuxI2cWrite = 0x0, kAuxI2cRead = 0x1, kAuxI2cWriteStatus = 0x2, kAuxI2cMot = 0x4;
inline constexpr uint8_t kAuxNativeWrite = 0x8, kAuxNativeRead = 0x9;
inline constexpr uint8_t kAuxNativeReplyMask = 0x3, kAuxReplyAck = 0x0, kAuxReplyNack = 0x1, kAuxReplyDefer = 0x2;
inline constexpr uint8_t kAuxI2cReplyMask = 0xC, kAuxReplyI2cNack = 0x4, kAuxReplyI2cDefer = 0x8;

// The retry policy of DisplayCore.md 12.14.
inline constexpr uint32_t kAuxMinDeferRetries = 7;
inline constexpr uint64_t kAuxDeferBudgetUs = 50000;
inline constexpr uint32_t kAuxI2cDeferRetries = 7;
inline constexpr uint32_t kAuxTimeoutRetries = 3;
inline constexpr uint32_t kAuxInvalidRetries = 2;
inline constexpr uint64_t kAuxRetryWaitUs = 400;
inline constexpr uint64_t kAuxWriteStatusWaitUs = 300;
// This unit's bound on the write-status polls of one partly acknowledged write (the document gives the wait, not a count).
inline constexpr uint32_t kAuxWriteStatusPolls = 7;
// The messages one I2C transfer may carry (the EDID reader sends at most 3).
inline constexpr uint32_t kChannelMaxMessages = 8;

// The two command tables the channels use.
class IPolarisChannelTables {
 public:
  // ProcessAuxChannelTransaction (AtomBios.md 12.6): None when the table ran (the AUX outcome is in *reply).
  [[nodiscard]] virtual amd_atom::AtomError aux(const amd_atom::AtomAuxTransaction& transaction, ByteView reply_data,
                                                amd_atom::AtomAuxReply* reply) = 0;
  // ProcessI2cChannelTransaction (AtomBios.md 12.7) on `line`: every message in order, each chunk its own START ... STOP.
  [[nodiscard]] virtual amd_atom::AtomError i2c(uint8_t line, ArrayView<const amd_atom::AtomI2cMessage> messages) = 0;

 protected:
  IPolarisChannelTables() = default;
  ~IPolarisChannelTables() = default;
};

// The tables on this unit's BIOS. NotOpen until the BIOS has an image.
class AmdPolarisBiosChannels final : public IPolarisChannelTables {
 public:
  explicit AmdPolarisBiosChannels(AmdPolarisBios& bios) : bios_(bios) {}
  [[nodiscard]] amd_atom::AtomError aux(const amd_atom::AtomAuxTransaction& transaction, ByteView reply_data,
                                        amd_atom::AtomAuxReply* reply) override;
  [[nodiscard]] amd_atom::AtomError i2c(uint8_t line, ArrayView<const amd_atom::AtomI2cMessage> messages) override;

 private:
  AmdPolarisBios& bios_;
};

// A connector's DDC line as the EDID reader's I2C bus.
class AmdPolarisDdcBus final : public II2cBus {
 public:
  AmdPolarisDdcBus(IPolarisChannelTables& tables, uint8_t line) : tables_(tables), line_(line) {}
  // False for more than kChannelMaxMessages messages, a write of a non-zero E-DDC segment (see the header), or a failing table.
  bool transfer(ArrayView<Message> messages) override;
  amd_atom::AtomError last_error() const { return last_error_; }

 private:
  IPolarisChannelTables& tables_;
  uint8_t line_;
  amd_atom::AtomError last_error_ = amd_atom::AtomError::None;
};

// What the last failed AUX transaction ended with.
enum class AuxFailure : uint8_t { None, Nack, I2cNack, DeferExhausted, I2cDeferExhausted, Timeout, Invalid, ShortReply, Table, BadArgument };
const char* aux_failure_name(AuxFailure failure);

// The AUX channel of a DisplayPort or eDP connector: DPCD reads and writes and I2C over AUX.
class AmdPolarisAuxChannel final : public II2cBus, public IDpcdAux {
 public:
  // `channel` the connector's DDC line id (ucChannelID), `hpd_pin` its 0-based HPD pin (0..5) or amd_atom::kAuxNoHpdId.
  AmdPolarisAuxChannel(IPolarisChannelTables& tables, driver::ITimeSource& time, uint8_t channel, uint8_t hpd_pin)
      : tables_(tables), time_(time), channel_(channel), hpd_pin_(hpd_pin) {}

  // Native AUX reads and writes of any length, in 16-byte transactions; false unless every byte came / was taken.
  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;
  // I2C over AUX (see the header). False on any failure (the closing transaction is still sent).
  bool transfer(ArrayView<Message> messages) override;

  AuxFailure last_failure() const { return last_failure_; }
  // Transactions run on the table (each attempt counts).
  uint32_t transactions() const { return transactions_; }

 private:
  // One transaction with the retries. `reply_bytes` receives the data bytes the sink returned (a read's data or a write's M byte).
  [[nodiscard]] bool transact(uint8_t request, uint32_t address, ConstByteView write, ByteView read, uint32_t* reply_bytes);
  [[nodiscard]] bool i2c_message(const Message& message);
  [[nodiscard]] bool i2c_write_chunk(uint8_t address, ConstByteView data);
  [[nodiscard]] bool i2c_read_chunk(uint8_t address, ByteView data);
  bool fail(AuxFailure failure) {
    last_failure_ = failure;
    return false;
  }

  IPolarisChannelTables& tables_;
  driver::ITimeSource& time_;
  uint8_t channel_;
  uint8_t hpd_pin_;
  AuxFailure last_failure_ = AuxFailure::None;
  uint32_t transactions_ = 0;
  uint32_t last_reply_bytes_ = 0;   // data bytes of the last acknowledged reply (0: a plain ACK)
};

}  // namespace hardware::amd_polaris

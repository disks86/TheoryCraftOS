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

// Channel transactions that pass their data through the FB scratch (docs/Hardware/AMD/AtomBios.md 8.8, 12.6, 12.7, section 16 "Scratch area
// and AUX/I2C"):
//
//   - DP AUX through ProcessAuxChannelTransaction (command 78), V1 and V2 parameter layouts;
//   - hardware-assisted I2C through ProcessI2cChannelTransaction (command 54): writes in chunks of at most 3 bytes, reads in chunks of at most
//     255 bytes, the bus probe, and amdgpu's one-shot register write for board components.
//
// Every transaction holds the interpreter's context lock (AmdAtomInterpreter::Session) from the copy of the request into the scratch to the
// copy of the reply out of it, so two channels can never interleave their scratch contents (the race section 16 describes for amdgpu).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.6 DP AUX

inline constexpr uint32_t kAuxMaxPayload = 16;        // requests longer than 16 bytes are not allowed
inline constexpr uint32_t kAuxRequestOffset = 4;      // FB scratch byte offset of the request (lpAuxRequest)
inline constexpr uint32_t kAuxReplyOffset = 20;       // FB scratch byte offset of the reply (lpDataOut = 16 + 4)
inline constexpr uint32_t kAuxScratchBytes = kAuxReplyOffset + kAuxMaxPayload;
inline constexpr uint8_t kAuxNoHpdId = 0xFF;          // use the V1 layout (byte 7 reserved): chips before DCE4
inline constexpr uint32_t kAuxMaxDelayUs = 2550;      // ucDelay counts 10 us steps in one byte

struct AtomAuxTransaction {
  uint32_t address = 0;       // 20-bit DPCD or I2C-over-AUX address
  uint8_t request = 0;        // the 4-bit AUX request code (native/I2C, read/write, MOT): byte 2 bits 7:4
  bool write = false;         // a write sends `payload`; a read asks for `read_size` bytes
  ConstByteView payload;      // write data, at most kAuxMaxPayload bytes
  uint32_t read_size = 0;     // read: bytes asked for, at most kAuxMaxPayload
  uint8_t channel_id = 0;     // ucChannelID: the line id of the connector's DDC line
  uint32_t delay_us = 0;      // ucDelay = delay_us / 10 (amdgpu and Linux radeon: 0)
  uint8_t hpd_pin = kAuxNoHpdId;   // V2 ucHPD_ID: the 0-based HPD pin (0 = HPD1 ... 5 = HPD6); kAuxNoHpdId for the V1 layout
  // The message size: the payload of a write, the read size of a read. 0 = an address-only transaction.
  uint32_t size() const { return write ? static_cast<uint32_t>(payload.size()) : read_size; }
};

enum class AtomAuxStatus : uint8_t {
  Replied,       // ucReplyStatus other than 1-3: bits 7:4 are the AUX reply code
  Timeout,       // 1
  FlagsNotZero,  // 2 (an error)
  Error,         // 3
};

struct AtomAuxReply {
  AtomAuxStatus status = AtomAuxStatus::Error;
  uint8_t raw_status = 0;     // ucReplyStatus as the table left it
  uint8_t reply_code = 0;     // bits 7:4 of ucReplyStatus: ACK / NACK / DEFER (native and I2C-over-AUX)
  uint8_t length = 0;         // ucDataOutLen: reply bytes the table reported
  uint8_t copied = 0;         // bytes copied to the caller's buffer (length cut to the buffer and to kAuxMaxPayload)
};

// The four request bytes of 12.6 step 2 (address, request | address bits 19:16, size - 1 and transmit size).
struct AtomAuxHeader {
  uint8_t bytes[4] = {};
};
[[nodiscard]] AtomError aux_request_header(const AtomAuxTransaction& transaction, AtomAuxHeader* header);

// Runs one AUX transaction. BadArgument for an address above 20 bits, a request code above 4 bits, a message longer than kAuxMaxPayload, a
// delay above kAuxMaxDelayUs, or an HPD pin above 5 (other than kAuxNoHpdId); ScratchTooSmall when the FB scratch is shorter than
// kAuxScratchBytes. A table that runs reports AtomError::None whatever the AUX status: the status is in *reply. Reply bytes go to `reply_data`.
[[nodiscard]] AtomError aux_transaction(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomAuxTransaction& transaction,
                                        ByteView reply_data, AtomAuxReply* reply, AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.7 hardware I2C

inline constexpr uint8_t kHwI2cSpeedKhz = 50;         // both Linux drivers pass 50 (ucI2CSpeed, taken as kHz)
inline constexpr uint32_t kHwI2cMaxWrite = 3;         // bytes per write transaction (ucRegIndex + the two bytes of lpI2CDataOut)
inline constexpr uint32_t kHwI2cMaxRead = 255;        // bytes per read transaction (ucTransBytes)

// One message of an I2C transfer: a write of `write_data` or a read into `read_data`, to the 7-bit address `address`. A message of zero bytes
// is sent as a bus probe (a write with no data).
struct AtomI2cMessage {
  uint8_t address = 0;        // 7-bit
  bool read = false;
  ConstByteView write_data;
  ByteView read_data;
};

// Sends each message in order, split into table-sized chunks (each chunk is its own START ... STOP on the bus). Stops at the first chunk whose
// ucStatus is not HW_ASSISTED_I2C_STATUS_SUCCESS (I2cFailed) or whose table fails. BadArgument for an address above 0x7F; ScratchTooSmall when
// a read chunk does not fit the FB scratch (reads are cut to the scratch, so only a zero-byte scratch fails). `transactions`, when given,
// receives the number of table runs made.
[[nodiscard]] AtomError hw_i2c_transfer(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t line_id,
                                        ArrayView<const AtomI2cMessage> messages, uint32_t* transactions = nullptr, AtomRun* run = nullptr);

// amdgpu's one-shot register write for board components (12.7, section 16 Polaris10): ucRegIndex = reg, lpI2CDataOut = value, ucFlag = write,
// ucTransBytes = 1, speed 50, the slave address passed as given (already the shifted 8-bit form), and no status check: only a failing table is
// an error.
[[nodiscard]] AtomError hw_i2c_register_write(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t line_id, uint8_t slave_address_8bit,
                                              uint8_t reg, uint16_t value, AtomRun* run = nullptr);

}  // namespace hardware::amd_atom

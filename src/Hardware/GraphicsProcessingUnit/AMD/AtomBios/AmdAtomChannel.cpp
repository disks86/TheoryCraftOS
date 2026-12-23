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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"

namespace hardware::amd_atom {

namespace {

namespace aux = legacy::PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS_V2;
namespace aux_v1 = legacy::PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS;
namespace i2c = legacy::PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS;

// The V1 and V2 layouts share every field but byte 7.
static_assert(aux::lpAuxRequest.offset == aux_v1::lpAuxRequest.offset && aux::lpDataOut.offset == aux_v1::lpDataOut.offset &&
              aux::ucChannelID.offset == aux_v1::ucChannelID.offset && aux::ucDelay.offset == aux_v1::ucDelay.offset &&
              aux::ucReplyStatus.offset == aux_v1::ucReplyStatus.offset && aux::ucDataOutLen.offset == aux_v1::ucDataOutLen.offset);
static_assert(i2c::ucStatus.offset == i2c::ucRegIndex.offset, "ucStatus overlays ucRegIndex");

constexpr uint32_t kAuxHeaderBytes = 4;        // HEADER_SIZE: address (3 bytes with the request nibble) and the size byte
constexpr uint32_t kAuxBareAddressBytes = 3;   // the transmit size of an address-only transaction
// _PS_ALLOCATION of both tables: one 8-byte parameter structure; a few extra zeroed dwords are harmless (8.7).
constexpr uint32_t kPsBytes = 16;
using Params = AtomParams<kPsBytes>;

AtomError command_present(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t index) {
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.command_table(index);
  return table.present() ? AtomError::None : table.error;
}

AtomAuxStatus aux_status_of(uint8_t raw) {
  switch (raw) {
    case 1: return AtomAuxStatus::Timeout;
    case 2: return AtomAuxStatus::FlagsNotZero;
    case 3: return AtomAuxStatus::Error;
    default: return AtomAuxStatus::Replied;
  }
}

// One ProcessI2cChannelTransaction run. For a read, the reply is copied from FB scratch offset 0 into `read_into` under the same lock.
AtomError run_i2c(AmdAtomInterpreter& interpreter, Params& ps, ByteView read_into, bool check_status, AtomRun* run) {
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  AmdAtomInterpreter::Session session(interpreter);
  const ByteView scratch = session.scratch();
  if (read_into.size() > scratch.size()) [[unlikely]] return AtomError::ScratchTooSmall;
  const AtomRun result = session.execute(command::kProcessI2cChannelTransaction, ps.view());
  if (run) *run = result;
  if (!result.ok()) [[unlikely]] return result.error;
  if (check_status && ps.get(i2c::ucStatus) != legacy::HW_ASSISTED_I2C_STATUS_SUCCESS) [[unlikely]] return AtomError::I2cFailed;
  if (!read_into.empty() && !read_into.copy_from(ConstByteView(scratch.first(read_into.size())))) [[unlikely]] return AtomError::ScratchTooSmall;
  return AtomError::None;
}

void fill_i2c(Params& ps, uint8_t line_id, uint8_t slave_8bit, uint8_t flag, uint8_t reg_index, uint16_t data_out, uint8_t trans_bytes) {
  ps.set(i2c::ucI2CSpeed, kHwI2cSpeedKhz);
  ps.set(i2c::ucRegIndex, reg_index);
  ps.set(i2c::lpI2CDataOut, data_out);
  ps.set(i2c::ucFlag, flag);
  ps.set(i2c::ucTransBytes, trans_bytes);
  ps.set(i2c::ucSlaveAddr, slave_8bit);
  ps.set(i2c::ucLineNumber, line_id);
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.6

AtomError aux_request_header(const AtomAuxTransaction& t, AtomAuxHeader* header) {
  *header = AtomAuxHeader();
  const uint32_t size = t.size();
  if (t.address > 0xFFFFF || t.request > 0xF || size > kAuxMaxPayload) [[unlikely]] return AtomError::BadArgument;
  if (!t.write && !t.payload.empty()) [[unlikely]] return AtomError::BadArgument;   // a read carries no payload
  header->bytes[0] = static_cast<uint8_t>(t.address);
  header->bytes[1] = static_cast<uint8_t>(t.address >> 8);
  header->bytes[2] = static_cast<uint8_t>((t.request << 4) | ((t.address >> 16) & 0xF));
  // Bits 3:0: size - 1 (0 for an empty message). Bits 7:4: the transmit size (header + payload for a write, the header for a read, 3 for an
  // address-only transaction). The nibble keeps the low four bits of that count, as an 8-bit store of count << 4 does (see the status file).
  const uint32_t transmit = size == 0 ? kAuxBareAddressBytes : (t.write ? kAuxHeaderBytes + size : kAuxHeaderBytes);
  header->bytes[3] = static_cast<uint8_t>(((size ? size - 1 : 0) & 0xF) | ((transmit << 4) & 0xF0));
  return AtomError::None;
}

AtomError aux_transaction(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomAuxTransaction& t, ByteView reply_data,
                          AtomAuxReply* reply, AtomRun* run) {
  *reply = AtomAuxReply();
  if (const AtomError e = command_present(interpreter, image, command::kProcessAuxChannelTransaction); e != AtomError::None) [[unlikely]] return e;
  AtomAuxHeader header;
  if (const AtomError e = aux_request_header(t, &header); e != AtomError::None) [[unlikely]] return e;
  if (t.delay_us > kAuxMaxDelayUs) [[unlikely]] return AtomError::BadArgument;
  if (t.hpd_pin != kAuxNoHpdId && t.hpd_pin > 5) [[unlikely]] return AtomError::BadArgument;   // only HPD1-6 have a known meaning

  Params ps;
  ps.set(aux::lpAuxRequest, kAuxRequestOffset);
  ps.set(aux::lpDataOut, kAuxReplyOffset);
  ps.set(aux::ucDataOutLen, 0);
  ps.set(aux::ucChannelID, t.channel_id);
  ps.set(aux::ucDelay, t.delay_us / 10);
  if (t.hpd_pin != kAuxNoHpdId) ps.set(aux::ucHPD_ID, t.hpd_pin);
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;

  AmdAtomInterpreter::Session session(interpreter);
  const ByteView scratch = session.scratch();
  if (scratch.size() < kAuxScratchBytes) [[unlikely]] return AtomError::ScratchTooSmall;
  // The request bytes are written for reads too: the table takes the length from byte 3.
  ByteView request = scratch.subview(kAuxRequestOffset, kAuxHeaderBytes + kAuxMaxPayload);
  if (!request.copy_from(ConstByteView(header.bytes)) || (t.write && !request.subview(kAuxHeaderBytes).copy_from(t.payload))) [[unlikely]] {
    return AtomError::BadArgument;
  }
  const AtomRun result = session.execute(command::kProcessAuxChannelTransaction, ps.view());
  if (run) *run = result;
  if (!result.ok()) [[unlikely]] return result.error;

  AtomAuxReply r;
  r.raw_status = static_cast<uint8_t>(ps.get(aux::ucReplyStatus));
  r.status = aux_status_of(r.raw_status);
  r.reply_code = static_cast<uint8_t>(r.raw_status >> 4);
  r.length = static_cast<uint8_t>(ps.get(aux::ucDataOutLen));
  uint32_t n = r.length < kAuxMaxPayload ? r.length : kAuxMaxPayload;
  n = n < reply_data.size() ? n : static_cast<uint32_t>(reply_data.size());
  if (n && !reply_data.copy_from(ConstByteView(scratch.subview(kAuxReplyOffset, n)))) [[unlikely]] return AtomError::ScratchTooSmall;
  r.copied = static_cast<uint8_t>(n);
  *reply = r;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.7

AtomError hw_i2c_transfer(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t line_id, ArrayView<const AtomI2cMessage> messages,
                          uint32_t* transactions, AtomRun* run) {
  if (transactions) *transactions = 0;
  if (const AtomError e = command_present(interpreter, image, command::kProcessI2cChannelTransaction); e != AtomError::None) [[unlikely]] return e;
  for (const AtomI2cMessage& m : messages) {
    if (m.address > 0x7F) [[unlikely]] return AtomError::BadArgument;
  }
  const uint32_t scratch_limit = interpreter.scratch_bytes();
  for (const AtomI2cMessage& m : messages) {
    const uint8_t slave = static_cast<uint8_t>(m.address << 1);
    const uint64_t length = m.read ? m.read_data.size() : m.write_data.size();
    if (length == 0) {
      // A bus probe: a write with no data.
      Params ps;
      fill_i2c(ps, line_id, slave, legacy::HW_I2C_WRITE, 0, 0, 0);
      if (transactions) ++*transactions;
      if (const AtomError e = run_i2c(interpreter, ps, ByteView(), true, run); e != AtomError::None) [[unlikely]] return e;
      continue;
    }
    if (m.read) {
      const uint32_t chunk_limit = kHwI2cMaxRead < scratch_limit ? kHwI2cMaxRead : scratch_limit;
      if (chunk_limit == 0) [[unlikely]] return AtomError::ScratchTooSmall;
      for (uint64_t done = 0; done < length;) {
        const uint64_t left = length - done;
        const uint32_t chunk = static_cast<uint32_t>(left < chunk_limit ? left : chunk_limit);
        Params ps;
        fill_i2c(ps, line_id, slave, legacy::HW_I2C_READ, 0, 0, static_cast<uint8_t>(chunk));
        if (transactions) ++*transactions;
        if (const AtomError e = run_i2c(interpreter, ps, m.read_data.subview(done, chunk), true, run); e != AtomError::None) [[unlikely]] return e;
        done += chunk;
      }
    } else {
      for (uint64_t done = 0; done < length;) {
        const uint64_t left = length - done;
        const uint32_t chunk = static_cast<uint32_t>(left < kHwI2cMaxWrite ? left : kHwI2cMaxWrite);
        const ConstByteView bytes = m.write_data.subview(done, chunk);
        // The first byte goes in ucRegIndex, up to two more in lpI2CDataOut (little-endian); ucTransBytes counts the bytes after the first.
        uint16_t out = 0;
        for (uint32_t i = 1; i < chunk; ++i) out = static_cast<uint16_t>(out | (uint16_t{bytes[i]} << (8 * (i - 1))));
        Params ps;
        fill_i2c(ps, line_id, slave, legacy::HW_I2C_WRITE, bytes[0], out, static_cast<uint8_t>(chunk - 1));
        if (transactions) ++*transactions;
        if (const AtomError e = run_i2c(interpreter, ps, ByteView(), true, run); e != AtomError::None) [[unlikely]] return e;
        done += chunk;
      }
    }
  }
  return AtomError::None;
}

AtomError hw_i2c_register_write(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t line_id, uint8_t slave_address_8bit, uint8_t reg,
                                uint16_t value, AtomRun* run) {
  if (const AtomError e = command_present(interpreter, image, command::kProcessI2cChannelTransaction); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  fill_i2c(ps, line_id, slave_address_8bit, legacy::HW_I2C_WRITE, reg, value, 1);
  return run_i2c(interpreter, ps, ByteView(), false, run);
}

}  // namespace hardware::amd_atom

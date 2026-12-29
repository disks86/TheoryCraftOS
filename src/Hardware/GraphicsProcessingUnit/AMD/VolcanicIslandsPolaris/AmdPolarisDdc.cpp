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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDdc.hpp"

namespace hardware::amd_polaris {

using amd_atom::AtomError;

namespace {

// The transmit-size nibble of the request (AtomBios.md 12.6 step 2) holds header 4 + payload, so a write carries at most 11 bytes.
constexpr uint32_t kAuxMaxWritePayload = 15 - 4;
constexpr uint32_t kAuxMaxReadPayload = amd_atom::kAuxMaxPayload;
// A sink that keeps deferring on a time source that does not advance still ends: this unit's bound past the 7 retries and the budget.
constexpr uint32_t kAuxMaxDefers = 256;

bool is_i2c_request(uint8_t request) { return request < kAuxNativeWrite; }
bool is_read_request(uint8_t request) { return (request & 1) != 0; }

}  // namespace

const char* aux_failure_name(AuxFailure failure) {
  switch (failure) {
    case AuxFailure::None: return "none";
    case AuxFailure::Nack: return "AUX NACK";
    case AuxFailure::I2cNack: return "I2C NACK";
    case AuxFailure::DeferExhausted: return "AUX DEFER past the retries";
    case AuxFailure::I2cDeferExhausted: return "I2C DEFER past the retries";
    case AuxFailure::Timeout: return "AUX timeout past the retries";
    case AuxFailure::Invalid: return "invalid reply past the retries";
    case AuxFailure::ShortReply: return "short reply";
    case AuxFailure::Table: return "the AUX table failed";
    case AuxFailure::BadArgument: return "bad argument";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The BIOS tables

AtomError AmdPolarisBiosChannels::aux(const amd_atom::AtomAuxTransaction& transaction, ByteView reply_data, amd_atom::AtomAuxReply* reply) {
  amd_atom::AmdAtomInterpreter* interpreter = bios_.interpreter();
  if (interpreter == nullptr) [[unlikely]] {
    *reply = amd_atom::AtomAuxReply();
    return AtomError::NotOpen;
  }
  return amd_atom::aux_transaction(*interpreter, bios_.image(), transaction, reply_data, reply);
}

AtomError AmdPolarisBiosChannels::i2c(uint8_t line, ArrayView<const amd_atom::AtomI2cMessage> messages) {
  amd_atom::AmdAtomInterpreter* interpreter = bios_.interpreter();
  if (interpreter == nullptr) [[unlikely]] return AtomError::NotOpen;
  return amd_atom::hw_i2c_transfer(*interpreter, bios_.image(), line, messages);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// DDC

bool AmdPolarisDdcBus::transfer(ArrayView<Message> messages) {
  last_error_ = AtomError::None;
  if (messages.size() > kChannelMaxMessages) [[unlikely]] {
    last_error_ = AtomError::BadArgument;
    return false;
  }
  amd_atom::AtomI2cMessage atom[kChannelMaxMessages];
  uint32_t count = 0;
  for (const Message& m : messages) {
    // The table's STOP after each chunk resets the E-DDC segment pointer, so the block read after it would come from segment 0.
    if (!m.read && m.address == i2c_edid::kSegmentAddress && !m.data.empty() && m.data[0] != 0) [[unlikely]] {
      last_error_ = AtomError::BadArgument;
      return false;
    }
    amd_atom::AtomI2cMessage& a = atom[count++];
    a.address = m.address;
    a.read = m.read;
    if (m.read) {
      a.read_data = m.data;
    } else {
      a.write_data = ConstByteView(m.data);
    }
  }
  last_error_ = tables_.i2c(line_, ArrayView<const amd_atom::AtomI2cMessage>(atom, count));
  return last_error_ == AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// AUX

bool AmdPolarisAuxChannel::transact(uint8_t request, uint32_t address, ConstByteView write, ByteView read, uint32_t* reply_bytes) {
  *reply_bytes = 0;
  const bool reading = is_read_request(request);
  if (write.size() > kAuxMaxWritePayload || read.size() > kAuxMaxReadPayload || (reading && !write.empty())) [[unlikely]] {
    return fail(AuxFailure::BadArgument);
  }
  amd_atom::AtomAuxTransaction t;
  t.address = address;
  t.request = request;
  t.write = !reading;
  t.payload = write;
  t.read_size = reading ? static_cast<uint32_t>(read.size()) : 0;
  t.channel_id = channel_;
  t.hpd_pin = hpd_pin_;

  uint32_t defers = 0, i2c_defers = 0, timeouts = 0, invalids = 0;
  const uint64_t start = time_.now_us();
  for (;;) {
    amd_atom::AtomAuxReply reply;
    ++transactions_;
    // A write's reply (the M byte of a partly acknowledged I2C write) lands in a local byte; a read's in the caller's buffer.
    uint8_t m_byte = 0;
    const AtomError e = tables_.aux(t, reading ? read : ByteView(&m_byte, 1), &reply);
    if (e != AtomError::None) [[unlikely]] return fail(e == AtomError::BadArgument ? AuxFailure::BadArgument : AuxFailure::Table);

    bool invalid = false;
    switch (reply.status) {
      case amd_atom::AtomAuxStatus::Timeout:
        if (++timeouts > kAuxTimeoutRetries) [[unlikely]] return fail(AuxFailure::Timeout);
        continue;
      case amd_atom::AtomAuxStatus::FlagsNotZero:
      case amd_atom::AtomAuxStatus::Error:
        invalid = true;
        break;
      case amd_atom::AtomAuxStatus::Replied:
        break;
    }
    const uint8_t native = reply.reply_code & kAuxNativeReplyMask;
    const uint8_t i2c = is_i2c_request(request) ? (reply.reply_code & kAuxI2cReplyMask) : 0;
    // Reply code 3 in the native bits and 0xC in the I2C bits are reserved: invalid replies.
    invalid |= !invalid && (native == 3 || i2c == kAuxI2cReplyMask);
    if (invalid) {
      if (++invalids > kAuxInvalidRetries) [[unlikely]] return fail(AuxFailure::Invalid);
      time_.delay_us(kAuxRetryWaitUs);
      continue;
    }
    if (native == kAuxReplyNack) [[unlikely]] return fail(AuxFailure::Nack);
    if (native == kAuxReplyDefer) {
      ++defers;
      const bool budget_used = time_.now_us() - start >= kAuxDeferBudgetUs;
      if ((defers > kAuxMinDeferRetries && budget_used) || defers > kAuxMaxDefers) [[unlikely]] return fail(AuxFailure::DeferExhausted);
      time_.delay_us(kAuxRetryWaitUs);
      continue;
    }
    if (i2c == kAuxReplyI2cNack) [[unlikely]] return fail(AuxFailure::I2cNack);
    if (i2c == kAuxReplyI2cDefer) {
      if (++i2c_defers > kAuxI2cDeferRetries) [[unlikely]] return fail(AuxFailure::I2cDeferExhausted);
      time_.delay_us(kAuxRetryWaitUs);
      continue;
    }
    last_reply_bytes_ = reply.copied;
    if (reading) {
      *reply_bytes = reply.copied;
    } else {
      // A write's reply carries the M byte only when the sink took part of an I2C write; a plain ACK took all of it.
      *reply_bytes = reply.copied != 0 ? m_byte : static_cast<uint32_t>(write.size());
    }
    return true;
  }
}

bool AmdPolarisAuxChannel::dpcd_read(uint32_t address, ByteView out) {
  last_failure_ = AuxFailure::None;
  if (address > 0xFFFFF || out.size() > 0x100000 - address) [[unlikely]] return fail(AuxFailure::BadArgument);
  for (size_t done = 0; done < out.size();) {
    const size_t left = out.size() - done;
    const size_t n = left < kAuxMaxReadPayload ? left : kAuxMaxReadPayload;
    uint32_t got = 0;
    if (!transact(kAuxNativeRead, address + static_cast<uint32_t>(done), ConstByteView(), out.subview(done, n), &got)) [[unlikely]] return false;
    if (got < n) [[unlikely]] return fail(AuxFailure::ShortReply);
    done += n;
  }
  return true;
}

bool AmdPolarisAuxChannel::dpcd_write(uint32_t address, ConstByteView data) {
  last_failure_ = AuxFailure::None;
  if (address > 0xFFFFF || data.size() > 0x100000 - address) [[unlikely]] return fail(AuxFailure::BadArgument);
  for (size_t done = 0; done < data.size();) {
    const size_t left = data.size() - done;
    const size_t n = left < kAuxMaxWritePayload ? left : kAuxMaxWritePayload;
    uint32_t taken = 0;
    if (!transact(kAuxNativeWrite, address + static_cast<uint32_t>(done), data.subview(done, n), ByteView(), &taken)) [[unlikely]] return false;
    if (taken < n) [[unlikely]] return fail(AuxFailure::ShortReply);
    done += n;
  }
  return true;
}

bool AmdPolarisAuxChannel::i2c_write_chunk(uint8_t address, ConstByteView data) {
  uint32_t taken = 0;
  if (!transact(kAuxI2cWrite | kAuxI2cMot, address, data, ByteView(), &taken)) [[unlikely]] return false;
  // A partly acknowledged write: the sink is still sending the bytes on its I2C side. Ask for the progress until all are taken.
  for (uint32_t poll = 0; taken < data.size(); ++poll) {
    if (poll == kAuxWriteStatusPolls) [[unlikely]] return fail(AuxFailure::ShortReply);
    time_.delay_us(kAuxWriteStatusWaitUs);
    uint32_t progress = 0;
    if (!transact(kAuxI2cWriteStatus | kAuxI2cMot, address, ConstByteView(), ByteView(), &progress)) [[unlikely]] return false;
    // The status reply's M byte counts the bytes written so far; a plain ACK (no M byte) means the whole write went out.
    taken = last_reply_bytes_ == 0 ? static_cast<uint32_t>(data.size()) : progress;
  }
  return true;
}

bool AmdPolarisAuxChannel::i2c_read_chunk(uint8_t address, ByteView data) {
  // An I2C read may come back short: the rest is asked for again (the slave continues where it stopped).
  for (size_t done = 0; done < data.size();) {
    uint32_t got = 0;
    if (!transact(kAuxI2cRead | kAuxI2cMot, address, ConstByteView(), data.subview(done), &got)) [[unlikely]] return false;
    if (got == 0) [[unlikely]] return fail(AuxFailure::ShortReply);
    done += got;
  }
  return true;
}

bool AmdPolarisAuxChannel::i2c_message(const Message& m) {
  if (m.address > 0x7F) [[unlikely]] return fail(AuxFailure::BadArgument);
  // The address-only start of the message (MOT set), then its data in transactions of at most the payload limit.
  uint32_t ignored = 0;
  const uint8_t start = static_cast<uint8_t>((m.read ? kAuxI2cRead : kAuxI2cWrite) | kAuxI2cMot);
  if (!transact(start, m.address, ConstByteView(), ByteView(), &ignored)) [[unlikely]] return false;
  const size_t limit = m.read ? kAuxMaxReadPayload : kAuxMaxWritePayload;
  for (size_t done = 0; done < m.data.size();) {
    const size_t left = m.data.size() - done;
    const size_t n = left < limit ? left : limit;
    const bool ok = m.read ? i2c_read_chunk(m.address, m.data.subview(done, n))
                           : i2c_write_chunk(m.address, ConstByteView(m.data).subview(done, n));
    if (!ok) [[unlikely]] return false;
    done += n;
  }
  return true;
}

bool AmdPolarisAuxChannel::transfer(ArrayView<Message> messages) {
  last_failure_ = AuxFailure::None;
  if (messages.empty()) [[unlikely]] return fail(AuxFailure::BadArgument);
  bool ok = true;
  const Message* current = nullptr;
  for (const Message& m : messages) {
    current = &m;
    if (!i2c_message(m)) [[unlikely]] {
      ok = false;
      break;
    }
  }
  // The stop: an address-only transaction without MOT to the address and direction in use, also after a failure (its own failure is not
  // reported over the first one).
  const AuxFailure first = last_failure_;
  uint32_t ignored = 0;
  const bool stopped = transact(current->read ? kAuxI2cRead : kAuxI2cWrite, current->address & 0x7F, ConstByteView(), ByteView(), &ignored);
  if (!ok) [[unlikely]] {
    last_failure_ = first;
    return false;
  }
  return stopped;
}

}  // namespace hardware::amd_polaris

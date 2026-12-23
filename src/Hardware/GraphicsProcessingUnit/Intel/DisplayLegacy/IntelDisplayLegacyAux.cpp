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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kErrorBits = reg::kDpAuxChCtlDone | reg::kDpAuxChCtlTimeOutError | reg::kDpAuxChCtlReceiveError;

constexpr uint32_t round_divider(uint32_t clock_khz) { return (clock_khz + 1000) / 2000; }

// Data register packing: byte 0 of the message in bits 31:24 of the first data register.
uint32_t pack(ConstByteView bytes, uint32_t from) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t index = from + i;
    const uint32_t byte = index < bytes.size() ? bytes[index] : 0u;
    value |= byte << (24 - 8 * i);
  }
  return value;
}

void unpack(uint32_t value, ByteView out, uint32_t from, uint32_t count) {
  for (uint32_t i = 0; i < 4 && from + i < count; ++i) out[from + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}

// A transport failure the message layer retries (the DRM helper retries every AUX error other than a reply code).
constexpr bool transient(AuxStatus s) {
  return s == AuxStatus::Busy || s == AuxStatus::Timeout || s == AuxStatus::ReceiveError || s == AuxStatus::Protocol;
}

}  // namespace

IntelDisplayLegacyAux::IntelDisplayLegacyAux(const DisplayIo& io, uint8_t channel, uint32_t rawclk_khz, uint32_t cdclk_khz,
                                             IntelDisplayLegacyPps* edp_pps)
    : io_(io), pps_(edp_pps), channel_(channel) {
  const Platform p = io.platform();
  const bool g4x = is_g4x(p);
  const bool vlv = is_vlv_or_chv(p);
  const bool pch_split = is_pch_split(p);
  const bool ddi = is_ddi(p);
  // Channels per platform (section 12.7).
  if (g4x) exists_ = channel >= 1 && channel <= 3;
  else if (pch_split) exists_ = channel <= 3;
  else if (p == Platform::Valleyview) exists_ = channel >= 1 && channel <= 2;
  else if (p == Platform::Cherryview) exists_ = channel >= 1 && channel <= 3;
  if (!exists_) return;

  if (vlv) {
    control_ = io.address(reg::kVlvDpAuxChCtl, channel);
  } else if (pch_split && !ddi && channel != 0) {
    control_ = io.address(reg::kPchDpAuxChCtl, channel);
  } else {
    control_ = io.address(reg::kDpAuxChCtl, channel);
  }
  data_ = control_ + 4;

  if (g4x || vlv) {
    dividers_[0] = round_divider(rawclk_khz);
    divider_count_ = 1;
  } else if (channel == 0) {
    dividers_[0] = round_divider(cdclk_khz);
    divider_count_ = 1;
  } else if (p == Platform::Haswell && io.chip().pch == Pch::LynxPointH) {
    // The PCH clock is 125 MHz here: 63 first, 72 on the retry pass.
    dividers_[0] = 63;
    dividers_[1] = 72;
    divider_count_ = 2;
  } else {
    dividers_[0] = round_divider(rawclk_khz);
    divider_count_ = 1;
  }
  if (dividers_[0] == 0) [[unlikely]] {
    exists_ = false;   // no clock: the channel cannot run
    divider_count_ = 0;
    return;
  }
  timeout_bits_ = p == Platform::Broadwell ? reg::kDpAuxChCtlTimeOut600us : reg::kDpAuxChCtlTimeOut400us;
}

uint32_t IntelDisplayLegacyAux::control_value(uint32_t size, uint32_t divider) const {
  return reg::kDpAuxChCtlSendBusy | kErrorBits | timeout_bits_ | (size & 0x1Fu) << 20 | aux::kPrecharge << 16 | (divider & 0x7FFu);
}

void IntelDisplayLegacyAux::ensure_vdd() {
  if (pps_ != nullptr && !pps_->vdd_on() && !pps_->panel_on()) pps_->vdd_enable();
}

AuxStatus IntelDisplayLegacyAux::transact(ConstByteView send, ByteView receive, uint32_t* received) {
  kernel::ScopedMutex guard(lock_);
  return transact_locked(send, receive, received);
}

AuxStatus IntelDisplayLegacyAux::transact_locked(ConstByteView send, ByteView receive, uint32_t* received) {
  *received = 0;
  if (!exists_) [[unlikely]] return AuxStatus::InvalidArgument;
  if (send.size() == 0 || send.size() > aux::kMaxBytes || receive.size() > aux::kMaxBytes) [[unlikely]] return AuxStatus::InvalidArgument;
  ensure_vdd();
  driver::IRegisterSpace& mmio = io_.mmio();

  // 1. A previous transaction: three reads 1 ms apart.
  uint32_t status = 0;
  bool idle = false;
  for (uint32_t i = 0; i < aux::kBusyReads; ++i) {
    status = mmio.read32(control_);
    if (status == 0xFFFFFFFFu) [[unlikely]] return AuxStatus::DeviceGone;
    if ((status & reg::kDpAuxChCtlSendBusy) == 0) {
      idle = true;
      break;
    }
    io_.delay_us(aux::kBusyReadIntervalUs);
  }
  if (!idle) [[unlikely]] return AuxStatus::Busy;

  // 2. Every divider, five attempts each.
  const uint32_t size = static_cast<uint32_t>(send.size());
  bool done = false;
  for (uint8_t pass = 0; pass < divider_count_ && !done; ++pass) {
    const uint32_t control = control_value(size, dividers_[pass]);
    for (uint32_t attempt = 0; attempt < aux::kAttempts; ++attempt) {
      for (uint32_t i = 0; i < size; i += 4) mmio.write32(data_ + i, pack(send, i));
      mmio.write32(control_, control);
      uint32_t last = 0;
      const bool finished = mmio.poll32(control_, reg::kDpAuxChCtlSendBusy, 0, io_.time(), aux::kDoneTimeoutUs, aux::kDonePollUs, &last);
      status = last;
      if (status == 0xFFFFFFFFu) [[unlikely]] return AuxStatus::DeviceGone;
      mmio.write32(control_, status | kErrorBits);
      if (!finished) continue;
      if (status & reg::kDpAuxChCtlTimeOutError) continue;   // the hardware timeout already waited the 400 us
      if (status & reg::kDpAuxChCtlReceiveError) {
        io_.delay_us(aux::kReceiveErrorDelayUs);
        continue;
      }
      if (status & reg::kDpAuxChCtlDone) {
        done = true;
        break;
      }
    }
  }
  if (!done) [[unlikely]] {
    if (status & reg::kDpAuxChCtlTimeOutError) return AuxStatus::Timeout;
    if (status & reg::kDpAuxChCtlReceiveError) return AuxStatus::ReceiveError;
    return AuxStatus::Busy;
  }

  // 3. The reply.
  const uint32_t reply_size = reg::kDpAuxChCtlMessageSizeMask.take(status);
  if (reply_size == 0 || reply_size > aux::kMaxBytes) [[unlikely]] return AuxStatus::Protocol;
  const uint32_t copy = reply_size < receive.size() ? reply_size : static_cast<uint32_t>(receive.size());
  for (uint32_t i = 0; i < copy; i += 4) unpack(mmio.read32(data_ + i), receive, i, copy);
  *received = reply_size;
  return AuxStatus::Ok;
}

AuxStatus IntelDisplayLegacyAux::message(uint8_t request, uint32_t address, ConstByteView write, ByteView read, uint8_t* reply,
                                         uint32_t* count) {
  kernel::ScopedMutex guard(lock_);
  return message_locked(request, address, write, read, reply, count);
}

AuxStatus IntelDisplayLegacyAux::message_locked(uint8_t request, uint32_t address, ConstByteView write, ByteView read, uint8_t* reply,
                                                uint32_t* count) {
  *reply = 0;
  *count = 0;
  const bool is_read = (request & ~aux::kI2cMot) == aux::kI2cRead || request == aux::kNativeRead;
  const uint32_t length = static_cast<uint32_t>(is_read ? read.size() : write.size());
  if (length > aux::kMaxPayload || address > 0xFFFFFu || request > 0xF) [[unlikely]] return AuxStatus::InvalidArgument;

  uint8_t tx[aux::kMaxBytes] = {};
  tx[0] = static_cast<uint8_t>(request << 4 | (address >> 16 & 0xFu));
  tx[1] = static_cast<uint8_t>(address >> 8);
  tx[2] = static_cast<uint8_t>(address);
  uint32_t tx_size = aux::kBareAddressBytes;
  if (length != 0) {
    tx[3] = static_cast<uint8_t>(length - 1);
    tx_size = aux::kHeaderBytes;
    if (!is_read) {
      ByteView(tx, aux::kMaxBytes).subview(aux::kHeaderBytes, length).copy_from(write);
      tx_size += length;
    }
  }
  uint8_t rx[aux::kMaxBytes] = {};
  const uint32_t rx_wanted = is_read ? length + 1 : 2;   // a write reply may carry the M byte
  uint32_t received = 0;
  const AuxStatus s = transact_locked(ConstByteView(tx, tx_size), ByteView(rx, rx_wanted), &received);
  if (s != AuxStatus::Ok) [[unlikely]] return s;
  *reply = rx[0] >> 4;
  if (is_read) {
    const uint32_t got = received - 1;
    if (got > length) [[unlikely]] return AuxStatus::Protocol;
    read.first(got).copy_from(ConstByteView(rx + 1, got));
    *count = got;
  } else {
    // Without the M byte the whole payload was taken.
    *count = received >= 2 ? rx[1] : length;
    if (*count > length) [[unlikely]] return AuxStatus::Protocol;
  }
  return AuxStatus::Ok;
}

AuxStatus IntelDisplayLegacyAux::native_chunk(bool write, uint32_t address, ConstByteView data, ByteView out) {
  const uint32_t length = static_cast<uint32_t>(write ? data.size() : out.size());
  uint32_t done = 0;
  AuxStatus last = AuxStatus::Busy;
  for (uint32_t tries = 0; tries < aux::kReplyTries && done < length; ++tries) {
    uint8_t reply = 0;
    uint32_t count = 0;
    const AuxStatus s = write ? message_locked(aux::kNativeWrite, address + done, data.subview(done), ByteView(), &reply, &count)
                              : message_locked(aux::kNativeRead, address + done, ConstByteView(), out.subview(done), &reply, &count);
    if (s != AuxStatus::Ok) {
      if (!transient(s)) [[unlikely]] return s;
      last = s;
      io_.delay_us(aux::kDeferDelayUs);
      continue;
    }
    const uint8_t native = reply & aux::kNativeReplyMask;
    if (native == aux::kNativeNack) [[unlikely]] return AuxStatus::Nack;
    if (native != aux::kNativeAck) {   // DEFER (or the reserved code): wait and ask again
      last = AuxStatus::Defer;
      io_.delay_us(aux::kDeferDelayUs);
      continue;
    }
    if (count == 0) {   // an ACK that moved nothing counts as a failed try
      last = AuxStatus::Protocol;
      continue;
    }
    done += count;
  }
  return done == length ? AuxStatus::Ok : last;
}

AuxStatus IntelDisplayLegacyAux::dpcd_read_status(uint32_t address, ByteView out) {
  if (out.size() == 0 || address > 0xFFFFFu || out.size() > 0x100000u - address) [[unlikely]] return AuxStatus::InvalidArgument;
  kernel::ScopedMutex guard(lock_);
  for (uint64_t at = 0; at < out.size(); at += aux::kMaxPayload) {
    const uint64_t n = out.size() - at < aux::kMaxPayload ? out.size() - at : aux::kMaxPayload;
    const AuxStatus s = native_chunk(false, address + static_cast<uint32_t>(at), ConstByteView(), out.subview(at, n));
    if (s != AuxStatus::Ok) [[unlikely]] return s;
  }
  return AuxStatus::Ok;
}

AuxStatus IntelDisplayLegacyAux::dpcd_write_status(uint32_t address, ConstByteView data) {
  if (data.size() == 0 || address > 0xFFFFFu || data.size() > 0x100000u - address) [[unlikely]] return AuxStatus::InvalidArgument;
  kernel::ScopedMutex guard(lock_);
  for (uint64_t at = 0; at < data.size(); at += aux::kMaxPayload) {
    const uint64_t n = data.size() - at < aux::kMaxPayload ? data.size() - at : aux::kMaxPayload;
    const AuxStatus s = native_chunk(true, address + static_cast<uint32_t>(at), data.subview(at, n), ByteView());
    if (s != AuxStatus::Ok) [[unlikely]] return s;
  }
  return AuxStatus::Ok;
}

// One I2C-over-AUX request with its retries. `*moved`: the bytes read or written (a short read or a partial write is not an error).
AuxStatus IntelDisplayLegacyAux::i2c_chunk(uint8_t request, uint8_t i2c_address, ConstByteView write, ByteView read, uint32_t* moved) {
  *moved = 0;
  AuxStatus last = AuxStatus::Busy;
  uint8_t req = request;
  const bool is_write = (request & ~aux::kI2cMot) == aux::kI2cWrite;
  for (uint32_t tries = 0; tries < aux::kReplyTries; ++tries) {
    uint8_t reply = 0;
    uint32_t count = 0;
    const AuxStatus s = message_locked(req, i2c_address, write, read, &reply, &count);
    if (s != AuxStatus::Ok) {
      if (!transient(s)) [[unlikely]] return s;
      last = s;
      io_.delay_us(aux::kDeferDelayUs);
      continue;
    }
    const uint8_t native = reply & aux::kNativeReplyMask;
    if (native == aux::kNativeNack) [[unlikely]] return AuxStatus::Nack;
    if (native != aux::kNativeAck) {
      last = AuxStatus::Defer;
      io_.delay_us(aux::kDeferDelayUs);
      continue;
    }
    const uint8_t i2c = reply & aux::kI2cReplyMask;
    if (i2c == aux::kI2cNack) [[unlikely]] return AuxStatus::Nack;
    if (i2c != aux::kI2cAck) {
      last = AuxStatus::Defer;
      io_.delay_us(aux::kDeferDelayUs);
      continue;
    }
    if (is_write && write.size() != 0 && count < write.size()) {
      // A partial write: ask for the write status until the sink took every byte (the M byte counts the bytes written so far).
      req = static_cast<uint8_t>((request & aux::kI2cMot) | aux::kI2cWriteStatusUpdate);
      last = AuxStatus::Defer;
      io_.delay_us(aux::kDeferDelayUs);
      continue;
    }
    *moved = count;
    return AuxStatus::Ok;
  }
  return last;
}

AuxStatus IntelDisplayLegacyAux::i2c_transfer(ArrayView<Message> messages) {
  if (messages.size() == 0) [[unlikely]] return AuxStatus::InvalidArgument;
  for (const Message& m : messages) {
    if (m.address > 0x7F) [[unlikely]] return AuxStatus::InvalidArgument;
  }
  kernel::ScopedMutex guard(lock_);
  AuxStatus result = AuxStatus::Ok;
  uint8_t last_request = aux::kI2cWrite;
  uint8_t last_address = messages[0].address;
  for (const Message& m : messages) {
    const uint8_t request = static_cast<uint8_t>((m.read ? aux::kI2cRead : aux::kI2cWrite) | aux::kI2cMot);
    last_request = static_cast<uint8_t>(request & ~aux::kI2cMot);
    last_address = m.address;
    uint32_t moved = 0;
    // The bare address request that opens the message.
    result = i2c_chunk(request, m.address, ConstByteView(), ByteView(), &moved);
    if (result != AuxStatus::Ok) [[unlikely]] break;
    uint64_t at = 0;
    while (at < m.data.size()) {
      const uint64_t n = m.data.size() - at < aux::kMaxPayload ? m.data.size() - at : aux::kMaxPayload;
      if (m.read) result = i2c_chunk(request, m.address, ConstByteView(), m.data.subview(at, n), &moved);
      else result = i2c_chunk(request, m.address, ConstByteView(m.data.subview(at, n)), ByteView(), &moved);
      if (result != AuxStatus::Ok) [[unlikely]] break;
      if (m.read && moved == 0) [[unlikely]] {   // a sink that ACKs reads without data
        result = AuxStatus::Protocol;
        break;
      }
      at += m.read ? moved : n;
    }
    if (result != AuxStatus::Ok) [[unlikely]] break;
  }
  // The bare address request without MOT ends the transaction (also after a failure: the sink must release the bus).
  uint32_t moved = 0;
  const AuxStatus stop = i2c_chunk(last_request, last_address, ConstByteView(), ByteView(), &moved);
  return result != AuxStatus::Ok ? result : stop;
}

}  // namespace hardware::intel_display_legacy

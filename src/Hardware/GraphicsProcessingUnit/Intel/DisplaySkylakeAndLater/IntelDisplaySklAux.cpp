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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

const char* aux_status_name(AuxStatus status) {
  switch (status) {
    case AuxStatus::Ok: return "ok";
    case AuxStatus::NoChannel: return "no such AUX channel";
    case AuxStatus::PowerFailed: return "AUX power failed";
    case AuxStatus::Busy: return "AUX channel busy";
    case AuxStatus::MutexTimeout: return "AUX mutex held";
    case AuxStatus::TimedOut: return "AUX time-out";
    case AuxStatus::ReceiveError: return "AUX receive error";
    case AuxStatus::InvalidReply: return "AUX invalid reply";
    case AuxStatus::TooLong: return "AUX request too long";
    case AuxStatus::DeviceNotAnswering: return "device not answering";
    case AuxStatus::Nack: return "sink NACK";
    case AuxStatus::Deferred: return "sink deferred";
  }
  return "?";
}

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kSendBusy = 1u << 31, kDone = 1u << 30, kInterrupt = 1u << 29, kTimeOutError = 1u << 28, kReceiveError = 1u << 25;
constexpr uint32_t kTimeOutMax = 3u << 26;
constexpr uint32_t kSizeShift = 20, kSizeMask = 0x1Fu;
constexpr uint32_t kFastWakeShift = 5;
constexpr uint32_t kAksvSelect = 1u << 15, kTbtIo = 1u << 11, kPowerRequest = 1u << 19;
}  // namespace

uint32_t IntelDisplaySklAux::ctl_offset(const DisplayInfo& info, uint8_t channel) {
  // The table of 12.16.1.
  if (info.version >= 14) {
    if (channel <= 1) return info.version >= 20 ? 0x16FA10u + 0x200u * channel : 0x64010u + 0x100u * channel;
    if (channel >= 3 && channel <= 6) return 0x16F210u + 0x200u * (channel - 3u);
    return reg::kNoRegister;
  }
  const uint8_t last = info.version >= 12 ? 8 : 5;   // A-F on 9-11; A-C and USBC1-6 (the D-I slots) on 12-13
  if (info.version < 9 || channel > last) [[unlikely]] return reg::kNoRegister;
  return 0x64010u + 0x100u * channel;
}

bool IntelDisplaySklAux::has_hw_mutex(uint8_t channel) const {
  const bool skylake_class = info_.platform == Platform::Skylake || info_.platform == Platform::KabyLake ||
                             info_.platform == Platform::CoffeeLake || info_.platform == Platform::CometLake;
  return skylake_class && channel <= 3;
}

bool IntelDisplaySklAux::set_thunderbolt(uint8_t channel, bool on) {
  if (!has_channel(channel) || (on && info_.version < 11)) [[unlikely]] return false;
  kernel::ScopedMutex hold(channels_[channel].mutex);
  channels_[channel].thunderbolt = on;
  return true;
}

bool IntelDisplaySklAux::set_fast_wake_quirk(uint8_t channel, bool on) {
  if (!has_channel(channel)) [[unlikely]] return false;
  kernel::ScopedMutex hold(channels_[channel].mutex);
  channels_[channel].fast_wake_quirk = on;
  return true;
}

bool IntelDisplaySklAux::set_hw_mutex(uint8_t channel, bool on) {
  if (!has_channel(channel) || !has_hw_mutex(channel)) [[unlikely]] return false;
  kernel::ScopedMutex hold(channels_[channel].mutex);
  if (channels_[channel].hw_mutex && !on) {
    // Release for good: 01b clears the status and turns the mutex function off.
    r_.write32(ctl_offset(info_, channel) + kMutexOffset, kMutexStatus);
  }
  channels_[channel].hw_mutex = on;
  return true;
}

uint32_t IntelDisplaySklAux::send_control(uint8_t channel, uint32_t send_bytes, bool aksv) const {
  const ChannelState& state = channels_[channel < kChannels ? channel : 0];
  const uint32_t fast_wake = state.fast_wake_quirk ? kFastWakePulsesQuirk : kFastWakePulses;
  uint32_t value = kSendBusy | kDone | kInterrupt | kTimeOutError | kTimeOutMax | kReceiveError | ((send_bytes & kSizeMask) << kSizeShift) |
                   ((fast_wake - 1u) << kFastWakeShift) | (kSyncPulses - 1u);
  value |= state.thunderbolt && info_.version >= 11 ? kTbtIo : 0u;
  value |= info_.version >= 14 ? kPowerRequest : 0u;
  value |= aksv ? kAksvSelect : 0u;
  return value;
}

AuxStatus IntelDisplaySklAux::take_hw_mutex(uint32_t mutex_reg) {
  // Enable the mutex function without disturbing it when it is on; a read returning status 0 means this agent holds it.
  const uint32_t first = r_.read32(mutex_reg);
  if (first == kAllOnes) [[unlikely]] return AuxStatus::DeviceNotAnswering;
  if (first & kMutexEnable) {
    if (!(first & kMutexStatus)) return AuxStatus::Ok;
  } else {
    r_.write32(mutex_reg, kMutexEnable);
  }
  uint32_t last = 0;
  if (r_.poll32(mutex_reg, kMutexStatus, 0, time_, kMutexWaitUs, kMutexPollUs, &last)) return AuxStatus::Ok;
  return last == kAllOnes ? AuxStatus::DeviceNotAnswering : AuxStatus::MutexTimeout;
}

AuxStatus IntelDisplaySklAux::transfer(uint8_t channel, ConstByteView send, ByteView recv, uint32_t* received, bool aksv) {
  if (received) *received = 0;
  if (!has_channel(channel)) [[unlikely]] return AuxStatus::NoChannel;
  if (send.size() == 0 || send.size() > kMaxBytes) [[unlikely]] return AuxStatus::TooLong;
  ChannelState& state = channels_[channel];
  kernel::ScopedMutex hold(state.mutex);
  const bool block_dc = blocks_dc(channel);
  if (!hooks_.aux_begin(channel, block_dc)) [[unlikely]] return AuxStatus::PowerFailed;
  const uint32_t mutex_reg = ctl_offset(info_, channel) + kMutexOffset;
  AuxStatus status = AuxStatus::Ok;
  if (state.hw_mutex) status = take_hw_mutex(mutex_reg);
  if (status == AuxStatus::Ok) {
    status = transfer_locked(channel, send, recv, received, aksv);
    // 11b: release, keeping the mutex function enabled for PSR/GTC.
    if (state.hw_mutex) r_.write32(mutex_reg, kMutexEnable | kMutexStatus);
  }
  hooks_.aux_end(channel, block_dc);
  return status;
}

AuxStatus IntelDisplaySklAux::transfer_locked(uint8_t channel, ConstByteView send, ByteView recv, uint32_t* received, bool aksv) {
  const uint32_t ctl = ctl_offset(info_, channel);
  // Step 2: an earlier transaction (or PSR's own) must have finished.
  uint32_t status = 0;
  if (!r_.poll32(ctl, kSendBusy, 0, time_, kIdleWaitUs, kIdlePollUs, &status)) [[unlikely]]
    return status == kAllOnes ? AuxStatus::DeviceNotAnswering : AuxStatus::Busy;
  const uint32_t send_bytes = uint32_t(send.size());
  const uint32_t control = send_control(channel, send_bytes, aksv);
  for (uint32_t attempt = 0; attempt < kTries; ++attempt) {
    // Step 3, on every try: the DATA registers also receive the reply, so a failed try has overwritten the request. Packed big-endian,
    // only the words the request covers.
    for (uint32_t word = 0; word * 4 < send_bytes; ++word) {
      uint32_t value = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t at = word * 4 + i;
        const uint32_t byte = at < send_bytes ? send[at] : 0u;
        value |= byte << (24 - 8 * i);
      }
      r_.write32(ctl + 4 + 4 * word, value);
    }
    r_.write32(ctl, control);                                                       // step 4
    (void)r_.poll32(ctl, kSendBusy, 0, time_, kDoneWaitUs, kDonePollUs, &status);   // step 5 (a stuck SEND_BUSY is judged below)
    if (status == kAllOnes) [[unlikely]] return AuxStatus::DeviceNotAnswering;
    // Step 6: clear DONE and the error bits. SEND_BUSY is never written back, so a channel that did not finish is not restarted.
    r_.write32(ctl, (status & ~kSendBusy) | kDone | kTimeOutError | kReceiveError);
    if (status & kTimeOutError) continue;                                           // step 7: at once after a time-out
    if (status & kReceiveError) {
      time_.delay_us(kReceiveErrorPauseUs);                                         // and after a pause after a receive error
      continue;
    }
    if (status & kDone) break;
  }
  // Step 8.
  if (!(status & kDone)) [[unlikely]] return AuxStatus::Busy;
  if (status & kReceiveError) [[unlikely]] return AuxStatus::ReceiveError;
  if (status & kTimeOutError) [[unlikely]] return AuxStatus::TimedOut;
  uint32_t count = (status >> kSizeShift) & kSizeMask;
  if (count == 0 || count > kMaxBytes) [[unlikely]] return AuxStatus::InvalidReply;
  count = count < recv.size() ? count : uint32_t(recv.size());
  for (uint32_t word = 0; word * 4 < count; ++word) {
    const uint32_t value = r_.read32(ctl + 4 + 4 * word);
    for (uint32_t i = 0; i < 4 && word * 4 + i < count; ++i) recv[word * 4 + i] = uint8_t(value >> (24 - 8 * i));
  }
  if (received) *received = count;
  return AuxStatus::Ok;
}

AuxStatus IntelDisplaySklAux::message(uint8_t channel, uint8_t request, uint32_t address, ConstByteView out, ByteView in, uint8_t* reply,
                                      uint32_t* done, bool aksv) {
  *reply = 0;
  *done = 0;
  const bool read = is_read(request);
  const uint32_t size = uint32_t(read ? in.size() : out.size());
  if (size > kMaxPayload || address > 0xFFFFFu) [[unlikely]] return AuxStatus::TooLong;
  uint8_t tx[kMaxBytes] = {};
  tx[0] = uint8_t((request & 0xFu) << 4 | ((address >> 16) & 0xFu));
  tx[1] = uint8_t(address >> 8);
  tx[2] = uint8_t(address);
  uint32_t tx_size = kBareAddressBytes;
  if (size) {
    tx[3] = uint8_t(size - 1);
    tx_size = kHeaderBytes;
    if (!read) {
      for (uint32_t i = 0; i < size; ++i) tx[kHeaderBytes + i] = out[i];
      tx_size += size;
    }
  }
  // A read reply is the reply byte and the data; a write reply the reply byte and, on a short write, the count taken.
  uint8_t rx[kMaxBytes] = {};
  const uint32_t rx_size = read ? size + 1 : 2;
  uint32_t received = 0;
  const AuxStatus status = transfer(channel, ConstByteView(tx, tx_size), ByteView(rx, rx_size), &received, aksv);
  if (status != AuxStatus::Ok) [[unlikely]] return status;
  *reply = uint8_t(rx[0] >> 4);
  if (read) {
    const uint32_t got = received - 1;   // (received >= 1: transfer refuses a zero-size reply)
    for (uint32_t i = 0; i < got; ++i) in[i] = rx[1 + i];
    *done = got;
  } else {
    *done = received > 1 ? (rx[1] < size ? rx[1] : size) : size;
  }
  return AuxStatus::Ok;
}

// ------------------------------------------------------------------ the DisplayPort protocol over one channel

AuxStatus IntelDisplaySklAuxChannel::native(uint8_t request, uint32_t address, ConstByteView out, ByteView in) {
  const bool read = request == IntelDisplaySklAux::kNativeRead;
  const uint64_t total = read ? in.size() : out.size();
  uint64_t offset = 0;
  while (offset < total) {
    const uint64_t left = total - offset;
    const uint32_t chunk = uint32_t(left < IntelDisplaySklAux::kMaxPayload ? left : IntelDisplaySklAux::kMaxPayload);
    AuxStatus last = AuxStatus::Deferred;
    uint32_t done = 0;
    for (uint32_t attempt = 0; attempt < kNativeTries; ++attempt) {
      uint8_t reply = 0;
      last = aux_.message(channel_, request, address + uint32_t(offset), read ? ConstByteView() : out.subview(offset, chunk),
                          read ? in.subview(offset, chunk) : ByteView(), &reply, &done);
      if (last == AuxStatus::Busy) continue;          // the channel was busy (PSR): try again
      if (last != AuxStatus::Ok) [[unlikely]] return last;
      const uint8_t native_reply = reply & IntelDisplaySklAux::kNativeReplyMask;
      if (native_reply == IntelDisplaySklAux::kNativeAck) break;
      if (native_reply == IntelDisplaySklAux::kNativeNack) [[unlikely]] return AuxStatus::Nack;
      last = AuxStatus::Deferred;                       // DEFER (or a reserved code): wait and ask again
      time_.delay_us(kDeferPauseUs);
    }
    if (last != AuxStatus::Ok) [[unlikely]] return last;
    if (done == 0) [[unlikely]] return AuxStatus::InvalidReply;   // an ACK that moved nothing would never end
    offset += done;
  }
  return AuxStatus::Ok;
}

AuxStatus IntelDisplaySklAuxChannel::native_read(uint32_t address, ByteView out) { return native(IntelDisplaySklAux::kNativeRead, address, ConstByteView(), out); }
AuxStatus IntelDisplaySklAuxChannel::native_write(uint32_t address, ConstByteView data) { return native(IntelDisplaySklAux::kNativeWrite, address, data, ByteView()); }
bool IntelDisplaySklAuxChannel::dpcd_read(uint32_t address, ByteView out) { return native_read(address, out) == AuxStatus::Ok; }
bool IntelDisplaySklAuxChannel::dpcd_write(uint32_t address, ConstByteView data) { return native_write(address, data) == AuxStatus::Ok; }

namespace {
// A write that the sink took only in part (or deferred) is continued with WRITE_STATUS_UPDATE, keeping MOT.
void write_status_update(uint8_t* request) {
  if ((*request & ~IntelDisplaySklAux::kI2cMot) == IntelDisplaySklAux::kI2cWrite)
    *request = uint8_t((*request & IntelDisplaySklAux::kI2cMot) | IntelDisplaySklAux::kI2cWriteStatusUpdate);
}
}  // namespace

AuxStatus IntelDisplaySklAuxChannel::i2c_request(uint8_t* request, uint8_t address, ByteView data, uint32_t* done) {
  uint32_t i2c_defers = 0;
  AuxStatus last = AuxStatus::Deferred;
  for (uint32_t attempt = 0; attempt < kI2cTries + i2c_defers; ++attempt) {
    uint8_t reply = 0;
    const bool read = IntelDisplaySklAux::is_read(*request);
    last = aux_.message(channel_, *request, address, read ? ConstByteView() : ConstByteView(data), read ? data : ByteView(), &reply, done);
    if (last == AuxStatus::Busy) continue;
    if (last != AuxStatus::Ok) [[unlikely]] return last;
    const uint8_t native_reply = reply & IntelDisplaySklAux::kNativeReplyMask;
    if (native_reply == IntelDisplaySklAux::kNativeNack) [[unlikely]] return AuxStatus::Nack;
    if (native_reply != IntelDisplaySklAux::kNativeAck) {
      last = AuxStatus::Deferred;
      time_.delay_us(kDeferPauseUs);
      continue;
    }
    const uint8_t i2c_reply = reply & IntelDisplaySklAux::kI2cReplyMask;
    if (i2c_reply == IntelDisplaySklAux::kI2cAck) {
      if (*done != data.size()) write_status_update(request);
      return AuxStatus::Ok;
    }
    if (i2c_reply == IntelDisplaySklAux::kI2cNack) [[unlikely]] return AuxStatus::Nack;
    // I2C DEFER: the sink's I2C side is still busy; each one earns one more try, up to kI2cTries of them.
    last = AuxStatus::Deferred;
    if (i2c_defers < kI2cTries) ++i2c_defers;
    time_.delay_us(kDeferPauseUs);
    write_status_update(request);
  }
  return last;
}

AuxStatus IntelDisplaySklAuxChannel::i2c_message(const Message& message) {
  const uint8_t base = uint8_t((message.read ? IntelDisplaySklAux::kI2cRead : IntelDisplaySklAux::kI2cWrite) | IntelDisplaySklAux::kI2cMot);
  // The address-only request that starts (or restarts) the I2C transaction.
  uint8_t request = base;
  uint32_t done = 0;
  AuxStatus status = i2c_request(&request, message.address, ByteView(), &done);
  if (status != AuxStatus::Ok) [[unlikely]] return status;
  uint64_t offset = 0;
  const uint64_t total = message.data.size();
  while (offset < total) {
    request = base;
    const uint64_t left = total - offset;
    uint32_t chunk = uint32_t(left < IntelDisplaySklAux::kMaxPayload ? left : IntelDisplaySklAux::kMaxPayload);
    // A short reply continues where the sink stopped, with WRITE_STATUS_UPDATE for a write.
    while (chunk > 0) {
      status = i2c_request(&request, message.address, message.data.subview(offset, chunk), &done);
      if (status != AuxStatus::Ok) [[unlikely]] return status;
      if (done == 0) [[unlikely]] return AuxStatus::InvalidReply;
      offset += done;
      chunk -= done;
    }
  }
  return AuxStatus::Ok;
}

AuxStatus IntelDisplaySklAuxChannel::i2c_transfer(ArrayView<Message> messages) {
  if (messages.size() == 0) return AuxStatus::Ok;
  AuxStatus status = AuxStatus::Ok;
  uint8_t address = 0;
  bool read = false;
  for (uint64_t i = 0; i < messages.size(); ++i) {
    address = messages[i].address;
    read = messages[i].read;
    status = i2c_message(messages[i]);
    if (status != AuxStatus::Ok) [[unlikely]] break;
  }
  // The address-only request without MOT ends the transaction (a stop), also after a failure; its own result does not matter.
  uint8_t stop = read ? IntelDisplaySklAux::kI2cRead : IntelDisplaySklAux::kI2cWrite;
  uint8_t reply = 0;
  uint32_t done = 0;
  (void)aux_.message(channel_, stop, address, ConstByteView(), ByteView(), &reply, &done);
  return status;
}

bool IntelDisplaySklAuxChannel::transfer(ArrayView<Message> messages) { return i2c_transfer(messages) == AuxStatus::Ok; }

}  // namespace hardware::intel_display_skl

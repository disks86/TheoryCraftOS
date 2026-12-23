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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"

namespace hardware::amd_radeon {

namespace {

constexpr uint32_t kHeaderBytes = 4, kAddressOnlyBytes = 3;
// 12.12: AUX_CONTROL.
constexpr uint32_t kControlEnable = 0x1, kControlLsReadEnable = 0x100, kControlHpdSelShift = 20, kControlHpdSelMask = 0x7u << 20;
// AUX_SW_CONTROL.
constexpr uint32_t kSwGo = 0x1, kSwWriteBytesShift = 16;
// AUX_SW_INTERRUPT_CONTROL.
constexpr uint32_t kSwDoneAck = 0x2;
// AUX_SW_STATUS.
constexpr uint32_t kStatusDone = 0x1, kStatusRxTimeout = 0x80;
constexpr uint32_t kStatusErrors = 0x100      // overflow
                                 | 0x200      // HPD disconnect
                                 | 0x400      // partial byte
                                 | 0x800      // non-AUX mode
                                 | 0x20000    // sync invalid low
                                 | 0x40000    // sync invalid high
                                 | 0x80000    // invalid start
                                 | 0x100000   // no detect
                                 | 0x400000   // receive invalid H
                                 | 0x800000;  // receive invalid V
constexpr uint32_t kStatusReplyBytesShift = 24, kStatusReplyBytesMask = 0x1f;
// AUX_SW_DATA.
constexpr uint32_t kDataRead = 0x1, kDataByteShift = 8, kDataAutoIncrementDisable = 0x80000000u;

bool is_write(uint8_t request) {
  const uint8_t r = static_cast<uint8_t>(request & ~AmdAux::kI2cMot);
  return r == AmdAux::kNativeWrite || r == AmdAux::kI2cWrite || r == AmdAux::kI2cWriteStatusUpdate;
}
bool is_read(uint8_t request) {
  const uint8_t r = static_cast<uint8_t>(request & ~AmdAux::kI2cMot);
  return r == AmdAux::kNativeRead || r == AmdAux::kI2cRead;
}

}  // namespace

// --- The DisplayPort retry rules (DP 1.2 2.7.7).

int32_t AmdRadeonDpAux::do_msg(Msg* msg) {
  uint32_t defers = 0;
  for (uint32_t retry = 0; retry < kTries + defers; ++retry) {
    const int32_t result = aux_transfer(msg);
    if (result < 0) [[unlikely]] {
      if (result == AmdAux::kBusy) continue;
      return result;
    }
    switch (msg->reply & AmdAux::kNativeReplyMask) {
      case AmdAux::kNativeAck:
        break;
      case AmdAux::kNativeDefer:
        time_.delay_us(kRetryIntervalUs);
        continue;
      default:
        return AmdAux::kRemoteIo;
    }
    // The I2C reply field means something only for I2C requests.
    if ((msg->request & ~AmdAux::kI2cMot) > AmdAux::kI2cWriteStatusUpdate) return result;
    switch (msg->reply & AmdAux::kI2cReplyMask) {
      case AmdAux::kI2cAck:
        return result;
      case AmdAux::kI2cDefer:
        defers += defers < kTries;
        time_.delay_us(kRetryIntervalUs);
        continue;
      default:
        return AmdAux::kRemoteIo;
    }
  }
  return AmdAux::kRemoteIo;
}

int32_t AmdRadeonDpAux::drain_msg(Msg* msg) {
  const uint32_t limit = is_write(msg->request) ? max_write_ : max_read_;
  ByteView rest = msg->buffer;
  while (rest.size() > 0) {
    Msg part = *msg;
    part.buffer = rest.first(rest.size() < limit ? rest.size() : limit);
    const int32_t done = do_msg(&part);
    if (done <= 0) [[unlikely]] return done == 0 ? AmdAux::kProtocol : done;
    rest = rest.subview(static_cast<uint64_t>(done) < rest.size() ? static_cast<uint64_t>(done) : rest.size());
  }
  return static_cast<int32_t>(msg->buffer.size());
}

bool AmdRadeonDpAux::dpcd_read(uint32_t address, ByteView out) {
  uint64_t done = 0;
  while (done < out.size()) {
    const uint64_t left = out.size() - done;
    Msg msg;
    msg.request = AmdAux::kNativeRead;
    msg.address = address + static_cast<uint32_t>(done);
    msg.buffer = out.subview(done, left < max_read_ ? left : max_read_);
    const int32_t got = do_msg(&msg);
    if (got <= 0) [[unlikely]] return false;
    done += static_cast<uint32_t>(got);
  }
  return true;
}

bool AmdRadeonDpAux::dpcd_write(uint32_t address, ConstByteView data) {
  uint64_t done = 0;
  while (done < data.size()) {
    const uint64_t left = data.size() - done;
    const uint32_t chunk = static_cast<uint32_t>(left < max_write_ ? left : max_write_);
    uint8_t payload[AmdRadeonNativeAux::kMaxPayload] = {};
    const uint32_t bounded = chunk < sizeof(payload) ? chunk : static_cast<uint32_t>(sizeof(payload));
    ByteView(payload, bounded).copy_from(data.subview(done, bounded));
    Msg msg;
    msg.request = AmdAux::kNativeWrite;
    msg.address = address + static_cast<uint32_t>(done);
    msg.buffer = ByteView(payload, bounded);
    const int32_t put = do_msg(&msg);
    if (put <= 0) [[unlikely]] return false;
    done += static_cast<uint32_t>(put) < bounded ? static_cast<uint32_t>(put) : bounded;
  }
  return true;
}

bool AmdRadeonDpAux::transfer(ArrayView<Message> messages) {
  if (messages.size() == 0) [[unlikely]] return false;
  Msg msg;
  int32_t err = 0;
  for (Message& m : messages) {
    msg.address = m.address;
    msg.request = static_cast<uint8_t>((m.read ? AmdAux::kI2cRead : AmdAux::kI2cWrite) | AmdAux::kI2cMot);
    msg.buffer = ByteView();
    err = do_msg(&msg);   // the address-only request opens the message
    if (err < 0) [[unlikely]] break;
    msg.buffer = m.data;
    err = drain_msg(&msg);
    if (err < 0) [[unlikely]] break;
  }
  msg.request = static_cast<uint8_t>(msg.request & ~AmdAux::kI2cMot);   // and one without MOT closes the transaction
  msg.buffer = ByteView();
  (void)do_msg(&msg);
  return err >= 0;
}

// --- 12.12: the native AUX engine.

int32_t AmdRadeonNativeAux::aux_transfer(Msg* msg) {
  if (!usable()) [[unlikely]] return AmdAux::kInvalid;
  const uint64_t size = msg->buffer.size();
  if (size > kMaxPayload) [[unlikely]] return AmdAux::kInvalid;
  const bool write = is_write(msg->request);
  if (!write && !is_read(msg->request)) [[unlikely]] return AmdAux::kInvalid;

  // Step 3: the header.
  const uint8_t header[kHeaderBytes] = {
      static_cast<uint8_t>((msg->request & 0xf) << 4 | ((msg->address >> 16) & 0xf)), static_cast<uint8_t>(msg->address >> 8),
      static_cast<uint8_t>(msg->address), static_cast<uint8_t>(size == 0 ? 0 : size - 1)};
  const uint32_t header_bytes = size == 0 ? kAddressOnlyBytes : kHeaderBytes;
  const uint32_t bytes = header_bytes + (write ? static_cast<uint32_t>(size) : 0);

  kernel::ScopedMutex guard(lock_);
  AmdRadeonRegisterAccess& a = access_;
  const uint32_t off = kEngineOffsets[engine_];
  // Steps 1 and 2: the pins to the engine; the engine on with the connector's hot-plug pin.
  (void)a.update(clock_mask_reg_, 1u << 16, 1u << 16);
  const uint32_t control = a.read(kAuxControl + off);
  a.write(kAuxControl + off,
          (control & kControlHpdSelMask) | uint32_t{hpd_} << kControlHpdSelShift | kControlEnable | kControlLsReadEnable);
  // Step 3: the byte count, twice (the first write does not always stick).
  a.write(kAuxSwControl + off, bytes << kSwWriteBytesShift);
  a.write(kAuxSwControl + off, bytes << kSwWriteBytesShift);
  // Step 4: header and payload.
  a.write(kAuxSwData + off, kDataAutoIncrementDisable | uint32_t{header[0]} << kDataByteShift);
  for (uint32_t i = 1; i < header_bytes; ++i) a.write(kAuxSwData + off, uint32_t{header[i]} << kDataByteShift);
  if (write) {
    for (const uint8_t byte : msg->buffer) a.write(kAuxSwData + off, uint32_t{byte} << kDataByteShift);
  }
  // Steps 5 and 6.
  a.write(kAuxSwInterruptControl + off, kSwDoneAck);
  a.write(kAuxSwControl + off, bytes << kSwWriteBytesShift | kSwGo);

  // Step 7.
  uint32_t status = 0;
  bool done = false;
  for (uint32_t i = 0; i < kPolls && !done; ++i) {
    a.time().delay_us(kPollUs);
    status = a.read(kAuxSwStatus + off);
    done = (status & kStatusDone) != 0;
  }
  int32_t result = 0;
  if (!done || (status & kStatusRxTimeout) != 0) [[unlikely]] {
    ++timeouts_;
    result = AmdAux::kTimedOut;
  } else if ((status & kStatusErrors) != 0) [[unlikely]] {
    ++io_errors_;
    result = AmdAux::kIo;
  } else {
    // Step 9: the reply code, then the data.
    const uint32_t reply_bytes = (status >> kStatusReplyBytesShift) & kStatusReplyBytesMask;
    if (reply_bytes == 0) [[unlikely]] {
      ++io_errors_;
      result = AmdAux::kIo;
    } else {
      a.write(kAuxSwData + off, kDataAutoIncrementDisable | kDataRead);
      const uint8_t reply = static_cast<uint8_t>(a.read(kAuxSwData + off) >> kDataByteShift);
      uint32_t data_bytes = reply_bytes - 1;
      data_bytes = data_bytes < size ? data_bytes : static_cast<uint32_t>(size);
      if (!write) {
        for (uint32_t i = 0; i < data_bytes; ++i) msg->buffer[i] = static_cast<uint8_t>(a.read(kAuxSwData + off) >> kDataByteShift);
      }
      msg->reply = static_cast<uint8_t>(reply >> 4);
      result = write ? static_cast<int32_t>(size) : static_cast<int32_t>(data_bytes);
    }
  }
  // Step 10.
  a.write(kAuxSwInterruptControl + off, kSwDoneAck);
  return result;
}

// --- 12.12: link configuration, DP 1.2, mode validation, panel mode.

RadeonDpLink dp_link_config(const Dpcd::Capabilities& sink, uint32_t pixel_clock_khz, uint32_t bits_per_colour, bool nutmeg) {
  const uint32_t bpp = dp_bits_per_pixel(bits_per_colour);
  const uint32_t max_rate = uint32_t{sink.max_link_rate_code} * 27000;
  const uint32_t max_lanes = sink.max_lanes & 0x1f;
  constexpr uint32_t kLanes[3] = {1, 2, 4};
  RadeonDpLink link;
  for (const uint32_t rate : kDpRates) {
    if (nutmeg ? rate != kDpNutmegRate : rate > max_rate) continue;
    for (const uint32_t lanes : kLanes) {
      if (lanes > max_lanes) break;
      if (dp_max_pixel_clock(lanes, rate, bpp) >= pixel_clock_khz) {
        link.lanes = lanes;
        link.rate = rate;
        return link;
      }
    }
  }
  return link;
}

DpModeStatus dp_mode_valid(const Dpcd::Capabilities& sink, uint32_t pixel_clock_khz, uint32_t bits_per_colour, bool nutmeg, bool dp12) {
  if (!dp12 && pixel_clock_khz > 340000) return DpModeStatus::ClockHigh;
  const RadeonDpLink link = dp_link_config(sink, pixel_clock_khz, bits_per_colour, nutmeg);
  if (link.lanes == 0) return DpModeStatus::NoLink;
  if (!dp12 && link.rate == 540000) return DpModeStatus::ClockHigh;
  return DpModeStatus::Ok;
}

DpPanelMode dp_panel_mode(const AmdRadeonChip& chip, bool edp_connector, DpBridge bridge, uint8_t edp_config_cap) {
  if (!chip.dce4()) return DpPanelMode::External;
  const bool alternate_scrambler = (edp_config_cap & 0x1) != 0;
  if (bridge != DpBridge::None) {
    if (alternate_scrambler) return DpPanelMode::InternalDp2;
    if (bridge == DpBridge::Nutmeg || bridge == DpBridge::Travis) return DpPanelMode::InternalDp1;
    return DpPanelMode::External;
  }
  if (edp_connector && alternate_scrambler) return DpPanelMode::InternalDp2;
  return DpPanelMode::External;
}

}  // namespace hardware::amd_radeon

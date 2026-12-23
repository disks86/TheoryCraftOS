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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGmbus.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kChunkMax = 256;   // GMBUS_BYTE_COUNT_MAX: bytes per GMBUS1 command
constexpr uint32_t kPreserved = reg::kGpioClockPullupDisable | reg::kGpioDataPullupDisable;   // bits 5 and 13

bool lpt_lp(const Chip& chip) { return chip.pch == Pch::LynxPointLp; }

}  // namespace

bool gmbus_pin_present(const Chip& chip, GmbusPin pin) {
  const bool gmch_ibx_cpt = is_gmch(chip.platform) || chip.pch == Pch::IbexPeak || chip.pch == Pch::CougarPoint;
  switch (pin) {
    case GmbusPin::Ssc:
    case GmbusPin::Panel: return gmch_ibx_cpt;
    case GmbusPin::Vga: return (capabilities(chip).outputs & kOutputVga) != 0 && !lpt_lp(chip);
    case GmbusPin::DpC:
    case GmbusPin::DpB: return true;
    case GmbusPin::DpD: return !lpt_lp(chip);
  }
  return false;
}

uint32_t gmbus_pin_gpio(GmbusPin pin) {
  switch (pin) {
    case GmbusPin::Ssc: return 1;
    case GmbusPin::Vga: return 0;
    case GmbusPin::Panel: return 2;
    case GmbusPin::DpC: return 3;
    case GmbusPin::DpB: return 4;
    case GmbusPin::DpD: return 5;
  }
  return 0;
}

IntelDisplayLegacyGmbus::IntelDisplayLegacyGmbus(const DisplayIo& io, GmbusPin pin)
    : io_(io), pin_(pin), present_(gmbus_pin_present(io.chip(), pin)), force_bit_(io.platform() == Platform::I830) {}

bool IntelDisplayLegacyGmbus::transfer(ArrayView<Message> messages) { return transfer_result(messages) == I2cResult::Ok; }

I2cResult IntelDisplayLegacyGmbus::transfer_result(ArrayView<Message> messages) {
  if (!present_) [[unlikely]] return I2cResult::NoPin;
  if (messages.empty()) [[unlikely]] return I2cResult::BadMessage;
  for (const Message& m : messages) {
    if (m.data.empty() || m.address > 0x7F) [[unlikely]] return I2cResult::BadMessage;
  }
  if (force_bit_) return bit_transfer(messages);
  bool idle_timeout = false;
  const I2cResult result = gmbus_transfer(messages, &idle_timeout);
  // A transfer that finished but whose stop never went idle is reported, not repeated (the bytes did move).
  if (result != I2cResult::Timeout || idle_timeout) return result;
  // Step 4: on a timeout fall back to bit-banging through the GPIO register, from now on for this bus.
  force_bit_ = true;
  return bit_transfer(messages);
}

IntelDisplayLegacyGmbus::Wait IntelDisplayLegacyGmbus::wait_status(uint32_t bit, uint64_t timeout_us) {
  const uint64_t start = io_.time().now_us();
  for (;;) {
    const uint32_t status = io_.read(reg::kGmbus2);
    if (status & reg::kGmbusSatoer) return Wait::Nak;
    if (status & bit) return Wait::Ok;
    if (io_.time().now_us() - start >= timeout_us) [[unlikely]] return Wait::Timeout;
    io_.delay_us(kPollUs);
  }
}

IntelDisplayLegacyGmbus::Wait IntelDisplayLegacyGmbus::gmbus_message(const Message& m, uint32_t index_bits, bool index_2byte, uint16_t index16) {
  if (index_2byte) io_.write(reg::kGmbus5, reg::kGmbus2BYTEIndexEn | index16);
  const uint32_t direction = m.read ? reg::kGmbusSlaveRead : reg::kGmbusSlaveWrite;
  uint64_t offset = 0;
  bool first = true;
  Wait result = Wait::Ok;
  while (offset < m.data.size() && result == Wait::Ok) {
    const uint32_t length = static_cast<uint32_t>(m.data.size() - offset < kChunkMax ? m.data.size() - offset : kChunkMax);
    // The index goes with the first command of a message only; a later command continues where the device's pointer is.
    const uint32_t command = (first ? index_bits : 0u) | reg::kGmbusCycleWait | (length << reg::kGmbusByteCountShift) |
                             (static_cast<uint32_t>(m.address) << reg::kGmbusSlaveAddrShift) | direction | reg::kGmbusSwRdy;
    ByteView chunk = m.data.subview(offset, length);
    if (m.read) {
      io_.write(reg::kGmbus1, command);
      for (uint32_t done = 0; done < length && result == Wait::Ok; done += 4) {
        result = wait_status(reg::kGmbusHwRdy, kWaitUs);
        if (result != Wait::Ok) break;
        const uint32_t value = io_.read(reg::kGmbus3);
        for (uint32_t b = 0; b < 4 && done + b < length; ++b) chunk[done + b] = static_cast<uint8_t>(value >> (8 * b));
      }
    } else {
      auto word = [&](uint32_t at) {
        uint32_t value = 0;
        for (uint32_t b = 0; b < 4 && at + b < length; ++b) value |= static_cast<uint32_t>(chunk[at + b]) << (8 * b);
        return value;
      };
      io_.write(reg::kGmbus3, word(0));
      io_.write(reg::kGmbus1, command);
      for (uint32_t done = 4; done < length && result == Wait::Ok; done += 4) {
        io_.write(reg::kGmbus3, word(done));
        result = wait_status(reg::kGmbusHwRdy, kWaitUs);
      }
    }
    offset += length;
    first = false;
  }
  if (result == Wait::Ok) result = wait_status(reg::kGmbusHwWaitPhase, kWaitUs);
  if (index_2byte) io_.write(reg::kGmbus5, 0);
  return result;
}

void IntelDisplayLegacyGmbus::gmbus_recover_nak() {
  // Step 4: wait for idle, clear the error and release the bus.
  (void)io_.wait(reg::kGmbus2, reg::kGmbusActive, 0, kIdleUs, kPollUs);
  io_.write(reg::kGmbus1, reg::kGmbusSwClrInt);
  io_.write(reg::kGmbus1, 0);
  io_.write(reg::kGmbus0, 0);
}

I2cResult IntelDisplayLegacyGmbus::gmbus_transfer(ArrayView<Message> messages, bool* idle_timeout) {
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    io_.write(reg::kGmbus0, static_cast<uint32_t>(pin_) | reg::kGmbusRate100KHZ);
    bool nak_on_first = false;
    Wait result = Wait::Ok;
    for (uint64_t i = 0; i < messages.size() && result == Wait::Ok;) {
      const Message& m = messages[i];
      const bool index_cycle = !m.read && m.data.size() <= 2 && i + 1 < messages.size() && messages[i + 1].address == m.address;
      if (index_cycle) {
        const bool two = m.data.size() == 2;
        const uint32_t index_bits = reg::kGmbusCycleIndex | (two ? 0u : (static_cast<uint32_t>(m.data[0]) << reg::kGmbusSlaveIndexShift));
        const uint16_t index16 = two ? static_cast<uint16_t>((m.data[0] << 8) | m.data[1]) : 0;
        result = gmbus_message(messages[i + 1], index_bits, two, index16);
        nak_on_first = i == 0;
        i += 2;
      } else {
        result = gmbus_message(m, 0, false, 0);
        nak_on_first = i == 0;
        i += 1;
      }
    }
    if (result == Wait::Nak) {
      gmbus_recover_nak();
      if (nak_on_first && attempt == 0) continue;   // a NAK on the first message is retried once
      return I2cResult::NoDevice;
    }
    if (result == Wait::Timeout) [[unlikely]] {
      io_.write(reg::kGmbus0, 0);
      return I2cResult::Timeout;
    }
    // Step 3: stop, wait for the engine to go idle, release the pin.
    io_.write(reg::kGmbus1, reg::kGmbusCycleStop | reg::kGmbusSwRdy);
    const bool idle = io_.wait(reg::kGmbus2, reg::kGmbusActive, 0, kIdleUs, kPollUs);
    io_.write(reg::kGmbus0, 0);
    if (!idle) [[unlikely]] {
      *idle_timeout = true;
      return I2cResult::Timeout;
    }
    return I2cResult::Ok;
  }
  return I2cResult::NoDevice;
}

// --- Bit-banging

void IntelDisplayLegacyGmbus::drive(bool clock, bool high) {
  const uint32_t gpio = gmbus_pin_gpio(pin_);
  const uint32_t keep = io_.read(reg::kGpio, gpio) & kPreserved;
  // Low: direction mask + out + value mask with value 0. Released: direction mask with direction in (the pull-up raises the line).
  const uint32_t clock_bits = high ? reg::kGpioClockDirMask : (reg::kGpioClockDirMask | reg::kGpioClockDirOut | reg::kGpioClockValMask);
  const uint32_t data_bits = high ? reg::kGpioDataDirMask : (reg::kGpioDataDirMask | reg::kGpioDataDirOut | reg::kGpioDataValMask);
  io_.write(reg::kGpio, keep | (clock ? clock_bits : data_bits), gpio);
}

bool IntelDisplayLegacyGmbus::line(bool clock) {
  const uint32_t value = io_.read(reg::kGpio, gmbus_pin_gpio(pin_));
  return (value & (clock ? reg::kGpioClockValIn : reg::kGpioDataValIn)) != 0;
}

bool IntelDisplayLegacyGmbus::clock_high() {
  drive(true, true);
  const uint64_t start = io_.time().now_us();
  while (!line(true)) {
    if (io_.time().now_us() - start >= kStretchUs) [[unlikely]] {
      stretched_ = true;
      return false;
    }
    io_.delay_us(1);
  }
  return true;
}

void IntelDisplayLegacyGmbus::start() {
  drive(false, true);
  (void)clock_high();
  io_.delay_us(kHalfPeriodUs);
  drive(false, false);
  io_.delay_us(kHalfPeriodUs);
  drive(true, false);
  io_.delay_us(kHalfPeriodUs);
}

void IntelDisplayLegacyGmbus::stop() {
  drive(false, false);
  io_.delay_us(kHalfPeriodUs);
  (void)clock_high();
  io_.delay_us(kHalfPeriodUs);
  drive(false, true);
  io_.delay_us(kHalfPeriodUs);
}

bool IntelDisplayLegacyGmbus::send_byte(uint8_t value) {
  for (int bit = 7; bit >= 0; --bit) {
    drive(false, (value >> bit) & 1u);
    io_.delay_us(kHalfPeriodUs);
    if (!clock_high()) [[unlikely]] return false;
    io_.delay_us(kHalfPeriodUs);
    drive(true, false);
  }
  drive(false, true);   // release the data line for the acknowledge
  io_.delay_us(kHalfPeriodUs);
  if (!clock_high()) [[unlikely]] return false;
  const bool acknowledged = !line(false);
  io_.delay_us(kHalfPeriodUs);
  drive(true, false);
  return acknowledged;
}

uint8_t IntelDisplayLegacyGmbus::receive_byte(bool acknowledge) {
  uint8_t value = 0;
  drive(false, true);
  for (int bit = 7; bit >= 0; --bit) {
    io_.delay_us(kHalfPeriodUs);
    if (!clock_high()) [[unlikely]] return 0;
    value = static_cast<uint8_t>((value << 1) | (line(false) ? 1u : 0u));
    io_.delay_us(kHalfPeriodUs);
    drive(true, false);
  }
  drive(false, !acknowledge);
  io_.delay_us(kHalfPeriodUs);
  (void)clock_high();
  io_.delay_us(kHalfPeriodUs);
  drive(true, false);
  drive(false, true);
  return value;
}

I2cResult IntelDisplayLegacyGmbus::bit_transfer(ArrayView<Message> messages) {
  stretched_ = false;
  I2cResult result = I2cResult::Ok;
  for (const Message& m : messages) {
    start();   // a repeated start between messages
    const uint8_t address = static_cast<uint8_t>((m.address << 1) | (m.read ? 1u : 0u));
    if (!send_byte(address)) {
      result = stretched_ ? I2cResult::Timeout : I2cResult::NoDevice;
      break;
    }
    if (m.read) {
      for (uint64_t i = 0; i < m.data.size() && !stretched_; ++i) m.data[i] = receive_byte(i + 1 < m.data.size());
    } else {
      bool acknowledged = true;
      for (uint64_t i = 0; i < m.data.size() && acknowledged; ++i) acknowledged = send_byte(m.data[i]);
      if (!acknowledged) {
        result = stretched_ ? I2cResult::Timeout : I2cResult::NoDevice;
        break;
      }
    }
    if (stretched_) [[unlikely]] {
      result = I2cResult::Timeout;
      break;
    }
  }
  stop();
  if (stretched_) [[unlikely]] result = I2cResult::Timeout;
  return result;
}

I2cResult IntelDisplayLegacyGmbus::read_after_register(uint8_t address, uint8_t reg, ByteView out) {
  if (!present_) [[unlikely]] return I2cResult::NoPin;
  if (out.empty() || address > 0x7F) [[unlikely]] return I2cResult::BadMessage;
  stretched_ = false;
  I2cResult result = I2cResult::Ok;
  start();
  if (!send_byte(static_cast<uint8_t>((address << 1) | 1u)) || !send_byte(reg)) [[unlikely]] {
    result = stretched_ ? I2cResult::Timeout : I2cResult::NoDevice;
  } else {
    for (uint64_t i = 0; i < out.size() && !stretched_; ++i) out[i] = receive_byte(i + 1 < out.size());
  }
  stop();
  if (stretched_) [[unlikely]] result = I2cResult::Timeout;
  return result;
}

}  // namespace hardware::intel_display_legacy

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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklGmbus.hpp"

namespace hardware::intel_display_skl {

const char* gmbus_status_name(GmbusStatus status) {
  switch (status) {
    case GmbusStatus::Ok: return "ok";
    case GmbusStatus::NoPin: return "no such GMBUS pin";
    case GmbusStatus::PowerFailed: return "GMBUS power failed";
    case GmbusStatus::Nak: return "I2C NAK";
    case GmbusStatus::TimedOut: return "GMBUS time-out";
    case GmbusStatus::BusStuck: return "I2C clock held low";
    case GmbusStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint8_t kNoGpio = 0xFF;
}  // namespace

bool IntelDisplaySklGmbus::pin_valid(uint8_t pin) const { return pin_gpio(pin) != kNoGpio; }

uint8_t IntelDisplaySklGmbus::pin_gpio(uint8_t pin) const {
  // The pin pair table of 12.16.1. On every row but Sunrise Point the GPIO register number is the pin number.
  if (info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake) return pin >= 1 && pin <= 3 ? pin : kNoGpio;
  switch (pch_) {
    case PchType::Spt: return pin >= 4 && pin <= 6 ? uint8_t(pin - 1) : kNoGpio;   // 5 DP B (GPIO 4), 4 DP C (3), 6 DP D (5)
    case PchType::Cnp: return pin >= 1 && pin <= 4 ? pin : kNoGpio;
    case PchType::Icp:
    case PchType::Mcc:
    case PchType::Tgp:
    case PchType::Adp: return (pin >= 1 && pin <= 3) || (pin >= 9 && pin <= 14) ? pin : kNoGpio;
    case PchType::Dg1: return pin >= 1 && pin <= 4 ? pin : kNoGpio;
    case PchType::Dg2: return (pin >= 1 && pin <= 4) || pin == 9 ? pin : kNoGpio;
    case PchType::Mtl:
    case PchType::Lnl: return (pin >= 1 && pin <= 5) || (pin >= 9 && pin <= 12) ? pin : kNoGpio;
    case PchType::None: return kNoGpio;
  }
  return kNoGpio;
}

bool IntelDisplaySklGmbus::gpio_mask_workaround() const {
  return (info_.version == 30 && (info_.release == 0 || info_.release == 2)) || (info_.version == 35 && info_.release == 0);
}

bool IntelDisplaySklGmbus::force_bit(uint8_t pin, bool on) {
  if (!pin_valid(pin)) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  forced_[pin] = on;
  bit_bang_[pin] = on;
  return true;
}

GmbusStatus IntelDisplaySklGmbus::transfer(uint8_t pin, ArrayView<II2cBus::Message> messages) {
  if (!pin_valid(pin)) [[unlikely]] return GmbusStatus::NoPin;
  kernel::ScopedMutex hold(mutex_);
  if (!hooks_.gmbus_power(true)) [[unlikely]] return GmbusStatus::PowerFailed;   // step 1
  gating_.gmbus_transfer(true);                                                    // step 2
  GmbusStatus status;
  if (bit_bang_[pin]) {
    status = bit_bang_transfer(pin, messages);
  } else {
    status = gmbus_transfer(pin, messages);
    if (status == GmbusStatus::TimedOut) {
      // GMBUS hung: the same transfer bit-banged, and the pin stays bit-banged while that works.
      bit_bang_[pin] = true;
      status = bit_bang_transfer(pin, messages);
    }
  }
  if (bit_bang_[pin] && !forced_[pin] && status != GmbusStatus::Ok) bit_bang_[pin] = false;
  gating_.gmbus_transfer(false);
  (void)hooks_.gmbus_power(false);
  return status;
}

GmbusStatus IntelDisplaySklGmbus::gmbus_transfer(uint8_t pin, ArrayView<II2cBus::Message> messages) {
  const uint32_t gmbus0 = kRate100Khz | pin;
  uint64_t failed = 0;
  GmbusStatus status = gmbus_messages(gmbus0, messages, &failed);
  // A NAK on the first message is retried once (passive adaptors may NAK the first probe).
  if (status == GmbusStatus::Nak && failed == 0) status = gmbus_messages(gmbus0, messages, &failed);
  return status;
}

GmbusStatus IntelDisplaySklGmbus::gmbus_messages(uint32_t gmbus0, ArrayView<II2cBus::Message> messages, uint64_t* failed) {
  r_.write32(kGmbus0, gmbus0);   // step 3
  GmbusStatus status = GmbusStatus::Ok;
  for (uint64_t i = 0; i < messages.size(); ++i) {
    *failed = i;
    const II2cBus::Message& message = messages[i];
    // Step 6: a write of 1 or 2 bytes followed by a transfer to the same address is one cycle with an index.
    const bool index = i + 1 < messages.size() && !message.read && (message.data.size() == 1 || message.data.size() == 2) &&
                       messages[i + 1].address == message.address && messages[i + 1].data.size() > 0;
    if (index) {
      uint32_t index_bits = 0, gmbus5 = 0;
      if (message.data.size() == 2) {
        gmbus5 = kTwoByteIndexEnable | uint32_t(message.data[0]) << 8 | message.data[1];
        r_.write32(kGmbus5, gmbus5);
      } else {
        index_bits = kCycleIndex | uint32_t(message.data[0]) << kIndexShift;
      }
      ++i;
      *failed = i;
      status = messages[i].read ? read(gmbus0, messages[i], index_bits, gmbus5 != 0) : write(messages[i], index_bits);
      if (gmbus5) r_.write32(kGmbus5, 0);
    } else {
      status = message.read ? read(gmbus0, message, 0, false) : write(message, 0);
    }
    if (status == GmbusStatus::Ok) status = wait(kHwWaitPhase);   // step 8
    if (status != GmbusStatus::Ok) [[unlikely]] break;
  }
  if (status == GmbusStatus::Nak) [[unlikely]] {
    recover_from_nak();
    return status;
  }
  if (status != GmbusStatus::Ok) [[unlikely]] {
    r_.write32(kGmbus0, 0);   // a hung controller: no stop cycle, the caller falls back to bit-banging
    return status;
  }
  // Step 9: the stop cycle, then idle.
  r_.write32(kGmbus1, kCycleStop | kSwReady);
  status = wait_idle();
  r_.write32(kGmbus0, 0);
  return status;
}

GmbusStatus IntelDisplaySklGmbus::read(uint32_t gmbus0, const II2cBus::Message& message, uint32_t index_bits, bool two_byte_index) {
  const uint64_t total = message.data.size();
  const uint64_t limit = burst_read() ? kBurstReadMax : max_transfer();
  uint64_t offset = 0;
  do {
    const uint64_t left = total - offset;
    const uint64_t length = left < limit ? left : limit;
    const GmbusStatus status = read_chunk(gmbus0, message.address, message.data.subview(offset, length), index_bits);
    if (status != GmbusStatus::Ok) [[unlikely]] return status;
    offset += length;
    // Only the first cycle carries the index: a further cycle continues at the slave's address pointer (an index again would read
    // the first bytes once more).
    index_bits = 0;
    if (two_byte_index && offset < total) {
      r_.write32(kGmbus5, 0);
      two_byte_index = false;
    }
  } while (offset < total);
  return GmbusStatus::Ok;
}

GmbusStatus IntelDisplaySklGmbus::read_chunk(uint32_t gmbus0, uint8_t address, ByteView data, uint32_t index_bits) {
  uint32_t length = uint32_t(data.size());
  const bool burst = length > max_transfer();
  bool extra = false;
  uint32_t size = length;
  if (burst) {
    // Step 7: the byte count override, size = len % 256 + 256; a 512-byte read takes one dummy byte more.
    if (length == 512) {
      extra = true;
      ++length;
    }
    size = length % 256 + 256;
    r_.write32(kGmbus0, gmbus0 | kByteCountOverride);
  }
  r_.write32(kGmbus1, index_bits | kCycleWait | size << kByteCountShift | uint32_t(address & 0x7F) << kAddressShift | kRead | kSwReady);
  uint32_t remaining = length, at = 0;
  while (remaining) {
    const GmbusStatus status = wait(kHwReady);
    if (status != GmbusStatus::Ok) [[unlikely]] return status;
    uint32_t value = r_.read32(kGmbus3);
    for (uint32_t k = 0; k < 4 && remaining; ++k, --remaining, value >>= 8) {
      if (extra && remaining == 1) continue;   // the dummy byte
      data[at++] = uint8_t(value);
    }
    // The override goes once the controller's own count covers the rest (it has already fetched the next word).
    if (burst && remaining == size - 4) r_.write32(kGmbus0, gmbus0);
  }
  return GmbusStatus::Ok;
}

GmbusStatus IntelDisplaySklGmbus::write(const II2cBus::Message& message, uint32_t index_bits) {
  const uint64_t total = message.data.size();
  uint64_t offset = 0;
  do {
    const uint64_t left = total - offset;
    const uint64_t length = left < max_transfer() ? left : max_transfer();
    const GmbusStatus status = write_chunk(message.address, message.data.subview(offset, length), index_bits);
    if (status != GmbusStatus::Ok) [[unlikely]] return status;
    offset += length;
  } while (offset < total);
  return GmbusStatus::Ok;
}

GmbusStatus IntelDisplaySklGmbus::write_chunk(uint8_t address, ConstByteView data, uint32_t index_bits) {
  // Step 4: the first word before the command, every further word when the controller is ready for it.
  const uint32_t length = uint32_t(data.size());
  uint32_t at = 0;
  auto next_word = [&] {
    uint32_t value = 0;
    for (uint32_t k = 0; k < 4 && at < length; ++k) value |= uint32_t(data[at++]) << (8 * k);
    return value;
  };
  r_.write32(kGmbus3, next_word());
  r_.write32(kGmbus1, index_bits | kCycleWait | length << kByteCountShift | uint32_t(address & 0x7F) << kAddressShift | kSwReady);
  while (at < length) {
    const GmbusStatus status = wait(kHwReady);
    if (status != GmbusStatus::Ok) [[unlikely]] return status;
    r_.write32(kGmbus3, next_word());
  }
  return GmbusStatus::Ok;
}

GmbusStatus IntelDisplaySklGmbus::wait(uint32_t bit) {
  // The wanted bit or a NAK: polled for 2 µs, then every 0.5 ms for up to 50 ms.
  uint32_t last = 0;
  auto ready = [&] {
    last = r_.read32(kGmbus2);
    return (last & (bit | kNak)) != 0;
  };
  const bool done = driver::IRegisterSpace::poll(time_, kFastWaitUs, 1, ready) || driver::IRegisterSpace::poll(time_, kWaitUs, kWaitIntervalUs, ready);
  if (last == kAllOnes) [[unlikely]] return GmbusStatus::DeviceNotAnswering;
  if (!done) [[unlikely]] return GmbusStatus::TimedOut;
  if (last & kNak) [[unlikely]] return GmbusStatus::Nak;
  return GmbusStatus::Ok;
}

GmbusStatus IntelDisplaySklGmbus::wait_idle() {
  uint32_t last = 0;
  if (r_.poll32(kGmbus2, kActive, 0, time_, kIdleWaitUs, kWaitIntervalUs, &last)) return GmbusStatus::Ok;
  return last == kAllOnes ? GmbusStatus::DeviceNotAnswering : GmbusStatus::TimedOut;
}

void IntelDisplaySklGmbus::recover_from_nak() {
  // Wait for idle, clear the interrupt and the error with SW_CLR_INT, then leave everything at 0.
  (void)wait_idle();
  r_.write32(kGmbus1, kSwClearInterrupt);
  r_.write32(kGmbus1, 0);
  r_.write32(kGmbus0, 0);
}

// ------------------------------------------------------------------ bit-banging GPIO(n)

namespace {

// An I2C master on the two lines of one GPIO(n) register. A line is released (input, pulled up) for 1 and driven low for 0; every
// change waits kBitDelayUs, and releasing the clock waits for a slave that stretches it, up to kBitTimeoutUs.
class BitBang {
 public:
  BitBang(driver::IRegisterSpace& r, driver::ITimeSource& time, uint32_t reg, bool all_masks) : r_(r), time_(time), reg_(reg), all_masks_(all_masks) {}

  void release_both() {
    scl_ = sda_ = true;
    apply(true, true);
  }
  [[nodiscard]] bool idle_clock() { return clock_high(); }
  [[nodiscard]] bool start() {
    set_sda(false);
    return set_scl(false);
  }
  [[nodiscard]] bool repeated_start() {
    set_sda(true);
    if (!set_scl(true)) [[unlikely]] return false;
    return start();
  }
  [[nodiscard]] bool stop() {
    set_sda(false);
    if (!set_scl(true)) [[unlikely]] return false;
    set_sda(true);
    return true;
  }
  // false: the clock stuck; *ack: the slave pulled data low in the ninth clock.
  [[nodiscard]] bool write_byte(uint8_t byte, bool* ack) {
    for (int bit = 7; bit >= 0; --bit) {
      set_sda((byte >> bit) & 1u);
      if (!set_scl(true)) [[unlikely]] return false;
      (void)set_scl(false);
    }
    set_sda(true);
    if (!set_scl(true)) [[unlikely]] return false;
    *ack = !data_high();
    (void)set_scl(false);
    return true;
  }
  [[nodiscard]] bool read_byte(bool ack, uint8_t* byte) {
    set_sda(true);
    uint8_t value = 0;
    for (int bit = 0; bit < 8; ++bit) {
      if (!set_scl(true)) [[unlikely]] return false;
      value = uint8_t(value << 1 | (data_high() ? 1u : 0u));
      (void)set_scl(false);
    }
    set_sda(!ack);
    if (!set_scl(true)) [[unlikely]] return false;
    (void)set_scl(false);
    set_sda(true);
    *byte = value;
    return true;
  }

 private:
  using G = IntelDisplaySklGmbus;
  void apply(bool clock, bool data) {
    uint32_t value = all_masks_ ? G::kAllMasks : 0u;
    if (clock || all_masks_) value |= scl_ ? G::kClockDirMask : (G::kClockDirMask | G::kClockDirOut | G::kClockValMask);
    if (data || all_masks_) value |= sda_ ? G::kDataDirMask : (G::kDataDirMask | G::kDataDirOut | G::kDataValMask);
    r_.write32(reg_, value);
  }
  void set_sda(bool high) {
    sda_ = high;
    apply(false, true);
    time_.delay_us(G::kBitDelayUs);
  }
  bool set_scl(bool high) {
    scl_ = high;
    apply(true, false);
    if (high && !clock_high()) [[unlikely]] return false;
    time_.delay_us(G::kBitDelayUs);
    return true;
  }
  bool clock_high() {
    return driver::IRegisterSpace::poll(time_, G::kBitTimeoutUs, 1, [&] { return (r_.read32(reg_) & G::kClockValIn) != 0; });
  }
  bool data_high() { return (r_.read32(reg_) & G::kDataValIn) != 0; }

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  uint32_t reg_;
  bool all_masks_;
  bool scl_ = true, sda_ = true;
};

}  // namespace

GmbusStatus IntelDisplaySklGmbus::bit_bang_transfer(uint8_t pin, ArrayView<II2cBus::Message> messages) {
  // GMBUS reset so it does not drive the pins meanwhile.
  r_.write32(kGmbus0, 0);
  r_.write32(kGmbus4, 0);
  BitBang bus(r_, time_, gpio_register(pin_gpio(pin)), gpio_mask_workaround());
  bus.release_both();
  GmbusStatus status = GmbusStatus::Ok;
  if (!bus.idle_clock()) [[unlikely]] status = GmbusStatus::BusStuck;
  for (uint64_t i = 0; i < messages.size() && status == GmbusStatus::Ok; ++i) {
    const II2cBus::Message& message = messages[i];
    if (!(i == 0 ? bus.start() : bus.repeated_start())) [[unlikely]] {
      status = GmbusStatus::BusStuck;
      break;
    }
    bool ack = false;
    if (!bus.write_byte(uint8_t((message.address & 0x7F) << 1 | (message.read ? 1 : 0)), &ack)) [[unlikely]] {
      status = GmbusStatus::BusStuck;
      break;
    }
    if (!ack) [[unlikely]] {
      status = GmbusStatus::Nak;
      break;
    }
    for (uint64_t k = 0; k < message.data.size(); ++k) {
      bool ok;
      if (message.read) {
        uint8_t byte = 0;
        ok = bus.read_byte(k + 1 < message.data.size(), &byte);   // the last byte is not acknowledged
        message.data[k] = byte;
      } else {
        ok = bus.write_byte(message.data[k], &ack);
        if (ok && !ack) [[unlikely]] {
          status = GmbusStatus::Nak;
          break;
        }
      }
      if (!ok) [[unlikely]] {
        status = GmbusStatus::BusStuck;
        break;
      }
    }
  }
  if (status != GmbusStatus::BusStuck && !bus.stop()) [[unlikely]] status = GmbusStatus::BusStuck;
  bus.release_both();
  return status;
}

}  // namespace hardware::intel_display_skl

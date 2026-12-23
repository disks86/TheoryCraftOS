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

// GMBUS, the display's hardware I2C master for DDC (EDID, SCDC, HDCP over HDMI, DP dual-mode adaptors), and the bit-banged fallback
// over the same pins (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.1).
//
//   IntelDisplaySklGmbus       the controller: GMBUS0-5 at 0xC5100 (south display base 0xC0000), pin pairs per PCH, transfers with
//                              the merged index cycle, burst reads, NAK recovery, and a switch to bit-banging GPIO(n) after a time-out
//   IntelDisplaySklGmbusBus    one pin pair as an II2cBus, so that i2c_edid reads the EDID of an HDMI or DVI connector through it
//
// One controller serves every pin, so every transfer holds the object's mutex. The waits sleep: callers must not hold a spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] GmbusStatus : uint8_t {
  Ok,
  NoPin,              // the pin pair does not exist on this PCH
  PowerFailed,        // the GMBUS power domain could not be taken (step 1)
  Nak,                // the slave did not acknowledge (GMBUS2 bit 10, or a bit-banged NAK)
  TimedOut,           // GMBUS did not answer in time; the transfer was repeated bit-banged and failed there too
  BusStuck,           // bit-banging: a slave held the clock low beyond the 2.2 ms time-out
  DeviceNotAnswering, // GMBUS2 read all-ones
};
const char* gmbus_status_name(GmbusStatus status);

// Step 1, done by the unit that owns the display power domains.
class IntelDisplaySklGmbusHooks {
 public:
  [[nodiscard]] virtual bool gmbus_power(bool on) = 0;

 protected:
  IntelDisplaySklGmbusHooks() = default;
  ~IntelDisplaySklGmbusHooks() = default;
};

class IntelDisplaySklGmbus {
 public:
  static constexpr uint32_t kGmbus0 = 0xC5100, kGmbus1 = 0xC5104, kGmbus2 = 0xC5108, kGmbus3 = 0xC510C, kGmbus4 = 0xC5110, kGmbus5 = 0xC5120;
  static constexpr uint32_t gpio_register(uint32_t gpio) { return 0xC5010u + 4u * gpio; }
  // GMBUS0
  static constexpr uint32_t kByteCountOverride = 1u << 6, kRate100Khz = 0u << 8, kRate50Khz = 1u << 8;
  // GMBUS1
  static constexpr uint32_t kSwClearInterrupt = 1u << 31, kSwReady = 1u << 30, kCycleWait = 1u << 25, kCycleIndex = 2u << 25, kCycleStop = 4u << 25;
  static constexpr uint32_t kByteCountShift = 16, kIndexShift = 8, kAddressShift = 1, kRead = 1u;
  // GMBUS2
  static constexpr uint32_t kInUse = 1u << 15, kHwWaitPhase = 1u << 14, kStallTimeout = 1u << 13, kInterrupt = 1u << 12, kHwReady = 1u << 11,
                            kNak = 1u << 10, kActive = 1u << 9;
  // GMBUS5
  static constexpr uint32_t kTwoByteIndexEnable = 1u << 31;
  // GPIO(n)
  static constexpr uint32_t kClockDirMask = 1u << 0, kClockDirOut = 1u << 1, kClockValMask = 1u << 2, kClockValOut = 1u << 3, kClockValIn = 1u << 4;
  static constexpr uint32_t kDataDirMask = 1u << 8, kDataDirOut = 1u << 9, kDataValMask = 1u << 10, kDataValOut = 1u << 11, kDataValIn = 1u << 12;
  static constexpr uint32_t kAllMasks = kClockDirMask | kClockValMask | kDataDirMask | kDataValMask;

  static constexpr uint32_t kByteCountMaxOld = 256, kByteCountMax = 511, kBurstReadMax = 767;
  static constexpr uint64_t kFastWaitUs = 2, kWaitUs = 50'000, kWaitIntervalUs = 500, kIdleWaitUs = 10'000;
  static constexpr uint64_t kBitDelayUs = 10, kBitTimeoutUs = 2'200;

  IntelDisplaySklGmbus(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, PchType pch,
                       IntelDisplaySklClockGating& gating, IntelDisplaySklGmbusHooks& hooks)
      : r_(registers), time_(time), info_(info), pch_(pch), gating_(gating), hooks_(hooks) {}

  // The pin pairs of 12.16.1 for this PCH (Broxton/Gemini Lake: their own row), and the GPIO(n) register number of a pin (0xFF: none).
  [[nodiscard]] bool pin_valid(uint8_t pin) const;
  [[nodiscard]] uint8_t pin_gpio(uint8_t pin) const;
  // The longest single GMBUS cycle (byte count field), and whether burst reads beyond it work (Kaby Lake and version 10+).
  [[nodiscard]] uint32_t max_transfer() const { return info_.version >= 9 ? kByteCountMax : kByteCountMaxOld; }
  [[nodiscard]] bool burst_read() const { return info_.version >= 10 || info_.platform == Platform::KabyLake; }
  // Wa_16025573575 (30.00, 30.02, 35.00): every GPIO(n) write keeps the four mask bits set.
  [[nodiscard]] bool gpio_mask_workaround() const;

  // The messages on pin `pin`, each after a repeated start, ending with a stop. A NAK on the first message is retried once. A time-out
  // switches the pin to bit-banging (and repeats the transfer that way) until a bit-banged transfer fails, which switches it back.
  [[nodiscard]] GmbusStatus transfer(uint8_t pin, ArrayView<II2cBus::Message> messages);
  // Bit-banging forced on (true) or left to the time-out rule (false), for buses known to misbehave with GMBUS.
  [[nodiscard]] bool force_bit(uint8_t pin, bool on);
  [[nodiscard]] bool bit_banging(uint8_t pin) const { return pin < kPins && bit_bang_[pin]; }

 private:
  static constexpr uint8_t kPins = 16;
  GmbusStatus gmbus_transfer(uint8_t pin, ArrayView<II2cBus::Message> messages);
  GmbusStatus gmbus_messages(uint32_t gmbus0, ArrayView<II2cBus::Message> messages, uint64_t* failed);
  GmbusStatus read(uint32_t gmbus0, const II2cBus::Message& message, uint32_t index_bits, bool two_byte_index);
  GmbusStatus read_chunk(uint32_t gmbus0, uint8_t address, ByteView data, uint32_t index_bits);
  GmbusStatus write(const II2cBus::Message& message, uint32_t index_bits);
  GmbusStatus write_chunk(uint8_t address, ConstByteView data, uint32_t index_bits);
  GmbusStatus wait(uint32_t bit);
  GmbusStatus wait_idle();
  void recover_from_nak();
  GmbusStatus bit_bang_transfer(uint8_t pin, ArrayView<II2cBus::Message> messages);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  PchType pch_;
  IntelDisplaySklClockGating& gating_;
  IntelDisplaySklGmbusHooks& hooks_;
  kernel::Mutex mutex_;
  bool bit_bang_[kPins] = {};
  bool forced_[kPins] = {};
};

class IntelDisplaySklGmbusBus final : public II2cBus {
 public:
  IntelDisplaySklGmbusBus(IntelDisplaySklGmbus& gmbus, uint8_t pin) : gmbus_(gmbus), pin_(pin) {}
  bool transfer(ArrayView<Message> messages) override { return gmbus_.transfer(pin_, messages) == GmbusStatus::Ok; }
  uint8_t pin() const { return pin_; }

 private:
  IntelDisplaySklGmbus& gmbus_;
  uint8_t pin_;
};

}  // namespace hardware::intel_display_skl

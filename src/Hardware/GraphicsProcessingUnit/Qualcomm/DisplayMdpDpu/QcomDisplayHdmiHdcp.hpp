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

// HDCP 1.x authentication on the Qualcomm HDMI transmitter (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.5.1; registers in the HdmiEdp
// companion, block HDMI):
//  - steps 1 to 13: the AKSV from QFPROM (20 one-bits), the software DDC, the entropy seed, the key and An waits, Bcaps, An and AKSV
//    to the receiver, Bksv (20 one-bits), the authentication interrupts, R0', the RI match and encryption; for a repeater the KSV
//    FIFO wait, Bstatus with its limits, the KSV list and V', the SHA engine fed in 64-byte blocks, the V match; then the hardware
//    DDC arbitration back and HDMI_CTRL.ENCRYPTED;
//  - the failure path (HPD off, interrupts off, deauthenticate, the DDC hardware engine idle, HDCP off, HPD on) and up to 30
//    re-authentications, also after an AUTH_FAIL interrupt on an authenticated link; HDCP off.
// Register writes marked (TZ) in the document go through IHdcpSecureWriter (a secure-monitor call taking {physical address, value}
// pairs) when the SoC's secure world offers the HDCP service, else they are plain writes.
//
// The receiver is reached through IHdcpReceiverPort; HdcpDdcPort implements it over HdmiDdc (I2C address 0x3a, a write of at most 31
// data bytes after the offset byte). Reads are tried 5 times and writes 10 times.
//
// Concurrency: the HDMI interrupt routine calls only handle_interrupt(), which acknowledges HDCP_INT_CTRL and publishes the events
// through atomics. One thread (the display path) makes every other call; authenticate() and service() sleep (seconds at most).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiDdc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

class IHdcpReceiverPort {
 public:
  // `out.size()` bytes from HDCP port offset `offset`; false on any DDC failure.
  [[nodiscard]] virtual bool hdcp_read(uint8_t offset, ArrayView<uint8_t> out) = 0;
  // `data` (1..31 bytes) to `offset`.
  [[nodiscard]] virtual bool hdcp_write(uint8_t offset, ArrayView<const uint8_t> data) = 0;

 protected:
  IHdcpReceiverPort() = default;
  ~IHdcpReceiverPort() = default;
};

class HdcpDdcPort final : public IHdcpReceiverPort {
 public:
  static constexpr uint8_t kAddress = 0x3a;   // 0x74 in 8-bit form
  static constexpr uint32_t kMaxWrite = 31, kMaxRead = HdmiDdc::kFifoIndexLimit - 3;
  explicit HdcpDdcPort(HdmiDdc& ddc) : ddc_(ddc) {}
  bool hdcp_read(uint8_t offset, ArrayView<uint8_t> out) override;
  bool hdcp_write(uint8_t offset, ArrayView<const uint8_t> data) override;

 private:
  HdmiDdc& ddc_;
};

struct HdcpSecureWrite {
  uint64_t address = 0;   // physical
  uint32_t value = 0;
};
class IHdcpSecureWriter {
 public:
  [[nodiscard]] virtual bool hdcp_secure_write(ArrayView<const HdcpSecureWrite> writes) = 0;

 protected:
  IHdcpSecureWriter() = default;
  ~IHdcpSecureWriter() = default;
};

enum class HdcpError : uint8_t {
  None,
  Unavailable,   // no QFPROM region, or the AKSV does not have 20 one-bits: HDCP cannot run on this device
  Ddc,           // the receiver did not answer over DDC after the retries
  Keys,          // KEY_STATE did not become VALID, or An was not ready
  BadBksv,       // the receiver's KSV does not have 20 one-bits
  AuthFailed,    // AUTH_FAIL, no authentication interrupt within 10 s, or RI_MATCHES clear
  Repeater,      // the KSV FIFO never became ready, a device count of 0, or MAX_DEVS / MAX_CASCADE exceeded
  Sha,           // the SHA engine did not finish a block
  VMismatch,     // V_MATCHES did not come
  Secure,        // the secure-world write failed
  GaveUp,        // 30 re-authentications failed (the last cause is last_error())
};

enum class HdcpState : uint8_t { Off, Authenticating, Authenticated, Failed };

class HdmiHdcp {
 public:
  static constexpr uint32_t kAksvLow = 0x60d8, kAksvHigh = 0x60dc;          // QFPROM offsets
  static constexpr uint32_t kEntropy0 = 0xb1ffb0ff, kEntropy1 = 0xf00dface;
  static constexpr uint32_t kPollUs = 20'000, kPollTries = 100;
  static constexpr uint32_t kKsvPollUs = 25'000;
  static constexpr uint32_t kR0WaitUs = 125'000, kAuthTimeoutUs = 10'000'000;
  static constexpr uint32_t kReadTries = 5, kWriteTries = 10, kMaxReauth = 30;
  static constexpr uint32_t kShaBlock = 64, kMaxDevices = 127;
  // HDCP port offsets.
  static constexpr uint8_t kBksv = 0x00, kRi = 0x08, kAksv = 0x10, kAn = 0x18, kV = 0x20, kBcaps = 0x40, kBstatus = 0x41, kKsvFifo = 0x43;
  static constexpr uint8_t kBcapsRepeater = 1u << 6, kBcapsFifoReady = 1u << 5;
  // Events of take_events().
  static constexpr uint32_t kEventSuccess = 1u << 0, kEventFail = 1u << 1;

  // `qfprom` may be null (no `qfprom_physical` region: HDCP unavailable); `secure` null for plain writes. `hdmi_physical` is the
  // HDMI block's physical address for the secure writes. `delivered`: the HDMI interrupt routine calls handle_interrupt().
  HdmiHdcp(driver::IRegisterSpace& hdmi, driver::IRegisterSpace* qfprom, IHdcpReceiverPort& port, driver::ITimeSource& time,
           IHdcpSecureWriter* secure, uint64_t hdmi_physical, bool delivered)
      : regs_(hdmi), qfprom_(qfprom), port_(port), time_(time), secure_(secure), physical_(hdmi_physical), delivered_(delivered) {}

  // Steps 1 to 13 with the failure path and the re-authentications. Unavailable is returned at once (nothing to retry).
  [[nodiscard]] HdcpError authenticate();
  // The owner's periodic call: an AUTH_FAIL event on an authenticated link starts the failure path and re-authentication. Returns
  // None while the link stays (or becomes again) authenticated.
  [[nodiscard]] HdcpError service();
  // HDCP off (the document's sequence).
  void off();

  bool handle_interrupt();
  uint32_t take_events() { return __atomic_exchange_n(&events_, 0u, __ATOMIC_ACQ_REL); }

  HdcpState state() const { return state_; }
  HdcpError last_error() const { return last_; }
  uint32_t reauthentications() const { return reauth_; }
  bool repeater() const { return repeater_; }
  uint32_t device_count() const { return devices_; }
  uint32_t depth() const { return depth_; }
  uint64_t aksv() const { return aksv_; }
  uint64_t bksv() const { return bksv_; }

 private:
  [[nodiscard]] HdcpError attempt();
  [[nodiscard]] HdcpError prepare();
  [[nodiscard]] HdcpError wait_keys();
  [[nodiscard]] HdcpError exchange();
  [[nodiscard]] HdcpError wait_authentication();
  [[nodiscard]] HdcpError repeater_check(uint8_t bcaps);
  [[nodiscard]] HdcpError run_with_retries(bool count_first);
  void recover();
  [[nodiscard]] bool read(uint8_t offset, ArrayView<uint8_t> out, uint32_t tries);
  [[nodiscard]] bool write(uint8_t offset, ArrayView<const uint8_t> data);
  [[nodiscard]] bool secure_write(ArrayView<const HdcpSecureWrite> writes);
  [[nodiscard]] bool poll_bits(uint32_t offset, uint32_t mask, uint32_t want, uint32_t interval_us, uint32_t tries);
  void rmw(uint32_t offset, uint32_t clear, uint32_t set) { regs_.write32(offset, (regs_.read32(offset) & ~clear) | set); }
  uint32_t acknowledge(uint32_t value);

  driver::IRegisterSpace& regs_;
  driver::IRegisterSpace* qfprom_;
  IHdcpReceiverPort& port_;
  driver::ITimeSource& time_;
  IHdcpSecureWriter* secure_;
  uint64_t physical_;
  bool delivered_;
  HdcpState state_ = HdcpState::Off;
  HdcpError last_ = HdcpError::None;
  uint32_t reauth_ = 0, devices_ = 0, depth_ = 0;
  bool repeater_ = false;
  uint64_t aksv_ = 0, bksv_ = 0;
  uint8_t ksv_list_[kMaxDevices * 5] = {};
  uint32_t events_ = 0;   // shared with the interrupt routine
};

}  // namespace hardware::qcom_display

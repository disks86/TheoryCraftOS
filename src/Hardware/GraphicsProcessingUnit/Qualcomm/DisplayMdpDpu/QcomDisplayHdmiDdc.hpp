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

// The hot-plug block and the DDC (I2C) engine of the Qualcomm HDMI transmitter (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.8 steps 1
// to 3 and 13.3; registers in DisplayMdpDpu.HdmiEdpRegisters.md, block HDMI):
//  - HdmiHpd: the HPD supplies and clocks, USEC_REFTIMER, the PHY software reset with its polarity bits, the hot-plug interrupt
//    armed for the next transition, HPD_CTRL; the interrupt routine acknowledges and re-arms for the opposite transition;
//  - HdmiDdc: the DDC engine set-up, the pending-interrupt clear, transfers of up to four I2C transactions with the FIFO index
//    bookkeeping, the SW_DONE wait (250 ms) and the NACK check, the read-back; the EDID read over E-DDC (address 0x50, segment
//    pointer 0x30 for blocks 2 and up).
//
// Concurrency: one thread owns each object (the display path or the connector thread) and makes the calls, which sleep. The HDMI
// interrupt routine calls only handle_interrupt() of each; it touches the registers it acknowledges and publishes what it saw
// through atomics (HPD events, the DDC done flag). The owner reads them with take_events() / the DDC wait.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

enum class HdmiError : uint8_t {
  None,
  BadArgument,   // no transactions, more than four, an empty read, or more bytes than the DDC FIFO index reaches
  Resource,      // a supply or clock of the HPD side failed
  Timeout,       // SW_DONE did not come within 250 ms, or the pending DDC interrupt did not clear
  Nack,          // the device did not acknowledge (DDC_SW_STATUS NACKn)
};

// The HPD clock set of the HDMI generation (DisplayMdpDpu.md 4.3).
enum class HdmiFamily : uint8_t { Msm8960, Msm8x74 };

class HdmiHpd {
 public:
  static constexpr uint32_t kUsecReftimer = 0x0001001b;   // enable (bit 16), 27 reference cycles per microsecond
  static constexpr uint32_t kPhyResetUs = 100'000;
  static constexpr uint32_t kHpdTimeout = 0x1fff;
  // HPD events of take_events().
  static constexpr uint32_t kEventConnect = 1u << 0, kEventDisconnect = 1u << 1;

  HdmiHpd(driver::IRegisterSpace& hdmi, driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device,
          HdmiFamily family)
      : regs_(hdmi), time_(time), resources_(resources), device_(device), family_(family) {}

  // 7.8 steps 1 and 2. On failure the resources taken are released again.
  [[nodiscard]] HdmiError enable();
  // HPD_CTRL and HPD_INT_CTRL cleared, then the clocks and supplies off.
  void disable();
  bool enabled() const { return enabled_; }

  // HPD_INT_STATUS.CABLE_DETECTED.
  bool connected() { return (regs_.read32(kHpdIntStatusOffset) & kCableDetected) != 0; }

  // Interrupt routine: when the hot-plug interrupt is enabled and pending, acknowledge it, re-arm for the opposite transition, record
  // the event and return true.
  bool handle_interrupt();
  uint32_t take_events() { return __atomic_exchange_n(&events_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t interrupt_count() const { return __atomic_load_n(&interrupts_, __ATOMIC_ACQUIRE); }

 private:
  static constexpr uint32_t kHpdIntStatusOffset = 0x250, kCableDetected = 0x2;
  void phy_reset();

  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  HdmiFamily family_;
  bool enabled_ = false;
  uint32_t supplies_on_ = 0, clocks_on_ = 0;
  uint32_t events_ = 0, interrupts_ = 0;
};

// One I2C message of a DDC transfer: `data` is written (write) or filled (read).
struct DdcMessage {
  uint8_t address = 0;    // 7-bit I2C address
  bool read = false;
  ArrayView<uint8_t> data;
};

struct DdcResult {
  HdmiError error = HdmiError::None;
  uint32_t nacked = 0;    // with Nack: the transaction that was not acknowledged
};

class HdmiDdc {
 public:
  static constexpr uint32_t kMaxTransactions = 4;
  static constexpr uint32_t kFifoIndexLimit = 256;     // DDC_DATA INDEX is 8 bits
  static constexpr uint32_t kDoneTimeoutUs = 250'000;
  static constexpr uint32_t kPollUs = 1'000;
  static constexpr uint32_t kClearRetries = 0xffff;
  static constexpr uint8_t kEdidAddress = 0x50, kSegmentAddress = 0x30;
  static constexpr uint32_t kEdidBlockBytes = 128;

  // `delivered`: the HDMI interrupt routine calls handle_interrupt(); otherwise the wait polls DDC_INT_CTRL.
  HdmiDdc(driver::IRegisterSpace& hdmi, driver::ITimeSource& time, bool delivered) : regs_(hdmi), time_(time), delivered_(delivered) {}

  // 13.3 step 1 (also done at the start of every transfer, as the engine may have been reset with the PHY).
  void init();
  // 13.3 steps 2 to 5.
  [[nodiscard]] DdcResult transfer(ArrayView<const DdcMessage> messages);
  // EDID block `block` (0..255) into `out` (128 bytes).
  [[nodiscard]] DdcResult read_edid_block(uint32_t block, ArrayView<uint8_t> out);
  // Block 0 and its extensions (byte 126), as many as `out` holds whole blocks for; `*blocks` gets the count read. A failure after
  // block 0 keeps the blocks read so far (`*blocks`) and returns the error.
  [[nodiscard]] DdcResult read_edid(ArrayView<uint8_t> out, uint32_t* blocks);

  // Interrupt routine: SW_DONE pending and enabled: acknowledge, record, return true.
  bool handle_interrupt();

 private:
  [[nodiscard]] bool clear_pending();
  [[nodiscard]] bool wait_done();
  bool done_in_hardware();

  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  bool delivered_;
  uint32_t done_ = 0;
};

}  // namespace hardware::qcom_display

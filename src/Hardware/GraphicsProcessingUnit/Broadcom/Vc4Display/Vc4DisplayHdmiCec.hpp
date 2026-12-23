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

// The CEC engine of one VC4/VC5/VC6 HDMI controller (docs/Hardware/Broadcom/Vc4Display.md section 12.10, section 14): enable and disable with the
// bit-timing counts (40 kHz ticks), the logical address, transmitting a message of up to 16 bytes, and the interrupt paths: BCM2835 shares the HDMI
// line and tells CEC by HDMI_CEC_CPU_STATUS bit 6; BCM2711/2712 raise `cec-rx` and `cec-tx` through `aon_intr` (Vc4DisplayL2Intc).
//
// The interrupt routines only read the registers, store the result and re-arm the hardware: a received message goes into a small ring and a finished
// transmission into a result slot, both taken later by the display device's deferred work (the CEC framework side). They neither sleep nor allocate.
//
// Not synchronized: the display device holds its interrupt-masking lock around every call, its interrupt routine included (Vc4DisplayHvs.hpp design).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiRegs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_display {

class HdmiEncoder;

inline constexpr uint32_t kCecMaxMessageBytes = 16;
inline constexpr uint8_t kCecUnregistered = 15;
inline constexpr uint32_t kCecReceiveRing = 8;
// The hardware sends each message twice at most (one retry of its own): a failure is two NACKs.
inline constexpr uint8_t kCecHardwareAttempts = 2;

struct CecMessage {
  uint8_t bytes[kCecMaxMessageBytes] = {};
  uint8_t length = 0;
  ConstByteView view() const { return ConstByteView(bytes, length); }
};

enum class CecStatus : uint8_t {
  Ok,
  NotEnabled,      // the adapter is off
  PowerFailed,     // the controller could not be resumed
  BadLength,       // 0 or more than 16 bytes
  BadAddress,      // a logical address above 15
  Busy,            // a transmission is in flight
};
const char* cec_status_name(CecStatus status);

enum class CecTransmitResult : uint8_t { None, Ok, Nack };
struct CecTransmitDone {
  CecTransmitResult result = CecTransmitResult::None;
  uint8_t nacks = 0;   // 0 for Ok, 2 for a NACK (both of the hardware's attempts)
};

// 12.10 bit-timing values (25 us ticks).
struct CecTiming {
  uint32_t cntrl2, cntrl3, cntrl4;
  uint32_t cntrl5_counts;   // CNT_TO_4700_US and CNT_TO_4500_US
};
CecTiming cec_timing();

class HdmiCec {
 public:
  explicit HdmiCec(HdmiEncoder& encoder);
  ~HdmiCec();
  HdmiCec(const HdmiCec&) = delete;
  HdmiCec& operator=(const HdmiCec&) = delete;

  // Enable holds a runtime reference on the controller (section 15) until disable.
  [[nodiscard]] CecStatus enable();
  void disable();
  bool enabled() const { return enabled_; }

  // CEC_CNTRL_1.ADDR (15 = unregistered).
  [[nodiscard]] CecStatus set_logical_address(uint8_t address);
  // Starts sending `message` (1..16 bytes; the hardware retries once by itself). The result arrives through the TX interrupt.
  [[nodiscard]] CecStatus transmit(ConstByteView message);
  bool transmitting() const { return transmitting_; }

  // --- interrupt routines
  // BCM2835: the shared HDMI line. Returns false (nothing touched) when HDMI_CEC_CPU_STATUS bit 6 is clear: the interrupt was not CEC's.
  bool interrupt_bcm2835();
  // BCM2711/2712: the `cec-rx` and `cec-tx` lines.
  void interrupt_rx();
  void interrupt_tx();

  // --- what the interrupts left (deferred work)
  // The oldest received message; false when none is waiting.
  [[nodiscard]] bool take_received(CecMessage& out);
  uint32_t received_waiting() const { return rx_count_; }
  // Messages lost because the ring was full.
  uint32_t receive_overruns() const { return rx_overruns_; }
  // The result of the last transmission once (None afterwards, and while one is in flight).
  CecTransmitDone take_transmit_done();

 private:
  void receive();
  void transmit_done();

  HdmiEncoder& encoder_;
  bool enabled_ = false;
  bool transmitting_ = false;
  CecTransmitDone done_;
  CecMessage ring_[kCecReceiveRing];
  uint32_t rx_head_ = 0, rx_count_ = 0, rx_overruns_ = 0;
};

}  // namespace hardware::vc4_display

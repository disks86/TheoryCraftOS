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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiCec.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmi.hpp"

namespace hardware::vc4_display {

namespace {

using R = HdmiRegister;
constexpr R kTxData[4] = {R::CecTxData1, R::CecTxData2, R::CecTxData3, R::CecTxData4};
constexpr R kRxData[4] = {R::CecRxData1, R::CecRxData2, R::CecRxData3, R::CecRxData4};

}  // namespace

const char* cec_status_name(CecStatus status) {
  switch (status) {
    case CecStatus::Ok: return "ok";
    case CecStatus::NotEnabled: return "CEC not enabled";
    case CecStatus::PowerFailed: return "controller could not be powered";
    case CecStatus::BadLength: return "message length not 1..16";
    case CecStatus::BadAddress: return "logical address above 15";
    case CecStatus::Busy: return "a transmission is in flight";
  }
  return "?";
}

CecTiming cec_timing() {
  using namespace reg;
  CecTiming t;
  t.cntrl2 = kVc4HdmiCecCntTo1500Us.place(60) | kVc4HdmiCecCntTo1300Us.place(52) | kVc4HdmiCecCntTo800Us.place(32) |
             kVc4HdmiCecCntTo600Us.place(24) | kVc4HdmiCecCntTo400Us.place(16);
  t.cntrl3 = kVc4HdmiCecCntTo2750Us.place(110) | kVc4HdmiCecCntTo2400Us.place(96) | kVc4HdmiCecCntTo2050Us.place(82) |
             kVc4HdmiCecCntTo1700Us.place(68);
  t.cntrl4 = kVc4HdmiCecCntTo4300Us.place(172) | kVc4HdmiCecCntTo3900Us.place(156) | kVc4HdmiCecCntTo3600Us.place(144) |
             kVc4HdmiCecCntTo3500Us.place(140);
  t.cntrl5_counts = kVc4HdmiCecCntTo4700Us.place(188) | kVc4HdmiCecCntTo4500Us.place(180);
  return t;
}

HdmiCec::HdmiCec(HdmiEncoder& encoder) : encoder_(encoder) {}

HdmiCec::~HdmiCec() {
  if (enabled_) disable();
}

CecStatus HdmiCec::enable() {
  if (enabled_) return CecStatus::Ok;
  if (encoder_.runtime_get() != HdmiStatus::Ok) [[unlikely]] return CecStatus::PowerFailed;
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  const CecTiming timing = cec_timing();
  // 1: both engines held in reset while the two long counts change, then released.
  uint32_t cntrl5 = regs.read(R::CecCntrl5);
  cntrl5 &= ~(kVc4HdmiCecTxSwReset | kVc4HdmiCecRxSwReset | kVc4HdmiCecCntTo4700Us.mask() | kVc4HdmiCecCntTo4500Us.mask());
  cntrl5 |= timing.cntrl5_counts;
  regs.write(R::CecCntrl5, cntrl5 | kVc4HdmiCecTxSwReset | kVc4HdmiCecRxSwReset);
  regs.write(R::CecCntrl5, cntrl5);
  // 2 .. 4
  regs.write(R::CecCntrl2, timing.cntrl2);
  regs.write(R::CecCntrl3, timing.cntrl3);
  regs.write(R::CecCntrl4, timing.cntrl4);
  // 5: BCM2835 unmasks its CEC interrupt; BCM2711/2712 have lines of their own.
  if (encoder_.variant() == HdmiVariant::Bcm2835) regs.write(R::CecCpuMaskClear, kVc4HdmiCpuCec);
  enabled_ = true;
  transmitting_ = false;
  done_ = CecTransmitDone{};
  return CecStatus::Ok;
}

void HdmiCec::disable() {
  if (!enabled_) return;
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  if (encoder_.variant() == HdmiVariant::Bcm2835) regs.write(R::CecCpuMaskSet, kVc4HdmiCpuCec);
  regs.set_bits(R::CecCntrl5, kVc4HdmiCecTxSwReset | kVc4HdmiCecRxSwReset);
  enabled_ = false;
  transmitting_ = false;   // the reset ends a transmission in flight; no result will come
  encoder_.runtime_put();
}

CecStatus HdmiCec::set_logical_address(uint8_t address) {
  if (address > kCecUnregistered) [[unlikely]] return CecStatus::BadAddress;
  if (!enabled_) [[unlikely]] return CecStatus::NotEnabled;
  encoder_.set_cec_address(address);
  return CecStatus::Ok;
}

CecStatus HdmiCec::transmit(ConstByteView message) {
  if (!enabled_) [[unlikely]] return CecStatus::NotEnabled;
  if (message.empty() || message.size() > kCecMaxMessageBytes) [[unlikely]] return CecStatus::BadLength;
  if (transmitting_) [[unlikely]] return CecStatus::Busy;
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  // 1: the words that carry the message, little endian.
  const uint32_t length = static_cast<uint32_t>(message.size());
  for (uint32_t word = 0; word * 4 < length; ++word) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4 && word * 4 + i < length; ++i) value |= uint32_t{message[word * 4 + i]} << (8 * i);
    regs.write(kTxData[word], value);
  }
  // 2: START_XMIT_BEGIN low, then the length with START_XMIT_BEGIN high.
  regs.clear_bits(R::CecCntrl1, kVc4HdmiCecStartXmitBegin);
  (void)regs.update(R::CecCntrl1, kVc4HdmiCecMessageLength.mask() | kVc4HdmiCecStartXmitBegin,
                    kVc4HdmiCecMessageLength.place(length - 1) | kVc4HdmiCecStartXmitBegin);
  transmitting_ = true;
  done_ = CecTransmitDone{};
  return CecStatus::Ok;
}

void HdmiCec::receive() {
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  const uint32_t cntrl1 = regs.read(R::CecCntrl1);
  CecMessage message;
  message.length = static_cast<uint8_t>(kVc4HdmiCecRecWrdCnt.take(cntrl1) + 1);   // 1..16
  for (uint32_t word = 0; word * 4 < message.length; ++word) {
    const uint32_t value = regs.read(kRxData[word]);
    for (uint32_t i = 0; i < 4 && word * 4 + i < message.length; ++i) message.bytes[word * 4 + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  // Re-arm reception: pulse CLEAR_RECEIVE_OFF.
  regs.write(R::CecCntrl1, cntrl1 | kVc4HdmiCecClearReceiveOff);
  regs.write(R::CecCntrl1, cntrl1 & ~kVc4HdmiCecClearReceiveOff);
  if (rx_count_ == kCecReceiveRing) [[unlikely]] {
    ++rx_overruns_;
    return;
  }
  ring_[(rx_head_ + rx_count_) % kCecReceiveRing] = message;
  ++rx_count_;
}

void HdmiCec::transmit_done() {
  using namespace reg;
  HdmiRegs& regs = encoder_.regs();
  const uint32_t cntrl1 = regs.read(R::CecCntrl1);
  const bool good = (cntrl1 & kVc4HdmiCecTxStatusGood) != 0;
  regs.write(R::CecCntrl1, cntrl1 & ~kVc4HdmiCecStartXmitBegin);
  if (!transmitting_) [[unlikely]] return;   // a TX interrupt with nothing sent: acknowledged, no result
  transmitting_ = false;
  done_.result = good ? CecTransmitResult::Ok : CecTransmitResult::Nack;
  done_.nacks = good ? 0 : kCecHardwareAttempts;
}

bool HdmiCec::interrupt_bcm2835() {
  using namespace reg;
  // A suspended BCM2835 controller stalls the bus on any access (section 15): it cannot have raised the line then.
  if (encoder_.runtime_references() == 0) [[unlikely]] return false;
  HdmiRegs& regs = encoder_.regs();
  if (!(regs.read(R::CecCpuStatus) & kVc4HdmiCpuCec)) return false;
  if (regs.read(R::CecCntrl5) & kVc4HdmiCecRxCecInt) receive();
  else transmit_done();
  regs.write(R::CecCpuClear, kVc4HdmiCpuCec);
  return true;
}

void HdmiCec::interrupt_rx() {
  if (encoder_.runtime_references() == 0) [[unlikely]] return;
  receive();
}

void HdmiCec::interrupt_tx() {
  if (encoder_.runtime_references() == 0) [[unlikely]] return;
  transmit_done();
}

bool HdmiCec::take_received(CecMessage& out) {
  if (rx_count_ == 0) return false;
  out = ring_[rx_head_];
  rx_head_ = (rx_head_ + 1) % kCecReceiveRing;
  --rx_count_;
  return true;
}

CecTransmitDone HdmiCec::take_transmit_done() {
  const CecTransmitDone done = done_;
  done_ = CecTransmitDone{};
  return done;
}

}  // namespace hardware::vc4_display

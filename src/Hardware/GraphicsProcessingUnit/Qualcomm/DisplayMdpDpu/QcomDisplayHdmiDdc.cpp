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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiDdc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"

namespace hardware::qcom_display {

namespace {

namespace r = hdmi_reg::hdmi;
using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;

static_assert(r::kHpdIntStatus == 0x250 && r::kHpdIntStatusCableDetected == 0x2);

constexpr StringView kClocks8960[] = {"core", "master_iface", "slave_iface"};
constexpr StringView kClocks8x74[] = {"iface", "core", "mdp_core", "alt_iface"};

bool is_hpd_clock(HdmiFamily family, StringView name) {
  const ArrayView<const StringView> names =
      family == HdmiFamily::Msm8960 ? ArrayView<const StringView>(kClocks8960) : ArrayView<const StringView>(kClocks8x74);
  for (StringView n : names)
    if (n.equals(name)) return true;
  return false;
}

constexpr uint32_t kNack[4] = {r::kDdcSwStatusNack0, r::kDdcSwStatusNack1, r::kDdcSwStatusNack2, r::kDdcSwStatusNack3};

uint32_t ddc_byte(uint8_t value) { return (uint32_t{value} << r::kDdcDataDataShift) & r::kDdcDataDataMask; }
uint32_t ddc_index(uint32_t index) { return (index << r::kDdcDataIndexShift) & r::kDdcDataIndexMask; }

}  // namespace

// --- HPD (7.8 steps 1 and 2, 13.3 "Hot plug")

HdmiError HdmiHpd::enable() {
  if (enabled_) return HdmiError::None;
  // The HPD supplies (whatever the SoC's device tree lists) and the HPD clocks of the family, through the shared PHY helper's masks.
  supplies_on_ = clocks_on_ = 0;
  const ArrayView<const PlatformReference> refs = device_.reference_view();
  for (uint32_t i = 0; i < refs.size(); ++i) {
    if (refs[i].kind != PlatformReferenceKind::Supply) continue;
    const ResourceStatus s = resources_.supply_enable(device_, refs[i].name);
    if (s == ResourceStatus::Unsupported) continue;
    if (s != ResourceStatus::Ok) [[unlikely]] {
      disable();
      return HdmiError::Resource;
    }
    supplies_on_ |= 1u << i;
  }
  for (uint32_t i = 0; i < refs.size(); ++i) {
    if (refs[i].kind != PlatformReferenceKind::Clock || !is_hpd_clock(family_, refs[i].name)) continue;
    if (resources_.clock_enable(device_, refs[i].name) != ResourceStatus::Ok) [[unlikely]] {
      disable();
      return HdmiError::Resource;
    }
    clocks_on_ |= 1u << i;
  }
  regs_.write32(r::kUsecReftimer, kUsecReftimer);
  phy_reset();
  regs_.write32(r::kHpdIntCtrl, r::kHpdIntCtrlIntConnect | r::kHpdIntCtrlIntEn);
  const uint32_t ctrl = (regs_.read32(r::kHpdCtrl) & ~(r::kHpdCtrlEnable | r::kHpdCtrlTimeoutMask)) | (kHpdTimeout << r::kHpdCtrlTimeoutShift);
  regs_.write32(r::kHpdCtrl, ctrl);
  regs_.write32(r::kHpdCtrl, ctrl | r::kHpdCtrlEnable);
  enabled_ = true;
  return HdmiError::None;
}

// Assert SW_RESET and SW_RESET_PLL (a *_LOW bit means the reset is active low), wait 100 ms, release both.
void HdmiHpd::phy_reset() {
  const uint32_t polarity = regs_.read32(r::kPhyCtrl);
  const bool low = (polarity & r::kPhyCtrlSwResetLow) != 0, pll_low = (polarity & r::kPhyCtrlSwResetPllLow) != 0;
  regs_.update32(r::kPhyCtrl, r::kPhyCtrlSwReset, low ? 0 : r::kPhyCtrlSwReset);
  regs_.update32(r::kPhyCtrl, r::kPhyCtrlSwResetPll, pll_low ? 0 : r::kPhyCtrlSwResetPll);
  time_.delay_us(kPhyResetUs);
  regs_.update32(r::kPhyCtrl, r::kPhyCtrlSwReset, low ? r::kPhyCtrlSwReset : 0);
  regs_.update32(r::kPhyCtrl, r::kPhyCtrlSwResetPll, pll_low ? r::kPhyCtrlSwResetPll : 0);
}

void HdmiHpd::disable() {
  if (enabled_) {
    regs_.write32(r::kHpdCtrl, 0);
    regs_.write32(r::kHpdIntCtrl, 0);
  }
  dp_phy_resources_off(resources_, device_, false, &supplies_on_, &clocks_on_);
  enabled_ = false;
}

bool HdmiHpd::handle_interrupt() {
  const uint32_t status = regs_.read32(r::kHpdIntStatus);
  const uint32_t ctrl = regs_.read32(r::kHpdIntCtrl);
  if (!(ctrl & r::kHpdIntCtrlIntEn) || !(status & r::kHpdIntStatusInt)) return false;
  const bool detected = (status & r::kHpdIntStatusCableDetected) != 0;
  regs_.write32(r::kHpdIntCtrl, ctrl | r::kHpdIntCtrlIntAck);
  // Detect the opposite transition next: a connect when nothing is plugged in, a disconnect otherwise.
  regs_.write32(r::kHpdIntCtrl, r::kHpdIntCtrlIntEn | (detected ? 0u : r::kHpdIntCtrlIntConnect));
  __atomic_fetch_or(&events_, detected ? kEventConnect : kEventDisconnect, __ATOMIC_ACQ_REL);
  __atomic_fetch_add(&interrupts_, 1u, __ATOMIC_ACQ_REL);
  return true;
}

// --- DDC (13.3)

void HdmiDdc::init() {
  regs_.write32(r::kDdcCtrl, r::kDdcCtrlSwStatusReset);
  regs_.write32(r::kDdcCtrl, r::kDdcCtrlSoftReset);
  regs_.write32(r::kDdcCtrl, 0);
  regs_.write32(r::kDdcSpeed, (2u << r::kDdcSpeedThresholdShift) | (10u << r::kDdcSpeedPrescaleShift));
  regs_.write32(r::kDdcSetup, 0xffu << r::kDdcSetupTimeoutShift);
  regs_.write32(r::kDdcRef, r::kDdcRefReftimerEnable | (27u << r::kDdcRefReftimerShift));
}

bool HdmiDdc::clear_pending() {
  for (uint32_t i = 0; i < kClearRetries; ++i) {
    regs_.write32(r::kDdcIntCtrl, r::kDdcIntCtrlSwDoneAck | r::kDdcIntCtrlSwDoneMask);
    if (!(regs_.read32(r::kDdcIntCtrl) & r::kDdcIntCtrlSwDoneInt)) {
      __atomic_store_n(&done_, 0u, __ATOMIC_RELEASE);
      return true;
    }
  }
  return false;
}

bool HdmiDdc::done_in_hardware() {
  const uint32_t ctrl = regs_.read32(r::kDdcIntCtrl);
  if (!(ctrl & r::kDdcIntCtrlSwDoneMask) || !(ctrl & r::kDdcIntCtrlSwDoneInt)) return false;
  regs_.write32(r::kDdcIntCtrl, r::kDdcIntCtrlSwDoneAck);
  return true;
}

bool HdmiDdc::handle_interrupt() {
  if (!done_in_hardware()) return false;
  __atomic_store_n(&done_, 1u, __ATOMIC_RELEASE);
  return true;
}

bool HdmiDdc::wait_done() {
  return driver::IRegisterSpace::poll(time_, kDoneTimeoutUs, kPollUs, [&] {
    return delivered_ ? __atomic_exchange_n(&done_, 0u, __ATOMIC_ACQ_REL) != 0 : done_in_hardware();
  });
}

DdcResult HdmiDdc::transfer(ArrayView<const DdcMessage> messages) {
  if (messages.empty() || messages.size() > kMaxTransactions) [[unlikely]] return {HdmiError::BadArgument, 0};
  uint32_t total = 0;
  for (const DdcMessage& m : messages) {
    if (m.data.empty() || m.data.size() > kFifoIndexLimit - 1) [[unlikely]] return {HdmiError::BadArgument, 0};
    const uint32_t need = 1 + static_cast<uint32_t>(m.data.size());   // the address byte and the data
    if (need > kFifoIndexLimit - total) [[unlikely]] return {HdmiError::BadArgument, 0};
    total += need;
  }
  init();
  if (!clear_pending()) [[unlikely]] return {HdmiError::Timeout, 0};

  // Step 3: the bytes into the FIFO (address byte first), then the transaction registers.
  uint32_t index = 0, starts[kMaxTransactions] = {};
  const uint32_t count = static_cast<uint32_t>(messages.size());
  for (uint32_t i = 0; i < count; ++i) {
    const DdcMessage& m = messages[i];
    uint32_t word = ddc_byte(static_cast<uint8_t>((m.address << 1) | (m.read ? 1u : 0u)));
    if (i == 0) word |= ddc_index(0) | r::kDdcDataIndexWrite;
    regs_.write32(r::kDdcData, word);
    ++index;
    starts[i] = index;
    if (m.read) {
      index += static_cast<uint32_t>(m.data.size());
    } else {
      for (uint8_t byte : m.data) {
        regs_.write32(r::kDdcData, ddc_byte(byte));
        ++index;
      }
    }
    uint32_t transaction = ((static_cast<uint32_t>(m.data.size()) << r::kI2cTransactionRegCntShift) & r::kI2cTransactionRegCntMask) |
                           (m.read ? r::kI2cTransactionRegRw : 0u);
    if (i == 0) transaction |= r::kI2cTransactionRegStart;
    if (i == count - 1) transaction |= r::kI2cTransactionRegStop;
    regs_.write32(r::kI2cTransactionReg + i * r::kI2cTransactionStride, transaction);
  }
  // Step 4.
  regs_.write32(r::kDdcCtrl, (((count - 1) << r::kDdcCtrlTransactionCntShift) & r::kDdcCtrlTransactionCntMask) | r::kDdcCtrlGo);
  if (!wait_done()) [[unlikely]] return {HdmiError::Timeout, 0};
  const uint32_t status = regs_.read32(r::kDdcSwStatus);
  for (uint32_t i = 0; i < count; ++i) {
    if (status & kNack[i]) [[unlikely]] return {HdmiError::Nack, i};
    // Step 5: the read data of a read transaction.
    const DdcMessage& m = messages[i];
    if (!m.read) continue;
    regs_.write32(r::kDdcData, ddc_index(starts[i]) | r::kDdcDataIndexWrite | r::kDdcDataDataRw);
    (void)regs_.read32(r::kDdcData);   // the dummy read: the first read after an index write gives no FIFO data
    for (uint8_t& byte : m.data) byte = static_cast<uint8_t>((regs_.read32(r::kDdcData) & r::kDdcDataDataMask) >> r::kDdcDataDataShift);
  }
  return {};
}

DdcResult HdmiDdc::read_edid_block(uint32_t block, ArrayView<uint8_t> out) {
  if (block > 255 || out.size() != kEdidBlockBytes) [[unlikely]] return {HdmiError::BadArgument, 0};
  uint8_t segment = static_cast<uint8_t>(block / 2), offset = static_cast<uint8_t>((block % 2) * kEdidBlockBytes);
  DdcMessage messages[3];
  uint32_t n = 0;
  if (segment != 0) messages[n++] = DdcMessage{kSegmentAddress, false, ArrayView<uint8_t>(&segment, 1)};
  messages[n++] = DdcMessage{kEdidAddress, false, ArrayView<uint8_t>(&offset, 1)};
  messages[n++] = DdcMessage{kEdidAddress, true, out};
  return transfer(ArrayView<const DdcMessage>(messages, n));
}

DdcResult HdmiDdc::read_edid(ArrayView<uint8_t> out, uint32_t* blocks) {
  *blocks = 0;
  if (out.size() < kEdidBlockBytes) [[unlikely]] return {HdmiError::BadArgument, 0};
  if (const DdcResult r0 = read_edid_block(0, out.first(kEdidBlockBytes)); r0.error != HdmiError::None) [[unlikely]] return r0;
  *blocks = 1;
  const uint32_t wanted = 1 + uint32_t{out[126]};
  const uint32_t room = static_cast<uint32_t>(out.size() / kEdidBlockBytes);
  const uint32_t total = wanted < room ? wanted : room;
  for (uint32_t b = 1; b < total; ++b) {
    const DdcResult rb = read_edid_block(b, out.subview(uint64_t{b} * kEdidBlockBytes, kEdidBlockBytes));
    if (rb.error != HdmiError::None) [[unlikely]] return rb;
    *blocks = b + 1;
  }
  return {};
}

}  // namespace hardware::qcom_display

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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {
namespace {

namespace r = hdmi_reg::hdmi;

constexpr uint32_t kIntStatusBits = r::kHdcpIntCtrlAuthSuccessInt | r::kHdcpIntCtrlAuthFailInt;
constexpr uint32_t kIntMaskBits = r::kHdcpIntCtrlAuthSuccessMask | r::kHdcpIntCtrlAuthFailMask | r::kHdcpIntCtrlAuthXferReqMask |
                                  r::kHdcpIntCtrlAuthXferDoneMask;
constexpr uint32_t kIntArm = r::kHdcpIntCtrlAuthSuccessAck | r::kHdcpIntCtrlAuthSuccessMask | r::kHdcpIntCtrlAuthFailAck |
                             r::kHdcpIntCtrlAuthFailMask | r::kHdcpIntCtrlAuthFailInfoAck;
constexpr uint32_t kKeyValid = hdmi_reg::hdmi_hdcp_key_state::kHdcpKeysStateValid;
static_assert(r::kHdcpIntCtrl == 0x118 && r::kHdcpLink0Status == 0x11c && r::kHdcpShaCtrl == 0x23c && r::kHdcpShaData == 0x244);
static_assert(r::kHdcpLink0StatusKeyStateShift == 28 && r::kHdcpLink0StatusRiMatches == 1u << 12 && r::kHdcpLink0StatusVMatches == 1u << 20);

constexpr uint32_t ones(uint64_t v) { return static_cast<uint32_t>(__builtin_popcountll(v)); }
constexpr uint32_t le32(const uint8_t* b) { return uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24; }

}  // namespace

bool HdcpDdcPort::hdcp_read(uint8_t offset, ArrayView<uint8_t> out) {
  if (out.empty() || out.size() > kMaxRead) [[unlikely]] return false;
  uint8_t at = offset;
  const DdcMessage messages[2] = {{kAddress, false, ArrayView<uint8_t>(&at, 1)}, {kAddress, true, out}};
  return ddc_.transfer(ArrayView<const DdcMessage>(messages, 2)).error == HdmiError::None;
}

bool HdcpDdcPort::hdcp_write(uint8_t offset, ArrayView<const uint8_t> data) {
  if (data.empty() || data.size() > kMaxWrite) [[unlikely]] return false;
  uint8_t buffer[1 + kMaxWrite] = {offset};
  for (uint64_t i = 0; i < data.size(); ++i) buffer[1 + i] = data[i];
  const DdcMessage message{kAddress, false, ArrayView<uint8_t>(buffer, 1 + data.size())};
  return ddc_.transfer(ArrayView<const DdcMessage>(&message, 1)).error == HdmiError::None;
}

bool HdmiHdcp::read(uint8_t offset, ArrayView<uint8_t> out, uint32_t tries) {
  for (uint32_t i = 0; i < tries; ++i)
    if (port_.hdcp_read(offset, out)) return true;
  return false;
}

bool HdmiHdcp::write(uint8_t offset, ArrayView<const uint8_t> data) {
  for (uint32_t i = 0; i < kWriteTries; ++i)
    if (port_.hdcp_write(offset, data)) return true;
  return false;
}

bool HdmiHdcp::secure_write(ArrayView<const HdcpSecureWrite> writes) {
  if (secure_ != nullptr) return secure_->hdcp_secure_write(writes);
  for (const HdcpSecureWrite& w : writes) regs_.write32(w.address - physical_, w.value);
  return true;
}

bool HdmiHdcp::poll_bits(uint32_t offset, uint32_t mask, uint32_t want, uint32_t interval_us, uint32_t tries) {
  for (uint32_t i = 0; i < tries; ++i) {
    if ((regs_.read32(offset) & mask) == want) return true;
    time_.delay_us(interval_us);
  }
  return (regs_.read32(offset) & mask) == want;
}

uint32_t HdmiHdcp::acknowledge(uint32_t value) {
  const uint32_t status = value & kIntStatusBits;
  if (status == 0) return 0;
  uint32_t ack = (value & kIntMaskBits) | status << 1;
  if (status & r::kHdcpIntCtrlAuthFailInt) ack |= r::kHdcpIntCtrlAuthFailInfoAck;
  regs_.write32(r::kHdcpIntCtrl, ack);
  io_store_barrier();
  const uint32_t events = ((status & r::kHdcpIntCtrlAuthSuccessInt) ? kEventSuccess : 0u) | ((status & r::kHdcpIntCtrlAuthFailInt) ? kEventFail : 0u);
  __atomic_fetch_or(&events_, events, __ATOMIC_ACQ_REL);
  return events;
}

bool HdmiHdcp::handle_interrupt() { return acknowledge(regs_.read32(r::kHdcpIntCtrl)) != 0; }

HdcpError HdmiHdcp::prepare() {
  // Step 1.
  if (qfprom_ == nullptr) [[unlikely]] return HdcpError::Unavailable;
  const uint32_t low = qfprom_->read32(kAksvLow), high = qfprom_->read32(kAksvHigh) & 0xff;
  aksv_ = uint64_t{high} << 32 | low;
  if (ones(aksv_) != 20) [[unlikely]] return HdcpError::Unavailable;
  rmw(r::kCtrl, r::kCtrlEncrypted, 0);
  rmw(r::kDdcArbitration, r::kDdcArbitrationHwArbitration, 0);
  regs_.write32(r::kHdcpSwLowerAksv, low);
  regs_.write32(r::kHdcpSwUpperAksv, high);
  regs_.write32(r::kHdcpEntropyCtrl0, kEntropy0);
  regs_.write32(r::kHdcpEntropyCtrl1, kEntropy1);
  rmw(r::kHdcpDebugCtrl, r::kHdcpDebugCtrlRngCipher, 0);
  regs_.write32(r::kHdcpCtrl, r::kHdcpCtrlEnable);
  const uint32_t ddc = regs_.read32(r::kHdcpDdcStatus);
  if (ddc & r::kHdcpDdcStatusFailed) {
    regs_.write32(r::kHdcpDdcCtrl0, r::kHdcpDdcCtrl0Disable);
    rmw(r::kHdcpDdcCtrl1, 0, r::kHdcpDdcCtrl1FailedAck);
    regs_.write32(r::kHdcpDdcCtrl0, 0);
  }
  if (ddc & r::kHdcpDdcStatusNack0) {
    rmw(r::kDdcCtrl, 0, r::kDdcCtrlSwStatusReset);
    time_.delay_us(kPollUs);
    rmw(r::kDdcCtrl, r::kDdcCtrlSwStatusReset, 0);
    rmw(r::kDdcCtrl, 0, r::kDdcCtrlSoftReset);
    time_.delay_us(kPollUs);
    rmw(r::kDdcCtrl, r::kDdcCtrlSoftReset, 0);
  }
  return HdcpError::None;
}

HdcpError HdmiHdcp::wait_keys() {
  // Step 2.
  if (!poll_bits(r::kHdcpLink0Status, r::kHdcpLink0StatusKeyStateMask, kKeyValid << r::kHdcpLink0StatusKeyStateShift, kPollUs, kPollTries)) [[unlikely]]
    return HdcpError::Keys;
  constexpr uint32_t an = r::kHdcpLink0StatusAn0Ready | r::kHdcpLink0StatusAn1Ready;
  if (!poll_bits(r::kHdcpLink0Status, an, an, kPollUs, kPollTries)) [[unlikely]] return HdcpError::Keys;
  return HdcpError::None;
}

HdcpError HdmiHdcp::exchange() {
  // Step 4: An and the transmitter's AKSV to the receiver.
  regs_.write32(r::kHdcpRcvportData4, 0);
  const uint32_t an0 = regs_.read32(r::kHdcpRcvportData5), an1 = regs_.read32(r::kHdcpRcvportData6);
  const uint32_t aksv0 = regs_.read32(r::kHdcpRcvportData3), aksv1 = regs_.read32(r::kHdcpRcvportData4);
  const uint8_t an[8] = {uint8_t(an0), uint8_t(an0 >> 8), uint8_t(an0 >> 16), uint8_t(an0 >> 24),
                         uint8_t(an1), uint8_t(an1 >> 8), uint8_t(an1 >> 16), uint8_t(an1 >> 24)};
  const uint8_t aksv[5] = {uint8_t(aksv0), uint8_t(aksv0 >> 8), uint8_t(aksv0 >> 16), uint8_t(aksv0 >> 24), uint8_t(aksv1)};
  if (!write(kAn, ArrayView<const uint8_t>(an, 8)) || !write(kAksv, ArrayView<const uint8_t>(aksv, 5))) [[unlikely]] return HdcpError::Ddc;
  // Step 5: Bksv.
  uint8_t bksv[5] = {};
  if (!read(kBksv, ArrayView<uint8_t>(bksv, 5), kReadTries)) [[unlikely]] return HdcpError::Ddc;
  bksv_ = uint64_t{le32(bksv)} | uint64_t{bksv[4]} << 32;
  if (ones(bksv_) != 20) [[unlikely]] return HdcpError::BadBksv;
  const HdcpSecureWrite b[2] = {{physical_ + r::kHdcpRcvportData0, le32(bksv)}, {physical_ + r::kHdcpRcvportData1, bksv[4]}};
  if (!secure_write(ArrayView<const HdcpSecureWrite>(b, 2))) [[unlikely]] return HdcpError::Secure;
  // Step 6.
  (void)take_events();
  regs_.write32(r::kHdcpIntCtrl, kIntArm);
  // Step 7.
  time_.delay_us(kR0WaitUs);
  uint8_t ri[2] = {};
  if (!read(kRi, ArrayView<uint8_t>(ri, 2), kReadTries)) [[unlikely]] return HdcpError::Ddc;
  regs_.write32(r::kHdcpRcvportData20, uint32_t{ri[1]} << 8 | ri[0]);
  return HdcpError::None;
}

HdcpError HdmiHdcp::wait_authentication() {
  // Step 8: AUTH_SUCCESS or AUTH_FAIL within 10 s.
  uint32_t seen = 0;
  for (uint32_t waited = 0;; waited += kPollUs) {
    if (!delivered_) (void)handle_interrupt();
    seen |= take_events();
    if (seen != 0 || waited >= kAuthTimeoutUs) break;
    time_.delay_us(kPollUs);
  }
  if ((seen & kEventFail) || !(seen & kEventSuccess)) [[unlikely]] return HdcpError::AuthFailed;
  if (!(regs_.read32(r::kHdcpLink0Status) & r::kHdcpLink0StatusRiMatches)) [[unlikely]] return HdcpError::AuthFailed;
  regs_.write32(r::kHdcpCtrl, r::kHdcpCtrlEnable | r::kHdcpCtrlEncryptionEnable);
  return HdcpError::None;
}

HdcpError HdmiHdcp::repeater_check(uint8_t bcaps) {
  // Step 9: the KSV FIFO, Bstatus.
  bool ready = false;
  for (uint32_t i = 0; i < kPollTries && !ready; ++i) {
    if (!read(kBcaps, ArrayView<uint8_t>(&bcaps, 1), kReadTries)) [[unlikely]] return HdcpError::Ddc;
    ready = (bcaps & kBcapsFifoReady) != 0;
    if (!ready) time_.delay_us(kPollUs);
  }
  if (!ready) [[unlikely]] return HdcpError::Repeater;
  uint8_t bs[2] = {};
  if (!read(kBstatus, ArrayView<uint8_t>(bs, 2), kReadTries)) [[unlikely]] return HdcpError::Ddc;
  const uint32_t bstatus = uint32_t{bs[0]} | uint32_t{bs[1]} << 8;
  devices_ = bstatus & 0x7f;
  depth_ = (bstatus >> 8) & 7;
  if (devices_ == 0 || (bstatus & (1u << 7)) || (bstatus & (1u << 11))) [[unlikely]] return HdcpError::Repeater;
  const HdcpSecureWrite caps{physical_ + r::kHdcpRcvportData12, uint32_t{bcaps} | bstatus << 8};
  if (!secure_write(ArrayView<const HdcpSecureWrite>(&caps, 1))) [[unlikely]] return HdcpError::Secure;

  // Step 10: the KSV list (read in pieces the DDC FIFO holds; the KSV FIFO continues where the last read ended) and V'.
  const uint32_t bytes = devices_ * 5;
  bool got = false;
  for (uint32_t attempt = 0; attempt < kPollTries && !got; ++attempt) {
    got = true;
    for (uint32_t at = 0; at < bytes && got; at += kShaBlock) {
      const uint32_t n = bytes - at < kShaBlock ? bytes - at : kShaBlock;
      got = port_.hdcp_read(kKsvFifo, ArrayView<uint8_t>(ksv_list_).subview(at, n));
    }
    if (!got) time_.delay_us(kKsvPollUs);
  }
  if (!got) [[unlikely]] return HdcpError::Ddc;
  HdcpSecureWrite v[7] = {};
  for (uint32_t i = 0; i < 5; ++i) {
    uint8_t word[4] = {};
    if (!read(static_cast<uint8_t>(kV + 4 * i), ArrayView<uint8_t>(word, 4), kReadTries)) [[unlikely]] return HdcpError::Ddc;
    v[i] = {physical_ + r::kHdcpRcvportData7 + 4 * i, le32(word)};
  }
  v[5] = {physical_ + r::kHdcpShaCtrl, 1};
  v[6] = {physical_ + r::kHdcpShaCtrl, 0};
  if (!secure_write(ArrayView<const HdcpSecureWrite>(v, 7))) [[unlikely]] return HdcpError::Secure;

  // Step 11: the list into the SHA engine.
  for (uint32_t i = 0; i < bytes; ++i) {
    if (i != 0 && i % kShaBlock == 0 &&
        !poll_bits(r::kHdcpShaStatus, r::kHdcpShaStatusBlockDone, r::kHdcpShaStatusBlockDone, kPollUs, kPollTries)) [[unlikely]]
      return HdcpError::Sha;
    regs_.write32(r::kHdcpShaData, uint32_t{ksv_list_[i]} << 16 | (i + 1 == bytes ? r::kHdcpShaDataDone : 0u));
  }
  if (!poll_bits(r::kHdcpShaStatus, r::kHdcpShaStatusCompDone, r::kHdcpShaStatusCompDone, kPollUs, kPollTries)) [[unlikely]] return HdcpError::Sha;
  // Step 12.
  if (!poll_bits(r::kHdcpLink0Status, r::kHdcpLink0StatusVMatches, r::kHdcpLink0StatusVMatches, kPollUs, kPollTries)) [[unlikely]]
    return HdcpError::VMismatch;
  return HdcpError::None;
}

HdcpError HdmiHdcp::attempt() {
  repeater_ = false;
  devices_ = depth_ = 0;
  if (const HdcpError e = prepare(); e != HdcpError::None) [[unlikely]] return e;
  if (const HdcpError e = wait_keys(); e != HdcpError::None) [[unlikely]] return e;
  // Step 3.
  uint8_t bcaps = 0;
  if (!read(kBcaps, ArrayView<uint8_t>(&bcaps, 1), kReadTries)) [[unlikely]] return HdcpError::Ddc;
  repeater_ = (bcaps & kBcapsRepeater) != 0;
  const HdcpSecureWrite caps{physical_ + r::kHdcpRcvportData12, bcaps};
  if (!secure_write(ArrayView<const HdcpSecureWrite>(&caps, 1))) [[unlikely]] return HdcpError::Secure;
  if (const HdcpError e = exchange(); e != HdcpError::None) [[unlikely]] return e;
  if (const HdcpError e = wait_authentication(); e != HdcpError::None) [[unlikely]] return e;
  if (repeater_) {
    if (const HdcpError e = repeater_check(bcaps); e != HdcpError::None) [[unlikely]] return e;
  }
  // Step 13.
  rmw(r::kDdcArbitration, 0, r::kDdcArbitrationHwArbitration);
  rmw(r::kCtrl, 0, r::kCtrlEncrypted);
  return HdcpError::None;
}

void HdmiHdcp::recover() {
  rmw(r::kHpdCtrl, r::kHpdCtrlEnable, 0);
  regs_.write32(r::kHdcpIntCtrl, 0);
  regs_.write32(r::kHdcpReset, r::kHdcpResetLink0Deauthenticate);
  // The DDC hardware engine idle; a time-out is not fatal (HDCP is switched off next either way).
  for (uint32_t i = 0; i < kPollTries; ++i) {
    const uint32_t ddc = regs_.read32(r::kHdcpDdcStatus), hw = regs_.read32(r::kDdcHwStatus);
    if ((ddc & r::kHdcpDdcStatusXferDone) && !(ddc & r::kHdcpDdcStatusXferReq) && (hw & r::kDdcHwStatusDone)) break;
    time_.delay_us(kPollUs);
  }
  regs_.write32(r::kHdcpCtrl, 0);
  rmw(r::kHpdCtrl, 0, r::kHpdCtrlEnable);
}

HdcpError HdmiHdcp::run_with_retries(bool count_first) {
  state_ = HdcpState::Authenticating;
  if (count_first) ++reauth_;
  for (;;) {
    const HdcpError e = attempt();
    if (e == HdcpError::None) {
      state_ = HdcpState::Authenticated;
      last_ = HdcpError::None;
      return e;
    }
    last_ = e;
    rmw(r::kCtrl, r::kCtrlEncrypted, 0);
    if (e == HdcpError::Unavailable) [[unlikely]] {
      state_ = HdcpState::Failed;
      return e;
    }
    recover();
    if (reauth_ >= kMaxReauth) [[unlikely]] {
      state_ = HdcpState::Failed;
      return HdcpError::GaveUp;
    }
    ++reauth_;
  }
}

HdcpError HdmiHdcp::authenticate() {
  reauth_ = 0;
  (void)take_events();
  return run_with_retries(false);
}

HdcpError HdmiHdcp::service() {
  if (!delivered_) (void)handle_interrupt();
  const uint32_t events = take_events();
  if (state_ != HdcpState::Authenticated) return state_ == HdcpState::Failed ? HdcpError::GaveUp : HdcpError::None;
  if (!(events & kEventFail)) return HdcpError::None;
  // AUTH_FAIL on the authenticated link: the failure path, then authentication again (counting toward the 30).
  rmw(r::kCtrl, r::kCtrlEncrypted, 0);
  recover();
  if (reauth_ >= kMaxReauth) [[unlikely]] {
    state_ = HdcpState::Failed;
    return HdcpError::GaveUp;
  }
  return run_with_retries(true);
}

void HdmiHdcp::off() {
  rmw(r::kHpdCtrl, r::kHpdCtrlEnable, 0);
  regs_.write32(r::kHdcpIntCtrl, 0);
  regs_.write32(r::kHdcpReset, r::kHdcpResetLink0Deauthenticate);
  regs_.write32(r::kHdcpCtrl, 0);
  rmw(r::kCtrl, r::kCtrlEncrypted, 0);
  rmw(r::kHpdCtrl, 0, r::kHpdCtrlEnable);
  state_ = HdcpState::Off;
}

}  // namespace hardware::qcom_display

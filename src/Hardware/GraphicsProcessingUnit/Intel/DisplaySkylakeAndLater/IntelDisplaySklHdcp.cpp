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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kNoReg = 0xFFFFFFFFu;
constexpr uint32_t kRepeaterBitsMask = 0xFE000000u;   // every unit's repeater-present bit (25-31)
constexpr uint32_t kM0SelectMask = 7u << 20;
constexpr uint32_t kMaxKsvBytes = 127u * 5u;

uint32_t ddi_func_ctl(uint8_t transcoder) { return trans_reg(treg::kDdiFuncCtl, transcoder); }

uint32_t le32(const uint8_t* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24; }

bool stepping_at_least(const DisplayInfo& info, Stepping s) { return info.stepping.known() && info.stepping.code() >= s.code(); }
}  // namespace

const char* hdcp_status_name(HdcpStatus status) {
  switch (status) {
    case HdcpStatus::Ok: return "ok";
    case HdcpStatus::NotAvailable: return "HDCP not available here";
    case HdcpStatus::NoSuchUnit: return "no HDCP unit";
    case HdcpStatus::KeysFailed: return "HDCP key load failed";
    case HdcpStatus::AuxFailed: return "sink transfer failed";
    case HdcpStatus::NotCapable: return "sink has no HDCP";
    case HdcpStatus::BadKsv: return "invalid KSV";
    case HdcpStatus::Revoked: return "KSV revoked";
    case HdcpStatus::AnTimeout: return "An not ready";
    case HdcpStatus::R0Timeout: return "R0 not ready";
    case HdcpStatus::RiMismatch: return "Ri mismatch";
    case HdcpStatus::EncryptTimeout: return "encryption did not start or stop";
    case HdcpStatus::StreamTimeout: return "stream encryption did not follow";
    case HdcpStatus::KsvFifoTimeout: return "KSV list not ready";
    case HdcpStatus::TopologyExceeded: return "repeater topology exceeded";
    case HdcpStatus::NoDownstream: return "repeater without downstream devices";
    case HdcpStatus::ShaTimeout: return "SHA-1 engine did not answer";
    case HdcpStatus::VMismatch: return "V' mismatch";
    case HdcpStatus::LinkFailed: return "link check failed";
    case HdcpStatus::DisableTimeout: return "HDCP did not stop";
    case HdcpStatus::NotEnabled: return "HDCP not enabled";
    case HdcpStatus::DeviceNotAnswering: return "device not answering";
    case HdcpStatus::FirmwareFailed: return "HDCP firmware failed";
    case HdcpStatus::BadMessage: return "bad HDCP message";
    case HdcpStatus::Timeout: return "HDCP message time-out";
    case HdcpStatus::SeqNumWrapped: return "sequence number wrapped";
    case HdcpStatus::StreamTypeRefused: return "stream type refused";
    case HdcpStatus::NotAuthenticated: return "link not authenticated";
  }
  return "?";
}

bool hdcp_available(const DisplayInfo& info, uint8_t port, bool edp) {
  if (!info.has_hdcp || edp || !info.has_port(port)) return false;
  return info.version >= 12 || port <= kPortD;
}

bool hdcp2_available(const DisplayInfo& info, uint8_t port, bool edp) {
  if (!hdcp_available(info, port, edp)) return false;
  return info.version >= 10 || info.platform == Platform::KabyLake || info.platform == Platform::CoffeeLake ||
         info.platform == Platform::CometLake;
}

bool hdcp_unit(const DisplayInfo& info, uint8_t port, uint8_t transcoder, HdcpUnit* out) {
  HdcpUnit u;
  if (info.version >= 12) {
    if (transcoder > kTranscoderD || !info.has_transcoder(transcoder)) [[unlikely]] return false;
    u.index = transcoder;
    u.base = 0x66400u + 0x100u * transcoder;
    u.repeater_bit = 1u << (31 - transcoder);
    u.m0_select = uint32_t(transcoder + 1) << 20;
  } else {
    constexpr uint32_t kBase[6] = {0x66800, 0x66500, 0x66600, 0x66700, 0x66A00, 0x66900};
    constexpr uint8_t kRepBit[6] = {29, 30, 28, 27, 25, 26};
    constexpr uint8_t kM0[6] = {2, 1, 3, 4, 6, 5};
    if (port > kPortF || !info.has_port(port)) [[unlikely]] return false;
    u.index = port;
    u.base = kBase[port];
    u.repeater_bit = 1u << kRepBit[port];
    u.m0_select = uint32_t(kM0[port]) << 20;
  }
  *out = u;
  return true;
}

bool hdcp_ksv_valid(const uint8_t (&ksv)[5]) {
  uint32_t ones = 0;
  for (const uint8_t b : ksv) ones += uint32_t(__builtin_popcount(b));
  return ones == 20;
}

HdcpTopology hdcp_topology(const uint8_t (&binfo)[2]) {
  HdcpTopology t;
  t.device_count = binfo[0] & 0x7F;
  t.max_devices_exceeded = binfo[0] & 0x80;
  t.depth = binfo[1] & 0x07;
  t.max_cascade_exceeded = binfo[1] & 0x08;
  return t;
}

void hdcp_set_line_rekeying(driver::IRegisterSpace& r, const DisplayInfo& info, uint8_t transcoder, bool hdmi, bool disable) {
  if (!hdmi || !info.has_transcoder(transcoder)) return;
  uint32_t offset = kNoReg, bit = 0;
  if (info.version >= 30) {
    offset = ddi_func_ctl(transcoder), bit = 1u << 15;
  } else if ((info.version == 14 && info.release == 1 && stepping_at_least(info, step('B', 0))) ||
             (info.version == 20 && info.release == 0 && stepping_at_least(info, step('B', 0)))) {
    offset = ddi_func_ctl(transcoder), bit = 1u << 12;
  } else if (info.version == 14 && info.release == 0 && stepping_at_least(info, step('D', 0))) {
    offset = chicken_trans(info, transcoder), bit = 1u << 0;
  }
  if (offset == kNoReg) return;
  r.update32(offset, bit, disable ? bit : 0u);
}

// ------------------------------------------------------------------ DP receiver
bool IntelDisplaySklHdcpDpSink::read_caps(bool* capable, bool* repeater) {
  uint8_t b[1] = {};
  if (!aux_.dpcd_read(hdcp1dp::kBcaps, ByteView(b))) [[unlikely]] return false;
  *capable = b[0] & hdcp1dp::kBcapsCapable;
  *repeater = b[0] & hdcp1dp::kBcapsRepeater;
  return true;
}
bool IntelDisplaySklHdcpDpSink::write_an_aksv(const uint8_t (&an)[8], const uint8_t (&aksv)[5]) {
  // An first: the AKSV write starts the receiver's computation.
  return aux_.dpcd_write(hdcp1dp::kAn, ConstByteView(an)) && aux_.dpcd_write(hdcp1dp::kAksv, ConstByteView(aksv));
}
bool IntelDisplaySklHdcpDpSink::read_bksv(uint8_t (&bksv)[5]) { return aux_.dpcd_read(hdcp1dp::kBksv, ByteView(bksv)); }
bool IntelDisplaySklHdcpDpSink::read_ri_prime(uint8_t (&ri)[2]) { return aux_.dpcd_read(hdcp1dp::kRiPrime, ByteView(ri)); }
bool IntelDisplaySklHdcpDpSink::read_ksv_ready(bool* ready) {
  uint8_t b[1] = {};
  if (!aux_.dpcd_read(hdcp1dp::kBstatus, ByteView(b))) [[unlikely]] return false;
  *ready = b[0] & hdcp1dp::kBstatusReady;
  return true;
}
bool IntelDisplaySklHdcpDpSink::read_binfo(uint8_t (&binfo)[2]) { return aux_.dpcd_read(hdcp1dp::kBinfo, ByteView(binfo)); }
bool IntelDisplaySklHdcpDpSink::read_ksv_fifo(ByteView out) {
  // The FIFO window is 15 bytes (three KSVs); each read takes the next part of the list.
  constexpr uint64_t kWindow = 15;
  for (uint64_t at = 0; at < out.size(); at += kWindow) {
    const uint64_t n = out.size() - at < kWindow ? out.size() - at : kWindow;
    if (!aux_.dpcd_read(hdcp1dp::kKsvFifo, out.subview(at, n))) [[unlikely]] return false;
  }
  return true;
}
bool IntelDisplaySklHdcpDpSink::read_v_prime(uint32_t index, uint8_t (&part)[4]) {
  return index < 5 && aux_.dpcd_read(hdcp1dp::kVPrime + 4u * index, ByteView(part));
}
bool IntelDisplaySklHdcpDpSink::link_good(bool* good) {
  uint8_t b[1] = {};
  if (!aux_.dpcd_read(hdcp1dp::kBstatus, ByteView(b))) [[unlikely]] return false;
  *good = (b[0] & (hdcp1dp::kBstatusLinkFailure | hdcp1dp::kBstatusReauth)) == 0;
  return true;
}

// ------------------------------------------------------------------ HDMI receiver
bool IntelDisplaySklHdcpHdmiSink::read(uint8_t offset, ByteView out) {
  uint8_t o[1] = {offset};
  II2cBus::Message m[2];
  m[0].address = hdcp1hdmi::kAddress, m[0].read = false, m[0].data = ByteView(o);
  m[1].address = hdcp1hdmi::kAddress, m[1].read = true, m[1].data = out;
  return ddc_.transfer(ArrayView<II2cBus::Message>(m));
}
bool IntelDisplaySklHdcpHdmiSink::write(uint8_t offset, ConstByteView data) {
  uint8_t buffer[16] = {};
  if (data.size() > sizeof(buffer) - 1) [[unlikely]] return false;
  buffer[0] = offset;
  ByteView whole(buffer);
  if (!whole.subview(1, data.size()).copy_from(data)) [[unlikely]] return false;
  II2cBus::Message m[1];
  m[0].address = hdcp1hdmi::kAddress, m[0].read = false, m[0].data = whole.first(data.size() + 1);
  return ddc_.transfer(ArrayView<II2cBus::Message>(m));
}
bool IntelDisplaySklHdcpHdmiSink::read_caps(bool* capable, bool* repeater) {
  uint8_t bksv[5] = {};
  uint8_t bcaps[1] = {};
  if (!read(hdcp1hdmi::kBksv, ByteView(bksv)) || !read(hdcp1hdmi::kBcaps, ByteView(bcaps))) [[unlikely]] return false;
  *capable = hdcp_ksv_valid(bksv);
  *repeater = bcaps[0] & hdcp1hdmi::kBcapsRepeater;
  return true;
}
bool IntelDisplaySklHdcpHdmiSink::write_an_aksv(const uint8_t (&an)[8], const uint8_t (&aksv)[5]) {
  return write(hdcp1hdmi::kAn, ConstByteView(an)) && write(hdcp1hdmi::kAksv, ConstByteView(aksv));
}
bool IntelDisplaySklHdcpHdmiSink::read_bksv(uint8_t (&bksv)[5]) { return read(hdcp1hdmi::kBksv, ByteView(bksv)); }
bool IntelDisplaySklHdcpHdmiSink::read_ri_prime(uint8_t (&ri)[2]) { return read(hdcp1hdmi::kRiPrime, ByteView(ri)); }
bool IntelDisplaySklHdcpHdmiSink::read_ksv_ready(bool* ready) {
  uint8_t b[1] = {};
  if (!read(hdcp1hdmi::kBcaps, ByteView(b))) [[unlikely]] return false;
  *ready = b[0] & hdcp1hdmi::kBcapsReady;
  return true;
}
bool IntelDisplaySklHdcpHdmiSink::read_binfo(uint8_t (&binfo)[2]) { return read(hdcp1hdmi::kBstatus, ByteView(binfo)); }
bool IntelDisplaySklHdcpHdmiSink::read_ksv_fifo(ByteView out) { return read(hdcp1hdmi::kKsvFifo, out); }
bool IntelDisplaySklHdcpHdmiSink::read_v_prime(uint32_t index, uint8_t (&part)[4]) {
  return index < 5 && read(uint8_t(hdcp1hdmi::kVPrime + 4u * index), ByteView(part));
}
bool IntelDisplaySklHdcpHdmiSink::link_good(bool* good) {
  *good = true;
  return true;
}

// ------------------------------------------------------------------ the transmitter
bool IntelDisplaySklHdcp::enabled(const HdcpLink& link) const {
  HdcpUnit unit;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit)) return false;
  kernel::ScopedMutex hold(lock_);
  return on_[unit.index];
}

HdcpStatus IntelDisplaySklHdcp::load_keys() {
  kernel::ScopedMutex hold(lock_);
  return load_keys_locked();
}

HdcpStatus IntelDisplaySklHdcp::load_keys_locked() {
  constexpr uint32_t kDoneOk = hdcpreg::kKeyLoadDone | hdcpreg::kKeyLoadOk;
  const uint32_t status = r_.read32(kHdcpKeyStatus);
  if (status == 0xFFFFFFFFu) [[unlikely]] return HdcpStatus::DeviceNotAnswering;
  bool loaded = (status & kDoneOk) == kDoneOk;
  const bool by_pcode = info_.version == 9 && info_.platform != Platform::Broxton;
  if (!loaded && by_pcode && pcode_ == nullptr) [[unlikely]] return HdcpStatus::KeysFailed;
  for (uint32_t attempt = 0; !loaded && attempt < kKeyAttempts; ++attempt) {
    if (by_pcode) {
      // A mailbox error leaves "done" clear: the status poll below fails and the attempt is retried.
      (void)pcode_->write(kPcodeLoadHdcpKeys, 1);
    } else {
      r_.write32(kHdcpKeyConf, hdcpreg::kKeyConfLoad);
    }
    uint32_t last = 0;
    (void)r_.poll32(kHdcpKeyStatus, hdcpreg::kKeyLoadDone, hdcpreg::kKeyLoadDone, time_, kKeyTimeoutUs, 10, &last);
    loaded = (last & kDoneOk) == kDoneOk;
    if (!loaded) {
      r_.write32(kHdcpKeyConf, hdcpreg::kKeyConfClearKeys);
      r_.write32(kHdcpKeyStatus, kDoneOk | hdcpreg::kKeyFuseInProgress | hdcpreg::kKeyFuseError | hdcpreg::kKeyFuseDone);
    }
  }
  if (!loaded) [[unlikely]] return HdcpStatus::KeysFailed;
  r_.write32(kHdcpKeyConf, hdcpreg::kKeyConfSendAksv);
  return HdcpStatus::Ok;
}

bool IntelDisplaySklHdcp::revoked(const HdcpLink& link, ConstByteView ksv) const {
  for (const HdcpKsv& entry : link.revoked) {
    bool same = true;
    for (uint32_t i = 0; i < 5; ++i) same &= entry[i] == ksv[i];
    if (same) return true;
  }
  return false;
}

void IntelDisplaySklHdcp::signalling(const HdcpLink& link, bool on) {
  if (!link.hdmi) return;
  const uint32_t func = ddi_func_ctl(link.transcoder);
  if (!on) {
    r_.clear_bits32(func, hdcpreg::kDdiFuncHdcpSignalling);
    return;
  }
  r_.set_bits32(func, hdcpreg::kDdiFuncHdcpSignalling);
  if (info_.platform != Platform::KabyLake) return;
  // Kaby Lake HDMI: with PIPEDSL between 100 and 200, toggle the signalling off and on to move the window of opportunity.
  const uint32_t dsl = treg::kPipeDsl + treg::kPipeStride * link.pipe;
  const bool in_window = driver::IRegisterSpace::poll(time_, kEncryptTimeoutUs, 10, [&] {
    const uint32_t line = r_.read32(dsl) & kPipeDslLineMask;
    return line >= 100 && line <= 200;
  });
  if (!in_window) return;   // the scan-out never passed the window: signalling stays on as set
  r_.clear_bits32(func, hdcpreg::kDdiFuncHdcpSignalling);
  r_.set_bits32(func, hdcpreg::kDdiFuncHdcpSignalling);
}

HdcpStatus IntelDisplaySklHdcp::authenticate(const HdcpLink& link, const HdcpUnit& unit, IHdcpSink& sink, bool* repeater) {
  bool capable = false;
  if (!sink.read_caps(&capable, repeater)) [[unlikely]] return HdcpStatus::AuxFailed;
  if (!capable) [[unlikely]] return HdcpStatus::NotCapable;
  // An
  r_.write32(reg(unit, hdcpreg::kAnInit), random_.random32());
  r_.write32(reg(unit, hdcpreg::kAnInit), random_.random32());
  r_.write32(reg(unit, hdcpreg::kConf), hdcpreg::kConfCaptureAn);
  if (!r_.poll32(reg(unit, hdcpreg::kStatus), hdcpreg::kStatusAnReady, hdcpreg::kStatusAnReady, time_, kAnTimeoutUs, 10)) [[unlikely]]
    return HdcpStatus::AnTimeout;
  const uint32_t an_lo = r_.read32(reg(unit, hdcpreg::kAnLo)), an_hi = r_.read32(reg(unit, hdcpreg::kAnHi));
  const uint32_t aksv_lo = r_.read32(kHdcpAksvLo), aksv_hi = r_.read32(kHdcpAksvHi);
  uint8_t an[8], aksv[5];
  for (uint32_t i = 0; i < 4; ++i) {
    an[i] = uint8_t(an_lo >> (8 * i));
    an[4 + i] = uint8_t(an_hi >> (8 * i));
    aksv[i] = uint8_t(aksv_lo >> (8 * i));
  }
  aksv[4] = uint8_t(aksv_hi);
  if (!sink.write_an_aksv(an, aksv)) [[unlikely]] return HdcpStatus::AuxFailed;
  const uint64_t an_written = time_.now_us();
  // BKSV
  uint8_t bksv[5] = {};
  if (!sink.read_bksv(bksv)) [[unlikely]] return HdcpStatus::AuxFailed;
  if (!hdcp_ksv_valid(bksv)) [[unlikely]] return HdcpStatus::BadKsv;
  if (revoked(link, ConstByteView(bksv))) [[unlikely]] return HdcpStatus::Revoked;
  r_.write32(reg(unit, hdcpreg::kBksvLo), le32(bksv));
  r_.write32(reg(unit, hdcpreg::kBksvHi), bksv[4]);
  if (*repeater) r_.set_bits32(kHdcpRepCtl, unit.repeater_bit);
  signalling(link, true);
  // R0
  r_.write32(reg(unit, hdcpreg::kConf), hdcpreg::kConfAuthEncrypt);
  const bool r0 = driver::IRegisterSpace::poll(time_, kR0TimeoutUs, kRiPollUs, [&] {
    return (r_.read32(reg(unit, hdcpreg::kStatus)) & (hdcpreg::kStatusR0Ready | hdcpreg::kStatusEnc)) != 0;
  });
  if (!r0) [[unlikely]] return HdcpStatus::R0Timeout;
  const uint64_t elapsed = time_.now_us() - an_written;
  if (elapsed < kR0WaitUs) time_.delay_us(kR0WaitUs - elapsed);
  bool match = false;
  for (uint32_t attempt = 0; !match && attempt < kRiTries; ++attempt) {
    uint8_t ri[2] = {};
    if (!sink.read_ri_prime(ri)) [[unlikely]] return HdcpStatus::AuxFailed;
    r_.write32(reg(unit, hdcpreg::kRPrime), uint32_t(ri[0]) | uint32_t(ri[1]) << 8);
    match = r_.poll32(reg(unit, hdcpreg::kStatus), hdcpreg::kStatusRiMatch, hdcpreg::kStatusRiMatch, time_, kR0TimeoutUs, kRiPollUs);
  }
  if (!match) [[unlikely]] return HdcpStatus::RiMismatch;
  if (!r_.poll32(reg(unit, hdcpreg::kStatus), hdcpreg::kStatusEnc, hdcpreg::kStatusEnc, time_, kEncryptTimeoutUs, 1000)) [[unlikely]]
    return HdcpStatus::EncryptTimeout;
  return HdcpStatus::Ok;
}

bool IntelDisplaySklHdcp::write_sha(uint32_t value) {
  r_.write32(kHdcpShaText, value);
  return r_.poll32(kHdcpRepCtl, hdcpreg::kRepShaReady, hdcpreg::kRepShaReady, time_, kShaTimeoutUs, 10);
}

HdcpStatus IntelDisplaySklHdcp::verify_v_prime(const HdcpUnit& unit, ConstByteView ksvs, const uint8_t (&binfo)[2],
                                               const uint32_t (&v_prime)[5]) {
  if (ksvs.size() == 0 || ksvs.size() % 5 != 0 || ksvs.size() > kMaxKsvBytes) [[unlikely]] return HdcpStatus::BadMessage;
  for (uint32_t i = 0; i < 5; ++i) r_.write32(kHdcpShaVPrime0 + 4u * i, v_prime[i]);
  // The other units' repeater-present bits are kept; this unit's repeater bit and M0 select, and the text mode, are set.
  const uint32_t rep = (r_.read32(kHdcpRepCtl) & kRepeaterBitsMask) | unit.repeater_bit | unit.m0_select;
  auto mode = [&](uint32_t text_mode) { r_.write32(kHdcpRepCtl, rep | text_mode); };
  mode(hdcpreg::kText32);
  uint64_t index = 0;
  const uint64_t words = ksvs.size() / 4;
  for (uint64_t w = 0; w < words; ++w) {
    const uint64_t b = 4 * w;
    const uint32_t value = uint32_t(ksvs[b]) << 24 | uint32_t(ksvs[b + 1]) << 16 | uint32_t(ksvs[b + 2]) << 8 | uint32_t(ksvs[b + 3]);
    if (!write_sha(value)) [[unlikely]] return HdcpStatus::ShaTimeout;
    index += 4;
    if (index % 64 == 0) mode(hdcpreg::kText32);   // the control register again every 64 bytes
  }
  // The tail: the KSV bytes left over, BINFO/BSTATUS, and the 8 bytes of M0 the hardware splices in. The text bytes of a word that
  // also carries M0 sit in its low bits.
  uint32_t text = 0;
  const uint64_t left = ksvs.size() % 4;
  for (uint64_t i = 0; i < left; ++i) text |= uint32_t(ksvs[words * 4 + i]) << (24 - 8 * i);
  struct Step {
    uint32_t mode, value;
  };
  Step steps[4] = {};
  uint32_t count = 0;
  switch (left) {
    case 0:   // 16 bits of text and 16 of M0, 32 of M0, 16 of M0
      steps[0] = {hdcpreg::kText16, uint32_t(binfo[0]) << 8 | binfo[1]};
      steps[1] = {hdcpreg::kText0, 0};
      steps[2] = {hdcpreg::kText16, 0};
      count = 3;
      break;
    case 1:   // 24 bits of text and 8 of M0, 32 of M0, 24 of M0
      steps[0] = {hdcpreg::kText24, (text | uint32_t(binfo[0]) << 16 | uint32_t(binfo[1]) << 8) >> 8};
      steps[1] = {hdcpreg::kText0, 0};
      steps[2] = {hdcpreg::kText8, 0};
      count = 3;
      break;
    case 2:   // 32 bits of text, 64 of M0, then the 0x80 terminator by hand (the hardware does not add it here)
      steps[0] = {hdcpreg::kText32, text | uint32_t(binfo[0]) << 8 | binfo[1]};
      steps[1] = {hdcpreg::kText0, 0};
      steps[2] = {hdcpreg::kText0, 0};
      steps[3] = {hdcpreg::kText32, 0x80u << 24};
      count = 4;
      break;
    default:  // 3: 32 bits of text, 8 of text and 24 of M0, 32 of M0, 8 of M0
      steps[0] = {hdcpreg::kText32, text | binfo[0]};
      steps[1] = {hdcpreg::kText8, binfo[1]};
      steps[2] = {hdcpreg::kText0, 0};
      steps[3] = {hdcpreg::kText24, 0};
      count = 4;
      break;
  }
  for (uint32_t i = 0; i < count; ++i) {
    mode(steps[i].mode);
    if (!write_sha(steps[i].value)) [[unlikely]] return HdcpStatus::ShaTimeout;
    index += 4;
  }
  // Zero words up to the last word of the 64-byte block, then the length in bits: 5 bytes per device + BINFO (2) + M0 (8).
  mode(hdcpreg::kText32);
  while (index % 64 < 60) {
    if (!write_sha(0)) [[unlikely]] return HdcpStatus::ShaTimeout;
    index += 4;
  }
  if (!write_sha(uint32_t((ksvs.size() + 10) * 8))) [[unlikely]] return HdcpStatus::ShaTimeout;
  mode(hdcpreg::kCompleteHash);
  if (!r_.poll32(kHdcpRepCtl, hdcpreg::kRepShaComplete, hdcpreg::kRepShaComplete, time_, kShaTimeoutUs, 10)) [[unlikely]]
    return HdcpStatus::ShaTimeout;
  return (r_.read32(kHdcpRepCtl) & hdcpreg::kRepVMatch) ? HdcpStatus::Ok : HdcpStatus::VMismatch;
}

HdcpStatus IntelDisplaySklHdcp::repeater_part(const HdcpLink& link, const HdcpUnit& unit, IHdcpSink& sink) {
  const uint64_t deadline = time_.now_us() + kKsvReadyTimeoutUs;
  for (;;) {
    bool ready = false;
    if (!sink.read_ksv_ready(&ready)) [[unlikely]] return HdcpStatus::AuxFailed;
    if (ready) break;
    if (time_.now_us() >= deadline) [[unlikely]] return HdcpStatus::KsvFifoTimeout;
    time_.delay_us(kKsvReadyPollUs);
  }
  uint8_t binfo[2] = {};
  if (!sink.read_binfo(binfo)) [[unlikely]] return HdcpStatus::AuxFailed;
  const HdcpTopology t = hdcp_topology(binfo);
  if (t.max_devices_exceeded || t.max_cascade_exceeded) [[unlikely]] return HdcpStatus::TopologyExceeded;
  if (t.device_count == 0) [[unlikely]] return HdcpStatus::NoDownstream;
  uint8_t list[kMaxKsvBytes] = {};
  const ByteView ksvs = ByteView(list).first(uint64_t(t.device_count) * 5u);
  if (!sink.read_ksv_fifo(ksvs)) [[unlikely]] return HdcpStatus::AuxFailed;
  for (uint64_t at = 0; at < ksvs.size(); at += 5) {
    if (revoked(link, ConstByteView(ksvs.subview(at, 5)))) [[unlikely]] return HdcpStatus::Revoked;
  }
  HdcpStatus s = HdcpStatus::VMismatch;
  for (uint32_t attempt = 0; attempt < kRepeaterTries && s == HdcpStatus::VMismatch; ++attempt) {
    uint32_t v[5] = {};
    for (uint32_t i = 0; i < 5; ++i) {
      uint8_t part[4] = {};
      if (!sink.read_v_prime(i, part)) [[unlikely]] return HdcpStatus::AuxFailed;
      v[i] = le32(part);
    }
    s = verify_v_prime(unit, ConstByteView(ksvs), binfo, v);
  }
  return s;
}

HdcpStatus IntelDisplaySklHdcp::enable(const HdcpLink& link, IHdcpSink& sink) {
  if (!hdcp_available(info_, link.port, link.edp)) [[unlikely]] return HdcpStatus::NotAvailable;
  HdcpUnit unit;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit)) [[unlikely]] return HdcpStatus::NoSuchUnit;
  if (link.mst && (link.stream_transcoder > kTranscoderD || !info_.has_transcoder(link.stream_transcoder))) [[unlikely]]
    return HdcpStatus::NoSuchUnit;
  kernel::ScopedMutex hold(lock_);
  if (!on_[unit.index]) {
    HdcpStatus s = load_keys_locked();
    if (s != HdcpStatus::Ok) [[unlikely]] return s;
    hdcp_set_line_rekeying(r_, info_, link.transcoder, link.hdmi, false);   // 1.4 rekeys every line
    bool repeater = false;
    s = authenticate(link, unit, sink, &repeater);
    if (s == HdcpStatus::Ok && repeater) s = repeater_part(link, unit, sink);
    if (s != HdcpStatus::Ok) [[unlikely]] {
      on_[unit.index] = true;   // so that the disable undoes what was started
      (void)disable_locked(link, unit);
      return s;
    }
    on_[unit.index] = true;
  }
  if (link.mst) {
    const uint8_t t = link.stream_transcoder;
    r_.set_bits32(ddi_func_ctl(t), hdcpreg::kDdiFuncHdcpSelect);
    const uint32_t bit = 1u << (31 - t);
    if (!r_.poll32(reg(unit, hdcpreg::kStatus), bit, bit, time_, kStreamTimeoutUs, 1000)) [[unlikely]] {
      r_.clear_bits32(ddi_func_ctl(t), hdcpreg::kDdiFuncHdcpSelect);
      if (streams_[unit.index] == 0) (void)disable_locked(link, unit);
      return HdcpStatus::StreamTimeout;
    }
    streams_[unit.index] = uint8_t(streams_[unit.index] | 1u << t);
  }
  return HdcpStatus::Ok;
}

HdcpStatus IntelDisplaySklHdcp::check_link(const HdcpLink& link, IHdcpSink& sink) {
  HdcpUnit unit;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit)) [[unlikely]] return HdcpStatus::NoSuchUnit;
  kernel::ScopedMutex hold(lock_);
  if (!on_[unit.index]) return HdcpStatus::NotEnabled;
  const uint32_t st = r_.read32(reg(unit, hdcpreg::kStatus));
  if (st == 0xFFFFFFFFu) [[unlikely]] return HdcpStatus::DeviceNotAnswering;
  constexpr uint32_t kOn = hdcpreg::kStatusAuth | hdcpreg::kStatusEnc;
  if ((st & kOn) != kOn) [[unlikely]] return HdcpStatus::LinkFailed;
  if (sink.hdmi()) {
    uint8_t ri[2] = {};
    if (!sink.read_ri_prime(ri)) [[unlikely]] return HdcpStatus::AuxFailed;
    r_.write32(reg(unit, hdcpreg::kRPrime), uint32_t(ri[0]) | uint32_t(ri[1]) << 8);
    if (!r_.poll32(reg(unit, hdcpreg::kStatus), hdcpreg::kStatusRiMatch, hdcpreg::kStatusRiMatch, time_, kR0TimeoutUs, kRiPollUs))
      [[unlikely]] return HdcpStatus::LinkFailed;
    return HdcpStatus::Ok;
  }
  bool good = false;
  if (!sink.link_good(&good)) [[unlikely]] return HdcpStatus::AuxFailed;
  return good ? HdcpStatus::Ok : HdcpStatus::LinkFailed;
}

HdcpStatus IntelDisplaySklHdcp::disable_locked(const HdcpLink& link, const HdcpUnit& unit) {
  bool timeout = false;
  if (link.mst && (streams_[unit.index] >> link.stream_transcoder) & 1u) {
    const uint8_t t = link.stream_transcoder;
    r_.clear_bits32(ddi_func_ctl(t), hdcpreg::kDdiFuncHdcpSelect);
    timeout |= !r_.poll32(reg(unit, hdcpreg::kStatus), 1u << (31 - t), 0, time_, kStreamTimeoutUs, 1000);
    streams_[unit.index] = uint8_t(streams_[unit.index] & ~(1u << t));
    if (streams_[unit.index] != 0) return timeout ? HdcpStatus::DisableTimeout : HdcpStatus::Ok;   // other streams remain
  }
  r_.write32(reg(unit, hdcpreg::kConf), 0);
  timeout |= !r_.poll32(reg(unit, hdcpreg::kStatus), 0xFFFFFFFFu, 0, time_, kDisableTimeoutUs, 1000);
  uint32_t clear = unit.repeater_bit;
  if ((r_.read32(kHdcpRepCtl) & kM0SelectMask) == unit.m0_select) clear |= kM0SelectMask;
  r_.clear_bits32(kHdcpRepCtl, clear);
  if (link.hdmi) {
    time_.delay_us(kSignallingOffDelayUs);
    signalling(link, false);
  }
  on_[unit.index] = false;
  streams_[unit.index] = 0;
  return timeout ? HdcpStatus::DisableTimeout : HdcpStatus::Ok;
}

HdcpStatus IntelDisplaySklHdcp::disable(const HdcpLink& link) {
  HdcpUnit unit;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit)) [[unlikely]] return HdcpStatus::NoSuchUnit;
  kernel::ScopedMutex hold(lock_);
  if (!on_[unit.index]) return HdcpStatus::NotEnabled;
  return disable_locked(link, unit);
}

}  // namespace hardware::intel_display_skl

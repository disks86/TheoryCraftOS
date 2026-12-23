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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdcp2.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
uint32_t get_le32(ConstByteView b, uint64_t at) {
  return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
}
void put_le32(ByteView b, uint64_t at, uint32_t v) {
  for (uint64_t i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i));
}
void put_le64(ByteView b, uint64_t at, uint64_t v) {
  for (uint64_t i = 0; i < 8; ++i) b[at + i] = uint8_t(v >> (8 * i));
}
uint32_t get_be24(ConstByteView b, uint64_t at) { return uint32_t(b[at]) << 16 | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]); }
void put_be24(ByteView b, uint64_t at, uint32_t v) {
  b[at] = uint8_t(v >> 16), b[at + 1] = uint8_t(v >> 8), b[at + 2] = uint8_t(v);
}
uint32_t ddi_func_ctl(uint8_t transcoder) { return trans_reg(treg::kDdiFuncCtl, transcoder); }

// A message's place in the DPCD: where its body (the bytes after the id) is written, and how long a fixed-size message is.
struct DpPlace {
  uint32_t address, size;
};
}  // namespace

Hdcp2RxInfo hdcp2_rx_info(const uint8_t (&rx_info)[2]) {
  const uint32_t v = uint32_t(rx_info[0]) << 8 | rx_info[1];
  Hdcp2RxInfo i;
  i.depth = uint8_t((v >> 9) & 7);
  i.device_count = uint8_t((v >> 4) & 0x1F);
  i.max_devices_exceeded = v & (1u << 3);
  i.max_cascade_exceeded = v & (1u << 2);
  i.hdcp20_repeater_downstream = v & (1u << 1);
  i.hdcp1_device_downstream = v & 1u;
  return i;
}

bool hdcp2_port_id(const DisplayInfo& info, uint8_t port, uint8_t transcoder, Hdcp2PortId* out) {
  Hdcp2PortId id;
  if (info.version >= 12) {
    if (transcoder > kTranscoderD || !info.has_transcoder(transcoder)) [[unlikely]] return false;
    id.transcoder = uint8_t(0x10 + transcoder);
  } else {
    if (port > kPortF || !info.has_port(port)) [[unlikely]] return false;
    id.physical_port = port == kPortA ? 7 : port;   // DDI B-F = 1-5
  }
  *out = id;
  return true;
}

// ------------------------------------------------------------------ DP receiver
bool IntelDisplaySklHdcp2DpSink::read_caps(bool* capable, bool* repeater) {
  uint8_t caps[hdcp2msg::kCapsBytes] = {};
  if (!aux_.dpcd_read(hdcp2dp::kRxCaps, ByteView(caps))) [[unlikely]] return false;
  *capable = caps[0] == hdcp2msg::kRxCapsVersion && (caps[2] & hdcp2msg::kRxCapsCapable);
  *repeater = caps[2] & hdcp2msg::kRxCapsRepeater;
  return true;
}

HdcpStatus IntelDisplaySklHdcp2DpSink::write_message(ConstByteView message) {
  using namespace hdcp2msg;
  if (message.size() < 2) [[unlikely]] return HdcpStatus::BadMessage;
  DpPlace place{0, 0};
  switch (message[0]) {
    case kAkeInit: place = {hdcp2dp::kRtx, kAkeInitSize}; break;
    case kAkeNoStoredKm: place = {hdcp2dp::kEkpubKm, kAkeNoStoredKmSize}; break;
    case kAkeStoredKm: place = {hdcp2dp::kEkhKmWrite, kAkeStoredKmSize}; break;
    case kLcInit: place = {hdcp2dp::kRn, kLcInitSize}; break;
    case kSkeSendEks: place = {hdcp2dp::kEdkeyKs, kSkeSendEksSize}; break;
    case kRepeaterAuthSendAck: place = {hdcp2dp::kV, kRepeaterAuthSendAckSize}; break;
    case kRepeaterAuthStreamManage: {
      // seq_num_M, k and the stream entries lie back to back from 0x693F0.
      const uint64_t k = message.size() >= 6 ? (uint64_t(message[4]) << 8 | message[5]) : 0;
      if (k == 0 || k > kMaxStreams || message.size() != stream_manage_size(uint32_t(k))) [[unlikely]] return HdcpStatus::BadMessage;
      place = {hdcp2dp::kSeqNumM, uint32_t(message.size())};
      break;
    }
    default: return HdcpStatus::BadMessage;
  }
  if (message.size() != place.size) [[unlikely]] return HdcpStatus::BadMessage;
  return aux_.dpcd_write(place.address, message.subview(1)) ? HdcpStatus::Ok : HdcpStatus::AuxFailed;
}

HdcpStatus IntelDisplaySklHdcp2DpSink::wait_status(uint8_t bit, uint64_t timeout_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    uint8_t s[1] = {};
    if (!aux_.dpcd_read(hdcp2dp::kRxStatus, ByteView(s))) [[unlikely]] return HdcpStatus::AuxFailed;
    if (s[0] & bit) return HdcpStatus::Ok;
    if (time_.now_us() - start >= timeout_us) [[unlikely]] return HdcpStatus::Timeout;
    time_.delay_us(hdcp2dp::kPollUs);
  }
}

HdcpStatus IntelDisplaySklHdcp2DpSink::read_message(uint8_t id, ByteView out, uint64_t timeout_us, uint64_t* size) {
  using namespace hdcp2msg;
  // Messages with an availability bit in RxStatus are polled for; the others are read once their time has passed.
  uint32_t address = 0, bytes = 0;
  uint8_t bit = 0;
  switch (id) {
    case kAkeSendCert: address = hdcp2dp::kCertRx, bytes = kAkeSendCertSize; break;
    case kAkeSendHPrime: address = hdcp2dp::kHPrime, bytes = kAkeSendHPrimeSize, bit = hdcp2dp::kRxStatusHPrimeAvailable; break;
    case kAkeSendPairingInfo:
      address = hdcp2dp::kEkhKmRead, bytes = kAkeSendPairingInfoSize, bit = hdcp2dp::kRxStatusPairingAvailable;
      break;
    case kLcSendLPrime: address = hdcp2dp::kLPrime, bytes = kLcSendLPrimeSize; break;
    case kRepeaterAuthSendReceiverIdList: address = hdcp2dp::kRxInfo, bit = hdcp2dp::kRxStatusReady; break;
    case kRepeaterAuthStreamReady: address = hdcp2dp::kMPrime, bytes = kRepeaterAuthStreamReadySize; break;
    default: return HdcpStatus::BadMessage;
  }
  if (bit != 0) {
    const HdcpStatus s = wait_status(bit, timeout_us);
    if (s != HdcpStatus::Ok) [[unlikely]] return s;
  } else {
    time_.delay_us(timeout_us);
  }
  if (id == kRepeaterAuthSendReceiverIdList) {
    // RxInfo first: the device count gives the length of the rest.
    uint8_t rx_info[2] = {};
    if (!aux_.dpcd_read(hdcp2dp::kRxInfo, ByteView(rx_info))) [[unlikely]] return HdcpStatus::AuxFailed;
    const Hdcp2RxInfo info = hdcp2_rx_info(rx_info);
    bytes = kReceiverIdListHeader + uint32_t(info.device_count) * kReceiverIdBytes;
    if (out.size() < bytes) [[unlikely]] return HdcpStatus::BadMessage;
    out[1] = rx_info[0], out[2] = rx_info[1];
    if (!aux_.dpcd_read(hdcp2dp::kSeqNumV, out.subview(3, bytes - 3))) [[unlikely]] return HdcpStatus::AuxFailed;
  } else {
    if (out.size() < bytes) [[unlikely]] return HdcpStatus::BadMessage;
    if (!aux_.dpcd_read(address, out.subview(1, bytes - 1))) [[unlikely]] return HdcpStatus::AuxFailed;
  }
  out[0] = id;
  *size = bytes;
  return HdcpStatus::Ok;
}

bool IntelDisplaySklHdcp2DpSink::write_stream_type(uint8_t type) {
  const uint8_t b[1] = {type};
  return aux_.dpcd_write(hdcp2dp::kStreamType, ConstByteView(b));
}

bool IntelDisplaySklHdcp2DpSink::read_rx_status(Hdcp2RxStatus* status) {
  uint8_t s[1] = {};
  if (!aux_.dpcd_read(hdcp2dp::kRxStatus, ByteView(s))) [[unlikely]] return false;
  status->reauth_request = s[0] & hdcp2dp::kRxStatusReauthRequest;
  status->link_failure = s[0] & hdcp2dp::kRxStatusLinkFailure;
  status->ready = s[0] & hdcp2dp::kRxStatusReady;
  return true;
}

// ------------------------------------------------------------------ HDMI receiver
bool IntelDisplaySklHdcp2HdmiSink::read(uint8_t offset, ByteView out) {
  uint8_t o[1] = {offset};
  II2cBus::Message m[2];
  m[0].address = hdcp2hdmi::kAddress, m[0].read = false, m[0].data = ByteView(o);
  m[1].address = hdcp2hdmi::kAddress, m[1].read = true, m[1].data = out;
  return ddc_.transfer(ArrayView<II2cBus::Message>(m));
}

bool IntelDisplaySklHdcp2HdmiSink::read_status_word(uint16_t* word) {
  uint8_t s[2] = {};
  if (!read(hdcp2hdmi::kRxStatus, ByteView(s))) [[unlikely]] return false;
  *word = uint16_t(s[0] | s[1] << 8);
  return true;
}

bool IntelDisplaySklHdcp2HdmiSink::read_caps(bool* capable, bool* repeater) {
  uint8_t v[1] = {};
  if (!read(hdcp2hdmi::kVersion, ByteView(v))) [[unlikely]] return false;
  *capable = v[0] & hdcp2hdmi::kVersionHdcp22;
  *repeater = false;   // known from AKE_Send_Cert's RxCaps
  return true;
}

HdcpStatus IntelDisplaySklHdcp2HdmiSink::write_message(ConstByteView message) {
  if (message.size() == 0 || message.size() > sizeof(write_buffer_) - 1) [[unlikely]] return HdcpStatus::BadMessage;
  ByteView whole(write_buffer_);
  whole[0] = hdcp2hdmi::kWriteMessage;
  if (!whole.subview(1, message.size()).copy_from(message)) [[unlikely]] return HdcpStatus::BadMessage;
  II2cBus::Message m[1];
  m[0].address = hdcp2hdmi::kAddress, m[0].read = false, m[0].data = whole.first(message.size() + 1);
  return ddc_.transfer(ArrayView<II2cBus::Message>(m)) ? HdcpStatus::Ok : HdcpStatus::AuxFailed;
}

HdcpStatus IntelDisplaySklHdcp2HdmiSink::read_message(uint8_t id, ByteView out, uint64_t timeout_us, uint64_t* size) {
  // RxStatus shows the size of the message waiting in the read register.
  const uint64_t start = time_.now_us();
  uint16_t word = 0;
  for (;;) {
    if (!read_status_word(&word)) [[unlikely]] return HdcpStatus::AuxFailed;
    if ((word & hdcp2hdmi::kRxStatusSizeMask) != 0) break;
    if (time_.now_us() - start >= timeout_us) [[unlikely]] return HdcpStatus::Timeout;
    time_.delay_us(hdcp2hdmi::kPollUs);
  }
  const uint64_t bytes = word & hdcp2hdmi::kRxStatusSizeMask;
  if (bytes > out.size()) [[unlikely]] return HdcpStatus::BadMessage;
  if (!read(hdcp2hdmi::kReadMessage, out.first(bytes))) [[unlikely]] return HdcpStatus::AuxFailed;
  if (out[0] != id) [[unlikely]] return HdcpStatus::BadMessage;
  *size = bytes;
  return HdcpStatus::Ok;
}

bool IntelDisplaySklHdcp2HdmiSink::read_rx_status(Hdcp2RxStatus* status) {
  uint16_t word = 0;
  if (!read_status_word(&word)) [[unlikely]] return false;
  status->reauth_request = word & hdcp2hdmi::kRxStatusReauthRequest;
  status->link_failure = false;
  status->ready = word & hdcp2hdmi::kRxStatusReady;
  return true;
}

// ------------------------------------------------------------------ firmware transports
bool IntelDisplaySklHdcp2MeFirmware::exchange(ConstByteView request, ByteView reply, uint64_t* reply_size) {
  if (!client_.send(request)) [[unlikely]] return false;
  uint64_t got = 0;
  if (!client_.receive(reply, &got) || got > reply.size()) [[unlikely]] return false;
  *reply_size = got;
  return true;
}

bool IntelDisplaySklHdcp2GscFirmware::exchange(ConstByteView request, ByteView reply, uint64_t* reply_size) {
  using namespace gschdr;
  kernel::ScopedMutex hold(lock_);
  if (request.size() > kMaxRequest) [[unlikely]] return false;
  const ByteView in = ByteView(in_).first(kSize + request.size());
  const ByteView out(out_);
  // A random 56-bit host session id with the client in bits 63:56 (GuCHuC.md 8.12).
  const uint64_t session = ((uint64_t(random_.random32()) << 32 | random_.random32()) & 0x00FFFFFFFFFFFFFFull) | uint64_t(kClientHdcp) << 56;
  in.first(kSize).fill(0);
  put_le32(in, kMarker, kValidityMarker);
  in[kClient] = kClientHdcp;
  in[kVersion] = uint8_t(kHeaderVersion), in[kVersion + 1] = uint8_t(kHeaderVersion >> 8);
  put_le64(in, kHostSession, session);
  put_le32(in, kMessageSize, uint32_t(kSize + request.size()));
  if (!in.subview(kSize).copy_from(request)) [[unlikely]] return false;
  for (uint32_t attempt = 0;; ++attempt) {
    out.first(kSize).fill(0);   // poisoned: a stale reply is not taken for a new one
    if (!gsc_.submit(ConstByteView(in), out)) [[unlikely]] return false;
    if (get_le32(ConstByteView(out), kMarker) != kValidityMarker) [[unlikely]] return false;
    if (get_le32(ConstByteView(out), kFlags) & kFlagPending) {
      if (attempt == kPendingRetries) [[unlikely]] return false;
      // Resend with the firmware's handle, later.
      for (uint64_t i = 0; i < 8; ++i) in[kGscHandle + i] = out[kGscHandle + i];
      time_.delay_us(kPendingDelayUs);
      continue;
    }
    break;
  }
  if (get_le32(ConstByteView(out), kStatus) != 0) [[unlikely]] return false;
  const uint32_t size = get_le32(ConstByteView(out), kMessageSize);
  if (size < kSize || size > sizeof(out_)) [[unlikely]] return false;
  const uint64_t payload = size - kSize;
  if (payload > reply.size()) [[unlikely]] return false;
  if (!reply.first(payload).copy_from(ConstByteView(out).subview(kSize, payload))) [[unlikely]] return false;
  *reply_size = payload;
  return true;
}

// ------------------------------------------------------------------ the transmitter
HdcpStatus IntelDisplaySklHdcp2::command(uint32_t id, const Hdcp2PortId& port, ConstByteView payload, uint32_t reply_payload,
                                         ByteView out) {
  using namespace hdcp2fw;
  if (fw_ == nullptr) [[unlikely]] return HdcpStatus::NotAvailable;
  if (payload.size() > kMaxRequest - kPrefix || reply_payload > kMaxReply - kPrefix || out.size() > reply_payload) [[unlikely]]
    return HdcpStatus::BadMessage;
  const uint64_t total = kPrefix + payload.size();
  const ByteView req = ByteView(request_).first(total);
  put_le32(req, 0, kApiVersion);
  put_le32(req, 4, id);
  put_le32(req, 8, 0);
  put_le32(req, 12, uint32_t(total - kHeaderSize));   // the length of the rest
  req[16] = port.type, req[17] = port.physical_port, req[18] = port.transcoder, req[19] = 0;
  if (!req.subview(kPrefix).copy_from(payload)) [[unlikely]] return HdcpStatus::BadMessage;
  const ByteView reply(reply_);
  reply.first(kHeaderSize).fill(0);
  uint64_t got = 0;
  if (!fw_->exchange(ConstByteView(req), reply, &got)) [[unlikely]] return HdcpStatus::FirmwareFailed;
  if (got < kPrefix + reply_payload || got > reply.size()) [[unlikely]] return HdcpStatus::BadMessage;
  if (get_le32(ConstByteView(reply), 4) != id) [[unlikely]] return HdcpStatus::BadMessage;
  if (get_le32(ConstByteView(reply), 8) != 0) [[unlikely]] return HdcpStatus::FirmwareFailed;
  if (out.size() != 0 && !out.copy_from(ConstByteView(reply).subview(kPrefix, out.size()))) [[unlikely]] return HdcpStatus::BadMessage;
  return HdcpStatus::Ok;
}

bool IntelDisplaySklHdcp2::revoked(const Hdcp2Link& link, ConstByteView id) const {
  for (const HdcpKsv& entry : link.revoked) {
    bool same = true;
    for (uint32_t i = 0; i < 5; ++i) same &= entry[i] == id[i];
    if (same) return true;
  }
  return false;
}

void IntelDisplaySklHdcp2::signalling(const Hdcp2Link& link, bool on) {
  if (!link.hdmi) return;
  if (on) r_.set_bits32(ddi_func_ctl(link.transcoder), hdcpreg::kDdiFuncHdcpSignalling);
  else r_.clear_bits32(ddi_func_ctl(link.transcoder), hdcpreg::kDdiFuncHdcpSignalling);
}

uint32_t IntelDisplaySklHdcp2::stream_status_reg(const Hdcp2Stream& s) const {
  if (info_.version >= 12) return 0x66400u + 0x100u * s.transcoder + hdcpreg::kStreamStatus2;
  constexpr uint32_t kPerPipe[4] = {0x668C0, 0x665C0, 0x666C0, 0x667C0};
  return kPerPipe[s.pipe & 3];
}

uint32_t IntelDisplaySklHdcp2::auth_stream_reg(const Hdcp2Link& link, const Hdcp2Stream& s) const {
  return 0x66F00u + 4u * (info_.version >= 12 ? s.transcoder : link.port);
}

bool IntelDisplaySklHdcp2::enabled(const Hdcp2Link& link) const {
  HdcpUnit unit;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit)) return false;
  kernel::ScopedMutex hold(lock_);
  return state_[unit.index].on;
}

uint32_t IntelDisplaySklHdcp2::seq_num_m(const Hdcp2Link& link) const {
  HdcpUnit unit;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit)) return 0;
  kernel::ScopedMutex hold(lock_);
  return state_[unit.index].seq_num_m;
}

HdcpStatus IntelDisplaySklHdcp2::ake(const Hdcp2Link& link, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st) {
  using namespace hdcp2msg;
  const ByteView msg(message_);
  // Initiate session: rtx and TxCaps for AKE_Init.
  uint8_t protocol[1] = {link.hdmi ? hdcp2fw::kProtocolHdmi : hdcp2fw::kProtocolDp};
  uint8_t init[kRBytes + kCapsBytes] = {};
  // From here on a failure closes the session: the firmware may have opened one even when its reply was unusable.
  st.session = true;
  HdcpStatus s = command(hdcp2fw::kInitiateSession, port, ConstByteView(protocol), sizeof(init), ByteView(init));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  msg[0] = kAkeInit;
  if (!msg.subview(1, sizeof(init)).copy_from(ConstByteView(init))) [[unlikely]] return HdcpStatus::BadMessage;
  s = sink.write_message(ConstByteView(msg).first(kAkeInitSize));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  // AKE_Send_Cert: certificate, rrx, RxCaps.
  uint64_t size = 0;
  s = sink.read_message(kAkeSendCert, msg, kCertTimeoutUs, &size);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  if (size != kAkeSendCertSize) [[unlikely]] return HdcpStatus::BadMessage;
  if (revoked(link, ConstByteView(msg).subview(1, kReceiverIdBytes))) [[unlikely]] return HdcpStatus::Revoked;
  const uint64_t caps = 1 + kCertBytes + kRBytes;
  if (msg[caps] != kRxCapsVersion) [[unlikely]] return HdcpStatus::NotCapable;
  st.repeater = msg[caps + 2] & kRxCapsRepeater;
  // Verify receiver cert: km stored flag, 3 reserved, then Ekpub(km) or Ekh(km) + m.
  uint8_t km[4 + kEkpubKmBytes] = {};
  s = command(hdcp2fw::kVerifyReceiverCert, port, ConstByteView(msg).subview(1, kAkeSendCertSize - 1), sizeof(km), ByteView(km));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  const bool stored = km[0] != 0;
  if (stored) {
    msg[0] = kAkeStoredKm;
    if (!msg.subview(1, kEkhKmBytes + kMBytes).copy_from(ConstByteView(km).subview(4, kEkhKmBytes + kMBytes))) [[unlikely]]
      return HdcpStatus::BadMessage;
    s = sink.write_message(ConstByteView(msg).first(kAkeStoredKmSize));
  } else {
    msg[0] = kAkeNoStoredKm;
    if (!msg.subview(1, kEkpubKmBytes).copy_from(ConstByteView(km).subview(4, kEkpubKmBytes))) [[unlikely]] return HdcpStatus::BadMessage;
    s = sink.write_message(ConstByteView(msg).first(kAkeNoStoredKmSize));
  }
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  // H'
  s = sink.read_message(kAkeSendHPrime, msg, stored ? kHPrimeStoredTimeoutUs : kHPrimeNoStoredTimeoutUs, &size);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  if (size != kAkeSendHPrimeSize) [[unlikely]] return HdcpStatus::BadMessage;
  s = command(hdcp2fw::kAkeSendHPrime, port, ConstByteView(msg).subview(1, kHPrimeBytes), 0, ByteView());
  if (s != HdcpStatus::Ok || stored) return s;
  // Pairing: the receiver's Ekh(km) for the next time.
  s = sink.read_message(kAkeSendPairingInfo, msg, kPairingTimeoutUs, &size);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  if (size != kAkeSendPairingInfoSize) [[unlikely]] return HdcpStatus::BadMessage;
  return command(hdcp2fw::kSendPairingInfo, port, ConstByteView(msg).subview(1, kEkhKmBytes), 0, ByteView());
}

HdcpStatus IntelDisplaySklHdcp2::locality(const Hdcp2PortId& port, IHdcp2Sink& sink) {
  using namespace hdcp2msg;
  const ByteView msg(message_);
  HdcpStatus s = HdcpStatus::Timeout;
  for (uint32_t attempt = 0; attempt < kLocalityTries; ++attempt) {
    uint8_t rn[kRBytes] = {};
    s = command(hdcp2fw::kInitLocalityCheck, port, ConstByteView(), sizeof(rn), ByteView(rn));
    if (s != HdcpStatus::Ok) [[unlikely]] continue;
    msg[0] = kLcInit;
    if (!msg.subview(1, kRBytes).copy_from(ConstByteView(rn))) [[unlikely]] return HdcpStatus::BadMessage;
    s = sink.write_message(ConstByteView(msg).first(kLcInitSize));
    if (s != HdcpStatus::Ok) [[unlikely]] continue;
    uint64_t size = 0;
    s = sink.read_message(kLcSendLPrime, msg, sink.hdmi() ? kLPrimeHdmiTimeoutUs : kLPrimeDpTimeoutUs, &size);
    if (s != HdcpStatus::Ok) [[unlikely]] continue;
    if (size != kLcSendLPrimeSize) [[unlikely]] {
      s = HdcpStatus::BadMessage;
      continue;
    }
    s = command(hdcp2fw::kValidateLocality, port, ConstByteView(msg).subview(1, kLPrimeBytes), 0, ByteView());
    if (s == HdcpStatus::Ok) return s;
  }
  return s;
}

HdcpStatus IntelDisplaySklHdcp2::stream_manage(const Hdcp2Link& link, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st) {
  using namespace hdcp2msg;
  if (st.seq_num_m > kSeqNumMax) [[unlikely]] return HdcpStatus::SeqNumWrapped;
  const uint32_t k = link.mst ? uint32_t(link.streams.size()) : 1u;
  if (k == 0 || k > kMaxStreams || (sink.hdmi() && k != 1)) [[unlikely]] return HdcpStatus::BadMessage;
  const ByteView msg(message_);
  msg[0] = kRepeaterAuthStreamManage;
  put_be24(msg, 1, st.seq_num_m);
  msg[4] = uint8_t(k >> 8), msg[5] = uint8_t(k);
  for (uint32_t i = 0; i < k; ++i) {
    msg[6 + 2 * i] = link.mst ? link.streams[i].stream_id : 0;
    msg[7 + 2 * i] = link.content_type;
  }
  const uint32_t manage_size = stream_manage_size(k);
  // The firmware's request: seq_num_M, M', k, the stream entries (the same bytes as the message's).
  uint8_t request[kSeqNumBytes + kMPrimeBytes + 2 + 2 * kMaxStreams] = {};
  const ByteView req(request);
  if (!req.first(kSeqNumBytes).copy_from(ConstByteView(msg).subview(1, kSeqNumBytes)) ||
      !req.subview(kSeqNumBytes + kMPrimeBytes, 2 + 2 * k).copy_from(ConstByteView(msg).subview(4, 2 + 2 * k))) [[unlikely]]
    return HdcpStatus::BadMessage;
  HdcpStatus s = sink.write_message(ConstByteView(msg).first(manage_size));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  ++st.seq_num_m;   // the receiver has seen this number: never reuse it
  uint64_t size = 0;
  s = sink.read_message(kRepeaterAuthStreamReady, msg, kStreamReadyTimeoutUs, &size);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  if (size != kRepeaterAuthStreamReadySize) [[unlikely]] return HdcpStatus::BadMessage;
  if (!req.subview(kSeqNumBytes, kMPrimeBytes).copy_from(ConstByteView(msg).subview(1, kMPrimeBytes))) [[unlikely]]
    return HdcpStatus::BadMessage;
  return command(hdcp2fw::kRepeaterAuthStreamRequest, port, ConstByteView(req).first(kSeqNumBytes + kMPrimeBytes + 2 + 2 * k), 0,
                 ByteView());
}

HdcpStatus IntelDisplaySklHdcp2::repeater(const Hdcp2Link& link, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st) {
  using namespace hdcp2msg;
  const ByteView msg(message_);
  uint64_t size = 0;
  HdcpStatus s = sink.read_message(kRepeaterAuthSendReceiverIdList, msg, kReceiverIdListTimeoutUs, &size);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  if (size < kReceiverIdListHeader) [[unlikely]] return HdcpStatus::BadMessage;
  const uint8_t rx_info[2] = {msg[1], msg[2]};
  const Hdcp2RxInfo info = hdcp2_rx_info(rx_info);
  if (info.max_devices_exceeded || info.max_cascade_exceeded) [[unlikely]] return HdcpStatus::TopologyExceeded;
  const uint64_t ids = uint64_t(info.device_count) * kReceiverIdBytes;
  if (size != kReceiverIdListHeader + ids) [[unlikely]] return HdcpStatus::BadMessage;
  const uint32_t seq_num_v = get_be24(ConstByteView(msg), 3);
  // seq_num_V starts at 0 after the AKE and only counts up; a smaller value means it wrapped.
  if ((!st.list_seen && seq_num_v != 0) || (st.list_seen && seq_num_v < st.seq_num_v)) [[unlikely]] return HdcpStatus::SeqNumWrapped;
  for (uint64_t at = 0; at < ids; at += kReceiverIdBytes) {
    if (revoked(link, ConstByteView(msg).subview(kReceiverIdListHeader + at, kReceiverIdBytes))) [[unlikely]] return HdcpStatus::Revoked;
  }
  // Verify repeater: RxInfo, seq_num_V, V', and the receiver ids in a fixed 155-byte field.
  uint8_t request[2 + kSeqNumBytes + kVPrimeBytes + hdcp2fw::kReceiverIdsBytes] = {};
  if (!ByteView(request).first(kReceiverIdListHeader - 1 + ids).copy_from(ConstByteView(msg).subview(1, kReceiverIdListHeader - 1 + ids)))
    [[unlikely]] return HdcpStatus::BadMessage;
  uint8_t verdict[1 + kVBytes] = {};
  s = command(hdcp2fw::kVerifyRepeater, port, ConstByteView(request), sizeof(verdict), ByteView(verdict));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  if (link.content_type == 1 && verdict[0] == 0) [[unlikely]] return HdcpStatus::StreamTypeRefused;
  st.list_seen = true;
  st.seq_num_v = seq_num_v;
  msg[0] = kRepeaterAuthSendAck;
  if (!msg.subview(1, kVBytes).copy_from(ConstByteView(verdict).subview(1, kVBytes))) [[unlikely]] return HdcpStatus::BadMessage;
  s = sink.write_message(ConstByteView(msg).first(kRepeaterAuthSendAckSize));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  return stream_manage(link, port, sink, st);
}

HdcpStatus IntelDisplaySklHdcp2::streams_on(const Hdcp2Link& link, State& st) {
  if (!link.mst) return HdcpStatus::Ok;
  for (const Hdcp2Stream& s : link.streams) {
    const uint8_t bit = uint8_t(1u << s.transcoder);
    if (st.streams & bit) continue;
    r_.set_bits32(ddi_func_ctl(s.transcoder), hdcpreg::kDdiFuncHdcpSelect);
    st.streams = uint8_t(st.streams | bit);
    uint32_t status = 0;
    if (!r_.poll32(stream_status_reg(s), hdcpreg::kStreamStatus2Encrypted, hdcpreg::kStreamStatus2Encrypted, time_, kStreamTimeoutUs, 1000,
                   &status)) [[unlikely]]
      return HdcpStatus::StreamTimeout;
    // The firmware's stream type: HDCP2_AUTH_STREAM bit 31 before version 30, HDCP2_STREAM_STATUS bit 30 from 30.
    const bool type1 = info_.version >= 30 ? (status & hdcpreg::kStreamStatus2Type) != 0 : (r_.read32(auth_stream_reg(link, s)) >> 31) != 0;
    if (type1 != (link.content_type == 1)) [[unlikely]] return HdcpStatus::StreamTypeRefused;
  }
  return HdcpStatus::Ok;
}

HdcpStatus IntelDisplaySklHdcp2::attempt(const Hdcp2Link& link, const HdcpUnit& unit, const Hdcp2PortId& port, IHdcp2Sink& sink,
                                         State& st) {
  using namespace hdcp2msg;
  st = State{};
  hdcp_set_line_rekeying(r_, info_, link.transcoder, link.hdmi, true);   // HDCP 2.x on HDMI: no line rekeying
  HdcpStatus s = ake(link, port, sink, st);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  s = locality(port, sink);
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  // Session key.
  uint8_t ks[kEdkeyKsBytes + kRivBytes] = {};
  s = command(hdcp2fw::kGetSessionKey, port, ConstByteView(), sizeof(ks), ByteView(ks));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  const ByteView msg(message_);
  msg[0] = kSkeSendEks;
  if (!msg.subview(1, sizeof(ks)).copy_from(ConstByteView(ks))) [[unlikely]] return HdcpStatus::BadMessage;
  s = sink.write_message(ConstByteView(msg).first(kSkeSendEksSize));
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  st.ske_us = time_.now_us();
  if (!sink.write_stream_type(link.content_type)) [[unlikely]] return HdcpStatus::AuxFailed;
  if (st.repeater) {
    s = repeater(link, port, sink, st);
    if (s != HdcpStatus::Ok) [[unlikely]] return s;
  }
  const uint8_t type[1] = {link.content_type};
  s = command(hdcp2fw::kEnableAuth, port, ConstByteView(type), 0, ByteView());
  if (s != HdcpStatus::Ok) [[unlikely]] return s;
  // At least 200 ms after SKE before the signalling, then the encryption.
  const uint64_t since = time_.now_us() - st.ske_us;
  if (since < kSkeToSignallingUs) time_.delay_us(kSkeToSignallingUs - since);
  signalling(link, true);
  const uint32_t status = unit.base + hdcpreg::kStatus2;
  const uint32_t now = r_.read32(status);
  if (now == 0xFFFFFFFFu) [[unlikely]] return HdcpStatus::DeviceNotAnswering;
  if (!(now & hdcpreg::kStatus2LinkAuthenticated)) [[unlikely]] return HdcpStatus::NotAuthenticated;
  r_.set_bits32(unit.base + hdcpreg::kCtl2, hdcpreg::kCtl2LinkEncryptionRequest);
  st.encrypting = true;
  if (!r_.poll32(status, hdcpreg::kStatus2LinkEncrypting, hdcpreg::kStatus2LinkEncrypting, time_, kEncryptTimeoutUs, 1000)) [[unlikely]]
    return HdcpStatus::EncryptTimeout;
  return streams_on(link, st);
}

HdcpStatus IntelDisplaySklHdcp2::teardown(const Hdcp2Link& link, const HdcpUnit& unit, const Hdcp2PortId& port, State& st) {
  bool timeout = false;
  for (uint8_t t = 0; t <= kTranscoderD; ++t) {
    if (st.streams & (1u << t)) r_.clear_bits32(ddi_func_ctl(t), hdcpreg::kDdiFuncHdcpSelect);
  }
  if (st.encrypting || (r_.read32(unit.base + hdcpreg::kCtl2) & hdcpreg::kCtl2LinkEncryptionRequest)) {
    r_.clear_bits32(unit.base + hdcpreg::kCtl2, hdcpreg::kCtl2LinkEncryptionRequest);
    timeout = !r_.poll32(unit.base + hdcpreg::kStatus2, hdcpreg::kStatus2LinkEncrypting, 0, time_, kEncryptTimeoutUs, 1000);
  }
  if (link.hdmi) {
    time_.delay_us(kSignallingOffDelayUs);
    signalling(link, false);
  }
  if (st.session) (void)command(hdcp2fw::kCloseSession, port, ConstByteView(), 0, ByteView());   // nothing else to do if it fails
  st = State{};
  return timeout ? HdcpStatus::DisableTimeout : HdcpStatus::Ok;
}

HdcpStatus IntelDisplaySklHdcp2::enable(const Hdcp2Link& link, IHdcp2Sink& sink) {
  if (!hdcp2_available(info_, link.port, link.edp) || fw_ == nullptr || !fw_->ready()) [[unlikely]] return HdcpStatus::NotAvailable;
  HdcpUnit unit;
  Hdcp2PortId port;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit) || !hdcp2_port_id(info_, link.port, link.transcoder, &port)) [[unlikely]]
    return HdcpStatus::NoSuchUnit;
  if (link.content_type > 1 || link.hdmi != sink.hdmi()) [[unlikely]] return HdcpStatus::BadMessage;
  if (link.mst) {
    if (link.streams.size() == 0 || link.streams.size() > 4) [[unlikely]] return HdcpStatus::NoSuchUnit;
    for (const Hdcp2Stream& s : link.streams) {
      if (s.transcoder > kTranscoderD || !info_.has_transcoder(s.transcoder) || s.pipe > 3) [[unlikely]] return HdcpStatus::NoSuchUnit;
    }
  }
  kernel::ScopedMutex hold(lock_);
  State& st = state_[unit.index];
  if (st.on) {
    // A link already encrypting: new MST streams (a repeater learns the new stream list first).
    HdcpStatus s = HdcpStatus::Ok;
    if (st.repeater && link.mst) s = stream_manage(link, port, sink, st);
    if (s == HdcpStatus::Ok) s = streams_on(link, st);
    return s;
  }
  bool capable = false, rep = false;
  if (!sink.read_caps(&capable, &rep)) [[unlikely]] return HdcpStatus::AuxFailed;
  if (!capable) [[unlikely]] return HdcpStatus::NotCapable;
  HdcpStatus s = HdcpStatus::FirmwareFailed;
  for (uint32_t a = 0; a < kAttempts; ++a) {
    s = attempt(link, unit, port, sink, st);
    if (s == HdcpStatus::Ok) {
      st.on = true;
      return s;
    }
    (void)teardown(link, unit, port, st);
  }
  return s;
}

HdcpStatus IntelDisplaySklHdcp2::check_link(const Hdcp2Link& link, IHdcp2Sink& sink) {
  HdcpUnit unit;
  Hdcp2PortId port;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit) || !hdcp2_port_id(info_, link.port, link.transcoder, &port)) [[unlikely]]
    return HdcpStatus::NoSuchUnit;
  kernel::ScopedMutex hold(lock_);
  State& st = state_[unit.index];
  if (!st.on) return HdcpStatus::NotEnabled;
  const uint32_t status = r_.read32(unit.base + hdcpreg::kStatus2);
  if (status == 0xFFFFFFFFu) [[unlikely]] return HdcpStatus::DeviceNotAnswering;
  bool good = (status & hdcpreg::kStatus2LinkEncrypting) != 0;
  Hdcp2RxStatus rx;
  if (good) good = sink.read_rx_status(&rx) && !rx.reauth_request && !rx.link_failure;
  if (good && rx.ready && st.repeater) {
    // A topology change: only the repeater step again.
    good = repeater(link, port, sink, st) == HdcpStatus::Ok;
  }
  if (good) return HdcpStatus::Ok;
  (void)teardown(link, unit, port, st);
  HdcpStatus s = HdcpStatus::LinkFailed;
  for (uint32_t a = 0; a < kAttempts; ++a) {
    s = attempt(link, unit, port, sink, st);
    if (s == HdcpStatus::Ok) {
      st.on = true;
      return s;
    }
    (void)teardown(link, unit, port, st);
  }
  return s;
}

HdcpStatus IntelDisplaySklHdcp2::disable(const Hdcp2Link& link) {
  HdcpUnit unit;
  Hdcp2PortId port;
  if (!hdcp_unit(info_, link.port, link.transcoder, &unit) || !hdcp2_port_id(info_, link.port, link.transcoder, &port)) [[unlikely]]
    return HdcpStatus::NoSuchUnit;
  kernel::ScopedMutex hold(lock_);
  State& st = state_[unit.index];
  if (!st.on) return HdcpStatus::NotEnabled;
  return teardown(link, unit, port, st);
}

}  // namespace hardware::intel_display_skl

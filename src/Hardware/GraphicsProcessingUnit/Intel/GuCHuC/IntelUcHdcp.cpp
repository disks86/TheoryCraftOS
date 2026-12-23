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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHdcp.hpp"

namespace hardware::intel_uc {

namespace {

// Reply data sizes after the port (2.2).
constexpr uint32_t kNoData[] = {0};
constexpr uint32_t kAkeInitReply[] = {kHdcpRtxBytes + kHdcpCapsBytes};
// km stored: flag, 3 reserved, e_kh_km, m; not stored: flag, 3 reserved, e_kpub_km.
constexpr uint32_t kCertStored = 4 + kHdcpEkhKmBytes + kHdcpMBytes, kCertNotStored = 4 + kHdcpEkpubKmBytes;
constexpr uint32_t kCertReply[] = {kCertStored, kCertNotStored};
constexpr uint32_t kRnReply[] = {kHdcpRnBytes};
constexpr uint32_t kSessionKeyReply[] = {kHdcpEdkeyKsBytes + kHdcpRivBytes};
constexpr uint32_t kRepeaterReply[] = {1 + kHdcpVHalfBytes};

void copy_out(uint8_t* out, uint32_t size, ConstByteView from) { (void)ByteView(out, size).copy_from(from.first(size)); }

}  // namespace

const char* uc_hdcp_firmware_status_name(uint32_t status) {
  switch (status) {
    case kHdcpStatusSuccess: return "success";
    case kHdcpStatusInternal: return "internal error";
    case kHdcpStatusUnknown: return "unknown error";
    case kHdcpStatusWrongApi: return "wrong API version";
    case kHdcpStatusInvalidFunction: return "invalid function";
    case kHdcpStatusInvalidLength: return "invalid buffer length";
    case kHdcpStatusInvalidParams: return "invalid parameters";
    case kHdcpStatusAuthFailed: return "authentication failed";
    case kHdcpStatusCertFailed: return "receiver certificate failed";
    case kHdcpStatusRevoked: return "receiver revoked";
    case kHdcpStatusHPrimeMismatch: return "H' mismatch";
    case kHdcpStatusTopologyTooLarge: return "topology too large";
    case kHdcpStatusVPrimeMismatch: return "V' mismatch";
    case kHdcpStatusLPrimeMismatch: return "L' mismatch";
    case kHdcpStatusLocalityExhausted: return "locality check attempts exhausted";
    case kHdcpStatusInvalidPort: return "invalid port";
    case kHdcpStatusNotIntegratedPort: return "not an integrated port";
    case kHdcpStatusSinkNotCapable: return "sink not HDCP capable";
    case kHdcpStatusInvalidStreamCount: return "invalid stream count";
    default: return status >= 0x6000 && status <= 0x6042 ? "HDCP error" : "unknown";
  }
}

const char* uc_hdcp_status_name(UcHdcpStatus status) {
  switch (status) {
    case UcHdcpStatus::Ok: return "ok";
    case UcHdcpStatus::NotReady: return "not ready";
    case UcHdcpStatus::TransportError: return "transport error";
    case UcHdcpStatus::Pending: return "still pending";
    case UcHdcpStatus::BadReply: return "bad reply";
    case UcHdcpStatus::FirmwareStatus: return "firmware error";
    case UcHdcpStatus::BadArgument: return "bad argument";
    case UcHdcpStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

UcHdcpPort uc_hdcp_port(uint8_t display_version, uint8_t ddi_index, UcHdcpTranscoder transcoder) {
  UcHdcpPort port;
  if (display_version < 12) {
    port.physical_port = ddi_index;
    return port;
  }
  switch (transcoder) {
    case UcHdcpTranscoder::A:
    case UcHdcpTranscoder::B:
    case UcHdcpTranscoder::C:
    case UcHdcpTranscoder::D: port.transcoder = static_cast<uint8_t>(0x10 + static_cast<uint8_t>(transcoder)); break;
    case UcHdcpTranscoder::Edp: port.transcoder = 1; break;
    case UcHdcpTranscoder::Dsi0: port.transcoder = 2; break;
    case UcHdcpTranscoder::Dsi1: port.transcoder = 3; break;
  }
  return port;
}

bool uc_hdcp_write_request(ByteWriter& out, uint32_t command, const UcHdcpPort& port, ConstByteView data) {
  if (data.size() > kHdcpMaxMessageBytes - kHdcpHeaderBytes - kHdcpPortBytes) [[unlikely]] return false;
  out.le32(kHdcpApiVersion);
  out.le32(command);
  out.le32(0);   // status
  out.le32(kHdcpPortBytes + static_cast<uint32_t>(data.size()));
  out.u8(port.type);
  out.u8(port.physical_port);
  out.u8(port.transcoder);
  out.u8(0);
  out.bytes(data);
  return out.ok();
}

bool uc_hdcp_read_reply(ConstByteView bytes, UcHdcpReply* out) {
  if (bytes.size() < kHdcpHeaderBytes + kHdcpPortBytes) [[unlikely]] return false;
  ByteReader reader(bytes);
  out->api = reader.le32();
  out->command = reader.le32();
  out->status = reader.le32();
  out->length = reader.le32();
  if (out->length < kHdcpPortBytes || out->length > reader.remaining()) [[unlikely]] return false;
  out->port.type = reader.u8();
  out->port.physical_port = reader.u8();
  out->port.transcoder = reader.u8();
  (void)reader.u8();
  out->data = reader.take(out->length - kHdcpPortBytes);
  return reader.ok();
}

UcHdcpStatus UcHdcpGscTransport::exchange(ConstByteView request, ByteView reply, uint32_t* reply_bytes) {
  if (gsc_.state() != UcGscState::Running) return UcHdcpStatus::NotReady;
  uint8_t bytes[8];
  if (!random_.fill(ByteView(bytes))) [[unlikely]] return UcHdcpStatus::TransportError;
  ByteReader reader{ConstByteView(bytes)};
  const uint64_t session = reader.le64() & ((uint64_t{1} << 56) - 1);
  switch (gsc_.exchange_message(kGscClientHdcp, session, request, reply, reply_bytes, kHdcpGscAttempts)) {
    case UcGscStatus::Ok: return UcHdcpStatus::Ok;
    case UcGscStatus::NotLoaded:
    case UcGscStatus::NotSupported: return UcHdcpStatus::NotReady;
    case UcGscStatus::Pending: return UcHdcpStatus::Pending;
    case UcGscStatus::OutOfMemory: return UcHdcpStatus::OutOfMemory;
    case UcGscStatus::BadReply:
    case UcGscStatus::MessageTooLarge: return UcHdcpStatus::BadReply;
    default: return UcHdcpStatus::TransportError;
  }
}

uint32_t UcHdcp::last_firmware_status() {
  kernel::ScopedMutex guard(mutex_);
  return last_status_;
}

UcHdcpStatus UcHdcp::call_locked(uint32_t command, const UcHdcpPort& port, ConstByteView data, ArrayView<const uint32_t> reply_sizes,
                                 ConstByteView* out) {
  ByteWriter writer{ByteView(request_)};
  if (!uc_hdcp_write_request(writer, command, port, data)) [[unlikely]] return UcHdcpStatus::BadArgument;
  uint32_t received = 0;
  const ByteView reply_buffer(reply_);
  const UcHdcpStatus sent = transport_.exchange(ConstByteView(ByteView(request_).first(writer.position())), reply_buffer, &received);
  if (sent != UcHdcpStatus::Ok) [[unlikely]] return sent;
  if (received > reply_buffer.size()) [[unlikely]] return UcHdcpStatus::BadReply;
  UcHdcpReply reply;
  if (!uc_hdcp_read_reply(ConstByteView(reply_buffer.first(received)), &reply)) [[unlikely]] return UcHdcpStatus::BadReply;
  if (reply.api != kHdcpApiVersion || reply.command != command) [[unlikely]] return UcHdcpStatus::BadReply;
  last_status_ = reply.status;
  // A failure reply may carry only the header and port.
  if (reply.status != kHdcpStatusSuccess) [[unlikely]] return UcHdcpStatus::FirmwareStatus;
  bool size_ok = false;
  for (uint32_t size : reply_sizes) size_ok |= reply.data.size() == size;
  if (!size_ok) [[unlikely]] return UcHdcpStatus::BadReply;
  *out = reply.data;
  return UcHdcpStatus::Ok;
}

UcHdcpStatus UcHdcp::initiate_session(const UcHdcpPort& port, UcHdcpProtocol protocol, UcHdcpAkeInit* out) {
  kernel::ScopedMutex guard(mutex_);
  const uint8_t request[1] = {static_cast<uint8_t>(protocol)};
  ConstByteView reply;
  const UcHdcpStatus status = call_locked(kHdcpInitiateSession, port, ConstByteView(request), ArrayView<const uint32_t>(kAkeInitReply), &reply);
  if (status != UcHdcpStatus::Ok) [[unlikely]] return status;
  copy_out(out->r_tx, kHdcpRtxBytes, reply);
  copy_out(out->tx_caps, kHdcpCapsBytes, reply.subview(kHdcpRtxBytes));
  return UcHdcpStatus::Ok;
}

UcHdcpStatus UcHdcp::verify_receiver_cert(const UcHdcpPort& port, ConstByteView certificate, ConstByteView r_rx, ConstByteView rx_caps,
                                          UcHdcpKm* out) {
  if (certificate.size() != kHdcpCertBytes || r_rx.size() != kHdcpRrxBytes || rx_caps.size() != kHdcpCapsBytes) [[unlikely]] {
    return UcHdcpStatus::BadArgument;
  }
  kernel::ScopedMutex guard(mutex_);
  ByteWriter data{ByteView(data_)};
  data.bytes(certificate);
  data.bytes(r_rx);
  data.bytes(rx_caps);
  ConstByteView reply;
  const UcHdcpStatus status = call_locked(kHdcpVerifyReceiverCert, port, ConstByteView(ByteView(data_).first(data.position())),
                                          ArrayView<const uint32_t>(kCertReply), &reply);
  if (status != UcHdcpStatus::Ok) [[unlikely]] return status;
  // The flag must agree with the length the firmware chose.
  const bool stored = reply[0] != 0;
  if (stored != (reply.size() == kCertStored)) [[unlikely]] return UcHdcpStatus::BadReply;
  *out = UcHdcpKm();
  out->km_stored = stored;
  if (stored) {
    copy_out(out->e_kh_km, kHdcpEkhKmBytes, reply.subview(4));
    copy_out(out->m, kHdcpMBytes, reply.subview(4 + kHdcpEkhKmBytes));
  } else {
    copy_out(out->e_kpub_km, kHdcpEkpubKmBytes, reply.subview(4));
  }
  return UcHdcpStatus::Ok;
}

UcHdcpStatus UcHdcp::verify_h_prime(const UcHdcpPort& port, ConstByteView h_prime) {
  if (h_prime.size() != kHdcpHPrimeBytes) [[unlikely]] return UcHdcpStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  return call_locked(kHdcpSendHPrime, port, h_prime, ArrayView<const uint32_t>(kNoData), &reply);
}

UcHdcpStatus UcHdcp::store_pairing_info(const UcHdcpPort& port, ConstByteView e_kh_km) {
  if (e_kh_km.size() != kHdcpEkhKmBytes) [[unlikely]] return UcHdcpStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  return call_locked(kHdcpSendPairingInfo, port, e_kh_km, ArrayView<const uint32_t>(kNoData), &reply);
}

UcHdcpStatus UcHdcp::initiate_locality_check(const UcHdcpPort& port, uint8_t (&r_n)[kHdcpRnBytes]) {
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  const UcHdcpStatus status = call_locked(kHdcpInitLocalityCheck, port, ConstByteView(), ArrayView<const uint32_t>(kRnReply), &reply);
  if (status != UcHdcpStatus::Ok) [[unlikely]] return status;
  copy_out(r_n, kHdcpRnBytes, reply);
  return UcHdcpStatus::Ok;
}

UcHdcpStatus UcHdcp::verify_l_prime(const UcHdcpPort& port, ConstByteView l_prime) {
  if (l_prime.size() != kHdcpLPrimeBytes) [[unlikely]] return UcHdcpStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  return call_locked(kHdcpValidateLocality, port, l_prime, ArrayView<const uint32_t>(kNoData), &reply);
}

UcHdcpStatus UcHdcp::get_session_key(const UcHdcpPort& port, UcHdcpSessionKey* out) {
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  const UcHdcpStatus status = call_locked(kHdcpGetSessionKey, port, ConstByteView(), ArrayView<const uint32_t>(kSessionKeyReply), &reply);
  if (status != UcHdcpStatus::Ok) [[unlikely]] return status;
  copy_out(out->e_dkey_ks, kHdcpEdkeyKsBytes, reply);
  copy_out(out->r_iv, kHdcpRivBytes, reply.subview(kHdcpEdkeyKsBytes));
  return UcHdcpStatus::Ok;
}

UcHdcpStatus UcHdcp::verify_repeater(const UcHdcpPort& port, ConstByteView rx_info, ConstByteView seq_num_v, ConstByteView v_prime_high,
                                     ConstByteView receiver_ids, UcHdcpRepeaterAck* out) {
  constexpr uint32_t kIdsBytes = kHdcpReceiverIdBytes * kHdcpMaxReceivers;
  if (rx_info.size() != kHdcpRxInfoBytes || seq_num_v.size() != kHdcpSeqNumBytes || v_prime_high.size() != kHdcpVHalfBytes ||
      receiver_ids.size() > kIdsBytes || receiver_ids.size() % kHdcpReceiverIdBytes != 0) [[unlikely]] {
    return UcHdcpStatus::BadArgument;
  }
  kernel::ScopedMutex guard(mutex_);
  ByteWriter data{ByteView(data_)};
  data.bytes(rx_info);
  data.bytes(seq_num_v);
  data.bytes(v_prime_high);
  data.bytes(receiver_ids);
  data.zeros(kIdsBytes - receiver_ids.size());
  ConstByteView reply;
  const UcHdcpStatus status = call_locked(kHdcpVerifyRepeater, port, ConstByteView(ByteView(data_).first(data.position())),
                                          ArrayView<const uint32_t>(kRepeaterReply), &reply);
  if (status != UcHdcpStatus::Ok) [[unlikely]] return status;
  out->content_type_supported = reply[0] != 0;
  copy_out(out->v_low, kHdcpVHalfBytes, reply.subview(1));
  return UcHdcpStatus::Ok;
}

UcHdcpStatus UcHdcp::verify_m_prime(const UcHdcpPort& port, ConstByteView seq_num_m, ConstByteView m_prime, ArrayView<const UcHdcpStream> streams) {
  constexpr uint64_t kFixed = kHdcpSeqNumBytes + kHdcpMPrimeBytes + 2;
  if (seq_num_m.size() != kHdcpSeqNumBytes || m_prime.size() != kHdcpMPrimeBytes || streams.size() > 0xFFFF ||
      streams.size() > (kHdcpMaxMessageBytes - kHdcpHeaderBytes - kHdcpPortBytes - kFixed) / 2) [[unlikely]] {
    return UcHdcpStatus::BadArgument;
  }
  kernel::ScopedMutex guard(mutex_);
  ByteWriter data{ByteView(data_)};
  data.bytes(seq_num_m);
  data.bytes(m_prime);
  data.be16(static_cast<uint16_t>(streams.size()));
  for (const UcHdcpStream& stream : streams) {
    data.u8(stream.stream_id);
    data.u8(stream.type);
  }
  ConstByteView reply;
  return call_locked(kHdcpRepeaterStreamManagement, port, ConstByteView(ByteView(data_).first(data.position())),
                     ArrayView<const uint32_t>(kNoData), &reply);
}

UcHdcpStatus UcHdcp::enable_authentication(const UcHdcpPort& port, uint8_t stream_type) {
  kernel::ScopedMutex guard(mutex_);
  const uint8_t request[1] = {stream_type};
  ConstByteView reply;
  return call_locked(kHdcpEnableAuth, port, ConstByteView(request), ArrayView<const uint32_t>(kNoData), &reply);
}

UcHdcpStatus UcHdcp::close_session(const UcHdcpPort& port) {
  kernel::ScopedMutex guard(mutex_);
  ConstByteView reply;
  return call_locked(kHdcpCloseSession, port, ConstByteView(), ArrayView<const uint32_t>(kNoData), &reply);
}

}  // namespace hardware::intel_uc

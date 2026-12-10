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

#include "Network/Vpn/Eap/EapTlsPeer.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsSession.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/StreamPipe.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::eap {

namespace {

// EAP-TLS and PEAP flags (RFC 5216 3.1, [MS-PEAP] 2.2.2); the low three bits of PEAP's are its version, the one agreed in every
// response (3.2.5.2; draft-josefsson-pppext-eap-tls-eap-05 3.1).
constexpr uint8_t kFlagLength = 0x80, kFlagMore = 0x40, kFlagStart = 0x20, kVersionMask = 0x07;
// TLVs of the EAP TLV Extensions method ([MS-PEAP] 2.2.4, 2.2.8.1).
constexpr uint16_t kTlvMandatory = 0x8000, kTlvTypeMask = 0x3FFF;
constexpr uint16_t kTlvResult = 3, kTlvCryptobinding = 12;
constexpr uint16_t kResultSuccess = 1, kResultFailure = 2;
constexpr uint32_t kCryptobindingTlvBytes = 60;   // the 4-byte header and the 56-byte value
// The Microsoft Expanded Types ([MS-PEAP] 2.2.8.2, 2.2.8.3).
constexpr uint32_t kVendorMicrosoft = 311, kVendorTypeSoh = 0x21, kVendorTypeCapabilities = 0x22;
constexpr uint32_t kCapabilityFragmentation = 1;   // the F bit: bit 31 of the field, its lowest bit in network order
constexpr uint32_t kTls13 = 0x0304;

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

uint16_t load_be16(ConstByteView v, uint64_t at) { return static_cast<uint16_t>((uint16_t{v[at]} << 8) | v[at + 1]); }

}  // namespace

// ------------------------------------------------------------------------------------------------- [MS-PEAP] arithmetic

namespace peap {

bool prf_plus(ConstByteView key, ConstByteView seed, ByteView out) {
  // 3.1.5.5.2.2: "This is the PRF+ algorithm ... valid only when LEN < 256 and n < 256"; the two bytes after n are zero for PEAPv0.
  constexpr uint32_t kSeedMax = 128;
  if (seed.size() > kSeedMax || out.size() > 255u * 20u) [[unlikely]] return false;
  uint8_t input[20 + kSeedMax + 3];
  uint8_t t[20];
  uint64_t done = 0;
  for (uint32_t n = 1; done < out.size(); ++n) {
    ByteWriter w{ByteView(input)};
    if (n > 1) w.bytes(ConstByteView(t));
    w.bytes(seed);
    w.u8(static_cast<uint8_t>(n));
    w.u8(0);
    w.u8(0);
    if (!w.ok()) [[unlikely]] return false;
    crypto::hmac(crypto::HashKind::Sha1, key, w.written(), t);
    const uint64_t take = out.size() - done < 20 ? out.size() - done : 20;
    out.subview(done, take).copy_from(ConstByteView(t, take));
    done += take;
  }
  wipe(ByteView(t));
  wipe(ByteView(input));
  return true;
}

bool compound_keys(ConstByteView tk, const uint8_t (&isk)[32], uint8_t (&ipmk)[40], uint8_t (&cmk)[20]) {
  // 3.1.5.5.2.2: TempKey = the first 40 octets of TK; IPMK Seed = "Inner Methods Compound Keys" | ISK; IPMK | CMK = PRF+(TempKey, Seed, 60).
  static constexpr char kLabel[] = "Inner Methods Compound Keys";
  if (tk.size() < 40) [[unlikely]] return false;
  uint8_t seed[sizeof kLabel - 1 + 32];
  ByteView(seed).first(sizeof kLabel - 1).copy_from(StringView(kLabel, sizeof kLabel - 1).bytes());
  ByteView(seed).subview(sizeof kLabel - 1).copy_from(ConstByteView(isk));
  uint8_t both[60];
  const bool ok = prf_plus(tk.first(40), ConstByteView(seed), ByteView(both));
  if (ok) {
    ByteView(ipmk).copy_from(ConstByteView(both).first(40));
    ByteView(cmk).copy_from(ConstByteView(both).subview(40, 20));
  }
  wipe(ByteView(both));
  wipe(ByteView(seed));
  return ok;
}

bool compound_mac(const uint8_t (&cmk)[20], ConstByteView tlv, uint8_t eap_type, ConstByteView outer_tlvs, uint8_t (&mac)[20]) {
  // 3.1.5.5.1: the 60-byte Cryptobinding TLV with its Compound_MAC zeroed, the EAP type (25), then the Outer TLVs.
  if (tlv.size() != kCryptobindingTlvBytes || outer_tlvs.size() > TlsPeer::kMaxOuterTlvs) [[unlikely]] return false;
  uint8_t data[kCryptobindingTlvBytes + 1 + TlsPeer::kMaxOuterTlvs];
  ByteWriter w{ByteView(data)};
  w.bytes(tlv.first(kCryptobindingTlvBytes - 20));
  w.zeros(20);
  w.u8(eap_type);
  w.bytes(outer_tlvs);
  if (!w.ok()) [[unlikely]] return false;
  crypto::hmac(crypto::HashKind::Sha1, ConstByteView(cmk), w.written(), mac);
  return true;
}

bool session_key(const uint8_t (&ipmk)[40], uint8_t (&csk)[128]) {
  // 3.1.5.7: "the string "Session Key Generating Function" appended with a NULL(0x00) byte" (the sizeof below takes the NUL along).
  static constexpr char kLabel[] = "Session Key Generating Function";
  return prf_plus(ConstByteView(ipmk), StringView(kLabel, sizeof kLabel).bytes(), ByteView(csk));
}

}  // namespace peap

// ------------------------------------------------------------------------------------------------- the TLS client over EAP

struct TlsPeer::Tls {
  SharedPointer<StreamPipe> pipe;
  UniquePointer<TlsSocket> socket;
};

TlsPeer::TlsPeer(allocators::IAllocator& allocator, const TlsPeerConfig& config)
    : allocator_(allocator), config_(config), in_(allocator), out_(allocator), outer_tlvs_(allocator), scratch_(allocator), error_text_(allocator),
      description_(allocator) {
  if (config_.fragment_bytes < 200) config_.fragment_bytes = 200;
  if (config_.fragment_bytes > 16384) config_.fragment_bytes = 16384;
}

TlsPeer::~TlsPeer() {
  // (A conversation that started and did not end in success, whatever ended it (the inner method's failure, which the carrier sees first,
  // a cancelled sign-in, a lost server), leaves no session to resume: RFC 9190 5.7.)
  if (method_ != 0 && !have_msk_) forget_session();
  wipe(ByteView(isk_));
  wipe(ByteView(msk_));
  wipe(ByteView(ipmk_));
}

TlsPeer::Status TlsPeer::fail(TunnelError e, StringView why) {
  if (error_ == TunnelError::None) {
    error_ = e;
    (void)error_text_.assign(why);
  }
  return Status::Failed;
}

bool TlsPeer::begin(uint8_t type) {
  method_ = type;
  peap_ = Peap::Phase1;
  in_.clear();
  in_expected_ = 0;
  out_.clear();
  out_at_ = 0;
  outer_tlvs_.clear();
  server_checked_ = success_indication_ = crypto_bound_ = inner_failed_ = have_msk_ = resumed_ = fast_reconnect_ = ttls_started_ = false;
  tls_version_ = 0;
  peap_version_ = 0;
  inner_tls_ = UniquePointer<TlsPeer>();
  wipe(ByteView(isk_));
  wipe(ByteView(msk_));
  wipe(ByteView(ipmk_));
  tls_ = UniquePointer<Tls>();   // (an earlier session is dropped first: RFC 5216 2.1.1, [MS-PEAP] 3.2.5.2 "reset the TLS session")
  tls_ = UniquePointer<Tls>::make(allocator_);
  if (!tls_) [[unlikely]] return false;
  tls_->pipe = SharedPointer<StreamPipe>::make(allocator_, allocator_);
  if (!tls_->pipe || !tls_->pipe->initialize(kMaxMessage)) [[unlikely]] return false;
  TlsConfig c;
  // The server's certificate is judged by IServerCheck once the handshake shows it (pump()): EAP servers are named by the profile, not
  // by an address this end connected to, and are often signed by a private CA that only the user can vouch for.
  c.server_name = nullptr;
  c.skip_hostname_check = true;
  c.verify_certificates = false;
  c.clock = config_.wall_clock;
  c.clock_context = config_.wall_clock_context;
  c.random = config_.random;
  c.handshake_timeout_ms = config_.handshake_timeout_ms;
  c.client_identity = config_.identity;
  if (config_.sessions && config_.session_name && config_.session_name[0]) {
    c.sessions = config_.sessions;
    c.session_name = config_.session_name;
  }
  SharedPointer<ITcpSocket> inner = tls_->pipe;
  tls_->socket = UniquePointer<TlsSocket>::make(allocator_, *config_.transport, allocator_, c, static_cast<SharedPointer<ITcpSocket>&&>(inner));
  return static_cast<bool>(tls_->socket);
}

TlsPeer::Status TlsPeer::request(uint8_t type, uint8_t identifier, ConstByteView data, ByteBuffer* response) {
  response->clear();
  if (error_ != TunnelError::None) return Status::Failed;
  if (!config_.transport || !config_.random || !config_.server_check || (type == kTypePeap && !config_.inner) || (type == kTypeTtls && !config_.ttls)) [[unlikely]]
    return fail(TunnelError::Internal, "the EAP-TLS client was not given what it needs");
  if (type != kTypeTls && type != kTypePeap && type != kTypeTtls) [[unlikely]] return Status::Ignore;
  if (type == kTypeTls && !config_.identity) [[unlikely]]
    return fail(TunnelError::Configuration, "the server asks for EAP-TLS, which needs this computer's certificate (cert and private_key)");
  identifier_ = identifier;
  ByteReader r(data);
  const uint8_t flags = r.u8();
  const uint32_t total = (flags & kFlagLength) ? r.be32() : 0;
  if (!r.ok()) [[unlikely]] return Status::Ignore;   // ([MS-PEAP] 3.1.5.1: silently discarded)
  const ConstByteView piece = r.rest();
  if (flags & kFlagStart) {
    // The server starts (or starts again): a new TLS session. A PEAP start packet's data is its Outer TLVs (2.2.6.2).
    if (type == kTypePeap && piece.size() > kMaxOuterTlvs) [[unlikely]] return fail(TunnelError::Protocol, "the PEAP server's start packet is too long");
    if (!begin(type)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (type == kTypePeap && !outer_tlvs_.append(piece)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (type == kTypePeap) {
      // The server names the highest version it speaks; this end answers with the lower of it and its own (draft-josefsson-pppext-
      // eap-tls-eap-05 3.1, [MS-PEAP] 3.2.5.2), and a server that does not take that ends EAP.
      const uint8_t offered = flags & kVersionMask, mine = config_.peap_max_version > 1 ? 1 : config_.peap_max_version;
      peap_version_ = offered < mine ? offered : mine;
    }
    return pump(response);
  }
  if (!tls_) [[unlikely]] return fail(TunnelError::Protocol, "EAP-TLS data came before the server started EAP-TLS");
  if (type != method_) [[unlikely]] return fail(TunnelError::Protocol, "the server changed EAP methods in the middle of a TLS conversation");
  if (out_at_ < out_.size()) {
    // This end is sending a fragmented message: an empty request acknowledges a fragment and asks for the next (RFC 5216 2.1.5).
    if (!piece.empty() || (flags & kFlagMore)) [[unlikely]] return fail(TunnelError::Protocol, "the EAP-TLS server sent data while this end was sending fragments");
    return send_fragment(response);
  }
  return take_input(flags, total, piece, response);
}

TlsPeer::Status TlsPeer::take_input(uint8_t flags, uint32_t total, ConstByteView piece, ByteBuffer* response) {
  if ((flags & kFlagLength) && in_.size() == 0) {
    if (total == 0 || total > kMaxMessage) [[unlikely]] return fail(TunnelError::Protocol, "the EAP-TLS server's message is too long");
    in_expected_ = total;
  }
  if (piece.size() > kMaxMessage - in_.size() || (in_expected_ && piece.size() > in_expected_ - in_.size())) [[unlikely]]
    return fail(TunnelError::Protocol, "the EAP-TLS server's fragments are longer than the message");
  if (!in_.append(piece)) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  if (flags & kFlagMore) return empty_response(response);   // (an acknowledgement: RFC 5216 2.1.5, [MS-PEAP] 3.1.5.2.1)
  if (in_expected_ && in_.size() != in_expected_) [[unlikely]] return fail(TunnelError::Protocol, "the EAP-TLS server's fragments do not add up to the message length");
  if (!tls_->pipe->put(in_.view())) [[unlikely]] return fail(TunnelError::Protocol, "the EAP-TLS server sent more than fits");
  in_.clear();
  in_expected_ = 0;
  return pump(response);
}

// Lets TLS work on what came; then the server's certificate (once), the application data (EAP-TLS: the success indication; PEAP: phase
// 2), and the answer: what TLS sends, in fragments, or an empty response.
TlsPeer::Status TlsPeer::pump(ByteBuffer* response) {
  TlsSocket& tls = *tls_->socket;
  scratch_.clear();
  uint8_t chunk[1024];
  for (uint32_t n; (n = tls.receive(ByteView(chunk))) > 0;)
    if (!scratch_.append(ConstByteView(chunk, n))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  wipe(ByteView(chunk));
  if (tls.failed()) [[unlikely]] return tls_failed(response);
  if (tls.is_connected() && !server_checked_) {
    // Before this end's last flight (TLS 1.3: its Finished) goes out, and before any application data is looked at (RFC 9427 3). A
    // resumed session shows no certificate: it was checked when the session was made.
    resumed_ = tls.resumed();
    const char* why = "";
    const TunnelError e = resumed_ ? TunnelError::None : config_.server_check->check_eap_server(tls.server_certificate(), &why);
    if (e != TunnelError::None) [[unlikely]] {
      forget_session();
      String line(allocator_);
      (void)line.assign("the ");
      (void)line.append(method_name());
      (void)line.append(" server's certificate was refused: ");
      (void)line.append(StringView(why));
      return fail(e, line.view());
    }
    server_checked_ = true;
    tls_version_ = tls.protocol_version();
    if (method_ == kTypePeap) peap_ = Peap::Tunnel;
    set_description();
  }
  bool answer = true;
  if (!scratch_.view().empty()) {
    if (!server_checked_) [[unlikely]] return fail(TunnelError::Protocol, "the EAP server sent application data before the TLS handshake finished");
    if (method_ == kTypeTls) {
      // RFC 9190 2.1.1: TLS 1.3's protected success indication, one byte 0x00. Nothing else is ever sent as application data.
      const ConstByteView v = scratch_.view();
      if (v.size() != 1 || v[0] != 0 || success_indication_ || tls_version_ != kTls13) [[unlikely]]
        return fail(TunnelError::Protocol, "the EAP-TLS server sent application data that is not the success indication");
      success_indication_ = true;
    } else if (method_ == kTypeTtls) {
      const Status s = ttls_data(scratch_.view());
      if (s == Status::Failed) [[unlikely]] return s;
    } else {
      const Status s = phase2(scratch_.view());
      if (s == Status::Failed) [[unlikely]] {
        // (an inner EAP-TLS alert of this end's goes to the server inside the tunnel before the conversation ends)
        if (tls_->pipe->waiting()) (void)send_output(response);
        return Status::Failed;
      }
      answer = s == Status::Respond;
    }
  }
  if (method_ == kTypeTtls && server_checked_ && !ttls_started_ && tls.is_connected()) {
    // RFC 5281 7.2: the client speaks first once the handshake is done (with TLS 1.3 its AVPs follow its Finished).
    ttls_started_ = true;
    uint8_t challenge[17];
    TunnelError e = TunnelError::Protocol;
    const char* why = "the EAP-TTLS sign-in could not start";
    scratch_.clear();
    const bool made = tls.export_keying_material("ttls challenge", ConstByteView(), false, ByteView(challenge));
    const bool begun = made && config_.ttls->ttls_begin(ConstByteView(challenge), &scratch_, &e, &why);
    wipe(ByteView(challenge));
    if (!made) [[unlikely]] return fail(TunnelError::Internal, "the EAP-TTLS challenge could not be made");
    if (!begun) [[unlikely]] return fail(e, StringView(why));
    if (!scratch_.view().empty() && !seal_inner(scratch_.view())) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the EAP-TTLS AVPs");
    wipe(scratch_.writable_view());
  }
  if (tls_->pipe->waiting()) return send_output(response);
  if (!answer) return Status::Ignore;
  // Nothing to send: the TLS 1.2 handshake is done (RFC 5216 2.1.3), the success indication or a ticket came (RFC 9190 2.1.1), ...
  return empty_response(response);
}

TlsPeer::Status TlsPeer::tls_failed(ByteBuffer* response) {
  TlsSocket& tls = *tls_->socket;
  const TlsError e = tls.error();
  const uint8_t alert = tls.alert_received();
  // A fatal alert of this end's goes to the server (RFC 9190 2.1.4), which then ends EAP.
  if (tls_->pipe->waiting()) (void)send_output(response);
  forget_session();
  const StringView name = method_name();
  String line(allocator_);
  bool ok = true;
  TunnelError code = TunnelError::Protocol;
  if (e == TlsError::Alert && (alert == 42 || alert == 43 || alert == 44 || alert == 45 || alert == 46 || alert == 48 || alert == 49 || alert == 116)) {
    ok = line.assign("the server refused this computer's certificate (TLS alert ") && line.append_uint(alert) && line.append(")");
    code = TunnelError::Authentication;
  } else if (e == TlsError::Unsupported || (e == TlsError::Alert && (alert == 40 || alert == 70 || alert == 71))) {
    ok = line.assign("the ") && line.append(name) && line.append(" server has no TLS version, cipher suite or signature in common with this end");
    code = TunnelError::Unsupported;
  } else if (e == TlsError::Internal) {
    ok = line.assign("TLS ran out of memory or random numbers");
    code = TunnelError::Internal;
  } else if (e == TlsError::Alert) {
    ok = line.assign("the ") && line.append(name) && line.append(" server ended the handshake (TLS alert ") && line.append_uint(alert) && line.append(")");
  } else if (e == TlsError::Timeout) {
    ok = line.assign("the ") && line.append(name) && line.append(" handshake took too long");
    code = TunnelError::Timeout;
  } else {
    ok = line.assign("the ") && line.append(name) && line.append(" handshake failed (a malformed or unexpected TLS message)");
  }
  fail(code, ok ? line.view() : StringView("the TLS handshake inside EAP failed"));
  return Status::Failed;
}

TlsPeer::Status TlsPeer::send_output(ByteBuffer* response) {
  out_.clear();
  out_at_ = 0;
  uint8_t chunk[1024];
  for (uint32_t n; (n = tls_->pipe->take(ByteView(chunk))) > 0;)
    if (!out_.append(ConstByteView(chunk, n))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return send_fragment(response);
}

TlsPeer::Status TlsPeer::send_fragment(ByteBuffer* response) {
  const uint64_t remaining = out_.size() - out_at_;
  const uint32_t n = static_cast<uint32_t>(remaining < config_.fragment_bytes ? remaining : config_.fragment_bytes);
  const bool first = out_at_ == 0, more = n < remaining;
  uint8_t head[6] = {method_, 0, 0, 0, 0, 0};
  uint32_t head_bytes = 2;
  // (RFC 9190 2.1.9, RFC 5216 2.1.5: the length in the first fragment of a message that is fragmented, and only there.)
  if (first && more) {
    head[1] = kFlagLength;
    const uint32_t total = static_cast<uint32_t>(out_.size());
    head[2] = static_cast<uint8_t>(total >> 24);
    head[3] = static_cast<uint8_t>(total >> 16);
    head[4] = static_cast<uint8_t>(total >> 8);
    head[5] = static_cast<uint8_t>(total);
    head_bytes = 6;
  }
  if (more) head[1] |= kFlagMore;
  if (method_ == kTypePeap) head[1] |= peap_version_;
  response->clear();
  if (!response->append(ConstByteView(head, head_bytes)) || !response->append(out_.view().subview(out_at_, n))) [[unlikely]]
    return fail(TunnelError::Internal, "out of memory");
  out_at_ += n;
  if (out_at_ == out_.size()) {
    out_.clear();
    out_at_ = 0;
  }
  return error_ == TunnelError::None ? Status::Respond : Status::Failed;
}

TlsPeer::Status TlsPeer::empty_response(ByteBuffer* response) {
  const uint8_t head[2] = {method_, method_ == kTypePeap ? peap_version_ : uint8_t{0}};
  response->clear();
  if (!response->append(ConstByteView(head))) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  return Status::Respond;
}

bool TlsPeer::key_material(uint8_t (&out)[128]) {
  // RFC 5216 2.3 (and [MS-PEAP] 3.1.5.5.2.1, 3.1.5.7 with TLS 1.2): TLS-PRF-128(master secret, "client EAP encryption", client.random |
  // server.random), which is the RFC 5705 exporter with no context. RFC 9190 2.3 and RFC 9427 2.1 (TLS 1.3): TLS-Exporter(
  // "EXPORTER_EAP_TLS_Key_Material", Type-Code, 128), the type code 0x0D or 0x19 as the context.
  // EAP-TTLS with TLS 1.2 (RFC 5281 8): "ttls keying material", 64 bytes (the MSK, then the EMSK in the next 64). PEAPv1 with TLS 1.2
  // (draft-josefsson-pppext-eap-tls-eap-05 2.5): "client PEAP encryption", or the older "client EAP encryption" when the profile says so.
  const TlsSocket& tls = *tls_->socket;
  const uint8_t type_code = method_;
  return tls_version_ == kTls13 ? tls.export_keying_material("EXPORTER_EAP_TLS_Key_Material", ConstByteView(&type_code, 1), true, ByteView(out))
                                : tls.export_keying_material(method_ == kTypeTtls                               ? "ttls keying material"
                                                             : method_ == kTypePeap && peap_version_ == 1 && !config_.peap_v1_eap_label ? "client PEAP encryption"
                                                                                                                                          : "client EAP encryption",
                                                             ConstByteView(), false, ByteView(out));
}

StringView TlsPeer::method_name() const {
  return method_ == kTypePeap ? StringView("PEAP") : method_ == kTypeTtls ? StringView("EAP-TTLS") : StringView("EAP-TLS");
}

void TlsPeer::forget_session() {
  // (RFC 9190 5.7: a session that ended in failure is not offered again.)
  if (config_.sessions && config_.session_name && config_.session_name[0]) config_.sessions->forget(StringView(config_.session_name));
}

// EAP-TTLS: the server's AVPs, answered with what ITtlsInner gives back (nothing: an empty response).
TlsPeer::Status TlsPeer::ttls_data(ConstByteView avps) {
  if (!ttls_started_) [[unlikely]] return fail(TunnelError::Protocol, "the EAP-TTLS server sent AVPs before this end's");
  ByteBuffer reply(allocator_);
  TunnelError e = TunnelError::Protocol;
  const char* why = "the EAP-TTLS server's AVPs were refused";
  if (!config_.ttls->ttls_answer(avps, &reply, &e, &why)) {
    forget_session();
    return fail(e, StringView(why));
  }
  if (!reply.view().empty() && !seal_inner(reply.view())) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the EAP-TTLS AVPs");
  wipe(reply.writable_view());
  return Status::Respond;
}

void TlsPeer::set_description() {
  (void)description_.assign(method_name());
  (void)description_.append(tls_version_ == kTls13 ? StringView(" (TLS 1.3, ") : StringView(" (TLS 1.2, "));
  (void)description_.append(StringView(tls_->socket->cipher_suite_name()));
  if (resumed_) (void)description_.append(", session resumed");
  (void)description_.append(tls_->socket->client_certificate_sent() ? StringView(", certificate sent)") : StringView(")"));
}

// ------------------------------------------------------------------------------------------------- PEAP phase 2

bool TlsPeer::seal_inner(ConstByteView plain) {
  // 3.1.5.2.3 Compress_Encrypt_Send: the response goes to TLS as application data; pump() then sends what TLS made of it.
  return plain.size() > 0 && tls_->socket->send(plain) == plain.size();
}

bool TlsPeer::seal_full(uint8_t identifier, uint8_t type, ConstByteView body) {
  // An uncompressed inner packet (3.1.5.6: the EAP TLV Extensions method and the Expanded Types keep their header).
  uint8_t packet[5 + 2 * kCryptobindingTlvBytes];
  if (body.size() > sizeof packet - 5) [[unlikely]] return false;
  ByteWriter w{ByteView(packet)};
  w.u8(kCodeResponse);
  w.u8(identifier);
  w.be16(static_cast<uint16_t>(5 + body.size()));
  w.u8(type);
  w.bytes(body);
  return w.ok() && seal_inner(w.written());
}

// The inner method's response (its type octet, then its data): compressed in PEAPv0 (3.1.5.6), a whole EAP Response in PEAPv1.
bool TlsPeer::seal_response(uint8_t identifier, ConstByteView typed) {
  if (peap_version_ == 0) return seal_inner(typed);
  if (typed.empty() || typed.size() > 0xFFFF - 4) [[unlikely]] return false;
  ByteBuffer packet(allocator_);
  const bool ok = packet.put8(kCodeResponse) && packet.put8(identifier) && packet.put8(static_cast<uint8_t>((typed.size() + 4) >> 8)) &&
                  packet.put8(static_cast<uint8_t>(typed.size() + 4)) && packet.append(typed) && seal_inner(packet.view());
  wipe(packet.writable_view());
  return ok;
}

// Inner EAP-TLS (PEAP-TLS: Windows' "Smart card or other certificate" inside PEAP): a second TlsPeer, run over the inner method's packets,
// with the inner certificate. Its server is checked as the outer one is.
TlsPeer::Status TlsPeer::inner_tls_step(uint8_t identifier, ConstByteView body) {
  if (!inner_tls_) {
    TlsPeerConfig c = config_;
    c.identity = config_.inner_identity;
    c.inner = nullptr;
    c.ttls = nullptr;
    c.inner_identity = nullptr;
    c.inner_type = kTypeMsChapV2;
    c.sessions = nullptr;   // (resumption and fast reconnect belong to the outer session)
    c.session_name = nullptr;
    c.peap_max_version = 0;
    inner_tls_ = UniquePointer<TlsPeer>::make(allocator_, allocator_, c);
    if (!inner_tls_) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
  }
  ByteBuffer out(allocator_);
  const Status s = inner_tls_->request(kTypeTls, identifier, body, &out);
  if (s == Status::Ignore) return Status::Ignore;
  const bool sealed = !out.view().empty() && seal_response(identifier, out.view());
  if (s == Status::Failed) {
    String line(allocator_);
    const bool ok = line.assign("inside PEAP: ") && line.append(inner_tls_->error_text());
    return fail(inner_tls_->error(), ok ? line.view() : inner_tls_->error_text());
  }
  if (!sealed) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the PEAP response");
  return Status::Respond;
}

// isEAPAuthSuccess and the ISK ([MS-PEAP] 3.1.5.5.2.2): the carrier's inner method, or inner EAP-TLS, whose ISK is its MSK's first 32
// bytes (InnerMPPESendKey | InnerMPPERecvKey of RFC 5216 2.3's MS-MPPE keys: the peer's send key is the key material's first 32 bytes).
bool TlsPeer::inner_done(uint8_t (&isk)[32]) {
  ByteView(isk).fill(0);
  if (config_.inner_type != kTypeTls) return config_.inner->inner_succeeded(isk);
  if (!inner_tls_) return false;
  if (!inner_tls_->succeeded() && (inner_tls_->error() != TunnelError::None || !inner_tls_->success())) return false;
  ByteView(isk).copy_from(inner_tls_->msk().first(32));
  return true;
}

StringView TlsPeer::inner_description() const { return inner_tls_ ? inner_tls_->description() : StringView(); }

// PEAPv1's tunneled EAP-Success or EAP-Failure. Success is believed only once the inner method finished (or, on a resumed session, as
// fast reconnect when allowed: the draft's 2.4 lets the server skip phase 2 then); either is answered with an empty PEAP response.
TlsPeer::Status TlsPeer::v1_result(bool success) {
  if (peap_ != Peap::Tunnel && peap_ != Peap::IdentitySent && peap_ != Peap::InnerRunning) return Status::Ignore;
  if (!success) {
    inner_failed_ = true;
    peap_ = Peap::FailureSent;
    return Status::Respond;
  }
  const bool fast = peap_ == Peap::Tunnel;
  if (fast ? !(resumed_ && config_.allow_fast_reconnect) : !inner_done(isk_)) [[unlikely]] {
    if (inner_tls_ && inner_tls_->error() != TunnelError::None) return fail(inner_tls_->error(), inner_tls_->error_text());
    return fail(TunnelError::Protocol, "the PEAPv1 server reported success before the sign-in inside it finished");
  }
  if (config_.require_crypto_binding) {
    (void)error_text_.assign("the PEAP server does not do crypto binding, which this connection requires (PEAPv1 has none)");
    peap_ = Peap::FailureSent;
    return Status::Respond;
  }
  uint8_t material[128];
  const bool ok = key_material(material);
  if (ok) ByteView(msk_).copy_from(ConstByteView(material).first(64));
  wipe(ByteView(material));
  if (!ok) [[unlikely]] return fail(TunnelError::Internal, "the PEAP keys could not be made");
  fast_reconnect_ = fast;
  peap_ = Peap::SuccessSent;
  return Status::Respond;
}

// One inner message, as 3.2.5.4.2 sorts them by the state.
TlsPeer::Status TlsPeer::phase2(ConstByteView message) {
  if (message.empty()) [[unlikely]] return Status::Ignore;
  bool full = false;
  if (peap_version_ == 1) {
    // PEAPv1: whole EAP packets; a tunneled EAP-Success or EAP-Failure (4 bytes) ends phase 2 (draft-josefsson-pppext-eap-tls-eap-05 2.2).
    if (message.size() < 4 || load_be16(message, 2) != message.size()) [[unlikely]] return Status::Ignore;
    if (message[0] == kCodeSuccess || message[0] == kCodeFailure) return message.size() == 4 ? v1_result(message[0] == kCodeSuccess) : Status::Ignore;
    if (message[0] != kCodeRequest || message.size() < 5) [[unlikely]] return Status::Ignore;
    full = true;
  } else {
    // The EAP TLV Extensions method and the Expanded Types come whole (code, identifier, length); everything else compressed, with the
    // outer packet's code and identifier (3.1.5.6).
    full = message.size() >= 5 && message[0] == kCodeRequest && load_be16(message, 2) == message.size() &&
           (message[4] == kTypeExtensions || message[4] == kTypeExpanded);
  }
  const uint8_t identifier = full ? message[1] : identifier_;
  const uint8_t type = full ? message[4] : message[0];
  const ConstByteView body = message.dropped(full ? 5 : 1);
  if (type == kTypeExtensions) return full ? tlv_request(identifier, body) : Status::Ignore;
  if (type == kTypeExpanded) {
    ByteReader r(body);
    const uint32_t vendor_high = r.u8();
    const uint32_t vendor = (vendor_high << 16) | r.be16();
    const uint32_t vendor_type = r.be32();
    if (!full || !r.ok() || vendor != kVendorMicrosoft) [[unlikely]] return Status::Ignore;
    if (vendor_type == kVendorTypeCapabilities && peap_ == Peap::IdentitySent) {
      // 3.2.5.4.6: the Capabilities Method Response, offering phase 2 fragmentation (this end reassembles and fragments in every phase).
      const uint8_t answer[11] = {0x00, 0x01, 0x37, 0, 0, 0, kVendorTypeCapabilities, 0, 0, 0, kCapabilityFragmentation};
      if (!seal_full(identifier, kTypeExpanded, ConstByteView(answer))) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the PEAP response");
      return Status::Respond;
    }
    if (vendor_type == kVendorTypeSoh && (peap_ == Peap::Tunnel || peap_ == Peap::IdentitySent)) {
      // 3.2.5.4.5 with isSoHEnabled false: a Nak; to an Expanded Type request that is the Expanded Nak of RFC 3748 5.3.2, naming the inner
      // method (as an expanded type) as the one this end would use.
      const uint8_t nak[15] = {0, 0, 0, 0, 0, 0, kTypeNak, kTypeExpanded, 0, 0, 0, 0, 0, 0, config_.inner_type};
      if (!seal_full(identifier, kTypeExpanded, ConstByteView(nak))) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the PEAP response");
      return Status::Respond;
    }
    return Status::Ignore;
  }
  scratch_.clear();
  switch (peap_) {
    case Peap::Tunnel:
      // 3.2.5.4.4: the inner Identity.
      if (type != kTypeIdentity) return Status::Ignore;
      if (!config_.inner->inner_request(identifier, type, body, &scratch_) || !seal_response(identifier, scratch_.view())) [[unlikely]]
        return fail(TunnelError::Internal, "the PEAP inner identity could not be sent");
      peap_ = Peap::IdentitySent;
      return Status::Respond;
    case Peap::IdentitySent:
      if (type != config_.inner_type) {
        // 3.2.5.4.2 4.4: a Nak naming the inner method this end is configured with.
        const uint8_t nak[2] = {kTypeNak, config_.inner_type};
        if (!seal_response(identifier, ConstByteView(nak))) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the PEAP response");
        return Status::Respond;
      }
      peap_ = Peap::InnerRunning;
      [[fallthrough]];
    case Peap::InnerRunning:
      if (type != config_.inner_type) return Status::Ignore;
      if (config_.inner_type == kTypeTls) return inner_tls_step(identifier, body);
      if (!config_.inner->inner_request(identifier, type, body, &scratch_)) return Status::Ignore;
      if (!seal_response(identifier, scratch_.view())) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the PEAP response");
      return Status::Respond;
    default: return Status::Ignore;
  }
}

// 3.2.5.4.7: the EAP TLV Extensions method (the Result TLV, and the Cryptobinding TLV when the server does crypto binding).
TlsPeer::Status TlsPeer::tlv_request(uint8_t identifier, ConstByteView tlvs) {
  if (peap_ != Peap::Tunnel && peap_ != Peap::IdentitySent && peap_ != Peap::InnerRunning) return Status::Ignore;
  bool have_result = false, have_binding = false;
  uint16_t result = 0;
  ConstByteView binding;   // the whole TLV, header included
  ByteReader r(tlvs);
  while (!r.at_end()) {
    const uint64_t at = r.position();
    const uint16_t head = r.be16(), length = r.be16();
    const ConstByteView value = r.take(length);
    if (!r.ok()) [[unlikely]] return Status::Ignore;   // (2.2.4 does not hold: discarded, 3.1.5.1)
    const uint16_t tlv = head & kTlvTypeMask;
    if (tlv == kTlvResult) {
      if (length != 2 || have_result) [[unlikely]] return Status::Ignore;
      result = load_be16(value, 0);
      if (result != kResultSuccess && result != kResultFailure) [[unlikely]] return Status::Ignore;   // (reserved values: 2.2.8.1.2)
      have_result = true;
    } else if (tlv == kTlvCryptobinding && peap_version_ == 0) {
      // ([MS-PEAP]'s crypto binding is version 0's; in version 1 it is a TLV this end does not know, below.)
      if (length != kCryptobindingTlvBytes - 4 || have_binding) [[unlikely]] return Status::Ignore;
      binding = tlvs.subview(at, kCryptobindingTlvBytes);
      have_binding = true;
    } else if (head & kTlvMandatory) {
      return Status::Ignore;   // 2.2.4: a mandatory TLV this end does not support: the packet is discarded
    }
  }
  // The response: a Result TLV, and a Cryptobinding TLV when the binding checked out.
  uint8_t answer[6 + kCryptobindingTlvBytes];
  ByteWriter w{ByteView(answer)};
  auto respond = [&](uint16_t value, Peap next) {
    w.be16(kTlvMandatory | kTlvResult);   // (2.2.8.1.2: the M bit set)
    w.be16(2);
    w.be16(value);
    if (!w.ok() || !seal_full(identifier, kTypeExtensions, w.written())) [[unlikely]] return fail(TunnelError::Internal, "TLS could not take the PEAP response");
    peap_ = next;
    return Status::Respond;
  };
  if (peap_ == Peap::IdentitySent) {
    if (have_result && result == kResultFailure) {
      inner_failed_ = true;
      return respond(kResultFailure, Peap::FailureSent);
    }
    return Status::Ignore;
  }
  // Step 1: the server says the sign-in failed.
  if (have_result && result == kResultFailure) {
    inner_failed_ = true;
    return respond(kResultFailure, Peap::FailureSent);
  }
  // Steps 4 and 5: a result before any inner method is fast reconnect, allowed only on a resumed session (the TLS session was made by a
  // sign-in that this end and the server completed); otherwise refused.
  const bool fast = peap_ == Peap::Tunnel;
  if (fast && !(resumed_ && config_.allow_fast_reconnect)) return have_result ? respond(kResultFailure, Peap::Tunnel) : Status::Ignore;
  // Steps 2 and 3: the inner method's outcome, and its keys.
  if (!fast && !inner_done(isk_)) {
    if (inner_tls_ && inner_tls_->error() != TunnelError::None) (void)error_text_.assign(inner_tls_->error_text());
    else (void)error_text_.assign("the sign-in inside PEAP did not finish before the server's result");
    return respond(kResultFailure, Peap::FailureSent);
  }
  if (!have_result) return Status::Ignore;   // (step 11)
  uint8_t material[128];
  if (!key_material(material)) [[unlikely]] {
    wipe(ByteView(material));
    return fail(TunnelError::Internal, "the PEAP keys could not be made");
  }
  Status status = Status::Respond;
  if (have_binding) {
    // Step 6 and 3.2.5.3: the server's Cryptobinding request must be a request, and its Compound MAC what this end computes.
    uint8_t cmk[20], expected[20], mac[20];
    bool keys = true;
    if (fast) {
      // 3.1.5.5.2.2: with fast reconnect the IPMK and CMK are obtained from TK (its first 40 bytes, then the next 20).
      ByteView(ipmk_).copy_from(ConstByteView(material).first(40));
      ByteView(cmk).copy_from(ConstByteView(material).subview(40, 20));
    } else {
      keys = peap::compound_keys(ConstByteView(material).first(60), isk_, ipmk_, cmk);
    }
    const bool good = keys && binding[4 + 3] == 0 && peap::compound_mac(cmk, binding, kTypePeap, outer_tlvs_.view(), expected) &&
                      crypto::equal_constant_time(expected, binding.subview(kCryptobindingTlvBytes - 20, 20).data(), 20);
    if (!good) {
      wipe(ByteView(cmk));
      wipe(ByteView(material));
      (void)error_text_.assign("the PEAP server's crypto binding does not match this end's keys (someone may be relaying the sign-in)");
      return respond(kResultFailure, Peap::FailureSent);
    }
    // Step 8: success with the Cryptobinding response. (Version and RecvVersion 0, SubType 1; the nonce is the request's, as
    // implementations that interoperate with Windows send it; the Compound MAC covers the response itself, 3.1.5.5.1.)
    w.be16(kTlvMandatory | kTlvResult);
    w.be16(2);
    w.be16(kResultSuccess);
    uint8_t tlv[kCryptobindingTlvBytes];
    ByteWriter t{ByteView(tlv)};
    t.be16(kTlvCryptobinding);
    t.be16(kCryptobindingTlvBytes - 4);
    t.u8(0);
    t.u8(0);
    t.u8(0);
    t.u8(1);
    t.bytes(binding.subview(8, 32));
    t.zeros(20);
    const bool made = t.ok() && peap::compound_mac(cmk, ConstByteView(tlv), kTypePeap, outer_tlvs_.view(), mac);
    if (made) ByteView(tlv).subview(kCryptobindingTlvBytes - 20).copy_from(ConstByteView(mac));
    w.bytes(ConstByteView(tlv));
    // 3.1.5.7 1: the MSK is the CSK's first 64 bytes (the peer's MS-MPPE-Send-Key, then its MS-MPPE-Recv-Key).
    uint8_t csk[128];
    const bool csk_ok = made && peap::session_key(ipmk_, csk);
    if (csk_ok) ByteView(msk_).copy_from(ConstByteView(csk).first(64));
    wipe(ByteView(csk));
    wipe(ByteView(cmk));
    if (!csk_ok || !w.ok() || !seal_full(identifier, kTypeExtensions, w.written())) [[unlikely]] {
      wipe(ByteView(material));
      return fail(TunnelError::Internal, "the PEAP crypto binding could not be made");
    }
    crypto_bound_ = true;
    fast_reconnect_ = fast;
    peap_ = Peap::SuccessSent;
  } else if (config_.require_crypto_binding) {
    // Step 7.
    (void)error_text_.assign("the PEAP server does not do crypto binding, which this connection requires (peap_crypto_binding)");
    status = respond(kResultFailure, Peap::FailureSent);
  } else {
    // Step 10, and 3.1.5.7 2: without crypto binding the keys are the TLS key material's first 64 bytes.
    ByteView(msk_).copy_from(ConstByteView(material).first(64));
    fast_reconnect_ = fast;
    status = respond(kResultSuccess, Peap::SuccessSent);
  }
  wipe(ByteView(material));
  return status;
}

// ------------------------------------------------------------------------------------------------- the end

bool TlsPeer::success() {
  if (error_ != TunnelError::None) return false;
  if (method_ == kTypeTls) {
    TlsSocket* tls = tls_ ? tls_->socket.get() : nullptr;
    if (!tls || !tls->handshake_complete() || !server_checked_ || out_at_ < out_.size()) [[unlikely]] {
      fail(TunnelError::Protocol, "the server reported EAP success before the EAP-TLS handshake finished");
      return false;
    }
    if (tls_version_ == kTls13 && !success_indication_) [[unlikely]] {
      // (RFC 9190 2.1.1: with TLS 1.3 only the protected indication says the server is done; a bare EAP-Success could be forged.)
      fail(TunnelError::Protocol, "the server reported EAP success without EAP-TLS's protected success indication");
      return false;
    }
    uint8_t material[128];
    const bool ok = key_material(material);
    if (ok) ByteView(msk_).copy_from(ConstByteView(material).first(64));
    wipe(ByteView(material));
    if (!ok) [[unlikely]] {
      fail(TunnelError::Internal, "the EAP-TLS keys could not be made");
      return false;
    }
    have_msk_ = true;
    tls_ = UniquePointer<Tls>();
    return true;
  }
  if (method_ == kTypeTtls) {
    // RFC 9427 3: EAP-Success itself is not protected; it is believed once the inner sign-in is done (the MSK it gives is what the
    // carrier's own authentication then proves).
    TlsSocket* tls = tls_ ? tls_->socket.get() : nullptr;
    if (!tls || !tls->handshake_complete() || !server_checked_ || !ttls_started_ || out_at_ < out_.size() || !config_.ttls->ttls_done()) [[unlikely]] {
      fail(TunnelError::Protocol, "the server reported EAP success before the EAP-TTLS sign-in finished");
      return false;
    }
    uint8_t material[128];
    const bool ok = key_material(material);
    if (ok) ByteView(msk_).copy_from(ConstByteView(material).first(64));
    wipe(ByteView(material));
    if (!ok) [[unlikely]] {
      fail(TunnelError::Internal, "the EAP-TTLS keys could not be made");
      return false;
    }
    have_msk_ = true;
    tls_ = UniquePointer<Tls>();
    return true;
  }
  if (method_ == kTypePeap) {
    // 3.2.5.4.8: success only after this end sent a success Result TLV; after a failure one, the sign-in failed.
    if (peap_ == Peap::SuccessSent) {
      have_msk_ = true;
      tls_ = UniquePointer<Tls>();
      return true;
    }
    if (peap_ == Peap::FailureSent) {
      failure();
      return false;
    }
    fail(TunnelError::Protocol, "the server reported EAP success before PEAP's protected result");
    return false;
  }
  fail(TunnelError::Protocol, "the server reported EAP success before any sign-in");
  return false;
}

void TlsPeer::failure() {
  forget_session();
  if (error_ != TunnelError::None) return;
  if (!error_text_.empty()) {
    error_ = TunnelError::Authentication;   // (a reason found on the way: a failed crypto binding, a missing one, an unfinished inner method)
  } else if (method_ == kTypeTls) {
    (void)fail(TunnelError::Authentication, server_checked_ ? StringView("the server refused this computer's certificate (EAP failure)")
                                                              : StringView("the EAP-TLS server ended the sign-in (EAP failure)"));
  } else if (method_ == kTypeTtls) {
    (void)fail(TunnelError::Authentication, "the server refused the user name or password (EAP-TTLS: EAP failure)");
  } else if (inner_failed_) {
    (void)fail(TunnelError::Authentication, config_.inner_type == kTypeTls ? StringView("the server refused this computer's certificate (PEAP result: failure)")
                                                                           : StringView("the server refused the user name or password (PEAP result: failure)"));
  } else {
    (void)fail(TunnelError::Authentication, "the PEAP server ended the sign-in (EAP failure)");
  }
  tls_ = UniquePointer<Tls>();
}

}  // namespace network::vpn::eap

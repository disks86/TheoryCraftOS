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

#include "Network/Vpn/Ppp/PppEngine.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Vpn/MsChapV2.hpp"
#include "Network/Vpn/Ppp/LogLine.hpp"
#include "Media/Mppc.hpp"
#include "Network/Vpn/Ppp/Mppe.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/String.hpp"

namespace network::vpn::ppp {

namespace {

// RFC 1661 5: the codes every control protocol shares, then LCP's own (5.7 - 5.9), and CCP's (RFC 1962 3.1).
constexpr uint8_t kConfReq = 1, kConfAck = 2, kConfNak = 3, kConfRej = 4, kTermReq = 5, kTermAck = 6, kCodeRej = 7;
constexpr uint8_t kProtRej = 8, kEchoReq = 9, kEchoRep = 10, kDiscardReq = 11, kIdentification = 12, kTimeRemaining = 13;
constexpr uint8_t kResetReq = 14, kResetAck = 15;

// LCP options (RFC 1661 6, RFC 1570).
constexpr uint8_t kOptMru = 1, kOptAccm = 2, kOptAuth = 3, kOptMagic = 5, kOptPfc = 7, kOptAcfc = 8;
// CHAP algorithms (RFC 1994, RFC 2759).
constexpr uint8_t kChapMd5 = 5, kChapMsV2 = 0x81;
// IPCP (RFC 1332, RFC 1877) and IPV6CP (RFC 5072) options; CCP's MPPE option (RFC 3078).
constexpr uint8_t kOptIpAddress = 3, kOptPrimaryDns = 129, kOptSecondaryDns = 131;
constexpr uint8_t kOptInterfaceId = 1;
constexpr uint8_t kOptMppe = 18;
// EAP (RFC 3748) codes and types.
constexpr uint8_t kEapRequest = 1, kEapResponse = 2, kEapSuccess = 3, kEapFailure = 4;
constexpr uint8_t kEapIdentity = 1, kEapNotification = 2, kEapNak = 3, kEapMd5 = 4, kEapGtc = 6, kEapTls = 13, kEapPeap = 25, kEapMsChapV2 = 26;
// The largest answer to an EAP method request (an EAP-MSCHAPv2 Change-Password), and the largest EAP response (that, or EAP-TLS's
// type, flags and length with at most 1000 bytes of TLS data).
constexpr uint32_t kEapMethodResponseBytes = 1 + 1 + 1 + 2 + mschapv2::kChangePasswordBytes + 64;
constexpr uint32_t kEapLastBytes = 4 + (kEapMethodResponseBytes > 6 + 1000 ? kEapMethodResponseBytes : 6 + 1000);
// EAP-MSCHAPv2 op codes.
constexpr uint8_t kMsChallenge = 1, kMsResponse = 2, kMsSuccess = 3, kMsFailure = 4;

constexpr uint32_t kFrameBytes = 2048;

enum FsmState : uint8_t { Initial, Starting, Closed, Stopped, Closing, Stopping, ReqSent, AckRcvd, AckSent, Opened };

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// Walks the options of a Configure packet. Malformed (a length under 2 or past the end) stops it with malformed() true.
struct OptionWalker {
  ConstByteView data;
  uint64_t at = 0;
  bool bad = false;
  explicit OptionWalker(ConstByteView d) : data(d) {}
  bool next(uint8_t* type, ConstByteView* value, ConstByteView* whole) {
    if (at >= data.size()) return false;
    if (data.size() - at < 2) [[unlikely]] {
      bad = true;
      return false;
    }
    const uint8_t length = data[at + 1];
    if (length < 2 || length > data.size() - at) [[unlikely]] {
      bad = true;
      return false;
    }
    *type = data[at];
    *whole = data.subview(at, length);
    *value = whole->dropped(2);
    at += length;
    return true;
  }
  bool malformed() const { return bad; }
};

uint32_t load32(ConstByteView v) { return (uint32_t{v[0]} << 24) | (uint32_t{v[1]} << 16) | (uint32_t{v[2]} << 8) | v[3]; }
uint16_t load16(ConstByteView v) { return static_cast<uint16_t>((v[0] << 8) | v[1]); }

uint32_t strongest_key(uint32_t bits) {
  return (bits & kMppe128) ? kMppe128 : (bits & kMppe56) ? kMppe56 : (bits & kMppe40) ? kMppe40 : 0;
}
uint32_t key_bytes(uint32_t key_bit) { return key_bit == kMppe128 ? 16 : 8; }
const char* key_name(uint32_t key_bit) { return key_bit == kMppe128 ? "128" : key_bit == kMppe56 ? "56" : "40"; }

// The Internet checksum of an ICMPv6 message with its pseudo-header (RFC 8200 8.1).
uint16_t icmpv6_checksum(const Ipv6Address& source, const Ipv6Address& destination, ConstByteView message) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < 16; i += 2) sum += (uint32_t{source.bytes[i]} << 8) | source.bytes[i + 1];
  for (uint32_t i = 0; i < 16; i += 2) sum += (uint32_t{destination.bytes[i]} << 8) | destination.bytes[i + 1];
  sum += static_cast<uint32_t>(message.size() >> 16) + static_cast<uint32_t>(message.size() & 0xFFFF);
  sum += 58;
  uint64_t i = 0;
  for (; i + 1 < message.size(); i += 2) sum += (uint32_t{message[i]} << 8) | message[i + 1];
  if (i < message.size()) sum += uint32_t{message[i]} << 8;
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  return static_cast<uint16_t>(~sum);
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// The option negotiation automaton of RFC 1661 4, shared by LCP, IPCP, IPV6CP and CCP. The layer's own options are the subclass's.

class Fsm {
 public:
  Fsm(PppEngine::Impl& engine, uint16_t protocol, const char* name) : engine_(engine), protocol_(protocol), name_(name) {}
  // (not virtual: the automata are members of the engine, never deleted through Fsm, and the kernel has no operator delete)
  ~Fsm() = default;

  void open();
  void lower_up();
  void lower_down();
  void close();
  void input(uint8_t code, uint8_t id, ConstByteView data, ConstByteView whole);
  void timer(uint64_t now);
  // The peer rejected the whole protocol (LCP Protocol-Reject): it ends without a word.
  void protocol_rejected();

  FsmState state() const { return state_; }
  bool opened() const { return state_ == Opened; }
  // Negotiation gave up (or never started, or was refused) and will not open.
  bool gave_up() const { return state_ == Stopped || state_ == Closed || state_ == Initial || refused_; }
  bool refused() const { return refused_; }
  uint64_t deadline() const { return deadline_; }
  uint16_t protocol() const { return protocol_; }
  const char* name() const { return name_; }

 protected:
  virtual void reset_options() = 0;                        // a fresh negotiation: our options as we would like them
  virtual void add_options(ByteWriter& out) = 0;           // our Configure-Request
  virtual bool nak_options(ConstByteView options) = 0;     // false: malformed, ignore the packet
  virtual bool reject_options(ConstByteView options) = 0;
  // The peer's Configure-Request: writes the reply's options and returns kConfAck/Nak/Rej (0: malformed, drop). `reject_naks`: the
  // peer did not converge, turn Naks into Rejects (RFC 1661's Max-Failure).
  virtual uint8_t request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) = 0;
  virtual void layer_up() {}
  virtual void layer_down() {}
  virtual void layer_finished() {}
  virtual void peer_terminated(ConstByteView) {}
  // A code beyond 1..7: false if it is not one of the layer's (a Code-Reject is sent).
  virtual bool extended(uint8_t, uint8_t, ConstByteView) { return false; }

  void send(uint8_t code, uint8_t id, ConstByteView data);
  PppEngine::Impl& engine_;

 private:
  void send_request(bool retransmit);
  void send_terminate();
  void start_timer();
  void stop_timer() { deadline_ = 0; }
  void restart_counter(uint32_t n) { restart_count_ = n; }
  void finished();
  void on_request(uint8_t id, ConstByteView data);
  void on_ack(uint8_t id, ConstByteView data);
  void on_nak(uint8_t id, ConstByteView data, bool reject);
  void on_term_request(uint8_t id, ConstByteView data);
  void on_term_ack();
  void on_code_reject(ConstByteView data);

  const uint16_t protocol_;
  const char* name_;
  FsmState state_ = Initial;
  uint8_t next_id_ = 1, request_id_ = 0, term_id_ = 0;
  uint32_t restart_count_ = 0, nak_loops_ = 0;
  uint64_t deadline_ = 0;
  bool refused_ = false;
  uint8_t sent_[256] = {};
  uint32_t sent_length_ = 0;
};

class LcpFsm final : public Fsm {
 public:
  explicit LcpFsm(PppEngine::Impl& e) : Fsm(e, kProtocolLcp, "LCP") {}
  uint32_t our_magic = 0, peer_magic = 0;
  uint16_t peer_mru = 1500, our_mru = 1500;
  bool send_pfc = false, send_acfc = false;   // the peer agreed to receive compressed fields
  uint16_t auth_protocol = 0;                 // what the peer asked this end to sign in with (0: nothing)
  uint8_t chap_algorithm = 0;
  uint16_t refused_auth = 0;                  // the last sign-in method the peer asked for that the profile does not allow
  uint8_t refused_chap = 0;
  uint32_t auth_insisted = 0;                 // Configure-Requests that still asked for a refused method after it was rejected
  bool auth_impasse = false;                  // the peer will not sign in any way the profile allows: fail (from poll)

 protected:
  void reset_options() override;
  void add_options(ByteWriter& out) override;
  bool nak_options(ConstByteView options) override;
  bool reject_options(ConstByteView options) override;
  uint8_t request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) override;
  void layer_up() override;
  void layer_down() override;
  void layer_finished() override;
  void peer_terminated(ConstByteView data) override;
  bool extended(uint8_t code, uint8_t id, ConstByteView data) override;

 private:
  bool want_mru_ = false, want_magic_ = true, want_pfc_ = true, want_acfc_ = true;
};

class IpcpFsm final : public Fsm {
 public:
  explicit IpcpFsm(PppEngine::Impl& e) : Fsm(e, kProtocolIpcp, "IPCP") {}
  Ipv4Address ours = kAnyAddress, peer = kAnyAddress, dns[2] = {kAnyAddress, kAnyAddress};

 protected:
  void reset_options() override;
  void add_options(ByteWriter& out) override;
  bool nak_options(ConstByteView options) override;
  bool reject_options(ConstByteView options) override;
  uint8_t request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) override;
  void layer_up() override;
  void layer_down() override;
  void layer_finished() override;

 private:
  bool want_address_ = true, want_dns_[2] = {true, true};
};

class Ipv6cpFsm final : public Fsm {
 public:
  explicit Ipv6cpFsm(PppEngine::Impl& e) : Fsm(e, kProtocolIpv6cp, "IPV6CP") {}
  uint8_t ours[8] = {}, peer[8] = {};

 protected:
  void reset_options() override;
  void add_options(ByteWriter& out) override;
  bool nak_options(ConstByteView options) override;
  bool reject_options(ConstByteView options) override;
  uint8_t request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) override;
  void layer_up() override;
  void layer_down() override;
  void layer_finished() override;

 private:
  bool want_id_ = true;
};

class CcpFsm final : public Fsm {
 public:
  explicit CcpFsm(PppEngine::Impl& e) : Fsm(e, kProtocolCcp, "CCP") {}
  uint32_t our_bits = 0, peer_bits = 0;
  bool started = false;
  bool reset_pending = false;
  uint8_t reset_id = 0;
  uint64_t reset_next = 0;

 protected:
  void reset_options() override;
  void add_options(ByteWriter& out) override;
  bool nak_options(ConstByteView options) override;
  bool reject_options(ConstByteView options) override;
  uint8_t request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) override;
  void layer_up() override;
  void layer_down() override;
  void layer_finished() override;
  bool extended(uint8_t code, uint8_t id, ConstByteView data) override;

 private:
  bool want_mppe_ = true;
};

// ---------------------------------------------------------------------------------------------------------------------------------

struct PppEngine::Impl final : eap::IInnerMethod {
  enum class Auth : uint8_t { None, Pap, ChapMd5, MsChapV2, Eap };

  Impl(allocators::IAllocator& a, const PppConfig& c, IPppLink& l, ITunnelSink& s, ISecretSource& sec, crypto::IRandom& r)
      : allocator(a), config(c), link(l), sink(s), secrets(sec), random(r), error_text(a), user(a), password(a), description(a), lcp(*this),
        ipcp(*this), ipv6cp(*this), ccp(*this), eap_scratch(a), inner_error(a), pending_text(a) {}
  ~Impl() {
    wipe(ByteView(master_key));
    wipe(ByteView(hlak));
    wipe(ByteView(eap_send_key));
    wipe(ByteView(eap_receive_key));
    wipe(ByteView(nt_response));
    if (password.size()) {
      for (uint64_t i = 0; i < password.size(); ++i) password.set(i, 0);
    }
  }

  allocators::IAllocator& allocator;
  PppConfig config;
  IPppLink& link;
  ITunnelSink& sink;
  ISecretSource& secrets;
  crypto::IRandom& random;
  uint64_t now = 0;
  Phase phase = Phase::Dead;
  TunnelError error = TunnelError::None;
  String error_text;
  bool closing = false;          // close() was called
  bool peer_ended = false;       // the server sent Terminate-Request
  TunnelAddresses addresses;
  String user, password, description;
  bool have_password = false;
  LcpFsm lcp;
  IpcpFsm ipcp;
  Ipv6cpFsm ipv6cp;
  CcpFsm ccp;

  // Sign-in.
  Auth auth = Auth::None;
  bool auth_done = false;
  uint64_t auth_deadline = 0;
  uint8_t pap_id = 0;
  uint32_t pap_tries = 0;
  uint64_t pap_next = 0;
  bool chap_answered = false;
  // The last Response, sent again if neither Success nor Failure comes: those are not retransmitted, so a lost one would leave the
  // sign-in hanging; an authenticator answers a repeated Response with the same Success or Failure (RFC 1994 4.2).
  uint8_t chap_last[mschapv2::kChangePasswordBytes + 1 + 49 + 255] = {};
  uint32_t chap_last_length = 0;
  uint8_t chap_last_code = 2;       // Response (2), or Change-Password (7)
  uint64_t chap_resend = 0;
  uint8_t chap_id = 0;
  uint8_t chap_challenge[64] = {};
  uint32_t chap_challenge_length = 0;
  uint8_t authenticator_challenge[16] = {}, peer_challenge[16] = {}, nt_response[24] = {};
  uint32_t mschap_retries = 0;
  bool password_changed = false;    // a Change-Password was sent: once the server accepts it, the vault's copy is replaced
  bool rearm_auth = false;          // a question held the engine up: the sign-in's timers restart from the next poll
  uint8_t eap_inner = 0;           // the EAP method in use (kEapMsChapV2, kEapMd5) once a request for it was answered
  bool eap_server_proved = false;   // EAP-MSCHAPv2: the server's "S=" was checked
  uint8_t eap_last_id = 0;
  bool eap_have_last = false;
  uint8_t eap_last[kEapLastBytes] = {};
  uint32_t eap_last_length = 0;
  // EAP-TLS and PEAP (set_eap_tls): the TLS peer while it runs, PEAP's inner MS-CHAPv2, a failure to report once the answer is out.
  eap::TlsPeerConfig tls_config;
  bool have_tls_config = false;
  UniquePointer<eap::TlsPeer> eap_tls;
  ByteBuffer eap_scratch;
  bool eap_tls_logged = false;
  uint8_t peap_inner = 0;            // the inner method in use inside PEAP (kEapMsChapV2)
  bool peap_inner_proved = false;    // ... and the server's "S=" there was checked
  uint8_t gtc_rounds = 0;            // PEAP with EAP-GTC: the requests answered
  String inner_error;                // what the inner method's failure said
  TunnelError pending_error = TunnelError::None;
  String pending_text;
  bool have_keys = false;
  uint8_t master_key[16] = {}, hlak[32] = {};
  // MPPE's master keys taken straight from an EAP method's MSK (EAP-TLS, PEAP) rather than made from MS-CHAPv2's master key.
  bool eap_keys_direct = false;
  uint8_t eap_send_key[16] = {}, eap_receive_key[16] = {};

  // Keepalive.
  uint64_t echo_next = 0;
  uint32_t echo_outstanding = 0;
  uint8_t echo_id = 0;

  // MPPE.
  MppeDirection mppe_tx, mppe_rx;
  bool mppe_on = false;
  // MPPC (RFC 2118), under MPPE's header: each direction on its own, as CCP agreed it.
  media::mppc::Compressor mppc_tx;
  media::mppc::Decompressor mppc_rx;
  bool mppc_tx_on = false, mppc_rx_on = false;
  uint8_t mppc_buffer[kFrameBytes] = {};   // the frame before compression (sending), or decrypted but still compressed (receiving)
  uint64_t mppc_in = 0, mppc_out = 0;      // bytes before and after compression, sent

  // IPv6 router discovery.
  bool ra_received = false;
  uint64_t ra_deadline = 0, rs_next = 0;
  uint32_t rs_sent = 0;

  // Statistics.
  uint64_t packets_in = 0, packets_out = 0, bytes_in = 0, bytes_out = 0, dropped = 0, up_ms = 0;

  uint8_t frame[kFrameBytes] = {};
  uint8_t scratch[kFrameBytes] = {};
  uint8_t plain[kFrameBytes] = {};

  // The frame `protocol` + `payload` made ready for 0x00FD into `plain`: compressed if MPPC is on, then encrypted. The length, or 0.
  uint32_t seal_frame(uint16_t protocol, ConstByteView payload);

  // --- sending
  bool send_frame(uint16_t protocol, ConstByteView info) {
    ByteWriter w{ByteView(frame)};
    const bool lcp_frame = protocol == kProtocolLcp;
    if (!lcp.send_acfc || lcp_frame) {   // (LCP always carries them: RFC 1661 6.6)
      w.u8(0xFF);
      w.u8(0x03);
    }
    if (lcp.send_pfc && !lcp_frame && protocol < 0x100) w.u8(static_cast<uint8_t>(protocol));
    else w.be16(protocol);
    w.bytes(info);
    if (!w.ok()) [[unlikely]] return false;
    return link.send_frame(w.written());
  }
  bool send_control(uint16_t protocol, uint8_t code, uint8_t id, ConstByteView data) {
    if (data.size() > kFrameBytes - 16) [[unlikely]] return false;
    ByteWriter w{ByteView(scratch)};
    w.u8(code);
    w.u8(id);
    w.be16(static_cast<uint16_t>(data.size() + 4));
    w.bytes(data);
    return send_frame(protocol, w.written());
  }

  void log(const LogLine& line) { sink.log(line.view()); }

  // --- ending
  void set_error(TunnelError e, StringView why) {
    if (error != TunnelError::None) return;
    error = e;
    (void)error_text.assign(why);
    log(LogLine("PPP: ").s(why));
  }
  void fail_now(TunnelError e, StringView why) {
    set_error(e, why);
    if (phase == Phase::Closed || phase == Phase::Failed) return;
    if (lcp.opened() || lcp.state() == ReqSent || lcp.state() == AckRcvd || lcp.state() == AckSent) {
      phase = Phase::Terminate;
      lcp.close();   // Terminate-Request; the link ends when it is acknowledged or times out
    } else {
      finish();
    }
  }
  void finish() {
    if (phase == Phase::Closed || phase == Phase::Failed) return;
    mppe_tx.wipe();
    mppe_rx.wipe();
    mppe_on = false;
    mppc_tx_on = mppc_rx_on = false;
    if (error != TunnelError::None) {
      phase = Phase::Failed;
    } else if (closing || (peer_ended && up_ms != 0)) {
      phase = Phase::Closed;
    } else {
      // The link ended before it was up, without a reason of ours: say what is known.
      if (lcp.refused_auth) {
        LogLine why("the server asks to sign in with ");
        why.s(lcp.refused_auth == kProtocolPap ? "PAP" : lcp.refused_auth == kProtocolEap ? "EAP" : lcp.refused_chap == kChapMsV2 ? "MS-CHAPv2" : lcp.refused_chap == kChapMd5 ? "CHAP" : "a method")
            .s(", which this connection does not allow (ppp_auth)");
        set_error(TunnelError::Unsupported, why.view());
      } else if (peer_ended) {
        set_error(TunnelError::Protocol, "the server ended the connection while it was being set up");
      } else {
        set_error(TunnelError::Timeout, "the server stopped answering while the connection was being set up");
      }
      phase = Phase::Failed;
    }
  }

  // --- phases
  void lcp_up();
  void lcp_down();
  void start_network();
  void check_running();
  void close_link();

  // --- input
  void input(ConstByteView frame_bytes);
  void dispatch(uint16_t protocol, ConstByteView info, bool was_encrypted);
  void control_input(Fsm& fsm, ConstByteView info);
  void protocol_reject(uint16_t protocol, ConstByteView info);
  void on_protocol_rejected(uint16_t protocol);
  void deliver_ip(uint16_t protocol, ConstByteView packet);

  // --- sign-in
  bool get_password();
  void auth_start();
  void auth_succeeded(Auth method);
  void auth_failed(TunnelError e, StringView why) { fail_now(e, why); }
  void pap_send();
  void pap_input(ConstByteView info);
  void chap_input(ConstByteView info);
  bool mschap_response(const uint8_t (&challenge)[16], uint8_t (&value)[49]);
  void mschap_keys();
  bool mschap_failure(StringView message, uint8_t id, bool in_eap);
  bool ask_new_password(String* out);
  bool change_password_fields(const mschapv2::Failure& failure, uint8_t (&fields)[mschapv2::kChangePasswordBytes]);
  void send_chap(uint8_t code, uint8_t id, ConstByteView data);
  void eap_input(ConstByteView info);
  void eap_respond(uint8_t id, ConstByteView data);
  void eap_nak_types(ByteWriter& w, bool tunneled) const;
  bool eap_has_alternative() const;
  bool eap_method(uint8_t id, uint8_t type, ConstByteView data, bool tunneled, ByteWriter& w);
  bool gtc_answer(ConstByteView prompt, ByteWriter& w);
  // PEAP may be used: allowed, set up, and with EAP-TLS inside, a certificate to sign in with.
  bool peap_usable() const { return (config.auth & kAuthPeap) && have_tls_config && (config.peap_inner != kEapTls || tls_config.identity); }
  void eap_tls_request(uint8_t id, uint8_t type, ConstByteView data);
  void eap_tls_succeeded();
  bool inner_request(uint8_t identifier, uint8_t type, ConstByteView data, ByteBuffer* response) override;
  bool inner_succeeded(uint8_t (&isk)[32]) override;

  // --- IPv6 router discovery
  void send_router_solicitation();
  void router_advertisement(ConstByteView packet);

  bool send_ip(ConstByteView packet);
  uint16_t inner_mtu() const;
};

// ---------------------------------------------------------------------------------------------------------------------------------
// Fsm

void Fsm::send(uint8_t code, uint8_t id, ConstByteView data) { (void)engine_.send_control(protocol_, code, id, data); }

void Fsm::start_timer() { deadline_ = engine_.now + engine_.config.restart_ms; }

void Fsm::send_request(bool retransmit) {
  if (!retransmit) {
    request_id_ = next_id_++;
    uint8_t buffer[256];
    ByteWriter w{ByteView(buffer)};
    add_options(w);
    sent_length_ = w.ok() ? static_cast<uint32_t>(w.position()) : 0;
    ByteView(sent_).first(sent_length_).copy_from(ConstByteView(buffer, sent_length_));
  }
  send(kConfReq, request_id_, ConstByteView(sent_, sent_length_));
  if (restart_count_) --restart_count_;
  start_timer();
}

void Fsm::send_terminate() {
  term_id_ = next_id_++;
  send(kTermReq, term_id_, ConstByteView());
  if (restart_count_) --restart_count_;
  start_timer();
}

void Fsm::finished() {
  stop_timer();
  layer_finished();
}

void Fsm::open() {
  refused_ = false;
  if (state_ == Initial) {
    state_ = Starting;
  } else if (state_ == Closed) {
    reset_options();
    nak_loops_ = 0;
    restart_counter(engine_.config.max_configure);
    send_request(false);
    state_ = ReqSent;
  }
}

void Fsm::lower_up() {
  if (state_ == Initial) {
    state_ = Closed;
  } else if (state_ == Starting) {
    reset_options();
    nak_loops_ = 0;
    restart_counter(engine_.config.max_configure);
    send_request(false);
    state_ = ReqSent;
  }
}

void Fsm::lower_down() {
  stop_timer();
  switch (state_) {
    case Closed: case Closing: state_ = Initial; break;
    case Stopped: case Stopping: case ReqSent: case AckRcvd: case AckSent: state_ = Starting; break;
    case Opened: state_ = Starting; layer_down(); break;
    default: break;
  }
}

void Fsm::close() {
  switch (state_) {
    case Starting: state_ = Initial; finished(); break;
    case Stopped: state_ = Closed; break;
    case Stopping: state_ = Closing; break;
    case ReqSent: case AckRcvd: case AckSent:
      restart_counter(engine_.config.max_terminate);
      send_terminate();
      state_ = Closing;
      break;
    case Opened:
      layer_down();
      restart_counter(engine_.config.max_terminate);
      send_terminate();
      state_ = Closing;
      break;
    default: break;
  }
}

void Fsm::protocol_rejected() {
  const bool was_open = state_ == Opened;
  stop_timer();
  state_ = Stopped;
  refused_ = true;
  if (was_open) layer_down();
  layer_finished();
}

void Fsm::timer(uint64_t now) {
  if (!deadline_ || now < deadline_) return;
  deadline_ = 0;
  switch (state_) {
    case Closing: case Stopping:
      if (restart_count_ > 0) {
        send_terminate();
      } else {
        state_ = state_ == Closing ? Closed : Stopped;
        finished();
      }
      break;
    case ReqSent: case AckRcvd: case AckSent:
      if (restart_count_ > 0) {
        send_request(true);
        if (state_ == AckRcvd) state_ = ReqSent;
      } else {
        state_ = Stopped;
        finished();
      }
      break;
    default: break;
  }
}

void Fsm::input(uint8_t code, uint8_t id, ConstByteView data, ConstByteView whole) {
  if (state_ == Initial || state_ == Starting) return;   // RFC 1661 4.2: not expected, discard
  switch (code) {
    case kConfReq: on_request(id, data); return;
    case kConfAck: on_ack(id, data); return;
    case kConfNak: on_nak(id, data, false); return;
    case kConfRej: on_nak(id, data, true); return;
    case kTermReq: on_term_request(id, data); return;
    case kTermAck: on_term_ack(); return;
    case kCodeRej: on_code_reject(data); return;
    default:
      if (!extended(code, id, data)) {
        const ConstByteView quoted = whole.at_most(engine_.lcp.peer_mru > 4 ? engine_.lcp.peer_mru - 4u : 0u);
        send(kCodeRej, next_id_++, quoted);
      }
      return;
  }
}

void Fsm::on_request(uint8_t id, ConstByteView data) {
  switch (state_) {
    case Closed: send(kTermAck, id, ConstByteView()); return;
    case Closing: case Stopping: return;
    case Opened:
      layer_down();
      reset_options();
      restart_counter(engine_.config.max_configure);
      send_request(false);
      state_ = ReqSent;
      break;
    case Stopped:
      reset_options();
      nak_loops_ = 0;
      restart_counter(engine_.config.max_configure);
      send_request(false);
      state_ = ReqSent;
      break;
    default: break;
  }
  uint8_t reply[256];
  ByteWriter w{ByteView(reply)};
  const uint8_t code = request_options(data, w, nak_loops_ >= engine_.config.max_failure);
  if (code == 0 || !w.ok()) [[unlikely]] return;
  send(code, id, w.written());
  if (code == kConfAck) {
    nak_loops_ = 0;
    if (state_ == AckRcvd) {
      stop_timer();
      state_ = Opened;
      layer_up();
    } else {
      state_ = AckSent;
    }
  } else {
    if (code == kConfNak) ++nak_loops_;
    if (state_ == AckSent) state_ = ReqSent;
  }
}

void Fsm::on_ack(uint8_t id, ConstByteView data) {
  if (id != request_id_ || !data.equals(ConstByteView(sent_, sent_length_))) return;   // not an answer to our current request
  switch (state_) {
    case Closed: case Stopped: send(kTermAck, id, ConstByteView()); break;
    case ReqSent:
      state_ = AckRcvd;
      restart_counter(engine_.config.max_configure);
      start_timer();
      break;
    case AckRcvd:
      send_request(false);
      state_ = ReqSent;
      break;
    case AckSent:
      stop_timer();
      restart_counter(engine_.config.max_configure);
      state_ = Opened;
      layer_up();
      break;
    case Opened:
      layer_down();
      send_request(false);
      state_ = ReqSent;
      break;
    default: break;
  }
}

void Fsm::on_nak(uint8_t id, ConstByteView data, bool reject) {
  if (id != request_id_) return;
  switch (state_) {
    case Closed: case Stopped: send(kTermAck, id, ConstByteView()); return;
    case ReqSent: case AckSent: case AckRcvd: case Opened: break;
    default: return;
  }
  const bool ok = reject ? reject_options(data) : nak_options(data);
  if (!ok) return;
  if (state_ == Opened) layer_down();
  if (state_ == ReqSent || state_ == AckSent) restart_counter(engine_.config.max_configure);
  // (a layer may have given up on the negotiation while handling it)
  if (state_ == Stopped || state_ == Closing || state_ == Closed) return;
  send_request(false);
  if (state_ == AckRcvd || state_ == Opened) state_ = ReqSent;
}

void Fsm::on_term_request(uint8_t id, ConstByteView data) {
  peer_terminated(data);
  switch (state_) {
    case ReqSent: case AckRcvd: case AckSent:
      send(kTermAck, id, ConstByteView());
      state_ = ReqSent;
      break;
    case Opened:
      layer_down();
      restart_counter(0);
      send(kTermAck, id, ConstByteView());
      state_ = Stopping;
      start_timer();
      break;
    default: send(kTermAck, id, ConstByteView()); break;
  }
}

void Fsm::on_term_ack() {
  switch (state_) {
    case Closing: state_ = Closed; finished(); break;
    case Stopping: state_ = Stopped; finished(); break;
    case AckRcvd: state_ = ReqSent; break;
    case Opened:
      layer_down();
      send_request(false);
      state_ = ReqSent;
      break;
    default: break;
  }
}

void Fsm::on_code_reject(ConstByteView data) {
  if (data.empty()) return;
  const uint8_t code = data[0];
  if (code == 0 || code > kCodeRej) return;   // RXJ+: a code the peer may well not know
  // RXJ-: the peer does not know a code the protocol cannot do without.
  switch (state_) {
    case Closing: state_ = Closed; finished(); break;
    case Stopping: case ReqSent: case AckRcvd: case AckSent: state_ = Stopped; finished(); break;
    case Opened:
      layer_down();
      restart_counter(engine_.config.max_terminate);
      send_terminate();
      state_ = Stopping;
      break;
    default: break;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// LCP

void LcpFsm::reset_options() {
  want_mru_ = engine_.config.mru != 1500;
  our_mru = engine_.config.mru;
  want_magic_ = true;
  (void)engine_.random.fill(bytes_of(our_magic));
  if (our_magic == 0) our_magic = 0x5A5A1234;
  want_pfc_ = want_acfc_ = engine_.config.header_compression;
  // What the peer agreed to happens again from the start.
  send_pfc = send_acfc = false;
  peer_mru = 1500;
}

void LcpFsm::add_options(ByteWriter& out) {
  if (want_mru_) {
    out.u8(kOptMru);
    out.u8(4);
    out.be16(our_mru);
  }
  if (want_magic_) {
    out.u8(kOptMagic);
    out.u8(6);
    out.be32(our_magic);
  }
  if (want_pfc_) {
    out.u8(kOptPfc);
    out.u8(2);
  }
  if (want_acfc_) {
    out.u8(kOptAcfc);
    out.u8(2);
  }
}

bool LcpFsm::nak_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type == kOptMru && value.size() == 2) {
      const uint16_t mru = load16(value);
      // The peer would rather we took frames of this size: take it if it is one this end can live with.
      if (mru >= 128 && mru <= engine_.config.mru) {
        our_mru = mru;
        want_mru_ = mru != 1500;
      } else if (mru > engine_.config.mru) {
        want_mru_ = true;
      }
    } else if (type == kOptMagic && value.size() == 4) {
      (void)engine_.random.fill(bytes_of(our_magic));   // RFC 1661 6.4: a Nak of our magic number may mean a looped link
      if (our_magic == 0) our_magic = 0x1234A5A5;
    }
    // (hints for options we did not ask for - an authentication protocol, say - are not taken: this end asks for none)
  }
  return !walk.malformed();
}

bool LcpFsm::reject_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type == kOptMru) want_mru_ = false, our_mru = 1500;
    else if (type == kOptMagic) want_magic_ = false;
    else if (type == kOptPfc) want_pfc_ = false;
    else if (type == kOptAcfc) want_acfc_ = false;
  }
  return !walk.malformed();
}

uint8_t LcpFsm::request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) {
  uint8_t naks[256], rejects[256];
  ByteWriter nak{ByteView(naks)}, rej{ByteView(rejects)};
  uint16_t mru = 1500, auth = 0;
  uint8_t chap = 0;
  bool pfc = false, acfc = false;
  uint32_t magic = 0;
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  const uint32_t allowed = engine_.config.auth;
  while (walk.next(&type, &value, &whole)) {
    switch (type) {
      case kOptMru:
        if (value.size() != 2) {
          rej.bytes(whole);
        } else if (load16(value) < 128) {
          nak.u8(kOptMru);
          nak.u8(4);
          nak.be16(128);
        } else {
          mru = load16(value);
        }
        break;
      case kOptAccm:
        if (value.size() != 4) rej.bytes(whole);   // (taken: there is nothing to escape on a synchronous link)
        break;
      case kOptAuth: {
        uint16_t proto = value.size() >= 2 ? load16(value) : 0;
        uint8_t algorithm = value.size() >= 3 ? value[2] : 0;
        const bool pap_ok = proto == kProtocolPap && value.size() == 2 && (allowed & kAuthPap);
        const bool md5_ok = proto == kProtocolChap && value.size() == 3 && algorithm == kChapMd5 && (allowed & kAuthChap);
        const bool ms_ok = proto == kProtocolChap && value.size() == 3 && algorithm == kChapMsV2 && (allowed & kAuthMsChapV2);
        const bool eap_ok = proto == kProtocolEap && value.size() == 2 && (allowed & kAuthEapAny);
        if (pap_ok || md5_ok || ms_ok || eap_ok) {
          auth = proto;
          chap = proto == kProtocolChap ? algorithm : 0;
        } else {
          refused_auth = proto ? proto : 1;
          refused_chap = algorithm;
          if (reject_naks && ++auth_insisted > 2) auth_impasse = true;
          // Suggest the best method the profile allows.
          nak.u8(kOptAuth);
          if (allowed & kAuthMsChapV2) {
            nak.u8(5);
            nak.be16(kProtocolChap);
            nak.u8(kChapMsV2);
          } else if (allowed & kAuthEapAny) {
            nak.u8(4);
            nak.be16(kProtocolEap);
          } else if (allowed & kAuthChap) {
            nak.u8(5);
            nak.be16(kProtocolChap);
            nak.u8(kChapMd5);
          } else {
            nak.u8(4);
            nak.be16(kProtocolPap);
          }
        }
        break;
      }
      case kOptMagic:
        if (value.size() != 4) {
          rej.bytes(whole);
        } else {
          magic = load32(value);
          if (magic == 0 || (want_magic_ && magic == our_magic)) {   // zero is not allowed; our own number back means a loop
            uint32_t other = 0;
            (void)engine_.random.fill(bytes_of(other));
            if (other == 0 || other == our_magic) other ^= 0x6B8B4567;
            nak.u8(kOptMagic);
            nak.u8(6);
            nak.be32(other);
          }
        }
        break;
      case kOptPfc:
        if (value.size() != 0) rej.bytes(whole);
        else pfc = true;
        break;
      case kOptAcfc:
        if (value.size() != 0) rej.bytes(whole);
        else acfc = true;
        break;
      default:
        rej.bytes(whole);   // Quality-Protocol, Callback, multilink (MRRU, SSNHF, Endpoint Discriminator), ...: not done here
        break;
    }
  }
  if (walk.malformed()) [[unlikely]] return 0;
  if (reject_naks && nak.position()) rej.bytes(ConstByteView(naks, nak.position()));
  if (rej.position()) {
    reply.bytes(ConstByteView(rejects, rej.position()));
    return kConfRej;
  }
  if (nak.position()) {
    reply.bytes(ConstByteView(naks, nak.position()));
    return kConfNak;
  }
  reply.bytes(options);
  peer_mru = mru;
  auth_protocol = auth;
  chap_algorithm = chap;
  peer_magic = magic;
  send_pfc = pfc;
  send_acfc = acfc;
  return kConfAck;
}

void LcpFsm::layer_up() { engine_.lcp_up(); }
void LcpFsm::layer_down() { engine_.lcp_down(); }
void LcpFsm::layer_finished() { engine_.finish(); }

void LcpFsm::peer_terminated(ConstByteView data) {
  if (engine_.peer_ended) return;
  engine_.peer_ended = true;
  LogLine line("PPP: the server ended the link");
  if (!data.empty()) line.s(": ").s(StringView(data));
  engine_.log(line);
  if (state() == Opened) engine_.phase = PppEngine::Phase::Terminate;
}

bool LcpFsm::extended(uint8_t code, uint8_t id, ConstByteView data) {
  switch (code) {
    case kProtRej:
      if (state() == Opened && data.size() >= 2) engine_.on_protocol_rejected(load16(data));
      return true;
    case kEchoReq:
      if (state() == Opened && data.size() >= 4) {
        uint8_t reply[kFrameBytes];
        const uint64_t n = data.size() < sizeof reply ? data.size() : sizeof reply;
        ByteView out(reply, n);
        out.copy_from(data.first(n));
        out[0] = static_cast<uint8_t>(our_magic >> 24);
        out[1] = static_cast<uint8_t>(our_magic >> 16);
        out[2] = static_cast<uint8_t>(our_magic >> 8);
        out[3] = static_cast<uint8_t>(our_magic);
        send(kEchoRep, id, out);
      }
      return true;
    case kEchoRep:
      if (state() == Opened && data.size() >= 4) {
        if (want_magic_ && load32(data) == our_magic && our_magic != 0) {
          engine_.log(LogLine("PPP: an echo reply carried our own magic number: the link may be looped"));
          return true;
        }
        engine_.echo_outstanding = 0;
      }
      return true;
    case kDiscardReq: case kIdentification: case kTimeRemaining: return true;
    default: return false;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// IPCP

void IpcpFsm::reset_options() {
  want_address_ = true;
  want_dns_[0] = want_dns_[1] = true;
  ours = peer = kAnyAddress;
  dns[0] = dns[1] = kAnyAddress;
}

void IpcpFsm::add_options(ByteWriter& out) {
  if (want_address_) {
    out.u8(kOptIpAddress);
    out.u8(6);
    ours.write(out);
  }
  if (want_dns_[0]) {
    out.u8(kOptPrimaryDns);
    out.u8(6);
    dns[0].write(out);
  }
  if (want_dns_[1]) {
    out.u8(kOptSecondaryDns);
    out.u8(6);
    dns[1].write(out);
  }
}

bool IpcpFsm::nak_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (value.size() != 4) continue;
    const Ipv4Address a = Ipv4Address::make(value[0], value[1], value[2], value[3]);
    if (type == kOptIpAddress && want_address_) ours = a;
    else if (type == kOptPrimaryDns && want_dns_[0]) dns[0] = a;
    else if (type == kOptSecondaryDns && want_dns_[1]) dns[1] = a;
  }
  return !walk.malformed();
}

bool IpcpFsm::reject_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type == kOptIpAddress) want_address_ = false;
    else if (type == kOptPrimaryDns) want_dns_[0] = false;
    else if (type == kOptSecondaryDns) want_dns_[1] = false;
  }
  return !walk.malformed();
}

uint8_t IpcpFsm::request_options(ConstByteView options, ByteWriter& reply, bool) {
  uint8_t rejects[256];
  ByteWriter rej{ByteView(rejects)};
  Ipv4Address address = kAnyAddress;
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type == kOptIpAddress && value.size() == 4 && (value[0] | value[1] | value[2] | value[3]) != 0) {
      address = Ipv4Address::make(value[0], value[1], value[2], value[3]);
    } else {
      // An address of 0 (the server wants one from us: this end has none to give), VJ compression, the old IP-Addresses option,
      // the server asking us for DNS or NBNS servers: refused.
      rej.bytes(whole);
    }
  }
  if (walk.malformed()) [[unlikely]] return 0;
  if (rej.position()) {
    reply.bytes(ConstByteView(rejects, rej.position()));
    return kConfRej;
  }
  reply.bytes(options);
  peer = address;
  return kConfAck;
}

void IpcpFsm::layer_up() {
  if (ours.is_unspecified()) {
    engine_.log(LogLine("PPP: the server gave this end no IPv4 address; IPv4 is off"));
    close();
    return;
  }
  LogLine line("PPP: IPv4 ");
  line.ip(IpAddress(ours));
  if (!peer.is_unspecified()) line.s(", server ").ip(IpAddress(peer));
  for (const Ipv4Address& d : dns)
    if (!d.is_unspecified()) line.s(", DNS ").ip(IpAddress(d));
  engine_.log(line);
  engine_.check_running();
}

void IpcpFsm::layer_down() {}
void IpcpFsm::layer_finished() { engine_.check_running(); }

// ---------------------------------------------------------------------------------------------------------------------------------
// IPV6CP

void Ipv6cpFsm::reset_options() {
  want_id_ = true;
  do {
    (void)engine_.random.fill(ByteView(ours));
  } while (load32(ConstByteView(ours)) == 0 && load32(ConstByteView(ours).dropped(4)) == 0);
  ByteView(peer).fill(0);
}

void Ipv6cpFsm::add_options(ByteWriter& out) {
  if (want_id_) {
    out.u8(kOptInterfaceId);
    out.u8(10);
    out.bytes(ConstByteView(ours));
  }
}

bool Ipv6cpFsm::nak_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type != kOptInterfaceId || value.size() != 8) continue;
    bool zero = true;
    for (uint8_t b : value) zero &= b == 0;
    // RFC 5072 4.1: take the peer's suggestion unless it is zero or the peer's own; else pick another.
    if (!zero && !value.equals(ConstByteView(peer))) ByteView(ours).copy_from(value);
    else (void)engine_.random.fill(ByteView(ours));
  }
  return !walk.malformed();
}

bool Ipv6cpFsm::reject_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole))
    if (type == kOptInterfaceId) want_id_ = false;
  if (!want_id_) {
    // Without interface identifiers there is no link-local address to speak from (RFC 5072 4.1): give IPv6 up.
    engine_.log(LogLine("PPP: the server refused IPv6 interface identifiers; IPv6 is off"));
    close();
  }
  return !walk.malformed();
}

uint8_t Ipv6cpFsm::request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) {
  uint8_t naks[64], rejects[256];
  ByteWriter nak{ByteView(naks)}, rej{ByteView(rejects)};
  uint8_t id[8] = {};
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type == kOptInterfaceId && value.size() == 8) {
      bool zero = true;
      for (uint8_t b : value) zero &= b == 0;
      if (zero || value.equals(ConstByteView(ours))) {
        uint8_t other[8];
        do {
          (void)engine_.random.fill(ByteView(other));
        } while (ConstByteView(other).equals(ConstByteView(ours)));
        nak.u8(kOptInterfaceId);
        nak.u8(10);
        nak.bytes(ConstByteView(other));
      } else {
        ByteView(id).copy_from(value);
      }
    } else {
      rej.bytes(whole);   // IPv6-Compression-Protocol and anything else
    }
  }
  if (walk.malformed()) [[unlikely]] return 0;
  if (reject_naks && nak.position()) rej.bytes(ConstByteView(naks, nak.position()));
  if (rej.position()) {
    reply.bytes(ConstByteView(rejects, rej.position()));
    return kConfRej;
  }
  if (nak.position()) {
    reply.bytes(ConstByteView(naks, nak.position()));
    return kConfNak;
  }
  reply.bytes(options);
  ByteView(peer).copy_from(ConstByteView(id));
  return kConfAck;
}

void Ipv6cpFsm::layer_up() {
  LogLine line("PPP: IPv6 link up, interface identifier ");
  for (uint32_t i = 0; i < 8; i += 2) {
    if (i) line.s(":");
    line.hex(load16(ConstByteView(ours).subview(i, 2)), 4);
  }
  engine_.log(line);
  engine_.ra_received = false;
  engine_.rs_sent = 0;
  engine_.ra_deadline = engine_.now + engine_.config.router_wait_ms;
  engine_.send_router_solicitation();
  engine_.check_running();
}

void Ipv6cpFsm::layer_finished() { engine_.check_running(); }

void Ipv6cpFsm::layer_down() {
  engine_.addresses.ipv6 = kIpv6Any;
  engine_.addresses.ipv6_prefix = 128;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// CCP / MPPE

void CcpFsm::reset_options() {
  want_mppe_ = true;
  our_bits = (engine_.config.mppe_bits & kMppeKeyBits) | kMppeStateless | (engine_.config.mppc ? kMppc : 0);
  peer_bits = 0;
}

void CcpFsm::add_options(ByteWriter& out) {
  if (!want_mppe_) return;
  out.u8(kOptMppe);
  out.u8(6);
  out.be32(our_bits);
}

bool CcpFsm::nak_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole)) {
    if (type != kOptMppe || value.size() != 4) continue;
    const uint32_t v = load32(value);
    const uint32_t key = strongest_key(v & engine_.config.mppe_bits);
    if (!key) {
      engine_.log(LogLine("PPP: the server offers only MPPE key lengths this connection does not allow (mppe_bits)"));
      close();
      return true;
    }
    const bool stateless = (v & kMppeStateless) != 0;
    if (!stateless && !engine_.config.mppe_stateful) {
      engine_.log(LogLine("PPP: the server offers only stateful MPPE, which this connection does not allow (mppe_stateful)"));
      close();
      return true;
    }
    our_bits = key | (stateless ? kMppeStateless : 0) | (engine_.config.mppc ? (v & kMppc) : 0);   // (MPPC only if both want it)
  }
  return !walk.malformed();
}

bool CcpFsm::reject_options(ConstByteView options) {
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  while (walk.next(&type, &value, &whole))
    if (type == kOptMppe) want_mppe_ = false;
  if (!want_mppe_) {
    engine_.log(LogLine("PPP: the server refused MPPE encryption"));
    close();
  }
  return !walk.malformed();
}

uint8_t CcpFsm::request_options(ConstByteView options, ByteWriter& reply, bool reject_naks) {
  uint8_t naks[64], rejects[256];
  ByteWriter nak{ByteView(naks)}, rej{ByteView(rejects)};
  uint32_t accepted = 0;
  OptionWalker walk(options);
  uint8_t type;
  ConstByteView value, whole;
  const uint32_t allowed = engine_.config.mppe_bits & kMppeKeyBits;
  while (walk.next(&type, &value, &whole)) {
    if (type != kOptMppe || value.size() != 4) {
      rej.bytes(whole);   // MPPC alone, Deflate, BSD-Compress, Predictor ...: compression is not done
      continue;
    }
    const uint32_t v = load32(value);
    const uint32_t keys = v & kMppeKeyBits;
    const bool one_key = keys != 0 && (keys & (keys - 1)) == 0;
    const bool stateless = (v & kMppeStateless) != 0;
    const bool mppc_ok = !(v & kMppc) || engine_.config.mppc;
    const bool good = one_key && (keys & allowed) && mppc_ok && !(v & kMppeObsolete) && (stateless || engine_.config.mppe_stateful) &&
                      (v & ~(kMppeKeyBits | kMppeStateless | kMppc | kMppeObsolete)) == 0;
    if (good) {
      accepted = v;
      continue;
    }
    const uint32_t key = strongest_key((keys & allowed) ? (keys & allowed) : allowed);
    const bool want_stateless = stateless || !engine_.config.mppe_stateful;
    nak.u8(kOptMppe);
    nak.u8(6);
    nak.be32(key | (want_stateless ? kMppeStateless : 0) | (engine_.config.mppc ? (v & kMppc) : 0));
  }
  if (walk.malformed()) [[unlikely]] return 0;
  if (reject_naks && nak.position()) rej.bytes(ConstByteView(naks, nak.position()));
  if (rej.position()) {
    reply.bytes(ConstByteView(rejects, rej.position()));
    return kConfRej;
  }
  if (nak.position()) {
    reply.bytes(ConstByteView(naks, nak.position()));
    return kConfNak;
  }
  reply.bytes(options);
  peer_bits = accepted;
  return kConfAck;
}

void CcpFsm::layer_up() {
  const uint32_t send_key = peer_bits & kMppeKeyBits, receive_key = our_bits & kMppeKeyBits;
  const bool send_stateless = (peer_bits & kMppeStateless) != 0, receive_stateless = (our_bits & kMppeStateless) != 0;
  if (!send_key || !receive_key || !want_mppe_) {
    // CCP came up without MPPE in one direction (the peer acked an empty request): nothing would be encrypted.
    engine_.log(LogLine("PPP: CCP agreed on no encryption"));
    close();
    return;
  }
  if (send_key != receive_key || send_stateless != receive_stateless) {
    engine_.fail_now(TunnelError::Protocol, "the server agreed on different MPPE settings for each direction");
    return;
  }
  uint8_t send_start[16], receive_start[16];
  const uint32_t n = key_bytes(send_key);
  bool keys = true;
  if (engine_.eap_keys_direct) {
    // EAP-TLS and PEAP: the master keys truncated to the key's length (RFC 3079 4 step 2); see eap_tls_succeeded.
    ByteView(send_start).first(n).copy_from(ConstByteView(engine_.eap_send_key).first(n));
    ByteView(receive_start).first(n).copy_from(ConstByteView(engine_.eap_receive_key).first(n));
  } else {
    keys = mschapv2::asymmetric_start_key(engine_.master_key, ByteView(send_start, n), true, false) &&
           mschapv2::asymmetric_start_key(engine_.master_key, ByteView(receive_start, n), false, false);
  }
  const bool ok = keys && engine_.mppe_tx.start(ConstByteView(send_start, n), send_key, !send_stateless) &&
                  engine_.mppe_rx.start(ConstByteView(receive_start, n), receive_key, !receive_stateless);
  wipe(ByteView(send_start));
  wipe(ByteView(receive_start));
  if (!ok) [[unlikely]] {
    engine_.fail_now(TunnelError::Internal, "the MPPE keys could not be made");
    return;
  }
  engine_.mppe_on = true;
  engine_.mppc_tx_on = (peer_bits & kMppc) != 0;
  engine_.mppc_rx_on = (our_bits & kMppc) != 0;
  engine_.mppc_tx.restart();
  engine_.mppc_rx.restart();
  reset_pending = false;
  LogLine line("PPP: MPPE-");
  line.s(key_name(send_key)).s(send_stateless ? " stateless" : " stateful");
  if (engine_.mppc_tx_on || engine_.mppc_rx_on)
    line.s(engine_.mppc_tx_on && engine_.mppc_rx_on ? ", MPPC compression" : engine_.mppc_tx_on ? ", MPPC compression (sending)" : ", MPPC compression (receiving)");
  engine_.log(line);
  // A router solicitation sent before encryption was agreed could not go out when MPPE is required: send it now, and wait from now.
  if (engine_.config.mppe == MppePolicy::Require && engine_.ipv6cp.opened() && !engine_.ra_received) {
    engine_.rs_sent = 0;
    engine_.ra_deadline = engine_.now + engine_.config.router_wait_ms;
    engine_.send_router_solicitation();
  }
  engine_.check_running();
}

void CcpFsm::layer_down() {
  engine_.mppe_on = false;
  engine_.mppc_tx_on = engine_.mppc_rx_on = false;
  engine_.mppe_tx.wipe();
  engine_.mppe_rx.wipe();
}

void CcpFsm::layer_finished() {
  if (engine_.config.mppe == MppePolicy::Require && engine_.phase != PppEngine::Phase::Terminate)
    engine_.fail_now(TunnelError::Unsupported, "MPPE encryption is required, and the server did not agree to it");
  else
    engine_.check_running();
}

bool CcpFsm::extended(uint8_t code, uint8_t id, ConstByteView data) {
  if (code == kResetReq) {
    if (state() == Opened) {
      engine_.mppe_tx.reset_requested();   // (the next frame is flushed: a new key and, with MPPC, an empty history)
      send(kResetAck, id, data);
    }
    return true;
  }
  if (code == kResetAck) {
    if (reset_pending && id == reset_id) reset_pending = false;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The engine's phases

void PppEngine::Impl::lcp_up() {
  echo_outstanding = 0;
  echo_next = config.echo_interval_ms ? now + config.echo_interval_ms : 0;
  LogLine line("PPP: LCP up, MRU ");
  line.u(lcp.peer_mru);
  if (lcp.send_pfc || lcp.send_acfc) line.s(lcp.send_pfc && lcp.send_acfc ? ", PFC and ACFC" : lcp.send_pfc ? ", PFC" : ", ACFC");
  log(line);
  auth_start();
}

void PppEngine::Impl::lcp_down() {
  ipcp.lower_down();
  ipv6cp.lower_down();
  ccp.lower_down();
  ccp.started = false;
  mppe_on = false;
  echo_next = 0;
  if (phase == Phase::Running || phase == Phase::Network || phase == Phase::Authenticate) {
    // The server renegotiates LCP: sign in again once it is back up.
    auth_done = false;
    if (phase != Phase::Terminate) phase = Phase::Establish;
  }
}

bool PppEngine::Impl::get_password() {
  if (have_password) return true;
  if (!secrets.secret(network::vpn::secrets::kPassword, &password)) {
    fail_now(TunnelError::Cancelled, "no password was given");
    return false;
  }
  have_password = true;
  return true;
}

void PppEngine::Impl::auth_start() {
  auth_done = false;
  eap_inner = 0;
  eap_server_proved = false;
  eap_have_last = false;
  eap_tls = UniquePointer<eap::TlsPeer>();
  peap_inner = 0;
  peap_inner_proved = false;
  gtc_rounds = 0;
  inner_error.clear();
  pending_error = TunnelError::None;
  eap_keys_direct = false;
  chap_answered = false;
  chap_resend = 0;
  switch (lcp.auth_protocol) {
    case kProtocolPap: auth = Auth::Pap; break;
    case kProtocolChap: auth = lcp.chap_algorithm == kChapMsV2 ? Auth::MsChapV2 : Auth::ChapMd5; break;
    case kProtocolEap: auth = Auth::Eap; break;
    default: auth = Auth::None; break;
  }
  if (auth == Auth::None) {
    log(LogLine("PPP: the server does not ask this end to sign in"));
    auth_succeeded(Auth::None);
    return;
  }
  phase = Phase::Authenticate;
  auth_deadline = now + config.auth_timeout_ms;
  // (The password is asked for when a method needs it: EAP-TLS signs in with the certificate alone.)
  if (auth == Auth::Pap) {
    if (!get_password()) return;
    pap_tries = 0;
    pap_id = static_cast<uint8_t>(pap_id + 1);
    pap_send();
  }
}

void PppEngine::Impl::auth_succeeded(Auth method) {
  auth_done = true;
  auth_deadline = 0;
  const char* name = method == Auth::Pap ? "PAP" : method == Auth::ChapMd5 ? "CHAP-MD5" : method == Auth::MsChapV2 ? "MS-CHAPv2"
                     : method == Auth::Eap ? (eap_inner == kEapMsChapV2 ? "EAP-MSCHAPv2" : eap_inner == kEapTls ? "EAP-TLS" : eap_inner == kEapPeap ? (config.peap_inner == kEapGtc ? "PEAP-GTC" : config.peap_inner == kEapTls ? "PEAP-TLS" : "PEAP-MSCHAPv2") : "EAP-MD5")
                     : "no sign-in";
  (void)description.assign(StringView(name));
  if (method != Auth::None) log(LogLine("PPP: signed in with ").s(name));
  if (password_changed) {
    password_changed = false;
    const bool saved = secrets.update_secret(network::vpn::secrets::kPassword, password.view());
    log(LogLine(saved ? "PPP: the server took the new password; the saved password was replaced" : "PPP: the server took the new password"));
  }
  start_network();
}

void PppEngine::Impl::start_network() {
  phase = Phase::Network;
  if (config.mppe == MppePolicy::Require && !have_keys) {
    fail_now(TunnelError::Unsupported, "MPPE encryption is required, but the sign-in the server chose (not MS-CHAPv2) gives no keys for it");
    return;
  }
  ipcp.open();
  ipcp.lower_up();
  if (config.ipv6) {
    ipv6cp.open();
    ipv6cp.lower_up();
  }
  if (config.mppe == MppePolicy::Require && !ccp.started) {
    ccp.started = true;
    ccp.open();
    ccp.lower_up();
  }
}

uint16_t PppEngine::Impl::inner_mtu() const {
  uint32_t mtu = lcp.peer_mru;
  const uint32_t link_limit = config.link_mtu > 4 ? config.link_mtu - 4u : 0u;   // (address, control and protocol fields)
  mtu = mtu < link_limit ? mtu : link_limit;
  if (mppe_on) mtu = mtu > kMppeOverhead ? mtu - kMppeOverhead : 0;
  if (config.mtu_override && config.mtu_override < mtu) mtu = config.mtu_override;
  return static_cast<uint16_t>(mtu);
}

void PppEngine::Impl::check_running() {
  if (phase != Phase::Network && phase != Phase::Running) return;
  const bool v4 = ipcp.opened(), v6 = ipv6cp.opened();
  const bool v4_settled = v4 || ipcp.gave_up();
  const bool v6_settled = !config.ipv6 || v6 || ipv6cp.gave_up();
  const bool ccp_settled = config.mppe != MppePolicy::Require ? (!ccp.started || ccp.opened() || ccp.gave_up()) : ccp.opened();
  if (phase == Phase::Network && v4_settled && v6_settled && !v4 && !v6) {
    fail_now(TunnelError::Unsupported, "no network protocol was agreed with the server (IPCP and IPV6CP both failed)");
    return;
  }
  const bool router_settled = !v6 || ra_received || now >= ra_deadline;
  if (phase == Phase::Network && v4_settled && v6_settled && ccp_settled && router_settled) {
    if (config.mppe == MppePolicy::Require && !mppe_on) {
      fail_now(TunnelError::Unsupported, "MPPE encryption is required, and the server did not agree to it");
      return;
    }
    addresses.ipv4 = v4 ? ipcp.ours : kAnyAddress;
    addresses.ipv4_prefix = 32;
    addresses.ipv4_peer = v4 ? ipcp.peer : kAnyAddress;
    // IPCP's servers first, then those a router advertisement named (kept from before).
    IpAddress from_ra[TunnelAddresses::kMaxDns];
    uint32_t ra_count = 0;
    for (uint32_t i = 0; i < addresses.dns_count; ++i)
      if (addresses.dns[i].v6) from_ra[ra_count++] = addresses.dns[i];
    addresses.dns_count = 0;
    for (const Ipv4Address& d : ipcp.dns)
      if (v4 && !d.is_unspecified()) (void)addresses.add_dns(IpAddress(d));
    for (uint32_t i = 0; i < ra_count; ++i) (void)addresses.add_dns(from_ra[i]);
    addresses.mtu = inner_mtu();
    phase = Phase::Running;
    up_ms = now;
    if (mppe_on) {
      LogLine line(description.view());
      line.s(", MPPE-").s(key_name(ccp.peer_bits & kMppeKeyBits)).s((ccp.peer_bits & kMppeStateless) ? " stateless" : " stateful");
      if (mppc_tx_on || mppc_rx_on) line.s(", MPPC");
      (void)description.assign(line.view());
    }
    log(LogLine("PPP: up, MTU ").u(addresses.mtu));
  }
  if (phase == Phase::Running) addresses.mtu = inner_mtu();
}

void PppEngine::Impl::close_link() {
  if (phase == Phase::Closed || phase == Phase::Failed) return;
  closing = true;
  if (lcp.state() == Initial || lcp.state() == Starting || lcp.state() == Closed || lcp.state() == Stopped) {
    finish();
    return;
  }
  phase = Phase::Terminate;
  lcp.close();
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Input

void PppEngine::Impl::input(ConstByteView bytes) {
  ByteReader in(bytes);
  uint8_t first = 0;
  if (!bytes.try_get(0, &first)) [[unlikely]] return;
  if (first == 0xFF) {   // address and control fields (RFC 1662 3.1)
    if (in.u8() != 0xFF || in.u8() != 0x03 || !in.ok()) [[unlikely]] return;
  }
  uint8_t p0 = 0;
  if (!in.peek_u8(0, &p0)) [[unlikely]] return;
  uint16_t protocol;
  if (p0 & 0x01) {
    protocol = in.u8();   // compressed protocol field (PFC)
  } else {
    protocol = in.be16();
    if (!in.ok() || !(protocol & 0x01)) [[unlikely]] return;   // RFC 1661 2: the least significant bit of the last octet is 1
  }
  dispatch(protocol, in.rest(), false);
}

void PppEngine::Impl::control_input(Fsm& fsm, ConstByteView info) {
  ByteReader in(info);
  const uint8_t code = in.u8(), id = in.u8();
  const uint16_t length = in.be16();
  if (!in.ok() || length < 4 || length > info.size()) [[unlikely]] return;   // RFC 1661 5: silently discarded
  fsm.input(code, id, info.subview(4, length - 4u), info.first(length));
}

void PppEngine::Impl::dispatch(uint16_t protocol, ConstByteView info, bool was_encrypted) {
  if (phase == Phase::Dead || phase == Phase::Closed || phase == Phase::Failed) return;
  if (protocol == kProtocolLcp) {
    control_input(lcp, info);
    return;
  }
  if (!lcp.opened()) return;   // RFC 1661 3.4: nothing but LCP before the link is established
  switch (protocol) {
    case kProtocolPap:
      if (auth == Auth::Pap && phase == Phase::Authenticate) pap_input(info);
      return;
    case kProtocolChap:
      if ((auth == Auth::ChapMd5 || auth == Auth::MsChapV2) && phase != Phase::Establish) chap_input(info);
      return;
    case kProtocolEap:
      if (auth == Auth::Eap && phase != Phase::Establish) eap_input(info);
      return;
    default: break;
  }
  if (phase != Phase::Network && phase != Phase::Running) return;   // network protocols wait for the sign-in (RFC 1661 3.5)
  switch (protocol) {
    case kProtocolIpcp: control_input(ipcp, info); return;
    case kProtocolIpv6cp:
      if (!config.ipv6) {
        protocol_reject(protocol, info);
        return;
      }
      control_input(ipv6cp, info);
      return;
    case kProtocolCcp:
      if (config.mppe == MppePolicy::Refuse || !have_keys) {
        protocol_reject(protocol, info);
        return;
      }
      if (!ccp.started) {   // allowed, not asked for: the server opens CCP, this end joins in
        ccp.started = true;
        ccp.open();
        ccp.lower_up();
      }
      control_input(ccp, info);
      return;
    case kProtocolCompressed: {
      if (!mppe_on || was_encrypted) {
        ++dropped;
        return;
      }
      uint16_t inner = 0;
      uint32_t length = 0;
      MppeDirection::Result r;
      if (mppc_rx_on) {
        uint32_t sealed = 0;
        r = mppe_rx.open(info, ByteView(mppc_buffer), &sealed);
        if (r == MppeDirection::Result::Ok) {
          if (!mppc_rx.decompress(info[0], ConstByteView(mppc_buffer, sealed), ByteView(plain), &length) || length == 0) {
            r = MppeDirection::Result::Lost;   // the history is out of step: as for a lost frame, the sender must flush
          } else {
            // The protocol field, compressed with the rest: one byte (PFC) or two.
            const uint32_t taken = (plain[0] & 0x01) ? 1 : 2;
            if (length < taken) [[unlikely]] {
              ++dropped;
              return;
            }
            inner = taken == 1 ? plain[0] : static_cast<uint16_t>((plain[0] << 8) | plain[1]);
            length -= taken;
            ByteView(plain).first(length).copy_from(ConstByteView(plain).subview(taken, length));
          }
        }
      } else {
        r = mppe_rx.decrypt(info, &inner, ByteView(plain), &length);
      }
      if (r == MppeDirection::Result::Ok) {
        if (inner < 0x0021 || inner > 0x00FA) {   // RFC 3078 1: only network-layer data travels encrypted
          ++dropped;
          return;
        }
        dispatch(inner, ConstByteView(plain, length), true);
        return;
      }
      ++dropped;
      if (r == MppeDirection::Result::Lost && !ccp.reset_pending) {   // RFC 3078 8.2: ask the sender to flush
        ccp.reset_pending = true;
        ccp.reset_id = static_cast<uint8_t>(ccp.reset_id + 1);
        ccp.reset_next = now + config.restart_ms;
        (void)send_control(kProtocolCcp, kResetReq, ccp.reset_id, ConstByteView());
      } else if (r == MppeDirection::Result::Fatal) {
        fail_now(TunnelError::Protocol, "too many frames failed MPPE decryption");
      }
      return;
    }
    case kProtocolIpv4: case kProtocolIpv6:
      if (mppe_on && !was_encrypted) {   // an unencrypted packet on an encrypted link: refused
        ++dropped;
        return;
      }
      deliver_ip(protocol, info);
      return;
    default: protocol_reject(protocol, info); return;
  }
}

void PppEngine::Impl::protocol_reject(uint16_t protocol, ConstByteView info) {
  if (!lcp.opened()) return;
  uint8_t data[kFrameBytes];
  ByteWriter w{ByteView(data)};
  w.be16(protocol);
  const uint32_t room = lcp.peer_mru > 6 ? lcp.peer_mru - 6u : 0u;   // the whole Protocol-Reject must fit the peer's MRU
  w.bytes(info.at_most(room < kFrameBytes - 16 ? room : kFrameBytes - 16));
  if (!w.ok()) return;
  (void)send_control(kProtocolLcp, kProtRej, static_cast<uint8_t>(echo_id++ ^ 0x80), w.written());
}

void PppEngine::Impl::on_protocol_rejected(uint16_t protocol) {
  switch (protocol) {
    case kProtocolIpcp:
      log(LogLine("PPP: the server does not do IPv4 (IPCP rejected)"));
      ipcp.protocol_rejected();
      check_running();
      return;
    case kProtocolIpv6cp:
      log(LogLine("PPP: the server does not do IPv6 (IPV6CP rejected)"));
      ipv6cp.protocol_rejected();
      check_running();
      return;
    case kProtocolCcp:
      log(LogLine("PPP: the server does not do compression or encryption (CCP rejected)"));
      ccp.protocol_rejected();
      return;
    case kProtocolLcp: case kProtocolPap: case kProtocolChap: case kProtocolEap:
      fail_now(TunnelError::Protocol, "the server rejected a protocol the link cannot do without");
      return;
    default: return;   // (IP itself rejected: its control protocol will say so)
  }
}

void PppEngine::Impl::deliver_ip(uint16_t protocol, ConstByteView packet) {
  if (packet.empty()) return;
  const uint8_t version = packet[0] >> 4;
  if ((protocol == kProtocolIpv4 && (version != 4 || !ipcp.opened())) || (protocol == kProtocolIpv6 && (version != 6 || !ipv6cp.opened()))) {
    ++dropped;
    return;
  }
  if (protocol == kProtocolIpv6) router_advertisement(packet);
  ++packets_in;
  bytes_in += packet.size();
  sink.deliver(packet);
}

uint32_t PppEngine::Impl::seal_frame(uint16_t protocol, ConstByteView payload) {
  if (!mppc_tx_on) return mppe_tx.encrypt(protocol, payload, ByteView(plain));
  // RFC 3078 3 / RFC 2118: the protocol field and data compressed, then encrypted, under one header. A frame MPPE flushes (a new key)
  // empties the history too, and a history the compressor emptied (data that did not compress, a Reset-Request) flushes the key.
  if (payload.size() + 2 > sizeof mppc_buffer || payload.size() + 4 > sizeof plain) [[unlikely]] return 0;
  mppc_buffer[0] = static_cast<uint8_t>(protocol >> 8);
  mppc_buffer[1] = static_cast<uint8_t>(protocol);
  ByteView(mppc_buffer).subview(2, payload.size()).copy_from(payload);
  const ConstByteView frame_in(mppc_buffer, payload.size() + 2);
  uint8_t header[2];
  const bool flushed = mppe_tx.begin_frame(mppc_tx.flush_pending(), header);
  media::mppc::Compressor::Packet packet;
  if (!mppc_tx.compress(frame_in, ByteView(plain).subview(2, frame_in.size()), flushed, &packet)) [[unlikely]] return 0;
  plain[0] = static_cast<uint8_t>(header[0] | (packet.flags & (media::mppc::kAtFront | media::mppc::kCompressed)));
  plain[1] = header[1];
  mppe_tx.seal(ByteView(plain).subview(2, packet.length));
  mppc_in += frame_in.size();
  mppc_out += packet.length;
  return packet.length + 2;
}

bool PppEngine::Impl::send_ip(ConstByteView packet) {
  if (packet.empty() || packet.size() > addresses.mtu) [[unlikely]] return false;
  const uint8_t version = packet[0] >> 4;
  uint16_t protocol;
  if (version == 4 && ipcp.opened()) protocol = kProtocolIpv4;
  else if (version == 6 && ipv6cp.opened()) protocol = kProtocolIpv6;
  else return false;
  bool ok;
  if (mppe_on) {
    const uint32_t n = seal_frame(protocol, packet);
    ok = n != 0 && send_frame(kProtocolCompressed, ConstByteView(plain, n));
  } else if (config.mppe == MppePolicy::Require) {
    ok = false;
  } else {
    ok = send_frame(protocol, packet);
  }
  if (ok) {
    ++packets_out;
    bytes_out += packet.size();
  }
  return ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// PAP (RFC 1334 2.2)

void PppEngine::Impl::pap_send() {
  uint8_t data[2 + 255 + 255];
  if (user.size() > 255 || password.size() > 255) {
    fail_now(TunnelError::Configuration, "the user name or password is too long for PAP (255 bytes at most)");
    return;
  }
  ByteWriter w{ByteView(data)};
  w.u8(static_cast<uint8_t>(user.size()));
  w.bytes(user.view().bytes());
  w.u8(static_cast<uint8_t>(password.size()));
  w.bytes(password.view().bytes());
  (void)send_control(kProtocolPap, 1, pap_id, w.written());
  wipe(ByteView(data));
  ++pap_tries;
  pap_next = now + config.restart_ms;
}

void PppEngine::Impl::pap_input(ConstByteView info) {
  ByteReader in(info);
  const uint8_t code = in.u8(), id = in.u8();
  const uint16_t length = in.be16();
  if (!in.ok() || length < 4 || length > info.size() || id != pap_id) return;
  const ConstByteView body = info.subview(4, length - 4u);
  StringView message;
  if (!body.empty() && body[0] <= body.size() - 1) message = StringView(body.subview(1, body[0]));
  if (code == 2) {   // Authenticate-Ack
    pap_next = 0;
    if (!message.empty()) log(LogLine("PPP: the server says: ").s(message));
    auth_succeeded(Auth::Pap);
  } else if (code == 3) {   // Authenticate-Nak
    LogLine why("the server refused the user name or password");
    if (!message.empty()) why.s(" (").s(message).s(")");
    auth_failed(TunnelError::Authentication, why.view());
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// CHAP-MD5 (RFC 1994) and MS-CHAPv2 (RFC 2759)

bool PppEngine::Impl::mschap_response(const uint8_t (&challenge)[16], uint8_t (&value)[49]) {
  ByteView(authenticator_challenge).copy_from(ConstByteView(challenge));
  if (!random.fill(ByteView(peer_challenge))) [[unlikely]] {
    fail_now(TunnelError::Internal, "no random numbers");
    return false;
  }
  if (!mschapv2::generate_nt_response(authenticator_challenge, peer_challenge, user.view(), password.view(), nt_response)) {
    fail_now(TunnelError::Configuration, "the password cannot be used with MS-CHAPv2 (it must be valid text of at most 256 characters)");
    return false;
  }
  ByteView v(value);
  v.fill(0);
  v.first(16).copy_from(ConstByteView(peer_challenge));
  v.subview(24, 24).copy_from(ConstByteView(nt_response));
  return true;
}

void PppEngine::Impl::mschap_keys() {
  uint8_t hash[16], hash_hash[16];
  if (!mschapv2::nt_password_hash(password.view(), hash)) return;
  mschapv2::hash_nt_password_hash(hash, hash_hash);
  mschapv2::master_key(hash_hash, nt_response, master_key);
  uint8_t send[16], receive[16];
  if (mschapv2::asymmetric_start_key(master_key, ByteView(send), true, false) && mschapv2::asymmetric_start_key(master_key, ByteView(receive), false, false)) {
    ByteView(hlak).first(16).copy_from(ConstByteView(send));
    ByteView(hlak).subview(16, 16).copy_from(ConstByteView(receive));
    have_keys = true;
  }
  wipe(ByteView(hash));
  wipe(ByteView(hash_hash));
  wipe(ByteView(send));
  wipe(ByteView(receive));
}

namespace {

const char* mschap_error_text(uint64_t code) {
  switch (code) {
    case mschapv2::kErrorRestrictedLogonHours: return "the account may not sign in at this time of day (MS-CHAPv2 error 646)";
    case mschapv2::kErrorAccountDisabled: return "the account is disabled (MS-CHAPv2 error 647)";
    case mschapv2::kErrorPasswordExpired: return "the password has expired and the server does not let it be changed here (MS-CHAPv2 error 648)";
    case mschapv2::kErrorNoDialinPermission: return "the account has no permission to connect remotely (MS-CHAPv2 error 649)";
    case mschapv2::kErrorChangingPassword: return "the server did not take the new password (MS-CHAPv2 error 709)";
    default: return "the server refused the user name or password (MS-CHAPv2 error 691)";
  }
}

void wipe_string(String& s) {
  for (uint64_t i = 0; i < s.size(); ++i) s.set(i, 0);
}

}  // namespace

// Sends a CHAP packet of ours (a Response or a Change-Password) and keeps it to send again until Success or Failure comes.
void PppEngine::Impl::send_chap(uint8_t code, uint8_t id, ConstByteView data) {
  chap_id = id;
  chap_answered = true;
  chap_last_code = code;
  chap_last_length = static_cast<uint32_t>(data.size() < sizeof chap_last ? data.size() : sizeof chap_last);
  ByteView(chap_last).first(chap_last_length).copy_from(data.first(chap_last_length));
  (void)send_control(kProtocolChap, code, id, ConstByteView(chap_last, chap_last_length));
  chap_resend = now + config.restart_ms;
}

// The server says the password has expired: the user types a new one twice (asked again if the two differ, up to three times).
bool PppEngine::Impl::ask_new_password(String* out) {
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    String first(allocator), second(allocator);
    LogLine prompt("The password for ");
    prompt.s(user.view()).s(attempt ? " has expired, and the two passwords typed differed. New password:" : " has expired. New password:");
    const bool given = secrets.ask("New VPN password", prompt.view(), true, &first) && !first.empty() &&
                       secrets.ask("Confirm the new VPN password", "Type the new password again:", true, &second);
    rearm_auth = true;
    const bool same = given && first.view().equals(second.view());
    if (same && !out->assign(first.view())) [[unlikely]] {
      wipe_string(first);
      wipe_string(second);
      return false;
    }
    wipe_string(first);
    wipe_string(second);
    if (same) return true;
    if (!given) return false;
    log(LogLine("PPP: the two new passwords differ; asking again"));
  }
  return false;
}

// The fields of a Change-Password for the failure's challenge, with a new password the user gives: on success `password` is the new
// one, and peer_challenge, nt_response and authenticator_challenge are those the server's Success will prove it with. False (the link
// failing) if the user gives none or it cannot be used.
bool PppEngine::Impl::change_password_fields(const mschapv2::Failure& failure, uint8_t (&fields)[mschapv2::kChangePasswordBytes]) {
  String fresh(allocator);
  if (!ask_new_password(&fresh)) {
    wipe_string(fresh);
    fail_now(TunnelError::Cancelled, "the password has expired, and no new password was given (MS-CHAPv2 error 648)");
    return false;
  }
  ByteView(authenticator_challenge).copy_from(ConstByteView(failure.challenge));
  if (!mschapv2::change_password(password.view(), fresh.view(), user.view(), authenticator_challenge, random, peer_challenge, nt_response, fields)) {
    wipe_string(fresh);
    fail_now(TunnelError::Configuration, "the new password cannot be used with MS-CHAPv2 (it must be valid text of at most 256 characters)");
    return false;
  }
  wipe_string(password);
  const bool kept = password.assign(fresh.view());
  wipe_string(fresh);
  if (!kept) [[unlikely]] {
    fail_now(TunnelError::Internal, "out of memory");
    return false;
  }
  password_changed = true;
  log(LogLine("PPP: the password has expired; sending the new one (MS-CHAPv2 Change-Password)"));
  return true;
}

// An MS-CHAPv2 failure message (CHAP Failure, or EAP-MSCHAPv2's Failure Request when `in_eap`). True if this end answered with a retry
// (E=691 with R=1, the user giving the password again) or a Change-Password (E=648 with R=1, the user giving a new password; CHAP only:
// EAP-MSCHAPv2's Change-Password is sent by eap_input); false if the sign-in failed.
bool PppEngine::Impl::mschap_failure(StringView message, uint8_t id, bool in_eap) {
  const mschapv2::Failure f = mschapv2::parse_failure(message);
  LogLine why(mschap_error_text(f.error));
  if (!f.text.empty()) why.s(": ").s(f.text);
  if (!in_eap && f.error == mschapv2::kErrorPasswordExpired && f.retry && f.have_challenge && !password_changed) {
    // RFC 2759 7: Change-Password, its identifier the failure's plus one.
    uint8_t fields[mschapv2::kChangePasswordBytes];
    if (!change_password_fields(f, fields)) return false;
    send_chap(7, static_cast<uint8_t>(id + 1), ConstByteView(fields));
    wipe(ByteView(fields));
    auth_deadline = now + config.auth_timeout_ms;
    return true;
  }
  if (!in_eap && f.error == mschapv2::kErrorAuthenticationFailure && f.retry && f.have_challenge && mschap_retries < 2) {
    String answer(allocator);
    LogLine prompt("The server refused the password for ");
    prompt.s(user.view()).s(". Password:");
    const bool given = secrets.ask("VPN password", prompt.view(), true, &answer) && !answer.empty();
    rearm_auth = true;
    if (given) {
      ++mschap_retries;
      wipe_string(password);
      (void)password.assign(answer.view());
      wipe_string(answer);
      uint8_t value[49];
      if (!mschap_response(f.challenge, value)) return true;
      uint8_t data[1 + 49 + 256];
      ByteWriter w{ByteView(data)};
      w.u8(49);
      w.bytes(ConstByteView(value));
      w.bytes(user.view().bytes().at_most(255));
      send_chap(2, static_cast<uint8_t>(id + 1), w.written());   // RFC 2759 6: the retry's identifier is the failure's plus one
      auth_deadline = now + config.auth_timeout_ms;
      log(LogLine("PPP: trying again with a new password"));
      return true;
    }
    wipe_string(answer);
  }
  auth_failed(TunnelError::Authentication, why.view());
  return false;
}

void PppEngine::Impl::chap_input(ConstByteView info) {
  ByteReader in(info);
  const uint8_t code = in.u8(), id = in.u8();
  const uint16_t length = in.be16();
  if (!in.ok() || length < 4 || length > info.size()) return;
  const ConstByteView body = info.subview(4, length - 4u);
  if (code == 1) {   // Challenge
    if (body.empty() || body[0] == 0 || body[0] > body.size() - 1) return;
    const ConstByteView challenge = body.subview(1, body[0]);
    if (!have_password && !get_password()) return;
    // A repeated challenge (the server did not hear us) gets the same answer; a new one, a new answer (RFC 1994 4.1).
    const bool repeat = chap_answered && id == chap_id && challenge.size() == chap_challenge_length &&
                        challenge.equals(ConstByteView(chap_challenge, chap_challenge_length));
    uint8_t data[1 + 49 + 256];
    ByteWriter w{ByteView(data)};
    if (auth == Auth::MsChapV2) {
      if (challenge.size() != 16) return;
      uint8_t value[49];
      if (repeat) {
        ByteView(value).fill(0);
        ByteView(value).first(16).copy_from(ConstByteView(peer_challenge));
        ByteView(value).subview(24, 24).copy_from(ConstByteView(nt_response));
      } else {
        uint8_t c[16];
        ByteView(c).copy_from(challenge);
        if (!mschap_response(c, value)) return;
      }
      w.u8(49);
      w.bytes(ConstByteView(value));
    } else {
      if (challenge.size() > sizeof chap_challenge) return;
      uint8_t digest[16];
      crypto::Hasher md5(crypto::HashKind::Md5);
      md5.update(ConstByteView(&id, 1));
      md5.update(password.view().bytes());
      md5.update(challenge);
      md5.finish(digest);
      w.u8(16);
      w.bytes(ConstByteView(digest));
      wipe(ByteView(digest));
    }
    w.bytes(user.view().bytes().at_most(255));
    chap_challenge_length = static_cast<uint32_t>(challenge.size());
    ByteView(chap_challenge).first(challenge.size()).copy_from(challenge);
    send_chap(2, id, w.written());
    return;
  }
  if (!chap_answered || id != chap_id) return;
  chap_resend = 0;
  const StringView message(body);
  if (code == 3) {   // Success
    if (auth == Auth::MsChapV2) {
      if (message.size() < mschapv2::kAuthenticatorResponseChars ||
          !mschapv2::check_authenticator_response(password.view(), nt_response, peer_challenge, authenticator_challenge, user.view(),
                                                  message.first(mschapv2::kAuthenticatorResponseChars))) {
        auth_failed(TunnelError::ServerIdentity, "the server did not prove that it knows the password (MS-CHAPv2 authenticator response)");
        return;
      }
      const StringView text = mschapv2::message_field(message, 'M');
      if (!text.empty()) log(LogLine("PPP: the server says: ").s(text));
      if (auth_done) return;   // a periodic re-challenge (RFC 1994 4): nothing changes
      mschap_keys();
      auth_succeeded(Auth::MsChapV2);
    } else {
      if (!message.empty()) log(LogLine("PPP: the server says: ").s(message));
      if (!auth_done) auth_succeeded(Auth::ChapMd5);
    }
    return;
  }
  if (code == 4) {   // Failure
    if (auth == Auth::MsChapV2) {
      (void)mschap_failure(message, id, false);
    } else {
      LogLine why("the server refused the user name or password");
      if (!message.empty()) why.s(" (").s(message).s(")");
      auth_failed(TunnelError::Authentication, why.view());
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// EAP (RFC 3748) with MS-CHAPv2 (draft-kamath-pppext-eap-mschapv2-01) or MD5-Challenge inside, EAP-TLS (RFC 5216, RFC 9190) and PEAPv0
// ([MS-PEAP]) with EAP-MSCHAPv2 inside, the last two through eap::TlsPeer (Eap/EapTlsPeer.hpp)

void PppEngine::Impl::eap_respond(uint8_t id, ConstByteView data) {
  if (data.size() + 4 > sizeof eap_last) [[unlikely]] {
    fail_now(TunnelError::Internal, "an EAP response does not fit in a frame");
    return;
  }
  ByteWriter w{ByteView(eap_last)};
  w.u8(kEapResponse);
  w.u8(id);
  w.be16(static_cast<uint16_t>(data.size() + 4));
  w.bytes(data);
  eap_last_length = static_cast<uint32_t>(w.position());
  eap_last_id = id;
  eap_have_last = true;
  (void)send_frame(kProtocolEap, ConstByteView(eap_last, eap_last_length));
}

// The EAP methods this end would use, best first, for a Nak (RFC 3748 5.3.1); `tunneled`: inside PEAP, where only the inner method goes.
void PppEngine::Impl::eap_nak_types(ByteWriter& w, bool tunneled) const {
  uint32_t count = 0;
  if (tunneled) {
    w.u8(config.peap_inner);
    return;
  }
  if (peap_usable()) w.u8(kEapPeap), ++count;
  if ((config.auth & kAuthEapTls) && have_tls_config && tls_config.identity) w.u8(kEapTls), ++count;
  if (config.auth & kAuthMsChapV2) w.u8(kEapMsChapV2), ++count;
  if (config.auth & kAuthChap) w.u8(kEapMd5), ++count;
  if (count == 0) w.u8(0);   // (RFC 3748 5.3.1: no alternative)
}

// Whether a Nak can name any method this end could use (otherwise the sign-in cannot succeed).
bool PppEngine::Impl::eap_has_alternative() const {
  return (config.auth & (kAuthMsChapV2 | kAuthChap)) != 0 ||
         (peap_usable() || (have_tls_config && (config.auth & kAuthEapTls) && tls_config.identity));
}

void PppEngine::Impl::eap_input(ConstByteView info) {
  ByteReader in(info);
  const uint8_t code = in.u8(), id = in.u8();
  const uint16_t length = in.be16();
  if (!in.ok() || length < 4 || length > info.size()) return;
  const ConstByteView body = info.subview(4, length - 4u);
  const bool tls_method = eap_inner == kEapTls || eap_inner == kEapPeap;
  if (code == kEapSuccess) {
    if (auth_done) return;
    if (tls_method) {
      eap_tls_succeeded();
      return;
    }
    if (eap_inner == kEapMsChapV2 && !eap_server_proved) {
      auth_failed(TunnelError::ServerIdentity, "the server reported success without proving that it knows the password (EAP-MSCHAPv2)");
      return;
    }
    if (eap_inner == 0) {
      auth_failed(TunnelError::Protocol, "the server reported EAP success before any sign-in");
      return;
    }
    if (eap_inner == kEapMsChapV2) mschap_keys();
    auth_succeeded(Auth::Eap);
    return;
  }
  if (code == kEapFailure) {
    if (error != TunnelError::None) return;
    if (tls_method && eap_tls) {
      if (!inner_error.empty()) {
        auth_failed(TunnelError::Authentication, inner_error.view());   // (what the inner MS-CHAPv2 failure said: E=691, E=649, ...)
        return;
      }
      eap_tls->failure();
      auth_failed(eap_tls->error(), eap_tls->error_text());
      return;
    }
    auth_failed(TunnelError::Authentication, "the server refused the user name or password (EAP failure)");
    return;
  }
  if (code != kEapRequest || body.empty()) return;
  // A retransmitted request (the same identifier) gets the same response (RFC 3748 4.1).
  if (eap_have_last && id == eap_last_id) {
    (void)send_frame(kProtocolEap, ConstByteView(eap_last, eap_last_length));
    return;
  }
  const uint8_t type = body[0];
  const ConstByteView data = body.dropped(1);
  if (type == kEapTls || type == kEapPeap) {
    eap_tls_request(id, type, data);
    return;
  }
  uint8_t out[kEapMethodResponseBytes];
  ByteWriter w{ByteView(out)};
  const bool answer = eap_method(id, type, data, false, w);
  if (answer && w.ok()) eap_respond(id, w.written());
  wipe(ByteView(out));
  if (pending_error != TunnelError::None) {
    // (a failure found while answering, sent first so that the server hears the answer)
    const TunnelError e = pending_error;
    pending_error = TunnelError::None;
    auth_failed(e, pending_text.view());
  }
}

// One EAP method request, outside PEAP or (`tunneled`) inside it: the response's type and data into `w`. False: nothing to send.
bool PppEngine::Impl::eap_method(uint8_t id, uint8_t type, ConstByteView data, bool tunneled, ByteWriter& w) {
  uint8_t& inner = tunneled ? peap_inner : eap_inner;
  bool& proved = tunneled ? peap_inner_proved : eap_server_proved;
  // (EAP-GTC only inside PEAP: outside it the password would go in the clear, and it makes no keys for MPPE.)
  if (tunneled && type == kEapGtc && config.peap_inner == kEapGtc) return gtc_answer(data, w);
  switch (type) {
    case kEapIdentity:
      w.u8(kEapIdentity);
      w.bytes(user.view().bytes().at_most(253));
      return true;
    case kEapNotification:
      if (tunneled) return false;
      if (!data.empty()) log(LogLine("PPP: the server says: ").s(StringView(data)));
      w.u8(kEapNotification);
      return true;
    case kEapMsChapV2:
      if (tunneled || (config.auth & kAuthMsChapV2)) break;
      [[fallthrough]];
    case kEapMd5:
      if (type == kEapMd5 && !tunneled && (config.auth & kAuthChap)) break;
      [[fallthrough]];
    default: {
      // A method this end does not do (or may not use): a legacy Nak naming the ones it would (RFC 3748 5.3.1).
      w.u8(kEapNak);
      eap_nak_types(w, tunneled);
      if (!tunneled && !eap_has_alternative()) {
        pending_error = TunnelError::Unsupported;
        (void)pending_text.assign("the server offers only EAP methods this connection does not do");
      }
      return true;
    }
  }
  if (!have_password && !get_password()) return false;
  if (type == kEapMd5) {
    if (data.empty() || data[0] == 0 || data[0] > data.size() - 1) return false;
    const ConstByteView challenge = data.subview(1, data[0]);
    uint8_t digest[16];
    crypto::Hasher md5(crypto::HashKind::Md5);
    md5.update(ConstByteView(&id, 1));
    md5.update(password.view().bytes());
    md5.update(challenge);
    md5.finish(digest);
    w.u8(kEapMd5);
    w.u8(16);
    w.bytes(ConstByteView(digest));
    w.bytes(user.view().bytes().at_most(200));
    wipe(ByteView(digest));
    inner = kEapMd5;
    return true;
  }
  // EAP-MSCHAPv2: OpCode, MS-CHAPv2-ID, MS-Length, then the op's data.
  ByteReader ms(data);
  const uint8_t op = ms.u8();
  if (!ms.ok()) return false;
  if (op == kMsChallenge) {
    const uint8_t ms_id = ms.u8();
    (void)ms.be16();
    const uint8_t size = ms.u8();
    if (!ms.ok() || size != 16 || ms.remaining() < 16) return false;
    uint8_t challenge[16];
    (void)ms.read_into(ByteView(challenge));
    uint8_t value[49];
    if (!mschap_response(challenge, value)) return false;
    const ConstByteView name = user.view().bytes().at_most(200);
    w.u8(kEapMsChapV2);
    w.u8(kMsResponse);
    w.u8(ms_id);
    w.be16(static_cast<uint16_t>(4 + 1 + 49 + name.size()));   // (the EAP length less 5: from the op code on)
    w.u8(49);
    w.bytes(ConstByteView(value));
    w.bytes(name);
    inner = kEapMsChapV2;
    proved = false;
    return true;
  }
  if (inner != kEapMsChapV2) return false;
  if (op == kMsSuccess) {
    (void)ms.u8();
    (void)ms.be16();
    const StringView message(ms.rest());
    if (!ms.ok() || message.size() < mschapv2::kAuthenticatorResponseChars ||
        !mschapv2::check_authenticator_response(password.view(), nt_response, peer_challenge, authenticator_challenge, user.view(),
                                                message.first(mschapv2::kAuthenticatorResponseChars))) {
      auth_failed(TunnelError::ServerIdentity, "the server did not prove that it knows the password (EAP-MSCHAPv2 authenticator response)");
      return false;
    }
    proved = true;
    const StringView text = mschapv2::message_field(message, 'M');
    if (!text.empty()) log(LogLine("PPP: the server says: ").s(text));
    w.u8(kEapMsChapV2);
    w.u8(kMsSuccess);
    return true;
  }
  if (op == kMsFailure) {
    const uint8_t ms_id = ms.u8();
    (void)ms.be16();
    const StringView message(ms.rest());
    const mschapv2::Failure f = mschapv2::parse_failure(message);
    if (ms.ok() && f.error == mschapv2::kErrorPasswordExpired && f.retry && f.have_challenge && !password_changed) {
      // draft-kamath-pppext-eap-mschapv2 2: Change-Password (op code 7) answers the Failure Request, MS-CHAPv2-ID one more than its.
      uint8_t fields[mschapv2::kChangePasswordBytes];
      if (!change_password_fields(f, fields)) return false;
      w.u8(kEapMsChapV2);
      w.u8(7);
      w.u8(static_cast<uint8_t>(ms_id + 1));
      w.be16(static_cast<uint16_t>(4 + mschapv2::kChangePasswordBytes));   // (from the op code on)
      w.bytes(ConstByteView(fields));
      wipe(ByteView(fields));
      auth_deadline = now + config.auth_timeout_ms;
      return true;
    }
    w.u8(kEapMsChapV2);
    w.u8(kMsFailure);
    LogLine why(mschap_error_text(f.error));
    if (!f.text.empty()) why.s(": ").s(f.text);
    if (tunneled) {
      // Inside PEAP the server ends with a failure Result TLV and then EAP-Failure; this is what the user is told then.
      (void)inner_error.assign(why.view());
      log(LogLine("PPP: PEAP: ").s(why.view()));
    } else {
      pending_error = TunnelError::Authentication;
      (void)pending_text.assign(why.view());
    }
    return true;
  }
  return false;
}

// EAP-TLS or PEAP: the request goes to the TLS peer, which answers it.
void PppEngine::Impl::eap_tls_request(uint8_t id, uint8_t type, ConstByteView data) {
  // (EAP-TLS, and PEAP with EAP-TLS inside, need this computer's certificate.)
  const bool usable = type == kEapPeap ? peap_usable() : (config.auth & kAuthEapTls) && have_tls_config && tls_config.identity;
  if (!usable || (eap_inner != 0 && eap_inner != type)) {
    uint8_t out[16];
    ByteWriter w{ByteView(out)};
    w.u8(kEapNak);
    eap_nak_types(w, false);
    eap_respond(id, w.written());
    if (!eap_has_alternative())
      auth_failed(TunnelError::Unsupported, "the server offers only EAP methods this connection does not do");
    return;
  }
  if (!eap_tls) {
    eap::TlsPeerConfig c = tls_config;
    c.inner = this;
    c.inner_type = config.peap_inner;
    c.inner_identity = config.peap_inner == kEapTls ? tls_config.identity : nullptr;
    c.peap_max_version = config.peap_max_version;
    c.peap_v1_eap_label = config.peap_v1_eap_label;
    c.require_crypto_binding = config.peap_require_binding;
    // The most TLS data per response: what the server takes (its MRU) and the transport carries, less the EAP and EAP-TLS headers.
    uint32_t fragment = 1000;
    const uint32_t mru_room = lcp.peer_mru > 16 ? lcp.peer_mru - 16u : 0u, link_room = config.link_mtu > 18 ? config.link_mtu - 18u : 0u;
    fragment = fragment < mru_room ? fragment : mru_room;
    fragment = fragment < link_room ? fragment : link_room;
    c.fragment_bytes = fragment;
    eap_tls = UniquePointer<eap::TlsPeer>::make(allocator, allocator, c);
    if (!eap_tls) [[unlikely]] {
      fail_now(TunnelError::Internal, "out of memory");
      return;
    }
    eap_tls_logged = false;
  }
  // (PEAP's inner MS-CHAPv2 or GTC needs it; asked before the TLS work. PEAP-TLS signs in with the certificate.)
  if (type == kEapPeap && config.peap_inner != kEapTls && !have_password && !get_password()) return;
  eap_inner = type;
  const eap::TlsPeer::Status s = eap_tls->request(type, id, data, &eap_scratch);
  if (!eap_tls_logged && !eap_tls->description().empty()) {
    eap_tls_logged = true;
    log(LogLine("PPP: ").s(eap_tls->description()));
  }
  if (s == eap::TlsPeer::Status::Respond) {
    eap_respond(id, eap_scratch.view());
  } else if (s == eap::TlsPeer::Status::Failed) {
    if (!eap_scratch.view().empty()) eap_respond(id, eap_scratch.view());   // (a TLS alert of this end's)
    auth_failed(eap_tls->error(), eap_tls->error_text());
  }
}

// EAP-Success after EAP-TLS or PEAP: believed only as TlsPeer says; the keys come from the MSK.
void PppEngine::Impl::eap_tls_succeeded() {
  if (!eap_tls || !eap_tls->success()) {
    if (eap_tls) auth_failed(eap_tls->error(), eap_tls->error_text());
    else auth_failed(TunnelError::Protocol, "the server reported EAP success before any sign-in");
    return;
  }
  const ConstByteView msk = eap_tls->msk();
  // MPPE: RFC 3079 4 takes the master keys "as described in" EAP-TLS's key derivation (RFC 2716 3.5, RFC 5216 2.3): the peer's
  // encryption key (its MasterSendKey) is the first 32 bytes of the key material, the server's (this end's MasterReceiveKey) the next 32,
  // each truncated to the MPPE key's length; [MS-PEAP] 3.1.5.7 gives PEAP's the same layout ("PEAP peer: MS-MPPE-Send-Key" first). The
  // session keys are made from them as from MS-CHAPv2's start keys (MppeDirection::start: GetNewKeyFromSHA, RFC 3079 4 step 3).
  ByteView(eap_send_key).copy_from(msk.first(16));
  ByteView(eap_receive_key).copy_from(msk.subview(32, 16));
  // MS-SSTP 3.2.5.2.2: "For EAP-TLS ... SSTP Client HLAK = Client MasterSendKey", and for other EAP methods the client's MSK; the HLAK is
  // its first 32 octets (the MSK is 64): the same bytes either way.
  ByteView(hlak).copy_from(msk.first(32));
  have_keys = true;
  eap_keys_direct = true;
  if (eap_inner == kEapPeap) {
    LogLine l(eap_tls->peap_version() == 1 ? "PPP: PEAPv1" : eap_tls->crypto_bound() ? "PPP: PEAP crypto binding checked" : "PPP: PEAP without crypto binding");
    if (!eap_tls->inner_description().empty()) l.s("; inside: ").s(eap_tls->inner_description());
    log(l);
  }
  eap_tls = UniquePointer<eap::TlsPeer>();
  auth_succeeded(Auth::Eap);
}

// EAP-GTC inside PEAP (RFC 3748 5.6): the first request is answered with the password ("RESPONSE=<identity>\0<password>" when it
// starts "CHALLENGE=", as Cisco's servers ask); a further one (a token code, a new PIN) is shown to the user. At most 5 rounds.
bool PppEngine::Impl::gtc_answer(ConstByteView prompt, ByteWriter& w) {
  if (gtc_rounds >= 5) [[unlikely]] {
    pending_error = TunnelError::Protocol;
    (void)pending_text.assign("the EAP-GTC server keeps asking");
    return false;
  }
  const StringView text(prompt);
  w.u8(kEapGtc);
  if (gtc_rounds++ == 0) {
    if (!have_password && !get_password()) return false;
    if (text.starts_with("CHALLENGE=")) {
      w.bytes(StringView("RESPONSE=").bytes());
      w.bytes(user.view().bytes().at_most(253));
      w.u8(0);
    }
    w.bytes(password.view().bytes());
  } else {
    String answer(allocator);
    const StringView shown = text.empty() ? StringView("Response:") : text.first(text.size() < 300 ? text.size() : 300);
    if (!secrets.ask("VPN sign-in", shown, true, &answer)) {
      pending_error = TunnelError::Cancelled;
      (void)pending_text.assign("the server asked for more (EAP-GTC), and nothing was given");
      return false;
    }
    w.bytes(answer.view().bytes());
    answer.wipe();
  }
  if (!w.ok()) [[unlikely]] {
    pending_error = TunnelError::Configuration;
    (void)pending_text.assign("the EAP-GTC answer is too long");
    return false;
  }
  peap_inner = kEapGtc;
  return true;
}

// PEAP's inner method (eap::IInnerMethod): the Identity, then EAP-MSCHAPv2 or EAP-GTC (EAP-TLS inside runs in TlsPeer itself).
bool PppEngine::Impl::inner_request(uint8_t identifier, uint8_t type, ConstByteView data, ByteBuffer* response) {
  response->clear();
  uint8_t out[kEapMethodResponseBytes];
  ByteWriter w{ByteView(out)};
  const bool answer = (type == kEapIdentity || type == kEapMsChapV2 || type == kEapGtc) && eap_method(identifier, type, data, true, w) && w.ok();
  const bool ok = answer && response->append(w.written());
  wipe(ByteView(out));
  return ok;
}

bool PppEngine::Impl::inner_succeeded(uint8_t (&isk)[32]) {
  // [MS-PEAP] 3.1.5.5.2.2: Peer ISK = InnerMPPESendKey | InnerMPPERecvKey, EAP-MSCHAPv2's (RFC 3079 3: the client's MasterSendKey and
  // MasterReceiveKey, 16 bytes each), which is what mschap_keys() leaves in hlak.
  ByteView(isk).fill(0);
  if (config.peap_inner == kEapGtc) return peap_inner == kEapGtc;   // (GTC makes no keys: the ISK is zeros, 3.1.5.5.2.2)
  if (peap_inner != kEapMsChapV2 || !peap_inner_proved) return false;
  mschap_keys();
  if (!have_keys) return false;
  ByteView(isk).copy_from(ConstByteView(hlak));
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// IPv6 router discovery over the link (RFC 4861 6.3.7, RFC 8106)

void PppEngine::Impl::send_router_solicitation() {
  if (!ipv6cp.opened()) return;
  uint8_t packet[48];
  ByteWriter w{ByteView(packet)};
  Ipv6Address source = kIpv6Any;
  source.bytes[0] = 0xFE;
  source.bytes[1] = 0x80;
  ByteView(source.bytes).subview(8, 8).copy_from(ConstByteView(ipv6cp.ours));
  const Ipv6Address routers = Ipv6Address::make(0xFF02, 0, 0, 0, 0, 0, 0, 2);
  w.be32(0x60000000);
  w.be16(8);
  w.u8(58);
  w.u8(255);
  w.bytes(ConstByteView(source.bytes));
  w.bytes(ConstByteView(routers.bytes));
  w.u8(133);   // Router Solicitation
  w.u8(0);
  w.be16(0);
  w.be32(0);
  const uint16_t sum = icmpv6_checksum(source, routers, ConstByteView(packet).subview(40, 8));
  packet[42] = static_cast<uint8_t>(sum >> 8);
  packet[43] = static_cast<uint8_t>(sum);
  ++rs_sent;
  rs_next = rs_sent < 3 ? now + 4000 : 0;   // RFC 4861 10: up to 3 solicitations, 4 seconds apart
  if (mppe_on) {
    const uint32_t n = seal_frame(kProtocolIpv6, ConstByteView(packet));
    if (n) (void)send_frame(kProtocolCompressed, ConstByteView(plain, n));
  } else if (config.mppe != MppePolicy::Require) {
    (void)send_frame(kProtocolIpv6, ConstByteView(packet));
  }
}

void PppEngine::Impl::router_advertisement(ConstByteView packet) {
  if (packet.size() < 40 + 16 || packet[6] != 58 || packet[7] != 255 || packet[40] != 134 || packet[41] != 0) return;
  Ipv6Address source, destination;
  ByteView(source.bytes).copy_from(packet.subview(8, 16));
  ByteView(destination.bytes).copy_from(packet.subview(24, 16));
  const uint32_t payload = load16(packet.subview(4, 2));
  if (!source.is_link_local() || payload > packet.size() - 40 || payload < 16) return;
  const ConstByteView message = packet.subview(40, payload);
  if (icmpv6_checksum(source, destination, message) != 0) return;
  ByteReader options(message.dropped(16));
  bool changed = false;
  while (options.remaining() >= 8) {
    const uint8_t type = options.u8();
    const uint32_t units = options.u8();
    if (units == 0 || units * 8u - 2u > options.remaining()) return;   // RFC 4861 4.6: a zero length makes the whole message invalid
    const ConstByteView body = options.take(units * 8u - 2u);
    if (type == 3 && units == 4) {   // Prefix Information
      const uint8_t length = body[0], flags = body[1];
      const uint32_t valid = load32(body.subview(2, 4));
      if ((flags & 0x40) && length == 64 && valid != 0) {
        Ipv6Address global = kIpv6Any;
        ByteView(global.bytes).first(8).copy_from(body.subview(14, 8));
        ByteView(global.bytes).subview(8, 8).copy_from(ConstByteView(ipv6cp.ours));
        if (!global.is_link_local() && !global.is_multicast() && !(global == addresses.ipv6)) {
          addresses.ipv6 = global;
          addresses.ipv6_prefix = 64;
          changed = true;
          log(LogLine("PPP: IPv6 ").ip(IpAddress(global)).s("/64 from the server's router advertisement"));
        }
      }
    } else if (type == 25 && units >= 3) {   // Recursive DNS Server (RFC 8106 5.1)
      const uint32_t lifetime = load32(body.subview(2, 4));
      for (uint32_t at = 6; lifetime && at + 16 <= body.size(); at += 16) {
        Ipv6Address server;
        ByteView(server.bytes).copy_from(body.subview(at, 16));
        bool known = false;
        for (uint32_t i = 0; i < addresses.dns_count; ++i) known |= addresses.dns[i] == IpAddress(server);
        if (!known) {
          (void)addresses.add_dns(IpAddress(server));
          changed = true;
        }
      }
    } else if (type == 31 && units >= 2) {   // DNS Search List (RFC 8106 5.2): the first domain
      char name[TunnelAddresses::kMaxDomainBytes];
      uint32_t n = 0;
      for (uint32_t at = 6; at < body.size() && body[at] != 0;) {
        const uint32_t label = body[at];
        if (label > 63 || at + 1 + label > body.size() || n + label + 1 >= sizeof name) {
          n = 0;
          break;
        }
        if (n) name[n++] = '.';
        for (uint32_t k = 0; k < label; ++k) name[n++] = static_cast<char>(body[at + 1 + k]);
        at += 1 + label;
      }
      if (n && addresses.domain_view().empty()) {
        (void)addresses.set_domain(StringView(name, n));
        changed = true;
      }
    }
  }
  if (changed || !ra_received) {
    ra_received = true;
    rs_next = 0;
    check_running();
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// PppEngine

PppEngine::PppEngine(allocators::IAllocator& allocator, const PppConfig& config, IPppLink& link, ITunnelSink& sink, ISecretSource& secrets, crypto::IRandom& random)
    : impl_(UniquePointer<Impl>::make(allocator, allocator, config, link, sink, secrets, random)) {}

PppEngine::~PppEngine() = default;

void PppEngine::set_eap_tls(const eap::TlsPeerConfig& config) {
  if (!impl_) [[unlikely]] return;
  impl_->tls_config = config;
  impl_->tls_config.inner = nullptr;
  impl_->have_tls_config = config.transport && config.random && config.server_check;
}

bool PppEngine::start(StringView user, uint64_t now_ms) {
  if (!impl_) [[unlikely]] return false;
  Impl& d = *impl_;
  d.now = now_ms;
  if (user.empty() || user.size() > 255 || !d.user.assign(user)) [[unlikely]] {
    d.set_error(TunnelError::Configuration, "no user name is set (user)");
    d.phase = Phase::Failed;
    return false;
  }
  d.phase = Phase::Establish;
  d.lcp.open();
  d.lcp.lower_up();
  return true;
}

void PppEngine::input(ConstByteView frame, uint64_t now_ms) {
  if (!impl_) return;
  impl_->now = now_ms;
  impl_->input(frame);
}

void PppEngine::poll(uint64_t now_ms) {
  if (!impl_) return;
  Impl& d = *impl_;
  d.now = now_ms;
  if (d.phase == Phase::Dead || d.phase == Phase::Closed || d.phase == Phase::Failed) return;
  d.lcp.timer(now_ms);
  d.ipcp.timer(now_ms);
  d.ipv6cp.timer(now_ms);
  d.ccp.timer(now_ms);
  if (d.phase == Phase::Closed || d.phase == Phase::Failed) return;
  if (d.phase == Phase::Authenticate) {
    if (d.rearm_auth) {
      // The user took a while to answer a question: the timers count from now, not from before it was asked.
      d.rearm_auth = false;
      if (d.auth_deadline) d.auth_deadline = now_ms + d.config.auth_timeout_ms;
      if (d.chap_resend) d.chap_resend = now_ms + d.config.restart_ms;
    }
    if (d.auth == Impl::Auth::Pap && d.pap_next && now_ms >= d.pap_next) {
      if (d.pap_tries >= d.config.max_configure) d.fail_now(TunnelError::Timeout, "the server did not answer the sign-in (PAP)");
      else d.pap_send();
    }
    if ((d.auth == Impl::Auth::ChapMd5 || d.auth == Impl::Auth::MsChapV2) && d.chap_resend && now_ms >= d.chap_resend) {
      d.chap_resend = now_ms + d.config.restart_ms;
      (void)d.send_control(kProtocolChap, d.chap_last_code, d.chap_id, ConstByteView(d.chap_last, d.chap_last_length));
    }
    if (d.phase == Phase::Authenticate && d.auth_deadline && now_ms >= d.auth_deadline)
      d.fail_now(TunnelError::Timeout, "the sign-in did not finish in time");
  }
  if (d.lcp.opened() && d.echo_next && now_ms >= d.echo_next && d.phase != Phase::Terminate) {
    if (d.echo_outstanding >= d.config.echo_failures) {
      d.fail_now(TunnelError::Timeout, "the server stopped answering (no reply to LCP echo requests)");
      return;
    }
    uint8_t magic[4] = {static_cast<uint8_t>(d.lcp.our_magic >> 24), static_cast<uint8_t>(d.lcp.our_magic >> 16), static_cast<uint8_t>(d.lcp.our_magic >> 8),
                        static_cast<uint8_t>(d.lcp.our_magic)};
    (void)d.send_control(kProtocolLcp, kEchoReq, d.echo_id++, ConstByteView(magic));
    ++d.echo_outstanding;
    d.echo_next = now_ms + d.config.echo_interval_ms;
  }
  if (d.ccp.reset_pending && now_ms >= d.ccp.reset_next && d.ccp.opened()) {
    if (d.mppe_rx.discarding() || (d.mppc_rx_on && d.mppc_rx.needs_flush())) {
      d.ccp.reset_next = now_ms + d.config.restart_ms;
      (void)d.send_control(kProtocolCcp, kResetReq, d.ccp.reset_id, ConstByteView());
    } else {
      d.ccp.reset_pending = false;
    }
  }
  if (d.ipv6cp.opened() && !d.ra_received && d.rs_next && now_ms >= d.rs_next) d.send_router_solicitation();
  if (d.phase == Phase::Network) d.check_running();
  if (d.lcp.auth_impasse && d.phase == Phase::Establish) {
    d.lcp.auth_impasse = false;
    LogLine why("the server asks to sign in with ");
    why.s(d.lcp.refused_auth == kProtocolPap ? "PAP" : d.lcp.refused_auth == kProtocolEap ? "EAP" : d.lcp.refused_chap == kChapMsV2 ? "MS-CHAPv2" : d.lcp.refused_chap == kChapMd5 ? "CHAP" : "a method")
        .s(", which this connection does not allow (ppp_auth)");
    d.fail_now(TunnelError::Unsupported, why.view());
  }
}

bool PppEngine::send_ip(ConstByteView packet, uint64_t now_ms) {
  if (!impl_ || impl_->phase != Phase::Running) return false;
  impl_->now = now_ms;
  const bool ok = impl_->send_ip(packet);
  if (!ok) ++impl_->dropped;
  return ok;
}

void PppEngine::close(uint64_t now_ms) {
  if (!impl_) return;
  impl_->now = now_ms;
  impl_->close_link();
}

void PppEngine::lower_down(TunnelError error, StringView why) {
  if (!impl_) return;
  Impl& d = *impl_;
  if (d.phase == Phase::Closed || d.phase == Phase::Failed) return;
  if (error != TunnelError::None) d.set_error(error, why);
  else d.closing = true;
  d.lcp.lower_down();
  d.finish();
}

void PppEngine::fail(TunnelError error, StringView why) {
  if (impl_) impl_->fail_now(error, why);
}

PppEngine::Phase PppEngine::phase() const { return impl_ ? impl_->phase : Phase::Failed; }
TunnelError PppEngine::error() const { return impl_ ? impl_->error : TunnelError::Internal; }
StringView PppEngine::error_text() const { return impl_ ? impl_->error_text.view() : StringView("out of memory"); }

const TunnelAddresses& PppEngine::addresses() const {
  static const TunnelAddresses kNone;
  return impl_ ? impl_->addresses : kNone;
}

bool PppEngine::authenticated() const { return impl_ && impl_->auth_done; }

void PppEngine::higher_layer_key(uint8_t (&out)[32]) const {
  ByteView(out).fill(0);
  if (impl_ && impl_->have_keys) ByteView(out).copy_from(ConstByteView(impl_->hlak));
}

StringView PppEngine::description() const { return impl_ ? impl_->description.view() : StringView(); }

void PppEngine::statistics(TunnelStatistics* out) const {
  if (!impl_) return;
  out->packets_sent += impl_->packets_out;
  out->packets_received += impl_->packets_in;
  out->bytes_sent += impl_->bytes_out;
  out->bytes_received += impl_->bytes_in;
  out->packets_dropped += impl_->dropped;
  out->rekeys += impl_->mppe_tx.rekeys() + impl_->mppe_rx.rekeys();
  if (impl_->up_ms) out->handshake_ms = impl_->up_ms;
}

uint64_t PppEngine::next_deadline() const {
  if (!impl_) return 0;
  const Impl& d = *impl_;
  uint64_t best = 0;
  auto take = [&best](uint64_t t) {
    if (t && (!best || t < best)) best = t;
  };
  take(d.lcp.deadline());
  take(d.ipcp.deadline());
  take(d.ipv6cp.deadline());
  take(d.ccp.deadline());
  take(d.auth_deadline);
  take(d.pap_next);
  take(d.chap_resend);
  take(d.echo_next);
  take(d.rs_next);
  if (d.ccp.reset_pending) take(d.ccp.reset_next);
  if (d.phase == Phase::Network && d.ipv6cp.opened() && !d.ra_received) take(d.ra_deadline);
  return best;
}

}  // namespace network::vpn::ppp

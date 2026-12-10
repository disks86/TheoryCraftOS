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

// The IKEv2 remote-access client (RFC 7296) with ESP in tunnel mode (RFC 4303): what Windows, macOS, iOS and strongSwan clients do.
//
//   IKE_SA_INIT   SA, KE, Ni, NAT detection, fragmentation and RFC 7427 hash announcements; INVALID_KE_PAYLOAD and COOKIE retries
//   IKE_INTERMEDIATE  (RFC 9242) when the profile's proposals carry additional key exchanges (RFC 9370, ML-KEM or groups): one
//                 exchange per key exchange the server chose, each renewing every IKE key (SKEYSEED(n) = prf(SK_d(n-1), SK(n) | Ni | Nr));
//                 the IntAuth chain over them goes into both AUTH payloads' octets, and IKE_AUTH's message ID follows theirs
//   IKE_AUTH      IDi, [CERT], CERTREQ, [IDr], [AUTH], CP (addresses, DNS, subnets, domain), SA, TSi, TSr
//                 - EAP: the server signs first, the MSK then authenticates both ends (RFC 7296 2.16); methods without keys (GTC,
//                   MD5) make the last AUTH payloads with SK_pi / SK_pr. EAP-MSCHAPv2 (an expired password changed: E=648, op 7);
//                   EAP-TLS (RFC 5216, RFC 9190), PEAPv0 ([MS-PEAP]: MSCHAPv2, GTC or EAP-TLS inside, crypto binding, fast
//                   reconnect on a resumed session; no Statement of Health, as Windows 10 and later) and PEAPv1 (draft-josefsson-
//                   pppext-eap-tls-eap-05, when the profile allows it) and EAP-TTLS (RFC 5281: PAP or MSCHAPv2) through eap::TlsPeer, shared with PPP, which resumes
//                   TLS sessions from the manager's cache (RFC 9190 2.1.2); EAP-GTC; EAP-MD5 only when the profile names it
//                 - CP: INTERNAL_IP4/IP6_ADDRESS, DNS, subnets, every INTERNAL_DNS_DOMAIN (split DNS, RFC 8598)
//                 - PSK: AUTH = prf(prf(PSK, "Key Pad for IKEv2"), octets)
//                 - certificate: RSA (method 1), ECDSA (9, 10, 11) or RFC 7427 signatures (14)
//   afterwards    ESP over IP protocol 50 or UDP 4500 (NAT-T, RFC 3948, keepalives); CREATE_CHILD_SA rekeying of the ESP SA (with PFS
//                 when the esp proposals carry a group) and of the IKE SA, both ways; INFORMATIONAL liveness checks and DELETE; IKE
//                 fragmentation (RFC 7383) both ways; reauthentication when the server asks for it (AUTH_LIFETIME, RFC 4478);
//                 MOBIKE (RFC 4555): when this end's address changes, or the manager moves the tunnel to another network
//                 (network_changed), UPDATE_SA_ADDRESSES with NAT detection and COOKIE2 moves both SAs, turning UDP encapsulation on or
//                 off as a NAT appears or goes; the server's COOKIE2 checks are answered. The server's other addresses
//                 (ADDITIONAL_IP4/IP6_ADDRESS, replaced by each new list, emptied by NO_ADDITIONAL_ADDRESSES, RFC 4555 3.4, 3.6) are
//                 tried in turn when the one in use stops answering (an unanswered request goes to the next one at each
//                 retransmission, 3.5); the first that answers takes the connection: the manager keeps it out of the tunnel
//                 (IServerLocator::move_server), and an UPDATE_SA_ADDRESSES with COOKIE2 from there proves the path and moves the SAs.
//   redirects     (RFC 5685) REDIRECT_SUPPORTED in IKE_SA_INIT; a REDIRECT in the IKE_SA_INIT answer (its nonce must be this end's Ni),
//                 in the first or last IKE_AUTH answer (once the server's AUTH is verified) or in an INFORMATIONAL request while
//                 connected sends the connection to the gateway it names (an address, or a name looked up through env.locator), with
//                 REDIRECTED_FROM; at most 5 redirects in 5 minutes. The new gateway must prove the configured identity.
//   IPComp        (RFC 3173 with DEFLATE, RFC 2394, LZS, RFC 2395, or LZJH, RFC 3051 (ITU-T V.44 packet method); negotiated with
//                 IPCOMP_SUPPORTED, RFC 7296 2.22) when the profile asks for it: inner packets of 90 bytes or more that the agreed
//                 method makes smaller travel compressed (ESP next header 108); the rest, and what the server does not compress, as
//                 they are.
//   childless     (RFC 6023) when the server announces CHILDLESS_IKEV2_SUPPORTED and the profile's `childless` allows it (by default
//                 when the ESP proposals ask for PFS): IKE_AUTH carries no SA, TSi, TSr or IPCOMP_SUPPORTED, and the first ESP SA
//                 follows in a CREATE_CHILD_SA with its own key exchange, still part of connecting
//   over TCP      (RFC 9329) `tcp` always, or as a fallback when IKE_SA_INIT or an address update gets no answer over UDP: the
//                 "IKETCP" prefix and 2-byte length framing for IKE (behind the non-ESP marker) and ESP on TCP 4500 (IpsecTransport);
//                 no keepalives or IKE fragments sent; a broken connection is opened again by this end, which then resends what was
//                 waiting or announces itself (UPDATE_SA_ADDRESSES, or an empty INFORMATIONAL)
//   EAP-TTLS      an expired MS-CHAPv2 password (MS-CHAP-Error E=648) is changed with RADIUS's attributes (RFC 2548: MS-CHAP2-CPW,
//                 MS-CHAP-NT-Enc-PW, MS-CHAP-Challenge), since RFC 5281 defines no change of its own
//   followup KE   (RFC 9370 2.2.4) rekeys of the IKE SA and of ESP SAs (ESP: `keN_` in `esp`, with PFS), both ways, offer the additional
//                 key exchanges again; the ones chosen run one IKE_FOLLOWUP_KE each after the CREATE_CHILD_SA, linked by
//                 ADDITIONAL_KEY_EXCHANGE, and SKEYSEED / KEYMAT take SK(0) | Ni | Nr | SK(1) | ... | SK(n). As the initiator a failed
//                 series (STATE_NOT_FOUND, a bad KE) is made again with a new CREATE_CHILD_SA, three in a row delete the IKE SA; as the
//                 responder an unknown link or a series kept over 20 seconds is answered with STATE_NOT_FOUND, a bad KE with
//                 INVALID_SYNTAX. Simultaneous rekeys (RFC 9370 2.2.4's nonce rule) do not arise: a server CREATE_CHILD_SA that
//                 collides with one of this end's, or with its IKE_FOLLOWUP_KE exchanges, is answered with TEMPORARY_FAILURE, and
//                 this end starts no rekey while a series of the server's is waiting.
//   ML-KEM        (draft-ietf-ipsecme-ikev2-mlkem) as the main key exchange, in IKE_SA_INIT (this end sends the encapsulation key,
//                 the server the ciphertext; INVALID_KE_PAYLOAD as for groups) and in CREATE_CHILD_SA rekeys of both SAs, both ways
//                 (as the responder this end encapsulates, and a bad key is answered with INVALID_SYNTAX). ML-KEM-768 and -1024 are
//                 left out of IKE_SA_INIT over UDP (the draft's 2.1: no IP fragmentation here); with nothing else left, TCP or a
//                 configuration error. A malformed ciphertext in a rekey or IKE_FOLLOWUP_KE deletes the IKE SA, as the draft requires.
//   DHCPINFORM    Windows RRAS's split-tunnel routes (options 249 and 121), DNS servers and suffix: asked for through this tunnel
//                 once it is up by VpnManager (Vpn/DhcpInform.hpp), as Windows' client does; a narrowed TSr that leaves out
//                 255.255.255.255 drops the DHCPINFORM in send_packet(), which the manager logs.
#include "Media/Lzjh.hpp"
#include "Media/Lzs.hpp"
#include "Media/Zlib.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsSession.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/IpPacket.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Network/Vpn/Eap/EapTlsPeer.hpp"
#include "Network/Vpn/Ipsec/Ikev2Eap.hpp"
#include "Network/Vpn/Ipsec/Ikev2Message.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Network/Vpn/Ipsec/IpsecSettings.hpp"
#include "Network/Vpn/Ipsec/IpsecTransport.hpp"
#include "Network/Vpn/MsChapV2.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

namespace {

using namespace ipsec;
using namespace ipsec::ikev2;

void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
void put32(uint8_t* p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v);
}
void put64(uint8_t* p, uint64_t v) {
  put32(p, static_cast<uint32_t>(v >> 32));
  put32(p + 4, static_cast<uint32_t>(v));
}
uint32_t get16(const uint8_t* p) { return (uint32_t{p[0]} << 8) | p[1]; }
uint32_t get32(const uint8_t* p) { return (get16(p) << 16) | get16(p + 2); }

// A log line built in place.
class Line {
 public:
  Line& operator<<(StringView s) {
    for (char c : s)
      if (n_ + 1 < sizeof buf_) buf_[n_++] = c;
    return *this;
  }
  Line& operator<<(const char* s) { return *this << StringView(s); }
  Line& num(uint64_t v) {
    char d[20];
    uint32_t k = 0;
    do d[k++] = static_cast<char>('0' + v % 10); while (v /= 10);
    while (k) *this << StringView(&d[--k], 1);
    return *this;
  }
  Line& hex(uint64_t v, uint32_t digits) {
    constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = digits; i-- > 0;) *this << StringView(&kHex[(v >> (4 * i)) & 15], 1);
    return *this;
  }
  StringView view() const { return StringView(buf_, n_); }

 private:
  char buf_[400];
  uint32_t n_ = 0;
};

enum class AuthMethod : uint8_t { EapMsChapV2, Psk, Certificate, EapTls, EapPeap, EapTtls, EapGtc, EapMd5 };
constexpr bool is_eap(AuthMethod m) { return m != AuthMethod::Psk && m != AuthMethod::Certificate; }
// The EAP methods that run over TLS, and those that sign in with a password.
constexpr bool eap_over_tls(AuthMethod m) { return m == AuthMethod::EapTls || m == AuthMethod::EapPeap || m == AuthMethod::EapTtls; }
constexpr bool eap_password(AuthMethod m) { return is_eap(m) && m != AuthMethod::EapTls; }
// The method inside PEAP (MS-CHAPv2, GTC or TLS) or EAP-TTLS (MS-CHAPv2 or PAP).
enum class EapInner : uint8_t { MsChapV2, Pap, Gtc, Tls };
constexpr uint8_t eap_type_of(AuthMethod m) {
  return m == AuthMethod::EapTls ? kEapTypeTls : m == AuthMethod::EapPeap ? eap::kTypePeap : m == AuthMethod::EapTtls ? eap::kTypeTtls
       : m == AuthMethod::EapGtc ? eap::kTypeGtc : m == AuthMethod::EapMd5 ? eap::kTypeMd5 : kEapTypeMsChapV2;
}
const char* auth_name(AuthMethod m, EapInner inner) {
  switch (m) {
    case AuthMethod::EapMsChapV2: return "EAP-MSCHAPv2";
    case AuthMethod::Psk: return "pre-shared key";
    case AuthMethod::Certificate: return "certificate";
    case AuthMethod::EapTls: return "EAP-TLS";
    case AuthMethod::EapPeap: return inner == EapInner::Gtc ? "PEAP with EAP-GTC" : inner == EapInner::Tls ? "PEAP with EAP-TLS" : "PEAP with EAP-MSCHAPv2";
    case AuthMethod::EapTtls: return inner == EapInner::Pap ? "EAP-TTLS with PAP" : "EAP-TTLS with MS-CHAPv2";
    case AuthMethod::EapGtc: return "EAP-GTC";
    case AuthMethod::EapMd5: return "EAP-MD5";
  }
  return "?";
}

// EAP-TLS (RFC 5216 3): the TLS data of one EAP message at most, and the most a fragmented TLS message set may hold.
constexpr uint32_t kEapTlsFragment = 1000;   // the most TLS data in one EAP-TLS, PEAP or EAP-TTLS response

// RFC 5685 7: at most this many redirects within the period (its MAX_REDIRECTS and REDIRECT_LOOP_DETECT_PERIOD defaults).
constexpr uint32_t kMaxRedirects = 5;
constexpr uint64_t kRedirectPeriodMs = 300000;
// IPComp: packets smaller than this are not worth compressing (Linux's DEFLATE threshold); CPIs this end picks (RFC 3173 3.3: 256-61439).
constexpr uint32_t kIpcompThreshold = 90;
constexpr uint32_t kCpiFirst = 256, kCpiLast = 61439;
constexpr uint32_t kMaxIpcompTransforms = 3;
const char* ipcomp_name(uint8_t transform) { return transform == kIpcompLzs ? "LZS" : transform == kIpcompLzjh ? "LZJH" : "DEFLATE"; }

// The gateway of a REDIRECT or REDIRECTED_FROM notify (RFC 5685 9.2): its identity, and the nonce after it (REDIRECT in IKE_SA_INIT).
struct Gateway {
  uint8_t type = 0;
  ConstByteView identity, nonce;
};
bool parse_gateway(ConstByteView data, Gateway* out) {
  if (data.size() < 2) [[unlikely]] return false;
  out->type = data[0];
  const uint32_t length = data[1];
  if (length > data.size() - 2) [[unlikely]] return false;
  out->identity = data.subview(2, length);
  out->nonce = data.subview(2 + length);
  if (out->type == kGatewayIpv4) return length == 4;
  if (out->type == kGatewayIpv6) return length == 16;
  if (out->type != kGatewayFqdn || length == 0) [[unlikely]] return false;
  // (a host name: letters, digits, '-', '.', '_')
  for (uint8_t c : out->identity) {
    const bool ok = uint32_t((c | 0x20) - 'a') < 26 || uint32_t(c - '0') < 10 || c == '-' || c == '.' || c == '_';
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

// An address as text, for the log.
uint32_t address_text(const IpAddress& address, ArrayView<char> out) {
  const Identity id = identity_from_address(address);
  return format_identity(id.type, id.view(), out);
}

// The (last) common name of a DER Name, or empty.
StringView common_name(ConstByteView name) {
  struct Tlv {
    uint8_t tag = 0;
    ConstByteView content;
  };
  auto next = [](ConstByteView data, uint64_t* at, Tlv* item) {
    if (*at + 2 > data.size()) return false;
    item->tag = data[*at];
    uint64_t length = data[*at + 1], header = 2;
    if (length & 0x80) {
      const uint32_t bytes = length & 0x7F;
      if (bytes == 0 || bytes > 3 || *at + 2 + bytes > data.size()) [[unlikely]] return false;
      length = 0;
      for (uint32_t i = 0; i < bytes; ++i) length = length << 8 | data[*at + 2 + i];
      header += bytes;
    }
    if (length > data.size() - *at - header) [[unlikely]] return false;
    item->content = data.subview(*at + header, length);
    *at += header + length;
    return true;
  };
  static constexpr uint8_t kCn[3] = {0x55, 0x04, 0x03};
  StringView found;
  uint64_t at = 0;
  Tlv sequence;
  if (!next(name, &at, &sequence) || sequence.tag != 0x30) return found;
  for (uint64_t rdn_at = 0; rdn_at < sequence.content.size();) {
    Tlv rdn;
    if (!next(sequence.content, &rdn_at, &rdn) || rdn.tag != 0x31) return StringView();
    for (uint64_t a = 0; a < rdn.content.size();) {
      Tlv attribute, oid, value;
      uint64_t in = 0;
      if (!next(rdn.content, &a, &attribute) || attribute.tag != 0x30 || !next(attribute.content, &in, &oid) || !next(attribute.content, &in, &value))
        return StringView();
      if (oid.tag == 0x06 && oid.content.equals(ConstByteView(kCn))) found = StringView(value.content);
    }
  }
  return found;
}

struct IkeSa {
  explicit IkeSa(allocators::IAllocator& allocator) : response(allocator) {}
  ~IkeSa() {
    wipe_bytes(ByteView(sk_d));
    wipe_bytes(ByteView(sk_pi));
    wipe_bytes(ByteView(sk_pr));
  }
  uint64_t spi_i = 0, spi_r = 0;
  bool initiator = true;   // this end is the original initiator of this IKE SA
  Suite suite;
  uint8_t sk_d[64] = {}, sk_pi[64] = {}, sk_pr[64] = {};
  uint32_t prf_bytes = 0;
  SkKeys out, in;
  uint32_t next_request_id = 0, peer_request_id = 0;
  Datagrams response;   // the last response sent, for a retransmitted request
  bool has_response = false;
  // RFC 9242 3.3.2: IntAuth_iN | IntAuth_rN | IKE_AUTH_MID, which both AUTH payloads sign, once IKE_INTERMEDIATE exchanges took place.
  uint8_t int_auth[2 * 64 + 4] = {};
  uint32_t int_auth_bytes = 0;
  uint8_t flags() const { return initiator ? kFlagInitiator : 0; }
};

struct ChildSa {
  EspSa in, out;   // in.spi(): this end's SPI; out.spi(): the server's
  Suite suite;
  uint16_t cpi_in = 0, cpi_out = 0;   // IPComp: this end's CPI and the server's; 0: none
  uint8_t ipcomp = 0;                 // the agreed IPComp transform (kIpcompDeflate, kIpcompLzs, kIpcompLzjh)
  uint64_t created_ms = 0, rekey_at_ms = 0;
};

// FirstChild: the CREATE_CHILD_SA that sets up the first ESP SA after a childless IKE_AUTH (RFC 6023), still part of connecting.
// FollowupKe: an IKE_FOLLOWUP_KE exchange of a rekey that uses additional key exchanges (RFC 9370 2.2.4).
enum class Purpose : uint8_t { None, SaInit, Intermediate, Auth, AuthFinal, Dpd, RekeyChild, CreateChild, RekeyIke, DeleteChild, DeleteIke, UpdateAddresses,
                               FirstChild, FollowupKe };

constexpr uint32_t kMaxChildren = 4;
// MOBIKE: the server's other addresses kept, and the retransmissions to the current address before the others are tried.
constexpr uint32_t kMaxPeerAddresses = 8, kProbeAfterTries = 2;
constexpr uint32_t kNonceBytes = 32;
// IKE_FOLLOWUP_KE (RFC 9370 2.2.4): the longest ADDITIONAL_KEY_EXCHANGE data taken from the server, the length of this end's own, the
// series of one rekey that may fail in a row before the IKE SA goes, and how long this end keeps a series of the server's waiting for
// its next exchange (2.2.4 suggests 5 to 20 seconds).
constexpr uint32_t kMaxFollowupLink = 64, kFollowupLinkBytes = 16, kFollowupTries = 3;
constexpr uint64_t kFollowupStateMs = 20000;

// The index of the first additional key exchange from `from` on that is not NONE (kMaxAdditionalKe: none is left).
uint32_t next_additional_ke(const Suite& s, uint32_t from) {
  while (from < kMaxAdditionalKe && s.addke[from] == ikev2_id::kKeNone) ++from;
  return from;
}
// RFC 9329 5.1, 7.1: retransmissions over UDP before the same goes over TCP.
constexpr uint32_t kTcpFallbackTries = 2;

// The TLS-based EAP methods run in eap::TlsPeer (Eap/EapTlsPeer.hpp, shared with PPP); the tunnel judges the EAP server's certificate,
// answers PEAP's inner method (EAP-MSCHAPv2 or EAP-GTC) and makes EAP-TTLS's AVPs.
class Ikev2Tunnel final : public IVpnTunnel, private eap::IServerCheck, private eap::IInnerMethod, private eap::ITtlsInner {
 public:
  explicit Ikev2Tunnel(const TunnelEnvironment& env)
      : env_(env), alloc_(*env.allocator), password_(alloc_), psk_(alloc_), user_(alloc_), eap_identity_(alloc_), local_certs_(alloc_), key_(alloc_),
        server_certs_(alloc_), cookie_(alloc_), message1_(alloc_), message2_(alloc_), pending_(alloc_), scratch_(alloc_), joined_(alloc_), build_(alloc_),
        body_(alloc_), body2_(alloc_), compressed_(alloc_), inflated_(alloc_), assembly_(alloc_), identity_(alloc_), own_sessions_(alloc_) {}
  // (destroyed through UniquePointer::make_as's destroyer for this class: the interface's destructor is protected and not virtual)
  ~Ikev2Tunnel() {
    eap_tls_ = UniquePointer<eap::TlsPeer>();   // (first: it forgets an unfinished session in own_sessions_, declared after it)
    wipe_bytes(password_.writable_view());
    wipe_bytes(psk_.writable_view());
    wipe_bytes(ByteView(msk_));
    transport_.close();
  }

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_); }
  const TunnelAddresses& addresses() const override { return addresses_; }
  TunnelStatistics statistics() const override { return stats_; }
  uint32_t poll_interval_ms() const override { return 20; }
  StringView description() const override { return StringView(description_); }
  bool network_changed(INetworkStack& transport) override;

 private:
  // ---- setup
  bool configure();
  bool load_secrets();
  void begin_handshake();
  // Fills sa_init_proposals_ for the transport in use. False when nothing is left over UDP: the handshake then starts again over TCP
  // (when `tcp` allows it) or fails.
  [[nodiscard]] bool choose_sa_init_proposals();
  bool send_sa_init();
  void handle_sa_init_response(ConstByteView message, const Header& h);
  bool start_additional_ke();
  void handle_intermediate_response(const Payloads& p);
  bool send_auth();
  void handle_auth_response(const Payloads& p);
  bool handle_eap(ConstByteView eap);
  bool handle_eap_mschapv2(ConstByteView ms, uint8_t identifier);
  bool mschap_step(ConstByteView ms, ByteBuffer* out);
  bool ask_new_password(String* out);
  bool handle_eap_tls(ConstByteView data, uint8_t identifier);
  bool eap_tls_succeeded();
  const char* eap_session_name();
  void forget_eap_session();
  // eap::IServerCheck, eap::IInnerMethod, eap::ITtlsInner (for eap_tls_)
  TunnelError check_eap_server(ConstByteView leaf, const char** why) override;
  bool inner_request(uint8_t identifier, uint8_t type, ConstByteView data, ByteBuffer* response) override;
  bool inner_succeeded(uint8_t (&isk)[32]) override;
  bool ttls_begin(ConstByteView challenge, ByteBuffer* avps, TunnelError* error, const char** why) override;
  bool ttls_answer(ConstByteView avps, ByteBuffer* reply, TunnelError* error, const char** why) override;
  bool ttls_done() override;
  bool gtc_answer(ConstByteView prompt, ByteBuffer* out);
  bool handle_eap_md5(ConstByteView data, uint8_t identifier);
  ConstByteView eap_auth_key(bool ours) const;
  bool send_eap_response(uint8_t identifier, uint8_t type, ConstByteView data);
  bool start_update_addresses();
  void handle_update_response(const Payloads& p);
  void note_mobike(const Payloads& p);
  void probe_next_address();
  bool commit_path();
  void nat_detection_hash(const IpAddress& address, uint16_t port, uint8_t (&out)[20]) const;
  bool send_auth_final();
  void handle_auth_final(const Payloads& p);
  bool redirect_in(const Payloads& p, bool delete_sa);
  void follow_redirect(const Gateway& gateway);
  uint16_t new_cpi();
  bool offer_ipcomp(ChainBuilder& chain, uint16_t cpi);
  int ipcomp_chosen(const Payloads& p, uint16_t* cpi, uint8_t* transform) const;
  bool use_ipcomp(ChildSa* child, uint16_t our_cpi, uint16_t their_cpi, uint8_t transform);
  bool ipcomp_compress(const ChildSa& child, ConstByteView packet);
  bool ipcomp_decompress(const ChildSa& child, ConstByteView data);
  bool complete_child(const Payloads& p);
  [[nodiscard]] bool take_config(const Payloads& p, TunnelAddresses* a);
  bool connected(ChildSa* child, const Suite& suite, TunnelAddresses a);
  void handle_first_child_response(const Payloads& p);
  bool check_server(const Payloads& p, bool msk_auth);
  bool auth_octets(const IkeSa& sa, bool ours, ConstByteView id_body, ByteBuffer* out);
  bool psk_auth(ConstByteView key, ConstByteView octets, uint8_t* out);

  // ---- running
  void handle_ike(ConstByteView message);
  void handle_response(IkeSa& sa, const Header& h, const Payloads& p);
  void handle_request(IkeSa& sa, const Header& h, const Payloads& p);
  void handle_esp(ConstByteView packet);
  void timers();
  bool start_rekey_child(bool create);
  void handle_rekey_child_response(const Payloads& p);
  bool start_rekey_ike();
  void handle_rekey_ike_response(const Payloads& p);
  void answer_create_child(IkeSa& sa, const Header& h, const Payloads& p);
  // IKE_FOLLOWUP_KE (RFC 9370 2.2.4)
  struct Followup;
  void start_followup(UniquePointer<Followup> f, const Payloads& p);
  bool send_followup();
  void handle_followup_response(const Payloads& p);
  void followup_failed(StringView why);
  // The IKE SA cannot go on (a key exchange of a rekey failed its checks): its Delete goes out, and the tunnel fails with `why` a moment
  // later (draft-ietf-ipsecme-ikev2-mlkem 2.2), or at once when the Delete cannot be sent.
  void abandon_ike(StringView why);
  void finish_rekey_ike(Followup& f);
  void finish_rekey_child(Followup& f);
  void finish_first_child(Followup& f);
  void answer_followup(IkeSa& sa, const Header& h, const Payloads& p);
  void finish_answer_ike(Followup& f);
  void finish_answer_child(Followup& f);
  void answer_informational(IkeSa& sa, const Header& h, const Payloads& p);
  bool send_delete_child(uint32_t inbound_spi);
  bool send_delete_ike(IkeSa& sa);
  bool send_request(IkeSa& sa, Purpose purpose, uint8_t exchange, uint8_t first, ConstByteView inner);
  bool respond(IkeSa& sa, const Header& request, uint8_t first, ConstByteView inner);
  bool respond_notify(IkeSa& sa, const Header& request, uint16_t type, ConstByteView data);
  void send_datagrams(const Datagrams& d);
  uint32_t fragment_limit() const;

  // ---- keys
  bool derive_ike(IkeSa& sa, Prf skeyseed_prf, ConstByteView skeyseed_key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView ni,
                  ConstByteView nr);
  ChildSa* install_child(const Suite& suite, uint32_t our_spi, uint32_t their_spi, bool we_initiated, ConstByteView shared, ConstByteView ni,
                         ConstByteView nr);
  ChildSa* install_child_keys(const Suite& suite, uint32_t our_spi, uint32_t their_spi, bool we_initiated, ConstByteView material);
  ChildSa* find_child_in(uint32_t spi);
  ChildSa* find_child_out(uint32_t spi);
  void remove_child(ChildSa* c);
  uint32_t new_spi32();
  uint64_t new_spi64();
  uint64_t jittered(uint64_t seconds) const;
  void update_mtu();

  // ---- outcome
  void fail(TunnelError error, StringView why);
  void closed(StringView why);
  void log(StringView line) {
    if (env_.sink) env_.sink->log(line);
  }
  void wipe_handshake();

  TunnelEnvironment env_;
  allocators::IAllocator& alloc_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[256] = {};
  char description_[200] = {};
  TunnelAddresses addresses_;
  TunnelStatistics stats_;

  // configuration
  AuthMethod auth_ = AuthMethod::Psk;
  ProposalList ike_proposals_, esp_proposals_;
  // What IKE_SA_INIT offers: ike_proposals_, over UDP without ML-KEM-768 and ML-KEM-1024 (draft-ietf-ipsecme-ikev2-mlkem 2.1: their
  // IKE_SA_INIT needs IP fragmentation, which this end's IP layer does not do and which IKE fragmentation cannot replace).
  ProposalList sa_init_proposals_;
  bool pfs_ = false;
  // Childless initiation (RFC 6023): the profile's choice, whether the server announced it, whether this IKE SA uses it, and what the
  // childless IKE_AUTH answer configured (used once the first ESP SA is up).
  enum class Childless : uint8_t { Never, Auto, Prefer, Force };
  Childless childless_mode_ = Childless::Auto;
  bool server_childless_ = false, childless_ = false;
  TunnelAddresses first_addresses_;
  Identity local_id_, remote_id_;
  ByteBuffer password_, psk_;
  String user_, eap_identity_;
  StringView outer_identity_;   // PEAP / EAP-TTLS: the identity outside the tunnel (empty: eap_identity_)
  EapInner inner_ = EapInner::MsChapV2;
  bool require_binding_ = false;   // PEAP: refuse a server that sends no cryptobinding TLV
  uint8_t peap_max_version_ = 0;   // PEAP: the highest version spoken (peap_version)
  bool peap_v1_eap_label_ = false; // PEAPv1: keys with "client EAP encryption" (peap_v1_label eap)
  // EAP methods that sign in with the password, and those with this computer's certificate (EAP-TLS, PEAP with EAP-TLS inside).
  bool needs_password() const { return eap_password(auth_) && !(auth_ == AuthMethod::EapPeap && inner_ == EapInner::Tls); }
  bool uses_client_certificate() const { return auth_ == AuthMethod::EapTls || (auth_ == AuthMethod::EapPeap && inner_ == EapInner::Tls); }
  CertificateSet local_certs_;
  LocalKey key_;
  StringView ca_pem_, server_name_;
  bool force_encap_ = false, fragmentation_ = true, request_ipv6_ = true, rsa_pss_ = false, mobike_wanted_ = true, ipcomp_wanted_ = false,
       redirect_wanted_ = true, local_id_from_address_ = false;
  StringView eap_server_name_;
  uint16_t nat_port_ = 4500, tcp_port_ = 4500;
  // IKEv2 over TCP (RFC 9329): the profile's choice, whether this connection fell back to it, and the reconnections made since the server
  // last answered (6.1: this end, the originator, re-establishes a connection that breaks).
  enum class TcpMode : uint8_t { Off, Fallback, Always };
  TcpMode tcp_mode_ = TcpMode::Off;
  bool tcp_chosen_ = false, tcp_nat_recheck_ = false;
  uint32_t tcp_failures_ = 0;
  uint64_t tcp_retry_at_ms_ = 0;
  uint32_t keepalive_ms_ = 20000, dpd_delay_ms_ = 30000, dpd_timeout_ms_ = 150000, retransmit_ms_ = 2000, retransmit_tries_ = 5;
  uint64_t ike_rekey_s_ = 14400, esp_rekey_s_ = 3600;
  uint32_t replay_window_ = 128, fragment_size_ = 1280, configured_mtu_ = 0;

  IpsecTransport transport_;

  // handshake
  uint64_t spi_i_ = 0;
  KeyExchange dh_;   // IKE_SA_INIT's key exchange: a Diffie-Hellman group or ML-KEM
  uint8_t ni_[kNonceBytes] = {}, nr_[256] = {};
  uint32_t nr_bytes_ = 0;
  DhGroup group_ = DhGroup::None;
  uint32_t ke_retries_ = 0, cookie_retries_ = 0;
  bool server_fragmentation_ = false, local_nat_ = false;
  uint32_t server_hashes_ = 0;
  uint32_t initial_child_spi_ = 0;
  CertificateSet server_certs_;
  crypto::Certificate server_leaf_;
  bool server_authenticated_ = false;
  // EAP-MSCHAPv2
  uint8_t auth_challenge_[16] = {}, peer_challenge_[16] = {}, nt_response_[24] = {}, msk_[64] = {};
  bool mschap_answered_ = false, mschap_done_ = false, have_msk_ = false, eap_started_ = false, password_changed_ = false, password_saved_ = false;
  // EAP-GTC, EAP-MD5 and the inner methods: the method answered (EAP-Success before that is refused), GTC's rounds, TTLS's MS-CHAP ident.
  bool method_done_ = false;
  uint32_t gtc_rounds_ = 0;
  uint8_t ttls_ident_ = 0;
  ByteBuffer cookie_, message1_, message2_;
  bool reauthenticating_ = false;
  // Additional key exchanges in IKE_INTERMEDIATE (RFC 9370, RFC 9242): the one in flight, the index of the next ADDKE to look at, the
  // IntAuth chain so far (IntAuth_i, IntAuth_r) and the exchanges it covers.
  UniquePointer<KeyExchange> addke_;
  uint32_t addke_next_ = 0, int_auth_count_ = 0;
  uint8_t int_auth_i_[64] = {}, int_auth_r_[64] = {};
  // The message handle_ike() opened last, for IntAuth: its header, its Encrypted payload's second byte (the first fragment's), its first
  // inner payload and its plaintext (valid while it is being handled).
  uint8_t received_header_[kHeaderBytes] = {};
  uint8_t received_sk_flags_ = 0, received_first_ = 0;
  ConstByteView received_plain_;
  // EAP-TLS, PEAP, EAP-TTLS (the client certificate is identity_, below)
  UniquePointer<eap::TlsPeer> eap_tls_;
  bool eap_tls_logged_ = false, in_eap_peer_ = false;
  // MOBIKE
  bool mobike_ = false, want_update_ = false;
  IpAddress local_address_, update_from_;
  uint8_t cookie2_[16] = {};
  IpAddress peer_addresses_[kMaxPeerAddresses];   // the server's other addresses (RFC 4555 3.4), not the one in use
  uint32_t peer_address_count_ = 0, probe_index_ = 0;
  bool probing_ = false;   // the request in flight goes to the server's addresses in turn
  uint8_t server_idr_[4 + Identity::kMaxBytes] = {};
  uint32_t server_idr_bytes_ = 0;
  // redirects (RFC 5685)
  IpAddress redirected_from_;   // the gateway that sent this end here (unspecified: not redirected)
  uint64_t redirect_ms_[kMaxRedirects] = {};
  uint32_t redirects_ = 0;
  // IPComp
  uint16_t initial_child_cpi_ = 0;
  uint8_t ipcomp_transforms_[kMaxIpcompTransforms] = {};   // what this end offers and takes, best first
  uint32_t ipcomp_transform_count_ = 0;
  UniquePointer<media::PacketDeflater> deflater_;
  UniquePointer<media::LzsCompressor> lzs_;
  UniquePointer<media::LzjhCompressor> lzjh_;
  UniquePointer<media::LzjhDecompressor> unlzjh_;

  // SAs
  UniquePointer<IkeSa> ike_, old_ike_;
  UniquePointer<ChildSa> children_[kMaxChildren];
  ChildSa* current_ = nullptr;
  TrafficSelectors tsi_, tsr_;

  // the request in flight (one at a time: a window of 1)
  struct Pending {
    explicit Pending(allocators::IAllocator& a) : datagrams(a) {}
    Purpose purpose = Purpose::None;
    IkeSa* sa = nullptr;
    uint32_t message_id = 0;
    Datagrams datagrams;
    uint64_t first_ms = 0, next_ms = 0;
    uint32_t tries = 0;
    KeyExchange dh;   // a rekey's key exchange (a group or ML-KEM)
    uint8_t nonce[kNonceBytes] = {};
    uint32_t new_spi = 0, old_spi = 0;
    uint16_t new_cpi = 0;
    uint64_t new_ike_spi = 0;
  } pending_;
  // A CREATE_CHILD_SA whose additional key exchanges follow in IKE_FOLLOWUP_KE exchanges (RFC 9370 2.2.4): this end's (followup_) or
  // the server's (answering_). What the new SA becomes once the last is done, the exchange in flight (the ADDKE index and its key), the
  // link the responder named for the next one, and the key material so far, SK(0) | Ni | Nr | SK(1) | ... (wiped when it goes).
  struct Followup {
    Followup() = default;
    ~Followup() { wipe_bytes(ByteView(seed)); }
    Followup(const Followup&) = delete;
    Followup& operator=(const Followup&) = delete;
    bool ike = false;      // an IKE SA rekey; else a CHILD SA, new (create) or rekeyed
    bool create = false;
    bool first = false;    // the first ESP SA after a childless IKE_AUTH (RFC 6023): it completes the connection
    Suite suite;
    uint32_t next = 0;
    KeyExchange ke;
    uint8_t link[kMaxFollowupLink] = {};
    uint32_t link_bytes = 0;
    uint8_t seed[kMaxDhSharedBytes * (1 + kMaxAdditionalKe) + 2 * 256] = {};
    uint32_t seed_bytes = 0, ni_at = 0, ni_bytes = 0, nr_bytes = 0;
    uint64_t spi_i = 0, spi_r = 0;                      // IKE: the new SA's
    uint32_t our_spi = 0, their_spi = 0, old_spi = 0;   // CHILD: the new SA's, and this end's inbound SPI of the one it replaces
    uint16_t our_cpi = 0, their_cpi = 0;
    uint8_t transform = 0;
    TrafficSelectors ours, theirs;   // CHILD: the selectors, this end's side and the server's
    uint64_t deadline_ms = 0;        // answering_: when the server's next exchange is no longer waited for
    [[nodiscard]] bool add(ConstByteView part) {
      if (part.size() > sizeof seed - seed_bytes) [[unlikely]] return false;
      ByteView(seed).subview(seed_bytes, part.size()).copy_from(part);
      seed_bytes += static_cast<uint32_t>(part.size());
      return true;
    }
    [[nodiscard]] bool begin(ConstByteView sk0, ConstByteView ni, ConstByteView nr) {
      seed_bytes = 0;
      ni_at = static_cast<uint32_t>(sk0.size());
      ni_bytes = static_cast<uint32_t>(ni.size());
      nr_bytes = static_cast<uint32_t>(nr.size());
      return add(sk0) && add(ni) && add(nr);
    }
    ConstByteView material() const { return ConstByteView(seed).first(seed_bytes); }
    ConstByteView ni() const { return ConstByteView(seed).subview(ni_at, ni_bytes); }
    ConstByteView nr() const { return ConstByteView(seed).subview(ni_at + ni_bytes, nr_bytes); }
    // The ADDITIONAL_KEY_EXCHANGE data of a response (false: none, or one that is empty or too long).
    [[nodiscard]] bool take_link(const Payloads& p) {
      for (uint32_t i = 0; i < p.count; ++i) {
        Notify n;
        if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || n.type != kNotifyAdditionalKeyExchange) continue;
        if (n.data.empty() || n.data.size() > sizeof link) [[unlikely]] return false;
        link_bytes = static_cast<uint32_t>(n.data.size());
        ByteView(link).first(link_bytes).copy_from(n.data);
        return true;
      }
      return false;
    }
  };
  UniquePointer<Followup> followup_, answering_;
  uint32_t followup_failures_ = 0;   // this end's series that failed in a row
  uint64_t give_up_at_ms_ = 0;       // when the tunnel fails after they failed too often (the IKE SA's delete sent)
  char give_up_why_[160] = {};       // and why
  bool want_dpd_ = false, want_rekey_child_ = false, want_create_child_ = false, want_rekey_ike_ = false;
  uint32_t want_delete_child_ = 0;   // this end's inbound SPI of a replaced child, to delete
  bool want_delete_old_ike_ = false, stopping_ = false;

  ByteBuffer scratch_, joined_, build_, body_, body2_, compressed_, inflated_;
  FragmentAssembly assembly_;
  tls::ClientIdentity identity_;   // EAP-TLS: the client certificate and key
  // EAP-TLS resumption: the manager's cache (or this tunnel's own), and the name sessions are kept under there: the profile, the server, the
  // identity and a hash of the settings that decide whom the server must be (so a changed CA or certificate never resumes an old session).
  TlsSessionCache own_sessions_;
  char session_name_[160] = {};
  uint8_t receive_buffer_[65536] = {};   // (a whole IKE message over TCP, RFC 9329 3)
  uint8_t esp_buffer_[2048] = {};
  DhGroup child_group_ = DhGroup::None;   // the group for PFS on ESP rekeys, once the server named one
  uint64_t last_received_ms_ = 0, last_keepalive_ms_ = 0, ike_rekey_at_ms_ = 0, reauth_at_ms_ = 0, close_deadline_ms_ = 0;
};

// ---------------------------------------------------------------- configuration

bool Ikev2Tunnel::configure() {
  const VpnSettings& s = env_.profile->settings;
  const StringView auth = s.get(vpn::keys::kAuth).trimmed();
  if (auth.empty()) {
    auth_ = !s.get(vpn::keys::kClientCertificate).empty() ? AuthMethod::Certificate : !s.get(vpn::keys::kUser).trimmed().empty() ? AuthMethod::EapMsChapV2
                                                                                                                                  : AuthMethod::Psk;
  } else if (auth.equals_ignore_case("eap-mschapv2") || auth.equals_ignore_case("eap")) {
    auth_ = AuthMethod::EapMsChapV2;
  } else if (auth.equals_ignore_case("psk")) {
    auth_ = AuthMethod::Psk;
  } else if (auth.equals_ignore_case("certificate") || auth.equals_ignore_case("pubkey") || auth.equals_ignore_case("cert")) {
    auth_ = AuthMethod::Certificate;
  } else if (auth.equals_ignore_case("eap-tls")) {
    auth_ = AuthMethod::EapTls;
  } else if (auth.equals_ignore_case("eap-peap") || auth.equals_ignore_case("peap")) {
    auth_ = AuthMethod::EapPeap;
  } else if (auth.equals_ignore_case("eap-ttls") || auth.equals_ignore_case("ttls")) {
    auth_ = AuthMethod::EapTtls;
  } else if (auth.equals_ignore_case("eap-gtc") || auth.equals_ignore_case("gtc")) {
    auth_ = AuthMethod::EapGtc;
  } else if (auth.equals_ignore_case("eap-md5") || auth.equals_ignore_case("md5")) {
    auth_ = AuthMethod::EapMd5;
  } else {
    fail(TunnelError::Configuration, "unknown IKEv2 authentication method");
    return false;
  }
  const char* why = nullptr;
  const StringView ike = s.get(ipsec::keys::kIke).trimmed(), esp = s.get(ipsec::keys::kEsp).trimmed();
  if (ike.empty()) default_ike_proposals(&ike_proposals_);
  else if (!parse_proposals(ike, ProposalKind::Ike, &ike_proposals_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  if (esp.empty()) default_esp_proposals(&esp_proposals_);
  else if (!parse_proposals(esp, ProposalKind::Esp, &esp_proposals_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  for (uint32_t i = 0; i < esp_proposals_.count; ++i) pfs_ |= esp_proposals_.items[i].group_count > 0;
  {
    const StringView c = s.get(ipsec::keys::kChildless).trimmed();
    if (c.empty() || c.equals_ignore_case("auto")) childless_mode_ = Childless::Auto;
    else if (c.equals_ignore_case("prefer") || c.equals_ignore_case("yes")) childless_mode_ = Childless::Prefer;
    else if (c.equals_ignore_case("never") || c.equals_ignore_case("no")) childless_mode_ = Childless::Never;
    else if (c.equals_ignore_case("force")) childless_mode_ = Childless::Force;
    else [[unlikely]] {
      fail(TunnelError::Configuration, "childless must be auto, prefer, never or force");
      return false;
    }
  }
  const StringView local = s.get(ipsec::keys::kLocalId).trimmed(), remote = s.get(vpn::keys::kRemoteId).trimmed();
  if (!local.empty() && !parse_identity(local, &local_id_)) {
    fail(TunnelError::Configuration, "the local identity cannot be read");
    return false;
  }
  if (!remote.empty() && !parse_identity(remote, &remote_id_)) {
    fail(TunnelError::Configuration, "the remote identity cannot be read");
    return false;
  }
  server_name_ = remote.empty() ? env_.server_name : remote;
  if (remote_id_.type == kIdDerAsn1Dn || remote_id_.type == kIdKeyId || remote_id_.type == kIdRfc822) server_name_ = env_.server_name;
  ca_pem_ = s.get(vpn::keys::kCaCertificate);
  force_encap_ = s.get_bool(ipsec::keys::kForceEncap, false);
  fragmentation_ = s.get_bool(ipsec::keys::kFragmentation, true);
  request_ipv6_ = s.get_bool(ipsec::keys::kRequestIpv6, true);
  rsa_pss_ = s.get_bool(ipsec::keys::kRsaPss, false);
  mobike_wanted_ = s.get_bool(ipsec::keys::kMobike, true);
  ipcomp_wanted_ = s.get_bool(ipsec::keys::kIpcomp, false);
  {
    const StringView list = s.get(ipsec::keys::kIpcompTransforms).trimmed();
    StringView rest = list.empty() ? StringView("deflate,lzs,lzjh") : list;
    ipcomp_transform_count_ = 0;
    while (!rest.empty()) {
      const uint64_t comma = rest.find(',');
      const StringView name = (comma == StringView::npos ? rest : rest.first(comma)).trimmed();
      rest = comma == StringView::npos ? StringView() : rest.substr(comma + 1);
      if (name.empty()) continue;
      const uint8_t t = name.equals_ignore_case("deflate") ? kIpcompDeflate
                        : name.equals_ignore_case("lzs")   ? kIpcompLzs
                        : name.equals_ignore_case("lzjh")  ? kIpcompLzjh
                                                           : 0;
      bool listed = false;
      for (uint32_t i = 0; i < ipcomp_transform_count_; ++i) listed |= ipcomp_transforms_[i] == t;
      if (t == 0 || listed || ipcomp_transform_count_ == kMaxIpcompTransforms) [[unlikely]] {
        fail(TunnelError::Configuration, "ipcomp_transforms must list deflate, lzs and/or lzjh, each once");
        return false;
      }
      ipcomp_transforms_[ipcomp_transform_count_++] = t;
    }
    if (ipcomp_transform_count_ == 0) ipcomp_wanted_ = false;
  }
  redirect_wanted_ = s.get_bool(ipsec::keys::kRedirect, true);
  eap_server_name_ = s.get(ipsec::keys::kEapServerName).trimmed();
  if (eap_server_name_.empty()) eap_server_name_ = server_name_;
  nat_port_ = static_cast<uint16_t>(s.get_uint(ipsec::keys::kNatTPort, 4500, 65535));
  if (nat_port_ == 0) nat_port_ = 4500;
  {
    const StringView tcp = s.get(ipsec::keys::kTcp).trimmed();
    if (tcp.empty() || tcp.equals_ignore_case("no") || tcp.equals("0")) tcp_mode_ = TcpMode::Off;
    else if (tcp.equals_ignore_case("fallback")) tcp_mode_ = TcpMode::Fallback;
    else if (tcp.equals_ignore_case("always") || tcp.equals("1")) tcp_mode_ = TcpMode::Always;
    else [[unlikely]] {
      fail(TunnelError::Configuration, "tcp must be no, fallback or always");
      return false;
    }
    tcp_port_ = static_cast<uint16_t>(s.get_uint(ipsec::keys::kTcpPort, 4500, 65535));
    if (tcp_port_ == 0) tcp_port_ = 4500;
  }
  keepalive_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kNatKeepalive, 20, 3600) * 1000);
  dpd_delay_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kDpdDelay, 30, 86400) * 1000);
  dpd_timeout_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kDpdTimeout, 150, 86400) * 1000);
  if (dpd_timeout_ms_ < 1000) dpd_timeout_ms_ = 1000;
  retransmit_ms_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kRetransmitTimeout, 2000, 60000));
  if (retransmit_ms_ < 100) retransmit_ms_ = 100;
  retransmit_tries_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kRetransmitTries, 5, 20));
  ike_rekey_s_ = s.get_uint(ipsec::keys::kIkeRekeyTime, 14400, 86400 * 30);
  esp_rekey_s_ = s.get_uint(ipsec::keys::kEspRekeyTime, 3600, 86400 * 30);
  replay_window_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kReplayWindow, 128, kMaxReplayWindow));
  fragment_size_ = static_cast<uint32_t>(s.get_uint(ipsec::keys::kFragmentSize, 1280, 1500));
  if (fragment_size_ < 576) fragment_size_ = 576;
  configured_mtu_ = static_cast<uint32_t>(s.get_uint(vpn::keys::kMtu, 0, 9000));
  if (!user_.assign(s.get(vpn::keys::kUser).trimmed())) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  const StringView eap_id = s.get(ipsec::keys::kEapIdentity).trimmed();
  if (!eap_identity_.assign(eap_id.empty() ? user_.view() : eap_id)) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  const StringView inner = s.get(ipsec::keys::kEapInner).trimmed();
  if (auth_ == AuthMethod::EapPeap) {
    if (inner.empty() || inner.equals_ignore_case("mschapv2") || inner.equals_ignore_case("eap-mschapv2")) inner_ = EapInner::MsChapV2;
    else if (inner.equals_ignore_case("gtc") || inner.equals_ignore_case("eap-gtc")) inner_ = EapInner::Gtc;
    else if (inner.equals_ignore_case("tls") || inner.equals_ignore_case("eap-tls")) inner_ = EapInner::Tls;
    else {
      fail(TunnelError::Configuration, "PEAP's inner method must be mschapv2, gtc or tls");
      return false;
    }
  } else if (auth_ == AuthMethod::EapTtls) {
    if (inner.empty() || inner.equals_ignore_case("mschapv2")) inner_ = EapInner::MsChapV2;
    else if (inner.equals_ignore_case("pap")) inner_ = EapInner::Pap;
    else {
      fail(TunnelError::Configuration, "EAP-TTLS's inner method must be mschapv2 or pap");
      return false;
    }
  }
  outer_identity_ = s.get(ipsec::keys::kEapAnonymousIdentity).trimmed();
  require_binding_ = s.get_bool(ipsec::keys::kPeapCryptobinding, false);
  const StringView peap_version = s.get(ipsec::keys::kPeapVersion).trimmed();
  if (peap_version.empty() || peap_version.equals("0")) peap_max_version_ = 0;
  else if (peap_version.equals("1")) peap_max_version_ = 1;
  else {
    fail(TunnelError::Configuration, "peap_version must be 0 or 1");
    return false;
  }
  const StringView label = s.get(ipsec::keys::kPeapV1Label).trimmed();
  if (label.empty() || label.equals_ignore_case("peap")) peap_v1_eap_label_ = false;
  else if (label.equals_ignore_case("eap")) peap_v1_eap_label_ = true;
  else {
    fail(TunnelError::Configuration, "peap_v1_label must be peap or eap");
    return false;
  }
  if (needs_password() && user_.empty()) {
    Line l;
    l << auth_name(auth_, inner_) << " needs a user name";
    fail(TunnelError::Configuration, l.view());
    return false;
  }
  if (uses_client_certificate() && s.get(vpn::keys::kClientCertificate).empty()) {
    fail(TunnelError::Configuration, auth_ == AuthMethod::EapTls ? "EAP-TLS needs a client certificate" : "PEAP with EAP-TLS needs a client certificate");
    return false;
  }
  return true;
}

bool Ikev2Tunnel::load_secrets() {
  String text(alloc_);
  if (needs_password()) {
    if (!env_.secrets || !env_.secrets->secret(secrets::kPassword, &text)) {
      fail(TunnelError::Cancelled, "no password was given");
      return false;
    }
    const bool ok = password_.append(text.view().bytes());
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (!ok) [[unlikely]] {
      fail(TunnelError::Internal, "out of memory");
      return false;
    }
    uint8_t check[16];
    const bool mschap = auth_ == AuthMethod::EapMsChapV2 || ((auth_ == AuthMethod::EapPeap || auth_ == AuthMethod::EapTtls) && inner_ == EapInner::MsChapV2);
    if (mschap && !mschapv2::nt_password_hash(StringView(password_.view()), check)) {
      fail(TunnelError::Configuration, "the password cannot be used with MS-CHAPv2 (not UTF-8, or longer than 256 characters)");
      return false;
    }
    wipe_bytes(ByteView(check));
  } else if (auth_ == AuthMethod::Psk) {
    if (!env_.secrets || !env_.secrets->secret(secrets::kPresharedKey, &text)) {
      fail(TunnelError::Cancelled, "no pre-shared key was given");
      return false;
    }
    const bool ok = decode_psk(text.view(), &psk_);
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (!ok) {
      fail(TunnelError::Configuration, "the pre-shared key cannot be read");
      return false;
    }
  } else if (uses_client_certificate()) {
    const StringView cert = env_.profile->settings.get(vpn::keys::kClientCertificate);
    if (!env_.secrets || !env_.secrets->secret(secrets::kPrivateKey, &text)) {
      fail(TunnelError::Cancelled, "no private key was given");
      return false;
    }
    tls::KeyLoadStatus st = tls::ClientIdentity::key_is_encrypted(text.view()) ? tls::KeyLoadStatus::NeedPassword : identity_.load(cert, text.view(), StringView());
    if (st == tls::KeyLoadStatus::NeedPassword) {
      String pass(alloc_);
      if (!env_.secrets->secret(secrets::kKeyPassword, &pass)) {
        wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
        fail(TunnelError::Cancelled, "the private key's password was not given");
        return false;
      }
      st = identity_.load(cert, text.view(), pass.view());
      wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(pass.c_str())), pass.size()));
    }
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (st != tls::KeyLoadStatus::Ok) {
      fail(st == tls::KeyLoadStatus::OutOfMemory     ? TunnelError::Internal
           : st == tls::KeyLoadStatus::WrongPassword ? TunnelError::Authentication
           : st == tls::KeyLoadStatus::Unsupported   ? TunnelError::Unsupported
                                                      : TunnelError::Configuration,
           st == tls::KeyLoadStatus::WrongPassword ? "the private key's password is wrong"
           : st == tls::KeyLoadStatus::Unsupported ? "the private key's type is not supported for EAP-TLS (RSA, ECDSA P-256 and P-384 are)"
           : st == tls::KeyLoadStatus::OutOfMemory ? "out of memory"
                                                   : "the client certificate or its private key cannot be read, or they do not belong together");
      return false;
    }
    crypto::Certificate mine;
    if (crypto::parse_certificate(identity_.certificate(0), &mine) != crypto::CertStatus::Ok) {
      fail(TunnelError::Configuration, "the client certificate cannot be read");
      return false;
    }
    if (local_id_.empty() && !local_id_.set(kIdDerAsn1Dn, mine.subject)) {
      fail(TunnelError::Configuration, "the client certificate's subject is too long for an identity");
      return false;
    }
    if (env_.profile->settings.get(ipsec::keys::kEapIdentity).trimmed().empty() && user_.empty()) {
      const StringView cn = common_name(mine.subject);
      if (!eap_identity_.assign(cn.empty() ? StringView("anonymous") : cn)) [[unlikely]] {
        fail(TunnelError::Internal, "out of memory");
        return false;
      }
    }
  } else {
    if (local_certs_.add_pem(env_.profile->settings.get(vpn::keys::kClientCertificate)) == 0) {
      fail(TunnelError::Configuration, "the client certificate cannot be read");
      return false;
    }
    if (!env_.secrets || !env_.secrets->secret(secrets::kPrivateKey, &text)) {
      fail(TunnelError::Cancelled, "no private key was given");
      return false;
    }
    LocalKey::Status st = key_.load(text.view(), StringView());
    if (st == LocalKey::Status::NeedsPassword) {
      String pass(alloc_);
      if (!env_.secrets->secret(secrets::kKeyPassword, &pass)) {
        wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
        fail(TunnelError::Cancelled, "the private key's password was not given");
        return false;
      }
      st = key_.load(text.view(), pass.view());
      wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(pass.c_str())), pass.size()));
    }
    wipe_bytes(ByteView(reinterpret_cast<uint8_t*>(const_cast<char*>(text.c_str())), text.size()));
    if (st != LocalKey::Status::Ok) {
      fail(st == LocalKey::Status::NoMemory ? TunnelError::Internal : TunnelError::Configuration,
           st == LocalKey::Status::WrongPassword ? "the private key's password is wrong" : st == LocalKey::Status::Unsupported ? "the private key's type is not supported (RSA or ECDSA)"
                                                                                                                                : "the private key cannot be read");
      return false;
    }
    crypto::Certificate mine;
    if (crypto::parse_certificate(local_certs_.at(0), &mine) != crypto::CertStatus::Ok) {
      fail(TunnelError::Configuration, "the client certificate cannot be read");
      return false;
    }
    if (local_id_.empty() && !local_id_.set(kIdDerAsn1Dn, mine.subject)) {
      fail(TunnelError::Configuration, "the client certificate's subject is too long for an identity");
      return false;
    }
  }
  return true;
}

bool Ikev2Tunnel::start() {
  if (state_ != TunnelState::Idle) return false;
  state_ = TunnelState::Connecting;
  if (!env_.allocator || !env_.transport || !env_.profile || !env_.random) {
    fail(TunnelError::Internal, "the tunnel was given an incomplete environment");
    return false;
  }
  if (!configure() || !load_secrets()) return false;
  begin_handshake();
  return state_ != TunnelState::Failed;
}

void Ikev2Tunnel::begin_handshake() {
  const uint16_t port = env_.port ? env_.port : 500;
  tcp_failures_ = 0;
  tcp_nat_recheck_ = false;
  if (tcp_mode_ == TcpMode::Always || tcp_chosen_) {
    // (RFC 9329 6.1: the stream prefix, then IKE_SA_INIT; a new SPI and NAT detection with the TCP ports, 5.1.)
    if (!transport_.open_tcp(*env_.transport, alloc_, env_.server_address, tcp_port_)) {
      fail(TunnelError::Internal, "no TCP connection for IKE");
      return;
    }
  } else {
    if (!transport_.open(*env_.transport, env_.server_address, port, nat_port_, port == nat_port_)) {
      fail(TunnelError::Internal, "no UDP sockets for IKE");
      return;
    }
    if (!transport_.raw_esp()) force_encap_ = true;   // (no raw socket for ESP: everything goes in UDP)
  }
  // (an identity taken from this end's address follows it to another network or gateway)
  if (local_id_.empty() || local_id_from_address_) {
    local_id_ = identity_from_address(transport_.local_address());
    local_id_from_address_ = true;
  }
  spi_i_ = new_spi64();
  if (!choose_sa_init_proposals()) return;
  group_ = sa_init_proposals_.items[0].groups[0];
  if (!env_.random->fill(ByteView(ni_))) {
    fail(TunnelError::Internal, "no random numbers");
    return;
  }
  ke_retries_ = cookie_retries_ = 0;
  cookie_.clear();
  server_authenticated_ = mschap_answered_ = mschap_done_ = have_msk_ = eap_started_ = method_done_ = false;
  gtc_rounds_ = 0;
  eap_tls_ = UniquePointer<eap::TlsPeer>();
  mobike_ = want_update_ = false;
  peer_address_count_ = probe_index_ = 0;
  probing_ = false;
  server_certs_.clear();
  last_received_ms_ = env_.transport->now_ms();
  Line l;
  l << "IKEv2: connecting to " << env_.server_name << " (" << auth_name(auth_, inner_) << (transport_.tcp() ? ", over TCP" : "") << ")";
  log(l.view());
  (void)send_sa_init();
}

// ---------------------------------------------------------------- IKE_SA_INIT

bool Ikev2Tunnel::choose_sa_init_proposals() {
  sa_init_proposals_ = ike_proposals_;
  if (transport_.tcp()) return true;
  // draft-ietf-ipsecme-ikev2-mlkem 2.1: over UDP, without path MTU discovery, ML-KEM-768 and ML-KEM-1024 SHOULD NOT be used in
  // IKE_SA_INIT (its 1184 and 1568-byte KE payloads make a message larger than the usual path MTU, and IKE fragmentation, RFC 7383, does
  // not cover IKE_SA_INIT). This end's IP layer neither fragments nor reassembles, so over UDP they are left out of IKE_SA_INIT; the
  // rekeys (CREATE_CHILD_SA, which IKE fragmentation covers) still offer them. ML-KEM-512 (808 bytes) is kept.
  ProposalList kept;
  bool dropped = false;
  for (uint32_t i = 0; i < ike_proposals_.count; ++i) {
    Proposal p = ike_proposals_.items[i];
    p.group_count = 0;
    for (uint32_t g = 0; g < ike_proposals_.items[i].group_count; ++g) {
      const DhGroup group = ike_proposals_.items[i].groups[g];
      const bool big = group == DhGroup::MlKem768 || group == DhGroup::MlKem1024;
      dropped |= big;
      if (!big) p.groups[p.group_count++] = group;
    }
    if (p.group_count) kept.items[kept.count++] = p;
  }
  if (kept.count) {
    sa_init_proposals_ = kept;
    if (dropped) log("IKEv2: ML-KEM-768 and ML-KEM-1024 are not offered in IKE_SA_INIT over UDP (too large without IP fragmentation; tcp = fallback "
                     "or always carries them); rekeys offer them");
    return true;
  }
  if (tcp_mode_ != TcpMode::Off) {
    log("IKEv2: the IKE proposals' only key exchanges are ML-KEM-768 or ML-KEM-1024, too large for IKE_SA_INIT over UDP; using TCP (RFC 9329)");
    tcp_chosen_ = true;
    transport_.close();
    begin_handshake();
    return false;
  }
  fail(TunnelError::Configuration, "ML-KEM-768 and ML-KEM-1024 as IKE_SA_INIT's key exchange need IKE over TCP (set tcp to fallback or always) or a "
                                   "smaller group in the ike proposals: UDP cannot carry them without IP fragmentation");
  return false;
}

bool Ikev2Tunnel::send_sa_init() {
  if (!dh_.generate(static_cast<uint16_t>(group_), *env_.random)) {
    fail(TunnelError::Internal, "no Diffie-Hellman key");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = true;
  if (cookie_.size()) {
    ok &= build_notify(&body_, 0, {}, kNotifyCookie, cookie_.view()) && chain.add(kPayloadNotify, body_.view());
  }
  ok &= build_sa(&body_, kProtocolIke, sa_init_proposals_, {}, true, true) && chain.add(kPayloadSa, body_.view());
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, static_cast<uint32_t>(group_));
  ok &= chain.add2(kPayloadKe, ConstByteView(ke_head), dh_.public_value());
  ok &= chain.add(kPayloadNonce, ConstByteView(ni_));
  // NAT detection (RFC 7296 2.23): SHA-1(SPIi | SPIr | address | port) of each end as this end sees it. With force_encap the source hash
  // is made wrong on purpose, so that the server believes in a NAT and encapsulates (as strongSwan's encap=yes does).
  uint8_t hash_input[8 + 8 + 16 + 2];
  auto nat_hash = [&](const IpAddress& a, uint16_t port, uint8_t (&out)[20]) {
    put64(hash_input, spi_i_);
    put64(hash_input + 8, 0);
    const uint32_t alen = a.v6 ? 16 : 4;
    ByteView(hash_input).subview(16, alen).copy_from(a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets));
    put16(hash_input + 16 + alen, port);
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(hash_input, 18 + alen), out);
  };
  uint8_t source[20], destination[20];
  nat_hash(transport_.local_address(), transport_.local_ike_port(), source);
  if (force_encap_ && !env_.random->fill(ByteView(source))) ok = false;
  nat_hash(env_.server_address, transport_.server_ike_port(), destination);
  ok &= build_notify(&body_, 0, {}, kNotifyNatDetectionSourceIp, ConstByteView(source)) && chain.add(kPayloadNotify, body_.view());
  ok &= build_notify(&body_, 0, {}, kNotifyNatDetectionDestinationIp, ConstByteView(destination)) && chain.add(kPayloadNotify, body_.view());
  if (fragmentation_) ok &= build_notify(&body_, 0, {}, kNotifyFragmentationSupported, {}) && chain.add(kPayloadNotify, body_.view());
  // RFC 9370 2.2.1: additional key exchanges need IKE_INTERMEDIATE (RFC 9242 3.1), which this end asks for only then.
  bool addke_offered = false;
  for (uint32_t k = 0; k < ike_proposals_.count; ++k) addke_offered |= ike_proposals_.items[k].addke.any();
  if (addke_offered) ok &= build_notify(&body_, 0, {}, kNotifyIntermediateExchangeSupported, {}) && chain.add(kPayloadNotify, body_.view());
  // (RFC 7427 4; 5: Identity, which Ed25519 signatures use, RFC 8420.)
  const uint8_t hashes[8] = {0, kHashSha256, 0, kHashSha384, 0, kHashSha512, 0, kHashIdentity};
  ok &= build_notify(&body_, 0, {}, kNotifySignatureHashAlgorithms, ConstByteView(hashes)) && chain.add(kPayloadNotify, body_.view());
  if (!redirected_from_.is_unspecified()) {
    // REDIRECTED_FROM: the gateway that sent this end here (it also says that this end supports redirects, RFC 5685 3).
    uint8_t from[2 + 16] = {redirected_from_.v6 ? kGatewayIpv6 : kGatewayIpv4, static_cast<uint8_t>(redirected_from_.v6 ? 16 : 4)};
    ByteView(from).subview(2, from[1]).copy_from(redirected_from_.v6 ? ConstByteView(redirected_from_.ipv6.bytes) : ConstByteView(redirected_from_.ipv4.octets));
    ok &= build_notify(&body_, 0, {}, kNotifyRedirectedFrom, ConstByteView(from, 2u + from[1])) && chain.add(kPayloadNotify, body_.view());
  } else if (redirect_wanted_) {
    ok &= build_notify(&body_, 0, {}, kNotifyRedirectSupported, {}) && chain.add(kPayloadNotify, body_.view());
  }
  if (!ok) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  Header h;
  h.spi_i = spi_i_;
  h.next_payload = chain.first();
  h.exchange = kExchangeSaInit;
  h.flags = kFlagInitiator;
  h.message_id = 0;
  h.length = static_cast<uint32_t>(kHeaderBytes + build_.size());
  uint8_t header[kHeaderBytes];
  write_header(h, header);
  message1_.clear();
  pending_.datagrams.clear();
  if (!message1_.append(ConstByteView(header)) || !message1_.append(build_.view()) || !pending_.datagrams.add(message1_.view())) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  pending_.purpose = Purpose::SaInit;
  pending_.sa = nullptr;
  pending_.message_id = 0;
  pending_.tries = 0;
  pending_.first_ms = env_.transport->now_ms();
  pending_.next_ms = pending_.first_ms + retransmit_ms_;
  send_datagrams(pending_.datagrams);
  return true;
}

void Ikev2Tunnel::handle_sa_init_response(ConstByteView message, const Header& h) {
  Payloads p;
  if (!parse_chain(h.next_payload, message.subview(kHeaderBytes), &p)) return;   // (unauthenticated: a forgery is ignored, not believed)
  // Errors and retries first.
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) return;
    if (n.type == kNotifyRedirect && redirect_wanted_) {
      // RFC 5685 3: only an answer that carries this end's nonce back counts; anything else is silently dropped.
      Gateway g;
      if (!parse_gateway(n.data, &g) || g.nonce.size() != kNonceBytes || !crypto::equal_constant_time(g.nonce.data(), ni_, kNonceBytes)) return;
      follow_redirect(g);
      return;
    }
    if (n.type == kNotifyCookie) {
      if (++cookie_retries_ > 3 || n.data.empty() || n.data.size() > 64) {
        fail(TunnelError::Protocol, "the server keeps asking for a cookie");
        return;
      }
      cookie_.clear();
      if (!cookie_.append(n.data)) return;
      log("IKEv2: the server asked for a cookie; trying again");
      (void)send_sa_init();
      return;
    }
    if (n.type == kNotifyInvalidKePayload) {
      if (n.data.size() != 2) return;
      const DhGroup wanted = static_cast<DhGroup>(get16(n.data.data()));
      bool offered = false;
      for (uint32_t k = 0; k < sa_init_proposals_.count; ++k)
        for (uint32_t g = 0; g < sa_init_proposals_.items[k].group_count; ++g) offered |= sa_init_proposals_.items[k].groups[g] == wanted;
      if (!offered || wanted == group_ || ++ke_retries_ > 2) {
        fail(TunnelError::Unsupported, "the server wants a Diffie-Hellman group that was not offered");
        return;
      }
      Line l;
      l << "IKEv2: the server prefers " << dh_name(wanted) << "; trying again";
      log(l.view());
      group_ = wanted;
      (void)send_sa_init();
      return;
    }
    if (notify_is_error(n.type)) {
      Line l;
      l << "the server refused the IKE SA: " << notify_name(n.type);
      fail(n.type == kNotifyNoProposalChosen ? TunnelError::Unsupported : TunnelError::Protocol, l.view());
      return;
    }
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* ke = p.find(kPayloadKe);
  const Payload* nonce = p.find(kPayloadNonce);
  if (!sa || !ke || !nonce || h.spi_r == 0) {
    fail(TunnelError::Protocol, "the server's IKE_SA_INIT answer lacks SA, KE or nonce");
    return;
  }
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!parse_sa(sa->body, &in) || !accept_chosen(in, kProtocolIke, sa_init_proposals_, true, &suite, spi, &spi_bytes, true) || suite.group != group_) {
    fail(TunnelError::Protocol, "the server chose an IKE proposal that was not offered");
    return;
  }
  if (ke->body.size() < 4 || get16(ke->body.data()) != static_cast<uint32_t>(group_) || nonce->body.size() < 16 || nonce->body.size() > 256) {
    fail(TunnelError::Protocol, "the server's key exchange or nonce is malformed");
    return;
  }
  uint8_t shared[kMaxDhSharedBytes];
  const uint32_t shared_bytes = dh_.shared_bytes();
  // (ML-KEM: FIPS 203 7.3's ciphertext check, its length, comes first; a bad one ends the attempt, draft-ietf-ipsecme-ikev2-mlkem 2.2)
  if (!dh_.complete(ke->body.subview(4), ByteView(shared))) {
    fail(TunnelError::Protocol, "the server's Diffie-Hellman value is invalid");
    return;
  }
  dh_.wipe();
  nr_bytes_ = static_cast<uint32_t>(nonce->body.size());
  ByteView(nr_).first(nr_bytes_).copy_from(nonce->body);
  // NAT detection, now that SPIr is known.
  bool saw_source = false, saw_destination = false, source_ok = false, destination_ok = false, server_intermediate = false;
  server_fragmentation_ = false;
  server_childless_ = childless_ = false;
  server_hashes_ = 0;
  uint8_t hash_input[8 + 8 + 16 + 2];
  auto nat_hash = [&](const IpAddress& a, uint16_t port, uint8_t (&out)[20]) {
    put64(hash_input, spi_i_);
    put64(hash_input + 8, h.spi_r);
    const uint32_t alen = a.v6 ? 16 : 4;
    ByteView(hash_input).subview(16, alen).copy_from(a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets));
    put16(hash_input + 16 + alen, port);
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(hash_input, 18 + alen), out);
  };
  uint8_t expect_source[20], expect_destination[20];
  nat_hash(env_.server_address, transport_.server_ike_port(), expect_source);
  nat_hash(transport_.local_address(), transport_.local_ike_port(), expect_destination);
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyNatDetectionSourceIp) {
      saw_source = true;
      source_ok |= n.data.size() == 20 && n.data.equals(ConstByteView(expect_source));
    } else if (n.type == kNotifyNatDetectionDestinationIp) {
      saw_destination = true;
      destination_ok |= n.data.size() == 20 && n.data.equals(ConstByteView(expect_destination));
    } else if (n.type == kNotifyFragmentationSupported) {
      server_fragmentation_ = fragmentation_;
    } else if (n.type == kNotifyIntermediateExchangeSupported) {
      server_intermediate = true;
    } else if (n.type == kNotifyChildlessIkev2Supported) {
      server_childless_ = true;
    } else if (n.type == kNotifySignatureHashAlgorithms) {
      for (uint64_t k = 0; k + 1 < n.data.size(); k += 2) server_hashes_ |= hash_bit(static_cast<uint16_t>(get16(n.data.data() + k)));
    }
  }
  // RFC 6023 2: a childless IKE_AUTH only to a server that announced it.
  if (childless_mode_ == Childless::Force && !server_childless_) [[unlikely]] {
    fail(TunnelError::Unsupported, "the server does not do childless IKEv2 (RFC 6023), which the profile requires");
    return;
  }
  childless_ = server_childless_ && (childless_mode_ == Childless::Prefer || childless_mode_ == Childless::Force ||
                                     (childless_mode_ == Childless::Auto && pfs_));
  // RFC 9370 2.2.1: additional key exchanges only with IKE_INTERMEDIATE agreed.
  if (suite.has_addke() && !server_intermediate) {
    fail(TunnelError::Protocol, "the server chose additional key exchanges without agreeing to IKE_INTERMEDIATE");
    return;
  }
  const bool nat_t = saw_source && saw_destination;
  local_nat_ = nat_t && !destination_ok;
  const bool remote_nat = nat_t && !source_ok;
  if (!transport_.tcp() && (force_encap_ || !transport_.raw_esp()) && !nat_t) {
    fail(TunnelError::Unsupported, "ESP must be UDP-encapsulated here, but the server does not do NAT traversal");
    return;
  }
  // Keys (RFC 7296 2.14).
  UniquePointer<IkeSa> sa_new = UniquePointer<IkeSa>::make(alloc_, alloc_);
  if (!sa_new) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  sa_new->spi_i = spi_i_;
  sa_new->spi_r = h.spi_r;
  sa_new->initiator = true;
  sa_new->suite = suite;
  uint8_t nonces[kNonceBytes + 256];
  ByteView(nonces).first(kNonceBytes).copy_from(ConstByteView(ni_));
  ByteView(nonces).subview(kNonceBytes, nr_bytes_).copy_from(ConstByteView(nr_, nr_bytes_));
  const bool derived = derive_ike(*sa_new, suite.prf, ConstByteView(nonces, kNonceBytes + nr_bytes_), ConstByteView(shared, shared_bytes), {}, {},
                                  ConstByteView(ni_), ConstByteView(nr_, nr_bytes_));
  wipe_bytes(ByteView(shared));
  if (!derived) {
    fail(TunnelError::Internal, "the IKE keys could not be made");
    return;
  }
  ike_ = util::move(sa_new);
  ike_->next_request_id = 1;
  message2_.clear();
  if (!message2_.append(message)) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  pending_.purpose = Purpose::None;
  if (nat_t && (local_nat_ || remote_nat || force_encap_ || !transport_.raw_esp())) transport_.switch_to_nat_t();
  // MOBIKE (RFC 4555 3.3): with NAT traversal on both sides, IKE moves to the NAT-T port even without a NAT, so that one that appears
  // later is already passed. ESP stays as NAT detection says.
  else if (nat_t && mobike_wanted_) transport_.move_ike_to_nat_port();
  Line l;
  l << "IKEv2: IKE SA proposal " << encryption_name(suite.encryption, suite.key_bits);
  if (!is_aead(suite.encryption)) l << "/" << integrity_name(suite.integrity);
  l << ", " << prf_name(suite.prf) << ", " << dh_name(suite.group);
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
    if (suite.addke[x] != ikev2_id::kKeNone) l << " + " << ke_method_name(suite.addke[x]);
  if (transport_.tcp()) {
    l << (local_nat_ ? "; behind a NAT" : remote_nat ? "; the server is behind a NAT" : "") << "; over TCP port ";
    l.num(tcp_port_);
  } else if (transport_.encapsulated()) {
    l << (local_nat_ ? "; behind a NAT" : remote_nat ? "; the server is behind a NAT" : "; UDP encapsulation forced") << ", NAT-T port ";
    l.num(nat_port_);
  }
  log(l.view());
  addke_next_ = int_auth_count_ = 0;
  (void)start_additional_ke();
}

// ---------------------------------------------------------------- IKE_INTERMEDIATE (RFC 9242) with additional key exchanges (RFC 9370)

// The next additional key exchange the server chose, in the order of their transform types (RFC 9370 2.2.2), in an IKE_INTERMEDIATE
// exchange: HDR, SK {KEi(n)}. Once they are all done (or there were none), IKE_AUTH, whose message ID follows theirs (RFC 9242 3.2).
bool Ikev2Tunnel::start_additional_ke() {
  IkeSa& sa = *ike_;
  while (addke_next_ < kMaxAdditionalKe && sa.suite.addke[addke_next_] == ikev2_id::kKeNone) ++addke_next_;
  if (addke_next_ >= kMaxAdditionalKe) {
    addke_ = UniquePointer<KeyExchange>();
    sa.int_auth_bytes = 0;
    if (int_auth_count_) {
      // IntAuth = IntAuth_iN | IntAuth_rN | IKE_AUTH_MID (RFC 9242 3.3.2).
      ByteView(sa.int_auth).first(sa.prf_bytes).copy_from(ConstByteView(int_auth_i_, sa.prf_bytes));
      ByteView(sa.int_auth).subview(sa.prf_bytes, sa.prf_bytes).copy_from(ConstByteView(int_auth_r_, sa.prf_bytes));
      put32(sa.int_auth + 2 * sa.prf_bytes, sa.next_request_id);
      sa.int_auth_bytes = 2 * sa.prf_bytes + 4;
    }
    return send_auth();
  }
  if (!addke_) addke_ = UniquePointer<KeyExchange>::make(alloc_);
  if (!addke_ || !addke_->generate(sa.suite.addke[addke_next_], *env_.random)) [[unlikely]] {
    fail(TunnelError::Internal, "no key for the additional key exchange");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, addke_->method());
  if (!chain.add2(kPayloadKe, ConstByteView(ke_head), addke_->public_value())) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  // IntAuth_i(n) = prf(SK_pi(n), IntAuth_i(n-1) | A | P) with the keys that protect this exchange (RFC 9242 3.3.1).
  Header h;
  h.spi_i = sa.spi_i;
  h.spi_r = sa.spi_r;
  h.exchange = kExchangeIntermediate;
  h.flags = sa.flags();
  h.message_id = sa.next_request_id;
  uint8_t header[kHeaderBytes];
  write_header(h, header);
  uint8_t next[crypto::kMaxHashSize];
  if (!intermediate_auth(sa.suite.prf, ConstByteView(sa.sk_pi, sa.prf_bytes), int_auth_count_ ? ConstByteView(int_auth_i_, sa.prf_bytes) : ConstByteView(),
                         ConstByteView(header), 0, chain.first(), build_.view(), next)) [[unlikely]] {
    fail(TunnelError::Internal, "an IKE_INTERMEDIATE message could not be made");
    return false;
  }
  ByteView(int_auth_i_).first(sa.prf_bytes).copy_from(ConstByteView(next, sa.prf_bytes));
  return send_request(sa, Purpose::Intermediate, kExchangeIntermediate, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_intermediate_response(const Payloads& p) {
  IkeSa& sa = *ike_;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    Line l;
    l << "the server refused the additional key exchange: " << notify_name(n.type);
    fail(TunnelError::Protocol, l.view());
    return;
  }
  // RFC 9370 2.2.2: exactly one KE, of the method negotiated for this exchange.
  const Payload* ke = p.find(kPayloadKe);
  if (!addke_ || !ke || p.count_of(kPayloadKe) != 1 || ke->body.size() < 4 || get16(ke->body.data()) != addke_->method() ||
      ke->body.size() - 4 != addke_->peer_bytes()) [[unlikely]] {
    fail(TunnelError::Protocol, "the server's additional key exchange is malformed");
    return;
  }
  // IntAuth_r(n) with the keys that protected this exchange, before they change.
  uint8_t next[crypto::kMaxHashSize];
  if (!intermediate_auth(sa.suite.prf, ConstByteView(sa.sk_pr, sa.prf_bytes), int_auth_count_ ? ConstByteView(int_auth_r_, sa.prf_bytes) : ConstByteView(),
                         ConstByteView(received_header_), received_sk_flags_, received_first_, received_plain_, next)) [[unlikely]] {
    fail(TunnelError::Protocol, "the server's IKE_INTERMEDIATE answer is too large");
    return;
  }
  ByteView(int_auth_r_).first(sa.prf_bytes).copy_from(ConstByteView(next, sa.prf_bytes));
  ++int_auth_count_;
  uint8_t shared[KeyExchange::kMaxSharedBytes];
  const uint32_t shared_bytes = addke_->shared_bytes();
  const bool agreed = addke_->complete(ke->body.subview(4), ByteView(shared));
  const uint16_t method = addke_->method();
  addke_->wipe();
  if (!agreed) [[unlikely]] {
    wipe_bytes(ByteView(shared));
    fail(TunnelError::Protocol, "the server's additional key exchange value is invalid");
    return;
  }
  // SKEYSEED(n) = prf(SK_d(n-1), SK(n) | Ni | Nr); then every SK_* from prf+(SKEYSEED(n), Ni | Nr | SPIi | SPIr) (RFC 9370 2.2.2).
  uint8_t sk_d[64];
  ByteView(sk_d).first(sa.prf_bytes).copy_from(ConstByteView(sa.sk_d, sa.prf_bytes));
  const bool derived = derive_ike(sa, sa.suite.prf, ConstByteView(sk_d, sa.prf_bytes), ConstByteView(shared, shared_bytes), ConstByteView(ni_),
                                  ConstByteView(nr_, nr_bytes_), ConstByteView(ni_), ConstByteView(nr_, nr_bytes_));
  wipe_bytes(ByteView(shared));
  wipe_bytes(ByteView(sk_d));
  if (!derived) [[unlikely]] {
    fail(TunnelError::Internal, "the IKE keys could not be made");
    return;
  }
  Line l;
  l << "IKEv2: additional key exchange ";
  l.num(addke_next_ + 1);
  l << " (" << ke_method_name(method) << ") done; new IKE keys";
  log(l.view());
  ++addke_next_;
  (void)start_additional_ke();
}

// ---------------------------------------------------------------- IKE_AUTH

bool Ikev2Tunnel::derive_ike(IkeSa& sa, Prf skeyseed_prf, ConstByteView skeyseed_key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView ni,
                             ConstByteView nr) {
  const Suite& s = sa.suite;
  uint8_t skeyseed[crypto::kMaxHashSize];
  prf_parts(skeyseed_prf, skeyseed_key, a, b, c, {}, skeyseed);
  const uint32_t prf_len = prf_bytes(s.prf), integ = is_aead(s.encryption) ? 0 : integrity_key_bytes(s.integrity),
                 encr = encryption_key_bytes(s.encryption, s.key_bits);
  const uint64_t total = 3ull * prf_len + 2ull * integ + 2ull * encr;
  uint8_t keymat[3 * 64 + 2 * 64 + 2 * 36];
  uint8_t seed[256 + 256 + 16];
  if (ni.size() + nr.size() + 16 > sizeof seed || total > sizeof keymat) [[unlikely]] return false;
  ByteView sv(seed);
  sv.first(ni.size()).copy_from(ni);
  sv.subview(ni.size(), nr.size()).copy_from(nr);
  put64(seed + ni.size() + nr.size(), sa.spi_i);
  put64(seed + ni.size() + nr.size() + 8, sa.spi_r);
  const bool ok = prf_plus(s.prf, ConstByteView(skeyseed, prf_bytes(skeyseed_prf)), ConstByteView(seed, ni.size() + nr.size() + 16), ByteView(keymat).first(total));
  wipe_bytes(ByteView(skeyseed));
  if (!ok) [[unlikely]] return false;
  uint64_t at = 0;
  auto next = [&](uint32_t n) {
    ConstByteView v(keymat + at, n);
    at += n;
    return v;
  };
  sa.prf_bytes = prf_len;
  ByteView(sa.sk_d).first(prf_len).copy_from(next(prf_len));
  const ConstByteView ai = next(integ), ar = next(integ), ei = next(encr), er = next(encr);
  ByteView(sa.sk_pi).first(prf_len).copy_from(next(prf_len));
  ByteView(sa.sk_pr).first(prf_len).copy_from(next(prf_len));
  bool keyed = sa.out.cipher.set_key(s.encryption, s.key_bits, sa.initiator ? ei : er) && sa.in.cipher.set_key(s.encryption, s.key_bits, sa.initiator ? er : ei);
  if (integ) keyed = keyed && sa.out.mac.set_key(s.integrity, sa.initiator ? ai : ar) && sa.in.mac.set_key(s.integrity, sa.initiator ? ar : ai);
  wipe_bytes(ByteView(keymat));
  return keyed;
}

// RFC 7296 2.15: the octets an AUTH payload signs. This end's (`ours`): its first message, the server's nonce, prf(SK_pi, IDi'); the
// server's: its first message, our nonce, prf(SK_pr, IDr').
bool Ikev2Tunnel::auth_octets(const IkeSa& sa, bool ours, ConstByteView id_body, ByteBuffer* out) {
  out->clear();
  uint8_t mac[crypto::kMaxHashSize];
  prf(sa.suite.prf, ConstByteView(ours ? sa.sk_pi : sa.sk_pr, sa.prf_bytes), id_body, mac);
  const bool ok = out->append(ours ? message1_.view() : message2_.view()) && out->append(ours ? ConstByteView(nr_, nr_bytes_) : ConstByteView(ni_)) &&
                  out->append(ConstByteView(mac, sa.prf_bytes)) && out->append(ConstByteView(sa.int_auth, sa.int_auth_bytes));   // (RFC 9242 3.3.2)
  return ok;
}

bool Ikev2Tunnel::psk_auth(ConstByteView key, ConstByteView octets, uint8_t* out) {
  static constexpr char kKeyPad[] = "Key Pad for IKEv2";
  uint8_t inner[crypto::kMaxHashSize];
  prf(ike_->suite.prf, key, ConstByteView(reinterpret_cast<const uint8_t*>(kKeyPad), sizeof kKeyPad - 1), inner);
  prf(ike_->suite.prf, ConstByteView(inner, ike_->prf_bytes), octets, out);
  wipe_bytes(ByteView(inner));
  return true;
}

bool Ikev2Tunnel::send_auth() {
  IkeSa& sa = *ike_;
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = true;
  // IDi
  uint8_t idi[4 + Identity::kMaxBytes] = {local_id_.type, 0, 0, 0};
  ByteView(idi).subview(4, local_id_.length).copy_from(local_id_.view());
  const ConstByteView idi_body(idi, 4 + local_id_.length);
  ok &= chain.add(kPayloadIdi, idi_body);
  if (auth_ == AuthMethod::Certificate)
    for (uint32_t i = 0; i < local_certs_.count(); ++i) {
      const uint8_t encoding = kCertX509Signature;
      ok &= chain.add2(kPayloadCert, ConstByteView(&encoding, 1), local_certs_.at(i));
    }
  if (auth_ != AuthMethod::Psk) {
    // CERTREQ: the profile's CAs by the SHA-1 of their public keys; empty (any) without one.
    body_.clear();
    ok &= body_.put8(kCertX509Signature);
    CertificateSet cas(alloc_);
    (void)cas.add_pem(ca_pem_);
    for (uint32_t i = 0; i < cas.count(); ++i) {
      uint8_t hash[20];
      if (certificate_spki_sha1(cas.at(i), hash)) ok &= body_.append(ConstByteView(hash));
    }
    ok &= chain.add(kPayloadCertReq, body_.view());
  }
  ok &= build_notify(&body_, 0, {}, kNotifyInitialContact, {}) && chain.add(kPayloadNotify, body_.view());
  if (mobike_wanted_) ok &= build_notify(&body_, 0, {}, kNotifyMobikeSupported, {}) && chain.add(kPayloadNotify, body_.view());
  if (!remote_id_.empty()) {
    uint8_t idr[4 + Identity::kMaxBytes] = {remote_id_.type, 0, 0, 0};
    ByteView(idr).subview(4, remote_id_.length).copy_from(remote_id_.view());
    ok &= chain.add(kPayloadIdr, ConstByteView(idr, 4 + remote_id_.length));
  }
  if (!is_eap(auth_)) {
    if (!auth_octets(sa, true, idi_body, &body2_)) ok = false;
    body_.clear();
    if (auth_ == AuthMethod::Psk) {
      uint8_t value[crypto::kMaxHashSize];
      psk_auth(psk_.view(), body2_.view(), value);
      const uint8_t head[4] = {kAuthPsk, 0, 0, 0};
      ok &= body_.append(ConstByteView(head)) && body_.append(ConstByteView(value, sa.prf_bytes));
    } else {
      uint8_t method = 0;
      SignatureScheme used = SignatureScheme::None;
      ByteBuffer signature(alloc_);
      if (!sign_ikev2_auth(key_, server_hashes_, rsa_pss_, body2_.view(), *env_.random, &method, &signature, &used)) {
        fail(TunnelError::Configuration, "the AUTH payload could not be signed with the private key");
        return false;
      }
      const uint8_t head[4] = {method, 0, 0, 0};
      ok &= body_.append(ConstByteView(head)) && body_.append(signature.view());
      Line l;
      l << "IKEv2: signing with " << signature_scheme_name(used);
      log(l.view());
    }
    ok &= chain.add(kPayloadAuth, body_.view());
  }
  // CP request: the attributes are empty to ask for them.
  body_.clear();
  const uint8_t cp_head[4] = {kCfgRequest, 0, 0, 0};
  ok &= body_.append(ConstByteView(cp_head));
  auto attribute = [&](uint16_t type) {
    uint8_t a[4];
    put16(a, type);
    put16(a + 2, 0);
    ok &= body_.append(ConstByteView(a));
  };
  attribute(kCfgInternalIp4Address);
  attribute(kCfgInternalIp4Dns);
  if (request_ipv6_) {
    attribute(kCfgInternalIp6Address);
    attribute(kCfgInternalIp6Dns);
  }
  attribute(kCfgInternalDnsDomain);
  ok &= chain.add(kPayloadCp, body_.view());
  // SAi2 (no groups: the IKE_SA_INIT exchange made the keys), TSi, TSr; none of them (nor IPCOMP_SUPPORTED) in a childless IKE_AUTH
  // (RFC 6023 2), whose ESP SA follows in a CREATE_CHILD_SA.
  if (!childless_) {
    initial_child_spi_ = new_spi32();
    uint8_t spi[4];
    put32(spi, initial_child_spi_);
    if (ipcomp_wanted_) {
      initial_child_cpi_ = new_cpi();
      ok &= initial_child_cpi_ && offer_ipcomp(chain, initial_child_cpi_);
    }
    ok &= build_sa(&body_, kProtocolEsp, esp_proposals_, ConstByteView(spi), false) && chain.add(kPayloadSa, body_.view());
    const bool v6 = request_ipv6_ || env_.server_address.v6;
    const TrafficSelectors all = all_traffic(true, v6);
    ok &= build_ts(&body_, all) && chain.add(kPayloadTsi, body_.view()) && chain.add(kPayloadTsr, body_.view());
  }
  if (!ok) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(sa, Purpose::Auth, kExchangeAuth, chain.first(), build_.view());
}

bool Ikev2Tunnel::check_server(const Payloads& p, bool msk_auth) {
  const Payload* idr = p.find(kPayloadIdr);
  const Payload* auth = p.find(kPayloadAuth);
  if (!idr || !auth || idr->body.size() < 4 || auth->body.size() < 5) {
    fail(TunnelError::Protocol, "the server's IKE_AUTH answer lacks its identity or AUTH");
    return false;
  }
  const uint8_t id_type = idr->body[0];
  const ConstByteView id_data = idr->body.subview(4);
  if (idr->body.size() > sizeof server_idr_) {
    fail(TunnelError::Protocol, "the server's identity is too long");
    return false;
  }
  server_idr_bytes_ = static_cast<uint32_t>(idr->body.size());
  ByteView(server_idr_).first(server_idr_bytes_).copy_from(idr->body);
  if (!remote_id_.empty() && !identity_matches(remote_id_, id_type, id_data)) {
    char shown[160];
    format_identity(id_type, id_data, ArrayView<char>(shown, sizeof shown));
    Line l;
    l << "the server's identity is " << StringView(shown) << ", not the one configured";
    fail(TunnelError::ServerIdentity, l.view());
    return false;
  }
  if (!auth_octets(*ike_, false, idr->body, &body2_)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  const uint8_t method = auth->body[0];
  const ConstByteView data = auth->body.subview(4);
  if (method == kAuthPsk) {
    // A shared key: the MSK after EAP, else the pre-shared key (accepted only when this end uses one too).
    uint8_t expected[crypto::kMaxHashSize];
    if (msk_auth) psk_auth(ConstByteView(msk_), body2_.view(), expected);
    else if (auth_ == AuthMethod::Psk) psk_auth(psk_.view(), body2_.view(), expected);
    else {
      fail(TunnelError::ServerIdentity, "the server authenticated with a pre-shared key, which this profile does not have");
      return false;
    }
    if (data.size() != ike_->prf_bytes || !crypto::equal_constant_time(expected, data.data(), ike_->prf_bytes)) {
      fail(msk_auth ? TunnelError::Authentication : TunnelError::ServerIdentity,
           msk_auth ? "the server's AUTH after EAP is wrong" : "the server's AUTH is wrong (a different pre-shared key?)");
      return false;
    }
    log(msk_auth ? "IKEv2: the server proved the EAP keys" : "IKEv2: the server proved the pre-shared key");
    return true;
  }
  if (msk_auth) {
    fail(TunnelError::Protocol, "the server's final AUTH is not made with the EAP keys");
    return false;
  }
  // A signature: the chain first.
  server_certs_.clear();
  for (uint32_t i = 0; i < p.count; ++i) {
    const Payload& c = p.items[i];
    if (c.type != kPayloadCert || c.body.size() < 2) continue;
    if (c.body[0] != kCertX509Signature) continue;   // (hash-and-URL and the rest are not fetched)
    if (!server_certs_.add(c.body.subview(1))) break;
  }
  Line key;
  key << "ikev2:" << env_.server_name;
  const char* why = "";
  const TunnelError e = check_server_chain(env_, ca_pem_, server_certs_, server_name_, key.view(), &server_leaf_, &why);
  if (e != TunnelError::None) {
    Line l;
    l << "the server's certificate was refused: " << why;
    fail(e, l.view());
    return false;
  }
  if (id_type == kIdDerAsn1Dn && remote_id_.empty()) {
    // (An ID that is a DN must be the certificate's subject: the certificate is what vouches for it.)
    Identity subject;
    if (!subject.set(kIdDerAsn1Dn, server_leaf_.subject) || !identity_matches(subject, id_type, id_data)) {
      fail(TunnelError::ServerIdentity, "the server's identity is not its certificate's subject");
      return false;
    }
  }
  SignatureScheme used = SignatureScheme::None;
  if (!verify_ikev2_auth(server_leaf_, method, data, body2_.view(), &used, &why)) {
    fail(TunnelError::ServerIdentity, why);
    return false;
  }
  Line l;
  l << "IKEv2: the server signed with " << signature_scheme_name(used);
  log(l.view());
  return true;
}

void Ikev2Tunnel::handle_auth_response(const Payloads& p) {
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyAuthenticationFailed) {
      fail(TunnelError::Authentication, "the server refused the authentication (AUTHENTICATION_FAILED)");
      return;
    }
    if (notify_is_error(n.type) && !(n.type == kNotifyTsUnacceptable || n.type == kNotifyNoProposalChosen || n.type == kNotifySinglePairRequired ||
                                     n.type == kNotifyInternalAddressFailure || n.type == kNotifyFailedCpRequired)) {
      Line l;
      l << "the server refused IKE_AUTH: " << notify_name(n.type);
      fail(TunnelError::Protocol, l.view());
      return;
    }
    if (n.type == kNotifyAuthLifetime && n.data.size() == 4) {
      const uint64_t seconds = get32(n.data.data());
      reauth_at_ms_ = env_.transport->now_ms() + (seconds > 60 ? seconds - 30 : seconds) * 1000;
    }
  }
  note_mobike(p);
  const Payload* eap = p.find(kPayloadEap);
  if (is_eap(auth_)) {
    if (!server_authenticated_) {
      if (!check_server(p, false)) return;
      server_authenticated_ = true;
      // (RFC 5685 6: with EAP a redirect comes in the first IKE_AUTH answer, which creates no IKE SA yet, or in the last one; not between)
      if (redirect_in(p, false)) return;
    }
    if (!eap) {
      fail(TunnelError::Protocol, "the server did not start EAP");
      return;
    }
    (void)handle_eap(eap->body);
    return;
  }
  if (eap) {
    fail(TunnelError::Protocol, "the server wants EAP, but this profile authenticates with a key");
    return;
  }
  if (!check_server(p, false)) return;
  if (redirect_in(p, true)) return;
  (void)complete_child(p);
}

bool Ikev2Tunnel::send_eap_response(uint8_t identifier, uint8_t type, ConstByteView data) {
  body_.clear();
  if (data.size() > 0xFFFF - 5) [[unlikely]] return false;
  uint8_t h[5] = {kEapResponse, identifier, 0, 0, type};
  put16(h + 2, static_cast<uint32_t>(5 + data.size()));
  build_.clear();
  ChainBuilder chain(build_);
  if (!body_.append(ConstByteView(h)) || !body_.append(data) || !chain.add(kPayloadEap, body_.view())) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(*ike_, Purpose::Auth, kExchangeAuth, chain.first(), build_.view());
}

bool Ikev2Tunnel::handle_eap(ConstByteView eap) {
  ByteReader in(eap);
  const uint8_t code = in.u8(), identifier = in.u8();
  const uint16_t length = in.be16();
  if (!in.ok() || length != eap.size()) [[unlikely]] {
    fail(TunnelError::Protocol, "a malformed EAP message");
    return false;
  }
  if (code == kEapSuccess) {
    if (eap_over_tls(auth_)) {
      if (!eap_tls_succeeded()) return false;
      return send_auth_final();
    }
    if (auth_ == AuthMethod::EapGtc || auth_ == AuthMethod::EapMd5) {
      // No keys (RFC 7296 2.16): the last AUTH payloads are made with SK_pi and SK_pr; the server proved itself with its certificate.
      if (!method_done_) [[unlikely]] {
        fail(TunnelError::Protocol, "EAP succeeded before the method ran");
        return false;
      }
      have_msk_ = false;
      Line l;
      l << "IKEv2: " << auth_name(auth_, inner_) << " succeeded (no EAP keys: AUTH uses the IKE keys)";
      log(l.view());
      return send_auth_final();
    }
    if (!mschap_answered_ || !mschap_done_) [[unlikely]] {
      fail(TunnelError::Protocol, "EAP succeeded before MS-CHAPv2 finished");
      return false;
    }
    if (!mschapv2::eap_msk(StringView(password_.view()), nt_response_, msk_)) [[unlikely]] {
      fail(TunnelError::Internal, "the EAP keys could not be made");
      return false;
    }
    have_msk_ = true;
    log("IKEv2: EAP-MSCHAPv2 succeeded");
    return send_auth_final();
  }
  if (code == kEapFailure) {
    // (A TLS session the server ends with a failure is not resumed.)
    if (eap_over_tls(auth_) && eap_tls_) {
      // (RFC 9190 5.7: a session that ended in failure is not resumed again: TlsPeer forgets it.)
      const bool resumed = eap_tls_->resumed();
      eap_tls_->failure();
      if (resumed && auth_ == AuthMethod::EapTls) fail(TunnelError::Authentication, "the server refused the resumed EAP-TLS session (EAP failure)");
      else fail(eap_tls_->error(), eap_tls_->error_text());
    } else if (auth_ == AuthMethod::EapTls) {
      fail(TunnelError::Authentication, "the EAP-TLS server ended the sign-in (EAP failure)");
    } else {
      Line l;
      l << "the server refused the user name or password (" << auth_name(auth_, inner_) << ": EAP failure)";
      fail(TunnelError::Authentication, l.view());
    }
    return false;
  }
  if (code != kEapRequest) [[unlikely]] {
    fail(TunnelError::Protocol, "an unexpected EAP message");
    return false;
  }
  const uint8_t type = in.u8();
  if (!in.ok()) [[unlikely]] {
    fail(TunnelError::Protocol, "a malformed EAP request");
    return false;
  }
  const uint8_t wanted = eap_type_of(auth_);
  if (type == kEapTypeIdentity) {
    eap_started_ = true;
    // PEAP and EAP-TTLS: the outer identity (often "anonymous@realm"); the real one goes inside the tunnel.
    const ConstByteView id = (auth_ == AuthMethod::EapPeap || auth_ == AuthMethod::EapTtls) && !outer_identity_.empty() ? outer_identity_.bytes()
                                                                                                                       : eap_identity_.view().bytes();
    if (id.size() >= 1000) [[unlikely]] {
      fail(TunnelError::Configuration, "the EAP identity is too long");
      return false;
    }
    return send_eap_response(identifier, kEapTypeIdentity, id);
  }
  if (type == eap::kTypeNotification) {
    // RFC 3748 5.2: shown (logged), and answered with an empty Notification.
    const ConstByteView text = in.rest();
    Line l;
    l << "IKEv2: the EAP server says: " << StringView(text.first(text.size() < 200 ? text.size() : 200));
    log(l.view());
    return send_eap_response(identifier, eap::kTypeNotification, ConstByteView());
  }
  if (type == wanted) {
    eap_started_ = true;
    if (eap_over_tls(auth_)) return handle_eap_tls(in.rest(), identifier);
    if (auth_ == AuthMethod::EapGtc) {
      ByteBuffer answer(alloc_);
      if (!gtc_answer(in.rest(), &answer)) return false;
      const bool sent = send_eap_response(identifier, eap::kTypeGtc, answer.view().subview(1));
      wipe_bytes(answer.writable_view());
      return sent;
    }
    if (auth_ == AuthMethod::EapMd5) return handle_eap_md5(in.rest(), identifier);
    return handle_eap_mschapv2(in.rest(), identifier);
  }
  // Another method: ask for ours (Legacy Nak, RFC 3748 5.3.1). (EAP-MD5 is never offered unless the profile names it.)
  Line l;
  l << "IKEv2: the server offered EAP method ";
  l.num(type) << "; asking for " << auth_name(auth_, inner_);
  log(l.view());
  return send_eap_response(identifier, kEapTypeNak, ConstByteView(&wanted, 1));
}

bool Ikev2Tunnel::handle_eap_mschapv2(ConstByteView ms, uint8_t identifier) {
  ByteBuffer answer(alloc_);
  if (!mschap_step(ms, &answer)) return false;
  const bool sent = send_eap_response(identifier, answer.view()[0], answer.view().subview(1));
  wipe_bytes(answer.writable_view());
  return sent;
}

namespace {
void wipe_string(String& s) {
  for (uint64_t i = 0; i < s.size(); ++i) s.set(i, 0);
}
}  // namespace

// The server says the password has expired: the user types a new one twice (asked again if the two differ, three times at most).
bool Ikev2Tunnel::ask_new_password(String* out) {
  if (!env_.secrets) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    String first(alloc_), second(alloc_);
    Line prompt;
    prompt << "The password for " << user_.view() << (attempt ? " has expired, and the two passwords typed differed. New password:" : " has expired. New password:");
    const bool given = env_.secrets->ask("New VPN password", prompt.view(), true, &first) && !first.empty() &&
                       env_.secrets->ask("Confirm the new VPN password", "Type the new password again:", true, &second);
    const bool same = given && first.view().equals(second.view());
    const bool kept = same && out->assign(first.view());
    wipe_string(first);
    wipe_string(second);
    if (same) return kept;
    if (!given) return false;
    log("IKEv2: the two new passwords differ; asking again");
  }
  return false;
}

// One MS-CHAPv2 message (draft-kamath-pppext-eap-mschapv2 2, RFC 2759): `ms` is what follows the EAP type (op code, MS-CHAPv2 id,
// length, data); *out gets the answer's type data, the type (26) first. EAP-MSCHAPv2 and the MS-CHAPv2 inside PEAP both come here. An
// expired password (Failure with E=648 R=1) is answered with Change-Password (op code 7) and a new password the user types twice, which
// the server's Success then proves and the vault keeps. False if the sign-in failed (fail() called).
bool Ikev2Tunnel::mschap_step(ConstByteView ms, ByteBuffer* out) {
  ByteReader in(ms);
  const uint8_t opcode = in.u8(), ms_id = in.u8();
  const uint16_t ms_length = in.be16();
  if (!in.ok() || ms_length != ms.size()) [[unlikely]] {
    fail(TunnelError::Protocol, "a malformed MS-CHAPv2 message");
    return false;
  }
  out->clear();
  bool ok = true;
  if (opcode == 1) {   // Challenge
    const uint8_t value_size = in.u8();
    if (value_size != 16 || !in.read_into(ByteView(auth_challenge_))) [[unlikely]] {
      fail(TunnelError::Protocol, "a malformed MS-CHAPv2 challenge");
      return false;
    }
    if (!env_.random->fill(ByteView(peer_challenge_)) ||
        !mschapv2::generate_nt_response(auth_challenge_, peer_challenge_, user_.view(), StringView(password_.view()), nt_response_)) [[unlikely]] {
      fail(TunnelError::Internal, "the MS-CHAPv2 response could not be made");
      return false;
    }
    const ConstByteView name = user_.view().bytes();
    if (name.size() > 900) [[unlikely]] {
      fail(TunnelError::Configuration, "the user name is too long");
      return false;
    }
    const uint16_t length = static_cast<uint16_t>(4 + 1 + 49 + name.size());
    uint8_t head[5] = {kEapTypeMsChapV2, 2, ms_id, 0, 0};
    put16(head + 3, length);
    const uint8_t value_size_out = 49, reserved[8] = {}, flags = 0;
    ok = out->append(ConstByteView(head)) && out->put8(value_size_out) && out->append(ConstByteView(peer_challenge_)) && out->append(ConstByteView(reserved)) &&
         out->append(ConstByteView(nt_response_)) && out->put8(flags) && out->append(name);
    mschap_answered_ = true;
  } else if (opcode == 3) {   // Success: the server proves it knows the password
    const ConstByteView message = in.rest();
    if (!mschap_answered_ || message.size() < mschapv2::kAuthenticatorResponseChars ||
        !mschapv2::check_authenticator_response(StringView(password_.view()), nt_response_, peer_challenge_, auth_challenge_, user_.view(),
                                                StringView(message.first(mschapv2::kAuthenticatorResponseChars)))) [[unlikely]] {
      fail(TunnelError::ServerIdentity, "the server's MS-CHAPv2 answer does not prove it knows the password");
      return false;
    }
    if (password_changed_ && !password_saved_) {
      // The server took the new password: the vault's copy (if the profile keeps one) becomes it.
      password_saved_ = true;
      const bool saved = env_.secrets && env_.secrets->update_secret(secrets::kPassword, StringView(password_.view()));
      log(saved ? "IKEv2: the new password was saved" : "IKEv2: the password was changed on the server");
    }
    mschap_done_ = true;
    ok = out->put8(kEapTypeMsChapV2) && out->put8(3);
  } else if (opcode == 4) {   // Failure: "E=691 R=0 C=... V=3 M=..."
    const mschapv2::Failure f = mschapv2::parse_failure(StringView(in.rest()));
    if (f.error == mschapv2::kErrorPasswordExpired && f.retry && f.have_challenge && mschap_answered_ && !password_changed_) {
      // Change-Password (RFC 2759 7; draft-kamath 2: op code 7, its identifier the failure's plus one), for the failure's challenge.
      String fresh(alloc_);
      if (!ask_new_password(&fresh)) {
        wipe_string(fresh);
        fail(TunnelError::Cancelled, "the password has expired, and no new password was given (MS-CHAPv2 error 648)");
        return false;
      }
      uint8_t fields[mschapv2::kChangePasswordBytes];
      ByteView(auth_challenge_).copy_from(ConstByteView(f.challenge));
      if (!mschapv2::change_password(StringView(password_.view()), fresh.view(), user_.view(), auth_challenge_, *env_.random, peer_challenge_, nt_response_,
                                     fields)) {
        wipe_string(fresh);
        fail(TunnelError::Configuration, "the new password cannot be used with MS-CHAPv2 (it must be valid text of at most 256 characters)");
        return false;
      }
      wipe_bytes(password_.writable_view());
      password_.clear();
      const bool kept = password_.append(fresh.view().bytes());
      wipe_string(fresh);
      uint8_t head[5] = {kEapTypeMsChapV2, 7, static_cast<uint8_t>(ms_id + 1), 0, 0};
      put16(head + 3, 4 + mschapv2::kChangePasswordBytes);
      ok = kept && out->append(ConstByteView(head)) && out->append(ConstByteView(fields));
      wipe_bytes(ByteView(fields));
      password_changed_ = true;
      log("IKEv2: the password has expired; sending the new one (MS-CHAPv2 Change-Password)");
    } else {
      Line l;
      switch (f.error) {
        case mschapv2::kErrorPasswordExpired: l << "the password has expired (MS-CHAPv2 error 648)"; break;
        case mschapv2::kErrorAccountDisabled: l << "the account is disabled (MS-CHAPv2 error 647)"; break;
        case mschapv2::kErrorRestrictedLogonHours: l << "the account may not sign in at this time (MS-CHAPv2 error 646)"; break;
        case mschapv2::kErrorNoDialinPermission: l << "the account has no permission to connect remotely (MS-CHAPv2 error 649)"; break;
        case mschapv2::kErrorChangingPassword: l << "the server did not take the new password (MS-CHAPv2 error 709)"; break;
        default: l << "the server refused the user name or password"; break;
      }
      if (!f.text.empty()) l << ": " << f.text.first(f.text.size() < 120 ? f.text.size() : 120);
      fail(TunnelError::Authentication, l.view());
      return false;
    }
  } else {
    fail(TunnelError::Protocol, "an unknown MS-CHAPv2 message");
    return false;
  }
  if (!ok) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- EAP-TLS, PEAP, EAP-TTLS (RFC 5216, RFC 9190, [MS-PEAP], RFC 5281)

// One request of the TLS-based method: `data` is what follows the type (flags, [length], TLS data). eap::TlsPeer reassembles and
// fragments, runs TLS, and asks this end for the server check and the inner sign-in.
bool Ikev2Tunnel::handle_eap_tls(ConstByteView data, uint8_t identifier) {
  const uint8_t type = eap_type_of(auth_);
  if (!eap_tls_) {
    eap::TlsPeerConfig c;
    c.transport = env_.transport;
    c.wall_clock = env_.wall_clock;
    c.wall_clock_context = env_.wall_clock_context;
    c.random = env_.random;
    // (PEAP and EAP-TTLS: no client certificate in the outer TLS; the password, or with PEAP-TLS the certificate, signs in inside.)
    c.identity = auth_ == AuthMethod::EapTls ? &identity_ : nullptr;
    c.inner_identity = auth_ == AuthMethod::EapPeap && inner_ == EapInner::Tls ? &identity_ : nullptr;
    c.server_check = this;
    c.inner = this;
    c.ttls = this;
    c.inner_type = inner_ == EapInner::Gtc ? eap::kTypeGtc : inner_ == EapInner::Tls ? eap::kTypeTls : eap::kTypeMsChapV2;
    c.peap_max_version = peap_max_version_;
    c.peap_v1_eap_label = peap_v1_eap_label_;
    c.fragment_bytes = kEapTlsFragment;
    c.require_crypto_binding = require_binding_;
    // (RFC 9190 2.1.2, 5.7, RFC 9427 2.3: resumed with a ticket or session of an earlier sign-in of this profile to this server; the
    // certificates were checked then. Never by SNI: no server name is sent.)
    c.sessions = env_.tls_sessions ? env_.tls_sessions : &own_sessions_;
    c.session_name = eap_session_name();
    c.handshake_timeout_ms = 10 * 60 * 1000;   // (IKE's own retransmission limits decide when the server is gone)
    eap_tls_ = UniquePointer<eap::TlsPeer>::make(alloc_, alloc_, c);
    if (!eap_tls_) [[unlikely]] {
      fail(TunnelError::Internal, "out of memory");
      return false;
    }
    eap_tls_logged_ = false;
    Line l;
    l << "IKEv2: " << (auth_ == AuthMethod::EapPeap ? "PEAP" : auth_ == AuthMethod::EapTtls ? "EAP-TTLS" : "EAP-TLS") << " started";
    log(l.view());
  }
  ByteBuffer response(alloc_);
  in_eap_peer_ = true;
  const eap::TlsPeer::Status st = eap_tls_->request(type, identifier, data, &response);
  in_eap_peer_ = false;
  if (tunnel_finished(state_)) [[unlikely]] {
    // (The inner method failed: fail() was called.)
    eap_tls_ = UniquePointer<eap::TlsPeer>();
    return false;
  }
  if (!eap_tls_logged_ && !eap_tls_->description().empty()) {
    eap_tls_logged_ = true;
    Line l;
    l << "IKEv2: " << eap_tls_->description();
    log(l.view());
  }
  if (st == eap::TlsPeer::Status::Respond) return send_eap_response(identifier, response.view()[0], response.view().subview(1));
  if (st == eap::TlsPeer::Status::Failed) {
    // (A fatal TLS alert of this end's goes to the server, RFC 9190 2.1.4; this end does not wait for the EAP-Failure.)
    if (response.size() > 0) (void)send_eap_response(identifier, response.view()[0], response.view().subview(1));
    fail(eap_tls_->error(), eap_tls_->error_text());
    return false;
  }
  return true;   // (ignored, as the method's rules say: the server sends it again)
}

// The EAP server's TLS certificate: the one the IKE server signed IKE_AUTH with (already checked), or else a chain that check_server_chain
// accepts for eap_server_name (the profile's CA, the system's roots, or the user), with the IKE server's intermediates to help.
TunnelError Ikev2Tunnel::check_eap_server(ConstByteView leaf, const char** why) {
  if (leaf.empty()) [[unlikely]] {
    *why = "it showed no certificate";
    return TunnelError::ServerIdentity;
  }
  if (server_certs_.count() && leaf.equals(server_certs_.at(0))) return TunnelError::None;
  CertificateSet chain(alloc_);
  bool ok = chain.add(leaf);
  for (uint32_t i = 1; i < server_certs_.count() && ok; ++i) ok = chain.add(server_certs_.at(i));
  if (!ok) [[unlikely]] {
    *why = "out of memory";
    return TunnelError::Internal;
  }
  Line key;
  key << "ikev2-eap:" << env_.server_name;
  crypto::Certificate parsed;
  return check_server_chain(env_, ca_pem_, chain, eap_server_name_, key.view(), &parsed, why);
}

// EAP-Success: believed only as TlsPeer says (EAP-TLS: the handshake and TLS 1.3's success indication; PEAP: this end's success Result;
// EAP-TTLS: the inner sign-in done); the MSK is what it made.
bool Ikev2Tunnel::eap_tls_succeeded() {
  if (!eap_tls_ || !eap_tls_->success()) [[unlikely]] {
    if (eap_tls_) fail(eap_tls_->error(), eap_tls_->error_text());
    else fail(TunnelError::Protocol, "EAP succeeded before the TLS handshake started");
    return false;
  }
  ByteView(msk_).copy_from(eap_tls_->msk());
  have_msk_ = true;
  Line l;
  l << "IKEv2: " << auth_name(auth_, inner_) << " succeeded";
  if (auth_ == AuthMethod::EapPeap) {
    l << (eap_tls_->peap_version() == 1 ? " (PEAPv1)" : "") << (eap_tls_->fast_reconnect() ? " (fast reconnect)" : "")
      << (eap_tls_->crypto_bound() ? ", crypto binding checked" : ", without crypto binding");
    if (!eap_tls_->inner_description().empty()) l << "; inside: " << eap_tls_->inner_description();
  }
  log(l.view());
  eap_tls_ = UniquePointer<eap::TlsPeer>();
  return true;
}

// The name TLS sessions of EAP-TLS, PEAP and EAP-TTLS are kept under: "ikev2-eap-tls:<profile>:<server>:<identity>:<settings hash>". The hash (FNV-1a) covers the
// profile's CA, the EAP server name and the client certificate, so a session is never resumed after the trust it was made under changed.
const char* Ikev2Tunnel::eap_session_name() {
  uint64_t h = 0xCBF29CE484222325ull;
  auto mix = [&h](StringView text) {
    for (char c : text) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
    h = (h ^ 0xFF) * 0x100000001B3ull;
  };
  mix(ca_pem_);
  mix(eap_server_name_);
  mix(env_.profile->settings.get(vpn::keys::kClientCertificate));
  Line l;
  l << "ikev2-eap-tls:";
  l.num(env_.profile->id) << ":" << env_.server_name << ":" << eap_identity_.view() << ":";
  l.hex(h, 16);
  const StringView v = l.view().first(l.view().size() < sizeof session_name_ - 1 ? l.view().size() : sizeof session_name_ - 1);
  uint64_t n = 0;
  for (char c : v) session_name_[n++] = c;
  session_name_[v.size()] = 0;
  return session_name_;
}

void Ikev2Tunnel::forget_eap_session() {
  if (!eap_over_tls(auth_) || !session_name_[0]) return;
  (env_.tls_sessions ? env_.tls_sessions : &own_sessions_)->forget(StringView(session_name_));
}

// ---------------------------------------------------------------- PEAP and EAP-TTLS: inside the tunnel

// PEAP's inner requests ([MS-PEAP] 3.2.5.4.2, decompressed by TlsPeer): the Identity, then EAP-MSCHAPv2 or EAP-GTC. *response gets the
// type and the data. False: nothing to send (fail() was called when the sign-in cannot go on).
bool Ikev2Tunnel::inner_request(uint8_t, uint8_t type, ConstByteView data, ByteBuffer* response) {
  response->clear();
  bool ok = true;
  if (type == kEapTypeIdentity) {
    ok = response->put8(kEapTypeIdentity) && response->append(eap_identity_.view().bytes().first(eap_identity_.size() < 1000 ? eap_identity_.size() : 1000));
  } else if (type == kEapTypeMsChapV2 && inner_ == EapInner::MsChapV2) {
    return mschap_step(data, response);
  } else if (type == eap::kTypeGtc && inner_ == EapInner::Gtc) {
    return gtc_answer(data, response);
  } else {
    return false;
  }
  if (!ok) [[unlikely]] fail(TunnelError::Internal, "out of memory");
  return ok;
}

// The inner method's outcome and its ISK ([MS-PEAP] 3.1.5.5.2.2): MS-CHAPv2's MSK (send key | receive key, 32 bytes), zeros for GTC.
bool Ikev2Tunnel::inner_succeeded(uint8_t (&isk)[32]) {
  ByteView(isk).fill(0);
  if (inner_ == EapInner::Gtc) return method_done_;
  if (!mschap_done_) return false;
  uint8_t msk[64];
  const bool ok = mschapv2::eap_msk(StringView(password_.view()), nt_response_, msk);
  if (ok) ByteView(isk).copy_from(ConstByteView(msk).first(32));
  wipe_bytes(ByteView(msk));
  return ok;
}

// EAP-TTLS (RFC 5281 11.2): User-Name, then PAP's User-Password (padded to 16 bytes, 11.2.5) or MS-CHAPv2's challenge (the implicit
// challenge's first 16 bytes; its 17th is the identifier) and response.
bool Ikev2Tunnel::ttls_begin(ConstByteView challenge, ByteBuffer* avps, TunnelError* error, const char** why) {
  avps->clear();
  bool ok = eap::put_avp(*avps, eap::kAvpUserName, 0, true, user_.view().bytes());
  if (inner_ == EapInner::Pap) {
    const uint64_t padded = (password_.size() + 15) / 16 * 16;
    ByteBuffer pw(alloc_);
    ok = ok && pw.append(password_.view()) && pw.put_zeros((padded ? padded : 16) - password_.size()) &&
         eap::put_avp(*avps, eap::kAvpUserPassword, 0, true, pw.view());
    wipe_bytes(pw.writable_view());
    method_done_ = true;
  } else {
    if (challenge.size() != 17) [[unlikely]] {
      *error = TunnelError::Internal;
      *why = "the EAP-TTLS challenge could not be made";
      return false;
    }
    ByteView(auth_challenge_).copy_from(challenge.first(16));
    ttls_ident_ = challenge[16];
    if (!env_.random->fill(ByteView(peer_challenge_)) ||
        !mschapv2::generate_nt_response(auth_challenge_, peer_challenge_, user_.view(), StringView(password_.view()), nt_response_)) [[unlikely]] {
      *error = TunnelError::Internal;
      *why = "the MS-CHAPv2 response could not be made";
      return false;
    }
    uint8_t response[50] = {ttls_ident_, 0};
    ByteView(response).subview(2, 16).copy_from(ConstByteView(peer_challenge_));
    ByteView(response).subview(26, 24).copy_from(ConstByteView(nt_response_));
    ok = ok && eap::put_avp(*avps, eap::kAvpMsChapChallenge, eap::kVendorMicrosoft, true, ConstByteView(auth_challenge_)) &&
         eap::put_avp(*avps, eap::kAvpMsChap2Response, eap::kVendorMicrosoft, true, ConstByteView(response));
    mschap_answered_ = true;
  }
  if (!ok) [[unlikely]] {
    wipe_bytes(avps->writable_view());
    *error = TunnelError::Internal;
    *why = "out of memory";
    return false;
  }
  return true;
}

// The server's AVPs: MS-CHAP2-Success (its proof of the password, checked; the answer is an empty EAP-TTLS message), MS-CHAP-Error,
// Reply-Message (logged). A mandatory AVP this end does not know fails the sign-in (RFC 5281 10.1). (Failures go through fail(), whose
// text then outlives *why.)
bool Ikev2Tunnel::ttls_answer(ConstByteView data, ByteBuffer* reply, TunnelError* error, const char** why) {
  reply->clear();
  auto failed = [&](TunnelError e, StringView text) {
    fail(e, text);
    *error = error_;
    *why = error_text_;
    return false;
  };
  ByteReader in(data);
  eap::Avp avp;
  for (;;) {
    const eap::AvpStatus st = eap::next_avp(in, &avp);
    if (st == eap::AvpStatus::End) return true;
    if (st == eap::AvpStatus::Malformed) [[unlikely]] return failed(TunnelError::Protocol, "a malformed AVP from the EAP-TTLS server");
    if (avp.vendor == eap::kVendorMicrosoft && avp.code == eap::kAvpMsChap2Success && inner_ == EapInner::MsChapV2) {
      if (!mschap_answered_ || avp.data.size() < 1 + mschapv2::kAuthenticatorResponseChars || avp.data[0] != ttls_ident_ ||
          !mschapv2::check_authenticator_response(StringView(password_.view()), nt_response_, peer_challenge_, auth_challenge_, user_.view(),
                                                  StringView(avp.data.subview(1, mschapv2::kAuthenticatorResponseChars)))) [[unlikely]]
        return failed(TunnelError::ServerIdentity, "the EAP-TTLS server's MS-CHAPv2 answer does not prove it knows the password");
      if (password_changed_ && !password_saved_) {
        password_saved_ = true;
        const bool saved = env_.secrets && env_.secrets->update_secret(secrets::kPassword, StringView(password_.view()));
        log(saved ? "IKEv2: the new password was saved" : "IKEv2: the password was changed on the server");
      }
      mschap_done_ = true;
    } else if (avp.vendor == eap::kVendorMicrosoft && avp.code == eap::kAvpMsChapError) {
      const mschapv2::Failure f = mschapv2::parse_failure(StringView(avp.data.subview(avp.data.empty() ? 0 : 1)));
      if (inner_ == EapInner::MsChapV2 && f.error == mschapv2::kErrorPasswordExpired && f.retry && f.have_challenge && mschap_answered_ &&
          !password_changed_) {
        // RFC 5281 defines no password change of its own; its AVPs are RADIUS attributes, and RADIUS carries one (RFC 2548 2.3.4, 2.3.6):
        // MS-CHAP-Challenge (the error's C), MS-CHAP2-CPW and MS-CHAP-NT-Enc-PW, as an access server would forward a PPP Change-Password.
        String fresh(alloc_);
        if (!ask_new_password(&fresh)) {
          wipe_string(fresh);
          return failed(TunnelError::Cancelled, "the password has expired, and no new password was given (MS-CHAPv2 error 648)");
        }
        uint8_t fields[mschapv2::kChangePasswordBytes];
        ByteView(auth_challenge_).copy_from(ConstByteView(f.challenge));
        if (!mschapv2::change_password(StringView(password_.view()), fresh.view(), user_.view(), auth_challenge_, *env_.random, peer_challenge_,
                                       nt_response_, fields)) {
          wipe_string(fresh);
          return failed(TunnelError::Configuration, "the new password cannot be used with MS-CHAPv2 (it must be valid text of at most 256 characters)");
        }
        wipe_bytes(password_.writable_view());
        password_.clear();
        const bool kept = password_.append(fresh.view().bytes());
        wipe_string(fresh);
        ttls_ident_ = static_cast<uint8_t>(ttls_ident_ + 1);
        const ConstByteView all(fields);
        ByteBuffer value(alloc_);
        bool ok = kept && eap::put_avp(*reply, eap::kAvpUserName, 0, true, user_.view().bytes()) &&
                  eap::put_avp(*reply, eap::kAvpMsChapChallenge, eap::kVendorMicrosoft, true, ConstByteView(auth_challenge_)) &&
                  value.put8(7) && value.put8(ttls_ident_) && value.append(all.subview(mschapv2::kPasswordBlockBytes)) &&
                  eap::put_avp(*reply, eap::kAvpMsChap2Cpw, eap::kVendorMicrosoft, true, value.view());
        uint16_t sequence = 1;
        for (uint32_t at = 0; ok && at < mschapv2::kPasswordBlockBytes; at += eap::kNtEncPwPieceBytes, ++sequence) {
          const uint32_t n = mschapv2::kPasswordBlockBytes - at < eap::kNtEncPwPieceBytes ? mschapv2::kPasswordBlockBytes - at : eap::kNtEncPwPieceBytes;
          wipe_bytes(value.writable_view());
          value.clear();
          ok = value.put8(6) && value.put8(ttls_ident_) && value.put8(static_cast<uint8_t>(sequence >> 8)) && value.put8(static_cast<uint8_t>(sequence)) &&
               value.append(all.subview(at, n)) && eap::put_avp(*reply, eap::kAvpMsChapNtEncPw, eap::kVendorMicrosoft, true, value.view());
        }
        wipe_bytes(value.writable_view());
        wipe_bytes(ByteView(fields));
        if (!ok) [[unlikely]] {
          wipe_bytes(reply->writable_view());
          return failed(TunnelError::Internal, "out of memory");
        }
        password_changed_ = true;
        log("IKEv2: the password has expired; sending the new one (EAP-TTLS, MS-CHAP2-CPW)");
        continue;
      }
      Line l;
      l << (f.error == mschapv2::kErrorPasswordExpired ? "the password has expired (MS-CHAPv2 error 648)"
                                                        : "the server refused the user name or password (EAP-TTLS MS-CHAPv2)");
      if (!f.text.empty()) l << ": " << f.text.first(f.text.size() < 120 ? f.text.size() : 120);
      return failed(TunnelError::Authentication, l.view());
    } else if (avp.vendor == 0 && avp.code == eap::kAvpReplyMessage) {
      Line l;
      l << "IKEv2: the EAP-TTLS server says: " << StringView(avp.data.first(avp.data.size() < 200 ? avp.data.size() : 200));
      log(l.view());
    } else if (avp.flags & eap::kAvpMandatory) [[unlikely]] {
      Line l;
      l << "the EAP-TTLS server sent a mandatory AVP this end does not know (";
      l.num(avp.vendor) << ":";
      l.num(avp.code) << ")";
      return failed(TunnelError::Unsupported, l.view());
    }
  }
}

bool Ikev2Tunnel::ttls_done() { return inner_ == EapInner::Pap ? method_done_ : mschap_done_; }

// EAP-GTC (RFC 3748 5.6): the first request is answered with the password ("RESPONSE=<identity>\0<password>" when the prompt is
// "CHALLENGE=...", as EAP-FAST and Cisco servers ask); later ones (a token code, a new PIN) are asked from the user with the server's
// text. *out gets the type (6) and the answer.
bool Ikev2Tunnel::gtc_answer(ConstByteView prompt, ByteBuffer* out) {
  out->clear();
  if (gtc_rounds_ >= 5) [[unlikely]] {
    fail(TunnelError::Protocol, "the EAP-GTC server keeps asking");
    return false;
  }
  bool ok = out->put8(eap::kTypeGtc);
  const StringView text(prompt);
  if (gtc_rounds_++ == 0) {
    if (text.starts_with("CHALLENGE=")) ok = ok && out->append(StringView("RESPONSE=").bytes()) && out->append(eap_identity_.view().bytes()) && out->put8(0);
    ok = ok && out->append(password_.view());
  } else {
    String answer(alloc_);
    const StringView shown = text.empty() ? StringView("Response:") : text.first(text.size() < 300 ? text.size() : 300);
    if (!env_.secrets || !env_.secrets->ask("VPN sign-in", shown, true, &answer)) {
      fail(TunnelError::Cancelled, "the server asked for more (EAP-GTC), and nothing was given");
      return false;
    }
    ok = ok && out->append(answer.view().bytes());
    wipe_string(answer);
  }
  if (!ok) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  method_done_ = true;
  return true;
}

// EAP-MD5 (RFC 3748 5.4): Value-Size, the challenge, the server's name; answered with MD5(identifier | password | challenge). It proves
// nothing about the server, and makes no keys: only a profile that names it uses it.
bool Ikev2Tunnel::handle_eap_md5(ConstByteView data, uint8_t identifier) {
  ByteReader in(data);
  const uint8_t size = in.u8();
  const ConstByteView challenge = in.take(size);
  if (!in.ok() || size == 0) [[unlikely]] {
    fail(TunnelError::Protocol, "a malformed EAP-MD5 challenge");
    return false;
  }
  uint8_t answer[17] = {16};
  uint8_t digest[16];
  if (!eap::md5_response(identifier, password_.view(), challenge, digest)) [[unlikely]] {
    fail(TunnelError::Configuration, "the password is too long for EAP-MD5");
    return false;
  }
  ByteView(answer).subview(1).copy_from(ConstByteView(digest));
  method_done_ = true;
  return send_eap_response(identifier, eap::kTypeMd5, ConstByteView(answer));
}

// The key the last IKE_AUTH payloads are made with (RFC 7296 2.16): the MSK, or for a method without one SK_pi (this end) / SK_pr.
ConstByteView Ikev2Tunnel::eap_auth_key(bool ours) const {
  if (have_msk_) return ConstByteView(msk_);
  return ConstByteView(ours ? ike_->sk_pi : ike_->sk_pr).first(ike_->prf_bytes);
}

bool Ikev2Tunnel::send_auth_final() {
  uint8_t idi[4 + Identity::kMaxBytes] = {local_id_.type, 0, 0, 0};
  ByteView(idi).subview(4, local_id_.length).copy_from(local_id_.view());
  if (!auth_octets(*ike_, true, ConstByteView(idi, 4 + local_id_.length), &body2_)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  uint8_t value[crypto::kMaxHashSize];
  psk_auth(eap_auth_key(true), body2_.view(), value);
  body_.clear();
  const uint8_t head[4] = {kAuthPsk, 0, 0, 0};
  build_.clear();
  ChainBuilder chain(build_);
  if (!body_.append(ConstByteView(head)) || !body_.append(ConstByteView(value, ike_->prf_bytes)) || !chain.add(kPayloadAuth, body_.view())) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(*ike_, Purpose::AuthFinal, kExchangeAuth, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_auth_final(const Payloads& p) {
  note_mobike(p);
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadNotify) continue;
    Notify n;
    if (!parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyAuthenticationFailed) {
      fail(TunnelError::Authentication, "the server refused the authentication (AUTHENTICATION_FAILED)");
      return;
    }
    if (n.type == kNotifyAuthLifetime && n.data.size() == 4) {
      const uint64_t seconds = get32(n.data.data());
      reauth_at_ms_ = env_.transport->now_ms() + (seconds > 60 ? seconds - 30 : seconds) * 1000;
    }
  }
  const Payload* auth = p.find(kPayloadAuth);
  if (!auth || auth->body.size() < 5 || auth->body[0] != kAuthPsk) {
    fail(TunnelError::Protocol, "the server's final IKE_AUTH answer lacks the AUTH made with the EAP keys");
    return;
  }
  // The server's octets use the IDr of its first answer (the final one does not repeat it), kept in server_idr_.
  uint8_t expected[crypto::kMaxHashSize];
  ByteBuffer octets(alloc_);
  if (!auth_octets(*ike_, false, ConstByteView(server_idr_, server_idr_bytes_), &octets)) {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  psk_auth(eap_auth_key(false), octets.view(), expected);
  if (auth->body.size() - 4 != ike_->prf_bytes || !crypto::equal_constant_time(expected, auth->body.data() + 4, ike_->prf_bytes)) {
    fail(TunnelError::ServerIdentity, "the server's AUTH after EAP is wrong");
    return;
  }
  if (redirect_in(p, true)) return;
  (void)complete_child(p);
}


// ---------------------------------------------------------------- redirects (RFC 5685)

// A REDIRECT in an IKE_AUTH answer whose AUTH was just verified: the connection goes to the gateway it names. `delete_sa`: the IKE SA
// exists (non-EAP, or the last EAP answer) and is deleted first. True if there was one (the caller stops there).
bool Ikev2Tunnel::redirect_in(const Payloads& p, bool delete_sa) {
  if (!redirect_wanted_) return false;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || n.type != kNotifyRedirect) continue;
    Gateway g;
    if (!parse_gateway(n.data, &g)) [[unlikely]] {
      fail(TunnelError::Protocol, "the server's redirect is malformed");
      return true;
    }
    if (delete_sa && ike_) (void)send_delete_ike(*ike_);
    follow_redirect(g);
    return true;
  }
  return false;
}

// Starts again with IKE_SA_INIT at `gateway` (RFC 5685 3), with REDIRECTED_FROM naming the gateway left. The configured identity and
// credentials stay: the new gateway must prove the same identity the old one had to.
void Ikev2Tunnel::follow_redirect(const Gateway& gateway) {
  const uint64_t now = env_.transport->now_ms();
  uint32_t recent = 0;
  for (uint64_t at : redirect_ms_) recent += at != 0 && now - at < kRedirectPeriodMs;
  if (recent >= kMaxRedirects) [[unlikely]] {
    fail(TunnelError::Protocol, "the servers redirected the connection more than 5 times in 5 minutes");
    return;
  }
  redirect_ms_[redirects_++ % kMaxRedirects] = now ? now : 1;
  char name[256];
  uint32_t name_bytes = 0;
  IpAddress target;
  if (gateway.type == kGatewayIpv4) {
    target = IpAddress(Ipv4Address::make(gateway.identity[0], gateway.identity[1], gateway.identity[2], gateway.identity[3]));
  } else if (gateway.type == kGatewayIpv6) {
    Ipv6Address a;
    ByteView(a.bytes).copy_from(gateway.identity);
    target = IpAddress(a);
  } else {
    name_bytes = static_cast<uint32_t>(gateway.identity.size());
    ArrayView<char>(name, sizeof name).first(name_bytes).copy_from(StringView(gateway.identity).chars());
    if (!env_.locator || !env_.locator->resolve(StringView(name, name_bytes), &target)) {
      Line l;
      l << "the server redirected the connection to " << StringView(name, name_bytes) << ", whose address could not be found";
      fail(TunnelError::Unreachable, l.view());
      return;
    }
  }
  if (!name_bytes) name_bytes = address_text(target, ArrayView<char>(name, sizeof name));
  if (target.is_unspecified() || target == env_.server_address) [[unlikely]] {
    fail(TunnelError::Protocol, "the server redirected the connection to an unusable address");
    return;
  }
  INetworkStack* stack = env_.transport;
  if (env_.locator) stack = env_.locator->move_server(target);
  if (!stack) {
    Line l;
    l << "no network reaches " << StringView(name, name_bytes) << ", where the server redirected the connection";
    fail(TunnelError::Unreachable, l.view());
    return;
  }
  Line l;
  l << "IKEv2: the server redirected the connection to " << StringView(name, name_bytes);
  if (gateway.type == kGatewayFqdn) {
    char text[64];
    l << " (" << StringView(text, address_text(target, ArrayView<char>(text, sizeof text))) << ")";
  }
  log(l.view());
  // Everything of the old gateway goes; the handshake starts from the beginning.
  pending_.purpose = Purpose::None;
  for (UniquePointer<ChildSa>& c : children_)
    if (c) remove_child(c.get());
  ike_ = UniquePointer<IkeSa>();
  old_ike_ = UniquePointer<IkeSa>();
  want_dpd_ = want_rekey_child_ = want_create_child_ = want_rekey_ike_ = want_delete_old_ike_ = want_update_ = false;
  want_delete_child_ = 0;
  reauth_at_ms_ = 0;
  wipe_handshake();
  transport_.close();
  redirected_from_ = env_.server_address;
  env_.server_address = target;
  env_.transport = stack;
  state_ = TunnelState::Connecting;
  tcp_chosen_ = false;   // (RFC 9329 7.2: the new gateway is tried over UDP first)
  begin_handshake();
}

// ---------------------------------------------------------------- IPComp (RFC 3173, RFC 7296 2.22)

// A CPI for an inbound IPComp SA that no other SA of this end uses (0 if random numbers ran out).
uint16_t Ikev2Tunnel::new_cpi() {
  for (uint32_t tries = 0; tries < 64; ++tries) {
    uint8_t r[2];
    if (!env_.random->fill(ByteView(r))) [[unlikely]] return 0;
    const uint16_t cpi = static_cast<uint16_t>(kCpiFirst + get16(r) % (kCpiLast - kCpiFirst + 1));
    bool used = cpi == initial_child_cpi_ || cpi == pending_.new_cpi;
    for (const UniquePointer<ChildSa>& c : children_) used |= c && c->cpi_in == cpi;
    if (!used) return cpi;
  }
  return 0;
}

// N(IPCOMP_SUPPORTED) with this end's CPI for each transform it takes, best first (RFC 7296 2.22: one notify per transform).
bool Ikev2Tunnel::offer_ipcomp(ChainBuilder& chain, uint16_t cpi) {
  bool ok = true;
  for (uint32_t i = 0; i < ipcomp_transform_count_; ++i) {
    uint8_t data[3] = {0, 0, ipcomp_transforms_[i]};
    put16(data, cpi);
    ok = ok && build_notify(&body_, 0, {}, kNotifyIpcompSupported, ConstByteView(data)) && chain.add(kPayloadNotify, body_.view());
  }
  return ok;
}

// What a responder answered about IPComp: 0 none, 1 one transform (*cpi the server's CPI, *transform which), -1 more than one, or one that
// was not offered, or a malformed one.
int Ikev2Tunnel::ipcomp_chosen(const Payloads& p, uint16_t* cpi, uint8_t* transform) const {
  int result = 0;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || n.type != kNotifyIpcompSupported) continue;
    if (result != 0 || n.data.size() != 3 || get16(n.data.data()) == 0) [[unlikely]] return -1;
    bool offered = false;
    for (uint32_t k = 0; k < ipcomp_transform_count_; ++k) offered |= ipcomp_transforms_[k] == n.data[2];
    if (!offered) [[unlikely]] return -1;
    *cpi = static_cast<uint16_t>(get16(n.data.data()));
    *transform = n.data[2];
    result = 1;
  }
  return result;
}

bool Ikev2Tunnel::use_ipcomp(ChildSa* child, uint16_t our_cpi, uint16_t their_cpi, uint8_t transform) {
  if (transform == kIpcompDeflate && !deflater_) deflater_ = UniquePointer<media::PacketDeflater>::make(alloc_);
  if (transform == kIpcompLzs && !lzs_) lzs_ = UniquePointer<media::LzsCompressor>::make(alloc_);
  if (transform == kIpcompLzjh && !lzjh_) lzjh_ = UniquePointer<media::LzjhCompressor>::make(alloc_);
  if (transform == kIpcompLzjh && !unlzjh_) unlzjh_ = UniquePointer<media::LzjhDecompressor>::make(alloc_);
  const bool ready = transform == kIpcompDeflate ? bool(deflater_) : transform == kIpcompLzs ? bool(lzs_) : lzjh_ && unlzjh_;
  if (!ready) [[unlikely]] return false;
  child->cpi_in = our_cpi;
  child->cpi_out = their_cpi;
  child->ipcomp = transform;
  return true;
}

// `packet` compressed with the SA's transform into compressed_. False if it could not be (the packet then goes as it is).
bool Ikev2Tunnel::ipcomp_compress(const ChildSa& child, ConstByteView packet) {
  if (child.ipcomp == kIpcompLzs) return lzs_ && lzs_->compress(packet, &compressed_);
  if (child.ipcomp == kIpcompLzjh) return lzjh_ && lzjh_->compress(packet, &compressed_);
  return deflater_ && deflater_->compress(packet, &compressed_);
}

// The payload of an IPComp packet decompressed into inflated_ (a whole inner packet of at most 64 KiB: RFC 3173 2.2).
bool Ikev2Tunnel::ipcomp_decompress(const ChildSa& child, ConstByteView data) {
  inflated_.clear();
  if (child.ipcomp == kIpcompLzs) return media::lzs_decompress(data, &inflated_, 65535);
  if (child.ipcomp == kIpcompLzjh) return unlzjh_ && unlzjh_->decompress(data, &inflated_, 65535);
  return media::inflate(data, &inflated_, 65535, true);
}

// ---------------------------------------------------------------- the CHILD SA

uint32_t Ikev2Tunnel::new_spi32() {
  for (;;) {
    uint8_t b[4];
    if (!env_.random->fill(ByteView(b))) [[unlikely]] return 0x01000001u;
    const uint32_t spi = get32(b);
    if (spi >= 256 && !find_child_in(spi)) return spi;   // (SPIs 1..255 are reserved, RFC 4303 2.1)
  }
}

uint64_t Ikev2Tunnel::new_spi64() {
  uint8_t b[8];
  if (!env_.random->fill(ByteView(b))) [[unlikely]] return 0x0102030405060708ull;
  const uint64_t spi = (uint64_t{get32(b)} << 32) | get32(b + 4);
  return spi ? spi : 1;
}

uint64_t Ikev2Tunnel::jittered(uint64_t seconds) const {
  // Up to a tenth earlier, so that both ends do not rekey at the same moment.
  uint8_t b[2] = {};
  (void)env_.random->fill(ByteView(b));
  const uint64_t ms = seconds * 1000;
  return ms - (ms / 10) * get16(b) / 65535;
}

ChildSa* Ikev2Tunnel::find_child_in(uint32_t spi) {
  for (UniquePointer<ChildSa>& c : children_)
    if (c && c->in.spi() == spi) return c.get();
  return nullptr;
}

ChildSa* Ikev2Tunnel::find_child_out(uint32_t spi) {
  for (UniquePointer<ChildSa>& c : children_)
    if (c && c->out.spi() == spi) return c.get();
  return nullptr;
}

void Ikev2Tunnel::remove_child(ChildSa* child) {
  for (UniquePointer<ChildSa>& c : children_)
    if (c && c.get() == child) {
      if (current_ == child) current_ = nullptr;
      c->in.wipe();
      c->out.wipe();
      c = UniquePointer<ChildSa>();
    }
}

ChildSa* Ikev2Tunnel::install_child(const Suite& suite, uint32_t our_spi, uint32_t their_spi, bool we_initiated, ConstByteView shared, ConstByteView ni,
                                    ConstByteView nr) {
  // KEYMAT = prf+(SK_d, [g^ir (new)] | Ni | Nr) (RFC 7296 2.17).
  uint8_t seed[kMaxDhSharedBytes + 256 + 256];
  if (ni.size() + nr.size() > sizeof seed || shared.size() > sizeof seed - ni.size() - nr.size()) [[unlikely]] return nullptr;
  ByteView sv(seed);
  sv.first(shared.size()).copy_from(shared);
  sv.subview(shared.size(), ni.size()).copy_from(ni);
  sv.subview(shared.size() + ni.size(), nr.size()).copy_from(nr);
  ChildSa* child = install_child_keys(suite, our_spi, their_spi, we_initiated, ConstByteView(seed, shared.size() + ni.size() + nr.size()));
  wipe_bytes(ByteView(seed));
  return child;
}

ChildSa* Ikev2Tunnel::install_child_keys(const Suite& suite, uint32_t our_spi, uint32_t their_spi, bool we_initiated, ConstByteView material) {
  // KEYMAT = prf+(SK_d, material): the initiator-to-responder keys first, encryption then integrity (RFC 7296 2.17; with additional key
  // exchanges the material is SK(0) | Ni | Nr | SK(1) | ... | SK(n), RFC 9370 2.2.4).
  const uint32_t encr = encryption_key_bytes(suite.encryption, suite.key_bits), integ = is_aead(suite.encryption) ? 0 : integrity_key_bytes(suite.integrity);
  uint8_t keymat[2 * (36 + 64)];
  const uint64_t total = 2ull * (encr + integ);
  const bool expanded = total <= sizeof keymat && prf_plus(ike_->suite.prf, ConstByteView(ike_->sk_d, ike_->prf_bytes), material, ByteView(keymat).first(total));
  if (!expanded) [[unlikely]] {
    wipe_bytes(ByteView(keymat));
    return nullptr;
  }
  const ConstByteView ei(keymat, encr), ai(keymat + encr, integ), er(keymat + encr + integ, encr), ar(keymat + 2 * encr + integ, integ);
  UniquePointer<ChildSa>* slot = nullptr;
  for (UniquePointer<ChildSa>& c : children_)
    if (!c) {
      slot = &c;
      break;
    }
  if (!slot) {
    // (Four at once only when the server rekeys faster than it deletes: drop the oldest that is not current.)
    for (UniquePointer<ChildSa>& c : children_)
      if (c.get() != current_) {
        remove_child(c.get());
        slot = &c;
        break;
      }
  }
  if (!slot) [[unlikely]] {
    wipe_bytes(ByteView(keymat));
    return nullptr;
  }
  *slot = UniquePointer<ChildSa>::make(alloc_);
  ChildSa* child = slot->get();
  if (!child) [[unlikely]] {
    wipe_bytes(ByteView(keymat));
    return nullptr;
  }
  child->suite = suite;
  const bool ok = child->out.init(suite, their_spi, we_initiated ? ei : er, we_initiated ? ai : ar, 0) &&
                  child->in.init(suite, our_spi, we_initiated ? er : ei, we_initiated ? ar : ai, replay_window_);
  wipe_bytes(ByteView(keymat));
  if (!ok) [[unlikely]] {
    remove_child(child);
    return nullptr;
  }
  child->created_ms = env_.transport->now_ms();
  child->rekey_at_ms = esp_rekey_s_ ? child->created_ms + jittered(esp_rekey_s_) : 0;
  return child;
}

void Ikev2Tunnel::update_mtu() {
  if (!current_) return;
  if (configured_mtu_) {
    addresses_.mtu = static_cast<uint16_t>(configured_mtu_);
    return;
  }
  const uint32_t max = transport_.max_esp_packet(), overhead = current_->out.max_overhead();
  const uint32_t room = max > overhead ? max - overhead : 576;
  addresses_.mtu = static_cast<uint16_t>(room < 1400 ? room : 1400);
}

bool Ikev2Tunnel::complete_child(const Payloads& p) {
  const Payload* sa = p.find(kPayloadSa);
  const Payload* tsi = p.find(kPayloadTsi);
  const Payload* tsr = p.find(kPayloadTsr);
  if (childless_) {
    // RFC 6023 2: the answer to a childless IKE_AUTH sets up no ESP SA; its configuration is kept and the first ESP SA asked for now.
    if (sa || tsi || tsr) [[unlikely]] {
      fail(TunnelError::Protocol, "the server set up an ESP SA in answer to a childless IKE_AUTH");
      return false;
    }
    first_addresses_ = TunnelAddresses();
    first_addresses_.mtu = addresses_.mtu;
    if (!take_config(p, &first_addresses_)) return false;
    const bool v6 = request_ipv6_ || env_.server_address.v6;
    tsi_ = all_traffic(true, v6);
    tsr_ = tsi_;
    log(pfs_ ? StringView("IKEv2: signed in without an ESP SA (childless, RFC 6023); creating it with its own key exchange")
             : StringView("IKEv2: signed in without an ESP SA (childless, RFC 6023); creating it"));
    if (!start_rekey_child(true)) [[unlikely]] {
      fail(TunnelError::Internal, "out of memory");
      return false;
    }
    return true;
  }
  if (!sa || !tsi || !tsr) {
    for (uint32_t i = 0; i < p.count; ++i) {
      Notify n;
      if (p.items[i].type == kPayloadNotify && parse_notify(p.items[i].body, &n) && notify_is_error(n.type)) {
        Line l;
        l << "the server did not set up the tunnel: " << notify_name(n.type);
        fail(n.type == kNotifyNoProposalChosen ? TunnelError::Unsupported : TunnelError::Protocol, l.view());
        return false;
      }
    }
    fail(TunnelError::Protocol, "the server's answer lacks the ESP SA or traffic selectors");
    return false;
  }
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!parse_sa(sa->body, &in) || !accept_chosen(in, kProtocolEsp, esp_proposals_, false, &suite, spi, &spi_bytes) || spi_bytes != 4 ||
      suite.group != DhGroup::None) {
    fail(TunnelError::Protocol, "the server chose an ESP proposal that was not offered");
    return false;
  }
  if (!parse_ts(tsi->body, &tsi_) || !parse_ts(tsr->body, &tsr_) || tsi_.count == 0 || tsr_.count == 0) {
    fail(TunnelError::Protocol, "the server's traffic selectors are malformed");
    return false;
  }
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type == kPayloadNotify && parse_notify(p.items[i].body, &n) && n.type == kNotifyUseTransportMode) {
      fail(TunnelError::Protocol, "the server set up transport mode, not a tunnel");
      return false;
    }
  }
  TunnelAddresses a;
  a.mtu = addresses_.mtu;
  if (!take_config(p, &a)) return false;
  uint16_t their_cpi = 0;
  uint8_t transform = 0;
  const int compression = ipcomp_chosen(p, &their_cpi, &transform);
  if (compression < 0 || (compression > 0 && !ipcomp_wanted_)) {
    fail(TunnelError::Protocol, "the server chose an IP compression that was not offered");
    return false;
  }
  ChildSa* child = install_child(suite, initial_child_spi_, get32(spi), true, {}, ConstByteView(ni_), ConstByteView(nr_, nr_bytes_));
  if (!child) {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return false;
  }
  if (compression > 0 && !use_ipcomp(child, initial_child_cpi_, their_cpi, transform)) {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return connected(child, suite, a);
}

// What the server's CP(CFG_REPLY) gave this end: addresses, DNS, split routes and domains. False (the tunnel failed) without an address.
bool Ikev2Tunnel::take_config(const Payloads& p, TunnelAddresses* out) {
  TunnelAddresses& a = *out;
  bool have_mask = false;
  uint8_t mask_prefix = 32;
  // (RFC 7296 3.15.1: a server may assign several addresses, each in its own INTERNAL_IP4_ADDRESS / INTERNAL_IP6_ADDRESS attribute; the first
  // of each version is the primary one, the others go on the tunnel's adapter beside it. The one netmask applies to every IPv4 address.)
  const auto take_address = [&](const IpAddress& address, uint8_t prefix) {
    if (!address.is_unspecified() && !a.add_address(address, prefix)) [[unlikely]] log("IKEv2: an address the server assigned was not used (more than an adapter holds, or not an address)");
  };
  if (const Payload* cp = p.find(kPayloadCp); cp && cp->body.size() >= 4 && cp->body[0] == kCfgReply) {
    ByteReader r(cp->body.subview(4));
    while (r.ok() && !r.at_end()) {
      const uint16_t type = r.be16() & 0x7FFF, length = r.be16();
      const ConstByteView v = r.take(length);
      if (!r.ok()) break;
      if (type == kCfgInternalIp4Address && length == 4) {
        take_address(IpAddress(Ipv4Address::make(v[0], v[1], v[2], v[3])), 32);
      } else if (type == kCfgInternalIp4Netmask && length == 4) {
        uint8_t prefix = 32;
        if (netmask_length(Ipv4Address::make(v[0], v[1], v[2], v[3]), &prefix)) {
          mask_prefix = prefix;
          have_mask = true;
        }
      } else if (type == kCfgInternalIp4Dns && length == 4) {
        (void)a.add_dns(IpAddress(Ipv4Address::make(v[0], v[1], v[2], v[3])));
      } else if (type == kCfgInternalIp6Address && length == 17) {
        Ipv6Address address;
        ByteView(address.bytes).copy_from(v.first(16));
        take_address(IpAddress(address), v[16] > 128 ? 128 : v[16]);
      } else if (type == kCfgInternalIp6Dns && length == 16) {
        Ipv6Address d;
        ByteView(d.bytes).copy_from(v);
        (void)a.add_dns(IpAddress(d));
      } else if (type == kCfgInternalIp4Subnet && length == 8) {
        IpPrefix prefix;
        prefix.address = IpAddress(Ipv4Address::make(v[0], v[1], v[2], v[3]));
        if (netmask_length(Ipv4Address::make(v[4], v[5], v[6], v[7]), &prefix.length)) {
          prefix.normalize();
          (void)a.add_route(prefix);
        }
      } else if (type == kCfgInternalIp6Subnet && length == 17) {
        IpPrefix prefix;
        Ipv6Address net;
        ByteView(net.bytes).copy_from(v.first(16));
        prefix.address = IpAddress(net);
        prefix.length = v[16] > 128 ? 128 : v[16];
        prefix.normalize();
        (void)a.add_route(prefix);
      } else if (type == kCfgInternalDnsDomain && length > 0) {
        // Split DNS (RFC 8598 4): names under each domain are resolved through the tunnel's DNS servers. The root (".") would take
        // every name and is not taken from the server.
        const StringView name = StringView(v).trimmed();
        if (!name.equals(".") && !a.add_domain(name.ends_with(".") ? name.first(name.size() - 1) : name)) {
          Line l;
          l << "IKEv2: a DNS domain from the server was not used: " << name.first(name.size() < 100 ? name.size() : 100);
          log(l.view());
        }
      }
    }
  }
  if (a.dns_count == 0 && a.domain_count() > 0) {
    // (RFC 8598 4: domains without a DNS server to ask are ignored.)
    log("IKEv2: the server gave DNS domains but no DNS server; the domains are not used");
    a.domain[0] = 0;
    a.more_domain_bytes = 0;
  }
  a.ipv4_prefix = have_mask ? mask_prefix : 32;
  for (uint32_t i = 0; i < a.extra_address_count && i < TunnelAddresses::kMaxExtraAddresses; ++i)
    if (!a.extra_addresses[i].address.v6) a.extra_addresses[i].prefix_length = a.ipv4_prefix;
  if (a.ipv4.is_unspecified() && a.ipv6.is_unspecified()) {
    fail(TunnelError::Protocol, "the server assigned no address to this end (no virtual IP)");
    return false;
  }
  return true;
}

// The first ESP SA is up (from IKE_AUTH, or the CREATE_CHILD_SA after a childless one): the routes from its traffic selectors, and the
// tunnel is Up.
bool Ikev2Tunnel::connected(ChildSa* child, const Suite& suite, TunnelAddresses a) {
  for (uint32_t i = 0; i < tsr_.count; ++i) {
    IpPrefix prefixes[TunnelAddresses::kMaxRoutes];
    const int32_t n = range_to_prefixes(tsr_.items[i], prefixes, TunnelAddresses::kMaxRoutes);
    for (int32_t k = 0; k < n; ++k) {
      if (prefixes[k].length == 0) a.default_route = true;
      else (void)a.add_route(prefixes[k]);
    }
  }
  current_ = child;
  addresses_ = a;
  update_mtu();
  const uint64_t now = env_.transport->now_ms();
  stats_.handshake_ms = now;
  ike_rekey_at_ms_ = ike_rekey_s_ ? now + jittered(ike_rekey_s_) : 0;
  last_received_ms_ = now;
  Line d;
  d << "IKEv2 " << encryption_name(ike_->suite.encryption, ike_->suite.key_bits) << "; ESP " << encryption_name(suite.encryption, suite.key_bits);
  if (!is_aead(suite.encryption)) d << "/" << integrity_name(suite.integrity);
  if (child->cpi_out) d << ", IPComp " << ipcomp_name(child->ipcomp);
  if (transport_.tcp()) d << ", over TCP";
  else if (transport_.encapsulated()) d << ", NAT-T";
  const StringView dv = d.view();
  const uint64_t n = dv.size() < sizeof description_ - 1 ? dv.size() : sizeof description_ - 1;
  ArrayView<char>(description_, sizeof description_).first(n).copy_from(dv.chars().first(n));
  description_[n] = 0;
  Line l;
  l << "IKEv2: connected; ESP SA in 0x";
  l.hex(child->in.spi(), 8) << " out 0x";
  l.hex(child->out.spi(), 8) << ", " << encryption_name(suite.encryption, suite.key_bits);
  if (!is_aead(suite.encryption)) l << "/" << integrity_name(suite.integrity);
  l << "; MTU ";
  l.num(addresses_.mtu);
  l << (a.default_route ? ", all traffic" : ", split tunnel");
  if (mobike_) l << "; MOBIKE";
  if (childless_) l << "; childless" << (suite.group != DhGroup::None ? ", PFS " : "") << (suite.group != DhGroup::None ? dh_name(suite.group) : "");
  if (child->cpi_out) {
    l << "; IPComp " << ipcomp_name(child->ipcomp) << ", CPI in 0x";
    l.hex(child->cpi_in, 4) << " out 0x";
    l.hex(child->cpi_out, 4);
  }
  log(l.view());
  local_address_ = transport_.local_address();
  redirected_from_ = IpAddress();   // (a later IKE SA, after reauthentication, announces redirect support again)
  wipe_handshake();
  reauthenticating_ = false;
  state_ = TunnelState::Up;
  return true;
}

void Ikev2Tunnel::wipe_handshake() {
  dh_.wipe();
  addke_ = UniquePointer<KeyExchange>();
  wipe_bytes(ByteView(auth_challenge_));
  wipe_bytes(ByteView(peer_challenge_));
  wipe_bytes(ByteView(nt_response_));
  wipe_bytes(ByteView(msk_));
  have_msk_ = false;
  // (Not while TlsPeer is calling this end, an inner method failing: handle_eap_tls drops it once the call has returned.)
  if (!in_eap_peer_) eap_tls_ = UniquePointer<eap::TlsPeer>();
  message1_.clear();
  message2_.clear();
}

// ---------------------------------------------------------------- requests and responses

uint32_t Ikev2Tunnel::fragment_limit() const {
  // (RFC 9329 7.5: no IKE fragments are sent over TCP; received ones are still put together.)
  if (!server_fragmentation_ || transport_.tcp()) return 0;
  const uint32_t overhead = (env_.server_address.v6 ? 40 : 20) + 8 + (transport_.ike_on_nat_port() ? 4 : 0);
  const uint32_t limit = fragment_size_ > overhead ? fragment_size_ - overhead : 0;
  const uint32_t max = transport_.max_ike_message();
  return limit < max ? limit : max;
}

void Ikev2Tunnel::send_datagrams(const Datagrams& d) {
  for (uint32_t i = 0; i < d.count(); ++i) (void)transport_.send_ike(d.at(i));
}

bool Ikev2Tunnel::send_request(IkeSa& sa, Purpose purpose, uint8_t exchange, uint8_t first, ConstByteView inner) {
  Header h;
  h.spi_i = sa.spi_i;
  h.spi_r = sa.spi_r;
  h.exchange = exchange;
  h.flags = sa.flags();
  h.message_id = sa.next_request_id;
  if (!seal(h, first, inner, sa.out, *env_.random, fragment_limit(), &pending_.datagrams)) [[unlikely]] {
    fail(TunnelError::Internal, "an IKE message could not be made");
    return false;
  }
  for (uint32_t i = 0; i < pending_.datagrams.count(); ++i)
    if (pending_.datagrams.at(i).size() > transport_.max_ike_message()) [[unlikely]] {
      fail(TunnelError::Protocol, "an IKE message is too large for one datagram and the server does not do IKE fragmentation");
      return false;
    }
  pending_.purpose = purpose;
  pending_.sa = &sa;
  pending_.message_id = sa.next_request_id++;
  pending_.tries = 0;
  pending_.first_ms = env_.transport->now_ms();
  pending_.next_ms = pending_.first_ms + retransmit_ms_;
  send_datagrams(pending_.datagrams);
  return true;
}

bool Ikev2Tunnel::respond(IkeSa& sa, const Header& request, uint8_t first, ConstByteView inner) {
  Header h;
  h.spi_i = sa.spi_i;
  h.spi_r = sa.spi_r;
  h.exchange = request.exchange;
  h.flags = static_cast<uint8_t>(sa.flags() | kFlagResponse);
  h.message_id = request.message_id;
  if (!seal(h, first, inner, sa.out, *env_.random, fragment_limit(), &sa.response)) [[unlikely]] return false;
  sa.has_response = true;
  sa.peer_request_id = request.message_id + 1;
  send_datagrams(sa.response);
  return true;
}

bool Ikev2Tunnel::respond_notify(IkeSa& sa, const Header& request, uint16_t type, ConstByteView data) {
  build_.clear();
  ChainBuilder chain(build_);
  return build_notify(&body_, 0, {}, type, data) && chain.add(kPayloadNotify, body_.view()) && respond(sa, request, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_ike(ConstByteView message) {
  Header h;
  if (!parse_header(message, &h)) return;
  if (h.exchange == kExchangeSaInit) {
    if (pending_.purpose == Purpose::SaInit && (h.flags & kFlagResponse) && h.spi_i == spi_i_ && h.message_id == 0) handle_sa_init_response(message, h);
    return;
  }
  IkeSa* sa = nullptr;
  if (ike_ && h.spi_i == ike_->spi_i && h.spi_r == ike_->spi_r) sa = ike_.get();
  else if (old_ike_ && h.spi_i == old_ike_->spi_i && h.spi_r == old_ike_->spi_r) sa = old_ike_.get();
  if (!sa || (h.next_payload != kPayloadSk && h.next_payload != kPayloadSkf)) return;
  const bool response = (h.flags & kFlagResponse) != 0;
  // The I flag names the original initiator of this SA: the other end's messages carry it exactly when this end is not the initiator.
  if (((h.flags & kFlagInitiator) != 0) == sa->initiator) return;
  if (response) {
    if (pending_.purpose == Purpose::None || pending_.purpose == Purpose::SaInit || pending_.sa != sa || h.message_id != pending_.message_id) return;
  } else {
    if (sa->has_response && h.message_id + 1 == sa->peer_request_id) {
      // A retransmitted request: the same answer again (after checking it is genuine).
      Payloads outer;
      scratch_.clear();
      if (parse_chain(h.next_payload, message.subview(kHeaderBytes), &outer) && outer.count == 1 && open(message, outer.items[0], sa->in, &scratch_))
        send_datagrams(sa->response);
      return;
    }
    if (h.message_id != sa->peer_request_id) return;
  }
  Payloads outer;
  if (!parse_chain(h.next_payload, message.subview(kHeaderBytes), &outer) || outer.count != 1) return;
  scratch_.clear();
  if (!open(message, outer.items[0], sa->in, &scratch_)) return;   // (does not authenticate: dropped)
  ConstByteView chain = scratch_.view();
  uint8_t first = outer.items[0].next;
  if (outer.items[0].type == kPayloadSkf) {
    const ConstByteView f = outer.items[0].body;
    if (f.size() < 4) return;
    const int r = assembly_.add(h.message_id, response, static_cast<uint16_t>(get16(f.data())), static_cast<uint16_t>(get16(f.data() + 2)), first,
                                scratch_.view(), &joined_, &first);
    if (r != 1) return;
    chain = joined_.view();
  }
  // (for IntAuth, RFC 9242 3.3.2: a fragmented message counts as if it had come whole, with its first fragment's Encrypted payload flags)
  ByteView(received_header_).copy_from(message.first(kHeaderBytes));
  if (outer.items[0].type == kPayloadSk || get16(outer.items[0].body.data()) == 1) received_sk_flags_ = message[kHeaderBytes + 1];
  received_first_ = first;
  received_plain_ = chain;
  Payloads p;
  tcp_failures_ = 0;   // (the server answers over this connection)
  last_received_ms_ = env_.transport->now_ms();
  if (!parse_chain(first, chain, &p)) {
    if (!response) (void)respond_notify(*sa, h, kNotifyInvalidSyntax, {});
    else fail(TunnelError::Protocol, "the server sent a malformed IKE message");
    return;
  }
  if (p.unsupported_critical) {
    if (!response) {
      const uint8_t type = p.unsupported_critical;
      (void)respond_notify(*sa, h, kNotifyUnsupportedCriticalPayload, ConstByteView(&type, 1));
    } else {
      fail(TunnelError::Protocol, "the server sent a critical payload this client does not know");
    }
    return;
  }
  if (response && sa == ike_.get() && transport_.server() != env_.server_address && !commit_path()) return;
  if (response) handle_response(*sa, h, p);
  else handle_request(*sa, h, p);
}

void Ikev2Tunnel::handle_response(IkeSa& sa, const Header&, const Payloads& p) {
  const Purpose purpose = pending_.purpose;
  pending_.purpose = Purpose::None;
  switch (purpose) {
    case Purpose::Intermediate: handle_intermediate_response(p); break;
    case Purpose::Auth: handle_auth_response(p); break;
    case Purpose::AuthFinal: handle_auth_final(p); break;
    case Purpose::Dpd: break;
    case Purpose::RekeyChild:
    case Purpose::CreateChild: handle_rekey_child_response(p); break;
    case Purpose::FirstChild: handle_first_child_response(p); break;
    case Purpose::RekeyIke: handle_rekey_ike_response(p); break;
    case Purpose::FollowupKe: handle_followup_response(p); break;
    case Purpose::DeleteChild:
      if (ChildSa* c = find_child_in(pending_.old_spi)) remove_child(c);
      break;
    case Purpose::UpdateAddresses: handle_update_response(p); break;
    case Purpose::DeleteIke:
      if (&sa == old_ike_.get()) old_ike_ = UniquePointer<IkeSa>();
      else if (stopping_) closed("IKEv2: disconnected");
      break;
    case Purpose::None:
    case Purpose::SaInit: break;
  }
}

void Ikev2Tunnel::handle_request(IkeSa& sa, const Header& h, const Payloads& p) {
  if (h.exchange == kExchangeInformational) answer_informational(sa, h, p);
  else if (h.exchange == kExchangeCreateChild) answer_create_child(sa, h, p);
  else if (h.exchange == kExchangeFollowupKe) answer_followup(sa, h, p);
  else (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
}

void Ikev2Tunnel::answer_informational(IkeSa& sa, const Header& h, const Payloads& p) {
  bool delete_ike = false;
  uint8_t ours[4 * 16];
  uint32_t our_count = 0;
  ConstByteView cookie2;
  Gateway redirect;
  bool redirected = false;
  for (uint32_t i = 0; i < p.count; ++i) {
    // MOBIKE (RFC 4555 3.6, 3.7): a COOKIE2 is copied into the answer as it is (a return routability check); a new list of the
    // server's other addresses replaces the old one.
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyCookie2 && n.data.size() >= 8 && n.data.size() <= 64) cookie2 = n.data;
    // RFC 5685 5: a gateway-initiated redirect names the new gateway and carries no nonce.
    if (n.type == kNotifyRedirect && !redirected) redirected = parse_gateway(n.data, &redirect) && redirect.nonce.empty();
  }
  if (mobike_) note_mobike(p);
  for (uint32_t i = 0; i < p.count; ++i) {
    if (p.items[i].type != kPayloadDelete) continue;
    ByteReader r(p.items[i].body);
    const uint8_t protocol = r.u8(), spi_bytes = r.u8();
    const uint16_t count = r.be16();
    if (!r.ok()) continue;
    if (protocol == kProtocolIke) {
      delete_ike = true;
      continue;
    }
    if (protocol != kProtocolEsp || spi_bytes != 4) continue;
    for (uint32_t k = 0; k < count; ++k) {
      const uint32_t spi = r.be32();
      if (!r.ok()) break;
      ChildSa* c = find_child_out(spi);
      if (!c) continue;
      if (our_count < 16) put32(ours + 4 * our_count++, c->in.spi());
      remove_child(c);
    }
  }
  build_.clear();
  ChainBuilder chain(build_);
  if (our_count) {
    uint8_t head[4] = {kProtocolEsp, 4, 0, 0};
    put16(head + 2, our_count);
    if (!chain.add2(kPayloadDelete, ConstByteView(head), ConstByteView(ours, 4 * our_count))) return;
  }
  if (!cookie2.empty() && (!build_notify(&body_, 0, {}, kNotifyCookie2, cookie2) || !chain.add(kPayloadNotify, body_.view()))) [[unlikely]] return;
  (void)respond(sa, h, chain.first(), build_.view());
  if (delete_ike) {
    if (&sa == old_ike_.get()) {
      if (pending_.sa == &sa) pending_.purpose = Purpose::None;
      want_delete_old_ike_ = false;
      old_ike_ = UniquePointer<IkeSa>();
    } else if (&sa == ike_.get()) {
      closed("IKEv2: the server closed the connection");
    }
    return;
  }
  if (redirected && redirect_wanted_ && &sa == ike_.get() && state_ == TunnelState::Up && !stopping_) {
    // Acknowledged above; the SAs with this gateway go (RFC 5685 5), and the connection is made again with the new one.
    (void)send_delete_ike(*ike_);
    follow_redirect(redirect);
    return;
  }
  if (!current_) {
    // (A replaced SA's successor may already be current; otherwise pick any that is left, or make a new one.)
    for (UniquePointer<ChildSa>& c : children_)
      if (c) current_ = c.get();
    if (!current_ && state_ == TunnelState::Up && !stopping_) want_create_child_ = true;
  }
}

void Ikev2Tunnel::answer_create_child(IkeSa& sa, const Header& h, const Payloads& p) {
  if (&sa != ike_.get() || state_ != TunnelState::Up) {
    (void)respond_notify(sa, h, kNotifyTemporaryFailure, {});
    return;
  }
  const Payload* sap = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  ProposalsIn in;
  if (!sap || !nonce || nonce->body.size() < 16 || nonce->body.size() > 256 || !parse_sa(sap->body, &in) || in.count == 0) {
    (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
    return;
  }
  // A collision with a rekey of this end's (RFC 7296 2.25), also one in its IKE_FOLLOWUP_KE exchanges (RFC 9370 2.2.4): the server is
  // asked to try again later.
  if (pending_.purpose == Purpose::RekeyIke || pending_.purpose == Purpose::RekeyChild || pending_.purpose == Purpose::CreateChild ||
      pending_.purpose == Purpose::FollowupKe || followup_) {
    (void)respond_notify(sa, h, kNotifyTemporaryFailure, {});
    return;
  }
  uint8_t nr[kNonceBytes];
  if (!env_.random->fill(ByteView(nr))) [[unlikely]] return;
  // (A new CREATE_CHILD_SA of the server's ends any series of its own that was still waiting.)
  answering_ = UniquePointer<Followup>();
  // The material for the new SA's keys, and the link of the first IKE_FOLLOWUP_KE when additional key exchanges were chosen.
  UniquePointer<Followup> f = UniquePointer<Followup>::make(alloc_);
  if (!f) [[unlikely]] return;
  KeyExchange dh;
  uint8_t shared[kMaxDhSharedBytes];
  uint32_t shared_bytes = 0;
  auto key_exchange = [&](DhGroup group) -> bool {   // false: answered with an error
    if (!ke || ke->body.size() < 4) {
      (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
      return false;
    }
    if (get16(ke->body.data()) != static_cast<uint32_t>(group)) {
      uint8_t g[2];
      put16(g, static_cast<uint32_t>(group));
      (void)respond_notify(sa, h, kNotifyInvalidKePayload, ConstByteView(g));
      return false;
    }
    // (A group's value off the curve or out of range, or an ML-KEM encapsulation key that fails FIPS 203 7.2's checks: INVALID_SYNTAX,
    // as draft-ietf-ipsecme-ikev2-mlkem 2.2 says; ML-KEM encapsulates with fresh randomness each time, its section 3.)
    if (!dh.respond(static_cast<uint16_t>(group), *env_.random, ke->body.subview(4), ByteView(shared))) {
      (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
      return false;
    }
    shared_bytes = dh.shared_bytes();
    return true;
  };
  if (in.items[0].protocol == kProtocolIke) {
    Suite suite;
    const ProposalIn* chosen = nullptr;
    if (!select_proposal(in, kProtocolIke, ike_proposals_, true, &suite, &chosen) || chosen->spi_bytes != 8) {
      (void)respond_notify(sa, h, kNotifyNoProposalChosen, {});
      return;
    }
    if (!key_exchange(suite.group)) return;
    const bool begun = f->begin(ConstByteView(shared, shared_bytes), nonce->body, ConstByteView(nr));
    wipe_bytes(ByteView(shared));
    if (!begun) [[unlikely]] return;
    uint64_t their = 0;
    for (uint32_t i = 0; i < 8; ++i) their = (their << 8) | chosen->spi[i];
    f->ike = true;
    f->suite = suite;
    f->spi_i = their;
    f->spi_r = new_spi64();
    f->next = next_additional_ke(suite, 0);
    const bool more = f->next < kMaxAdditionalKe;
    if (more) {
      f->link_bytes = kFollowupLinkBytes;
      if (!env_.random->fill(ByteView(f->link).first(kFollowupLinkBytes))) [[unlikely]] return;
    }
    build_.clear();
    ChainBuilder chain(build_);
    uint8_t spi[8];
    put64(spi, f->spi_r);
    uint8_t ke_head[4] = {0, 0, 0, 0};
    put16(ke_head, static_cast<uint32_t>(suite.group));
    if (!build_sa_chosen(&body_, kProtocolIke, chosen->number, suite, ConstByteView(spi), true) || !chain.add(kPayloadSa, body_.view()) ||
        !chain.add(kPayloadNonce, ConstByteView(nr)) || !chain.add2(kPayloadKe, ConstByteView(ke_head), dh.public_value()))
      return;
    if (more && (!build_notify(&body_, 0, {}, kNotifyAdditionalKeyExchange, ConstByteView(f->link, f->link_bytes)) || !chain.add(kPayloadNotify, body_.view())))
      [[unlikely]] return;
    if (!respond(sa, h, chain.first(), build_.view())) return;
    if (more) {
      f->deadline_ms = env_.transport->now_ms() + kFollowupStateMs;
      answering_ = util::move(f);
      return;
    }
    finish_answer_ike(*f);
    return;
  }
  // A CHILD SA: only the rekeying of one (an additional SA is not taken).
  const ChildSa* old = nullptr;
  bool rekey = false;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || n.type != kNotifyRekeySa) continue;
    rekey = true;
    if (n.protocol == kProtocolEsp && n.spi.size() == 4) old = find_child_out(get32(n.spi.data()));
  }
  if (!rekey) {
    (void)respond_notify(sa, h, kNotifyNoAdditionalSas, {});
    return;
  }
  if (!old) {
    (void)respond_notify(sa, h, kNotifyChildSaNotFound, {});
    return;
  }
  const Payload* tsi = p.find(kPayloadTsi);
  const Payload* tsr = p.find(kPayloadTsr);
  // The server is the initiator of this exchange: its TSi is the server's side, its TSr this end's.
  TrafficSelectors server_side, our_side;
  if (!tsi || !tsr || !parse_ts(tsi->body, &server_side) || !parse_ts(tsr->body, &our_side)) {
    (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
    return;
  }
  Suite suite;
  const ProposalIn* chosen = nullptr;
  if (!select_proposal(in, kProtocolEsp, esp_proposals_, ke != nullptr, &suite, &chosen) || chosen->spi_bytes != 4) {
    (void)respond_notify(sa, h, kNotifyNoProposalChosen, {});
    return;
  }
  if (ke && !key_exchange(suite.group)) return;
  // IPComp: the server's offers (one notify per transform, RFC 7296 2.22); this end takes the one it prefers, when the profile wants
  // compression.
  uint16_t their_cpi = 0;
  uint8_t transform = 0;
  for (uint32_t k = 0; k < ipcomp_transform_count_ && ipcomp_wanted_ && !their_cpi; ++k)
    for (uint32_t i = 0; i < p.count && !their_cpi; ++i) {
      Notify n;
      if (p.items[i].type == kPayloadNotify && parse_notify(p.items[i].body, &n) && n.type == kNotifyIpcompSupported && n.data.size() == 3 &&
          n.data[2] == ipcomp_transforms_[k] && get16(n.data.data()) != 0) {
        their_cpi = static_cast<uint16_t>(get16(n.data.data()));
        transform = n.data[2];
      }
    }
  const uint16_t our_cpi = their_cpi ? new_cpi() : 0;
  const uint32_t our_spi = new_spi32();
  const bool begun = f->begin(ConstByteView(shared, shared_bytes), nonce->body, ConstByteView(nr));
  wipe_bytes(ByteView(shared));
  if (!begun) [[unlikely]] return;
  f->suite = suite;
  f->our_spi = our_spi;
  f->their_spi = get32(chosen->spi);
  f->our_cpi = our_cpi;
  f->their_cpi = their_cpi;
  f->transform = transform;
  f->ours = our_side;
  f->theirs = server_side;
  f->next = next_additional_ke(suite, 0);
  const bool more = ke && f->next < kMaxAdditionalKe;
  if (more) {
    f->link_bytes = kFollowupLinkBytes;
    if (!env_.random->fill(ByteView(f->link).first(kFollowupLinkBytes))) [[unlikely]] return;
  }
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t spi[4];
  put32(spi, our_spi);
  uint8_t ipcomp_answer[3] = {0, 0, transform};
  put16(ipcomp_answer, our_cpi);
  bool ok = (!our_cpi || (build_notify(&body_, 0, {}, kNotifyIpcompSupported, ConstByteView(ipcomp_answer)) && chain.add(kPayloadNotify, body_.view()))) &&
            build_sa_chosen(&body_, kProtocolEsp, chosen->number, suite, ConstByteView(spi), ke != nullptr) && chain.add(kPayloadSa, body_.view()) &&
            chain.add(kPayloadNonce, ConstByteView(nr));
  if (ke) {
    uint8_t ke_head[4] = {0, 0, 0, 0};
    put16(ke_head, static_cast<uint32_t>(suite.group));
    ok = ok && chain.add2(kPayloadKe, ConstByteView(ke_head), dh.public_value());
  }
  ok = ok && chain.add(kPayloadTsi, tsi->body) && chain.add(kPayloadTsr, tsr->body);
  if (more) ok = ok && build_notify(&body_, 0, {}, kNotifyAdditionalKeyExchange, ConstByteView(f->link, f->link_bytes)) && chain.add(kPayloadNotify, body_.view());
  if (!ok || !respond(sa, h, chain.first(), build_.view())) return;
  if (more) {
    f->deadline_ms = env_.transport->now_ms() + kFollowupStateMs;
    answering_ = util::move(f);
    return;
  }
  finish_answer_child(*f);
}

void Ikev2Tunnel::finish_answer_ike(Followup& f) {
  UniquePointer<IkeSa> fresh = UniquePointer<IkeSa>::make(alloc_, alloc_);
  if (!fresh) [[unlikely]] return;
  fresh->spi_i = f.spi_i;
  fresh->spi_r = f.spi_r;
  fresh->initiator = false;
  fresh->suite = f.suite;
  // SKEYSEED = prf(SK_d (old), g^ir (new) | Ni | Nr [| SK(1) | ... | SK(n)]), with the old SA's PRF (RFC 7296 2.18, RFC 9370 2.2.4).
  if (!derive_ike(*fresh, ike_->suite.prf, ConstByteView(ike_->sk_d, ike_->prf_bytes), f.material(), {}, {}, f.ni(), f.nr())) [[unlikely]] return;
  // The old SA stays until the server deletes it; this end's requests move to the new one.
  if (pending_.purpose != Purpose::None && pending_.sa == ike_.get()) pending_.purpose = Purpose::None;
  old_ike_ = util::move(ike_);
  ike_ = util::move(fresh);
  ike_->next_request_id = 0;
  ike_rekey_at_ms_ = ike_rekey_s_ ? env_.transport->now_ms() + jittered(ike_rekey_s_) : 0;
  ++stats_.rekeys;
  Line l;
  l << "IKEv2: the server rekeyed the IKE SA (" << encryption_name(f.suite.encryption, f.suite.key_bits) << ", " << dh_name(f.suite.group);
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
    if (f.suite.addke[x] != ikev2_id::kKeNone) l << " + " << ke_method_name(f.suite.addke[x]);
  l << ")";
  log(l.view());
}

void Ikev2Tunnel::finish_answer_child(Followup& f) {
  ChildSa* child = install_child_keys(f.suite, f.our_spi, f.their_spi, false, f.material());
  if (!child) [[unlikely]] return;
  if (f.our_cpi && !use_ipcomp(child, f.our_cpi, f.their_cpi, f.transform)) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  current_ = child;
  tsi_ = f.ours;
  tsr_ = f.theirs;
  update_mtu();
  ++stats_.rekeys;
  Line l;
  l << "IKEv2: the server rekeyed the ESP SA; in 0x";
  l.hex(f.our_spi, 8) << " out 0x";
  l.hex(f.their_spi, 8);
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
    if (f.suite.addke[x] != ikev2_id::kKeNone) l << " + " << ke_method_name(f.suite.addke[x]);
  log(l.view());
}

// The server's IKE_FOLLOWUP_KE (RFC 9370 2.2.4): the next additional key exchange of a CREATE_CHILD_SA this end answered, named by the
// link this end gave. An unknown link, or a series that waited too long, is answered with STATE_NOT_FOUND; a KE that is not the method
// negotiated for this exchange, or a value that fails its checks, with INVALID_SYNTAX, and the series is dropped.
void Ikev2Tunnel::answer_followup(IkeSa& sa, const Header& h, const Payloads& p) {
  const uint64_t now = env_.transport->now_ms();
  if (answering_ && now >= answering_->deadline_ms) answering_ = UniquePointer<Followup>();
  ConstByteView link;
  bool have_link = false;
  for (uint32_t i = 0; i < p.count && !have_link; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || n.type != kNotifyAdditionalKeyExchange) continue;
    link = n.data;
    have_link = true;
  }
  if (!answering_ || &sa != ike_.get() || !have_link || link.size() != answering_->link_bytes ||
      !crypto::equal_constant_time(link.data(), answering_->link, answering_->link_bytes)) {
    (void)respond_notify(sa, h, kNotifyStateNotFound, {});
    return;
  }
  Followup& f = *answering_;
  const uint16_t method = f.suite.addke[f.next];
  const Payload* ke = p.find(kPayloadKe);
  uint8_t shared[KeyExchange::kMaxSharedBytes];
  const bool agreed = ke && p.count_of(kPayloadKe) == 1 && ke->body.size() >= 4 && get16(ke->body.data()) == method &&
                      f.ke.respond(method, *env_.random, ke->body.subview(4), ByteView(shared)) && f.add(ConstByteView(shared, f.ke.shared_bytes()));
  wipe_bytes(ByteView(shared));
  if (!agreed) [[unlikely]] {
    Line l;
    l << "IKEv2: the server's additional key exchange ";
    l.num(f.next + 1) << " (" << ke_method_name(method) << ") is invalid; its " << (f.ike ? "IKE" : "ESP") << " rekey is dropped";
    log(l.view());
    answering_ = UniquePointer<Followup>();
    (void)respond_notify(sa, h, kNotifyInvalidSyntax, {});
    return;
  }
  f.next = next_additional_ke(f.suite, f.next + 1);
  const bool more = f.next < kMaxAdditionalKe;
  if (more && !env_.random->fill(ByteView(f.link).first(f.link_bytes))) [[unlikely]] {
    answering_ = UniquePointer<Followup>();
    return;
  }
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, method);
  bool ok = chain.add2(kPayloadKe, ConstByteView(ke_head), f.ke.public_value());
  if (more) ok = ok && build_notify(&body_, 0, {}, kNotifyAdditionalKeyExchange, ConstByteView(f.link, f.link_bytes)) && chain.add(kPayloadNotify, body_.view());
  ok = ok && respond(sa, h, chain.first(), build_.view());
  f.ke.wipe();
  if (!ok) [[unlikely]] {
    answering_ = UniquePointer<Followup>();
    return;
  }
  if (more) {
    f.deadline_ms = now + kFollowupStateMs;
    return;
  }
  UniquePointer<Followup> done = util::move(answering_);
  if (done->ike) finish_answer_ike(*done);
  else finish_answer_child(*done);
}

// ---------------------------------------------------------------- rekeying, liveness, deletion

bool Ikev2Tunnel::start_rekey_child(bool create) {
  if (!create && !current_) return false;
  pending_.new_spi = new_spi32();
  pending_.old_spi = create ? 0 : current_->in.spi();
  if (!env_.random->fill(ByteView(pending_.nonce))) [[unlikely]] return false;
  DhGroup group = DhGroup::None;
  if (pfs_) {
    for (uint32_t i = 0; i < esp_proposals_.count && group == DhGroup::None; ++i)
      if (esp_proposals_.items[i].group_count) group = esp_proposals_.items[i].groups[0];
    if (child_group_ != DhGroup::None) group = child_group_;
    if (!pending_.dh.generate(static_cast<uint16_t>(group), *env_.random)) [[unlikely]] return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  bool ok = true;
  if (!create) {
    uint8_t old[4];
    put32(old, pending_.old_spi);
    ok &= build_notify(&body_, kProtocolEsp, ConstByteView(old), kNotifyRekeySa, {}) && chain.add(kPayloadNotify, body_.view());
  }
  pending_.new_cpi = 0;
  if (ipcomp_wanted_) {
    pending_.new_cpi = new_cpi();
    ok &= pending_.new_cpi && offer_ipcomp(chain, pending_.new_cpi);
  }
  uint8_t spi[4];
  put32(spi, pending_.new_spi);
  ok &= build_sa(&body_, kProtocolEsp, esp_proposals_, ConstByteView(spi), pfs_, pfs_) && chain.add(kPayloadSa, body_.view());
  ok &= chain.add(kPayloadNonce, ConstByteView(pending_.nonce));
  if (pfs_) {
    uint8_t ke_head[4] = {0, 0, 0, 0};
    put16(ke_head, static_cast<uint32_t>(group));
    ok &= chain.add2(kPayloadKe, ConstByteView(ke_head), pending_.dh.public_value());
  }
  ok &= build_ts(&body_, tsi_) && chain.add(kPayloadTsi, body_.view()) && build_ts(&body_, tsr_) && chain.add(kPayloadTsr, body_.view());
  if (!ok) [[unlikely]] return false;
  const Purpose purpose = state_ != TunnelState::Up && create ? Purpose::FirstChild : create ? Purpose::CreateChild : Purpose::RekeyChild;
  return send_request(*ike_, purpose, kExchangeCreateChild, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_rekey_child_response(const Payloads& p) {
  const bool create = pending_.old_spi == 0;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    bool again_now = false;
    if (n.type == kNotifyInvalidKePayload && n.data.size() == 2 && pfs_) {
      // Ask again with the group the server wants, if it was offered.
      const DhGroup wanted = static_cast<DhGroup>(get16(n.data.data()));
      for (uint32_t k = 0; k < esp_proposals_.count; ++k)
        for (uint32_t g = 0; g < esp_proposals_.items[k].group_count; ++g)
          if (esp_proposals_.items[k].groups[g] == wanted && child_group_ != wanted) {
            child_group_ = wanted;
            again_now = true;
          }
    }
    Line l;
    l << "IKEv2: the server refused to " << (create ? "create" : "rekey") << " the ESP SA (" << notify_name(n.type) << "); trying again "
      << (again_now ? "with its group" : "later");
    log(l.view());
    pending_.dh.wipe();
    if (create) want_create_child_ = true;
    else if (current_) current_->rekey_at_ms = env_.transport->now_ms() + (again_now ? 0 : 10000);
    return;
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!sa || !nonce || nonce->body.size() < 16 || nonce->body.size() > 256 || !parse_sa(sa->body, &in) ||
      !accept_chosen(in, kProtocolEsp, esp_proposals_, pfs_, &suite, spi, &spi_bytes, pfs_) || spi_bytes != 4) {
    fail(TunnelError::Protocol, "the server's answer to an ESP rekey is malformed");
    return;
  }
  uint8_t shared[kMaxDhSharedBytes];
  uint32_t shared_bytes = 0;
  if (pfs_) {
    shared_bytes = pending_.dh.shared_bytes();
    if (!ke || ke->body.size() < 4 || get16(ke->body.data()) != static_cast<uint32_t>(suite.group) || static_cast<uint16_t>(suite.group) != pending_.dh.method() ||
        !pending_.dh.complete(ke->body.subview(4), ByteView(shared))) {
      abandon_ike("the server's key exchange for an ESP rekey is invalid");
      return;
    }
    pending_.dh.wipe();
  }
  uint16_t their_cpi = 0;
  uint8_t transform = 0;
  const int compression = ipcomp_chosen(p, &their_cpi, &transform);
  if (compression < 0 || (compression > 0 && !pending_.new_cpi)) {
    wipe_bytes(ByteView(shared));
    fail(TunnelError::Protocol, "the server chose an IP compression that was not offered");
    return;
  }
  UniquePointer<Followup> f = UniquePointer<Followup>::make(alloc_);
  const bool begun = f && f->begin(ConstByteView(shared, shared_bytes), ConstByteView(pending_.nonce), nonce->body);
  wipe_bytes(ByteView(shared));
  if (!begun) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  f->create = create;
  f->suite = suite;
  f->our_spi = pending_.new_spi;
  f->their_spi = get32(spi);
  f->old_spi = pending_.old_spi;
  f->our_cpi = compression > 0 ? pending_.new_cpi : 0;
  f->their_cpi = compression > 0 ? their_cpi : 0;
  f->transform = transform;
  f->ours = tsi_;
  f->theirs = tsr_;
  if (const Payload* tsi = p.find(kPayloadTsi)) (void)parse_ts(tsi->body, &f->ours);
  if (const Payload* tsr = p.find(kPayloadTsr)) (void)parse_ts(tsr->body, &f->theirs);
  start_followup(util::move(f), p);
}

void Ikev2Tunnel::finish_rekey_child(Followup& f) {
  if (f.first) {
    finish_first_child(f);
    return;
  }
  ChildSa* child = install_child_keys(f.suite, f.our_spi, f.their_spi, true, f.material());
  if (!child) [[unlikely]] {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return;
  }
  if (f.our_cpi && !use_ipcomp(child, f.our_cpi, f.their_cpi, f.transform)) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  tsi_ = f.ours;
  tsr_ = f.theirs;
  current_ = child;
  update_mtu();
  followup_failures_ = 0;
  if (!f.create) {
    want_delete_child_ = f.old_spi;
    ++stats_.rekeys;
  }
  Line l;
  l << "IKEv2: ESP SA " << (f.create ? "created" : "rekeyed") << "; in 0x";
  l.hex(child->in.spi(), 8) << " out 0x";
  l.hex(child->out.spi(), 8);
  if (pfs_) l << ", PFS " << dh_name(f.suite.group);
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
    if (f.suite.addke[x] != ikev2_id::kKeNone) l << " + " << ke_method_name(f.suite.addke[x]);
  if (child->cpi_out) l << ", IPComp " << ipcomp_name(child->ipcomp);
  log(l.view());
}

// The answer to the CREATE_CHILD_SA after a childless IKE_AUTH (RFC 6023): the first ESP SA, with the configuration IKE_AUTH gave.
void Ikev2Tunnel::handle_first_child_response(const Payloads& p) {
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    if (n.type == kNotifyInvalidKePayload && n.data.size() == 2 && pfs_) {
      const DhGroup wanted = static_cast<DhGroup>(get16(n.data.data()));
      bool offered = false;
      for (uint32_t k = 0; k < esp_proposals_.count; ++k)
        for (uint32_t g = 0; g < esp_proposals_.items[k].group_count; ++g) offered |= esp_proposals_.items[k].groups[g] == wanted;
      if (offered && child_group_ != wanted) {
        child_group_ = wanted;
        pending_.dh.wipe();
        if (!start_rekey_child(true)) [[unlikely]] fail(TunnelError::Internal, "out of memory");
        return;
      }
    }
    Line l;
    l << "the server did not set up the tunnel: " << notify_name(n.type);
    fail(n.type == kNotifyNoProposalChosen || n.type == kNotifyInvalidKePayload ? TunnelError::Unsupported : TunnelError::Protocol, l.view());
    return;
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  const Payload* tsi = p.find(kPayloadTsi);
  const Payload* tsr = p.find(kPayloadTsr);
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!sa || !nonce || nonce->body.size() < 16 || nonce->body.size() > 256 || !parse_sa(sa->body, &in) ||
      !accept_chosen(in, kProtocolEsp, esp_proposals_, pfs_, &suite, spi, &spi_bytes, pfs_) || spi_bytes != 4) [[unlikely]] {
    fail(TunnelError::Protocol, "the server's answer creating the first ESP SA is malformed");
    return;
  }
  if (!tsi || !tsr || !parse_ts(tsi->body, &tsi_) || !parse_ts(tsr->body, &tsr_) || tsi_.count == 0 || tsr_.count == 0) [[unlikely]] {
    fail(TunnelError::Protocol, "the server's traffic selectors are malformed");
    return;
  }
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type == kPayloadNotify && parse_notify(p.items[i].body, &n) && n.type == kNotifyUseTransportMode) [[unlikely]] {
      fail(TunnelError::Protocol, "the server set up transport mode, not a tunnel");
      return;
    }
  }
  uint8_t shared[kMaxDhSharedBytes];
  uint32_t shared_bytes = 0;
  if (pfs_) {
    shared_bytes = pending_.dh.shared_bytes();
    if (!ke || ke->body.size() < 4 || get16(ke->body.data()) != static_cast<uint32_t>(suite.group) || static_cast<uint16_t>(suite.group) != pending_.dh.method() ||
        !pending_.dh.complete(ke->body.subview(4), ByteView(shared))) [[unlikely]] {
      pending_.dh.wipe();
      abandon_ike("the server's key exchange for the first ESP SA is invalid");
      return;
    }
    pending_.dh.wipe();
  }
  uint16_t their_cpi = 0;
  uint8_t transform = 0;
  const int compression = ipcomp_chosen(p, &their_cpi, &transform);
  if (compression < 0 || (compression > 0 && !pending_.new_cpi)) [[unlikely]] {
    wipe_bytes(ByteView(shared));
    fail(TunnelError::Protocol, "the server chose an IP compression that was not offered");
    return;
  }
  // (With additional key exchanges chosen, RFC 9370 2.2.4, the ESP SA follows their IKE_FOLLOWUP_KE exchanges: finish_rekey_child.)
  UniquePointer<Followup> f = UniquePointer<Followup>::make(alloc_);
  const bool begun = f && f->begin(ConstByteView(shared, shared_bytes), ConstByteView(pending_.nonce), nonce->body);
  wipe_bytes(ByteView(shared));
  if (!begun) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  f->first = f->create = true;
  f->suite = suite;
  f->our_spi = pending_.new_spi;
  f->their_spi = get32(spi);
  f->our_cpi = compression > 0 ? pending_.new_cpi : 0;
  f->their_cpi = compression > 0 ? their_cpi : 0;
  f->transform = transform;
  f->ours = tsi_;
  f->theirs = tsr_;
  start_followup(util::move(f), p);
}

// The first ESP SA after a childless IKE_AUTH, once its keys are known (handle_first_child_response, or the last IKE_FOLLOWUP_KE).
void Ikev2Tunnel::finish_first_child(Followup& f) {
  ChildSa* child = install_child_keys(f.suite, f.our_spi, f.their_spi, true, f.material());
  if (!child) [[unlikely]] {
    fail(TunnelError::Internal, "the ESP keys could not be made");
    return;
  }
  if (f.our_cpi && !use_ipcomp(child, f.our_cpi, f.their_cpi, f.transform)) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  const Suite suite = f.suite;
  (void)connected(child, suite, first_addresses_);
}

bool Ikev2Tunnel::start_rekey_ike() {
  pending_.new_ike_spi = new_spi64();
  if (!env_.random->fill(ByteView(pending_.nonce))) [[unlikely]] return false;
  const DhGroup group = group_ != DhGroup::None ? group_ : ike_->suite.group;
  if (!pending_.dh.generate(static_cast<uint16_t>(group), *env_.random)) [[unlikely]] return false;
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t spi[8];
  put64(spi, pending_.new_ike_spi);
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, static_cast<uint32_t>(group));
  if (!build_sa(&body_, kProtocolIke, ike_proposals_, ConstByteView(spi), true, true) || !chain.add(kPayloadSa, body_.view()) ||
      !chain.add(kPayloadNonce, ConstByteView(pending_.nonce)) || !chain.add2(kPayloadKe, ConstByteView(ke_head), pending_.dh.public_value()))
    [[unlikely]] return false;
  return send_request(*ike_, Purpose::RekeyIke, kExchangeCreateChild, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_rekey_ike_response(const Payloads& p) {
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    pending_.dh.wipe();
    bool offered = false;
    const DhGroup wanted = n.data.size() == 2 ? static_cast<DhGroup>(get16(n.data.data())) : DhGroup::None;
    for (uint32_t k = 0; k < ike_proposals_.count; ++k)
      for (uint32_t g = 0; g < ike_proposals_.items[k].group_count; ++g) offered |= ike_proposals_.items[k].groups[g] == wanted;
    if (n.type == kNotifyInvalidKePayload && offered && wanted != group_) {
      // (RFC 7296 1.3: the KE again with the group, or ML-KEM, that the server names, if this end offered it)
      group_ = wanted;
      ike_rekey_at_ms_ = env_.transport->now_ms();
    } else {
      ike_rekey_at_ms_ = env_.transport->now_ms() + 10000;
    }
    Line l;
    l << "IKEv2: the server refused to rekey the IKE SA (" << notify_name(n.type) << "); trying again";
    log(l.view());
    return;
  }
  const Payload* sa = p.find(kPayloadSa);
  const Payload* nonce = p.find(kPayloadNonce);
  const Payload* ke = p.find(kPayloadKe);
  ProposalsIn in;
  Suite suite;
  uint8_t spi[8];
  uint8_t spi_bytes = 0;
  if (!sa || !nonce || !ke || nonce->body.size() < 16 || nonce->body.size() > 256 || ke->body.size() < 4 || !parse_sa(sa->body, &in) ||
      !accept_chosen(in, kProtocolIke, ike_proposals_, true, &suite, spi, &spi_bytes, true) || spi_bytes != 8 || static_cast<uint16_t>(suite.group) != pending_.dh.method() ||
      get16(ke->body.data()) != static_cast<uint32_t>(suite.group)) {
    fail(TunnelError::Protocol, "the server's answer to an IKE rekey is malformed");
    return;
  }
  uint8_t shared[kMaxDhSharedBytes];
  const uint32_t shared_bytes = pending_.dh.shared_bytes();
  if (!pending_.dh.complete(ke->body.subview(4), ByteView(shared))) {
    pending_.dh.wipe();
    abandon_ike("the server's key exchange for an IKE rekey is invalid");
    return;
  }
  pending_.dh.wipe();
  UniquePointer<Followup> f = UniquePointer<Followup>::make(alloc_);
  const bool begun = f && f->begin(ConstByteView(shared, shared_bytes), ConstByteView(pending_.nonce), nonce->body);
  wipe_bytes(ByteView(shared));
  if (!begun) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  f->ike = true;
  f->suite = suite;
  f->spi_i = pending_.new_ike_spi;
  f->spi_r = (uint64_t{get32(spi)} << 32) | get32(spi + 4);
  start_followup(util::move(f), p);
}

void Ikev2Tunnel::finish_rekey_ike(Followup& f) {
  UniquePointer<IkeSa> fresh = UniquePointer<IkeSa>::make(alloc_, alloc_);
  if (!fresh) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return;
  }
  fresh->spi_i = f.spi_i;
  fresh->spi_r = f.spi_r;
  fresh->initiator = true;
  fresh->suite = f.suite;
  // SKEYSEED = prf(SK_d (old), g^ir (new) | Ni | Nr [| SK(1) | ... | SK(n)]) (RFC 7296 2.18, RFC 9370 2.2.4).
  if (!derive_ike(*fresh, ike_->suite.prf, ConstByteView(ike_->sk_d, ike_->prf_bytes), f.material(), {}, {}, f.ni(), f.nr())) [[unlikely]] {
    fail(TunnelError::Internal, "the IKE keys could not be made");
    return;
  }
  old_ike_ = util::move(ike_);
  ike_ = util::move(fresh);
  ike_->next_request_id = 0;
  want_delete_old_ike_ = true;
  ike_rekey_at_ms_ = ike_rekey_s_ ? env_.transport->now_ms() + jittered(ike_rekey_s_) : 0;
  followup_failures_ = 0;
  ++stats_.rekeys;
  Line l;
  l << "IKEv2: IKE SA rekeyed (" << encryption_name(f.suite.encryption, f.suite.key_bits) << ", " << dh_name(f.suite.group);
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
    if (f.suite.addke[x] != ikev2_id::kKeNone) l << " + " << ke_method_name(f.suite.addke[x]);
  l << ")";
  log(l.view());
}

// After the answer to this end's CREATE_CHILD_SA: the new SA at once, or first the additional key exchanges the server chose, one
// IKE_FOLLOWUP_KE each in the order of their types, the first carrying the link of the server's ADDITIONAL_KEY_EXCHANGE (RFC 9370 2.2.4).
void Ikev2Tunnel::start_followup(UniquePointer<Followup> f, const Payloads& p) {
  f->next = next_additional_ke(f->suite, 0);
  if (f->next >= kMaxAdditionalKe) {
    if (f->ike) finish_rekey_ike(*f);
    else finish_rekey_child(*f);
    return;
  }
  followup_ = util::move(f);
  if (!followup_->take_link(p)) [[unlikely]] {
    followup_failed("the server chose additional key exchanges but named no IKE_FOLLOWUP_KE (ADDITIONAL_KEY_EXCHANGE)");
    return;
  }
  (void)send_followup();
}

bool Ikev2Tunnel::send_followup() {
  Followup& f = *followup_;
  if (!f.ke.generate(f.suite.addke[f.next], *env_.random)) [[unlikely]] {
    fail(TunnelError::Internal, "no key for the additional key exchange");
    return false;
  }
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t ke_head[4] = {0, 0, 0, 0};
  put16(ke_head, f.ke.method());
  if (!chain.add2(kPayloadKe, ConstByteView(ke_head), f.ke.public_value()) ||
      !build_notify(&body_, 0, {}, kNotifyAdditionalKeyExchange, ConstByteView(f.link, f.link_bytes)) || !chain.add(kPayloadNotify, body_.view()))
    [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  return send_request(*ike_, Purpose::FollowupKe, kExchangeFollowupKe, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_followup_response(const Payloads& p) {
  if (!followup_) [[unlikely]] return;
  Followup& f = *followup_;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n) || !notify_is_error(n.type)) continue;
    // (STATE_NOT_FOUND: the server dropped the series, RFC 9370 2.2.4; any other error ends it the same way)
    Line why;
    why << "the server answered " << notify_name(n.type);
    followup_failed(why.view());
    return;
  }
  // RFC 9370 2.2.4: exactly one KE, of the method negotiated for this exchange.
  const Payload* ke = p.find(kPayloadKe);
  if (!ke || p.count_of(kPayloadKe) != 1 || ke->body.size() < 4 || get16(ke->body.data()) != f.ke.method() || ke->body.size() - 4 != f.ke.peer_bytes())
    [[unlikely]] {
    // draft-ietf-ipsecme-ikev2-mlkem 2.2: an ML-KEM ciphertext that fails FIPS 203 7.3's check (its length) in IKE_FOLLOWUP_KE ends the
    // IKE SA, which is deleted; anything else drops this series, which is made again.
    if (ke && p.count_of(kPayloadKe) == 1 && ke->body.size() >= 4 && get16(ke->body.data()) == f.ke.method() && ke_is_mlkem(f.ke.method())) {
      followup_ = UniquePointer<Followup>();
      abandon_ike("the server's ML-KEM ciphertext in IKE_FOLLOWUP_KE has the wrong length");
      return;
    }
    followup_failed("the server's key exchange is malformed");
    return;
  }
  uint8_t shared[KeyExchange::kMaxSharedBytes];
  const uint16_t method = f.ke.method();
  const bool kept = f.ke.complete(ke->body.subview(4), ByteView(shared)) && f.add(ConstByteView(shared, f.ke.shared_bytes()));
  wipe_bytes(ByteView(shared));
  f.ke.wipe();
  if (!kept) [[unlikely]] {
    followup_failed("the server's key exchange value is invalid");
    return;
  }
  Line l;
  l << "IKEv2: additional key exchange ";
  l.num(f.next + 1) << " (" << ke_method_name(method) << ") of the " << (f.ike ? "IKE" : "ESP") << " rekey done";
  log(l.view());
  f.next = next_additional_ke(f.suite, f.next + 1);
  if (f.next < kMaxAdditionalKe) {
    if (!f.take_link(p)) [[unlikely]] {
      followup_failed("the server named no next IKE_FOLLOWUP_KE (ADDITIONAL_KEY_EXCHANGE)");
      return;
    }
    (void)send_followup();
    return;
  }
  UniquePointer<Followup> done = util::move(followup_);
  if (done->ike) finish_rekey_ike(*done);
  else finish_rekey_child(*done);
}

// This end's series failed (RFC 9370 2.2.4): it is dropped, and the rekey is tried again with a new CREATE_CHILD_SA; after
// kFollowupTries in a row the IKE SA is deleted.
void Ikev2Tunnel::followup_failed(StringView why) {
  if (!followup_) return;
  const bool ike = followup_->ike, create = followup_->create, first = followup_->first;
  followup_ = UniquePointer<Followup>();
  if (first) [[unlikely]] {
    // (still connecting: the connection fails)
    Line l;
    l << "the additional key exchanges of the first ESP SA failed (" << why << ")";
    fail(TunnelError::Protocol, l.view());
    return;
  }
  Line l;
  l << "IKEv2: the additional key exchanges of the " << (ike ? "IKE" : "ESP") << (create ? " SA creation" : " rekey") << " failed (" << why << ")";
  if (++followup_failures_ >= kFollowupTries) {
    l << "; giving up";
    log(l.view());
    // (the delete goes out first; the tunnel fails a moment later, once it has left)
    abandon_ike("the additional key exchanges of the rekeys keep failing (RFC 9370)");
    return;
  }
  l << "; trying again";
  log(l.view());
  const uint64_t now = env_.transport->now_ms();
  if (ike) ike_rekey_at_ms_ = now + 2000;
  else if (create) want_create_child_ = true;
  else if (current_) current_->rekey_at_ms = now + 2000;
}

void Ikev2Tunnel::abandon_ike(StringView why) {
  const uint64_t n = why.size() < sizeof give_up_why_ - 1 ? why.size() : sizeof give_up_why_ - 1;
  ArrayView<char>(give_up_why_, sizeof give_up_why_).first(n).copy_from(why.chars().first(n));
  give_up_why_[n] = 0;
  // (the delete goes out first; the tunnel fails a moment later, once it has left)
  if (ike_ && !give_up_at_ms_ && send_delete_ike(*ike_)) {
    give_up_at_ms_ = env_.transport->now_ms() + 200;
    return;
  }
  if (!give_up_at_ms_) fail(TunnelError::Protocol, why);
}

bool Ikev2Tunnel::send_delete_child(uint32_t inbound_spi) {
  build_.clear();
  ChainBuilder chain(build_);
  uint8_t d[8] = {kProtocolEsp, 4, 0, 1};
  put32(d + 4, inbound_spi);
  if (!chain.add(kPayloadDelete, ConstByteView(d))) [[unlikely]] return false;
  if (!send_request(*ike_, Purpose::DeleteChild, kExchangeInformational, chain.first(), build_.view())) return false;
  pending_.old_spi = inbound_spi;
  return true;
}

bool Ikev2Tunnel::send_delete_ike(IkeSa& sa) {
  build_.clear();
  ChainBuilder chain(build_);
  const uint8_t d[4] = {kProtocolIke, 0, 0, 0};
  return chain.add(kPayloadDelete, ConstByteView(d)) && send_request(sa, Purpose::DeleteIke, kExchangeInformational, chain.first(), build_.view());
}

void Ikev2Tunnel::timers() {
  const uint64_t now = env_.transport->now_ms();
  if (pending_.purpose != Purpose::None && now >= pending_.next_ms) {
    const bool handshake = pending_.purpose == Purpose::SaInit || pending_.purpose == Purpose::Intermediate || pending_.purpose == Purpose::Auth ||
                           pending_.purpose == Purpose::AuthFinal || pending_.purpose == Purpose::FirstChild;
    if (handshake) {
      if (pending_.purpose == Purpose::SaInit && tcp_mode_ == TcpMode::Fallback && !transport_.tcp() &&
          pending_.tries >= (retransmit_tries_ < kTcpFallbackTries ? retransmit_tries_ : kTcpFallbackTries)) {
        // RFC 9329 5.1: UDP got no answer after retransmissions: the same from the start over TCP, with a new SPI.
        Line l;
        l << "IKEv2: no answer over UDP; trying TCP port ";
        l.num(tcp_port_) << " (RFC 9329)";
        log(l.view());
        tcp_chosen_ = true;
        pending_.purpose = Purpose::None;
        transport_.close();
        begin_handshake();
        return;
      }
      if (pending_.tries >= retransmit_tries_) {
        if (pending_.purpose == Purpose::SaInit)
          fail(TunnelError::Unreachable, transport_.tcp() ? StringView("the server does not answer IKE over TCP") : StringView("the server does not answer IKE"));
        else fail(TunnelError::Timeout, "the server stopped answering during authentication");
        return;
      }
    } else if (now - pending_.first_ms >= dpd_timeout_ms_) {
      if (pending_.purpose == Purpose::DeleteIke && pending_.sa == old_ike_.get()) {
        pending_.purpose = Purpose::None;
        old_ike_ = UniquePointer<IkeSa>();
      } else if (stopping_) {
        closed("IKEv2: disconnected (the server did not confirm)");
        return;
      } else {
        fail(TunnelError::Timeout, "the server stopped answering (dead peer detection)");
        return;
      }
    }
    if (pending_.purpose != Purpose::None) {
      ++pending_.tries;
      const uint32_t shift = pending_.tries < 6 ? pending_.tries : 6;
      pending_.next_ms = now + (uint64_t{retransmit_ms_} << shift);
      // (MOBIKE, RFC 4555 3.5: an unanswered request also tries the server's other addresses, one per retransmission.)
      if (!handshake && mobike_ && !stopping_ && peer_address_count_ && pending_.sa == ike_.get() && pending_.tries >= kProbeAfterTries) {
        probe_next_address();
        if (tunnel_finished(state_)) return;
      }
      if (pending_.purpose == Purpose::UpdateAddresses && tcp_mode_ != TcpMode::Off && !transport_.tcp() && pending_.tries >= kTcpFallbackTries) {
        // RFC 9329 7.1: the address update got no answer over UDP: the same request over TCP (no new exchange); then another update
        // with NAT detection over the TCP ports.
        log("IKEv2: the address update got no answer over UDP; sending it over TCP (RFC 9329)");
        if (!transport_.open_tcp(*env_.transport, alloc_, transport_.server(), tcp_port_)) [[unlikely]] {
          fail(TunnelError::Internal, "no TCP connection for IKE");
          return;
        }
        tcp_chosen_ = tcp_nat_recheck_ = true;
      }
      send_datagrams(pending_.datagrams);
    }
  }
  if (transport_.tcp() && transport_.tcp_broken() && now >= tcp_retry_at_ms_) {
    // RFC 9329 6.1: the SAs stay; this end connects again, then sends the request that was waiting again (6.2), or an address update
    // (MOBIKE) or an empty INFORMATIONAL so that the server learns the new connection.
    if (tcp_failures_ >= retransmit_tries_) {
      fail(TunnelError::Unreachable, ike_ ? StringView("the TCP connection to the server keeps breaking") : StringView("the server does not take IKE over TCP"));
      return;
    }
    ++tcp_failures_;
    tcp_retry_at_ms_ = now + retransmit_ms_;
    if (!stopping_) log("IKEv2: the TCP connection broke; connecting again");
    if (!transport_.reconnect(*env_.transport)) [[unlikely]] {
      fail(TunnelError::Internal, "no TCP connection for IKE");
      return;
    }
    if (pending_.purpose != Purpose::None) send_datagrams(pending_.datagrams);
    else if (state_ == TunnelState::Up && mobike_) want_update_ = true;
    else if (state_ == TunnelState::Up) want_dpd_ = true;
  }
  if (stopping_) {
    if (now >= close_deadline_ms_) closed("IKEv2: disconnected");
    return;
  }
  if (state_ != TunnelState::Up || !ike_) return;
  if (reauth_at_ms_ && now >= reauth_at_ms_ && pending_.purpose == Purpose::None) {
    // Reauthentication (RFC 4478): a new IKE SA from the start; the old one is deleted first (break-before-make).
    log("IKEv2: the server asked for reauthentication; signing in again");
    reauth_at_ms_ = 0;
    followup_ = UniquePointer<Followup>();
    answering_ = UniquePointer<Followup>();
    (void)send_delete_ike(*ike_);
    pending_.purpose = Purpose::None;
    for (UniquePointer<ChildSa>& c : children_)
      if (c) remove_child(c.get());
    ike_ = UniquePointer<IkeSa>();
    old_ike_ = UniquePointer<IkeSa>();
    reauthenticating_ = true;
    state_ = TunnelState::Connecting;
    transport_.close();
    tcp_chosen_ = false;   // (RFC 9329 7.3: the transport is chosen as for a new IKE SA)
    begin_handshake();
    return;
  }
  // This end's address changed (a new lease, another network on the same adapter): MOBIKE moves the SAs; without it the connection is
  // gone, so it ends now rather than at the next liveness check.
  const IpAddress here = transport_.local_address();
  if (!here.is_unspecified() && here != local_address_) {
    Line l;
    char text[64];
    const uint32_t n = address_text(here, ArrayView<char>(text, sizeof text));
    if (!mobike_) {
      l << "this computer's address changed to " << StringView(text, n) << ", and the server does not support MOBIKE";
      fail(TunnelError::Unreachable, l.view());
      return;
    }
    l << "IKEv2: this computer's address changed to " << StringView(text, n) << "; moving the connection (MOBIKE)";
    log(l.view());
    local_address_ = here;
    want_update_ = true;
  }
  if (answering_ && now >= answering_->deadline_ms) answering_ = UniquePointer<Followup>();   // (the server's series waited too long)
  if (give_up_at_ms_ && now >= give_up_at_ms_) {
    give_up_at_ms_ = 0;
    fail(TunnelError::Protocol, StringView(give_up_why_));
    return;
  }
  if (current_ && current_->rekey_at_ms && now >= current_->rekey_at_ms) want_rekey_child_ = true;
  if (current_ && !current_->suite.esn && current_->out.sent() >= 0xF0000000ull) want_rekey_child_ = true;
  if (ike_rekey_at_ms_ && now >= ike_rekey_at_ms_) want_rekey_ike_ = true;
  if (dpd_delay_ms_ && now - last_received_ms_ >= dpd_delay_ms_) want_dpd_ = true;
  if (pending_.purpose == Purpose::None && tcp_nat_recheck_) {
    tcp_nat_recheck_ = false;
    want_update_ = true;
  }
  if (pending_.purpose == Purpose::None) {
    if (want_update_ && !here.is_unspecified()) {
      want_update_ = false;
      if (!start_update_addresses()) fail(TunnelError::Internal, "the address update could not be requested");
    } else if (want_delete_old_ike_ && old_ike_) {
      want_delete_old_ike_ = false;
      (void)send_delete_ike(*old_ike_);
    } else if (want_delete_child_) {
      const uint32_t spi = want_delete_child_;
      want_delete_child_ = 0;
      if (find_child_in(spi)) (void)send_delete_child(spi);
    } else if (want_create_child_) {
      want_create_child_ = false;
      if (!start_rekey_child(true)) fail(TunnelError::Internal, "the ESP SA could not be requested");
    } else if (want_rekey_ike_ && !answering_) {
      // (not while a rekey of the server's waits for its IKE_FOLLOWUP_KE exchanges, RFC 9370 2.2.4)
      want_rekey_ike_ = false;
      ike_rekey_at_ms_ = 0;
      if (!start_rekey_ike()) fail(TunnelError::Internal, "the IKE rekey could not be requested");
    } else if (want_rekey_child_ && current_ && !answering_) {
      want_rekey_child_ = false;
      current_->rekey_at_ms = 0;
      if (!start_rekey_child(false)) fail(TunnelError::Internal, "the ESP rekey could not be requested");
    } else if (want_dpd_) {
      want_dpd_ = false;
      last_received_ms_ = now;   // (the check itself counts; an unanswered one ends in the time-out above)
      build_.clear();
      (void)send_request(*ike_, Purpose::Dpd, kExchangeInformational, kPayloadNone, build_.view());
    }
  }
  if (state_ == TunnelState::Up && transport_.encapsulated() && keepalive_ms_ && now - last_keepalive_ms_ >= keepalive_ms_) {
    last_keepalive_ms_ = now;
    transport_.send_keepalive();
  }
}

// ---------------------------------------------------------------- MOBIKE (RFC 4555)

// SHA-1(SPIi | SPIr | address | port) (RFC 7296 2.23) with the current IKE SA's SPIs.
void Ikev2Tunnel::nat_detection_hash(const IpAddress& address, uint16_t port, uint8_t (&out)[20]) const {
  uint8_t input[8 + 8 + 16 + 2];
  put64(input, ike_->spi_i);
  put64(input + 8, ike_->spi_r);
  const uint32_t alen = address.v6 ? 16 : 4;
  ByteView(input).subview(16, alen).copy_from(address.v6 ? ConstByteView(address.ipv6.bytes) : ConstByteView(address.ipv4.octets));
  put16(input + 16 + alen, port);
  crypto::hash(crypto::HashKind::Sha1, ConstByteView(input, 18 + alen), out);
}

// What an IKE_AUTH answer or a server's INFORMATIONAL request says about MOBIKE: whether the server supports it, and its other addresses
// (RFC 4555 3.4, 3.6). A list replaces the one before it whole; NO_ADDITIONAL_ADDRESSES empties it. The address this end talks to is the
// one in the IP header and is not part of the list (if the server names it anyway, it is left out).
void Ikev2Tunnel::note_mobike(const Payloads& p) {
  IpAddress listed_addresses[kMaxPeerAddresses];
  uint32_t additional = 0;
  bool listed = false;
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyMobikeSupported && mobike_wanted_) mobike_ = true;
    if (n.type == kNotifyNoAdditionalAddresses) listed = true;
    IpAddress a;
    if (n.type == kNotifyAdditionalIp4Address && n.data.size() == 4) {
      a = IpAddress(Ipv4Address::make(n.data[0], n.data[1], n.data[2], n.data[3]));
    } else if (n.type == kNotifyAdditionalIp6Address && n.data.size() == 16) {
      Ipv6Address v6;
      ByteView(v6.bytes).copy_from(n.data);
      a = IpAddress(v6);
    } else {
      continue;
    }
    listed = true;
    // (Unusable addresses - unspecified, the current one, repeats - are not kept; past kMaxPeerAddresses the rest are dropped.)
    bool skip = a.is_unspecified() || a == env_.server_address || additional == kMaxPeerAddresses;
    for (uint32_t k = 0; k < additional && !skip; ++k) skip = listed_addresses[k] == a;
    if (!skip) listed_addresses[additional++] = a;
  }
  if (!listed) return;
  bool same = additional == peer_address_count_;
  for (uint32_t k = 0; k < additional && same; ++k) same = listed_addresses[k] == peer_addresses_[k];
  for (uint32_t k = 0; k < kMaxPeerAddresses; ++k) peer_addresses_[k] = k < additional ? listed_addresses[k] : IpAddress();
  peer_address_count_ = additional;
  if (probe_index_ > additional) probe_index_ = 0;
  if (same) return;
  Line l;
  l << "IKEv2: the server has ";
  l.num(additional) << " other address(es)";
  for (uint32_t k = 0; k < additional; ++k) {
    char text[64];
    l << (k ? ", " : ": ") << StringView(text, address_text(listed_addresses[k], ArrayView<char>(text, sizeof text)));
  }
  log(l.view());
}

// The current path is not answering (RFC 4555 3.5): the request in flight is retransmitted to the server's next address in turn, the
// one in use included. A valid answer from one of them moves the connection there (commit_path).
void Ikev2Tunnel::probe_next_address() {
  const uint32_t candidates = peer_address_count_ + 1;
  probe_index_ = (probe_index_ + 1) % candidates;
  const IpAddress target = probe_index_ == 0 ? env_.server_address : peer_addresses_[probe_index_ - 1];
  if (!probing_) {
    probing_ = true;
    char text[64];
    Line l;
    l << "IKEv2: the server does not answer at " << StringView(text, address_text(env_.server_address, ArrayView<char>(text, sizeof text)))
      << "; trying its other addresses (MOBIKE)";
    log(l.view());
  }
  if (transport_.server() == target) return;
  if (!transport_.retarget(*env_.transport, target)) [[unlikely]] fail(TunnelError::Internal, "no UDP sockets for IKE to the server's other address");
}

// A valid answer came from the address the request was last sent to, which is not the one the connection uses: the connection moves
// there. The manager keeps the new address out of the tunnel (move_server); an UPDATE_SA_ADDRESSES from there, with a COOKIE2, then
// checks the path once more (RFC 4555 3.7: an answer to a request sent to several addresses proves none of them) and moves the SAs.
bool Ikev2Tunnel::commit_path() {
  const IpAddress target = transport_.server();
  char text[64];
  const StringView name(text, address_text(target, ArrayView<char>(text, sizeof text)));
  INetworkStack* stack = env_.locator ? env_.locator->move_server(target) : env_.transport;
  if (!stack) [[unlikely]] {
    Line l;
    l << "no network reaches the server's other address " << name;
    fail(TunnelError::Unreachable, l.view());
    return false;
  }
  if (stack != transport_.stack() && !transport_.retarget(*stack, target)) [[unlikely]] {
    fail(TunnelError::Internal, "no UDP sockets for IKE on the new network");
    return false;
  }
  // The address left becomes one of the server's others (it may come back), and the new one leaves that list.
  for (uint32_t k = 0; k < peer_address_count_; ++k)
    if (peer_addresses_[k] == target) peer_addresses_[k] = env_.server_address;
  env_.transport = stack;
  env_.server_address = target;
  probing_ = false;
  probe_index_ = 0;
  local_address_ = transport_.local_address();
  want_update_ = true;
  Line l;
  l << "IKEv2: the server answers at " << name << "; moving the connection there (MOBIKE)";
  log(l.view());
  return true;
}

// INFORMATIONAL { N(UPDATE_SA_ADDRESSES), N(NAT_DETECTION_SOURCE_IP), N(NAT_DETECTION_DESTINATION_IP), N(COOKIE2) } from the address
// this end has now (RFC 4555 3.5). The server takes the new address from the request's IP header.
bool Ikev2Tunnel::start_update_addresses() {
  if (!env_.random->fill(ByteView(cookie2_))) [[unlikely]] return false;
  uint8_t source[20], destination[20];
  update_from_ = transport_.local_address();
  nat_detection_hash(update_from_, transport_.local_ike_port(), source);
  if (force_encap_ && !env_.random->fill(ByteView(source))) [[unlikely]] return false;   // (as in IKE_SA_INIT: keep the server encapsulating)
  nat_detection_hash(env_.server_address, transport_.server_ike_port(), destination);
  build_.clear();
  ChainBuilder chain(build_);
  const bool ok = build_notify(&body_, 0, {}, kNotifyUpdateSaAddresses, {}) && chain.add(kPayloadNotify, body_.view()) &&
                  build_notify(&body_, 0, {}, kNotifyNatDetectionSourceIp, ConstByteView(source)) && chain.add(kPayloadNotify, body_.view()) &&
                  build_notify(&body_, 0, {}, kNotifyNatDetectionDestinationIp, ConstByteView(destination)) && chain.add(kPayloadNotify, body_.view()) &&
                  build_notify(&body_, 0, {}, kNotifyCookie2, ConstByteView(cookie2_)) && chain.add(kPayloadNotify, body_.view());
  if (!ok) [[unlikely]] return false;
  return send_request(*ike_, Purpose::UpdateAddresses, kExchangeInformational, chain.first(), build_.view());
}

void Ikev2Tunnel::handle_update_response(const Payloads& p) {
  if (transport_.local_address() != update_from_) {
    // (Moved again while the request was out: its answer is about an address that is gone, RFC 4555 3.5. Ask again.)
    want_update_ = true;
    return;
  }
  bool cookie_ok = false, saw_source = false, saw_destination = false, source_ok = false, destination_ok = false;
  uint8_t expect_source[20], expect_destination[20];
  nat_detection_hash(env_.server_address, transport_.server_ike_port(), expect_source);
  nat_detection_hash(update_from_, transport_.local_ike_port(), expect_destination);
  for (uint32_t i = 0; i < p.count; ++i) {
    Notify n;
    if (p.items[i].type != kPayloadNotify || !parse_notify(p.items[i].body, &n)) continue;
    if (n.type == kNotifyUnacceptableAddresses || n.type == kNotifyUnexpectedNatDetected) {
      Line l;
      l << "the server refused this computer's new address (" << notify_name(n.type) << ")";
      fail(TunnelError::Unreachable, l.view());
      return;
    }
    if (notify_is_error(n.type)) {
      Line l;
      l << "the server refused the address update: " << notify_name(n.type);
      fail(TunnelError::Protocol, l.view());
      return;
    }
    if (n.type == kNotifyCookie2) cookie_ok = n.data.size() == sizeof cookie2_ && crypto::equal_constant_time(n.data.data(), cookie2_, sizeof cookie2_);
    if (n.type == kNotifyNatDetectionSourceIp) {
      saw_source = true;
      source_ok |= n.data.size() == 20 && n.data.equals(ConstByteView(expect_source));
    } else if (n.type == kNotifyNatDetectionDestinationIp) {
      saw_destination = true;
      destination_ok |= n.data.size() == 20 && n.data.equals(ConstByteView(expect_destination));
    }
  }
  if (!cookie_ok) {
    // (RFC 4555 3.7: the answer must carry the COOKIE2 back unchanged; one that does not is not from a server that saw the request.)
    fail(TunnelError::Protocol, "the server's answer to the address update does not return its COOKIE2");
    return;
  }
  const bool was_encapsulated = transport_.encapsulated();
  if (saw_source && saw_destination) {
    local_nat_ = !destination_ok;
    const bool remote_nat = !source_ok;
    transport_.set_esp_encapsulation(local_nat_ || remote_nat || force_encap_);
  }
  update_mtu();
  Line l;
  char text[64];
  const uint32_t n = address_text(update_from_, ArrayView<char>(text, sizeof text));
  l << "IKEv2: the connection moved to " << StringView(text, n);
  if (transport_.encapsulated() != was_encapsulated) l << (transport_.encapsulated() ? "; behind a NAT now, ESP in UDP" : "; no NAT any more, ESP unencapsulated");
  log(l.view());
}

bool Ikev2Tunnel::network_changed(INetworkStack& transport) {
  if (state_ != TunnelState::Up || !mobike_ || stopping_) return false;
  if (transport_.tcp() && tcp_mode_ == TcpMode::Fallback) {
    // (RFC 9329 7.1: on a new network UDP is tried first; the update goes over TCP again if UDP gets no answer.)
    if (!transport_.open(transport, transport_.server(), env_.port ? env_.port : 500, nat_port_, true)) {
      fail(TunnelError::Internal, "no UDP sockets for IKE on the new network");
      return false;
    }
    transport_.set_esp_encapsulation(true);
    tcp_chosen_ = false;
  } else if (!transport_.move_to(transport)) {
    fail(TunnelError::Internal, "no UDP sockets for IKE on the new network");
    return false;
  }
  env_.transport = &transport;
  local_address_ = transport_.local_address();
  want_update_ = true;
  log("IKEv2: the network changed; moving the connection (MOBIKE)");
  return true;
}

// ---------------------------------------------------------------- packets

bool address_in(const TrafficSelector& t, const IpAddress& a) {
  if (t.v6 != a.v6) return false;
  const ConstByteView bytes = a.v6 ? ConstByteView(a.ipv6.bytes) : ConstByteView(a.ipv4.octets);
  int below = 0, above = 0;   // against start and end, most significant byte first
  for (uint32_t i = 0; i < bytes.size() && !below; ++i)
    if (bytes[i] != t.start[i]) below = bytes[i] < t.start[i] ? 1 : -1;
  for (uint32_t i = 0; i < bytes.size() && !above; ++i)
    if (bytes[i] != t.end[i]) above = bytes[i] > t.end[i] ? 1 : -1;
  return below != 1 && above != 1;
}

bool selected(const TrafficSelectors& set, const IpAddress& a, uint8_t protocol) {
  for (uint32_t i = 0; i < set.count; ++i)
    if ((set.items[i].protocol == 0 || set.items[i].protocol == protocol) && address_in(set.items[i], a)) return true;
  return false;
}

void Ikev2Tunnel::handle_esp(ConstByteView packet) {
  if (packet.size() > sizeof esp_buffer_) {
    ++stats_.packets_dropped;
    return;
  }
  ByteView p = ByteView(esp_buffer_).first(packet.size());
  p.copy_from(packet);
  ChildSa* c = find_child_in(EspSa::spi_of(packet));
  if (!c) {
    ++stats_.packets_dropped;
    return;
  }
  uint8_t next = 0;
  ConstByteView opened;
  if (c->in.open(p, &next, &opened) != EspSa::Opened::Ok) {
    ++stats_.packets_dropped;
    return;
  }
  last_received_ms_ = env_.transport->now_ms();
  if (next == kNextHeaderNone) return;   // (a dummy packet, RFC 4303 2.6)
  // (The payload lies inside esp_buffer_, which this tunnel owns: take the same bytes writable for the MSS clamp.)
  ByteView inner = p.subview(static_cast<uint64_t>(opened.data() - p.data()), opened.size());
  if (next == kNextHeaderIpcomp) {
    // IPComp (RFC 3173 2.2): next header (1) | flags (1) | CPI (2) | compressed data, decompressed into a whole inner packet.
    if (!c->cpi_in || inner.size() < 4 || get16(inner.data() + 2) != c->cpi_in || !ipcomp_decompress(*c, ConstByteView(inner).subview(4))) [[unlikely]] {
      ++stats_.packets_dropped;
      return;
    }
    next = inner[0];
    inner = inflated_.writable_view();
  }
  PacketInfo info;
  if ((next != kNextHeaderIpv4 && next != kNextHeaderIpv6) || !parse_packet(ConstByteView(inner), &info) || info.v6 != (next == kNextHeaderIpv6) ||
      !selected(tsr_, info.source, info.protocol) || !selected(tsi_, info.destination, info.protocol)) {
    ++stats_.packets_dropped;
    return;
  }
  ByteView packet_view = inner.first(info.total_bytes);
  (void)clamp_mss(packet_view, static_cast<uint16_t>(addresses_.mtu - (info.v6 ? 60 : 40)));
  ++stats_.packets_received;
  stats_.bytes_received += info.total_bytes;
  env_.sink->deliver(ConstByteView(packet_view));
}

bool Ikev2Tunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || !current_ || stopping_) return false;
  PacketInfo info;
  if (!parse_packet(ip_packet, &info)) {
    ++stats_.packets_dropped;
    return false;
  }
  const ConstByteView packet = ip_packet.first(info.total_bytes);
  if (packet.size() > addresses_.mtu) {
    if (!info.v6 && !info.dont_fragment) return fragment_ipv4(packet, addresses_.mtu, [&](ConstByteView piece) { return send_packet(piece); });
    uint8_t icmp[1280];
    const IpAddress router = info.v6 ? IpAddress(addresses_.ipv6) : IpAddress(addresses_.ipv4);
    const uint32_t n = make_too_big(packet, router, addresses_.mtu, ByteView(icmp));
    if (n) env_.sink->deliver(ConstByteView(icmp, n));
    ++stats_.packets_dropped;
    return false;
  }
  if (!selected(tsi_, info.source, info.protocol) || !selected(tsr_, info.destination, info.protocol)) {
    ++stats_.packets_dropped;
    return false;
  }
  uint8_t copy[2048];
  ByteView inner = ByteView(copy).first(packet.size());
  inner.copy_from(packet);
  (void)clamp_mss(inner, static_cast<uint16_t>(addresses_.mtu - (info.v6 ? 60 : 40)));
  uint8_t next = info.v6 ? kNextHeaderIpv6 : kNextHeaderIpv4;
  ConstByteView payload(inner);
  uint8_t compressed[4 + sizeof copy];
  if (current_->cpi_out && inner.size() >= kIpcompThreshold && ipcomp_compress(*current_, ConstByteView(inner)) &&
      compressed_.size() + 4 < inner.size()) {
    // IPComp (RFC 3173 2.2): only when it makes the packet smaller; otherwise it goes as it is.
    compressed[0] = next;
    compressed[1] = 0;
    put16(compressed + 2, current_->cpi_out);
    ByteView(compressed).subview(4, compressed_.size()).copy_from(compressed_.view());
    payload = ConstByteView(compressed, 4 + compressed_.size());
    next = kNextHeaderIpcomp;
  }
  uint8_t esp[2048 + 128];
  uint32_t length = 0;
  if (!current_->out.seal(next, payload, ByteView(esp), &length) ||
      !transport_.send_esp(ConstByteView(esp, length))) {
    ++stats_.packets_dropped;
    return false;
  }
  last_keepalive_ms_ = env_.transport->now_ms();
  ++stats_.packets_sent;
  stats_.bytes_sent += packet.size();
  if (!current_->suite.esn && current_->out.sent() >= 0xF0000000ull) want_rekey_child_ = true;
  return true;
}

void Ikev2Tunnel::poll() {
  if (tunnel_finished(state_) || state_ == TunnelState::Idle) return;
  for (uint32_t budget = 0; budget < 256 && !tunnel_finished(state_); ++budget) {
    ConstByteView data;
    const IpsecTransport::Kind kind = transport_.receive(ByteView(receive_buffer_), &data);
    if (kind == IpsecTransport::Kind::None) break;
    if (kind == IpsecTransport::Kind::Ike) handle_ike(data);
    else if (state_ == TunnelState::Up || state_ == TunnelState::Closing) handle_esp(data);
  }
  if (!tunnel_finished(state_)) timers();
}

void Ikev2Tunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ == TunnelState::Idle || !ike_ || (state_ == TunnelState::Connecting && pending_.purpose == Purpose::SaInit)) {
    closed("IKEv2: stopped");
    return;
  }
  if (stopping_) return;
  stopping_ = true;
  state_ = TunnelState::Closing;
  close_deadline_ms_ = env_.transport->now_ms() + 3000;
  pending_.purpose = Purpose::None;
  if (!send_delete_ike(*ike_)) closed("IKEv2: stopped");
}

void Ikev2Tunnel::fail(TunnelError error, StringView why) {
  if (tunnel_finished(state_)) return;
  state_ = TunnelState::Failed;
  error_ = error;
  const uint64_t n = why.size() < sizeof error_text_ - 1 ? why.size() : sizeof error_text_ - 1;
  ArrayView<char>(error_text_, sizeof error_text_).first(n).copy_from(why.chars().first(n));
  error_text_[n] = 0;
  Line l;
  l << "IKEv2: failed: " << why;
  log(l.view());
  pending_.purpose = Purpose::None;
  wipe_handshake();
  for (UniquePointer<ChildSa>& c : children_)
    if (c) remove_child(c.get());
  transport_.close();
}

void Ikev2Tunnel::closed(StringView why) {
  if (tunnel_finished(state_)) return;
  state_ = TunnelState::Closed;
  log(why);
  pending_.purpose = Purpose::None;
  wipe_handshake();
  for (UniquePointer<ChildSa>& c : children_)
    if (c) remove_child(c.get());
  transport_.close();
}

}  // namespace

UniquePointer<IVpnTunnel> make_ikev2_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) [[unlikely]] return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>::make_as<Ikev2Tunnel>(*env.allocator, env);
}

}  // namespace network::vpn

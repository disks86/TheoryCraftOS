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

// A test-only IKEv2 responder (RFC 7296) with ESP in tunnel mode, written from the RFCs for VpnIkev2Test: IKE_SA_INIT with cookies and
// INVALID_KE_PAYLOAD, NAT detection and UDP encapsulation (RFC 3948), IKE_AUTH with a pre-shared key, EAP-MSCHAPv2 (RFC 2759 inside EAP,
// the MSK authenticating both ends) or certificates (RFC 7427 and the older methods), IKE fragmentation (RFC 7383) both ways, the
// configuration payload, narrowed traffic selectors, CREATE_CHILD_SA rekeys of both kinds (answered, and an ESP rekey started here),
// INFORMATIONAL liveness checks and DELETE, EAP-TLS (RFC 5216 over the TLS 1.2 test server of OpenConnectTestTls.hpp, RFC 9190 over the
// TLS 1.3 one of VpnTlsServer.hpp, fragmented both ways), and MOBIKE (RFC 4555: the client's address is believed only from
// UPDATE_SA_ADDRESSES, whose NAT detection and COOKIE2 are answered; return routability checks of its own), redirects (RFC 5685: in
// IKE_SA_INIT, in IKE_AUTH, or an INFORMATIONAL while connected) and IPComp with DEFLATE, LZS or LZJH (RFC 3173, RFC 2394, RFC 2395,
// RFC 3051; LZS and LZJH here are separate brute-force coders written from the RFC grammar and from ITU-T V.44, so that the client's
// are checked against others). The server's own algorithms: AES-GCM-16 or AES-CBC with HMAC-SHA-256-128 for IKE, PRF
// HMAC-SHA-256, groups 14, 19, 20 or 31, and AES-GCM-16, ChaCha20-Poly1305 or AES-CBC for ESP. Additional key exchanges (RFC 9370:
// ML-KEM, which this end encapsulates to, or a group) run in IKE_INTERMEDIATE exchanges (RFC 9242) whose IntAuth chain the AUTH
// payloads cover; it can also answer without IKE_INTERMEDIATE, leave the choices out, or tamper with them.
#pragma once
#include "IpsecTestServer.hpp"
#include "OpenConnectTestTls.hpp"
#include "VpnInnerEapTls.hpp"
#include "VpnTlsServer.hpp"
#include "VpnDhcpServer.hpp"
#include "Network/Vpn/StreamPipe.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Network/Vpn/MsChapV2.hpp"
#include "Crypto/MlKem.hpp"
#include "Media/Zlib.hpp"
#include <functional>

namespace ipsectest {

// The server side of MS-CHAPv2 in EAP (type 26), outside or inside PEAP: challenge() gives the Challenge's type data; answer() takes the
// client's type data and gives the next request's, or nothing once the method is over (ok: the client acknowledged the Success).
struct MsChapServer {
  vpntest::TestRandom& random;
  std::string user, password;
  bool expired = false;        // answer the first Response with E=648 R=1 (the client must send Change-Password)
  bool retry_refused = false;  // E=691 with R=1 for a wrong password (else R=0)
  std::string changed_to;      // the new password a Change-Password carried
  uint8_t ac[16]{}, pc[16]{}, nt[24]{};
  uint8_t id = 1;
  bool ok = false, over = false, success_sent = false;
  int failures = 0, changes = 0;

  explicit MsChapServer(vpntest::TestRandom& r, std::string u, std::string pw) : random(r), user(std::move(u)), password(std::move(pw)) {}

  static Bytes packet(uint8_t opcode, uint8_t ms_id, const Bytes& data) {
    Bytes e{26, opcode, ms_id, 0, 0};
    e.insert(e.end(), data.begin(), data.end());
    e[3] = static_cast<uint8_t>((e.size() - 1) >> 8);
    e[4] = static_cast<uint8_t>(e.size() - 1);
    return e;
  }
  Bytes challenge() {
    random.fill(ByteView(ac));
    Bytes d{16};
    d.insert(d.end(), ac, ac + 16);
    const char* name = "srv";
    d.insert(d.end(), name, name + 3);
    return packet(1, id, d);
  }
  Bytes failure(uint32_t error, bool retry, const char* text) {
    static const char kHex[] = "0123456789ABCDEF";
    random.fill(ByteView(ac));
    std::string m = "E=" + std::to_string(error) + (retry ? " R=1 C=" : " R=0 C=");
    for (uint8_t b : ac) m += kHex[b >> 4], m += kHex[b & 15];
    m += " V=3 M=";
    m += text;
    return packet(4, ++id, Bytes(m.begin(), m.end()));
  }
  Bytes success() {
    char response[network::vpn::mschapv2::kAuthenticatorResponseChars];
    assert(network::vpn::mschapv2::generate_authenticator_response(StringView(password.c_str()), nt, pc, ac, StringView(user.c_str()), response));
    Bytes d(response, response + sizeof response);
    const char* message = " M=Welcome";
    d.insert(d.end(), message, message + std::strlen(message));
    success_sent = true;
    return packet(3, ++id, d);
  }
  bool check(const std::string& pw) {
    uint8_t expected[24];
    return network::vpn::mschapv2::generate_nt_response(ac, pc, StringView(user.c_str()), StringView(pw.c_str()), expected) && std::memcmp(expected, nt, 24) == 0;
  }
  Bytes answer(const Bytes& td) {
    if (td.size() < 2 || td[0] != 26) return refuse();
    const uint8_t op = td[1];
    if (op == 2) {   // Response: id, length, value size (49), peer challenge, reserved, NT response, flags, name
      if (td.size() < 5 + 49 + 1) return refuse();
      std::memcpy(pc, td.data() + 6, 16);
      std::memcpy(nt, td.data() + 6 + 24, 24);
      const std::string name(td.begin() + 5 + 50, td.end());
      if (name != user || !check(password)) {
        ++failures;
        return failure(691, retry_refused, "Authentication failure");
      }
      if (expired && changed_to.empty()) return failure(648, true, "Password expired");
      return success();
    }
    if (op == 7) {   // Change-Password: block 516 | encrypted hash 16 | peer challenge 16 | reserved 8 | NT response 24 | flags 2
      if (td.size() != 5 + network::vpn::mschapv2::kChangePasswordBytes || td[2] != id + 1) return refuse();
      uint8_t old_hash[16], block[516], plain[512], new_hash[16], enc[16], check_hash[16];
      assert(network::vpn::mschapv2::nt_password_hash(StringView(password.c_str()), old_hash));
      std::memcpy(block, td.data() + 5, 516);
      uint32_t length = 0;
      if (!network::vpn::mschapv2::decrypt_password_block(block, old_hash, plain, &length)) return refuse();
      std::string fresh;
      for (uint32_t i = 0; i < length; i += 2) fresh += static_cast<char>(plain[i]);
      assert(network::vpn::mschapv2::nt_password_hash(StringView(fresh.c_str()), new_hash));
      std::memcpy(enc, td.data() + 5 + 516, 16);
      network::vpn::mschapv2::hash_encrypted_with_hash(old_hash, new_hash, check_hash);
      std::memcpy(pc, td.data() + 5 + 532, 16);
      std::memcpy(nt, td.data() + 5 + 532 + 24, 24);
      if (std::memcmp(enc, check_hash, 16) != 0 || !check(fresh)) {
        ++failures;
        return failure(709, false, "Change failed");
      }
      ++changes;
      changed_to = fresh;
      password = fresh;
      return success();
    }
    if (op == 3 && success_sent) {
      ok = over = true;
      return {};
    }
    return refuse();
  }
  Bytes refuse() {
    over = true;
    return {};
  }
  void msk(uint8_t (&out)[64]) const { assert(network::vpn::mschapv2::eap_msk(StringView(password.c_str()), nt, out)); }
};


struct Ikev2ServerConfig {
  enum class Auth { Psk, Eap, Cert, EapTls, EapPeap, EapTtls, EapGtc, EapMd5 };
  Auth auth = Auth::Psk;
  std::string psk = "correct horse battery staple";
  std::string user = "alice", password = "Pa55word!";
  bool password_expired = false;       // EAP-MSCHAPv2: the first Response gets E=648 R=1 (the client changes the password)
  uint16_t ike_enc = 20, ike_key_bits = 256;   // 20 AES-GCM-16 or 12 AES-CBC (then HMAC-SHA-256-128)
  uint16_t group = 19;
  uint16_t esp_enc = 20, esp_key_bits = 256;   // 20, 28 (ChaCha20-Poly1305) or 12 (then HMAC-SHA-256-128)
  bool require_cookie = false;
  bool split = false;
  bool fragmentation = true;           // announce and use IKE fragmentation
  bool fragment_auth_response = false; // send the last IKE_AUTH answer in fragments
  // IKEv2 over TCP (RFC 9329): listen on TCP 4500; ignore everything over UDP (a network that blocks it).
  bool tcp = false;
  bool block_udp = false;
  // Childless IKEv2 (RFC 6023): announce CHILDLESS_IKEV2_SUPPORTED and answer an IKE_AUTH without SA and TS with the IKE SA alone.
  bool childless = false;
  bool childless_first_child_refused = false;   // refuse the first CREATE_CHILD_SA after it (NO_PROPOSAL_CHOSEN)
  bool rfc7427 = true;                 // announce SIGNATURE_HASH_ALGORITHMS and sign with method 14 (else method 1)
  bool give_ipv6 = true;
  std::vector<std::string> more_domains;   // INTERNAL_DNS_DOMAIN attributes after "corp.example.test" (split DNS, RFC 8598)
  bool give_dns = true;                    // INTERNAL_IP4_DNS / INTERNAL_IP6_DNS
  bool tamper_auth_response = false;   // send a corrupted copy of the last IKE_AUTH answer first
  const char* cert_pem = nullptr;      // the server's certificate (Eap / Cert) and key
  const char* key_pem = nullptr;
  const char* client_ca_pem = nullptr; // what client certificates must be signed by (Cert)
  uint32_t auth_lifetime = 0;          // AUTH_LIFETIME to announce (0: none)
  // EAP-TLS
  const vpntest::TestPki* eap_pki = nullptr;   // the EAP server's TLS certificate and key (ECDSA P-256)
  bool eap_tls13 = true;               // TLS 1.3 (RFC 9190), else TLS 1.2 (RFC 5216)
  bool eap_offer_mschap_first = false; // offer MS-CHAPv2 first (the client must Nak it)
  bool eap_skip_indication = false;    // TLS 1.3: EAP-Success without the protected success indication
  bool eap_send_ticket = true;         // TLS 1.3: a NewSessionTicket before the indication
  size_t eap_tls_fragment = 400;       // the TLS data per EAP-Request
  bool eap_resumption = false;         // EAP-TLS: keep sessions (TLS 1.3 tickets; TLS 1.2 session IDs, or tickets with eap_tls12_tickets)
  bool eap_tls12_tickets = false;      //   and resume them on later connections
  bool eap_refuse_resumption = false;  //   ... or always run a full handshake
  bool eap_fail_resumed = false;       //   ... or end a resumed session with EAP-Failure
  // PEAP, EAP-TTLS, EAP-GTC, EAP-MD5 (the TLS ones use eap_pki and eap_tls13; no client certificate is asked for)
  bool peap_gtc = false;               // PEAP's inner method is EAP-GTC (else EAP-MSCHAPv2)
  bool peap_tls = false;               // PEAP's inner method is EAP-TLS (the client's certificate inside the tunnel)
  bool peap_cryptobinding = true;      // send a cryptobinding request with the Result TLV, and require the answer
  bool peap_bad_binding = false;       // ... with a wrong Compound MAC
  bool peap_soh = false;
  // PEAP fast reconnect ([MS-PEAP] 3.1.5.5.2.2, 3.3.5.2): 1, on a resumed session the Result TLV (with the binding made from TK alone)
  // comes before any inner method; 2, even on a new session (which the client must refuse).
  int peap_fast_reconnect = 0;               // ask for a Statement of Health (a mandatory TLV the client does not know)
  bool ttls_pap = false;               // EAP-TTLS expects PAP (else MS-CHAPv2)
  std::string gtc_second_prompt;       // EAP-GTC: after the password, ask this too (expecting gtc_second_answer)
  std::string gtc_second_answer;
  // MOBIKE
  bool mobike = false;                 // answer MOBIKE_SUPPORTED, and move to the client's address only on UPDATE_SA_ADDRESSES
  bool mobike_claim_nat = false;       // answer an UPDATE_SA_ADDRESSES as if a NAT stood between (and encapsulate ESP from then on)
  bool mobike_bad_cookie2 = false;     // answer it with a COOKIE2 that is not the client's
  bool mobike_refuse = false;          // answer it with UNACCEPTABLE_ADDRESSES
  bool additional_address = false;     // ADDITIONAL_IP4_ADDRESS 10.0.0.9 in IKE_AUTH
  bool additional_ipv6 = false;        // and ADDITIONAL_IP6_ADDRESS fd00::9 (an address that answers nothing)
  // Redirects (RFC 5685), sent only to a client that supports them
  enum class Redirect { None, SaInit, Auth };
  Redirect redirect = Redirect::None;  // where (an INFORMATIONAL one: send_redirect())
  int redirect_times = 1;              // how many of them (each IKE_SA_INIT or IKE_AUTH redirected until they are used up)
  std::string redirect_fqdn;           // the new gateway by name (else by address)
  bool redirect_alternate = true;      // by address: 10.0.0.3 while this end is 10.0.0.2, else 10.0.0.2
  bool redirect_bad_nonce = false;     // IKE_SA_INIT: a nonce that is not the client's
  // IPComp
  bool ipcomp = false;                 // accept IPCOMP_SUPPORTED
  std::vector<uint8_t> ipcomp_transforms = {2, 3};   // what this end takes, best first (2 DEFLATE, 3 LZS, 4 LZJH)
  bool ipcomp_answer_unoffered = false;              // answer with transform 1 (OUI), whatever was offered
  bool ipcomp_compress = true;         // compress what goes to the client (else only decompress)
  // Additional key exchanges (RFC 9370) in IKE_INTERMEDIATE (RFC 9242)
  std::vector<uint16_t> addke;         // what this end wants for ADDKE1, ADDKE2, ...: 35..37 ML-KEM, a group, 0 NONE (a type it does not name: NONE)
  bool intermediate = true;            // knows RFC 9242 / RFC 9370 (else a proposal with ADDKE transforms is skipped, RFC 9370 2.2.1)
  bool intermediate_notify = true;     // answers INTERMEDIATE_EXCHANGE_SUPPORTED (when it does)
  bool addke_omit = false;             // leaves the additional key exchanges out of its answer (as if it chose NONE without saying so)
  // 1: an IKE_INTERMEDIATE answer with a payload its own IntAuth leaves out (an attacker who has the IKE keys changed it on the way);
  // 2: the same, and the client's AUTH is let through (so that the client must find it); 3: a KE of the wrong length;
  // 4: a KE of another method; 5: INVALID_SYNTAX instead of a KE
  int tamper_intermediate = 0;
  // IKE_FOLLOWUP_KE (RFC 9370 2.2.4): the ADDKE choices for ESP (IKE SAs use `addke`), as this end answers a rekey and offers one.
  std::vector<uint16_t> esp_addke;
  int followup_lose_state = 0;         // answers this many of the client's IKE_FOLLOWUP_KE with STATE_NOT_FOUND (and drops the series)
  int tamper_followup = 0;             // the next answer to one: 1 a KE of the wrong length, 2 a KE of another method
  uint16_t server_rekey_group = 0;     // start_child_rekey() with this group (PFS), and with esp_addke offered
  bool server_bad_link = false;        // this end's IKE_FOLLOWUP_KE names a link the client did not give
  bool server_bad_ke = false;          // ... carries an ML-KEM encapsulation key that fails FIPS 203 7.2
  bool server_followup_hold = false;   // ... waits for release_followup()
  bool server_followup_twice = false;  // ... goes out twice (a retransmission: the client answers the copy from its cache)
  int server_followup_shape = 0;       // ... 1: carries no KE; 2: two KE payloads
  int followup_drop = 0;               // drops this many of the client's IKE_FOLLOWUP_KE requests unanswered (lost on the way)
  bool followup_omit_link = false;     // answers a rekey with additional key exchanges without ADDITIONAL_KEY_EXCHANGE
  // tamper_followup also: 3 an answer with no KE; 4 one with two KE payloads
  bool tamper_rekey_ke = false;        // answers the client's CREATE_CHILD_SA with a KE one byte short
};

class Ikev2Server {
 public:
  // Statistics and switches the tests use.
  bool dead = false;            // answers nothing, sends nothing
  bool up = false;              // a CHILD SA exists
  uint16_t last_rekey_group = 0;   // the key exchange of the client's last ESP rekey (0: none, no PFS)
  int auth_failures = 0, eap_rounds = 0, child_rekeys = 0, ike_rekeys = 0, fragments_in = 0, fragments_out = 0, esp_in = 0, esp_out = 0, cookies = 0,
      invalid_ke = 0, invalid_syntax_sent = 0, dpd_answered = 0, deletes = 0, retransmits_answered = 0, server_rekeys = 0;
  bool ike_deleted = false, client_nat = false, client_signed = false;
  int address_updates = 0, cookie2_answered = 0, eap_tls_fragments_in = 0, eap_tls_fragments_out = 0, naks = 0;
  bool client_mobike = false;
  // redirects and IPComp
  int redirects_sent = 0, sa_inits = 0, ipcomp_in = 0, ipcomp_out = 0, ipcomp_bad = 0;
  bool client_redirect_supported = false;
  Bytes redirected_from;                 // the REDIRECTED_FROM data of the last IKE_SA_INIT (empty: none)
  std::function<void()> on_redirect;     // called right after a redirect is sent
  IpAddress client_address() const { return client_; }
  // IKE over TCP: connections accepted, messages and packets over them, a connection that did not start with "IKETCP", UDP messages
  // that came while UDP was blocked, keepalives seen over TCP.
  int tcp_connections = 0, tcp_ike_in = 0, tcp_esp_in = 0, udp_blocked = 0;
  vpntest::DhcpInformServer* dhcp = nullptr;   // answers the client's DHCPINFORM (null: it goes to the network behind, unanswered)
  bool tcp_bad_prefix = false;
  size_t sa_init_bytes = 0;   // the size of the last IKE_SA_INIT request answered
  std::vector<uint16_t> sa_init_groups;   // the groups (transform type 4) the last IKE_SA_INIT offered
  int childless_auths = 0, first_children = 0, ttls_password_changes = 0;
  uint8_t ttls_ident_ = 0;
  uint16_t first_child_group = 0;   // the KE group of the CREATE_CHILD_SA that made the first ESP SA (0: none)
  bool over_tcp() const { return on_tcp_; }
  // Drops the TCP connection at once (a reset), as a NAT or middlebox that forgets it would.
  void break_tcp() {
    if (tcp_conn_) tcp_conn_->abort();
    tcp_conn_ = SharedPointer<ITcpSocket>();
    tcp_out_.clear();
  }
  // Writes bytes as they are into the TCP stream (frames made by hand, truncated or damaged ones).
  void send_raw_tcp(const Bytes& b) {
    append(tcp_out_, b);
    tcp_flush();
  }
  // Sends a frame with a length of 0 (RFC 9329 3: the client must drop the connection).
  void send_bad_tcp_length() {
    send_raw_tcp(Bytes{0, 0});
  }
  Ikev2ServerConfig& config() { return cfg_; }
  Bytes eap_client_certificate;   // the certificate the EAP-TLS client presented
  std::string client_identity, eap_identity, changed_password;
  std::string inner_identity, ttls_user, ttls_password;   // PEAP's inner identity; EAP-TTLS's User-Name and PAP password
  bool binding_checked = false;   // PEAP: the client's cryptobinding response checked out
  int eap_resumptions = 0;        // EAP-TLS sessions resumed (over every connection)
  int peap_resumptions = 0;       // PEAP sessions resumed (over every connection)
  int peap_fast_reconnects = 0;   // ... of which went straight to the Result TLV
  int gtc_rounds = 0, md5_rounds = 0;
  Bytes last_esp_out;
  int intermediates = 0;                  // IKE_INTERMEDIATE exchanges answered with a KE
  bool client_intermediate = false;       // the client's IKE_SA_INIT carried INTERMEDIATE_EXCHANGE_SUPPORTED
  std::vector<uint16_t> client_addke;     // what the first client proposal with additional key exchanges offered: ADDKE n method m as n * 100 + m
  std::vector<uint16_t> addke_chosen;     // what this end chose, ADDKE1 first (0: NONE); empty: no additional key exchanges
  uint32_t auth_mid = 0;                  // the message ID of the first IKE_AUTH request
  // IKE_FOLLOWUP_KE: the client's answered with a KE, the series of a rekey this end chose (its non-NONE methods, in order), STATE_NOT_FOUND
  // sent; this end's answered by the client with a KE, refused by it (and the last error), its IKE SA rekeys done.
  int followups_dropped = 0, followup_answers_again = 0;
  int followups = 0, state_not_found_sent = 0, followups_answered = 0, followup_refusals = 0, server_ike_rekeys = 0;
  std::vector<uint16_t> rekey_addke, client_rekey_addke;   // (what this end chose; what the client chose for this end's rekey)
  uint16_t last_followup_error = 0;
  // Rekeys the IKE SA from this end (with `addke` offered); the new SA's initiator is this end.
  void start_ike_rekey() {
    if (!sa_) return;
    rekey_ = std::make_unique<Rekey>();
    rekey_->ike = true;
    rekey_->spi64 = (uint64_t{random32()} << 32) | random32();
    rekey_->ni.resize(32);
    random_.fill(ByteView(rekey_->ni.data(), 32));
    assert(ke_start(rekey_->dh, cfg_.group));
    Chain c;
    Bytes spi;
    w64(spi, rekey_->spi64);
    c.add(33, sa_chosen(1, 1, spi, cfg_.ike_enc, cfg_.ike_key_bits, gcm() ? 0 : 12, 5, cfg_.group, true, addke_offer(cfg_.addke)));
    c.add(40, rekey_->ni);
    Bytes kep;
    w16(kep, cfg_.group);
    w16(kep, 0);
    append(kep, rekey_->dh.ek);
    c.add(34, kep);
    send_request(36, c, true);
    ++server_rekeys;
  }
  // Sends the IKE_FOLLOWUP_KE that server_followup_hold kept back.
  void release_followup() {
    if (rekey_ && !rekey_->methods.empty()) send_followup_request(true);
  }

  // A chosen SA payload as this server writes them (for the parser tests).
  static Bytes make_sa_chosen(uint8_t number, uint8_t protocol, const Bytes& spi, uint16_t enc, uint16_t bits, uint16_t integ, uint16_t prf,
                              uint16_t group, bool esn_none, const std::vector<std::pair<uint8_t, uint16_t>>& extra) {
    return sa_chosen(number, protocol, spi, enc, bits, integ, prf, group, esn_none, extra);
  }

  Ikev2Server(vpntest::VpnBed& bed, Ikev2ServerConfig config, bool v6 = false) : bed_(bed), cfg_(config), random_(77), v6_(v6) {
    sockets_.open(bed.lan.b, v6);
    if (cfg_.cert_pem) {
      certs_ = std::make_unique<network::vpn::ipsec::CertificateSet>(bed.lan.alloc);
      assert(certs_->add_pem(StringView(cfg_.cert_pem)) > 0);
      key_ = std::make_unique<network::vpn::ipsec::LocalKey>(bed.lan.alloc);
      assert(key_->load(StringView(cfg_.key_pem), StringView()) == network::vpn::ipsec::LocalKey::Status::Ok);
    }
  }
  ~Ikev2Server() {
    sockets_.close();
    if (tcp_conn_) tcp_conn_->abort();
    if (tcp_listen_) tcp_listen_->close();
  }

  // ---- IKE over TCP (RFC 9329), written from the RFC: "IKETCP", then 2-byte lengths (counting themselves); IKE behind four zero bytes.
  SharedPointer<ITcpSocket> tcp_listen_, tcp_conn_;
  Bytes tcp_in_, tcp_out_;
  bool tcp_prefix_ok_ = false, on_tcp_ = false;
  void tcp_frame(const Bytes& marker, const Bytes& m) {
    if (!tcp_conn_ || !tcp_conn_->is_connected()) return;
    // (queued whole, so that frames never interleave when the socket takes only part)
    w16(tcp_out_, static_cast<uint32_t>(2 + marker.size() + m.size()));
    append(tcp_out_, marker);
    append(tcp_out_, m);
    tcp_flush();
  }
  void tcp_flush() {
    for (int spins = 0; tcp_conn_ && !tcp_out_.empty() && spins < 1000; ++spins) {
      const size_t n = tcp_conn_->send(ConstByteView(tcp_out_.data(), tcp_out_.size()));
      tcp_out_.erase(tcp_out_.begin(), tcp_out_.begin() + n);
      if (!tcp_out_.empty()) bed_.lan.b.poll();
      if (n == 0) break;
    }
  }
  void out_ike(const Bytes& m, const IpAddress& to, uint16_t port, bool natt) {
    if (on_tcp_) return tcp_frame(Bytes{0, 0, 0, 0}, m);
    if (!cfg_.block_udp) sockets_.send_ike(m, to, port, natt);
  }
  void out_esp(const Bytes& p, const IpAddress& to, uint16_t port, bool encapsulated) {
    if (on_tcp_) return tcp_frame(Bytes{}, p);
    if (!cfg_.block_udp) sockets_.send_esp(p, to, port, encapsulated);
  }
  void poll_tcp() {
    if (!cfg_.tcp) return;
    if (!tcp_listen_) {
      tcp_listen_ = bed_.lan.b.tcp_open();
      assert(tcp_listen_ && tcp_listen_->listen(4500));
    }
    for (SharedPointer<ITcpSocket> c; (c = tcp_listen_->accept());) {
      // (6.1: a new connection for the same IKE SA replaces the old one.)
      if (tcp_conn_) tcp_conn_->abort();
      tcp_conn_ = c;
      tcp_in_.clear();
      tcp_out_.clear();
      tcp_prefix_ok_ = false;
      ++tcp_connections;
    }
    if (!tcp_conn_) return;
    tcp_flush();
    uint8_t chunk[4096];
    for (uint32_t n; (n = tcp_conn_->receive(ByteView(chunk))) > 0;) tcp_in_.insert(tcp_in_.end(), chunk, chunk + n);
    if (!tcp_prefix_ok_) {
      if (tcp_in_.size() < 6) return;
      if (std::memcmp(tcp_in_.data(), "IKETCP", 6) != 0) {
        tcp_bad_prefix = true;
        break_tcp();
        return;
      }
      tcp_prefix_ok_ = true;
      tcp_in_.erase(tcp_in_.begin(), tcp_in_.begin() + 6);
    }
    while (tcp_in_.size() >= 2) {
      const size_t length = r16(tcp_in_.data());
      if (length < 2) {
        break_tcp();
        return;
      }
      if (tcp_in_.size() < length) return;
      const Bytes m(tcp_in_.begin() + 2, tcp_in_.begin() + length);
      tcp_in_.erase(tcp_in_.begin(), tcp_in_.begin() + length);
      if (dead || m.empty()) continue;
      on_tcp_ = true;
      last_from_ = client_ = tcp_conn_->remote_ip();
      last_port_ = client_natt_port_ = tcp_conn_->remote_port();
      if (m.size() >= 4 && r32(m.data()) == 0) {
        ++tcp_ike_in;
        handle_ike(Bytes(m.begin() + 4, m.end()), true);
      } else {
        ++tcp_esp_in;
        handle_esp(m);
      }
      if (!tcp_conn_) return;
    }
  }

  void poll() {
    Bytes data;
    IpAddress from;
    uint16_t port = 0;
    bool on_natt = false;
    poll_tcp();
    for (ServerSockets::Kind k; (k = sockets_.receive(&data, &from, &port, &on_natt)) != ServerSockets::Kind::None;) {
      if (dead) continue;
      if (cfg_.block_udp) {
        ++udp_blocked;
        continue;
      }
      on_tcp_ = false;
      last_from_ = from;
      last_port_ = port;
      // (With MOBIKE agreed, the client's address changes only through UPDATE_SA_ADDRESSES: RFC 4555 3.5.)
      const bool pinned = mobike_agreed_ && !(k == ServerSockets::Kind::Ike && data.size() > 18 && data[18] == 34);
      if (!pinned) {
        client_ = from;
        if (on_natt) client_natt_port_ = port;
        else if (k == ServerSockets::Kind::Ike) client_ike_port_ = port;
      }
      if (k == ServerSockets::Kind::Ike) handle_ike(data, on_natt);
      else handle_esp(data);
    }
  }
  // An inner packet from the far network to the client.
  bool send_packet(ConstByteView packet) {
    if (dead || !current_) return false;
    const uint8_t next = (packet[0] >> 4) == 6 ? 41 : 4;
    if (current_->cpi_out && cfg_.ipcomp_compress && packet.size() >= 90) {
      Bytes compressed;
      if (current_->transform == 3) {
        compressed = lzs_encode(bytes(packet));
      } else if (current_->transform == 4) {
        compressed = lzjh_encode(bytes(packet));
      } else {
        ByteBuffer z(bed_.lan.alloc);
        if (media::deflate(packet, &z, 6, bed_.lan.alloc, true)) compressed.assign(z.view().data(), z.view().data() + z.size());
      }
      if (!compressed.empty() && compressed.size() + 4 < packet.size()) {
        Bytes payload{next, 0};
        w16(payload, current_->cpi_out);
        append(payload, compressed);
        last_esp_out = current_->out.seal(108, payload, random_);
        out_esp(last_esp_out, client_, client_natt_port_, encapsulate_);
        ++esp_out;
        ++ipcomp_out;
        return true;
      }
    }
    last_esp_out = current_->out.seal(next, bytes(packet), random_);
    out_esp(last_esp_out, client_, client_natt_port_, encapsulate_);
    ++esp_out;
    return true;
  }
  void replay_last_esp() { out_esp(last_esp_out, client_, client_natt_port_, encapsulate_); }
  void send_tampered_esp() {
    Bytes p = last_esp_out;
    p[p.size() / 2] ^= 0x40;
    out_esp(p, client_, client_natt_port_, encapsulate_);
  }
  // Rekeys the ESP SA from this end (RFC 7296 1.3.3).
  void start_child_rekey() {
    if (!current_ || !sa_) return;
    rekey_ = std::make_unique<Rekey>();
    rekey_->spi = random32();
    rekey_->ni.resize(32);
    random_.fill(ByteView(rekey_->ni.data(), 32));
    rekey_->old = current_;
    Chain c;
    Bytes n{3, 4};
    w16(n, 16393);   // REKEY_SA
    w32(n, current_->in.spi);
    c.add(41, n);
    if (cfg_.ipcomp && current_->cpi_out) {
      rekey_->cpi = new_cpi();
      for (uint8_t t : cfg_.ipcomp_transforms) c.add(41, ipcomp_notify(rekey_->cpi, t));
    }
    Bytes spi;
    w32(spi, rekey_->spi);
    const uint16_t group = cfg_.server_rekey_group;
    c.add(33, sa_chosen(1, 3, spi, cfg_.esp_enc, cfg_.esp_key_bits, cfg_.esp_enc == 12 ? 12 : 0, 2, group, true, group ? addke_offer(cfg_.esp_addke)
                                                                                                                      : std::vector<std::pair<uint8_t, uint16_t>>()));
    c.add(40, rekey_->ni);
    if (group) {
      assert(ke_start(rekey_->dh, group));
      Bytes kep;
      w16(kep, group);
      w16(kep, 0);
      append(kep, rekey_->dh.ek);
      c.add(34, kep);
    }
    c.add(44, ts_server_side());
    c.add(45, ts_client_side());
    send_request(37 - 1, c, group != 0);   // CREATE_CHILD_SA
    ++server_rekeys;
  }
  // A return routability check (RFC 4555 3.7): an INFORMATIONAL with a COOKIE2 the client must send back.
  void send_cookie2_check() {
    Chain c;
    Bytes n{0, 0};
    w16(n, 16401);
    cookie2_.assign(16, 0);
    random_.fill(ByteView(cookie2_.data(), 16));
    append(n, cookie2_);
    c.add(41, n);
    send_request(37, c);
  }
  // A new list of this end's other addresses (RFC 4555 3.6): ADDITIONAL_IP4/IP6_ADDRESS for each, or NO_ADDITIONAL_ADDRESSES for none.
  void send_addresses(const std::vector<Bytes>& addresses) {
    Chain c;
    for (const Bytes& a : addresses) c.add(41, notify(a.size() == 16 ? 16398 : 16397, a));
    if (addresses.empty()) c.add(41, notify(16399));
    send_request(37, c);
  }
  // Sends the client to another gateway while connected (RFC 5685 5): INFORMATIONAL with REDIRECT and no nonce.
  void send_redirect() {
    Chain c;
    c.add(41, notify(16407, redirect_data(Bytes())));
    send_request(37, c);
    ++redirects_sent;
    if (on_redirect) on_redirect();
  }
  // An ESP packet to the client carrying `payload` with next header `next` exactly as given (IPComp tests: wrong CPIs, damaged data).
  void send_raw_esp(uint8_t next, const Bytes& payload) {
    if (!current_) return;
    last_esp_out = current_->out.seal(next, payload, random_);
    out_esp(last_esp_out, client_, client_natt_port_, encapsulate_);
  }
  uint16_t client_cpi() const { return current_ ? current_->cpi_out : 0; }
  uint8_t ipcomp_transform() const { return current_ ? current_->transform : 0; }
  std::vector<uint8_t> client_ipcomp_offers;   // the transforms of the client's last IPComp offer, in its order
  uint16_t server_cpi() const { return current_ ? current_->cpi_in : 0; }
  // Ends the connection from this end: DELETE of the IKE SA.
  void send_delete_ike() {
    Chain c;
    c.add(42, Bytes{1, 0, 0, 0});
    send_request(37, c);
  }

 private:
  struct Child {
    ServerEsp in, out;
    uint16_t cpi_in = 0, cpi_out = 0;   // IPComp: this end's CPI and the client's
    uint8_t transform = 0;
  };
  struct Sa {
    uint64_t spi_i = 0, spi_r = 0;
    Bytes sk_d, sk_ai, sk_ar, sk_ei, sk_er, sk_pi, sk_pr;
    uint32_t expect = 0;         // the next request ID from the client
    uint32_t next_request = 0;   // this end's
    uint32_t last_answered = UINT32_MAX;
    std::vector<Bytes> last_response;
    bool deleted = false;
    bool initiator = false;      // this end made the SA (a rekey of its own): its keys are SK_ei / SK_ai, and it sends the I flag
  };
  // One key exchange of this end's as the initiator: a group, or ML-KEM (this end sends the encapsulation key).
  struct ServerKe {
    uint16_t method = 0;
    ServerDh dh;
    Bytes ek, dk;
  };
  struct Rekey {
    uint32_t spi = 0;
    uint16_t cpi = 0;
    Bytes ni;
    Child* old = nullptr;
    // PFS and additional key exchanges (RFC 9370 2.2.4); an IKE SA rekey (`ike`) with this end's new SPI
    bool ike = false;
    uint64_t spi64 = 0;
    ServerKe dh;   // the main key exchange (a group or ML-KEM)
    std::vector<uint16_t> methods;   // the client's choices that are not NONE, in order
    size_t at = 0;
    Bytes link, material, nr;
    ServerKe ke;
    uint32_t their_spi = 0;
    uint64_t their_spi64 = 0;
    uint16_t their_cpi = 0;
    uint8_t transform = 0;
  };
  // A rekey of the client's whose additional key exchanges follow: what the new SA becomes, and the material so far.
  struct Followup {
    bool ike = false, first = false;   // first: the first ESP SA after a childless IKE_AUTH
    uint16_t group = 0;
    std::vector<uint16_t> methods;
    size_t at = 0;
    Bytes link, material, ni, nr;
    std::unique_ptr<Sa> fresh;
    uint32_t theirs = 0, ours = 0;
    uint16_t cpi = 0, their_cpi = 0;
    uint8_t transform = 0;
  };
  std::unique_ptr<Followup> fu_;
  static crypto::MlKemParameterSet mlkem_set(uint16_t method) {
    return method == 35 ? crypto::MlKemParameterSet::MlKem512 : method == 36 ? crypto::MlKemParameterSet::MlKem768 : crypto::MlKemParameterSet::MlKem1024;
  }
  bool ke_respond(uint16_t method, const Bytes& peer, Bytes* answer, Bytes* shared) {
    if (method >= 35 && method <= 37) {
      const crypto::MlKemParameterSet set = mlkem_set(method);
      answer->assign(crypto::mlkem_ciphertext_size(set), 0);
      shared->assign(32, 0);
      return crypto::mlkem_encaps(set, random_, view(peer), ByteView(shared->data(), 32), ByteView(answer->data(), answer->size()));
    }
    ServerDh dh;
    if (!dh.generate(method, random_)) return false;
    *shared = dh.shared(peer);
    *answer = dh.pub;
    return !shared->empty();
  }
  bool ke_start(ServerKe& k, uint16_t method) {
    k.method = method;
    if (method >= 35 && method <= 37) {
      const crypto::MlKemParameterSet set = mlkem_set(method);
      k.ek.assign(crypto::mlkem_encapsulation_key_size(set), 0);
      k.dk.assign(crypto::mlkem_decapsulation_key_size(set), 0);
      return crypto::mlkem_keygen(set, random_, ByteView(k.ek.data(), k.ek.size()), ByteView(k.dk.data(), k.dk.size()));
    }
    if (!k.dh.generate(method, random_)) return false;
    k.ek = k.dh.pub;
    return true;
  }
  bool ke_finish(ServerKe& k, const Bytes& peer, Bytes* shared) {
    if (k.method >= 35 && k.method <= 37) {
      shared->assign(32, 0);
      return crypto::mlkem_decaps(mlkem_set(k.method), view(k.dk), view(peer), ByteView(shared->data(), 32));
    }
    *shared = k.dh.shared(peer);
    return !shared->empty();
  }
  static std::vector<std::pair<uint8_t, uint16_t>> addke_offer(const std::vector<uint16_t>& list) {
    std::vector<std::pair<uint8_t, uint16_t>> out;
    for (size_t i = 0; i < list.size() && i < 7; ++i)
      if (list[i]) out.push_back({static_cast<uint8_t>(6 + i), list[i]});
    return out;
  }
  static Bytes link_notify(const Bytes& link) {
    Bytes n{0, 0};
    w16(n, 16441);
    append(n, link);
    return n;
  }
  // The data of the first notify of `type` (false: none).
  static bool notify_data(const std::vector<std::pair<uint8_t, Bytes>>& p, uint16_t type, Bytes* data) {
    for (const auto& i : p)
      if (i.first == 41 && i.second.size() >= 4 && r16(&i.second[2]) == type) {
        const size_t at = 4u + i.second[1];
        if (at > i.second.size()) return false;
        data->assign(i.second.begin() + at, i.second.end());
        return true;
      }
    return false;
  }
  static uint16_t error_notify(const std::vector<std::pair<uint8_t, Bytes>>& p) {
    for (const auto& i : p)
      if (i.first == 41 && i.second.size() >= 4 && r16(&i.second[2]) < 16384) return static_cast<uint16_t>(r16(&i.second[2]));
    return 0;
  }
  // The non-NONE additional key exchanges of a chosen proposal, in type order.
  template <class O>
  static std::vector<uint16_t> chosen_methods(const O& o) {
    std::vector<uint16_t> out;
    for (uint8_t type = 6; type <= 12; ++type)
      for (const auto& t : o.transforms)
        if (t.first == type && t.second.first != 0) out.push_back(t.second.first);
    return out;
  }

  vpntest::VpnBed& bed_;
  Ikev2ServerConfig cfg_;
  vpntest::TestRandom random_;
  bool v6_;
  ServerSockets sockets_;
  IpAddress client_;
  uint16_t client_ike_port_ = 500, client_natt_port_ = 4500;
  bool encapsulate_ = false;
  std::unique_ptr<network::vpn::ipsec::CertificateSet> certs_;
  std::unique_ptr<network::vpn::ipsec::LocalKey> key_;
  Bytes cookie_secret_ = from_hex("00112233445566778899aabbccddeeff");
  std::unique_ptr<Sa> sa_, old_sa_;
  std::vector<std::unique_ptr<Child>> children_;
  Child* current_ = nullptr;
  std::unique_ptr<Rekey> rekey_;
  Bytes msg1_, msg2_, ni_, nr_;
  bool client_fragmentation_ = false, client_hashes_ = false;
  // IKE_AUTH state
  Bytes idi_, idr_, sa_req_, tsi_req_, tsr_req_;
  bool cp_requested_ = false, eap_done_ = false;
  Bytes msk_;
  uint8_t eap_id_ = 1;
  uint8_t auth_challenge_[16] = {}, peer_challenge_[16] = {}, nt_response_[24] = {};
  // fragments being collected (RFC 7383)
  std::vector<Bytes> frag_pieces_;
  uint32_t frag_mid_ = UINT32_MAX;
  uint8_t frag_first_ = 0, frag_flags_ = 0;
  // IKE_INTERMEDIATE: the next ADDKE index, the IntAuth chain and the exchanges it covers
  size_t addke_at_ = 0;
  int int_count_ = 0;
  Bytes int_i_, int_r_;
  // EAP-TLS
  std::unique_ptr<octest::TlsServer> tls12_;
  std::unique_ptr<vpntest::TlsServer> tls13_;
  vpntest::InnerEapTlsServer inner_tls_;   // PEAP-TLS
 public:
  std::vector<uint8_t> inner_certificate;  // PEAP-TLS: the certificate the client showed inside
 private:
  SharedPointer<network::vpn::StreamPipe> pipe_;
  Bytes eap_tls_in_, eap_tls_out_;
  size_t eap_tls_out_at_ = 0;
  bool eap_tls_started_ = false, indication_sent_ = false;
  std::unique_ptr<MsChapServer> mschap_;
  vpntest::Tls13Tickets tickets13_;
  octest::TlsServerSessions sessions12_{random_};
  int tunnel_state_ = 0;   // PEAP / EAP-TTLS: 0 handshake, 1 identity asked, 2 inner method, 3 Result sent, 4 done
  uint8_t binding_nonce_[32] = {};
  bool fast_ = false;   // PEAP: this conversation is a fast reconnect
  uint8_t md5_challenge_[16] = {};
  uint8_t md5_id_ = 0;
  // MOBIKE
  bool mobike_agreed_ = false;
  IpAddress last_from_;
  uint16_t last_port_ = 0;
  Bytes cookie2_;
  uint16_t auth_client_cpi_ = 0;   // the CPI of the client's IPCOMP_SUPPORTED in IKE_AUTH (0: none)
  uint8_t auth_transform_ = 0;

  uint32_t random32() {
    uint8_t b[4];
    random_.fill(ByteView(b));
    return r32(b) | 0x1000;
  }
  bool gcm() const { return cfg_.ike_enc == 20; }
  IpAddress self() const { return v6_ ? IpAddress(bed_.lan.b.configuration6().link_local) : IpAddress(bed_.lan.b.configuration().address); }
  // REDIRECT's data (RFC 5685 9.2): the new gateway, then `nonce` (only in IKE_SA_INIT).
  Bytes redirect_data(const Bytes& nonce) const {
    Bytes d;
    if (!cfg_.redirect_fqdn.empty()) {
      d = {3, static_cast<uint8_t>(cfg_.redirect_fqdn.size())};
      d.insert(d.end(), cfg_.redirect_fqdn.begin(), cfg_.redirect_fqdn.end());
    } else {
      const IpAddress me = self();
      const uint8_t last = !me.v6 && me.ipv4.octets[3] == 3 ? 2 : 3;
      d = {1, 4, 10, 0, 0, last};
    }
    append(d, nonce);
    return d;
  }
  // The client's offer among `p` this end takes first (its CPI; 0: none), *transform which.
  uint16_t ipcomp_offer(const std::vector<std::pair<uint8_t, Bytes>>& p, uint8_t* transform) {
    client_ipcomp_offers.clear();
    for (const auto& i : p)
      if (i.first == 41 && i.second.size() == 7 && r16(&i.second[2]) == 16387) client_ipcomp_offers.push_back(i.second[6]);
    for (uint8_t want : cfg_.ipcomp_transforms)
      for (const auto& i : p)
        if (i.first == 41 && i.second.size() == 7 && r16(&i.second[2]) == 16387 && i.second[6] == want) {
          *transform = want;
          return static_cast<uint16_t>(r16(&i.second[4]));
        }
    return 0;
  }
  uint16_t new_cpi() { return static_cast<uint16_t>(300 + random32() % 60000); }
  Bytes ipcomp_notify(uint16_t cpi, uint8_t transform) const {
    Bytes n{0, 0, 0x40, 0x03};
    w16(n, cpi);
    n.push_back(cfg_.ipcomp_answer_unoffered ? 1 : transform);
    return n;
  }

 public:
  // ---- LZS (RFC 2395 2.2), written plainly from the grammar: greedy longest match by brute force, the 11-bit offset form whenever the
  // offset is 128 or more, bits most significant first, an end marker and zero padding.
  static Bytes lzs_encode(const Bytes& in) {
    Bytes out;
    uint32_t acc = 0, n = 0;
    auto bits = [&](uint32_t v, uint32_t k) {
      for (uint32_t i = k; i-- > 0;) {
        acc = (acc << 1) | ((v >> i) & 1);
        if (++n == 8) {
          out.push_back(static_cast<uint8_t>(acc));
          acc = n = 0;
        }
      }
    };
    for (size_t i = 0; i < in.size();) {
      size_t best = 0, offset = 0;
      for (size_t back = 1; back <= 2047 && back <= i; ++back) {
        size_t l = 0;
        while (i + l < in.size() && in[i + l - back] == in[i + l]) ++l;
        if (l > best) best = l, offset = back;
      }
      if (best >= 2) {
        bits(1, 1);
        if (offset < 128) bits(0x80 | offset, 8);
        else bits(offset, 12);
        static const uint32_t code[] = {0, 1, 2, 12, 13, 14}, width[] = {2, 2, 2, 4, 4, 4};
        if (best < 8) {
          bits(code[best - 2], width[best - 2]);
        } else {
          bits(15, 4);
          size_t rest = best - 8;
          while (rest >= 15) bits(15, 4), rest -= 15;
          bits(static_cast<uint32_t>(rest), 4);
        }
        i += best;
      } else {
        bits(0, 1);
        bits(in[i++], 8);
      }
    }
    bits(0x180, 9);
    while (n) bits(0, 1);
    return out;
  }
  static bool lzs_decode(const Bytes& in, Bytes* out) {
    size_t at = 0;
    auto bit = [&](bool* ok) -> uint32_t {
      if (at >= in.size() * 8) {
        *ok = false;
        return 0;
      }
      const uint32_t b = (in[at / 8] >> (7 - at % 8)) & 1;
      ++at;
      return b;
    };
    auto bits = [&](uint32_t k, bool* ok) {
      uint32_t v = 0;
      while (k--) v = (v << 1) | bit(ok);
      return v;
    };
    out->clear();
    for (bool ok = true; ok;) {
      if (!bit(&ok)) {
        const uint32_t b = bits(8, &ok);
        if (ok) out->push_back(static_cast<uint8_t>(b));
        continue;
      }
      uint32_t offset = bit(&ok) ? bits(7, &ok) : bits(11, &ok);
      if (!ok) break;
      if (offset == 0) return true;
      size_t length;
      const uint32_t a = bits(2, &ok);
      if (a < 3) length = 2 + a;
      else {
        const uint32_t b = bits(2, &ok);
        if (b < 3) length = 5 + b;
        else {
          length = 8;
          uint32_t nibble;
          do length += nibble = bits(4, &ok);
          while (ok && nibble == 15);
        }
      }
      if (!ok || offset > out->size()) return false;
      for (size_t k = 0; k < length; ++k) out->push_back((*out)[out->size() - offset]);
    }
    return false;
  }

  // ---- LZJH (RFC 3051: ITU-T V.44 in its packet method, Annex B.1: 1525 codewords, strings of at most 255), written separately from the
  // client's: the encoder keeps only the decoder's string collection (6.2.2) and at each position takes, by brute force, the longest
  // string of it that matches (instead of walking the encoder's node tree of 6.2.1); the decoder follows the rules of 6.4.1 and Table 2
  // one by one, reading bit by bit. Both make the strings in the same order, which is all the two ends must agree on.
  struct LzjhString {
    size_t end, length;   // the last character's position in the history, the length
  };
  static Bytes lzjh_encode(const Bytes& in) {
    Bytes out;
    size_t bit_count = 0;
    auto put = [&](uint32_t v, int k) {   // least significant bit first (6.6)
      for (int i = 0; i < k; ++i, ++bit_count) {
        if (bit_count % 8 == 0) out.push_back(0);
        out.back() |= static_cast<uint8_t>(((v >> i) & 1) << (bit_count % 8));
      }
    };
    std::vector<LzjhString> strings(4);   // codewords 0-3 are the control codes
    int c2 = 6, c5 = 7;
    bool after_codeword = false;
    auto control = [&](uint32_t code) {
      put(1, 1);
      put(code, c2);
      after_codeword = false;
    };
    // The previous code: 0 none, 1 an ordinal or a codeword of string `prev` (the next ordinal or codeword makes it one longer), 2 an
    // extension.
    int prev_kind = 0;
    LzjhString prev{0, 0};
    for (size_t i = 0; i < in.size();) {
      // The string the code at i makes (Table 2), made now: the encoder may use it at once (the decoder then sees codeword C1).
      if (prev_kind == 1 && prev.length < 255 && strings.size() < 1525) strings.push_back({i, prev.length + 1});
      size_t best = 0, best_length = 0;
      for (size_t w = 4; w < strings.size(); ++w) {
        const LzjhString& s = strings[w];
        if (s.length <= best_length || s.length > in.size() - i) continue;
        size_t k = 0;
        while (k < s.length && in[s.end + 1 - s.length + k] == in[i + k]) ++k;
        if (k == s.length) best = w, best_length = k;
      }
      if (!best) {
        if (in[i] > 127 && c5 == 7) control(2), c5 = 8;   // STEPUP (7.11.1)
        put(0, after_codeword ? 2 : 1);
        put(in[i], c5);
        after_codeword = false;
        prev_kind = 1;
        prev = {i, 1};
        ++i;
        continue;
      }
      while (best >= (size_t{1} << c2)) control(2), ++c2;   // STEPUP (7.11.2)
      put(1, 1);
      put(static_cast<uint32_t>(best), c2);
      after_codeword = true;
      const LzjhString s = strings[best];
      i += s.length;
      // Extension: what followed the string where it was made, while it matches, up to a string of 255.
      size_t k = 0;
      while (s.length + k < 255 && i + k < in.size() && in[s.end + 1 + k] == in[i + k]) ++k;
      if (k == 0) {
        prev_kind = 1;
        prev = s;
        continue;
      }
      put(0, 1);
      put(1, 1);
      if (k == 1) {
        put(1, 1);
      } else if (k <= 4) {
        put(0, 1), put(static_cast<uint32_t>(k - 1), 2);
      } else if (k <= 12) {
        put(0, 1), put(0, 2), put(0, 1), put(static_cast<uint32_t>(k - 5), 3);
      } else {
        put(0, 1), put(0, 2), put(1, 1), put(static_cast<uint32_t>(k - 13), 8);
      }
      after_codeword = false;
      if (strings.size() < 1525) strings.push_back({i + k - 1, s.length + k});
      prev_kind = 2;
      i += k;
    }
    control(1);   // FLUSH, then zero bits to the octet (the last byte's unused bits are 0 already)
    return out;
  }
  static bool lzjh_decode(const Bytes& in, Bytes* out) {
    out->clear();
    size_t at = 0;
    bool ok = true;
    auto get = [&](int k) {
      uint32_t v = 0;
      for (int i = 0; i < k; ++i, ++at) {
        if (at >= in.size() * 8) {
          ok = false;
          return 0u;
        }
        v |= ((in[at / 8] >> (at % 8)) & 1u) << i;
      }
      return v;
    };
    std::vector<LzjhString> strings(4);
    int c2 = 6, c5 = 7;
    enum { kNone, kOrdinal, kCodeword, kExtension } prev_kind = kNone;
    LzjhString prev{0, 0};   // the previous ordinal's or codeword's string
    bool after_codeword = false;
    for (bool first = true;; first = false) {
      // A STEPUP applies to whichever code follows it (7.11.1, 7.11.2).
      bool stepup = false;
      int prefix;
      for (;;) {
        prefix = static_cast<int>(get(1));
        if (!ok) return false;
        if (stepup) {
          if (prefix == 1) {
            if (++c2 > 11) return false;
          } else {
            if (c5 == 8) return false;
            c5 = 8;
          }
          stepup = false;
        }
        if (prefix == 0) break;
        const uint32_t value = get(c2);
        const bool was_first = first;
        first = false;
        if (!ok) return false;
        if (value == 2) {
          stepup = true;
          after_codeword = false;
          continue;
        }
        if (value == 1) return true;   // FLUSH: the rest is padding (RFC 3051 2.3)
        if (value == 0) {              // ETM: in the first byte only, the original data follows (Annex B)
          if (!was_first) return false;
          out->assign(in.begin() + static_cast<long>((at + 7) / 8), in.end());
          return true;
        }
        if (value == 3) {              // REINIT
          strings.resize(4);
          c2 = 6, c5 = 7;
          prev_kind = kNone;
          after_codeword = false;
          continue;
        }
        // A codeword (6.4.1 rules 2 to 4, 6).
        const size_t c1 = strings.size();
        if (value > c1) return false;
        const bool appends = (prev_kind == kOrdinal || prev_kind == kCodeword) && prev.length < 255 && c1 < 1525;
        if (value == c1) {
          if (!appends) return false;
          const size_t start = out->size(), from = prev.end + 1 - prev.length;
          for (size_t k = 0; k < prev.length; ++k) out->push_back((*out)[from + k]);
          out->push_back((*out)[from]);
          strings.push_back({start, prev.length + 1});
          prev = strings[value];
        } else {
          const LzjhString s = strings[value];
          if (appends) strings.push_back({out->size(), prev.length + 1});
          for (size_t k = 0; k < s.length; ++k) out->push_back((*out)[s.end + 1 - s.length + k]);
          prev = s;
        }
        prev_kind = kCodeword;
        after_codeword = true;
      }
      if (after_codeword && get(1) == 1) {
        // A string extension (6.4.1 rule 5) of the previous codeword's string.
        size_t n;
        if (get(1) == 1) n = 1;
        else if (const uint32_t two = get(2); two != 0) n = two + 1;
        else if (get(1) == 0) n = get(3) + 5;
        else n = get(8) + 13;
        if (!ok || prev.length + n > 255) return false;
        for (size_t k = 0; k < n; ++k) out->push_back((*out)[prev.end + 1 + k]);
        if (strings.size() < 1525) strings.push_back({out->size() - 1, prev.length + n});
        prev_kind = kExtension;
        after_codeword = false;
        continue;
      }
      // An ordinal (6.4.1 rule 1).
      const uint32_t ordinal = get(c5);
      if (!ok) return false;
      if ((prev_kind == kOrdinal || prev_kind == kCodeword) && prev.length < 255 && strings.size() < 1525)
        strings.push_back({out->size(), prev.length + 1});
      out->push_back(static_cast<uint8_t>(ordinal));
      prev_kind = kOrdinal;
      prev = {out->size() - 1, 1};
      after_codeword = false;
    }
  }

 private:
  bool eap() const { return cfg_.auth != Ikev2ServerConfig::Auth::Psk && cfg_.auth != Ikev2ServerConfig::Auth::Cert; }
  bool tls_eap() const {
    return cfg_.auth == Ikev2ServerConfig::Auth::EapTls || cfg_.auth == Ikev2ServerConfig::Auth::EapPeap || cfg_.auth == Ikev2ServerConfig::Auth::EapTtls;
  }
  uint8_t tls_type() const { return cfg_.auth == Ikev2ServerConfig::Auth::EapPeap ? 25 : cfg_.auth == Ikev2ServerConfig::Auth::EapTtls ? 21 : 13; }
  // The key of the last IKE_AUTH payloads (RFC 7296 2.16): the MSK, or SK_pi / SK_pr after a method without keys.
  const Bytes& eap_key(bool client) const { return !msk_.empty() ? msk_ : client ? sa_->sk_pi : sa_->sk_pr; }
  // RFC 7296 2.23: SHA-1(SPIi | SPIr | address | port).
  static Bytes nat_hash(uint64_t spi_i, uint64_t spi_r, const IpAddress& a, uint16_t port) {
    Bytes in;
    w64(in, spi_i);
    w64(in, spi_r);
    if (a.v6) in.insert(in.end(), a.ipv6.bytes, a.ipv6.bytes + 16);
    else in.insert(in.end(), a.ipv4.octets, a.ipv4.octets + 4);
    w16(in, port);
    return digest(crypto::HashKind::Sha1, in);
  }
  static Bytes notify(uint16_t type, const Bytes& data = Bytes()) {
    Bytes n{0, 0};
    w16(n, type);
    append(n, data);
    return n;
  }
  size_t ike_enc_bytes() const { return cfg_.ike_key_bits / 8 + (gcm() ? 4 : 0); }
  size_t ike_integ_bytes() const { return gcm() ? 0 : 32; }
  size_t esp_enc_bytes() const { return cfg_.esp_enc == 12 ? cfg_.esp_key_bits / 8u : cfg_.esp_enc == 28 ? 36 : cfg_.esp_key_bits / 8u + 4; }
  size_t esp_integ_bytes() const { return cfg_.esp_enc == 12 ? 32 : 0; }

  // ---- messages
  static Bytes header(uint64_t spi_i, uint64_t spi_r, uint8_t next, uint8_t exchange, uint8_t flags, uint32_t mid, uint32_t length) {
    Bytes h;
    w64(h, spi_i);
    w64(h, spi_r);
    h.push_back(next);
    h.push_back(0x20);
    h.push_back(exchange);
    h.push_back(flags);
    w32(h, mid);
    w32(h, length);
    return h;
  }
  // An SK (or, with total > 0, SKF) message with `inner`.
  Bytes seal(const Sa& sa, uint8_t exchange, uint8_t flags, uint32_t mid, uint8_t first, const Bytes& inner, uint16_t number = 0, uint16_t total = 0) {
    const bool frag = total > 0;
    const size_t iv = gcm() ? 8 : 16, icv = gcm() ? 16 : 16, block = gcm() ? 1 : 16;
    Bytes plain = inner;
    const size_t pad = (block - (plain.size() + 1) % block) % block;
    plain.insert(plain.end(), pad, 0);
    plain.push_back(static_cast<uint8_t>(pad));
    const size_t sk_len = (frag ? 8 : 4) + iv + plain.size() + icv;
    Bytes m = header(sa.spi_i, sa.spi_r, frag ? 53 : 46, exchange, static_cast<uint8_t>(flags | (sa.initiator ? 0x08 : 0)), mid, static_cast<uint32_t>(28 + sk_len));
    m.push_back(frag && number != 1 ? 0 : first);
    m.push_back(0);
    w16(m, static_cast<uint32_t>(sk_len));
    if (frag) {
      w16(m, number);
      w16(m, total);
    }
    Bytes ivb(iv);
    random_.fill(ByteView(ivb.data(), iv));
    const Bytes aad = m;
    append(m, ivb);
    const Bytes& ek = sa.initiator ? sa.sk_ei : sa.sk_er;
    if (gcm()) {
      crypto::AesGcm g;
      g.set_key(ConstByteView(ek.data(), ek.size() - 4));
      uint8_t nonce[12], tag[16];
      std::memcpy(nonce, ek.data() + ek.size() - 4, 4);
      std::memcpy(nonce + 4, ivb.data(), 8);
      g.seal(nonce, view(aad), ByteView(plain.data(), plain.size()), tag);
      append(m, plain);
      m.insert(m.end(), tag, tag + 16);
    } else {
      crypto::Aes a;
      a.set_key(view(ek));
      a.cbc(ivb.data(), ByteView(plain.data(), plain.size()), false);
      append(m, plain);
      const Bytes mac = hmac(crypto::HashKind::Sha256, sa.initiator ? sa.sk_ai : sa.sk_ar, m);
      m.insert(m.end(), mac.begin(), mac.begin() + 16);
    }
    return m;
  }
  // Opens the client's SK / SKF payload: the plaintext chain. For SKF, *number and *total.
  bool open(const Sa& sa, const Bytes& m, Bytes* plain, uint16_t* number, uint16_t* total) {
    const bool frag = m[16] == 53;
    const size_t body_at = 28 + 4 + (frag ? 4 : 0);
    const size_t iv = gcm() ? 8 : 16, icv = 16;
    if (m.size() < body_at + iv + icv + 1) return false;
    if (frag) {
      *number = static_cast<uint16_t>(r16(m.data() + 32));
      *total = static_cast<uint16_t>(r16(m.data() + 34));
    }
    Bytes body(m.begin() + body_at + iv, m.end() - icv);
    const Bytes& ek = sa.initiator ? sa.sk_er : sa.sk_ei;
    if (gcm()) {
      crypto::AesGcm g;
      g.set_key(ConstByteView(ek.data(), ek.size() - 4));
      uint8_t nonce[12];
      std::memcpy(nonce, ek.data() + ek.size() - 4, 4);
      std::memcpy(nonce + 4, m.data() + body_at, 8);
      if (!g.open(nonce, ConstByteView(m.data(), body_at), ByteView(body.data(), body.size()), m.data() + m.size() - 16)) return false;
    } else {
      const Bytes mac = hmac(crypto::HashKind::Sha256, sa.initiator ? sa.sk_ar : sa.sk_ai, Bytes(m.begin(), m.end() - icv));
      if (std::memcmp(mac.data(), m.data() + m.size() - icv, icv) != 0 || body.size() % 16) return false;
      crypto::Aes a;
      a.set_key(view(ek));
      a.cbc(m.data() + body_at, ByteView(body.data(), body.size()), true);
    }
    const uint8_t pad = body.back();
    if (pad + 1u > body.size()) return false;
    body.resize(body.size() - 1 - pad);
    *plain = body;
    return true;
  }
  void send_datagrams(const std::vector<Bytes>& d, bool on_natt) {
    for (const Bytes& m : d) out_ike(m, client_, on_natt ? client_natt_port_ : client_ike_port_, on_natt);
  }
  bool on_natt_ = false;
  void respond(Sa& sa, uint8_t exchange, uint32_t mid, const Chain& c, bool fragment = false) {
    const Bytes inner = c.bytes();
    std::vector<Bytes> out;
    if (fragment && client_fragmentation_ && inner.size() > 300) {
      const size_t piece = 300;
      const uint16_t total = static_cast<uint16_t>((inner.size() + piece - 1) / piece);
      for (uint16_t i = 0; i < total; ++i) {
        const size_t at = i * piece, n = std::min(piece, inner.size() - at);
        out.push_back(seal(sa, exchange, 0x20, mid, c.first(), Bytes(inner.begin() + at, inner.begin() + at + n), i + 1, total));
        ++fragments_out;
      }
    } else {
      out.push_back(seal(sa, exchange, 0x20, mid, c.first(), inner));
    }
    if (cfg_.tamper_auth_response && exchange == 35 && fragment) {
      Bytes bad = out[0];
      bad[bad.size() - 3] ^= 1;
      send_datagrams({bad}, on_natt_);
      cfg_.tamper_auth_response = false;
    }
    sa.last_answered = mid;
    sa.last_response = out;
    send_datagrams(out, on_natt_);
  }
  struct Pending {
    uint32_t mid = 0;
    uint8_t exchange = 0;
    bool active = false;
  } pending_;
  // (`fragment`: in IKE fragments of 300 bytes when the client takes them: a request with an ML-KEM key would not fit a datagram)
  void send_request(uint8_t exchange, const Chain& c, bool fragment = false) {
    pending_.mid = sa_->next_request++;
    pending_.exchange = exchange;
    pending_.active = true;
    const Bytes inner = c.bytes();
    if (!(fragment && client_fragmentation_ && inner.size() > 300)) {
      send_datagrams({seal(*sa_, exchange, 0, pending_.mid, c.first(), inner)}, on_natt_);
      return;
    }
    std::vector<Bytes> out;
    const size_t piece = 300;
    const uint16_t total = static_cast<uint16_t>((inner.size() + piece - 1) / piece);
    for (uint16_t i = 0; i < total; ++i) {
      const size_t at = i * piece, n = std::min(piece, inner.size() - at);
      out.push_back(seal(*sa_, exchange, 0, pending_.mid, c.first(), Bytes(inner.begin() + at, inner.begin() + at + n), i + 1, total));
      ++fragments_out;
    }
    send_datagrams(out, on_natt_);
  }
  void notify_only(const Bytes& request_header, uint16_t type, const Bytes& data, uint64_t spi_r) {
    Chain c;
    Bytes n{0, 0};
    w16(n, type);
    append(n, data);
    c.add(41, n);
    const Bytes body = c.bytes();
    Bytes m = header(r64(request_header.data()), spi_r, 41, request_header[18], 0x20, r32(request_header.data() + 20), static_cast<uint32_t>(28 + body.size()));
    append(m, body);
    out_ike(m, client_, on_natt_ ? client_natt_port_ : client_ike_port_, on_natt_);
  }

  // ---- SA payloads
  struct Offer {
    uint8_t number = 0, protocol = 0;
    Bytes spi;
    std::vector<std::pair<uint8_t, std::pair<uint16_t, uint16_t>>> transforms;   // type, (id, key bits)
    bool has(uint8_t type, uint16_t id, uint16_t bits = 0) const {
      for (const auto& t : transforms)
        if (t.first == type && t.second.first == id && t.second.second == bits) return true;
      return false;
    }
    bool has_type(uint8_t type) const {
      for (const auto& t : transforms)
        if (t.first == type) return true;
      return false;
    }
  };
  static std::vector<Offer> parse_sa(const Bytes& body) {
    std::vector<Offer> out;
    size_t at = 0;
    while (at + 8 <= body.size()) {
      const uint8_t more = body[at];
      const size_t len = r16(&body[at + 2]);
      if (len < 8 || at + len > body.size()) break;
      Offer o;
      o.number = body[at + 4];
      o.protocol = body[at + 5];
      const uint8_t spi_size = body[at + 6], count = body[at + 7];
      o.spi.assign(body.begin() + at + 8, body.begin() + at + 8 + spi_size);
      size_t t = at + 8 + spi_size;
      for (uint8_t i = 0; i < count && t + 8 <= at + len; ++i) {
        const size_t tlen = r16(&body[t + 2]);
        if (tlen < 8) break;
        uint16_t bits = 0;
        for (size_t a = t + 8; a + 4 <= t + tlen; a += 4)
          if (r16(&body[a]) == (0x8000 | 14)) bits = static_cast<uint16_t>(r16(&body[a + 2]));
        o.transforms.push_back({body[t + 4], {static_cast<uint16_t>(r16(&body[t + 6])), bits}});
        t += tlen;
      }
      out.push_back(o);
      at += len;
      if (more == 0) break;
    }
    return out;
  }
  static Bytes transform(uint8_t type, uint16_t id, uint16_t bits, bool last) {
    Bytes t{static_cast<uint8_t>(last ? 0 : 3), 0, 0, 0, type, 0};
    w16(t, id);
    if (bits) {
      w16(t, 0x8000 | 14);
      w16(t, bits);
    }
    t[3] = static_cast<uint8_t>(t.size());
    return t;
  }
  // One proposal with exactly the transforms given.
  static Bytes sa_chosen(uint8_t number, uint8_t protocol, const Bytes& spi, uint16_t enc, uint16_t bits, uint16_t integ, uint16_t prf, uint16_t group,
                         bool esn_none = true, const std::vector<std::pair<uint8_t, uint16_t>>& extra = {}) {
    std::vector<Bytes> ts;
    ts.push_back(transform(1, enc, enc == 28 ? 0 : bits, false));
    if (prf && protocol == 1) ts.push_back(transform(2, prf, 0, false));
    if (integ) ts.push_back(transform(3, integ, 0, false));
    if (group) ts.push_back(transform(4, group, 0, false));
    for (const auto& x : extra) ts.push_back(transform(x.first, x.second, 0, false));
    if (protocol == 3 && esn_none) ts.push_back(transform(5, 0, 0, false));
    ts.back()[0] = 0;
    Bytes p{0, 0, 0, 0, number, protocol, static_cast<uint8_t>(spi.size()), static_cast<uint8_t>(ts.size())};
    append(p, spi);
    for (const Bytes& t : ts) append(p, t);
    p[2] = static_cast<uint8_t>(p.size() >> 8);
    p[3] = static_cast<uint8_t>(p.size());
    return p;
  }
  // The additional key exchanges this end takes from `o` (RFC 9370 2.2.1): for each type offered, the method it wants if offered, or
  // NONE if offered; false if a type cannot be answered (then the proposal is skipped). Types not offered stay out of *chosen.
  bool choose_addke(const Offer& o, std::vector<std::pair<uint8_t, uint16_t>>* chosen) const { return choose_addke(o, chosen, cfg_.addke); }
  bool choose_addke(const Offer& o, std::vector<std::pair<uint8_t, uint16_t>>* chosen, const std::vector<uint16_t>& list) const {
    chosen->clear();
    for (uint8_t type = 6; type <= 12; ++type) {
      if (!o.has_type(type)) continue;
      const size_t at = type - 6u;
      const uint16_t want = at < list.size() ? list[at] : 0;
      if (!o.has(type, want)) return false;
      chosen->push_back({type, want});
    }
    return true;
  }
  const Offer* choose_ike(const std::vector<Offer>& offers, bool* group_offered) const {
    *group_offered = false;
    for (const Offer& o : offers) {
      if (o.protocol != 1) continue;
      bool any_addke = false;
      for (uint8_t type = 6; type <= 12; ++type) any_addke |= o.has_type(type);
      std::vector<std::pair<uint8_t, uint16_t>> chosen;
      if (any_addke && (!cfg_.intermediate || !client_intermediate || !choose_addke(o, &chosen))) continue;
      const bool enc = o.has(1, cfg_.ike_enc, cfg_.ike_key_bits), prf = o.has(2, 5), integ = gcm() ? true : o.has(3, 12);
      if (enc && prf && integ) {
        if (o.has(4, cfg_.group)) {
          *group_offered = true;
          return &o;
        }
      }
    }
    return nullptr;
  }
  const Offer* choose_esp(const std::vector<Offer>& offers, std::vector<std::pair<uint8_t, uint16_t>>* addke = nullptr) const {
    std::vector<std::pair<uint8_t, uint16_t>> chosen;
    for (const Offer& o : offers)
      if (o.protocol == 3 && o.spi.size() == 4 && o.has(1, cfg_.esp_enc, cfg_.esp_enc == 28 ? 0 : cfg_.esp_key_bits) && (cfg_.esp_enc != 12 || o.has(3, 12)) &&
          choose_addke(o, &chosen, cfg_.esp_addke)) {
        if (addke) *addke = chosen;
        return &o;
      }
    return nullptr;
  }

  // ---- keys
  void derive_ike(Sa& sa, const Bytes& skeyseed, const Bytes& ni, const Bytes& nr) {
    Bytes seed = cat({ni, nr});
    w64(seed, sa.spi_i);
    w64(seed, sa.spi_r);
    const size_t e = ike_enc_bytes(), a = ike_integ_bytes();
    const Bytes km = prf_plus(crypto::HashKind::Sha256, skeyseed, seed, 32 * 3 + 2 * a + 2 * e);
    size_t at = 0;
    auto take = [&](size_t n) {
      Bytes v(km.begin() + at, km.begin() + at + n);
      at += n;
      return v;
    };
    sa.sk_d = take(32);
    sa.sk_ai = take(a);
    sa.sk_ar = take(a);
    sa.sk_ei = take(e);
    sa.sk_er = take(e);
    sa.sk_pi = take(32);
    sa.sk_pr = take(32);
  }
  Child* make_child(const Bytes& shared, const Bytes& ni, const Bytes& nr, uint32_t initiator_spi_target, uint32_t responder_spi_target, bool server_initiated) {
    return make_child_keys(cat({shared, ni, nr}), initiator_spi_target, responder_spi_target, server_initiated);
  }
  Child* make_child_keys(const Bytes& material, uint32_t initiator_spi_target, uint32_t responder_spi_target, bool server_initiated) {
    // KEYMAT = prf+(SK_d, [g^ir] | Ni | Nr [| SK(1) | ...]): initiator-to-responder encryption, integrity, then the other way.
    const size_t e = esp_enc_bytes(), a = esp_integ_bytes();
    const Bytes km = prf_plus(crypto::HashKind::Sha256, sa_->sk_d, material, 2 * (e + a));
    auto child = std::make_unique<Child>();
    ServerEsp i_to_r, r_to_i;
    for (ServerEsp* s : {&i_to_r, &r_to_i}) {
      s->enc = cfg_.esp_enc;
      s->integ = cfg_.esp_enc == 12 ? 12 : 0;
    }
    i_to_r.ekey.assign(km.begin(), km.begin() + e);
    i_to_r.akey.assign(km.begin() + e, km.begin() + e + a);
    r_to_i.ekey.assign(km.begin() + e + a, km.begin() + 2 * e + a);
    r_to_i.akey.assign(km.begin() + 2 * e + a, km.end());
    // i_to_r goes to the exchange's responder, which owns `responder_spi_target`.
    i_to_r.spi = responder_spi_target;
    r_to_i.spi = initiator_spi_target;
    if (server_initiated) {
      child->out = i_to_r;
      child->in = r_to_i;
    } else {
      child->in = i_to_r;
      child->out = r_to_i;
    }
    children_.push_back(std::move(child));
    return children_.back().get();
  }
  void remove_child(Child* c) {
    for (size_t i = 0; i < children_.size(); ++i)
      if (children_[i].get() == c) {
        if (current_ == c) current_ = nullptr;
        children_.erase(children_.begin() + i);
        return;
      }
  }

  // ---- traffic selectors and configuration
  static Bytes ts(const std::vector<std::pair<Bytes, Bytes>>& ranges) {
    Bytes b{static_cast<uint8_t>(ranges.size()), 0, 0, 0};
    for (const auto& r : ranges) {
      const bool v6 = r.first.size() == 16;
      b.push_back(v6 ? 8 : 7);
      b.push_back(0);
      w16(b, v6 ? 40 : 16);
      w16(b, 0);
      w16(b, 65535);
      append(b, r.first);
      append(b, r.second);
    }
    return b;
  }
  Bytes ts_server_side() const {
    std::vector<std::pair<Bytes, Bytes>> r;
    if (cfg_.split) {
      r.push_back({Bytes{10, 99, 0, 0}, Bytes{10, 99, 0, 255}});
      if (cfg_.give_ipv6) r.push_back({from_hex("fd990000000000000000000000000000"), from_hex("fd99000000000000ffffffffffffffff")});
    } else {
      r.push_back({Bytes{0, 0, 0, 0}, Bytes{255, 255, 255, 255}});
      if (cfg_.give_ipv6) r.push_back({Bytes(16, 0), Bytes(16, 0xFF)});
    }
    return ts(r);
  }
  Bytes ts_client_side() const {
    std::vector<std::pair<Bytes, Bytes>> r;
    r.push_back({Bytes{10, 99, 0, 2}, Bytes{10, 99, 0, 2}});
    if (cfg_.give_ipv6) r.push_back({from_hex("fd990000000000000000000000000002"), from_hex("fd990000000000000000000000000002")});
    return ts(r);
  }
  Bytes cp_reply() const {
    Bytes b{2, 0, 0, 0};
    auto attr = [&](uint16_t type, const Bytes& v) {
      w16(b, type);
      w16(b, static_cast<uint32_t>(v.size()));
      append(b, v);
    };
    attr(1, Bytes{10, 99, 0, 2});
    attr(2, Bytes{255, 255, 255, 0});
    if (cfg_.give_dns) attr(3, Bytes{10, 99, 0, 53});
    if (cfg_.give_ipv6) {
      Bytes a6 = from_hex("fd990000000000000000000000000002");
      a6.push_back(64);
      attr(8, a6);
      if (cfg_.give_dns) attr(10, from_hex("fd990000000000000000000000000053"));
    }
    const char* domain = "corp.example.test";
    attr(25, Bytes(domain, domain + std::strlen(domain)));
    for (const std::string& d : cfg_.more_domains) attr(25, Bytes(d.begin(), d.end()));
    if (cfg_.split) attr(13, Bytes{10, 99, 0, 0, 255, 255, 255, 0});
    return b;
  }

  // ---- AUTH
  Bytes octets(bool client, const Bytes& id_body) const {
    const Bytes mac = hmac(crypto::HashKind::Sha256, client ? sa_->sk_pi : sa_->sk_pr, id_body);
    if (int_count_ == 0) return cat({client ? msg1_ : msg2_, client ? nr_ : ni_, mac});
    // RFC 9242 3.3.2: | IntAuth_iN | IntAuth_rN | IKE_AUTH_MID, the message ID this end expects the first IKE_AUTH to have.
    Bytes mid;
    w32(mid, static_cast<uint32_t>(int_count_ + 1));
    return cat({client ? msg1_ : msg2_, client ? nr_ : ni_, mac, int_i_, int_r_, mid});
  }
  static Bytes shared_key_auth(const Bytes& key, const Bytes& octets) {
    const char* pad = "Key Pad for IKEv2";
    return hmac(crypto::HashKind::Sha256, hmac(crypto::HashKind::Sha256, key, Bytes(pad, pad + 17)), octets);
  }
  Bytes server_signature_auth() {
    const Bytes o = octets(false, idr_body());
    ByteBuffer sig(bed_.lan.alloc);
    Bytes auth;
    if (cfg_.rfc7427) {
      assert(key_->sign(network::vpn::ipsec::SignatureScheme::RsaPkcs1Sha256, view(o), false, random_, &sig));
      auth = {14, 0, 0, 0, 15};
      append(auth, from_hex("300d06092a864886f70d01010b0500"));
    } else {
      assert(key_->sign(network::vpn::ipsec::SignatureScheme::RsaPkcs1Sha1, view(o), false, random_, &sig));
      auth = {1, 0, 0, 0};
    }
    append(auth, sig.view());
    return auth;
  }
  Bytes idr_body() const {
    const char* name = "vpn.example.test";
    Bytes b{2, 0, 0, 0};
    b.insert(b.end(), name, name + std::strlen(name));
    return b;
  }
  // The client's signature over its octets, from the certificate it sent.
  bool verify_client_signature(const Bytes& cert_der, const Bytes& auth) {
    crypto::Certificate leaf;
    if (crypto::parse_certificate(view(cert_der), &leaf) != crypto::CertStatus::Ok) return false;
    if (cfg_.client_ca_pem) {
      network::vpn::ipsec::CertificateSet ca(bed_.lan.alloc);
      if (!ca.add_pem(StringView(cfg_.client_ca_pem))) return false;
      crypto::Certificate issuer;
      if (crypto::parse_certificate(ca.at(0), &issuer) != crypto::CertStatus::Ok || !leaf.issuer.equals(issuer.subject)) return false;
    }
    if (auth.size() < 5) return false;
    const Bytes o = octets(true, idi_);
    const uint8_t method = auth[0];
    Bytes data(auth.begin() + 4, auth.end());
    crypto::HashKind hash = crypto::HashKind::Sha256;
    bool ecdsa = false, der = false;
    if (method == 14) {
      const size_t n = data[0];
      if (data.size() < 1 + n) return false;
      const Bytes alg(data.begin() + 1, data.begin() + 1 + n);
      data.erase(data.begin(), data.begin() + 1 + n);
      if (alg == from_hex("300a06082a8648ce3d040302")) ecdsa = der = true;
      else if (alg == from_hex("300a06082a8648ce3d040303")) ecdsa = der = true, hash = crypto::HashKind::Sha384;
      else if (alg == from_hex("300d06092a864886f70d01010b0500")) hash = crypto::HashKind::Sha256;
      else if (alg == from_hex("300d06092a864886f70d01010c0500")) hash = crypto::HashKind::Sha384;
      else if (alg == from_hex("300d06092a864886f70d01010d0500")) hash = crypto::HashKind::Sha512;
      else return false;
    } else if (method == 9) {
      ecdsa = true;
    } else if (method == 1) {
      hash = crypto::HashKind::Sha1;
    } else {
      return false;
    }
    const Bytes d = digest(hash, o);
    if (!ecdsa)
      return crypto::rsa_verify(crypto::RsaPadding::Pkcs1V15, hash, leaf.rsa_modulus, leaf.rsa_exponent, d.data(), view(data));
    Bytes r, s;
    if (der) {
      // SEQUENCE { INTEGER r, INTEGER s }
      if (data.size() < 8 || data[0] != 0x30) return false;
      size_t at = 2;
      auto integer = [&](Bytes* out) {
        if (at + 2 > data.size() || data[at] != 2) return false;
        const size_t n = data[at + 1];
        if (at + 2 + n > data.size()) return false;
        out->assign(data.begin() + at + 2, data.begin() + at + 2 + n);
        while (out->size() > 1 && (*out)[0] == 0) out->erase(out->begin());
        at += 2 + n;
        return true;
      };
      if (!integer(&r) || !integer(&s)) return false;
    } else {
      r.assign(data.begin(), data.begin() + data.size() / 2);
      s.assign(data.begin() + data.size() / 2, data.end());
    }
    return crypto::ecdsa_verify(crypto::EcCurve::P256, leaf.ec_point, d.data(), static_cast<uint32_t>(d.size()), view(r), view(s));
  }

  // ---- IKE_SA_INIT
  void sa_init(const Bytes& m) {
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(m[16], m.data() + 28, m.size() - 28, &p)) return;
    const uint64_t spi_i = r64(m.data());
    if (sa_ && sa_->spi_i == spi_i && !msg1_.empty() && m == msg1_) {   // (a retransmission)
      out_ike(msg2_, client_, on_natt_ ? client_natt_port_ : client_ike_port_, on_natt_);
      return;
    }
    ++sa_inits;
    client_redirect_supported = false;
    redirected_from.clear();
    for (const auto& i : p) {
      if (i.first != 41 || i.second.size() < 4) continue;
      if (r16(&i.second[2]) == 16406) client_redirect_supported = true;
      if (r16(&i.second[2]) == 16408) redirected_from.assign(i.second.begin() + 4, i.second.end());
    }
    client_intermediate = false;
    for (const auto& i : p)
      if (i.first == 41 && i.second.size() >= 4 && r16(&i.second[2]) == 16438) client_intermediate = true;
    const bool may_redirect = client_redirect_supported || !redirected_from.empty();
    if (cfg_.redirect == Ikev2ServerConfig::Redirect::SaInit && may_redirect && cfg_.redirect_times > 0) {
      if (const Bytes* ni = find(p, 40)) {
        Bytes nonce = *ni;
        if (cfg_.redirect_bad_nonce) nonce[0] ^= 1;
        --cfg_.redirect_times;
        ++redirects_sent;
        notify_only(m, 16407, redirect_data(nonce), 0);
        if (on_redirect) on_redirect();
        return;
      }
    }
    Bytes cookie_value = hmac(crypto::HashKind::Sha256, cookie_secret_, Bytes(m.begin(), m.begin() + 8));
    cookie_value.resize(16);
    bool cookie_ok = false;
    for (const auto& i : p)
      if (i.first == 41 && i.second.size() >= 4 && r16(&i.second[2]) == 16390) cookie_ok = Bytes(i.second.begin() + 4, i.second.end()) == cookie_value;
    if (cfg_.require_cookie && !cookie_ok) {
      ++cookies;
      notify_only(m, 16390, cookie_value, 0);
      return;
    }
    const Bytes* sa = find(p, 33);
    const Bytes* ke = find(p, 34);
    const Bytes* ni = find(p, 40);
    if (!sa || !ke || !ni || ke->size() < 4) return;
    bool group_offered = false;
    const std::vector<Offer> offers = parse_sa(*sa);
    sa_init_groups.clear();
    for (const Offer& o : offers)
      for (const auto& t : o.transforms)
        if (t.first == 4) sa_init_groups.push_back(t.second.first);
    const Offer* chosen = choose_ike(offers, &group_offered);
    if (!chosen) {
      notify_only(m, 14, Bytes(), 0);
      return;
    }
    if (r16(ke->data()) != cfg_.group) {
      ++invalid_ke;
      Bytes g;
      w16(g, cfg_.group);
      notify_only(m, 17, g, 0);
      return;
    }
    Bytes shared, ke_answer;
    if (!ke_respond(cfg_.group, Bytes(ke->begin() + 4, ke->end()), &ke_answer, &shared) || shared.empty()) {
      // (draft-ietf-ipsecme-ikev2-mlkem 2.2: an encapsulation key that fails FIPS 203 7.2 is refused with INVALID_SYNTAX)
      ++invalid_syntax_sent;
      notify_only(m, 7, Bytes(), 0);
      return;
    }
    sa_init_bytes = m.size();
    sa_ = std::make_unique<Sa>();
    old_sa_.reset();
    children_.clear();
    current_ = nullptr;
    up = false;
    eap_done_ = false;
    eap_tls_started_ = false;
    mobike_agreed_ = false;
    sa_->spi_i = spi_i;
    sa_->spi_r = (uint64_t{random32()} << 32) | random32();
    sa_->expect = 1;
    ni_ = *ni;
    nr_.assign(32, 0);
    random_.fill(ByteView(nr_.data(), nr_.size()));
    derive_ike(*sa_, hmac(crypto::HashKind::Sha256, cat({ni_, nr_}), shared), ni_, nr_);
    std::vector<std::pair<uint8_t, uint16_t>> addke;
    if (!choose_addke(*chosen, &addke)) return;
    addke_chosen.clear();
    for (const auto& x : addke) {
      addke_chosen.resize(x.first - 5u, 0);
      addke_chosen[x.first - 6u] = x.second;
    }
    client_addke.clear();
    for (const Offer& o : offers)
      if (client_addke.empty())
        for (const auto& t : o.transforms)
          if (t.first >= 6 && t.first <= 12) client_addke.push_back(static_cast<uint16_t>((t.first - 5u) * 100u + t.second.first));
    if (cfg_.addke_omit) addke.clear(), addke_chosen.clear();
    addke_at_ = 0;
    int_count_ = 0;
    int_i_.clear();
    int_r_.clear();
    // NAT detection.
    auto nat_hash = [&](uint64_t spi_r, const IpAddress& a, uint16_t port) {
      Bytes in;
      w64(in, spi_i);
      w64(in, spi_r);
      if (a.v6) in.insert(in.end(), a.ipv6.bytes, a.ipv6.bytes + 16);
      else in.insert(in.end(), a.ipv4.octets, a.ipv4.octets + 4);
      w16(in, port);
      return digest(crypto::HashKind::Sha1, in);
    };
    const uint16_t from_port = on_natt_ ? client_natt_port_ : client_ike_port_;
    client_nat = false;
    client_fragmentation_ = client_hashes_ = false;
    for (const auto& i : p) {
      if (i.first != 41 || i.second.size() < 4) continue;
      const uint16_t type = static_cast<uint16_t>(r16(&i.second[2]));
      const Bytes data(i.second.begin() + 4, i.second.end());
      if (type == 16388) client_nat = data != nat_hash(0, client_, from_port);
      if (type == 16430) client_fragmentation_ = cfg_.fragmentation;
      if (type == 16431) client_hashes_ = true;
    }
    encapsulate_ = client_nat;
    const IpAddress self = v6_ ? IpAddress(bed_.lan.b.configuration6().link_local) : IpAddress(bed_.lan.b.configuration().address);
    Chain c;
    Bytes spi_none;
    c.add(33, sa_chosen(chosen->number, 1, spi_none, cfg_.ike_enc, cfg_.ike_key_bits, gcm() ? 0 : 12, 5, cfg_.group, true, addke));
    Bytes kep;
    w16(kep, cfg_.group);
    w16(kep, 0);
    append(kep, ke_answer);
    c.add(34, kep);
    c.add(40, nr_);
    Bytes n;
    n = {0, 0, 0x40, 0x04};
    append(n, nat_hash(sa_->spi_r, self, on_natt_ ? 4500 : 500));
    c.add(41, n);
    n = {0, 0, 0x40, 0x05};
    append(n, nat_hash(sa_->spi_r, client_, from_port));
    c.add(41, n);
    if (cfg_.fragmentation) c.add(41, Bytes{0, 0, 0x40, 0x2e});
    if (cfg_.rfc7427) c.add(41, Bytes{0, 0, 0x40, 0x2f, 0, 2, 0, 3, 0, 4});
    if (cfg_.intermediate && cfg_.intermediate_notify && client_intermediate) c.add(41, notify(16438));
    if (cfg_.childless) c.add(41, notify(16418));
    const Bytes body = c.bytes();
    msg1_ = m;
    msg2_ = header(spi_i, sa_->spi_r, c.first(), 34, 0x20, 0, static_cast<uint32_t>(28 + body.size()));
    append(msg2_, body);
    out_ike(msg2_, client_, from_port, on_natt_);
  }

  // ---- IKE_INTERMEDIATE (RFC 9242) with additional key exchanges (RFC 9370)
  size_t next_addke() const {
    size_t i = addke_at_;
    while (i < addke_chosen.size() && addke_chosen[i] == 0) ++i;
    return i;
  }
  // RFC 9242 3.3.2: A | P of one IKE_INTERMEDIATE message as if it came whole, without IV, padding and ICV.
  static Bytes intermediate_octets(const Bytes& header28, uint8_t first, uint8_t flags, const Bytes& plain) {
    Bytes a(header28.begin(), header28.begin() + 28);
    a[16] = 46;
    const uint32_t total = static_cast<uint32_t>(28 + 4 + plain.size());
    for (int k = 0; k < 4; ++k) a[24 + k] = static_cast<uint8_t>(total >> (24 - 8 * k));
    a.push_back(first);
    a.push_back(flags);
    w16(a, static_cast<uint32_t>(4 + plain.size()));
    append(a, plain);
    return a;
  }
  void intermediate(const Bytes& m, const std::vector<std::pair<uint8_t, Bytes>>& p, const Bytes& plain, uint8_t first, uint8_t flags) {
    const uint32_t mid = r32(m.data() + 20);
    const size_t at = next_addke();
    const Bytes* ke = find(p, 34);
    auto refuse = [&](uint16_t type) {
      Chain c;
      Bytes n{0, 0};
      w16(n, type);
      c.add(41, n);
      respond(*sa_, 43, mid, c);
    };
    if (at >= addke_chosen.size() || !ke || ke->size() < 4 || r16(ke->data()) != addke_chosen[at]) {
      refuse(7);
      return;
    }
    const uint16_t method = addke_chosen[at];
    const Bytes peer(ke->begin() + 4, ke->end());
    // IntAuth_i with the keys of this exchange.
    int_i_ = hmac(crypto::HashKind::Sha256, sa_->sk_pi, cat({int_i_, intermediate_octets(m, first, flags, plain)}));
    Bytes answer, shared;
    if (method >= 35 && method <= 37) {
      const crypto::MlKemParameterSet set = method == 35 ? crypto::MlKemParameterSet::MlKem512 : method == 36 ? crypto::MlKemParameterSet::MlKem768
                                                                                                             : crypto::MlKemParameterSet::MlKem1024;
      answer.assign(crypto::mlkem_ciphertext_size(set), 0);
      shared.assign(32, 0);
      // (FIPS 203 7.2: an encapsulation key that fails the checks is refused with INVALID_SYNTAX, draft-ietf-ipsecme-ikev2-mlkem)
      if (!crypto::mlkem_encaps(set, random_, view(peer), ByteView(shared.data(), 32), ByteView(answer.data(), answer.size()))) {
        refuse(7);
        return;
      }
    } else {
      ServerDh dh;
      if (!dh.generate(method, random_)) {
        refuse(7);
        return;
      }
      shared = dh.shared(peer);
      answer = dh.pub;
      if (shared.empty()) {
        refuse(7);
        return;
      }
    }
    if (cfg_.tamper_intermediate == 5) {
      refuse(7);
      return;
    }
    Bytes kep;
    w16(kep, cfg_.tamper_intermediate == 4 ? static_cast<uint16_t>(method == 36 ? 37 : 36) : method);
    w16(kep, 0);
    append(kep, answer);
    if (cfg_.tamper_intermediate == 3) kep.pop_back();
    Chain c;
    c.add(34, kep);
    const Bytes honest = c.bytes();
    const uint8_t honest_first = c.first();
    if (cfg_.tamper_intermediate == 1 || cfg_.tamper_intermediate == 2) c.add(43, Bytes{'p', 'a', 't', 'c', 'h', 'e', 'd'});
    // IntAuth_r over the answer as this end means it (a tampered copy differs from what the client sees).
    const Bytes rh = header(sa_->spi_i, sa_->spi_r, 46, 43, 0x20, mid, 0);
    int_r_ = hmac(crypto::HashKind::Sha256, sa_->sk_pr, cat({int_r_, intermediate_octets(rh, honest_first, 0, honest)}));
    respond(*sa_, 43, mid, c, true);
    ++intermediates;
    ++int_count_;
    addke_at_ = at + 1;
    // SKEYSEED(n) = prf(SK_d(n-1), SK(n) | Ni | Nr), and new SK_* (RFC 9370 2.2.2).
    derive_ike(*sa_, hmac(crypto::HashKind::Sha256, sa_->sk_d, cat({shared, ni_, nr_})), ni_, nr_);
  }

  // ---- IKE_AUTH
  void ike_auth(const Bytes& m, const std::vector<std::pair<uint8_t, Bytes>>& p) {
    const uint32_t mid = r32(m.data() + 20);
    if (next_addke() < addke_chosen.size()) {
      // (IKE_AUTH before every additional key exchange is done)
      ++auth_failures;
      Chain c;
      c.add(41, Bytes{0, 0, 0, 7});
      respond(*sa_, 35, mid, c);
      return;
    }
    if (!find(p, 48) && find(p, 35)) auth_mid = mid;
    if (const Bytes* eap = find(p, 48)) {
      handle_eap(mid, *eap);
      return;
    }
    const Bytes* auth = find(p, 39);
    if (eap() && eap_done_) {
      // The final AUTH, made with the MSK.
      if (!auth || *auth != cat({Bytes{2, 0, 0, 0}, shared_key_auth(eap_key(true), octets(true, idi_))})) {
        ++auth_failures;
        Chain c;
        c.add(41, Bytes{0, 0, 0, 24});
        respond(*sa_, 35, mid, c);
        return;
      }
      Chain c;
      c.add(39, cat({Bytes{2, 0, 0, 0}, shared_key_auth(eap_key(false), octets(false, idr_body()))}));
      finish_child(c);
      respond(*sa_, 35, mid, c, true);
      return;
    }
    const Bytes* idi = find(p, 35);
    if (!idi) return;
    idi_ = *idi;
    client_identity.assign(idi_.begin() + 4, idi_.end());
    cp_requested_ = find(p, 47) != nullptr;
    sa_req_.clear();
    if (const Bytes* sa = find(p, 33)) sa_req_ = *sa;
    if (sa_req_.empty() && !cfg_.childless) {
      // (RFC 6023 3: a childless IKE_AUTH to a server that did not announce it: INVALID_SYNTAX)
      ++auth_failures;
      Chain c;
      c.add(41, Bytes{0, 0, 0, 7});
      respond(*sa_, 35, mid, c);
      return;
    }
    if (const Bytes* t = find(p, 44)) tsi_req_ = *t;
    if (const Bytes* t = find(p, 45)) tsr_req_ = *t;
    client_mobike = false;
    for (const auto& i : p)
      if (i.first == 41 && i.second.size() >= 4 && r16(&i.second[2]) == 16396) client_mobike = true;
    auth_client_cpi_ = ipcomp_offer(p, &auth_transform_);
    const bool redirect_now = cfg_.redirect == Ikev2ServerConfig::Redirect::Auth && client_redirect_supported && cfg_.redirect_times > 0;
    if (eap()) {
      if (auth) {
        ++auth_failures;
        Chain c;
        c.add(41, Bytes{0, 0, 0, 24});
        respond(*sa_, 35, mid, c);
        return;
      }
      Chain c;
      c.add(36, idr_body());
      c.add(37, cat({Bytes{4}, bytes(certs_->at(0))}));
      c.add(39, server_signature_auth());
      if (redirect_now) {
        // RFC 5685 6: in the first IKE_AUTH answer, with the server's AUTH and no EAP.
        --cfg_.redirect_times;
        ++redirects_sent;
        c.add(41, notify(16407, redirect_data(Bytes())));
        respond(*sa_, 35, mid, c, true);
        if (on_redirect) on_redirect();
        return;
      }
      eap_id_ = 1;
      c.add(48, Bytes{1, eap_id_, 0, 5, 1});
      respond(*sa_, 35, mid, c, true);
      return;
    }
    bool ok = false;
    if (cfg_.auth == Ikev2ServerConfig::Auth::Psk) {
      ok = auth && *auth == cat({Bytes{2, 0, 0, 0}, shared_key_auth(Bytes(cfg_.psk.begin(), cfg_.psk.end()), octets(true, idi_))});
      ok |= cfg_.tamper_intermediate == 2 && auth != nullptr;
    } else {
      const Bytes* cert = find(p, 37);
      ok = auth && cert && cert->size() > 1 && verify_client_signature(Bytes(cert->begin() + 1, cert->end()), *auth);
      client_signed = ok;
    }
    if (!ok) {
      ++auth_failures;
      Chain c;
      c.add(41, Bytes{0, 0, 0, 24});
      respond(*sa_, 35, mid, c);
      return;
    }
    Chain c;
    c.add(36, idr_body());
    if (cfg_.auth == Ikev2ServerConfig::Auth::Psk) {
      c.add(39, cat({Bytes{2, 0, 0, 0}, shared_key_auth(Bytes(cfg_.psk.begin(), cfg_.psk.end()), octets(false, idr_body()))}));
    } else {
      c.add(37, cat({Bytes{4}, bytes(certs_->at(0))}));
      c.add(39, server_signature_auth());
    }
    if (redirect_now) {
      --cfg_.redirect_times;
      ++redirects_sent;
      c.add(41, notify(16407, redirect_data(Bytes())));
      respond(*sa_, 35, mid, c, true);
      if (on_redirect) on_redirect();
      return;
    }
    finish_child(c);
    respond(*sa_, 35, mid, c, true);
  }
  void finish_child(Chain& c) {
    if (cfg_.mobike && client_mobike) {
      c.add(41, notify(16396));
      mobike_agreed_ = true;
    }
    if (cfg_.additional_address) c.add(41, notify(16397, Bytes{10, 0, 0, 9}));
    if (cfg_.additional_ipv6) c.add(41, notify(16398, Bytes{0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9}));
    if (cfg_.auth_lifetime) {
      Bytes n{0, 0, 0x40, 0x13};   // AUTH_LIFETIME (16403)
      w32(n, cfg_.auth_lifetime);
      c.add(41, n);
    }
    if (cp_requested_) c.add(47, cp_reply());
    if (sa_req_.empty()) {
      // RFC 6023 2: the IKE SA alone; the ESP SA comes in a CREATE_CHILD_SA.
      ++childless_auths;
      return;
    }
    const std::vector<Offer> offers = parse_sa(sa_req_);
    const Offer* chosen = choose_esp(offers);
    if (!chosen) {
      c.add(41, Bytes{0, 0, 0, 14});
      return;
    }
    const uint32_t ours = random32();
    Bytes spi;
    w32(spi, ours);
    const uint16_t cpi = cfg_.ipcomp && auth_client_cpi_ ? new_cpi() : 0;
    if (cpi) c.add(41, ipcomp_notify(cpi, auth_transform_));
    c.add(33, sa_chosen(chosen->number, 3, spi, cfg_.esp_enc, cfg_.esp_key_bits, cfg_.esp_enc == 12 ? 12 : 0, 0, 0));
    c.add(44, ts_client_side());
    c.add(45, ts_server_side());
    current_ = make_child(Bytes(), ni_, nr_, r32(chosen->spi.data()), ours, false);
    if (cpi) {
      current_->cpi_in = cpi;
      current_->cpi_out = auth_client_cpi_;
      current_->transform = auth_transform_;
    }
    up = true;
  }
  Bytes eap_request(const Bytes& type_data) {
    Bytes e{1, ++eap_id_, 0, 0};
    e.insert(e.end(), type_data.begin(), type_data.end());
    e[2] = static_cast<uint8_t>(e.size() >> 8);
    e[3] = static_cast<uint8_t>(e.size());
    return e;
  }
  void handle_eap(uint32_t mid, const Bytes& eap) {
    ++eap_rounds;
    Chain c;
    if (eap.size() < 5 || eap[0] != 2) return;
    const uint8_t type = eap[4];
    if (type == 1) eap_identity.assign(eap.begin() + 5, eap.end());
    if (cfg_.auth == Ikev2ServerConfig::Auth::EapGtc || cfg_.auth == Ikev2ServerConfig::Auth::EapMd5) return eap_password_method(mid, eap);
    if (tls_eap()) {
      if (type == 1 && !cfg_.eap_offer_mschap_first) return eap_tls_start(mid);
      if (type == 3 && eap.size() == 6 && eap[5] == tls_type()) {
        ++naks;
        return eap_tls_start(mid);
      }
      if (type == tls_type() && eap_tls_started_) return eap_tls_response(mid, eap);
      if (type != 1) {
        c.add(48, Bytes{4, eap_id_, 0, 4});
        respond(*sa_, 35, mid, c);
        return;
      }
    }
    if (type == 1) {
      const std::string id(eap.begin() + 5, eap.end());
      if (id != cfg_.user && cfg_.auth == Ikev2ServerConfig::Auth::Eap) {
        c.add(48, Bytes{4, eap[1], 0, 4});
        respond(*sa_, 35, mid, c);
        return;
      }
      mschap_ = std::make_unique<MsChapServer>(random_, cfg_.user, cfg_.password);
      mschap_->expired = cfg_.password_expired;
      c.add(48, eap_request(mschap_->challenge()));
    } else if (type == 26 && mschap_) {
      const int before = mschap_->failures;
      const Bytes next = mschap_->answer(Bytes(eap.begin() + 4, eap.end()));
      auth_failures += mschap_->failures - before;
      changed_password = mschap_->changed_to;
      if (!next.empty()) {
        c.add(48, eap_request(next));
      } else if (mschap_->ok) {
        uint8_t msk[64];
        mschap_->msk(msk);
        msk_.assign(msk, msk + 64);
        eap_done_ = true;
        c.add(48, Bytes{3, eap_id_, 0, 4});
      } else {
        c.add(48, Bytes{4, eap_id_, 0, 4});
      }
    } else {
      return;
    }
    respond(*sa_, 35, mid, c);
  }

  // ---- EAP-TLS
  void eap_tls_start(uint32_t mid) {
    assert(cfg_.eap_pki);
    eap_tls_started_ = true;
    fast_ = false;
    indication_sent_ = false;
    eap_tls_in_.clear();
    eap_tls_out_.clear();
    eap_tls_out_at_ = 0;
    if (cfg_.eap_tls13) {
      pipe_ = SharedPointer<network::vpn::StreamPipe>::make(bed_.lan.alloc, bed_.lan.alloc);
      assert(pipe_ && pipe_->initialize());
      tls13_ = std::make_unique<vpntest::TlsServer>();
      tls13_->tcp = pipe_;
      tls13_->pki = cfg_.eap_pki;
      tls13_->random = &random_;
      tls13_->request_client_certificate = cfg_.auth == Ikev2ServerConfig::Auth::EapTls;
      tls13_->send_ticket = cfg_.eap_send_ticket || cfg_.eap_resumption;
      if (cfg_.eap_resumption) tls13_->tickets = &tickets13_;
      tls13_->refuse_resumption = cfg_.eap_refuse_resumption;
    } else {
      tls12_ = std::make_unique<octest::TlsServer>(random_, cfg_.eap_pki->server_der, cfg_.eap_pki->server_key.priv);
      tls12_->request_certificate = cfg_.auth == Ikev2ServerConfig::Auth::EapTls;
      if (cfg_.eap_resumption) {
        tls12_->sessions = &sessions12_;
        tls12_->offer_session_ids = !cfg_.eap_tls12_tickets;
        tls12_->issue_tickets = cfg_.eap_tls12_tickets;
        tls12_->refuse_resumption = cfg_.eap_refuse_resumption;
      }
    }
    tunnel_state_ = 0;
    Chain c;
    c.add(48, Bytes{1, ++eap_id_, 0, 6, tls_type(), 0x20});
    respond(*sa_, 35, mid, c);
  }
  void eap_tls_fragment(uint32_t mid) {
    const size_t remaining = eap_tls_out_.size() - eap_tls_out_at_, n = std::min(remaining, cfg_.eap_tls_fragment);
    uint8_t flags = 0;
    if (eap_tls_out_at_ == 0 && n < remaining) flags = 0x80;
    if (n < remaining) flags |= 0x40;
    Bytes e{1, ++eap_id_, 0, 0, tls_type(), flags};
    if (flags & 0x80) w32(e, static_cast<uint32_t>(eap_tls_out_.size()));
    e.insert(e.end(), eap_tls_out_.begin() + eap_tls_out_at_, eap_tls_out_.begin() + eap_tls_out_at_ + n);
    e[2] = static_cast<uint8_t>(e.size() >> 8);
    e[3] = static_cast<uint8_t>(e.size());
    eap_tls_out_at_ += n;
    if (eap_tls_out_at_ == eap_tls_out_.size()) {
      eap_tls_out_.clear();
      eap_tls_out_at_ = 0;
    }
    ++eap_tls_fragments_out;
    Chain c;
    c.add(48, e);
    respond(*sa_, 35, mid, c);
  }
  void eap_tls_fail(uint32_t mid, int line = __builtin_LINE()) {
    if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "  [ikev2 server] EAP fails (line %d)\n", line);
    ++auth_failures;
    Chain c;
    c.add(48, Bytes{4, eap_id_, 0, 4});
    respond(*sa_, 35, mid, c);
  }
  Bytes eap_tls_take() {
    if (tls12_) return tls12_->take_output();
    Bytes out;
    uint8_t b[2048];
    for (uint32_t n; (n = pipe_->take(ByteView(b))) > 0;) out.insert(out.end(), b, b + n);
    return out;
  }
  void eap_tls_response(uint32_t mid, const Bytes& eap) {
    if (eap.size() < 6) return eap_tls_fail(mid);
    const uint8_t flags = eap[5];
    size_t at = 6 + ((flags & 0x80) ? 4 : 0);
    if (at > eap.size()) return eap_tls_fail(mid);
    const Bytes data(eap.begin() + at, eap.end());
    if (!data.empty()) {
      ++eap_tls_fragments_in;
      append(eap_tls_in_, data);
      if (flags & 0x40) {
        Chain c;
        c.add(48, Bytes{1, ++eap_id_, 0, 6, tls_type(), 0});
        respond(*sa_, 35, mid, c);
        return;
      }
      bool ok = true;
      if (tls12_) {
        ok = tls12_->receive(view(eap_tls_in_));
      } else {
        ok = pipe_->put(view(eap_tls_in_));
        tls13_->poll();
        ok = ok && tls13_->state != vpntest::TlsServer::State::Failed;
      }
      eap_tls_in_.clear();
      if (!ok) {
        if (getenv("VPN_TEST_VERBOSE"))
          std::fprintf(stderr, "  [ikev2 server] EAP-TLS failed: %s\n", tls12_ ? tls12_->failure() : tls13_->failure.c_str());
        return eap_tls_fail(mid);
      }
      append(eap_tls_out_, eap_tls_take());
      if (!eap_tls_out_.empty()) return eap_tls_fragment(mid);
    } else if (!eap_tls_out_.empty()) {
      return eap_tls_fragment(mid);   // (the client acknowledged a fragment)
    }
    if (cfg_.auth != Ikev2ServerConfig::Auth::EapTls) return tunnel_step(mid);
    const bool established = tls12_ ? tls12_->established() : tls13_->state == vpntest::TlsServer::State::Open;
    const bool resumed = tls12_ ? tls12_->resumed() : tls13_->resumed;
    // (A resumed session shows no certificate: the one of the session it resumes stands.)
    const Bytes& cert = resumed ? eap_client_certificate : tls12_ ? tls12_->client_certificate : tls13_->client_certificate;
    if (!established || cert.empty()) return eap_tls_fail(mid);
    if (resumed && cfg_.eap_fail_resumed) return eap_tls_fail(mid);
    if (tls13_ && !indication_sent_ && !cfg_.eap_skip_indication) {
      indication_sent_ = true;
      const uint8_t zero = 0;
      tls13_->send(&zero, 1);
      eap_tls_out_ = eap_tls_take();
      return eap_tls_fragment(mid);
    }
    Bytes key(128);
    if (tls12_) {
      assert(tls12_->export_keying_material("client EAP encryption", nullptr, 0, false, key.data(), key.size()));
    } else {
      key = tls13_->export_keying_material("EXPORTER_EAP_TLS_Key_Material", Bytes{13}, 128);
    }
    if (resumed) ++eap_resumptions;
    eap_client_certificate = cert;
    msk_.assign(key.begin(), key.begin() + 64);
    eap_done_ = true;
    Chain c;
    c.add(48, Bytes{3, eap_id_, 0, 4});
    respond(*sa_, 35, mid, c);
  }


  // ---- EAP-GTC and EAP-MD5 (no keys)
  void eap_password_method(uint32_t mid, const Bytes& eap) {
    Chain c;
    const uint8_t type = eap[4];
    const bool gtc = cfg_.auth == Ikev2ServerConfig::Auth::EapGtc;
    auto finish = [&](bool ok) {
      if (ok) {
        msk_.clear();
        eap_done_ = true;
        c.add(48, Bytes{3, eap_id_, 0, 4});
      } else {
        ++auth_failures;
        c.add(48, Bytes{4, eap_id_, 0, 4});
      }
      respond(*sa_, 35, mid, c);
    };
    if (type == 1) {
      if (gtc) {
        const char* prompt = "Password: ";
        Bytes td{6};
        td.insert(td.end(), prompt, prompt + std::strlen(prompt));
        c.add(48, eap_request(td));
      } else {
        random_.fill(ByteView(md5_challenge_));
        Bytes td{4, 16};
        td.insert(td.end(), md5_challenge_, md5_challenge_ + 16);
        td.push_back('s');
        c.add(48, eap_request(td));
        md5_id_ = eap_id_;
      }
      respond(*sa_, 35, mid, c);
      return;
    }
    if (gtc && type == 6) {
      const std::string answer(eap.begin() + 5, eap.end());
      ++gtc_rounds;
      if (gtc_rounds == 1 && answer == cfg_.password && !cfg_.gtc_second_prompt.empty()) {
        Bytes td{6};
        td.insert(td.end(), cfg_.gtc_second_prompt.begin(), cfg_.gtc_second_prompt.end());
        c.add(48, eap_request(td));
        respond(*sa_, 35, mid, c);
        return;
      }
      return finish(gtc_rounds == 1 ? answer == cfg_.password : answer == cfg_.gtc_second_answer);
    }
    if (!gtc && type == 4 && eap.size() >= 6 + 16 && eap[5] == 16) {
      ++md5_rounds;
      Bytes data{md5_id_};
      data.insert(data.end(), cfg_.password.begin(), cfg_.password.end());
      data.insert(data.end(), md5_challenge_, md5_challenge_ + 16);
      uint8_t digest[16];
      crypto::hash(crypto::HashKind::Md5, view(data), digest);
      return finish(std::memcmp(digest, eap.data() + 6, 16) == 0);
    }
    finish(false);
  }

  // ---- PEAP and EAP-TTLS: inside the tunnel
  void tunnel_send(uint32_t mid, const Bytes& inner) {
    if (tls12_) assert(tls12_->send_application(view(inner)));
    else tls13_->send(inner.data(), inner.size());
    append(eap_tls_out_, eap_tls_take());
    eap_tls_fragment(mid);
  }
  Bytes tls_export(const char* label13, const std::string& label12, uint8_t type, size_t n, bool context13) {
    Bytes key(n);
    if (tls12_) assert(tls12_->export_keying_material(label12, nullptr, 0, false, key.data(), n));
    else key = tls13_->export_keying_material(label13, context13 ? Bytes{type} : Bytes{}, n);
    return key;
  }
  void tunnel_success(uint32_t mid, const Bytes& msk) {
    msk_ = msk;
    eap_done_ = true;
    tunnel_state_ = 4;
    Chain c;
    c.add(48, Bytes{3, eap_id_, 0, 4});
    respond(*sa_, 35, mid, c);
  }
  void tunnel_step(uint32_t mid) {
    const bool established = tls12_ ? tls12_->established() : tls13_->state == vpntest::TlsServer::State::Open;
    if (!established) return eap_tls_fail(mid);
    Bytes app;
    if (tls12_) app = tls12_->take_application();
    else app.swap(tls13_->app_in);
    if (cfg_.auth == Ikev2ServerConfig::Auth::EapPeap) return peap_step(mid, app);
    return ttls_step(mid, app);
  }

  // [MS-PEAP] PRF+ and keys, written out here from the specification on their own (not with the client's helpers).
  static Bytes peap_prf(const Bytes& key, const Bytes& seed, size_t n) {
    Bytes out, t;
    for (uint8_t i = 1; out.size() < n; ++i) {
      t = hmac(crypto::HashKind::Sha1, key, cat({t, seed, Bytes{i, 0, 0}}));
      out.insert(out.end(), t.begin(), t.end());
    }
    out.resize(n);
    return out;
  }
  void peap_cmk(Bytes* ipmk, Bytes* cmk) {
    const Bytes tk = tls_export("EXPORTER_EAP_TLS_Key_Material", "client EAP encryption", 25, 128, true);
    if (fast_) {
      // (3.1.5.5.2.2: with fast reconnect, IPMK and CMK are TK's first 40 and next 20 bytes.)
      *ipmk = Bytes(tk.begin(), tk.begin() + 40);
      *cmk = Bytes(tk.begin() + 40, tk.begin() + 60);
      return;
    }
    Bytes isk(32, 0);
    if (cfg_.peap_tls) {
      std::memcpy(isk.data(), inner_tls_.msk.data(), 32);   // ([MS-PEAP]: inner EAP-TLS's ISK is its MSK's first 32 bytes)
    } else if (!cfg_.peap_gtc) {
      uint8_t msk[64];
      mschap_->msk(msk);
      std::memcpy(isk.data(), msk, 32);   // MS-MPPE-Send-Key | MS-MPPE-Recv-Key as the client sees them
    }
    const char* label = "Inner Methods Compound Keys";
    const Bytes keys = peap_prf(Bytes(tk.begin(), tk.begin() + 40), cat({Bytes(label, label + std::strlen(label)), isk}), 60);
    *ipmk = Bytes(keys.begin(), keys.begin() + 40);
    *cmk = Bytes(keys.begin() + 40, keys.end());
  }
  static Bytes binding_tlv(uint8_t subtype, const uint8_t* nonce, const Bytes& cmk) {
    Bytes b{0x00, 0x0C, 0x00, 0x38, 0, 0, 0, subtype};
    b.insert(b.end(), nonce, nonce + 32);
    Bytes mac_input = b;
    mac_input.resize(60, 0);
    mac_input.push_back(25);
    const Bytes mac = hmac(crypto::HashKind::Sha1, cmk, mac_input);
    b.insert(b.end(), mac.begin(), mac.end());
    return b;
  }
  void peap_result(uint32_t mid, bool success) {
    Bytes tlvs{0x80, 0x03, 0x00, 0x02, 0x00, static_cast<uint8_t>(success ? 1 : 2)};
    if (success && cfg_.peap_cryptobinding) {
      random_.fill(ByteView(binding_nonce_));
      Bytes ipmk, cmk;
      peap_cmk(&ipmk, &cmk);
      Bytes b = binding_tlv(0, binding_nonce_, cmk);
      if (cfg_.peap_bad_binding) b.back() ^= 1;
      tlvs.insert(tlvs.end(), b.begin(), b.end());
    }
    if (success && cfg_.peap_soh) tlvs.insert(tlvs.end(), {0x80, 0x07, 0x00, 0x04, 0x00, 0x00, 0x01, 0x37});
    Bytes e{1, ++eap_id_, 0, 0, 33};
    e.insert(e.end(), tlvs.begin(), tlvs.end());
    e[2] = static_cast<uint8_t>(e.size() >> 8);
    e[3] = static_cast<uint8_t>(e.size());
    tunnel_state_ = success ? 3 : 5;
    tunnel_send(mid, e);
  }
  void peap_step(uint32_t mid, const Bytes& app) {
    if (tunnel_state_ == 0) {
      if (!app.empty()) return eap_tls_fail(mid);
      const bool resumed = tls12_ ? tls12_->resumed() : tls13_->resumed;
      if (resumed) ++peap_resumptions;
      if (cfg_.peap_fast_reconnect == 2 || (cfg_.peap_fast_reconnect == 1 && resumed)) {
        fast_ = true;
        ++peap_fast_reconnects;
        return peap_result(mid, true);
      }
      tunnel_state_ = 1;
      return tunnel_send(mid, Bytes{1});   // the inner Identity request, its header left out
    }
    if (app.empty()) {
      // (The client acknowledged a fragment or a ticket: nothing new.)
      return eap_tls_fail(mid);
    }
    if (tunnel_state_ == 1) {
      if (app[0] != 1) return eap_tls_fail(mid);
      inner_identity.assign(app.begin() + 1, app.end());
      tunnel_state_ = 2;
      if (cfg_.peap_tls) {
        tunnel_state_ = 8;
        return tunnel_send(mid, inner_tls_.start(random_, cfg_.eap_pki->server_der, cfg_.eap_pki->server_key.priv));
      }
      if (cfg_.peap_gtc) {
        const char* prompt = "Password: ";
        Bytes td{6};
        td.insert(td.end(), prompt, prompt + std::strlen(prompt));
        return tunnel_send(mid, td);
      }
      mschap_ = std::make_unique<MsChapServer>(random_, cfg_.user, cfg_.password);
      mschap_->expired = cfg_.password_expired;
      return tunnel_send(mid, mschap_->challenge());
    }
    if (tunnel_state_ == 2) {
      if (cfg_.peap_gtc) {
        if (app[0] != 6) return eap_tls_fail(mid);
        ++gtc_rounds;
        const std::string answer(app.begin() + 1, app.end());
        if (answer != cfg_.password) ++auth_failures;
        return peap_result(mid, answer == cfg_.password);
      }
      const int before = mschap_->failures;
      const Bytes next = mschap_->answer(app);
      auth_failures += mschap_->failures - before;
      changed_password = mschap_->changed_to;
      if (!next.empty()) return tunnel_send(mid, next);
      return peap_result(mid, mschap_->ok);
    }
    if (tunnel_state_ == 8) {
      Bytes next;
      const vpntest::InnerEapTlsServer::Step st = inner_tls_.response(app, &next);
      if (st == vpntest::InnerEapTlsServer::Step::Failed) return eap_tls_fail(mid);
      if (st == vpntest::InnerEapTlsServer::Step::Send) return tunnel_send(mid, next);
      inner_certificate = inner_tls_.client_certificate;
      return peap_result(mid, true);
    }
    if (tunnel_state_ == 3) {
      // The client's EAP-TLV response, with its header: Result, and the cryptobinding response.
      if (app.size() < 5 + 6 || app[0] != 2 || app[4] != 33 || ((app[2] << 8) | app[3]) != app.size()) return eap_tls_fail(mid);
      bool result = false, binding = false;
      for (size_t at = 5; at + 4 <= app.size();) {
        const uint16_t type = ((app[at] << 8) | app[at + 1]) & 0x3FFF;
        const size_t length = (app[at + 2] << 8) | app[at + 3];
        if (at + 4 + length > app.size()) return eap_tls_fail(mid);
        if (type == 3 && length == 2) result = app[at + 5] == 1;
        if (type == 12 && length == 56 && cfg_.peap_cryptobinding) {
          Bytes ipmk, cmk;
          peap_cmk(&ipmk, &cmk);
          const Bytes want = binding_tlv(1, binding_nonce_, cmk);
          binding = std::equal(want.begin(), want.end(), app.begin() + at);
        }
        at += 4 + length;
      }
      binding_checked = binding;
      if (!result || (cfg_.peap_cryptobinding && !binding)) return eap_tls_fail(mid);
      if (cfg_.peap_cryptobinding) {
        Bytes ipmk, cmk;
        peap_cmk(&ipmk, &cmk);
        const char* label = "Session Key Generating Function";
        const Bytes csk = peap_prf(ipmk, Bytes(label, label + std::strlen(label) + 1), 128);
        return tunnel_success(mid, Bytes(csk.begin(), csk.begin() + 64));
      }
      const Bytes key = tls_export("EXPORTER_EAP_TLS_Key_Material", "client EAP encryption", 25, 128, true);
      return tunnel_success(mid, Bytes(key.begin(), key.begin() + 64));
    }
    eap_tls_fail(mid);
  }

  static void put_avp(Bytes& out, uint32_t code, uint32_t vendor, const Bytes& data) {
    w32(out, code);
    const uint32_t length = static_cast<uint32_t>((vendor ? 12 : 8) + data.size());
    out.push_back(vendor ? 0xC0 : 0x40);
    out.push_back(static_cast<uint8_t>(length >> 16));
    w16(out, length);
    if (vendor) w32(out, vendor);
    out.insert(out.end(), data.begin(), data.end());
    while (out.size() % 4) out.push_back(0);
  }
  void ttls_step(uint32_t mid, const Bytes& app) {
    if (tunnel_state_ == 3) {
      // The client's empty answer to MS-CHAP2-Success.
      if (!app.empty()) return eap_tls_fail(mid);
      const Bytes key = tls_export("EXPORTER_EAP_TLS_Key_Material", "ttls keying material", 21, tls12_ ? 64 : 128, true);
      return tunnel_success(mid, Bytes(key.begin(), key.begin() + 64));
    }
    if (app.empty()) {
      // (TLS 1.2: the handshake is done and the client has not spoken yet; ask it to.)
      Chain c;
      c.add(48, Bytes{1, ++eap_id_, 0, 6, 21, 0});
      respond(*sa_, 35, mid, c);
      return;
    }
    // The AVPs (code, flags, length, [vendor], data, padding).
    Bytes challenge_avp, response_avp, cpw_avp;
    std::vector<Bytes> nt_enc_pw;   // MS-CHAP-NT-Enc-PW pieces, in the order they came
    for (size_t at = 0; at + 8 <= app.size();) {
      const uint32_t code = r32(app.data() + at);
      const uint8_t flags = app[at + 4];
      const size_t length = (app[at + 5] << 16) | (app[at + 6] << 8) | app[at + 7];
      const size_t header = (flags & 0x80) ? 12 : 8;
      if (length < header || at + length > app.size()) return eap_tls_fail(mid);
      const uint32_t vendor = (flags & 0x80) ? r32(app.data() + at + 8) : 0;
      const Bytes data(app.begin() + at + header, app.begin() + at + length);
      if (vendor == 0 && code == 1) ttls_user.assign(data.begin(), data.end());
      if (vendor == 0 && code == 2) {
        ttls_password.assign(data.begin(), data.end());
        if (data.size() % 16) return eap_tls_fail(mid);
        while (!ttls_password.empty() && ttls_password.back() == 0) ttls_password.pop_back();
      }
      if (vendor == 311 && code == 11) challenge_avp = data;
      if (vendor == 311 && code == 25) response_avp = data;
      if (vendor == 311 && code == 27) cpw_avp = data;
      if (vendor == 311 && code == 6) nt_enc_pw.push_back(data);
      at += (length + 3) & ~size_t(3);
    }
    if (tunnel_state_ == 6) {
      // After E=648 (RFC 2548 2.3.4, 2.3.6): MS-CHAP-Challenge (the error's C), MS-CHAP2-CPW (code 7, ident, hash 16, peer challenge 16,
      // reserved 8, NT response 24, flags 2), and the encrypted password in MS-CHAP-NT-Enc-PW pieces (code 6, ident, sequence from 1).
      const uint8_t ident = static_cast<uint8_t>(ttls_ident_ + 1);
      Bytes block;
      uint16_t sequence = 1;
      bool ok = cpw_avp.size() == 68 && cpw_avp[0] == 7 && cpw_avp[1] == ident && challenge_avp.size() == 16 &&
                std::equal(challenge_avp.begin(), challenge_avp.end(), mschap_->ac) && !nt_enc_pw.empty();
      for (const Bytes& piece : nt_enc_pw) {
        ok &= piece.size() > 4 && piece.size() <= 4 + 243 && piece[0] == 6 && piece[1] == ident && r16(&piece[2]) == sequence++;
        if (piece.size() > 4) block.insert(block.end(), piece.begin() + 4, piece.end());
      }
      ok &= block.size() == network::vpn::mschapv2::kPasswordBlockBytes;
      if (!ok) return eap_tls_fail(mid);
      ++ttls_password_changes;
      // The same check as a PPP Change-Password (what a RADIUS server does with these attributes).
      Bytes td{26, 7, static_cast<uint8_t>(mschap_->id + 1), 0, 0};
      append(td, block);
      td.insert(td.end(), cpw_avp.begin() + 2, cpw_avp.end());
      const Bytes answer = mschap_->answer(td);
      Bytes reply;
      if (answer.size() < 5 || answer[1] != 3) {
        Bytes d{ident};
        const char* text = "E=709 R=0 V=3 M=Change failed";
        d.insert(d.end(), text, text + std::strlen(text));
        put_avp(reply, 2, 311, d);
        tunnel_state_ = 5;
      } else {
        changed_password = mschap_->changed_to;
        Bytes d{ident};
        d.insert(d.end(), answer.begin() + 5, answer.begin() + 5 + network::vpn::mschapv2::kAuthenticatorResponseChars);
        put_avp(reply, 26, 311, d);
        tunnel_state_ = 3;
      }
      return tunnel_send(mid, reply);
    }
    if (cfg_.ttls_pap) {
      const bool ok = ttls_user == cfg_.user && ttls_password == cfg_.password;
      if (!ok) return eap_tls_fail(mid);
      const Bytes key = tls_export("EXPORTER_EAP_TLS_Key_Material", "ttls keying material", 21, tls12_ ? 64 : 128, true);
      return tunnel_success(mid, Bytes(key.begin(), key.begin() + 64));
    }
    const Bytes challenge = tls_export("ttls challenge", "ttls challenge", 0, 17, false);
    if (challenge_avp.size() != 16 || response_avp.size() != 50 || !std::equal(challenge_avp.begin(), challenge_avp.end(), challenge.begin()) ||
        response_avp[0] != challenge[16])
      return eap_tls_fail(mid);
    mschap_ = std::make_unique<MsChapServer>(random_, cfg_.user, cfg_.password);
    std::memcpy(mschap_->ac, challenge.data(), 16);
    std::memcpy(mschap_->pc, response_avp.data() + 2, 16);
    std::memcpy(mschap_->nt, response_avp.data() + 26, 24);
    Bytes reply;
    if (ttls_user != cfg_.user || !mschap_->check(cfg_.password)) {
      ++auth_failures;
      const char* text = "E=691 R=0 C=00000000000000000000000000000000 V=3 M=Authentication failure";
      Bytes d{challenge[16]};
      d.insert(d.end(), text, text + std::strlen(text));
      put_avp(reply, 2, 311, d);
      tunnel_state_ = 5;
    } else if (cfg_.password_expired) {
      // E=648 R=1 with a new challenge: the client changes the password with RADIUS's attributes.
      ttls_ident_ = challenge[16];
      const Bytes f = mschap_->failure(648, true, "Password expired");
      Bytes d{challenge[16]};
      d.insert(d.end(), f.begin() + 5, f.end());
      put_avp(reply, 2, 311, d);
      tunnel_state_ = 6;
    } else {
      char response[network::vpn::mschapv2::kAuthenticatorResponseChars];
      assert(network::vpn::mschapv2::generate_authenticator_response(StringView(cfg_.password.c_str()), mschap_->nt, mschap_->pc, mschap_->ac,
                                                                      StringView(cfg_.user.c_str()), response));
      Bytes d{challenge[16]};
      d.insert(d.end(), response, response + sizeof response);
      put_avp(reply, 26, 311, d);
      tunnel_state_ = 3;
    }
    tunnel_send(mid, reply);
  }

  // ---- CREATE_CHILD_SA and INFORMATIONAL from the client
  void create_child(const Bytes& m, const std::vector<std::pair<uint8_t, Bytes>>& p) {
    const uint32_t mid = r32(m.data() + 20);
    const Bytes* sa = find(p, 33);
    const Bytes* ni = find(p, 40);
    const Bytes* ke = find(p, 34);
    if (!sa || !ni) return;
    const std::vector<Offer> offers = parse_sa(*sa);
    Bytes nr(32);
    random_.fill(ByteView(nr.data(), nr.size()));
    if (!offers.empty() && offers[0].protocol == 1) {
      bool g = false;
      const Offer* chosen = choose_ike(offers, &g);
      if (!chosen || !ke || r16(ke->data()) != cfg_.group) {
        Chain c;
        Bytes n{0, 0, 0, 17};
        w16(n, cfg_.group);
        c.add(41, chosen ? n : Bytes{0, 0, 0, 14});
        respond(*sa_, 36, mid, c);
        return;
      }
      Bytes shared, ke_answer;
      assert(ke_respond(cfg_.group, Bytes(ke->begin() + 4, ke->end()), &ke_answer, &shared));
      if (cfg_.tamper_rekey_ke) ke_answer.pop_back();
      auto fresh = std::make_unique<Sa>();
      fresh->spi_i = r64(chosen->spi.data());
      fresh->spi_r = (uint64_t{random32()} << 32) | random32();
      Bytes spi;
      w64(spi, fresh->spi_r);
      std::vector<std::pair<uint8_t, uint16_t>> addke;
      if (!choose_addke(*chosen, &addke)) addke.clear();
      Chain c;
      c.add(33, sa_chosen(chosen->number, 1, spi, cfg_.ike_enc, cfg_.ike_key_bits, gcm() ? 0 : 12, 5, cfg_.group, true, addke));
      c.add(40, nr);
      Bytes kep;
      w16(kep, cfg_.group);
      w16(kep, 0);
      append(kep, ke_answer);
      c.add(34, kep);
      rekey_addke.clear();
      for (const auto& x : addke)
        if (x.second) rekey_addke.push_back(x.second);
      if (!rekey_addke.empty()) {
        // RFC 9370 2.2.4: the new SA waits for the IKE_FOLLOWUP_KE exchanges.
        fu_ = std::make_unique<Followup>();
        fu_->ike = true;
        fu_->methods = rekey_addke;
        fu_->material = cat({shared, *ni, nr});
        fu_->ni = *ni;
        fu_->nr = nr;
        fu_->fresh = std::move(fresh);
        fu_->link = Bytes(8);
        random_.fill(ByteView(fu_->link.data(), 8));
        c.add(41, link_notify(fu_->link));
        respond(*sa_, 36, mid, c, true);
        return;
      }
      derive_ike(*fresh, hmac(crypto::HashKind::Sha256, sa_->sk_d, cat({shared, *ni, nr})), *ni, nr);
      respond(*sa_, 36, mid, c, true);
      old_sa_ = std::move(sa_);
      sa_ = std::move(fresh);
      ++ike_rekeys;
      return;
    }
    std::vector<std::pair<uint8_t, uint16_t>> addke;
    const Offer* chosen = choose_esp(offers, &addke);
    const Bytes* tsi = find(p, 44);
    const Bytes* tsr = find(p, 45);
    const bool first = !up && childless_auths > 0;
    if (first && cfg_.childless_first_child_refused) chosen = nullptr;
    if (!chosen || !tsi || !tsr) {
      Chain c;
      c.add(41, Bytes{0, 0, 0, 14});
      respond(*sa_, 36, mid, c);
      return;
    }
    Bytes shared, ke_answer;
    uint16_t group = 0;
    if (ke) {
      group = static_cast<uint16_t>(r16(ke->data()));
      assert(ke_respond(group, Bytes(ke->begin() + 4, ke->end()), &ke_answer, &shared));
      if (cfg_.tamper_rekey_ke) ke_answer.pop_back();   // (one byte short: an ML-KEM ciphertext that fails FIPS 203 7.3)
    }
    const uint32_t ours = random32();
    Bytes spi;
    w32(spi, ours);
    Chain c;
    uint8_t transform = 0;
    const uint16_t their_cpi = cfg_.ipcomp ? ipcomp_offer(p, &transform) : 0;
    const uint16_t cpi = their_cpi ? new_cpi() : 0;
    if (cpi) c.add(41, ipcomp_notify(cpi, transform));
    if (!ke) addke.clear();
    c.add(33, sa_chosen(chosen->number, 3, spi, cfg_.esp_enc, cfg_.esp_key_bits, cfg_.esp_enc == 12 ? 12 : 0, 0, group, true, addke));
    c.add(40, nr);
    if (ke) {
      Bytes kep;
      w16(kep, group);
      w16(kep, 0);
      append(kep, ke_answer);
      c.add(34, kep);
    }
    // (the first ESP SA after a childless IKE_AUTH: narrowed as IKE_AUTH would have done)
    c.add(44, first ? ts_client_side() : *tsi);
    c.add(45, first ? ts_server_side() : *tsr);
    rekey_addke.clear();
    for (const auto& x : addke)
      if (x.second) rekey_addke.push_back(x.second);
    if (!rekey_addke.empty()) {
      fu_ = std::make_unique<Followup>();
      fu_->first = first;
      fu_->group = group;
      fu_->methods = rekey_addke;
      fu_->material = cat({shared, *ni, nr});
      fu_->ni = *ni;
      fu_->nr = nr;
      fu_->theirs = r32(chosen->spi.data());
      fu_->ours = ours;
      fu_->cpi = cpi;
      fu_->their_cpi = their_cpi;
      fu_->transform = transform;
      fu_->link = Bytes(8);
      random_.fill(ByteView(fu_->link.data(), 8));
      if (!cfg_.followup_omit_link) c.add(41, link_notify(fu_->link));
      respond(*sa_, 36, mid, c, ke != nullptr);
      return;
    }
    respond(*sa_, 36, mid, c, ke != nullptr);
    if (first) {
      ++first_children;
      first_child_group = group;
      up = true;
      current_ = make_child(shared, *ni, nr, r32(chosen->spi.data()), ours, false);
      current_->cpi_in = cpi;
      current_->cpi_out = their_cpi;
      current_->transform = transform;
      return;
    }
    current_ = make_child(shared, *ni, nr, r32(chosen->spi.data()), ours, false);
    current_->cpi_in = cpi;
    current_->cpi_out = their_cpi;
    current_->transform = transform;
    ++child_rekeys;
    last_rekey_group = group;
  }
  // The client's IKE_FOLLOWUP_KE (RFC 9370 2.2.4).
  void followup(const Bytes& m, const std::vector<std::pair<uint8_t, Bytes>>& p) {
    const uint32_t mid = r32(m.data() + 20);
    if (cfg_.followup_drop > 0) {
      // (as if it never came: the same message ID is still the one expected)
      --cfg_.followup_drop;
      ++followups_dropped;
      sa_->expect = mid;
      return;
    }
    auto refuse = [&](uint16_t type) {
      Chain c;
      Bytes n{0, 0};
      w16(n, type);
      c.add(41, n);
      respond(*sa_, 44, mid, c);
    };
    Bytes link;
    const bool linked = notify_data(p, 16441, &link);
    if (cfg_.followup_lose_state > 0 || !fu_ || !linked || link != fu_->link) {
      if (cfg_.followup_lose_state > 0) --cfg_.followup_lose_state;
      fu_.reset();
      ++state_not_found_sent;
      refuse(47);
      return;
    }
    const Bytes* ke = find(p, 34);
    const uint16_t method = fu_->methods[fu_->at];
    Bytes answer, shared;
    if (!ke || ke->size() < 4 || r16(ke->data()) != method || !ke_respond(method, Bytes(ke->begin() + 4, ke->end()), &answer, &shared)) {
      fu_.reset();
      refuse(7);
      return;
    }
    append(fu_->material, shared);
    ++fu_->at;
    Bytes kep;
    w16(kep, cfg_.tamper_followup == 2 ? static_cast<uint16_t>(method == 36 ? 37 : 36) : method);
    w16(kep, 0);
    append(kep, answer);
    if (cfg_.tamper_followup == 1) kep.pop_back();
    Chain c;
    if (cfg_.tamper_followup != 3) c.add(34, kep);
    if (cfg_.tamper_followup == 4) c.add(34, kep);
    const bool more = fu_->at < fu_->methods.size();
    if (more) {
      random_.fill(ByteView(fu_->link.data(), fu_->link.size()));
      c.add(41, link_notify(fu_->link));
    }
    respond(*sa_, 44, mid, c, true);
    ++followups;
    if (cfg_.tamper_followup) {
      cfg_.tamper_followup = 0;
      fu_.reset();
      return;
    }
    if (more) return;
    std::unique_ptr<Followup> f = std::move(fu_);
    if (f->ike) {
      derive_ike(*f->fresh, hmac(crypto::HashKind::Sha256, sa_->sk_d, f->material), f->ni, f->nr);
      old_sa_ = std::move(sa_);
      sa_ = std::move(f->fresh);
      ++ike_rekeys;
      return;
    }
    current_ = make_child_keys(f->material, f->theirs, f->ours, false);
    current_->cpi_in = f->cpi;
    current_->cpi_out = f->their_cpi;
    current_->transform = f->transform;
    if (f->first) {
      ++first_children;
      first_child_group = f->group;
      up = true;
      return;
    }
    ++child_rekeys;
  }
  // This end's next IKE_FOLLOWUP_KE of its own rekey.
  void send_followup_request(bool released = false) {
    if (cfg_.server_followup_hold && !released) return;
    assert(ke_start(rekey_->ke, rekey_->methods[rekey_->at]));
    Bytes kep;
    w16(kep, rekey_->ke.method);
    w16(kep, 0);
    Bytes value = rekey_->ke.ek;
    if (cfg_.server_bad_ke && value.size() > 2) value[0] = value[1] = 0xFF;   // (a coefficient of 0xFFF, not below q)
    append(kep, value);
    Chain c;
    if (cfg_.server_followup_shape != 1) c.add(34, kep);
    if (cfg_.server_followup_shape == 2) c.add(34, Bytes(kep.begin(), kep.begin() + 4));   // (a second, empty one: the message stays one datagram)
    Bytes link = rekey_->link;
    if (cfg_.server_bad_link) link[0] ^= 0x55;
    c.add(41, link_notify(link));
    send_request(44, c);
    if (cfg_.server_followup_twice) send_datagrams({seal(*sa_, 44, 0, pending_.mid, c.first(), c.bytes())}, on_natt_);
  }
  void finish_server_rekey() {
    std::unique_ptr<Rekey> r = std::move(rekey_);
    if (r->ike) {
      auto fresh = std::make_unique<Sa>();
      fresh->spi_i = r->spi64;
      fresh->spi_r = r->their_spi64;
      fresh->initiator = true;
      derive_ike(*fresh, hmac(crypto::HashKind::Sha256, sa_->sk_d, r->material), r->ni, r->nr);
      old_sa_ = std::move(sa_);
      sa_ = std::move(fresh);
      ++ike_rekeys;
      ++server_ike_rekeys;
      return;
    }
    // This end initiated: Ni is its nonce, and the first keys are this end's outbound ones (to the client's new SPI).
    Child* fresh = make_child_keys(r->material, r->spi, r->their_spi, true);
    if (r->cpi && r->their_cpi) {
      fresh->cpi_in = r->cpi;
      fresh->cpi_out = r->their_cpi;
      fresh->transform = r->transform;
    }
    Child* old = r->old;
    current_ = fresh;
    ++child_rekeys;
    Chain c;
    Bytes d{3, 4, 0, 1};
    w32(d, old->in.spi);
    c.add(42, d);
    remove_child(old);
    send_request(37, c);
  }
  void informational(Sa& sa, const Bytes& m, const std::vector<std::pair<uint8_t, Bytes>>& p) {
    const uint32_t mid = r32(m.data() + 20);
    Chain c;
    bool delete_ike = false;
    Bytes ours;
    for (const auto& i : p) {
      if (i.first != 42 || i.second.size() < 4) continue;
      ++deletes;
      if (i.second[0] == 1) delete_ike = true;
      if (i.second[0] == 3) {
        for (size_t at = 4; at + 4 <= i.second.size(); at += 4) {
          const uint32_t spi = r32(&i.second[at]);
          for (auto& ch : children_)
            if (ch->out.spi == spi) {
              w32(ours, ch->in.spi);
              remove_child(ch.get());
              break;
            }
        }
      }
    }
    if (!ours.empty()) {
      Bytes d{3, 4};
      w16(d, static_cast<uint32_t>(ours.size() / 4));
      append(d, ours);
      c.add(42, d);
    }
    bool update = false;
    Bytes cookie2, source_hash;
    for (const auto& i : p) {
      if (i.first != 41 || i.second.size() < 4) continue;
      const uint16_t type = static_cast<uint16_t>(r16(&i.second[2]));
      if (type == 16400) update = true;
      if (type == 16401) cookie2.assign(i.second.begin() + 4, i.second.end());
      if (type == 16388) source_hash.assign(i.second.begin() + 4, i.second.end());
    }
    if (update && mobike_agreed_) {
      if (cfg_.mobike_refuse) {
        c.add(41, Bytes{0, 0, 0, 40});   // UNACCEPTABLE_ADDRESSES
      } else {
        // RFC 4555 3.5: the addresses from the IP header; NAT detection answered from them.
        client_ = last_from_;
        if (on_natt_) client_natt_port_ = last_port_;
        else client_ike_port_ = last_port_;
        ++address_updates;
        const uint16_t port = on_natt_ ? client_natt_port_ : client_ike_port_;
        client_nat = !source_hash.empty() && source_hash != nat_hash(sa.spi_i, sa.spi_r, client_, port);
        encapsulate_ = client_nat || cfg_.mobike_claim_nat;
        const IpAddress self = v6_ ? IpAddress(bed_.lan.b.configuration6().link_local) : IpAddress(bed_.lan.b.configuration().address);
        c.add(41, notify(16388, nat_hash(sa.spi_i, sa.spi_r, self, on_natt_ ? 4500 : 500)));
        Bytes destination = nat_hash(sa.spi_i, sa.spi_r, client_, port);
        if (cfg_.mobike_claim_nat) destination[0] ^= 0xFF;
        c.add(41, notify(16389, destination));
      }
    }
    if (!cookie2.empty()) {
      if (cfg_.mobike_bad_cookie2) cookie2[0] ^= 1;
      c.add(41, notify(16401, cookie2));
    }
    if (p.empty()) ++dpd_answered;
    if (update && mobike_agreed_ && cfg_.mobike_refuse) {
      // (The answer goes where the request came from, RFC 7296 2.11, even though the SAs stay where they were.)
      const IpAddress kept = client_;
      const uint16_t kept_natt = client_natt_port_, kept_ike = client_ike_port_;
      client_ = last_from_;
      (on_natt_ ? client_natt_port_ : client_ike_port_) = last_port_;
      respond(sa, 37, mid, c);
      client_ = kept;
      client_natt_port_ = kept_natt;
      client_ike_port_ = kept_ike;
    } else {
      respond(sa, 37, mid, c);
    }
    if (delete_ike) {
      if (&sa == old_sa_.get()) old_sa_.reset();
      else {
        sa.deleted = true;
        ike_deleted = true;
        up = false;
      }
    }
    if (!current_ && !children_.empty()) current_ = children_.back().get();
  }
  // Answers to this end's own requests.
  void response(const Bytes& m, const std::vector<std::pair<uint8_t, Bytes>>& p) {
    if (!pending_.active || r32(m.data() + 20) != pending_.mid) {
      followup_answers_again += m[18] == 44;   // (an answer to a retransmitted request)
      return;
    }
    pending_.active = false;
    if (pending_.exchange == 37 && !cookie2_.empty()) {
      for (const auto& i : p)
        if (i.first == 41 && i.second.size() >= 4 && r16(&i.second[2]) == 16401 && Bytes(i.second.begin() + 4, i.second.end()) == cookie2_) ++cookie2_answered;
      cookie2_.clear();
    }
    if (pending_.exchange == 36 && rekey_) {
      if (const uint16_t error = error_notify(p)) {
        last_followup_error = error;
        ++followup_refusals;
        rekey_.reset();
        return;
      }
      const Bytes* sa = find(p, 33);
      const Bytes* nr = find(p, 40);
      if (!sa || !nr) return;
      const std::vector<Offer> offers = parse_sa(*sa);
      if (offers.size() != 1 || offers[0].spi.size() != (rekey_->ike ? 8u : 4u)) return;
      Bytes shared;
      if (rekey_->dh.method) {
        const Bytes* ke = find(p, 34);
        if (!ke || ke->size() < 4) return;
        if (!ke_finish(rekey_->dh, Bytes(ke->begin() + 4, ke->end()), &shared)) return;
      }
      if (rekey_->ike) rekey_->their_spi64 = r64(offers[0].spi.data());
      else rekey_->their_spi = r32(offers[0].spi.data());
      // (the client answers with one IPComp transform of those offered, and its own CPI, when it takes the compression)
      if (rekey_->cpi) rekey_->their_cpi = ipcomp_offer(p, &rekey_->transform);
      rekey_->nr = *nr;
      rekey_->material = cat({shared, rekey_->ni, *nr});
      rekey_->methods = chosen_methods(offers[0]);
      client_rekey_addke = rekey_->methods;
      if (!rekey_->methods.empty()) {
        if (!notify_data(p, 16441, &rekey_->link)) return;
        send_followup_request();
        return;
      }
      finish_server_rekey();
      return;
    }
    if (pending_.exchange == 44 && rekey_) {
      if (const uint16_t error = error_notify(p)) {
        last_followup_error = error;
        ++followup_refusals;
        rekey_.reset();
        return;
      }
      const Bytes* ke = find(p, 34);
      Bytes shared;
      if (!ke || ke->size() < 4 || r16(ke->data()) != rekey_->ke.method || !ke_finish(rekey_->ke, Bytes(ke->begin() + 4, ke->end()), &shared)) return;
      append(rekey_->material, shared);
      ++followups_answered;
      if (++rekey_->at < rekey_->methods.size()) {
        if (!notify_data(p, 16441, &rekey_->link)) return;
        send_followup_request(true);
        return;
      }
      finish_server_rekey();
    }
  }

  void handle_ike(const Bytes& m, bool on_natt) {
    on_natt_ = on_natt;
    if (m.size() < 28 || r32(m.data() + 24) != m.size()) return;
    const uint8_t exchange = m[18], flags = m[19];
    const uint32_t mid = r32(m.data() + 20);
    if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "  [ikev2 server] exchange %u flags %02x mid %u, %zu bytes\n", exchange, flags, mid, m.size());
    if (exchange == 34) {
      if (!(flags & 0x20)) sa_init(m);
      return;
    }
    Sa* sa = nullptr;
    if (sa_ && r64(m.data()) == sa_->spi_i && r64(m.data() + 8) == sa_->spi_r) sa = sa_.get();
    else if (old_sa_ && r64(m.data()) == old_sa_->spi_i && r64(m.data() + 8) == old_sa_->spi_r) sa = old_sa_.get();
    if (!sa || sa->deleted) return;
    const bool is_response = flags & 0x20;
    if (!is_response) {
      if (mid == sa->last_answered && !sa->last_response.empty()) {
        Bytes plain;
        uint16_t number = 0, total = 0;
        if (open(*sa, m, &plain, &number, &total) && (total == 0 || number == total)) {
          ++retransmits_answered;
          send_datagrams(sa->last_response, on_natt_);
        }
        return;
      }
      if (mid != sa->expect) return;
    }
    Bytes plain;
    uint16_t number = 0, total = 0;
    if (!open(*sa, m, &plain, &number, &total)) return;
    uint8_t first = m[28];
    if (m[16] == 53) {
      ++fragments_in;
      if (frag_mid_ != mid) {
        frag_pieces_.assign(total, Bytes());
        frag_mid_ = mid;
      }
      if (number == 0 || number > frag_pieces_.size()) return;
      frag_pieces_[number - 1] = plain;
      if (number == 1) frag_first_ = first, frag_flags_ = m[29];
      for (const Bytes& piece : frag_pieces_)
        if (piece.empty()) return;
      plain.clear();
      for (const Bytes& piece : frag_pieces_) append(plain, piece);
      first = frag_first_;
      frag_mid_ = UINT32_MAX;
    }
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(first, plain.data(), plain.size(), &p)) return;
    if (is_response) {
      response(m, p);
      return;
    }
    sa->expect = mid + 1;
    if (exchange == 43 && sa == sa_.get()) intermediate(m, p, plain, first, m[16] == 53 ? frag_flags_ : m[29]);
    else if (exchange == 35 && sa == sa_.get()) ike_auth(m, p);
    else if (exchange == 36 && sa == sa_.get()) create_child(m, p);
    else if (exchange == 44 && sa == sa_.get()) followup(m, p);
    else if (exchange == 37) informational(*sa, m, p);
  }
  void handle_esp(const Bytes& packet) {
    if (packet.size() < 8) return;
    const uint32_t spi = r32(packet.data());
    for (auto& c : children_) {
      if (c->in.spi != spi) continue;
      Bytes payload;
      uint8_t next = 0;
      if (!c->in.open(packet, &payload, &next)) return;
      ++esp_in;
      if (next == 108) {
        Bytes plain;
        bool ok = c->cpi_in && payload.size() >= 4 && r16(&payload[2]) == c->cpi_in;
        if (ok && c->transform == 3) {
          ok = lzs_decode(Bytes(payload.begin() + 4, payload.end()), &plain);
        } else if (ok && c->transform == 4) {
          ok = lzjh_decode(Bytes(payload.begin() + 4, payload.end()), &plain);
        } else if (ok) {
          ByteBuffer out(bed_.lan.alloc);
          ok = media::inflate(ConstByteView(payload.data() + 4, payload.size() - 4), &out, 65535, true);
          if (ok) plain.assign(out.view().data(), out.view().data() + out.size());
        }
        if (!ok) {
          ++ipcomp_bad;
          return;
        }
        ++ipcomp_in;
        next = payload[0];
        payload = plain;
      }
      if (next == 4 && dhcp) {   // (RRAS's DHCP Relay Agent: a DHCPINFORM from the client is answered through the tunnel)
        std::vector<uint8_t> answer;
        if (dhcp->handle(payload.data(), payload.size(), &answer)) {
          if (!answer.empty()) send_packet(ConstByteView(answer.data(), answer.size()));
          return;
        }
      }
      if (next == 4 || next == 41) bed_.tunnel_b.deliver(view(payload));
      return;
    }
  }
};

}  // namespace ipsectest

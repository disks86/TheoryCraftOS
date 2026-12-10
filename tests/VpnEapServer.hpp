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

// The server's side of EAP-TLS (RFC 5216, RFC 9190) and PEAP ([MS-PEAP] version 0; draft-josefsson-pppext-eap-tls-eap-05 version 1)
// for the PPP test server (PppPeer): TLS 1.2 through octest::TlsServer, TLS 1.3 through vpntest::TlsServer over a StreamPipe, fragmenting
// both ways, PEAP's phase 2 (the inner Identity, the Capabilities and SoH requests, EAP-MSCHAPv2, EAP-GTC or EAP-TLS inside, the Result
// and Cryptobinding TLVs; in version 1 whole EAP packets and a tunneled EAP-Success) written from the specifications on their own, apart
// from the client's code, so the two check each other. The MSK goes to PppPeer::eap_msk for MPPE and SSTP's binding.
#pragma once
#include <functional>
#include "Network/Vpn/StreamPipe.hpp"
#include "OpenConnectTestTls.hpp"
#include "VpnInnerEapTls.hpp"
#include "VpnPppPeer.hpp"
#include "VpnTlsServer.hpp"

namespace vpntest {

struct EapServer final : PppPeer::EapMethod {
  enum class Kind { Tls, Peap };
  // What the server does.
  Kind kind = Kind::Tls;
  bool tls13 = true;
  const TestPki* pki = nullptr;
  crypto::IRandom* random = nullptr;
  allocators::IAllocator* allocator = nullptr;
  size_t fragment = 300;                  // TLS data per request
  bool request_certificate = true;        // EAP-TLS: ask for the client's certificate (PEAP: never)
  bool skip_indication = false;           // EAP-TLS 1.3: no protected success indication (RFC 9190 2.1.1)
  bool send_ticket = false;               // TLS 1.3: a NewSessionTicket after the handshake
  Tls13Tickets* tickets = nullptr;        // ... real ones, kept here (across connections), and resumed when offered
  bool binding = true;                    // PEAP: a Cryptobinding TLV with the success Result
  bool bad_binding = false;               // ... whose Compound MAC is wrong
  bool check_client_binding = true;       // ... and the client's response checked
  bool capabilities = false;              // PEAP: a Capabilities request before EAP-MSCHAPv2
  bool soh = false;                       // PEAP: an SoH request first
  bool fast_reconnect_result = false;     // PEAP: a success Result right after the handshake (fast reconnect, which the client refuses)
  std::vector<uint8_t> outer_tlvs;        // PEAP: in the start packet ([MS-PEAP] 2.2.6.2)
  enum class Inner { MsChapV2, Gtc, Tls };
  Inner inner = Inner::MsChapV2;          // PEAP: the inner method
  uint8_t peap_version = 0;               // PEAP: the highest version offered in the start packet (0 or 1)
  bool v1_result_tlv = false;             // PEAPv1: end with a Result TLV (else a tunneled EAP-Success)
  bool v1_eap_label = false;              // PEAPv1: keys with "client EAP encryption" (hostapd), else the draft's "client PEAP encryption"
  std::string user = "alice", password = "correct horse";
  std::function<void(std::vector<uint8_t>&)> mutate_inner;   // (fuzzing: changes a phase 2 message before TLS protects it)
  // What happened.
  std::vector<uint8_t> client_certificate, msk;
  bool binding_checked = false, client_result_failure = false, capabilities_answered = false, soh_naked = false, fast_reconnect_refused = false;
  uint8_t client_version = 0xFF;          // PEAP: the version the client answered with
  bool gtc_answered = false, v1_success_acknowledged = false;
  std::vector<uint8_t> inner_certificate; // PEAP-TLS: the certificate the client signed in with inside
  InnerEapTlsServer inner_tls;
  int fragments_out = 0, fragments_in = 0, acks_sent = 0;
  std::string failure;

  // ---- the TLS server
  std::unique_ptr<octest::TlsServer> tls12;
  std::unique_ptr<TlsServer> tls13s;
  SharedPointer<network::vpn::StreamPipe> pipe;
  std::vector<uint8_t> in, out;
  size_t out_at = 0;
  bool indication_sent = false;
  enum class Phase2 { None, IdentitySent, CapabilitiesSent, SohSent, ChallengeSent, SuccessSent, ResultSent, FailureSent, FastSent, GtcSent, TlsRunning,
                      V1SuccessSent, Done };
  uint8_t inner_id = 0;   // PEAPv1: the inner packets' identifiers
  Phase2 p2 = Phase2::None;
  uint8_t challenge[16] = {}, nt[24] = {}, peer_challenge[16] = {}, ms_master[16] = {};
  uint8_t nonce[32] = {}, cmk[20] = {}, ipmk[40] = {}, material[128] = {};

  uint8_t type() const { return kind == Kind::Tls ? 13 : 25; }
  // The version bits of this server's requests: the start packet's offer, then the version the client answered with.
  uint8_t ver() const { return kind != Kind::Peap ? 0 : client_version == 0xFF ? peap_version : client_version; }

  void start(PppPeer& peer) override {
    in.clear();
    out.clear();
    out_at = 0;
    indication_sent = false;
    p2 = Phase2::None;
    client_version = 0xFF;
    if (tls13) {
      pipe = SharedPointer<network::vpn::StreamPipe>::make(*allocator, *allocator);
      assert(pipe && pipe->initialize());
      tls13s = std::make_unique<TlsServer>();
      tls13s->tcp = pipe;
      tls13s->pki = pki;
      tls13s->random = random;
      tls13s->request_client_certificate = kind == Kind::Tls && request_certificate;
      tls13s->send_ticket = send_ticket;
      tls13s->tickets = tickets;
    } else {
      tls12 = std::make_unique<octest::TlsServer>(*random, pki->server_der, pki->server_key.priv);
      tls12->request_certificate = kind == Kind::Tls && request_certificate;
    }
    std::vector<uint8_t> d = {type(), static_cast<uint8_t>(0x20 | ver())};
    if (kind == Kind::Peap) d.insert(d.end(), outer_tlvs.begin(), outer_tlvs.end());
    peer.eap_request(d);
  }

  bool established() const { return tls12 ? tls12->established() : tls13s->state == TlsServer::State::Open; }
  std::vector<uint8_t> take_tls() {
    if (tls12) return tls12->take_output();
    std::vector<uint8_t> o;
    uint8_t b[4096];
    for (uint32_t n; (n = pipe->take(ByteView(b))) > 0;) o.insert(o.end(), b, b + n);
    return o;
  }
  void seal(const std::vector<uint8_t>& plain) {
    if (tls12) (void)tls12->send_application(ConstByteView(plain.data(), plain.size()));
    else tls13s->send(plain.data(), plain.size());
  }
  std::vector<uint8_t> application() {
    if (tls12) return tls12->take_application();
    std::vector<uint8_t> a;
    a.swap(tls13s->app_in);
    return a;
  }
  bool export_material(const char* label12 = "client EAP encryption") {
    if (tls12) return tls12->export_keying_material(label12, nullptr, 0, false, material, 128);
    const std::vector<uint8_t> k = tls13s->export_keying_material("EXPORTER_EAP_TLS_Key_Material", {type()}, 128);
    if (k.size() != 128) return false;
    memcpy(material, k.data(), 128);
    return true;
  }

  void fail(PppPeer& peer, const std::string& why) {
    if (failure.empty()) failure = why;
    if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "  [eap server] %s\n", why.c_str());
    peer.events.push_back("eap-server-failed");
    peer.eap_end(false);
  }

  void send_fragment(PppPeer& peer) {
    const size_t remaining = out.size() - out_at, n = std::min(remaining, fragment);
    uint8_t flags = 0;
    if (out_at == 0 && n < remaining) flags = 0x80;
    if (n < remaining) flags |= 0x40;
    flags |= ver();
    std::vector<uint8_t> d = {type(), flags};
    if (flags & 0x80) {
      const uint32_t t = static_cast<uint32_t>(out.size());
      d.insert(d.end(), {static_cast<uint8_t>(t >> 24), static_cast<uint8_t>(t >> 16), static_cast<uint8_t>(t >> 8), static_cast<uint8_t>(t)});
    }
    d.insert(d.end(), out.begin() + out_at, out.begin() + out_at + n);
    out_at += n;
    if (out_at == out.size()) out.clear(), out_at = 0;
    ++fragments_out;
    peer.eap_request(d);
  }

  void response(PppPeer& peer, uint8_t id, const std::vector<uint8_t>& data) override {
    if (data.size() < 2 || data[0] != type()) return fail(peer, "the client answered with another method");
    const uint8_t flags = data[1];
    if (kind == Kind::Peap) {
      // draft-josefsson-pppext-eap-tls-eap-05 3.1: the client answers with the offered version or a lower one, and keeps to it.
      const uint8_t v = flags & 7;
      if (client_version == 0xFF && v > peap_version) return fail(peer, "the client's PEAP version is higher than offered");
      if (client_version != 0xFF && v != client_version) return fail(peer, "the client changed its PEAP version");
      client_version = v;
    }
    const size_t at = 2 + ((flags & 0x80) ? 4 : 0);
    if (at > data.size()) return fail(peer, "short response");
    const std::vector<uint8_t> piece(data.begin() + at, data.end());
    if (!piece.empty()) {
      ++fragments_in;
      in.insert(in.end(), piece.begin(), piece.end());
      if (flags & 0x40) {
        ++acks_sent;
        return peer.eap_request({type(), ver()});
      }
      bool ok;
      if (tls12) {
        ok = tls12->receive(ConstByteView(in.data(), in.size()));
      } else {
        ok = pipe->put(ConstByteView(in.data(), in.size()));
        tls13s->poll();
        ok = ok && tls13s->state != TlsServer::State::Failed;
      }
      in.clear();
      if (!ok) return fail(peer, std::string("TLS: ") + (tls12 ? tls12->failure() : tls13s->failure.c_str()));
      const std::vector<uint8_t> t = take_tls();
      out.insert(out.end(), t.begin(), t.end());
    } else if (!out.empty()) {
      return send_fragment(peer);   // (the client acknowledged a fragment)
    }
    if (established()) {
      if (kind == Kind::Tls) {
        if (out.empty()) {
          if (request_certificate && (tls12 ? tls12->client_certificate : tls13s->client_certificate).empty()) return fail(peer, "no client certificate");
          if (tls13s && !indication_sent && !skip_indication) {
            indication_sent = true;
            const uint8_t zero = 0;
            tls13s->send(&zero, 1);
            const std::vector<uint8_t> t = take_tls();
            out.insert(out.end(), t.begin(), t.end());
          } else {
            client_certificate = tls12 ? tls12->client_certificate : tls13s->client_certificate;
            if (!export_material()) return fail(peer, "no key material");
            msk.assign(material, material + 64);
            peer.eap_msk = msk;
            return peer.eap_end(true);
          }
        }
      } else if (!phase2(peer, id)) {
        return;
      }
    }
    if (!out.empty()) return send_fragment(peer);
    peer.eap_request({type(), ver()});
  }

  // ---- PEAP phase 2. False: the conversation ended here.
  static void be16(std::vector<uint8_t>& v, size_t x) { v.push_back(static_cast<uint8_t>(x >> 8)), v.push_back(static_cast<uint8_t>(x)); }
  void inner_send(std::vector<uint8_t> plain) {
    if (mutate_inner) mutate_inner(plain);
    if (plain.empty()) plain.push_back(0);   // (TLS sends no empty record)
    seal(plain);
    const std::vector<uint8_t> t = take_tls();
    out.insert(out.end(), t.begin(), t.end());
  }
  // An inner request given as its type and data: compressed in version 0 ([MS-PEAP] 3.1.5.6), a whole EAP Request in version 1.
  void send_typed(const std::vector<uint8_t>& typed) {
    if (client_version != 1) return inner_send(typed);
    inner_send(full(++inner_id, typed[0], std::vector<uint8_t>(typed.begin() + 1, typed.end())));
  }
  std::vector<uint8_t> full(uint8_t id, uint8_t t, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> p = {1, id};
    be16(p, 5 + body.size());
    p.push_back(t);
    p.insert(p.end(), body.begin(), body.end());
    return p;
  }
  void send_result(uint8_t id, bool success, bool with_binding) {
    std::vector<uint8_t> tlvs = {0x80, 0x03, 0x00, 0x02, 0x00, static_cast<uint8_t>(success ? 1 : 2)};
    if (with_binding) {
      // [MS-PEAP] 2.2.8.1.3 and 3.1.5.5: the server's request, nonce and Compound MAC.
      for (int i = 0; i < 32; ++i) nonce[i] = static_cast<uint8_t>(0xA0 + i * 5);
      std::vector<uint8_t> tlv = {0x00, 0x0C, 0x00, 0x38, 0, 0, 0, 0};
      tlv.insert(tlv.end(), nonce, nonce + 32);
      tlv.insert(tlv.end(), 20, 0);
      uint8_t mac[20];
      binding_mac(tlv, mac);
      if (bad_binding) mac[3] ^= 0x10;
      memcpy(tlv.data() + 40, mac, 20);
      tlvs.insert(tlvs.end(), tlv.begin(), tlv.end());
    }
    inner_send(full(id, 33, tlvs));
  }
  // PRF+ ([MS-PEAP] 3.1.5.5.2.2), written out again here.
  static std::vector<uint8_t> prf_plus(const uint8_t* key, size_t key_length, const std::vector<uint8_t>& seed, size_t length) {
    std::vector<uint8_t> out, t;
    for (uint8_t n = 1; out.size() < length; ++n) {
      std::vector<uint8_t> input = t;
      input.insert(input.end(), seed.begin(), seed.end());
      input.insert(input.end(), {n, 0, 0});
      uint8_t h[20];
      crypto::hmac(crypto::HashKind::Sha1, ConstByteView(key, key_length), ConstByteView(input.data(), input.size()), h);
      t.assign(h, h + 20);
      out.insert(out.end(), h, h + 20);
    }
    out.resize(length);
    return out;
  }
  void binding_mac(const std::vector<uint8_t>& tlv, uint8_t (&mac)[20]) {
    std::vector<uint8_t> data(tlv.begin(), tlv.begin() + 40);
    data.insert(data.end(), 20, 0);
    data.push_back(25);
    data.insert(data.end(), outer_tlvs.begin(), outer_tlvs.end());
    crypto::hmac(crypto::HashKind::Sha1, ConstByteView(cmk, 20), ConstByteView(data.data(), data.size()), mac);
  }
  void make_compound_keys() {
    // TK: the key material's first 60 bytes; ISK: the server's view of EAP-MSCHAPv2's keys, MasterReceiveKey | MasterSendKey (which is the
    // peer's InnerMPPESendKey | InnerMPPERecvKey); EAP-GTC: zeros; EAP-TLS: its MSK's first 32 bytes (RFC 5216 2.3: MS-MPPE-Recv-Key, the
    // peer's send key, first).
    uint8_t isk[32] = {};
    if (inner == Inner::MsChapV2) {
      MsChapServerMath::start_key(ms_master, false, true, isk, 16);
      MsChapServerMath::start_key(ms_master, true, true, isk + 16, 16);
    } else if (inner == Inner::Tls) {
      memcpy(isk, inner_tls.msk.data(), 32);
    }
    std::vector<uint8_t> seed = {'I', 'n', 'n', 'e', 'r', ' ', 'M', 'e', 't', 'h', 'o', 'd', 's', ' ', 'C', 'o', 'm', 'p', 'o', 'u', 'n', 'd', ' ', 'K', 'e', 'y', 's'};
    seed.insert(seed.end(), isk, isk + 32);
    const std::vector<uint8_t> k = prf_plus(material, 40, seed, 60);
    memcpy(ipmk, k.data(), 40);
    memcpy(cmk, k.data() + 40, 20);
  }

  // The end of phase 2 after the inner method succeeded: version 0's Result (with the binding), version 1's tunneled EAP-Success or Result.
  void inner_succeeded(uint8_t id) {
    if (client_version == 1) {
      binding = false;
      p2 = v1_result_tlv ? Phase2::ResultSent : Phase2::V1SuccessSent;
      if (v1_result_tlv) send_result(id, true, false);
      else inner_send({3, ++inner_id, 0, 4});
      return;
    }
    make_compound_keys();
    p2 = Phase2::ResultSent;
    send_result(id, true, binding);
  }
  bool v1_keys() { return export_material(v1_eap_label ? "client EAP encryption" : "client PEAP encryption"); }

  bool phase2(PppPeer& peer, uint8_t id) {
    std::vector<uint8_t> m = application();
    if (client_version == 1 && p2 == Phase2::V1SuccessSent) {
      // The client's answer to the tunneled EAP-Success: an empty PEAP response (no application data).
      if (!m.empty()) return fail(peer, "PEAPv1: the client answered the tunneled success with data"), false;
      if (!v1_keys()) return fail(peer, "no key material"), false;
      v1_success_acknowledged = true;
      msk.assign(material, material + 64);
      peer.eap_msk = msk;
      p2 = Phase2::Done;
      peer.eap_end(true);
      return false;
    }
    // (PEAPv1: whole EAP Responses; the inner methods' are handled below as version 0 compresses them.)
    if (client_version == 1 && p2 != Phase2::None && m.size() >= 5 && m[0] == 2 && static_cast<size_t>((m[2] << 8) | m[3]) == m.size() && m[4] != 33 &&
        m[4] != 254)
      m.erase(m.begin(), m.begin() + 4);
    else if (client_version == 1 && p2 != Phase2::None && !(m.size() >= 5 && m[0] == 2))
      return fail(peer, "PEAPv1: not a whole EAP Response"), false;
    if (p2 == Phase2::None) {
      if (!out.empty() && tls12) return true;   // (TLS 1.2: the server's Finished goes first; the client acknowledges it)
      if (!export_material()) return fail(peer, "no key material"), false;
      if (fast_reconnect_result) {
        p2 = Phase2::FastSent;
        send_result(id, true, false);
        return true;
      }
      p2 = soh ? Phase2::SohSent : Phase2::IdentitySent;
      if (soh) inner_send(full(id, 254, {0x00, 0x01, 0x37, 0, 0, 0, 0x21}));
      else send_typed({1});   // (version 0 compresses it to its type alone, [MS-PEAP] 3.1.5.6)
      return true;
    }
    if (m.empty()) return fail(peer, "the client sent no phase 2 response"), false;
    auto is_full = [&](uint8_t t) { return m.size() >= 5 && m[0] == 2 && static_cast<size_t>((m[2] << 8) | m[3]) == m.size() && m[4] == t; };
    switch (p2) {
      case Phase2::FastSent:
        if (!is_full(33) || m.size() != 11 || m[10] != 2) return fail(peer, "fast reconnect: not a failure Result"), false;
        fast_reconnect_refused = true;
        return fail(peer, "fast reconnect refused"), false;
      case Phase2::SohSent:
        // An Expanded Nak (RFC 3748 5.3.2) naming EAP-MSCHAPv2.
        if (!is_full(254) || m.size() != 20 || m[11] != 3 || m[19] != (inner == Inner::Gtc ? 6 : inner == Inner::Tls ? 13 : 26))
          return fail(peer, "SoH: no Expanded Nak"), false;
        soh_naked = true;
        p2 = Phase2::IdentitySent;
        send_typed({1});
        return true;
      case Phase2::IdentitySent: {
        if (m[0] != 1 || std::string(m.begin() + 1, m.end()) != user) return fail(peer, "wrong inner identity"), false;
        if (capabilities) {
          p2 = Phase2::CapabilitiesSent;
          inner_send(full(id, 254, {0x00, 0x01, 0x37, 0, 0, 0, 0x22, 0, 0, 0, 1}));
          return true;
        }
        [[fallthrough]];
      }
      case Phase2::CapabilitiesSent: {
        if (p2 == Phase2::CapabilitiesSent) {
          if (!is_full(254) || m.size() != 16 || m[11] != 0x22 || m[15] != 1) return fail(peer, "Capabilities: wrong response"), false;
          capabilities_answered = true;
        }
        if (inner == Inner::Gtc) {
          p2 = Phase2::GtcSent;
          send_typed({6, 'P', 'a', 's', 's', 'w', 'o', 'r', 'd', ':', ' '});
          return true;
        }
        if (inner == Inner::Tls) {
          p2 = Phase2::TlsRunning;
          send_typed(inner_tls.start(*random, pki->server_der, pki->server_key.priv));
          return true;
        }
        p2 = Phase2::ChallengeSent;
        for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(0x51 + i * 9);
        std::vector<uint8_t> d = {26, 1, 0x33, 0, 0, 16};
        d.insert(d.end(), challenge, challenge + 16);
        d.insert(d.end(), {'n', 'p', 's'});
        d[3] = static_cast<uint8_t>((d.size() - 1) >> 8), d[4] = static_cast<uint8_t>(d.size() - 1);
        send_typed(d);
        return true;
      }
      case Phase2::GtcSent: {
        if (m[0] != 6) return fail(peer, "not an EAP-GTC response"), false;
        gtc_answered = true;
        if (std::string(m.begin() + 1, m.end()) != password) {
          p2 = Phase2::ResultSent;
          binding = false;
          send_result(id, false, false);
          return true;
        }
        inner_succeeded(id);
        return true;
      }
      case Phase2::TlsRunning: {
        std::vector<uint8_t> next;
        const InnerEapTlsServer::Step st = inner_tls.response(m, &next);
        if (st == InnerEapTlsServer::Step::Failed) return fail(peer, inner_tls.failure), false;
        if (st == InnerEapTlsServer::Step::Send) {
          send_typed(next);
          return true;
        }
        inner_certificate = inner_tls.client_certificate;
        inner_succeeded(id);
        return true;
      }
      case Phase2::ChallengeSent: {
        if (m.size() < 6 + 49 || m[0] != 26 || m[1] != 2 || m[2] != 0x33 || m[5] != 49) return fail(peer, "not an MS-CHAPv2 response"), false;
        memcpy(peer_challenge, m.data() + 6, 16);
        memcpy(nt, m.data() + 6 + 24, 24);
        const std::string name(m.begin() + 6 + 49, m.end());
        uint8_t expect[24];
        MsChapServerMath::nt_response(challenge, peer_challenge, user, password, expect);
        if (name != user || memcmp(expect, nt, 24) != 0) {
          p2 = Phase2::FailureSent;
          std::string s = "E=691 R=0 C=00000000000000000000000000000000 V=3 M=Access denied";
          std::vector<uint8_t> d = {26, 4, 0x33, 0, 0};
          d.insert(d.end(), s.begin(), s.end());
          d[3] = static_cast<uint8_t>((d.size() - 1) >> 8), d[4] = static_cast<uint8_t>(d.size() - 1);
          send_typed(d);
          return true;
        }
        MsChapServerMath::master(password, nt, ms_master);
        p2 = Phase2::SuccessSent;
        std::string s = MsChapServerMath::authenticator_response(password, nt, peer_challenge, challenge, user) + " M=Welcome";
        std::vector<uint8_t> d = {26, 3, 0x33, 0, 0};
        d.insert(d.end(), s.begin(), s.end());
        d[3] = static_cast<uint8_t>((d.size() - 1) >> 8), d[4] = static_cast<uint8_t>(d.size() - 1);
        send_typed(d);
        return true;
      }
      case Phase2::FailureSent:
        // The client's EAP-MSCHAPv2 Failure Response; then the failure Result.
        if (m.size() != 2 || m[0] != 26 || m[1] != 4) return fail(peer, "not an MS-CHAPv2 failure response"), false;
        p2 = Phase2::ResultSent;
        binding = false;
        send_result(id, false, false);
        return true;
      case Phase2::SuccessSent:
        if (m.size() != 2 || m[0] != 26 || m[1] != 3) return fail(peer, "not an MS-CHAPv2 success response"), false;
        inner_succeeded(id);
        return true;
      case Phase2::ResultSent: {
        if (!is_full(33)) return fail(peer, "not a TLV response"), false;
        // The client's TLVs: a Result, and the Cryptobinding response when one was asked for.
        size_t i = 5;
        int result = 0;
        std::vector<uint8_t> tlv;
        while (i + 4 <= m.size()) {
          const size_t t = ((m[i] << 8) | m[i + 1]) & 0x3FFF, l = (m[i + 2] << 8) | m[i + 3];
          if (i + 4 + l > m.size()) return fail(peer, "TLV overruns"), false;
          if (t == 3 && l == 2) result = m[i + 5];
          if (t == 12 && l == 56) tlv.assign(m.begin() + i, m.begin() + i + 60);
          i += 4 + l;
        }
        if (result == 2) {
          client_result_failure = true;
          peer.eap_end(false);
          return false;
        }
        if (result != 1) return fail(peer, "no Result"), false;
        if (binding) {
          // (3.3.5.3: the MAC is computed over the response's own nonce, whatever the client chose.)
          if (tlv.empty() || tlv[7] != 1) return fail(peer, "no Cryptobinding response"), false;
          uint8_t mac[20];
          binding_mac(tlv, mac);
          if (check_client_binding && memcmp(mac, tlv.data() + 40, 20) != 0) return fail(peer, "the client's Compound MAC is wrong"), false;
          binding_checked = true;
          // [MS-PEAP] 3.1.5.7: CSK = PRF+(IPMK, "Session Key Generating Function\0", 128); MSK its first 64 bytes.
          static const char label[] = "Session Key Generating Function";
          const std::vector<uint8_t> csk = prf_plus(ipmk, 40, std::vector<uint8_t>(label, label + sizeof label), 128);
          msk.assign(csk.begin(), csk.begin() + 64);
        } else {
          if (client_version == 1 && !v1_keys()) return fail(peer, "no key material"), false;
          msk.assign(material, material + 64);
        }
        peer.eap_msk = msk;
        p2 = Phase2::Done;
        peer.eap_end(true);
        return false;
      }
      default: return fail(peer, "phase 2 out of order"), false;
    }
  }
};

}  // namespace vpntest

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

// A test-only IKEv1 responder for L2TP/IPsec, written from RFC 2408 / 2409 / 2407, RFC 3947 / 3948 (NAT traversal) and RFC 3706 (dead
// peer detection) for VpnIkev2Test: Main Mode with a pre-shared key or RSA signatures (AES-256-CBC, HMAC-SHA-256 as the PRF, MODP-2048),
// Quick Mode for an ESP SA in transport mode (AES-CBC with HMAC-SHA1-96, or AES-GCM) between UDP ports 1701, informational exchanges
// (R-U-THERE, DELETE), and ESP over IP protocol 50 or UDP 4500. It echoes every L2TP datagram it receives back to the client. Once the
// client is connected it can also start a Main Mode or a Quick Mode itself (start_main_mode, start_quick_mode), as servers do to renew
// the SAs, and delete the old ones afterwards.
#pragma once
#include <map>
#include "IpsecTestServer.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"

namespace ipsectest {

struct Ikev1ServerConfig {
  std::string psk = "l2tp shared secret";
  const char* cert_pem = nullptr;   // RSA signatures when set
  const char* key_pem = nullptr;
  const char* client_ca_pem = nullptr;
  // The ESP transform Quick Mode takes: 12 (AES-CBC with HMAC-SHA1-96) or AES-GCM (RFC 4106) with a 8, 12 or 16-byte ICV (18, 19, 20).
  uint8_t esp_transform = 12;
};

class Ikev1Server {
 public:
  bool dead = false, transport_mode = false, client_nat = false, client_signed = false, nat_oa_seen = false;
  bool client_natt_vid = false, responder_nat_d_seen = false;   // (the client's MM2 and MM4 in a Main Mode this server started)
  int datagrams_in = 0, deletes = 0, dpd_answered = 0, quick_modes = 0, main_modes = 0, auth_failures = 0;
  int keepalives = 0;
  int server_main_modes = 0, server_quick_modes = 0;   // finished exchanges this server started
  bool delete_old_isakmp = true, delete_old_on_new = false, delete_old_child = true;
  uint16_t esp_key_bits = 0;   // of the newest ESP SA
  bool esp_auth_attribute = false;
  Bytes last_esp_out;

  Ikev1Server(vpntest::VpnBed& bed, Ikev1ServerConfig config) : bed_(bed), cfg_(config), random_(91) {
    sockets_.open(bed.lan.b, false);
    if (cfg_.cert_pem) {
      certs_ = std::make_unique<network::vpn::ipsec::CertificateSet>(bed.lan.alloc);
      assert(certs_->add_pem(StringView(cfg_.cert_pem)) > 0);
      key_ = std::make_unique<network::vpn::ipsec::LocalKey>(bed.lan.alloc);
      assert(key_->load(StringView(cfg_.key_pem), StringView()) == network::vpn::ipsec::LocalKey::Status::Ok);
    }
  }
  ~Ikev1Server() { sockets_.close(); }

  void poll() {
    Bytes data;
    IpAddress from;
    uint16_t port = 0;
    bool on_natt = false;
    for (ServerSockets::Kind k; (k = sockets_.receive(&data, &from, &port, &on_natt)) != ServerSockets::Kind::None;) {
      if (dead) continue;
      client_ = from;
      if (on_natt) client_natt_port_ = port;
      else if (k == ServerSockets::Kind::Ike) client_ike_port_ = port;
      on_natt_ = on_natt;
      if (k == ServerSockets::Kind::Ike) handle(data);
      else {
        encapsulate_ = on_natt;
        handle_esp(data);
      }
    }
    keepalives = sockets_.keepalives;
  }
  void replay_last_esp() { sockets_.send_esp(last_esp_out, client_, client_natt_port_, encapsulate_); }
  void send_tampered_esp() {
    Bytes p = last_esp_out;
    p[p.size() - 5] ^= 0x10;
    sockets_.send_esp(p, client_, client_natt_port_, encapsulate_);
  }
  // MM1 of a Main Mode this server starts (AES-256-CBC, SHA-256, MODP-2048, the configured authentication), with `psk` (empty: the
  // configured one).
  void start_main_mode(const std::string& psk = std::string()) {
    auto p1 = std::make_unique<P1>();
    p1->server_started = true;
    p1->ci = (uint64_t{random32()} << 32) | random32();
    p1->auth = cfg_.cert_pem ? 3 : 1;
    psk_override_ = psk;
    Bytes t{0, 0, 0, 0, 1, 1, 0, 0};
    for (const auto& [type, value] : std::initializer_list<std::pair<uint16_t, uint16_t>>{
             {1, 7}, {14, 256}, {2, 4}, {3, p1->auth}, {4, 14}, {11, 1}, {12, 28800}}) {
      w16(t, 0x8000u | type);
      w16(t, value);
    }
    t[3] = static_cast<uint8_t>(t.size());
    p1->sai_b = sa_reply(1, Bytes(), t);
    Chain c;
    c.add(1, p1->sai_b);
    c.add(13, digest(crypto::HashKind::Md5, Bytes{'R', 'F', 'C', ' ', '3', '9', '4', '7'}));
    c.add(13, from_hex("afcad71368a1f1c96b8696fc77570100"));
    const Bytes body = c.bytes();
    Bytes out = header(p1->ci, 0, c.first(), 2, 0, 0, static_cast<uint32_t>(28 + body.size()));
    append(out, body);
    p1->stage = 101;
    p1->last_out = out;
    send(out);
    p1s_.push_back(std::move(p1));
  }
  // An informational RESPONDER-LIFETIME (RFC 2407 4.6.3.1, as Cisco sends after phase 1) for the newest IKE SA or the newest ESP SA, with
  // the duration as a variable-length attribute.
  void send_responder_lifetime(uint32_t seconds, bool isakmp) {
    P1* p1 = nullptr;
    for (auto& p : p1s_)
      if (p->stage == 3 && !p->deleted) p1 = p.get();
    if (!p1 || (!isakmp && children_.empty())) return;
    Bytes n{0, 0, 0, 1, static_cast<uint8_t>(isakmp ? 1 : 3), static_cast<uint8_t>(isakmp ? 16 : 4), 0x60, 0x00};
    if (isakmp) {
      w64(n, p1->ci);
      w64(n, p1->cr);
    } else {
      w32(n, children_.back()->in.spi);
    }
    w16(n, 0x8000u | (isakmp ? 11u : 1u));
    w16(n, 1);
    w16(n, isakmp ? 12u : 2u);
    w16(n, 4);
    w32(n, seconds);
    send_informational(*p1, 11, n);
  }
  // A Quick Mode this server starts on its newest IKE SA (the configured ESP transform, no PFS).
  void start_quick_mode() {
    P1* p1 = nullptr;
    for (auto& p : p1s_)
      if (p->stage == 3 && !p->deleted) p1 = p.get();
    if (!p1) return;
    Qm q;
    q.server_started = true;
    q.mid = random32();
    q.p1 = p1;
    q.iv = phase2_iv(*p1, q.mid);
    q.server_spi = random32();
    q.key_bits = 256;
    q.ni.assign(32, 0);
    random_.fill(ByteView(q.ni.data(), q.ni.size()));
    const bool gcm = cfg_.esp_transform != 12;
    Bytes t{0, 0, 0, 0, 1, cfg_.esp_transform, 0, 0};
    std::vector<std::pair<uint16_t, uint16_t>> attrs{{1, 1}, {2, 3600}, {4, static_cast<uint16_t>(encapsulate_ ? 4 : 2)}, {6, 256}};
    if (!gcm) attrs.push_back({5, 2});
    for (const auto& [type, value] : attrs) {
      w16(t, 0x8000u | type);
      w16(t, value);
    }
    t[3] = static_cast<uint8_t>(t.size());
    Bytes spi;
    w32(spi, q.server_spi);
    Chain c;
    c.add(1, sa_reply(3, spi, t));
    c.add(10, q.ni);
    // IDci (this server, the initiator) and IDcr (the client): UDP 1701.
    const Ipv4Address self = bed_.lan.b.configuration().address;
    Bytes idci{1, 17, 0x06, 0xa5}, idcr{1, 17, 0x06, 0xa5};
    idci.insert(idci.end(), self.octets, self.octets + 4);
    idcr.insert(idcr.end(), client_.ipv4.octets, client_.ipv4.octets + 4);
    c.add(5, idci);
    c.add(5, idcr);
    const Bytes rest = c.bytes();
    Bytes hin;
    w32(hin, q.mid);
    append(hin, rest);
    Chain h;
    h.add(8, prf(p1->a, hin));
    Bytes chain = h.bytes();
    chain[0] = c.first();
    append(chain, rest);
    q.last_out = seal(*p1, 32, q.mid, 8, chain, &q.iv);
    send(q.last_out);
    qms_[q.mid] = q;
  }

 private:
  static constexpr crypto::HashKind kHash = crypto::HashKind::Sha256;
  struct P1 {
    uint64_t ci = 0, cr = 0;
    // 1: MM2 sent, 2: MM4 sent (the client started it); 101: MM1 sent, 102: MM3 sent, 103: MM5 sent (this server did); 3: established.
    // Either way ni, gxi are the initiator's and nr, gxr the responder's.
    int stage = 0;
    bool server_started = false;
    Bytes sai_b, ni, nr, gxi, gxr, shared, skeyid, d, a, e, iv, last_block;
    ServerDh dh;
    uint16_t auth = 1;
    Bytes last_in, last_out;
    bool deleted = false;
  };
  struct Qm {
    uint32_t mid = 0;
    bool server_started = false;   // (ni is then this server's nonce)
    P1* p1 = nullptr;
    Bytes iv, ni, nr, shared;
    uint32_t client_spi = 0, server_spi = 0;
    uint16_t key_bits = 128;
    Bytes last_in, last_out;
    bool done = false;
  };
  struct Child {
    ServerEsp in, out;
  };

  vpntest::VpnBed& bed_;
  Ikev1ServerConfig cfg_;
  vpntest::TestRandom random_;
  ServerSockets sockets_;
  IpAddress client_;
  uint16_t client_ike_port_ = 500, client_natt_port_ = 4500;
  bool on_natt_ = false, encapsulate_ = false;
  std::unique_ptr<network::vpn::ipsec::CertificateSet> certs_;
  std::unique_ptr<network::vpn::ipsec::LocalKey> key_;
  std::vector<std::unique_ptr<P1>> p1s_;
  std::map<uint32_t, Qm> qms_;
  std::vector<std::unique_ptr<Child>> children_;
  std::string psk_override_;
  Bytes psk_bytes() const {
    const std::string& k = psk_override_.empty() ? cfg_.psk : psk_override_;
    return Bytes(k.begin(), k.end());
  }

  uint32_t random32() {
    uint8_t b[4];
    random_.fill(ByteView(b));
    return r32(b) | 0x100;
  }
  Bytes prf(const Bytes& key, const Bytes& data) const { return hmac(kHash, key, data); }

  // ---- messages
  static Bytes header(uint64_t ci, uint64_t cr, uint8_t next, uint8_t exchange, uint8_t flags, uint32_t mid, uint32_t length) {
    Bytes h;
    w64(h, ci);
    w64(h, cr);
    h.push_back(next);
    h.push_back(0x10);
    h.push_back(exchange);
    h.push_back(flags);
    w32(h, mid);
    w32(h, length);
    return h;
  }
  static size_t chain_end(uint8_t first, const Bytes& plain) {
    size_t at = 0;
    for (uint8_t type = first; type != 0 && at + 4 <= plain.size();) {
      const uint32_t len = r16(&plain[at + 2]);
      if (len < 4 || at + len > plain.size()) return at;
      type = plain[at];
      at += len;
    }
    return at;
  }
  // Encrypts `chain` (AES-256-CBC from *iv, zero padding), *iv becoming the last ciphertext block.
  Bytes seal(const P1& p1, uint8_t exchange, uint32_t mid, uint8_t first, Bytes chain, Bytes* iv) {
    while (chain.size() % 16) chain.push_back(0);
    crypto::Aes aes;
    (void)aes.set_key(ConstByteView(p1.e.data(), 32));
    aes.cbc(iv->data(), ByteView(chain.data(), chain.size()), false);
    iv->assign(chain.end() - 16, chain.end());
    Bytes m = header(p1.ci, p1.cr, first, exchange, 1, mid, static_cast<uint32_t>(28 + chain.size()));
    append(m, chain);
    return m;
  }
  bool open(const P1& p1, const Bytes& m, Bytes* iv, Bytes* plain) {
    if (m.size() < 28 + 16 || (m.size() - 28) % 16) return false;
    Bytes body(m.begin() + 28, m.end());
    const Bytes next_iv(body.end() - 16, body.end());
    crypto::Aes aes;
    (void)aes.set_key(ConstByteView(p1.e.data(), 32));
    aes.cbc(iv->data(), ByteView(body.data(), body.size()), true);
    *iv = next_iv;
    *plain = body;
    return true;
  }
  Bytes phase2_iv(const P1& p1, uint32_t mid) const {
    Bytes in = p1.last_block;
    w32(in, mid);
    Bytes h = digest(kHash, in);
    h.resize(16);
    return h;
  }
  void send(const Bytes& m) { sockets_.send_ike(m, client_, on_natt_ ? client_natt_port_ : client_ike_port_, on_natt_); }
  P1* find_p1(uint64_t ci, uint64_t cr) {
    for (auto& p : p1s_)
      if (p->ci == ci && p->cr == cr && !p->deleted) return p.get();
    return nullptr;
  }
  void notify_clear(uint64_t ci, uint64_t cr, uint16_t type) {
    Chain c;
    Bytes n;
    w32(n, 1);
    n.push_back(1);
    n.push_back(0);
    w16(n, type);
    c.add(11, n);
    const Bytes body = c.bytes();
    Bytes m = header(ci, cr, 11, 5, 0, 0, static_cast<uint32_t>(28 + body.size()));
    append(m, body);
    send(m);
  }

  // ---- SA payloads
  struct Attrs {
    std::map<uint16_t, uint32_t> values;
    uint32_t get(uint16_t t) const {
      auto it = values.find(t);
      return it == values.end() ? 0 : it->second;
    }
  };
  static Attrs attributes(const uint8_t* p, size_t n) {
    Attrs a;
    for (size_t at = 0; at + 4 <= n;) {
      const uint16_t type = static_cast<uint16_t>(r16(p + at));
      if (type & 0x8000) {
        a.values[type & 0x7FFF] = r16(p + at + 2);
        at += 4;
      } else {
        const uint32_t len = r16(p + at + 2);
        if (at + 4 + len > n) break;
        uint32_t v = 0;
        for (uint32_t i = 0; i < len && i < 4; ++i) v = (v << 8) | p[at + 4 + i];
        a.values[type] = v;
        at += 4 + len;
      }
    }
    return a;
  }
  // The first transform `ok` accepts: (proposal SPI, the transform payload as received, its attributes).
  template <typename F>
  static bool pick(const Bytes& sa, F ok, Bytes* spi, Bytes* transform, Attrs* attrs, uint8_t* transform_id) {
    if (sa.size() < 8 + 8) return false;
    size_t at = 8;
    while (at + 8 <= sa.size()) {
      const uint8_t more = sa[at];
      const size_t plen = r16(&sa[at + 2]);
      if (plen < 8 || at + plen > sa.size()) return false;
      const uint8_t spi_size = sa[at + 6], count = sa[at + 7];
      size_t t = at + 8 + spi_size;
      for (uint8_t i = 0; i < count && t + 8 <= at + plen; ++i) {
        const size_t tlen = r16(&sa[t + 2]);
        if (tlen < 8 || t + tlen > at + plen) return false;
        const Attrs a = attributes(&sa[t + 8], tlen - 8);
        if (ok(sa[t + 5], a)) {
          spi->assign(sa.begin() + at + 8, sa.begin() + at + 8 + spi_size);
          transform->assign(sa.begin() + t, sa.begin() + t + tlen);
          (*transform)[0] = 0;
          *attrs = a;
          *transform_id = sa[t + 5];
          return true;
        }
        t += tlen;
      }
      at += plen;
      if (more == 0) break;
    }
    return false;
  }
  static Bytes sa_reply(uint8_t protocol, const Bytes& spi, const Bytes& transform) {
    Bytes b;
    w32(b, 1);   // DOI IPsec
    w32(b, 1);   // SIT_IDENTITY_ONLY
    Bytes p{0, 0, 0, 0, 1, protocol, static_cast<uint8_t>(spi.size()), 1};
    append(p, spi);
    append(p, transform);
    p[2] = static_cast<uint8_t>(p.size() >> 8);
    p[3] = static_cast<uint8_t>(p.size());
    append(b, p);
    return b;
  }
  Bytes nat_hash(const P1& p1, const IpAddress& a, uint16_t port) const {
    Bytes in;
    w64(in, p1.ci);
    w64(in, p1.cr);
    in.insert(in.end(), a.ipv4.octets, a.ipv4.octets + 4);
    w16(in, port);
    return digest(kHash, in);
  }

  // ---- Main Mode
  void main_mode(const Bytes& m) {
    const uint64_t ci = r64(m.data()), cr = r64(m.data() + 8);
    if (cr == 0) {
      for (auto& p : p1s_)
        if (p->ci == ci && p->last_in == m) {
          send(p->last_out);
          return;
        }
      std::vector<std::pair<uint8_t, Bytes>> p;
      if (!parse_payloads(m[16], m.data() + 28, m.size() - 28, &p, true)) return;
      const Bytes* sa = find(p, 1);
      if (!sa) return;
      const uint16_t want_auth = cfg_.cert_pem ? 3 : 1;
      Bytes spi, transform;
      Attrs attrs;
      uint8_t id = 0;
      auto ok = [&](uint8_t, const Attrs& a) {
        return a.get(1) == 7 && a.get(14) == 256 && a.get(2) == 4 && a.get(4) == 14 && a.get(3) == want_auth;
      };
      if (!pick(*sa, ok, &spi, &transform, &attrs, &id)) {
        notify_clear(ci, 0, 14);
        return;
      }
      auto p1 = std::make_unique<P1>();
      p1->ci = ci;
      p1->cr = (uint64_t{random32()} << 32) | random32();
      p1->sai_b = *sa;
      p1->auth = want_auth;
      p1->stage = 1;
      Chain c;
      c.add(1, sa_reply(1, Bytes(), transform));
      c.add(13, digest(crypto::HashKind::Md5, Bytes{'R', 'F', 'C', ' ', '3', '9', '4', '7'}));   // (RFC 3947 4: MD5 of "RFC 3947")
      c.add(13, from_hex("afcad71368a1f1c96b8696fc77570100"));   // (RFC 3706 9)
      const Bytes body = c.bytes();
      Bytes out = header(ci, p1->cr, c.first(), 2, 0, 0, static_cast<uint32_t>(28 + body.size()));
      append(out, body);
      p1->last_in = m;
      p1->last_out = out;
      send(out);
      p1s_.push_back(std::move(p1));
      return;
    }
    for (auto& p : p1s_)
      if (p->server_started && p->stage == 101 && p->ci == ci && !p->deleted) {
        if (m[19] & 1) return;
        p->cr = cr;
        server_main2(*p, m);
        return;
      }
    P1* p1 = find_p1(ci, cr);
    if (!p1) return;
    if (m == p1->last_in) {
      send(p1->last_out);
      return;
    }
    if (p1->server_started) {
      server_main_reply(*p1, m);
      return;
    }
    if (p1->stage == 1 && !(m[19] & 1)) {
      std::vector<std::pair<uint8_t, Bytes>> p;
      if (!parse_payloads(m[16], m.data() + 28, m.size() - 28, &p, true)) return;
      const Bytes* ke = find(p, 4);
      const Bytes* ni = find(p, 10);
      if (!ke || !ni) return;
      p1->gxi = *ke;
      p1->ni = *ni;
      assert(p1->dh.generate(14, random_));
      p1->gxr = p1->dh.pub;
      p1->shared = p1->dh.shared(p1->gxi);
      if (p1->shared.empty()) return;
      p1->nr.assign(32, 0);
      random_.fill(ByteView(p1->nr.data(), p1->nr.size()));
      const uint16_t from_port = on_natt_ ? client_natt_port_ : client_ike_port_;
      const Bytes* nd_local = find(p, 20, 1);   // (the first NAT-D is ours, the second the client's own address)
      client_nat = nd_local && *nd_local != nat_hash(*p1, client_, from_port);
      // Keys (RFC 2409 5).
      const Bytes nonces = cat({p1->ni, p1->nr});
      p1->skeyid = p1->auth == 1 ? prf(psk_bytes(), nonces) : prf(nonces, p1->shared);
      Bytes cookies;
      w64(cookies, p1->ci);
      w64(cookies, p1->cr);
      p1->d = prf(p1->skeyid, cat({p1->shared, cookies, Bytes{0}}));
      p1->a = prf(p1->skeyid, cat({p1->d, p1->shared, cookies, Bytes{1}}));
      p1->e = prf(p1->skeyid, cat({p1->a, p1->shared, cookies, Bytes{2}}));
      p1->iv = digest(kHash, cat({p1->gxi, p1->gxr}));
      p1->iv.resize(16);
      Chain c;
      c.add(4, p1->gxr);
      c.add(10, p1->nr);
      if (cfg_.cert_pem) c.add(7, Bytes{4});
      c.add(20, nat_hash(*p1, client_, from_port));
      c.add(20, nat_hash(*p1, IpAddress(bed_.lan.b.configuration().address), on_natt_ ? 4500 : 500));
      const Bytes body = c.bytes();
      Bytes out = header(ci, cr, c.first(), 2, 0, 0, static_cast<uint32_t>(28 + body.size()));
      append(out, body);
      p1->stage = 2;
      p1->last_in = m;
      p1->last_out = out;
      send(out);
      return;
    }
    if (p1->stage == 2 && (m[19] & 1)) {
      Bytes plain;
      Bytes iv = p1->iv;
      if (!open(*p1, m, &iv, &plain)) return;
      std::vector<std::pair<uint8_t, Bytes>> p;
      const Bytes* id = nullptr;
      const Bytes* proof = nullptr;
      if (parse_payloads(m[16], plain.data(), plain.size(), &p, true)) {
        id = find(p, 5);
        proof = find(p, p1->auth == 1 ? 8 : 9);
      }
      Bytes hash_i;
      if (id) hash_i = prf(p1->skeyid, cat({p1->gxi, p1->gxr, Bytes(m.begin(), m.begin() + 16), p1->sai_b, *id}));
      bool ok = id && proof;
      if (ok && p1->auth == 1) ok = *proof == hash_i;
      if (ok && p1->auth == 3) {
        const Bytes* cert = find(p, 6);
        ok = cert && cert->size() > 1 && verify_client(Bytes(cert->begin() + 1, cert->end()), hash_i, *proof);
        client_signed = ok;
      }
      if (!ok) {
        ++auth_failures;
        notify_clear(ci, cr, 24);
        p1->deleted = true;
        return;
      }
      p1->iv = iv;
      // MM6.
      const Bytes idr = server_id(*p1);
      const Bytes hash_r = prf(p1->skeyid, cat({p1->gxr, p1->gxi, Bytes(m.begin() + 8, m.begin() + 16), Bytes(m.begin(), m.begin() + 8), p1->sai_b, idr}));
      Chain c;
      c.add(5, idr);
      add_server_proof(*p1, hash_r, c);
      const Bytes out = seal(*p1, 2, 0, c.first(), c.bytes(), &p1->iv);
      p1->last_block = p1->iv;
      p1->stage = 3;
      p1->last_in = m;
      p1->last_out = out;
      ++main_modes;
      send(out);
    }
  }
  bool verify_client(const Bytes& der, const Bytes& hash, const Bytes& sig) {
    crypto::Certificate leaf;
    if (crypto::parse_certificate(view(der), &leaf) != crypto::CertStatus::Ok || leaf.key_type != crypto::KeyType::Rsa) return false;
    if (cfg_.client_ca_pem) {
      network::vpn::ipsec::CertificateSet ca(bed_.lan.alloc);
      crypto::Certificate issuer;
      if (!ca.add_pem(StringView(cfg_.client_ca_pem)) || crypto::parse_certificate(ca.at(0), &issuer) != crypto::CertStatus::Ok) return false;
      if (leaf.issuer.size() != issuer.subject.size() || std::memcmp(leaf.issuer.data(), issuer.subject.data(), leaf.issuer.size()) != 0) return false;
    }
    // RFC 2409 5.1: a PKCS #1 signature of the bare hash, without a DigestInfo.
    return crypto::rsa_verify_ex(crypto::RsaPadding::Pkcs1V15, crypto::RsaDigest::None, kHash, 0, leaf.rsa_modulus, leaf.rsa_exponent, view(hash), view(sig));
  }

  // ---- Main Mode started by this server
  // MM2 from the client: its SA (the transform as offered) and vendor IDs. Answered with MM3: KE, Ni, NAT-D.
  void server_main2(P1& p1, const Bytes& m) {
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(m[16], m.data() + 28, m.size() - 28, &p, true)) return;
    const Bytes* sa = find(p, 1);
    Bytes spi, transform;
    Attrs attrs;
    uint8_t id = 0;
    auto ok = [&](uint8_t, const Attrs& a) { return a.get(1) == 7 && a.get(14) == 256 && a.get(2) == 4 && a.get(4) == 14 && a.get(3) == p1.auth; };
    if (!sa || !pick(*sa, ok, &spi, &transform, &attrs, &id)) return;
    client_natt_vid = false;
    for (const auto& item : p)
      if (item.first == 13 && item.second == digest(crypto::HashKind::Md5, Bytes{'R', 'F', 'C', ' ', '3', '9', '4', '7'})) client_natt_vid = true;
    assert(p1.dh.generate(14, random_));
    p1.gxi = p1.dh.pub;
    p1.ni.assign(32, 0);
    random_.fill(ByteView(p1.ni.data(), p1.ni.size()));
    const uint16_t to_port = on_natt_ ? client_natt_port_ : client_ike_port_;
    Chain c;
    c.add(4, p1.gxi);
    c.add(10, p1.ni);
    if (cfg_.cert_pem) c.add(7, Bytes{4});
    c.add(20, nat_hash(p1, client_, to_port));
    c.add(20, nat_hash(p1, IpAddress(bed_.lan.b.configuration().address), on_natt_ ? 4500 : 500));
    const Bytes body = c.bytes();
    Bytes out = header(p1.ci, p1.cr, c.first(), 2, 0, 0, static_cast<uint32_t>(28 + body.size()));
    append(out, body);
    p1.stage = 102;
    p1.last_in = m;
    p1.last_out = out;
    send(out);
  }
  // MM4 (KE, Nr, NAT-D), answered with MM5 (IDii, HASH_I or CERT and SIG_I); then MM6 (IDir, HASH_R or CERT and SIG_R).
  void server_main_reply(P1& p1, const Bytes& m) {
    if (p1.stage == 102 && !(m[19] & 1)) {
      std::vector<std::pair<uint8_t, Bytes>> p;
      if (!parse_payloads(m[16], m.data() + 28, m.size() - 28, &p, true)) return;
      const Bytes* ke = find(p, 4);
      const Bytes* nr = find(p, 10);
      if (!ke || !nr) return;
      p1.gxr = *ke;
      p1.nr = *nr;
      p1.shared = p1.dh.shared(p1.gxr);
      if (p1.shared.empty()) return;
      responder_nat_d_seen = find(p, 20, 1) != nullptr;
      const Bytes nonces = cat({p1.ni, p1.nr});
      p1.skeyid = p1.auth == 1 ? prf(psk_bytes(), nonces) : prf(nonces, p1.shared);
      Bytes cookies;
      w64(cookies, p1.ci);
      w64(cookies, p1.cr);
      p1.d = prf(p1.skeyid, cat({p1.shared, cookies, Bytes{0}}));
      p1.a = prf(p1.skeyid, cat({p1.d, p1.shared, cookies, Bytes{1}}));
      p1.e = prf(p1.skeyid, cat({p1.a, p1.shared, cookies, Bytes{2}}));
      p1.iv = digest(kHash, cat({p1.gxi, p1.gxr}));
      p1.iv.resize(16);
      const Bytes idi = server_id(p1);
      const Bytes hash_i = prf(p1.skeyid, cat({p1.gxi, p1.gxr, cookies, p1.sai_b, idi}));
      Chain c;
      c.add(5, idi);
      add_server_proof(p1, hash_i, c);
      p1.last_in = m;
      p1.last_out = seal(p1, 2, 0, c.first(), c.bytes(), &p1.iv);
      p1.stage = 103;
      send(p1.last_out);
      return;
    }
    if (p1.stage != 103 || !(m[19] & 1)) return;
    Bytes plain, iv = p1.iv;
    if (!open(p1, m, &iv, &plain)) return;
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(m[16], plain.data(), plain.size(), &p, true)) return;
    const Bytes* id = find(p, 5);
    const Bytes* proof = find(p, p1.auth == 1 ? 8 : 9);
    if (!id || !proof) return;
    Bytes rcookies;
    w64(rcookies, p1.cr);
    w64(rcookies, p1.ci);
    const Bytes hash_r = prf(p1.skeyid, cat({p1.gxr, p1.gxi, rcookies, p1.sai_b, *id}));
    bool ok = p1.auth == 1 ? *proof == hash_r : false;
    if (p1.auth == 3) {
      const Bytes* cert = find(p, 6);
      ok = cert && cert->size() > 1 && verify_client(Bytes(cert->begin() + 1, cert->end()), hash_r, *proof);
    }
    if (!ok) {
      ++auth_failures;
      return;
    }
    p1.iv = iv;
    p1.last_block = iv;   // (MM6's last block: the client sent the last Main Mode message)
    p1.last_in = m;
    p1.stage = 3;
    ++server_main_modes;
    // The old IKE SA goes: deleted under itself (as most servers do), or under the new one naming its cookies.
    for (auto& old : p1s_) {
      if (old.get() == &p1 || old->stage != 3 || old->deleted || !delete_old_isakmp) continue;
      Bytes d{0, 0, 0, 1, 1, 16, 0, 1};
      w64(d, old->ci);
      w64(d, old->cr);
      send_informational(delete_old_on_new ? p1 : *old, 12, d);
      old->deleted = true;
    }
  }
  Bytes server_id(const P1& p1) const {
    if (p1.auth == 1) {
      Bytes id{1, 0, 0, 0};
      const Ipv4Address self = bed_.lan.b.configuration().address;
      id.insert(id.end(), self.octets, self.octets + 4);
      return id;
    }
    crypto::Certificate leaf;
    assert(crypto::parse_certificate(certs_->at(0), &leaf) == crypto::CertStatus::Ok);
    Bytes id{9, 0, 0, 0};
    append(id, leaf.subject);
    return id;
  }
  void add_server_proof(const P1& p1, const Bytes& hash, Chain& c) {
    if (p1.auth == 1) {
      c.add(8, hash);
      return;
    }
    c.add(6, cat({Bytes{4}, bytes(certs_->at(0))}));
    ByteBuffer sig(bed_.lan.alloc);
    assert(key_->sign_raw(view(hash), random_, &sig));
    c.add(9, bytes(sig.view()));
  }

  // ---- Quick Mode
  void quick_mode(const Bytes& m) {
    P1* p1 = find_p1(r64(m.data()), r64(m.data() + 8));
    if (!p1 || p1->stage != 3 || !(m[19] & 1)) return;
    const uint32_t mid = r32(m.data() + 20);
    auto it = qms_.find(mid);
    if (it != qms_.end()) {
      Qm& q = it->second;
      if (m == q.last_in) {
        if (!q.done) send(q.last_out);
        return;
      }
      if (q.done) return;
      if (q.server_started) {
        server_quick_reply(q, m);
        return;
      }
      // QM3: HASH(3) = prf(SKEYID_a, 0 | M-ID | Ni_b | Nr_b).
      Bytes plain;
      if (!open(*q.p1, m, &q.iv, &plain)) return;
      std::vector<std::pair<uint8_t, Bytes>> p;
      if (!parse_payloads(m[16], plain.data(), plain.size(), &p, true) || p.empty() || p[0].first != 8) return;
      Bytes in{0};
      w32(in, mid);
      if (p[0].second != prf(q.p1->a, cat({in, q.ni, q.nr}))) return;
      install(q);
      q.done = true;
      q.last_in = m;
      return;
    }
    Qm q;
    q.mid = mid;
    q.p1 = p1;
    q.iv = phase2_iv(*p1, mid);
    Bytes plain;
    if (!open(*p1, m, &q.iv, &plain)) return;
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(m[16], plain.data(), plain.size(), &p, true) || p.empty() || p[0].first != 8) return;
    const size_t end = chain_end(m[16], plain);
    const size_t rest_at = 4 + p[0].second.size();
    Bytes hin;
    w32(hin, mid);
    append(hin, Bytes(plain.begin() + rest_at, plain.begin() + end));
    if (p[0].second != prf(p1->a, hin)) return;
    const Bytes* sa = find(p, 1);
    const Bytes* ni = find(p, 10);
    const Bytes* ke = find(p, 4);
    if (!sa || !ni) return;
    Bytes spi, transform;
    Attrs attrs;
    uint8_t id = 0;
    const bool gcm = cfg_.esp_transform != 12;
    auto ok = [&](uint8_t transform_id, const Attrs& a) {
      const uint32_t mode = a.get(4);
      // (RFC 4106 8.1: AES-GCM has a key length and no Authentication Algorithm.)
      const bool integrity = gcm ? a.values.count(5) == 0 : a.get(5) == 2;
      return transform_id == cfg_.esp_transform && (a.get(6) == 128 || a.get(6) == 256) && integrity && (mode == 2 || mode == 4 || mode == 61444) &&
             (!ke || a.get(3) == 2 || a.get(3) == 14);   // (PFS: the group must be one the server does)
    };
    if (!pick(*sa, ok, &spi, &transform, &attrs, &id) || spi.size() != 4) return;
    transport_mode = true;
    nat_oa_seen = find(p, 21) != nullptr || find(p, 131) != nullptr;
    q.client_spi = r32(spi.data());
    q.server_spi = random32();
    q.key_bits = static_cast<uint16_t>(attrs.get(6));
    esp_key_bits = q.key_bits;
    esp_auth_attribute = attrs.values.count(5) != 0;
    q.ni = *ni;
    q.nr.assign(32, 0);
    random_.fill(ByteView(q.nr.data(), q.nr.size()));
    ServerDh dh;
    if (ke) {
      const uint16_t group = static_cast<uint16_t>(attrs.get(3));
      if (!dh.generate(group, random_)) return;
      q.shared = dh.shared(*ke);
    }
    Chain c;
    Bytes our_spi;
    w32(our_spi, q.server_spi);
    c.add(1, sa_reply(3, our_spi, transform));
    c.add(10, q.nr);
    if (ke) c.add(4, dh.pub);
    for (const auto& item : p)
      if (item.first == 5) c.add(5, item.second);
    const Bytes rest = c.bytes();
    Bytes h2in;
    w32(h2in, mid);
    append(h2in, q.ni);
    append(h2in, rest);
    Chain full;
    full.add(8, prf(p1->a, h2in));
    Bytes chain = full.bytes();
    chain[0] = c.first();
    append(chain, rest);
    q.last_in = m;
    q.last_out = seal(*p1, 32, mid, 8, chain, &q.iv);
    send(q.last_out);
    qms_[mid] = q;
  }
  Bytes keymat(const Qm& q, uint32_t spi, size_t n) const {
    Bytes seed = q.shared;
    seed.push_back(3);
    w32(seed, spi);
    append(seed, q.ni);
    append(seed, q.nr);
    Bytes out, k;
    while (out.size() < n) {
      k = prf(q.p1->d, cat({k, seed}));
      append(out, k);
    }
    out.resize(n);
    return out;
  }
  void install(const Qm& q) {
    const bool gcm = cfg_.esp_transform != 12;
    // (KEYMAT: the AES key and HMAC-SHA1 key; for AES-GCM the key and its 4-byte salt, RFC 4106 8.1.)
    const size_t ek = q.key_bits / 8 + (gcm ? 4 : 0), ak = gcm ? 0 : 20;
    auto child = std::make_unique<Child>();
    for (ServerEsp* e : {&child->in, &child->out}) {
      e->enc = cfg_.esp_transform;
      e->integ = gcm ? 0 : 2;
    }
    const Bytes in = keymat(q, q.server_spi, ek + ak), out = keymat(q, q.client_spi, ek + ak);
    child->in.spi = q.server_spi;
    child->in.ekey.assign(in.begin(), in.begin() + ek);
    child->in.akey.assign(in.begin() + ek, in.end());
    child->out.spi = q.client_spi;
    child->out.ekey.assign(out.begin(), out.begin() + ek);
    child->out.akey.assign(out.begin() + ek, out.end());
    children_.push_back(std::move(child));
    ++quick_modes;
  }

  // QR1 from the client to a Quick Mode this server started: HASH(2), SA (the chosen transform, the client's SPI), Nr, the IDs. Answered
  // with QM3, HASH(3); the new SA then carries the echoes, and the one it replaces is deleted.
  void server_quick_reply(Qm& q, const Bytes& m) {
    Bytes plain;
    if (!open(*q.p1, m, &q.iv, &plain)) return;
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(m[16], plain.data(), plain.size(), &p, true) || p.empty() || p[0].first != 8) return;
    const size_t end = chain_end(m[16], plain);
    Bytes h2in;
    w32(h2in, q.mid);
    append(h2in, q.ni);
    append(h2in, Bytes(plain.begin() + 4 + p[0].second.size(), plain.begin() + end));
    if (p[0].second != prf(q.p1->a, h2in)) return;
    const Bytes* sa = find(p, 1);
    const Bytes* nr = find(p, 10);
    Bytes spi, transform;
    Attrs attrs;
    uint8_t id = 0;
    auto ok = [&](uint8_t transform_id, const Attrs& a) { return transform_id == cfg_.esp_transform && a.get(6) == 256; };
    if (!sa || !nr || !pick(*sa, ok, &spi, &transform, &attrs, &id) || spi.size() != 4) return;
    q.client_spi = r32(spi.data());
    q.nr = *nr;
    Bytes h3in{0};
    w32(h3in, q.mid);
    Chain h;
    h.add(8, prf(q.p1->a, cat({h3in, q.ni, q.nr})));
    q.last_in = m;
    send(seal(*q.p1, 32, q.mid, 8, h.bytes(), &q.iv));
    const uint32_t old_in = children_.empty() ? 0 : children_.back()->in.spi;
    install(q);
    q.done = true;
    ++server_quick_modes;
    esp_key_bits = q.key_bits;
    if (delete_old_child && old_in) {
      Bytes d{0, 0, 0, 1, 3, 4, 0, 1};
      w32(d, old_in);
      send_informational(*q.p1, 12, d);
      for (size_t k = 0; k < children_.size(); ++k)
        if (children_[k]->in.spi == old_in) {
          children_.erase(children_.begin() + k);
          break;
        }
    }
  }

  // ---- informational
  void informational(const Bytes& m) {
    if (!(m[19] & 1)) return;
    P1* p1 = find_p1(r64(m.data()), r64(m.data() + 8));
    if (!p1 || p1->stage != 3) return;
    const uint32_t mid = r32(m.data() + 20);
    Bytes iv = phase2_iv(*p1, mid), plain;
    if (!open(*p1, m, &iv, &plain)) return;
    std::vector<std::pair<uint8_t, Bytes>> p;
    if (!parse_payloads(m[16], plain.data(), plain.size(), &p, true) || p.size() < 2 || p[0].first != 8) return;
    const size_t end = chain_end(m[16], plain);
    Bytes hin;
    w32(hin, mid);
    append(hin, Bytes(plain.begin() + 4 + p[0].second.size(), plain.begin() + end));
    if (p[0].second != prf(p1->a, hin)) return;
    for (size_t i = 1; i < p.size(); ++i) {
      const Bytes& b = p[i].second;
      if (p[i].first == 11 && b.size() >= 8 + 16 + 4 && r16(&b[6]) == 36136) {
        ++dpd_answered;
        Bytes n(b.begin(), b.begin() + 8 + 16);
        n[6] = 0x8d;
        n[7] = 0x29;   // R-U-THERE-ACK (36137)
        append(n, Bytes(b.begin() + 24, b.begin() + 28));
        send_informational(*p1, 11, n);
      } else if (p[i].first == 12 && b.size() >= 8) {
        ++deletes;
        if (b[4] == 1) {
          p1->deleted = true;
        } else if (b[4] == 3 && b.size() >= 12) {
          const uint32_t spi = r32(&b[8]);
          for (size_t k = 0; k < children_.size(); ++k)
            if (children_[k]->out.spi == spi || children_[k]->in.spi == spi) {
              children_.erase(children_.begin() + k);
              break;
            }
        }
      }
    }
  }
  void send_informational(P1& p1, uint8_t type, const Bytes& body) {
    const uint32_t mid = random32();
    Chain c;
    c.add(type, body);
    const Bytes rest = c.bytes();
    Bytes hin;
    w32(hin, mid);
    append(hin, rest);
    Chain h;
    h.add(8, prf(p1.a, hin));
    Bytes chain = h.bytes();
    chain[0] = type;
    append(chain, rest);
    Bytes iv = phase2_iv(p1, mid);
    send(seal(p1, 5, mid, 8, chain, &iv));
  }

  void handle(const Bytes& m) {
    if (m.size() < 28 || m[17] != 0x10 || r32(m.data() + 24) != m.size()) return;
    switch (m[18]) {
      case 2: main_mode(m); break;
      case 32: quick_mode(m); break;
      case 5: informational(m); break;
      default: break;
    }
  }
  void handle_esp(const Bytes& packet) {
    if (packet.size() < 8) return;
    const uint32_t spi = r32(packet.data());
    for (auto& c : children_) {
      if (c->in.spi != spi) continue;
      Bytes payload;
      uint8_t next = 0;
      if (!c->in.open(packet, &payload, &next) || next != 17 || payload.size() < 8) return;
      if (r16(&payload[2]) != 1701 || r16(&payload[4]) != payload.size()) return;
      ++datagrams_in;
      // The echo: from port 1701 to 1701, with the newest SA (checksum 0: RFC 3948 3.1.2 lets the receiver ignore it in transport mode).
      Bytes udp;
      w16(udp, 1701);
      w16(udp, 1701);
      w16(udp, static_cast<uint32_t>(payload.size()));
      w16(udp, 0);
      udp.insert(udp.end(), payload.begin() + 8, payload.end());
      last_esp_out = children_.back()->out.seal(17, udp, random_);
      sockets_.send_esp(last_esp_out, client_, client_natt_port_, encapsulate_);
      return;
    }
  }
};

}  // namespace ipsectest

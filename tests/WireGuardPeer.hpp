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

// A WireGuard peer for tests: the server end of a WireGuard tunnel, written from the whitepaper (sections 5.4 and 6) independently of the
// client in src/Network/Vpn/WireGuard (it uses only the crypto primitives, which the tests check against published vectors). It answers
// handshake initiations (and can start one itself), sends cookie replies when told it is under load, keeps the three keypairs, checks
// counters with a window of its own, and moves inner packets. Used by tests/VpnWireGuardTest.cpp over VpnBed and by
// tests/WireGuardTestServer.cpp over real UDP sockets. Host code: std containers, no sockets of its own (send_udp does the sending).
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Blake2s.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/NetworkTypes.hpp"

namespace wgtest {

using Bytes = std::vector<uint8_t>;
using Key = std::array<uint8_t, 32>;

inline Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
inline Bytes bytes_of(const Key& k) { return Bytes(k.begin(), k.end()); }
inline Bytes text_of(const char* s) { return Bytes(s, s + strlen(s)); }
inline Bytes hash(const Bytes& data) {
  Bytes out(32);
  crypto::blake2s(32, ConstByteView(), ConstByteView(data.data(), data.size()), ByteView(out.data(), out.size()));
  return out;
}
inline Bytes mac(const Bytes& key, const Bytes& data) {
  Bytes out(16);
  crypto::blake2s(16, ConstByteView(key.data(), key.size()), ConstByteView(data.data(), data.size()), ByteView(out.data(), out.size()));
  return out;
}
inline Bytes hmac(const Bytes& key, const Bytes& data) {
  Bytes out(32);
  crypto::hmac_blake2s(ConstByteView(key.data(), key.size()), ConstByteView(data.data(), data.size()), ByteView(out.data(), out.size()));
  return out;
}
// KDF_n as the whitepaper writes it: tau0 = HMAC(key, input), tau1 = HMAC(tau0, 0x1), tau_i = HMAC(tau0, tau_{i-1} || i).
inline std::vector<Bytes> kdf(int n, const Bytes& key, const Bytes& input) {
  const Bytes t0 = hmac(key, input);
  std::vector<Bytes> out;
  Bytes prev;
  for (int i = 1; i <= n; ++i) {
    Bytes m = prev;
    m.push_back(static_cast<uint8_t>(i));
    prev = hmac(t0, m);
    out.push_back(prev);
  }
  return out;
}
inline Bytes dh(const Bytes& priv, const Bytes& pub) {
  Bytes out(32);
  if (!crypto::x25519_shared_secret(priv.data(), pub.data(), out.data())) return Bytes();
  return out;
}
inline Bytes pub_of(const Bytes& priv) {
  Bytes out(32);
  crypto::x25519_public_key(priv.data(), out.data());
  return out;
}
inline Bytes aead_nonce(uint64_t counter) {
  Bytes n(12, 0);
  for (int i = 0; i < 8; ++i) n[4 + i] = static_cast<uint8_t>(counter >> (8 * i));
  return n;
}
inline Bytes aead_seal(const Bytes& key, uint64_t counter, const Bytes& plain, const Bytes& ad) {
  crypto::ChaCha20Poly1305 a;
  a.set_key(ConstByteView(key.data(), key.size()));
  Bytes out = plain;
  out.resize(plain.size() + 16);
  a.seal(aead_nonce(counter).data(), ConstByteView(ad.data(), ad.size()), ByteView(out.data(), plain.size()), out.data() + plain.size());
  return out;
}
inline bool aead_open(const Bytes& key, uint64_t counter, const Bytes& sealed, const Bytes& ad, Bytes* plain) {
  if (sealed.size() < 16) return false;
  crypto::ChaCha20Poly1305 a;
  a.set_key(ConstByteView(key.data(), key.size()));
  Bytes p(sealed.begin(), sealed.end() - 16);
  if (!a.open(aead_nonce(counter).data(), ConstByteView(ad.data(), ad.size()), ByteView(p.data(), p.size()), sealed.data() + p.size())) return false;
  *plain = p;
  return true;
}
inline uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
inline uint64_t le64(const uint8_t* p) { return le32(p) | (uint64_t(le32(p + 4)) << 32); }
inline void put_le32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
inline void put_le64(Bytes& b, uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }

const char* const kConstruction = "Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s";
const char* const kIdentifier = "WireGuard v1 zx2c4 Jason@zx2c4.com";

struct Endpoint {
  network::IpAddress address;
  uint16_t port = 0;
  bool operator==(const Endpoint& o) const { return address == o.address && port == o.port; }
};

class Peer {
 public:
  // The sessions: one keypair. `initiator` says which side started its handshake.
  struct Session {
    Bytes send, receive;
    uint32_t local = 0, remote = 0;
    uint64_t send_counter = 0;
    uint64_t born_ms = 0;
    bool initiator = false;
    std::set<uint64_t> seen;   // (a window of its own: every counter seen, and the greatest)
    uint64_t greatest = 0;
    bool any = false;
  };

  // --- configuration
  Bytes private_key, public_key, client_public, psk = Bytes(32, 0);
  std::function<void(const Bytes& datagram, const Endpoint& to)> send_udp;
  std::function<void(const Bytes& packet)> deliver;   // inner packets from the client, whole (padding removed)
  std::function<void(const std::string&)> log;
  std::function<void(uint8_t*, size_t)> random;       // random bytes
  uint64_t now_ms = 0;
  uint64_t wall_seconds = 0;   // for initiations this peer makes
  bool under_load = false;     // answer initiations without a valid MAC2 with a cookie reply
  bool silent = false;         // drop everything (a dead server)
  bool check_timestamps = true;

  // --- what happened
  uint64_t initiations = 0, responses_sent = 0, cookies_sent = 0, mac2_valid = 0, data_packets = 0, keepalives = 0, rejected = 0,
           replays = 0, handshakes = 0, initiations_sent = 0;
  Endpoint client;   // where the client was last heard from
  std::unique_ptr<Session> previous, current, next;

  void configure(const Bytes& priv, const Bytes& client_pub, const Bytes* preshared = nullptr) {
    private_key = priv;
    public_key = pub_of(priv);
    client_public = client_pub;
    if (preshared) psk = *preshared;
    for (auto& b : cookie_secret_) b = 0;
    random(cookie_secret_, sizeof cookie_secret_);
  }

  // A datagram from the client's address.
  void receive(const uint8_t* data, size_t length, const Endpoint& from) {
    if (silent || length < 4 || data[1] || data[2] || data[3]) return;
    const Bytes msg(data, data + length);
    switch (data[0]) {
      case 1: if (length == 148) on_initiation(msg, from); break;
      case 2: if (length == 92) on_response(msg, from); break;
      case 4: if (length >= 32) on_data(msg, from); break;
      default: ++rejected;
    }
  }

  // Sends an inner packet to the client over the current session (padded to 16). False without one.
  bool send_inner(const uint8_t* packet, size_t length, uint64_t mtu = 1420) {
    Session* s = current.get();
    if (!s || now_ms - s->born_ms >= 180000) return false;
    Bytes plain(packet, packet + length);
    size_t padded = (length + 15) / 16 * 16;
    if (padded > mtu) padded = length > mtu ? length : mtu;
    plain.resize(padded, 0);
    Bytes m = {4, 0, 0, 0};
    put_le32(m, s->remote);
    put_le64(m, s->send_counter);
    const Bytes sealed = aead_seal(s->send, s->send_counter, plain, Bytes());
    ++s->send_counter;
    m.insert(m.end(), sealed.begin(), sealed.end());
    send_udp(m, client);
    last_message_ = m;
    return true;
  }
  bool send_keepalive() { return send_inner(nullptr, 0); }

  // Starts a handshake from this side (the server initiating, as a WireGuard peer may).
  void initiate() {
    hs_ = Handshake();
    hs_.e_priv = Bytes(32);
    random(hs_.e_priv.data(), 32);
    const Bytes e_pub = pub_of(hs_.e_priv);
    uint8_t idx[4];
    random(idx, 4);
    hs_.local = le32(idx);
    Bytes c = hash(text_of(kConstruction));
    Bytes h = hash(cat({c, text_of(kIdentifier)}));
    h = hash(cat({h, client_public}));
    c = kdf(1, c, e_pub)[0];
    h = hash(cat({h, e_pub}));
    auto k = kdf(2, c, dh(hs_.e_priv, client_public));
    c = k[0];
    const Bytes st = aead_seal(k[1], 0, public_key, h);
    h = hash(cat({h, st}));
    k = kdf(2, c, dh(private_key, client_public));
    c = k[0];
    Bytes ts;
    const uint64_t tai = 0x400000000000000Aull + wall_seconds;
    for (int i = 7; i >= 0; --i) ts.push_back(static_cast<uint8_t>(tai >> (8 * i)));
    const uint32_t ns = static_cast<uint32_t>(++timestamp_ns_);
    for (int i = 3; i >= 0; --i) ts.push_back(static_cast<uint8_t>(ns >> (8 * i)));
    const Bytes sealed_ts = aead_seal(k[1], 0, ts, h);
    h = hash(cat({h, sealed_ts}));
    Bytes m = {1, 0, 0, 0};
    put_le32(m, hs_.local);
    m = cat({m, e_pub, st, sealed_ts});
    m = cat({m, mac(hash(cat({text_of("mac1----"), client_public})), m)});
    m.resize(m.size() + 16, 0);
    hs_.c = c;
    hs_.h = h;
    hs_.state = Handshake::Sent;
    ++initiations_sent;
    last_initiation_ = m;
    send_udp(m, client);
  }
  // The last initiation this peer sent (to replay it).
  Bytes last_initiation() const { return last_initiation_; }

  // The last data message sent (to replay it at the client).
  Bytes last_message() const { return last_message_; }

 private:
  struct Handshake {
    enum State { None, Sent } state = None;
    Bytes c, h, e_priv;
    uint32_t local = 0;
  };

  void say(const std::string& s) {
    if (log) log(s);
  }

  Bytes cookie_for(const Endpoint& from) {
    Bytes who;
    if (from.address.v6) who.insert(who.end(), from.address.ipv6.bytes, from.address.ipv6.bytes + 16);
    else who.insert(who.end(), from.address.ipv4.octets, from.address.ipv4.octets + 4);
    who.push_back(static_cast<uint8_t>(from.port >> 8));
    who.push_back(static_cast<uint8_t>(from.port));
    return mac(Bytes(cookie_secret_, cookie_secret_ + 32), who);
  }

  void on_initiation(const Bytes& m, const Endpoint& from) {
    ++initiations;
    // MAC1 under our key; under load, MAC2 under the cookie for this address.
    const Bytes body(m.begin(), m.begin() + 116);
    if (mac(hash(cat({text_of("mac1----"), public_key})), body) != Bytes(m.begin() + 116, m.begin() + 132)) {
      ++rejected;
      return;
    }
    if (under_load) {
      const Bytes beta(m.begin(), m.begin() + 132);
      if (mac(cookie_for(from), beta) != Bytes(m.begin() + 132, m.end())) {
        Bytes nonce(24);
        random(nonce.data(), 24);
        crypto::XChaCha20Poly1305 x;
        const Bytes key = hash(cat({text_of("cookie--"), public_key}));
        x.set_key(ConstByteView(key.data(), 32));
        Bytes sealed = cookie_for(from);
        sealed.resize(32);
        const Bytes mac1(m.begin() + 116, m.begin() + 132);
        x.seal(nonce.data(), ConstByteView(mac1.data(), 16), ByteView(sealed.data(), 16), sealed.data() + 16);
        Bytes reply = {3, 0, 0, 0};
        reply.insert(reply.end(), m.begin() + 4, m.begin() + 8);
        reply = cat({reply, nonce, sealed});
        ++cookies_sent;
        send_udp(reply, from);
        return;
      }
      ++mac2_valid;
    }
    const Bytes e_pub(m.begin() + 8, m.begin() + 40);
    Bytes c = hash(text_of(kConstruction));
    Bytes h = hash(cat({c, text_of(kIdentifier)}));
    h = hash(cat({h, public_key}));
    c = kdf(1, c, e_pub)[0];
    h = hash(cat({h, e_pub}));
    auto k = kdf(2, c, dh(private_key, e_pub));
    c = k[0];
    const Bytes st(m.begin() + 40, m.begin() + 88);
    Bytes s_pub;
    if (!aead_open(k[1], 0, st, h, &s_pub) || s_pub != client_public) {
      ++rejected;
      say("initiation from an unknown key");
      return;
    }
    h = hash(cat({h, st}));
    k = kdf(2, c, dh(private_key, client_public));
    c = k[0];
    const Bytes sealed_ts(m.begin() + 88, m.begin() + 116);
    Bytes ts;
    if (!aead_open(k[1], 0, sealed_ts, h, &ts)) {
      ++rejected;
      return;
    }
    h = hash(cat({h, sealed_ts}));
    if (check_timestamps && !last_timestamp_.empty() && ts <= last_timestamp_) {
      ++replays;
      say("replayed initiation");
      return;
    }
    last_timestamp_ = ts;
    client = from;
    // The response.
    Bytes e_priv(32);
    random(e_priv.data(), 32);
    const Bytes er_pub = pub_of(e_priv);
    uint8_t idx[4];
    random(idx, 4);
    const uint32_t local = le32(idx), remote = le32(m.data() + 4);
    c = kdf(1, c, er_pub)[0];
    h = hash(cat({h, er_pub}));
    c = kdf(1, c, dh(e_priv, e_pub))[0];
    c = kdf(1, c, dh(e_priv, client_public))[0];
    k = kdf(3, c, psk);
    c = k[0];
    h = hash(cat({h, k[1]}));
    const Bytes empty = aead_seal(k[2], 0, Bytes(), h);
    h = hash(cat({h, empty}));
    Bytes r = {2, 0, 0, 0};
    put_le32(r, local);
    put_le32(r, remote);
    r = cat({r, er_pub, empty});
    r = cat({r, mac(hash(cat({text_of("mac1----"), client_public})), r)});
    r.resize(r.size() + 16, 0);
    const auto t = kdf(2, c, Bytes());
    auto s = std::make_unique<Session>();
    s->receive = t[0];
    s->send = t[1];
    s->local = local;
    s->remote = remote;
    s->born_ms = now_ms;
    s->initiator = false;
    next = std::move(s);
    previous.reset();
    ++responses_sent;
    send_udp(r, from);
  }

  void on_response(const Bytes& m, const Endpoint& from) {
    if (hs_.state != Handshake::Sent || le32(m.data() + 8) != hs_.local) return;
    if (mac(hash(cat({text_of("mac1----"), public_key})), Bytes(m.begin(), m.begin() + 60)) != Bytes(m.begin() + 60, m.begin() + 76)) return;
    const Bytes er(m.begin() + 12, m.begin() + 44);
    Bytes c = kdf(1, hs_.c, er)[0];
    Bytes h = hash(cat({hs_.h, er}));
    c = kdf(1, c, dh(hs_.e_priv, er))[0];
    c = kdf(1, c, dh(private_key, er))[0];
    auto k = kdf(3, c, psk);
    c = k[0];
    h = hash(cat({h, k[1]}));
    Bytes nothing;
    if (!aead_open(k[2], 0, Bytes(m.begin() + 44, m.begin() + 60), h, &nothing)) {
      ++rejected;
      return;
    }
    const auto t = kdf(2, c, Bytes());
    auto s = std::make_unique<Session>();
    s->send = t[0];
    s->receive = t[1];
    s->local = hs_.local;
    s->remote = le32(m.data() + 4);
    s->born_ms = now_ms;
    s->initiator = true;
    previous = std::move(current);
    current = std::move(s);
    hs_ = Handshake();
    client = from;
    ++handshakes;
    send_keepalive();
  }

  void on_data(const Bytes& m, const Endpoint& from) {
    const uint32_t receiver = le32(m.data() + 4);
    Session* s = nullptr;
    for (Session* x : {current.get(), previous.get(), next.get()})
      if (x && x->local == receiver) s = x;
    if (!s || now_ms - s->born_ms >= 180000) {
      ++rejected;
      return;
    }
    const uint64_t counter = le64(m.data() + 8);
    Bytes plain;
    if (!aead_open(s->receive, counter, Bytes(m.begin() + 16, m.end()), Bytes(), &plain)) {
      ++rejected;
      return;
    }
    if (s->seen.count(counter) || (s->any && counter + 8000 < s->greatest)) {
      ++replays;
      return;
    }
    s->seen.insert(counter);
    if (!s->any || counter > s->greatest) s->greatest = counter;
    s->any = true;
    client = from;
    if (s == next.get()) {
      previous = std::move(current);
      current = std::move(next);
      ++handshakes;
    }
    if (plain.empty()) {
      ++keepalives;
      return;
    }
    size_t length = 0;
    if ((plain[0] >> 4) == 4 && plain.size() >= 20) length = (plain[2] << 8) | plain[3];
    else if ((plain[0] >> 4) == 6 && plain.size() >= 40) length = 40 + ((plain[4] << 8) | plain[5]);
    if (length == 0 || length > plain.size()) {
      ++rejected;
      return;
    }
    if (plain.size() % 16 != 0 && plain.size() != 1420) say("a data message not padded to 16 bytes");
    ++data_packets;
    plain.resize(length);
    if (deliver) deliver(plain);
  }

  Handshake hs_;
  Bytes last_timestamp_;
  uint8_t cookie_secret_[32] = {};
  uint64_t timestamp_ns_ = 0;
  Bytes last_message_, last_initiation_;
};

}  // namespace wgtest

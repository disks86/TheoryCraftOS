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

// The pieces the test IPsec servers (Ikev2TestServer.hpp, Ikev1TestServer.hpp) share: byte helpers, the RFC 3526 group, the server's
// sockets on lan.b (UDP 500 and 4500 with the RFC 3948 marker, and IP protocol 50), and ESP written from RFC 4303 / 4106 / 7634 / 3602 /
// 4868 directly on the crypto primitives. Nothing here comes from the client's IPsec code: the servers check the client against the
// RFCs, not against itself.
#pragma once
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Crypto/X448.hpp"
#include "VpnHarness.hpp"

namespace ipsectest {

using Bytes = std::vector<uint8_t>;

inline void w16(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v >> 8));
  b.push_back(static_cast<uint8_t>(v));
}
inline void w32(Bytes& b, uint32_t v) {
  w16(b, v >> 16);
  w16(b, v);
}
inline void w64(Bytes& b, uint64_t v) {
  w32(b, static_cast<uint32_t>(v >> 32));
  w32(b, static_cast<uint32_t>(v));
}
inline uint32_t r16(const uint8_t* p) { return (uint32_t{p[0]} << 8) | p[1]; }
inline uint32_t r32(const uint8_t* p) { return (r16(p) << 16) | r16(p + 2); }
inline uint64_t r64(const uint8_t* p) { return (uint64_t{r32(p)} << 32) | r32(p + 4); }
inline void append(Bytes& b, ConstByteView v) { b.insert(b.end(), v.begin(), v.end()); }
inline void append(Bytes& b, const Bytes& v) { b.insert(b.end(), v.begin(), v.end()); }
inline ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
inline Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& p : parts) append(out, p);
  return out;
}
inline Bytes bytes(ConstByteView v) { return Bytes(v.begin(), v.end()); }
inline Bytes from_hex(const char* hex) {
  Bytes out;
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (const char* p = hex; p[0] && p[1]; p += 2) out.push_back(static_cast<uint8_t>(nib(p[0]) << 4 | nib(p[1])));
  return out;
}
inline std::string to_hex(ConstByteView v) {
  static const char k[] = "0123456789abcdef";
  std::string s;
  for (uint8_t b : v) {
    s += k[b >> 4];
    s += k[b & 15];
  }
  return s;
}

inline Bytes hmac(crypto::HashKind h, const Bytes& key, const Bytes& data) {
  Bytes out(crypto::hash_size(h));
  crypto::hmac(h, view(key), view(data), out.data());
  return out;
}
inline Bytes digest(crypto::HashKind h, const Bytes& data) {
  Bytes out(crypto::hash_size(h));
  crypto::hash(h, view(data), out.data());
  return out;
}
// IKEv2's prf+ (RFC 7296 2.13) with HMAC.
inline Bytes prf_plus(crypto::HashKind h, const Bytes& key, const Bytes& seed, size_t n) {
  Bytes out, t;
  for (uint8_t i = 1; out.size() < n; ++i) {
    Bytes in = t;
    append(in, seed);
    in.push_back(i);
    t = hmac(h, key, in);
    append(out, t);
  }
  out.resize(n);
  return out;
}

// ---- Diffie-Hellman, from the RFCs' definitions
inline const Bytes& modp2048_prime() {
  // RFC 3526 section 3.
  static const Bytes p = from_hex(
      "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
      "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7EDEE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
      "98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
      "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA956AE515D2261898FA051015728E5A8AACAA68FFFFFFFFFFFFFFFF");
  return p;
}
inline const Bytes& modp1024_prime() {
  // RFC 2409 section 6.2.
  static const Bytes p = from_hex(
      "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
      "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7EDEE386BFB5A899FA5AE9F24117C4B1FE649286651ECE65381FFFFFFFFFFFFFFFF");
  return p;
}
inline Bytes modexp(const Bytes& prime, const Bytes& base, const Bytes& exponent) {
  crypto::MontRsa m;
  Bytes out(prime.size());
  crypto::MontRsa::Num b, bm, r, plain;
  if (!m.init(view(prime)) || !m.load(view(base), &b)) return Bytes();
  m.to_mont(b, &bm);
  m.pow_secret(bm, view(exponent), &r);
  m.from_mont(r, &plain);
  if (!m.store(plain, ByteView(out.data(), out.size()))) return Bytes();
  return out;
}

// One side's key for group 2, 14, 19, 31 or 32 (the KE payload's value: MODP big-endian; ECP x | y; X25519 and X448 u).
struct ServerDh {
  uint16_t group = 0;
  Bytes priv, pub;
  bool generate(uint16_t g, crypto::IRandom& random) {
    group = g;
    if (g == 14 || g == 2) {
      priv.assign(32, 0);
      random.fill(ByteView(priv.data(), priv.size()));
      priv[0] |= 0x40;
      pub = modexp(g == 14 ? modp2048_prime() : modp1024_prime(), Bytes{2}, priv);
      return !pub.empty();
    }
    if (g == 19 || g == 20) {
      const crypto::EcCurve c = g == 19 ? crypto::EcCurve::P256 : crypto::EcCurve::P384;
      const uint32_t n = crypto::ec_field_size(c);
      priv.assign(n, 0);
      uint8_t point[crypto::kMaxEcPoint];
      if (!crypto::ec_generate_private(c, random, priv.data()) || !crypto::ec_public_key(c, priv.data(), point)) return false;
      pub.assign(point + 1, point + 1 + 2 * n);
      return true;
    }
    if (g == 31) {
      priv.assign(32, 0);
      random.fill(ByteView(priv.data(), priv.size()));
      pub.assign(32, 0);
      crypto::x25519_public_key(priv.data(), pub.data());
      return true;
    }
    if (g == 32) {   // Curve448 (RFC 8031)
      priv.assign(56, 0);
      random.fill(ByteView(priv.data(), priv.size()));
      pub.assign(56, 0);
      crypto::x448_public_key(priv.data(), pub.data());
      return true;
    }
    return false;
  }
  Bytes shared(const Bytes& peer) const {
    if (group == 14 || group == 2) return modexp(group == 14 ? modp2048_prime() : modp1024_prime(), peer, priv);
    if (group == 19 || group == 20) {
      const crypto::EcCurve c = group == 19 ? crypto::EcCurve::P256 : crypto::EcCurve::P384;
      Bytes point{4};
      append(point, peer);
      Bytes out(crypto::ec_field_size(c));
      if (!crypto::ec_ecdh(c, priv.data(), view(point), out.data())) return Bytes();
      return out;
    }
    if (group == 31 && peer.size() == 32) {
      Bytes out(32);
      if (!crypto::x25519_shared_secret(priv.data(), peer.data(), out.data())) return Bytes();
      return out;
    }
    if (group == 32 && peer.size() == 56) {
      Bytes out(56);
      if (!crypto::x448_shared_secret(priv.data(), peer.data(), out.data())) return Bytes();
      return out;
    }
    return Bytes();
  }
};

// ---- ESP (RFC 4303) for one direction, tunnel or transport mode.
// enc: 20 AES-GCM-16 (key | 4-byte salt), 28 ChaCha20-Poly1305 (key | salt), 12 AES-CBC with integ 12 (HMAC-SHA-256-128) or 2
// (HMAC-SHA1-96), 3 3DES-CBC with the same.
struct ServerEsp {
  uint16_t enc = 20, integ = 0;
  uint32_t spi = 0;
  Bytes ekey, akey;
  uint32_t seq = 0, highest = 0;
  // (AES-GCM with an 8, 12 or 16-byte ICV: IDs 18, 19, 20; ChaCha20-Poly1305: 28.)
  bool gcm() const { return enc == 18 || enc == 19 || enc == 20; }
  bool aead() const { return gcm() || enc == 28; }
  uint32_t iv_bytes() const { return aead() ? 8 : enc == 3 ? 8 : 16; }
  uint32_t icv_bytes() const { return enc == 18 ? 8 : enc == 19 ? 12 : aead() ? 16 : integ == 12 ? 16 : 12; }
  crypto::HashKind hash() const { return integ == 12 ? crypto::HashKind::Sha256 : integ == 1 ? crypto::HashKind::Md5 : crypto::HashKind::Sha1; }   // (1: HMAC-MD5-96)
  void cbc(const uint8_t* iv, uint8_t* data, size_t n, bool decrypt) const {
    if (enc == 3) {
      crypto::TripleDes d;
      (void)d.set_key(view(ekey));
      uint8_t chain[8], block[8];
      std::memcpy(chain, iv, 8);
      for (size_t at = 0; at + 8 <= n; at += 8) {
        if (decrypt) {
          std::memcpy(block, data + at, 8);
          d.decrypt_block(block, data + at);
          for (int i = 0; i < 8; ++i) data[at + i] ^= chain[i];
          std::memcpy(chain, block, 8);
        } else {
          for (int i = 0; i < 8; ++i) data[at + i] ^= chain[i];
          d.encrypt_block(data + at, block);
          std::memcpy(data + at, block, 8);
          std::memcpy(chain, block, 8);
        }
      }
    } else {
      crypto::Aes a;
      a.set_key(view(ekey));
      a.cbc(iv, ByteView(data, n), decrypt);
    }
  }
  Bytes seal(uint8_t next, const Bytes& payload, crypto::IRandom& random) {
    Bytes out;
    w32(out, spi);
    w32(out, ++seq);
    const uint32_t align = aead() ? 4 : enc == 3 ? 8 : 16;
    Bytes body = payload;
    const uint32_t pad = static_cast<uint32_t>((align - (payload.size() + 2) % align) % align);
    for (uint32_t i = 1; i <= pad; ++i) body.push_back(static_cast<uint8_t>(i));
    body.push_back(static_cast<uint8_t>(pad));
    body.push_back(next);
    Bytes iv(iv_bytes());
    random.fill(ByteView(iv.data(), iv.size()));
    append(out, iv);
    if (aead()) {
      uint8_t nonce[12];
      std::memcpy(nonce, ekey.data() + ekey.size() - 4, 4);
      std::memcpy(nonce + 4, iv.data(), 8);
      uint8_t tag[16];
      const Bytes aad(out.begin(), out.begin() + 8);
      if (gcm()) {
        crypto::AesGcm g;
        g.set_key(ConstByteView(ekey.data(), ekey.size() - 4));
        g.seal(nonce, view(aad), ByteView(body.data(), body.size()), tag);
      } else {
        crypto::ChaCha20Poly1305 c;
        c.set_key(ConstByteView(ekey.data(), 32));
        c.seal(nonce, view(aad), ByteView(body.data(), body.size()), tag);
      }
      append(out, body);
      out.insert(out.end(), tag, tag + icv_bytes());   // (a shorter ICV is the tag's first bytes, RFC 4106 6)
    } else {
      cbc(iv.data(), body.data(), body.size(), false);
      append(out, body);
      const Bytes mac = hmac(hash(), akey, out);
      out.insert(out.end(), mac.begin(), mac.begin() + icv_bytes());
    }
    return out;
  }
  // Opens a packet: the payload and next header, or false.
  bool open(const Bytes& packet, Bytes* payload, uint8_t* next) {
    const uint32_t iv = iv_bytes(), icv = icv_bytes();
    if (packet.size() < 8 + iv + icv + 2 || r32(packet.data()) != spi) return false;
    const uint32_t sequence = r32(packet.data() + 4);
    Bytes body(packet.begin() + 8 + iv, packet.end() - icv);
    if (aead()) {
      uint8_t nonce[12];
      std::memcpy(nonce, ekey.data() + ekey.size() - 4, 4);
      std::memcpy(nonce + 4, packet.data() + 8, 8);
      const Bytes aad(packet.begin(), packet.begin() + 8);
      bool ok;
      if (gcm() && icv != 16) {
        // A truncated ICV: decrypt with the key stream, seal the result again and compare the new tag's first bytes.
        crypto::AesGcm g;
        g.set_key(ConstByteView(ekey.data(), ekey.size() - 4));
        Bytes again = body;
        g.ctr_at(nonce, 0, ByteView(again.data(), again.size()));
        const Bytes plain = again;
        uint8_t tag[16];
        g.seal(nonce, view(aad), ByteView(again.data(), again.size()), tag);
        ok = again == body && std::memcmp(tag, packet.data() + packet.size() - icv, icv) == 0;
        if (ok) body = plain;
      } else if (gcm()) {
        crypto::AesGcm g;
        g.set_key(ConstByteView(ekey.data(), ekey.size() - 4));
        ok = g.open(nonce, view(aad), ByteView(body.data(), body.size()), packet.data() + packet.size() - 16);
      } else {
        crypto::ChaCha20Poly1305 c;
        c.set_key(ConstByteView(ekey.data(), 32));
        ok = c.open(nonce, view(aad), ByteView(body.data(), body.size()), packet.data() + packet.size() - 16);
      }
      if (!ok) return false;
    } else {
      const Bytes mac = hmac(hash(), akey, Bytes(packet.begin(), packet.end() - icv));
      if (std::memcmp(mac.data(), packet.data() + packet.size() - icv, icv) != 0 || body.size() % (enc == 3 ? 8 : 16)) return false;
      cbc(packet.data() + 8, body.data(), body.size(), true);
    }
    const uint8_t pad = body[body.size() - 2];
    if (pad + 2u > body.size()) return false;
    for (uint32_t i = 0; i < pad; ++i)
      if (body[body.size() - 2 - pad + i] != i + 1) return false;   // (RFC 4303 2.4: the default padding must be checked)
    *next = body.back();
    payload->assign(body.begin(), body.end() - 2 - pad);
    highest = sequence > highest ? sequence : highest;
    return true;
  }
};

// The server's sockets on lan.b: IKE on 500, IKE and ESP on 4500, ESP on IP protocol 50.
struct ServerSockets {
  SharedPointer<IUdpSocket> ike, natt;
  SharedPointer<IRawSocket> raw;
  int keepalives = 0;
  bool v6 = false;
  void open(network::NetworkStack& stack, bool ipv6) {
    v6 = ipv6;
    ike = stack.udp_open(500);
    natt = stack.udp_open(4500);
    raw = stack.raw_open(ipv6, 50, network::RawKind::Packets, 0);
    assert(ike && natt && raw);
  }
  void close() {
    if (ike) ike->close();
    if (natt) natt->close();
    if (raw) raw->close();
  }
  enum class Kind { None, Ike, Esp };
  // The next message: IKE (from port 500, or 4500 behind the marker) or ESP (raw, or UDP 4500 without the marker).
  Kind receive(Bytes* data, IpAddress* from, uint16_t* port, bool* on_natt) {
    uint8_t buffer[4096];
    uint32_t n = 0;
    if (ike->receive_from_ip(ByteView(buffer), from, port, &n)) {
      data->assign(buffer, buffer + n);
      *on_natt = false;
      return Kind::Ike;
    }
    while (natt->receive_from_ip(ByteView(buffer), from, port, &n)) {
      *on_natt = true;
      if (n == 1 && buffer[0] == 0xFF) {   // keepalive
        ++keepalives;
        continue;
      }
      if (n >= 4 && r32(buffer) == 0) {
        data->assign(buffer + 4, buffer + n);
        return Kind::Ike;
      }
      data->assign(buffer, buffer + n);
      return Kind::Esp;
    }
    uint16_t ignored = 0;
    if (raw->receive_from_ip(ByteView(buffer), from, &ignored, &n)) {
      *on_natt = false;
      uint32_t skip = 0;
      if (!v6 && n >= 20 && (buffer[0] >> 4) == 4) skip = (buffer[0] & 15) * 4u;   // (IPv4 raw sockets give the IP header too)
      data->assign(buffer + skip, buffer + n);
      return Kind::Esp;
    }
    return Kind::None;
  }
  void send_ike(const Bytes& m, const IpAddress& to, uint16_t port, bool on_natt) {
    if (on_natt) {
      Bytes d{0, 0, 0, 0};
      append(d, m);
      natt->send_to_ip(to, port, view(d));
    } else {
      ike->send_to_ip(to, port, view(m));
    }
  }
  void send_esp(const Bytes& p, const IpAddress& to, uint16_t natt_port, bool encapsulated) {
    if (encapsulated) natt->send_to_ip(to, natt_port, view(p));
    else raw->send_to_ip(to, 0, view(p));
  }
};

// A list of payloads (type, body), written as a chain.
struct Chain {
  std::vector<std::pair<uint8_t, Bytes>> items;
  void add(uint8_t type, const Bytes& body) { items.emplace_back(type, body); }
  uint8_t first() const { return items.empty() ? 0 : items[0].first; }
  Bytes bytes() const {
    Bytes out;
    for (size_t i = 0; i < items.size(); ++i) {
      out.push_back(i + 1 < items.size() ? items[i + 1].first : 0);
      out.push_back(0);
      w16(out, static_cast<uint32_t>(4 + items[i].second.size()));
      append(out, items[i].second);
    }
    return out;
  }
};
// A received chain: (type, body) in order; false if it does not parse. Trailing bytes are allowed with `loose` (IKEv1 padding).
inline bool parse_payloads(uint8_t first, const uint8_t* p, size_t n, std::vector<std::pair<uint8_t, Bytes>>* out, bool loose = false) {
  out->clear();
  size_t at = 0;
  for (uint8_t type = first; type != 0;) {
    if (n - at < 4) return false;
    const uint8_t next = p[at];
    const uint32_t length = r16(p + at + 2);
    if (length < 4 || length > n - at) return false;
    out->emplace_back(type, Bytes(p + at + 4, p + at + length));
    at += length;
    type = next;
    if (out->size() > 64) return false;
  }
  return loose || at == n;
}
inline const Bytes* find(const std::vector<std::pair<uint8_t, Bytes>>& items, uint8_t type, int nth = 0) {
  for (const auto& i : items)
    if (i.first == type && nth-- == 0) return &i.second;
  return nullptr;
}

}  // namespace ipsectest

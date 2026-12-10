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

// WireGuard: BLAKE2s (RFC 7693), HMAC-BLAKE2s and HKDF, HChaCha20 and XChaCha20-Poly1305 (draft-irtf-cfrg-xchacha) against published
// vectors and an independent implementation (tests/data/make_wireguard_vectors.py: Python's hashlib and libsodium); the Noise handshake,
// data and cookie messages against a handshake computed by that script from the whitepaper; the replay window; keys as text and the
// wg-quick importer (with truncation and bit-flip fuzz); and the tunnel against a WireGuard peer written in tests/WireGuardPeer.hpp
// from the whitepaper, through VpnBed: real TCP and UDP both ways over IPv4 and IPv6, IPv6 endpoints, the preshared key, cookies under
// load, rekeying under traffic, a handshake the server starts, keepalives, replayed and tampered packets, wrong keys, a dead server, stop.
#include <cstdio>
#include <string>
#include <vector>
#include "Crypto/Blake2s.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"
#include "Network/Vpn/WireGuard/WireGuardNoise.hpp"
#include "VpnHarness.hpp"
#include "WireGuardPeer.hpp"
#include "WireGuardVectors.inc"

using namespace network;
using namespace network::vpn;
using namespace vpntest;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

static std::vector<uint8_t> hex(const char* text) {
  std::vector<uint8_t> out;
  for (size_t i = 0; text[i] && text[i + 1]; i += 2) out.push_back(static_cast<uint8_t>(std::stoul(std::string(text + i, 2), nullptr, 16)));
  return out;
}
static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
template <size_t N>
static void fill(uint8_t (&out)[N], const char* text) {
  const auto v = hex(text);
  assert(v.size() == N);
  memcpy(out, v.data(), N);
}
static std::string str(StringView v) { return std::string(v.data(), v.size()); }

// ---------------------------------------------------------------------------------------------------------------- crypto vectors

static void test_blake2s() {
  // RFC 7693 appendix B: BLAKE2s-256("abc").
  uint8_t out[32];
  crypto::blake2s(32, ConstByteView(), text_bytes("abc"), ByteView(out));
  CHECK(std::vector<uint8_t>(out, out + 32) == hex("508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982"));
  // RFC 7693 appendix E: the self-test's hash of hashes over digest sizes 16, 20, 28, 32 and inputs of 0, 3, 64, 65, 255 and 1024 bytes,
  // plain and keyed.
  const auto seq = [](uint8_t* o, size_t len, uint32_t seed) {
    uint32_t a = 0xDEAD4BAD * seed, b = 1;
    for (size_t i = 0; i < len; ++i) {
      const uint32_t t = a + b;
      a = b;
      b = t;
      o[i] = static_cast<uint8_t>(t >> 24);
    }
  };
  crypto::Blake2s all(32);
  uint8_t in[1024], md[32], key[32];
  for (uint32_t outlen : {16u, 20u, 28u, 32u}) {
    for (uint32_t inlen : {0u, 3u, 64u, 65u, 255u, 1024u}) {
      seq(in, inlen, inlen);
      crypto::blake2s(outlen, ConstByteView(), ConstByteView(in, inlen), ByteView(md));
      all.update(ConstByteView(md, outlen));
      seq(key, outlen, outlen);
      crypto::blake2s(outlen, ConstByteView(key, outlen), ConstByteView(in, inlen), ByteView(md));
      all.update(ConstByteView(md, outlen));
    }
  }
  all.finish(ByteView(out));
  CHECK(std::vector<uint8_t>(out, out + 32) == hex("6a411f08ce25adcdfb02aba641451cec53c598b24f4fc787fbdc88797f4c1dfe"));
  // Independent vectors (hashlib), and pieces fed in odd sizes give the same digest.
  for (const auto& v : kBlake2sVectors) {
    const auto m = hex(v.message), k = hex(v.key), d = hex(v.digest);
    uint8_t got[32];
    crypto::blake2s(v.n_digest, view(k), view(m), ByteView(got));
    CHECK(std::vector<uint8_t>(got, got + v.n_digest) == d);
    crypto::Blake2s h(v.n_digest, view(k));
    for (size_t at = 0; at < m.size();) {
      const size_t n = std::min<size_t>(m.size() - at, 1 + at % 37);
      h.update(ConstByteView(m.data() + at, n));
      at += n;
    }
    h.finish(ByteView(got));
    CHECK(std::vector<uint8_t>(got, got + v.n_digest) == d);
  }
  for (const auto& v : kHmacBlake2sVectors) {
    const auto k = hex(v.key), m = hex(v.message);
    uint8_t got[32];
    crypto::hmac_blake2s(view(k), view(m), ByteView(got));
    CHECK(std::vector<uint8_t>(got, got + 32) == hex(v.mac));
  }
  for (const auto& v : kHkdfBlake2sVectors) {
    const auto s = hex(v.salt), i = hex(v.ikm), info = hex(v.info), okm = hex(v.okm);
    std::vector<uint8_t> got(okm.size());
    CHECK(crypto::hkdf_blake2s(view(s), view(i), view(info), ByteView(got.data(), got.size())));
    CHECK(got == okm);
  }
  std::vector<uint8_t> too_long(255 * 32 + 1);
  CHECK(!crypto::hkdf_blake2s(ConstByteView(), ConstByteView(), ConstByteView(), ByteView(too_long.data(), too_long.size())));
  // WireGuard's starting values (the chaining key and hash every implementation begins with).
  crypto::blake2s(32, ConstByteView(), text_bytes("Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s"), ByteView(out));
  CHECK(std::vector<uint8_t>(out, out + 32) == hex("60e26daef327efc02ec335e2a025d2d016eb4206f87277f52d38d1988b78cd36"));
  crypto::Blake2s h;
  h.update(ConstByteView(out));
  h.update(text_bytes("WireGuard v1 zx2c4 Jason@zx2c4.com"));
  h.finish(ByteView(out));
  CHECK(std::vector<uint8_t>(out, out + 32) == hex("2211b361081ac566691243db458ad5322d9c6c662293e8b70ee19c65ba079ef3"));
}

static void test_xchacha() {
  // draft-irtf-cfrg-xchacha-03 2.2.1: HChaCha20.
  uint8_t key[32], nonce16[16], sub[32];
  fill(key, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
  fill(nonce16, "000000090000004a0000000031415927");
  crypto::hchacha20(key, nonce16, sub);
  CHECK(std::vector<uint8_t>(sub, sub + 32) == hex("82413b4227b27bfed30e42508a877d73a0f9e4d58a74a853c12ec41326d3ecdc"));
  // A.3.1: AEAD_XChaCha20_Poly1305.
  const char* plain = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
  std::vector<uint8_t> data(plain, plain + strlen(plain));
  const auto aad = hex("50515253c0c1c2c3c4c5c6c7");
  uint8_t k2[32], n24[24], tag[16];
  fill(k2, "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
  fill(n24, "404142434445464748494a4b4c4d4e4f5051525354555657");
  crypto::XChaCha20Poly1305 x;
  CHECK(x.set_key(ConstByteView(k2)));
  x.seal(n24, view(aad), ByteView(data.data(), data.size()), tag);
  CHECK(data == hex("bd6d179d3e83d43b9576579493c0e939572a1700252bfaccbed2902c21396cbb731c7f1b0b4aa6440bf3a82f4eda7e39ae64c6708c54c216cb96b72e"
                    "1213b4522f8c9ba40db5d945b11b69b982c1bb9e3f3fac2bc369488f76b2383565d3fff921f9664c97637da9768812f615c68b13b52e"));
  CHECK(std::vector<uint8_t>(tag, tag + 16) == hex("c0875924c1c7987947deafd8780acf49"));
  CHECK(x.open(n24, view(aad), ByteView(data.data(), data.size()), tag));
  CHECK(std::string(data.begin(), data.end()) == plain);
  // Every bit of the tag, the AAD and the nonce matters.
  x.seal(n24, view(aad), ByteView(data.data(), data.size()), tag);
  for (int bit = 0; bit < 128; bit += 7) {
    tag[bit / 8] ^= 1 << (bit % 8);
    CHECK(!x.open(n24, view(aad), ByteView(data.data(), data.size()), tag));
    tag[bit / 8] ^= 1 << (bit % 8);
  }
  n24[23] ^= 1;
  CHECK(!x.open(n24, view(aad), ByteView(data.data(), data.size()), tag));
  n24[23] ^= 1;
  CHECK(x.open(n24, view(aad), ByteView(data.data(), data.size()), tag));
  CHECK(!x.set_key(ConstByteView(k2, 31)));
  for (const auto& v : kHChaChaVectors) {
    uint8_t kk[32], nn[16], out[32];
    fill(kk, v.key);
    fill(nn, v.nonce);
    crypto::hchacha20(kk, nn, out);
    CHECK(std::vector<uint8_t>(out, out + 32) == hex(v.subkey));
  }
  for (const auto& v : kXChaChaVectors) {
    uint8_t kk[32], nn[24], t[16];
    fill(kk, v.key);
    fill(nn, v.nonce);
    auto p = hex(v.plain);
    const auto a = hex(v.aad), sealed = hex(v.sealed);
    crypto::XChaCha20Poly1305 y;
    CHECK(y.set_key(ConstByteView(kk)));
    y.seal(nn, view(a), ByteView(p.data(), p.size()), t);
    std::vector<uint8_t> got = p;
    got.insert(got.end(), t, t + 16);
    CHECK(got == sealed);
  }
}

// ---------------------------------------------------------------------------------------------------------------- the handshake

static void test_noise_vectors() {
  using namespace network::vpn::wireguard;
  for (const auto& v : kWgHandshakeVectors) {
    uint8_t si[32], sr[32], psk[32] = {}, ei[32], er[32], ei2[32], ts[12], ts2[12];
    fill(si, v.initiator_private);
    fill(sr, v.responder_private);
    if (*v.psk) fill(psk, v.psk);
    fill(ei, v.ephemeral);
    fill(er, v.responder_ephemeral);
    fill(ei2, v.ephemeral2);
    fill(ts, v.timestamp);
    fill(ts2, v.timestamp2);
    uint8_t si_pub[32], sr_pub[32];
    crypto::x25519_public_key(si, si_pub);
    crypto::x25519_public_key(sr, sr_pub);
    Identity client, server;
    CHECK(client.set(si, sr_pub, psk));
    CHECK(server.set(sr, si_pub, psk));
    CookieState client_cookie, server_cookie;
    // The initiation, byte for byte.
    Handshake hc;
    uint8_t init[kInitiationBytes];
    CHECK(create_initiation(client, &hc, ei, v.n_index, ts, ByteView(init)));
    write_macs(ByteView(init), client, &client_cookie, 1000);
    CHECK(std::vector<uint8_t>(init, init + sizeof init) == hex(v.initiation));
    CHECK(check_mac1(ConstByteView(init), server) && !check_mac1(ConstByteView(init), client));
    // The responder's side.
    Handshake hs;
    CHECK(consume_initiation(server, ConstByteView(init), &hs));
    CHECK(std::vector<uint8_t>(hs.timestamp, hs.timestamp + 12) == hex(v.timestamp) && hs.remote_index == v.n_index);
    uint8_t resp[kResponseBytes];
    CHECK(create_response(server, &hs, er, v.n_responder_index, ByteView(resp)));
    write_macs(ByteView(resp), server, &server_cookie, 1000);
    CHECK(std::vector<uint8_t>(resp, resp + sizeof resp) == hex(v.response));
    // The initiator takes the response; both derive the same keys, the vector's.
    CHECK(check_mac1(ConstByteView(resp), client));
    CHECK(consume_response(client, &hc, ConstByteView(resp)));
    CHECK(hc.remote_index == v.n_responder_index);
    uint8_t cs[32], cr[32], ss[32], sr2[32];
    derive_keys(&hc, cs, cr);
    derive_keys(&hs, ss, sr2);
    CHECK(std::vector<uint8_t>(cs, cs + 32) == hex(v.send_key) && std::vector<uint8_t>(cr, cr + 32) == hex(v.receive_key));
    CHECK(memcmp(cs, sr2, 32) == 0 && memcmp(cr, ss, 32) == 0);
    CHECK(hc.state == Handshake::State::Zeroed && hs.state == Handshake::State::Zeroed);
    // Data, both ways.
    Keypair initiator(cs, cr, true, v.n_index, v.n_responder_index, 0);
    const auto packet = hex(v.packet);
    uint8_t out[256];
    const uint32_t n = initiator.seal(view(packet), Keypair::message_size(static_cast<uint32_t>(packet.size()), 1420) - kDataOverhead, ByteView(out));
    CHECK(std::vector<uint8_t>(out, out + n) == hex(v.data));
    auto reply = hex(v.reply);
    ConstByteView plain;
    CHECK(initiator.open(ByteView(reply.data(), reply.size()), &plain) && plain.size() == 64);
    auto again = hex(v.reply);
    CHECK(!initiator.open(ByteView(again.data(), again.size()), &plain));   // (a replay)
    // The cookie reply to the first initiation, then the second initiation carries MAC2 under it.
    const auto cookie_reply = hex(v.cookie_reply);
    CHECK(consume_cookie_reply(view(cookie_reply), client, &client_cookie, 2000));
    CHECK(!consume_cookie_reply(view(cookie_reply), client, &client_cookie, 2000));   // (taken once per MAC1 sent)
    Handshake h2;
    uint8_t init2[kInitiationBytes];
    CHECK(create_initiation(client, &h2, ei2, v.n_index2, ts2, ByteView(init2)));
    write_macs(ByteView(init2), client, &client_cookie, 2000 + 114000);
    CHECK(std::vector<uint8_t>(init2, init2 + sizeof init2) == hex(v.initiation2));
    write_macs(ByteView(init2), client, &client_cookie, 2000 + 115000);   // the cookie is too old now: MAC2 zero
    CHECK(std::vector<uint8_t>(init2 + 132, init2 + 148) == std::vector<uint8_t>(16, 0));

    // Truncation and bit flips: nothing authenticates that should not.
    Handshake scratch;
    for (size_t cut = 0; cut < sizeof init; ++cut) CHECK(!consume_initiation(server, ConstByteView(init, cut), &scratch));
    for (size_t bit = 0; bit < 116 * 8; bit += 3) {
      uint8_t f[kInitiationBytes];
      memcpy(f, init, sizeof f);
      f[bit / 8] ^= 1 << (bit % 8);
      // (the reserved bytes and the sender index are not authenticated by the AEADs; MAC1 covers them)
      CHECK(!check_mac1(ConstByteView(f), server) || !consume_initiation(server, ConstByteView(f), &scratch) || (bit / 8 >= 1 && bit / 8 < 8));
      CHECK(!check_mac1(ConstByteView(f), server));
    }
    for (size_t bit = 0; bit < 60 * 8; bit += 5) {
      uint8_t f[kResponseBytes];
      memcpy(f, resp, sizeof f);
      f[bit / 8] ^= 1 << (bit % 8);
      CHECK(!check_mac1(ConstByteView(f), client));
      Handshake again_hc;
      uint8_t init3[kInitiationBytes];
      CHECK(create_initiation(client, &again_hc, ei, v.n_index, ts, ByteView(init3)));
      // Bytes past the indices are under the AEAD: they must fail even with MAC1 ignored.
      if (bit / 8 >= 12) CHECK(!consume_response(client, &again_hc, ConstByteView(f)));
    }
    for (size_t bit = 0; bit < 64 * 8; bit += 3) {
      CookieState c = {};
      memcpy(c.last_mac1, init + 116, 16);
      c.have_last_mac1 = true;
      auto f = cookie_reply;
      f[bit / 8] ^= 1 << (bit % 8);
      if (bit / 8 >= 8) CHECK(!consume_cookie_reply(view(f), client, &c, 0));
    }
    for (size_t cut = 0; cut < 64; ++cut) {
      CookieState c = {};
      c.have_last_mac1 = true;
      CHECK(!consume_cookie_reply(ConstByteView(cookie_reply.data(), cut), client, &c, 0));
    }
  }
  // Keys that cannot be used.
  Identity id;
  uint8_t priv[32] = {1}, zero[32] = {}, self_pub[32];
  CHECK(!id.set(priv, zero, zero));   // a low-order point
  crypto::x25519_public_key(priv, self_pub);
  CHECK(!id.set(priv, self_pub, zero));   // our own key
}

static void test_replay_window() {
  using network::vpn::wireguard::ReplayWindow;
  ReplayWindow w;
  CHECK(w.check_and_mark(0) && !w.check_and_mark(0));
  for (uint64_t i = 1; i < 100; ++i) CHECK(w.check_and_mark(i));
  CHECK(!w.check_and_mark(50));
  CHECK(w.check_and_mark(200) && w.check_and_mark(150) && !w.check_and_mark(150));
  // Out of order within the window.
  ReplayWindow o;
  for (uint64_t i = 0; i < 20000; i += 2) CHECK(o.check_and_mark(i));
  for (uint64_t i = 20000 - ReplayWindow::kWindow + 2; i < 20000; i += 2) CHECK(o.check_and_mark(i - 1));
  CHECK(!o.check_and_mark(19998 - ReplayWindow::kWindow - 10));   // too old
  // A jump far ahead clears the window.
  CHECK(o.check_and_mark(1000000) && o.check_and_mark(1000000 - 5) && !o.check_and_mark(1000000 - 5));
  CHECK(!o.check_and_mark(1000000 - ReplayWindow::kWindow - 1));
  // The limit.
  ReplayWindow l;
  CHECK(!l.check_and_mark(wireguard::kRejectAfterMessages));
  CHECK(l.check_and_mark(wireguard::kRejectAfterMessages - 1));
  CHECK(l.check_and_mark(wireguard::kRejectAfterMessages - 2));   // (still inside the window)
  CHECK(!l.check_and_mark(wireguard::kRejectAfterMessages - 1));
  // Padding: to 16, never past the MTU.
  CHECK(wireguard::Keypair::message_size(0, 1420) == 32 && wireguard::Keypair::message_size(1, 1420) == 48 &&
        wireguard::Keypair::message_size(1415, 1420) == 32 + 1420 && wireguard::Keypair::message_size(1420, 1420) == 32 + 1420 &&
        wireguard::Keypair::message_size(1408, 1420) == 32 + 1408);
}

// ---------------------------------------------------------------------------------------------------------------- keys and the importer

static void test_keys() {
  TestAllocator a;
  uint8_t key[32];
  // wg(8)'s own example keys.
  CHECK(wireguard_key_from_base64("yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=", key));
  String text(a);
  CHECK(wireguard_key_to_base64(key, &text) && str(text.view()) == "yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=");
  CHECK(wireguard_key_from_base64("  xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\n", key));
  CHECK(!wireguard_key_from_base64("xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg", key));
  CHECK(!wireguard_key_from_base64("xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dh=", key));   // (spare bits set)
  CHECK(!wireguard_key_from_base64("xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZq!8Dg=", key));
  CHECK(!wireguard_key_from_base64("", key));
  TestRandom r(77);
  String priv(a), pub(a), derived(a), psk(a);
  CHECK(wireguard_generate_key_pair(r, &priv, &pub));
  CHECK(priv.size() == 44 && pub.size() == 44);
  CHECK(wireguard_key_from_base64(priv.view(), key) && (key[0] & 7) == 0 && (key[31] & 0xC0) == 0x40);
  CHECK(wireguard_public_key(priv.view(), &derived) && str(derived.view()) == str(pub.view()));
  CHECK(!wireguard_public_key("nope", &derived));
  CHECK(wireguard_generate_preshared_key(r, &psk) && psk.size() == 44);
}

struct Secrets {
  std::map<std::string, std::string> values;
  static void put(void* c, StringView n, StringView v) { static_cast<Secrets*>(c)->values[str(n)] = str(v); }
};

static const char* kConf =
    "# office\n"
    "[Interface]\n"
    "PrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\n"
    "Address = 10.66.0.2/32, fd66::2/128\n"
    "DNS = 10.66.0.1, 2606:4700:4700::1111, corp.example.com\n"
    "MTU = 1380\n"
    "ListenPort = 51000\n"
    "PostUp = iptables -A FORWARD -i %i -j ACCEPT\n"
    "\n"
    "[Peer]\n"
    "PublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\n"
    "PresharedKey = /UwcSPg38hW/D9Y3tcS1FOV0K1wuURMbS0sesJEP5ak=\n"
    "AllowedIPs = 0.0.0.0/0\n"
    "allowedips = ::/0   # both\n"
    "Endpoint = vpn.example.com:51820\n"
    "PersistentKeepalive = 25\n";

static void test_importer() {
  TestAllocator a;
  VpnProfile p(a);
  Secrets s;
  String why(a), notes(a);
  CHECK(import_wireguard_config(kConf, &p, &Secrets::put, &s, &why, &notes));
  CHECK(str(p.server.view()) == "vpn.example.com" && p.port == 51820 && p.protocol == VpnProtocol::WireGuard);
  const VpnSettings& st = p.settings;
  CHECK(str(st.get(wireguard_keys::kPublicKey)) == "xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=");
  CHECK(str(st.get(wireguard_keys::kAddress)) == "10.66.0.2/32\nfd66::2/128");
  CHECK(str(st.get(keys::kDns)) == "10.66.0.1\n2606:4700:4700::1111" && str(st.get(keys::kDnsDomains)) == "corp.example.com");
  CHECK(st.get_uint(keys::kMtu, 0) == 1380 && st.get_uint(wireguard_keys::kListenPort, 0) == 51000);
  CHECK(st.get_uint(wireguard_keys::kPersistentKeepalive, 0) == 25 && st.get_bool(wireguard_keys::kPresharedKey, false));
  CHECK(st.get_bool(keys::kFullTunnel, false) && !st.has(keys::kRoutes));
  CHECK(s.values[secrets::kPrivateKey] == "yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=");
  CHECK(s.values[secrets::kPresharedKey] == "/UwcSPg38hW/D9Y3tcS1FOV0K1wuURMbS0sesJEP5ak=");
  CHECK(str(notes.view()).find("PostUp") != std::string::npos);
  CHECK(valid_profile(p, nullptr) || (p.name.assign("x") && valid_profile(p, nullptr)));
  // A split tunnel, an IPv6 endpoint, no preshared key.
  VpnProfile q(a);
  Secrets s2;
  CHECK(import_wireguard_config("[interface]\nprivatekey=yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\naddress=10.7.0.9/24\n[peer]\n"
                                "publickey=xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nallowedips=10.7.0.0/24,192.168.10.0/24\n"
                                "allowedips=0.0.0.0/0\nendpoint=[2001:db8::7]:4500\n",
                                &q, &Secrets::put, &s2, &why, &notes));
  CHECK(str(q.server.view()) == "2001:db8::7" && q.port == 4500 && !q.settings.get_bool(keys::kFullTunnel, true));
  CHECK(str(q.settings.get(keys::kRoutes)) == "10.7.0.0/24\n192.168.10.0/24\n0.0.0.0/0");
  CHECK(str(notes.view()).find("not IPv6") != std::string::npos && !s2.values.count(secrets::kPresharedKey));
  CHECK(!q.settings.has(wireguard_keys::kPresharedKey));
  // Refused, with a reason, and no secrets handed out.
  const char* bad[] = {
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\n"
      "AllowedIPs = 10.0.0.0/8\nEndpoint = a.example:1\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.1.0.0/16\n",
      "[Interface]\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = a.example:1\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = a.example:1\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nEndpoint = a.example:1\n",
      "[Interface]\nPrivateKey = short=\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = a.example:1\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/33\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = a.example:1\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = 2001:db8::1:51820\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = a.example:0\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\nMTU = 100\n[Peer]\nPublicKey = xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=\nAllowedIPs = 10.0.0.0/8\nEndpoint = a.example:1\n",
      "[Interface]\nPrivateKey = yAnz5TF+lXXJte14tji3zlMNq+hd2rYUIgJBgB3fBmk=\nAddress = 10.0.0.2/32\n[Wat]\n",
      "Address = 10.0.0.2/32\n",
      "[Interface]\nnot a setting\n",
  };
  for (const char* conf : bad) {
    VpnProfile r(a);
    Secrets s3;
    CHECK(!import_wireguard_config(conf, &r, &Secrets::put, &s3, &why, nullptr));
    CHECK(!why.empty() && s3.values.empty());
  }
  VpnProfile m(a);
  CHECK(!import_wireguard_config(bad[0], &m, &Secrets::put, &s, &why, nullptr));
  CHECK(str(why.view()).find("one server") != std::string::npos);
  // Truncations and bit flips never crash; what is accepted is a usable profile.
  const std::string good(kConf);
  for (size_t cut = 0; cut <= good.size(); ++cut) {
    VpnProfile r(a);
    (void)import_wireguard_config(StringView(good.data(), cut), &r, nullptr, nullptr, &why, &notes);
  }
  uint32_t seed = 99;
  for (int round = 0; round < 3000; ++round) {
    std::string f = good;
    seed = seed * 1103515245 + 12345;
    f[(seed >> 8) % f.size()] ^= static_cast<char>(1u << ((seed >> 4) % 8));
    VpnProfile r(a);
    if (import_wireguard_config(StringView(f.data(), f.size()), &r, nullptr, nullptr, &why, &notes)) {
      uint8_t k[32];
      CHECK(wireguard_key_from_base64(r.settings.get(wireguard_keys::kPublicKey), k));
      CHECK(!r.settings.get(wireguard_keys::kAddress).empty());
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------- the tunnel

struct Keys {
  uint8_t client_private[32], server_private[32], client_public[32], server_public[32], psk[32];
  Keys(uint64_t seed) {
    TestRandom r(seed);
    r.fill(ByteView(client_private));
    r.fill(ByteView(server_private));
    r.fill(ByteView(psk));
    crypto::x25519_public_key(client_private, client_public);
    crypto::x25519_public_key(server_private, server_public);
  }
};

static std::string b64(const uint8_t (&k)[32]) {
  TestAllocator a;
  String s(a);
  (void)wireguard_key_to_base64(k, &s);
  return str(s.view());
}

// A client tunnel and the test peer on lan.b, in a VpnBed.
struct WgBed {
  VpnBed bed;
  Keys keys;
  VpnProfile profile{bed.lan.alloc};
  wgtest::Peer peer;
  TestRandom peer_random{9};
  SharedPointer<IUdpSocket> server_socket;
  UniquePointer<IVpnTunnel> client;
  uint64_t datagrams_to_client = 0;
  std::function<bool(std::vector<uint8_t>&)> to_client_filter;   // false: the datagram is dropped
  std::vector<std::vector<uint8_t>> to_client_log;
  bool v6_endpoint = false;

  explicit WgBed(uint64_t seed = 5, bool v6 = false) : keys(seed), v6_endpoint(v6) {
    (void)profile.name.assign("wg");
    (void)profile.server.assign(v6 ? "2001:db8::2" : "10.0.0.2");
    profile.protocol = VpnProtocol::WireGuard;
    (void)profile.settings.set(wireguard_keys::kPublicKey, StringView(b64(keys.server_public).c_str()));
    (void)profile.settings.set(wireguard_keys::kAddress, "10.99.0.2/24\nfd99::2/64");
    bed.secrets.secrets[secrets::kPrivateKey] = b64(keys.client_private);
    peer.random = [this](uint8_t* p, size_t n) { peer_random.fill(ByteView(p, n)); };
    peer.configure(wgtest::Bytes(keys.server_private, keys.server_private + 32), wgtest::Bytes(keys.client_public, keys.client_public + 32));
    peer.log = [](const std::string& s) {
      if (getenv("VPN_TEST_VERBOSE")) fprintf(stderr, "  [peer] %s\n", s.c_str());
    };
    if (v6) {
      bed.lan.a.set_manual_ipv6(true);
      bed.lan.b.set_manual_ipv6(true);
      Ipv6Address a6, b6;
      parse_ipv6("2001:db8::1", &a6);
      parse_ipv6("2001:db8::2", &b6);
      bed.lan.a.configure6(a6, 64, kIpv6Any, kIpv6Any);
      bed.lan.b.configure6(b6, 64, kIpv6Any, kIpv6Any);
    }
    server_socket = bed.lan.b.udp_open(51820);
    assert(server_socket);
    peer.send_udp = [this](const wgtest::Bytes& d, const wgtest::Endpoint& to) {
      server_socket->send_to_ip(to.address, to.port, ConstByteView(d.data(), d.size()));
    };
    peer.deliver = [this](const wgtest::Bytes& p) { bed.tunnel_b.deliver(ConstByteView(p.data(), p.size())); };
    bed.server_poll = [this] {
      peer.now_ms = bed.lan.clock.us / 1000;
      peer.wall_seconds = fake_wall_clock(&bed.lan.clock);
      uint8_t buffer[2048];
      IpAddress from;
      uint16_t port = 0;
      uint32_t n = 0;
      while (server_socket->receive_from_ip(ByteView(buffer), &from, &port, &n)) peer.receive(buffer, n, wgtest::Endpoint{from, port});
    };
    bed.server_send = [this](ConstByteView p) { return peer.send_inner(p.data(), p.size()); };
  }

  // Starts the client (with what the profile has then) and waits until it is up or finished.
  bool connect(int max_ms = 20000) {
    const IpAddress server = v6_endpoint ? IpAddress(parse6("2001:db8::2")) : IpAddress(Ipv4Address::make(10, 0, 0, 2));
    client = make_tunnel(bed.environment(profile, server));
    if (!client) return false;
    bed.client = client.get();
    if (!client->start()) return false;
    bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, max_ms);
    if (client->state() != TunnelState::Up) return false;
    bed.bring_up(client->addresses());
    return true;
  }
  static Ipv6Address parse6(const char* s) {
    Ipv6Address a;
    parse_ipv6(s, &a);
    return a;
  }
};

// Lets what is still in flight (a TCP connection closing) finish, so counters can be compared afterwards.
static void settle(WgBed& w) { w.bed.run_until([] { return false; }, 5000); }

static void test_tunnel_basic(bool psk, bool v6_endpoint) {
  WgBed w(psk ? 11 : 5, v6_endpoint);
  if (psk) {
    (void)w.profile.settings.set(wireguard_keys::kPresharedKey, "1");
    w.bed.secrets.secrets[secrets::kPresharedKey] = b64(w.keys.psk);
    w.peer.psk = wgtest::Bytes(w.keys.psk, w.keys.psk + 32);
  }
  CHECK(w.connect());
  CHECK(w.client->state() == TunnelState::Up);
  const TunnelAddresses& t = w.client->addresses();
  CHECK(t.ipv4 == Ipv4Address::make(10, 99, 0, 2) && t.ipv4_prefix == 24 && t.default_route);
  CHECK(t.mtu == (v6_endpoint ? 1420 : 1420));
  CHECK(str(w.client->description()).find("ChaCha20-Poly1305") != std::string::npos);
  CHECK(psk == (str(w.client->description()).find("preshared") != std::string::npos));
  w.bed.run_until([] { return false; }, 50);
  CHECK(w.peer.handshakes == 1 && w.peer.keepalives == 1);   // (the keepalive that confirms the session reached the server)
  CHECK(w.bed.echo(20000));
  CHECK(w.bed.echo(9000, true));
  CHECK(w.bed.udp_round_trip(1420 - 28));
  CHECK(w.bed.udp_round_trip(1));
  const TunnelStatistics s = w.client->statistics();
  CHECK(s.packets_sent > 10 && s.packets_received > 10 && s.bytes_sent > 29000 && s.packets_dropped == 0);
  CHECK(w.peer.rejected == 0 && w.peer.replays == 0);
  w.client->stop();
  CHECK(w.client->state() == TunnelState::Closed);
  CHECK(!w.client->send_packet(ConstByteView()));
}

static void test_tunnel_failures() {
  // The server does not know our key: it never answers. Unreachable after about 95 s.
  {
    WgBed w(21);
    uint8_t other[32];
    TestRandom r(1234);
    r.fill(ByteView(other));
    uint8_t other_pub[32];
    crypto::x25519_public_key(other, other_pub);
    w.peer.client_public = wgtest::Bytes(other_pub, other_pub + 32);
    CHECK(!w.connect(200000));
    CHECK(w.client->state() == TunnelState::Failed && w.client->error() == TunnelError::Unreachable);
    CHECK(w.peer.rejected >= 18 && w.peer.initiations >= 18 && w.peer.initiations <= 21);
    CHECK(w.bed.lan.clock.us / 1000 >= 90000);
  }
  // A wrong preshared key: the server answers, the answer does not authenticate.
  {
    WgBed w(22);
    (void)w.profile.settings.set(wireguard_keys::kPresharedKey, "1");
    w.bed.secrets.secrets[secrets::kPresharedKey] = b64(w.keys.psk);
    CHECK(!w.connect(200000));
    CHECK(w.client->error() == TunnelError::Authentication);
  }
  // A wrong server key: MAC1 is wrong for the server, which drops it.
  {
    WgBed w(23);
    (void)w.profile.settings.set(wireguard_keys::kPublicKey, StringView(b64(w.keys.client_public).c_str()));   // (our own: refused at once)
    CHECK(!w.connect());
    CHECK(w.client->error() == TunnelError::Configuration);
    uint8_t other[32] = {9}, other_pub[32];
    crypto::x25519_public_key(other, other_pub);
    WgBed w2(24);
    (void)w2.profile.settings.set(wireguard_keys::kPublicKey, StringView(b64(other_pub).c_str()));
    CHECK(!w2.connect(200000));
    CHECK(w2.client->error() == TunnelError::Unreachable && w2.peer.rejected > 0);
  }
  // No private key: the user cancelled.
  {
    WgBed w(25);
    w.bed.secrets.secrets.clear();
    CHECK(!w.connect());
    CHECK(w.client->error() == TunnelError::Cancelled);
  }
  // Configuration errors, before anything is asked.
  const char* bad_settings[][2] = {{wireguard_keys::kAddress, ""}, {wireguard_keys::kAddress, "10.0.0.300/24"}, {wireguard_keys::kPublicKey, "abc"},
                                   {wireguard_keys::kPersistentKeepalive, "lots"}, {keys::kMtu, "100"}, {wireguard_keys::kListenPort, "70000"}};
  for (auto& b : bad_settings) {
    WgBed w(26);
    (void)w.profile.settings.set(b[0], b[1]);
    if (b[0] == std::string(keys::kMtu) || b[0] == std::string(wireguard_keys::kAddress)) {
      if (!*b[1]) (void)w.profile.settings.set(wireguard_keys::kAddress, "");
    }
    CHECK(!w.connect());
    CHECK(w.client && w.client->error() == TunnelError::Configuration && w.bed.secrets.asked.empty());
  }
  {
    WgBed w(27);
    (void)w.profile.settings.set(keys::kFullTunnel, "0");
    CHECK(!w.connect());   // a split tunnel without ranges
    CHECK(w.client->error() == TunnelError::Configuration);
  }
}

static void test_tunnel_mtu_and_stop() {
  {
    WgBed w(35);
    (void)w.profile.settings.set(keys::kMtu, "1500");
    CHECK(w.connect());
    CHECK(w.client->addresses().mtu == 1440);   // (1472 bytes of UDP over IPv4, less 32)
    CHECK(w.bed.udp_round_trip(1440 - 28));
    std::vector<uint8_t> big(1441, 0);
    big[0] = 0x45;
    CHECK(!w.client->send_packet(ConstByteView(big.data(), big.size())));
  }
  {
    WgBed w(36, true);
    (void)w.profile.settings.set(keys::kMtu, "1500");
    CHECK(w.connect());
    CHECK(w.client->addresses().mtu == 1420);   // (1452 over IPv6)
    CHECK(w.bed.udp_round_trip(1420 - 28));
  }
  {
    WgBed w(37);
    w.peer.silent = true;
    w.client = make_tunnel(w.bed.environment(w.profile));
    w.bed.client = w.client.get();
    CHECK(w.client->start() && w.client->state() == TunnelState::Connecting);
    w.bed.run_until([] { return false; }, 3000);
    w.client->stop();
    CHECK(w.client->state() == TunnelState::Closed && w.client->error() == TunnelError::None);
    const uint64_t seen = w.peer.initiations;
    w.peer.silent = false;
    w.bed.run_until([] { return false; }, 20000);
    CHECK(w.peer.initiations == seen);   // (nothing more after stop())
  }
}

static void test_tunnel_cookie() {
  WgBed w(31);
  w.peer.under_load = true;
  CHECK(w.connect(30000));
  CHECK(w.peer.cookies_sent == 1 && w.peer.mac2_valid == 1);
  CHECK(w.bed.echo(4000));
}

static void test_tunnel_dead_server_and_replays() {
  WgBed w(41);
  // Capture what the server sends, to replay and tamper with it.
  CHECK(w.connect());
  CHECK(w.bed.echo(3000));
  settle(w);
  const auto replay = w.peer.last_message();
  CHECK(!replay.empty());
  const uint64_t dropped = w.client->statistics().packets_dropped, received = w.client->statistics().packets_received;
  w.server_socket->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), w.peer.client.port, ConstByteView(replay.data(), replay.size()));
  for (size_t bit = 0; bit < replay.size() * 8; bit += 13) {
    auto f = replay;
    f[bit / 8] ^= 1 << (bit % 8);
    w.server_socket->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), w.peer.client.port, ConstByteView(f.data(), f.size()));
    w.bed.step();
  }
  for (size_t cut = 0; cut < replay.size(); cut += 3)
    w.server_socket->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), w.peer.client.port, ConstByteView(replay.data(), cut));
  w.bed.run_until([] { return false; }, 50);
  CHECK(w.client->statistics().packets_received == received);
  CHECK(w.client->statistics().packets_dropped > dropped);
  CHECK(w.client->state() == TunnelState::Up);
  CHECK(w.bed.echo(2000));
  // The server dies while traffic flows: after 15 s without an answer the client starts a handshake, and after about 95 s more it fails.
  w.peer.silent = true;
  SharedPointer<IUdpSocket> u = w.bed.inner_a.udp_open(0);
  const uint8_t ping[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  w.bed.run_until([&] {
    if (w.bed.steps % 1000 == 0) u->send_to(Ipv4Address::make(10, 99, 0, 1), 9, ConstByteView(ping));
    return tunnel_finished(w.client->state());
  }, 200000);
  CHECK(w.client->state() == TunnelState::Failed && w.client->error() == TunnelError::Timeout);
}

static void test_tunnel_rekey_under_traffic() {
  WgBed w(51);
  CHECK(w.connect());
  // Two and a half minutes of a TCP echo now and then: the client makes a new session after 120 s (REKEY_AFTER_TIME) without loss.
  for (int round = 0; round < 15; ++round) {
    CHECK(w.bed.echo(3000));
    w.bed.run_until([] { return false; }, 10000);
  }
  CHECK(w.client->statistics().rekeys >= 1);
  CHECK(w.peer.handshakes >= 2 && w.peer.initiations >= 2);
  CHECK(w.client->state() == TunnelState::Up && w.bed.echo(5000));
  CHECK(w.peer.rejected == 0);
}

static void test_tunnel_server_initiates() {
  WgBed w(61);
  CHECK(w.connect());
  w.bed.run_until([] { return false; }, 1000);
  const uint64_t rekeys = w.client->statistics().rekeys;
  w.peer.initiate();
  w.bed.run_until([&] { return w.client->statistics().rekeys > rekeys; }, 5000);
  CHECK(w.client->statistics().rekeys == rekeys + 1);   // (the client promoted the session when the server's keepalive arrived on it)
  CHECK(w.peer.current && w.peer.current->initiator);
  CHECK(w.bed.echo(6000));
  // A replayed initiation from the server is refused (its timestamp is not newer): no response, no new session.
  settle(w);
  const auto old = w.peer.last_initiation();
  const uint64_t rekeys2 = w.client->statistics().rekeys;
  const size_t lines = w.bed.logs.lines.size();
  w.server_socket->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), w.peer.client.port, ConstByteView(old.data(), old.size()));
  w.bed.run_until([] { return false; }, 1000);
  bool replay_logged = false;
  for (size_t i = lines; i < w.bed.logs.lines.size(); ++i) replay_logged |= w.bed.logs.lines[i].find("replay") != std::string::npos;
  CHECK(replay_logged && w.client->statistics().rekeys == rekeys2);
  CHECK(w.bed.echo(1000));
}

// Several Address lines: every one is the tunnel's (the first of each version the primary one), and traffic to and from each goes through.
static void test_tunnel_several_addresses() {
  WgBed w(91);
  (void)w.profile.settings.set(wireguard_keys::kAddress, "10.99.0.2/24\nfd99::2/64\n10.99.0.3/24\nfd99::3/64\n10.98.0.7/32");
  CHECK(w.connect());
  const TunnelAddresses& t = w.client->addresses();
  CHECK(t.ipv4 == Ipv4Address::make(10, 99, 0, 2) && t.ipv4_prefix == 24 && t.ipv6 == WgBed::parse6("fd99::2") && t.ipv6_prefix == 64);
  CHECK(t.address_count() == 5 && t.extra_address_count == 3);
  CHECK(t.has_address(IpAddress(Ipv4Address::make(10, 99, 0, 3))) && t.has_address(IpAddress(WgBed::parse6("fd99::3"))) &&
        t.has_address(IpAddress(Ipv4Address::make(10, 98, 0, 7))));
  CHECK(t.address_at(1) == (InterfaceAddress{IpAddress(Ipv4Address::make(10, 99, 0, 3)), 24}));
  CHECK(t.address_at(2) == (InterfaceAddress{IpAddress(Ipv4Address::make(10, 98, 0, 7)), 32}));
  CHECK(t.address_at(4) == (InterfaceAddress{IpAddress(WgBed::parse6("fd99::3")), 64}));
  CHECK(w.bed.echo(5000));   // (the primary addresses still work)
  CHECK(w.bed.echo(5000, true));
  // From the far network to each secondary address: TCP, answered from the address it reached.
  for (const IpAddress target : {IpAddress(Ipv4Address::make(10, 99, 0, 3)), IpAddress(WgBed::parse6("fd99::3")), IpAddress(Ipv4Address::make(10, 98, 0, 7))}) {
    SharedPointer<ITcpSocket> listener = w.bed.inner_a.tcp_open();
    CHECK(listener->bind_address(target) && listener->listen(6000));
    SharedPointer<ITcpSocket> far = w.bed.inner_b.tcp_open();
    CHECK(far->connect_ip(target, 6000));
    SharedPointer<ITcpSocket> accepted;
    w.bed.run_until([&] {
      if (!accepted) accepted = listener->accept();
      return accepted && far->is_connected();
    }, 5000);
    CHECK(accepted && accepted->local_ip() == target && far->remote_ip() == target);
    if (!accepted) continue;
    const uint8_t hello[5] = {'h', 'e', 'l', 'l', 'o'};
    CHECK(accepted->send(ConstByteView(hello)) == 5);
    uint8_t got[8] = {};
    uint32_t n = 0;
    w.bed.run_until([&] { n += far->receive(ByteView(got + n, sizeof got - n)); return n >= 5; }, 5000);
    CHECK(n == 5 && got[0] == 'h' && got[4] == 'o');
    accepted->close();
    far->close();
    listener->close();
  }
  // A UDP socket bound to a secondary address sends from it through the tunnel.
  SharedPointer<IUdpSocket> bound = w.bed.inner_a.udp_open_at(IpAddress(Ipv4Address::make(10, 99, 0, 3)), 5555, IpFamilies::Both);
  SharedPointer<IUdpSocket> sink = w.bed.inner_b.udp_open(5556);
  CHECK(bound && sink);
  const uint8_t data[3] = {7, 8, 9};
  CHECK(bound->send_to(Ipv4Address::make(10, 99, 0, 1), 5556, ConstByteView(data)));
  IpAddress from;
  uint16_t port = 0;
  uint32_t length = 0;
  uint8_t buffer[16];
  CHECK(w.bed.run_until([&] { return sink->receive_from_ip(ByteView(buffer), &from, &port, &length); }, 2000));
  CHECK(from == IpAddress(Ipv4Address::make(10, 99, 0, 3)) && port == 5555 && length == 3);
  CHECK(w.peer.rejected == 0);
  // More addresses of one version than an adapter holds: the profile is refused, nothing is left out silently.
  WgBed many(92);
  std::string lines = "10.99.0.2/24";
  for (int i = 0; i < 9; ++i) lines += "\n10.99.1." + std::to_string(10 + i) + "/24";
  (void)many.profile.settings.set(wireguard_keys::kAddress, StringView(lines.c_str()));
  CHECK(!many.connect());
}

static void test_tunnel_keepalives() {
  // Persistent keepalive every 5 s.
  {
    WgBed w(71);
    (void)w.profile.settings.set(wireguard_keys::kPersistentKeepalive, "5");
    CHECK(w.connect());
    settle(w);
    const uint64_t before = w.peer.keepalives, start_ms = w.bed.lan.clock.us / 1000;
    w.bed.run_until([] { return false; }, 26000);
    const uint64_t expected = (w.bed.lan.clock.us / 1000 - start_ms) / 5000, got = w.peer.keepalives - before;
    CHECK(got + 1 >= expected && got <= expected + 1 && got >= 4);
    CHECK(w.peer.data_packets == 0);
  }
  // Passive keepalive: data arrives, nothing goes back for 10 s: a keepalive goes back.
  {
    WgBed w(72);
    CHECK(w.connect());
    w.bed.run_until([] { return false; }, 2000);
    const uint64_t before = w.peer.keepalives;
    // A UDP datagram from the far side to a socket that only listens: nothing goes back but the keepalive, 10 s later.
    SharedPointer<IUdpSocket> sink = w.bed.inner_a.udp_open(4444), u = w.bed.inner_b.udp_open(0);
    const uint8_t data[4] = {1, 2, 3, 4};
    CHECK(u->send_to(Ipv4Address::make(10, 99, 0, 2), 4444, ConstByteView(data)));
    w.bed.run_until([&] { return sink->pending() > 0; }, 1000);
    const uint64_t arrived_ms = w.bed.lan.clock.us / 1000;
    CHECK(sink->pending() == 1 && w.peer.keepalives == before);
    w.bed.run_until([&] { return w.peer.keepalives > before; }, 12000);
    const uint64_t after_ms = w.bed.lan.clock.us / 1000 - arrived_ms;
    CHECK(w.peer.keepalives == before + 1 && after_ms >= 9900 && after_ms <= 10500);
    w.bed.run_until([] { return false; }, 15000);
    CHECK(w.peer.keepalives == before + 1);   // (one: no data came since)
  }
  // Without any keepalive setting and with nothing to send, the tunnel stays quiet.
  {
    WgBed w(73);
    CHECK(w.connect());
    settle(w);
    const uint64_t k = w.peer.keepalives, d = w.peer.data_packets;
    w.bed.run_until([] { return false; }, 60000);
    CHECK(w.peer.keepalives == k && w.peer.data_packets == d);
    CHECK(w.client->state() == TunnelState::Up);
  }
}

static void test_tunnel_allowed_ips_and_timestamps() {
  // A split tunnel: the server's packets from outside the ranges are dropped; ours to outside them are refused.
  {
    WgBed w(81);
    (void)w.profile.settings.set(keys::kFullTunnel, "0");
    (void)w.profile.settings.set(keys::kRoutes, "10.99.0.0/24\nfd99::/64");
    CHECK(w.connect());
    CHECK(!w.client->addresses().default_route && w.client->addresses().route_count == 2);
    CHECK(w.bed.echo(2000));
    settle(w);
    // An IPv4 UDP packet from 192.0.2.1 to the client, sent by the server through the tunnel.
    std::vector<uint8_t> p(28, 0);
    p[0] = 0x45;
    p[3] = 28;
    p[8] = 64;
    p[9] = 17;
    const uint8_t src[4] = {192, 0, 2, 1}, dst[4] = {10, 99, 0, 2};
    memcpy(&p[12], src, 4);
    memcpy(&p[16], dst, 4);
    uint32_t sum = 0;
    for (int i = 0; i < 20; i += 2) sum += (p[i] << 8) | p[i + 1];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    p[10] = static_cast<uint8_t>(~sum >> 8);
    p[11] = static_cast<uint8_t>(~sum);
    const uint64_t received = w.client->statistics().packets_received, dropped = w.client->statistics().packets_dropped;
    CHECK(w.peer.send_inner(p.data(), p.size()));
    w.bed.run_until([] { return false; }, 20);
    CHECK(w.client->statistics().packets_received == received && w.client->statistics().packets_dropped == dropped + 1);
    // Ours to 192.0.2.1: refused.
    memcpy(&p[12], dst, 4);
    memcpy(&p[16], src, 4);
    CHECK(!w.client->send_packet(ConstByteView(p.data(), p.size())));
  }
  // Two tunnels of the same profile one after the other, within the same second: the second's timestamp is still newer.
  {
    WgBed w(82);
    CHECK(w.connect());
    w.client->stop();
    w.peer.check_timestamps = true;
    CHECK(w.connect());
    CHECK(w.peer.replays == 0 && w.peer.initiations == 2);
  }
}

static void test_tunnel_fuzz() {
  // Random datagrams and bit-flipped handshake messages at the client while it connects and while it is up: nothing crashes, nothing is
  // delivered that the server did not send.
  WgBed w(91);
  std::vector<std::vector<uint8_t>> captured;
  w.bed.lan.wire.tap = [&](const std::vector<uint8_t>& frame, int from) {
    if (from == 1 && frame.size() > 42 && frame[23] == 17) captured.emplace_back(frame.begin() + 42, frame.end());
  };
  CHECK(w.connect());
  CHECK(w.bed.echo(1000));
  w.bed.lan.wire.tap = nullptr;
  settle(w);
  const uint64_t received = w.client->statistics().packets_received;
  uint32_t seed = 4242;
  for (int round = 0; round < 3000; ++round) {
    auto f = captured[round % captured.size()];
    seed = seed * 1103515245 + 12345;
    if (round % 3 == 0) f.resize((seed >> 8) % (f.size() + 1));
    else f[(seed >> 8) % f.size()] ^= static_cast<uint8_t>(1u << ((seed >> 4) % 8));
    if (round % 7 == 0) {
      f.resize(1 + (seed >> 5) % 200);
      for (auto& b : f) b = static_cast<uint8_t>(seed = seed * 1103515245 + 12345);
    }
    w.server_socket->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), w.peer.client.port, ConstByteView(f.data(), f.size()));
    if (round % 10 == 0) w.bed.step();
  }
  w.bed.run_until([] { return false; }, 100);
  CHECK(w.client->statistics().packets_received == received);
  CHECK(w.client->state() == TunnelState::Up && w.bed.echo(2000));
}

// WG_ONLY=<part of a test's name> runs only the tests whose names contain it.
#define RUN(call)                                                       \
  do {                                                                  \
    const char* only = getenv("WG_ONLY");                               \
    if (!only || std::string(#call).find(only) != std::string::npos) {  \
      call;                                                             \
    }                                                                   \
  } while (0)

int main() {
  RUN(test_blake2s());
  RUN(test_xchacha());
  RUN(test_noise_vectors());
  RUN(test_replay_window());
  RUN(test_keys());
  RUN(test_importer());
  RUN(test_tunnel_basic(false, false));
  RUN(test_tunnel_basic(true, false));
  RUN(test_tunnel_basic(false, true));
  RUN(test_tunnel_failures());
  RUN(test_tunnel_mtu_and_stop());
  RUN(test_tunnel_cookie());
  RUN(test_tunnel_dead_server_and_replays());
  RUN(test_tunnel_rekey_under_traffic());
  RUN(test_tunnel_server_initiates());
  RUN(test_tunnel_several_addresses());
  RUN(test_tunnel_keepalives());
  RUN(test_tunnel_allowed_ips_and_timestamps());
  RUN(test_tunnel_fuzz());
  if (g_failures) {
    std::fprintf(stderr, "VpnWireGuardTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnWireGuardTest: all passed\n");
  return 0;
}

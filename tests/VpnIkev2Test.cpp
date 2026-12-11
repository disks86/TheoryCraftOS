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

// The IPsec VPN: the crypto constructions against RFC vectors (AES-CBC RFC 3602, AES-GCM, ChaCha20-Poly1305 RFC 8439, HMAC RFC 4231 /
// 2202, prf+ and the IKEv1 key derivation against an independent computation, MODP / ECP / Curve25519 against RFC 3526 / 5903 / 7748),
// ESP's anti-replay window, truncation and bit-flip fuzz of every parser, and the IKEv2 client (make_ikev2_tunnel) and the L2TP/IPsec
// channel (make_l2tp_ipsec_channel) against independent test servers (Ikev2TestServer.hpp, Ikev1TestServer.hpp) over the test network:
// full and split tunnels, EAP-MSCHAPv2 / PSK / certificates, NAT-T, rekeying under traffic, dead peers, wrong passwords, rogue servers and
// trust on first use, fragmented IKE_AUTH, tampered and replayed ESP, clean stops, IPv4 and IPv6 outside and inside; additional key
// exchanges with ML-KEM in IKE_INTERMEDIATE (RFC 9370, RFC 9242).
#include <cstdio>
#include <map>
#include <memory>
#include "Ikev1TestServer.hpp"
#include "Ikev2TestServer.hpp"
#include "VpnManagerBed.hpp"
#include "Network/Tls/TlsSession.hpp"
#include "Network/Vpn/Ipsec/Ikev2Eap.hpp"
#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Network/Vpn/Ipsec/Ikev1Message.hpp"
#include "Network/Vpn/Ipsec/Ikev2Message.hpp"
#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Network/Vpn/Ipsec/IpsecSettings.hpp"
#include "Network/Vpn/Ipsec/L2tpIpsecChannel.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "Media/Lzjh.hpp"
#include "Media/Lzs.hpp"
#include "Media/Zlib.hpp"

namespace {
#include "VpnIkev2Certs.inc"
}

using namespace network;
using namespace network::vpn;
using namespace network::vpn::ipsec;
using namespace vpntest;
using namespace ipsectest;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

// Bytes from a fixed list, repeated.
struct FixedRandom final : crypto::IRandom {
  Bytes bytes;
  size_t at = 0;
  explicit FixedRandom(Bytes b) : bytes(std::move(b)) {}
  bool fill(ByteView out) override {
    for (uint8_t& b : out) b = bytes[at++ % bytes.size()];
    return true;
  }
};

static bool same(ConstByteView a, const Bytes& b) { return a.size() == b.size() && std::memcmp(a.data(), b.data(), b.size()) == 0; }
static bool same_hex(ConstByteView a, const char* hex) { return same(a, from_hex(hex)); }

// ---------------------------------------------------------------- crypto vectors

static void test_ciphers() {
  // AES-128-CBC with the key, IV and plaintext of RFC 3602 case 1 (the ciphertext computed with OpenSSL).
  {
    Cipher c;
    CHECK(c.set_key(Encryption::AesCbc, 128, view(from_hex("06a9214036b8a15b512e03d534120006"))));
    Bytes data(reinterpret_cast<const uint8_t*>("Single block msg"), reinterpret_cast<const uint8_t*>("Single block msg") + 16);
    const Bytes iv = from_hex("3dafba429d9eb430b422da802cf0ac41");
    c.cbc(iv.data(), ByteView(data.data(), data.size()), false);
    CHECK(same_hex(view(data), "a5a3e48f28b971988d0907a111bdb580"));
    c.cbc(iv.data(), ByteView(data.data(), data.size()), true);
    CHECK(std::memcmp(data.data(), "Single block msg", 16) == 0);
  }
  // The GCM specification's test case 4 as RFC 4106 uses it: key | salt, nonce = salt | 8-byte IV.
  {
    Cipher c;
    CHECK(c.set_key(Encryption::AesGcm16, 128, view(from_hex("feffe9928665731c6d6a8f9467308308cafebabe"))));
    Bytes data = from_hex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39");
    const Bytes aad = from_hex("feedfacedeadbeeffeedfacedeadbeefabaddad2"), iv = from_hex("facedbaddecaf888");
    uint8_t tag[16];
    c.seal(iv.data(), view(aad), ByteView(data.data(), data.size()), tag);
    CHECK(same_hex(view(data), "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091"));
    CHECK(same_hex(ConstByteView(tag, 16), "5bc94fbc3221a5db94fae95ae7121a47"));
    CHECK(c.open(iv.data(), view(aad), ByteView(data.data(), data.size()), tag));
    CHECK(data[0] == 0xd9 && data[59] == 0x39);
    c.seal(iv.data(), view(aad), ByteView(data.data(), data.size()), tag);
    tag[3] ^= 1;
    CHECK(!c.open(iv.data(), view(aad), ByteView(data.data(), data.size()), tag));
    CHECK(!c.open(iv.data(), view(aad), ByteView(data.data(), data.size()), ConstByteView(tag, 12)));   // (a tag of the wrong size)
  }
  // The same with the truncated ICVs (RFC 4106 6: the tag's first 12 or 8 bytes), and a damaged ciphertext, tag or AAD refused.
  for (const Encryption e : {Encryption::AesGcm12, Encryption::AesGcm8}) {
    Cipher c;
    CHECK(c.set_key(e, 128, view(from_hex("feffe9928665731c6d6a8f9467308308cafebabe"))));
    const uint32_t icv = e == Encryption::AesGcm12 ? 12 : 8;
    CHECK(c.icv_bytes() == icv && c.aead() && c.iv_bytes() == 8 && encryption_key_bytes(e, 256) == 36);
    const Bytes plain = from_hex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39");
    const Bytes aad = from_hex("feedfacedeadbeeffeedfacedeadbeefabaddad2"), iv = from_hex("facedbaddecaf888");
    Bytes data = plain;
    uint8_t tag[16] = {};
    c.seal(iv.data(), view(aad), ByteView(data.data(), data.size()), ByteView(tag, icv));
    CHECK(same_hex(ConstByteView(tag, icv), std::string("5bc94fbc3221a5db94fae95a").substr(0, icv * 2).c_str()));
    CHECK(same_hex(view(data), "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091"));
    c.seal(iv.data(), view(aad), ByteView(data.data(), data.size()), ByteView(tag, 16));   // (wrong size: nothing written)
    CHECK(data[0] == 0x42);
    for (int damage = 0; damage < 4; ++damage) {
      Bytes d = data, a = aad;
      uint8_t t[16];
      std::memcpy(t, tag, sizeof t);
      if (damage == 1) d[7] ^= 0x20;
      if (damage == 2) t[icv - 1] ^= 1;
      if (damage == 3) a[0] ^= 1;
      const Bytes sent = d;
      const bool ok = c.open(iv.data(), view(a), ByteView(d.data(), d.size()), ConstByteView(t, icv));
      CHECK(ok == (damage == 0));
      if (damage == 0) CHECK(d == plain);
      else CHECK(d == sent);   // (nothing decrypted when the tag is wrong)
    }
  }
  // RFC 8439 2.8.2, with the RFC 7634 layout: key | salt (the nonce's first 4 bytes), the 8-byte IV after.
  {
    Bytes key;
    for (int i = 0x80; i <= 0x9f; ++i) key.push_back(static_cast<uint8_t>(i));
    append(key, from_hex("07000000"));
    Cipher c;
    CHECK(c.set_key(Encryption::ChaCha20Poly1305, 256, view(key)));
    const char* text = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    Bytes data(text, text + std::strlen(text));
    const Bytes aad = from_hex("50515253c0c1c2c3c4c5c6c7"), iv = from_hex("4041424344454647");
    uint8_t tag[16];
    c.seal(iv.data(), view(aad), ByteView(data.data(), data.size()), tag);
    CHECK(same_hex(ConstByteView(data.data(), 16), "d31a8d34648e60db7b86afbc53ef7ec2"));
    CHECK(same_hex(ConstByteView(tag, 16), "1ae10b594f09e26a7e902ecbd0600691"));
    CHECK(c.open(iv.data(), view(aad), ByteView(data.data(), data.size()), tag));
    CHECK(std::memcmp(data.data(), text, data.size()) == 0);
  }
}

static void test_macs_and_prf() {
  // RFC 4231 test case 2.
  const Bytes key(reinterpret_cast<const uint8_t*>("Jefe"), reinterpret_cast<const uint8_t*>("Jefe") + 4);
  const char* what = "what do ya want for nothing?";
  const Bytes data(what, what + std::strlen(what));
  uint8_t out[64];
  prf(Prf::HmacSha256, view(key), view(data), out);
  CHECK(same_hex(ConstByteView(out, 32), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
  prf(Prf::HmacSha384, view(key), view(data), out);
  CHECK(same_hex(ConstByteView(out, 48), "af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e8e2240ca5e69e2c78b3239ecfab21649"));
  prf(Prf::HmacSha512, view(key), view(data), out);
  CHECK(same_hex(ConstByteView(out, 64),
                 "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737"));
  // prf_parts is the PRF of the concatenation.
  uint8_t parts[32];
  prf_parts(Prf::HmacSha256, view(key), ConstByteView(data.data(), 4), ConstByteView(data.data() + 4, 10), ConstByteView(data.data() + 14, 14), ConstByteView(),
            parts);
  CHECK(same_hex(ConstByteView(parts, 32), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
  // HMAC-SHA1-96 (RFC 2404, with RFC 2202 case 1) and HMAC-SHA-256-128 (RFC 4868, the first 16 bytes of RFC 4231 case 2).
  {
    Mac m;
    CHECK(m.set_key(Integrity::HmacSha1_96, view(Bytes(20, 0x0b))));
    const char* hi = "Hi There";
    uint8_t icv[12];
    m.compute(ConstByteView(reinterpret_cast<const uint8_t*>(hi), 4), ConstByteView(reinterpret_cast<const uint8_t*>(hi) + 4, 4), icv);
    CHECK(same_hex(ConstByteView(icv, 12), "b617318655057264e28bc0b6"));
    CHECK(m.verify(ConstByteView(reinterpret_cast<const uint8_t*>(hi), 8), ConstByteView(), ConstByteView(icv, 12)));
    icv[11] ^= 1;
    CHECK(!m.verify(ConstByteView(reinterpret_cast<const uint8_t*>(hi), 8), ConstByteView(), ConstByteView(icv, 12)));
  }
  // HMAC-MD5-96 (RFC 2403, for ESP only): the full HMAC-MD5 of RFC 2202's seven cases, truncated to 96 bits; a key of any other size
  // than 128 bits is refused (RFC 2403 3).
  {
    struct Md5Case {
      Bytes key, data;
      const char* digest;
    };
    const std::string c3(50, '\xdd'), c4(50, '\xcd');
    const char* big_key = "Test Using Larger Than Block-Size Key - Hash Key First";
    const char* big_both = "Test Using Larger Than Block-Size Key and Larger Than One Block-Size Data";
    const Md5Case md5_cases[] = {
        {Bytes(16, 0x0b), Bytes({'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'}), "9294727a3638bb1c13f48ef8158bfc9d"},
        {Bytes({'J', 'e', 'f', 'e'}), Bytes(reinterpret_cast<const uint8_t*>("what do ya want for nothing?"), reinterpret_cast<const uint8_t*>("what do ya want for nothing?") + 28),
         "750c783e6ab0b503eaa86e310a5db738"},
        {Bytes(16, 0xaa), Bytes(c3.begin(), c3.end()), "56be34521d144c88dbb8c733f0e8b3f6"},
        {from_hex("0102030405060708090a0b0c0d0e0f10111213141516171819"), Bytes(c4.begin(), c4.end()), "697eaf0aca3a3aea3a75164746ffaa79"},
        {Bytes(16, 0x0c), Bytes(reinterpret_cast<const uint8_t*>("Test With Truncation"), reinterpret_cast<const uint8_t*>("Test With Truncation") + 20),
         "56461ef2342edc00f9bab995690efd4c"},
        {Bytes(80, 0xaa), Bytes(reinterpret_cast<const uint8_t*>(big_key), reinterpret_cast<const uint8_t*>(big_key) + 54), "6b1ab7fe4bd7bf8f0b62e6ce61b9d0cd"},
        {Bytes(80, 0xaa), Bytes(reinterpret_cast<const uint8_t*>(big_both), reinterpret_cast<const uint8_t*>(big_both) + 73), "6f630fad67cda0ee1fb1f562db3aa53e"},
    };
    for (const Md5Case& mc : md5_cases) {
      const Bytes full = from_hex(mc.digest);
      // the HMAC itself (any key size, as RFC 2202 uses it)
      CHECK(same(ConstByteView(full.data(), 16), hmac(crypto::HashKind::Md5, mc.key, mc.data)));
      Mac m;
      if (mc.key.size() != 16) {
        CHECK(!m.set_key(Integrity::HmacMd5_96, view(mc.key)));
        continue;
      }
      CHECK(m.set_key(Integrity::HmacMd5_96, view(mc.key)) && m.icv_bytes() == 12);
      uint8_t icv[12];
      const size_t half = mc.data.size() / 2;
      m.compute(ConstByteView(mc.data.data(), half), ConstByteView(mc.data.data() + half, mc.data.size() - half), icv);
      CHECK(same(ConstByteView(icv, 12), Bytes(full.begin(), full.begin() + 12)));
      CHECK(m.verify(view(mc.data), ConstByteView(), ConstByteView(icv, 12)));
      icv[0] ^= 0x80;
      CHECK(!m.verify(view(mc.data), ConstByteView(), ConstByteView(icv, 12)));
    }
    CHECK(integrity_key_bytes(Integrity::HmacMd5_96) == 16 && integrity_icv_bytes(Integrity::HmacMd5_96) == 12);
    CHECK(std::string(integrity_name(Integrity::HmacMd5_96)) == "HMAC-MD5-96" && ikev2_integrity_id(Integrity::HmacMd5_96) == 0);
  }
  {
    Mac m;
    CHECK(!m.set_key(Integrity::HmacSha256_128, view(key)));   // (RFC 4868 2.1.1: the key is exactly 32 bytes)
    CHECK(m.set_key(Integrity::HmacSha256_128, view(Bytes(32, 0x0b))));
    const char* hi = "Hi There";
    uint8_t icv[16];
    m.compute(ConstByteView(reinterpret_cast<const uint8_t*>(hi), 8), ConstByteView(), icv);
    CHECK(same_hex(ConstByteView(icv, 16), "198a607eb44bfbc69903a0f1cf2bbdc5"));   // (RFC 4868 2.7.2.1)
  }
  // prf+ (RFC 7296 2.13), checked against an independent computation.
  {
    const char* seed = "seed bytes";
    uint8_t km[100];
    CHECK(prf_plus(Prf::HmacSha256, view(Bytes(32, 0x0b)), ConstByteView(reinterpret_cast<const uint8_t*>(seed), 10), ByteView(km)));
    CHECK(same_hex(ConstByteView(km, 100), "3d3efb741764b49b286b7366879ab968abacd6daf05e27ad401795b34217eabb8a64cbf573aded119d961dfb3896703d859747e33e7b27a80e297f9e6349a1cb"
                                           "0006280474c7793d3b93670fc8c051e2ed6bcbb0663ec21db5ae375c2a99f0a58337e3a4"));
    CHECK(same(ConstByteView(km, 100), prf_plus(crypto::HashKind::Sha256, Bytes(32, 0x0b), Bytes(seed, seed + 10), 100)));
    // More than 255 blocks cannot be made.
    std::vector<uint8_t> big(32 * 256);
    CHECK(!prf_plus(Prf::HmacSha256, view(Bytes(32, 1)), ConstByteView(), ByteView(big.data(), big.size())));
  }
}

static void test_dh() {
  // MODP-2048 (RFC 3526): the exponent comes from the random bytes with the top bit set.
  {
    Bytes x{0x00};
    for (int i = 1; i < 32; ++i) x.push_back(static_cast<uint8_t>(i));
    FixedRandom r(x);
    DhKey k;
    CHECK(k.generate(DhGroup::Modp2048, r));
    CHECK(k.public_value().size() == 256);
    CHECK(same_hex(view(digest(crypto::HashKind::Sha256, bytes(k.public_value()))), "d14007b52a5854fbcf2786230aa3c8f1b91bb6aff80337f899c3c2049e4e5d85"));
    const Bytes peer = from_hex(
        "874af1a20ba2e35c628cc4b4ae689113ed9547bdceafb37a8a71d2b1238e6c1dbe23c0e45630eecd8a2a624381450756ae968433702f758d99e753af9369796c4dbc461a7751e3973705dc1fa2a3"
        "a2f23aaab5cdeef7dcd8c8f1eccca7772f526796686d3e75f4ef6d83e7b6ebba103bdfa8caf3872beb96ec41a537c383ee4eb346109d9de555988264d1bd9867808ee3c32e93e07ac5852cba00"
        "5444079c2589ddeffdbf2e2e7e3f2c601fe363c72d4f25d4c33201c6a9b0cacdd325ef6dfe9b9d465f4934677a708e5bd6d64880d8de606d806dfe3a36c1ac576bbe66f991b89954dc15d8313ce"
        "eb392cd4a141e5ab13348c3b78f5850191d38003ca3611f");
    uint8_t shared[256];
    CHECK(k.shared_secret(view(peer), ByteView(shared)));
    CHECK(same_hex(view(digest(crypto::HashKind::Sha256, Bytes(shared, shared + 256))), "30cfdb961f9edea31c80890a9cc426bf895ae7ae385e216f38d92848b8f6d5c1"));
    // RFC 6989: 0, 1, p - 1 and p itself are refused.
    Bytes bad(256, 0);
    CHECK(!k.shared_secret(view(bad), ByteView(shared)));
    bad[255] = 1;
    CHECK(!k.shared_secret(view(bad), ByteView(shared)));
    bad = modp2048_prime();
    CHECK(!k.shared_secret(view(bad), ByteView(shared)));
    bad[255] = 0xFE;
    CHECK(!k.shared_secret(view(bad), ByteView(shared)));
    CHECK(!k.shared_secret(ConstByteView(peer.data(), 255), ByteView(shared)));
  }
  // Curve25519 (RFC 7748 6.1).
  {
    FixedRandom r(from_hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a"));
    DhKey k;
    CHECK(k.generate(DhGroup::Curve25519, r));
    CHECK(same_hex(k.public_value(), "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a"));
    uint8_t shared[32];
    CHECK(k.shared_secret(view(from_hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f")), ByteView(shared)));
    CHECK(same_hex(ConstByteView(shared, 32), "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"));
  }
  // Curve448 (RFC 8031, with RFC 7748 6.2's keys): the KE value is the u coordinate, the secret X448(a, peer); an all-zero result (a point
  // of small order, here u = 0 and u = 1) is refused, and so is a value of the wrong length.
  {
    FixedRandom r(from_hex("9a8f4925d1519f5775cf46b04b5800d4ee9ee8bae8bc5565d498c28dd9c9baf574a9419744897391006382a6f127ab1d9ac2d8c0a598726b"));
    DhKey k;
    CHECK(k.generate(DhGroup::Curve448, r));
    CHECK(dh_public_bytes(DhGroup::Curve448) == 56 && dh_shared_bytes(DhGroup::Curve448) == 56 && std::string(dh_name(DhGroup::Curve448)) == "Curve448");
    CHECK(same_hex(k.public_value(), "9b08f7cc31b7e3e67d22d5aea121074a273bd2b83de09c63faa73d2c22c5d9bbc836647241d953d40c5b12da88120d53177f80e532c41fa0"));
    uint8_t shared[56];
    CHECK(k.shared_secret(view(from_hex("3eb7a829b0cd20f5bcfc0b599b6feccf6da4627107bdb0d4f345b43027d8b972fc3e34fb4232a13ca706dcb57aec3dae07bdc1c67bf33609")),
                          ByteView(shared)));
    CHECK(same_hex(ConstByteView(shared, 56), "07fff4181ac6cc95ec1c16a94a0f74d12da232ce40a77552281d282bb60c0b56fd2464c335543936521c24403085d59a449a5037514a879d"));
    Bytes small(56, 0);
    CHECK(!k.shared_secret(view(small), ByteView(shared)));
    small[0] = 1;
    CHECK(!k.shared_secret(view(small), ByteView(shared)));
    CHECK(!k.shared_secret(ConstByteView(small.data(), 32), ByteView(shared)));
    // IKEv2 only: IKEv1 has no group description for it
    CHECK(dh_group_known(DhGroup::Curve448) && ike_group_known(DhGroup::Curve448));
    ProposalList list;
    const char* why = nullptr;
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha384-curve448"), ProposalKind::Ike, &list, &why) && list.count == 1 &&
          list.items[0].group_count == 1 && list.items[0].groups[0] == DhGroup::Curve448);
    CHECK(parse_proposals(StringView("aes128gcm16-prfsha256-x448"), ProposalKind::Ike, &list, &why) && list.items[0].groups[0] == DhGroup::Curve448);
  }
  // ECP-256 (RFC 5903 8.1): the KE value is x | y, the shared secret x.
  {
    FixedRandom r(from_hex("C88F01F510D9AC3F70A292DAA2316DE544E9AAB8AFE84049C62A9C57862D1433"));
    DhKey k;
    CHECK(k.generate(DhGroup::Ecp256, r));
    CHECK(same_hex(k.public_value(), "DAD0B65394221CF9B051E1FECA5787D098DFE637FC90B9EF945D0C37725811805271A0461CDB8252D61F1C456FA3E59AB1F45B33ACCF5F58389E0577B8990BB3"));
    uint8_t shared[32];
    CHECK(k.shared_secret(view(from_hex("D12DFB5289C8D4F81208B70270398C342296970A0BCCB74C736FC7554494BF6356FBF3CA366CC23E8157854C13C58D6AAC23F046ADA30F8353E74F33039872AB")),
                          ByteView(shared)));
    CHECK(same_hex(ConstByteView(shared, 32), "D6840F6B42F6EDAFD13116E0E12565202FEF8E9ECE7DCE03812464D04B9442DE"));
    // A point off the curve is refused.
    CHECK(!k.shared_secret(view(Bytes(64, 0x11)), ByteView(shared)));
  }
  // MODP-1536, -3072 and -4096 (RFC 3526): g^x and 5^x against Python's pow() with the RFC's primes, the exponent the random bytes
  // 1, 2, 3 ... with the top bit set (32 bytes for 1536, 48 for the larger two).
  {
    struct Case {
      DhGroup group;
      size_t bytes;
      const char* pub_sha256;
      const char* shared_sha256;
    } cases[] = {
        {DhGroup::Modp1536, 192, "454b8432cbd942213571751b20b50e2a506be75f9d9463d55d58722a9650cc61", "e5a5cee2fd442c86760dc49f7696d467994338fef87a3ad483c0712f9f975864"},
        {DhGroup::Modp3072, 384, "f97360cfa770053e79f5bd9d7a2dd59d99613a4374a3a90ea0bd223f37408b61", "1aced9bbc6cac577543d0b7b4aa3e8267b8552b467adf2cc7733511c19480cde"},
        {DhGroup::Modp4096, 512, "89cf24bd5be568cea97d833beef090fb38b12095d950172f7a8a420689b21617", "87b5830150986324eaa8bc9dd6100d9abd2bccc753a4a8614f7dd4e4ddaee498"},
    };
    for (const Case& c : cases) {
      Bytes x;
      for (int i = 0; i < 48; ++i) x.push_back(static_cast<uint8_t>(i + 1));
      FixedRandom r(x);
      DhKey k;
      CHECK(k.generate(c.group, r));
      CHECK(k.public_value().size() == c.bytes && dh_public_bytes(c.group) == c.bytes && dh_shared_bytes(c.group) == c.bytes);
      CHECK(same_hex(view(digest(crypto::HashKind::Sha256, bytes(k.public_value()))), c.pub_sha256));
      Bytes five(c.bytes, 0);
      five.back() = 5;
      Bytes shared(c.bytes);
      CHECK(k.shared_secret(view(five), ByteView(shared.data(), shared.size())));
      CHECK(same_hex(view(digest(crypto::HashKind::Sha256, shared)), c.shared_sha256));
      Bytes one(c.bytes, 0);
      one.back() = 1;
      CHECK(!k.shared_secret(view(one), ByteView(shared.data(), shared.size())));
    }
  }
  // ECP-521 (RFC 5903): two keys agree, the values have the sizes of RFC 5903 7 (x | y of 66 bytes each; the secret is x), and a point
  // off the curve is refused.
  {
    TestRandom sys(21);
    DhKey a, b;
    CHECK(a.generate(DhGroup::Ecp521, sys) && b.generate(DhGroup::Ecp521, sys));
    CHECK(a.public_value().size() == 132 && dh_shared_bytes(DhGroup::Ecp521) == 66);
    uint8_t s1[66], s2[66];
    CHECK(a.shared_secret(b.public_value(), ByteView(s1)) && b.shared_secret(a.public_value(), ByteView(s2)) && std::memcmp(s1, s2, 66) == 0);
    CHECK(!a.shared_secret(view(Bytes(132, 0x11)), ByteView(s1)));
  }
  // The proposal names.
  {
    ProposalList list;
    const char* why = nullptr;
    CHECK(parse_proposals("aes256-sha256-modp1536-modp3072-modp4096-ecp521", ProposalKind::Ike, &list, &why, true) && list.count == 1 &&
          list.items[0].group_count == 4 && list.items[0].groups[3] == DhGroup::Ecp521);
    // (IKEv2 takes every group too: its key exchange buffers hold MODP-4096.)
    CHECK(parse_proposals("aes256-sha256-modp1536-ecp521", ProposalKind::Ike, &list, &why) && list.items[0].group_count == 2);
    CHECK(parse_proposals("aes256-sha256-modp3072", ProposalKind::Ike, &list, &why) && parse_proposals("aes256gcm16-modp4096", ProposalKind::Esp, &list, &why));
  }
}

static void test_ikev1_keys() {
  // RFC 2409 5 with SHA-1 and AES-256, against values computed independently (Python hmac / hashlib, written from the RFC).
  Suite s;
  s.encryption = Encryption::AesCbc;
  s.key_bits = 256;
  s.prf = Prf::HmacSha1;
  s.group = DhGroup::Modp1024;
  const Bytes psk{'s', 'e', 'c', 'r', 'e', 't'}, ni(16, 1), nr(16, 2), shared(128, 3), gxi(128, 4), gxr(128, 5);
  ikev1::Phase1Keys keys;
  uint8_t iv[16];
  CHECK(ikev1::derive_phase1(s, view(psk), view(ni), view(nr), view(shared), view(gxi), view(gxr), 0x1111111111111111ull, 0x2222222222222222ull, &keys, iv));
  CHECK(same_hex(ConstByteView(keys.skeyid, 20), "92b6caa0bdb1d0bd245d23dfa53311036dc3b9c0"));
  CHECK(same_hex(ConstByteView(keys.skeyid_d, 20), "22de380827afcbac91496da028b1eec5f82ecd02"));
  CHECK(same_hex(ConstByteView(keys.skeyid_a, 20), "3b60dd9c44dca62929f20e52102bb21932c2f81d"));
  CHECK(same_hex(ConstByteView(keys.skeyid_e, 20), "2e68800088d4f92f88f10945f00e2ea987e0c6c0"));
  CHECK(same_hex(ConstByteView(iv, 16), "c7d13555e7838730562d59385afe0b00"));
  // The cipher key: K1 | K2 cut to 32 bytes; check it by encrypting a block both ways.
  {
    Cipher ref;
    CHECK(ref.set_key(Encryption::AesCbc, 256, view(from_hex("9431e61e6cf9b2940af8b542d9e40bcff77ecad4304a0a9b0db7acd3d9dce731"))));
    uint8_t a[16] = {1, 2, 3}, b[16] = {1, 2, 3}, zero[16] = {};
    ref.cbc(zero, ByteView(a), false);
    keys.cipher.cbc(zero, ByteView(b), false);
    CHECK(std::memcmp(a, b, 16) == 0);
  }
  uint8_t keymat[36];
  CHECK(ikev1::derive_keymat(keys, ConstByteView(), 3, 0x12345678, view(ni), view(nr), ByteView(keymat)));
  CHECK(same_hex(ConstByteView(keymat, 36), "5d9c311b99849732cfa197da7c38f84e22864392a579b127788b89aecc00fbad2be375dd"));
  const Bytes last = from_hex("00112233445566778899aabbccddeeff");
  std::memcpy(keys.last_block, last.data(), 16);
  uint8_t iv2[16];
  ikev1::phase2_iv(keys, 0x0badc0de, iv2);
  CHECK(same_hex(ConstByteView(iv2, 16), "9f909fbc8544af644cba4a9be39fd24f"));
  // Signature authentication: SKEYID = prf(Ni | Nr, g^xy).
  ikev1::Phase1Keys sig;
  CHECK(ikev1::derive_phase1(s, ConstByteView(), view(ni), view(nr), view(shared), view(gxi), view(gxr), 0x1111111111111111ull, 0x2222222222222222ull, &sig, iv));
  CHECK(same_hex(ConstByteView(sig.skeyid, 20), "17cee1ccf01eeda8cf22f316f75c875cd50822f5"));
}

// ESP against an independent implementation of RFC 4303 / 4106 (ServerEsp), and its anti-replay window (RFC 4303 3.4.3).
static void test_esp() {
  TestAllocator alloc;
  struct Case {
    Encryption e;
    uint16_t bits, server_enc, server_integ;
    Integrity integ;
  } cases[] = {{Encryption::AesGcm16, 256, 20, 0, Integrity::None},
               {Encryption::ChaCha20Poly1305, 256, 28, 0, Integrity::None},
               {Encryption::AesCbc, 128, 12, 12, Integrity::HmacSha256_128},
               {Encryption::AesCbc, 256, 12, 2, Integrity::HmacSha1_96},
               {Encryption::TripleDesCbc, 192, 3, 2, Integrity::HmacSha1_96},
               {Encryption::AesCbc, 128, 12, 1, Integrity::HmacMd5_96}};   // (HMAC-MD5-96, RFC 2403: GlobalProtect's ESP)
  for (const Case& c : cases) {
    Suite s;
    s.encryption = c.e;
    s.key_bits = c.bits;
    s.integrity = c.integ;
    const uint32_t ek = encryption_key_bytes(c.e, c.bits), ak = integrity_key_bytes(c.integ);
    Bytes ekey(ek), akey(ak);
    for (uint32_t i = 0; i < ek; ++i) ekey[i] = static_cast<uint8_t>(i * 3 + 1);
    for (uint32_t i = 0; i < ak; ++i) akey[i] = static_cast<uint8_t>(i * 5 + 2);
    EspSa out, in;
    CHECK(out.init(s, 0x11223344, view(ekey), view(akey), 64));
    CHECK(in.init(s, 0x11223344, view(ekey), view(akey), 64));
    ServerEsp ref;
    ref.enc = c.server_enc;
    ref.integ = c.server_integ;
    ref.spi = 0x11223344;
    ref.ekey = ekey;
    ref.akey = akey;
    // ours -> the reference
    Bytes payload(100);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>(i);
    uint8_t packet[512];
    uint32_t length = 0;
    CHECK(out.seal(4, view(payload), ByteView(packet), &length));
    Bytes got;
    uint8_t next = 0;
    CHECK(ref.open(Bytes(packet, packet + length), &got, &next));
    CHECK(next == 4 && got == payload);
    // the reference -> ours, then replays and forgeries
    TestRandom r(5);
    std::vector<Bytes> sent;
    for (int i = 0; i < 70; ++i) sent.push_back(ref.seal(41, payload, r));
    auto open = [&](const Bytes& p) {
      Bytes copy = p;
      uint8_t nh = 0;
      ConstByteView inner;
      return in.open(ByteView(copy.data(), copy.size()), &nh, &inner);
    };
    CHECK(open(sent[5]) == EspSa::Opened::Ok);
    CHECK(open(sent[5]) == EspSa::Opened::Replayed);
    CHECK(open(sent[3]) == EspSa::Opened::Ok);   // (out of order, inside the window)
    CHECK(open(sent[69]) == EspSa::Opened::Ok);
    CHECK(open(sent[3]) == EspSa::Opened::Replayed);
    CHECK(open(sent[1]) == EspSa::Opened::Replayed);   // (70 - 2 > 64: left of the window)
    CHECK(open(sent[40]) == EspSa::Opened::Ok);
    Bytes bad = sent[50];
    bad[bad.size() - 1] ^= 1;
    CHECK(open(bad) == EspSa::Opened::BadIcv);
    CHECK(open(sent[50]) == EspSa::Opened::Ok);   // (a forgery does not move the window)
    {
      Bytes copy = sent[60];
      uint8_t nh = 0;
      ConstByteView inner;
      CHECK(in.open(ByteView(copy.data(), copy.size()), &nh, &inner) == EspSa::Opened::Ok);
      CHECK(nh == 41 && same(inner, payload));
    }
    // Truncations and bit flips never open, and never crash.
    for (size_t n = 0; n < sent[61].size(); ++n) CHECK(open(Bytes(sent[61].begin(), sent[61].begin() + n)) != EspSa::Opened::Ok);
    for (size_t bit = 0; bit < sent[62].size() * 8; ++bit) {
      Bytes flipped = sent[62];
      flipped[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
      CHECK(open(flipped) != EspSa::Opened::Ok);
    }
    CHECK(open(sent[62]) == EspSa::Opened::Ok);
  }
}

// ---------------------------------------------------------------- parser fuzz

template <typename F>
static void mutate(const Bytes& seed, F&& f) {
  for (size_t n = 0; n <= seed.size(); ++n) f(Bytes(seed.begin(), seed.begin() + n));
  for (size_t bit = 0; bit < seed.size() * 8; ++bit) {
    Bytes b = seed;
    b[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
    f(b);
  }
  TestRandom r(99);
  for (int i = 0; i < 300; ++i) {
    Bytes b = seed;
    uint8_t pick[4];
    r.fill(ByteView(pick));
    if (b.empty()) break;
    b[pick[0] % b.size()] = pick[1];
    b[pick[2] % b.size()] ^= pick[3];
    f(b);
  }
}

static void test_ikev2_parsers() {
  TestAllocator alloc;
  ProposalList ike, esp;
  default_ike_proposals(&ike);
  default_esp_proposals(&esp);
  ByteBuffer sa(alloc), ts(alloc), notify(alloc);
  CHECK(ikev2::build_sa(&sa, 1, ike, ConstByteView(), true));
  ikev2::ProposalsIn in;
  CHECK(ikev2::parse_sa(sa.view(), &in) && in.count == ike.count && in.items[0].protocol == 1);
  CHECK(ikev2::build_ts(&ts, ikev2::all_traffic(true, true)));
  ikev2::TrafficSelectors sel;
  CHECK(ikev2::parse_ts(ts.view(), &sel) && sel.count == 2 && sel.items[1].v6);
  CHECK(ikev2::build_notify(&notify, 0, ConstByteView(), 16388, view(Bytes(20, 7))));
  Chain c;
  c.add(33, bytes(sa.view()));
  c.add(41, bytes(notify.view()));
  c.add(44, bytes(ts.view()));
  const Bytes chain = c.bytes();
  ikev2::Payloads p;
  CHECK(ikev2::parse_chain(33, view(chain), &p) && p.count == 3);
  Bytes message(28);
  ikev2::Header h;
  h.spi_i = 1;
  h.exchange = 34;
  h.length = static_cast<uint32_t>(28 + chain.size());
  h.next_payload = 33;
  ikev2::write_header(h, message.data());
  append(message, chain);
  ikev2::Header back;
  CHECK(ikev2::parse_header(view(message), &back) && back.length == message.size() && back.next_payload == 33);

  mutate(message, [&](const Bytes& m) {
    ikev2::Header hh;
    if (ikev2::parse_header(view(m), &hh)) {
      ikev2::Payloads pp;
      if (ikev2::parse_chain(hh.next_payload, ConstByteView(m.data() + 28, m.size() - 28), &pp))
        for (uint32_t i = 0; i < pp.count; ++i) {
          ikev2::ProposalsIn pin;
          ikev2::TrafficSelectors t;
          ikev2::Notify n;
          if (pp.items[i].type == 33) (void)ikev2::parse_sa(pp.items[i].body, &pin);
          if (pp.items[i].type == 44) (void)ikev2::parse_ts(pp.items[i].body, &t);
          if (pp.items[i].type == 41) (void)ikev2::parse_notify(pp.items[i].body, &n);
        }
    }
  });
  mutate(bytes(sa.view()), [&](const Bytes& b) {
    ikev2::ProposalsIn pin;
    if (ikev2::parse_sa(view(b), &pin)) {
      Suite s;
      const ikev2::ProposalIn* chosen = nullptr;
      (void)ikev2::select_proposal(pin, 1, ike, true, &s, &chosen);
      uint8_t spi[8], spi_bytes = 0;
      (void)ikev2::accept_chosen(pin, 1, ike, true, &s, spi, &spi_bytes);
    }
  });
  mutate(bytes(ts.view()), [&](const Bytes& b) {
    ikev2::TrafficSelectors t;
    if (ikev2::parse_ts(view(b), &t))
      for (uint32_t i = 0; i < t.count; ++i) {
        IpPrefix prefixes[300];
        (void)ikev2::range_to_prefixes(t.items[i], prefixes, 300);
      }
  });
  // A range's prefixes.
  {
    ikev2::TrafficSelector t;
    t.start[0] = 10, t.start[3] = 1;
    t.end[0] = 10, t.end[3] = 6;
    IpPrefix out[8];
    CHECK(ikev2::range_to_prefixes(t, out, 8) == 4);   // 10.0.0.1/32, 10.0.0.2/31, 10.0.0.4/31, 10.0.0.6/32
    CHECK(out[0].length == 32 && out[1].length == 31 && out[2].length == 31 && out[3].length == 32 && out[3].address.ipv4 == Ipv4Address::make(10, 0, 0, 6));
    CHECK(ikev2::range_to_prefixes(t, out, 3) == -1);
  }
  // SK payloads: seal, then every truncation and flip fails to open.
  {
    ikev2::SkKeys keys;
    CHECK(keys.cipher.set_key(Encryption::AesCbc, 128, view(Bytes(16, 9))));
    CHECK(keys.mac.set_key(Integrity::HmacSha256_128, view(Bytes(32, 8))));
    ikev2::Datagrams d(alloc);
    TestRandom r(3);
    ikev2::Header sh;
    sh.spi_i = 5;
    sh.spi_r = 6;
    sh.exchange = 37;
    CHECK(ikev2::seal(sh, 33, view(chain), keys, r, 0, &d) && d.count() == 1);
    const Bytes sealed = bytes(d.at(0));
    auto try_open = [&](const Bytes& m) {
      ikev2::Header hh;
      ikev2::Payloads pp;
      if (!ikev2::parse_header(view(m), &hh) || !ikev2::parse_chain(hh.next_payload, ConstByteView(m.data() + 28, m.size() - 28), &pp) || pp.count == 0) return false;
      ByteBuffer plain(alloc);
      return ikev2::open(view(m), pp.items[pp.count - 1], keys, &plain) && same(plain.view(), chain);
    };
    CHECK(try_open(sealed));
    int opened = 0;
    mutate(sealed, [&](const Bytes& m) { opened += try_open(m) && m != sealed; });
    CHECK(opened == 0);
    // Fragments (RFC 7383): sealed at 200 bytes, put back together in any order; damaged ones are refused.
    CHECK(ikev2::seal(sh, 33, view(chain), keys, r, 200, &d) && d.count() > 2);
    ikev2::FragmentAssembly fa(alloc);
    ByteBuffer joined(alloc);
    uint8_t first = 0;
    int done = 0;
    for (uint32_t k = d.count(); k-- > 0;) {
      const Bytes m = bytes(d.at(k));
      ikev2::Header hh;
      ikev2::Payloads pp;
      CHECK(ikev2::parse_header(view(m), &hh) && ikev2::parse_chain(hh.next_payload, ConstByteView(m.data() + 28, m.size() - 28), &pp));
      ByteBuffer piece(alloc);
      CHECK(ikev2::open(view(m), pp.items[0], keys, &piece));
      const uint16_t number = static_cast<uint16_t>(r16(pp.items[0].body.data())), total = static_cast<uint16_t>(r16(pp.items[0].body.data() + 2));
      done = fa.add(hh.message_id, false, number, total, pp.items[0].next, piece.view(), &joined, &first);
    }
    CHECK(done == 1 && first == 33 && same(joined.view(), chain));
    fa.reset();
    CHECK(fa.add(1, false, 0, 3, 33, view(chain), &joined, &first) == -1);
    CHECK(fa.add(1, false, 4, 3, 33, view(chain), &joined, &first) == -1);
    CHECK(fa.add(1, false, 1, 0, 33, view(chain), &joined, &first) == -1);
    TestRandom fr(11);
    for (int i = 0; i < 2000; ++i) {
      uint8_t v[6];
      fr.fill(ByteView(v));
      (void)fa.add(v[0] & 3, v[1] & 1, v[2] % 70, v[3] % 70, 33, ConstByteView(chain.data(), v[4] % chain.size()), &joined, &first);
    }
  }
}

static void test_ikev1_parsers() {
  TestAllocator alloc;
  ProposalList p1, p2;
  default_ikev1_proposals(&p1);
  default_ikev1_esp_proposals(&p2);
  ByteBuffer sa1(alloc), sa2(alloc);
  CHECK(ikev1::build_phase1_sa(p1, ikev1::kAuthPsk, 28800, &sa1));
  CHECK(ikev1::build_phase2_sa(p2, 0xabcdef01, ikev1::kEncapTransport, DhGroup::Modp2048, 3600, &sa2));
  ikev1::SaIn in;
  CHECK(ikev1::parse_sa(sa1.view(), true, &in));
  CHECK(ikev1::parse_sa(sa2.view(), false, &in));
  // The ESP default: AES-GCM-16 256 and 128 first (ID 20, a key length, no Authentication Algorithm), then AES-CBC and 3DES with each HMAC.
  CHECK(in.count == 1 && in.items[0].count == 2 + 3 * 2);
  if (in.count == 1 && in.items[0].count == 8) {
    const ikev1::Transform* t = in.items[0].transforms;
    CHECK(t[0].id == 20 && t[0].encryption == Encryption::AesGcm16 && t[0].key_bits == 256 && t[0].integrity == Integrity::None && !t[0].unknown);
    CHECK(t[1].id == 20 && t[1].key_bits == 128 && t[1].group == DhGroup::Modp2048 && t[1].life_seconds == 3600);
    CHECK(t[2].id == 12 && t[2].key_bits == 256 && t[2].integrity == Integrity::HmacSha1_96);
    CHECK(t[7].id == 3 && t[7].integrity == Integrity::HmacSha256_128);
    for (uint32_t i = 0; i < 8; ++i) CHECK(ikev1::phase2_acceptable(p2, t[i]));
  }
  // Phase 2 transforms by hand: SA life, encapsulation, then the optional attributes.
  auto esp_sa = [](uint8_t id, int key_bits, int auth) {
    Bytes t{0, 0, 0, 0, 1, id, 0, 0, 0x80, 1, 0, 1, 0x80, 2, 0x0e, 0x10, 0x80, 4, 0, 2};
    if (key_bits >= 0) t.insert(t.end(), {0x80, 6, static_cast<uint8_t>(key_bits >> 8), static_cast<uint8_t>(key_bits)});
    if (auth >= 0) t.insert(t.end(), {0x80, 5, 0, static_cast<uint8_t>(auth)});
    t[3] = static_cast<uint8_t>(t.size());
    Bytes sa{0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 4, 1, 1, 2, 3, 4};
    sa[11] = static_cast<uint8_t>(12 + t.size());
    append(sa, t);
    return sa;
  };
  ProposalList gcm;
  const char* why = nullptr;
  CHECK(parse_proposals("aes128gcm8-aes256gcm12-aes192gcm16", ProposalKind::Esp, &gcm, &why));
  const struct {
    uint8_t id;
    int key_bits, auth;
    Encryption encryption;
    bool usable;
  } cases[] = {
      {18, 128, -1, Encryption::AesGcm8, true},   {19, 256, -1, Encryption::AesGcm12, true}, {20, 192, -1, Encryption::AesGcm16, true},
      {20, 256, -1, Encryption::AesGcm16, false},  // (not offered)
      {20, -1, -1, Encryption::AesGcm16, false},   // (no key length: RFC 4106 8.1 requires one)
      {20, 64, -1, Encryption::AesGcm16, false},   {18, 128, 2, Encryption::AesGcm8, false},  // (an Authentication Algorithm with an AEAD)
      {12, 128, -1, Encryption::AesCbc, false},    // (CBC without integrity)
  };
  for (const auto& k : cases) {
    ikev1::SaIn s;
    const Bytes b = esp_sa(k.id, k.key_bits, k.auth);
    CHECK(ikev1::parse_sa(view(b), false, &s) && s.count == 1 && s.items[0].count == 1);
    if (s.count != 1 || s.items[0].count != 1) continue;
    CHECK(s.items[0].transforms[0].encryption == k.encryption);
    CHECK(ikev1::phase2_acceptable(gcm, s.items[0].transforms[0]) == k.usable);
  }
  {
    // A responder's answer echoes the chosen GCM transform without an Authentication Algorithm.
    ikev1::Transform chosen;
    chosen.number = 3;
    chosen.encryption = Encryption::AesGcm12;
    chosen.key_bits = 256;
    ByteBuffer reply(alloc);
    CHECK(ikev1::build_phase2_sa(gcm, 0x01020304, ikev1::kEncapTransport, DhGroup::None, 0, &reply, &chosen));
    ikev1::SaIn s;
    CHECK(ikev1::parse_sa(reply.view(), false, &s) && s.count == 1 && s.items[0].count == 1 && s.items[0].transforms[0].id == 19 &&
          s.items[0].transforms[0].number == 3 && ikev1::phase2_acceptable(gcm, s.items[0].transforms[0]));
    // ChaCha20-Poly1305 has no IKEv1 ESP transform: nothing to offer.
    ProposalList chacha;
    CHECK(parse_proposals("chacha20poly1305", ProposalKind::Esp, &chacha, &why));
    CHECK(!ikev1::build_phase2_sa(chacha, 0x01020304, ikev1::kEncapTransport, DhGroup::None, 0, &reply));
  }
  for (const ByteBuffer* seed : {&sa1, &sa2}) {
    const bool phase1 = seed == &sa1;
    mutate(bytes(seed->view()), [&](const Bytes& b) {
      ikev1::SaIn s;
      if (ikev1::parse_sa(view(b), phase1, &s))
        for (uint32_t i = 0; i < s.count; ++i)
          for (uint32_t t = 0; t < s.items[i].count; ++t) {
            if (phase1) (void)ikev1::phase1_acceptable(p1, ikev1::kAuthPsk, s.items[i].transforms[t]);
            else (void)ikev1::phase2_acceptable(p2, s.items[i].transforms[t]);
          }
    });
  }
  // A whole message: header, chain (with padding allowed after it), encrypted with the phase 1 keys.
  Chain c;
  c.add(1, bytes(sa1.view()));
  c.add(13, Bytes(16, 0xAA));
  const Bytes chain = c.bytes();
  ikev1::Header h;
  h.cookie_i = 0x0102030405060708ull;
  h.cookie_r = 0x1112131415161718ull;
  h.exchange = ikev1::kExchangeMain;
  ByteBuffer clear(alloc);
  uint8_t iv[16] = {};
  CHECK(ikev1::seal(h, 1, view(chain), nullptr, iv, &clear));
  mutate(bytes(clear.view()), [&](const Bytes& m) {
    ikev1::Header hh;
    if (ikev1::parse_header(view(m), &hh)) {
      ikev1::Payloads pp;
      (void)ikev1::parse_chain(hh.next_payload, ConstByteView(m.data() + 28, m.size() - 28), &pp);
    }
  });
  Suite s;
  s.encryption = Encryption::AesCbc;
  s.key_bits = 128;
  s.prf = Prf::HmacSha256;
  s.group = DhGroup::Modp2048;
  ikev1::Phase1Keys keys;
  uint8_t iv0[16];
  CHECK(ikev1::derive_phase1(s, view(Bytes(8, 'k')), view(Bytes(16, 1)), view(Bytes(16, 2)), view(Bytes(256, 3)), view(Bytes(256, 4)), view(Bytes(256, 5)), 1, 2,
                             &keys, iv0));
  h.flags = ikev1::kFlagEncryption;
  ByteBuffer sealed(alloc);
  uint8_t iv_send[16], iv_recv[16];
  std::memcpy(iv_send, iv0, 16);
  std::memcpy(iv_recv, iv0, 16);
  CHECK(ikev1::seal(h, 1, view(chain), &keys, iv_send, &sealed));
  ByteBuffer plain(alloc);
  CHECK(ikev1::open(sealed.view(), keys, iv_recv, &plain));
  CHECK(plain.size() >= chain.size() && std::memcmp(plain.view().data(), chain.data(), chain.size()) == 0);
  CHECK(std::memcmp(iv_send, iv_recv, 16) == 0);
  mutate(bytes(sealed.view()), [&](const Bytes& m) {
    uint8_t v[16];
    std::memcpy(v, iv0, 16);
    ByteBuffer out(alloc);
    if (ikev1::open(view(m), keys, v, &out)) {
      ikev1::Payloads pp;
      (void)ikev1::parse_chain(1, out.view(), &pp);
    }
  });
  // Fragmentation: cut at 120 bytes, joined in any order; damaged pieces never crash the assembly.
  Bytes big = bytes(sealed.view());
  big.insert(big.end(), 400, 0x5C);
  ByteBuffer pieces(alloc);
  uint32_t lengths[ikev1::kMaxFragments], count = 0;
  CHECK(ikev1::fragment(view(big), 7, 120, &pieces, lengths, &count) && count > 3);
  std::vector<Bytes> frags;
  for (uint32_t i = 0, at = 0; i < count; at += lengths[i++]) frags.push_back(Bytes(pieces.view().data() + at, pieces.view().data() + at + lengths[i]));
  for (const Bytes& f : frags) CHECK(f.size() <= 120);
  ikev1::FragmentAssembly fa(alloc);
  ByteBuffer joined(alloc);
  int result = 0;
  for (size_t i = frags.size(); i-- > 0;) result = fa.add(view(frags[i]), &joined);
  CHECK(result == 1 && same(joined.view(), big));
  for (const Bytes& f : frags)
    mutate(f, [&](const Bytes& b) {
      ByteBuffer j(alloc);
      (void)fa.add(view(b), &j);
    });
}

static void test_identities() {
  Identity id;
  CHECK(parse_identity("10.0.0.2", &id) && id.type == kIdIpv4 && id.length == 4);
  CHECK(parse_identity("fd99::1", &id) && id.type == kIdIpv6 && id.length == 16);
  CHECK(parse_identity("@vpn.example.test", &id) && id.type == kIdFqdn && same(id.view(), Bytes{'v', 'p', 'n', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 't', 'e', 's', 't'}));
  CHECK(parse_identity("alice@example.test", &id) && id.type == kIdRfc822);
  CHECK(parse_identity("@#0a1b2c", &id) && id.type == kIdKeyId && same_hex(id.view(), "0a1b2c"));
  CHECK(parse_identity("C=US, O=Example, CN=vpn.example.test", &id) && id.type == kIdDerAsn1Dn && id.data[0] == 0x30);
  Identity again;
  CHECK(parse_identity("c=us,o=example,cn=VPN.example.test", &again) && identity_matches(id, again.type, again.view()));
  CHECK(identity_matches(id, id.type, id.view()));
  CHECK(!parse_identity("", &id));
  // Any text: never a crash; formatting never overruns.
  TestRandom r(17);
  for (int i = 0; i < 3000; ++i) {
    char text[40];
    uint8_t raw[40];
    r.fill(ByteView(raw));
    const size_t n = raw[0] % 39;
    static const char alphabet[] = "@#:.,=0123456789abcdefCNOU \\\"+;";
    for (size_t k = 0; k < n; ++k) text[k] = alphabet[raw[k + 1] % (sizeof alphabet - 1)];
    Identity any;
    if (parse_identity(StringView(text, n), &any)) {
      char out[64];
      (void)format_identity(any.type, any.view(), ArrayView<char>(out, sizeof out));
      (void)identity_matches(id, any.type, any.view());
    }
    char small[8];
    (void)format_identity(raw[1] % 12, ConstByteView(raw, raw[2] % 40), ArrayView<char>(small, sizeof small));
  }
}

// ---------------------------------------------------------------- IKEv2 against the test server

struct V2 {
  std::unique_ptr<VpnBed> bed = std::make_unique<VpnBed>();
  std::unique_ptr<Ikev2Server> server;
  std::unique_ptr<VpnProfile> profile;
  UniquePointer<IVpnTunnel> tunnel;
  IServerLocator* locator = nullptr;
  TlsSessionCache* sessions = nullptr;   // the manager's TLS session cache (null: the tunnel's own)

  V2(const Ikev2ServerConfig& config, bool outer_v6 = false) {
    if (outer_v6) bed->run_until([&] { return bed->lan.a.configuration6().link_local_ready && bed->lan.b.configuration6().link_local_ready; }, 5000);
    server = std::make_unique<Ikev2Server>(*bed, config, outer_v6);
    bed->server_poll = [this] { server->poll(); };
    bed->server_send = [this](ConstByteView p) { return server->send_packet(p); };
    profile = std::make_unique<VpnProfile>(bed->lan.alloc);
    profile->protocol = VpnProtocol::Ikev2;
    (void)profile->server.assign(StringView("vpn.example.test"));
    set(vpn::keys::kCaCertificate, k_ca_pem);
    switch (config.auth) {
      case Ikev2ServerConfig::Auth::Eap:
        set(vpn::keys::kUser, "alice");
        bed->secrets.secrets[secrets::kPassword] = "Pa55word!";
        break;
      case Ikev2ServerConfig::Auth::Psk:
        set(vpn::keys::kAuth, "psk");
        bed->secrets.secrets[secrets::kPresharedKey] = config.psk;
        break;
      case Ikev2ServerConfig::Auth::Cert:
        set(vpn::keys::kClientCertificate, k_client_ec_pem);
        bed->secrets.secrets[secrets::kPrivateKey] = k_client_ec_key;
        break;
      case Ikev2ServerConfig::Auth::EapTls:
        set(vpn::keys::kAuth, "eap-tls");
        set(vpn::keys::kClientCertificate, k_client_ec_pem);
        bed->secrets.secrets[secrets::kPrivateKey] = k_client_ec_key;
        break;
      case Ikev2ServerConfig::Auth::EapPeap:
      case Ikev2ServerConfig::Auth::EapTtls:
      case Ikev2ServerConfig::Auth::EapGtc:
      case Ikev2ServerConfig::Auth::EapMd5:
        set(vpn::keys::kAuth, config.auth == Ikev2ServerConfig::Auth::EapPeap ? "eap-peap" : config.auth == Ikev2ServerConfig::Auth::EapTtls ? "eap-ttls"
                              : config.auth == Ikev2ServerConfig::Auth::EapGtc ? "eap-gtc" : "eap-md5");
        set(vpn::keys::kUser, "alice");
        bed->secrets.secrets[secrets::kPassword] = "Pa55word!";
        break;
    }
  }
  void set(const char* key, const char* value) { CHECK(profile->settings.set(StringView(key), StringView(value))); }
  void unset(const char* key) { (void)profile->settings.set(StringView(key), StringView("")); }
  // Starts the client; true once Up (then the test network is brought up with what it was given).
  bool connect(int max_ms = 30000, IpAddress server_address = IpAddress(Ipv4Address::make(10, 0, 0, 2))) {
    TunnelEnvironment env = bed->environment(*profile, server_address);
    env.locator = locator;
    env.tls_sessions = sessions;
    tunnel = make_ikev2_tunnel(env);
    if (!tunnel) return false;
    bed->client = tunnel.get();
    if (!tunnel->start()) return false;
    bed->run_until([&] { return tunnel->state() == TunnelState::Up || tunnel->state() == TunnelState::Failed || tunnel->state() == TunnelState::Closed; }, max_ms);
    if (tunnel->state() != TunnelState::Up) return false;
    bed->bring_up(tunnel->addresses());
    return true;
  }
  bool logged(const char* text) const {
    for (const std::string& l : bed->logs.lines)
      if (l.find(text) != std::string::npos) return true;
    return false;
  }
  void dump() const {
    for (const std::string& l : bed->logs.lines) std::fprintf(stderr, "    log: %s\n", l.c_str());
    if (tunnel) std::fprintf(stderr, "    state %d error %s: %.*s\n", int(tunnel->state()), tunnel_error_name(tunnel->error()), int(tunnel->error_text().size()),
                             tunnel->error_text().data());
  }
  ~V2() {
    bed->client = nullptr;
    bed->server_poll = nullptr;
    bed->server_send = nullptr;
    tunnel = UniquePointer<IVpnTunnel>();
    server.reset();
  }
};
#define CHECK_UP(v, ...)  \
  do {                    \
    const bool up_ = (v).connect(__VA_ARGS__); \
    CHECK(up_);           \
    if (!up_) {           \
      (v).dump();         \
      return;             \
    }                     \
  } while (0)

static bool has_route(const TunnelAddresses& a, const char* text) {
  IpPrefix want;
  if (!parse_prefix(StringView(text), &want)) return false;
  for (uint32_t i = 0; i < a.route_count; ++i)
    if (a.routes[i] == want) return true;
  return false;
}

static void test_ikev2_eap_full_tunnel() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Eap;
  cfg.cert_pem = k_server_pem;
  cfg.key_pem = k_server_key;
  V2 v(cfg);
  CHECK_UP(v);
  const TunnelAddresses& a = v.tunnel->addresses();
  CHECK(a.ipv4 == Ipv4Address::make(10, 99, 0, 2));
  CHECK(a.ipv6 == Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 2) && a.ipv6_prefix == 64);
  CHECK(a.default_route);
  CHECK(a.dns_count == 2 && a.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 53)));
  CHECK(std::string(a.domain_view().data(), a.domain_view().size()) == "corp.example.test");
  CHECK(a.mtu == 1400);
  CHECK(v.server->eap_rounds == 3 && v.server->client_identity.size() > 0);
  CHECK(v.bed->secrets.identities.empty());   // (the CA vouched for the server: nobody was asked)
  CHECK(!v.tunnel->description().empty());
  // Nothing secret in the log.
  for (const std::string& l : v.bed->logs.lines) CHECK(l.find("Pa55word") == std::string::npos);
  CHECK(v.bed->echo(30000));
  CHECK(v.bed->echo(20000, true));
  CHECK(v.bed->udp_round_trip(1300));
  CHECK(v.tunnel->statistics().packets_received > 0 && v.tunnel->statistics().packets_sent > 0);
  // Tampered and replayed ESP from the server are dropped, and traffic goes on.
  const uint64_t received = v.tunnel->statistics().packets_received;
  v.server->send_tampered_esp();
  v.server->replay_last_esp();
  v.bed->run_until([] { return false; }, 50);
  CHECK(v.tunnel->statistics().packets_received == received);
  CHECK(v.tunnel->state() == TunnelState::Up);
  CHECK(v.bed->echo(3000));
  // A clean stop: DELETE for the IKE SA, answered, then Closed.
  v.tunnel->stop();
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Closed && v.tunnel->error() == TunnelError::None);
  CHECK(v.server->ike_deleted);
}

// EAP-MSCHAPv2 with an expired password (E=648 R=1): the user types a new one twice, it goes to the server in a Change-Password, the
// server's Success proves it, the vault keeps it, and the keys come from it. Two passwords that differ are asked again; none given fails.
static void test_ikev2_eap_password_change() {
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Eap;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    cfg.password_expired = true;
    V2 v(cfg);
    v.bed->secrets.answers["The password for alice has expired. New password:"] = "N3w-Secret";
    v.bed->secrets.answers["The password for alice has expired, and the two passwords typed differed. New password:"] = "N3w-Secret";
    v.bed->secrets.answers["Type the new password again:"] = "N3w-Secret";
    CHECK_UP(v);
    CHECK(v.server->changed_password == "N3w-Secret");
    CHECK(v.bed->secrets.secrets[secrets::kPassword] == "N3w-Secret");
    CHECK(v.bed->secrets.updated.size() == 1 && v.bed->secrets.updated[0] == secrets::kPassword);
    CHECK(v.bed->echo(3000));
    for (const std::string& l : v.bed->logs.lines) CHECK(l.find("N3w-Secret") == std::string::npos);
  }
  {
    // No new password: the sign-in is cancelled.
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Eap;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    cfg.password_expired = true;
    V2 v(cfg);
    CHECK(!v.connect());
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Cancelled);
    CHECK(v.server->changed_password.empty() && v.bed->secrets.updated.empty());
  }
}

// Split DNS (RFC 8598): every INTERNAL_DNS_DOMAIN is kept (a trailing dot dropped, duplicates and the root not), and none without a
// DNS server; INTERNAL_IP4_SUBNET becomes a route.
static void test_ikev2_split_dns() {
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Psk;
    cfg.split = true;
    cfg.more_domains = {"lab.example.test.", "corp.example.test", ".", "eng.example.test"};
    V2 v(cfg);
    CHECK_UP(v);
    const TunnelAddresses& a = v.tunnel->addresses();
    CHECK(a.domain_count() == 3);
    CHECK(std::string(a.domain_at(0).data(), a.domain_at(0).size()) == "corp.example.test");
    CHECK(std::string(a.domain_at(1).data(), a.domain_at(1).size()) == "lab.example.test");
    CHECK(std::string(a.domain_at(2).data(), a.domain_at(2).size()) == "eng.example.test");
    CHECK(a.domain_at(3).empty());
    CHECK(has_route(a, "10.99.0.0/24"));
  }
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Psk;
    cfg.give_dns = false;
    cfg.more_domains = {"lab.example.test"};
    V2 v(cfg);
    CHECK_UP(v);
    CHECK(v.tunnel->addresses().domain_count() == 0 && v.logged("no DNS server"));
  }
}

static void test_ikev2_psk_split() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  cfg.split = true;
  cfg.group = 31;
  cfg.esp_enc = 28;
  cfg.require_cookie = true;
  V2 v(cfg);
  v.set(ipsec::keys::kEsp, "chacha20poly1305,aes256gcm16");
  CHECK_UP(v);
  const TunnelAddresses& a = v.tunnel->addresses();
  CHECK(!a.default_route);
  CHECK(has_route(a, "10.99.0.0/24"));
  CHECK(has_route(a, "fd99::/64"));
  CHECK(v.server->cookies == 1);
  CHECK(v.server->invalid_ke == 1);   // (the client's first KE was ECP-256)
  CHECK(v.bed->echo(30000));
  CHECK(v.bed->echo(5000, true));
}

static void test_ikev2_cbc_natt_fragmented_cert() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Cert;
  cfg.cert_pem = k_server_pem;
  cfg.key_pem = k_server_key;
  cfg.client_ca_pem = k_ca_pem;
  cfg.ike_enc = 12;
  cfg.ike_key_bits = 256;
  cfg.esp_enc = 12;
  cfg.esp_key_bits = 128;
  cfg.group = 14;
  cfg.fragment_auth_response = true;
  cfg.give_ipv6 = false;
  V2 v(cfg);
  v.set(ipsec::keys::kForceEncap, "1");
  v.set(ipsec::keys::kFragmentSize, "576");
  v.set(ipsec::keys::kRequestIpv6, "0");
  v.set(ipsec::keys::kNatKeepalive, "2");
  CHECK_UP(v);
  CHECK(v.server->client_nat);
  CHECK(v.server->client_signed);
  CHECK(v.server->fragments_in >= 2);    // the client's IKE_AUTH with its certificate did not fit in 576 bytes
  CHECK(v.server->fragments_out >= 2);   // and the server's answer came in pieces too
  CHECK(v.tunnel->addresses().ipv6.is_unspecified());
  CHECK(v.bed->echo(30000));
  CHECK(v.logged("NAT"));
}

static void test_ikev2_rekey_under_traffic() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  V2 v(cfg);
  v.set(ipsec::keys::kEspRekeyTime, "4");
  v.set(ipsec::keys::kIkeRekeyTime, "7");
  v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256");   // PFS on rekey
  CHECK_UP(v);
  // Traffic flows while the client rekeys the CHILD SA and the IKE SA, and the server rekeys the CHILD SA from its end.
  int rounds = 0;
  bool server_started = false;
  const uint64_t start = v.bed->steps;   // (a millisecond per step: at most 40 s of traffic)
  while ((v.server->child_rekeys < 3 || v.server->ike_rekeys < 1) && v.bed->steps - start < 40000) {
    CHECK(v.bed->echo(20000));
    if (!server_started && v.server->child_rekeys >= 1) {
      v.server->start_child_rekey();
      server_started = true;
    }
    ++rounds;
  }
  CHECK(v.server->child_rekeys >= 3 && v.server->ike_rekeys >= 1 && v.server->server_rekeys == 1);
  if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "child %d ike %d server %d rounds %d\n", v.server->child_rekeys, v.server->ike_rekeys, v.server->server_rekeys, rounds);
  CHECK(v.tunnel->state() == TunnelState::Up);
  CHECK(v.bed->echo(20000));
  // Liveness checks under the new IKE SA still work.
  v.tunnel->stop();
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Closed);
}

static void test_ikev2_dpd_timeout() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  V2 v(cfg);
  v.set(ipsec::keys::kDpdDelay, "3");
  v.set(ipsec::keys::kDpdTimeout, "12");
  CHECK_UP(v);
  // An idle tunnel: the client checks the server is alive, and it answers.
  v.bed->run_until([&] { return v.server->dpd_answered >= 1; }, 8000);
  CHECK(v.server->dpd_answered >= 1 && v.tunnel->state() == TunnelState::Up);
  v.server->dead = true;
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 40000);
  CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Timeout);
}

static void test_ikev2_wrong_password() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Eap;
  cfg.cert_pem = k_server_pem;
  cfg.key_pem = k_server_key;
  {
    V2 v(cfg);
    v.bed->secrets.secrets[secrets::kPassword] = "wrong";
    CHECK(!v.connect());
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Authentication);
    CHECK(v.server->auth_failures == 1);
  }
  {
    Ikev2ServerConfig p;
    p.auth = Ikev2ServerConfig::Auth::Psk;
    V2 v(p);
    v.bed->secrets.secrets[secrets::kPresharedKey] = "not the key";
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Authentication);   // AUTHENTICATION_FAILED from the server
  }
  {
    // The server's PSK AUTH is wrong (it has a different key from ours) but accepts ours: impossible with one key, so the server is
    // given a client that expects another identity instead.
    Ikev2ServerConfig p;
    p.auth = Ikev2ServerConfig::Auth::Psk;
    V2 v(p);
    v.set(vpn::keys::kRemoteId, "@other.example.test");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::ServerIdentity);
  }
}

static void test_ikev2_server_identity() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Eap;
  cfg.cert_pem = k_rogue_pem;   // self-signed, right name, not from the CA
  cfg.key_pem = k_rogue_key;
  {
    V2 v(cfg);
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::ServerIdentity);
    CHECK(v.server->eap_rounds == 0);   // the password never left
  }
  {
    // No CA in the profile: the user is asked (trust on first use) and says no.
    V2 v(cfg);
    v.unset(vpn::keys::kCaCertificate);
    v.bed->secrets.trust_identities = false;
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::ServerIdentity);
    CHECK(v.bed->secrets.identities.size() == 1);
    CHECK(v.server->eap_rounds == 0);
  }
  {
    // ... and says yes.
    V2 v(cfg);
    v.unset(vpn::keys::kCaCertificate);
    v.bed->secrets.trust_identities = true;
    CHECK_UP(v);
    CHECK(v.bed->secrets.identities.size() == 1 && v.bed->secrets.identities[0].find("vpn.example.test") != std::string::npos);
    CHECK(v.bed->echo(2000));
  }
  {
    // The right CA, but the name the profile expects is not in the certificate.
    Ikev2ServerConfig good = cfg;
    good.cert_pem = k_server_pem;
    good.key_pem = k_server_key;
    V2 v(good);
    v.set(vpn::keys::kRemoteId, "@other.example.test");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::ServerIdentity);
  }
}

static void test_ikev2_tampered_auth_and_retransmit() {
  // A corrupted copy of the IKE_AUTH answer arrives first: it is ignored, and the good one completes the exchange.
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  cfg.tamper_auth_response = true;
  V2 v(cfg);
  CHECK_UP(v);
  CHECK(v.bed->echo(2000));
}

static void test_ikev2_unreachable_and_no_proposal() {
  {
    Ikev2ServerConfig cfg;
    V2 v(cfg);
    v.server->dead = true;
    v.set(ipsec::keys::kRetransmitTimeout, "500");
    v.set(ipsec::keys::kRetransmitTries, "2");
    CHECK(!v.connect(20000));
    CHECK(v.tunnel->state() == TunnelState::Failed);
    CHECK(v.tunnel->error() == TunnelError::Unreachable || v.tunnel->error() == TunnelError::Timeout);
  }
  {
    Ikev2ServerConfig cfg;
    cfg.ike_enc = 12;   // the server wants AES-CBC; the client offers only GCM
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Unsupported);
  }
  {
    // A profile that cannot work: an unknown algorithm.
    Ikev2ServerConfig cfg;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "rot13-md4");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Configuration);
  }
}

// IKE_SA_INIT with Curve448 (RFC 8031, IKEv2 group 32) as the key exchange: offered alone, and taken after the server asks for it with
// INVALID_KE_PAYLOAD.
static void test_ikev2_curve448() {
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Psk;
    cfg.group = 32;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-curve448");
    CHECK_UP(v);
    CHECK(v.logged("Curve448"));
    CHECK(v.bed->echo(20000));
  }
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Psk;
    cfg.group = 32;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-curve25519-curve448");
    CHECK_UP(v);
    CHECK(v.logged("the server prefers Curve448"));
    CHECK(v.bed->echo(20000));
  }
}

static void test_ikev2_server_delete_and_outer_v6() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  V2 v(cfg, true);
  CHECK_UP(v, 30000, IpAddress(v.bed->lan.b.configuration6().link_local));
  CHECK(v.bed->echo(20000));
  CHECK(v.bed->echo(5000, true));
  // The server ends the connection.
  v.server->send_delete_ike();
  v.bed->run_until([&] { return v.tunnel->state() != TunnelState::Up; }, 5000);
  CHECK(v.tunnel->state() == TunnelState::Closed || (v.tunnel->state() == TunnelState::Failed && v.tunnel->error() != TunnelError::None));
}

static void test_ikev2_auth_lifetime() {
  // AUTH_LIFETIME (RFC 4478): the client authenticates again before it runs out, and traffic goes on.
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  cfg.auth_lifetime = 6;
  V2 v(cfg);
  CHECK_UP(v);
  bool reauth = false;
  const int before = v.server->auth_failures;
  v.bed->run_until([&] { return v.bed->logs.lines.size() && v.logged("again"); }, 10000);
  reauth = v.logged("again");
  CHECK(reauth);
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Up && v.server->up; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Up && v.server->auth_failures == before);
  CHECK(v.bed->echo(4000));
}

// ---------------------------------------------------------------- EAP-TLS (RFC 5216, RFC 9190)

// The EAP server's TLS certificate comes from a CA of its own (TestPki); the profile trusts both that CA and the IKE server's.
struct EapPki {
  vpntest::TestRandom random{4242};
  vpntest::TestPki pki, rogue;
  std::string both;
  EapPki() {
    pki.make("vpn.example.test", random, "Test EAP CA");
    rogue.make("vpn.example.test", random, "Rogue EAP CA");
    both = std::string(k_ca_pem) + pki.ca_pem;
  }
};

static Ikev2ServerConfig eap_tls_config(const EapPki& e) {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::EapTls;
  cfg.cert_pem = k_server_pem;
  cfg.key_pem = k_server_key;
  cfg.eap_pki = &e.pki;
  return cfg;
}

static void test_ikev2_eap_tls13() {
  EapPki e;
  Ikev2ServerConfig cfg = eap_tls_config(e);
  cfg.eap_offer_mschap_first = true;   // the client must Nak MS-CHAPv2 and ask for EAP-TLS
  V2 v(cfg);
  v.set(vpn::keys::kCaCertificate, e.both.c_str());
  CHECK_UP(v);
  CHECK(v.server->naks == 1);
  CHECK(v.server->eap_identity == "alice");   // (the certificate's common name)
  CHECK(!v.server->eap_client_certificate.empty());
  CHECK(v.server->eap_tls_fragments_out > 2 && v.server->eap_tls_fragments_in >= 1);   // (the server's flight came in pieces)
  CHECK(v.logged("EAP-TLS"));
  CHECK(v.bed->secrets.identities.empty());
  CHECK(v.bed->echo(20000));
  for (const std::string& l : v.bed->logs.lines) CHECK(l.find("PRIVATE KEY") == std::string::npos);
}

static void test_ikev2_eap_tls12_small_fragments() {
  EapPki e;
  Ikev2ServerConfig cfg = eap_tls_config(e);
  cfg.eap_tls13 = false;
  cfg.eap_tls_fragment = 120;
  V2 v(cfg);
  v.set(vpn::keys::kCaCertificate, e.both.c_str());
  v.set(ipsec::keys::kEapIdentity, "anonymous@example.test");
  CHECK_UP(v);
  CHECK(v.server->eap_identity == "anonymous@example.test");
  CHECK(!v.server->eap_client_certificate.empty());
  CHECK(v.server->eap_tls_fragments_out > 5);
  CHECK(v.bed->echo(20000));
}


static Ikev2ServerConfig tunnel_eap_config(const EapPki& e, Ikev2ServerConfig::Auth auth, bool tls13) {
  Ikev2ServerConfig cfg = eap_tls_config(e);
  cfg.auth = auth;
  cfg.eap_tls13 = tls13;
  return cfg;
}

// PEAPv0 with EAP-MSCHAPv2 and with EAP-GTC inside, over TLS 1.3 and 1.2: the outer identity outside, the real one inside, the Result TLV
// and the cryptobinding (the test server computes it from [MS-PEAP] on its own), the MSK from the Compound Session Key.
static void test_ikev2_eap_peap() {
  EapPki e;
  for (const bool tls13 : {true, false}) {
    for (const bool gtc : {false, true}) {
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, tls13);
      cfg.peap_gtc = gtc;
      cfg.eap_offer_mschap_first = !gtc;   // (the client Naks MS-CHAPv2 outside the tunnel)
      V2 v(cfg);
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      v.set(ipsec::keys::kEapAnonymousIdentity, "anonymous@example.test");
      if (gtc) v.set(ipsec::keys::kEapInner, "gtc");
      v.set(ipsec::keys::kPeapCryptobinding, "1");
      CHECK_UP(v);
      CHECK(v.server->eap_identity == "anonymous@example.test" && v.server->inner_identity == "alice");
      CHECK(v.server->binding_checked);
      CHECK(v.logged(gtc ? "PEAP with EAP-GTC succeeded" : "PEAP with EAP-MSCHAPv2 succeeded"));
      CHECK(v.logged("crypto binding checked"));
      CHECK(v.bed->echo(3000));
      for (const std::string& l : v.bed->logs.lines) CHECK(l.find("Pa55word") == std::string::npos);
    }
  }
  // PEAP-TLS: EAP-TLS inside PEAP with the client certificate (no password asked), over TLS 1.3 and 1.2; the binding's ISK is the
  // inner MSK's first 32 bytes.
  for (const bool tls13 : {true, false}) {
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, tls13);
    cfg.peap_tls = true;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    v.set(ipsec::keys::kEapInner, "tls");
    v.set(vpn::keys::kClientCertificate, k_client_ec_pem);
    v.bed->secrets.secrets[secrets::kPrivateKey] = k_client_ec_key;
    v.bed->secrets.secrets.erase(secrets::kPassword);
    CHECK_UP(v);
    CHECK(!v.server->inner_certificate.empty() && v.server->binding_checked);
    CHECK(v.logged("PEAP with EAP-TLS succeeded") && v.logged("crypto binding checked") && v.logged("; inside: "));
    CHECK(v.bed->echo(3000));
  }
  {
    // ... without a certificate in the profile: a configuration error before anything is sent.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
    cfg.peap_tls = true;
    V2 v(cfg);
    v.set(ipsec::keys::kEapInner, "tls");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Configuration && v.logged("PEAP with EAP-TLS needs a client certificate"));
    // Bad settings: an unknown inner method, PEAP version or PEAPv1 label.
    for (const auto& [key, value] : {std::pair<const char*, const char*>{ipsec::keys::kEapInner, "pap"}, {ipsec::keys::kPeapVersion, "2"},
                                     {ipsec::keys::kPeapV1Label, "ttls"}}) {
      V2 w(tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true));
      w.set(key, value);
      CHECK(!w.connect());
      CHECK(w.tunnel->error() == TunnelError::Configuration);
    }
  }
  {
    // No cryptobinding: the TLS keys are the MSK; a profile that requires the binding refuses the server.
    for (const bool require : {false, true}) {
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
      cfg.peap_cryptobinding = false;
      V2 v(cfg);
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      if (require) v.set(ipsec::keys::kPeapCryptobinding, "1");
      const bool up = v.connect();
      CHECK(up == !require);
      // ([MS-PEAP] 3.2.5.4.7 step 7: a failure Result TLV, then the server's EAP-Failure.)
      if (require) CHECK(v.tunnel->error() == TunnelError::Authentication && v.logged("does not do crypto binding"));
      if (!require) CHECK(v.logged("without crypto binding"));
    }
  }
  {
    // A wrong Compound MAC: someone between relayed the inner method.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, false);
    cfg.peap_bad_binding = true;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Authentication && v.logged("crypto binding does not match"));
  }
  {
    // A Statement of Health request: a mandatory TLV this end does not know; the packet is discarded ([MS-PEAP] 2.2.4), and the sign-in
    // never finishes.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
    cfg.peap_soh = true;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    CHECK(!v.connect());
    CHECK(v.tunnel->state() != TunnelState::Up);
  }
  {
    // A wrong password inside the tunnel.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    v.bed->secrets.secrets[secrets::kPassword] = "wrong";
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Authentication && v.server->auth_failures >= 1);
  }
  {
    // An expired password inside the tunnel: changed there as outside.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
    cfg.password_expired = true;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    v.bed->secrets.answers["The password for alice has expired. New password:"] = "N3w-Secret";
    v.bed->secrets.answers["Type the new password again:"] = "N3w-Secret";
    CHECK_UP(v);
    CHECK(v.server->changed_password == "N3w-Secret" && v.bed->secrets.secrets[secrets::kPassword] == "N3w-Secret");
    CHECK(v.server->binding_checked);
  }
  {
    // The EAP server's certificate from a CA the profile does not trust.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
    cfg.eap_pki = &e.rogue;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    v.bed->secrets.trust_identities = false;
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::ServerIdentity);
  }
}

// EAP-TTLS with PAP and with MS-CHAPv2 (the challenge from the TLS keys, the server's MS-CHAP2-Success checked), TLS 1.3 and 1.2.
static void test_ikev2_eap_ttls() {
  EapPki e;
  for (const bool tls13 : {true, false}) {
    for (const bool pap : {false, true}) {
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapTtls, tls13);
      cfg.ttls_pap = pap;
      V2 v(cfg);
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      v.set(ipsec::keys::kEapAnonymousIdentity, "anonymous@example.test");
      if (pap) v.set(ipsec::keys::kEapInner, "pap");
      CHECK_UP(v);
      CHECK(v.server->eap_identity == "anonymous@example.test" && v.server->ttls_user == "alice");
      if (pap) CHECK(v.server->ttls_password == "Pa55word!");
      CHECK(v.logged(pap ? "EAP-TTLS with PAP succeeded" : "EAP-TTLS with MS-CHAPv2 succeeded"));
      CHECK(v.bed->echo(3000));
      for (const std::string& l : v.bed->logs.lines) CHECK(l.find("Pa55word") == std::string::npos);
    }
    {
      // An expired password: E=648 in MS-CHAP-Error; the new one goes in MS-CHAP2-CPW and MS-CHAP-NT-Enc-PW (RFC 2548), the server's
      // MS-CHAP2-Success proves it, and the vault keeps it.
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapTtls, tls13);
      cfg.password_expired = true;
      V2 v(cfg);
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      v.bed->secrets.answers["The password for alice has expired. New password:"] = "N3w-Secret";
      v.bed->secrets.answers["Type the new password again:"] = "N3w-Secret";
      CHECK_UP(v);
      CHECK(v.server->ttls_password_changes == 1 && v.server->changed_password == "N3w-Secret");
      CHECK(v.bed->secrets.secrets[secrets::kPassword] == "N3w-Secret");
      CHECK(v.logged("MS-CHAP2-CPW") && v.logged("the new password was saved"));
      CHECK(v.bed->echo(3000));
      for (const std::string& l : v.bed->logs.lines) CHECK(l.find("N3w-Secret") == std::string::npos);
    }
    {
      // No new password given: cancelled.
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapTtls, tls13);
      cfg.password_expired = true;
      V2 v(cfg);
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      CHECK(!v.connect());
      CHECK(v.tunnel->error() == TunnelError::Cancelled && v.server->ttls_password_changes == 0);
    }
    {
      // A wrong password: MS-CHAP-Error inside the tunnel.
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapTtls, tls13);
      V2 v(cfg);
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      v.bed->secrets.secrets[secrets::kPassword] = "wrong";
      CHECK(!v.connect());
      CHECK(v.tunnel->error() == TunnelError::Authentication);
    }
  }
  {
    // An inner method the profile does not know.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapTtls, true);
    V2 v(cfg);
    v.set(ipsec::keys::kEapInner, "chap");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Configuration);
  }
}

// EAP-GTC and EAP-MD5 make no keys: the last AUTH payloads use SK_pi / SK_pr (the test server checks them so). GTC's later prompts
// are asked from the user; MD5 runs only when the profile names it.
static void test_ikev2_eap_gtc_md5() {
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::EapGtc;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    cfg.gtc_second_prompt = "Token code:";
    cfg.gtc_second_answer = "123456";
    V2 v(cfg);
    v.bed->secrets.answers["Token code:"] = "123456";
    CHECK_UP(v);
    CHECK(v.server->gtc_rounds == 2);
    CHECK(v.logged("EAP-GTC succeeded (no EAP keys"));
    CHECK(v.bed->echo(3000));
  }
  {
    // The second prompt goes unanswered.
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::EapGtc;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    cfg.gtc_second_prompt = "Token code:";
    V2 v(cfg);
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Cancelled);
  }
  {
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::EapMd5;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    V2 v(cfg);
    CHECK_UP(v);
    CHECK(v.server->md5_rounds == 1);
    CHECK(v.bed->echo(3000));
  }
  {
    // A wrong password.
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::EapMd5;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    V2 v(cfg);
    v.bed->secrets.secrets[secrets::kPassword] = "wrong";
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Authentication);
  }
  {
    // A profile for EAP-MSCHAPv2 never answers EAP-MD5: it asks for its own method.
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::EapMd5;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    V2 v(cfg);
    v.set(vpn::keys::kAuth, "eap-mschapv2");
    CHECK(!v.connect());
    CHECK(v.server->md5_rounds == 0 && v.logged("asking for EAP-MSCHAPv2"));
  }
}

// PEAP's PRF+ (the shared TlsPeer's) and the EAP-TTLS AVP reader: every truncation and every single bit flip of good messages is read or refused, never more.
static void test_ikev2_eap_parsers() {
  using namespace network::vpn::eap;
  // PRF+ is HMAC-SHA1 in counter mode with two zero bytes after the counter.
  uint8_t out[45];
  const uint8_t key[3] = {1, 2, 3}, seed[4] = {9, 8, 7, 6};
  CHECK(peap::prf_plus(ConstByteView(key), ConstByteView(seed), ByteView(out)));
  uint8_t t1[20];
  const uint8_t in1[7] = {9, 8, 7, 6, 1, 0, 0};
  crypto::hmac(crypto::HashKind::Sha1, ConstByteView(key), ConstByteView(in1), t1);
  CHECK(std::memcmp(out, t1, 20) == 0);
  uint8_t in2[27];
  std::memcpy(in2, t1, 20);
  std::memcpy(in2 + 20, seed, 4);
  in2[24] = 2, in2[25] = 0, in2[26] = 0;
  uint8_t t2[20];
  crypto::hmac(crypto::HashKind::Sha1, ConstByteView(key), ConstByteView(in2), t2);
  CHECK(std::memcmp(out + 20, t2, 20) == 0);

  // AVPs: one plain (padded), one with a vendor, one unpadded at the end.
  VpnBed bed;
  ByteBuffer avps(bed.lan.alloc);
  const uint8_t name[5] = {'a', 'l', 'i', 'c', 'e'}, mac[16] = {1};
  CHECK(put_avp(avps, kAvpUserName, 0, true, ConstByteView(name)));
  CHECK(put_avp(avps, kAvpMsChapChallenge, kVendorMicrosoft, true, ConstByteView(mac)));
  CHECK(avps.size() == 16 + 28);
  std::vector<uint8_t> a(avps.view().data(), avps.view().data() + avps.size());
  a.insert(a.end(), {0, 0, 0, 18, 0, 0, 0, 10, 'h', 'i'});   // Reply-Message, its padding left out
  {
    ByteReader r(ConstByteView(a.data(), a.size()));
    Avp avp;
    CHECK(next_avp(r, &avp) == AvpStatus::Ok && avp.code == kAvpUserName && avp.vendor == 0 && avp.data.size() == 5 && (avp.flags & kAvpMandatory));
    CHECK(next_avp(r, &avp) == AvpStatus::Ok && avp.code == kAvpMsChapChallenge && avp.vendor == kVendorMicrosoft && avp.data.size() == 16);
    CHECK(next_avp(r, &avp) == AvpStatus::Ok && avp.code == kAvpReplyMessage && avp.data.size() == 2);
    CHECK(next_avp(r, &avp) == AvpStatus::End);
  }
  auto walk = [](const std::vector<uint8_t>& m, size_t n) {
    ByteReader r(ConstByteView(m.data(), n));
    Avp avp;
    uint64_t seen = 0;
    for (int i = 0; i < 16; ++i) {
      const AvpStatus st = next_avp(r, &avp);
      if (st != AvpStatus::Ok) return st;
      seen += avp.data.size();
      if (avp.data.size() > n) return AvpStatus::Malformed;   // (never more than was given)
    }
    return seen <= n ? AvpStatus::End : AvpStatus::Malformed;
  };
  int truncations_refused = 0;
  for (size_t n = 0; n < a.size(); ++n) truncations_refused += walk(a, n) == AvpStatus::Malformed;
  CHECK(truncations_refused > 0);
  for (size_t bit = 0; bit < a.size() * 8; ++bit) {
    std::vector<uint8_t> m = a;
    m[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
    (void)walk(m, m.size());   // (sanitizers watch the reads)
  }
  // EAP-MD5: MD5(identifier | password | challenge).
  uint8_t digest[16], expected[16];
  const uint8_t challenge[4] = {0xDE, 0xAD, 0xBE, 0xEF};
  CHECK(md5_response(7, StringView("pw").bytes(), ConstByteView(challenge), digest));
  const uint8_t joined[7] = {7, 'p', 'w', 0xDE, 0xAD, 0xBE, 0xEF};
  crypto::hash(crypto::HashKind::Md5, ConstByteView(joined), expected);
  CHECK(std::memcmp(digest, expected, 16) == 0);
}


// EAP-TLS resumption (RFC 9190 2.1.2, RFC 5216 2.1.2): a later sign-in of the profile resumes the session (TLS 1.3 ticket; TLS 1.2
// session ID or ticket) and skips the certificates; a refused resumption falls back to a full handshake; a resumed session the server
// ends with EAP-Failure is forgotten, so the next sign-in is a full one; changed trust settings never resume.
// PEAP over a resumed TLS session (the shared TlsPeer's cache): the inner method again, or fast reconnect ([MS-PEAP] 3.2.5.4.7 step 4:
// the Result and the binding from TK alone) only on a resumed session.
static void test_ikev2_peap_resumption() {
  EapPki e;
  for (const bool tls13 : {true, false}) {
    for (const int fast : {0, 1}) {
      Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, tls13);
      cfg.eap_resumption = true;
      cfg.peap_fast_reconnect = fast;
      V2 v(cfg);
      TlsSessionCache cache(v.bed->lan.alloc);
      v.sessions = &cache;
      v.set(vpn::keys::kCaCertificate, e.both.c_str());
      CHECK_UP(v);
      CHECK(v.server->peap_resumptions == 0 && v.server->peap_fast_reconnects == 0 && v.server->binding_checked);
      v.tunnel->stop();
      v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
      v.bed->logs.lines.clear();
      v.server->inner_identity.clear();
      CHECK(v.connect());
      CHECK(v.server->peap_resumptions == 1 && v.logged("session resumed") && v.server->binding_checked);
      CHECK(v.server->peap_fast_reconnects == fast);
      CHECK(fast ? v.server->inner_identity.empty() && v.logged("(fast reconnect)") : v.server->inner_identity == "alice");
      CHECK(v.bed->echo(3000));
    }
  }
  {
    // Fast reconnect on a session that was not resumed: refused (a failure Result), and the sign-in fails.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapPeap, true);
    cfg.peap_fast_reconnect = 2;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Authentication && v.server->peap_fast_reconnects == 1);
  }
  for (const bool tls13 : {true, false}) {
    // EAP-TTLS resumes too (RFC 9427 2.3), and signs in with its AVPs again.
    Ikev2ServerConfig cfg = tunnel_eap_config(e, Ikev2ServerConfig::Auth::EapTtls, tls13);
    cfg.eap_resumption = true;
    V2 v(cfg);
    TlsSessionCache cache(v.bed->lan.alloc);
    v.sessions = &cache;
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    CHECK_UP(v);
    v.tunnel->stop();
    v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
    v.bed->logs.lines.clear();
    v.server->ttls_user.clear();
    CHECK(v.connect());
    CHECK(v.logged("session resumed") && v.server->ttls_user == "alice");
  }
}

static void test_ikev2_eap_tls_resumption() {
  EapPki e;
  struct Case {
    bool tls13, tickets12;
  };
  for (const Case c : {Case{true, false}, Case{false, false}, Case{false, true}}) {
    Ikev2ServerConfig cfg = eap_tls_config(e);
    cfg.eap_tls13 = c.tls13;
    cfg.eap_tls12_tickets = c.tickets12;
    cfg.eap_resumption = true;
    V2 v(cfg);
    TlsSessionCache cache(v.bed->lan.alloc);
    v.sessions = &cache;
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    auto reconnect = [&]() {
      if (v.tunnel && v.tunnel->state() == TunnelState::Up) {
        v.tunnel->stop();
        v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
      }
      v.bed->logs.lines.clear();
      return v.connect();
    };
    CHECK_UP(v);
    CHECK(v.server->eap_resumptions == 0 && cache.count() >= 1);
    CHECK(reconnect());
    CHECK(v.server->eap_resumptions == 1 && v.logged("session resumed"));
    CHECK(v.bed->echo(3000));
    // The server will not resume: a full handshake, and the certificate checked again.
    v.server->config().eap_refuse_resumption = true;
    CHECK(reconnect());
    CHECK(v.server->eap_resumptions == 1 && !v.logged("session resumed"));
    v.server->config().eap_refuse_resumption = false;
    // A resumed session refused with EAP-Failure: forgotten, and the next sign-in is a full one.
    v.server->config().eap_fail_resumed = true;
    CHECK(!reconnect());
    CHECK(v.tunnel->error() == TunnelError::Authentication && v.logged("resumed EAP-TLS session"));
    v.server->config().eap_fail_resumed = false;
    const int before = v.server->eap_resumptions;
    CHECK(reconnect());
    CHECK(v.server->eap_resumptions == before && !v.logged("session resumed"));
    // Changed trust (another CA list): never resumed.
    v.set(vpn::keys::kCaCertificate, (e.pki.ca_pem + std::string(k_ca_pem)).c_str());
    CHECK(reconnect());
    CHECK(v.server->eap_resumptions == before && !v.logged("session resumed"));
    // And again with the same settings: resumed.
    CHECK(reconnect());
    CHECK(v.server->eap_resumptions == before + 1 && v.logged("session resumed"));
  }
}

static void test_ikev2_eap_tls_failures() {
  EapPki e;
  for (const bool tls13 : {true, false}) {
    // The EAP server's certificate is from a CA the profile does not trust: ServerIdentity.
    Ikev2ServerConfig cfg = eap_tls_config(e);
    cfg.eap_pki = &e.rogue;
    cfg.eap_tls13 = tls13;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::ServerIdentity);
    if (v.tunnel->error() != TunnelError::ServerIdentity) v.dump();
  }
  {
    // TLS 1.3 without the protected success indication: the client does not take EAP-Success for it.
    Ikev2ServerConfig cfg = eap_tls_config(e);
    cfg.eap_skip_indication = true;
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    CHECK(!v.connect());
    CHECK(v.tunnel->state() == TunnelState::Failed);
  }
  {
    // The client's certificate is RSA and the server asks for ECDSA only: the server refuses the handshake.
    Ikev2ServerConfig cfg = eap_tls_config(e);
    V2 v(cfg);
    v.set(vpn::keys::kCaCertificate, e.both.c_str());
    v.set(vpn::keys::kClientCertificate, k_client_rsa_pem);
    v.bed->secrets.secrets[secrets::kPrivateKey] = k_client_rsa_key;
    CHECK(!v.connect());
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() != TunnelError::None);
    CHECK(v.server->eap_client_certificate.empty());
  }
  {
    // No certificate configured: a configuration error before anything is sent.
    Ikev2ServerConfig cfg = eap_tls_config(e);
    V2 v(cfg);
    v.unset(vpn::keys::kClientCertificate);
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Configuration);
  }
}

// ---------------------------------------------------------------- MOBIKE (RFC 4555)

static void move_client(V2& v, uint8_t last) {
  IpConfiguration c = v.bed->lan.a.configuration();
  c.address = Ipv4Address::make(10, 0, 0, last);
  v.bed->lan.a.configure(c);
}

static Ikev2ServerConfig mobike_config() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  cfg.mobike = true;
  return cfg;
}

static void test_ikev2_mobike_address_change() {
  Ikev2ServerConfig cfg = mobike_config();
  cfg.additional_address = true;
  V2 v(cfg);
  CHECK_UP(v);
  CHECK(v.server->client_mobike);
  CHECK(v.logged("MOBIKE"));
  CHECK(v.logged("1 other address"));
  CHECK(v.bed->echo(5000));
  move_client(v, 5);
  CHECK(v.bed->run_until([&] { return v.server->address_updates == 1; }, 10000));
  CHECK(v.server->client_address() == IpAddress(Ipv4Address::make(10, 0, 0, 5)));
  CHECK(v.tunnel->state() == TunnelState::Up);
  CHECK(v.bed->run_until([&] { return v.logged("the connection moved to 10.0.0.5"); }, 2000));
  CHECK(v.bed->echo(10000));
  // The server checks that the client is still there (a return routability check): the COOKIE2 comes back.
  v.server->send_cookie2_check();
  CHECK(v.bed->run_until([&] { return v.server->cookie2_answered == 1; }, 5000));
  // A NAT appears on the next move: ESP goes into UDP.
  v.server->config().mobike_claim_nat = true;
  move_client(v, 6);
  CHECK(v.bed->run_until([&] { return v.server->address_updates == 2; }, 10000));
  CHECK(v.bed->run_until([&] { return v.logged("behind a NAT now"); }, 2000));
  CHECK(v.bed->echo(10000));
  // The manager's path: a tunnel told about another network moves itself.
  CHECK(v.tunnel->network_changed(v.bed->lan.a));
  CHECK(v.bed->run_until([&] { return v.server->address_updates == 3; }, 10000));
  CHECK(v.bed->echo(10000));
  CHECK(v.tunnel->state() == TunnelState::Up);
  if (v.tunnel->state() != TunnelState::Up) v.dump();
}


// ---- IKEv2 over TCP (RFC 9329)

static void test_ikev2_tcp() {
  {
    // tcp=always on a network that blocks UDP: the stream prefix, framed IKE and ESP, no IKE fragments, no NAT keepalives.
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Cert;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    cfg.tcp = cfg.block_udp = true;
    cfg.mobike = true;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "always");
    v.set(ipsec::keys::kNatKeepalive, "1");
    CHECK_UP(v);
    CHECK(v.server->tcp_connections == 1 && v.server->over_tcp() && !v.server->tcp_bad_prefix && v.server->udp_blocked == 0);
    CHECK(v.server->fragments_in == 0);
    CHECK(v.logged("over TCP"));
    CHECK(std::string(v.tunnel->description().data(), v.tunnel->description().size()).find("over TCP") != std::string::npos);
    const int esp_before = v.server->tcp_esp_in;
    CHECK(v.bed->echo(20000));
    CHECK(v.server->tcp_esp_in > esp_before && v.server->esp_out > 0);
    // The connection is reset: the client connects again, says so with an address update (MOBIKE), and traffic flows again.
    const int updates = v.server->address_updates;
    v.server->break_tcp();
    CHECK(v.bed->run_until([&] { return v.server->tcp_connections == 2 && v.server->address_updates > updates; }, 15000));
    CHECK(v.logged("the TCP connection broke"));
    CHECK(v.bed->echo(5000));
    {
      // Frames the client must skip without dropping the connection (3): a length of 2, a NAT keepalive (one 0xFF byte, 5.2), an IKE
      // message too short for a header, ESP too short for its header; then every truncation and a bit flip at every byte of a real ESP
      // packet (refused by its ICV), each its own frame.
      Bytes junk{0, 2, 0, 3, 0xFF, 0, 10, 0, 0, 0, 0, 1, 2, 3, 4, 0, 6, 1, 2, 3, 4};
      const Bytes esp = v.server->last_esp_out;
      CHECK(esp.size() > 20);
      const size_t cut_step = esp.size() / 16 > 7 ? esp.size() / 16 : 7, flip_step = esp.size() / 24 > 5 ? esp.size() / 24 : 5;
      for (size_t n = 1; n < esp.size(); n += cut_step) {
        junk.push_back(static_cast<uint8_t>((n + 2) >> 8));
        junk.push_back(static_cast<uint8_t>(n + 2));
        junk.insert(junk.end(), esp.begin(), esp.begin() + n);
      }
      for (size_t i = 0; i < esp.size(); i += flip_step) {
        Bytes f = esp;
        f[i] ^= static_cast<uint8_t>(1u << (i % 8));
        junk.push_back(static_cast<uint8_t>((f.size() + 2) >> 8));
        junk.push_back(static_cast<uint8_t>(f.size() + 2));
        junk.insert(junk.end(), f.begin(), f.end());
      }
      v.server->send_raw_tcp(junk);
      CHECK(v.bed->echo(5000));
      CHECK(v.server->tcp_connections == 2 && v.tunnel->state() == TunnelState::Up);
    }
    // A length of 0 breaks the stream (3): dropped and opened again.
    v.server->send_bad_tcp_length();
    CHECK(v.bed->run_until([&] { return v.server->tcp_connections == 3; }, 15000));
    CHECK(v.bed->echo(5000));
    CHECK(v.tunnel->state() == TunnelState::Up);
    // Rekeys go over the stream too.
    v.server->start_child_rekey();
    CHECK(v.bed->run_until([&] { return v.server->server_rekeys == 1; }, 10000));
    CHECK(v.bed->echo(5000));
    v.tunnel->stop();
    CHECK(v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000));
    CHECK(v.server->ike_deleted);
  }
  {
    // Without MOBIKE, a new connection is announced with an empty INFORMATIONAL (6.1).
    Ikev2ServerConfig cfg;
    cfg.tcp = cfg.block_udp = true;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "always");
    v.set(ipsec::keys::kMobike, "0");
    CHECK_UP(v);
    const int dpd = v.server->dpd_answered;
    v.server->break_tcp();
    CHECK(v.bed->run_until([&] { return v.server->tcp_connections == 2 && v.server->dpd_answered > dpd; }, 15000));
    CHECK(v.bed->echo(5000));
  }
  {
    // tcp=fallback: UDP first; with no answer after two retransmissions, IKE_SA_INIT again over TCP.
    Ikev2ServerConfig cfg;
    cfg.tcp = cfg.block_udp = true;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "fallback");
    v.set(ipsec::keys::kRetransmitTimeout, "300");
    CHECK_UP(v);
    CHECK(v.server->udp_blocked >= 3 && v.server->tcp_connections == 1 && v.logged("no answer over UDP"));
    CHECK(v.bed->echo(5000));
  }
  {
    // tcp=fallback when UDP works: TCP is never used (5.1: direct ESP or UDP is favoured).
    Ikev2ServerConfig cfg;
    cfg.tcp = true;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "fallback");
    CHECK_UP(v);
    CHECK(v.server->tcp_connections == 0 && !v.server->over_tcp());
  }
  {
    // A server that takes no TCP: the attempt ends.
    Ikev2ServerConfig cfg;
    cfg.block_udp = true;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "always");
    v.set(ipsec::keys::kRetransmitTimeout, "200");
    v.set(ipsec::keys::kRetransmitTries, "3");
    CHECK(!v.connect(60000));
    CHECK(v.tunnel->error() == TunnelError::Unreachable);
  }
  {
    // A bad setting.
    Ikev2ServerConfig cfg;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "sometimes");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Configuration);
  }
  {
    // MOBIKE with tcp=fallback: the network starts blocking UDP; the address update goes unanswered over UDP and is sent again over
    // TCP (7.1), then repeated with NAT detection for the TCP ports.
    Ikev2ServerConfig cfg;
    cfg.tcp = true;
    cfg.mobike = true;
    V2 v(cfg);
    v.set(ipsec::keys::kTcp, "fallback");
    v.set(ipsec::keys::kRetransmitTimeout, "300");
    CHECK_UP(v);
    CHECK(v.server->tcp_connections == 0);
    v.server->config().block_udp = true;
    CHECK(v.tunnel->network_changed(v.bed->lan.a));
    CHECK(v.bed->run_until([&] { return v.server->tcp_connections == 1 && v.server->address_updates >= 2; }, 20000));
    CHECK(v.logged("sending it over TCP"));
    CHECK(v.bed->echo(5000));
    CHECK(v.tunnel->state() == TunnelState::Up);
    // The next network: UDP first again, and it works now.
    v.server->config().block_udp = false;
    const int updates = v.server->address_updates;
    CHECK(v.tunnel->network_changed(v.bed->lan.a));
    CHECK(v.bed->run_until([&] { return v.server->address_updates > updates && !v.server->over_tcp(); }, 20000));
    CHECK(v.bed->echo(5000));
  }
}

// ---- childless IKEv2 (RFC 6023)

static void test_ikev2_childless() {
  {
    // auto with PFS: IKE_AUTH without SA and TS; the first ESP SA in a CREATE_CHILD_SA with its own key exchange.
    Ikev2ServerConfig cfg;
    cfg.childless = cfg.split = true;
    V2 v(cfg);
    v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256");
    CHECK_UP(v);
    CHECK(v.server->childless_auths == 1 && v.server->first_children == 1 && v.server->first_child_group == 19);
    CHECK(v.logged("childless") && v.logged("PFS"));
    CHECK(has_route(v.tunnel->addresses(), "10.99.0.0/24") && !v.tunnel->addresses().default_route);
    CHECK(v.bed->echo(20000));
    // The first ESP SA rekeys as any other.
    v.server->start_child_rekey();
    CHECK(v.bed->run_until([&] { return v.server->server_rekeys == 1; }, 10000));
    CHECK(v.bed->echo(5000));
  }
  {
    // auto without PFS: the usual IKE_AUTH (childless would bring nothing).
    Ikev2ServerConfig cfg;
    cfg.childless = true;
    V2 v(cfg);
    CHECK_UP(v);
    CHECK(v.server->childless_auths == 0 && v.server->first_children == 0);
  }
  {
    // prefer, with EAP: childless after the EAP rounds, no PFS.
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Eap;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    cfg.childless = true;
    V2 v(cfg);
    v.set(ipsec::keys::kChildless, "prefer");
    CHECK_UP(v);
    CHECK(v.server->childless_auths == 1 && v.server->first_children == 1 && v.server->first_child_group == 0);
    CHECK(v.bed->echo(5000));
  }
  {
    // prefer against a server that does not announce it: the usual IKE_AUTH (RFC 6023 2: MUST NOT otherwise).
    Ikev2ServerConfig cfg;
    V2 v(cfg);
    v.set(ipsec::keys::kChildless, "prefer");
    CHECK_UP(v);
    CHECK(v.server->childless_auths == 0);
  }
  {
    // force against a server that does not announce it fails before IKE_AUTH.
    Ikev2ServerConfig cfg;
    V2 v(cfg);
    v.set(ipsec::keys::kChildless, "force");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Unsupported && v.server->auth_failures == 0);
  }
  {
    // A server announcing it while the profile says never: the usual IKE_AUTH.
    Ikev2ServerConfig cfg;
    cfg.childless = true;
    V2 v(cfg);
    v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256");
    v.set(ipsec::keys::kChildless, "never");
    CHECK_UP(v);
    CHECK(v.server->childless_auths == 0);
  }
  {
    // The first CREATE_CHILD_SA is refused: the connection fails with the reason.
    Ikev2ServerConfig cfg;
    cfg.childless = cfg.childless_first_child_refused = true;
    V2 v(cfg);
    v.set(ipsec::keys::kChildless, "force");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Unsupported);
    CHECK(v.tunnel->error_text().find(StringView("NO_PROPOSAL_CHOSEN")) != StringView::npos);
  }
  {
    // A bad setting.
    Ikev2ServerConfig cfg;
    V2 v(cfg);
    v.set(ipsec::keys::kChildless, "maybe");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Configuration);
  }
}

// ---- redirects (RFC 5685)

// What the manager does for a redirected tunnel: names looked up from a table, the moves counted.
struct TestLocator final : IServerLocator {
  INetworkStack* stack = nullptr;
  std::map<std::string, IpAddress> names;
  std::vector<IpAddress> moves;
  bool resolve(StringView name, IpAddress* out) override {
    auto it = names.find(std::string(name.data(), name.size()));
    if (it == names.end()) return false;
    *out = it->second;
    return true;
  }
  INetworkStack* move_server(const IpAddress& server) override {
    moves.push_back(server);
    return stack;
  }
};

// The server's stack takes another address: the gateway the client was sent to.
static void move_server(V2& v, uint8_t last) {
  IpConfiguration c = v.bed->lan.b.configuration();
  c.address = Ipv4Address::make(10, 0, 0, last);
  v.bed->lan.b.configure(c);
}

static Ikev2ServerConfig redirect_config(Ikev2ServerConfig::Redirect where) {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  cfg.redirect = where;
  return cfg;
}

static void test_ikev2_redirect_sa_init() {
  {
    // IKE_SA_INIT answered with REDIRECT: the client goes to 10.0.0.3 with REDIRECTED_FROM 10.0.0.2 and connects there.
    V2 v(redirect_config(Ikev2ServerConfig::Redirect::SaInit));
    TestLocator locator;
    locator.stack = &v.bed->lan.a;
    v.locator = &locator;
    v.server->on_redirect = [&] { move_server(v, 3); };
    CHECK_UP(v);
    CHECK(v.server->redirects_sent == 1 && v.server->sa_inits == 2);
    CHECK(v.server->redirected_from == (Bytes{1, 4, 10, 0, 0, 2}));
    CHECK(!v.server->client_redirect_supported);   // (REDIRECTED_FROM says it instead)
    CHECK(locator.moves.size() == 1 && locator.moves[0] == IpAddress(Ipv4Address::make(10, 0, 0, 3)));
    CHECK(v.logged("redirected the connection to 10.0.0.3"));
    CHECK(v.bed->echo(10000));
  }
  {
    // A REDIRECT whose nonce is not the client's Ni is dropped unseen: the retransmission connects to the same server.
    Ikev2ServerConfig cfg = redirect_config(Ikev2ServerConfig::Redirect::SaInit);
    cfg.redirect_bad_nonce = true;
    V2 v(cfg);
    CHECK_UP(v);
    CHECK(v.server->redirects_sent == 1 && v.server->sa_inits == 2);
    CHECK(v.server->client_redirect_supported && v.server->redirected_from.empty());
    CHECK(!v.logged("redirected"));
  }
  {
    // The profile turns redirects off: REDIRECT_SUPPORTED is not sent, so the server does not redirect.
    V2 v(redirect_config(Ikev2ServerConfig::Redirect::SaInit));
    v.set(ipsec::keys::kRedirect, "0");
    CHECK_UP(v);
    CHECK(v.server->redirects_sent == 0 && !v.server->client_redirect_supported);
  }
}

static void test_ikev2_redirect_auth() {
  {
    // A REDIRECT in the IKE_AUTH answer, after the server's AUTH: the IKE SA is deleted and the client starts over at the new gateway.
    V2 v(redirect_config(Ikev2ServerConfig::Redirect::Auth));
    bool moved = false;
    v.bed->each_step = [&] {
      if (!moved && v.server->ike_deleted) {
        moved = true;
        move_server(v, 3);
      }
    };
    CHECK_UP(v);
    v.bed->each_step = nullptr;
    CHECK(moved && v.server->redirects_sent == 1 && v.server->sa_inits == 2);
    CHECK(v.server->redirected_from == (Bytes{1, 4, 10, 0, 0, 2}));
    CHECK(v.logged("redirected the connection to 10.0.0.3"));
    CHECK(v.bed->echo(10000));
  }
  {
    // EAP: the REDIRECT comes in the first IKE_AUTH answer (with the server's AUTH and no EAP); no IKE SA exists yet to delete.
    Ikev2ServerConfig cfg = redirect_config(Ikev2ServerConfig::Redirect::Auth);
    cfg.auth = Ikev2ServerConfig::Auth::Eap;
    cfg.cert_pem = k_server_pem;
    cfg.key_pem = k_server_key;
    V2 v(cfg);
    v.server->on_redirect = [&] { move_server(v, 3); };
    CHECK_UP(v);
    CHECK(v.server->redirects_sent == 1 && v.server->sa_inits == 2 && v.server->deletes == 0);
    CHECK(v.logged("redirected the connection to 10.0.0.3"));
  }
}

static void test_ikev2_redirect_while_connected() {
  // RFC 5685 5: an INFORMATIONAL REDIRECT is acknowledged, the old SAs are deleted, and the connection is made again at the new gateway.
  V2 v(redirect_config(Ikev2ServerConfig::Redirect::None));
  CHECK_UP(v);
  CHECK(v.bed->echo(5000));
  v.server->send_redirect();
  CHECK(v.bed->run_until([&] { return v.server->ike_deleted; }, 5000));
  move_server(v, 3);
  CHECK(v.bed->run_until([&] { return v.server->sa_inits == 2 && v.server->up && v.tunnel->state() == TunnelState::Up; }, 20000));
  CHECK(v.server->redirected_from == (Bytes{1, 4, 10, 0, 0, 2}));
  CHECK(v.bed->echo(10000));
  if (v.tunnel->state() != TunnelState::Up) v.dump();
}

static void test_ikev2_redirect_names_and_loops() {
  {
    // A gateway named by FQDN, looked up through the locator.
    Ikev2ServerConfig cfg = redirect_config(Ikev2ServerConfig::Redirect::SaInit);
    cfg.redirect_fqdn = "gw2.example.test";
    V2 v(cfg);
    TestLocator locator;
    locator.stack = &v.bed->lan.a;
    locator.names["gw2.example.test"] = IpAddress(Ipv4Address::make(10, 0, 0, 3));
    v.locator = &locator;
    v.server->on_redirect = [&] { move_server(v, 3); };
    CHECK_UP(v);
    CHECK(v.logged("redirected the connection to gw2.example.test (10.0.0.3)"));
    CHECK(locator.moves.size() == 1);
  }
  {
    // A name that cannot be looked up (no locator): Unreachable.
    Ikev2ServerConfig cfg = redirect_config(Ikev2ServerConfig::Redirect::SaInit);
    cfg.redirect_fqdn = "gw2.example.test";
    V2 v(cfg);
    CHECK(!v.connect(10000));
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Unreachable);
  }
  {
    // No network reaches the new gateway: Unreachable.
    V2 v(redirect_config(Ikev2ServerConfig::Redirect::SaInit));
    TestLocator locator;   // (stack null)
    v.locator = &locator;
    CHECK(!v.connect(10000));
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Unreachable);
  }
  {
    // Gateways that keep sending the client back and forth: given up after 5 redirects (RFC 5685 7).
    Ikev2ServerConfig cfg = redirect_config(Ikev2ServerConfig::Redirect::SaInit);
    cfg.redirect_times = 100;
    V2 v(cfg);
    bool at_three = false;
    v.server->on_redirect = [&] {
      at_three = !at_three;
      move_server(v, at_three ? 3 : 2);
    };
    CHECK(!v.connect(30000));
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Protocol);
    CHECK(v.server->redirects_sent == 6);
    CHECK(v.logged("more than 5 times"));
  }
}

// ---- IPComp (RFC 3173, DEFLATE)

static void test_packet_deflate() {
  VpnBed bed;
  allocators::IAllocator& alloc = bed.lan.alloc;
  auto round_trip = [&](const Bytes& in) {
    media::PacketDeflater d;
    ByteBuffer z(alloc), back(alloc);
    if (!d.compress(view(in), &z)) return false;
    if (!media::inflate(z.view(), &back, 65535, true)) return false;
    return back.size() == in.size() && (in.empty() || std::memcmp(back.view().data(), in.data(), in.size()) == 0);
  };
  CHECK(round_trip(Bytes()));
  CHECK(round_trip(Bytes{42}));
  Bytes text;
  for (int i = 0; i < 1400; ++i) text.push_back(static_cast<uint8_t>("the quick brown fox "[i % 20]));
  CHECK(round_trip(text));
  Bytes noise(1400);
  TestRandom r(9);
  r.fill(ByteView(noise.data(), noise.size()));
  CHECK(round_trip(noise));
  Bytes big(media::PacketDeflater::kMaxInput, 7);
  CHECK(round_trip(big));
  {
    // Compressible data shrinks; matches never reach further back than the window (here 2048 bytes: a repeat 3000 bytes back is not used).
    media::PacketDeflater d;
    ByteBuffer z(alloc);
    CHECK(d.compress(view(text), &z) && z.size() < text.size() / 4);
    Bytes far(6000);
    r.fill(ByteView(far.data(), 3000));
    std::memcpy(far.data() + 3000, far.data(), 3000);
    CHECK(d.compress(view(far), &z, 9, 2048) && z.size() > 5000);
    Bytes too_big(media::PacketDeflater::kMaxInput + 1);
    CHECK(!d.compress(view(too_big), &z));
  }
  {
    // Truncated and bit-flipped DEFLATE data is refused or decodes to something; it never reads or writes out of bounds.
    media::PacketDeflater d;
    ByteBuffer z(alloc), back(alloc);
    CHECK(d.compress(view(text), &z));
    const Bytes good(z.view().data(), z.view().data() + z.size());
    for (size_t n = 0; n < good.size(); ++n) {
      back.clear();
      CHECK(!media::inflate(ConstByteView(good.data(), n), &back, 65535, true));
    }
    for (size_t bit = 0; bit < good.size() * 8; ++bit) {
      Bytes bad = good;
      bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      back.clear();
      (void)media::inflate(view(bad), &back, 65535, true);
      CHECK(back.size() <= 65535);
    }
  }
}

static Ikev2ServerConfig ipcomp_config() {
  Ikev2ServerConfig cfg;
  cfg.auth = Ikev2ServerConfig::Auth::Psk;
  cfg.ipcomp = true;
  return cfg;
}

static void test_ikev2_ipcomp() {
  V2 v(ipcomp_config());
  v.set(ipsec::keys::kIpcomp, "1");
  v.set(ipsec::keys::kEspRekeyTime, "4");
  CHECK_UP(v);
  CHECK(v.logged("IPComp DEFLATE"));
  CHECK(v.server->client_cpi() >= 256 && v.server->client_cpi() <= 61439 && v.server->server_cpi() != 0);
  CHECK(v.tunnel->description().contains(StringView("IPComp")));
  // Compressible traffic both ways: large TCP segments go compressed, small ones (ACKs) as they are.
  CHECK(v.bed->echo(30000));
  CHECK(v.bed->udp_round_trip(1200));
  CHECK(v.server->ipcomp_in > 0 && v.server->ipcomp_out > 0 && v.server->ipcomp_bad == 0);
  // Compression survives the client's rekey (a new CPI with the new SA) and the server's.
  const uint16_t first_cpi = v.server->client_cpi();
  CHECK(v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 10000));
  CHECK(v.server->client_cpi() != 0 && v.server->client_cpi() != first_cpi);
  int in = v.server->ipcomp_in, out = v.server->ipcomp_out;
  CHECK(v.bed->echo(20000));
  CHECK(v.server->ipcomp_in > in && v.server->ipcomp_out > out);
  v.set(ipsec::keys::kEspRekeyTime, "0");
  v.server->start_child_rekey();
  CHECK(v.bed->run_until([&] { return v.server->server_rekeys == 1 && v.server->child_rekeys >= 2; }, 10000));
  in = v.server->ipcomp_in;
  out = v.server->ipcomp_out;
  CHECK(v.bed->echo(20000));
  CHECK(v.server->ipcomp_in > in && v.server->ipcomp_out > out && v.server->ipcomp_bad == 0);
  CHECK(v.tunnel->state() == TunnelState::Up);
  if (v.tunnel->state() != TunnelState::Up) v.dump();
}

static void test_ikev2_ipcomp_damaged() {
  V2 v(ipcomp_config());
  v.set(ipsec::keys::kIpcomp, "1");
  CHECK_UP(v);
  CHECK(v.bed->echo(5000));
  // A packet the client will deliver, compressed by hand.
  const TunnelAddresses& a = v.tunnel->addresses();
  Bytes inner(400, 0x11);
  inner[0] = 0x45;
  inner[2] = 400 >> 8;
  inner[3] = 400 & 0xFF;
  inner[8] = 64;
  inner[9] = 17;
  inner[12] = 10, inner[13] = 99, inner[14] = 0, inner[15] = 1;
  std::memcpy(&inner[16], a.ipv4.octets, 4);
  uint32_t sum = 0;
  for (int i = 0; i < 20; i += 2) sum += (uint32_t{inner[i]} << 8) | inner[i + 1];
  sum -= (uint32_t{inner[10]} << 8) | inner[11];
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  inner[10] = static_cast<uint8_t>(~sum >> 8);
  inner[11] = static_cast<uint8_t>(~sum);
  inner[24] = 380 >> 8, inner[25] = 380 & 0xFF;   // UDP length 380 (no checksum)
  inner[26] = inner[27] = 0;
  ByteBuffer z(v.bed->lan.alloc);
  CHECK(media::deflate(view(inner), &z, 6, v.bed->lan.alloc, true));
  const Bytes deflated(z.view().data(), z.view().data() + z.size());
  auto ipcomp = [&](uint16_t cpi, const Bytes& data) {
    Bytes p{4, 0};
    w16(p, cpi);
    append(p, data);
    return p;
  };
  auto received = [&] { return v.tunnel->statistics().packets_received; };
  auto dropped = [&] { return v.tunnel->statistics().packets_dropped; };
  // Good: delivered.
  uint64_t before = received();
  v.server->send_raw_esp(108, ipcomp(v.server->client_cpi(), deflated));
  CHECK(v.bed->run_until([&] { return received() > before; }, 2000));
  // Another CPI, a header cut short, truncated or damaged DEFLATE data: dropped, and the tunnel goes on.
  uint64_t lost = dropped();
  v.server->send_raw_esp(108, ipcomp(static_cast<uint16_t>(v.server->client_cpi() ^ 1), deflated));
  CHECK(v.bed->run_until([&] { return dropped() > lost; }, 2000));
  lost = dropped();
  v.server->send_raw_esp(108, Bytes{4, 0, 1});
  CHECK(v.bed->run_until([&] { return dropped() > lost; }, 2000));
  lost = dropped();
  v.server->send_raw_esp(108, ipcomp(v.server->client_cpi(), Bytes(deflated.begin(), deflated.begin() + deflated.size() / 2)));
  CHECK(v.bed->run_until([&] { return dropped() > lost; }, 2000));
  for (size_t bit = 0; bit < deflated.size() * 8; bit += 7) {
    Bytes bad = deflated;
    bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    v.server->send_raw_esp(108, ipcomp(v.server->client_cpi(), bad));
    v.bed->run_until([] { return false; }, 2);
  }
  // A compressed packet that inflates to something other than IPv4 or IPv6: dropped.
  lost = dropped();
  Bytes wrong = ipcomp(v.server->client_cpi(), deflated);
  wrong[0] = 17;
  v.server->send_raw_esp(108, wrong);
  CHECK(v.bed->run_until([&] { return dropped() > lost; }, 2000));
  CHECK(v.tunnel->state() == TunnelState::Up);
  CHECK(v.bed->echo(5000));
}


static void test_lzs() {
  VpnBed bed;
  allocators::IAllocator& alloc = bed.lan.alloc;
  auto decode = [&](const Bytes& in, Bytes* out) {
    ByteBuffer b(alloc);
    if (!media::lzs_decompress(view(in), &b, 65535)) return false;
    out->assign(b.view().data(), b.view().data() + b.size());
    return true;
  };
  auto encode = [&](const Bytes& in) {
    media::LzsCompressor c;
    ByteBuffer b(alloc);
    CHECK(c.compress(view(in), &b));
    return Bytes(b.view().data(), b.view().data() + b.size());
  };
  // Vectors worked out by hand from the grammar of RFC 2395 2.2.
  //   10 x 'A': literal 'A' (0 01000001), match offset 1 length 9 (1 1 0000001 1111 0001), end marker (110000000), padding.
  const Bytes ten(10, 'A');
  const Bytes ten_lzs{0x20, 0xE0, 0x7C, 0x70, 0x00};
  CHECK(encode(ten) == ten_lzs);
  Bytes out;
  CHECK(decode(ten_lzs, &out) && out == ten);
  //   30 x 'A': the match is 29 long: 1111 1111 0110 (8 + 15 + 6).
  const Bytes thirty(30, 'A');
  const Bytes thirty_lzs{0x20, 0xE0, 0x7F, 0xDB, 0x00};   // 0 01000001 1 10000001 1111 1111 0110 110000000, then 0 (padding)
  CHECK(encode(thirty) == thirty_lzs && Ikev2Server::lzs_encode(thirty) == thirty_lzs);
  CHECK(decode(thirty_lzs, &out) && out == thirty);
  //   An 11-bit offset: "ab", 200 other bytes, "ab" again: 1 0 00011001010 (202) 00 (length 2).
  Bytes far{'a', 'b'};
  for (int i = 0; i < 200; ++i) far.push_back(static_cast<uint8_t>(i < 100 ? 'x' + i % 3 : 'q' + i % 5));   // (no 'a' or 'b')
  far.push_back('a');
  far.push_back('b');
  CHECK(decode(encode(far), &out) && out == far);
  CHECK(Ikev2Server::lzs_decode(encode(far), &out) && out == far);
  // Both ways against the separate coder of the test server, on text, noise, long runs and the empty message.
  Bytes text;
  for (int i = 0; i < 1400; ++i) text.push_back(static_cast<uint8_t>("an IPComp test packet, LZS "[i % 27]));
  Bytes noise(1400);
  TestRandom r(4);
  r.fill(ByteView(noise.data(), noise.size()));
  Bytes runs;
  for (int i = 0; i < 3000; ++i) runs.push_back(static_cast<uint8_t>(i / 300));
  Bytes mixed = text;
  append(mixed, noise);
  append(mixed, text);
  for (const Bytes* in : std::initializer_list<const Bytes*>{&text, &noise, &runs, &mixed, &ten}) {
    const Bytes ours = encode(*in);
    CHECK(Ikev2Server::lzs_decode(ours, &out) && out == *in);
    CHECK(decode(Ikev2Server::lzs_encode(*in), &out) && out == *in);
    CHECK(decode(ours, &out) && out == *in);
  }
  CHECK(encode(Bytes()) == (Bytes{0xC0, 0x00}));
  CHECK(decode(Bytes{0xC0, 0x00}, &out) && out.empty());
  CHECK(encode(text).size() < text.size() / 4);
  // Malformed input: cut short (no end marker), an 11-bit offset of 0, a match before the start, output past the limit.
  const Bytes good = encode(text);
  for (size_t n = 0; n + 1 < good.size(); ++n) CHECK(!decode(Bytes(good.begin(), good.begin() + n), &out));
  CHECK(!decode(Bytes{0x80, 0x00, 0x00}, &out));   // 1 0 00000000000: offset 0 in the 11-bit form
  CHECK(!decode(Bytes{0xC1, 0x60, 0x00}, &out));   // a match of offset 1 with nothing before it
  {
    ByteBuffer b(alloc);
    CHECK(!media::lzs_decompress(view(encode(thirty)), &b, 20) && b.size() == 0);
  }
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    Bytes bad = good;
    bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    ByteBuffer b(alloc);
    (void)media::lzs_decompress(view(bad), &b, 65535);
    CHECK(b.size() <= 65535);
  }
  {
    media::LzsCompressor c;
    ByteBuffer b(alloc);
    Bytes too_big(media::LzsCompressor::kMaxInput + 1);
    CHECK(!c.compress(view(too_big), &b));
  }
}

static void test_ikev2_ipcomp_lzs() {
  {
    // A server that takes only LZS (as Cisco devices offer it): agreed, both ways, against the server's own coder.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp_transforms = {3};
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    CHECK_UP(v);
    CHECK((v.server->client_ipcomp_offers == std::vector<uint8_t>{2, 3, 4}));
    CHECK(v.server->ipcomp_transform() == 3 && v.logged("IPComp LZS"));
    CHECK(v.bed->echo(30000));
    CHECK(v.bed->udp_round_trip(1200));
    CHECK(v.server->ipcomp_in > 0 && v.server->ipcomp_out > 0 && v.server->ipcomp_bad == 0);
    // Damaged LZS from the server is dropped.
    const uint64_t lost = v.tunnel->statistics().packets_dropped;
    Bytes p{4, 0};
    w16(p, v.server->client_cpi());
    append(p, Bytes{0x20, 0xE0});   // (no end marker)
    v.server->send_raw_esp(108, p);
    CHECK(v.bed->run_until([&] { return v.tunnel->statistics().packets_dropped > lost; }, 2000));
    CHECK(v.tunnel->state() == TunnelState::Up);
  }
  {
    // The profile's order: the server picks from what is offered in IKE_AUTH (DEFLATE, its first); when the server rekeys and offers
    // both, the client takes its own first, LZS.
    V2 v(ipcomp_config());
    v.set(ipsec::keys::kIpcomp, "1");
    v.set(ipsec::keys::kIpcompTransforms, "lzs, deflate");
    CHECK_UP(v);
    CHECK((v.server->client_ipcomp_offers == std::vector<uint8_t>{3, 2}));
    CHECK(v.server->ipcomp_transform() == 2);
    v.server->start_child_rekey();
    CHECK(v.bed->run_until([&] { return v.server->server_rekeys == 1 && v.server->child_rekeys >= 1; }, 10000));
    CHECK(v.server->ipcomp_transform() == 3);
    const int in = v.server->ipcomp_in, out = v.server->ipcomp_out;
    CHECK(v.bed->echo(20000));
    CHECK(v.server->ipcomp_in > in && v.server->ipcomp_out > out && v.server->ipcomp_bad == 0);
  }
  {
    // Only DEFLATE offered: a server that takes only LZS does not compress.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp_transforms = {3};
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    v.set(ipsec::keys::kIpcompTransforms, "deflate");
    CHECK_UP(v);
    CHECK(v.server->client_cpi() == 0);
  }
  {
    // A server that answers with a transform that was not offered (OUI): Protocol.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp_answer_unoffered = true;
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    CHECK(!v.connect(10000));
    CHECK(v.tunnel->error() == TunnelError::Protocol);
  }
  {
    // A method this client does not have: refused before anything is sent.
    V2 v(ipcomp_config());
    v.set(ipsec::keys::kIpcomp, "1");
    v.set(ipsec::keys::kIpcompTransforms, "deflate,oui");
    CHECK(!v.connect(1000));
    CHECK(v.tunnel->error() == TunnelError::Configuration && v.server->sa_inits == 0);
  }
}

// ---- LZJH (RFC 3051: ITU-T V.44, packet method)

// Bits least significant first (V.44 6.6), for messages made by hand.
struct LzjhBits {
  Bytes bytes;
  size_t count = 0;
  LzjhBits& put(uint32_t v, int k) {
    for (int i = 0; i < k; ++i, ++count) {
      if (count % 8 == 0) bytes.push_back(0);
      bytes.back() |= static_cast<uint8_t>(((v >> i) & 1) << (count % 8));
    }
    return *this;
  }
};

static uint32_t next32(TestRandom& r) {
  uint8_t b[4];
  (void)r.fill(ByteView(b, 4));
  return uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
}

static void test_lzjh() {
  VpnBed bed;
  allocators::IAllocator& alloc = bed.lan.alloc;
  media::LzjhDecompressor decompressor;
  auto decode = [&](const Bytes& in, Bytes* out, uint64_t limit = 65535) {
    ByteBuffer b(alloc);
    if (!decompressor.decompress(view(in), &b, limit)) return false;
    out->assign(b.view().data(), b.view().data() + b.size());
    return true;
  };
  media::LzjhCompressor compressor;
  auto encode = [&](const Bytes& in) {
    ByteBuffer b(alloc);
    CHECK(compressor.compress(view(in), &b));
    return Bytes(b.view().data(), b.view().data() + b.size());
  };
  auto text_of = [](const char* t) { return Bytes(t, t + strlen(t)); };
  Bytes out;
  // V.44 Appendix II.1: "ABCDEXABCDEYABCDE", FFH, "AC", then a flush; the octets are those of Table II.1 (ordinals A B C D E X,
  // codeword 4, extension 3, ordinal Y, codeword 10, STEPUP, ordinal FFH in 8 bits, ordinals A C, FLUSH, padding).
  Bytes example = text_of("ABCDEXABCDEYABCDE");
  example.push_back(0xFF);
  append(example, text_of("AC"));
  const Bytes table_ii1{0x82, 0x84, 0x86, 0x88, 0x8A, 0xB0, 0x09, 0x29, 0x5B, 0x29, 0xF8, 0x17, 0x64, 0x68, 0x00};
  CHECK(encode(example) == table_ii1);
  CHECK(Ikev2Server::lzjh_encode(example) == table_ii1);
  CHECK(decode(table_ii1, &out) && out == example);
  CHECK(Ikev2Server::lzjh_decode(table_ii1, &out) && out == example);
  // V.44 Appendix II.2: ten Cs and an X: ordinal C, codeword 4 (the one the decoder has yet to make: 6.4.1 rule 4), extension 7,
  // ordinal X, FLUSH:  0 1100001 | 1 001000 | 01 0 00 0 010 | 0 0001101 | 1 100000, then a 0 (each code least significant bit first).
  const Bytes cx = text_of("CCCCCCCCCCX");
  const Bytes cx_lzjh{0x86, 0x09, 0x41, 0xB0, 0x03};
  CHECK(encode(cx) == cx_lzjh && Ikev2Server::lzjh_encode(cx) == cx_lzjh);
  CHECK(decode(cx_lzjh, &out) && out == cx);
  CHECK(Ikev2Server::lzjh_decode(cx_lzjh, &out) && out == cx);
  // The empty message is a FLUSH alone (1 100000 0); an ETM in the first octet carries the data as it is (Annex B).
  CHECK(encode(Bytes()) == (Bytes{0x03}));
  CHECK(decode(Bytes{0x03}, &out) && out.empty());
  CHECK(decode(Bytes{0x01, 'h', 'i'}, &out) && out == text_of("hi"));
  CHECK(Ikev2Server::lzjh_decode(Bytes{0x01, 'h', 'i'}, &out) && out == text_of("hi"));
  // What follows the FLUSH is padding.
  CHECK(decode(Bytes{0x86, 0x09, 0x41, 0xB0, 0x03, 0xFF, 0x12}, &out) && out == cx);
  // Round trips both ways against the server's separate coder. Codewords past 63 need STEPUPs (7.11.2), long extensions the 8-bit form
  // (Table 4), and the varied words fill the dictionary (1521 codewords), after which matching goes on with what is there (B.1.1).
  Bytes text;
  for (int i = 0; i < 1400; ++i) text.push_back(static_cast<uint8_t>("an IPComp test packet, LZJH: "[i % 29]));
  Bytes noise(1400);
  TestRandom r(5);
  r.fill(ByteView(noise.data(), noise.size()));
  Bytes runs;
  for (int i = 0; i < 3000; ++i) runs.push_back(static_cast<uint8_t>(i / 300));
  Bytes mixed = text;
  append(mixed, noise);
  append(mixed, text);
  Bytes words;
  {
    static const char* const kWords[] = {"tunnel ", "packet ", "gateway ", "address ", "route ", "server ", "client ", "key ",
                                         "proposal ", "child ", "notify ", "payload ", "header ", "cookie ", "nonce ", "lifetime "};
    TestRandom pick(9);
    while (words.size() < 20000) {
      append(words, text_of(kWords[next32(pick) % 16]));
      if (next32(pick) % 7 == 0) words.push_back(static_cast<uint8_t>(next32(pick)));
    }
  }
  Bytes high;   // ordinals above 127 only from the middle on
  for (int i = 0; i < 500; ++i) high.push_back(static_cast<uint8_t>(i < 250 ? 'a' + i % 7 : 0x80 + i % 50));
  const Bytes one{'x'}, two{0xEE, 0xEE};
  for (const Bytes* in : std::initializer_list<const Bytes*>{&text, &noise, &runs, &mixed, &words, &high, &example, &cx, &one, &two}) {
    const Bytes ours = encode(*in);
    CHECK(decode(ours, &out) && out == *in);
    CHECK(Ikev2Server::lzjh_decode(ours, &out) && out == *in);
    const Bytes theirs = Ikev2Server::lzjh_encode(*in);
    CHECK(decode(theirs, &out) && out == *in);
  }
  CHECK(encode(text).size() < text.size() / 8);
  CHECK(encode(runs).size() < 100);
  CHECK(encode(words).size() < words.size() / 2);
  CHECK(encode(noise).size() > noise.size());   // (incompressible: IPComp sends such a packet as it is)
  // The largest input; one byte more is refused.
  {
    Bytes biggest(media::LzjhCompressor::kMaxInput);
    for (size_t i = 0; i < biggest.size(); ++i) biggest[i] = static_cast<uint8_t>(i * 7 / 13);
    CHECK(decode(encode(biggest), &out) && out == biggest);
    ByteBuffer b(alloc);
    const Bytes too_big(media::LzjhCompressor::kMaxInput + 1);
    CHECK(!compressor.compress(view(too_big), &b));
  }
  // The output bound: exactly enough passes; one byte less fails and leaves the buffer as it was.
  {
    const Bytes z = encode(text);
    CHECK(decode(z, &out, text.size()) && out == text);
    CHECK(!decode(z, &out, text.size() - 1));
    ByteBuffer b(alloc);
    CHECK(b.put8(0x55));
    CHECK(!decompressor.decompress(view(z), &b, 100) && b.size() == 1 && b.view()[0] == 0x55);
    CHECK(decompressor.decompress(view(z), &b, text.size()) && b.size() == text.size() + 1 && b.view()[0] == 0x55);
    CHECK(!decode(Bytes{0x01, 'h', 'i'}, &out, 1));   // (data after ETM counts too)
  }
  // Malformed messages. Cut short anywhere before the FLUSH:
  const Bytes good = encode(text);
  for (size_t n = 0; n + 1 < good.size(); ++n) CHECK(!decode(Bytes(good.begin(), good.begin() + n), &out));
  auto both_refuse = [&](const LzjhBits& m) { return !decode(m.bytes, &out) && !Ikev2Server::lzjh_decode(m.bytes, &out); };
  auto both_give = [&](const LzjhBits& m, const Bytes& want) {
    Bytes theirs;
    return decode(m.bytes, &out) && out == want && Ikev2Server::lzjh_decode(m.bytes, &theirs) && theirs == want;
  };
  //   a codeword the decoder has not made: 4 first (C1 is 4, but no string is being made), 5 after one ordinal (C1 is 4)
  CHECK(both_refuse(LzjhBits().put(1, 1).put(4, 6).put(1, 1).put(1, 6)));
  CHECK(both_refuse(LzjhBits().put(0, 1).put('A', 7).put(1, 1).put(5, 6).put(1, 1).put(1, 6)));
  //   4 (C1) after an ordinal is "AA" (rule 4); after an extension C1 names nothing being made
  CHECK(both_give(LzjhBits().put(0, 1).put('A', 7).put(1, 1).put(4, 6).put(1, 1).put(1, 6), text_of("AAA")));
  CHECK(both_refuse(LzjhBits().put(0, 1).put('A', 7).put(1, 1).put(4, 6).put(0b10, 2).put(1, 1).put(1, 1).put(6, 6).put(1, 1).put(1, 6)));
  //   ETM after the first code
  CHECK(both_refuse(LzjhBits().put(0, 1).put('A', 7).put(1, 1).put(0, 6).put(0, 1).put('B', 8)));
  //   a second STEPUP for ordinals (8 bits already)
  CHECK(both_refuse(LzjhBits().put(1, 1).put(2, 6).put(0, 1).put(0xC8, 8).put(1, 1).put(2, 6).put(0, 1).put(0x41, 8).put(1, 1).put(1, 6)));
  {
    //   codewords widened past 11 bits (six STEPUPs); five are allowed
    LzjhBits m;
    for (int w = 6; w < 12; ++w) m.put(1, 1).put(2, w);
    m.put(1, 1).put(1, 12);
    CHECK(both_refuse(m));
    LzjhBits ok;
    ok.put(0, 1).put('a', 7);
    for (int w = 6; w < 11; ++w) ok.put(1, 1).put(2, w);
    ok.put(1, 1).put(1, 11);
    CHECK(both_give(ok, text_of("a")));
  }
  //   extensions: 'x', codeword 4 ("xx"), extension 253 makes 255 (allowed: "x" and 255 more); then codeword 5 (255 long) and any extension is too long;
  //   an extension of 254 never fits
  CHECK(both_give(LzjhBits().put(0, 1).put('x', 7).put(1, 1).put(4, 6).put(0b10, 2).put(0b1000, 4).put(253 - 13, 8).put(1, 1).put(1, 6),
                  Bytes(256, 'x')));
  CHECK(both_refuse(LzjhBits()
                        .put(0, 1).put('x', 7).put(1, 1).put(4, 6).put(0b10, 2).put(0b1000, 4).put(253 - 13, 8)
                        .put(1, 1).put(5, 6).put(0b10, 2).put(1, 1).put(1, 1).put(1, 6)));
  CHECK(both_refuse(LzjhBits().put(0, 1).put('x', 7).put(1, 1).put(4, 6).put(0b10, 2).put(0b1000, 4).put(254 - 13, 8).put(1, 1).put(1, 6)));
  //   REINIT empties the dictionary: 'a' 'b' (string 4 "ab"), REINIT, then 4 is unknown again; ordinals go on
  CHECK(both_refuse(LzjhBits().put(0, 1).put('a', 7).put(0, 1).put('b', 7).put(1, 1).put(3, 6).put(1, 1).put(4, 6).put(1, 1).put(1, 6)));
  CHECK(both_give(LzjhBits().put(0, 1).put('a', 7).put(0, 1).put('b', 7).put(1, 1).put(3, 6).put(0, 1).put('c', 7).put(1, 1).put(1, 6),
                  text_of("abc")));
  // Every single-bit flip of good messages: decoded or refused, never past the bound, and both decoders agree.
  for (const Bytes* in : std::initializer_list<const Bytes*>{&text, &mixed, &words}) {
    const Bytes z = encode(*in);
    const size_t step = in == &text ? 1 : 5;
    for (size_t bit = 0; bit < z.size() * 8; bit += step) {
      Bytes bad = z;
      bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      Bytes theirs;
      const bool ours_ok = decode(bad, &out, 30000);
      const bool theirs_ok = Ikev2Server::lzjh_decode(bad, &theirs) && theirs.size() <= 30000;
      CHECK(ours_ok == theirs_ok);
      if (ours_ok && theirs_ok) CHECK(out == theirs && out.size() <= 30000);
    }
  }
  // Random junk: never past the bound, and the buffer untouched when refused.
  for (int i = 0; i < 3000; ++i) {
    Bytes junk(1 + next32(r) % 64);
    r.fill(ByteView(junk.data(), junk.size()));
    ByteBuffer b(alloc);
    if (decompressor.decompress(view(junk), &b, 512)) CHECK(b.size() <= 512);
    else CHECK(b.size() == 0);
  }
}

static void test_ikev2_ipcomp_lzjh() {
  {
    // A server that takes only LZJH: agreed, both ways, against the server's own coder.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp_transforms = {4};
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    CHECK_UP(v);
    CHECK((v.server->client_ipcomp_offers == std::vector<uint8_t>{2, 3, 4}));
    CHECK(v.server->ipcomp_transform() == 4 && v.logged("IPComp LZJH"));
    CHECK(v.tunnel->description().contains(StringView("IPComp LZJH")));
    CHECK(v.bed->echo(30000));
    CHECK(v.bed->udp_round_trip(1200));
    CHECK(v.server->ipcomp_in > 0 && v.server->ipcomp_out > 0 && v.server->ipcomp_bad == 0);
    // Damaged LZJH from the server is dropped: no FLUSH; a codeword the decoder has not made.
    for (const Bytes& data : {Bytes{0x82, 0x84}, LzjhBits().put(0, 1).put('A', 7).put(1, 1).put(5, 6).put(1, 1).put(1, 6).bytes}) {
      const uint64_t lost = v.tunnel->statistics().packets_dropped;
      Bytes p{4, 0};
      w16(p, v.server->client_cpi());
      append(p, data);
      v.server->send_raw_esp(108, p);
      CHECK(v.bed->run_until([&] { return v.tunnel->statistics().packets_dropped > lost; }, 2000));
    }
    CHECK(v.tunnel->state() == TunnelState::Up);
    const int in = v.server->ipcomp_in, out = v.server->ipcomp_out;
    CHECK(v.bed->echo(20000));
    CHECK(v.server->ipcomp_in > in && v.server->ipcomp_out > out && v.server->ipcomp_bad == 0);
  }
  {
    // Only LZJH offered (any case), taken by a server that has all three; a rekey the server starts keeps it.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp_transforms = {2, 3, 4};
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    v.set(ipsec::keys::kIpcompTransforms, "LZJH");
    CHECK_UP(v);
    CHECK((v.server->client_ipcomp_offers == std::vector<uint8_t>{4}));
    CHECK(v.server->ipcomp_transform() == 4);
    v.server->start_child_rekey();
    CHECK(v.bed->run_until([&] { return v.server->server_rekeys == 1 && v.server->child_rekeys >= 1; }, 10000));
    CHECK(v.server->ipcomp_transform() == 4);
    const int in = v.server->ipcomp_in, out = v.server->ipcomp_out;
    CHECK(v.bed->echo(20000));
    CHECK(v.server->ipcomp_in > in && v.server->ipcomp_out > out && v.server->ipcomp_bad == 0);
  }
  {
    // Listed twice: refused before anything is sent.
    V2 v(ipcomp_config());
    v.set(ipsec::keys::kIpcomp, "1");
    v.set(ipsec::keys::kIpcompTransforms, "lzjh,deflate,lzjh");
    CHECK(!v.connect(1000));
    CHECK(v.tunnel->error() == TunnelError::Configuration && v.server->sa_inits == 0);
  }
}

static void test_ikev2_ipcomp_not_agreed() {
  {
    // The profile does not ask for compression: the server's support is not used.
    V2 v(ipcomp_config());
    CHECK_UP(v);
    CHECK(v.server->client_cpi() == 0 && !v.logged("IPComp"));
    CHECK(v.bed->echo(10000));
    CHECK(v.server->ipcomp_in == 0 && v.server->ipcomp_out == 0);
  }
  {
    // The server does not take it: plain ESP.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp = false;
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    CHECK_UP(v);
    CHECK(v.server->client_cpi() == 0 && !v.logged("IPComp"));
    CHECK(v.bed->echo(10000));
  }
  {
    // Compression agreed, but the server sends everything uncompressed (allowed, RFC 3173 2.2): it still arrives.
    Ikev2ServerConfig cfg = ipcomp_config();
    cfg.ipcomp_compress = false;
    V2 v(cfg);
    v.set(ipsec::keys::kIpcomp, "1");
    CHECK_UP(v);
    CHECK(v.bed->echo(10000));
    CHECK(v.server->ipcomp_in > 0 && v.server->ipcomp_out == 0);
  }
}

// The server's other addresses (RFC 4555 3.4-3.6): when the address in use stops answering, the request in flight goes to the others in
// turn; the first that answers takes the connection (the manager is told, UPDATE_SA_ADDRESSES with COOKIE2 moves the SAs there).
static void test_ikev2_mobike_server_addresses() {
  {
    Ikev2ServerConfig cfg = mobike_config();
    cfg.additional_address = true;
    cfg.additional_ipv6 = true;
    V2 v(cfg);
    TestLocator locator;
    locator.stack = &v.bed->lan.a;
    v.locator = &locator;
    v.set(ipsec::keys::kDpdDelay, "2");
    v.set(ipsec::keys::kRetransmitTimeout, "300");
    CHECK_UP(v);
    CHECK(v.logged("2 other address(es): 10.0.0.9, fd00::9"));
    CHECK(v.bed->echo(5000));
    // The server is now only at 10.0.0.9.
    move_server(v, 9);
    const int updates = v.server->address_updates;
    CHECK(v.bed->run_until([&] { return v.server->address_updates == updates + 1 && v.logged("the connection moved"); }, 30000));
    CHECK(v.logged("does not answer at 10.0.0.2; trying its other addresses"));
    CHECK(v.logged("the server answers at 10.0.0.9; moving the connection there"));
    CHECK(locator.moves.size() == 1 && locator.moves[0] == IpAddress(Ipv4Address::make(10, 0, 0, 9)));
    CHECK(v.tunnel->state() == TunnelState::Up);
    CHECK(v.bed->echo(10000));
    // A new list from the server replaces the old one; the address left (10.0.0.2) is not on it any more.
    v.server->send_addresses({Bytes{10, 0, 0, 2}});
    CHECK(v.bed->run_until([&] { return v.logged("1 other address(es): 10.0.0.2"); }, 5000));
    // ... and back when 10.0.0.9 goes away.
    move_server(v, 2);
    CHECK(v.bed->run_until([&] { return v.logged("the server answers at 10.0.0.2"); }, 30000));
    CHECK(v.bed->run_until([&] { return v.server->address_updates == updates + 2; }, 10000));
    CHECK(locator.moves.size() == 2 && locator.moves[1] == IpAddress(Ipv4Address::make(10, 0, 0, 2)));
    CHECK(v.bed->echo(10000));
    if (v.tunnel->state() != TunnelState::Up) v.dump();
  }
  {
    // NO_ADDITIONAL_ADDRESSES empties the list: a server that stops answering is then gone (dead peer detection), with nothing tried.
    Ikev2ServerConfig cfg = mobike_config();
    cfg.additional_address = true;
    V2 v(cfg);
    v.set(ipsec::keys::kDpdDelay, "2");
    v.set(ipsec::keys::kDpdTimeout, "6");
    v.set(ipsec::keys::kRetransmitTimeout, "300");
    CHECK_UP(v);
    CHECK(v.logged("1 other address(es): 10.0.0.9"));
    v.server->send_addresses({});
    CHECK(v.bed->run_until([&] { return v.logged("0 other address(es)"); }, 5000));
    v.server->dead = true;
    CHECK(v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 30000));
    CHECK(v.tunnel->error() == TunnelError::Timeout);
    CHECK(!v.logged("trying its other addresses"));
  }
  {
    // Without MOBIKE the list is not used.
    Ikev2ServerConfig cfg = mobike_config();
    cfg.additional_address = true;
    V2 v(cfg);
    v.set(ipsec::keys::kMobike, "0");
    v.set(ipsec::keys::kDpdDelay, "2");
    v.set(ipsec::keys::kDpdTimeout, "6");
    v.set(ipsec::keys::kRetransmitTimeout, "300");
    CHECK_UP(v);
    move_server(v, 9);
    CHECK(v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 30000));
    CHECK(!v.logged("trying its other addresses"));
  }
}

static void test_ikev2_mobike_refused() {
  {
    // The server does not support MOBIKE: a changed address ends the tunnel at once (Unreachable), not at the liveness check.
    Ikev2ServerConfig cfg = mobike_config();
    cfg.mobike = false;
    V2 v(cfg);
    CHECK_UP(v);
    CHECK(!v.tunnel->network_changed(v.bed->lan.a));
    move_client(v, 5);
    CHECK(v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 3000));
    CHECK(v.tunnel->error() == TunnelError::Unreachable);
  }
  {
    // The profile turns MOBIKE off: not offered.
    V2 v(mobike_config());
    v.set(ipsec::keys::kMobike, "0");
    CHECK_UP(v);
    CHECK(!v.server->client_mobike);
    CHECK(!v.tunnel->network_changed(v.bed->lan.a));
  }
  {
    // UNACCEPTABLE_ADDRESSES: Unreachable.
    Ikev2ServerConfig cfg = mobike_config();
    cfg.mobike_refuse = true;
    V2 v(cfg);
    CHECK_UP(v);
    move_client(v, 5);
    CHECK(v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 10000));
    CHECK(v.tunnel->error() == TunnelError::Unreachable);
  }
  {
    // An answer that does not return the client's COOKIE2: Protocol.
    Ikev2ServerConfig cfg = mobike_config();
    cfg.mobike_bad_cookie2 = true;
    V2 v(cfg);
    CHECK_UP(v);
    move_client(v, 5);
    CHECK(v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 10000));
    CHECK(v.tunnel->error() == TunnelError::Protocol);
  }
}

// ---------------------------------------------------------------- L2TP/IPsec channel against the IKEv1 test server

struct V1 {
  std::unique_ptr<VpnBed> bed = std::make_unique<VpnBed>();
  std::unique_ptr<Ikev1Server> server;
  std::unique_ptr<VpnProfile> profile;
  UniquePointer<IDatagramChannel> channel;

  explicit V1(const Ikev1ServerConfig& config) {
    server = std::make_unique<Ikev1Server>(*bed, config);
    bed->server_poll = [this] { server->poll(); };
    bed->each_step = [this] {
      if (channel) channel->poll();
    };
    profile = std::make_unique<VpnProfile>(bed->lan.alloc);
    profile->protocol = VpnProtocol::L2tpIpsec;
    (void)profile->server.assign(StringView("vpn.example.test"));
    if (config.cert_pem) {
      set(vpn::keys::kCaCertificate, k_ca_pem);
      set(vpn::keys::kClientCertificate, k_client_rsa_pem);
      bed->secrets.secrets[secrets::kPrivateKey] = k_client_rsa_key;
    } else {
      bed->secrets.secrets[secrets::kPresharedKey] = config.psk;
    }
  }
  ~V1() {
    bed->each_step = nullptr;
    bed->server_poll = nullptr;
    channel = UniquePointer<IDatagramChannel>();
    server.reset();
  }
  void set(const char* key, const char* value) { CHECK(profile->settings.set(StringView(key), StringView(value))); }
  bool connect(int max_ms = 30000) {
    channel = make_l2tp_ipsec_channel(bed->environment(*profile));
    if (!channel || !channel->start()) return false;
    bed->run_until([&] { return channel->state() != IDatagramChannel::State::Connecting; }, max_ms);
    return channel->state() == IDatagramChannel::State::Ready;
  }
  // A datagram to the server's L2TP port and the server's echo of it back.
  bool round_trip(size_t size) {
    Bytes d(size);
    for (size_t i = 0; i < size; ++i) d[i] = static_cast<uint8_t>(i * 13 + size);
    if (!channel->send(view(d))) return false;
    Bytes got;
    bed->run_until([&] {
      uint8_t buffer[2048];
      uint32_t n = 0;
      if (channel->receive(ByteView(buffer), &n)) got.assign(buffer, buffer + n);
      return !got.empty();
    }, 5000);
    return got == d;
  }
  void dump() const {
    for (const std::string& l : bed->logs.lines) std::fprintf(stderr, "    log: %s\n", l.c_str());
    if (channel) std::fprintf(stderr, "    state %d error %s: %.*s\n", int(channel->state()), tunnel_error_name(channel->error()), int(channel->error_text().size()),
                              channel->error_text().data());
  }
};
#define CHECK_READY(v)          \
  do {                          \
    const bool ready_ = (v).connect(); \
    CHECK(ready_);              \
    if (!ready_) {              \
      (v).dump();               \
      return;                   \
    }                           \
  } while (0)

static void test_l2tp_psk() {
  Ikev1ServerConfig cfg;
  V1 v(cfg);
  CHECK_READY(v);
  CHECK(v.server->transport_mode);
  CHECK(v.round_trip(100));
  CHECK(v.round_trip(1200));
  CHECK(v.server->datagrams_in == 2);
  CHECK(!v.channel->description().empty());
  // Tampered and replayed ESP is dropped.
  v.server->send_tampered_esp();
  v.server->replay_last_esp();
  v.bed->run_until([] { return false; }, 50);
  uint8_t buffer[64];
  uint32_t n = 0;
  CHECK(!v.channel->receive(ByteView(buffer), &n));
  CHECK(v.round_trip(10));
  v.channel->close();
  CHECK(v.channel->state() == IDatagramChannel::State::Closed);
  v.bed->run_until([&] { return v.server->deletes >= 2; }, 2000);
  CHECK(v.server->deletes >= 2);
}

static void test_l2tp_cert_natt() {
  Ikev1ServerConfig cfg;
  cfg.cert_pem = k_server_pem;
  cfg.key_pem = k_server_key;
  cfg.client_ca_pem = k_ca_pem;
  V1 v(cfg);
  v.set(ipsec::keys::kForceEncap, "1");
  v.set(ipsec::keys::kNatKeepalive, "2");
  CHECK_READY(v);
  CHECK(v.server->client_nat && v.server->client_signed && v.server->nat_oa_seen);
  CHECK(v.round_trip(500));
  v.bed->run_until([&] { return v.server->keepalives > 0; }, 4000);
  CHECK(v.server->keepalives > 0);
}

static void test_l2tp_wrong_psk_and_dpd() {
  {
    Ikev1ServerConfig cfg;
    V1 v(cfg);
    v.bed->secrets.secrets[secrets::kPresharedKey] = "wrong key";
    CHECK(!v.connect());
    CHECK(v.channel->state() == IDatagramChannel::State::Failed && v.channel->error() == TunnelError::Authentication);
  }
  {
    Ikev1ServerConfig cfg;
    V1 v(cfg);
    v.set(ipsec::keys::kDpdDelay, "3");
    v.set(ipsec::keys::kDpdTimeout, "10");
    CHECK_READY(v);
    v.bed->run_until([&] { return v.server->dpd_answered > 0; }, 8000);
    CHECK(v.server->dpd_answered > 0);
    v.server->dead = true;
    v.bed->run_until([&] { return v.channel->state() == IDatagramChannel::State::Failed; }, 30000);
    CHECK(v.channel->state() == IDatagramChannel::State::Failed && v.channel->error() == TunnelError::Timeout);
  }
  {
    // A rogue server certificate.
    Ikev1ServerConfig cfg;
    cfg.cert_pem = k_rogue_pem;
    cfg.key_pem = k_rogue_key;
    V1 v(cfg);
    CHECK(!v.connect());
    CHECK(v.channel->error() == TunnelError::ServerIdentity);
  }
}

// ESP with AES-GCM (RFC 4106) in Quick Mode: the default proposal's AES-256-GCM-16, and the 12 and 8-byte ICVs when configured.
static void test_l2tp_gcm() {
  const struct {
    uint8_t transform;
    const char* esp;
    uint16_t key_bits;
    const char* name;
  } cases[] = {{20, nullptr, 256, "AES-256-GCM"}, {19, "aes256gcm12", 256, "AES-256-GCM-12"}, {18, "aes128gcm8,aes128-sha1", 128, "AES-128-GCM-8"}};
  for (const auto& k : cases) {
    Ikev1ServerConfig cfg;
    cfg.esp_transform = k.transform;
    V1 v(cfg);
    if (k.esp) v.set(ipsec::keys::kEsp, k.esp);
    CHECK_READY(v);
    CHECK(v.server->esp_key_bits == k.key_bits && !v.server->esp_auth_attribute);
    CHECK(v.round_trip(100));
    CHECK(v.round_trip(1201));
    const std::string d(v.channel->description().data(), v.channel->description().size());
    CHECK(d.find(k.name) != std::string::npos && d.find("none") == std::string::npos);
    v.server->send_tampered_esp();
    v.bed->run_until([] { return false; }, 50);
    uint8_t buffer[64];
    uint32_t n = 0;
    CHECK(!v.channel->receive(ByteView(buffer), &n));
    CHECK(v.round_trip(3));
  }
  {
    // A server that takes only AES-CBC still gets it when GCM is offered first (the default).
    Ikev1ServerConfig cfg;
    V1 v(cfg);
    CHECK_READY(v);
    CHECK(v.server->esp_key_bits == 256 && v.server->esp_auth_attribute);
    CHECK(v.round_trip(64));
  }
  {
    // ChaCha20-Poly1305 alone: nothing IKEv1 can offer.
    Ikev1ServerConfig cfg;
    V1 v(cfg);
    v.set(ipsec::keys::kEsp, "chacha20poly1305");
    CHECK(!v.connect(5000));
    CHECK(v.channel->state() == IDatagramChannel::State::Failed && v.channel->error() == TunnelError::Configuration);
  }
}

static void test_l2tp_rekey() {
  Ikev1ServerConfig cfg;
  V1 v(cfg);
  v.set(ipsec::keys::kEspRekeyTime, "5");
  v.set(ipsec::keys::kIkeRekeyTime, "9");
  CHECK_READY(v);
  for (int i = 0; i < 30 && (v.server->quick_modes < 3 || v.server->main_modes < 2); ++i) {
    CHECK(v.round_trip(300));
    v.bed->run_until([] { return false; }, 400);
  }
  CHECK(v.server->quick_modes >= 3 && v.server->main_modes >= 2);
  CHECK(v.channel->state() == IDatagramChannel::State::Ready);
  CHECK(v.round_trip(300));
}

static int logged_count(const V1& v, const char* text) {
  int n = 0;
  for (const std::string& l : v.bed->logs.lines) n += l.find(text) != std::string::npos;
  return n;
}
static bool logged(const V1& v, const char* text) {
  for (const std::string& l : v.bed->logs.lines)
    if (l.find(text) != std::string::npos) return true;
  return false;
}

// The server renews the SAs itself: a Main Mode and Quick Modes it starts are answered, the new SAs take over and the old ones go.
static void test_l2tp_server_rekey() {
  for (int variant = 0; variant < 4; ++variant) {
    // 0: PSK, the old IKE SA deleted under itself; 1: PSK, deleted under the new one; 2: certificates over NAT-T; 3: AES-GCM ESP.
    Ikev1ServerConfig cfg;
    if (variant == 2) {
      cfg.cert_pem = k_server_pem;
      cfg.key_pem = k_server_key;
      cfg.client_ca_pem = k_ca_pem;
    }
    if (variant == 3) cfg.esp_transform = 20;
    V1 v(cfg);
    v.server->delete_old_on_new = variant == 1;
    if (variant == 2) v.set(ipsec::keys::kForceEncap, "1");
    CHECK_READY(v);
    CHECK(v.round_trip(200));
    const int client_main_modes = v.server->main_modes;
    for (int round = 0; round < 2; ++round) {
      v.server->start_main_mode();
      v.bed->run_until([&] { return v.server->server_main_modes == round + 1; }, 5000);
      CHECK(v.server->server_main_modes == round + 1);
      CHECK(v.server->client_natt_vid && v.server->responder_nat_d_seen);
      CHECK(v.channel->state() == IDatagramChannel::State::Ready);
      CHECK(v.round_trip(300));
      // A Quick Mode on the new IKE SA: the new ESP SA carries the traffic and the old one is deleted.
      v.server->start_quick_mode();
      // (until the client has the QM3 too: the server takes only the new SA once it sent it)
      v.bed->run_until([&] { return v.server->server_quick_modes == round + 1 && logged_count(v, "the server rekeyed the ESP SA") == round + 1; }, 5000);
      CHECK(v.server->server_quick_modes == round + 1);
      CHECK(v.round_trip(700));
      CHECK(v.round_trip(20));
    }
    if (variant == 3) CHECK(v.server->esp_key_bits == 256 && !v.server->esp_auth_attribute);
    // The client did not start Main Modes of its own, and its liveness checks go over the new SA.
    CHECK(v.server->main_modes == client_main_modes);
    CHECK(logged(v, "the server renewed the IKE SA") && logged(v, "the server deleted the IKE SA it renewed"));
    CHECK(!logged(v, "starting a new one"));
    CHECK(v.server->auth_failures == 0);
    if (variant == 0) {
      v.channel->close();
      v.bed->run_until([&] { return v.server->deletes >= 2; }, 2000);
      CHECK(v.server->deletes >= 2);
    }
  }
  {
    // A server-started Main Mode with another pre-shared key is given up; the connection goes on under the current SAs.
    Ikev1ServerConfig cfg;
    V1 v(cfg);
    CHECK_READY(v);
    v.server->start_main_mode("not the key");
    v.bed->run_until([&] { return logged(v, "new Main Mode was refused"); }, 5000);
    CHECK(logged(v, "new Main Mode was refused"));
    CHECK(v.server->server_main_modes == 0 && v.channel->state() == IDatagramChannel::State::Ready);
    CHECK(v.round_trip(100));
    // And the next one, with the right key, is answered.
    v.server->start_main_mode();
    v.bed->run_until([&] { return v.server->server_main_modes == 1; }, 5000);
    CHECK(v.server->server_main_modes == 1);
    CHECK(v.round_trip(100));
  }
}

// RESPONDER-LIFETIME in an informational exchange after the SAs are up: the client renews them before the shorter lifetimes end.
static void test_l2tp_responder_lifetime() {
  Ikev1ServerConfig cfg;
  V1 v(cfg);
  CHECK_READY(v);
  CHECK(v.round_trip(50));
  const int main_before = v.server->main_modes, quick_before = v.server->quick_modes;
  v.server->send_responder_lifetime(6, true);
  v.server->send_responder_lifetime(4, false);
  v.bed->run_until([&] { return v.server->main_modes > main_before && v.server->quick_modes > quick_before; }, 9000);
  CHECK(logged(v, "shortened the IKE SA's lifetime to 6 s"));
  CHECK(v.server->main_modes > main_before && v.server->quick_modes > quick_before);
  if (v.server->main_modes == main_before || v.server->quick_modes == quick_before) v.dump();
  CHECK(v.channel->state() == IDatagramChannel::State::Ready);
  CHECK(v.round_trip(100));
}

// ---------------------------------------------------------------- additional key exchanges (RFC 9370) in IKE_INTERMEDIATE (RFC 9242)

// The ke<n>_ proposal syntax, the SA payloads with ADDKE transforms both ways, IntAuth's octets, the key exchange methods, and fuzz of the
// SA parser and both choosers over proposals that carry them.
static void test_ikev2_addke_parsers() {
  TestAllocator alloc;
  const char* why = nullptr;
  ProposalList ike;
  CHECK(parse_proposals(StringView("aes256gcm16-prfsha384-ecp384-ke1_mlkem768-ke2_mlkem1024-ke2_none"), ProposalKind::Ike, &ike, &why));
  CHECK(ike.count == 1 && ike.items[0].addke.counts[0] == 1 && ike.items[0].addke.methods[0][0] == 36);
  CHECK(ike.items[0].addke.counts[1] == 2 && ike.items[0].addke.methods[1][0] == 37 && ike.items[0].addke.methods[1][1] == 0);
  CHECK(ike.items[0].addke.any() && !ike.items[0].addke.all_optional() && ike.items[0].addke.allows(1, 0) && !ike.items[0].addke.allows(0, 0));
  CHECK(ike.items[0].addke.allows(4, 0) && !ike.items[0].addke.allows(4, 36) && !ike.items[0].addke.allows(7, 0));
  // A group as an additional key exchange, an ADDKE that is only NONE (not offered), and the names that are refused.
  CHECK(parse_proposals(StringView("aes128gcm16-ecp256-ke3_curve25519-KE1_MLKEM512-ke2_none"), ProposalKind::Ike, &ike, &why));
  CHECK(ike.items[0].addke.counts[2] == 1 && ike.items[0].addke.methods[2][0] == 31 && ike.items[0].addke.methods[0][0] == 35 && ike.items[0].addke.counts[1] == 0);
  CHECK(!parse_proposals(StringView("aes128gcm16-ecp256-ke8_mlkem768"), ProposalKind::Ike, &ike, &why));
  CHECK(!parse_proposals(StringView("aes128gcm16-ecp256-ke1_mlkem999"), ProposalKind::Ike, &ike, &why));
  CHECK(!parse_proposals(StringView("aes128gcm16-ecp256-ke0_mlkem768"), ProposalKind::Ike, &ike, &why));
  // ML-KEM as the main key exchange (draft-ietf-ipsecme-ikev2-mlkem 2.1): IKEv2's IKE and ESP proposals take it, IKEv1's do not.
  CHECK(parse_proposals(StringView("aes128gcm16-ecp256-mlkem768"), ProposalKind::Ike, &ike, &why) && ike.items[0].group_count == 2 &&
        ike.items[0].groups[1] == DhGroup::MlKem768);
  CHECK(parse_proposals(StringView("aes128gcm16-MLKEM512"), ProposalKind::Esp, &ike, &why) && ike.items[0].groups[0] == DhGroup::MlKem512);
  CHECK(!parse_proposals(StringView("aes128-sha1-mlkem768"), ProposalKind::Ike, &ike, &why, true));
  CHECK(ike_group_known(DhGroup::MlKem1024) && !dh_group_known(DhGroup::MlKem1024) && StringView(dh_name(DhGroup::MlKem1024)).equals("ML-KEM-1024"));
  // ESP: additional key exchanges for rekeys with PFS (RFC 9370 2.2.4), which need a group.
  CHECK(!parse_proposals(StringView("aes128gcm16-ke1_mlkem768"), ProposalKind::Esp, &ike, &why));
  CHECK(parse_proposals(StringView("aes128gcm16-ecp256-ke1_mlkem768"), ProposalKind::Esp, &ike, &why) && ike.items[0].addke.methods[0][0] == 36);
  CHECK(!parse_proposals(StringView("aes128-sha1-modp2048-ke1_mlkem768"), ProposalKind::Ike, &ike, &why, true));

  // build_sa: the ADDKE transforms in IKE_SA_INIT, the copy without them when all are optional, none of them in a rekey.
  CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none,aes256gcm16-prfsha256-ecp384-ke1_mlkem1024"), ProposalKind::Ike,
                        &ike, &why));
  ByteBuffer sa(alloc);
  CHECK(ikev2::build_sa(&sa, 1, ike, ConstByteView(), true, true));
  ikev2::ProposalsIn in;
  CHECK(ikev2::parse_sa(sa.view(), &in) && in.count == 3);
  auto count_type = [](const ikev2::ProposalIn& p, uint8_t type) {
    int n = 0;
    for (uint32_t i = 0; i < p.transform_count; ++i) n += p.transforms[i].type == type;
    return n;
  };
  CHECK(count_type(in.items[0], 6) == 2 && count_type(in.items[1], 6) == 0 && count_type(in.items[2], 6) == 1);
  CHECK(in.items[0].number == 1 && in.items[1].number == 2 && in.items[2].number == 3);
  CHECK(ikev2::build_sa(&sa, 1, ike, view(Bytes(8, 1)), true));
  CHECK(ikev2::parse_sa(sa.view(), &in) && in.count == 1 && count_type(in.items[0], 6) == 0);
  ProposalList strict;
  CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp384-ke1_mlkem1024"), ProposalKind::Ike, &strict, &why));
  CHECK(!ikev2::build_sa(&sa, 1, strict, view(Bytes(8, 1)), true));   // (nothing left to offer in a rekey)

  // accept_chosen: what a responder may answer.
  auto answer = [&](const std::vector<std::pair<uint8_t, uint16_t>>& extra, uint16_t group, Suite* s) {
    const Bytes body = Ikev2Server::make_sa_chosen(1, 1, Bytes(), 20, 256, 0, 5, group, true, extra);
    ikev2::ProposalsIn chosen;
    uint8_t spi[8], spi_bytes = 0;
    return ikev2::parse_sa(view(body), &chosen) && ikev2::accept_chosen(chosen, 1, ike, true, s, spi, &spi_bytes, true);
  };
  Suite s;
  CHECK(answer({{6, 36}}, 19, &s) && s.addke[0] == 36 && s.addke_types == 1 && s.has_addke());
  CHECK(answer({{6, 0}}, 19, &s) && s.addke[0] == 0 && !s.has_addke());
  CHECK(answer({}, 19, &s) && !s.has_addke());          // (left out: NONE, which the first proposal allows)
  CHECK(!answer({}, 20, &s));                           // (the second needs ML-KEM-1024)
  CHECK(answer({{6, 37}}, 20, &s) && s.addke[0] == 37);
  CHECK(!answer({{6, 37}}, 19, &s));                    // (a method the proposal did not offer)
  CHECK(!answer({{6, 36}, {6, 0}}, 19, &s));            // (two of one type)
  CHECK(!answer({{6, 36}, {7, 0}}, 19, &s));            // (a type that was not offered)
  CHECK(!answer({{6, 19}}, 19, &s));                    // (the main group again)
  {
    ProposalList two;
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke2_mlkem768"), ProposalKind::Ike, &two, &why));
    const Bytes body = Ikev2Server::make_sa_chosen(1, 1, Bytes(), 20, 256, 0, 5, 19, true, {{6, 36}, {7, 36}});
    ikev2::ProposalsIn chosen;
    uint8_t spi[8], spi_bytes = 0;
    CHECK(ikev2::parse_sa(view(body), &chosen) && !ikev2::accept_chosen(chosen, 1, two, true, &s, spi, &spi_bytes, true));   // (a method twice)
    CHECK(!ikev2::accept_chosen(chosen, 1, two, true, &s, spi, &spi_bytes));   // (none at all outside IKE_SA_INIT)
  }
  // select_proposal (this end as a responder): without ADDKE of its own an optional one is answered with NONE and a required one is
  // skipped; with them the peer's first allowed method is taken, never one that repeats another choice, and only with a key exchange.
  {
    ProposalList ours;
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256"), ProposalKind::Ike, &ours, &why));
    ProposalList peer;
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none"), ProposalKind::Ike, &peer, &why));
    CHECK(ikev2::build_sa(&sa, 1, peer, view(Bytes(8, 1)), true, true));
    ikev2::ProposalsIn pin;
    const ikev2::ProposalIn* chosen = nullptr;
    CHECK(ikev2::parse_sa(sa.view(), &pin) && pin.count == 2 && ikev2::select_proposal(pin, 1, ours, true, &s, &chosen) && chosen == &pin.items[0]);
    CHECK(s.addke_types == 1 && s.addke[0] == 0);
    ByteBuffer back(alloc);
    CHECK(ikev2::build_sa_chosen(&back, 1, chosen->number, s, view(Bytes(8, 2)), true));
    ikev2::ProposalsIn bin;
    CHECK(ikev2::parse_sa(back.view(), &bin) && bin.count == 1 && count_type(bin.items[0], 6) == 1);
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768"), ProposalKind::Ike, &peer, &why));
    CHECK(ikev2::build_sa(&sa, 1, peer, view(Bytes(8, 1)), true, true));
    CHECK(ikev2::parse_sa(sa.view(), &pin) && !ikev2::select_proposal(pin, 1, ours, true, &s, &chosen));
    ProposalList with;
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem1024-ke1_mlkem768-ke2_mlkem768-ke2_none"), ProposalKind::Ike, &with, &why));
    CHECK(ikev2::select_proposal(pin, 1, with, true, &s, &chosen) && s.addke[0] == 36 && s.addke_types == 1 && s.addke[1] == 0);
    CHECK(!ikev2::select_proposal(pin, 1, with, false, &s, &chosen));   // (no key exchange: NONE only)
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_mlkem1024-ke2_mlkem768-ke2_none"), ProposalKind::Ike, &peer, &why));
    CHECK(ikev2::build_sa(&sa, 1, peer, view(Bytes(8, 1)), true, true));
    CHECK(ikev2::parse_sa(sa.view(), &pin) && ikev2::select_proposal(pin, 1, with, true, &s, &chosen));
    CHECK(s.addke[0] == 36 && s.addke[1] == 0 && s.addke_types == 3);   // (ML-KEM-768 is taken by ADDKE1: then NONE)
    CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke2_mlkem768"), ProposalKind::Ike, &peer, &why));
    CHECK(ikev2::build_sa(&sa, 1, peer, view(Bytes(8, 1)), true, true));
    CHECK(ikev2::parse_sa(sa.view(), &pin) && !ikev2::select_proposal(pin, 1, with, true, &s, &chosen));   // (only a repeat is left)
    // ESP: the ADDKEs of a rekey with PFS; in IKE_AUTH (no groups) a proposal goes without them, and an answer may not carry them.
    ProposalList esp;
    CHECK(parse_proposals(StringView("aes256gcm16-ecp256-ke1_mlkem768"), ProposalKind::Esp, &esp, &why));
    CHECK(ikev2::build_sa(&sa, 3, esp, view(Bytes(4, 1)), true, true) && ikev2::parse_sa(sa.view(), &pin) && pin.count == 1 &&
          count_type(pin.items[0], 6) == 1);
    CHECK(ikev2::select_proposal(pin, 3, esp, true, &s, &chosen) && s.addke[0] == 36);
    CHECK(ikev2::build_sa(&sa, 3, esp, view(Bytes(4, 1)), false) && ikev2::parse_sa(sa.view(), &pin) && pin.count == 1 &&
          count_type(pin.items[0], 6) == 0 && count_type(pin.items[0], 4) == 0);
    uint8_t spi[8], spi_bytes = 0;
    const Bytes plain = Ikev2Server::make_sa_chosen(1, 3, Bytes(4, 7), 20, 256, 0, 0, 0, true, {});
    const Bytes with_addke = Ikev2Server::make_sa_chosen(1, 3, Bytes(4, 7), 20, 256, 0, 0, 0, true, {{6, 36}});
    const Bytes rekey = Ikev2Server::make_sa_chosen(1, 3, Bytes(4, 7), 20, 256, 0, 0, 19, true, {{6, 36}});
    const Bytes rekey_none = Ikev2Server::make_sa_chosen(1, 3, Bytes(4, 7), 20, 256, 0, 0, 19, true, {});
    CHECK(ikev2::parse_sa(view(plain), &pin) && ikev2::accept_chosen(pin, 3, esp, false, &s, spi, &spi_bytes, false) && !s.has_addke());
    CHECK(ikev2::parse_sa(view(with_addke), &pin) && !ikev2::accept_chosen(pin, 3, esp, false, &s, spi, &spi_bytes, true));
    CHECK(ikev2::parse_sa(view(rekey), &pin) && ikev2::accept_chosen(pin, 3, esp, true, &s, spi, &spi_bytes, true) && s.addke[0] == 36);
    CHECK(ikev2::parse_sa(view(rekey_none), &pin) && !ikev2::accept_chosen(pin, 3, esp, true, &s, spi, &spi_bytes, true));   // (required)
  }

  // IntAuth's octets (RFC 9242 3.3.2) against a computation from the RFC's text: the header and the Encrypted payload's header with
  // lengths as if only the plaintext were there.
  {
    const Bytes plain = from_hex("000000082400000a0102");   // (any bytes: the inner payloads are not looked at)
    const Bytes header = from_hex("0102030405060708090a0b0c0d0e0f1035202b080000000100000999");
    const Bytes key(32, 0x5a), previous(32, 0x11);
    uint8_t out[64];
    CHECK(ikev2::intermediate_auth(Prf::HmacSha256, view(key), view(previous), view(header), 0x80, 34, view(plain), out));
    Bytes a = header;
    a[16] = 46;
    a[24] = 0, a[25] = 0, a[26] = 0, a[27] = static_cast<uint8_t>(32 + plain.size());
    a.push_back(34);
    a.push_back(0x80);
    a.push_back(0);
    a.push_back(static_cast<uint8_t>(4 + plain.size()));
    CHECK(same(ConstByteView(out, 32), hmac(crypto::HashKind::Sha256, key, ipsectest::cat({previous, a, plain}))));
    CHECK(ikev2::intermediate_auth(Prf::HmacSha256, view(key), ConstByteView(), view(header), 0, 34, view(plain), out));
    a[29] = 0;
    CHECK(same(ConstByteView(out, 32), hmac(crypto::HashKind::Sha256, key, ipsectest::cat({a, plain}))));
    CHECK(!ikev2::intermediate_auth(Prf::HmacSha256, view(key), ConstByteView(), ConstByteView(header.data(), 27), 0, 34, view(plain), out));
    CHECK(!ikev2::intermediate_auth(Prf::HmacSha256, view(key), ConstByteView(), view(header), 0, 34, view(Bytes(0xFFFC, 0)), out));
  }

  // The key exchange methods: ML-KEM against FIPS 203 encapsulation, a group against the other end's DH.
  {
    TestRandom r(5);
    for (uint16_t method : {uint16_t(35), uint16_t(36), uint16_t(37)}) {
      KeyExchange k;
      CHECK(k.generate(method, r) && ke_is_mlkem(method) && ke_method_known(method));
      const crypto::MlKemParameterSet set = method == 35 ? crypto::MlKemParameterSet::MlKem512 : method == 36 ? crypto::MlKemParameterSet::MlKem768
                                                                                                             : crypto::MlKemParameterSet::MlKem1024;
      CHECK(k.public_value().size() == crypto::mlkem_encapsulation_key_size(set) && k.peer_bytes() == crypto::mlkem_ciphertext_size(set) && k.shared_bytes() == 32);
      Bytes ct(crypto::mlkem_ciphertext_size(set)), ss(32), mine(KeyExchange::kMaxSharedBytes);
      CHECK(crypto::mlkem_encaps(set, r, k.public_value(), ByteView(ss.data(), 32), ByteView(ct.data(), ct.size())));
      CHECK(k.complete(view(ct), ByteView(mine.data(), mine.size())) && same(ConstByteView(mine.data(), 32), ss));
      ct[5] ^= 1;   // (implicit rejection: another key, not a failure)
      CHECK(k.complete(view(ct), ByteView(mine.data(), mine.size())) && !same(ConstByteView(mine.data(), 32), ss));
      CHECK(!k.complete(ConstByteView(ct.data(), ct.size() - 1), ByteView(mine.data(), mine.size())));
      CHECK(!k.complete(view(ct), ByteView(mine.data(), 31)));
    }
    KeyExchange d;
    CHECK(d.generate(31, r) && d.public_value().size() == 32 && d.peer_bytes() == 32);
    ServerDh other;
    CHECK(other.generate(31, r));
    Bytes mine(64);
    CHECK(d.complete(view(other.pub), ByteView(mine.data(), mine.size())) && same(ConstByteView(mine.data(), 32), other.shared(bytes(d.public_value()))));
    CHECK(!d.generate(36 + 100, r) && !d.generate(0, r) && d.public_value().empty() && !ke_method_known(38) && !ke_method_known(0));
    CHECK(std::string(ke_method_name(37)) == "ML-KEM-1024" && std::string(ke_method_name(31)) == "Curve25519");
  }

  // Truncations and bit flips of an SA payload with additional key exchanges, through both choosers.
  CHECK(parse_proposals(StringView("aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none-ke2_mlkem1024-ke2_none-ke7_curve25519-ke7_none"), ProposalKind::Ike,
                        &ike, &why));
  CHECK(ikev2::build_sa(&sa, 1, ike, ConstByteView(), true, true));
  mutate(bytes(sa.view()), [&](const Bytes& b) {
    ikev2::ProposalsIn pin;
    if (ikev2::parse_sa(view(b), &pin)) {
      Suite x;
      const ikev2::ProposalIn* chosen = nullptr;
      if (ikev2::select_proposal(pin, 1, ike, true, &x, &chosen)) {
        for (uint32_t t = 0; t < kMaxAdditionalKe; ++t) {
          CHECK(ike.items[0].addke.allows(t, x.addke[t]));
          for (uint32_t u = t + 1; u < kMaxAdditionalKe; ++u) CHECK(x.addke[t] == 0 || x.addke[t] != x.addke[u]);
          CHECK(x.addke[t] != static_cast<uint16_t>(x.group));
        }
      }
      uint8_t spi[8], spi_bytes = 0;
      if (ikev2::accept_chosen(pin, 1, ike, true, &x, spi, &spi_bytes, true))
        for (uint32_t t = 0; t < kMaxAdditionalKe; ++t) CHECK(ike.items[0].addke.allows(t, x.addke[t]));
    }
  });
}

static Ikev2ServerConfig addke_server(std::vector<uint16_t> addke, Ikev2ServerConfig::Auth auth = Ikev2ServerConfig::Auth::Psk) {
  Ikev2ServerConfig cfg;
  cfg.auth = auth;
  cfg.cert_pem = k_server_pem;
  cfg.key_pem = k_server_key;
  cfg.client_ca_pem = k_ca_pem;
  cfg.addke = std::move(addke);
  return cfg;
}

// ML-KEM-768 as the one additional key exchange: one IKE_INTERMEDIATE, then IKE_AUTH (message ID 2) whose AUTH covers it; the keys of
// every later message come from both key exchanges (the server decrypts IKE_AUTH and ESP with its own derivation).
static void test_ikev2_mlkem768() {
  V2 v(addke_server({36}));
  v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
  CHECK_UP(v);
  CHECK(v.server->client_intermediate && v.server->intermediates == 1 && v.server->auth_mid == 2 && v.server->auth_failures == 0);
  CHECK(v.server->client_addke == std::vector<uint16_t>({136}));
  CHECK(v.logged("ECP-256 + ML-KEM-768") && v.logged("additional key exchange 1 (ML-KEM-768) done"));
  CHECK(v.bed->echo(20000));
  CHECK(v.bed->udp_round_trip(1300));
  v.tunnel->stop();
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Closed && v.server->ike_deleted);
}

// ML-KEM-768 and ML-KEM-1024 in two exchanges (the 1568-byte values travel in IKE fragments both ways), with EAP (the AUTH payloads are
// made twice, the last with the MSK); and a group with ML-KEM-512 in types that are not consecutive, with certificates.
static void test_ikev2_mlkem768_1024() {
  {
    V2 v(addke_server({36, 37}, Ikev2ServerConfig::Auth::Eap));
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke2_mlkem1024");
    v.set(ipsec::keys::kFragmentSize, "1000");
    CHECK_UP(v);
    CHECK(v.server->intermediates == 2 && v.server->auth_mid == 3 && v.server->auth_failures == 0 && v.server->eap_rounds > 0);
    CHECK(v.server->fragments_in >= 2 && v.server->fragments_out >= 2);
    CHECK(v.logged("ECP-256 + ML-KEM-768 + ML-KEM-1024") && v.logged("additional key exchange 2 (ML-KEM-1024) done"));
    CHECK(v.bed->echo(20000));
  }
  {
    V2 v(addke_server({35, 0, 31}, Ikev2ServerConfig::Auth::Cert));
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem512-ke3_curve25519-ke2_none");
    CHECK_UP(v);
    CHECK(v.server->intermediates == 2 && v.server->auth_mid == 3 && v.server->client_signed);
    CHECK(v.logged("additional key exchange 3 (Curve25519) done"));
    CHECK(v.bed->echo(20000));
  }
}

// ML-KEM as the main key exchange (draft-ietf-ipsecme-ikev2-mlkem): ML-KEM-512 in IKE_SA_INIT, the IKE SA rekeyed with it both ways,
// ESP rekeys with ML-KEM-768 as their PFS group, the server's too (this end encapsulates).
static void test_ikev2_mlkem_main() {
  {
    Ikev2ServerConfig cfg = addke_server({});
    cfg.group = 35;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-mlkem512");
    v.set(ipsec::keys::kEsp, "aes256gcm16-mlkem768");
    v.set(ipsec::keys::kEspRekeyTime, "4");
    CHECK_UP(v);
    CHECK(v.server->invalid_ke == 0 && v.server->sa_init_groups == std::vector<uint16_t>({35}) && v.logged("ML-KEM-512"));
    CHECK(v.server->sa_init_bytes > 808);
    v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 20000);
    CHECK(v.server->child_rekeys >= 1 && v.server->last_rekey_group == 36 && v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
  }
  Ikev2ServerConfig cfg = addke_server({});
  cfg.group = 35;
  cfg.server_rekey_group = 36;
  V2 v(cfg);
  v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-mlkem512");
  v.set(ipsec::keys::kEsp, "aes256gcm16-mlkem768");
  CHECK_UP(v);
  CHECK(v.bed->echo(20000));
  v.server->start_child_rekey();   // (the server's, ML-KEM-768: this end encapsulates to its key)
  v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 10000);
  CHECK(v.server->child_rekeys == 1 && v.logged("the server rekeyed the ESP SA") && v.bed->echo(20000));
  v.server->start_ike_rekey();     // (the server's IKE SA rekey, ML-KEM-512)
  v.bed->run_until([&] { return v.server->server_ike_rekeys >= 1; }, 10000);
  CHECK(v.server->server_ike_rekeys == 1 && v.logged("the server rekeyed the IKE SA (AES-256-GCM, ML-KEM-512"));
  v.server->start_child_rekey();   // (under the new IKE SA)
  v.bed->run_until([&] { return v.server->child_rekeys >= 2; }, 10000);
  CHECK(v.server->child_rekeys == 2 && v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
  if (g_failures) v.dump();
}

// The client guesses ECP-256; the server wants ML-KEM-512 (INVALID_KE_PAYLOAD) and gets it. Over UDP ML-KEM-1024 stays out of
// IKE_SA_INIT (too large without IP fragmentation, draft 2.1); with only it, tcp = no fails and tcp = fallback goes to TCP at once.
static void test_ikev2_mlkem_sa_init_size() {
  {
    Ikev2ServerConfig cfg = addke_server({});
    cfg.group = 35;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-mlkem512-mlkem1024");
    CHECK_UP(v);
    CHECK(v.server->invalid_ke == 1 && v.logged("the server prefers ML-KEM-512; trying again"));
    CHECK(v.server->sa_init_groups == std::vector<uint16_t>({19, 35}) && v.logged("not offered in IKE_SA_INIT over UDP"));
    CHECK(v.bed->echo(20000));
  }
  {
    Ikev2ServerConfig cfg = addke_server({});
    cfg.group = 37;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-mlkem1024");
    CHECK(!v.connect(10000));
    CHECK(v.tunnel && v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Configuration && v.server->sa_inits == 0);
  }
  {
    Ikev2ServerConfig cfg = addke_server({});
    cfg.group = 37;
    cfg.tcp = true;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-mlkem1024");
    v.set(ipsec::keys::kTcp, "fallback");
    CHECK_UP(v);
    CHECK(v.server->over_tcp() && v.server->udp_blocked == 0 && v.server->sa_init_groups == std::vector<uint16_t>({37}) && v.server->sa_init_bytes > 1568);
    CHECK(v.logged("too large for IKE_SA_INIT over UDP; using TCP") && v.bed->echo(20000));
  }
  {
    // A rekey answer whose ML-KEM ciphertext is one byte short: the IKE SA is deleted (draft 2.2).
    Ikev2ServerConfig cfg = addke_server({});
    V2 v(cfg);
    v.set(ipsec::keys::kEsp, "aes256gcm16-mlkem768");
    v.set(ipsec::keys::kEspRekeyTime, "4");
    CHECK_UP(v);
    v.server->config().tamper_rekey_ke = true;
    v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 20000);
    CHECK(v.tunnel->state() == TunnelState::Failed && v.server->ike_deleted && v.logged("key exchange for an ESP rekey is invalid"));
  }
}

// The server chooses NONE, or leaves the additional key exchanges out, or does not know them at all: the client goes on without them
// exactly when it offered NONE too.
static void test_ikev2_addke_none() {
  {
    V2 v(addke_server({0}));
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none");
    CHECK_UP(v);
    CHECK(v.server->intermediates == 0 && v.server->auth_mid == 1 && v.server->client_addke == std::vector<uint16_t>({136, 100}));
    CHECK(!v.logged("ML-KEM") && v.bed->echo(20000));
  }
  {
    // (ML-KEM required, NONE wanted: no proposal fits)
    V2 v(addke_server({0}));
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Unsupported);
  }
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.addke_omit = true;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none");
    CHECK_UP(v);
    CHECK(v.server->intermediates == 0 && v.bed->echo(20000));
  }
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.addke_omit = true;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Protocol && v.server->intermediates == 0);
  }
}

// A server without IKE_INTERMEDIATE skips the proposals with ADDKE transforms (RFC 9370 2.2.1): the copy without them serves when they
// were optional; when they were not, nothing is chosen. One that chooses them without agreeing to IKE_INTERMEDIATE is refused.
static void test_ikev2_addke_no_intermediate() {
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.intermediate = false;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none");
    CHECK_UP(v);
    CHECK(v.server->intermediates == 0 && v.bed->echo(20000));
  }
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.intermediate = false;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Unsupported);
  }
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.intermediate_notify = false;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.tunnel->error() == TunnelError::Protocol && v.server->intermediates == 0);
  }
  {
    // (no additional key exchange offered: no INTERMEDIATE_EXCHANGE_SUPPORTED either)
    V2 v(addke_server({36}));
    CHECK_UP(v);
    CHECK(!v.server->client_intermediate && v.server->intermediates == 0);
  }
}

// An IKE_INTERMEDIATE answer changed on the way by someone who has the IKE keys (as a quantum computer that broke ECDH would): the
// IntAuth chain in the AUTH payloads differs, so the server refuses the client's AUTH, or (when it lets it pass) the client refuses the
// server's. Malformed answers end the attempt.
static void test_ikev2_addke_tampered() {
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.tamper_intermediate = 1;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.server->intermediates == 1 && v.server->auth_failures == 1);
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Authentication);
  }
  {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.tamper_intermediate = 2;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.server->intermediates == 1 && v.server->auth_failures == 0);
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() != TunnelError::None);
  }
  for (int mode : {3, 4, 5}) {
    Ikev2ServerConfig cfg = addke_server({36});
    cfg.tamper_intermediate = mode;
    V2 v(cfg);
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    CHECK(!v.connect());
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Protocol && !v.server->up);
    CHECK(v.logged(mode == 5 ? "refused the additional key exchange" : "additional key exchange is malformed"));
  }
}

// An IKE SA made with additional key exchanges is rekeyed with them again (RFC 9370 2.2.4): CREATE_CHILD_SA with ECP-256, then one
// IKE_FOLLOWUP_KE for ML-KEM-768 and one for ML-KEM-1024 (fragmented both ways); the new SA's keys come from all three (the server
// decrypts the client's later messages, its delete at the end among them, with its own derivation).
static void test_ikev2_addke_rekey() {
  V2 v(addke_server({36, 37}));
  v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke2_mlkem1024");
  v.set(ipsec::keys::kIkeRekeyTime, "5");
  v.set(ipsec::keys::kFragmentSize, "1280");
  CHECK_UP(v);
  CHECK(v.server->sa_inits == 1 && v.server->intermediates == 2);
  v.bed->run_until([&] { return v.server->ike_rekeys >= 2; }, 30000);
  CHECK(v.server->ike_rekeys >= 2 && v.server->sa_inits == 1 && v.server->followups >= 4 && v.server->state_not_found_sent == 0);
  CHECK(v.server->rekey_addke == std::vector<uint16_t>({36, 37}) && v.tunnel->state() == TunnelState::Up);
  CHECK(v.logged("additional key exchange 2 (ML-KEM-1024) of the IKE rekey done") && v.logged("ECP-256 + ML-KEM-768 + ML-KEM-1024)"));
  CHECK(!v.logged("reauthentication"));
  CHECK(v.bed->echo(20000));
  v.tunnel->stop();
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Closed && v.server->ike_deleted);
}

// ESP with ML-KEM-768 after ECP-256 (PFS): the CHILD SA of IKE_AUTH goes without either; each rekey runs one IKE_FOLLOWUP_KE, and
// KEYMAT = prf+(SK_d, SK(0) | Ni | Nr | SK(1)) on both ends (traffic flows over the new SA).
static void test_ikev2_addke_child_rekey() {
  Ikev2ServerConfig cfg = addke_server({});
  cfg.esp_addke = {36};
  V2 v(cfg);
  v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
  v.set(ipsec::keys::kEspRekeyTime, "4");
  CHECK_UP(v);
  CHECK(v.server->intermediates == 0 && v.bed->echo(20000));
  v.bed->run_until([&] { return v.server->child_rekeys >= 2; }, 30000);
  CHECK(v.server->child_rekeys >= 2 && v.server->followups >= 2 && v.server->rekey_addke == std::vector<uint16_t>({36}));
  CHECK(v.logged("ESP SA rekeyed") && v.logged("PFS ECP-256 + ML-KEM-768") && v.tunnel->state() == TunnelState::Up);
  CHECK(v.bed->echo(20000));
  CHECK(v.bed->udp_round_trip(1300));
}

// A childless IKE_AUTH (RFC 6023) whose first ESP SA, made in a CREATE_CHILD_SA with PFS, also runs ML-KEM-768 in an IKE_FOLLOWUP_KE
// before the connection is up.
static void test_ikev2_addke_childless() {
  Ikev2ServerConfig cfg = addke_server({});
  cfg.esp_addke = {36};
  cfg.childless = true;
  V2 v(cfg);
  v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
  CHECK_UP(v);
  CHECK(v.server->childless_auths == 1 && v.server->first_children == 1 && v.server->first_child_group == 19 && v.server->followups == 1);
  CHECK(v.server->rekey_addke == std::vector<uint16_t>({36}) && v.logged("additional key exchange 1 (ML-KEM-768) of the ESP rekey done"));
  CHECK(v.bed->echo(20000));
  // (and a series the server loses there fails the connection)
  Ikev2ServerConfig lost = cfg;
  lost.followup_lose_state = 1;
  V2 w(lost);
  w.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
  CHECK(!w.connect(20000));
  CHECK(w.tunnel->state() == TunnelState::Failed && w.logged("the additional key exchanges of the first ESP SA failed"));
}

// The server rekeys from its end: the ESP SA with PFS and ML-KEM-512 (this end answers its IKE_FOLLOWUP_KE with the ciphertext), then
// the IKE SA with ML-KEM-768 (the test server does not fragment its requests); the new IKE SA (the server its initiator) carries the next ESP rekey and the delete at the end.
static void test_ikev2_addke_server_rekeys() {
  Ikev2ServerConfig cfg = addke_server({36});
  cfg.esp_addke = {35};
  cfg.server_rekey_group = 19;
  V2 v(cfg);
  v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
  v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem512");
  CHECK_UP(v);
  v.server->start_child_rekey();
  v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 10000);
  CHECK(v.server->child_rekeys == 1 && v.server->followups_answered == 1 && v.server->client_rekey_addke == std::vector<uint16_t>({35}));
  CHECK(v.logged("the server rekeyed the ESP SA") && v.logged(" + ML-KEM-512") && v.bed->echo(20000));
  v.server->start_ike_rekey();
  v.bed->run_until([&] { return v.server->server_ike_rekeys >= 1; }, 10000);
  CHECK(v.server->server_ike_rekeys == 1 && v.server->followups_answered == 2 && v.server->client_rekey_addke == std::vector<uint16_t>({36}));
  CHECK(v.logged("the server rekeyed the IKE SA (") && v.logged("ECP-256 + ML-KEM-768)"));
  v.server->start_child_rekey();
  v.bed->run_until([&] { return v.server->child_rekeys >= 2; }, 10000);
  CHECK(v.server->child_rekeys == 2 && v.server->followups_answered == 3 && v.server->followup_refusals == 0 && v.bed->echo(20000));
  v.tunnel->stop();
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Closed && v.server->ike_deleted);
}

// NONE chosen in a rekey: the IKE SA was made with ML-KEM-768, which this end offered as optional; the server's rekey answer takes NONE,
// so the new SA comes from the CREATE_CHILD_SA alone, with no IKE_FOLLOWUP_KE.
static void test_ikev2_addke_rekey_none() {
  V2 v(addke_server({36}));
  v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768-ke1_none");
  v.set(ipsec::keys::kIkeRekeyTime, "5");
  CHECK_UP(v);
  CHECK(v.server->intermediates == 1);
  v.server->config().addke = {0};
  v.bed->run_until([&] { return v.server->ike_rekeys >= 1 && v.logged("IKE SA rekeyed ("); }, 15000);
  CHECK(v.server->ike_rekeys >= 1 && v.server->followups == 0 && v.server->rekey_addke.empty() && v.tunnel->state() == TunnelState::Up);
  CHECK(v.logged("IKE SA rekeyed (") && !v.logged("of the IKE rekey done"));
  CHECK(v.bed->echo(20000));
  v.tunnel->stop();
  v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Closed; }, 10000);
  CHECK(v.tunnel->state() == TunnelState::Closed && v.server->ike_deleted);
}

// STATE_NOT_FOUND (RFC 9370 2.2.4). As the initiator: the series is dropped and the rekey made again with a new CREATE_CHILD_SA; three
// in a row delete the IKE SA. As the responder: an unknown link, or a series that waited past its time, is answered with it.
static void test_ikev2_addke_state_not_found() {
  {
    V2 v(addke_server({36}));
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    v.set(ipsec::keys::kIkeRekeyTime, "5");
    CHECK_UP(v);
    v.server->config().followup_lose_state = 1;
    v.bed->run_until([&] { return v.server->ike_rekeys >= 1; }, 20000);
    CHECK(v.server->ike_rekeys >= 1 && v.server->state_not_found_sent == 1 && v.tunnel->state() == TunnelState::Up);
    CHECK(v.logged("failed (the server answered STATE_NOT_FOUND); trying again"));
    CHECK(v.bed->echo(20000));
  }
  {
    V2 v(addke_server({36}));
    v.set(ipsec::keys::kIke, "aes256gcm16-prfsha256-ecp256-ke1_mlkem768");
    v.set(ipsec::keys::kIkeRekeyTime, "5");
    CHECK_UP(v);
    v.server->config().followup_lose_state = 3;
    v.bed->run_until([&] { return tunnel_finished(v.tunnel->state()); }, 30000);
    CHECK(v.tunnel->state() == TunnelState::Failed && v.tunnel->error() == TunnelError::Protocol && v.server->state_not_found_sent == 3);
    CHECK(v.logged("giving up") && v.server->ike_deleted && v.server->ike_rekeys == 0);
  }
  {
    Ikev2ServerConfig cfg = addke_server({});
    cfg.esp_addke = {36};
    cfg.server_rekey_group = 19;
    cfg.server_bad_link = true;
    V2 v(cfg);
    v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
    CHECK_UP(v);
    v.server->start_child_rekey();
    v.bed->run_until([&] { return v.server->followup_refusals >= 1; }, 10000);
    CHECK(v.server->followup_refusals == 1 && v.server->last_followup_error == 47 && v.server->child_rekeys == 0);
    CHECK(v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
    // (then a series that is held past 20 seconds: dropped by the client, which answers the late exchange the same way)
    v.server->config().server_bad_link = false;
    v.server->config().server_followup_hold = true;
    v.server->start_child_rekey();
    v.bed->run_until([] { return false; }, 25000);
    v.server->release_followup();
    v.bed->run_until([&] { return v.server->followup_refusals >= 2; }, 10000);
    CHECK(v.server->followup_refusals == 2 && v.server->last_followup_error == 47 && v.server->child_rekeys == 0);
    v.server->config().server_followup_hold = false;
    v.server->start_child_rekey();
    v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 10000);
    CHECK(v.server->child_rekeys == 1 && v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
  }
}

// A tampered KE in IKE_FOLLOWUP_KE: one of the wrong length or of another method from the server ends the series (the rekey is made
// again and works); an ML-KEM encapsulation key that fails FIPS 203 7.2 in the server's own is answered with INVALID_SYNTAX.
static void test_ikev2_addke_followup_tampered() {
  {
    // An ML-KEM ciphertext of the wrong length (FIPS 203 7.3's check): draft-ietf-ipsecme-ikev2-mlkem 2.2 says the IKE SA is deleted.
    Ikev2ServerConfig cfg = addke_server({});
    cfg.esp_addke = {36};
    V2 v(cfg);
    v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
    v.set(ipsec::keys::kEspRekeyTime, "4");
    CHECK_UP(v);
    v.server->config().tamper_followup = 1;
    v.bed->run_until([&] { return v.tunnel->state() == TunnelState::Failed; }, 20000);
    CHECK(v.tunnel->state() == TunnelState::Failed && v.server->ike_deleted && v.logged("ML-KEM ciphertext in IKE_FOLLOWUP_KE has the wrong length"));
  }
  for (int tamper : {2, 3, 4}) {   // (another method, no KE, two KEs)
    Ikev2ServerConfig cfg = addke_server({});
    cfg.esp_addke = {36};
    V2 v(cfg);
    v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
    v.set(ipsec::keys::kEspRekeyTime, "4");
    CHECK_UP(v);
    v.server->config().tamper_followup = tamper;
    v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 20000);
    CHECK(v.server->child_rekeys >= 1 && v.server->followups >= 2 && v.tunnel->state() == TunnelState::Up);
    CHECK(v.logged("failed (the server's key exchange is malformed); trying again") && v.bed->echo(20000));
  }
  Ikev2ServerConfig cfg = addke_server({});
  cfg.esp_addke = {36};
  cfg.server_rekey_group = 19;
  cfg.server_bad_ke = true;
  V2 v(cfg);
  v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768");
  CHECK_UP(v);
  v.server->start_child_rekey();
  v.bed->run_until([&] { return v.server->followup_refusals >= 1; }, 10000);
  CHECK(v.server->followup_refusals == 1 && v.server->last_followup_error == 7 && v.server->child_rekeys == 0);
  CHECK(v.logged("additional key exchange 1 (ML-KEM-768) is invalid") && v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
  // The server's own IKE_FOLLOWUP_KE without a KE, or with two: INVALID_SYNTAX too, and the next one works.
  v.server->config().server_bad_ke = false;
  for (int shape : {1, 2}) {
    v.server->config().server_followup_shape = shape;
    const int before = v.server->followup_refusals;
    v.server->start_child_rekey();
    v.bed->run_until([&] { return v.server->followup_refusals > before; }, 10000);
    CHECK(v.server->followup_refusals == before + 1 && v.server->last_followup_error == 7 && v.server->child_rekeys == 0);
  }
  v.server->config().server_followup_shape = 0;
  v.server->start_child_rekey();
  v.bed->run_until([&] { return v.server->child_rekeys >= 1; }, 10000);
  CHECK(v.server->child_rekeys == 1 && v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
}

// Two additional key exchanges on ESP (ML-KEM-768, then ML-KEM-512), started by either end; a lost IKE_FOLLOWUP_KE request is
// retransmitted, a duplicate of the server's is answered again from the cache, and an answer that names no next exchange
// (ADDITIONAL_KEY_EXCHANGE left out) ends the series.
static void test_ikev2_addke_followup_more() {
  Ikev2ServerConfig cfg = addke_server({});
  cfg.esp_addke = {36, 35};
  cfg.server_rekey_group = 19;
  V2 v(cfg);
  v.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768-ke2_mlkem512");
  v.set(ipsec::keys::kEspRekeyTime, "4");
  CHECK_UP(v);
  v.server->config().followup_drop = 1;
  v.bed->run_until([&] { return v.server->child_rekeys >= 1 && v.logged("ESP SA rekeyed"); }, 20000);
  CHECK(v.server->child_rekeys >= 1 && v.server->followups_dropped == 1 && v.server->followups >= 2 &&
        v.server->rekey_addke == std::vector<uint16_t>({36, 35}));
  CHECK(v.logged("additional key exchange 2 (ML-KEM-512) of the ESP rekey done") && v.logged("PFS ECP-256 + ML-KEM-768 + ML-KEM-512"));
  CHECK(v.bed->echo(20000));
  {
    Ikev2ServerConfig twice = cfg;
    twice.server_followup_twice = true;
    V2 w(twice);
    w.set(ipsec::keys::kEsp, "aes256gcm16-ecp256-ke1_mlkem768-ke2_mlkem512");
    CHECK_UP(w);
    w.server->start_child_rekey();
    w.bed->run_until([&] { return w.server->child_rekeys >= 1 && w.server->followup_answers_again >= 2; }, 10000);
    CHECK(w.server->child_rekeys == 1 && w.server->followups_answered == 2 && w.server->followup_answers_again == 2);
    CHECK(w.server->client_rekey_addke == std::vector<uint16_t>({36, 35}) && w.logged(" + ML-KEM-768 + ML-KEM-512") && w.bed->echo(20000));
  }
  v.server->config().followup_omit_link = true;
  v.bed->run_until([&] { return v.logged("named no IKE_FOLLOWUP_KE"); }, 20000);
  CHECK(v.logged("named no IKE_FOLLOWUP_KE (ADDITIONAL_KEY_EXCHANGE)); trying again"));
  v.server->config().followup_omit_link = false;
  const int now = v.server->child_rekeys;
  v.bed->run_until([&] { return v.server->child_rekeys > now; }, 20000);
  CHECK(v.server->child_rekeys > now && v.tunnel->state() == TunnelState::Up && v.bed->echo(20000));
}

// KeyExchange as the responder (ML-KEM encapsulation, a group's answer) against the initiator's side, and its checks under truncation
// and bit flips of the encapsulation key.
static void test_ikev2_addke_responder_parsers() {
  TestRandom r(9);
  for (uint16_t method : {uint16_t(35), uint16_t(36), uint16_t(37)}) {
    KeyExchange i, rsp;
    Bytes ss_i(KeyExchange::kMaxSharedBytes), ss_r(KeyExchange::kMaxSharedBytes);
    CHECK(i.generate(method, r) && rsp.respond(method, r, i.public_value(), ByteView(ss_r.data(), ss_r.size())));
    CHECK(rsp.public_value().size() == i.peer_bytes() && rsp.peer_bytes() == i.public_value().size() && rsp.shared_bytes() == 32);
    CHECK(i.complete(rsp.public_value(), ByteView(ss_i.data(), ss_i.size())) && same(ConstByteView(ss_i.data(), 32), Bytes(ss_r.begin(), ss_r.begin() + 32)));
    CHECK(!rsp.complete(i.public_value(), ByteView(ss_i.data(), ss_i.size())));   // (the responder has nothing to complete)
    const Bytes ek = bytes(i.public_value());
    Bytes bad = ek;
    bad[0] = bad[1] = 0xFF;   // (a coefficient of 0xFFF: FIPS 203 7.2 refuses it)
    CHECK(!rsp.respond(method, r, view(bad), ByteView(ss_r.data(), ss_r.size())) && rsp.public_value().empty() && rsp.method() == 0);
    CHECK(!rsp.respond(method, r, ConstByteView(ek.data(), ek.size() - 1), ByteView(ss_r.data(), ss_r.size())));
    CHECK(!rsp.respond(method, r, view(ek), ByteView(ss_r.data(), 31)));
    if (method == 36)
      mutate(ek, [&](const Bytes& b) {
        KeyExchange k;
        Bytes out(KeyExchange::kMaxSharedBytes);
        if (k.respond(method, r, view(b), ByteView(out.data(), out.size()))) CHECK(b.size() == ek.size() && k.public_value().size() == 1088);
      });
  }
  KeyExchange i, rsp;
  Bytes ss_i(64), ss_r(64);
  CHECK(i.generate(19, r) && rsp.respond(19, r, i.public_value(), ByteView(ss_r.data(), ss_r.size())));
  CHECK(i.complete(rsp.public_value(), ByteView(ss_i.data(), ss_i.size())) && same(ConstByteView(ss_i.data(), 32), Bytes(ss_r.begin(), ss_r.begin() + 32)));
  CHECK(!rsp.respond(19, r, ConstByteView(i.public_value().data(), 10), ByteView(ss_r.data(), ss_r.size())));
  CHECK(!rsp.respond(38, r, i.public_value(), ByteView(ss_r.data(), ss_r.size())));
  // An ESP SA payload with additional key exchanges through both choosers, truncated and with bits flipped.
  ProposalList esp;
  const char* why = nullptr;
  CHECK(parse_proposals(StringView("aes256gcm16-ecp256-ke1_mlkem768-ke1_none-ke2_mlkem1024"), ProposalKind::Esp, &esp, &why));
  TestAllocator alloc;
  ByteBuffer sa(alloc);
  CHECK(ikev2::build_sa(&sa, 3, esp, view(Bytes(4, 3)), true, true));
  mutate(bytes(sa.view()), [&](const Bytes& b) {
    ikev2::ProposalsIn pin;
    if (!ikev2::parse_sa(view(b), &pin)) return;
    Suite x;
    const ikev2::ProposalIn* chosen = nullptr;
    if (ikev2::select_proposal(pin, 3, esp, true, &x, &chosen))
      for (uint32_t t = 0; t < kMaxAdditionalKe; ++t) CHECK(esp.items[0].addke.allows(t, x.addke[t]));
    if (ikev2::select_proposal(pin, 3, esp, false, &x, &chosen)) CHECK(!x.has_addke());
    uint8_t spi[8], spi_bytes = 0;
    if (ikev2::accept_chosen(pin, 3, esp, true, &x, spi, &spi_bytes, true))
      for (uint32_t t = 0; t < kMaxAdditionalKe; ++t) CHECK(esp.items[0].addke.allows(t, x.addke[t]));
    if (ikev2::accept_chosen(pin, 3, esp, false, &x, spi, &spi_bytes, true)) CHECK(!x.has_addke());
  });
}


// ---------------------------------------------------------------- DHCPINFORM through the tunnel, run by the manager (Windows RRAS)

// The IKEv2 tunnel under VpnManager against a server whose DHCP relay answers the DHCPINFORM through the tunnel (as RRAS does): the
// routes of option 249, the DNS server and suffix are added while the connection is up and traffic to them goes into the tunnel. With
// traffic selectors that leave out the broadcast address (a narrowed TSr), the DHCPINFORM cannot go and the log says so.
static void test_ikev2_dhcp_inform() {
  for (const bool narrowed : {false, true}) {
    VpnBed bed;
    Ikev2ServerConfig cfg;
    cfg.auth = Ikev2ServerConfig::Auth::Psk;
    cfg.split = narrowed;
    Ikev2Server server(bed, cfg, false);
    vpntest::DhcpInformServer dhcp;
    dhcp.routes = {{198, 18, 0, 0, 15}, {172, 20, 0, 0, 16, 10, 99, 0, 1}};
    dhcp.dns = {{10, 99, 0, 54}};
    dhcp.domain = "ad.corp.example";
    server.dhcp = &dhcp;
    bed.server_poll = [&] { server.poll(); };
    bed.server_send = [&](ConstByteView p) { return server.send_packet(p); };
    VpnManagerBed m(bed, [](const TunnelEnvironment& e) { return make_ikev2_tunnel(e); });
    m.prompter.password = cfg.psk;
    VpnProfile p(m.a);
    p.protocol = VpnProtocol::Ikev2;
    CHECK(p.name.assign("RRAS IKEv2") && p.server.assign("203.0.113.5"));
    CHECK(p.settings.set(vpn::keys::kAuth, "psk") && p.settings.set(vpn::keys::kFullTunnel, "0"));
    m.manager.connect(m.add(p));
    const bool up = m.run_until([&] { return m.state() == VpnState::Connected; }, 30000);
    CHECK(up);
    if (!up) {
      m.dump();
      return;
    }
    NetworkStack* vpn = m.vpn();
    NetworkStack* phys = m.stacks.at(0);
    if (narrowed) {
      CHECK(m.run_until([&] { return m.logged("could not be sent through the tunnel"); }, 3000));
      CHECK(dhcp.informs == 0 && m.manager.status().addresses.dns_count >= 1 && m.state() == VpnState::Connected);
      CHECK(m.stacks.route(IpAddress(Ipv4Address::make(198, 18, 0, 5))) == phys);
      continue;
    }
    CHECK(m.run_until([&] { return m.logged("DHCPINFORM answered"); }, 3000));
    CHECK(dhcp.informs == 1 && dhcp.last_ciaddr[0] == 10 && dhcp.last_ciaddr[1] == 99 && dhcp.last_ciaddr[3] == 2);
    // the DHCPINFORM as Windows sends it: htype 8, the RAS adapter's address, "MSFT 5.0"
    CHECK(!dhcp.messages.empty() && dhcp.messages[0][1] == 8 && dhcp.messages[0][29] == 0x53 && dhcp.messages[0][30] == 0x45);
    const VpnStatus s = m.manager.status();
    CHECK(s.state == VpnState::Connected && !s.full_tunnel);
    CHECK(s.addresses.dns_count >= 1 && s.addresses.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 54)));
    CHECK(s.addresses.domain_at(0) == "ad.corp.example");
    CHECK(m.stacks.route(IpAddress(Ipv4Address::make(198, 19, 7, 7))) == vpn && m.stacks.route(IpAddress(Ipv4Address::make(172, 20, 0, 9))) == vpn);
    CHECK(m.stacks.route(IpAddress(Ipv4Address::make(93, 184, 216, 34))) == phys && m.stacks.dns_stack("dc.ad.corp.example") == vpn);
    // traffic to a DHCP route goes through the tunnel: the server sees ESP carrying it
    const int before = server.esp_in;
    auto socket = vpn->udp_open(0);
    const uint8_t hello[16] = {1, 2, 3};
    CHECK(socket && socket->send_to(Ipv4Address::make(198, 18, 0, 5), 9, ConstByteView(hello)));
    CHECK(m.run_until([&] { return server.esp_in > before; }, 2000));
    m.manager.disconnect();
    CHECK(m.run_until([&] { return m.state() == VpnState::Disconnected; }, 5000));
    CHECK(m.stacks.route(IpAddress(Ipv4Address::make(198, 18, 0, 5))) == phys);
  }
}

int main(int argc, char** argv) {
  static const struct {
    const char* name;
    void (*run)();
  } tests[] = {
      {"test_ciphers", test_ciphers},
      {"test_macs_and_prf", test_macs_and_prf},
      {"test_dh", test_dh},
      {"test_ikev1_keys", test_ikev1_keys},
      {"test_esp", test_esp},
      {"test_ikev2_parsers", test_ikev2_parsers},
      {"test_ikev1_parsers", test_ikev1_parsers},
      {"test_identities", test_identities},
      {"test_ikev2_eap_full_tunnel", test_ikev2_eap_full_tunnel},
      {"test_ikev2_split_dns", test_ikev2_split_dns},
      {"test_ikev2_dhcp_inform", test_ikev2_dhcp_inform},
      {"test_ikev2_eap_password_change", test_ikev2_eap_password_change},
      {"test_ikev2_psk_split", test_ikev2_psk_split},
      {"test_ikev2_cbc_natt_fragmented_cert", test_ikev2_cbc_natt_fragmented_cert},
      {"test_ikev2_rekey_under_traffic", test_ikev2_rekey_under_traffic},
      {"test_ikev2_dpd_timeout", test_ikev2_dpd_timeout},
      {"test_ikev2_wrong_password", test_ikev2_wrong_password},
      {"test_ikev2_server_identity", test_ikev2_server_identity},
      {"test_ikev2_tampered_auth_and_retransmit", test_ikev2_tampered_auth_and_retransmit},
      {"test_ikev2_unreachable_and_no_proposal", test_ikev2_unreachable_and_no_proposal},
      {"test_ikev2_server_delete_and_outer_v6", test_ikev2_server_delete_and_outer_v6},
      {"test_ikev2_curve448", test_ikev2_curve448},
      {"test_ikev2_auth_lifetime", test_ikev2_auth_lifetime},
      {"test_ikev2_eap_tls13", test_ikev2_eap_tls13},
      {"test_ikev2_eap_tls12_small_fragments", test_ikev2_eap_tls12_small_fragments},
      {"test_ikev2_eap_tls_failures", test_ikev2_eap_tls_failures},
      {"test_ikev2_eap_tls_resumption", test_ikev2_eap_tls_resumption},
      {"test_ikev2_peap_resumption", test_ikev2_peap_resumption},
      {"test_ikev2_tcp", test_ikev2_tcp},
      {"test_ikev2_childless", test_ikev2_childless},
      {"test_ikev2_eap_peap", test_ikev2_eap_peap},
      {"test_ikev2_eap_ttls", test_ikev2_eap_ttls},
      {"test_ikev2_eap_gtc_md5", test_ikev2_eap_gtc_md5},
      {"test_ikev2_eap_parsers", test_ikev2_eap_parsers},
      {"test_ikev2_mobike_address_change", test_ikev2_mobike_address_change},
      {"test_ikev2_mobike_refused", test_ikev2_mobike_refused},
      {"test_ikev2_mobike_server_addresses", test_ikev2_mobike_server_addresses},
      {"test_ikev2_redirect_sa_init", test_ikev2_redirect_sa_init},
      {"test_ikev2_redirect_auth", test_ikev2_redirect_auth},
      {"test_ikev2_redirect_while_connected", test_ikev2_redirect_while_connected},
      {"test_ikev2_redirect_names_and_loops", test_ikev2_redirect_names_and_loops},
      {"test_packet_deflate", test_packet_deflate},
      {"test_ikev2_ipcomp", test_ikev2_ipcomp},
      {"test_ikev2_ipcomp_damaged", test_ikev2_ipcomp_damaged},
      {"test_ikev2_ipcomp_not_agreed", test_ikev2_ipcomp_not_agreed},
      {"test_lzs", test_lzs},
      {"test_ikev2_ipcomp_lzs", test_ikev2_ipcomp_lzs},
      {"test_lzjh", test_lzjh},
      {"test_ikev2_ipcomp_lzjh", test_ikev2_ipcomp_lzjh},
      {"test_ikev2_addke_parsers", test_ikev2_addke_parsers},
      {"test_ikev2_mlkem768", test_ikev2_mlkem768},
      {"test_ikev2_mlkem768_1024", test_ikev2_mlkem768_1024},
      {"test_ikev2_mlkem_main", test_ikev2_mlkem_main},
      {"test_ikev2_mlkem_sa_init_size", test_ikev2_mlkem_sa_init_size},
      {"test_ikev2_addke_none", test_ikev2_addke_none},
      {"test_ikev2_addke_no_intermediate", test_ikev2_addke_no_intermediate},
      {"test_ikev2_addke_tampered", test_ikev2_addke_tampered},
      {"test_ikev2_addke_rekey", test_ikev2_addke_rekey},
      {"test_ikev2_addke_child_rekey", test_ikev2_addke_child_rekey},
      {"test_ikev2_addke_childless", test_ikev2_addke_childless},
      {"test_ikev2_addke_server_rekeys", test_ikev2_addke_server_rekeys},
      {"test_ikev2_addke_rekey_none", test_ikev2_addke_rekey_none},
      {"test_ikev2_addke_state_not_found", test_ikev2_addke_state_not_found},
      {"test_ikev2_addke_followup_tampered", test_ikev2_addke_followup_tampered},
      {"test_ikev2_addke_followup_more", test_ikev2_addke_followup_more},
      {"test_ikev2_addke_responder_parsers", test_ikev2_addke_responder_parsers},
      {"test_l2tp_psk", test_l2tp_psk},
      {"test_l2tp_cert_natt", test_l2tp_cert_natt},
      {"test_l2tp_wrong_psk_and_dpd", test_l2tp_wrong_psk_and_dpd},
      {"test_l2tp_gcm", test_l2tp_gcm},
      {"test_l2tp_rekey", test_l2tp_rekey},
      {"test_l2tp_server_rekey", test_l2tp_server_rekey},
      {"test_l2tp_responder_lifetime", test_l2tp_responder_lifetime},
  };
  for (const auto& t : tests) {
    if (argc > 1 && !std::strstr(t.name, argv[1])) continue;
    const int before = g_failures;
    t.run();
    if (getenv("VPN_TEST_VERBOSE") || g_failures != before) std::fprintf(stderr, "%s: %s\n", t.name, g_failures == before ? "ok" : "FAILED");
  }
  if (g_failures) {
    std::fprintf(stderr, "VpnIkev2Test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnIkev2Test: all passed\n");
  return 0;
}

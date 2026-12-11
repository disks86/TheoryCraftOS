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

// Host-side tests for src/Crypto: X448 and the fixed finite-field groups (RFC 7748, RFC 7919), hashes, HMAC, AES-CFB and DES-CBC against OpenSSL's output (tests/CryptoVectors.inc), the
// standards' published vectors, and the streaming and tamper checks.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/BcryptPbkdf.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Dsa.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Ffdh.hpp"
#include "Crypto/Kdf.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X448.hpp"

using namespace crypto;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

#include "CryptoVectors.inc"

static std::vector<uint8_t> unhex(const char* s) {
  std::vector<uint8_t> v;
  for (size_t i = 0; s[i] && s[i + 1]; i += 2) {
    auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    v.push_back(static_cast<uint8_t>(nib(s[i]) * 16 + nib(s[i + 1])));
  }
  return v;
}
static std::string hex(const uint8_t* p, size_t n) {
  std::string s;
  for (size_t i = 0; i < n; ++i) { char b[3]; snprintf(b, sizeof b, "%02x", p[i]); s += b; }
  return s;
}
static bool same_bytes(const void* a, const void* b, size_t n) { return n == 0 || memcmp(a, b, n) == 0; }
static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }
static ConstByteView text(const char* s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s), strlen(s)); }

// X448 (RFC 7748): the two vectors of section 5.2, the iterated function after 1 and 1,000 iterations (1,000,000 with TCOS_SLOW_TESTS=1),
// the Diffie-Hellman example of section 6.2, points of small order, and a damaged peer value.
static void test_x448() {
  struct Vector {
    const char* scalar;
    const char* u;
    const char* out;
  };
  static const Vector kVectors[] = {
      {"3d262fddf9ec8e88495266fea19a34d28882acef045104d0d1aae121700a779c984c24f8cdd78fbff44943eba368f54b29259a4f1c600ad3",
       "06fce640fa3487bfda5f6cf2d5263f8aad88334cbd07437f020f08f9814dc031ddbdc38c19c6da2583fa5429db94ada18aa7a7fb4ef8a086",
       "ce3e4ff95a60dc6697da1db1d85e6afbdf79b50a2412d7546d5f239fe14fbaadeb445fc66a01b0779d98223961111e21766282f73dd96b6f"},
      {"203d494428b8399352665ddca42f9de8fef600908e0d461cb021f8c538345dd77c3e4806e25f46d3315c44e0a5b4371282dd2c8d5be3095f",
       "0fbcc2f993cd56d3305b0b7d9e55d4c1a8fb5dbb52f8e9a1e9b6201b165d015894e56c4d3570bee52fe205e28a78b91cdfbde71ce8d157db",
       "884a02576239ff7a2f2f63b2db6a9ff37047ac13568e1e30fe63c4a7ad1b3ee3a5700df34321d62077e63633c575c1c954514e99da7c179d"},
  };
  uint8_t out[56];
  for (const Vector& v : kVectors) {
    const std::vector<uint8_t> k = unhex(v.scalar), u = unhex(v.u);
    x448(k.data(), u.data(), out);
    CHECK(hex(out, 56) == v.out);
  }
  // iterated: k = u = 5; each round u takes the old k and k the result
  {
    uint8_t k[56] = {5}, u[56] = {5};
    const bool slow = getenv("TCOS_SLOW_TESTS") != nullptr;
    const long rounds = slow ? 1000000 : 1000;
    for (long i = 1; i <= rounds; ++i) {
      x448(k, u, out);
      memcpy(u, k, 56);
      memcpy(k, out, 56);
      if (i == 1) CHECK(hex(k, 56) == "3f482c8a9f19b01e6c46ee9711d9dc14fd4bf67af30765c2ae2b846a4d23a8cd0db897086239492caf350b51f833868b9bc2b3bca9cf4113");
      if (i == 1000) CHECK(hex(k, 56) == "aa3b4749d55b9daf1e5b00288826c467274ce3ebbdd5c17b975e09d4af6c67cf10d087202db88286e2b79fceea3ec353ef54faa26e219f38");
      if (i == 1000000) CHECK(hex(k, 56) == "077f453681caca3693198420bbe515cae0002472519b3e67661a7e89cab94695c8f4bcd66e61b9b9c946da8d524de3d69bd9d9d66b997e37");
    }
  }
  // section 6.2
  const std::vector<uint8_t> a = unhex("9a8f4925d1519f5775cf46b04b5800d4ee9ee8bae8bc5565d498c28dd9c9baf574a9419744897391006382a6f127ab1d9ac2d8c0a598726b");
  const std::vector<uint8_t> b = unhex("1c306a7ac2a0e2e0990b294470cba339e6453772b075811d8fad0d1d6927c120bb5ee8972b0d3e21374c9c921b09d1b0366f10b65173992d");
  uint8_t pa[56], pb[56], s1[56], s2[56];
  x448_public_key(a.data(), pa);
  x448_public_key(b.data(), pb);
  CHECK(hex(pa, 56) == "9b08f7cc31b7e3e67d22d5aea121074a273bd2b83de09c63faa73d2c22c5d9bbc836647241d953d40c5b12da88120d53177f80e532c41fa0");
  CHECK(hex(pb, 56) == "3eb7a829b0cd20f5bcfc0b599b6feccf6da4627107bdb0d4f345b43027d8b972fc3e34fb4232a13ca706dcb57aec3dae07bdc1c67bf33609");
  CHECK(x448_shared_secret(a.data(), pb, s1) && x448_shared_secret(b.data(), pa, s2));
  CHECK(hex(s1, 56) == "07fff4181ac6cc95ec1c16a94a0f74d12da232ce40a77552281d282bb60c0b56fd2464c335543936521c24403085d59a449a5037514a879d" && same_bytes(s1, s2, 56));
  // points of small order give an all-zero secret, which is refused: u = 0, u = 1 and u = p - 1 (order 2); u = p is u = 0
  uint8_t small[56] = {};
  CHECK(!x448_shared_secret(a.data(), small, s1));
  small[0] = 1;
  CHECK(!x448_shared_secret(a.data(), small, s1));
  for (int i = 0; i < 56; ++i) small[i] = 0xff;
  small[28] = 0xfe;   // p - 1 = 2^448 - 2^224 - 2: bit 224 clear, bit 0 clear
  small[0] = 0xfe;
  CHECK(!x448_shared_secret(a.data(), small, s1));
  small[0] = 0xff;   // p itself: reduced to 0
  CHECK(!x448_shared_secret(a.data(), small, s1));
  uint8_t r1[56], r2[56];
  // a u-coordinate at or above p is taken modulo p (all 448 bits count, RFC 7748 5): 2^448 - 1 = p + 2^224 is u = 2^224
  uint8_t all_ones[56], two_224[56] = {};
  for (int i = 0; i < 56; ++i) all_ones[i] = 0xff;
  two_224[28] = 1;
  x448(a.data(), all_ones, r1);
  x448(a.data(), two_224, r2);
  CHECK(same_bytes(r1, r2, 56));
  // every single bit flipped in the peer's value changes the secret
  int unchanged = 0;
  for (int bit = 0; bit < 448; bit += 7) {
    uint8_t damaged[56];
    memcpy(damaged, pb, 56);
    damaged[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (x448_shared_secret(a.data(), damaged, s2) && same_bytes(s1, s2, 56)) ++unchanged;
  }
  CHECK(unchanged == 0);
}

// The fixed finite-field groups (Crypto/Ffdh.hpp): RFC 7919's primes (their first and last 64 bits, their size, generator 2 generating the
// subgroup of prime order q = (p - 1) / 2, and q passing a Fermat test), RFC 3526's MODP-2048, the public value check of RFC 7919 5.1 at
// its edges, an exchange between two keys, and the group of a prime.
static void test_ffdh() {
  struct Group {
    FfdhGroup group;
    uint32_t bytes;
    const char* tail;   // the last 16 bytes
  };
  static const Group kGroups[] = {
      {FfdhGroup::Ffdhe2048, 256, "886b423861285c97ffffffffffffffff"},
      {FfdhGroup::Ffdhe3072, 384, "25e41d2b66c62e37ffffffffffffffff"},
      {FfdhGroup::Ffdhe4096, 512, "c68a007e5e655f6affffffffffffffff"},
      {FfdhGroup::Ffdhe6144, 768, "a40e329cd0e40e65ffffffffffffffff"},
      {FfdhGroup::Ffdhe8192, 1024, "d68c8bb7c5c6424cffffffffffffffff"},
  };
  for (const Group& g : kGroups) {
    const ConstByteView p = ffdh_prime(g.group);
    CHECK(p.size() == g.bytes && ffdh_size(g.group) == g.bytes);
    CHECK(hex(p.data(), 24) == "ffffffffffffffffadf85458a2bb4a9aafdc5620273d3cf1");
    CHECK(hex(p.data() + g.bytes - 16, 16) == g.tail);
    CHECK(ffdhe_group_of_prime(p).has_value() && ffdhe_group_of_prime(p).value() == g.group);
    CHECK(ffdh_exponent_bytes(g.group) * 8 >= (g.bytes == 256 ? 225u : g.bytes == 384 ? 275u : g.bytes == 512 ? 325u : g.bytes == 768 ? 375u : 400u));
    // q = (p - 1) / 2: p shifted right by one bit
    std::vector<uint8_t> q(p.data(), p.data() + p.size());
    uint8_t carry = 0;
    for (uint8_t& byte : q) {
      const uint8_t next = byte & 1;
      byte = static_cast<uint8_t>((byte >> 1) | (carry << 7));
      carry = next;
    }
    MontRsaPrime mp;
    CHECK(mp.init(p));
    MontRsaPrime::Num two, two_m, r, plain, one;
    const uint8_t two_be = 2, one_be = 1;
    CHECK(mp.load(ConstByteView(&two_be, 1), &two) && mp.load(ConstByteView(&one_be, 1), &one));
    mp.to_mont(two, &two_m);
    mp.pow(two_m, view(q), &r);
    mp.from_mont(r, &plain);
    CHECK(plain == one);   // 2 has order q (it is a square: p = 7 mod 8)
    // q prime (Fermat, base 3): 3^(q-1) = 1 mod q
    std::vector<uint8_t> q_minus_1 = q;
    q_minus_1.back() -= 1;   // (q is odd)
    MontRsaPrime mq;
    CHECK(mq.init(view(q)));
    MontRsaPrime::Num three, three_m, rq, plain_q, one_q;
    const uint8_t three_be = 3;
    CHECK(mq.load(ConstByteView(&three_be, 1), &three) && mq.load(ConstByteView(&one_be, 1), &one_q));
    mq.to_mont(three, &three_m);
    mq.pow(three_m, view(q_minus_1), &rq);
    mq.from_mont(rq, &plain_q);
    CHECK(plain_q == one_q);
  }
  CHECK(!ffdhe_group_of_prime(ffdh_prime(FfdhGroup::Modp2048)).has_value());
  CHECK(std::string(ffdh_name(FfdhGroup::Ffdhe3072)) == "ffdhe3072" && std::string(ffdh_name(FfdhGroup::Modp1536)) == "MODP-1536");
  // 1 < y < p - 1, with leading zeros allowed and nothing longer than p
  const ConstByteView p = ffdh_prime(FfdhGroup::Ffdhe2048);
  std::vector<uint8_t> y(256, 0);
  CHECK(!ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));        // 0
  y[255] = 1;
  CHECK(!ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));        // 1
  y[255] = 2;
  CHECK(ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));         // 2
  CHECK(ffdh_public_valid(FfdhGroup::Ffdhe2048, ConstByteView(y.data() + 200, 56)));   // (fewer bytes: the same number)
  y.assign(p.data(), p.data() + p.size());
  CHECK(!ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));        // p
  y[255] = 0xfe;
  CHECK(!ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));        // p - 1
  y[255] = 0xfd;
  CHECK(ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));         // p - 2
  y.insert(y.begin(), 0);
  CHECK(!ffdh_public_valid(FfdhGroup::Ffdhe2048, view(y)));        // longer than p
  CHECK(!ffdh_public_valid(FfdhGroup::Ffdhe2048, ConstByteView()));
  // an exchange: both ends get the same left-padded secret; a damaged or out-of-range peer value is refused or gives another secret
  struct Counter final : IRandom {
    uint8_t n = 1;
    bool fill(ByteView out) override {
      for (uint8_t& b : out) b = n++;
      return true;
    }
  } random;
  for (FfdhGroup g : {FfdhGroup::Ffdhe2048, FfdhGroup::Ffdhe3072, FfdhGroup::Modp1024}) {
    std::vector<FfdhWork> works(1);
    FfdhWork& work = works[0];
    std::vector<FfdhKey> keys(2);
    CHECK(keys[0].generate(g, random, work) && keys[1].generate(g, random, work));
    const uint32_t size = ffdh_size(g);
    CHECK(keys[0].public_value().size() == size && ffdh_public_valid(g, keys[0].public_value()));
    std::vector<uint8_t> z1(size), z2(size);
    CHECK(keys[0].shared_secret(work, keys[1].public_value(), ByteView(z1.data(), size)));
    CHECK(keys[1].shared_secret(work, keys[0].public_value(), ByteView(z2.data(), size)));
    CHECK(z1 == z2);
    CHECK(!keys[0].shared_secret(work, keys[1].public_value(), ByteView(z1.data(), size - 1)));   // (the wrong size)
    std::vector<uint8_t> peer(keys[1].public_value().data(), keys[1].public_value().data() + size);
    peer[size / 2] ^= 0x10;
    std::vector<uint8_t> z3(size);
    CHECK(!keys[0].shared_secret(work, view(peer), ByteView(z3.data(), size)) || z3 != z2);
    std::vector<uint8_t> one(size, 0);
    one[size - 1] = 1;
    CHECK(!keys[0].shared_secret(work, view(one), ByteView(z3.data(), size)));
    const ConstByteView prime = ffdh_prime(g);
    std::vector<uint8_t> p_minus_1(prime.data(), prime.data() + prime.size());
    p_minus_1.back() -= 1;
    CHECK(!keys[0].shared_secret(work, view(p_minus_1), ByteView(z3.data(), size)));
    // the TLS 1.2 form takes the leading zero bytes off
    std::vector<uint8_t> padded(size, 0);
    padded[size - 1] = 7;
    CHECK(ffdh_strip_leading_zeros(view(padded)).size() == 1);
  }
  // a random source that fails leaves the key unusable
  struct Failing final : IRandom {
    bool fill(ByteView) override { return false; }
  } failing;
  std::vector<FfdhWork> works(1);
  std::vector<FfdhKey> key(1);
  CHECK(!key[0].generate(FfdhGroup::Ffdhe2048, failing, works[0]) && !key[0].ready() && key[0].public_value().empty());
}

// RFC 7027 appendix A: ECDH on brainpoolP256r1, brainpoolP384r1 and brainpoolP512r1 (the curves of TLS's groups 26-28 and RFC 8734's
// 31-33): each private key's public point and the shared secret's X coordinate, both ways.
static void test_brainpool_rfc7027() {
  struct Vector {
    EcCurve curve;
    const char *da, *qa, *db, *qb, *z;
  };
  static const Vector kVectors[] = {
      {EcCurve::BrainpoolP256r1, "81db1ee100150ff2ea338d708271be38300cb54241d79950f77b063039804f1d",
       "44106e913f92bc02a1705d9953a8414db95e1aaa49e81d9e85f929a8e3100be58ab4846f11caccb73ce49cbdd120f5a900a69fd32c272223f789ef10eb089bdc",
       "55e40bc41e37e3e2ad25c3c6654511ffa8474a91a0032087593852d3e7d76bd3",
       "8d2d688c6cf93e1160ad04cc4429117dc2c41825e1e9fca0addd34e6f1b39f7b990c57520812be512641e47034832106bc7d3e8dd0e4c7f1136d7006547cec6a",
       "89afc39d41d3b327814b80940b042590f96556ec91e6ae7939bce31f3a18bf2b"},
      {EcCurve::BrainpoolP384r1, "1e20f5e048a5886f1f157c74e91bde2b98c8b52d58e5003d57053fc4b0bd65d6f15eb5d1ee1610df870795143627d042",
       "68b665dd91c195800650cdd363c625f4e742e8134667b767b1b476793588f885ab698c852d4a6e77a252d6380fcaf06855bc91a39c9ec01dee36017b7d673a931236d2f1f5c83942d049e3fa20607493e0d038ff2fd30c2ab67d15c85f7faa59",
       "032640bc6003c59260f7250c3db58ce647f98e1260acce4acda3dd869f74e01f8ba5e0324309db6a9831497abac96670",
       "4d44326f269a597a5b58bba565da5556ed7fd9a8a9eb76c25f46db69d19dc8ce6ad18e404b15738b2086df37e71d1eb462d692136de56cbe93bf5fa3188ef58bc8a3a0ec6c1e151a21038a42e9185329b5b275903d192f8d4e1f32fe9cc78c48",
       "0bd9d3a7ea0b3d519d09d8e48d0785fb744a6b355e6304bc51c229fbbce239bbadf6403715c35d4fb2a5444f575d4f42"},
      {EcCurve::BrainpoolP512r1, "16302ff0dbbb5a8d733dab7141c1b45acbc8715939677f6a56850a38bd87bd59b09e80279609ff333eb9d4c061231fb26f92eeb04982a5f1d1764cad57665422",
       "0a420517e406aac0acdce90fcd71487718d3b953efd7fbec5f7f27e28c6149999397e91e029e06457db2d3e640668b392c2a7e737a7f0bf04436d11640fd09fd72e6882e8db28aad36237cd25d580db23783961c8dc52dfa2ec138ad472a0fcef3887cf62b623b2a87de5c588301ea3e5fc269b373b60724f5e82a6ad147fde7",
       "230e18e1bcc88a362fa54e4ea3902009292f7f8033624fd471b5d8ace49d12cfabbc19963dab8e2f1eba00bffb29e4d72d13f2224562f405cb80503666b25429",
       "9d45f66de5d67e2e6db6e93a59ce0bb48106097ff78a081de781cdb31fce8ccbaaea8dd4320c4119f1e9cd437a2eab3731fa9668ab268d871deda55a5473199f2fdc313095bcdd5fb3a91636f07a959c8e86b5636a1e930e8396049cb481961d365cc11453a06c719835475b12cb52fc3c383bce35e27ef194512b71876285fa",
       "a7927098655f1f9976fa50a9d566865dc530331846381c87256baf3226244b76d36403c024d7bbf0aa0803eaff405d3d24f11a9b5c0bef679fe1454b21c4cd1f"},
  };
  for (const Vector& v : kVectors) {
    const uint32_t n = ec_field_size(v.curve);
    const std::vector<uint8_t> da = unhex(v.da), db = unhex(v.db);
    std::vector<uint8_t> qa{4}, qb{4};
    const std::vector<uint8_t> qa_xy = unhex(v.qa), qb_xy = unhex(v.qb);
    qa.insert(qa.end(), qa_xy.begin(), qa_xy.end());
    qb.insert(qb.end(), qb_xy.begin(), qb_xy.end());
    uint8_t point[kMaxEcPoint], z[kMaxEcField];
    CHECK(ec_public_key(v.curve, da.data(), point) && hex(point, 1 + 2 * n) == hex(qa.data(), qa.size()));
    CHECK(ec_public_key(v.curve, db.data(), point) && hex(point, 1 + 2 * n) == hex(qb.data(), qb.size()));
    CHECK(ec_ecdh(v.curve, da.data(), view(qb), z) && hex(z, n) == v.z);
    CHECK(ec_ecdh(v.curve, db.data(), view(qa), z) && hex(z, n) == v.z);
    std::vector<uint8_t> off = qb;   // a point off the curve is refused
    off[off.size() - 1] ^= 1;
    CHECK(!ec_ecdh(v.curve, da.data(), view(off), z));
  }
}

// MD4 (RFC 1320 appendix A.5), AES-CMAC (RFC 4493 section 4) and the SP 800-108 counter KDF (checked against an independent computation).
static void test_smb_primitives() {
  uint8_t d[32];
  md4(text(""), d); CHECK(hex(d, 16) == "31d6cfe0d16ae931b73c59d7e0c089c0");
  md4(text("a"), d); CHECK(hex(d, 16) == "bde52cb31de33e46245e05fbdbd6fb24");
  md4(text("abc"), d); CHECK(hex(d, 16) == "a448017aaf21d8525fc10ae87aa6729d");
  md4(text("message digest"), d); CHECK(hex(d, 16) == "d9130a8164549fe818874806e1c7014b");
  md4(text("12345678901234567890123456789012345678901234567890123456789012345678901234567890"), d); CHECK(hex(d, 16) == "e33b4ddc9c38f2199c3e7b164fcc0536");
  md4(text("abcdefghijklmnopqrstuvwxyz"), d); CHECK(hex(d, 16) == "d79e1c308aa5bbcdeea8ed63df412da9");
  const std::vector<uint8_t> key = unhex("2b7e151628aed2a6abf7158809cf4f3c");
  const std::vector<uint8_t> msg = unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
  uint8_t mac[16];
  CHECK(aes_cmac(view(key), ConstByteView(), mac) && hex(mac, 16) == "bb1d6929e95937287fa37d129b756746");
  CHECK(aes_cmac(view(key), ConstByteView(msg.data(), 16), mac) && hex(mac, 16) == "070a16b46b4d4144f79bdd9dd04a287c");
  CHECK(aes_cmac(view(key), ConstByteView(msg.data(), 40), mac) && hex(mac, 16) == "dfa66747de9ae63030ca32611497c827");
  CHECK(aes_cmac(view(key), view(msg), mac) && hex(mac, 16) == "51f0bebf7e3b9d92fc49741779363cfe");
  CHECK(!aes_cmac(ConstByteView(key.data(), 15), view(msg), mac));
  // KDF: HMAC-SHA256(key, 00000001 || label || 00 || context || 00000080), SMB passing its label and context with their terminators
  uint8_t out[16];
  const std::vector<uint8_t> k = unhex("000102030405060708090a0b0c0d0e0f");
  CHECK(kdf_hmac_sha256(view(k), ConstByteView(reinterpret_cast<const uint8_t*>("SMB2AESCMAC"), 12), ConstByteView(reinterpret_cast<const uint8_t*>("SmbSign"), 8), ByteView(out)));
  uint8_t expect[32];
  std::vector<uint8_t> input = unhex("00000001");
  for (const char* p = "SMB2AESCMAC"; *p; ++p) input.push_back(static_cast<uint8_t>(*p));
  input.push_back(0);   // (the label's own terminator, as SMB passes it)
  input.push_back(0);   // the separator
  for (const char* p = "SmbSign"; *p; ++p) input.push_back(static_cast<uint8_t>(*p));
  input.push_back(0);   // (the context's terminator)
  const std::vector<uint8_t> tail = unhex("00000080");
  input.insert(input.end(), tail.begin(), tail.end());
  hmac(HashKind::Sha256, view(k), view(input), expect);
  CHECK(same_bytes(out, expect, 16));
  CHECK(!kdf_hmac_sha256(view(k), text("a"), text("b"), ByteView(expect, 33)) );
}

// A deterministic random source for the RSA tests: SHA-256 of a counter.
class CounterRandom final : public IRandom {
 public:
  bool fill(ByteView out) override {
    for (uint64_t i = 0; i < out.size(); ++i) {
      if (used_ == 32) {
        uint8_t c[8];
        for (int k = 0; k < 8; ++k) c[k] = uint8_t(counter_ >> (8 * k));
        ++counter_;
        hash(HashKind::Sha256, ConstByteView(c, 8), block_);
        used_ = 0;
      }
      out[i] = block_[used_++];
    }
    return true;
  }

 private:
  uint64_t counter_ = 0;
  uint8_t block_[32] = {};
  uint32_t used_ = 32;
};

static void put_le32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }

// RSA private keys: a key made by OpenSSL (its CRT values and its PKCS #1 v1.5 signature and ciphertexts as the reference), key
// generation, sign/verify and encrypt/decrypt round trips with every padding, and truncated and bit-flipped blobs and ciphertexts.
static void test_rsa_private() {
  const std::vector<uint8_t> n = unhex("b3cb414789caa03cdb2e4dff09a04cc41038f2085b24f09c40aeecfd9a1828280c8f9a0553674d9c78da7d7d076b24fbe702180262729cc161bdfda0fd0e56032cfdaa24a9018015c5d54d7a722f2f2554f98167800857a88384b54c9602d9457b6b6cdca785c0583eea5c4cf200d388805cfbd3fe89b8ff5f27e250207f140d");
  const std::vector<uint8_t> p = unhex("dcda0f7469aaa764b640ac140c36c92b83240898b6ff9309ca0892c272b8032096204707179a7060ba1515bd7c5cb591e9be025082ca0c8f2aecd04b95dd3a93");
  const std::vector<uint8_t> q = unhex("d0686acc747838fd3bc1503dd63651a25c973f392ca4b74cf3004753abe4d1041d948a0fa2aa309f5ff6ac8f0d95b404ae72d351bc308ff32ff51b2036057adf");
  const std::vector<uint8_t> dp = unhex("01cbd0365d29a324e18a931bb2a1bb6f1c28eddcf8180a05195c8a7d045bd4c2ae15e31dfea625e5d37d9a68a91b43eac4e0e3b9ede660c5c54e99bf139ff1fb");
  const std::vector<uint8_t> dq = unhex("077d29114dc22032215a91fa96defed1f9c7c992d162dddf5b001090162633c89513885e8576de266bf95e3c09bdee6918a7b1a6473feb7c4ea5dd22ac2e483b");
  const std::vector<uint8_t> qinv = unhex("b793592542bd3016920cd88be72a6f11cc1533bcb347cd441981fc45a274bff67a4765ae10ae82258dc2c0a196b16d04243449ca8d6c4a926c0b9e259d3b8640");
  const std::vector<uint8_t> e = unhex("010001");
  const std::vector<uint8_t> digest = unhex("5d17b55590d7a05f7ec386f9e8ec0de6f4f78bfefd7f6a5bac6f067298609eab");
  const std::vector<uint8_t> sig = unhex("378c6fc7f69c06a02685864f53f48194bc94185e33fa36560a353d6f5ffa683563f129faf9804e62d92cf3c4cbbada0dbe71454b515537eb7aee9abe2a07e6fcbd37a943e64c053d2650a682f95e0b2f7876a7d7a6b66f2ffd31b7fc097226829f4fa50efc7ed1b0f046b89dde7141a95de5739f15d25dd54d132ea5ea79cf25");
  const std::vector<uint8_t> c1 = unhex("6dfeddef2e4829492473febed35b9141874fdd18c72645ea4479397d4aeecb06499522824951f3a1aafde2caf7300085a3c2b6283bb0645addce8b47501e4a4c7f02faf412b4e5f46ae72c5b22d2854e433fb16f6609792c31c01538a3f4687687308a76b5b1af60e8a32640e0ca4a7fca8e47e0d56e7e1fc20939fe79fbfae7");
  const std::vector<uint8_t> c2 = unhex("4e5cb4d26f0717b0575edce7243375792ad60d826e2d5fe717213b478544023fc896141676caae64d1d09ae697a44af38b548979915de44011e85224e7f967a40e1edecd70baa4cf67835d330544c6cdc88b5bf3a7722e0554bdb9f2e7051883cfd954e2056217ec7257e152ec73d71770bb4e4617252541260b354a136c0572");

  // the private blob (RSA2) as Windows lays it out
  std::vector<uint8_t> blob;
  put_le32(blob, kRsaPrivateMagic); put_le32(blob, 1024); put_le32(blob, 3); put_le32(blob, 128); put_le32(blob, 64); put_le32(blob, 64);
  blob.insert(blob.end(), e.begin(), e.end()); blob.insert(blob.end(), n.begin(), n.end());
  blob.insert(blob.end(), p.begin(), p.end()); blob.insert(blob.end(), q.begin(), q.end());
  RsaKeyParts parts;
  CHECK(rsa_parse_blob(view(blob), &parts) && parts.magic == kRsaPrivateMagic && parts.prime2.size() == 64);
  for (size_t cut = 0; cut < blob.size(); cut += 7) CHECK(!rsa_parse_blob(ConstByteView(blob.data(), cut), &parts));   // truncated
  std::vector<uint8_t> longer = blob;
  longer.push_back(0);
  CHECK(!rsa_parse_blob(view(longer), &parts));

  std::vector<uint8_t> full(rsa_full_blob_size(3, 128, 64, 64));
  CHECK(full.size() == 24 + 3 + 128 * 2 + 64 * 5);
  CHECK(rsa_complete(view(blob), ByteView(full.data(), full.size())));
  CHECK(rsa_parse_blob(view(full), &parts) && parts.magic == kRsaFullPrivateMagic);
  CHECK(same_bytes(parts.exponent1.data(), dp.data(), 64) && same_bytes(parts.exponent2.data(), dq.data(), 64) && same_bytes(parts.coefficient.data(), qinv.data(), 64));
  for (size_t bit = 0; bit < 64 * 8; bit += 61) {   // a flipped bit in a prime: n = p q no longer holds
    std::vector<uint8_t> bad = blob;
    bad[24 + 3 + 128 + bit / 8] ^= uint8_t(1u << (bit % 8));
    std::vector<uint8_t> out(full.size());
    CHECK(!rsa_complete(view(bad), ByteView(out.data(), out.size())));
  }

  CounterRandom random;
  std::vector<uint8_t> s(128);
  CHECK(rsa_sign(RsaPadding::Pkcs1V15, RsaDigest::Sha256, HashKind::Sha256, 0, parts, view(digest), random, ByteView(s.data(), s.size())));
  CHECK(s == sig);   // PKCS #1 v1.5 is deterministic: OpenSSL's signature
  CHECK(rsa_verify(RsaPadding::Pkcs1V15, HashKind::Sha256, view(n), view(e), digest.data(), view(s)));
  CHECK(!rsa_sign(RsaPadding::Pkcs1V15, RsaDigest::Sha256, HashKind::Sha256, 0, parts, ConstByteView(digest.data(), 20), random, ByteView(s.data(), s.size())));
  CHECK(rsa_sign(RsaPadding::Pkcs1V15, RsaDigest::None, HashKind::Sha256, 0, parts, view(digest), random, ByteView(s.data(), s.size())));
  CHECK(rsa_verify_ex(RsaPadding::Pkcs1V15, RsaDigest::None, HashKind::Sha256, 0, view(n), view(e), view(digest), view(s)));
  CHECK(!rsa_verify(RsaPadding::Pkcs1V15, HashKind::Sha256, view(n), view(e), digest.data(), view(s)));
  for (uint32_t salt : {0u, 20u, 32u, 62u}) {
    CHECK(rsa_sign(RsaPadding::Pss, RsaDigest::None, HashKind::Sha256, salt, parts, view(digest), random, ByteView(s.data(), s.size())));
    CHECK(rsa_verify_ex(RsaPadding::Pss, RsaDigest::None, HashKind::Sha256, salt, view(n), view(e), view(digest), view(s)));
    CHECK(!rsa_verify_ex(RsaPadding::Pss, RsaDigest::None, HashKind::Sha256, salt + 1, view(n), view(e), view(digest), view(s)));
  }
  CHECK(!rsa_sign(RsaPadding::Pss, RsaDigest::None, HashKind::Sha256, 128, parts, view(digest), random, ByteView(s.data(), s.size())));   // salt too long

  std::vector<uint8_t> plain(128);
  int64_t length = rsa_decrypt(RsaEncryption::Pkcs1V15, HashKind::Sha1, ConstByteView(), parts, view(c1), ByteView(plain.data(), plain.size()));
  CHECK(length == 16 && same_bytes(plain.data(), "secret for pkcs1", 16));
  length = rsa_decrypt(RsaEncryption::Oaep, HashKind::Sha256, ConstByteView(), parts, view(c2), ByteView(plain.data(), plain.size()));
  CHECK(length == 15 && same_bytes(plain.data(), "secret for oaep", 15));
  CHECK(rsa_decrypt(RsaEncryption::Oaep, HashKind::Sha1, ConstByteView(), parts, view(c2), ByteView(plain.data(), plain.size())) == -1);
  CHECK(rsa_decrypt(RsaEncryption::Oaep, HashKind::Sha256, text("label"), parts, view(c2), ByteView(plain.data(), plain.size())) == -1);
  CHECK(rsa_decrypt(RsaEncryption::Oaep, HashKind::Sha256, ConstByteView(), parts, view(c1), ByteView(plain.data(), plain.size())) == -1);
  for (size_t bit = 0; bit < 1024; bit += 37) {
    std::vector<uint8_t> bad = c1;
    bad[bit / 8] ^= uint8_t(1u << (bit % 8));
    CHECK(rsa_decrypt(RsaEncryption::Pkcs1V15, HashKind::Sha1, ConstByteView(), parts, view(bad), ByteView(plain.data(), plain.size())) != 16 ||
          !same_bytes(plain.data(), "secret for pkcs1", 16));
  }
  CHECK(rsa_decrypt(RsaEncryption::Pkcs1V15, HashKind::Sha1, ConstByteView(), parts, view(n), ByteView(plain.data(), plain.size())) == -1);   // not below n

  std::vector<uint8_t> cipher(128);
  for (RsaEncryption padding : {RsaEncryption::Pkcs1V15, RsaEncryption::Oaep}) {
    CHECK(rsa_encrypt(padding, HashKind::Sha384, text("x"), view(n), view(e), text("Hello world"), random, ByteView(cipher.data(), cipher.size())));
    CHECK(rsa_decrypt(padding, HashKind::Sha384, text("x"), parts, view(cipher), ByteView(plain.data(), plain.size())) == 11 && same_bytes(plain.data(), "Hello world", 11));
  }
  std::vector<uint8_t> big_message(117, 'a');
  CHECK(rsa_encrypt(RsaEncryption::Pkcs1V15, HashKind::Sha1, ConstByteView(), view(n), view(e), view(big_message), random, ByteView(cipher.data(), cipher.size())));
  big_message.push_back('a');
  CHECK(!rsa_encrypt(RsaEncryption::Pkcs1V15, HashKind::Sha1, ConstByteView(), view(n), view(e), view(big_message), random, ByteView(cipher.data(), cipher.size())));
  CHECK(!rsa_encrypt(RsaEncryption::None, HashKind::Sha1, ConstByteView(), view(n), view(e), text("short"), random, ByteView(cipher.data(), cipher.size())));
  std::vector<uint8_t> raw(128, 0x11);
  CHECK(rsa_encrypt(RsaEncryption::None, HashKind::Sha1, ConstByteView(), view(n), view(e), view(raw), random, ByteView(cipher.data(), cipher.size())));
  CHECK(rsa_decrypt(RsaEncryption::None, HashKind::Sha1, ConstByteView(), parts, view(cipher), ByteView(plain.data(), plain.size())) == 128 && plain == raw);

  // generation: 512 and 1024 bits (and an odd size), each key checked by completing its own primes again and by a round trip
  for (uint32_t bits : {512u, 1024u, 1032u}) {
    std::vector<uint8_t> key(rsa_generated_blob_size(bits, 65537));
    CHECK(rsa_generate(bits, 65537, random, ByteView(key.data(), key.size())));
    RsaKeyParts made;
    CHECK(rsa_parse_blob(view(key), &made) && made.magic == kRsaFullPrivateMagic && made.bit_length == bits && rsa_modulus_bits(made.modulus) == bits);
    std::vector<uint8_t> again(key.size());
    std::vector<uint8_t> priv(key.begin(), key.begin() + 24 + 3 + made.modulus.size() + made.prime1.size() + made.prime2.size());
    priv[0] = 'R'; priv[1] = 'S'; priv[2] = 'A'; priv[3] = '2';
    CHECK(rsa_complete(view(priv), ByteView(again.data(), again.size())) && again == key);
    const uint32_t k = (bits + 7) / 8;
    std::vector<uint8_t> sg(k);
    CHECK(rsa_sign(RsaPadding::Pss, RsaDigest::None, HashKind::Sha256, 20, made, view(digest), random, ByteView(sg.data(), sg.size())));
    CHECK(rsa_verify_ex(RsaPadding::Pss, RsaDigest::None, HashKind::Sha256, 20, made.modulus, made.exponent, view(digest), view(sg)));
  }
  std::vector<uint8_t> tiny(rsa_generated_blob_size(512, 65537));
  CHECK(!rsa_generate(504, 65537, random, ByteView(tiny.data(), tiny.size())) && !rsa_generate(512, 65536, random, ByteView(tiny.data(), tiny.size())));
}

// A public exponent of 64 bits (Windows' blobs allow 8 bytes): the same primes with e = 2^64 - 5, completed (d, dp, dq computed apart in
// Python), then signed and verified.
static void test_rsa_exponent64() {
  const std::vector<uint8_t> n = unhex("b3cb414789caa03cdb2e4dff09a04cc41038f2085b24f09c40aeecfd9a1828280c8f9a0553674d9c78da7d7d076b24fbe702180262729cc161bdfda0fd0e56032cfdaa24a9018015c5d54d7a722f2f2554f98167800857a88384b54c9602d9457b6b6cdca785c0583eea5c4cf200d388805cfbd3fe89b8ff5f27e250207f140d");
  const std::vector<uint8_t> p = unhex("dcda0f7469aaa764b640ac140c36c92b83240898b6ff9309ca0892c272b8032096204707179a7060ba1515bd7c5cb591e9be025082ca0c8f2aecd04b95dd3a93");
  const std::vector<uint8_t> q = unhex("d0686acc747838fd3bc1503dd63651a25c973f392ca4b74cf3004753abe4d1041d948a0fa2aa309f5ff6ac8f0d95b404ae72d351bc308ff32ff51b2036057adf");
  const std::vector<uint8_t> e = unhex("fffffffffffffffb");
  const std::vector<uint8_t> d = unhex("51ef480b06cc144114f00bb1457942bf009c88a3d9ab693fbf8728fc6a08d70220796c8cbf1f444f7b584ac81b367fedf6cfb7a5a2c38b1535825ace0017229d495c63e7d173c78e6caf66c1a7f2162d00ef8aa6962750edf6ae2d013895b76d8fc12c9e316243e2d9baa61d6e4c30705b96b477378ede51cbeacef0f727ea6b");
  const std::vector<uint8_t> dp = unhex("84f3a7035c78a1e27e08a1a46da01ed1d24d890bf83989ae7ff69eb1b0e78300fd63d53d9b2ae9cc08edda7c40229257cb2f8ff0e4c28841e70212bb4113e19d");
  const std::vector<uint8_t> dq = unhex("7534b80a36537699db6a49698fd578f30038741cb746c677fb0c9931e92ffc4ea3f821407ca3933ecba8248fc54c45fce9ea947bf52777072716c3cb37f28c39");
  std::vector<uint8_t> blob;
  put_le32(blob, kRsaPrivateMagic); put_le32(blob, 1024); put_le32(blob, 8); put_le32(blob, 128); put_le32(blob, 64); put_le32(blob, 64);
  blob.insert(blob.end(), e.begin(), e.end()); blob.insert(blob.end(), n.begin(), n.end());
  blob.insert(blob.end(), p.begin(), p.end()); blob.insert(blob.end(), q.begin(), q.end());
  std::vector<uint8_t> full(rsa_full_blob_size(8, 128, 64, 64));
  CHECK(rsa_complete(view(blob), ByteView(full.data(), full.size())));
  RsaKeyParts parts;
  CHECK(rsa_parse_blob(view(full), &parts) && parts.magic == kRsaFullPrivateMagic && parts.exponent.size() == 8);
  CHECK(same_bytes(parts.exponent1.data(), dp.data(), 64) && same_bytes(parts.exponent2.data(), dq.data(), 64) &&
        same_bytes(parts.private_exponent.data(), d.data(), 128));
  CounterRandom random;
  const std::vector<uint8_t> digest = unhex("5d17b55590d7a05f7ec386f9e8ec0de6f4f78bfefd7f6a5bac6f067298609eab");
  std::vector<uint8_t> s(128);
  CHECK(rsa_sign(RsaPadding::Pkcs1V15, RsaDigest::Sha256, HashKind::Sha256, 0, parts, view(digest), random, ByteView(s.data(), s.size())));
  CHECK(rsa_verify(RsaPadding::Pkcs1V15, HashKind::Sha256, view(n), view(e), digest.data(), view(s)));
  s[5] ^= 1;
  CHECK(!rsa_verify(RsaPadding::Pkcs1V15, HashKind::Sha256, view(n), view(e), digest.data(), view(s)));
  // nine bytes of exponent are more than the blobs allow
  std::vector<uint8_t> e9 = unhex("01fffffffffffffffb");
  CHECK(!rsa_verify(RsaPadding::Pkcs1V15, HashKind::Sha256, view(n), view(e9), digest.data(), view(s)));
}

// MD2 (RFC 1319 appendix A.5), HMAC-MD2's parts, AES-CMAC with 192- and 256-bit keys, AES-GCM in pieces and with AES-192, and AES-CCM,
// against OpenSSL's output (and for MD2 beyond the RFC's vectors an independent implementation).
static void test_cng_symmetric() {
  uint8_t d[16];
  md2(text(""), d); CHECK(hex(d, 16) == "8350e5a3e24c153df2275c9f80692773");
  md2(text("a"), d); CHECK(hex(d, 16) == "32ec01ec4a6dac72c0ab96fb34c0b5d1");
  md2(text("abc"), d); CHECK(hex(d, 16) == "da853b0d3f88d99b30283a69e6ded6bb");
  md2(text("message digest"), d); CHECK(hex(d, 16) == "ab4f496bfb2a530b219ff33031fe06b0");
  md2(text("abcdefghijklmnopqrstuvwxyz"), d); CHECK(hex(d, 16) == "4e8ddff3650292ab5a4108c3aa47940b");
  md2(text("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"), d); CHECK(hex(d, 16) == "da33def2a42df13975352846c30338cd");
  md2(text("12345678901234567890123456789012345678901234567890123456789012345678901234567890"), d); CHECK(hex(d, 16) == "d5976f79d83d3a0dc9806c3c66f3efd8");
  std::vector<uint8_t> long_message(1000);
  for (size_t i = 0; i < long_message.size(); ++i) long_message[i] = uint8_t(i * 7 + 1);
  md2(view(long_message), d); CHECK(hex(d, 16) == "e715e1cae0c3bb169e36c123df4f702a");

  uint8_t key[32], m[64], iv[13], aad[20], pt[37];
  for (int i = 0; i < 32; ++i) key[i] = uint8_t(i);
  for (int i = 0; i < 64; ++i) m[i] = uint8_t(i * 7 + 1);
  for (int i = 0; i < 13; ++i) iv[i] = uint8_t(0xa0 + i);
  for (int i = 0; i < 20; ++i) aad[i] = uint8_t(0x40 + i);
  for (int i = 0; i < 37; ++i) pt[i] = uint8_t(0x10 + i);
  uint8_t mac[16];
  CHECK(aes_cmac(ConstByteView(key, 24), ConstByteView(), mac) && hex(mac, 16) == "ec12390ea0a7ed15d9d37a6eca1fc990");
  CHECK(aes_cmac(ConstByteView(key, 24), ConstByteView(m, 64), mac) && hex(mac, 16) == "c56775daa839e2138a414cf185c8074a");
  CHECK(aes_cmac(ConstByteView(key, 24), ConstByteView(m, 40), mac) && hex(mac, 16) == "f7386153a30ebb9c5fd5dd91f55836c9");
  CHECK(aes_cmac(ConstByteView(key, 32), ConstByteView(), mac) && hex(mac, 16) == "6bf0a293d8cba0101f0089727691b7fb");
  CHECK(aes_cmac(ConstByteView(key, 32), ConstByteView(m, 64), mac) && hex(mac, 16) == "b911890e74944c623128a58abd2821bc");
  CHECK(aes_cmac(ConstByteView(key, 32), ConstByteView(m, 40), mac) && hex(mac, 16) == "ec245fd6101e7c47ba8b1bedb2e1d53f");
  CHECK(!aes_cmac(ConstByteView(key, 20), ConstByteView(m, 40), mac));

  // GCM: AES-192 in one piece; AES-128 in pieces (AAD of 16 + 4, data of 16 + 16 + 5) gives the one-piece result; GMAC (no data)
  {
    AesGcm gcm;
    CHECK(gcm.set_key(ConstByteView(key, 24)));
    uint8_t data[37], tag[16];
    memcpy(data, pt, 37);
    gcm.seal(iv, ConstByteView(aad, 20), ByteView(data, 37), tag);
    CHECK(hex(data, 37) == "2b73ac71ed460e64e62ca5daf3c0ea66b4360931b91768febaa500c05a9f9614bb6ff69fec");
    CHECK(hex(tag, 16) == "81a713278d8efb9d207d28788020f2f4");
    CHECK(gcm.open(iv, ConstByteView(aad, 20), ByteView(data, 37), tag) && same_bytes(data, pt, 37));
    CHECK(!gcm.set_key(ConstByteView(key, 20)));
  }
  {
    AesGcm gcm;
    CHECK(gcm.set_key(ConstByteView(key, 16)));
    uint8_t y[16] = {}, data[37], tag[16];
    memcpy(data, pt, 37);
    gcm.ghash(y, ConstByteView(aad, 16));
    gcm.ghash(y, ConstByteView(aad + 16, 4));
    gcm.ctr_at(iv, 0, ByteView(data, 16));
    gcm.ghash(y, ConstByteView(data, 16));
    gcm.ctr_at(iv, 1, ByteView(data + 16, 16));
    gcm.ghash(y, ConstByteView(data + 16, 16));
    gcm.ctr_at(iv, 2, ByteView(data + 32, 5));
    gcm.ghash(y, ConstByteView(data + 32, 5));
    gcm.finish(iv, y, 20, 37, tag);
    CHECK(hex(data, 37) == "ba972aa86a9c251d9261af1b5a0fae7f73cf012ba7321b880d395bb06ea0a187aa9277023b");
    CHECK(hex(tag, 16) == "835eec4fbfed930b59455e8122ee61d3");
    uint8_t g[16] = {};
    gcm.ghash(g, ConstByteView(m, 40));
    gcm.finish(iv, g, 40, 0, tag);
    CHECK(hex(tag, 16) == "6471799da18021cbeedf87b3005dd6e1");
  }
  {
    AesGcm gcm;
    CHECK(gcm.set_key(ConstByteView(key, 32)));
    uint8_t g[16] = {}, tag[16];
    gcm.ghash(g, ConstByteView(m, 64));
    gcm.finish(iv, g, 64, 0, tag);
    CHECK(hex(tag, 16) == "1eb169f0af188c18359360bb7c5838f3");
  }

  // CCM: nonces of 7 to 13 bytes, tags of 4 to 16, no AAD, AAD that needs the 0xfffe length form, an empty message
  struct CcmCase {
    uint32_t key_bytes, nonce_bytes, tag_bytes, aad_bytes, data_bytes;
    const char *ct, *tag;
  };
  static const CcmCase kCcm[] = {
      {16, 7, 4, 0, 37, "7750e5ba35620ee42248806655c89b02ea35a781a3eacb6be0e6a59cc9ee24d9d1d48302f0", "da07abac"},
      {16, 13, 16, 20, 37, "49bc52c763bb0af75c8c8f63a8a40cf314abaef7afcbfbb53da0857fa3bda5f2fba5e90c62", "5fd336005bffbc133c1f171620203ae9"},
      {24, 12, 8, 20, 37, "0b4f7968de491cd91f1dd4423ec26ab848ed9691d1330d6cb6b5e99541b3f526a319328758", "769e252c64990a46"},
      {32, 11, 14, 20, 0, "", "6f637f49d316b4e9d10546199bcb"},
      {16, 8, 10, 70000, 16, "82fb6b82ebee1b93ba3111b7998c59d9", "d2dcbee4fdd2809cc05b"},
  };
  std::vector<uint8_t> big_aad(70000);
  for (size_t i = 0; i < big_aad.size(); ++i) big_aad[i] = uint8_t(i * 13);
  for (const CcmCase& c : kCcm) {
    Aes aes;
    CHECK(aes.set_key(ConstByteView(key, c.key_bytes)));
    const ConstByteView a = c.aad_bytes == 70000 ? view(big_aad) : ConstByteView(aad, c.aad_bytes);
    uint8_t data[37], tag[16];
    memcpy(data, pt, 37);
    CHECK(aes_ccm_seal(aes, ConstByteView(iv, c.nonce_bytes), a, ByteView(data, c.data_bytes), ByteView(tag, c.tag_bytes)));
    CHECK(hex(data, c.data_bytes) == c.ct);
    CHECK(hex(tag, c.tag_bytes) == c.tag);
    CHECK(aes_ccm_open(aes, ConstByteView(iv, c.nonce_bytes), a, ByteView(data, c.data_bytes), ConstByteView(tag, c.tag_bytes)) && same_bytes(data, pt, c.data_bytes));
    // a flipped bit anywhere (tag, data, AAD, nonce) is refused, and the data is left as it was
    for (uint32_t bit = 0; bit < 8 * (c.tag_bytes + c.data_bytes); bit += 7) {
      CHECK(aes_ccm_seal(aes, ConstByteView(iv, c.nonce_bytes), a, ByteView(data, c.data_bytes), ByteView(tag, c.tag_bytes)));
      uint8_t* target = bit < 8 * c.tag_bytes ? tag + bit / 8 : data + (bit / 8 - c.tag_bytes);
      *target ^= uint8_t(1 << (bit % 8));
      uint8_t before[37];
      memcpy(before, data, 37);
      CHECK(!aes_ccm_open(aes, ConstByteView(iv, c.nonce_bytes), a, ByteView(data, c.data_bytes), ConstByteView(tag, c.tag_bytes)));
      CHECK(same_bytes(before, data, 37));
      memcpy(data, pt, 37);
    }
    uint8_t other_iv[13];
    memcpy(other_iv, iv, 13);
    other_iv[0] ^= 1;
    CHECK(aes_ccm_seal(aes, ConstByteView(iv, c.nonce_bytes), a, ByteView(data, c.data_bytes), ByteView(tag, c.tag_bytes)));
    CHECK(!aes_ccm_open(aes, ConstByteView(other_iv, c.nonce_bytes), a, ByteView(data, c.data_bytes), ConstByteView(tag, c.tag_bytes)));
  }
  CHECK(aes_ccm_sizes(13, 16, 65535) && !aes_ccm_sizes(13, 16, 65536) && !aes_ccm_sizes(6, 16, 1) && !aes_ccm_sizes(14, 16, 1));
  CHECK(!aes_ccm_sizes(12, 5, 1) && !aes_ccm_sizes(12, 2, 1) && !aes_ccm_sizes(12, 18, 1) && aes_ccm_sizes(7, 4, uint64_t(1) << 60));
}

// P-521 against OpenSSL: public keys of two fixed scalars, their ECDH secret, OpenSSL's signatures (over a SHA-512 and a SHA-256 sized digest)
// verified, and signatures of our own verified and refused when changed; generated keys are in range.

// DSA domains, keys and signatures made by OpenSSL 3 (FIPS 186-2 with SHA-1, FIPS 186-4 with SHA-256; the signatures over the first 20 and
// all 64 bytes of digest[i] = i * 7 + 1), and a modular exponentiation done by Python.
struct DsaVectors {
  const char *seed;
  uint32_t counter;
  const char *p, *q, *g, *x, *y, *sig20, *sig64;
};
static void test_dsa_vectors(const DsaVectors& v, DsaStandard standard) {
  const std::vector<uint8_t> seed = unhex(v.seed), p = unhex(v.p), q = unhex(v.q), g = unhex(v.g);
  CounterRandom random;
  std::vector<uint8_t> p2(p.size()), q2(q.size()), g2(g.size());
  uint32_t counter = 0;
  CHECK(dsa_primes_from_seed(standard, view(seed), random, ByteView(p2.data(), p2.size()), ByteView(q2.data(), q2.size()), &counter));
  CHECK(p2 == p && q2 == q && counter == v.counter);
  CHECK(dsa_generator(view(p), view(q), ByteView(g2.data(), g2.size())));
  // OpenSSL's g comes from the same method (h = 2 up)
  CHECK(g2 == g);
  // another seed gives other numbers or none
  std::vector<uint8_t> other = seed;
  other[other.size() - 1] ^= 1;
  CHECK(!dsa_primes_from_seed(standard, view(other), random, ByteView(p2.data(), p2.size()), ByteView(q2.data(), q2.size()), &counter) || p2 != p);
  if (!*v.x) return;
  const std::vector<uint8_t> x = unhex(v.x), y = unhex(v.y), sig20 = unhex(v.sig20), sig64 = unhex(v.sig64);
  const DsaDomain domain{view(p), view(q), view(g)};
  std::vector<uint8_t> y2(p.size());
  CHECK(ffc_pow(view(p), view(g), view(x), true, ByteView(y2.data(), y2.size())) && y2 == y);
  uint8_t digest[64];
  for (int i = 0; i < 64; ++i) digest[i] = uint8_t(i * 7 + 1);
  CHECK(dsa_verify(domain, view(y), ConstByteView(digest, 20), view(sig20)));
  CHECK(dsa_verify(domain, view(y), ConstByteView(digest, 64), view(sig64)));
  CHECK(!dsa_verify(domain, view(y), ConstByteView(digest + 1, 20), view(sig20)));
  // bit flips anywhere in the signature, and r or s out of range, are refused
  for (size_t i = 0; i < sig64.size(); i += 7) {
    std::vector<uint8_t> bad = sig64;
    bad[i] ^= uint8_t(1u << (i % 8));
    CHECK(!dsa_verify(domain, view(y), ConstByteView(digest, 64), view(bad)));
  }
  std::vector<uint8_t> bad(sig64.size(), 0);
  CHECK(!dsa_verify(domain, view(y), ConstByteView(digest, 64), view(bad)));
  std::copy(q.begin(), q.end(), bad.begin());
  std::copy(sig64.begin() + q.size(), sig64.end(), bad.begin() + q.size());
  CHECK(!dsa_verify(domain, view(y), ConstByteView(digest, 64), view(bad)));
  CHECK(!dsa_verify(domain, view(y), ConstByteView(digest, 64), ConstByteView(sig64.data(), sig64.size() - 1)));
  // our signatures verify, with the key from the vectors and with a new one
  std::vector<uint8_t> sig(2 * q.size()), x2(q.size());
  for (int round = 0; round < 3; ++round) {
    CHECK(dsa_sign(domain, view(x), ConstByteView(digest, 20 + round * 22), random, ByteView(sig.data(), sig.size())));
    CHECK(dsa_verify(domain, view(y), ConstByteView(digest, 20 + round * 22), view(sig)));
    digest[0] ^= 1;
    CHECK(!dsa_verify(domain, view(y), ConstByteView(digest, 20 + round * 22), view(sig)));
  }
  CHECK(dsa_generate_key(domain, random, ByteView(x2.data(), x2.size()), ByteView(y2.data(), y2.size())));
  CHECK(x2 != x && dsa_sign(domain, view(x2), ConstByteView(digest, 32), random, ByteView(sig.data(), sig.size())));
  CHECK(dsa_verify(domain, view(y2), ConstByteView(digest, 32), view(sig)) && !dsa_verify(domain, view(y), ConstByteView(digest, 32), view(sig)));
  // x of 0 or of q is refused
  std::vector<uint8_t> zero(q.size(), 0);
  CHECK(!dsa_sign(domain, view(zero), ConstByteView(digest, 20), random, ByteView(sig.data(), sig.size())));
  CHECK(!dsa_sign(domain, view(q), ConstByteView(digest, 20), random, ByteView(sig.data(), sig.size())));
}

static void test_dsa() {
  const DsaVectors fips186_2_1024 = {"24e595ae39cb863896cf960479921e26585f777c", 312, "c0c8f6a16e0b14f251204413bb92988c7266de83d8a23956fbcab68af8d56cf6cad6596a1fdcd39f267ccede813da14d788aa654c40e91109e44746fa6f71f69abc2d630e6faf9cf2eda8e1115dbf00457cbdd52ca55893a62f80a5d183421872bebb273840820ef1171a80c0776030630c5f927bc15352e38d9669e1ab4e3d9", "beb2d6e849c8527df35085b78b924a8771fa16c9", "98a2a4658ac82dfc8fc264eac24e175cb4493949b7a6185f9526375fc5a7e832546663c07710e6a1fb935b7e008f704d9e9caca9b9d7c03388784a5293df5f9fe61f6a8d8291489383b47036e4d72b22a121ad0f87051194fec1c2cd8a277e190ff593e4724d37e33b7c5e6ace8871cde884c00845a424f7e1dbb9ef35134246", "95f3b31ac95e139667263ef3cb5eb15f5d5edb2a", "c0b525e4975d1e7e997aa9913952b234aa366a49c2bd3e4f08d6890e0a11085fcbf3a48fd9fadcfc8a17dc99594153d4ca35e19019dcc4710f04ae7ff944bf39d7c09273ff3f404b1b6d60c485c416a602ac0314e10825686871810ed561fe9ff54eaed1ec9e11b658e98e2749ec9b0ff6a2a4418148e6db68c7b0850e79c0e7", "b111ad39083acc15b50165cea478bb3cd093eddc554e56d77c2448034ee7a871b29d241f42f39e36", "8ec6beeaacccec128ba55d001d264229a0d38080bc63b1c56866b4c307b787308a54b527c6e2bc46"};
  const DsaVectors fips186_2_512 = {"e2ebc8e25f64c3614b8e07291e88ee78fc12be36", 26, "b7a5eed7d5774d5d07a58181d019cb411c462b7b30488998dc2d433e697b784a0d82dc3ecf51e6ba189377463ac0e4855da7727a0c8d93ad0be9fb0376f1ca1f", "dd50c48e3bf5a5927f75c51442be05e42cb7cd71", "4cf43fcbee1ac12fae3d43ad5c8e9d52ec9b34599727b7037335130c4543cc9c48b72899149e0806e18d368fffbc255138a1fce8025688c4e9634e9c8e2ad5cf", "", "", "", ""};
  const DsaVectors fips186_4_2048 = {"95ceebc34271f471263504fc04a709d00bab0a2620999e9f80a1a31026a92182", 1646, "ba648c95fe804f00101e12effb73345cfadb07dd3920f8ebe763626266dfb994e314474797131c27763bf01b20b2ae6e283d2a040919e5f4f8ae571801394903a19181259d2001c613822d48ce1e813f054a04adf239f9b853463f5243c6c0ace38d08e8e3e75497b536be63bbd98996adb4080ddd356bfe52e95fe9a47de0e3ad6226a21ef4cbc56da77cbb019e54283af16ec6e613dee4104bde2d5018dc25a245d8684ea673b0bbe82d7a12eb6fde491b7dcc8828ebf0aaa84a0ff5499575652ef6900129821c6298e8cb2fe8ac92f6e6376a0eebfdc380a56da25e4b606669f6811c7e262878dcfd7c6a7a42ec90dcf2db948f03d1a689a9094733b7ddd7", "c3258be5d98b178afea9ab2ea0018c311f7e8e22cbd1fe90215e68d762aa2bc9", "4142a41807f8b6395cae349b6225ea5da2c1fd169479c8ae5f9e306baf95639d6a0eab3a95ad8c4b7e3f085ca5480bd10cc5598929e2b423dd0a8a9ec2347477ef6a6e934d18dbf399f9c05d2115ac71aba5f692825ac1eb7fcdf9ebd3b9b655600cb8527310c56f318d653b04088ba1eba5508bb2d77b94f333387316561f2aa759f7ba0a9532f746919cb9da21c51a9ac7bd1bae331efbcac4a805733f4e83f0c726b1cd4c1d9b394aa44855ffe4f1972081b1b42280b666439d65417755dec7bced931d2f51181e51aa1dd3c4b8ff478bc199d9bc38e9983b08af41ecd9ed8b734ab7e7a538d9b7352b5c12efda62abc218f0218b570edf78508ab1b9f9a6", "9a3f20b012b3c8b448d3053bc840cb02e0e0a0217f9ebe01ce68a1b10dbbd661", "45fbe274edb462b8e72a5ce5eb57ab59e7fc7dcf5aa5577effef6ba9d24eac265652ae9a7e16c6bb574312015bbf846f53c54cdde6c23a24ca334a907411d80325212356013902782e42a29f11be55ebbd5e5199dd7a82592191b701392b5d3c42685e1379436402ce6712099c750bc395936b7d5bcf2d142ab5e1cc5b4a121efb7f06bde944597b47923fdbaed1b18c6bddc08c7693a5c52d83111239141977f01e3a74a7efbcb0b704db0c5c98e83b1877b55980d4f9f8358ecdc1725d726d6c57bda74ffba016a258f2c3a824c5f2c9e18a30419a2eb9c9e134dfa938f51e6d8c21eed9ceb8574608f54ce1f761942363ec00b791a896c82d6cf5f11a0e8b", "5512d0974f47e3889ddb0f408b5c3bab0a2e9bf550bf125473d1ad3072b4ba5f353b148891d3d315bc61c77585ed6336b8be85bd2b50d29cd049efc0b1bc8022", "380cc3f2a885e39d939174bca022ef4d885cb87a41d49ca16d97d46b02f5849d0d8056bedbd54c689946530388deeba0ceca5ac7c9522ad4727b23e26ec2f175"};
  test_dsa_vectors(fips186_2_1024, DsaStandard::Fips186_2);
  test_dsa_vectors(fips186_2_512, DsaStandard::Fips186_2);
  test_dsa_vectors(fips186_4_2048, DsaStandard::Fips186_4);
  // sizes outside the standards
  CounterRandom random;
  std::vector<uint8_t> p(128), q(20), g(128), seed(20);
  uint32_t counter = 0;
  CHECK(!dsa_primes_from_seed(DsaStandard::Fips186_4, view(seed), random, ByteView(p.data(), 128), ByteView(q.data(), 20), &counter));
  CHECK(!dsa_primes_from_seed(DsaStandard::Fips186_2, view(seed), random, ByteView(p.data(), 128), ByteView(q.data(), 16), &counter));
  // a whole new domain, and a key in it
  CHECK(dsa_generate_domain(DsaStandard::Fips186_2, random, ByteView(p.data(), 128), ByteView(q.data(), 20), ByteView(g.data(), 128),
                            ByteView(seed.data(), 20), &counter));
  std::vector<uint8_t> p2(128), q2(20);
  uint32_t counter2 = 0;
  CHECK(dsa_primes_from_seed(DsaStandard::Fips186_2, view(seed), random, ByteView(p2.data(), 128), ByteView(q2.data(), 20), &counter2) && p2 == p &&
        q2 == q && counter2 == counter);
  const DsaDomain domain{view(p), view(q), view(g)};
  std::vector<uint8_t> x(20), y(128), sig(40);
  uint8_t digest[20] = {1, 2, 3};
  CHECK(dsa_generate_key(domain, random, ByteView(x.data(), 20), ByteView(y.data(), 128)));
  CHECK(dsa_sign(domain, view(x), ConstByteView(digest, 20), random, ByteView(sig.data(), 40)) &&
        dsa_verify(domain, view(y), ConstByteView(digest, 20), view(sig)));
  // q that does not divide p - 1
  std::vector<uint8_t> q3 = q;
  q3[19] ^= 2;
  CHECK(!dsa_generator(view(p), view(q3), ByteView(g.data(), 128)));
  // a modular exponentiation in a 2048-bit group, public and constant-time
  std::vector<uint8_t> big = unhex("ba648c95fe804f00101e12effb73345cfadb07dd3920f8ebe763626266dfb994e314474797131c27763bf01b20b2ae6e283d2a040919e5f4f8ae571801394903a19181259d2001c613822d48ce1e813f054a04adf239f9b853463f5243c6c0ace38d08e8e3e75497b536be63bbd98996adb4080ddd356bfe52e95fe9a47de0e3ad6226a21ef4cbc56da77cbb019e54283af16ec6e613dee4104bde2d5018dc25a245d8684ea673b0bbe82d7a12eb6fde491b7dcc8828ebf0aaa84a0ff5499575652ef6900129821c6298e8cb2fe8ac92f6e6376a0eebfdc380a56da25e4b606669f6811c7e262878dcfd7c6a7a42ec90dcf2db948f03d1a689a9094733b7ddd7"), base = unhex("4142a41807f8b6395cae349b6225ea5da2c1fd169479c8ae5f9e306baf95639d6a0eab3a95ad8c4b7e3f085ca5480bd10cc5598929e2b423dd0a8a9ec2347477ef6a6e934d18dbf399f9c05d2115ac71aba5f692825ac1eb7fcdf9ebd3b9b655600cb8527310c56f318d653b04088ba1eba5508bb2d77b94f333387316561f2aa759f7ba0a9532f746919cb9da21c51a9ac7bd1bae331efbcac4a805733f4e83f0c726b1cd4c1d9b394aa44855ffe4f1972081b1b42280b666439d65417755dec7bced931d2f51181e51aa1dd3c4b8ff478bc199d9bc38e9983b08af41ecd9ed8b734ab7e7a538d9b7352b5c12efda62abc218f0218b570edf78508ab1b9f9a6"), out(256);
  std::vector<uint8_t> e(128);
  for (size_t i = 0; i < e.size(); ++i) e[i] = uint8_t("\x01\x23\x45\x67\x89\xab\xcd\xef"[i % 8]);
  CHECK(ffc_pow(view(big), view(base), view(e), false, ByteView(out.data(), 256)) && hex(out.data(), 256) == "90f1aa973d8ab05f4bdfc62fe3837c1ec550575b306778b3848bd6c873620f2bfeddda2f7a5e282622ba36e68bc26469c45f15726ec57319bc33acc2cb453d008fed5818c20f85e76aa8c284a2451f02e3e6a3f7ec8340f129590f34cff6165ee02d2c8e93c0c95d572a2ee585ea8aca8a07f2ada373b4c167336dffdd99df41d2ba80e795975b407378d066d7aef7645ef1c4565ecea35e42aeb6bddcac90fc9bf8dae4f86b521ee83b22b3269fbfc6a5ae3ea0895d4bccd534ad0ee5ff51e526faab86e1dfd3383fe416184cd51fe9662e9d2fdf152f3e27190905d85e37959c7b81cb55b3dc861c4f2a72574b2a11b59337cbfbe2a1bbddda2f7884c02688");
  CHECK(ffc_pow(view(big), view(base), view(e), true, ByteView(out.data(), 256)) && hex(out.data(), 256) == "90f1aa973d8ab05f4bdfc62fe3837c1ec550575b306778b3848bd6c873620f2bfeddda2f7a5e282622ba36e68bc26469c45f15726ec57319bc33acc2cb453d008fed5818c20f85e76aa8c284a2451f02e3e6a3f7ec8340f129590f34cff6165ee02d2c8e93c0c95d572a2ee585ea8aca8a07f2ada373b4c167336dffdd99df41d2ba80e795975b407378d066d7aef7645ef1c4565ecea35e42aeb6bddcac90fc9bf8dae4f86b521ee83b22b3269fbfc6a5ae3ea0895d4bccd534ad0ee5ff51e526faab86e1dfd3383fe416184cd51fe9662e9d2fdf152f3e27190905d85e37959c7b81cb55b3dc861c4f2a72574b2a11b59337cbfbe2a1bbddda2f7884c02688");
  CHECK(!ffc_pow(view(big), view(base), view(e), true, ByteView(out.data(), 255)));
  big[255] ^= 1;   // an even modulus
  CHECK(!ffc_pow(view(big), view(base), view(e), true, ByteView(out.data(), 256)));
}

static void test_p521() {
  const std::vector<uint8_t> d1 = unhex("012a4f7499bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a");
  const std::vector<uint8_t> d2 = unhex("00d3dee9f4ff0a15202b36414c57626d78838e99a4afbac5d0dbe6f1fc07121d28333e49545f6a75808b96a1acb7c2cdd8e3eef9040f1a25303b46515c67727d8893");
  const char* q1 = "0400f349e5e5f6d1fcdd936c8b8f4c93059cfb9802b86c3634af92ada2d3905af859b544ddeeb85c0220e573a41e854201c448aceb253efb5c5bf3845acaf251047707003eb04f23f985db5dcb986687cad90378bd588c00a01f9af534e74f6303e4a33469776717da6f7759d44ab11842cf56b6b4817fc17c9af99d0ae0df978e86d8bc3f";
  const char* q2 = "040070de0a68375c5f4c21d7141be6c5112ab1f3365156314170276c978ed1a35cb013e0933ea6317ed56b0b2fb8cb8ec7c6c8b0935c42b387943e93be066f7f09d8bc00814ee6e8ff4f1b62f885f73f14b8976117b4de208549b713043d9d6bc425df0a07ba3300b9eae63f1fb2164d0755c2c06d8f200b832683c6e94a956e729f57cb79";
  CHECK(ec_field_size(EcCurve::P521) == 66 && ec_point_size(EcCurve::P521) == 133);
  uint8_t point[kMaxEcPoint], shared[kMaxEcField];
  CHECK(ec_public_key(EcCurve::P521, d1.data(), point) && hex(point, 133) == q1);
  CHECK(ec_public_key(EcCurve::P521, d2.data(), point) && hex(point, 133) == q2);
  const std::vector<uint8_t> p1 = unhex(q1), p2 = unhex(q2);
  CHECK(ec_point_valid(EcCurve::P521, view(p1)));
  CHECK(ec_ecdh(EcCurve::P521, d1.data(), view(p2), shared) && hex(shared, 66) == "007f8de4dcf6310ead2b7204c6fce8a0160b02ef1e85638a7c4575f898d59d7684b5da12ad8e519f47ed3fe040a9d19f3144ad5f5843c8f379d47d9dcc7044a07c06");
  CHECK(ec_ecdh(EcCurve::P521, d2.data(), view(p1), shared) && hex(shared, 66) == "007f8de4dcf6310ead2b7204c6fce8a0160b02ef1e85638a7c4575f898d59d7684b5da12ad8e519f47ed3fe040a9d19f3144ad5f5843c8f379d47d9dcc7044a07c06");
  std::vector<uint8_t> bad = p2;
  bad[70] ^= 1;
  CHECK(!ec_point_valid(EcCurve::P521, view(bad)) && !ec_ecdh(EcCurve::P521, d1.data(), view(bad), shared));
  uint8_t digest[64];
  for (int i = 0; i < 64; ++i) digest[i] = uint8_t(i * 3 + 9);
  const std::vector<uint8_t> s512 = unhex("007d70e356932b40a1db449f19d9dfc48aa150540a070efdfefcc482e006377513409f20a989db1f947924370df3139750ede037d1a044211fc2fb78091905bbaf6f0110ab63f0c3301019e1a22dd01f487eff345937763f582cdd923d10467dc0ab3b047426972a1cfa5b658fd5ad6ed2e24b847da42b8424cee0e35a4a2de6078e27c7");
  const std::vector<uint8_t> s256 = unhex("01b868f61e83598636f3bac8563251ca552f20e0f7913a025278dd00d77bb46565be7f29645ba4f134aabbe4b1b0ada91470ba7ddabe6577367603e5a301c54e5e1000f18326183addd03178c9492e1622a83d16955bd057a53f1c530ddbd346f569a61a3a054fb53923fc44865cc05194deb3b9b86dccd58febd40b28250124f9b58b4d");
  CHECK(ecdsa_verify(EcCurve::P521, view(p1), digest, 64, ConstByteView(s512.data(), 66), ConstByteView(s512.data() + 66, 66)));
  CHECK(ecdsa_verify(EcCurve::P521, view(p1), digest, 32, ConstByteView(s256.data(), 66), ConstByteView(s256.data() + 66, 66)));
  CHECK(!ecdsa_verify(EcCurve::P521, view(p2), digest, 64, ConstByteView(s512.data(), 66), ConstByteView(s512.data() + 66, 66)));
  CounterRandom random;
  uint8_t signature[132], key[66];
  for (int round = 0; round < 4; ++round) {
    CHECK(ec_generate_private(EcCurve::P521, random, key) && key[0] <= 1);
    CHECK(ec_public_key(EcCurve::P521, key, point) && ec_point_valid(EcCurve::P521, ConstByteView(point, 133)));
    CHECK(ecdsa_sign(EcCurve::P521, key, digest, 64, random, signature));
    CHECK(ecdsa_verify(EcCurve::P521, ConstByteView(point, 133), digest, 64, ConstByteView(signature, 66), ConstByteView(signature + 66, 66)));
    digest[5] ^= 1;
    CHECK(!ecdsa_verify(EcCurve::P521, ConstByteView(point, 133), digest, 64, ConstByteView(signature, 66), ConstByteView(signature + 66, 66)));
    digest[5] ^= 1;
  }
}

// The Brainpool, P-192/P-224, secp k1 and X9.62 curves against OpenSSL: each key's public point, the ECDH secret both ways, OpenSSL's
// signature of a 32-byte digest (truncated to the order on the smaller curves), and our own signatures.
static void test_other_curves() {
  struct Vector { EcCurve curve; const char *d_a, *q_a, *d_b, *q_b, *shared, *signature; };
  static const Vector kVectors[] = {
      {EcCurve::BrainpoolP160r1,  // brainpoolP160r1
       "160027f2c62c2327915cac91779113c1bc88f02f",
       "0400457127b1aa9135bd8c74235995f6cd33cff8a4b7ffed6787b56f34ebeac511d569f720c963681f",
       "09075164e9ecf1ad12efef49b5cd55f31d424eaf",
       "046711cd76ae3ee3ee5a36bd09db452bd70192a9b96e2aa5fec9677270419b4e460d0e732cd9f90f15",
       "b37471c4d1621f186f888682f6bc6a0f2013f8be",
       "ac9e395ebdd8e38345874bcc70266f4154613c3fe80bd213b7949c55eeecbf8cc782caed541870ab"},
      {EcCurve::BrainpoolP160t1,  // brainpoolP160t1
       "800376c3286f38c1a420cd928b7a9eab2bba1fbf",
       "044a3e6ca572451de53eac08875f952e956bfa14f55df065812db3defd6df0d6e48839f1fa96e41caf",
       "cf36d8715c6c3dcf0508982c1713416c6fb3fc37",
       "04114f8128e0d26e4348966068badf3068a31e3c94bd21f056fae0874267830ffc84a5077d37f4d876",
       "d386ac44b315f6db45419e17a9b4dc9e8b19d1fc",
       "d30e7a1c318ee06b0c5479fa5520a82967421e14157f080791c7d4cfc920fffe65dab6c4848829bc"},
      {EcCurve::BrainpoolP192r1,  // brainpoolP192r1
       "779784c38e1694871c9cb95d948a92d98d55cc29b33dc651",
       "04789e873a9a78eb22e1ba87fa2026e03e39691fa2204de3121e91f7bfeea04b05a001b173d7025687f130a3338490f1cd",
       "06a753df8a811908827ea65ea925ce880968ca4afeb5006e",
       "044b20b828aa8950521c2eb53fa6eadfefdd4c4daf201f1ad2551205f85200242603432c31b7f0ce601c950dc7825673e1",
       "bb161163d18b6f005dbf081ef6f5b15fee6e6c9767317a51",
       "9400c14692b13d30ad986647b0e342638d5178404bff9309a8a059cc05322375616b430afdae9682ac6ed5a916044f49"},
      {EcCurve::BrainpoolP192t1,  // brainpoolP192t1
       "80dfb29023219c064c98e57cf004071d9acb36366afb2f8a",
       "04b1f3d5f67ed571d59d4d6baae08366037f83648a45d1947775278eda57f67407e0f3be00940723394601f621bde3013a",
       "9f5edd860c9e528fed6c224aa35d03df667e4f135a9c2612",
       "0451815422164672112b209d5a9a8f66089a45114f16e2758f91db4558f48d4c436f611840b147041cbbf8f87d6125e5ef",
       "34ba5a25045db065923e8214a710699b852996cd625dcd39",
       "ba1b5ba0318ec412d9932f9670e08fc7f6c10cdd486491b31f2fdfc683a03e42f94cfe2ea9b17dd883b26b8de8440bba"},
      {EcCurve::BrainpoolP224r1,  // brainpoolP224r1
       "ac7e46261c441e8bfeedbe23cce276f694bdf7d64f29c313e446b935",
       "048440e8507a66c1244d39fbb80cbc8197e70f0946309680f2e0ba43384f0921657593cacf0435e67013ee96f6aba21deb64bd6fd3fc796a37",
       "4083395dc64bc717d616db795ee676c73b527bd369d08f305acd830f",
       "0415823a822732a2036d8f4e313df946df546643cc7a12965662c82c6dd1bddffc298bc58da4bf1e3ac93235358f0a8f4c51c7e5641435d47a",
       "9428e76427df9043663309ba34a47c9baebc87b2507321e0773da9f8",
       "4b03f79d589f2793b268eb158bbc38de2302cb323e4404393aa26f70680cfe60c83b9537067cbe2cce140b3b89a2051bf709bdaacccb66ad"},
      {EcCurve::BrainpoolP224t1,  // brainpoolP224t1
       "ceaa689ca484e51ab406dc43b9b1eb96f3663ab591c309a7bf575684",
       "043249c0aff836e7d4dec1146a54563cac7ef32d4b322adace81ddfd79bd7dd3b2bf2625ea84c6ba371eeab11992c04f41cc94c4da478de02a",
       "8802eb88d778a73382f5ff13b9aedbdc2222e15708b59904d33aed12",
       "048d655d4feb00d4a99145a2c7f0d333a1e4495d32c069dc670e40fd1435ab23187f74795ea0d1ac435d76ee495d5ed97f8a3fd243f449d668",
       "44cbf118028bea165ea77aff55b501d3eb94ba45fcf78a568cd29075",
       "5daf12bb4260d1365e67b56ba73902d899a9774a4d981b18345b7c8c1259a210ed04e2ca1e648ff89b9c029cba8d7f8d2209db1ad2703fc8"},
      {EcCurve::BrainpoolP256r1,  // brainpoolP256r1
       "7ffa3a35a38225f2b0abc21f4d62c4b39018354bd66add23cdeb0b4516b2f80e",
       "044ffc30d1417c05c68f7d54f03def0551673661b723ca9454081d12469fa3099333e768c378bf54d634b228e1f4221987ae0e0d4c1d95c31d926b99564122b2cb",
       "1a3d8265163f44e3c0a7f3a98203abbac1153d5ad926291dffd1d9912b4f97b0",
       "046baaa20e5f0b3c10831986f258a1be6f87a254908255379336c324fd9c497c336487b5f36aec3fda181bb5b8f07453dd7d8a823103d266a4b6d78fbd5fdab691",
       "20283ec48bc9c93f2f7f497261c374ed43277b4969fe3fcd582ec59d887ebc2b",
       "0703676a1f0d72e19f6a09a206a6fd9627e9914d0fcbe318f73b569d6c4024c988428330a7d6b93800b9ff3505aabe4c8a201ecba516d7b841e35c88be10dc6e"},
      {EcCurve::BrainpoolP256t1,  // brainpoolP256t1
       "848adab0441f3002863e807112c133865021221b333ece891369473bd9e6f637",
       "04a76303b071746de415126491cb24ed16525dabd5329c64928852e1d5867c1ed384a84265a6f918ab44f8100cdfb69958c40ed3107aff64f02e0a8c47815576f3",
       "4de24edb484b2e882b561483efa1175eecb2c99599a92582e48df10bff8beb74",
       "04a8eb4d1adaaf92b483bb9a922833970ba055f505be06d9ad1a315affe66b1e940f2b80e6bac54f61ab8cdaca7c2dbb0ae7fe4cc399a9beb9e492a3299bef2a53",
       "97ef10b57e34a9c71fea54a7b6fcbb99de3595844be1098888d4876cfdbbe158",
       "32473bb1102dc1de05599f4444df478bac6fc427d1b1074a09bc849b0989f17145eaeb4b936e50251af2c98763851e7c5ef04bdf7e6ee0838d736539888bedfa"},
      {EcCurve::BrainpoolP320r1,  // brainpoolP320r1
       "47891ca19bab38e59f502d744e198ac92fecffe25b246c66ebaadb738d6e1890d82a5734b7622473",
       "044c957a586d28bf5c3c6971be925f84a3f7fcb5c6a384d76c8fa142f9e4d386006db43c1110815889762ddd35d02286dcbad86d2051194f8ffbc521469dc0443c2d0c4919eed8ac4d5b3247d091dce16c",
       "a3ede46e731e00cfbd06f4979c1e289e6f24c1dfb2303280f6532d6bc35fd75cd44560dbcb185814",
       "043ddba0605e7bf61abba7cae55ee54cfd751951cc2a894e855a1b092161eeb84e92cb18f9fd3a5b5a785651026720c4592fc80ea137398b21c517ec9b96b1ec45881d0cc9e2c9a4bcff4538bce562e182",
       "b36d6c414baf4083c02c6131937a50b6c709b379374e84116f513c9bae326aa2115bae2b40ec4f39",
       "c2bca11645edb5f3864d1dca9246b0b46cb0271fd271609207c13ce5e0f8eec8cc120d5f1d66b055bfd1eac2dd127aaa347221a47907870726e9824441f0df8233e107c8421e7655ecffe5da1afde0e7"},
      {EcCurve::BrainpoolP320t1,  // brainpoolP320t1
       "d2f2f1f5ed5f6a7254cc9e68bfad3e82ae588ab20781fe25490373d1016d60ce300c89dd16030330",
       "04531692228d4c1bfd5938d11582374d5975000f2a56924c65a2c600167fd5e0079c33c6bc4ebe477b722bcbc1ae56681edbd1718274754b43e84cbbb48ab8bedd4e30629ef286de78d766be74d1217990",
       "5f8894069f31e6294f86e1cac1449c25bc7662e3f49565169804c1ab4f7dfd7d54f29ceaf71ee1cf",
       "04a5af4ed9092f14d2137794ad75bdff307947f3cff5df6e288ff83d2a85c2c80178affd6953f117b25ce998b7a1f8ec10c22e2c022842bba86510e004e5933f38730f52e871becddb36a9b9828430c821",
       "cd25ebf969fc15297aff2e75dc7bb78e078edf69eefa5a69d3f748fb50cea0e3c83fd10921020e43",
       "51c26d0149a2136ed6fe6f12bd3c6b0b1c1cf5af44280c48152448acffa59370d7001c6f89276e15864ee3b417a649f163b04a73b71989ef1f1050f47cf2872e448b7944cdf3f1aa2eb1b5fee7cc2686"},
      {EcCurve::BrainpoolP384r1,  // brainpoolP384r1
       "5d714db99022306690ffb17cfa999ed21f258fd423b9369a6434e244b3e38fb517baaa1b7c24faa6e4e832661a1be888",
       "043347c5b14b7355327963302aa54e85a3f46ff5bb95d1e1968814912e91e352b30e2b492bac40e33b50873019d269b6443db9f3faf2d93d48ef02ab5e7313a0ceb59f56b810b2c555a59d708a511fe27f99e6eec26f1b155ee86b5f9dc1b47290",
       "79f2de1df28fa76652985a77106118ceee605c681e082ebf1eb54e2711c1ec7524158a405eb4cbc27d5342b6157bb9ee",
       "045a9783d47321627653c1458669d2b28510656dfbc86eab26e081b0df38f041e3e4692ef14aa1c9484a7ed00a70ed666752e89607cdd6a82e893cf462e3e08916be95ef6e2c0afcfc1d603e2816e206c1128deeac4c6d48ba5dfbdbe0e13b11f6",
       "69950263afa191443f938cad762a5d9efadd90f6f0f842851cbd1677e24a0c63989fada830268d416ac29097821035c5",
       "34a4bc3f1b1c64a6686e75f604520e7b5ab9f3a83f57c47174147da2145882eddfe3e768e15a22cd0f209c327fa57842740547a11a027472cafe24cf981d408c39c3506a65a00ebef69573ddc4c3954f86c6ae7c8f49cde9876ebfa03772bac9"},
      {EcCurve::BrainpoolP384t1,  // brainpoolP384t1
       "346f1030d8f63442131ea74f6d71e1c056aa907695610ac49e1e9bcc89e3d00a44b10d212940ceaf46b45adf0b368db4",
       "048451a68b7f2ff24511e5e7cf5857bf8e859160d1b4f783317ed22e9a5216e235cf9c37cf32e444d43fa92212e8a88605115e8f5357f7d3fbd111a81b69389db04025554222f79b6e84a2bc9ad5bf696a0aa0541bb8ccd3edc888a90c767baee8",
       "5ac60fe82015a3408dc0c61656385a78faae9c880cc9b76f6f2842b351fa2e45b193dd92c01563b7104f083f915356d3",
       "047bf5daa9d64af703e0e3abc1919f816ec224e768212ac369dff203e41f855605b81a8b978523574dcb21146f5a573aca659b94330ce2a91b809ed4d1b48b3852e16b356934cd6438c3f1d91076c5ff2bcc4d5eb1063c8827593bf17ebf4db9f8",
       "015446aa7c88d07599b9d14361df7a7205880f31b02707bfb37e3eca93197953df37317b72331c38c9135ae61f00787b",
       "1ed9121fb18fa73c3a0be973b802aa430a0ca1f4ed8043dab612fee81e6f629141a06e309cf84564c3de1346cfbb696451666d2a7cbfa6dc4090517de46200844c9bcd71771107059661451cc75ec7b6f95dcdc054f4cf5c1ec3d51425cdb91e"},
      {EcCurve::BrainpoolP512r1,  // brainpoolP512r1
       "4d197144487f2740580f12b5538f601a383a2e1c07cbcc5b4d49d3c05f6ceb1aa2529ffd4e6714b632a0be964d5931c0d3200427609dfc0bdc1b519843e4ea77",
       "044fb9c9e009f3031fd6167c9b45d75c86b5f07da091db4070b3e421fe4031ebb84c23eb095bce17d46748ba5c08c2934484aec74056321923fcc170259f231ebb7982885cf6281549ea42ce7ca90185100aac33552ffec87865f5222fe8711dd7bac47ee2b43e24505b09185363ba28bc4d5c71af8f5f06bbc5c064172ebdc851",
       "9c318cdde0ca8276578ce0bc102fe49fda962f9f589870d90782fec7fb544e559657b176a90d4e4dcd94182aeabc009fb39f002d587493a958cd778418863cc7",
       "042b71e18fa7e1db7edf8fffdb3329a2e94afa2177af0f1c5bd700cf465bbdfc23a7a4a38ef84e809e32e3a8342f74e99f03649750c5a24c1b6e5509afde0c47f92ce7216a2bf1d20da152cafe7b0c80cb0d9467707ea4291738374fd8920ee369d3cb8b107be0b4524a581995b1c8bc3cbd2a0d7c83239614323cb200bc0b69be",
       "8d6e398cf758bf0bc791ada62be22ba9e83d787188566d5e5bb4c318f649cbff16a93ce16230ab46f9f89965c1c01215602568ccef3caa4d902c6b20f10ecf5d",
       "984408bab4d4959490216e54c6fe91a4f036bf645d1d7f5044f0af7b4f397c3f3b03b5df9540a5b3dee6b9b005033fc433be22e07c36fe5e801b0592871761a77c6c65160dd29add4f02fe1ab5fe69044c525414ec4a186347cfbfa9b2c6c364f5dbef8fdbf5cfbf2dc645376dbce58dcdd419aec2d20c11a5649436ff39560c"},
      {EcCurve::BrainpoolP512t1,  // brainpoolP512t1
       "5eeadda9d6fd8dafd51a62df6d7d2b72e4cc4793f37d4dd146de9f14a38fa2a48e033ebb461dc85e9c8c1c11b23434262f13f4384252767e4bf8e8e50d29732c",
       "049d4bd53bd18b47313bacb98d93ed778b5ea5fe70fd2f192b95e3973786ddfa2ac0282a02e8d044e7d617c466ea17c62c4699876d815a47c9bfd58a4856cdfda9485ff2c7635fc6379239845dc03b7630a43b6ffed2280d89152e7960aae5ed440182cb1fe2e6812155ae3e6fbbc176ad0d006d99285d1bb9616f732a03ecb68f",
       "8343c718200a270d2d018bc8cba1013a71c1facb65ee74f000587cefbe59cd3c7b8c0587e19fd8855f4adb501c45de1eb6ac441f38ad44498f398f1777b0d0b3",
       "048a83898973b9886109e86fada4dbaffb73c81dacf46c6da7e2e150c0a33fb893528af7aedf26dac3e56278fb4d02485a393161216f33122f749cfae850757ac779888c05d9b0e3df9e5dcc6acb6e6d9880908f1e2816a42335738201f340e41038e3fa468f0066034ce42899fc6f99b8ce68d1358742421289a743855c1e262d",
       "697134b0dfb5b58ab474015fbac994a884923b41bfc24389e7f8bdfb32468a7bd995ef7877b54bfd6a4967ddfaed101938387af9c7f7c36c40bc810762ce1678",
       "715d9fc8413048b72842f2feef1913d6467701772ea6d221c65f8edde491432012622168b9d026401510cc483e6d68be024dc9f7027ecb17036b759aaaca6042a5ccc243cee4d9cdc0a23370bcdde6aad5fefe4977aa34c2cf08923bb0df15b6a17b0a32517bbc1059249fac7da1660bafbc9b30369574d10f5c03423c4a3608"},
      {EcCurve::P192,  // prime192v1
       "1e567a7c5407f59aae1ecd194f8cac714da95342a77e7b48",
       "04e9703009d3eaf7cc8de200dec145ef170e211cb5756cd7107555b7dc22f6a0b42202111429c2da623e885e8da8349708",
       "f512306072b910413b1c4e4307661956ab30242391a6e719",
       "04d23afe422099c3745ba13d451ef53394d4b67769f18764b6aa2b08fb2d7cea4afbc3f6acc1a2d61a4d577f86e6c5a205",
       "6999d27e1a513967b3cd3daa221c8a8d3135de621cc0d428",
       "09e4c6438616f0afae088096d8c4d6a34c84007c2e8c58bf6d165852daa28dc72a626eb789dcdfb9d5b8211b1fb907ce"},
      {EcCurve::P224,  // secp224r1
       "2ade7d113540196d6f663fabdf9acc9f5f83152bdddaf570a7cc553a",
       "044ea6b7672bc3ac623993462753fb2138984da7f45b078e2d3b7cc9b153a10509efef0eb677e44d28ba5478be9da04f0eb635c4eaedfdba79",
       "dfc644b822d6d5d68ef893bb20980c1a19dd5892c0e7a282efbd98b5",
       "04ca497c220ee447f14ed779bb4a4b9795c85ef650733a6a23a193a325905f0f305add04092c59a046a9c726d5622e378fa631f787b12123e1",
       "79d5b3f4858baf21f44ebe8b426163fa824733140cc9b5a38f6a90eb",
       "f01ffbfe578174fb8a880675b549d55ef0b3283da62d3d01a08f1880b2bb4a5962598c70393639d0ec46f740afc410a94590eeaf0dbe7600"},
      {EcCurve::Secp192k1,  // secp192k1
       "92377a2917b95cb9e6b7c1497ef06911c5933fad51d86e1b",
       "042e9d19e8db81c38bf55c65aae70789c13f43333e0fa4e04644d255aab823a7d2eeeddf1f964f8f570ed02fc54f9e4a4e",
       "d56ea7e04c9873111b166c92e95d566025ae4be6249308d7",
       "04cc5ea30283a8598e898f88b08c871c2ce5ca3c12e89ed8570cb24b9f7a419e4e4190471f3ddcf8368b5a8867cdaba03f",
       "76d4fc807d516a79fdb7c80be74c888ced7baf6172fde36b",
       "6ef2aed1f94630e66f293ea55b99d41c46b1cff1793bbd042e19d3ed1cfb79971a46d5f7e90fb6da0efbb29dfe4b8e3d"},
      {EcCurve::Secp256k1,  // secp256k1
       "69306742e82357d694427491e0bbcc97040fdd485c104283f29af80d886617cc",
       "04cde4b4e543235757ab718c4ba63de10f146509e703e72d5b495728c8d89925f164ced6ba8658d9c70726f30861b9e7d36d952093ca0be822f434b1f23176ad4f",
       "d1ad5a7ad99888f75f9be34ad8488874ea2ca9521408e5c983fc1edea13aefd7",
       "0418bdd0a86dcc60b9c0c89ab1c887111f76beec553c2328e04f4446a0c297dbcd1538a1bf6853e4e39b43c2933ddad92ef6d67877069be2227742c8bfbf7e58f3",
       "4ba1d682cf0c4585b7a06e233b26fdebce6ad6a5f9a55a3f36b80b45ff29106e",
       "cadbf5fbd49b05180f441d19aa7a3714af93196c75dadcfbe5b74bd73eb9b2cb1059b65fe0cd91e000a19c7a1981cb49664d13da4b809c68ef4046a793f14931"},
      {EcCurve::X962P192v2,  // prime192v2
       "fcb025816faf53edb494d0a19ffc4f3d2a09c46b7e0e1a2e",
       "04d372a1c7ce630e54839db16ac3dfde63a286f46415f58cdbe891d9c5d71f4f27cad0087f5728696cd274ce98cfc9338d",
       "a333cfad58c9f48488c4992aefdd2a757ecfe15fdbe3fe0d",
       "04469ec799d44b524df2eed3c90d7e84c37a092fab5d15793e81dafe0f68b5995452c8f4a6a8185531de771ae8c626e951",
       "0d84a3299b0ab544932ec6b78521ec056b112b81790d3f07",
       "16cfd9dbe95d6386eca5d4d3ff0a445208b71d31e19eb08e10580a000a16a46f816b6aca0c335222d8fec90342ee4e0a"},
      {EcCurve::X962P192v3,  // prime192v3
       "b619e206c7449276468f4b13bdad420bcf503ad09e9ce3ae",
       "04e22e30a2481f62567f523584cc641df366877741c1523ea14735212e687190059e91d4401b86b59923a227f6329b77cd",
       "aed287777b29ee9c20f775bbc5e1d15b31c56d83a0e98825",
       "041c6fd10b815405a99d64a05e447d853f3bf4553f677c1a08c87a58856322e0a2ce7c7f2bc8c5f7bb50c5b832659fa049",
       "4cc362672955486325ba043f9c141d3e4c8ad4ee603bef67",
       "fa44237d601aeb98fb532d64bf87394de820645c3382693f670c5c9fb7775cc6471446fb3a24da22d11825bf348f68ce"},
      {EcCurve::X962P239v1,  // prime239v1
       "07e3bf096b22bb4982d501e43967b2f0d714ee8a4f752a14e98f55bf9e94",
       "04654b53745a767d3b284b64461eafa81f1f7bb55ed9c9cabe3b02af0763fe17831a3f32d93e1a20373e53bbfe2bdc8a77e23763dc05d528e058326eb4",
       "0c5779e15f09059720355bd0074cbc88992204f89d69ddb6f9db49231e83",
       "047696481f50bc7db9146dc2302dab8254194713b3d647fb8fa35bf66563a67596e80e19685e96c65dcf69d072cb701706467c3555cb6665f72a79f9e3",
       "32c0219e97fabd60041665e8205858a223a6cdc70bba44b155c23ba05d6f",
       "38745c8fd19a9295192b0f28c04d3784e7304aae4c5622b9d07e534af0b106224e8ed5bff63fa84a86ac9acdd471d0061817c286ae7d3c3aa9892d05"},
      {EcCurve::X962P239v2,  // prime239v2
       "05eb355206d0d06b02a8e8852c080ced4b3e92883b90d5890ca43f9a2bfa",
       "0445253f8113c4fe4565c4c296278f759dff61fbd1a9fef71e1ac590eb1125556ee8adb25a082720f68e877a307964768ba4e8db22c675b1d63f5242d6",
       "1fb75406699897acaece98fada6a0bcec7a9646b79ce01c36a2fc465bb58",
       "043f825fb1f7672913db8bc381baf8116b52c499c6a3d726e46034c7a7064f62417354be21655da77ffa34d1dd1876b1e37abe16b8f473a0968598ddac",
       "423910e2ac4e913296e5630721e7f3a41a91044988407fa4ecf64cd7af14",
       "5fb8faf8427fefe56bdd22c24886b25f64a26fc71bb4bdfe30b474c6ec24284557de0590653de97054cbe2c2246c256dcccb5c5b0af6d6aefba3d832"},
      {EcCurve::X962P239v3,  // prime239v3
       "47660566447be8c33b244a8db89324816d0323d31e718a75b627f03bec5a",
       "045f36510ac6fdcbdcdc5781a287c376dfeb5042522a3f277dd2d6df7c1a0f6ad30a37b1e8b59991f689568090c88ad6235f0c159335ee7eb5fa13161f",
       "121de4cbd8e1cdd28669829050df49d1662411d8ddab207f8c0883f57933",
       "0406c9d73c66aacda1217cdf976610c8532b9bb5d7031afa753ae850b989953bf7e3fb2bc14f629e279379df2dd1a34a29dbd1f2b52c26171c64253ea9",
       "6cc2d46f5669a07e9e40eb1363a5fe7b03d6dcce1c30846029de1210e303",
       "4b46da1fff8c0b95b85a88a90802352646e8a2aaff7d24a2f92b4e8dcdc2474b4d684f15ac5910ba2b0cf3a9ce01a9216057c68a20071f628ff35e21"},
  };
  uint8_t digest[32];
  for (int i = 0; i < 32; ++i) digest[i] = uint8_t(i * 7 + 3);
  CounterRandom random;
  for (const Vector& v : kVectors) {
    const uint32_t fs = ec_field_size(v.curve), ps = ec_point_size(v.curve);
    const std::vector<uint8_t> da = unhex(v.d_a), db = unhex(v.d_b), qa = unhex(v.q_a), qb = unhex(v.q_b), sig = unhex(v.signature);
    CHECK(da.size() == fs && qa.size() == ps);
    uint8_t point[kMaxEcPoint], shared[kMaxEcField], signature[2 * kMaxEcField], key[kMaxEcField];
    CHECK(ec_public_key(v.curve, da.data(), point) && hex(point, ps) == v.q_a);
    CHECK(ec_public_key(v.curve, db.data(), point) && hex(point, ps) == v.q_b);
    CHECK(ec_point_valid(v.curve, view(qa)) && ec_point_valid(v.curve, view(qb)));
    CHECK(ec_ecdh(v.curve, da.data(), view(qb), shared) && hex(shared, fs) == v.shared);
    CHECK(ec_ecdh(v.curve, db.data(), view(qa), shared) && hex(shared, fs) == v.shared);
    CHECK(ecdsa_verify(v.curve, view(qa), digest, 32, ConstByteView(sig.data(), fs), ConstByteView(sig.data() + fs, fs)));
    CHECK(!ecdsa_verify(v.curve, view(qb), digest, 32, ConstByteView(sig.data(), fs), ConstByteView(sig.data() + fs, fs)));
    std::vector<uint8_t> bad = qb;
    bad[fs] ^= 1;      // off the curve
    CHECK(!ec_point_valid(v.curve, view(bad)) && !ec_ecdh(v.curve, da.data(), view(bad), shared));
    CHECK(ec_generate_private(v.curve, random, key) && ec_public_key(v.curve, key, point));
    CHECK(ecdsa_sign(v.curve, key, digest, 32, random, signature));
    CHECK(ecdsa_verify(v.curve, ConstByteView(point, ps), digest, 32, ConstByteView(signature, fs), ConstByteView(signature + fs, fs)));
    digest[3] ^= 1;
    CHECK(!ecdsa_verify(v.curve, ConstByteView(point, ps), digest, 32, ConstByteView(signature, fs), ConstByteView(signature + fs, fs)));
    digest[3] ^= 1;
  }
}

// The key derivations of private key files (Crypto/Kdf.hpp). Expected values: RFC 9106 section 5 (Argon2), RFC 7914 section 12 (scrypt),
// RFC 6070 (PBKDF2 with SHA-1), RFC 7693 appendix A (BLAKE2b of "abc"); the others were made with Python's hashlib, the cryptography
// package (Argon2 with other sizes) and OpenSSL 3.5 ("openssl kdf ... PKCS12KDF").
struct KdfAllocator final : allocators::IAllocator {
  int live = 0;
  uint64_t refuse_above = ~uint64_t{0};
  void* allocate(uint64_t size) override {
    if (size > refuse_above) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (size > refuse_above) return nullptr;
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0) return nullptr;
    ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

static void test_key_derivation() {
  KdfAllocator a;
  uint8_t out[128];
  {   // BLAKE2b
    blake2b(64, ConstByteView(), text("abc"), out);
    CHECK(hex(out, 64) == "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
    blake2b(64, ConstByteView(), ConstByteView(), out);
    CHECK(hex(out, 64) == "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce");
    const char* fox = "The quick brown fox jumps over the lazy dog, The quick brown fox jumps over the lazy dog, The quick brown fox jumps over the lazy dog, twice";
    blake2b(20, text("key"), text(fox), out);
    CHECK(hex(out, 20) == "75f8acee12706d598d27d91c060da7642202afa6");
    uint8_t counting[129];
    for (int i = 0; i < 129; ++i) counting[i] = static_cast<uint8_t>(i);
    blake2b(33, ConstByteView(), ConstByteView(counting, 128), out);   // exactly one block: it is the last one
    CHECK(hex(out, 33) == "87fb2f807b2fa36f7bebb7349e07ff7c2e2837f029edb93216e3b61470922e7b03");
    blake2b(64, ConstByteView(counting, 64), ConstByteView(counting, 129), out);
    const std::string keyed = "64475dfe7600d7171bea0b394e27c9b00d8e74dd1e416a79473682ad3dfdbb706631558055cfc8a40e07bd015a4540dcdea15883cbbf31412df1de1cd4152b91";
    CHECK(hex(out, 64) == keyed);
    for (uint32_t piece : {1u, 7u, 64u, 127u, 128u}) {   // in pieces of any size: the same
      Blake2b b(64, ConstByteView(counting, 64));
      for (uint32_t at = 0; at < 129; at += piece) b.update(ConstByteView(counting + at, 129 - at < piece ? 129 - at : piece));
      b.finish(out);
      CHECK(hex(out, 64) == keyed);
    }
  }
  {   // PBKDF2
    static const struct { HashKind kind; uint32_t iterations; uint32_t size; const char* key; } kCases[] = {
        {HashKind::Sha1, 4096, 20, "4b007901b765489abead49d926f721d065a429c1"},
        {HashKind::Sha256, 4096, 40, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134af7ad98c1b458ce3f"},
        {HashKind::Sha224, 3, 30, "947cf079cfc7f2016dcd7ec418840443edaabb90c496f98cabeec4bfb1a5"},
        {HashKind::Sha384, 7, 50, "39547211340a919101873ea45a3c6200c495b211b58ea2e06b5e37b1020b66a8dcddba1c3ea537ff78508f7bca87de6d566f"},
        {HashKind::Sha512, 1000, 70, "afe6c5530785b6cc6b1c6453384731bd5ee432ee549fd42fb6695779ad8a1c5bf59de69c48f774efc4007d5298f9033c0241d5ab69305e7b64eceeb8d834cfec6afdec3c1c23"}};
    for (const auto& c : kCases) {
      memset(out, 0, sizeof out);
      CHECK(pbkdf2(c.kind, text("password"), text("salt"), c.iterations, ByteView(out, c.size)));
      CHECK(hex(out, c.size) == c.key && out[c.size] == 0);
    }
    CHECK(!pbkdf2(HashKind::Sha256, text("password"), text("salt"), 0, ByteView(out, 32)));
    CHECK(!pbkdf2(HashKind::Sha256, text("password"), text("salt"), 1, ByteView()));
  }
  {   // PBKDF1 (PKCS #5 version 1.5) and OpenSSL's EVP_BytesToKey
    CHECK(pbkdf1(HashKind::Md5, text("pw"), text("saltsalt"), 2048, ByteView(out, 16)) && hex(out, 16) == "f61c461d0761c4544d8bcec6ce57d83f");
    CHECK(pbkdf1(HashKind::Sha1, text("pw"), text("saltsalt"), 1000, ByteView(out, 20)) && hex(out, 20) == "3327a0c67bc3fcfd7c2c0a544b3e375e406dd51b");
    CHECK(!pbkdf1(HashKind::Md5, text("pw"), text("saltsalt"), 2048, ByteView(out, 17)));   // more than the hash gives
    CHECK(!pbkdf1(HashKind::Md5, text("pw"), text("saltsalt"), 0, ByteView(out, 16)));
    CHECK(evp_bytes_to_key(HashKind::Md5, text("pw"), text("12345678"), 1, ByteView(out, 48)));
    CHECK(hex(out, 48) == "b55a2901d68927617f9c2f962ad9302bd0dc8b99fc2c9678cb2af0c6246cbdb1faf51d5b5ba9d900acf04de4a73d767a");
    CHECK(evp_bytes_to_key(HashKind::Sha256, text("pw"), text("12345678"), 3, ByteView(out, 50)));
    CHECK(hex(out, 50) == "b6817b7c8da335c1e595754e7b4e53d95791c8f24481c392edb6fc8a3244374fbf1ebe7a5c3a727014e2107ea3654bbebb51");
    CHECK(!evp_bytes_to_key(HashKind::Md5, text("pw"), text("12345678"), 0, ByteView(out, 16)));
  }
  {   // the PKCS #12 derivation (RFC 7292 appendix B): the password is a BMPString with its terminator
    const uint8_t password[6] = {0, 'p', 0, 'w', 0, 0};
    static const struct { HashKind kind; uint8_t id; uint32_t iterations; uint32_t size; const char* key; } kCases[] = {
        {HashKind::Sha1, 1, 2048, 24, "99740ffe86010419efc2b803b3af5cab47ecd989edacf733"},
        {HashKind::Sha1, 2, 2048, 8, "b65ce9a53dd376fa"},
        {HashKind::Sha256, 3, 1000, 40, "8ad10eddb9227892a284040cdca9c132103d4a72df2dc00884e164e219b58d096feeb8c703ac1b98"},
        {HashKind::Sha512, 1, 5, 100, "b628e1997e89b377c13ac5eac620895920eb0e8a5f6e0ac3a65477d15a9306c249ef868c5f05314768ebd6d4bc23ad667f7cb510c80c39c70578ea57c2750d8130e6b34150246d7909df14f5199c53b9545e5f53e981119d308ef15c53b8ab81b6e577c4"}};
    for (const auto& c : kCases) {
      CHECK(pkcs12_kdf(c.kind, c.id, ConstByteView(password, 6), text("saltsalt"), c.iterations, a, ByteView(out, c.size)));
      CHECK(hex(out, c.size) == c.key);
    }
    CHECK(!pkcs12_kdf(HashKind::Sha1, 1, ConstByteView(password, 6), text("saltsalt"), 0, a, ByteView(out, 24)));
    a.refuse_above = 0;
    CHECK(!pkcs12_kdf(HashKind::Sha1, 1, ConstByteView(password, 6), text("saltsalt"), 1, a, ByteView(out, 24)));
    a.refuse_above = ~uint64_t{0};
  }
  {   // scrypt (RFC 7914 section 12)
    CHECK(scrypt(ConstByteView(), ConstByteView(), 16, 1, 1, a, ByteView(out, 64)));
    CHECK(hex(out, 64) == "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906");
    CHECK(scrypt(text("password"), text("NaCl"), 1024, 8, 16, a, ByteView(out, 64)));
    CHECK(hex(out, 64) == "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640");
    CHECK(scrypt(text("pleaseletmein"), text("SodiumChloride"), 16384, 8, 1, a, ByteView(out, 64)));
    CHECK(hex(out, 64) == "7023bdcb3afd7348461c06cd81fd38ebfda8fbba904f8e3ea9b543f6545da1f2d5432955613f0fcf62d49705242a9af9e61e85dc0d651e40dfcf017b45575887");
    // What is no scrypt: N not a power of two or below 2, r or p zero, more memory than the limit, no memory.
    CHECK(!scrypt(text("p"), text("s"), 1000, 8, 1, a, ByteView(out, 32)) && !scrypt(text("p"), text("s"), 1, 8, 1, a, ByteView(out, 32)));
    CHECK(!scrypt(text("p"), text("s"), 16, 0, 1, a, ByteView(out, 32)) && !scrypt(text("p"), text("s"), 16, 8, 0, a, ByteView(out, 32)));
    CHECK(!scrypt(text("p"), text("s"), uint64_t{1} << 40, 8, 1, a, ByteView(out, 32)) && !scrypt(text("p"), text("s"), 16, 0xFFFFFFFFu, 0xFFFFFFFFu, a, ByteView(out, 32)));
    a.refuse_above = 4096;
    CHECK(!scrypt(text("p"), text("s"), 1024, 8, 1, a, ByteView(out, 32)));
    a.refuse_above = ~uint64_t{0};
  }
  {   // Argon2 (RFC 9106 section 5.1 to 5.3: the same input for the three kinds)
    uint8_t password[32], salt[16], secret[8], data[12];
    memset(password, 1, 32);
    memset(salt, 2, 16);
    memset(secret, 3, 8);
    memset(data, 4, 12);
    static const char* const kTags[3] = {"512b391b6f1162975371d30919734294f868e3be3984f3c1a13a4db9fabe4acb", "c814d9d1dc7f37aa13f0d77f2494bda1c8de6b016dd388d29952a4c4672b6ce8",
                                         "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659"};
    for (int kind = 0; kind < 3; ++kind) {
      Argon2Parameters p;
      p.kind = static_cast<Argon2Kind>(kind);
      p.memory_kib = 32;
      p.passes = 3;
      p.lanes = 4;
      p.password = ConstByteView(password, 32);
      p.salt = ConstByteView(salt, 16);
      p.secret = ConstByteView(secret, 8);
      p.associated_data = ConstByteView(data, 12);
      CHECK(argon2(p, a, ByteView(out, 32)) && hex(out, 32) == kTags[kind]);
    }
    {   // what PuTTY asks for: 80 bytes, a few megabytes
      Argon2Parameters p;
      p.memory_kib = 8192;
      p.passes = 5;
      p.lanes = 3;
      p.password = text("pass word");
      p.salt = text("saltsaltsaltsalt");
      CHECK(argon2(p, a, ByteView(out, 80)));
      CHECK(hex(out, 80) == "09690d65fa4e46188c882643c1960b413743ba26119a9bda8d11ac55b10de34785b543ded266fcf0ffa6912e22ff96f0dfd31dd9e3fdd32b67f2272a7ed75ba2781680560ce2b767229369003969bea2");
    }
    {   // one lane, a tag shorter than a hash; two lanes, a tag longer than one, an empty password
      Argon2Parameters p;
      p.kind = Argon2Kind::I;
      p.memory_kib = 64;
      p.passes = 2;
      p.lanes = 1;
      p.password = text("password");
      p.salt = text("somesalt");
      CHECK(argon2(p, a, ByteView(out, 17)) && hex(out, 17) == "e5ee953b704c854e8ef2c8538ac8eb2f54");
      p.kind = Argon2Kind::D;
      p.memory_kib = 16;
      p.passes = 1;
      p.lanes = 2;
      p.password = ConstByteView();
      CHECK(argon2(p, a, ByteView(out, 100)));
      CHECK(hex(out, 100) == "b03e900e066d3d02ede27b0daf33d71a08babb87728299b01f9fc089d3be057de1aec0bc103e5ce949753db0d8085e1fa7b0e08cd0041f748eb87d05bde619968647a2cdba2d7d4796344285d63f677dcd7aabc3474391d20b534ed03959928ebc2eb11e");
      // What is no Argon2: no passes, no lanes, less memory than 8 blocks a lane, a tag below 4 bytes, an unknown kind, no memory.
      Argon2Parameters bad = p;
      bad.passes = 0;
      CHECK(!argon2(bad, a, ByteView(out, 32)));
      bad = p;
      bad.lanes = 0;
      CHECK(!argon2(bad, a, ByteView(out, 32)));
      bad = p;
      bad.memory_kib = 15;
      CHECK(!argon2(bad, a, ByteView(out, 32)));
      bad = p;
      bad.kind = static_cast<Argon2Kind>(3);
      CHECK(!argon2(bad, a, ByteView(out, 32)));
      CHECK(!argon2(p, a, ByteView(out, 3)));
      a.refuse_above = 1024;
      CHECK(!argon2(p, a, ByteView(out, 32)));
      a.refuse_above = ~uint64_t{0};
    }
  }
  CHECK(a.live == 0);
}

int main() {
  test_x448();
  test_ffdh();
  test_brainpool_rfc7027();
  test_key_derivation();
  test_smb_primitives();
  test_cng_symmetric();
  test_p521();
  test_other_curves();
  test_dsa();
  test_rsa_private();
  test_rsa_exponent64();
  // Published vectors.
  uint8_t d[64];
  hash(HashKind::Md5, text("abc"), d);
  CHECK(hex(d, 16) == "900150983cd24fb0d6963f7d28e17f72");
  hash(HashKind::Sha1, text("abc"), d);
  CHECK(hex(d, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");
  hash(HashKind::Sha256, text("abc"), d);
  CHECK(hex(d, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  hash(HashKind::Sha512, text("abc"), d);
  CHECK(hex(d, 64) == "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
  hash(HashKind::Sha384, text("abc"), d);
  CHECK(hex(d, 48) == "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7");
  hash(HashKind::Sha224, text("abc"), d);
  CHECK(hex(d, 28) == "23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7");
  hmac(HashKind::Md5, view(unhex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b")), text("Hi There"), d);   // RFC 2202 test 1
  CHECK(hex(d, 16) == "9294727a3638bb1c13f48ef8158bfc9d");
  hmac(HashKind::Sha1, view(unhex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b")), text("Hi There"), d);
  CHECK(hex(d, 20) == "b617318655057264e28bc0b6fb378c8ef146be00");
  // FIPS-197 C.1, C.2, C.3
  {
    Aes aes;
    uint8_t out[16];
    std::vector<uint8_t> pt = unhex("00112233445566778899aabbccddeeff");
    CHECK(aes.set_key(view(unhex("000102030405060708090a0b0c0d0e0f"))));
    aes.encrypt_block(pt.data(), out);
    CHECK(hex(out, 16) == "69c4e0d86a7b0430d8cdb78070b4c55a");
    CHECK(aes.set_key(view(unhex("000102030405060708090a0b0c0d0e0f1011121314151617"))));
    aes.encrypt_block(pt.data(), out);
    CHECK(hex(out, 16) == "dda97ca4864cdfe06eaf70a0ec0d7191");
    CHECK(aes.set_key(view(unhex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"))));
    aes.encrypt_block(pt.data(), out);
    CHECK(hex(out, 16) == "8ea2b7ca516745bfeafc49904b496089");
    CHECK(!aes.set_key(view(unhex("0001020304"))));
    // and back (FIPS-197 C.1 - C.3 read the other way)
    const char* keys[3] = {"000102030405060708090a0b0c0d0e0f", "000102030405060708090a0b0c0d0e0f1011121314151617", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"};
    const char* cts[3] = {"69c4e0d86a7b0430d8cdb78070b4c55a", "dda97ca4864cdfe06eaf70a0ec0d7191", "8ea2b7ca516745bfeafc49904b496089"};
    for (int i = 0; i < 3; ++i) {
      CHECK(aes.set_key(view(unhex(keys[i]))));
      std::vector<uint8_t> ct = unhex(cts[i]);
      aes.decrypt_block(ct.data(), out);
      CHECK(hex(out, 16) == "00112233445566778899aabbccddeeff");
    }
    // CBC, NIST SP 800-38A F.2.1 / F.2.2 (AES-128) and F.2.5 / F.2.6 (AES-256)
    const std::vector<uint8_t> iv = unhex("000102030405060708090a0b0c0d0e0f");
    const std::string plain = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";
    const struct { const char* key; const char* cipher; } cbc[2] = {
        {"2b7e151628aed2a6abf7158809cf4f3c", "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b273bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7"},
        {"603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4", "f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d39f23369a9d9bacfa530e26304231461b2eb05e2c39be9fcda6c19078c6a9d1b"}};
    for (const auto& c : cbc) {
      CHECK(aes.set_key(view(unhex(c.key))));
      std::vector<uint8_t> data = unhex(plain.c_str());
      aes.cbc(iv.data(), ByteView(data.data(), data.size()), false);
      CHECK(hex(data.data(), data.size()) == c.cipher);
      aes.cbc(iv.data(), ByteView(data.data(), data.size()), true);
      CHECK(hex(data.data(), data.size()) == plain);
    }
  }
  // DES: the classic example (Stallings / FIPS 81)
  {
    Des des;
    uint8_t out[8], back[8];
    std::vector<uint8_t> key = unhex("133457799bbcdff1"), pt = unhex("0123456789abcdef");
    des.set_key(key.data());
    des.encrypt_block(pt.data(), out);
    CHECK(hex(out, 8) == "85e813540f0ab405");
    des.decrypt_block(out, back);
    CHECK(memcmp(back, pt.data(), 8) == 0);
  }
  // Triple DES: NIST SP 800-67's example, the two-key form, and the identities that tie it to single DES (one key, and three equal keys,
  // are DES); then many blocks round trip.
  {
    TripleDes tdes;
    uint8_t out[8], back[8], single[8];
    const std::vector<uint8_t> key = unhex("0123456789abcdef23456789abcdef01456789abcdef0123"), pt = unhex("54686520717566636b2062726f776e20666f78206a756d70");
    CHECK(tdes.set_key(view(key)));
    const char* want[3] = {"a826fd8ce53b855f", "cce21c8112256fe6", "68d5c05dd9b6b900"};
    for (int b = 0; b < 3; ++b) {
      tdes.encrypt_block(pt.data() + 8 * b, out);
      CHECK(hex(out, 8) == want[b]);
      tdes.decrypt_block(out, back);
      CHECK(memcmp(back, pt.data() + 8 * b, 8) == 0);
    }
    CHECK(tdes.set_key(ConstByteView(key.data(), 16)));
    tdes.encrypt_block(pt.data(), out);
    CHECK(hex(out, 8) == "c44862f70cf2fbdc");      // (OpenSSL's des-ede)
    CHECK(!tdes.set_key(ConstByteView(key.data(), 12)) && !tdes.set_key(ConstByteView(key.data(), 0)));
    Des des;
    des.set_key(key.data());
    std::vector<uint8_t> same(24);
    for (int i = 0; i < 24; ++i) same[i] = key[i % 8];
    uint8_t block[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    for (int round = 0; round < 1000; ++round) {
      des.encrypt_block(block, single);
      CHECK(tdes.set_key(ConstByteView(key.data(), 8)));
      tdes.encrypt_block(block, out);
      CHECK(memcmp(out, single, 8) == 0);
      CHECK(tdes.set_key(view(same)));
      tdes.encrypt_block(block, out);
      CHECK(memcmp(out, single, 8) == 0);
      CHECK(tdes.set_key(view(key)));
      tdes.encrypt_block(block, out);
      tdes.decrypt_block(out, back);
      CHECK(memcmp(back, block, 8) == 0);
      for (int i = 0; i < 8; ++i) block[i] = out[i];
    }
  }
  // DESX: OpenSSL's desx answer, the round trip, and that zero whitening keys make it DES.
  {
    Desx desx;
    uint8_t out[8], back[8], single[8];
    const std::vector<uint8_t> key = unhex("0123456789abcdef1011121314151617f0e0d0c0b0a09080"), pt = unhex("0123456789abcde7");
    CHECK(desx.set_key(view(key)));
    desx.encrypt_block(pt.data(), out);
    CHECK(hex(out, 8) == "2b3eb2211da14ee4");
    desx.decrypt_block(out, back);
    CHECK(memcmp(back, pt.data(), 8) == 0);
    std::vector<uint8_t> plain = key;
    for (int i = 8; i < 24; ++i) plain[i] = 0;
    CHECK(desx.set_key(view(plain)));
    desx.encrypt_block(pt.data(), out);
    Des des;
    des.set_key(key.data());
    des.encrypt_block(pt.data(), single);
    CHECK(memcmp(out, single, 8) == 0);
    CHECK(!desx.set_key(ConstByteView(key.data(), 16)) && !desx.set_key(ConstByteView(key.data(), 8)));
  }
  // RC2: every test vector of RFC 2268 (section 5), each decrypted again, and the limits of the key and effective lengths.
  {
    struct Rc2Vector { const char* key; uint32_t bits; const char* plain; const char* cipher; };
    const Rc2Vector vectors[] = {
      {"0000000000000000", 63, "0000000000000000", "ebb773f993278eff"},
      {"ffffffffffffffff", 64, "ffffffffffffffff", "278b27e42e2f0d49"},
      {"3000000000000000", 64, "1000000000000001", "30649edf9be7d2c2"},
      {"88", 64, "0000000000000000", "61a8a244adacccf0"},
      {"88bca90e90875a", 64, "0000000000000000", "6ccf4308974c267f"},
      {"88bca90e90875a7f0f79c384627bafb2", 64, "0000000000000000", "1a807d272bbe5db1"},
      {"88bca90e90875a7f0f79c384627bafb2", 128, "0000000000000000", "2269552ab0f85ca6"},
      {"88bca90e90875a7f0f79c384627bafb216f80a6f85920584c42fceb0be255daf1e", 129, "0000000000000000", "5b78d3a43dfff1f1"},
    };
    for (const Rc2Vector& v : vectors) {
      Rc2 rc2;
      uint8_t out[8], back[8];
      const std::vector<uint8_t> key = unhex(v.key), pt = unhex(v.plain);
      CHECK(rc2.set_key(view(key), v.bits));
      rc2.encrypt_block(pt.data(), out);
      CHECK(hex(out, 8) == v.cipher);
      rc2.decrypt_block(out, back);
      CHECK(memcmp(back, pt.data(), 8) == 0);
    }
    Rc2 rc2;
    std::vector<uint8_t> big(129, 0x5a);
    CHECK(!rc2.set_key(ConstByteView(big.data(), 0), 64) && !rc2.set_key(view(big), 64));
    CHECK(!rc2.set_key(ConstByteView(big.data(), 16), 0) && !rc2.set_key(ConstByteView(big.data(), 16), 1025));
    CHECK(rc2.set_key(ConstByteView(big.data(), 128), 1024) && rc2.set_key(ConstByteView(big.data(), 1), 1));
    uint8_t block[8] = {1, 2, 3, 4, 5, 6, 7, 8}, out[8], back[8];
    for (int round = 0; round < 1000; ++round) {
      CHECK(rc2.set_key(ConstByteView(big.data(), 1 + round % 128), 1 + uint32_t(round * 7) % 1024));
      rc2.encrypt_block(block, out);
      rc2.decrypt_block(out, back);
      CHECK(memcmp(back, block, 8) == 0);
      for (int i = 0; i < 8; ++i) block[i] = out[i];
      big[round % 129] = out[0];
    }
  }
  // OpenSSL's answers, with the message fed whole and in odd pieces.
  for (const HashVector& v : kHashVectors) {
    const std::vector<uint8_t> m = unhex(v.message);
    const char* want[6] = {v.md5, v.sha1, v.sha224, v.sha256, v.sha384, v.sha512};
    const HashKind kinds[6] = {HashKind::Md5, HashKind::Sha1, HashKind::Sha224, HashKind::Sha256, HashKind::Sha384, HashKind::Sha512};
    for (int k = 0; k < 6; ++k) {
      hash(kinds[k], view(m), d);
      CHECK(hex(d, hash_size(kinds[k])) == want[k]);
      Hasher h(kinds[k]);
      for (size_t pos = 0, step = 1; pos < m.size(); pos += step, step = step * 3 % 70 + 1) h.update(ConstByteView(m.data() + pos, std::min(step, m.size() - pos)));
      h.finish(d);
      CHECK(hex(d, hash_size(kinds[k])) == want[k]);
      h.update(view(m));   // reusable after finish()
      h.finish(d);
      CHECK(hex(d, hash_size(kinds[k])) == want[k]);
    }
  }
  for (const HmacVector& v : kHmacVectors) {
    const std::vector<uint8_t> key = unhex(v.key), m = unhex(v.message);
    const char* want[6] = {v.md5, v.sha1, v.sha224, v.sha256, v.sha384, v.sha512};
    const HashKind kinds[6] = {HashKind::Md5, HashKind::Sha1, HashKind::Sha224, HashKind::Sha256, HashKind::Sha384, HashKind::Sha512};
    for (int k = 0; k < 6; ++k) {
      hmac(kinds[k], view(key), view(m), d);
      CHECK(hex(d, hash_size(kinds[k])) == want[k]);
    }
  }
  for (const AesVector& v : kAesVectors) {
    const std::vector<uint8_t> key = unhex(v.key), iv = unhex(v.iv), plain = unhex(v.plain), cipher = unhex(v.cfb);
    Aes aes;
    CHECK(aes.set_key(view(key)));
    std::vector<uint8_t> buf = plain;
    aes.cfb128(iv.data(), ByteView(buf.data(), buf.size()), false);
    CHECK(buf == cipher);
    aes.cfb128(iv.data(), ByteView(buf.data(), buf.size()), true);
    CHECK(buf == plain);
  }
  for (const DesVector& v : kDesVectors) {
    const std::vector<uint8_t> key = unhex(v.key), iv = unhex(v.iv), plain = unhex(v.plain), cipher = unhex(v.cbc), ecb = unhex(v.ecb_first_block);
    Des des;
    des.set_key(key.data());
    std::vector<uint8_t> buf = plain;
    des.cbc(iv.data(), ByteView(buf.data(), buf.size()), false);
    CHECK(buf == cipher);
    des.cbc(iv.data(), ByteView(buf.data(), buf.size()), true);
    CHECK(buf == plain);
    uint8_t out[8];
    des.encrypt_block(plain.data(), out);
    CHECK(memcmp(out, ecb.data(), 8) == 0);
  }
  // AEADs against OpenSSL, with every tampering refused.
  for (const GcmVector& v : kGcmVectors) {
    const std::vector<uint8_t> key = unhex(v.key), nonce = unhex(v.nonce), aad = unhex(v.aad), plain = unhex(v.plain), sealed = unhex(v.sealed);
    AesGcm gcm;
    CHECK(gcm.set_key(view(key)));
    std::vector<uint8_t> buf = plain;
    uint8_t tag[16];
    gcm.seal(nonce.data(), view(aad), ByteView(buf.data(), buf.size()), tag);
    CHECK(buf.size() + 16 == sealed.size() && same_bytes(buf.data(), sealed.data(), buf.size()) && memcmp(tag, sealed.data() + buf.size(), 16) == 0);
    CHECK(gcm.open(nonce.data(), view(aad), ByteView(buf.data(), buf.size()), tag) && buf == plain);
    if (!buf.empty()) {
      std::vector<uint8_t> bad = sealed;
      bad[0] ^= 1;
      CHECK(!gcm.open(nonce.data(), view(aad), ByteView(bad.data(), plain.size()), bad.data() + plain.size()) && bad[0] == (sealed[0] ^ 1));   // refused, and not decrypted
    }
    tag[3] ^= 0x20;
    CHECK(!gcm.open(nonce.data(), view(aad), ByteView(buf.data(), buf.size()), tag));
  }
  for (const ChaPolyVector& v : kChaPolyVectors) {
    const std::vector<uint8_t> key = unhex(v.key), nonce = unhex(v.nonce), aad = unhex(v.aad), plain = unhex(v.plain), sealed = unhex(v.sealed);
    ChaCha20Poly1305 aead;
    CHECK(aead.set_key(view(key)));
    std::vector<uint8_t> buf = plain;
    uint8_t tag[16];
    aead.seal(nonce.data(), view(aad), ByteView(buf.data(), buf.size()), tag);
    CHECK(buf.size() + 16 == sealed.size() && same_bytes(buf.data(), sealed.data(), buf.size()) && memcmp(tag, sealed.data() + buf.size(), 16) == 0);
    CHECK(aead.open(nonce.data(), view(aad), ByteView(buf.data(), buf.size()), tag) && buf == plain);
    std::vector<uint8_t> wrong_aad = aad;
    wrong_aad.push_back(0);
    CHECK(!aead.open(nonce.data(), view(wrong_aad), ByteView(buf.data(), buf.size()), tag));
  }
  // RFC 8439 2.8.2 and RFC 7748 6.1, from the standards.
  {
    const std::vector<uint8_t> key = unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"), nonce = unhex("070000004041424344454647"), aad = unhex("50515253c0c1c2c3c4c5c6c7");
    const char* msg = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    std::vector<uint8_t> buf(msg, msg + strlen(msg));
    ChaCha20Poly1305 aead;
    uint8_t tag[16];
    aead.set_key(view(key));
    aead.seal(nonce.data(), view(aad), ByteView(buf.data(), buf.size()), tag);
    CHECK(hex(tag, 16) == "1ae10b594f09e26a7e902ecbd0600691" && hex(buf.data(), 8) == "d31a8d34648e60db");
    uint8_t pub[32];
    const std::vector<uint8_t> alice = unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a"), bob_pub = unhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    x25519_public_key(alice.data(), pub);
    CHECK(hex(pub, 32) == "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    uint8_t secret[32];
    CHECK(x25519_shared_secret(alice.data(), bob_pub.data(), secret) && hex(secret, 32) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    const uint8_t zero_point[32] = {0};
    CHECK(!x25519_shared_secret(alice.data(), zero_point, secret));
  }
  {   // Ed25519 (RFC 8032 section 7.1, tests 1 and 2)
    const std::vector<uint8_t> pk1 = unhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    const std::vector<uint8_t> sig1 = unhex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    CHECK(ed25519_verify(pk1.data(), ConstByteView(), sig1.data()));
    const uint8_t other = 0x72;
    CHECK(!ed25519_verify(pk1.data(), ConstByteView(&other, 1), sig1.data()));
    const std::vector<uint8_t> pk2 = unhex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
    std::vector<uint8_t> sig2 = unhex("92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
    CHECK(ed25519_verify(pk2.data(), ConstByteView(&other, 1), sig2.data()));
    sig2[40] ^= 1;
    CHECK(!ed25519_verify(pk2.data(), ConstByteView(&other, 1), sig2.data()));
    sig2[40] ^= 1;
    sig2[3] ^= 0x80;
    CHECK(!ed25519_verify(pk2.data(), ConstByteView(&other, 1), sig2.data()));
    uint8_t junk_key[32];
    memset(junk_key, 0xFF, 32);
    CHECK(!ed25519_verify(junk_key, ConstByteView(&other, 1), sig2.data()));
  }
  {   // Ed25519 signing (RFC 8032 section 7.1: tests 1, 2, 3 and SHA(abc)): the public key from the seed, and the signature, byte for byte
    static const struct { const char* seed; const char* pk; const char* msg; const char* sig; } kSign[] = {
        {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
         "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
        {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
         "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
        {"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
         "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
        {"833fe62409237b9d62ec77587520911e9a759cec1d19755b7da901b96dca3d42", "ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf",
         "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
         "dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b58909351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704"},
    };
    for (const auto& v : kSign) {
      const std::vector<uint8_t> seed = unhex(v.seed), msg = unhex(v.msg);
      uint8_t pk[32], sig[64];
      ed25519_public_key(seed.data(), pk);
      CHECK(hex(pk, 32) == v.pk);
      ed25519_sign(seed.data(), pk, ConstByteView(msg.data(), msg.size()), sig);
      CHECK(hex(sig, 64) == v.sig);
      CHECK(ed25519_verify(pk, ConstByteView(msg.data(), msg.size()), sig));
    }
    // Signatures of messages of every short length verify, and not for another message or key.
    uint8_t seed[32], pk[32], other_pk[32], sig[64], message[200];
    for (int i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(i * 7 + 1);
    for (int i = 0; i < 200; ++i) message[i] = static_cast<uint8_t>(i * 13);
    ed25519_public_key(seed, pk);
    seed[0] ^= 1;
    ed25519_public_key(seed, other_pk);
    seed[0] ^= 1;
    for (uint32_t n = 0; n <= 200; n += 17) {
      ed25519_sign(seed, pk, ConstByteView(message, n), sig);
      CHECK(ed25519_verify(pk, ConstByteView(message, n), sig));
      CHECK(!ed25519_verify(other_pk, ConstByteView(message, n), sig));
      if (n) CHECK(!ed25519_verify(pk, ConstByteView(message, n - 1), sig));
    }
  }
  {   // bcrypt_pbkdf: OpenBSD's test vectors (regress/lib/libutil/bcrypt_pbkdf) and more made with the bcrypt of PyPI (key sizes that are
      // not a multiple of the hash's 32 bytes, where the output is interleaved)
    static const struct { const char* password; const char* salt; uint32_t rounds; uint32_t size; const char* key; } kPbkdf[] = {
        {"70617373776f7264", "73616c74", 4, 32, "5bbf0cc293587f1c3635555c27796598d47e579071bf427e9d8fbe842aba34d9"},
        {"70617373776f7264", "00", 4, 16, "c12b566235eee04c212598970a579a67"},
        {"00", "73616c74", 4, 16, "6051be18c2f4f82cbf0efee5471b4bb9"},
        {"70617373776f726400", "73616c7400", 4, 32, "7410e44cf4fa07bfaac8a928b1727fac001375e7bf7384370f48efd121743050"},
        {"7061737300776f72", "7361006c", 4, 16, "c2bffd9db38f6569efef4372f4de83c0"},
        {"7061737300776f7264", "7361006c74", 4, 16, "4ba4ac3925c0e8d7f0cdb6bb1684a56f"},
        {"70617373776f7264", "73616c74", 8, 64,
         "e1367ec5151a33faac4cc1c144cd23fa15d5548493ecc99b9b5d9c0d3b27bec76227ea66088b849b20ab7aa478010246e74bba51723fefa9f9474d6508845e8d"},
        {"70617373776f7264", "73616c74", 42, 16, "833cf0dcf56db65608e8f0dc0ce882bd"},
        {
         "4c6f72656d20697073756d20646f6c6f722073697420616d65742c20636f6e7365637465747572206164697069736963696e6720656c69742c2073656420646f20656975736d6f642074656d706f7220696e6369646964756e74207574206c61626f726520657420646f6c6f7265206d61676e6120616c697175612e20557420656e696d206164206d696e696d2076656e69616d2c2071756973206e6f737472756420657865726369746174696f6e20756c6c616d636f206c61626f726973206e69736920757420616c697175697020657820656120636f6d6d6f646f20636f6e7365717561742e2044756973206175746520697275726520646f6c6f7220696e20726570726568656e646572697420696e20766f6c7570746174652076656c697420657373652063696c6c756d20646f6c6f726520657520667567696174206e756c6c612070617269617475722e204578636570746575722073696e74206f6363616563617420637570696461746174206e6f6e2070726f6964656e742c2073756e7420696e2063756c706120717569206f666669636961206465736572756e74206d6f6c6c697420616e696d20696420657374206c61626f72756d2e", "73616c697300", 8, 16, "10978b07253df57f71a162eb0e8ad30a"},
        {"e19aa0e19b87", "73616c74", 3, 49, "97690ebe53be73102c659a174820ca93f3c9f53c4af3bbff2853c2c8ce238290791ca99a41d93d845b8734e94e95fb7458"},
        {"7077", "4e61436c", 1, 33, "3fd93d30bfbaba23af2b021b08fbed0c6c7fd3ce851ef7ffc7fa7ee33f9b602aa5"},
        {"7077", "4e61436c", 2, 100,
         "9cf04ea33aee4d09b3f7c68442e513ccf5b5b2e2149c09b2681633ec9c19d06b6eb01a0adcbf025ac07137d0eee4d198b8bb5f66cf321844780d4ac6a240d361efe4e44438080bb095f98c52207ca53b2e08bf7b0c309719c9097b470f73a1d8e578d0b3"},
    };
    for (const auto& v : kPbkdf) {
      const std::vector<uint8_t> password = unhex(v.password), salt = unhex(v.salt);
      std::vector<uint8_t> key(v.size);
      CHECK(bcrypt_pbkdf(view(password), view(salt), v.rounds, ByteView(key.data(), key.size())));
      CHECK(hex(key.data(), key.size()) == v.key);
    }
    {
      const std::vector<uint8_t> password = unhex("7077"), salt = unhex("4e61436c");
      std::vector<uint8_t> key(512);
      uint8_t digest[32];
      CHECK(bcrypt_pbkdf(view(password), view(salt), 1, ByteView(key.data(), key.size())));
      hash(HashKind::Sha256, view(key), digest);
      CHECK(hex(digest, 32) == "82096152a41c1d083ef628fa1fb100539690ec152e214288b18fab48cdb00ba2");
      // What it refuses: no rounds, no password, no salt, no key, a key over 1024 bytes. The key is left alone.
      uint8_t small[8] = {1, 2, 3, 4, 5, 6, 7, 8};
      std::vector<uint8_t> big(1025);
      CHECK(!bcrypt_pbkdf(view(password), view(salt), 0, ByteView(small, 8)));
      CHECK(!bcrypt_pbkdf(ConstByteView(), view(salt), 1, ByteView(small, 8)));
      CHECK(!bcrypt_pbkdf(view(password), ConstByteView(), 1, ByteView(small, 8)));
      CHECK(!bcrypt_pbkdf(view(password), view(salt), 1, ByteView()));
      CHECK(!bcrypt_pbkdf(view(password), view(salt), 1, ByteView(big.data(), big.size())));
      CHECK(hex(small, 8) == "0102030405060708");
      big.resize(1024);
      CHECK(bcrypt_pbkdf(view(password), view(salt), 1, ByteView(big.data(), big.size())));
      CHECK(hex(big.data(), 4) != "00000000");
    }
  }
  for (const X25519Vector& v : kX25519Vectors) {
    const std::vector<uint8_t> a = unhex(v.priv_a), b = unhex(v.priv_b), pa = unhex(v.pub_a), pb = unhex(v.pub_b), shared = unhex(v.shared);
    uint8_t out[32], s1[32], s2[32];
    x25519_public_key(a.data(), out);
    CHECK(memcmp(out, pa.data(), 32) == 0);
    x25519_public_key(b.data(), out);
    CHECK(memcmp(out, pb.data(), 32) == 0);
    CHECK(x25519_shared_secret(a.data(), pb.data(), s1) && x25519_shared_secret(b.data(), pa.data(), s2) && memcmp(s1, shared.data(), 32) == 0 && memcmp(s2, shared.data(), 32) == 0);
  }
  for (const HkdfVector& v : kHkdfVectors) {
    const HashKind kind = std::string(v.hash) == "sha256" ? HashKind::Sha256 : std::string(v.hash) == "sha384" ? HashKind::Sha384 : HashKind::Sha512;
    const std::vector<uint8_t> salt = unhex(v.salt), ikm = unhex(v.ikm), info = unhex(v.info), okm = unhex(v.okm);
    uint8_t prk[kMaxHashSize];
    hkdf_extract(kind, view(salt), view(ikm), prk);
    std::vector<uint8_t> out(atoi(v.length));
    CHECK(hkdf_expand(kind, ConstByteView(prk, hash_size(kind)), view(info), ByteView(out.data(), out.size())) && out == okm);
  }
  {
    uint8_t prk[32] = {0}, out[255 * 32 + 1];
    CHECK(!hkdf_expand(HashKind::Sha256, ConstByteView(prk, 32), ConstByteView(), ByteView(out, sizeof out)));
  }
  // HMAC-DRBG against an independent implementation (written in Python from the specification) with the same entropy.
  {
    struct FixedEntropy final : IEntropySource {
      std::vector<uint8_t> bytes;
      bool fail = false;
      bool read(ByteView out) override {
        if (fail || bytes.size() < out.size()) return false;
        for (size_t i = 0; i < out.size(); ++i) out[i] = bytes[i];
        bytes.erase(bytes.begin(), bytes.begin() + out.size());
        return true;
      }
    };
    for (const DrbgVector& v : kDrbgVectors) {
      FixedEntropy e;
      e.bytes = unhex(v.entropy);
      DrbgRandom rng(e);
      CHECK(!rng.ready());
      uint8_t probe[4];
      CHECK(!rng.fill(ByteView(probe, 4)));
      const std::vector<uint8_t> pers = unhex(v.personalization);
      CHECK(rng.initialize(view(pers)) && rng.ready());
      uint8_t a[48], b[100];
      CHECK(rng.fill(ByteView(a, 48)) && hex(a, 48) == v.first && rng.fill(ByteView(b, 100)) && hex(b, 100) == v.second);
    }
    FixedEntropy dead;
    dead.fail = true;
    DrbgRandom rng(dead);
    CHECK(!rng.initialize() && !rng.ready());
    FixedEntropy fine;
    fine.bytes.assign(48, 7);
    DrbgRandom rng2(fine);
    CHECK(rng2.initialize());
    uint8_t x[32], y[32];
    CHECK(rng2.fill(ByteView(x, 32)) && rng2.fill(ByteView(y, 32)) && memcmp(x, y, 32) != 0);
  }
  // Elliptic curves and RSA against OpenSSL.
  for (const EcdhVector& v : kEcdhVectors) {
    const EcCurve curve = std::string(v.curve) == "p256" ? EcCurve::P256 : EcCurve::P384;
    const std::vector<uint8_t> a = unhex(v.priv_a), pa = unhex(v.pub_a), b = unhex(v.priv_b), pb = unhex(v.pub_b), shared = unhex(v.shared);
    uint8_t point[kMaxEcPoint], x[48];
    CHECK(ec_public_key(curve, a.data(), point) && hex(point, ec_point_size(curve)) == v.pub_a);
    CHECK(ec_public_key(curve, b.data(), point) && hex(point, ec_point_size(curve)) == v.pub_b);
    CHECK(ec_ecdh(curve, a.data(), view(pb), x) && hex(x, ec_field_size(curve)) == v.shared);
    CHECK(ec_ecdh(curve, b.data(), view(pa), x) && hex(x, ec_field_size(curve)) == v.shared);
    // a point off the curve, a malformed one and a zero scalar are refused
    std::vector<uint8_t> bad = pb;
    bad[bad.size() - 1] ^= 1;
    CHECK(!ec_point_valid(curve, view(bad)) && !ec_ecdh(curve, a.data(), view(bad), x));
    bad = pb;
    bad[0] = 2;
    CHECK(!ec_point_valid(curve, view(bad)));
    bad.pop_back();
    CHECK(!ec_point_valid(curve, view(bad)) && ec_point_valid(curve, view(pb)));
    std::vector<uint8_t> zero(a.size(), 0);
    CHECK(!ec_ecdh(curve, zero.data(), view(pb), x) && !ec_public_key(curve, zero.data(), point));
    // coordinates that are not reduced
    std::vector<uint8_t> big(pb.size(), 0xff);
    big[0] = 4;
    CHECK(!ec_point_valid(curve, view(big)));
  }
  {
    // (n-1) * G is -G: the same X, the negated Y; the generator's own coordinates are on the curve.
    const std::vector<uint8_t> n_minus_1 = unhex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550");
    uint8_t g[kMaxEcPoint], minus_g[kMaxEcPoint], one[32] = {0};
    one[31] = 1;
    CHECK(ec_public_key(EcCurve::P256, one, g) && ec_point_valid(EcCurve::P256, ConstByteView(g, 65)));
    CHECK(hex(g + 1, 32) == "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
    CHECK(ec_public_key(EcCurve::P256, n_minus_1.data(), minus_g) && memcmp(g + 1, minus_g + 1, 32) == 0 && memcmp(g + 33, minus_g + 33, 32) != 0);
    std::vector<uint8_t> n = unhex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
    CHECK(!ec_public_key(EcCurve::P256, n.data(), minus_g));   // the order itself is out of range
    // random scalars come from the generator in range
    struct Counter final : IRandom {
      uint8_t next = 1;
      bool fill(ByteView out) override { for (size_t i = 0; i < out.size(); ++i) out[i] = next++; return true; }
    } counter;
    uint8_t priv[48], pub[kMaxEcPoint];
    CHECK(ec_generate_private(EcCurve::P384, counter, priv) && ec_public_key(EcCurve::P384, priv, pub) && ec_point_valid(EcCurve::P384, ConstByteView(pub, 97)));
  }
  for (const EcdsaVector& v : kEcdsaVectors) {
    const EcCurve curve = std::string(v.curve) == "p256" ? EcCurve::P256 : EcCurve::P384;
    const std::vector<uint8_t> pub = unhex(v.pub), digest = unhex(v.digest), r = unhex(v.r), s = unhex(v.s);
    CHECK(ecdsa_verify(curve, view(pub), digest.data(), digest.size(), view(r), view(s)));
    std::vector<uint8_t> d2 = digest;
    d2[0] ^= 0x80;
    CHECK(!ecdsa_verify(curve, view(pub), d2.data(), d2.size(), view(r), view(s)));
    std::vector<uint8_t> s2 = s;
    s2[s2.size() - 1] ^= 1;
    CHECK(!ecdsa_verify(curve, view(pub), digest.data(), digest.size(), view(r), view(s2)));
    const std::vector<uint8_t> zero(1, 0);
    CHECK(!ecdsa_verify(curve, view(pub), digest.data(), digest.size(), view(zero), view(s)) && !ecdsa_verify(curve, view(pub), digest.data(), digest.size(), view(r), view(zero)));
    std::vector<uint8_t> huge(49, 0xff);   // r or s not below the order
    CHECK(!ecdsa_verify(curve, view(pub), digest.data(), digest.size(), view(huge), view(s)) && !ecdsa_verify(curve, view(pub), digest.data(), digest.size(), view(r), view(huge)));
    std::vector<uint8_t> other = pub;
    other[1] ^= 1;   // not on the curve (almost surely)
    CHECK(!ecdsa_verify(curve, view(other), digest.data(), digest.size(), view(r), view(s)));
  }
  for (const RsaVector& v : kRsaVectors) {
    const HashKind kind = std::string(v.hash) == "sha1" ? HashKind::Sha1 : std::string(v.hash) == "sha256" ? HashKind::Sha256 : std::string(v.hash) == "sha384" ? HashKind::Sha384 : HashKind::Sha512;
    const RsaPadding padding = std::string(v.padding) == "pss" ? RsaPadding::Pss : RsaPadding::Pkcs1V15;
    const std::vector<uint8_t> n = unhex(v.n), e = unhex(v.e), digest = unhex(v.digest), sig = unhex(v.sig);
    CHECK(rsa_modulus_bits(view(n)) == (uint32_t)atoi(v.bits));
    CHECK(rsa_verify(padding, kind, view(n), view(e), digest.data(), view(sig)));
    std::vector<uint8_t> d2 = digest;
    d2[d2.size() - 1] ^= 1;
    CHECK(!rsa_verify(padding, kind, view(n), view(e), d2.data(), view(sig)));
    std::vector<uint8_t> s2 = sig;
    s2[s2.size() / 2] ^= 0x04;
    CHECK(!rsa_verify(padding, kind, view(n), view(e), digest.data(), view(s2)));
    CHECK(!rsa_verify(padding, kind, view(n), view(e), digest.data(), view(std::vector<uint8_t>(sig.begin() + 1, sig.end()))));   // wrong length
    CHECK(!rsa_verify(padding == RsaPadding::Pss ? RsaPadding::Pkcs1V15 : RsaPadding::Pss, kind, view(n), view(e), digest.data(), view(sig)));
    std::vector<uint8_t> ones = n;   // a signature equal to the modulus is out of range
    CHECK(!rsa_verify(padding, kind, view(n), view(e), digest.data(), view(ones)));
  }
  CHECK(equal_constant_time(d, d, 20));
  uint8_t other[64];
  memcpy(other, d, 64);
  other[19] ^= 1;
  CHECK(!equal_constant_time(d, other, 20) && equal_constant_time(d, other, 19));
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("crypto tests passed\n");
  return 0;
}

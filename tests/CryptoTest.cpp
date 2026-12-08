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

// Host-side tests for src/Crypto: hashes, HMAC, AES-CFB and DES-CBC against OpenSSL's output (tests/CryptoVectors.inc), the
// standards' published vectors, and the streaming and tamper checks.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/Rsa.hpp"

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

int main() {
  test_smb_primitives();
  test_rsa_private();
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

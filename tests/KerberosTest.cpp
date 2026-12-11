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

// The Kerberos library: the encryption types against the RFCs' vectors (RFC 3961 n-fold, RFC 3962 string-to-key and CTS, RFC 8009 key
// derivation, encryption and checksums, RFC 4757 written out here from its text), DER, the messages cut short and damaged, and the client
// against a KDC written here from RFC 4120 (KerberosTestKdc.hpp): pre-authentication, wrong passwords, unknown principals, clock skew,
// UDP answers too big, referrals, the ticket cache, and the GSS-API mechanism and SPNEGO.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"
#include "Network/Kerberos/Der.hpp"
#include "Network/Kerberos/Gss.hpp"
#include "Network/Kerberos/KerberosClient.hpp"
#include "Network/Kerberos/KerberosCrypto.hpp"
#include "KerberosTestKdc.hpp"

using namespace network::kerberos;
using namespace krb_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static std::string hexs(ConstByteView v) {
  std::string s;
  for (uint8_t b : v) { char t[3]; snprintf(t, sizeof t, "%02x", b); s += t; }
  return s;
}
static std::string lower_hex(const char* s) {
  std::string out;
  for (const char* p = s; *p; ++p) if (*p != ' ') out += char(*p >= 'A' && *p <= 'F' ? *p + 32 : *p);
  return out;
}

// --- RFC 3961 A.1 -------------------------------------------------------------------------------------------------------------------------

static void test_nfold() {
  struct V { const char* in; uint32_t bits; const char* out; } vs[] = {
      {"012345", 64, "be072631276b1955"},
      {"password", 56, "78a07b6caf85fa"},
      {"Rough Consensus, and Running Code", 64, "bb6ed30870b7f0e0"},
      {"password", 168, "59e4a8ca7c0385c3c37b3f6d2000247cb6e6bd5b3e"},
      {"MASSACHVSETTS INSTITVTE OF TECHNOLOGY", 192, "db3b0d8f0b061e603282b308a50841229ad798fab9540c1b"},
      {"Q", 168, "518a54a215a8452a518a54a215a8452a518a54a215"},
      {"ba", 168, "fb25d531ae8974499f52fd92ea9857c4ba24cf297e"},
      {"kerberos", 64, "6b65726265726f73"},
      {"kerberos", 128, "6b65726265726f737b9b5b2b93132b93"},
      {"kerberos", 168, "8372c236344e5f1550cd0747e15d62ca7a5a3bcea4"},
      {"kerberos", 256, "6b65726265726f737b9b5b2b93132b935c9bdcdad95c9899c4cae4dee6d6cae4"},
  };
  for (const V& v : vs) {
    uint8_t out[32];
    nfold(StringView(v.in).bytes(), ByteView(out).first(v.bits / 8));
    CHECK(hexs(ConstByteView(out).first(v.bits / 8)) == v.out);
    if (hexs(ConstByteView(out).first(v.bits / 8)) != v.out) printf("  n-fold %s %u: %s\n", v.in, v.bits, hexs(ConstByteView(out).first(v.bits / 8)).c_str());
  }
}

// --- RFC 3962 B -------------------------------------------------------------------------------------------------------------------------

static void test_string_to_key() {
  MallocAllocator a;
  struct V { uint32_t iterations; std::string password, salt; const char* k128; const char* k256; };
  const std::string gclef = "\xf0\x9d\x84\x9e";
  const std::string salt5 = std::string("\x12\x34\x56\x78\x78\x56\x34\x12", 8);
  const V vs[] = {
      {1, "password", "ATHENA.MIT.EDUraeburn", "42263c6e89f4fc28b8df68ee09799f15", "fe697b52bc0d3ce14432ba036a92e65bbb52280990a2fa27883998d72af30161"},
      {2, "password", "ATHENA.MIT.EDUraeburn", "c651bf29e2300ac27fa469d693bdda13", "a2e16d16b36069c135d5e9d2e25f896102685618b95914b467c67622225824ff"},
      {1200, "password", "ATHENA.MIT.EDUraeburn", "4c01cd46d632d01e6dbe230a01ed642a", "55a6ac740ad17b4846941051e1e8b0a7548d93b0ab30a8bc3ff16280382b8c2a"},
      {5, "password", salt5, "e9b23d52273747dd5c35cb55be619d8e", "97a4e786be20d81a382d5ebc96d5909cabcdadc87ca48f574504159f16c36e31"},
      {1200, std::string(64, 'X'), "pass phrase equals block size", "59d1bb789a828b1aa54ef9c2883f69ed", "89adee3608db8bc71f1bfbfe459486b05618b70cbae22092534e56c553ba4b34"},
      {1200, std::string(65, 'X'), "pass phrase exceeds block size", "cb8005dc5f90179a7f02104c0018751d", "d78c5c9cb872a8c9dad4697f0bb5b2d21496c82beb2caeda2112fceea057401b"},
      {50, gclef, "EXAMPLE.COMpianist", "f149c1f2e154a73452d43e7fe62a56e5", "4b6d9839f84406df1f09cc166db4b83c571848b784a3d6bdc346589a3e393f9e"},
  };
  for (const V& v : vs) {
    const uint8_t params[4] = {uint8_t(v.iterations >> 24), uint8_t(v.iterations >> 16), uint8_t(v.iterations >> 8), uint8_t(v.iterations)};
    Key k;
    CHECK(string_to_key(a, etype::kAes128Sha1, StringView(v.password.data(), v.password.size()), StringView(v.salt.data(), v.salt.size()), ConstByteView(params), &k));
    CHECK(hexs(k.view()) == v.k128);
    CHECK(string_to_key(a, etype::kAes256Sha1, StringView(v.password.data(), v.password.size()), StringView(v.salt.data(), v.salt.size()), ConstByteView(params), &k));
    CHECK(hexs(k.view()) == v.k256);
  }
  // Bad s2kparams.
  Key k;
  CHECK(!string_to_key(a, etype::kAes128Sha1, "password", "x", ConstByteView((const uint8_t*)"\0\0\0", 3), &k));
  CHECK(!string_to_key(a, etype::kAes128Sha1, "password", "x", ConstByteView((const uint8_t*)"\0\0\0\0", 4), &k));
  CHECK(!string_to_key(a, 99, "password", "x", {}, &k));
  // RFC 4757: the NT hash of "password".
  CHECK(string_to_key(a, etype::kRc4Hmac, "password", "ignored", {}, &k) && hexs(k.view()) == "8846f7eaee8fb117ad06bdd830b7586c");
  // RFC 8009 A: the base keys from saltp (the vectors' salt is 16 bytes of random UTF-8 then "ATHENA.MIT.EDUraeburn").
  const std::string salt8009 = std::string("\x10\xDF\x9D\xD7\x83\xE5\xBC\x8A\xCE\xA1\x73\x0E\x74\x35\x5F\x61", 16) + "ATHENA.MIT.EDUraeburn";
  CHECK(string_to_key(a, etype::kAes128Sha256, "password", StringView(salt8009.data(), salt8009.size()), {}, &k) && hexs(k.view()) == "089bca48b105ea6ea77ca5d2f39dc5e7");
  CHECK(string_to_key(a, etype::kAes256Sha384, "password", StringView(salt8009.data(), salt8009.size()), {}, &k) &&
        hexs(k.view()) == "45bd806dbf6a833a9cffc1c94589a222367a79bc21c413718906e9f578a78467");
}

static void test_cts() {
  const Bytes key = unhex("636869636b656e207465726979616b69");
  const char* input = "4920776f756c64206c696b652074686520 47656e6572616c2047617527732043 6869636b656e2c20706c656173652c20 616e6420776f6e746f6e20736f75702e";
  const Bytes all = unhex(input);
  struct V { size_t length; const char* out; } vs[] = {
      {17, "c6353568f2bf8cb4d8a580362da7ff7f97"},
      {31, "fc00783e0efdb2c1d445d4c8eff7ed2297687268d6ecccc0c07b25e25ecfe5"},
      {32, "39312523a78662d5be7fcbcc98ebf5a897687268d6ecccc0c07b25e25ecfe584"},
      {47, "97687268d6ecccc0c07b25e25ecfe584b3fffd940c16a18c1b5549d2f838029e39312523a78662d5be7fcbcc98ebf5"},
      {48, "97687268d6ecccc0c07b25e25ecfe5849dad8bbb96c4cdc03bc103e1a194bbd839312523a78662d5be7fcbcc98ebf5a8"},
      {64, "97687268d6ecccc0c07b25e25ecfe58439312523a78662d5be7fcbcc98ebf5a84807efe836ee89a526730dbc2f7bc8409dad8bbb96c4cdc03bc103e1a194bbd8"},
  };
  CHECK(all.size() == 64);
  for (const V& v : vs) {
    Bytes data(all.begin(), all.begin() + v.length);
    CHECK(cts_encrypt(view(key), ByteView(data.data(), data.size())));
    CHECK(hexs(view(data)) == v.out);
    CHECK(cts_decrypt(view(key), ByteView(data.data(), data.size())));
    CHECK(data == Bytes(all.begin(), all.begin() + v.length));
  }
  Bytes short_data(15);
  CHECK(!cts_encrypt(view(key), ByteView(short_data.data(), 15)) && !cts_decrypt(view(key), ByteView(short_data.data(), 15)));
}

// --- RFC 8009 A -------------------------------------------------------------------------------------------------------------------------

static void test_rfc8009() {
  MallocAllocator a;
  // Key derivation for usage 2.
  {
    uint8_t out[32];
    CHECK(kdf_hmac_sha2(crypto::HashKind::Sha256, view(unhex("3705D96080C17728A0E800EAB6E0D23C")), view(unhex("0000000299")), 128, ByteView(out).first(16)));
    CHECK(hexs(ConstByteView(out).first(16)) == lower_hex("B31A018A48F54776F403E9A396325DC3"));
    CHECK(kdf_hmac_sha2(crypto::HashKind::Sha256, view(unhex("3705D96080C17728A0E800EAB6E0D23C")), view(unhex("00000002AA")), 128, ByteView(out).first(16)));
    CHECK(hexs(ConstByteView(out).first(16)) == lower_hex("9B197DD1E8C5609D6E67C3E37C62C72E"));
    const Bytes k256 = unhex("6D404D37FAF79F9DF0D33568D320669800EB4836472EA8A026D16B7182460C52");
    CHECK(kdf_hmac_sha2(crypto::HashKind::Sha384, view(k256), view(unhex("0000000299")), 192, ByteView(out).first(24)));
    CHECK(hexs(ConstByteView(out).first(24)) == lower_hex("EF5718BE86CC84963D8BBB5031E9F5C4BA41F28FAF69E73D"));
    CHECK(kdf_hmac_sha2(crypto::HashKind::Sha384, view(k256), view(unhex("00000002AA")), 256, ByteView(out).first(32)));
    CHECK(hexs(ConstByteView(out).first(32)) == lower_hex("56AB22BEE63D82D7BC5227F6773F8EA7A5EB1C825160C38312980C442E5C7E49"));
    CHECK(kdf_hmac_sha2(crypto::HashKind::Sha384, view(k256), view(unhex("0000000255")), 192, ByteView(out).first(24)));
    CHECK(hexs(ConstByteView(out).first(24)) == lower_hex("69B16514E3CD8E56B82010D5C73012B622C4D00FFC23ED1F"));
  }
  // Encryptions with usage 2 and the given confounders.
  struct E { int32_t type; const char* base; const char* conf; const char* plain; const char* cipher; } es[] = {
      {etype::kAes128Sha256, "3705D96080C17728A0E800EAB6E0D23C", "7E5895EAF2672435BAD817F545A37148", "",
       "EF85FB890BB8472F4DAB20394DCA781DAD877EDA39D50C870C0D5A0A8E48C718"},
      {etype::kAes128Sha256, "3705D96080C17728A0E800EAB6E0D23C", "7BCA285E2FD4130FB55B1A5C83BC5B24", "000102030405",
       "84D7F30754ED987BAB0BF3506BEB09CFB55402CEF7E6877CE99E247E52D16ED4421DFDF8976C"},
      {etype::kAes128Sha256, "3705D96080C17728A0E800EAB6E0D23C", "56AB21713FF62C0A1457200F6FA9948F", "000102030405060708090A0B0C0D0E0F",
       "3517D640F50DDC8AD3628722B3569D2AE07493FA8263254080EA65C1008E8FC295FB4852E7D83E1E7C48C37EEBE6B0D3"},
      {etype::kAes128Sha256, "3705D96080C17728A0E800EAB6E0D23C", "A7A4E29A4728CE10664FB64E49AD3FAC", "000102030405060708090A0B0C0D0E0F1011121314",
       "720F73B18D9859CD6CCB4346115CD336C70F58EDC0C4437C5573544C31C813BCE1E6D072C186B39A413C2F92CA9B8334A287FFCBFC"},
      {etype::kAes256Sha384, "6D404D37FAF79F9DF0D33568D320669800EB4836472EA8A026D16B7182460C52", "F764E9FA15C276478B2C7D0C4E5F58E4", "",
       "41F53FA5BFE7026D91FAF9BE959195A058707273A96A40F0A01960621AC612748B9BBFBE7EB4CE3C"},
      {etype::kAes256Sha384, "6D404D37FAF79F9DF0D33568D320669800EB4836472EA8A026D16B7182460C52", "B80D3251C1F6471494256FFE712D0B9A", "000102030405",
       "4ED7B37C2BCAC8F74F23C1CF07E62BC7B75FB3F637B9F559C7F664F69EAB7B6092237526EA0D1F61CB20D69D10F2"},
      {etype::kAes256Sha384, "6D404D37FAF79F9DF0D33568D320669800EB4836472EA8A026D16B7182460C52", "53BF8A0D105265D4E276428624CE5E63", "000102030405060708090A0B0C0D0E0F",
       "BC47FFEC7998EB91E8115CF8D19DAC4BBBE2E163E87DD37F49BECA92027764F68CF51F14D798C2273F35DF574D1F932E40C4FF255B36A266"},
      {etype::kAes256Sha384, "6D404D37FAF79F9DF0D33568D320669800EB4836472EA8A026D16B7182460C52", "763E65367E864F02F55153C7E3B58AF1", "000102030405060708090A0B0C0D0E0F1011121314",
       "40013E2DF58E8751957D2878BCD2D6FE101CCFD556CB1EAE79DB3C3EE86429F2B2A602AC86FEF6ECB647D6295FAE077A1FEB517508D2C16B4192E01F62"},
  };
  for (const E& e : es) {
    Key k;
    CHECK(k.set(e.type, view(unhex(e.base))));
    ScriptRandom random;
    random.script = {unhex(e.conf)};
    ByteBuffer out(a), back(a);
    CHECK(encrypt(a, k, 2, view(unhex(e.plain)), random, &out));
    CHECK(hexs(out.view()) == lower_hex(e.cipher));
    CHECK(decrypt(a, k, 2, out.view(), &back) && bytes(back) == unhex(e.plain));
    // Every bit flipped is caught.
    Bytes damaged = bytes(out);
    for (size_t i = 0; i < damaged.size(); i += 3) {
      damaged[i] ^= 0x10;
      ByteBuffer x(a);
      CHECK(!decrypt(a, k, 2, view(damaged), &x) && x.size() == 0);
      damaged[i] ^= 0x10;
    }
    for (size_t cut = 0; cut < damaged.size(); ++cut) {
      ByteBuffer x(a);
      CHECK(!decrypt(a, k, 2, ConstByteView(damaged.data(), cut), &x));
    }
  }
  // Checksums.
  {
    Key k;
    uint8_t sum[24];
    CHECK(k.set(etype::kAes128Sha256, view(unhex("3705D96080C17728A0E800EAB6E0D23C"))));
    CHECK(make_checksum(a, k, cksumtype::kHmacSha256Aes128, 2, view(unhex("000102030405060708090A0B0C0D0E0F1011121314")), sum));
    CHECK(hexs(ConstByteView(sum).first(16)) == lower_hex("D78367186643D67B411CBA9139FC1DEE"));
    CHECK(k.set(etype::kAes256Sha384, view(unhex("6D404D37FAF79F9DF0D33568D320669800EB4836472EA8A026D16B7182460C52"))));
    CHECK(make_checksum(a, k, cksumtype::kHmacSha384Aes256, 2, view(unhex("000102030405060708090A0B0C0D0E0F1011121314")), sum));
    CHECK(hexs(ConstByteView(sum).first(24)) == lower_hex("45EE791567EEFCA37F4AC1E0222DE80D43C3BFA06699672A"));
    CHECK(verify_checksum(a, k, cksumtype::kHmacSha384Aes256, 2, view(unhex("000102030405060708090A0B0C0D0E0F1011121314")), ConstByteView(sum).first(24)));
    sum[3] ^= 1;
    CHECK(!verify_checksum(a, k, cksumtype::kHmacSha384Aes256, 2, view(unhex("000102030405060708090A0B0C0D0E0F1011121314")), ConstByteView(sum).first(24)));
    CHECK(!make_checksum(a, k, cksumtype::kHmacSha1Aes128, 2, {}, sum));   // (not the key's type)
  }
}

// --- RFC 3962 encryption and RFC 4757, computed here from the RFCs' definitions ----------------------------------------------------------

static void test_aes_sha1_and_rc4() {
  MallocAllocator a;
  // aes-sha1: Ke = DK(base, usage | AA), Ki = DK(base, usage | 55); C = CTS(Ke, conf | plain) | HMAC-SHA1(Ki, conf | plain)[0..12].
  for (int32_t type : {etype::kAes128Sha1, etype::kAes256Sha1}) {
    Key base, ke, ki, kc;
    ScriptRandom kr;
    CHECK(random_key(type, kr, &base));
    CHECK(derive_key(base, view(unhex("00000003AA")), &ke) && derive_key(base, view(unhex("0000000355")), &ki) && derive_key(base, view(unhex("0000000399")), &kc));
    const Bytes conf = unhex("00112233445566778899aabbccddeeff"), plain = unhex("4b65726265726f7320706c61696e74657874");
    ScriptRandom random;
    random.script = {conf};
    ByteBuffer out(a), back(a);
    CHECK(encrypt(a, base, 3, view(plain), random, &out));
    Bytes p = cat({conf, plain});
    uint8_t mac[20];
    crypto::hmac(crypto::HashKind::Sha1, ki.view(), view(p), mac);
    CHECK(cts_encrypt(ke.view(), ByteView(p.data(), p.size())));
    CHECK(bytes(out) == cat({p, Bytes(mac, mac + 12)}));
    CHECK(decrypt(a, base, 3, out.view(), &back) && bytes(back) == plain);
    ByteBuffer other(a);
    CHECK(!decrypt(a, base, 4, out.view(), &other));   // another usage
    uint8_t sum[24];
    crypto::hmac(crypto::HashKind::Sha1, kc.view(), view(plain), mac);
    CHECK(make_checksum(a, base, checksum_type_for(type), 3, view(plain), sum) && memcmp(sum, mac, 12) == 0);
    // DK("kerberos") is the derivation string-to-key ends with: n-fold("kerberos", 128) encrypted, as RFC 3962 B's vectors check above.
  }
  // rc4-hmac: checksum = HMAC-MD5(K1, conf | plain), K1 = HMAC-MD5(key, usage), data = RC4(HMAC-MD5(K1, checksum), conf | plain). Usage 3
  // (the AS-REP) is 8 for this type.
  {
    Key k;
    CHECK(string_to_key(a, etype::kRc4Hmac, "password", "", {}, &k));
    const Bytes conf = unhex("0102030405060708"), plain = unhex("68656c6c6f");
    ScriptRandom random;
    random.script = {conf};
    ByteBuffer out(a), back(a);
    CHECK(encrypt(a, k, 3, view(plain), random, &out));
    uint8_t k1[16], sum[16], k3[16];
    const uint8_t usage[4] = {8, 0, 0, 0};
    crypto::hmac(crypto::HashKind::Md5, k.view(), ConstByteView(usage), k1);
    const Bytes p = cat({conf, plain});
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(k1), view(p), sum);
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(k1), ConstByteView(sum), k3);
    Bytes enc = p;
    crypto::Rc4 rc4;
    CHECK(rc4.set_key(ConstByteView(k3)));
    rc4.apply(ByteView(enc.data(), enc.size()));
    CHECK(bytes(out) == cat({Bytes(sum, sum + 16), enc}));
    CHECK(decrypt(a, k, 3, out.view(), &back) && bytes(back) == plain);
    Bytes damaged = bytes(out);
    damaged[20] ^= 1;
    ByteBuffer x(a);
    CHECK(!decrypt(a, k, 3, view(damaged), &x));
    // HMAC-MD5 checksum (RFC 4757 4): HMAC-MD5(HMAC-MD5(key, "signaturekey\0"), MD5(usage | data)).
    uint8_t ksign[16], tmp[16], expected[16], got[24];
    crypto::hmac(crypto::HashKind::Md5, k.view(), ConstByteView((const uint8_t*)"signaturekey", 13), ksign);
    const uint8_t u17[4] = {17, 0, 0, 0};
    crypto::hash(crypto::HashKind::Md5, view(cat({Bytes(u17, u17 + 4), plain})), tmp);
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(ksign), ConstByteView(tmp), expected);
    CHECK(make_checksum(a, k, cksumtype::kHmacMd5, 17, view(plain), got) && memcmp(got, expected, 16) == 0);
  }
}

// --- DER --------------------------------------------------------------------------------------------------------------------------------

static void test_der() {
  MallocAllocator a;
  ByteBuffer b(a);
  DerWriter w(b);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, 0);
  w.explicit_integer(1, 128);
  w.explicit_integer(2, -129);
  w.explicit_integer(3, 0x7FFFFFFF);
  w.explicit_integer(4, -138);
  w.explicit_time(5, 1700000000);   // 2023-11-14T22:13:20Z
  w.explicit_flags(6, 0x40810010);
  Bytes big(300, 0xAB);
  w.explicit_octets(7, view(big));
  w.explicit_string(8, "EXAMPLE.COM");
  w.end(seq);
  CHECK(w.ok());
  const std::string h = hexs(b.view());
  CHECK(h.rfind("308201", 0) == 0);   // a long-form length, shortest form
  CHECK(h.find("a003020100") != std::string::npos && h.find("a10402020080") != std::string::npos && h.find("a2040202ff7f") != std::string::npos);
  CHECK(h.find("a40402020f76ff") == std::string::npos && h.find("a4040202ff76") != std::string::npos);
  CHECK(h.find("a511180f32303233313131343232313332305a") != std::string::npos);
  CHECK(h.find("a607030500" "40810010") != std::string::npos);
  DerReader r(b.view()), in;
  CHECK(r.enter(der::kSequence, &in) && r.at_end());
  int64_t v;
  uint64_t t;
  uint32_t f;
  ConstByteView o;
  StringView s;
  CHECK(in.explicit_integer(0, &v) && v == 0);
  CHECK(in.explicit_integer(1, &v) && v == 128);
  CHECK(in.explicit_integer(2, &v) && v == -129);
  CHECK(in.explicit_integer(3, &v) && v == 0x7FFFFFFF);
  CHECK(in.explicit_integer(4, &v) && v == -138);
  CHECK(in.explicit_time(5, &t) && t == 1700000000);
  CHECK(in.explicit_flags(6, &f) && f == 0x40810010);
  CHECK(in.explicit_octets(7, &o) && o.size() == 300);
  CHECK(in.explicit_string(8, &s) && s == "EXAMPLE.COM");
  CHECK(in.at_end() && in.ok());
  // Cut short anywhere: the reader fails, never reads past the end.
  const Bytes whole = bytes(b);
  for (size_t cut = 0; cut < whole.size(); ++cut) {
    DerReader rr(ConstByteView(whole.data(), cut)), ii;
    if (rr.enter(der::kSequence, &ii)) CHECK(false);
  }
  // Times: a leap day, the end of a year, a fraction.
  uint32_t y, mo, d, hh, mi, ss;
  civil_from_unix(951782400, &y, &mo, &d, &hh, &mi, &ss);   // 2000-02-29
  CHECK(y == 2000 && mo == 2 && d == 29 && hh == 0);
  uint64_t u;
  CHECK(unix_from_civil(2000, 2, 29, 0, 0, 0, &u) && u == 951782400);
  CHECK(!unix_from_civil(1969, 12, 31, 0, 0, 0, &u) && !unix_from_civil(2000, 13, 1, 0, 0, 0, &u));
  const Bytes frac_der = unhex("18133230323331313134323231333230 2e3132335a"), good_der = unhex("180f32303233313131343232313333305a"), bad_der = unhex("180f32303233313131343232313378305a"), indefinite_der = unhex("3080");
  DerReader frac(view(frac_der));
  CHECK(frac.time(&u) && u == 1700000000);
  DerReader good(view(good_der));   // 2023-11-14T22:13:30Z
  CHECK(good.time(&u) && u == 1700000010);
  DerReader bad(view(bad_der));    // a letter among the digits
  CHECK(!bad.time(&u));
  DerReader indefinite(view(indefinite_der));
  CHECK(!indefinite.enter(der::kSequence, &in));
}

// --- The client against the KDC of KerberosTestKdc.hpp -------------------------------------------------------------------------------------

static int64_t g_clock = 1700000000;
static uint64_t test_clock(void*) { return uint64_t(g_clock); }

struct ClientRun {
  MallocAllocator a;
  TestDomain& d;
  TicketCache cache;
  Credential out;
  int32_t error = 0;
  uint32_t ntstatus = 0;
  IArmorSource* armor = nullptr;
  PasswordChangeOutcome outcome;
  explicit ClientRun(TestDomain& domain) : d(domain), cache(a), out(a), outcome(a) {}
  KrbStatus get(const char* user, const char* domain, const char* password, const char* host, const char* service) {
    KerberosClient client(a, d.transport, d.random, cache, &test_clock, nullptr);
    client.set_armor_source(armor);
    const KerberosIdentity id{StringView(user), StringView(domain), StringView(password), StringView(host)};
    const KrbStatus s = client.get_ticket(id, StringView(service), &out);
    error = client.error_code();
    ntstatus = client.ntstatus();
    return s;
  }
  // Changes the password (the old one in `password`) through the domain's password service.
  KrbStatus change(const char* user, const char* domain, const char* password, const char* new_password, const char* host = "rdp.corp.example.com") {
    KerberosClient client(a, d.transport, d.random, cache, &test_clock, nullptr);
    client.set_armor_source(armor);
    const KerberosIdentity id{StringView(user), StringView(domain), StringView(password), StringView(host)};
    const KrbStatus s = client.change_password(id, StringView(new_password), &outcome);
    error = client.error_code();
    return s;
  }
  std::string message() const { return std::string(outcome.message.view().data(), outcome.message.size()); }
};

// A domain-joined machine's TGT (WS1$), as an armor source: what FAST armors AS requests with.
struct MachineArmor final : IArmorSource {
  MallocAllocator a;
  Credential tgt;
  int calls = 0;
  bool have = true;
  MachineArmor(FakeKdc& kdc, int32_t etype) : tgt(a) {
    const Key session = make_key(etype, kdc.random);
    (void)tgt.ticket.append(view(kdc.ticket({"krbtgt", kdc.realm}, kdc.krbtgt, session, kdc.realm, "WS1$")));
    tgt.session_key = session;
    (void)tgt.client_realm.assign(StringView(kdc.realm.data(), kdc.realm.size()));
    tgt.client_name_type = 1;
    (void)tgt.client_name.assign("WS1$");
    (void)tgt.server.assign("krbtgt/");
    (void)tgt.server.append(StringView(kdc.realm.data(), kdc.realm.size()));
    (void)tgt.server_realm.assign(StringView(kdc.realm.data(), kdc.realm.size()));
    tgt.endtime = 1700036000;
  }
  bool armor_ticket(StringView realm, Credential* out) override {
    ++calls;
    return have && realm.equals_ignore_case(tgt.server_realm.view()) && out->assign(tgt);
  }
};

// The ticket opens with the service's key, and names the client and the session key the client was given.
static bool ticket_is_for(const Credential& c, const Key& service_key, const std::string& client) {
  Node t, etp;
  Bytes plain;
  if (!parse(bytes(c.ticket), &t) || t.tag != 0x61 || !t.sub[0].get(3) || !t.sub[0].get(3)->get(2)) return false;
  if (!open_sealed(service_key, 2, t.sub[0].get(3)->get(2)->value, &plain) || !parse(plain, &etp)) return false;
  Key k;
  return key_from(etp.sub[0].get(1), &k) && k.size == c.session_key.size && memcmp(k.bytes, c.session_key.bytes, k.size) == 0 &&
         joined(names_of(etp.sub[0].get(3))) == client;
}

static void test_client() {
  g_clock = 1700000000;
  {   // DOMAIN\user: the realm from the NetBIOS name, its DNS domain from the host's; PREAUTH_REQUIRED, then PA-ENC-TIMESTAMP; the TGS exchange.
    TestDomain d;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    CHECK(d.kdc.as_requests == 2 && d.kdc.preauth_accepted == 1 && d.kdc.tgs_requests == 1 && d.kdc.saw_pac_request);
    CHECK(d.kdc.last_service == "TERMSRV/rdp.corp.example.com");
    CHECK(d.kdc.last_etypes.size() == 5 && d.kdc.last_etypes[0] == 18);
    CHECK(d.transport.logged("srv _kerberos._tcp.corp.example.com") && d.transport.logged("tcp dc1.corp.example.com:88"));
    CHECK(ticket_is_for(r.out, d.termsrv, "alice"));
    CHECK(r.out.server == "TERMSRV/rdp.corp.example.com" && r.out.server_realm == "CORP.EXAMPLE.COM" && r.out.client_realm == "CORP.EXAMPLE.COM");
    CHECK(r.cache.count() == 2);   // the TGT and the service ticket
    // Again: from the cache, nothing sent.
    const size_t sent = d.transport.log.size();
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok && d.transport.log.size() == sent);
    // Another server of the domain: the cached TGT, one TGS exchange.
    d.kdc.services["TERMSRV/rdp2.corp.example.com"] = d.termsrv;
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp2.corp.example.com") == KrbStatus::Ok && d.kdc.as_requests == 2 && d.kdc.tgs_requests == 2);
    // The KDC options: forwardable, renewable, canonicalize (and renewable-ok in the AS-REQ).
    CHECK(d.kdc.last_options == 0x40810000);
  }
  {   // The salt and the iteration count from ETYPE-INFO2 (aes128, 4096 given as s2kparams), the domain field, rc4-hmac and aes256-sha384.
    TestDomain d;
    ClientRun r(d);
    CHECK(r.get("carol", "CORP.EXAMPLE.COM", "pässwörd", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    CHECK(ticket_is_for(r.out, d.termsrv, "carol"));
    ClientRun r2(d);
    CHECK(r2.get("dave", "corp", "rc4 password", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok && ticket_is_for(r2.out, d.termsrv, "dave"));
    ClientRun r3(d);
    CHECK(r3.get("CORP\\erin", "", "sha2 password", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok && ticket_is_for(r3.out, d.termsrv, "erin"));
  }
  {   // A user principal name: an enterprise name the KDC canonicalizes.
    TestDomain d;
    ClientRun r(d);
    CHECK(r.get("alice@corp.example.com", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    CHECK(r.out.client_name == "alice" && r.out.client_name_type == 1 && ticket_is_for(r.out, d.termsrv, "alice"));
  }
  {   // No pre-authentication asked for: the reply decrypts with the password's key (the salt from its ETYPE-INFO2).
    TestDomain d;
    d.kdc.require_preauth = false;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok && d.kdc.as_requests == 1);
    ClientRun wrong(d);
    CHECK(wrong.get("CORP\\alice", "", "nope", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::WrongPassword);
  }
  {   // A wrong password: KDC_ERR_PREAUTH_FAILED with STATUS_WRONG_PASSWORD; nothing cached.
    TestDomain d;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "wrong", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::WrongPassword);
    CHECK(r.error == 24 && r.ntstatus == 0xC000006A && r.cache.count() == 0);
    // Without the NTSTATUS too.
    d.kdc.preauth_ntstatus = false;
    CHECK(r.get("CORP\\alice", "", "wrong", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::WrongPassword && r.ntstatus == 0);
  }
  {   // Unknown principals, a locked account, no encryption type in common.
    TestDomain d;
    ClientRun r(d);
    CHECK(r.get("CORP\\mallory", "", "x", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::UnknownClient && r.error == 6);
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/other.corp.example.com") == KrbStatus::UnknownService && r.error == 7);
    d.kdc.users["alice"].error = 18;
    d.kdc.users["alice"].ntstatus = 0xC0000234;
    ClientRun locked(d);
    CHECK(locked.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::AccountRestricted && locked.ntstatus == 0xC0000234);
    d.kdc.users["alice"].error = 23;
    d.kdc.users["alice"].ntstatus = 0;
    ClientRun expired(d);
    CHECK(expired.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::PasswordExpired);
    d.kdc.users["alice"].error = 0;
    d.kdc.users["alice"].etype = 16;   // (des3: not offered)
    ClientRun none(d);
    CHECK(none.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::NotSupported && none.error == 14);
  }
  {   // Clock skew: corrected from the KDC's time once (the offset kept for the later exchanges), not twice.
    TestDomain d;
    ClientRun r(d);
    g_clock = 1700000000 - 3600;
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    CHECK(r.cache.clock_offset() == 3600);
    d.kdc.always_skew = true;
    ClientRun r2(d);
    CHECK(r2.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::ClockSkew && r2.error == 37);
    g_clock = 1700000000;
  }
  {   // No SRV records over TCP, a KDC by UDP whose answer is too big: asked again over TCP.
    TestDomain d;
    d.transport.srv.clear();
    d.transport.srv["_kerberos._udp.corp.example.com"] = {{"dc2.corp.example.com", 88}};
    d.transport.kdcs["dc2.corp.example.com:88"] = &d.kdc;
    d.kdc.udp_limit = 600;   // (the error fits, the AS-REP with its ticket does not)
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    CHECK(d.transport.logged("udp dc2.corp.example.com:88") && d.transport.logged("tcp dc2.corp.example.com:88"));
  }
  {   // No SRV records at all: the domain's own name, TCP then UDP; none answers: NoKdc.
    TestDomain d;
    d.transport.srv.clear();
    d.transport.kdcs.clear();
    d.transport.kdcs["corp.example.com:88"] = &d.kdc;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok && d.transport.logged("tcp corp.example.com:88"));
    d.transport.kdcs.clear();
    ClientRun r2(d);
    CHECK(r2.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::NoKdc);
    CHECK(d.transport.logged("udp corp.example.com:88"));
    // No realm to be had: a host given as an address and a plain user name.
    ClientRun r3(d);
    CHECK(r3.get("alice", "", "S3cret!", "10.0.0.5", "TERMSRV/10.0.0.5") == KrbStatus::NoRealm);
  }
  {   // KDC_ERR_WRONG_REALM: a UPN whose suffix is not the realm's; the KDC of that suffix names the right realm.
    TestDomain d;
    FakeKdc other;
    other.realm = "EXAMPLE.COM";
    other.krbtgt = make_key(18, other.random);
    other.upn_realms["example.com"] = "CORP.EXAMPLE.COM";
    d.transport.srv["_kerberos._tcp.example.com"] = {{"dc.example.com", 88}};
    d.transport.kdcs["dc.example.com:88"] = &other;
    d.kdc.upns["alice@example.com"] = "alice";
    ClientRun r(d);
    CHECK(r.get("alice@example.com", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    CHECK(other.last_error == 68 && ticket_is_for(r.out, d.termsrv, "alice"));
  }
  {   // A referral: the server is in the child domain; CORP's KDC answers with a cross-realm TGT, the child's KDC with the ticket.
    TestDomain d;
    FakeKdc child;
    child.realm = "CHILD.CORP.EXAMPLE.COM";
    child.krbtgt = make_key(18, child.random);
    const Key cross = make_key(18, child.random);
    d.kdc.referral_suffixes[".child.corp.example.com"] = {"CHILD.CORP.EXAMPLE.COM", cross};
    child.trusted["CORP.EXAMPLE.COM"] = cross;
    const Key svc = make_key(17, child.random);
    child.services["TERMSRV/rdp.child.corp.example.com"] = svc;
    d.transport.srv["_kerberos._tcp.child.corp.example.com"] = {{"dc1.child.corp.example.com", 88}};
    d.transport.kdcs["dc1.child.corp.example.com:88"] = &child;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.child.corp.example.com", "TERMSRV/rdp.child.corp.example.com") == KrbStatus::Ok);
    CHECK(d.kdc.tgs_requests == 1 && child.tgs_requests == 1 && r.out.server_realm == "CHILD.CORP.EXAMPLE.COM" && ticket_is_for(r.out, svc, "alice"));
    CHECK(r.out.client_realm == "CORP.EXAMPLE.COM");
    // A referral loop (each realm referring to the other) ends.
    FakeKdc loop;
    loop.realm = "CHILD.CORP.EXAMPLE.COM";
    loop.krbtgt = child.krbtgt;
    loop.trusted["CORP.EXAMPLE.COM"] = cross;
    loop.referral_suffixes[".child.corp.example.com"] = {"CHILD.CORP.EXAMPLE.COM", cross};
    d.transport.kdcs["dc1.child.corp.example.com:88"] = &loop;
    d.kdc.services.clear();
    ClientRun r2(d);
    CHECK(r2.get("CORP\\alice", "", "S3cret!", "rdp.child.corp.example.com", "TERMSRV/rdp.child.corp.example.com") != KrbStatus::Ok);
  }
}

// Every reply of the exchange cut short and with bits flipped: the client fails cleanly (and never takes a cut reply).
static void test_client_damage() {
  g_clock = 1700000000;
  for (int which = 0; which < 3; ++which) {   // the PREAUTH_REQUIRED error, the AS-REP, the TGS-REP
    size_t size = 0;
    {
      TestDomain d;
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == which) size = b.size();
      };
      ClientRun r(d);
      CHECK(r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok);
    }
    CHECK(size > 0);
    for (size_t cut = 0; cut < size; cut += cut < 48 ? 1 : 23) {
      TestDomain d;
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == which) b.resize(cut);
      };
      ClientRun r(d);
      const KrbStatus s = r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com");
      if (s == KrbStatus::Ok) printf("  reply %d cut at %zu accepted\n", which, cut);
      CHECK(s != KrbStatus::Ok);
    }
    for (size_t bit = 0; bit < size * 8; bit += 37) {
      TestDomain d;
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == which && bit / 8 < b.size()) b[bit / 8] ^= uint8_t(1 << (bit % 8));
      };
      ClientRun r(d);
      if (r.get("CORP\\alice", "", "S3cret!", "rdp.corp.example.com", "TERMSRV/rdp.corp.example.com") == KrbStatus::Ok) CHECK(r.out.ticket.size() > 0 && r.out.session_key.valid());
    }
  }
}

// The message parsers on their own: whole messages parse, every cut one does not.
static void test_message_parsers() {
  FakeKdc k;
  k.realm = "R.TEST";
  const Bytes err = k.error(24, "R.TEST", FakeKdc::ntstatus_edata(0xC000006A));
  KrbError e;
  CHECK(parse_krb_error(view(err), &e) && e.error_code == 24 && e.stime == 1700000000 && windows_status(e) == 0xC000006A && message_type(view(err)) == 30);
  for (size_t cut = 0; cut < err.size(); ++cut) CHECK(!parse_krb_error(ConstByteView(err.data(), cut), &e));
  for (size_t bit = 0; bit < err.size() * 8; ++bit) {
    Bytes b = err;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    if (parse_krb_error(view(b), &e)) (void)windows_status(e);
  }
  // METHOD-DATA and ETYPE-INFO2.
  const Bytes info = seq({seq({ctx(0, der_int(18)), ctx(1, der_str("R.TESTuser")), ctx(2, der_oct({0, 0, 0x10, 0}))}), seq({ctx(0, der_int(23))})});
  const Bytes method = seq({seq({ctx(1, der_int(19)), ctx(2, der_oct(info))}), seq({ctx(1, der_int(2)), ctx(2, der_oct({}))})});
  PaData items[4];
  uint32_t count = 0;
  CHECK(parse_method_data(view(method), ArrayView<PaData>(items), &count) && count == 2 && items[0].type == 19 && items[1].type == 2);
  EtypeInfoEntry entries[4];
  CHECK(parse_etype_info(items[0].value, false, ArrayView<EtypeInfoEntry>(entries), &count) && count == 2 && entries[0].etype == 18 && entries[0].has_salt &&
        entries[0].salt == "R.TESTuser" && entries[0].s2kparams.size() == 4 && entries[1].etype == 23 && !entries[1].has_salt);
  for (size_t cut = 0; cut < method.size(); ++cut) CHECK(!parse_method_data(ConstByteView(method.data(), cut), ArrayView<PaData>(items), &count));
  for (size_t cut = 0; cut < info.size(); ++cut) CHECK(!parse_etype_info(ConstByteView(info.data(), cut), false, ArrayView<EtypeInfoEntry>(entries), &count));
  for (size_t bit = 0; bit < info.size() * 8; ++bit) {
    Bytes b = info;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_etype_info(view(b), false, ArrayView<EtypeInfoEntry>(entries), &count);
  }
  // A KDC-REP and its encrypted part.
  k.krbtgt = make_key(18, k.random);
  const Key session = make_key(18, k.random);
  const Bytes t = k.ticket({"krbtgt", "R.TEST"}, k.krbtgt, session, "R.TEST", "user");
  const Bytes rep = app(11, seq({ctx(0, der_int(5)), ctx(1, der_int(11)), ctx(3, der_str("R.TEST")), ctx(4, principal(1, {"user"})), ctx(5, t),
                                 ctx(6, encrypted(18, {1, 2, 3}))}));
  KdcReply kr;
  CHECK(parse_kdc_rep(view(rep), &kr) && kr.crealm == "R.TEST" && kr.cname.count == 1 && kr.enc_part.etype == 18 && kr.ticket.size() == t.size());
  for (size_t cut = 0; cut < rep.size(); ++cut) CHECK(!parse_kdc_rep(ConstByteView(rep.data(), cut), &kr));
  for (size_t bit = 0; bit < rep.size() * 8; bit += 3) {
    Bytes b = rep;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_kdc_rep(view(b), &kr);
  }
  const Bytes part = k.enc_rep_part(25, session, 12345, {"krbtgt", "R.TEST"}, "R.TEST");
  EncKdcRepPart ep;
  CHECK(parse_enc_kdc_rep_part(view(part), &ep) && ep.nonce == 12345 && ep.srealm == "R.TEST" && ep.endtime == 1700036000 && ep.key_type == 18);
  for (size_t cut = 0; cut < part.size(); ++cut) CHECK(!parse_enc_kdc_rep_part(ConstByteView(part.data(), cut), &ep));
  for (size_t bit = 0; bit < part.size() * 8; bit += 3) {
    Bytes b = part;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_enc_kdc_rep_part(view(b), &ep);
  }
  Ticket tk;
  CHECK(parse_ticket(view(t), &tk));
  for (size_t cut = 0; cut < t.size(); ++cut) CHECK(!parse_ticket(ConstByteView(t.data(), cut), &tk));
  // An AP-REP and its encrypted part.
  const Bytes aprep = app(15, seq({ctx(0, der_int(5)), ctx(1, der_int(15)), ctx(2, encrypted(18, {9, 9, 9}))}));
  EncryptedData ed;
  CHECK(parse_ap_rep(view(aprep), &ed) && ed.etype == 18 && ed.cipher.size() == 3);
  for (size_t cut = 0; cut < aprep.size(); ++cut) CHECK(!parse_ap_rep(ConstByteView(aprep.data(), cut), &ed));
  const Bytes arp = app(27, seq({ctx(0, der_time(1700000000)), ctx(1, der_int(5)), ctx(2, key_der(session)), ctx(3, der_int(77))}));
  EncApRepPart ap;
  CHECK(parse_enc_ap_rep_part(view(arp), &ap) && ap.ctime == 1700000000 && ap.cusec == 5 && ap.has_subkey && ap.has_seq && ap.seq == 77);
  for (size_t cut = 0; cut < arp.size(); ++cut) CHECK(!parse_enc_ap_rep_part(ConstByteView(arp.data(), cut), &ap));
  for (size_t bit = 0; bit < arp.size() * 8; ++bit) {
    Bytes b = arp;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_enc_ap_rep_part(view(b), &ap);
  }
  // The TCP length.
  CHECK(tcp_message_size(view(Bytes{0, 0})) == 0 && tcp_message_size(view(Bytes{0, 0, 1, 0})) == 260 && tcp_message_size(view(Bytes{0x80, 0, 0, 1})) == ~uint64_t{0});
  CHECK(tcp_message_size(view(Bytes{0, 0x20, 0, 0})) == ~uint64_t{0});
}

// --- GSS-API (RFC 4121, RFC 4757) and SPNEGO (RFC 4178) ---

// A context between the initiator and the test's acceptor for a ticket whose session key is of `etype`.
struct GssRun {
  MallocAllocator a;
  ScriptRandom random;
  FakeKdc kdc;
  Credential cred;
  TestAcceptor acceptor;
  GssKerberosInitiator initiator;
  Bytes ap_rep;
  GssRun(int32_t etype, bool subkey, uint16_t ec = 0, bool windows = false) : cred(a), initiator(a, random) {
    kdc.realm = "CORP.EXAMPLE.COM";
    acceptor.service_key = make_key(18, kdc.random);
    const Key session = make_key(etype, kdc.random);
    (void)cred.ticket.append(view(kdc.ticket({"TERMSRV", "rdp.corp.example.com"}, acceptor.service_key, session, "CORP.EXAMPLE.COM", "alice")));
    cred.session_key = session;
    (void)cred.client_realm.assign("CORP.EXAMPLE.COM");
    cred.client_name_type = 1;
    (void)cred.client_name.assign("alice");
    acceptor.send_subkey = subkey;
    acceptor.ec = ec;
    acceptor.windows_rotation = windows;
  }
  bool establish() {
    ByteBuffer token(a);
    if (!initiator.init(cred, 1700000000, gss_flag::kMutual | gss_flag::kSequence | gss_flag::kConfidentiality | gss_flag::kIntegrity | gss_flag::kDelegation, &token))
      return false;
    if (!acceptor.accept(bytes(token), &ap_rep)) {
      printf("  acceptor: %s\n", acceptor.why.c_str());
      return false;
    }
    return initiator.step(view(ap_rep)) == GssStatus::Complete;
  }
};

static void test_gss() {
  struct Case {
    int32_t etype;
    bool subkey;
    uint16_t ec;
    bool windows;
  } cases[] = {{18, true, 0, false}, {18, true, 16, true}, {18, false, 0, false}, {17, true, 16, false}, {20, true, 0, false}, {19, true, 16, true},
               {23, true, 0, false}, {23, false, 0, false}};
  for (const Case& c : cases) {
    GssRun g(c.etype, c.subkey, c.ec, c.windows);
    CHECK(g.establish());
    // The AP-REQ: mutual-required; the checksum's flags as asked, without delegation.
    CHECK(g.acceptor.ap_options == 0x20000000 && g.acceptor.checksum_flags == 58 && g.acceptor.client == "alice");
    CHECK(g.initiator.complete() && g.initiator.security().active());
    for (int round = 0; round < 3; ++round) {
      // Initiator to acceptor, sealed.
      const Bytes msg = {uint8_t(round), 'p', 'u', 'b', 'k', 'e', 'y', 0, 1, 2, 3};
      ByteBuffer w(g.a);
      CHECK(g.initiator.security().wrap(g.a, g.random, view(msg), true, &w));
      Bytes got;
      CHECK(g.acceptor.unwrap(bytes(w), &got) && got == msg);
      if (!g.acceptor.why.empty()) printf("  acceptor (etype %d): %s\n", c.etype, g.acceptor.why.c_str());
      // Acceptor to initiator.
      const Bytes back = g.acceptor.wrap(cat({msg, Bytes(40, 'x')}));
      ByteBuffer opened(g.a);
      bool conf = false;
      CHECK(g.initiator.security().unwrap(g.a, view(back), &opened, &conf) && conf && bytes(opened) == cat({msg, Bytes(40, 'x')}));
      // MICs both ways.
      ByteBuffer m(g.a);
      CHECK(g.initiator.security().get_mic(g.a, view(msg), &m) && g.acceptor.verify_mic(msg, bytes(m)));
      const Bytes am = g.acceptor.mic(msg);
      CHECK(g.initiator.security().verify_mic(g.a, view(msg), view(am)));
    }
    // A replayed token, one damaged anywhere and one cut short are refused.
    const Bytes msg = {'x', 'y'};
    const Bytes t = g.acceptor.wrap(msg);
    ByteBuffer o(g.a);
    CHECK(g.initiator.security().unwrap(g.a, view(t), &o));
    o.clear();
    CHECK(!g.initiator.security().unwrap(g.a, view(t), &o));
    const Bytes t2 = g.acceptor.wrap(msg);
    for (size_t bit = 0; bit < t2.size() * 8; bit += 5) {
      // (not RRC: RFC 4121 leaves it out of the checksum, and a changed one may name a rotation that also opens the token)
      if (!g.acceptor.rc4 && bit / 8 >= 6 && bit / 8 < 8) continue;
      Bytes b = t2;
      b[bit / 8] ^= uint8_t(1 << (bit % 8));
      o.clear();
      CHECK(!g.initiator.security().unwrap(g.a, view(b), &o));
    }
    for (size_t cut = 0; cut < t2.size(); ++cut) {
      o.clear();
      CHECK(!g.initiator.security().unwrap(g.a, ConstByteView(t2.data(), cut), &o));
    }
    o.clear();
    CHECK(g.initiator.security().unwrap(g.a, view(t2), &o) && bytes(o) == msg);
    const Bytes mic = g.acceptor.mic(msg);
    for (size_t bit = 0; bit < mic.size() * 8; bit += 3) {
      Bytes b = mic;
      b[bit / 8] ^= uint8_t(1 << (bit % 8));
      CHECK(!g.initiator.security().verify_mic(g.a, view(msg), view(b)));
    }
    CHECK(g.initiator.security().verify_mic(g.a, view(msg), view(mic)));
  }
  {   // The AP-REP cut short or damaged is refused (the context stays incomplete), then the real one completes it.
    GssRun g(18, true);
    ByteBuffer token(g.a);
    CHECK(g.initiator.init(g.cred, 1700000000, gss_flag::kMutual | gss_flag::kIntegrity, &token) && g.acceptor.accept(bytes(token), &g.ap_rep));
    for (size_t cut = 0; cut < g.ap_rep.size(); ++cut) CHECK(g.initiator.step(ConstByteView(g.ap_rep.data(), cut)) == GssStatus::Failed);
    for (size_t bit = 0; bit < g.ap_rep.size() * 8; bit += 3) {
      Bytes b = g.ap_rep;
      b[bit / 8] ^= uint8_t(1 << (bit % 8));
      if (bit == 8 * 8 + 2) continue;   // (that one turns the Kerberos OID into Microsoft's, which is as good)
      CHECK(g.initiator.step(view(b)) == GssStatus::Failed);
    }
    CHECK(!g.initiator.complete() && g.initiator.step(view(g.ap_rep)) == GssStatus::Complete);
    CHECK(g.acceptor.checksum_flags == 34);
  }
  {   // A KRB-ERROR answer: Failed with its code.
    GssRun g(18, true);
    g.acceptor.error_code = 37;
    ByteBuffer token(g.a);
    CHECK(g.initiator.init(g.cred, 1700000000, gss_flag::kMutual, &token) && g.acceptor.accept(bytes(token), &g.ap_rep));
    CHECK(g.initiator.step(view(g.ap_rep)) == GssStatus::Failed && g.initiator.error_code() == 37);
  }
  {   // The framing.
    MallocAllocator a;
    ByteBuffer f(a);
    const Bytes inner = {1, 2, 3};
    CHECK(gss_frame(ConstByteView(kOidKrb5), view(inner), &f));
    CHECK(hexs(f.view()) == "600e06092a864886f712010202010203");
    ConstByteView oid, in;
    CHECK(gss_unframe(f.view(), &oid, &in) && oid.equals(ConstByteView(kOidKrb5)) && bytes(in) == inner);
    const Bytes whole = bytes(f);
    for (size_t cut = 0; cut < whole.size(); ++cut) CHECK(!gss_unframe(ConstByteView(whole.data(), cut), &oid, &in));
  }
}

static void test_spnego() {
  MallocAllocator a;
  ByteBuffer token(a), list(a);
  const ConstByteView mechs[3] = {ConstByteView(kOidMsKrb5), ConstByteView(kOidKrb5), ConstByteView(kOidNtlm)};
  const Bytes mech_token = {0xAA, 0xBB};
  CHECK(encode_neg_token_init(ArrayView<const ConstByteView>(mechs), view(mech_token), &token, &list));
  // 60 { SPNEGO OID, a0 { 30 { a0 { MechTypeList }, a2 { 04 mechToken } } } }; the list is what the mechListMIC covers.
  const std::string oids = "06092a864882f71201020206092a864886f712010202060a2b06010401823702020a";
  CHECK(hexs(list.view()) == "3022" + oids);
  CHECK(hexs(token.view()) == "6038" "06062b0601050502" "a02e" "302c" "a024" "3022" + oids + "a204" "0402aabb");
  // NegTokenResp: a1 { 30 { a0 ENUMERATED, a1 OID, a2 OCTET STRING, a3 OCTET STRING } }.
  ByteBuffer resp(a);
  const Bytes rt = {1, 2, 3}, mic = {4, 5};
  CHECK(encode_neg_token_resp(0, ConstByteView(kOidKrb5), view(rt), view(mic), &resp));
  CHECK(hexs(resp.view()) == "a121301fa0030a0100a10b06092a864886f712010202a2050403010203a30404020405");
  NegTokenResp r;
  CHECK(parse_neg_token_resp(resp.view(), &r) && r.has_state && r.state == 0 && r.supported_mech.equals(ConstByteView(kOidKrb5)) && bytes(r.response_token) == rt &&
        bytes(r.mic) == mic);
  const Bytes whole = bytes(resp);
  for (size_t cut = 0; cut < whole.size(); ++cut) CHECK(!parse_neg_token_resp(ConstByteView(whole.data(), cut), &r));
  for (size_t bit = 0; bit < whole.size() * 8; ++bit) {
    Bytes b = whole;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_neg_token_resp(view(b), &r);
  }
  // Only a state (accept-incomplete... request-mic), or only a token; a state out of range is refused.
  ByteBuffer only(a);
  CHECK(encode_neg_token_resp(3, {}, {}, {}, &only) && parse_neg_token_resp(only.view(), &r) && r.state == 3 && r.supported_mech.empty() && r.response_token.empty());
  only.clear();
  CHECK(encode_neg_token_resp(-1, {}, view(rt), {}, &only) && parse_neg_token_resp(only.view(), &r) && !r.has_state && bytes(r.response_token) == rt);
  CHECK(!parse_neg_token_resp(view(unhex("a1073005a0030a0104")), &r));
}

// --- PRF and KRB-FX-CF2 (RFC 3961, RFC 6113 5.1), against MIT krb5's krb5_c_prf and krb5_c_fx_cf2_simple ------------------------------------
// (keys 01 02 03 ... and a0 a1 a2 ..., the PRF of "test", KRB-FX-CF2 with the peppers "a" and "b": computed with MIT krb5 1.21's libk5crypto)

static void test_prf_cf2() {
  struct V { int32_t etype; const char* prf; const char* cf2; } vs[] = {
      {17, "400d20b2feaaf2d8014d1bbcf418d769", "3ee9eb5b92499c35cfc442d7e212468a"},
      {18, "e7c2c4f5abe1c901363ebbb30485a8f8", "9883c5ba81368c5d86639bd604618fa4294e9ca3dcf3dffacf04b80ebfb9e210"},
      {19, "d7c1d24a28587e11db5dbd7dc565e575813d863f6f7e9ff7b1847aef7a772f75", "05a89919ff3bf498c2d2e7c143bc93f6"},
      {20, "90ce6d6b880d80df287128f6937812328f29186ca6456dae3d0868b90c91340c848de6907dda16ae70ac2507e90d4c17",
       "21358072942c039b5fdec9c0e85c477c1c7ae985eb82c451f5aa4d4f1e8262ba"},
      {23, "17175fef4386b3d35ef0e7c57672c6ee1e4450c1", "14f08457683343b6cfb43f167613c6d1"},
  };
  for (const V& v : vs) {
    uint8_t k1[32], k2[32];
    for (int i = 0; i < 32; ++i) {
      k1[i] = uint8_t(i + 1);
      k2[i] = uint8_t(0xA0 + i);
    }
    Key a, b, c;
    CHECK(a.set(v.etype, ConstByteView(k1).first(key_size(v.etype))) && b.set(v.etype, ConstByteView(k2).first(key_size(v.etype))));
    uint8_t out[48];
    CHECK(prf(a, StringView("test").bytes(), out) && hexs(ConstByteView(out).first(prf_size(v.etype))) == v.prf);
    CHECK(fx_cf2(a, b, "a", "b", &c) && c.etype == v.etype && hexs(c.view()) == v.cf2);
    if (hexs(c.view()) != v.cf2) printf("  cf2 %d: %s\n", v.etype, hexs(c.view()).c_str());
  }
  // PRF+ is the PRF of 1 | input, 2 | input, ...
  Key k;
  CHECK(k.set(18, view(unhex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"))));
  uint8_t plus[40], one[48], two[48];
  CHECK(prf_plus(k, StringView("x").bytes(), ByteView(plus)) && prf(k, view(Bytes{1, 'x'}), one) && prf(k, view(Bytes{2, 'x'}), two));
  CHECK(memcmp(plus, one, 16) == 0 && memcmp(plus + 16, two, 16) == 0);
  Key none;
  CHECK(!prf(none, {}, one) && !fx_cf2(none, k, "a", "b", &none));
}

// --- The FAST and kpasswd messages on their own ----------------------------------------------------------------------------------------------

static void test_fast_kpasswd_parsers() {
  MallocAllocator a;
  ScriptRandom random;
  const Key armor = make_key(18, random), sk = make_key(17, random);
  // KrbFastResponse with every field, and the PA-FX-FAST-REPLY around it.
  const Bytes fin = seq({ctx(0, der_time(1700000000)), ctx(1, der_int(7)), ctx(2, der_str("R.TEST")), ctx(3, principal(1, {"user"})),
                         ctx(4, checksum_der(16, Bytes(12, 0xAB)))});
  const Bytes response = seq({ctx(0, pa_list({pa_item(133, {'c'}), pa_item(138, {1, 2})})), ctx(1, key_der(sk)), ctx(2, fin), ctx(3, der_int(4000000000))});
  FastResponse fr;
  CHECK(parse_fast_response(view(response), &fr) && fr.padata_count == 2 && fr.find(133) && fr.find(138)->value.size() == 2 && fr.has_strengthen_key &&
        fr.strengthen_type == 17 && fr.has_finished && fr.finished.usec == 7 && fr.finished.crealm == "R.TEST" && fr.finished.cname.count == 1 &&
        fr.finished.checksum_type == 16 && fr.finished.checksum.size() == 12 && fr.nonce == 4000000000u);
  for (size_t cut = 0; cut < response.size(); ++cut) CHECK(!parse_fast_response(ConstByteView(response.data(), cut), &fr));
  for (size_t bit = 0; bit < response.size() * 8; ++bit) {
    Bytes b = response;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    if (parse_fast_response(view(b), &fr)) CHECK(fr.padata_count <= FastResponse::kMaxPadata);
  }
  const Bytes minimal = seq({ctx(0, pa_list({})), ctx(3, der_int(5))});
  CHECK(parse_fast_response(view(minimal), &fr) && fr.padata_count == 0 && !fr.has_strengthen_key && !fr.has_finished && fr.nonce == 5);
  const Bytes reply = ctx(0, seq({ctx(0, encrypted(18, {9, 8, 7}))}));
  EncryptedData ed;
  CHECK(parse_fx_fast_reply(view(reply), &ed) && ed.etype == 18 && ed.cipher.size() == 3);
  for (size_t cut = 0; cut < reply.size(); ++cut) CHECK(!parse_fx_fast_reply(ConstByteView(reply.data(), cut), &ed));
  for (size_t bit = 0; bit < reply.size() * 8; ++bit) {
    Bytes b = reply;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_fx_fast_reply(view(b), &ed);
  }
  const Bytes enc = encrypted(23, {1});
  CHECK(parse_encrypted_data(view(enc), &ed) && ed.etype == 23);
  for (size_t cut = 0; cut < enc.size(); ++cut) CHECK(!parse_encrypted_data(ConstByteView(enc.data(), cut), &ed));
  const Bytes ts = seq({ctx(0, der_time(1700000000)), ctx(1, der_int(99))});
  uint64_t t;
  uint32_t us;
  CHECK(parse_pa_enc_ts(view(ts), &t, &us) && t == 1700000000 && us == 99);
  for (size_t cut = 0; cut < ts.size(); ++cut) CHECK(!parse_pa_enc_ts(ConstByteView(ts.data(), cut), &t, &us));
  // The encoders: KrbFastReq, PA-FX-FAST-REQUEST with and without armor, PA-PAC-OPTIONS, as the test KDC reads them.
  ByteBuffer out(a);
  const Bytes empty_seq{0x30, 0};
  const PaData pa[1] = {PaData{128, view(empty_seq)}};
  CHECK(encode_fast_req(0, ArrayView<const PaData>(pa), view(seq({})), &out));
  Node n;
  CHECK(parse(bytes(out), &n) && n.get(0) && n.get(0)->bits32() == 0 && n.get(1) && n.get(1)->sub.size() == 1 && n.get(2) && n.get(2)->tag == 0x30);
  out.clear();
  EncryptedData fe;
  fe.etype = 18;
  const Bytes cipher{1, 2, 3};
  fe.cipher = view(cipher);
  CHECK(encode_fx_fast_request({}, 16, view(Bytes(12, 1)), fe, &out) && parse(bytes(out), &n) && n.tag == 0xA0 && !n.sub[0].get(0) && n.sub[0].get(1) && n.sub[0].get(2));
  out.clear();
  CHECK(encode_pac_options(0x80000000u, &out) && parse(bytes(out), &n) && n.get(0)->bits32() == 0x80000000u);
  (void)armor;

  // kpasswd: the reply's framing, KRB-PRIV, EncKrbPrivPart, the result and Active Directory's policy (as MIT's krb5_chpw_message reads it).
  const Bytes priv = app(21, seq({ctx(0, der_int(5)), ctx(1, der_int(21)), ctx(3, encrypted(18, {5, 5}))}));
  const Bytes ap_rep = app(15, seq({ctx(0, der_int(5)), ctx(1, der_int(15)), ctx(2, encrypted(18, {6}))}));
  const Bytes message = cat({FakeKpasswd::be16(uint32_t(6 + ap_rep.size() + priv.size())), FakeKpasswd::be16(1), FakeKpasswd::be16(uint32_t(ap_rep.size())), ap_rep, priv});
  KpasswdReply kr;
  CHECK(parse_kpasswd_reply(view(message), &kr) && kr.version == 1 && kr.ap_rep.size() == ap_rep.size() && kr.body.size() == priv.size());
  for (size_t cut = 0; cut < message.size(); ++cut) CHECK(!parse_kpasswd_reply(ConstByteView(message.data(), cut), &kr));
  CHECK(parse_krb_priv(view(priv), &ed) && ed.etype == 18 && ed.cipher.size() == 2);
  for (size_t cut = 0; cut < priv.size(); ++cut) CHECK(!parse_krb_priv(ConstByteView(priv.data(), cut), &ed));
  for (size_t bit = 0; bit < priv.size() * 8; ++bit) {
    Bytes b = priv;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_krb_priv(view(b), &ed);
  }
  const Bytes part = app(28, seq({ctx(0, der_oct({0, 4, 'x'})), ctx(1, der_time(1700000000)), ctx(2, der_int(3)), ctx(3, der_int(77)),
                                  ctx(4, seq({ctx(0, der_int(2)), ctx(1, der_oct({10, 0, 0, 1}))}))}));
  EncKrbPrivPart pp;
  CHECK(parse_enc_krb_priv_part(view(part), &pp) && pp.user_data.size() == 3 && pp.has_timestamp && pp.usec == 3 && pp.has_seq && pp.seq == 77);
  for (size_t cut = 0; cut < part.size(); ++cut) CHECK(!parse_enc_krb_priv_part(ConstByteView(part.data(), cut), &pp));
  for (size_t bit = 0; bit < part.size() * 8; ++bit) {
    Bytes b = part;
    b[bit / 8] ^= uint8_t(1 << (bit % 8));
    (void)parse_enc_krb_priv_part(view(b), &pp);
  }
  // The encoders round-trip through the parsers.
  ByteBuffer enc_part(a);
  PrivFields f;
  const Bytes user_data{'p', 'w'};
  f.user_data = view(user_data);
  f.timestamp = 1700000000;
  f.has_seq = true;
  f.seq = 5;
  CHECK(encode_enc_krb_priv_part(f, &enc_part) && parse_enc_krb_priv_part(enc_part.view(), &pp) && pp.seq == 5 && bytes(pp.user_data) == user_data);
  // The policy: min length 8, history 24, complexity, a day's minimum age; MIT's text for the same blob is "The password must include
  // numbers or symbols. ... at least 8 characters. ... different from the previous 24 passwords. The password can only be changed once a day."
  const Bytes policy = FakeKpasswd::policy_blob(8, 24, 1, 0, 864000000000ull);
  CHECK(policy == unhex("0000 00000008 00000018 00000001 0000000000000000 000000c92a69c000"));
  KpasswdResult result;
  CHECK(parse_kpasswd_result(view(cat({{0, 4}, policy})), &result) && result.code == 4 && result.has_policy && result.policy.min_length == 8 &&
        result.policy.history == 24 && result.policy.properties == 1 && result.policy.min_age == 864000000000ull);
  String words(a);
  CHECK(describe_kpasswd_result(result, &words));
  const std::string w(words.view().data(), words.size());
  CHECK(w.find("did not accept") != std::string::npos && w.find("at least 8 characters") != std::string::npos && w.find("last 24 passwords") != std::string::npos &&
        w.find("Mix three") != std::string::npos && w.find("once a day") != std::string::npos);
  for (size_t cut = 0; cut + 2 < policy.size(); ++cut) {
    KpasswdResult r2;
    CHECK(parse_kpasswd_result(view(cat({{0, 4}, Bytes(policy.begin(), policy.begin() + long(cut))})), &r2) && !r2.has_policy);
  }
  CHECK(!parse_kpasswd_result(view(Bytes{0}), &result));
  for (uint16_t code = 0; code < 9; ++code) {
    words.clear();
    const Bytes text{'b', 'e', 'c', 'a', 'u', 's', 'e'};
    CHECK(parse_kpasswd_result(view(cat({FakeKpasswd::be16(code), text})), &result) && describe_kpasswd_result(result, &words) && words.size() > 10);
    const std::string s(words.view().data(), words.size());
    CHECK((code == 0) == (s.find("because") == std::string::npos));
  }
  words.clear();
  CHECK(parse_kpasswd_result(view(Bytes{0, 2, 1, 2}), &result) && describe_kpasswd_result(result, &words) && std::string(words.view().data(), words.size()).find("says") == std::string::npos);
}

// --- FAST: the client against the KDC's armor ---------------------------------------------------------------------------------------------

static void test_fast_client() {
  g_clock = 1700000000;
  const char* host = "rdp.corp.example.com";
  const char* termsrv = "TERMSRV/rdp.corp.example.com";
  {   // A KDC that offers FAST but does not need it, and no armor: PA-ENC-TIMESTAMP as before; the TGT's TGS requests are armored by it.
    TestDomain d;
    d.kdc.fast = true;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok && ticket_is_for(r.out, d.termsrv, "alice"));
    CHECK(d.kdc.fast_as == 0 && d.kdc.fast_tgs == 1 && d.kdc.saw_pac_options);
    const Credential* tgt = r.cache.find_tgt("CORP\\alice|", 1700000000);
    CHECK(tgt && tgt->fast);
  }
  {   // FAST required and no ticket to armor with: ArmorRequired (no machine TGT, no PKINIT).
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    ClientRun r(d);
    MachineArmor none(d.kdc, 18);
    none.have = false;
    r.armor = &none;
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::ArmorRequired && none.calls == 1 && d.kdc.fast_as == 0);
  }
  for (const char* user : {"CORP\\alice", "carol@corp.example.com", "CORP\\dave", "CORP\\erin"}) {
    // FAST required, the machine's TGT as armor: encrypted challenge both ways, the cookie, claims asked for, the reply key strengthened.
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    MachineArmor machine(d.kdc, std::string(user) == "CORP\\dave" ? 23 : 17);
    ClientRun r(d);
    r.armor = &machine;
    const char* password = std::string(user) == "CORP\\alice" ? "S3cret!" : std::string(user) == "CORP\\dave" ? "rc4 password" : std::string(user) == "CORP\\erin" ? "sha2 password" : "pässwörd";
    const KrbStatus s = r.get(user, "", password, host, termsrv);
    if (s != KrbStatus::Ok) printf("  FAST %s: %s (error %d)\n", user, krb_status_name(s), r.error);
    CHECK(s == KrbStatus::Ok);
    CHECK(d.kdc.armor_client == "WS1$" && d.kdc.challenges == 1 && d.kdc.cookies_returned == 1 && d.kdc.fast_as == 2 && d.kdc.fast_tgs == 1);
    CHECK(d.kdc.saw_pac_options && d.kdc.saw_pac_request && d.kdc.as_requests == 3);
    CHECK(r.out.session_key.valid() && r.out.server == "TERMSRV/rdp.corp.example.com");
    // Wrong password inside the armor: the KDC's PREAUTH_FAILED comes in PA-FX-ERROR.
    ClientRun wrong(d);
    wrong.armor = &machine;
    CHECK(wrong.get(user, "", "nope", host, termsrv) == KrbStatus::WrongPassword && wrong.error == 24 && wrong.ntstatus == 0);
  }
  {   // PA-ENC-TIMESTAMP inside the armor (a KDC that does not offer encrypted challenge), no cookie, no strengthening.
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    d.kdc.fast_challenge = d.kdc.send_cookie = d.kdc.strengthen = false;
    MachineArmor machine(d.kdc, 18);
    ClientRun r(d);
    r.armor = &machine;
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok && d.kdc.challenges == 0 && d.kdc.preauth_accepted == 1 && d.kdc.fast_as == 2);
  }
  {   // The armor from the cache: bob signed in before FAST was required; alice's request is armored with bob's TGT.
    TestDomain d;
    d.kdc.fast = true;
    FakeKdc::User bob;
    bob.name = "bob";
    bob.password = "B0b!";
    d.kdc.users["bob"] = bob;
    ClientRun r(d);
    CHECK(r.get("CORP\\bob", "", "B0b!", host, termsrv) == KrbStatus::Ok);
    d.kdc.require_fast = true;
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok && d.kdc.armor_client == "bob" && d.kdc.challenges == 1);
  }
  {   // An expired password inside the armor; the account's NTSTATUS-less errors; a KDC that answers unarmored requests with KDC_ERR_POLICY.
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    MachineArmor machine(d.kdc, 18);
    d.kdc.users["alice"].error = 23;
    ClientRun r(d);
    r.armor = &machine;
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::PasswordExpired && r.error == 23);
    d.kdc.users["alice"].error = 0;
    d.kdc.policy_unarmored = true;
    ClientRun p(d);
    p.armor = &machine;
    CHECK(p.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok && d.kdc.challenges == 2);
    ClientRun q(d);
    MachineArmor none(d.kdc, 18);
    none.have = false;
    q.armor = &none;
    CHECK(q.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::AccountRestricted && q.error == 12);
  }
  {   // The cookie expired once (KDC_ERR_PREAUTH_EXPIRED): the conversation starts again.
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    d.kdc.expire_cookie = 1;
    MachineArmor machine(d.kdc, 18);
    ClientRun r(d);
    r.armor = &machine;
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok && d.kdc.challenges == 1 && d.kdc.cookies_returned == 2);
  }
  for (int damage = 1; damage <= 7; ++damage) {
    // A wrong finished checksum, nonce, KDC challenge (missing, wrong, an hour off), no strengthen key, errors outside the armor: never Ok.
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    d.kdc.fast_damage = damage;
    MachineArmor machine(d.kdc, 18);
    ClientRun r(d);
    r.armor = &machine;
    const KrbStatus s = r.get("CORP\\alice", "", "S3cret!", host, termsrv);
    if (s == KrbStatus::Ok) printf("  FAST damage %d accepted\n", damage);
    CHECK(s != KrbStatus::Ok);
  }
  {   // A damaged TGS armor (no strengthen key in the TGS-REP) is refused too.
    TestDomain d;
    d.kdc.fast = true;
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, "krbtgt/CORP.EXAMPLE.COM") != KrbStatus::Malformed);
    d.kdc.fast_damage = 5;
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Malformed);
  }
  // Every armored reply cut short and with bits flipped.
  for (int which = 0; which < 5; ++which) {   // unarmored PREAUTH_REQUIRED, armored PREAUTH_REQUIRED, the AS-REP, the TGS-REP
    size_t size = 0;
    auto setup = [](TestDomain& d) {
      d.kdc.fast = d.kdc.require_fast = true;
    };
    {
      TestDomain d;
      setup(d);
      MachineArmor machine(d.kdc, 18);
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == which) size = b.size();
      };
      ClientRun r(d);
      r.armor = &machine;
      CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok);
    }
    if (size == 0) continue;
    for (size_t cut = 0; cut < size; cut += cut < 48 ? 3 : 41) {
      TestDomain d;
      setup(d);
      MachineArmor machine(d.kdc, 18);
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == which) b.resize(cut);
      };
      ClientRun r(d);
      r.armor = &machine;
      CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) != KrbStatus::Ok);
    }
    for (size_t bit = 0; bit < size * 8; bit += 53) {
      TestDomain d;
      setup(d);
      MachineArmor machine(d.kdc, 18);
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == which && bit / 8 < b.size()) b[bit / 8] ^= uint8_t(1 << (bit % 8));
      };
      ClientRun r(d);
      r.armor = &machine;
      if (r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::Ok) CHECK(r.out.ticket.size() > 0 && r.out.session_key.valid());
    }
  }
}

// --- Changing a password (kpasswd) ---------------------------------------------------------------------------------------------------------

static void test_kpasswd_client() {
  g_clock = 1700000000;
  const char* host = "rdp.corp.example.com";
  const char* termsrv = "TERMSRV/rdp.corp.example.com";
  {   // An expired password: KDC_ERR_KEY_EXPIRED; the change (version 1, over TCP from 10.0.0.9); then the new password signs in.
    TestDomain d;
    d.kdc.users["alice"].error = 23;
    d.kpasswd.want_type = 2;
    d.kpasswd.want_address = {10, 0, 0, 9};
    ClientRun r(d);
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::PasswordExpired);
    const KrbStatus s = r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd");
    if (s != KrbStatus::Ok) printf("  change: %s, server: %s\n", krb_status_name(s), d.kpasswd.why.c_str());
    CHECK(s == KrbStatus::Ok && r.outcome.answered && r.outcome.code == 0 && r.outcome.version == 1 && d.kpasswd.last_version == 1);
    CHECK(d.kpasswd.last_user == "alice" && d.kpasswd.last_password == "N3w-Passw0rd" && d.kdc.users["alice"].password == "N3w-Passw0rd");
    CHECK(d.transport.logged("srv _kpasswd._tcp.corp.example.com") && d.transport.logged("tcp dc1.corp.example.com:464"));
    CHECK(r.message() == "The password was changed.");
    CHECK(r.get("CORP\\alice", "", "S3cret!", host, termsrv) == KrbStatus::WrongPassword);
    CHECK(r.get("CORP\\alice", "", "N3w-Passw0rd", host, termsrv) == KrbStatus::Ok && ticket_is_for(r.out, d.termsrv, "alice"));
    // The wrong old password: the AS exchange for kadmin/changepw refuses it.
    CHECK(r.change("CORP\\alice", "", "S3cret!", "Other-0ne") == KrbStatus::WrongPassword && d.kpasswd.requests == 1);
  }
  {   // A server that knows only RFC 3244's version: BAD_VERSION to version 1, then 0xFF80 (ChangePasswdData).
    TestDomain d;
    d.kpasswd.accept_v1 = false;
    ClientRun r(d);
    CHECK(r.change("CORP\\dave", "", "rc4 password", "Rc4-N3w!") == KrbStatus::Ok && r.outcome.version == 0xFF80 && d.kpasswd.requests == 2);
    CHECK(d.kdc.users["dave"].password == "Rc4-N3w!");
    // And one that knows neither.
    d.kpasswd.accept_v2 = false;
    CHECK(r.change("CORP\\dave", "", "Rc4-N3w!", "x") == KrbStatus::PasswordRejected && r.outcome.code == 6);
    CHECK(r.message().find("does not support") != std::string::npos);
  }
  {   // The domain's policy refuses: too short, not complex, used before (history); the policy in plain words. Then a good one.
    TestDomain d;
    d.kpasswd.min_length = 8;
    d.kpasswd.complex = true;
    d.kpasswd.history = 24;
    d.kpasswd.min_age = 864000000000ull;
    ClientRun r(d);
    for (const char* bad : {"Sh0rt!", "alllowercaseletters", "S3cret!"}) {
      CHECK(r.change("CORP\\alice", "", "S3cret!", bad) == KrbStatus::PasswordRejected && r.outcome.code == 4 && r.outcome.has_policy);
      CHECK(r.outcome.policy.min_length == 8 && r.outcome.policy.history == 24 && (r.outcome.policy.properties & 1));
      CHECK(r.message().find("at least 8 characters") != std::string::npos && r.message().find("once a day") != std::string::npos);
    }
    CHECK(r.change("CORP\\alice", "", "S3cret!", "G00d-Enough") == KrbStatus::Ok && d.kdc.users["alice"].password == "G00d-Enough");
    // A policy refusal as text (not Active Directory's blob).
    d.kpasswd.ad_policy = false;
    CHECK(r.change("CORP\\alice", "", "G00d-Enough", "x") == KrbStatus::PasswordRejected && !r.outcome.has_policy && r.message().find("Policy") != std::string::npos);
  }
  for (int code : {1, 2, 3, 5, 7}) {   // Every other result code, with the server's words.
    TestDomain d;
    d.kpasswd.force_code = code;
    d.kpasswd.force_text = "server words";
    ClientRun r(d);
    CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") == KrbStatus::PasswordRejected && r.outcome.code == code);
    CHECK(r.message().find("server words") != std::string::npos);
  }
  {   // The answer as a KRB-ERROR with the result in its e-data; an AP-REP with a subkey (the KRB-PRIV sealed with it); a wrong AP-REP.
    TestDomain d;
    d.kpasswd.error_reply = true;
    d.kpasswd.force_code = 5;
    ClientRun r(d);
    CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") == KrbStatus::PasswordRejected && r.outcome.code == 5 && r.error == 60);
    d.kpasswd.error_reply = false;
    d.kpasswd.force_code = -1;
    d.kpasswd.reply_subkey = true;
    CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") == KrbStatus::Ok);
    d.kpasswd.skew_ap = 1;
    CHECK(r.change("CORP\\alice", "", "N3w-Passw0rd", "Th1rd-0ne") == KrbStatus::Malformed);
  }
  {   // UDP only: no TCP record; the address is not known, so the KRB-PRIV names the directional address (RFC 4120 8.1).
    TestDomain d;
    d.transport.srv.erase("_kpasswd._tcp.corp.example.com");
    d.transport.srv["_kpasswd._udp.corp.example.com"] = {{"kpw.corp.example.com", 464}};
    d.transport.kpasswds["kpw.corp.example.com:464"] = &d.kpasswd;
    d.kpasswd.want_type = 3;
    d.kpasswd.want_address = {0, 0, 0, 0};
    ClientRun r(d);
    CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") == KrbStatus::Ok && d.transport.logged("udp kpw.corp.example.com:464"));
    // No password service at all (no records, nothing at the domain's name).
    d.transport.srv.erase("_kpasswd._udp.corp.example.com");
    CHECK(r.change("CORP\\alice", "", "N3w-Passw0rd", "Th1rd-0ne") == KrbStatus::NoPasswordService);
    CHECK(d.transport.logged("tcp corp.example.com:464") && d.transport.logged("udp corp.example.com:464"));
  }
  {   // A domain that requires FAST: the kadmin/changepw ticket is asked for inside the machine's armor.
    TestDomain d;
    d.kdc.fast = d.kdc.require_fast = true;
    d.kdc.users["alice"].error = 23;
    MachineArmor machine(d.kdc, 18);
    ClientRun r(d);
    r.armor = &machine;
    CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") == KrbStatus::Ok && d.kdc.challenges == 1);
    CHECK(r.get("CORP\\alice", "", "N3w-Passw0rd", host, termsrv) == KrbStatus::Ok);
  }
  {   // The password service's replies cut short and with bits flipped: never taken as a success that was not.
    size_t size = 0;
    {
      TestDomain d;
      d.transport.mangle = [&](Bytes& b) { size = b.size(); };
      ClientRun r(d);
      CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") == KrbStatus::Ok);
    }
    CHECK(size > 0);
    for (size_t cut = 0; cut < size; cut += cut < 32 ? 1 : 7) {
      TestDomain d;
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == 2) b.resize(cut);   // (after the two AS replies)
      };
      ClientRun r(d);
      CHECK(r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd") != KrbStatus::Ok);
    }
    for (size_t bit = 0; bit < size * 8; bit += 5) {
      TestDomain d;
      int n = 0;
      d.transport.mangle = [&](Bytes& b) {
        if (n++ == 2 && bit / 8 < b.size()) b[bit / 8] ^= uint8_t(1 << (bit % 8));
      };
      ClientRun r(d);
      const KrbStatus s = r.change("CORP\\alice", "", "S3cret!", "N3w-Passw0rd");
      // (the password did change on the server; only a reply that still decrypts and says so may report it)
      if (s == KrbStatus::Ok) CHECK(r.outcome.code == 0);
    }
  }
}

void run_kdc_tests() {
  test_prf_cf2();
  test_fast_kpasswd_parsers();
  test_fast_client();
  test_kpasswd_client();
  test_client();
  test_client_damage();
  test_message_parsers();
  test_gss();
  test_spnego();
}

int main() {
  test_nfold();
  test_string_to_key();
  test_cts();
  test_rfc8009();
  test_aes_sha1_and_rc4();
  test_der();
  run_kdc_tests();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("kerberos tests passed\n");
  return 0;
}

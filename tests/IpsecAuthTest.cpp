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

// IKEv2 authentication with certificates (src/Network/Vpn/Ipsec/IpsecIdentity, src/Crypto/X509): private keys of every kind (RSA, P-256,
// P-384, P-521, Ed25519; PKCS #8 plain and encrypted, SEC 1), AUTH signatures for every method and hash (methods 1, 9, 10, 11 and RFC 7427's
// 14 with PKCS #1 v1.5, RSASSA-PSS, ECDSA and RFC 8420's Ed25519) made and checked, the method and hash sign_ikev2_auth picks for each set
// of hashes a peer can announce, signatures made by OpenSSL (tests/IpsecAuthVectors.inc, tests/data/make_ipsec_auth_vectors.py) wrapped as
// RFC 7427 AUTH data by hand, refusals (wrong keys, flipped bits, truncations, mismatched or malformed AlgorithmIdentifiers, PSS parameter
// mismatches), and X.509 parsing and chains with P-521 and Ed25519 keys and signatures (Ed448 refused), plus the TLS client's check of
// ecdsa_secp521r1_sha512 and ed25519 signatures.
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "Crypto/X509.hpp"
#include "Network/Tls/TlsCertificate.hpp"
#include "Network/Tls/TlsWire.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Utility/ByteBuffer.hpp"

namespace {
#include "IpsecAuthVectors.inc"
}

using namespace network::vpn::ipsec;
using Bytes = std::vector<uint8_t>;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

namespace {

struct HeapAllocator final : allocators::IAllocator {
  long live = 0;
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return std::malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      std::free(p);
    }
  }
};

// xorshift64*: different bytes every call (ECDSA nonces, PSS salts).
struct TestRandom final : crypto::IRandom {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state >> 12;
      state ^= state << 25;
      state ^= state >> 27;
      b = static_cast<uint8_t>((state * 0x2545F4914F6CDD1Dull) >> 56);
    }
    return true;
  }
};

HeapAllocator g_alloc;
TestRandom g_random;

ConstByteView cv(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
Bytes copy(ConstByteView v) { return Bytes(v.begin(), v.end()); }
Bytes hex(const char* h) {
  Bytes out;
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (size_t i = 0; h[i] && h[i + 1]; i += 2) out.push_back(static_cast<uint8_t>(nib(h[i]) * 16 + nib(h[i + 1])));
  return out;
}
Bytes cat(Bytes a, const Bytes& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}
Bytes octets() { return hex(kOctetsHex); }

Bytes openssl_signature(const char* name) {
  for (const OpensslSignature& s : kOpensslSignatures)
    if (std::strcmp(s.name, name) == 0) return hex(s.hex);
  std::fprintf(stderr, "no OpenSSL signature %s\n", name);
  std::abort();
}

// A certificate from PEM, kept with its DER (the parsed form points into it).
struct Cert {
  Bytes der;
  crypto::Certificate c;
  crypto::CertStatus status = crypto::CertStatus::Malformed;
  explicit Cert(const char* pem) {
    CertificateSet set(g_alloc);
    if (set.add_pem(StringView(pem)) == 1) der = copy(set.at(0));
    status = crypto::parse_certificate(cv(der), &c);
  }
  Cert(const Cert&) = delete;
};

// RFC 7427 AUTH data: the AlgorithmIdentifier's length, the AlgorithmIdentifier, the signature.
Bytes auth_data(const char* algorithm_hex, const Bytes& signature) {
  const Bytes algorithm = hex(algorithm_hex);
  Bytes out{static_cast<uint8_t>(algorithm.size())};
  return cat(cat(out, algorithm), signature);
}

bool verify(const Cert& leaf, uint8_t method, const Bytes& data, const Bytes& signed_octets, SignatureScheme* used = nullptr) {
  SignatureScheme s = SignatureScheme::None;
  const char* why = nullptr;
  const bool ok = verify_ikev2_auth(leaf.c, method, cv(data), cv(signed_octets), &s, &why);
  if (used) *used = s;
  if (!ok && !why) {
    std::fprintf(stderr, "verify_ikev2_auth failed without a reason\n");
    ++g_failures;
  }
  return ok;
}

// r | s (each `field` bytes) from a DER ECDSA-Sig-Value (what RFC 4754's methods carry).
Bytes raw_ecdsa(const Bytes& der, uint32_t field) {
  ConstByteView r, s;
  Bytes out(2 * field, 0);
  if (!crypto::parse_ecdsa_signature(cv(der), &r, &s)) return Bytes();
  while (r.size() > 1 && r[0] == 0) r = r.subview(1);   // (the zero that keeps a positive INTEGER's top bit clear)
  while (s.size() > 1 && s[0] == 0) s = s.subview(1);
  if (r.size() > field || s.size() > field) return Bytes();
  std::memcpy(out.data() + field - r.size(), r.data(), r.size());
  std::memcpy(out.data() + 2 * field - s.size(), s.data(), s.size());
  return out;
}

// RFC 7427 appendix A's AlgorithmIdentifiers (and RFC 8420's), written out by hand.
constexpr const char* kAlgRsaSha1 = "300d06092a864886f70d0101050500";
constexpr const char* kAlgRsaSha256 = "300d06092a864886f70d01010b0500";
constexpr const char* kAlgRsaSha384 = "300d06092a864886f70d01010c0500";
constexpr const char* kAlgRsaSha512 = "300d06092a864886f70d01010d0500";
constexpr const char* kAlgRsaSha256NoNull = "300b06092a864886f70d01010b";
constexpr const char* kAlgEcdsaSha1 = "300906072a8648ce3d0401";
constexpr const char* kAlgEcdsaSha256 = "300a06082a8648ce3d040302";
constexpr const char* kAlgEcdsaSha384 = "300a06082a8648ce3d040303";
constexpr const char* kAlgEcdsaSha512 = "300a06082a8648ce3d040304";
constexpr const char* kAlgEcdsaSha256Null = "300c06082a8648ce3d0403020500";
constexpr const char* kAlgEd25519 = "300506032b6570";
// RSASSA-PSS: hash [0], MGF1 with the hash [1], salt [2]
constexpr const char* kAlgPssSha256Salt32 =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500a203020120";
constexpr const char* kAlgPssSha384Salt48 =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402020500a11c301a06092a864886f70d010108300d06096086480165030402020500a203020130";
constexpr const char* kAlgPssSha512Salt64 =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402030500a11c301a06092a864886f70d010108300d06096086480165030402030500a203020140";
constexpr const char* kAlgPssSha256Salt20 =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500a203020114";
constexpr const char* kAlgPssSha256Salt0 =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500a203020100";
// the hash AlgorithmIdentifiers without their NULL parameters (also allowed)
constexpr const char* kAlgPssSha256Salt32NoNull =
    "303d06092a864886f70d01010a3030a00d300b0609608648016503040201a11a301806092a864886f70d010108300b0609608648016503040201a203020120";
// an explicit trailerField 1 (the default, allowed) and 2 (not)
constexpr const char* kAlgPssSha256Trailer1 =
    "304606092a864886f70d01010a3039a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500a203020120a303020101";
constexpr const char* kAlgPssSha256Trailer2 =
    "304606092a864886f70d01010a3039a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500a203020120a303020102";
// MGF1 with SHA-384 under a SHA-256 hash
constexpr const char* kAlgPssMgfMismatch =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402020500a203020120";
// the salt before the hash (out of order)
constexpr const char* kAlgPssOutOfOrder =
    "304106092a864886f70d01010a3034a203020120a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500";
// no parameters: the defaults, SHA-1 (not taken)
constexpr const char* kAlgPssDefaults = "300b06092a864886f70d01010a";
// a negative salt
constexpr const char* kAlgPssNegativeSalt =
    "304106092a864886f70d01010a3034a00f300d06096086480165030402010500a11c301a06092a864886f70d010108300d06096086480165030402010500a2030201e0";
// wrong parameters for the others: ECDSA with an INTEGER, Ed25519 with NULL, PKCS #1 with an INTEGER
constexpr const char* kAlgEcdsaSha256BadParams = "300d06082a8648ce3d040302020101";
constexpr const char* kAlgEd25519Null = "300706032b65700500";
constexpr const char* kAlgRsaSha256BadParams = "300e06092a864886f70d01010b020101";
// Ed448 (1.3.101.113): not implemented here
constexpr const char* kAlgEd448 = "300506032b6571";

// ---- keys

void test_keys() {
  struct Case {
    const char* pem;
    LocalKey::Kind kind;
    uint32_t signature_bytes;
  };
  const Case cases[] = {
      {k_rsa_key, LocalKey::Kind::Rsa, 256},         {k_p256_key, LocalKey::Kind::EcP256, 64},     {k_p384_key, LocalKey::Kind::EcP384, 96},
      {k_p521_key, LocalKey::Kind::EcP521, 132},     {k_p521_sec1_key, LocalKey::Kind::EcP521, 132}, {k_ed25519_key, LocalKey::Kind::Ed25519, 64},
      {k_other_ed25519_key, LocalKey::Kind::Ed25519, 64},
  };
  for (const Case& c : cases) {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(c.pem), StringView()) == LocalKey::Status::Ok);
    CHECK(key.kind() == c.kind);
    CHECK(key.signature_bytes() == c.signature_bytes);
  }
  // Ed448: this system has no Ed448
  {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(k_ed448_key), StringView()) != LocalKey::Status::Ok);
    CHECK(key.kind() == LocalKey::Kind::None);
  }
  // encrypted PKCS #8: no password, a wrong one, the right one
  for (const char* pem : {k_ed25519_enc_key, k_p521_enc_key}) {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(pem), StringView()) == LocalKey::Status::NeedsPassword);
    const LocalKey::Status wrong = key.load(StringView(pem), StringView("not the password"));
    CHECK(wrong == LocalKey::Status::WrongPassword || wrong == LocalKey::Status::Malformed);
    CHECK(key.kind() == LocalKey::Kind::None);
    CHECK(key.load(StringView(pem), StringView(kPassword)) == LocalKey::Status::Ok);
    CHECK(key.kind() == (pem == k_ed25519_enc_key ? LocalKey::Kind::Ed25519 : LocalKey::Kind::EcP521));
  }
  // Ed25519 is deterministic: the plain and the encrypted key make OpenSSL's signature, byte for byte
  const Bytes data = octets();
  for (const char* pem : {k_ed25519_key, k_ed25519_enc_key}) {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(pem), StringView(kPassword)) == LocalKey::Status::Ok);
    ByteBuffer out(g_alloc);
    CHECK(key.sign(SignatureScheme::Ed25519, cv(data), true, g_random, &out));
    CHECK(copy(out.view()) == openssl_signature("Ed25519"));
    // a key signs only with its own kind of scheme
    ByteBuffer other(g_alloc);
    CHECK(!key.sign(SignatureScheme::EcdsaSha256, cv(data), true, g_random, &other));
    CHECK(!key.sign(SignatureScheme::RsaPkcs1Sha256, cv(data), true, g_random, &other));
    CHECK(!key.sign_raw(ConstByteView(data.data(), 20), g_random, &other));   // IKEv1 has no Ed25519
  }
  {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(k_p521_key), StringView()) == LocalKey::Status::Ok);
    ByteBuffer out(g_alloc);
    CHECK(!key.sign(SignatureScheme::Ed25519, cv(data), true, g_random, &out));
    CHECK(!key.sign(SignatureScheme::RsaPssSha256, cv(data), true, g_random, &out));
    CHECK(out.size() == 0);
  }
  // every truncation of a PEM key is refused and leaves no key
  for (const char* pem : {k_ed25519_key, k_p521_key}) {
    const std::string text(pem);
    const size_t body = text.find('\n') + 1;
    for (size_t n = body; n + 30 < text.size(); n += 3) {
      LocalKey key(g_alloc);
      if (key.load(StringView(text.data(), n), StringView()) == LocalKey::Status::Ok) CHECK(!"a truncated key loaded");
      CHECK(key.kind() == LocalKey::Kind::None);
    }
  }
}

// ---- X.509

void test_certificates() {
  using crypto::CertStatus;
  using crypto::KeyType;
  using crypto::SignatureAlgorithm;
  const Cert ca521(k_ca521_cert), caed(k_caed_cert), ca448(k_ca448_cert), p521(k_p521_leaf_cert), p384(k_p384_leaf_cert), p256(k_p256_leaf_cert),
      ed_by_p521(k_ed_by_p521_cert), ed(k_ed_leaf_cert), rsa(k_rsa_leaf_cert), p521_by_ed(k_p521_by_ed_cert), p256_by_ed448(k_p256_by_ed448_cert),
      ed448(k_ed448_leaf_cert);
  struct Expect {
    const Cert* cert;
    KeyType key;
    SignatureAlgorithm sig;
  };
  const Expect expects[] = {
      {&ca521, KeyType::EcP521, SignatureAlgorithm::EcdsaSha512},    {&caed, KeyType::Ed25519, SignatureAlgorithm::Ed25519},
      {&ca448, KeyType::Unsupported, SignatureAlgorithm::Unknown},   {&p521, KeyType::EcP521, SignatureAlgorithm::EcdsaSha512},
      {&p384, KeyType::EcP384, SignatureAlgorithm::EcdsaSha384},     {&p256, KeyType::EcP256, SignatureAlgorithm::EcdsaSha256},
      {&ed_by_p521, KeyType::Ed25519, SignatureAlgorithm::EcdsaSha512}, {&ed, KeyType::Ed25519, SignatureAlgorithm::Ed25519},
      {&rsa, KeyType::Rsa, SignatureAlgorithm::Ed25519},             {&p521_by_ed, KeyType::EcP521, SignatureAlgorithm::Ed25519},
      {&p256_by_ed448, KeyType::EcP256, SignatureAlgorithm::Unknown}, {&ed448, KeyType::Unsupported, SignatureAlgorithm::Ed25519},
  };
  for (const Expect& e : expects) {
    CHECK(e.cert->status == CertStatus::Ok);
    CHECK(e.cert->c.key_type == e.key);
    CHECK(e.cert->c.sig_alg == e.sig);
  }
  CHECK(ca521.c.ec_point.size() == 133 && ed.c.ed25519_key.size() == 32 && ed.c.ec_point.empty());
  CHECK(crypto::key_is_ec(KeyType::EcP521) && !crypto::key_is_ec(KeyType::Ed25519) && crypto::key_curve(KeyType::EcP521) == crypto::EcCurve::P521);

  // the signatures
  CHECK(crypto::verify_signature(ca521.c, ca521.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(caed.c, caed.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(p521.c, ca521.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(p384.c, ca521.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(p256.c, ca521.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(ed_by_p521.c, ca521.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(ed.c, caed.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(rsa.c, caed.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(p521_by_ed.c, caed.c) == CertStatus::Ok);
  CHECK(crypto::verify_signature(ed448.c, caed.c) == CertStatus::Ok);
  // by the wrong key, or with a signature algorithm that does not fit the issuer's key
  CHECK(crypto::verify_signature(p521.c, caed.c) == CertStatus::BadSignature);
  CHECK(crypto::verify_signature(ed.c, ca521.c) == CertStatus::BadSignature);
  CHECK(crypto::verify_signature(ed.c, ed.c) == CertStatus::BadSignature);
  CHECK(crypto::verify_signature(p521.c, p521.c) == CertStatus::BadSignature);
  CHECK(crypto::verify_signature(ca448.c, ca448.c) == CertStatus::UnsupportedAlgorithm);
  CHECK(crypto::verify_signature(p256_by_ed448.c, ca448.c) == CertStatus::UnsupportedAlgorithm);

  // chains
  crypto::VerifyOptions options;
  options.now = crypto::unix_time(2026, 12, 9, 12, 0, 0);
  options.hostname = "vpn.example.test";
  auto chain = [&](const Cert& leaf, const Cert& anchor, const Cert* intermediate = nullptr) {
    crypto::TrustStore trust(g_alloc);
    CHECK(trust.add(cv(anchor.der)));
    ConstByteView certs[2] = {cv(leaf.der), intermediate ? cv(intermediate->der) : ConstByteView()};
    return crypto::verify_chain(certs, intermediate ? 2 : 1, trust, options);
  };
  CHECK(chain(p521, ca521) == CertStatus::Ok);
  CHECK(chain(p384, ca521) == CertStatus::Ok);
  CHECK(chain(p256, ca521) == CertStatus::Ok);
  CHECK(chain(ed_by_p521, ca521) == CertStatus::Ok);
  CHECK(chain(ed, caed) == CertStatus::Ok);
  CHECK(chain(rsa, caed) == CertStatus::Ok);
  CHECK(chain(p521_by_ed, caed) == CertStatus::Ok);
  options.hostname = nullptr;   // (the CAs carry no name)
  CHECK(chain(ca521, ca521) == CertStatus::Ok);
  CHECK(chain(caed, caed) == CertStatus::Ok);
  options.hostname = "vpn.example.test";
  CHECK(chain(p521, caed) == CertStatus::UntrustedRoot);
  CHECK(chain(ed, ca521) == CertStatus::UntrustedRoot);
  CHECK(chain(p256_by_ed448, ca448) == CertStatus::UnsupportedAlgorithm);   // Ed448 is refused
  options.now = crypto::unix_time(2035, 1, 1, 0, 0, 0);
  CHECK(chain(ed, caed) == CertStatus::Expired);
  options.now = crypto::unix_time(2026, 12, 9, 12, 0, 0);
  options.hostname = "other.example.test";
  CHECK(chain(p521, ca521) == CertStatus::HostnameMismatch);
  options.hostname = "vpn.example.test";

  // every truncation is malformed; no bit flip gives a certificate whose signature still checks
  struct Damage {
    const Cert* cert;
    const Cert* issuer;
  };
  const Damage damages[] = {{&ca521, &ca521}, {&caed, &caed}, {&p521, &ca521}, {&ed, &caed}, {&ed_by_p521, &ca521}, {&p521_by_ed, &caed}};
  for (const Damage& d : damages) {
    for (size_t n = 0; n < d.cert->der.size(); ++n) {
      crypto::Certificate c;
      CHECK(crypto::parse_certificate(ConstByteView(d.cert->der.data(), n), &c) == CertStatus::Malformed);
    }
    for (size_t bit = 0; bit < d.cert->der.size() * 8; bit += 23) {   // every 23rd bit, so each bit position in turn (a P-521 check is slow)
      Bytes damaged = d.cert->der;
      damaged[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      crypto::Certificate c;
      if (crypto::parse_certificate(cv(damaged), &c) != CertStatus::Ok) continue;
      if (crypto::verify_signature(c, d.issuer->c) == CertStatus::Ok) {
        std::fprintf(stderr, "a flipped bit %zu still verifies\n", bit);
        ++g_failures;
      }
    }
  }
}

// ---- AUTH: what sign_ikev2_auth chooses, and that every signature checks

struct Signer {
  const char* key_pem;
  const char* cert_pem;
  LocalKey::Kind kind;
};

uint32_t mask(std::initializer_list<uint16_t> hashes) {
  uint32_t m = 0;
  for (uint16_t h : hashes) m |= hash_bit(h);
  return m;
}

void test_choice() {
  const Signer rsa{k_rsa_key, k_rsa_leaf_cert, LocalKey::Kind::Rsa}, p256{k_p256_key, k_p256_leaf_cert, LocalKey::Kind::EcP256},
      p384{k_p384_key, k_p384_leaf_cert, LocalKey::Kind::EcP384}, p521{k_p521_key, k_p521_leaf_cert, LocalKey::Kind::EcP521},
      ed{k_ed25519_key, k_ed_leaf_cert, LocalKey::Kind::Ed25519};
  using S = SignatureScheme;
  struct Case {
    const Signer* signer;
    uint32_t hashes;
    bool pss;
    uint8_t method;   // 0: signing must fail
    S scheme;
  };
  const uint32_t all = mask({kHashSha1, kHashSha256, kHashSha384, kHashSha512, kHashIdentity}), sha2 = mask({kHashSha256, kHashSha384, kHashSha512});
  const Case cases[] = {
      // before RFC 7427
      {&rsa, 0, false, kAuthRsa, S::RsaPkcs1Sha1},
      {&rsa, 0, true, kAuthRsa, S::RsaPkcs1Sha1},
      {&p256, 0, false, kAuthEcdsa256, S::EcdsaSha256},
      {&p384, 0, false, kAuthEcdsa384, S::EcdsaSha384},
      {&p521, 0, false, kAuthEcdsa521, S::EcdsaSha512},
      {&ed, 0, false, 0, S::None},
      // RSA
      {&rsa, sha2, false, kAuthDigitalSignature, S::RsaPkcs1Sha256},
      {&rsa, all, false, kAuthDigitalSignature, S::RsaPkcs1Sha256},
      {&rsa, mask({kHashSha384, kHashSha512}), false, kAuthDigitalSignature, S::RsaPkcs1Sha384},
      {&rsa, mask({kHashSha512}), false, kAuthDigitalSignature, S::RsaPkcs1Sha512},
      {&rsa, mask({kHashSha1}), false, kAuthDigitalSignature, S::RsaPkcs1Sha1},
      {&rsa, mask({kHashSha1, kHashSha512}), false, kAuthDigitalSignature, S::RsaPkcs1Sha512},
      {&rsa, mask({kHashSha1, kHashIdentity}), false, kAuthDigitalSignature, S::RsaPkcs1Sha1},
      {&rsa, sha2, true, kAuthDigitalSignature, S::RsaPssSha256},
      {&rsa, all, true, kAuthDigitalSignature, S::RsaPssSha256},
      {&rsa, mask({kHashSha384, kHashSha512}), true, kAuthDigitalSignature, S::RsaPssSha384},
      {&rsa, mask({kHashSha512}), true, kAuthDigitalSignature, S::RsaPssSha512},
      {&rsa, mask({kHashSha1}), true, kAuthDigitalSignature, S::RsaPkcs1Sha1},
      {&rsa, mask({kHashIdentity}), false, 0, S::None},
      {&rsa, mask({kHashIdentity}), true, 0, S::None},
      // ECDSA: the curve's hash first
      {&p256, sha2, false, kAuthDigitalSignature, S::EcdsaSha256},
      {&p256, mask({kHashSha384, kHashSha512}), false, kAuthDigitalSignature, S::EcdsaSha384},
      {&p256, mask({kHashSha1}), false, kAuthDigitalSignature, S::EcdsaSha1},
      {&p256, mask({kHashSha1, kHashSha512}), true, kAuthDigitalSignature, S::EcdsaSha512},
      {&p384, sha2, false, kAuthDigitalSignature, S::EcdsaSha384},
      {&p384, mask({kHashSha256, kHashSha512}), false, kAuthDigitalSignature, S::EcdsaSha256},
      {&p384, mask({kHashSha512}), false, kAuthDigitalSignature, S::EcdsaSha512},
      {&p384, all, false, kAuthDigitalSignature, S::EcdsaSha384},
      {&p521, sha2, false, kAuthDigitalSignature, S::EcdsaSha512},
      {&p521, all, true, kAuthDigitalSignature, S::EcdsaSha512},
      {&p521, mask({kHashSha256, kHashSha384}), false, kAuthDigitalSignature, S::EcdsaSha256},
      {&p521, mask({kHashSha384}), false, kAuthDigitalSignature, S::EcdsaSha384},
      {&p521, mask({kHashSha1}), false, kAuthDigitalSignature, S::EcdsaSha1},
      {&p521, mask({kHashIdentity}), false, 0, S::None},
      // Ed25519: only with the Identity hash (RFC 8420)
      {&ed, mask({kHashIdentity}), false, kAuthDigitalSignature, S::Ed25519},
      {&ed, all, true, kAuthDigitalSignature, S::Ed25519},
      {&ed, sha2, false, 0, S::None},
      {&ed, mask({kHashSha1}), false, 0, S::None},
  };
  const Signer* signers[] = {&rsa, &p256, &p384, &p521, &ed};
  const Bytes data = octets(), other_data = cat(octets(), Bytes{0});
  for (const Case& c : cases) {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(c.signer->key_pem), StringView()) == LocalKey::Status::Ok);
    uint8_t method = 0xFF;
    ByteBuffer auth(g_alloc);
    SignatureScheme used = SignatureScheme::None;
    const bool signed_ok = sign_ikev2_auth(key, c.hashes, c.pss, cv(data), g_random, &method, &auth, &used);
    CHECK(signed_ok == (c.method != 0));
    if (!signed_ok) continue;
    CHECK(method == c.method);
    CHECK(used == c.scheme);
    const Cert leaf(c.signer->cert_pem);
    const Bytes good = copy(auth.view());
    SignatureScheme seen = SignatureScheme::None;
    CHECK(verify(leaf, method, good, data, &seen));
    CHECK(seen == c.scheme);
    CHECK(!verify(leaf, method, good, other_data));
    // another method number for the same bytes
    CHECK(!verify(leaf, method == kAuthDigitalSignature ? kAuthRsa : kAuthDigitalSignature, good, data));
    CHECK(!verify(leaf, kAuthPsk, good, data));
    // every other key refuses it
    for (const Signer* other : signers) {
      if (other == c.signer) continue;
      const Cert wrong(other->cert_pem);
      CHECK(!verify(wrong, method, good, data));
    }
    if (c.signer == &ed) {
      const Cert wrong(k_ed_by_p521_cert);   // (the same key: accepted; a different Ed25519 key below)
      CHECK(verify(wrong, method, good, data));
      LocalKey other_key(g_alloc);
      CHECK(other_key.load(StringView(k_other_ed25519_key), StringView()) == LocalKey::Status::Ok);
      ByteBuffer other_auth(g_alloc);
      CHECK(sign_ikev2_auth(other_key, c.hashes, c.pss, cv(data), g_random, &method, &other_auth, &used));
      CHECK(!verify(leaf, method, copy(other_auth.view()), data));
    }
    // every truncation, every flipped bit
    for (size_t n = 0; n < good.size(); ++n) CHECK(!verify(leaf, method, Bytes(good.begin(), good.begin() + n), data));
    for (size_t bit = 0; bit < good.size() * 8; bit += c.scheme == S::Ed25519 ? 1 : 17) {
      Bytes damaged = good;
      damaged[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      if (verify(leaf, method, damaged, data)) {
        std::fprintf(stderr, "flipped AUTH bit %zu verifies (scheme %s)\n", bit, signature_scheme_name(c.scheme));
        ++g_failures;
      }
    }
    // the AlgorithmIdentifier is RFC 7427's
    if (method == kAuthDigitalSignature) {
      const char* expected = c.scheme == S::RsaPkcs1Sha1     ? kAlgRsaSha1
                             : c.scheme == S::RsaPkcs1Sha256 ? kAlgRsaSha256
                             : c.scheme == S::RsaPkcs1Sha384 ? kAlgRsaSha384
                             : c.scheme == S::RsaPkcs1Sha512 ? kAlgRsaSha512
                             : c.scheme == S::RsaPssSha256   ? kAlgPssSha256Salt32
                             : c.scheme == S::RsaPssSha384   ? kAlgPssSha384Salt48
                             : c.scheme == S::RsaPssSha512   ? kAlgPssSha512Salt64
                             : c.scheme == S::EcdsaSha1      ? kAlgEcdsaSha1
                             : c.scheme == S::EcdsaSha256    ? kAlgEcdsaSha256
                             : c.scheme == S::EcdsaSha384    ? kAlgEcdsaSha384
                             : c.scheme == S::EcdsaSha512    ? kAlgEcdsaSha512
                                                             : kAlgEd25519;
      const Bytes algorithm = hex(expected);
      CHECK(good.size() > algorithm.size() + 1 && good[0] == algorithm.size() && Bytes(good.begin() + 1, good.begin() + 1 + algorithm.size()) == algorithm);
      CHECK(good.size() - 1 - algorithm.size() >= 64);
      if (c.scheme == S::Ed25519) CHECK(good.size() == 1 + algorithm.size() + 64);
    } else if (method != kAuthRsa) {
      CHECK(good.size() == key.signature_bytes());   // r | s
    }
  }
}

// Every scheme each key can sign with, wrapped by hand, checks against the certificate.
void test_every_scheme() {
  using S = SignatureScheme;
  struct Case {
    const char* key_pem;
    const char* cert_pem;
    S scheme;
    const char* algorithm;
  };
  const Case cases[] = {
      {k_rsa_key, k_rsa_leaf_cert, S::RsaPkcs1Sha1, kAlgRsaSha1},       {k_rsa_key, k_rsa_leaf_cert, S::RsaPkcs1Sha256, kAlgRsaSha256},
      {k_rsa_key, k_rsa_leaf_cert, S::RsaPkcs1Sha384, kAlgRsaSha384},   {k_rsa_key, k_rsa_leaf_cert, S::RsaPkcs1Sha512, kAlgRsaSha512},
      {k_rsa_key, k_rsa_leaf_cert, S::RsaPssSha256, kAlgPssSha256Salt32}, {k_rsa_key, k_rsa_leaf_cert, S::RsaPssSha384, kAlgPssSha384Salt48},
      {k_rsa_key, k_rsa_leaf_cert, S::RsaPssSha512, kAlgPssSha512Salt64}, {k_ed25519_key, k_ed_leaf_cert, S::Ed25519, kAlgEd25519},
  };
  const Bytes data = octets();
  auto run = [&](const char* key_pem, const char* cert_pem, S scheme, const char* algorithm) {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(key_pem), StringView()) == LocalKey::Status::Ok);
    ByteBuffer signature(g_alloc);
    CHECK(key.sign(scheme, cv(data), true, g_random, &signature));
    const Cert leaf(cert_pem);
    S seen = S::None;
    CHECK(verify(leaf, kAuthDigitalSignature, auth_data(algorithm, copy(signature.view())), data, &seen));
    CHECK(seen == scheme);
  };
  for (const Case& c : cases) run(c.key_pem, c.cert_pem, c.scheme, c.algorithm);
  const char* ecdsa_algorithms[] = {kAlgEcdsaSha1, kAlgEcdsaSha256, kAlgEcdsaSha384, kAlgEcdsaSha512};
  const S ecdsa_schemes[] = {S::EcdsaSha1, S::EcdsaSha256, S::EcdsaSha384, S::EcdsaSha512};
  const char* ec_keys[][2] = {{k_p256_key, k_p256_leaf_cert}, {k_p384_key, k_p384_leaf_cert}, {k_p521_key, k_p521_leaf_cert}};
  for (const auto& k : ec_keys)
    for (int i = 0; i < 4; ++i) run(k[0], k[1], ecdsa_schemes[i], ecdsa_algorithms[i]);
  // RFC 4754's methods with each curve, r | s
  const struct {
    const char* key_pem;
    const char* cert_pem;
    uint8_t method;
    S scheme;
  } raw[] = {{k_p256_key, k_p256_leaf_cert, kAuthEcdsa256, S::EcdsaSha256},
             {k_p384_key, k_p384_leaf_cert, kAuthEcdsa384, S::EcdsaSha384},
             {k_p521_key, k_p521_leaf_cert, kAuthEcdsa521, S::EcdsaSha512}};
  for (const auto& r : raw) {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(r.key_pem), StringView()) == LocalKey::Status::Ok);
    ByteBuffer signature(g_alloc);
    CHECK(key.sign(r.scheme, cv(data), false, g_random, &signature));
    CHECK(signature.size() == key.signature_bytes());
    const Cert leaf(r.cert_pem);
    CHECK(verify(leaf, r.method, copy(signature.view()), data));
    for (const auto& other : raw)
      if (other.method != r.method) CHECK(!verify(leaf, other.method, copy(signature.view()), data));   // the method names the curve
  }
}

// ---- signatures OpenSSL made

void test_openssl() {
  const Bytes data = octets();
  const Cert rsa(k_rsa_leaf_cert), p256(k_p256_leaf_cert), p384(k_p384_leaf_cert), p521(k_p521_leaf_cert), ed(k_ed_leaf_cert), ed2(k_ed_by_p521_cert);
  using S = SignatureScheme;
  struct Case {
    const Cert* leaf;
    const char* signature;
    const char* algorithm;
    S scheme;
  };
  const Case good[] = {
      {&rsa, "RsaPkcs1Sha1", kAlgRsaSha1, S::RsaPkcs1Sha1},
      {&rsa, "RsaPkcs1Sha256", kAlgRsaSha256, S::RsaPkcs1Sha256},
      {&rsa, "RsaPkcs1Sha256", kAlgRsaSha256NoNull, S::RsaPkcs1Sha256},
      {&rsa, "RsaPkcs1Sha384", kAlgRsaSha384, S::RsaPkcs1Sha384},
      {&rsa, "RsaPkcs1Sha512", kAlgRsaSha512, S::RsaPkcs1Sha512},
      {&rsa, "RsaPssSha256Salt32", kAlgPssSha256Salt32, S::RsaPssSha256},
      {&rsa, "RsaPssSha256Salt32", kAlgPssSha256Salt32NoNull, S::RsaPssSha256},
      {&rsa, "RsaPssSha256Salt32", kAlgPssSha256Trailer1, S::RsaPssSha256},
      {&rsa, "RsaPssSha384Salt48", kAlgPssSha384Salt48, S::RsaPssSha384},
      {&rsa, "RsaPssSha512Salt64", kAlgPssSha512Salt64, S::RsaPssSha512},
      {&rsa, "RsaPssSha256Salt20", kAlgPssSha256Salt20, S::RsaPssSha256},   // the peer's salt length is used
      {&rsa, "RsaPssSha256Salt0", kAlgPssSha256Salt0, S::RsaPssSha256},
      {&p256, "EcdsaP256Sha256", kAlgEcdsaSha256, S::EcdsaSha256},
      {&p256, "EcdsaP256Sha256", kAlgEcdsaSha256Null, S::EcdsaSha256},
      {&p256, "EcdsaP256Sha1", kAlgEcdsaSha1, S::EcdsaSha1},
      {&p384, "EcdsaP384Sha384", kAlgEcdsaSha384, S::EcdsaSha384},
      {&p384, "EcdsaP384Sha512", kAlgEcdsaSha512, S::EcdsaSha512},
      {&p521, "EcdsaP521Sha512", kAlgEcdsaSha512, S::EcdsaSha512},
      {&p521, "EcdsaP521Sha384", kAlgEcdsaSha384, S::EcdsaSha384},
      {&p521, "EcdsaP521Sha256", kAlgEcdsaSha256, S::EcdsaSha256},
      {&ed, "Ed25519", kAlgEd25519, S::Ed25519},
      {&ed2, "Ed25519", kAlgEd25519, S::Ed25519},
  };
  for (const Case& c : good) {
    S seen = S::None;
    const Bytes auth = auth_data(c.algorithm, openssl_signature(c.signature));
    if (!verify(*c.leaf, kAuthDigitalSignature, auth, data, &seen)) std::fprintf(stderr, "OpenSSL %s with %s refused\n", c.signature, c.algorithm), ++g_failures;
    CHECK(seen == c.scheme);
    CHECK(!verify(*c.leaf, kAuthDigitalSignature, auth, cat(data, Bytes{1})));
    // a flipped bit in the signature
    Bytes damaged = auth;
    damaged.back() ^= 0x01;
    CHECK(!verify(*c.leaf, kAuthDigitalSignature, damaged, data));
    damaged = auth;
    damaged[auth[0] + 1 + 5] ^= 0x40;
    CHECK(!verify(*c.leaf, kAuthDigitalSignature, damaged, data));
    for (size_t n = 0; n < auth.size(); ++n) CHECK(!verify(*c.leaf, kAuthDigitalSignature, Bytes(auth.begin(), auth.begin() + n), data));
    // the AlgorithmIdentifier's length byte too long (it then takes in the signature's first byte) or too short
    damaged = auth;
    ++damaged[0];
    CHECK(!verify(*c.leaf, kAuthDigitalSignature, damaged, data));
    damaged = auth;
    --damaged[0];
    CHECK(!verify(*c.leaf, kAuthDigitalSignature, damaged, data));
  }
  // mismatched AlgorithmIdentifiers: another hash, another algorithm, another key type
  const Case bad[] = {
      {&rsa, "RsaPkcs1Sha256", kAlgRsaSha512, S::None},
      {&rsa, "RsaPkcs1Sha256", kAlgRsaSha1, S::None},
      {&rsa, "RsaPkcs1Sha256", kAlgPssSha256Salt32, S::None},
      {&rsa, "RsaPssSha256Salt32", kAlgRsaSha256, S::None},
      {&rsa, "RsaPssSha256Salt32", kAlgPssSha384Salt48, S::None},   // hash mismatch
      {&rsa, "RsaPssSha256Salt32", kAlgPssSha256Salt20, S::None},   // salt mismatch
      {&rsa, "RsaPssSha256Salt20", kAlgPssSha256Salt32, S::None},
      {&rsa, "RsaPssSha256Salt0", kAlgPssSha256Salt32, S::None},
      {&rsa, "RsaPssSha256Salt32", kAlgPssSha256Trailer2, S::None},
      {&rsa, "RsaPssSha256Salt32", kAlgPssMgfMismatch, S::None},
      {&rsa, "RsaPssSha256Salt32", kAlgPssOutOfOrder, S::None},
      {&rsa, "RsaPssSha256Salt20", kAlgPssDefaults, S::None},
      {&rsa, "RsaPssSha256Salt32", kAlgPssNegativeSalt, S::None},
      {&rsa, "RsaPkcs1Sha256", kAlgRsaSha256BadParams, S::None},
      {&rsa, "RsaPkcs1Sha256", kAlgEcdsaSha256, S::None},
      {&p256, "EcdsaP256Sha256", kAlgEcdsaSha384, S::None},
      {&p256, "EcdsaP256Sha256", kAlgEcdsaSha256BadParams, S::None},
      {&p256, "EcdsaP256Sha256", kAlgRsaSha256, S::None},
      {&p256, "EcdsaP256Sha256", kAlgEd25519, S::None},
      {&p521, "EcdsaP521Sha512", kAlgEcdsaSha384, S::None},
      {&p521, "EcdsaP521Sha512", kAlgEcdsaSha512, S::None},   // (checked below with the P-384 certificate)
      {&ed, "Ed25519", kAlgEd25519Null, S::None},
      {&ed, "Ed25519", kAlgEcdsaSha512, S::None},
      {&ed, "Ed25519", kAlgEd448, S::None},
      {&p521, "Ed25519", kAlgEd25519, S::None},
      {&rsa, "Ed25519", kAlgEd25519, S::None},
  };
  for (const Case& c : bad) {
    const Cert* leaf = c.leaf;
    if (c.leaf == &p521 && std::strcmp(c.algorithm, kAlgEcdsaSha512) == 0) leaf = &p384;
    if (verify(*leaf, kAuthDigitalSignature, auth_data(c.algorithm, openssl_signature(c.signature)), data))
      std::fprintf(stderr, "OpenSSL %s accepted as %s\n", c.signature, c.algorithm), ++g_failures;
  }
  // trailing bytes after the AlgorithmIdentifier inside its length
  {
    Bytes algorithm = hex(kAlgEcdsaSha256);
    algorithm.push_back(0);
    Bytes auth{static_cast<uint8_t>(algorithm.size())};
    auth = cat(cat(auth, algorithm), openssl_signature("EcdsaP256Sha256"));
    CHECK(!verify(p256, kAuthDigitalSignature, auth, data));
  }
  // RFC 4754 (methods 9, 10, 11): r | s
  const Bytes p256_rs = raw_ecdsa(openssl_signature("EcdsaP256Sha256"), 32), p384_rs = raw_ecdsa(openssl_signature("EcdsaP384Sha384"), 48),
              p521_rs = raw_ecdsa(openssl_signature("EcdsaP521Sha512"), 66);
  CHECK(p256_rs.size() == 64 && p384_rs.size() == 96 && p521_rs.size() == 132);
  CHECK(verify(p256, kAuthEcdsa256, p256_rs, data));
  CHECK(verify(p384, kAuthEcdsa384, p384_rs, data));
  CHECK(verify(p521, kAuthEcdsa521, p521_rs, data));
  CHECK(!verify(p384, kAuthEcdsa521, p521_rs, data));
  CHECK(!verify(p521, kAuthEcdsa384, p521_rs, data));
  CHECK(!verify(p521, kAuthEcdsa521, raw_ecdsa(openssl_signature("EcdsaP521Sha384"), 66), data));   // method 11 is SHA-512
  CHECK(!verify(ed, kAuthEcdsa521, p521_rs, data));
  for (size_t n = 0; n < p521_rs.size(); ++n) CHECK(!verify(p521, kAuthEcdsa521, Bytes(p521_rs.begin(), p521_rs.begin() + n), data));
  for (size_t bit = 0; bit < p521_rs.size() * 8; bit += 3) {
    Bytes damaged = p521_rs;
    damaged[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(!verify(p521, kAuthEcdsa521, damaged, data));
  }
  CHECK(verify(rsa, kAuthRsa, openssl_signature("RsaPkcs1Sha1"), data));
  CHECK(!verify(rsa, kAuthRsa, openssl_signature("RsaPkcs1Sha256"), data));
  CHECK(!verify(ed, kAuthRsa, openssl_signature("Ed25519"), data));
}

// ---- IKEv1 with P-521, and the TLS client's checks

void test_ikev1_and_tls() {
  const Bytes data = octets();
  const Cert p521(k_p521_leaf_cert), p384(k_p384_leaf_cert), ed(k_ed_leaf_cert), rsa(k_rsa_leaf_cert);
  {
    LocalKey key(g_alloc);
    CHECK(key.load(StringView(k_p521_key), StringView()) == LocalKey::Status::Ok);
    ByteBuffer signature(g_alloc);
    const ConstByteView hash(data.data(), 20);
    CHECK(key.sign_raw(hash, g_random, &signature));
    CHECK(signature.size() == 132);
    CHECK(verify_ikev1_signature(p521.c, hash, signature.view()));
    CHECK(!verify_ikev1_signature(p384.c, hash, signature.view()));
    CHECK(!verify_ikev1_signature(ed.c, hash, signature.view()));
  }
  using namespace network::tlswire;
  const ConstByteView content = cv(data);
  const Bytes p521_sig = openssl_signature("EcdsaP521Sha512"), p521_sha256 = openssl_signature("EcdsaP521Sha256"), ed_sig = openssl_signature("Ed25519");
  CHECK(network::tls::verify_leaf_signature(cv(p521.der), kSigEcdsaP521, content, cv(p521_sig), true));
  CHECK(network::tls::verify_leaf_signature(cv(p521.der), kSigEcdsaP521, content, cv(p521_sig), false));
  CHECK(!network::tls::verify_leaf_signature(cv(p521.der), kSigEcdsaP256, content, cv(p521_sha256), true));   // TLS 1.3 ties the curve
  CHECK(network::tls::verify_leaf_signature(cv(p521.der), kSigEcdsaP256, content, cv(p521_sha256), false));   // TLS 1.2 does not
  CHECK(!network::tls::verify_leaf_signature(cv(p384.der), kSigEcdsaP521, content, cv(p521_sig), true));
  CHECK(network::tls::verify_leaf_signature(cv(ed.der), kSigEd25519, content, cv(ed_sig), true));
  CHECK(network::tls::verify_leaf_signature(cv(ed.der), kSigEd25519, content, cv(ed_sig), false));
  CHECK(!network::tls::verify_leaf_signature(cv(ed.der), kSigEd25519, cv(cat(data, Bytes{0})), cv(ed_sig), true));
  CHECK(!network::tls::verify_leaf_signature(cv(p521.der), kSigEd25519, content, cv(ed_sig), true));
  CHECK(!network::tls::verify_leaf_signature(cv(ed.der), kSigEcdsaP256, content, cv(ed_sig), true));
  CHECK(!network::tls::verify_leaf_signature(cv(rsa.der), kSigEd25519, content, cv(ed_sig), true));
  Bytes damaged = ed_sig;
  for (size_t bit = 0; bit < damaged.size() * 8; ++bit) {
    damaged[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(!network::tls::verify_leaf_signature(cv(ed.der), kSigEd25519, content, cv(damaged), true));
    damaged[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
  }
  CHECK(!network::tls::verify_leaf_signature(cv(ed.der), kSigEd25519, content, ConstByteView(ed_sig.data(), 63), true));
}

}  // namespace

int main() {
  const struct {
    const char* name;
    void (*run)();
  } parts[] = {{"keys", test_keys}, {"certificates", test_certificates}, {"choice", test_choice}, {"every scheme", test_every_scheme},
               {"openssl", test_openssl}, {"ikev1 and tls", test_ikev1_and_tls}};
  for (const auto& part : parts) {
    const std::clock_t start = std::clock();
    part.run();
    std::printf("  %s: %.1f s\n", part.name, double(std::clock() - start) / CLOCKS_PER_SEC);
    std::fflush(stdout);
  }
  CHECK(g_alloc.live == 0);
  if (g_failures) {
    std::printf("IpsecAuthTest: %d failures\n", g_failures);
    return 1;
  }
  std::printf("IpsecAuthTest: all passed\n");
  return 0;
}

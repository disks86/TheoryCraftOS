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

// Host-side tests for src/Crypto/Pkcs12 (PKCS #12 bundles written by OpenSSL 3.5 in its default, legacy and PBMAC1 forms, see
// tests/data/pkcs12/make_fixtures.sh; BER forms of them; bundles put together here) and for the CRL checks in src/Crypto/X509
// (check_revocation, parse_crl, pem_crls), with every truncation and bit flip of the inputs.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "Crypto/Pkcs12.hpp"
#include "Crypto/X509.hpp"

using namespace crypto;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct HeapAllocator final : allocators::IAllocator {
  long live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

typedef std::vector<uint8_t> Bytes;

static Bytes file(const std::string& name) {
  const std::string path = "tests/data/pkcs12/" + name;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) {
    printf("FAILED: cannot open %s\n", path.c_str());
    ++g_failed;
    return Bytes();
  }
  Bytes out;
  uint8_t buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) out.insert(out.end(), buffer, buffer + n);
  fclose(f);
  return out;
}
static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
static bool same(ConstByteView a, const Bytes& b) { return a.size() == b.size() && (b.empty() || memcmp(a.data(), b.data(), b.size()) == 0); }

// ---- a small DER writer and a DER to BER rewriter

static Bytes tlv(uint8_t tag, const Bytes& content) {
  Bytes out{tag};
  const size_t n = content.size();
  if (n < 0x80) {
    out.push_back(static_cast<uint8_t>(n));
  } else {
    int bytes = 0;
    for (size_t v = n; v; v >>= 8) ++bytes;
    out.push_back(static_cast<uint8_t>(0x80 | bytes));
    for (int i = bytes; i-- > 0;) out.push_back(static_cast<uint8_t>(n >> (8 * i)));
  }
  out.insert(out.end(), content.begin(), content.end());
  return out;
}
static Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
static Bytes oid(std::initializer_list<uint8_t> arcs) { return tlv(0x06, Bytes(arcs)); }

// Reads one DER element at p[0..n): its tag, content and total size. False if it is not one.
static bool der_element(const uint8_t* p, size_t n, uint8_t* tag, size_t* header, size_t* length) {
  if (n < 2) return false;
  *tag = p[0];
  size_t len = p[1], h = 2;
  if (len & 0x80) {
    const size_t bytes = len & 0x7f;
    if (bytes == 0 || bytes > 4 || n < 2 + bytes) return false;
    len = 0;
    for (size_t i = 0; i < bytes; ++i) len = len << 8 | p[2 + i];
    h = 2 + bytes;
  }
  if (len > n - h) return false;
  *header = h;
  *length = len;
  return true;
}
static bool parses_as_der(const uint8_t* p, size_t n) {
  while (n) {
    uint8_t tag;
    size_t h, len;
    if (!der_element(p, n, &tag, &h, &len)) return false;
    if (tag & 0x20)
      if (!parses_as_der(p + h, len)) return false;
    p += h + len;
    n -= h + len;
  }
  return true;
}

// Rewrites a run of DER elements as BER the way Windows and Java write it: every constructed element with an indefinite length, every
// OCTET STRING (and [0] IMPLICIT encryptedContent) longer than 16 bytes in constructed pieces. The contents of OCTET STRINGs that hold DER
// are rewritten too, down to `levels` OCTET STRINGs deep (level 0: none).
static Bytes to_ber(const uint8_t* p, size_t n, int levels) {
  Bytes out;
  while (n) {
    uint8_t tag;
    size_t h, len;
    if (!der_element(p, n, &tag, &h, &len)) abort();
    const uint8_t* c = p + h;
    if (tag & 0x20) {
      out.push_back(tag);
      out.push_back(0x80);
      const Bytes inner = to_ber(c, len, levels);
      out.insert(out.end(), inner.begin(), inner.end());
      out.push_back(0);
      out.push_back(0);
    } else if ((tag == 0x04 || tag == 0x80) && len > 16) {
      Bytes value(c, c + len);
      if (levels > 0 && len >= 32 && c[0] == 0x30 && parses_as_der(c, len)) value = to_ber(c, len, levels - 1);
      out.push_back(tag | 0x20);
      out.push_back(0x80);
      for (size_t at = 0; at < value.size(); at += 16) {
        const size_t piece = value.size() - at < 16 ? value.size() - at : 16;
        const Bytes chunk = tlv(0x04, Bytes(value.begin() + at, value.begin() + at + piece));
        out.insert(out.end(), chunk.begin(), chunk.end());
      }
      out.push_back(0);
      out.push_back(0);
    } else {
      out.insert(out.end(), p, p + h + len);
    }
    p += h + len;
    n -= h + len;
  }
  return out;
}
static Bytes to_ber(const Bytes& der, int levels) { return to_ber(der.data(), der.size(), levels); }

// ---- PKCS #12

struct Expected {
  const char* name;
  const char* password;
  const char* key;                  // the .pk8 the key must equal, or nullptr for none
  std::vector<const char*> certificates;
  int key_certificate;
  bool has_mac;
  bool encrypted;                   // something in it needs the password
};

static const char kUnicode[] = "p\xc3\xa4ssw\xc3\xb6rd\xf0\x9f\x98\x80";

static std::vector<Expected> bundles() {
  const std::vector<const char*> ec{"client-ec.der"}, ec_ca{"client-ec.der", "ca.der"};
  return {
      {"ec-default.p12", "hunter2", "client-ec.pk8", ec_ca, 0, true, true},
      {"ec-legacy.p12", "hunter2", "client-ec.pk8", ec_ca, 0, true, true},
      {"ec-nomac.p12", "hunter2", "client-ec.pk8", ec, 0, false, true},
      {"ec-legacy-nomac.p12", "hunter2", "client-ec.pk8", ec, 0, false, true},
      {"ec-plain.p12", "hunter2", "client-ec.pk8", ec, 0, true, false},
      {"ec-plain-nomac.p12", "", "client-ec.pk8", ec_ca, 0, false, false},
      {"ec-empty.p12", "", "client-ec.pk8", ec, 0, true, true},
      {"ec-empty-legacy.p12", "", "client-ec.pk8", ec, 0, true, true},
      {"ec-empty-legacy-nomac.p12", "", "client-ec.pk8", ec, 0, false, true},
      {"ec-pbmac1.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"ec-pbmac1-sha512.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"rsa-default.p12", "hunter2", "client-rsa.pk8", {"client-rsa.der", "ca.der"}, 0, true, true},
      {"p384-descert.p12", "hunter2", "client-p384.pk8", {"client-p384.der"}, 0, true, true},
      {"ec-rc4.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"ec-2des-rc2.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"ec-md5mac.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"ec-pbes2-3des.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"ec-iter1.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"ec-unicode-legacy.p12", kUnicode, "client-ec.pk8", ec, 0, true, true},
      {"ec-unicode.p12", kUnicode, "client-ec.pk8", ec, 0, true, true},
      {"certs-only.p12", "hunter2", nullptr, {"ca.der"}, -1, true, false},
      {"fuzz-default.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"fuzz-legacy.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"fuzz-pbmac1.p12", "hunter2", "client-ec.pk8", ec, 0, true, true},
      {"fuzz-legacy-nomac.p12", "hunter2", "client-ec.pk8", ec, 0, false, true},
  };
}

// Does `got` hold what `e` says?
static bool matches(const Pkcs12Contents& got, const Expected& e) {
  const Bytes key = e.key ? file(e.key) : Bytes();
  if (!same(got.private_key.view(), key)) return false;
  if (got.certificates.count() != e.certificates.size()) return false;
  for (size_t i = 0; i < e.certificates.size(); ++i)
    if (!same(got.certificates[i]->view(), file(e.certificates[i]))) return false;
  return got.key_certificate == e.key_certificate;
}

static Pkcs12Status parse(const Bytes& der, const char* password, HeapAllocator& alloc, Pkcs12Contents* out) {
  return pkcs12_parse(view(der), StringView(password), alloc, out);
}

static void test_bundles(HeapAllocator& alloc) {
  for (const Expected& e : bundles()) {
    const Bytes der = file(e.name);
    CHECK(pkcs12_well_formed(view(der)));
    Pkcs12Contents got(alloc);
    const Pkcs12Status s = parse(der, e.password, alloc, &got);
    if (s != Pkcs12Status::Ok || !matches(got, e)) {
      printf("FAILED %s: %s, key %llu bytes, %llu certificates, key certificate %d\n", e.name, pkcs12_status_name(s),
             static_cast<unsigned long long>(got.private_key.size()), static_cast<unsigned long long>(got.certificates.count()), got.key_certificate);
      ++g_failed;
    }
    // a wrong password
    const char* wrong = e.password[0] ? "hunter3" : "x";
    Pkcs12Contents bad(alloc);
    const Pkcs12Status w = parse(der, wrong, alloc, &bad);
    if (e.has_mac || e.encrypted) {
      if (w != Pkcs12Status::WrongPassword) {
        printf("FAILED %s with a wrong password: %s\n", e.name, pkcs12_status_name(w));
        ++g_failed;
      }
      CHECK(bad.private_key.size() == 0 && bad.certificates.count() == 0);
    } else {
      CHECK(w == Pkcs12Status::Ok && matches(bad, e));   // nothing in it is protected
    }
    if (e.password[0] && (e.has_mac || e.encrypted)) {
      Pkcs12Contents none(alloc);
      CHECK(parse(der, "", alloc, &none) == Pkcs12Status::WrongPassword);
    }
  }
  // The password is UTF-8: the same text as ISO 8859-1 bytes is another password.
  {
    const Bytes der = file("ec-unicode-legacy.p12");
    Pkcs12Contents got(alloc);
    CHECK(parse(der, "p\xe4ssw\xf6rd", alloc, &got) == Pkcs12Status::WrongPassword);
    CHECK(parse(der, "p\xc3\xa4ssw\xc3\xb6rd", alloc, &got) == Pkcs12Status::WrongPassword);
  }
}

// Every truncation; every bit flip of the small bundles. A bundle with a MAC never parses to anything but what it holds.
static void test_damage(HeapAllocator& alloc) {
  for (const Expected& e : bundles()) {
    const Bytes der = file(e.name);
    for (size_t n = 0; n < der.size(); ++n) {
      Bytes cut(der.begin(), der.begin() + n);
      Pkcs12Contents got(alloc);
      const Pkcs12Status s = parse(cut, e.password, alloc, &got);
      if (s == Pkcs12Status::Ok) {
        printf("FAILED %s cut to %zu bytes parses\n", e.name, n);
        ++g_failed;
        break;
      }
      CHECK(!pkcs12_well_formed(view(cut)));
    }
  }
  for (const char* name : {"fuzz-default.p12", "fuzz-legacy.p12", "fuzz-pbmac1.p12", "fuzz-legacy-nomac.p12", "ec-plain-nomac.p12", "ec-plain.p12"}) {
    Expected expected{};
    for (const Expected& e : bundles())
      if (strcmp(e.name, name) == 0) expected = e;
    Bytes der = file(name);
    uint32_t ok = 0, failures = 0;
    for (size_t i = 0; i < der.size(); ++i) {
      for (int bit = 0; bit < 8; ++bit) {
        der[i] ^= static_cast<uint8_t>(1 << bit);
        Pkcs12Contents got(alloc);
        const Pkcs12Status s = parse(der, expected.password, alloc, &got);
        (void)pkcs12_well_formed(view(der));
        if (s == Pkcs12Status::Ok) {
          ++ok;
          if (expected.has_mac && !matches(got, expected) && failures++ < 4) {
            printf("FAILED %s with bit %d of byte %zu flipped parses to something else\n", name, bit, i);
            ++g_failed;
          }
        } else {
          CHECK(got.private_key.size() == 0 && got.certificates.count() == 0);
        }
        der[i] ^= static_cast<uint8_t>(1 << bit);
      }
    }
    printf("%s: %u of %zu bit flips still parse\n", name, ok, der.size() * 8);
  }
}

// BER: indefinite lengths and OCTET STRINGs in pieces, outside the MAC (so that it still verifies) and all the way into the SafeContents.
static void test_ber(HeapAllocator& alloc) {
  for (const Expected& e : bundles()) {
    const Bytes ber = to_ber(file(e.name), e.has_mac ? 0 : 2);
    CHECK(ber != file(e.name));
    CHECK(pkcs12_well_formed(view(ber)));
    Pkcs12Contents got(alloc);
    const Pkcs12Status s = parse(ber, e.password, alloc, &got);
    if (s != Pkcs12Status::Ok || !matches(got, e)) {
      printf("FAILED BER %s: %s\n", e.name, pkcs12_status_name(s));
      ++g_failed;
    }
    for (size_t n = 0; n < ber.size(); n += 7) {
      Bytes cut(ber.begin(), ber.begin() + n);
      Pkcs12Contents part(alloc);
      CHECK(parse(cut, e.password, alloc, &part) != Pkcs12Status::Ok);
    }
  }
  // Nesting deeper than the reader follows.
  Bytes deep = tlv(0x04, Bytes{1});
  for (int i = 0; i < 40; ++i) deep = cat({Bytes{0x30, 0x80}, deep, Bytes{0, 0}});
  const Bytes pfx = cat({Bytes{0x30, 0x80}, tlv(0x02, Bytes{3}), deep, Bytes{0, 0}});
  CHECK(!pkcs12_well_formed(view(pfx)));
}

static const std::initializer_list<uint8_t> kPkcs7 = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07};
static Bytes pkcs7_oid(uint8_t arc) {
  Bytes arcs(kPkcs7);
  arcs.push_back(arc);
  return tlv(0x06, arcs);
}
static Bytes bag_oid(uint8_t arc) { return oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x0c, 0x0a, 0x01, arc}); }
static Bytes local_key_id(const Bytes& id) {
  return tlv(0x31, tlv(0x30, cat({oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x15}), tlv(0x31, tlv(0x04, id))})));
}
static Bytes key_bag(const Bytes& pk8, const Bytes& id) { return tlv(0x30, cat({bag_oid(1), tlv(0xa0, pk8), id.empty() ? Bytes() : local_key_id(id)})); }
static Bytes cert_bag(const Bytes& der, const Bytes& id) {
  const Bytes cert = tlv(0x30, cat({oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x16, 0x01}), tlv(0xa0, tlv(0x04, der))}));
  return tlv(0x30, cat({bag_oid(3), tlv(0xa0, cert), id.empty() ? Bytes() : local_key_id(id)}));
}
// A PFX without a MAC whose AuthenticatedSafe holds one data ContentInfo with these SafeBags.
static Bytes pfx_of(const Bytes& bags) {
  const Bytes safe_contents = tlv(0x30, bags);
  const Bytes auth_safe = tlv(0x30, tlv(0x30, cat({pkcs7_oid(1), tlv(0xa0, tlv(0x04, safe_contents))})));
  return tlv(0x30, cat({tlv(0x02, Bytes{3}), tlv(0x30, cat({pkcs7_oid(1), tlv(0xa0, tlv(0x04, auth_safe))}))}));
}

static void test_built(HeapAllocator& alloc) {
  const Bytes rsa_key = file("client-rsa.pk8"), ec_key = file("client-ec.pk8"), rsa_cert = file("client-rsa.der"), ec_cert = file("client-ec.der"),
              ca = file("ca.der");
  // Two keys: the first counts. The localKeyId pairs it with its certificate.
  {
    Pkcs12Contents got(alloc);
    const Bytes pfx = pfx_of(cat({key_bag(rsa_key, {1}), key_bag(ec_key, {2}), cert_bag(ec_cert, {2}), cert_bag(rsa_cert, {1})}));
    CHECK(pkcs12_parse(view(pfx), "", alloc, &got) == Pkcs12Status::Ok);
    CHECK(same(got.private_key.view(), rsa_key) && got.certificates.count() == 2 && got.key_certificate == 1);
  }
  // No localKeyId: paired by the public key (RSA's modulus, EC's point).
  {
    Pkcs12Contents got(alloc);
    const Bytes pfx = pfx_of(cat({cert_bag(ca, {}), cert_bag(ec_cert, {}), cert_bag(rsa_cert, {}), key_bag(rsa_key, {})}));
    CHECK(pkcs12_parse(view(pfx), "pw", alloc, &got) == Pkcs12Status::Ok && got.key_certificate == 2);
    const Bytes pfx2 = pfx_of(cat({cert_bag(ca, {}), cert_bag(rsa_cert, {}), cert_bag(ec_cert, {}), key_bag(ec_key, {7})}));
    CHECK(pkcs12_parse(view(pfx2), "pw", alloc, &got) == Pkcs12Status::Ok && got.key_certificate == 2);
    const Bytes pfx3 = pfx_of(cat({cert_bag(ca, {}), key_bag(ec_key, {})}));
    CHECK(pkcs12_parse(view(pfx3), "pw", alloc, &got) == Pkcs12Status::Ok && got.key_certificate == -1 && got.certificates.count() == 1);
  }
  // safeContentsBag, nested; too deep is refused. Unknown bags, crlBag, secretBag and sdsiCertificate are skipped.
  {
    Bytes bags = cat({key_bag(ec_key, {5}), cert_bag(ec_cert, {5})});
    for (int depth = 1; depth <= 10; ++depth) {
      bags = tlv(0x30, cat({bag_oid(6), tlv(0xa0, tlv(0x30, bags))}));
      Pkcs12Contents got(alloc);
      const Pkcs12Status s = pkcs12_parse(view(pfx_of(bags)), "", alloc, &got);
      if (depth <= 8) CHECK(s == Pkcs12Status::Ok && same(got.private_key.view(), ec_key) && got.key_certificate == 0);
      else CHECK(s == Pkcs12Status::Unsupported);
    }
    const Bytes skipped = cat({tlv(0x30, cat({bag_oid(4), tlv(0xa0, tlv(0x30, Bytes()))})), tlv(0x30, cat({bag_oid(5), tlv(0xa0, tlv(0x30, Bytes()))})),
                               tlv(0x30, cat({oid({0x2a, 0x03}), tlv(0xa0, tlv(0x05, Bytes()))})),
                               tlv(0x30, cat({bag_oid(3), tlv(0xa0, tlv(0x30, cat({oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x16, 0x02}),
                                                                                    tlv(0xa0, tlv(0x16, Bytes{'x'}))})))})),
                               cert_bag(ca, {})});
    Pkcs12Contents got(alloc);
    CHECK(pkcs12_parse(view(pfx_of(skipped)), "", alloc, &got) == Pkcs12Status::Ok && got.certificates.count() == 1 && got.private_key.size() == 0);
  }
  // Not PKCS #12; another version; public-key modes.
  {
    Pkcs12Contents got(alloc);
    CHECK(pkcs12_parse(view(ca), "", alloc, &got) == Pkcs12Status::Malformed && !pkcs12_well_formed(view(ca)));
    CHECK(pkcs12_parse(ConstByteView(), "", alloc, &got) == Pkcs12Status::Malformed && !pkcs12_well_formed(ConstByteView()));
    const Bytes text = {'h', 'e', 'l', 'l', 'o', '\n'};
    CHECK(pkcs12_parse(view(text), "", alloc, &got) == Pkcs12Status::Malformed);
    Bytes v2 = pfx_of(cert_bag(ca, {}));
    v2[v2[1] & 0x80 ? 2 + (v2[1] & 0x7f) + 2 : 4] = 2;   // the version INTEGER's value
    CHECK(!pkcs12_well_formed(view(v2)) && pkcs12_parse(view(v2), "", alloc, &got) == Pkcs12Status::Malformed);
    const Bytes signed_pfx = tlv(0x30, cat({tlv(0x02, Bytes{3}), tlv(0x30, cat({pkcs7_oid(2), tlv(0xa0, tlv(0x30, Bytes()))}))}));
    CHECK(pkcs12_well_formed(view(signed_pfx)) && pkcs12_parse(view(signed_pfx), "", alloc, &got) == Pkcs12Status::Unsupported);
    const Bytes enveloped = tlv(0x30, cat({pkcs7_oid(3), tlv(0xa0, tlv(0x30, Bytes()))}));
    const Bytes auth_safe = tlv(0x30, enveloped);
    const Bytes enveloped_pfx = tlv(0x30, cat({tlv(0x02, Bytes{3}), tlv(0x30, cat({pkcs7_oid(1), tlv(0xa0, tlv(0x04, auth_safe))}))}));
    CHECK(pkcs12_well_formed(view(enveloped_pfx)) && pkcs12_parse(view(enveloped_pfx), "", alloc, &got) == Pkcs12Status::Unsupported);
    // trailing bytes after the PFX
    Bytes trailing = file("ec-default.p12");
    trailing.push_back(0);
    CHECK(!pkcs12_well_formed(view(trailing)) && pkcs12_parse(view(trailing), "hunter2", alloc, &got) == Pkcs12Status::Malformed);
  }
  CHECK(strcmp(pkcs12_status_name(Pkcs12Status::WrongPassword), "wrong password") == 0);
}

// ---- CRLs

static uint64_t kNow;

static Certificate cert(const Bytes& der) {
  Certificate c;
  CHECK(parse_certificate(view(der), &c) == CertStatus::Ok);
  return c;
}
static CertStatus revocation(const Bytes& leaf, const Bytes& issuer, std::vector<Bytes> crls, uint64_t now) {
  std::vector<ConstByteView> views;
  for (const Bytes& c : crls) views.push_back(view(c));
  const Certificate l = cert(leaf), i = cert(issuer);
  return check_revocation(l, i, views.data(), static_cast<uint32_t>(views.size()), now);
}
#define CHECK_STATUS(expr, want) do { const CertStatus got_ = (expr); if (got_ != (want)) { printf("FAILED line %d: %s is %s, not %s\n", __LINE__, #expr, cert_status_name(got_), cert_status_name(want)); ++g_failed; } } while (0)

static void test_crls(HeapAllocator& alloc) {
  kNow = unix_time(2030, 6, 1, 0, 0, 0);
  const Bytes ca = file("crl-ca.der"), other_ca = file("crl-other-ca.der"), nosign_ca = file("crl-nosign-ca.der");
  const Bytes revoked = file("crl-revoked.der"), good = file("crl-good.der"), held = file("crl-held.der"), nosign_leaf = file("crl-nosign-leaf.der");
  const Bytes crl = file("crl.crl"), expired = file("crl-expired.crl"), future = file("crl-future.crl"), other = file("crl-other.crl");

  // parsing
  {
    Crl c;
    CHECK(parse_crl(view(crl), &c) == CertStatus::Ok);
    const Certificate issuer = cert(ca);
    CHECK(c.version == 2 && c.issuer.equals(issuer.subject));
    CHECK(c.this_update == unix_time(2020, 1, 1, 0, 0, 0) && c.next_update == unix_time(2099, 12, 31, 0, 0, 0));
    CHECK(!c.revoked.empty() && !c.authority_key_id.empty() && c.authority_key_id.equals(issuer.subject_key_id) && !c.delta && !c.has_idp);
    CHECK(c.sig_alg == SignatureAlgorithm::RsaSha256 && verify_crl_signature(c, issuer) == CertStatus::Ok);
    CHECK(verify_crl_signature(c, cert(other_ca)) != CertStatus::Ok);
    CHECK(!cert(revoked).crl_distribution_points.empty() && cert(good).crl_distribution_points.empty());
    Crl idp;
    CHECK(parse_crl(view(file("crl-idp-user.crl")), &idp) == CertStatus::Ok && idp.has_idp && idp.only_user && !idp.only_ca && !idp.idp_name.empty());
    CHECK(parse_crl(view(file("crl-idp-reasons.crl")), &idp) == CertStatus::Ok && idp.has_only_reasons && idp.only_reasons == 2 && idp.idp_name.empty());
    CHECK(parse_crl(view(file("crl-idp-indirect.crl")), &idp) == CertStatus::Ok && idp.indirect);
    CHECK(parse_crl(view(file("crl-delta.crl")), &idp) == CertStatus::Ok && idp.delta);
    CHECK(parse_crl(view(file("crl-critical.crl")), &idp) == CertStatus::UnknownCriticalExtension && idp.issuer.equals(issuer.subject));
    CHECK(parse_crl(view(ca), &idp) == CertStatus::Malformed);
  }

  // the plain cases
  CHECK_STATUS(revocation(revoked, ca, {crl}, kNow), CertStatus::Revoked);
  CHECK_STATUS(revocation(good, ca, {crl}, kNow), CertStatus::Ok);
  CHECK_STATUS(revocation(held, ca, {crl}, kNow), CertStatus::Ok);   // removeFromCRL
  CHECK_STATUS(revocation(good, ca, {}, kNow), CertStatus::NoCrl);
  // times
  CHECK_STATUS(revocation(revoked, ca, {expired}, kNow), CertStatus::CrlExpired);
  CHECK_STATUS(revocation(good, ca, {expired}, kNow), CertStatus::CrlExpired);
  CHECK_STATUS(revocation(revoked, ca, {expired}, 0), CertStatus::Revoked);   // no clock: not checked
  CHECK_STATUS(revocation(revoked, ca, {expired}, unix_time(2020, 6, 1, 0, 0, 0)), CertStatus::Revoked);
  CHECK_STATUS(revocation(good, ca, {future}, kNow), CertStatus::CrlNotYetValid);
  CHECK_STATUS(revocation(good, ca, {expired, crl}, kNow), CertStatus::Ok);
  CHECK_STATUS(revocation(revoked, ca, {expired, crl}, kNow), CertStatus::Revoked);
  // other issuers: another name; the same name with another key (its CRL has no key identifier, so its signature decides)
  CHECK_STATUS(revocation(good, ca, {file("crl-nosign.crl")}, kNow), CertStatus::NoCrl);
  CHECK_STATUS(revocation(good, ca, {other}, kNow), CertStatus::CrlBadSignature);
  CHECK_STATUS(revocation(good, ca, {other, crl}, kNow), CertStatus::Ok);
  CHECK_STATUS(revocation(good, other_ca, {crl}, kNow), CertStatus::NoCrl);   // the CRL's authority key identifier is another key's
  CHECK_STATUS(revocation(nosign_leaf, nosign_ca, {file("crl-nosign.crl")}, kNow), CertStatus::CrlSignNotAllowed);
  // tampering
  {
    Bytes signature = crl;
    signature[signature.size() - 5] ^= 0x01;
    CHECK_STATUS(revocation(revoked, ca, {signature}, kNow), CertStatus::CrlBadSignature);
    Crl c;
    CHECK(parse_crl(view(crl), &c) == CertStatus::Ok);
    const uint64_t at = static_cast<uint64_t>(c.revoked.data() - crl.data());
    Bytes entry = crl;
    entry[at + 4] ^= 0x01;   // in the first entry's serial number (02 02 00 80)
    CHECK_STATUS(revocation(revoked, ca, {entry}, kNow), CertStatus::CrlBadSignature);
  }
  // issuing distribution points
  CHECK_STATUS(revocation(revoked, ca, {file("crl-idp-user.crl")}, kNow), CertStatus::Revoked);   // its CRLDP names the IDP
  CHECK_STATUS(revocation(good, ca, {file("crl-idp-user.crl")}, kNow), CertStatus::NoCrl);       // no CRLDP: a CRL with an IDP name does not cover it
  CHECK_STATUS(revocation(revoked, ca, {file("crl-idp-other.crl")}, kNow), CertStatus::NoCrl);
  CHECK_STATUS(revocation(good, ca, {file("crl-idp-ca.crl")}, kNow), CertStatus::NoCrl);         // CA certificates only
  CHECK_STATUS(revocation(good, ca, {file("crl-idp-indirect.crl")}, kNow), CertStatus::NoCrl);
  CHECK_STATUS(revocation(good, ca, {file("crl-idp-reasons.crl")}, kNow), CertStatus::Revoked);  // some reasons only, but it lists it
  CHECK_STATUS(revocation(held, ca, {file("crl-idp-reasons.crl")}, kNow), CertStatus::NoCrl);    // some reasons only: not complete
  CHECK_STATUS(revocation(held, ca, {file("crl-idp-reasons.crl"), crl}, kNow), CertStatus::Ok);
  // a delta CRL is no complete CRL; an unknown critical extension makes a CRL unusable
  CHECK_STATUS(revocation(revoked, ca, {file("crl-delta.crl")}, kNow), CertStatus::NoCrl);
  CHECK_STATUS(revocation(revoked, ca, {file("crl-critical.crl")}, kNow), CertStatus::UnknownCriticalExtension);
  CHECK_STATUS(revocation(good, ca, {Bytes{0x30, 0x00}}, kNow), CertStatus::Malformed);

  // PEM
  {
    const Bytes text = file("crls.pem");
    List<UniquePointer<ByteBuffer>> blocks(alloc);
    CHECK(pem_crls(StringView(reinterpret_cast<const char*>(text.data()), text.size()), alloc, &blocks));
    CHECK(blocks.count() == 2 && same(blocks[0]->view(), expired) && same(blocks[1]->view(), crl));
    List<UniquePointer<ByteBuffer>> none(alloc);
    CHECK(pem_crls("-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n", alloc, &none) && none.count() == 0);
    CHECK(!pem_crls("-----BEGIN X509 CRL-----\nA*AA\n-----END X509 CRL-----\n", alloc, &none));
    CHECK(!pem_crls("-----BEGIN X509 CRL-----\nAAAA\n", alloc, &none));
    std::string mixed = "junk\n-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n" + std::string(reinterpret_cast<const char*>(text.data()), text.size());
    List<UniquePointer<ByteBuffer>> two(alloc);
    CHECK(pem_crls(StringView(mixed.data(), mixed.size()), alloc, &two) && two.count() == 2);
  }

  // every truncation and bit flip of a CRL: never a crash, never Ok for the revoked certificate
  const Bytes idp_user = file("crl-idp-user.crl");
  for (const Bytes* source : {&crl, &idp_user}) {
    const Bytes original = *source;
    for (size_t n = 0; n < original.size(); ++n) {
      const Bytes cut(original.begin(), original.begin() + n);
      Crl c;
      CHECK(parse_crl(view(cut), &c) == CertStatus::Malformed);
      CHECK(revocation(revoked, ca, {cut}, kNow) == CertStatus::Malformed);
    }
    Bytes flipped = original;
    for (size_t i = 0; i < flipped.size(); ++i) {
      for (int bit = 0; bit < 8; ++bit) {
        flipped[i] ^= static_cast<uint8_t>(1 << bit);
        Crl c;
        (void)parse_crl(view(flipped), &c);
        const CertStatus s = revocation(revoked, ca, {flipped}, kNow);
        if (s == CertStatus::Ok) {
          printf("FAILED: the CRL with bit %d of byte %zu flipped clears the revoked certificate\n", bit, i);
          ++g_failed;
        }
        flipped[i] ^= static_cast<uint8_t>(1 << bit);
      }
    }
  }
}

int main() {
  HeapAllocator alloc;
  test_bundles(alloc);
  test_built(alloc);
  test_ber(alloc);
  test_damage(alloc);
  test_crls(alloc);
  CHECK(alloc.live == 0);
  if (g_failed) {
    printf("Pkcs12Test: %d FAILED\n", g_failed);
    return 1;
  }
  printf("Pkcs12Test: all passed\n");
  return 0;
}

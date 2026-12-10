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

#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Crypto/Aead.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Rsa.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::ipsec {

namespace {

// ---- DER, as little as identities and AUTH payloads need

struct DerItem {
  uint8_t tag = 0;
  ConstByteView content, whole;
};

// Reads the next TLV of `in` (definite lengths of up to four bytes).
bool der_next(ByteReader& in, DerItem* item) {
  const uint64_t start = in.position();
  const uint8_t tag = in.u8();
  uint8_t first = in.u8();
  if (!in.ok()) return false;
  uint64_t length = first;
  if (first & 0x80) {
    const uint32_t n = first & 0x7Fu;
    if (n == 0 || n > 4) [[unlikely]] return false;
    length = 0;
    for (uint32_t i = 0; i < n; ++i) length = (length << 8) | in.u8();
    if (!in.ok()) [[unlikely]] return false;
  }
  item->tag = tag;
  item->content = in.take(length);
  if (!in.ok()) [[unlikely]] return false;
  item->whole = in.whole().subview(start, in.position() - start);
  return true;
}

// Writes a TLV.
void der_put(ByteWriter& out, uint8_t tag, ConstByteView content) {
  out.u8(tag);
  const uint64_t n = content.size();
  if (n < 0x80) {
    out.u8(static_cast<uint8_t>(n));
  } else if (n < 0x100) {
    out.u8(0x81);
    out.u8(static_cast<uint8_t>(n));
  } else {
    out.u8(0x82);
    out.be16(static_cast<uint16_t>(n));
  }
  out.bytes(content);
}

// DN attributes by short name.
struct DnAttribute {
  const char* name;
  uint8_t oid[10];
  uint8_t oid_bytes;
  uint8_t string_tag;   // 0x13 PrintableString, 0x16 IA5String, 0x0C UTF8String
};
constexpr DnAttribute kDnAttributes[] = {
    {"CN", {0x55, 0x04, 0x03}, 3, 0x0C}, {"C", {0x55, 0x04, 0x06}, 3, 0x13}, {"L", {0x55, 0x04, 0x07}, 3, 0x0C},
    {"ST", {0x55, 0x04, 0x08}, 3, 0x0C}, {"O", {0x55, 0x04, 0x0A}, 3, 0x0C}, {"OU", {0x55, 0x04, 0x0B}, 3, 0x0C},
    {"SN", {0x55, 0x04, 0x04}, 3, 0x0C}, {"serialNumber", {0x55, 0x04, 0x05}, 3, 0x13}, {"title", {0x55, 0x04, 0x0C}, 3, 0x0C},
    {"DC", {0x09, 0x92, 0x26, 0x89, 0x93, 0xF2, 0x2C, 0x64, 0x01, 0x19}, 10, 0x16},
    {"UID", {0x09, 0x92, 0x26, 0x89, 0x93, 0xF2, 0x2C, 0x64, 0x01, 0x01}, 10, 0x0C},
    {"E", {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x01}, 9, 0x16},
    {"emailAddress", {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x01}, 9, 0x16},
};

const DnAttribute* dn_attribute(StringView name) {
  for (const DnAttribute& a : kDnAttributes)
    if (name.equals_ignore_case(a.name)) return &a;
  return nullptr;
}
const DnAttribute* dn_attribute_by_oid(ConstByteView oid) {
  for (const DnAttribute& a : kDnAttributes)
    if (oid.equals(ConstByteView(a.oid, a.oid_bytes))) return &a;
  return nullptr;
}

// "C=US, O=Example, CN=vpn" (',' or '/' between attributes; '\' escapes the next character) to a DER Name.
bool encode_dn(StringView text, Identity* out) {
  uint8_t name[Identity::kMaxBytes];
  ByteWriter rdns(ByteView(name, sizeof name));
  uint64_t at = 0;
  bool any = false;
  while (at < text.size()) {
    char value[256];
    uint32_t value_bytes = 0;
    char type[32];
    uint32_t type_bytes = 0;
    bool in_value = false;
    for (; at < text.size(); ++at) {
      char c = text[at];
      if (c == '\\' && at + 1 < text.size()) {
        c = text[++at];
      } else if (c == ',' || c == '/' || c == ';') {
        ++at;
        break;
      } else if (c == '=' && !in_value) {
        in_value = true;
        continue;
      }
      if (in_value) {
        if (value_bytes >= sizeof value) [[unlikely]] return false;
        value[value_bytes++] = c;
      } else {
        if (type_bytes >= sizeof type) [[unlikely]] return false;
        type[type_bytes++] = c;
      }
    }
    const StringView t = StringView(type, type_bytes).trimmed(), v = StringView(value, value_bytes).trimmed();
    if (t.empty() && v.empty()) continue;
    const DnAttribute* attribute = dn_attribute(t);
    if (!in_value || !attribute || v.empty()) [[unlikely]] return false;
    uint8_t atv[300];
    ByteWriter w(ByteView(atv, sizeof atv));
    uint8_t inner[290];
    ByteWriter iw(ByteView(inner, sizeof inner));
    der_put(iw, 0x06, ConstByteView(attribute->oid, attribute->oid_bytes));
    der_put(iw, attribute->string_tag, v.bytes());
    der_put(w, 0x30, ConstByteView(iw.written()));
    der_put(rdns, 0x31, ConstByteView(w.written()));
    if (!iw.ok() || !w.ok()) [[unlikely]] return false;
    any = true;
  }
  if (!any || !rdns.ok()) [[unlikely]] return false;
  ByteWriter whole(ByteView(out->data, sizeof out->data));
  der_put(whole, 0x30, ConstByteView(rdns.written()));
  if (!whole.ok()) [[unlikely]] return false;
  out->type = kIdDerAsn1Dn;
  out->length = static_cast<uint32_t>(whole.position());
  return true;
}

// The (OID, value) pairs of a DER Name, in order. False if it is not one.
struct DnPair {
  ConstByteView oid, value;
};
bool decode_dn(ConstByteView der, DnPair* pairs, uint32_t capacity, uint32_t* count) {
  *count = 0;
  ByteReader in(der);
  DerItem name;
  if (!der_next(in, &name) || name.tag != 0x30 || !in.at_end()) return false;
  ByteReader rdns(name.content);
  while (!rdns.at_end()) {
    DerItem set;
    if (!der_next(rdns, &set) || set.tag != 0x31) return false;
    ByteReader atvs(set.content);
    while (!atvs.at_end()) {
      DerItem atv, oid, value;
      if (!der_next(atvs, &atv) || atv.tag != 0x30) return false;
      ByteReader parts(atv.content);
      if (!der_next(parts, &oid) || oid.tag != 0x06 || !der_next(parts, &value) || !parts.at_end()) return false;
      if (*count >= capacity) return false;
      pairs[(*count)++] = DnPair{oid.content, value.content};
    }
  }
  return true;
}

bool equal_ignore_case(ConstByteView a, ConstByteView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) {
    uint8_t x = a[i], y = b[i];
    x = static_cast<uint8_t>(x - 'A') < 26 ? static_cast<uint8_t>(x + 32) : x;
    y = static_cast<uint8_t>(y - 'A') < 26 ? static_cast<uint8_t>(y + 32) : y;
    if (x != y) return false;
  }
  return true;
}

int hex_value(char c) {
  if (static_cast<uint32_t>(c - '0') < 10) return c - '0';
  if (static_cast<uint32_t>(c - 'a') < 6) return c - 'a' + 10;
  if (static_cast<uint32_t>(c - 'A') < 6) return c - 'A' + 10;
  return -1;
}

}  // namespace

// ---- identities

bool Identity::set(uint8_t id_type, ConstByteView bytes) {
  if (bytes.size() > kMaxBytes) [[unlikely]] return false;
  type = id_type;
  length = static_cast<uint32_t>(bytes.size());
  ByteView(data).first(length).copy_from(bytes);
  return true;
}

Identity identity_from_address(const IpAddress& address) {
  Identity id;
  if (address.v6) (void)id.set(kIdIpv6, ConstByteView(address.ipv6.bytes));
  else (void)id.set(kIdIpv4, ConstByteView(address.ipv4.octets));
  return id;
}

bool parse_identity(StringView text, Identity* out) {
  *out = Identity();
  text = text.trimmed();
  if (text.empty()) [[unlikely]] return false;
  Ipv4Address v4;
  Ipv6Address v6;
  if (parse_ipv4(text, &v4)) return out->set(kIdIpv4, ConstByteView(v4.octets));
  if (parse_ipv6(text, &v6)) return out->set(kIdIpv6, ConstByteView(v6.bytes));
  if (text.starts_with("@#")) {
    const StringView hex = text.substr(2);
    if (hex.empty() || hex.size() % 2 || hex.size() / 2 > Identity::kMaxBytes) [[unlikely]] return false;
    for (uint64_t i = 0; i < hex.size(); i += 2) {
      const int h = hex_value(hex[i]), l = hex_value(hex[i + 1]);
      if (h < 0 || l < 0) [[unlikely]] return false;
      out->data[i / 2] = static_cast<uint8_t>(h * 16 + l);
    }
    out->type = kIdKeyId;
    out->length = static_cast<uint32_t>(hex.size() / 2);
    return true;
  }
  if (text.starts_with('@')) return text.size() > 1 && out->set(kIdFqdn, text.substr(1).bytes());
  if (text.contains('=')) return encode_dn(text, out);
  if (text.contains('@')) return out->set(kIdRfc822, text.bytes());
  return out->set(kIdFqdn, text.bytes());
}

uint32_t format_identity(uint8_t type, ConstByteView data, ArrayView<char> out) {
  uint64_t n = 0;
  auto put = [&](StringView s) {
    for (char c : s)
      if (n + 1 < out.size()) out[n++] = c;
  };
  if (out.empty()) return 0;
  if (type == kIdIpv4 && data.size() == 4) {
    for (uint32_t i = 0; i < 4; ++i) {
      char digits[4];
      uint32_t v = data[i], k = 0;
      do digits[k++] = static_cast<char>('0' + v % 10); while (v /= 10);
      while (k) put(StringView(&digits[--k], 1));
      if (i < 3) put(".");
    }
  } else if (type == kIdIpv6 && data.size() == 16) {
    Ipv6Address a;
    ByteView(a.bytes).copy_from(data);
    char text[64];
    const uint32_t len = format_ipv6(a, ArrayView<char>(text, sizeof text));
    put(StringView(text, len));
  } else if (type == kIdFqdn || type == kIdRfc822) {
    for (uint8_t c : data) put(StringView(c >= 0x20 && c < 0x7F ? reinterpret_cast<const char*>(&c) : "?", 1));
  } else if (type == kIdDerAsn1Dn) {
    DnPair pairs[16];
    uint32_t count = 0;
    if (!decode_dn(data, pairs, 16, &count)) {
      put("(a malformed DN)");
    } else {
      for (uint32_t i = 0; i < count; ++i) {
        const DnAttribute* a = dn_attribute_by_oid(pairs[i].oid);
        if (i) put(", ");
        put(a ? a->name : "?");
        put("=");
        for (uint8_t c : pairs[i].value) put(StringView(c >= 0x20 && c < 0x7F ? reinterpret_cast<const char*>(&c) : "?", 1));
      }
    }
  } else {
    put("@#");
    constexpr char kHex[] = "0123456789abcdef";
    for (uint8_t c : data) {
      put(StringView(&kHex[c >> 4], 1));
      put(StringView(&kHex[c & 15], 1));
    }
  }
  out[n] = 0;
  return static_cast<uint32_t>(n);
}

bool identity_matches(const Identity& expected, uint8_t type, ConstByteView data) {
  if (expected.type != type) return false;
  if (type == kIdFqdn || type == kIdRfc822) return equal_ignore_case(expected.view(), data);
  if (type == kIdDerAsn1Dn) {
    DnPair a[24], b[24];
    uint32_t na = 0, nb = 0;
    if (!decode_dn(expected.view(), a, 24, &na) || !decode_dn(data, b, 24, &nb) || na != nb) return false;
    for (uint32_t i = 0; i < na; ++i)
      if (!a[i].oid.equals(b[i].oid) || !equal_ignore_case(a[i].value, b[i].value)) return false;
    return true;
  }
  return expected.view().equals(data);
}

// ---- certificates

bool CertificateSet::add(ConstByteView der) {
  if (count_ >= kMax || der.empty() || der.size() > 0xFFFFFF) [[unlikely]] return false;
  const uint64_t at = bytes_.size();
  if (at > 0xFFFFFFFFull - der.size() || !bytes_.append(der)) [[unlikely]] return false;
  offsets_[count_] = static_cast<uint32_t>(at);
  lengths_[count_] = static_cast<uint32_t>(der.size());
  ++count_;
  return true;
}

ConstByteView CertificateSet::at(uint32_t index) const {
  if (index >= count_) return ConstByteView();
  return bytes_.view().subview(offsets_[index], lengths_[index]);
}

uint32_t CertificateSet::add_pem(StringView pem) {
  constexpr StringView kBegin("-----BEGIN CERTIFICATE-----"), kEnd("-----END CERTIFICATE-----");
  uint32_t added = 0;
  uint64_t at = 0;
  ByteBuffer der(bytes_.allocator());
  while (true) {
    const uint64_t begin = pem.find(kBegin, at);
    if (begin == StringView::npos) break;
    const uint64_t body = begin + kBegin.size();
    const uint64_t end = pem.find(kEnd, body);
    if (end == StringView::npos) break;
    at = end + kEnd.size();
    const StringView text = pem.substr(body, end - body);
    der.clear();
    if (!der.put_zeros(text.size() / 4 * 3 + 3)) [[unlikely]] return added;
    const int64_t n = crypto::base64_decode(text.data(), text.size(), der.writable_view().data(), der.size());
    if (n <= 0) continue;
    if (add(der.view().first(static_cast<uint64_t>(n)))) ++added;
  }
  return added;
}

bool certificate_spki_sha1(ConstByteView der, uint8_t (&out)[20]) {
  ByteReader in(der);
  DerItem cert, tbs;
  if (!der_next(in, &cert) || cert.tag != 0x30) return false;
  ByteReader c(cert.content);
  if (!der_next(c, &tbs) || tbs.tag != 0x30) return false;
  ByteReader t(tbs.content);
  DerItem item;
  if (!der_next(t, &item)) return false;
  if (item.tag == 0xA0 && !der_next(t, &item)) return false;   // version, then the serial number
  // signature algorithm, issuer, validity, subject, subjectPublicKeyInfo
  for (int i = 0; i < 5; ++i)
    if (!der_next(t, &item)) return false;
  if (item.tag != 0x30) return false;
  crypto::hash(crypto::HashKind::Sha1, item.whole, out);
  return true;
}

TunnelError check_server_chain(const TunnelEnvironment& env, StringView ca_pem, const CertificateSet& chain, StringView expected_name, StringView tofu_key,
                               crypto::Certificate* leaf, const char** why, StringView what) {
  if (chain.count() == 0) [[unlikely]] {
    *why = "the server sent no certificate";
    return TunnelError::ServerIdentity;
  }
  if (crypto::parse_certificate(chain.at(0), leaf) != crypto::CertStatus::Ok) [[unlikely]] {
    *why = "the server's certificate cannot be read";
    return TunnelError::ServerIdentity;
  }
  ConstByteView certs[CertificateSet::kMax];
  for (uint32_t i = 0; i < chain.count(); ++i) certs[i] = chain.at(i);
  crypto::VerifyOptions options;
  options.now = env.wall_seconds();
  options.require_server_auth = false;   // (IKE certificates carry ipsecIKE or serverAuth, or no extended key usage at all)
  char name[256];
  Ipv4Address v4;
  Ipv6Address v6;
  if (!expected_name.empty() && expected_name.size() < sizeof name) {
    if (parse_ipv4(expected_name, &v4)) {
      options.ipv4 = v4.value();
    } else if (parse_ipv6(expected_name, &v6)) {
      options.has_ipv6 = true;
      ByteView(options.ipv6).copy_from(ConstByteView(v6.bytes));
    } else {
      expected_name.copy_to(ArrayView<char>(name, sizeof name));
      name[expected_name.size()] = 0;
      options.hostname = name;
    }
  }
  crypto::CertStatus status = crypto::CertStatus::UntrustedRoot;
  if (!ca_pem.empty()) {
    crypto::TrustStore store(*env.allocator);
    if (store.add_pem(ca_pem.data(), ca_pem.size()) == 0) [[unlikely]] {
      *why = "the profile's CA certificate cannot be read";
      return TunnelError::ServerIdentity;
    }
    status = crypto::verify_chain(certs, chain.count(), store, options, leaf);
    if (status == crypto::CertStatus::Ok) return TunnelError::None;
    *why = crypto::cert_status_name(status);
    return TunnelError::ServerIdentity;
  }
  if (env.trust) {
    status = crypto::verify_chain(certs, chain.count(), *env.trust, options, leaf);
    if (status == crypto::CertStatus::Ok) return TunnelError::None;
    if (status != crypto::CertStatus::UntrustedRoot) [[unlikely]] {
      *why = crypto::cert_status_name(status);
      return TunnelError::ServerIdentity;
    }
  }
  // Nothing configured vouches for it: the user decides, by the leaf's fingerprint.
  uint8_t fingerprint[32];
  crypto::hash(crypto::HashKind::Sha256, chain.at(0), fingerprint);
  char description[320];
  ByteWriter d(ByteView(reinterpret_cast<uint8_t*>(description), sizeof description - 1));
  d.bytes(what.bytes().at_most(80));
  d.bytes(expected_name.bytes().at_most(200));
  d.bytes(text_bytes(", not vouched for by any configured certificate authority"));
  const StringView shown(description, d.ok() ? d.position() : 0);
  if (!env.secrets || !env.secrets->confirm_identity(tofu_key, fingerprint, shown)) {
    *why = "the server's certificate is not trusted";
    return TunnelError::ServerIdentity;
  }
  return TunnelError::None;
}

// ---- signatures

const char* signature_scheme_name(SignatureScheme s) {
  constexpr const char* kNames[] = {"none", "RSA PKCS#1 SHA-1", "RSA PKCS#1 SHA-256", "RSA PKCS#1 SHA-384", "RSA PKCS#1 SHA-512", "RSA-PSS SHA-256",
                                    "RSA-PSS SHA-384", "RSA-PSS SHA-512", "ECDSA SHA-1", "ECDSA SHA-256", "ECDSA SHA-384", "ECDSA SHA-512", "Ed25519"};
  constexpr uint32_t kCount = sizeof kNames / sizeof kNames[0];
  static_assert(kCount == static_cast<uint32_t>(SignatureScheme::Ed25519) + 1);
  return static_cast<uint32_t>(s) < kCount ? kNames[static_cast<uint32_t>(s)] : "none";
}

namespace {

crypto::HashKind scheme_hash(SignatureScheme s) {
  switch (s) {
    case SignatureScheme::RsaPkcs1Sha1:
    case SignatureScheme::EcdsaSha1: return crypto::HashKind::Sha1;
    case SignatureScheme::RsaPkcs1Sha384:
    case SignatureScheme::RsaPssSha384:
    case SignatureScheme::EcdsaSha384: return crypto::HashKind::Sha384;
    case SignatureScheme::RsaPkcs1Sha512:
    case SignatureScheme::RsaPssSha512:
    case SignatureScheme::EcdsaSha512: return crypto::HashKind::Sha512;
    default: return crypto::HashKind::Sha256;   // (Ed25519 hashes nothing)
  }
}
bool scheme_rsa(SignatureScheme s) { return s >= SignatureScheme::RsaPkcs1Sha1 && s <= SignatureScheme::RsaPssSha512; }
bool scheme_pss(SignatureScheme s) { return s >= SignatureScheme::RsaPssSha256 && s <= SignatureScheme::RsaPssSha512; }
bool scheme_ecdsa(SignatureScheme s) { return s >= SignatureScheme::EcdsaSha1 && s <= SignatureScheme::EcdsaSha512; }
crypto::RsaDigest rsa_digest(crypto::HashKind h) {
  return h == crypto::HashKind::Sha1 ? crypto::RsaDigest::Sha1 : h == crypto::HashKind::Sha384 ? crypto::RsaDigest::Sha384
       : h == crypto::HashKind::Sha512 ? crypto::RsaDigest::Sha512 : crypto::RsaDigest::Sha256;
}

constexpr uint8_t kOidRsaPkcs1[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01};   // 1.2.840.113549.1.1 (then 5, 11, 12, 13; 10 PSS; 8 MGF1)
constexpr uint8_t kOidEcdsaSha1[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x01};
constexpr uint8_t kOidEcdsaSha2[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03};       // then 2, 3, 4
constexpr uint8_t kOidSha2[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02};      // then 1, 2, 3
constexpr uint8_t kOidSha1[] = {0x2B, 0x0E, 0x03, 0x02, 0x1A};
constexpr uint8_t kOidEd25519[] = {0x2B, 0x65, 0x70};                                 // 1.3.101.112 (RFC 8410)

uint8_t sha2_arc(crypto::HashKind h) { return h == crypto::HashKind::Sha384 ? 2 : h == crypto::HashKind::Sha512 ? 3 : 1; }

void put_oid(ByteWriter& w, ConstByteView prefix, int last) {
  uint8_t oid[16];
  ByteView(oid).first(prefix.size()).copy_from(prefix);
  uint64_t n = prefix.size();
  if (last >= 0) oid[n++] = static_cast<uint8_t>(last);
  der_put(w, 0x06, ConstByteView(oid, n));
}

// The hash's AlgorithmIdentifier (with NULL parameters).
void put_hash_algorithm(ByteWriter& w, crypto::HashKind h) {
  uint8_t body[24];
  ByteWriter b(ByteView(body, sizeof body));
  if (h == crypto::HashKind::Sha1) put_oid(b, ConstByteView(kOidSha1), -1);
  else put_oid(b, ConstByteView(kOidSha2), sha2_arc(h));
  der_put(b, 0x05, ConstByteView());
  der_put(w, 0x30, ConstByteView(b.written()));
}

// RFC 7427's AlgorithmIdentifier for a scheme (RFC 7427 appendix A; RFC 8420 for Ed25519).
bool algorithm_identifier(SignatureScheme s, ByteWriter& out) {
  const crypto::HashKind h = scheme_hash(s);
  uint8_t body[128];
  ByteWriter b(ByteView(body, sizeof body));
  if (s == SignatureScheme::Ed25519) {
    put_oid(b, ConstByteView(kOidEd25519), -1);   // parameters absent (RFC 8410 3)
  } else if (scheme_pss(s)) {
    put_oid(b, ConstByteView(kOidRsaPkcs1), 10);
    uint8_t params[112], tmp[64], mgf[48];
    ByteWriter p(ByteView(params, sizeof params));
    ByteWriter t(ByteView(tmp, sizeof tmp));
    put_hash_algorithm(t, h);
    der_put(p, 0xA0, ConstByteView(t.written()));
    ByteWriter m(ByteView(mgf, sizeof mgf));
    put_oid(m, ConstByteView(kOidRsaPkcs1), 8);
    put_hash_algorithm(m, h);
    ByteWriter t2(ByteView(tmp, sizeof tmp));
    der_put(t2, 0x30, ConstByteView(m.written()));
    der_put(p, 0xA1, ConstByteView(t2.written()));
    const uint8_t salt = static_cast<uint8_t>(crypto::hash_size(h));
    uint8_t integer[4];
    ByteWriter si(ByteView(integer, sizeof integer));
    der_put(si, 0x02, ConstByteView(&salt, 1));
    der_put(p, 0xA2, ConstByteView(si.written()));
    der_put(b, 0x30, ConstByteView(p.written()));
    if (!p.ok() || !t.ok() || !m.ok() || !t2.ok()) [[unlikely]] return false;
  } else if (scheme_rsa(s)) {
    const int arc = h == crypto::HashKind::Sha1 ? 5 : h == crypto::HashKind::Sha384 ? 12 : h == crypto::HashKind::Sha512 ? 13 : 11;
    put_oid(b, ConstByteView(kOidRsaPkcs1), arc);
    der_put(b, 0x05, ConstByteView());
  } else if (s == SignatureScheme::EcdsaSha1) {
    put_oid(b, ConstByteView(kOidEcdsaSha1), -1);
  } else if (scheme_ecdsa(s)) {
    put_oid(b, ConstByteView(kOidEcdsaSha2), h == crypto::HashKind::Sha384 ? 3 : h == crypto::HashKind::Sha512 ? 4 : 2);
  } else [[unlikely]] {
    return false;
  }
  der_put(out, 0x30, ConstByteView(b.written()));
  return b.ok() && out.ok();
}

bool is_null(const DerItem& item) { return item.tag == 0x05 && item.content.empty(); }

// Reads a hash AlgorithmIdentifier that is all of `whole`: SHA-1 or SHA-256/384/512, with NULL or absent parameters.
bool read_hash_algorithm(ConstByteView whole, crypto::HashKind* h) {
  ByteReader in(whole);
  DerItem seq, oid, param;
  if (!der_next(in, &seq) || seq.tag != 0x30 || !in.at_end()) [[unlikely]] return false;
  ByteReader s(seq.content);
  if (!der_next(s, &oid) || oid.tag != 0x06) [[unlikely]] return false;
  if (!s.at_end() && (!der_next(s, &param) || !is_null(param) || !s.at_end())) [[unlikely]] return false;
  if (oid.content.equals(ConstByteView(kOidSha1))) {
    *h = crypto::HashKind::Sha1;
    return true;
  }
  if (oid.content.size() != sizeof kOidSha2 + 1 || !oid.content.first(sizeof kOidSha2).equals(ConstByteView(kOidSha2))) [[unlikely]] return false;
  const uint8_t arc = oid.content[sizeof kOidSha2];
  if (arc < 1 || arc > 3) [[unlikely]] return false;
  *h = arc == 1 ? crypto::HashKind::Sha256 : arc == 2 ? crypto::HashKind::Sha384 : crypto::HashKind::Sha512;
  return true;
}

// A non-negative, minimally encoded DER INTEGER of up to 16 bits that is all of `whole`.
bool read_small_integer(ConstByteView whole, uint32_t* value) {
  ByteReader in(whole);
  DerItem integer;
  if (!der_next(in, &integer) || integer.tag != 0x02 || !in.at_end()) [[unlikely]] return false;
  const ConstByteView c = integer.content;
  if (c.empty() || (c[0] & 0x80) || c.size() > 3 || (c.size() > 1 && c[0] == 0 && !(c[1] & 0x80))) [[unlikely]] return false;
  uint32_t v = 0;
  for (uint8_t b : c) v = (v << 8) | b;
  if (v > 0xFFFF) [[unlikely]] return false;
  *value = v;
  return true;
}

// RSASSA-PSS-params (RFC 4055 3.1, RFC 8017 A.2.3): every field optional, at most once and in order - hashAlgorithm [0] (default SHA-1),
// maskGenAlgorithm [1] (default MGF1 with SHA-1), saltLength [2] (default 20), trailerField [3] (must be 1). Absent parameters are all
// the defaults. Taken: the same SHA-2 hash for the message and MGF1, with whatever salt length the peer names. Refused: RSASSA-PSS with
// SHA-1, and MGF1 with another hash than the message's (rsa_verify_ex uses one hash for both; no IKEv2 implementation signs that way).
bool read_pss_params(const DerItem* params, SignatureScheme* scheme, uint32_t* salt) {
  crypto::HashKind hash = crypto::HashKind::Sha1, mgf_hash = crypto::HashKind::Sha1;
  *salt = 20;
  if (params) {
    if (params->tag != 0x30) [[unlikely]] return false;
    ByteReader p(params->content);
    uint32_t next = 0xA0;   // the lowest tag still allowed
    while (!p.at_end()) {
      DerItem field;
      if (!der_next(p, &field) || field.tag < next || field.tag > 0xA3) [[unlikely]] return false;
      next = field.tag + 1u;
      if (field.tag == 0xA0) {
        if (!read_hash_algorithm(field.content, &hash)) [[unlikely]] return false;
      } else if (field.tag == 0xA1) {
        ByteReader m(field.content);
        DerItem mseq, moid, mparam;
        if (!der_next(m, &mseq) || mseq.tag != 0x30 || !m.at_end()) [[unlikely]] return false;
        ByteReader ms(mseq.content);
        if (!der_next(ms, &moid) || moid.tag != 0x06 || moid.content.size() != sizeof kOidRsaPkcs1 + 1 ||
            !moid.content.first(sizeof kOidRsaPkcs1).equals(ConstByteView(kOidRsaPkcs1)) || moid.content[sizeof kOidRsaPkcs1] != 8) [[unlikely]]
          return false;
        if (!der_next(ms, &mparam) || !ms.at_end() || !read_hash_algorithm(mparam.whole, &mgf_hash)) [[unlikely]] return false;
      } else if (field.tag == 0xA2) {
        if (!read_small_integer(field.content, salt)) [[unlikely]] return false;
      } else {
        uint32_t trailer = 0;
        if (!read_small_integer(field.content, &trailer) || trailer != 1) [[unlikely]] return false;
      }
    }
  }
  if (hash != mgf_hash || hash == crypto::HashKind::Sha1) [[unlikely]] return false;
  *scheme = hash == crypto::HashKind::Sha384 ? SignatureScheme::RsaPssSha384 : hash == crypto::HashKind::Sha512 ? SignatureScheme::RsaPssSha512
                                                                                                                  : SignatureScheme::RsaPssSha256;
  return true;
}

// Which scheme an RFC 7427 AlgorithmIdentifier names (PSS: with its salt length). All of `whole` must be the AlgorithmIdentifier, with
// the parameters its algorithm allows: NULL or absent for PKCS #1 v1.5 and ECDSA (RFC 5758 says absent; NULL changes nothing and is
// taken), absent for Ed25519 (RFC 8410), RSASSA-PSS-params for PSS.
bool identify_algorithm(ConstByteView whole, SignatureScheme* scheme, uint32_t* salt) {
  ByteReader in(whole);
  DerItem seq, oid, params;
  if (!der_next(in, &seq) || seq.tag != 0x30 || !in.at_end()) [[unlikely]] return false;
  ByteReader s(seq.content);
  if (!der_next(s, &oid) || oid.tag != 0x06) [[unlikely]] return false;
  const bool has_params = !s.at_end();
  if (has_params && (!der_next(s, &params) || !s.at_end())) [[unlikely]] return false;
  const bool null_or_absent = !has_params || is_null(params);
  const ConstByteView o = oid.content;
  if (o.size() == sizeof kOidRsaPkcs1 + 1 && o.first(sizeof kOidRsaPkcs1).equals(ConstByteView(kOidRsaPkcs1))) {
    const uint8_t arc = o[sizeof kOidRsaPkcs1];
    if (arc == 10) return read_pss_params(has_params ? &params : nullptr, scheme, salt);
    if (!null_or_absent) [[unlikely]] return false;
    if (arc == 5) *scheme = SignatureScheme::RsaPkcs1Sha1;
    else if (arc == 11) *scheme = SignatureScheme::RsaPkcs1Sha256;
    else if (arc == 12) *scheme = SignatureScheme::RsaPkcs1Sha384;
    else if (arc == 13) *scheme = SignatureScheme::RsaPkcs1Sha512;
    else [[unlikely]] return false;
    return true;
  }
  if (o.equals(ConstByteView(kOidEd25519))) {
    if (has_params) [[unlikely]] return false;
    *scheme = SignatureScheme::Ed25519;
    return true;
  }
  if (!null_or_absent) [[unlikely]] return false;
  if (o.equals(ConstByteView(kOidEcdsaSha1))) {
    *scheme = SignatureScheme::EcdsaSha1;
    return true;
  }
  if (o.size() == sizeof kOidEcdsaSha2 + 1 && o.first(sizeof kOidEcdsaSha2).equals(ConstByteView(kOidEcdsaSha2))) {
    const uint8_t arc = o[sizeof kOidEcdsaSha2];
    if (arc < 2 || arc > 4) [[unlikely]] return false;
    *scheme = arc == 2 ? SignatureScheme::EcdsaSha256 : arc == 3 ? SignatureScheme::EcdsaSha384 : SignatureScheme::EcdsaSha512;
    return true;
  }
  return false;
}

// r | s to a DER Ecdsa-Sig-Value.
bool ecdsa_der(ConstByteView rs, ByteBuffer* out) {
  const uint64_t half = rs.size() / 2;
  uint8_t body[2 * 70];
  ByteWriter w(ByteView(body, sizeof body));
  for (int i = 0; i < 2; ++i) {
    ConstByteView v = rs.subview(i * half, half);
    while (v.size() > 1 && v[0] == 0) v = v.subview(1);
    uint8_t integer[70];
    ByteWriter iw(ByteView(integer, sizeof integer));
    if (v[0] & 0x80) iw.u8(0);
    iw.bytes(v);
    der_put(w, 0x02, ConstByteView(iw.written()));
  }
  uint8_t whole[150];
  ByteWriter out_w(ByteView(whole, sizeof whole));
  der_put(out_w, 0x30, ConstByteView(w.written()));
  return w.ok() && out_w.ok() && out->append(ConstByteView(out_w.written()));
}

// SSH wire fields (the agent form SshPrivateKey writes).
ConstByteView ssh_string(ByteReader& r) { return r.take(r.be32()); }
ConstByteView ssh_mpint(ByteReader& r) {
  ConstByteView v = ssh_string(r);
  while (v.size() > 1 && v[0] == 0) v = v.subview(1);
  return v;
}

bool kind_ecdsa(LocalKey::Kind k) { return k == LocalKey::Kind::EcP256 || k == LocalKey::Kind::EcP384 || k == LocalKey::Kind::EcP521; }
crypto::EcCurve key_curve(LocalKey::Kind k) {
  return k == LocalKey::Kind::EcP384 ? crypto::EcCurve::P384 : k == LocalKey::Kind::EcP521 ? crypto::EcCurve::P521 : crypto::EcCurve::P256;
}

}  // namespace

LocalKey::~LocalKey() { wipe_bytes(secret_.writable_view()); }

LocalKey::Status LocalKey::load(StringView pem, StringView password) {
  wipe_bytes(secret_.writable_view());
  secret_.clear();
  kind_ = Kind::None;
  SharedPointer<SshPrivateKey> key;
  const filesystem::Status s = SshPrivateKey::parse(pem.bytes(), password, allocator_, &key);
  if (s == filesystem::Status::LoginRequired) return Status::NeedsPassword;
  if (s == filesystem::Status::LoginFailed) return Status::WrongPassword;
  if (s == filesystem::Status::OutOfMemory) return Status::NoMemory;
  if (s == filesystem::Status::Unsupported) return Status::Unsupported;
  if (s != filesystem::Status::Ok || !key) return Status::Malformed;
  const SshPrivateKey::Kind kind = key->kind();
  if (kind != SshPrivateKey::Kind::Rsa && kind != SshPrivateKey::Kind::EcdsaP256 && kind != SshPrivateKey::Kind::EcdsaP384 &&
      kind != SshPrivateKey::Kind::EcdsaP521 && kind != SshPrivateKey::Kind::Ed25519)
    return Status::Unsupported;
  ByteBuffer agent(allocator_);
  if (!key->serialize_agent(&agent)) [[unlikely]] return Status::NoMemory;
  ByteReader r(agent.view());
  (void)ssh_string(r);   // the type's name
  Status result = Status::Malformed;
  if (kind == SshPrivateKey::Kind::Rsa) {
    const ConstByteView n = ssh_mpint(r), e = ssh_mpint(r);
    (void)ssh_mpint(r);   // d
    (void)ssh_mpint(r);   // iqmp
    const ConstByteView p = ssh_mpint(r), q = ssh_mpint(r);
    if (r.ok()) {
      ByteBuffer blob(allocator_);
      uint8_t header[crypto::kRsaBlobHeader];
      ByteWriter h(ByteView(header, sizeof header));
      h.le32(crypto::kRsaPrivateMagic);
      h.le32(crypto::rsa_modulus_bits(n));
      h.le32(static_cast<uint32_t>(e.size()));
      h.le32(static_cast<uint32_t>(n.size()));
      h.le32(static_cast<uint32_t>(p.size()));
      h.le32(static_cast<uint32_t>(q.size()));
      const uint64_t full = crypto::rsa_full_blob_size(static_cast<uint32_t>(e.size()), static_cast<uint32_t>(n.size()), static_cast<uint32_t>(p.size()),
                                                       static_cast<uint32_t>(q.size()));
      if (!blob.append(ConstByteView(header)) || !blob.append(e) || !blob.append(n) || !blob.append(p) || !blob.append(q) || !secret_.put_zeros(full)) [[unlikely]] {
        result = Status::NoMemory;
      } else if (crypto::rsa_complete(blob.view(), secret_.writable_view())) {
        kind_ = Kind::Rsa;
        result = Status::Ok;
      }
      wipe_bytes(blob.writable_view());
    }
  } else if (kind == SshPrivateKey::Kind::Ed25519) {
    // The agent form's secret is the seed followed by the public key (RFC 8410's PKCS #8 carries the seed alone; SshPrivateKey derives
    // the public key from it). Checked: the public key is the seed's.
    const ConstByteView public_key = ssh_string(r), both = ssh_string(r);
    if (r.ok() && public_key.size() == 32 && both.size() == 64 && both.subview(32).equals(public_key)) {
      uint8_t derived[32];
      crypto::ed25519_public_key(both.data(), derived);
      if (!ConstByteView(derived).equals(public_key)) [[unlikely]] {
        result = Status::Malformed;
      } else if (!secret_.append(both)) [[unlikely]] {
        result = Status::NoMemory;
      } else {
        kind_ = Kind::Ed25519;
        result = Status::Ok;
      }
    }
  } else {
    (void)ssh_string(r);   // the curve's name
    (void)ssh_string(r);   // Q
    const ConstByteView d = ssh_mpint(r);
    const Kind k = kind == SshPrivateKey::Kind::EcdsaP256 ? Kind::EcP256 : kind == SshPrivateKey::Kind::EcdsaP384 ? Kind::EcP384 : Kind::EcP521;
    const uint32_t field = crypto::ec_field_size(key_curve(k));
    if (r.ok() && d.size() <= field) {
      if (!secret_.put_zeros(field)) [[unlikely]] {
        result = Status::NoMemory;
      } else {
        secret_.writable_view().subview(field - d.size()).copy_from(d);
        kind_ = k;
        result = Status::Ok;
      }
    }
  }
  wipe_bytes(agent.writable_view());
  if (result != Status::Ok) {
    wipe_bytes(secret_.writable_view());
    secret_.clear();
  }
  return result;
}

uint32_t LocalKey::signature_bytes() const {
  if (kind_ == Kind::Rsa) {
    crypto::RsaKeyParts parts;
    return crypto::rsa_parse_blob(secret_.view(), &parts) ? (crypto::rsa_modulus_bits(parts.modulus) + 7) / 8 : 0;
  }
  if (kind_ == Kind::Ed25519) return 64;
  return kind_ == Kind::None ? 0 : 2 * crypto::ec_field_size(key_curve(kind_));
}

bool LocalKey::sign(SignatureScheme scheme, ConstByteView data, bool der_ecdsa, crypto::IRandom& random, ByteBuffer* out) const {
  if (scheme == SignatureScheme::Ed25519 || kind_ == Kind::Ed25519) {
    if (scheme != SignatureScheme::Ed25519 || kind_ != Kind::Ed25519 || secret_.size() != 64) [[unlikely]] return false;
    uint8_t signature[64];
    crypto::ed25519_sign(secret_.view().data(), secret_.view().subview(32).data(), data, signature);
    return out->append(ConstByteView(signature));
  }
  const crypto::HashKind h = scheme_hash(scheme);
  uint8_t digest[crypto::kMaxHashSize];
  crypto::hash(h, data, digest);
  const ConstByteView d(digest, crypto::hash_size(h));
  if (kind_ == Kind::Rsa) {
    if (!scheme_rsa(scheme)) [[unlikely]] return false;
    crypto::RsaKeyParts parts;
    if (!crypto::rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return false;
    const uint32_t k = (crypto::rsa_modulus_bits(parts.modulus) + 7) / 8;
    const uint64_t at = out->size();
    if (!out->put_zeros(k)) [[unlikely]] return false;
    const bool pss = scheme_pss(scheme);
    const bool ok = crypto::rsa_sign(pss ? crypto::RsaPadding::Pss : crypto::RsaPadding::Pkcs1V15, pss ? crypto::RsaDigest::None : rsa_digest(h), h,
                                     pss ? crypto::hash_size(h) : 0, parts, d, random, out->writable_view().subview(at, k));
    if (!ok) [[unlikely]] out->truncate(at);
    return ok;
  }
  if (!kind_ecdsa(kind_) || !scheme_ecdsa(scheme)) [[unlikely]] return false;
  const crypto::EcCurve curve = key_curve(kind_);
  uint8_t rs[2 * crypto::kMaxEcField];
  if (!crypto::ecdsa_sign(curve, secret_.view().data(), digest, crypto::hash_size(h), random, rs)) [[unlikely]] return false;
  const ConstByteView signature(rs, 2 * crypto::ec_field_size(curve));
  return der_ecdsa ? ecdsa_der(signature, out) : out->append(signature);
}

bool LocalKey::sign_raw(ConstByteView hash, crypto::IRandom& random, ByteBuffer* out) const {
  if (kind_ == Kind::Rsa) {
    crypto::RsaKeyParts parts;
    if (!crypto::rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return false;
    const uint32_t k = (crypto::rsa_modulus_bits(parts.modulus) + 7) / 8;
    const uint64_t at = out->size();
    if (!out->put_zeros(k)) [[unlikely]] return false;
    const bool ok = crypto::rsa_sign(crypto::RsaPadding::Pkcs1V15, crypto::RsaDigest::None, crypto::HashKind::Sha1, 0, parts, hash, random,
                                     out->writable_view().subview(at, k));
    if (!ok) [[unlikely]] out->truncate(at);
    return ok;
  }
  if (!kind_ecdsa(kind_)) [[unlikely]] return false;   // (no key, or Ed25519, which IKEv1 has no method for)
  const crypto::EcCurve curve = key_curve(kind_);
  uint8_t rs[2 * crypto::kMaxEcField];
  if (!crypto::ecdsa_sign(curve, secret_.view().data(), hash.data(), static_cast<uint32_t>(hash.size()), random, rs)) [[unlikely]] return false;
  return out->append(ConstByteView(rs, 2 * crypto::ec_field_size(curve)));
}

bool sign_ikev2_auth(const LocalKey& key, uint32_t peer_hashes, bool prefer_pss, ConstByteView octets, crypto::IRandom& random, uint8_t* method,
                     ByteBuffer* data, SignatureScheme* used) {
  data->clear();
  const LocalKey::Kind kind = key.kind();
  if (kind == LocalKey::Kind::None) [[unlikely]] return false;
  if (peer_hashes == 0) {
    // Before RFC 7427: RSA with SHA-1 (method 1), ECDSA with the curve's hash (RFC 4754). Ed25519 exists only with RFC 7427 (RFC 8420).
    if (kind == LocalKey::Kind::Ed25519) [[unlikely]] return false;
    SignatureScheme s = SignatureScheme::RsaPkcs1Sha1;
    *method = kAuthRsa;
    if (kind == LocalKey::Kind::EcP256) s = SignatureScheme::EcdsaSha256, *method = kAuthEcdsa256;
    if (kind == LocalKey::Kind::EcP384) s = SignatureScheme::EcdsaSha384, *method = kAuthEcdsa384;
    if (kind == LocalKey::Kind::EcP521) s = SignatureScheme::EcdsaSha512, *method = kAuthEcdsa521;
    *used = s;
    return key.sign(s, octets, false, random, data);
  }
  const bool h256 = peer_hashes & hash_bit(kHashSha256), h384 = peer_hashes & hash_bit(kHashSha384), h512 = peer_hashes & hash_bit(kHashSha512),
             h1 = peer_hashes & hash_bit(kHashSha1), identity = peer_hashes & hash_bit(kHashIdentity);
  SignatureScheme s = SignatureScheme::None;
  if (kind == LocalKey::Kind::Ed25519) {
    s = identity ? SignatureScheme::Ed25519 : s;
  } else if (kind == LocalKey::Kind::Rsa) {
    if (prefer_pss) s = h256 ? SignatureScheme::RsaPssSha256 : h384 ? SignatureScheme::RsaPssSha384 : h512 ? SignatureScheme::RsaPssSha512 : s;
    if (s == SignatureScheme::None)
      s = h256 ? SignatureScheme::RsaPkcs1Sha256 : h384 ? SignatureScheme::RsaPkcs1Sha384 : h512 ? SignatureScheme::RsaPkcs1Sha512
        : h1 ? SignatureScheme::RsaPkcs1Sha1 : s;
  } else {
    const SignatureScheme natural = kind == LocalKey::Kind::EcP256 ? SignatureScheme::EcdsaSha256 : kind == LocalKey::Kind::EcP384 ? SignatureScheme::EcdsaSha384
                                                                                                                                    : SignatureScheme::EcdsaSha512;
    const bool natural_ok = (natural == SignatureScheme::EcdsaSha256 && h256) || (natural == SignatureScheme::EcdsaSha384 && h384) ||
                            (natural == SignatureScheme::EcdsaSha512 && h512);
    s = natural_ok ? natural : h256 ? SignatureScheme::EcdsaSha256 : h384 ? SignatureScheme::EcdsaSha384 : h512 ? SignatureScheme::EcdsaSha512
      : h1 ? SignatureScheme::EcdsaSha1 : s;
  }
  if (s == SignatureScheme::None) [[unlikely]] return false;
  uint8_t algorithm[160];
  ByteWriter w(ByteView(algorithm, sizeof algorithm));
  if (!algorithm_identifier(s, w) || w.position() > 255) [[unlikely]] return false;
  if (!data->put8(static_cast<uint8_t>(w.position())) || !data->append(ConstByteView(w.written()))) [[unlikely]] return false;
  *method = kAuthDigitalSignature;
  *used = s;
  return key.sign(s, octets, true, random, data);
}

bool verify_ikev2_auth(const crypto::Certificate& leaf, uint8_t method, ConstByteView data, ConstByteView octets, SignatureScheme* used, const char** why) {
  SignatureScheme s = SignatureScheme::None;
  uint32_t salt = 0;
  ConstByteView signature = data;
  if (method == kAuthRsa) {
    s = SignatureScheme::RsaPkcs1Sha1;
  } else if (method == kAuthEcdsa256 || method == kAuthEcdsa384 || method == kAuthEcdsa521) {
    s = method == kAuthEcdsa256 ? SignatureScheme::EcdsaSha256 : method == kAuthEcdsa384 ? SignatureScheme::EcdsaSha384 : SignatureScheme::EcdsaSha512;
    const crypto::KeyType want = method == kAuthEcdsa256 ? crypto::KeyType::EcP256 : method == kAuthEcdsa384 ? crypto::KeyType::EcP384 : crypto::KeyType::EcP521;
    if (leaf.key_type != want) [[unlikely]] {
      *why = "the server's ECDSA AUTH does not fit its certificate's key";
      return false;
    }
  } else if (method == kAuthDigitalSignature) {
    if (data.empty() || uint64_t{data[0]} + 1 > data.size()) [[unlikely]] {
      *why = "a malformed digital signature AUTH";
      return false;
    }
    if (!identify_algorithm(data.subview(1, data[0]), &s, &salt)) [[unlikely]] {
      *why = "the server signed with an algorithm this client does not know";
      return false;
    }
    signature = data.subview(1 + data[0]);
  } else {
    *why = "the server authenticated with a method this client does not take";
    return false;
  }
  *used = s;
  if (s == SignatureScheme::Ed25519) {
    if (leaf.key_type != crypto::KeyType::Ed25519) [[unlikely]] {
      *why = "an Ed25519 signature from a server whose key is not Ed25519";
      return false;
    }
    const bool good = crypto::verify_ed25519_signature(leaf, octets, signature);
    if (!good) [[unlikely]] *why = "the server's AUTH signature is wrong";
    return good;
  }
  if (scheme_rsa(s) != (leaf.key_type == crypto::KeyType::Rsa) || scheme_ecdsa(s) != crypto::key_is_ec(leaf.key_type)) [[unlikely]] {
    *why = scheme_rsa(s) ? "an RSA signature from a server whose key is not RSA" : "an ECDSA signature from a server whose key is not ECDSA";
    return false;
  }
  const crypto::HashKind h = scheme_hash(s);
  uint8_t digest[crypto::kMaxHashSize];
  crypto::hash(h, octets, digest);
  bool good = false;
  if (scheme_rsa(s)) {
    if (scheme_pss(s))
      good = crypto::rsa_verify_ex(crypto::RsaPadding::Pss, crypto::RsaDigest::None, h, salt, leaf.rsa_modulus, leaf.rsa_exponent,
                                   ConstByteView(digest, crypto::hash_size(h)), signature);
    else
      good = crypto::rsa_verify(crypto::RsaPadding::Pkcs1V15, h, leaf.rsa_modulus, leaf.rsa_exponent, digest, signature);
  } else if (method == kAuthDigitalSignature) {
    good = crypto::verify_digest_signature(leaf, true, crypto::RsaPadding::Pkcs1V15, h, digest, signature);
  } else {
    const crypto::EcCurve curve = crypto::key_curve(leaf.key_type);
    const uint32_t field = crypto::ec_field_size(curve);
    if (signature.size() == 2 * field)
      good = crypto::ecdsa_verify(curve, leaf.ec_point, digest, crypto::hash_size(h), signature.first(field), signature.subview(field));
  }
  if (!good) [[unlikely]] *why = "the server's AUTH signature is wrong";
  return good;
}

bool verify_ikev1_signature(const crypto::Certificate& leaf, ConstByteView hash, ConstByteView signature) {
  if (leaf.key_type == crypto::KeyType::Rsa)
    return crypto::rsa_verify_ex(crypto::RsaPadding::Pkcs1V15, crypto::RsaDigest::None, crypto::HashKind::Sha1, 0, leaf.rsa_modulus, leaf.rsa_exponent, hash,
                                 signature);
  if (!crypto::key_is_ec(leaf.key_type)) return false;
  const crypto::EcCurve curve = crypto::key_curve(leaf.key_type);
  const uint32_t field = crypto::ec_field_size(curve);
  if (signature.size() != 2 * field) return false;
  return crypto::ecdsa_verify(curve, leaf.ec_point, hash.data(), static_cast<uint32_t>(hash.size()), signature.first(field), signature.subview(field));
}

bool decode_psk(StringView text, ByteBuffer* out) {
  out->clear();
  if (text.starts_with("0x") || text.starts_with("0X")) {
    const StringView hex = text.substr(2);
    if (hex.empty() || hex.size() % 2) [[unlikely]] return false;
    for (uint64_t i = 0; i < hex.size(); i += 2) {
      const int h = hex_value(hex[i]), l = hex_value(hex[i + 1]);
      if (h < 0 || l < 0 || !out->put8(static_cast<uint8_t>(h * 16 + l))) [[unlikely]] return false;
    }
    return true;
  }
  if (text.starts_with("0s")) {
    const StringView b64 = text.substr(2);
    if (!out->put_zeros(b64.size() / 4 * 3 + 3)) [[unlikely]] return false;
    const int64_t n = crypto::base64_decode(b64.data(), b64.size(), out->writable_view().data(), out->size());
    if (n <= 0) [[unlikely]] return false;
    out->truncate(static_cast<uint64_t>(n));
    return true;
  }
  return !text.empty() && out->append(text.bytes());
}

}  // namespace network::vpn::ipsec

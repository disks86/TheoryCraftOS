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

#include "Network/Ssh/SshKey.hpp"
#include "Crypto/Aead.hpp"
#include "Crypto/BcryptPbkdf.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Dsa.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Kdf.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Network/Ssh/SshSecurityKey.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "Utility/Move.hpp"

namespace network {

using filesystem::Status;
using namespace crypto;

namespace {

// The limits on what a key file may ask of the machine. A file is only data: one that asks for hours of key derivation or for gigabytes of
// memory is refused as Unsupported instead of hanging the program that opens it. None is a limit a key made by the usual tools reaches.
//   bcrypt (OpenSSH): ssh-keygen writes 16 rounds (24 since OpenSSH 9.4) unless told otherwise with -a. A round costs some milliseconds,
//     so 2^20 rounds are already hours; OpenSSH itself has no limit.
//   PBKDF2 and the PKCS #12 KDF (OpenSSL): 2048 iterations by default, 600 000 where current guidance is followed.
//   scrypt (OpenSSL): N = 16384, r = 8, p = 1 by default (16 MiB).
//   Argon2 (PuTTY): 8192 KiB, as many passes as take a tenth of a second, one lane, by default.
constexpr uint32_t kMaxBcryptRounds = 1u << 20;
constexpr uint64_t kMaxPbkdfIterations = 100u * 1000 * 1000;
constexpr uint64_t kMaxKdfMemory = uint64_t{1} << 30;   // bytes: scrypt and Argon2
constexpr uint32_t kMaxArgonPasses = 1u << 16, kMaxArgonLanes = 1u << 8;
constexpr uint32_t kMaxFile = 1u << 20;

// Overwrites secrets in a way the compiler does not drop.
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// A buffer that holds key material: overwritten when it goes. reserve() it to its final size before filling it, so that growing never
// leaves a copy behind.
struct SecretBuffer {
  explicit SecretBuffer(allocators::IAllocator& a) : bytes(a) {}
  ~SecretBuffer() { wipe(bytes.writable_view()); }
  ByteBuffer bytes;
};

// The bytes of a text. (The one place text is taken as bytes: characters and bytes have the same size and no alignment.)
// Zeroes an object that held key material. The one place an object is looked at as bytes: T is trivially copyable (plain integers and
// arrays of them), so every byte of it may be written.
template <class T>
void wipe_object(T& object) {
  static_assert(__is_trivially_copyable(T));
  wipe(ByteView(reinterpret_cast<uint8_t*>(&object), sizeof object));
}

ConstByteView bytes_of(StringView text) { return ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()); }

bool same_bytes(ConstByteView a, ConstByteView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i]) return false;
  return true;
}

ConstByteView strip_zeros(ConstByteView v) {
  uint64_t skip = 0;
  while (skip < v.size() && v[skip] == 0) ++skip;
  return v.subview(skip);
}

// `value` right-aligned in `out` (zeros in front). False if it does not fit.
bool pad_left(ConstByteView value, ByteView out) {
  value = strip_zeros(value);
  if (value.size() > out.size()) return false;
  out.fill(0);
  out.subview(out.size() - value.size()).copy_from(value);
  return true;
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
// Exactly out.size() bytes from 2 * out.size() hex digits.
bool unhex(StringView text, ByteView out) {
  if (text.size() != out.size() * 2) return false;
  for (uint64_t i = 0; i < out.size(); ++i) {
    const int high = hex_digit(text[2 * i]), low = hex_digit(text[2 * i + 1]);
    if (high < 0 || low < 0) return false;
    out[i] = static_cast<uint8_t>(high * 16 + low);
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------ PEM

struct Pem {
  StringView label;      // "OPENSSH PRIVATE KEY"
  StringView headers;    // the RFC 1421 header lines before the base64, if any
  StringView body;       // the base64 lines
  bool legacy_encrypted = false;   // RFC 1421 headers with "Proc-Type: 4,ENCRYPTED"
};

// The first PEM block of `text`. False if there is none that is whole.
bool find_pem(StringView text, Pem* out) {
  static constexpr StringView kBegin("-----BEGIN "), kDashes("-----"), kEnd("-----END ");
  const uint64_t begin = text.find(kBegin);
  if (begin == StringView::npos) return false;
  const uint64_t label_at = begin + kBegin.size();
  const uint64_t label_end = text.find(kDashes, label_at);
  if (label_end == StringView::npos || label_end - label_at > 64) return false;
  out->label = text.substr(label_at, label_end - label_at);
  for (char c : out->label)
    if (c == '\n' || c == '\r') return false;
  const uint64_t body_at = label_end + kDashes.size();
  const uint64_t end = text.find(kEnd, body_at);
  if (end == StringView::npos) return false;
  // The END line must name the same label.
  const StringView tail = text.substr(end + kEnd.size());
  if (!tail.starts_with(out->label) || !tail.substr(out->label.size()).starts_with(kDashes)) return false;
  StringView body = text.substr(body_at, end - body_at);
  // RFC 1421 headers ("Name: value" lines, then an empty line) come before the base64 of the old encrypted files.
  out->legacy_encrypted = false;
  out->headers = StringView();
  if (body.contains(':')) {
    uint64_t blank = body.find(StringView("\n\n"));
    uint64_t skip = 2;
    const uint64_t blank_crlf = body.find(StringView("\r\n\r\n"));
    if (blank_crlf != StringView::npos && (blank == StringView::npos || blank_crlf < blank)) {
      blank = blank_crlf;
      skip = 4;
    }
    if (blank == StringView::npos) return false;
    out->headers = body.substr(0, blank);
    out->legacy_encrypted = out->headers.contains(StringView("ENCRYPTED"));
    body = body.substr(blank + skip);
  }
  out->body = body;
  return true;
}

// Decodes base64 into `out` (reserved first: it may hold a private key).
[[nodiscard]] Status decode_base64(StringView body, SecretBuffer* out) {
  if (body.size() > kMaxFile) [[unlikely]] return Status::Corrupt;
  const uint64_t capacity = body.size() / 4 * 3 + 3;
  if (!out->bytes.put_zeros(capacity)) [[unlikely]] return Status::OutOfMemory;
  const int64_t length = base64_decode(body.data(), body.size(), out->bytes.writable_view().data(), capacity);
  if (length <= 0) [[unlikely]] return Status::Corrupt;
  wipe(out->bytes.writable_view().subview(static_cast<uint64_t>(length)));
  out->bytes.truncate(static_cast<uint64_t>(length));
  return Status::Ok;
}

// The lines of a text, whatever ends them (LF, CR LF or CR).
struct Lines {
  explicit Lines(StringView t) : text(t) {}
  bool next(StringView* line) {
    if (at >= text.size()) return false;
    uint64_t end = at;
    while (end < text.size() && text[end] != '\n' && text[end] != '\r') ++end;
    *line = text.substr(at, end - at);
    if (end < text.size()) end += (text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n') ? 2 : 1;
    at = end;
    return true;
  }
  StringView text;
  uint64_t at = 0;
};

// The value of a "Name: value" line if `line` has that name.
bool header_value(StringView line, StringView name, StringView* value) {
  if (!line.starts_with(name) || line.size() < name.size() + 1 || line[name.size()] != ':') return false;
  *value = line.substr(name.size() + 1).trimmed();
  return true;
}

bool parse_decimal(StringView text, uint32_t* out) {
  if (text.empty() || text.size() > 10) return false;
  uint64_t value = 0;
  for (char c : text) {
    if (static_cast<uint32_t>(c - '0') >= 10) return false;
    value = value * 10 + static_cast<uint32_t>(c - '0');
  }
  if (value > 0xFFFFFFFFull) return false;
  *out = static_cast<uint32_t>(value);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------ DER

// A reader of DER elements (definite lengths of up to four bytes). In error after the first thing that does not fit.
class Der {
 public:
  explicit Der(ConstByteView in) : in_(in) {}
  bool ok() const { return ok_; }
  bool empty() const { return !ok_ || in_.empty(); }
  uint8_t peek_tag() const { return ok_ && !in_.empty() ? in_[0] : 0; }
  // The contents of the next element, which must have `tag`.
  ConstByteView take(uint8_t tag) {
    if (!ok_ || in_.size() < 2 || in_[0] != tag) return fail();
    uint64_t length = in_[1], at = 2;
    if (length & 0x80) {
      const uint64_t count = length & 0x7F;
      if (count == 0 || count > 4 || in_.size() < 2 + count) return fail();
      length = 0;
      for (uint64_t i = 0; i < count; ++i) length = (length << 8) | in_[2 + i];
      at = 2 + count;
    }
    if (length > in_.size() - at) return fail();
    const ConstByteView content = in_.subview(at, length);
    in_ = in_.subview(at + length);
    return content;
  }
  // A non-negative INTEGER's magnitude (leading zero bytes dropped).
  ConstByteView integer() {
    ConstByteView v = take(0x02);
    if (!ok_ || v.empty() || (v[0] & 0x80)) return fail();
    return strip_zeros(v);
  }
  // A non-negative INTEGER that fits 64 bits (a version, an iteration count); the reader goes into error for anything else.
  uint64_t number() {
    const ConstByteView v = integer();
    if (!ok_ || v.size() > 8) {
      fail();
      return ~uint64_t{0};
    }
    uint64_t value = 0;
    for (uint8_t b : v) value = (value << 8) | b;
    return value;
  }
  // A small INTEGER (a version number); 0xFFFFFFFF with the reader in error for anything else.
  uint32_t small_integer() {
    const uint64_t value = number();
    if (!ok_ || value > 0xFFFF) {
      fail();
      return 0xFFFFFFFFu;
    }
    return static_cast<uint32_t>(value);
  }

 private:
  ConstByteView fail() {
    ok_ = false;
    return ConstByteView();
  }
  ConstByteView in_;
  bool ok_ = true;
};

constexpr uint8_t kOidRsa[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};   // 1.2.840.113549.1.1.1 rsaEncryption
constexpr uint8_t kOidDsa[] = {0x2A, 0x86, 0x48, 0xCE, 0x38, 0x04, 0x01};               // 1.2.840.10040.4.1 id-dsa
constexpr uint8_t kOidEcPublicKey[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};       // 1.2.840.10045.2.1
constexpr uint8_t kOidEd25519[] = {0x2B, 0x65, 0x70};                                   // 1.3.101.112
constexpr uint8_t kOidP256[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};        // 1.2.840.10045.3.1.7
constexpr uint8_t kOidP384[] = {0x2B, 0x81, 0x04, 0x00, 0x22};                          // 1.3.132.0.34
constexpr uint8_t kOidP521[] = {0x2B, 0x81, 0x04, 0x00, 0x23};                          // 1.3.132.0.35
// PKCS #5 (RFC 8018) and PKCS #12 (RFC 7292) password based encryption.
constexpr uint8_t kOidPbes2[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0D};           // 1.2.840.113549.1.5.13
constexpr uint8_t kOidPbkdf2[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0C};          // 1.2.840.113549.1.5.12
constexpr uint8_t kOidPbeMd5Des[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x03};       // 1.2.840.113549.1.5.3 pbeWithMD5AndDES-CBC
constexpr uint8_t kOidPbeSha1Des[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0A};      // 1.2.840.113549.1.5.10 pbeWithSHA1AndDES-CBC
constexpr uint8_t kOidPbeSha3Des[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x0C, 0x01, 0x03};   // 1.2.840.113549.1.12.1.3 pbeWithSHAAnd3-KeyTripleDES-CBC
constexpr uint8_t kOidPbeSha2Des[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x0C, 0x01, 0x04};   // 1.2.840.113549.1.12.1.4 pbeWithSHAAnd2-KeyTripleDES-CBC
constexpr uint8_t kOidHmacPrefix[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x02};                  // 1.2.840.113549.2.x: 7 SHA-1, 8 SHA-224, 9 SHA-256, 10 SHA-384, 11 SHA-512
constexpr uint8_t kOidScrypt[] = {0x2B, 0x06, 0x01, 0x04, 0x01, 0xDA, 0x47, 0x04, 0x0B};          // 1.3.6.1.4.1.11591.4.11
constexpr uint8_t kOidAesPrefix[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01};             // 2.16.840.1.101.3.4.1.x: 2, 22, 42 the CBC modes
constexpr uint8_t kOidDesEde3Cbc[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x03, 0x07};            // 1.2.840.113549.3.7
constexpr uint8_t kOidDesCbc[] = {0x2B, 0x0E, 0x03, 0x02, 0x07};                                  // 1.3.14.3.2.7

// ---------------------------------------------------------------------------------------------------------------------------- key types

using Kind = SshPrivateKey::Kind;

struct TypeInfo {
  Kind kind;
  const char* plain;
  const char* certificate;
};
constexpr TypeInfo kTypes[] = {
    {Kind::Ed25519, "ssh-ed25519", "ssh-ed25519-cert-v01@openssh.com"},
    {Kind::Rsa, "ssh-rsa", "ssh-rsa-cert-v01@openssh.com"},
    {Kind::EcdsaP256, "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp256-cert-v01@openssh.com"},
    {Kind::EcdsaP384, "ecdsa-sha2-nistp384", "ecdsa-sha2-nistp384-cert-v01@openssh.com"},
    {Kind::EcdsaP521, "ecdsa-sha2-nistp521", "ecdsa-sha2-nistp521-cert-v01@openssh.com"},
    {Kind::Dsa, "ssh-dss", "ssh-dss-cert-v01@openssh.com"},
    {Kind::SkEd25519, "sk-ssh-ed25519@openssh.com", "sk-ssh-ed25519-cert-v01@openssh.com"},
    {Kind::SkEcdsaP256, "sk-ecdsa-sha2-nistp256@openssh.com", "sk-ecdsa-sha2-nistp256-cert-v01@openssh.com"},
};
constexpr char kCertificateSuffix[] = "-cert-v01@openssh.com";
constexpr char kRsaSha256[] = "rsa-sha2-256", kRsaSha512[] = "rsa-sha2-512", kRsaSha256Cert[] = "rsa-sha2-256-cert-v01@openssh.com",
               kRsaSha512Cert[] = "rsa-sha2-512-cert-v01@openssh.com";

const TypeInfo& type_of(Kind kind) {
  for (const TypeInfo& t : kTypes)
    if (t.kind == kind) return t;
  return kTypes[0];   // (every kind is in the table)
}
const TypeInfo* type_by_plain(StringView name) {
  for (const TypeInfo& t : kTypes)
    if (name.equals(StringView(t.plain))) return &t;
  return nullptr;
}
const TypeInfo* type_by_certificate(StringView name) {
  for (const TypeInfo& t : kTypes)
    if (name.equals(StringView(t.certificate))) return &t;
  return nullptr;
}

struct CurveInfo {
  Kind kind;
  EcCurve curve;
  HashKind hash;
  const char* name;
  ConstByteView oid;
};
const CurveInfo kCurves[] = {
    {Kind::EcdsaP256, EcCurve::P256, HashKind::Sha256, "nistp256", ConstByteView(kOidP256)},
    {Kind::EcdsaP384, EcCurve::P384, HashKind::Sha384, "nistp384", ConstByteView(kOidP384)},
    {Kind::EcdsaP521, EcCurve::P521, HashKind::Sha512, "nistp521", ConstByteView(kOidP521)},
};
const CurveInfo* curve_of(Kind kind) {
  if (kind == Kind::SkEcdsaP256) return &kCurves[0];
  for (const CurveInfo& c : kCurves)
    if (c.kind == kind) return &c;
  return nullptr;
}
const CurveInfo* curve_by_oid(ConstByteView oid) {
  for (const CurveInfo& c : kCurves)
    if (same_bytes(oid, c.oid)) return &c;
  return nullptr;
}

// The public numbers of a key, as views into the blob they were read from.
struct PublicFields {
  const TypeInfo* type = nullptr;
  ConstByteView a, b, c, d;   // Ed25519: the key. RSA: e, n. ECDSA: the point. DSA: p, q, g, y. (Numbers without leading zeros.)
  StringView application;     // security keys
};

// Reads a key type's public fields (what follows the type's name in a public key blob, and the nonce in a certificate).
bool read_public_fields(const TypeInfo& type, SshReader& r, PublicFields* out) {
  out->type = &type;
  switch (type.kind) {
    case Kind::Ed25519:
    case Kind::SkEd25519:
      out->a = r.string(32);
      if (out->a.size() != 32) return false;
      break;
    case Kind::Rsa:
      out->a = r.mpint(16);
      out->b = r.mpint(kRsaMaxBytes + 1);
      if (out->a.empty() || out->b.empty()) return false;
      break;
    case Kind::EcdsaP256:
    case Kind::EcdsaP384:
    case Kind::EcdsaP521:
    case Kind::SkEcdsaP256: {
      const StringView name = r.text(32);
      out->a = r.string(kMaxEcPoint);
      const CurveInfo* curve = curve_of(type.kind);
      if (!r.ok() || !name.equals(StringView(curve->name)) || out->a.size() != ec_point_size(curve->curve)) return false;
      break;
    }
    case Kind::Dsa:
      out->a = r.mpint(kFfcMaxBytes + 1);
      out->b = r.mpint(kDsaMaxGroupBytes + 1);
      out->c = r.mpint(kFfcMaxBytes + 1);
      out->d = r.mpint(kFfcMaxBytes + 1);
      if (out->a.empty() || out->b.empty() || out->c.empty() || out->d.empty()) return false;
      break;
  }
  if (type.kind == Kind::SkEd25519 || type.kind == Kind::SkEcdsaP256) {
    out->application = r.text(1024);
    if (out->application.empty()) return false;
  }
  return r.ok();
}

// A plain public key blob taken apart. False for a type that is not known (*known says which) or a blob that is not whole.
bool read_public_blob(ConstByteView blob, PublicFields* out, bool* known) {
  SshReader r(blob);
  const StringView name = r.text(64);
  const TypeInfo* type = r.ok() ? type_by_plain(name) : nullptr;
  *known = type != nullptr;
  if (!type) return false;
  return read_public_fields(*type, r, out) && r.remaining() == 0;
}

// The plain public key blob of the fields.
void write_public_blob(const PublicFields& f, SshWriter& w) {
  w.string(f.type->plain);
  switch (f.type->kind) {
    case Kind::Ed25519:
    case Kind::SkEd25519:
      w.string(f.a);
      break;
    case Kind::Rsa:
      w.mpint(f.a);
      w.mpint(f.b);
      break;
    case Kind::EcdsaP256:
    case Kind::EcdsaP384:
    case Kind::EcdsaP521:
    case Kind::SkEcdsaP256:
      w.string(curve_of(f.type->kind)->name);
      w.string(f.a);
      break;
    case Kind::Dsa:
      w.mpint(f.a);
      w.mpint(f.b);
      w.mpint(f.c);
      w.mpint(f.d);
      break;
  }
  if (f.type->kind == Kind::SkEd25519 || f.type->kind == Kind::SkEcdsaP256) w.string(f.application);
}

// ------------------------------------------------------------------------------------------------------------------- signature checking

enum class Verdict : uint8_t { Valid, Invalid, UnknownKeyType };

// What an authenticator signs for a security key (PROTOCOL.u2f): SHA-256(application) || flags || counter || SHA-256(data).
void sk_signed_message(StringView application, uint8_t flags, uint32_t counter, ConstByteView data, uint8_t out[69]) {
  hash(HashKind::Sha256, bytes_of(application), out);
  out[32] = flags;
  out[33] = static_cast<uint8_t>(counter >> 24);
  out[34] = static_cast<uint8_t>(counter >> 16);
  out[35] = static_cast<uint8_t>(counter >> 8);
  out[36] = static_cast<uint8_t>(counter);
  hash(HashKind::Sha256, data, out + 37);
}

// (mpint r, mpint s) checked as an ECDSA signature of `digest`.
bool ecdsa_pair_valid(const CurveInfo& curve, ConstByteView point, ConstByteView pair, const uint8_t* digest, uint32_t digest_size) {
  SshReader rs(pair);
  const ConstByteView r = rs.mpint(kMaxEcField + 1), s = rs.mpint(kMaxEcField + 1);
  const uint32_t size = ec_field_size(curve.curve);
  uint8_t padded[2 * kMaxEcField];
  if (!rs.ok() || rs.remaining() != 0 || !pad_left(r, ByteView(padded, size)) || !pad_left(s, ByteView(padded + size, size))) return false;
  return ecdsa_verify(curve.curve, point, digest, digest_size, ConstByteView(padded, size), ConstByteView(padded + size, size));
}

Verdict check_signature(ConstByteView public_key_blob, ConstByteView signature_blob, ConstByteView data) {
  PublicFields key;
  bool known = false;
  if (!read_public_blob(public_key_blob, &key, &known)) return known ? Verdict::Invalid : Verdict::UnknownKeyType;
  SshReader sig(signature_blob);
  const StringView format = sig.text(64);
  if (!sig.ok()) return Verdict::Invalid;
  uint8_t digest[kMaxHashSize];
  bool valid = false;
  switch (key.type->kind) {
    case Kind::Ed25519: {
      const ConstByteView s = sig.string(64);
      valid = sig.ok() && sig.remaining() == 0 && format.equals("ssh-ed25519") && s.size() == 64 && ed25519_verify(key.a.data(), data, s.data());
      break;
    }
    case Kind::Rsa: {
      const ConstByteView s = strip_zeros(sig.string(kRsaMaxBytes));
      const bool sha512 = format.equals(kRsaSha512), sha256 = format.equals(kRsaSha256);
      if (!sig.ok() || sig.remaining() != 0 || (!sha512 && !sha256 && !format.equals("ssh-rsa")) || s.size() > key.b.size()) break;
      const HashKind kind = sha512 ? HashKind::Sha512 : sha256 ? HashKind::Sha256 : HashKind::Sha1;
      hash(kind, data, digest);
      // (A signature is as long as the modulus; some implementations drop its leading zero bytes.)
      uint8_t padded[kRsaMaxBytes];
      const ByteView whole(padded, key.b.size());
      valid = pad_left(s, whole) && rsa_verify(RsaPadding::Pkcs1V15, kind, key.b, key.a, digest, whole);
      break;
    }
    case Kind::EcdsaP256:
    case Kind::EcdsaP384:
    case Kind::EcdsaP521: {
      const CurveInfo& curve = *curve_of(key.type->kind);
      const ConstByteView pair = sig.string(2 * (kMaxEcField + 5));
      if (!sig.ok() || sig.remaining() != 0 || !format.equals(StringView(key.type->plain))) break;
      hash(curve.hash, data, digest);
      valid = ecdsa_pair_valid(curve, key.a, pair, digest, hash_size(curve.hash));
      break;
    }
    case Kind::Dsa: {
      // RFC 4253 section 6.6: r and s as two 160 bit numbers, no lengths.
      const ConstByteView s = sig.string(40);
      if (!sig.ok() || sig.remaining() != 0 || !format.equals("ssh-dss") || s.size() != 40 || key.b.size() != 20 || key.c.size() > key.a.size() || key.a.size() < 64) break;
      uint8_t g[kFfcMaxBytes];
      const ByteView g_padded(g, key.a.size());
      if (!pad_left(key.c, g_padded)) break;
      hash(HashKind::Sha1, data, digest);
      valid = dsa_verify(DsaDomain{key.a, key.b, g_padded}, key.d, ConstByteView(digest, 20), s);
      break;
    }
    case Kind::SkEd25519:
    case Kind::SkEcdsaP256: {
      const ConstByteView s = sig.string(256);
      const uint8_t flags = sig.u8();
      const uint32_t counter = sig.u32();
      if (!sig.ok() || sig.remaining() != 0 || !format.equals(StringView(key.type->plain))) break;
      uint8_t message[69];
      sk_signed_message(key.application, flags, counter, data, message);
      if (key.type->kind == Kind::SkEd25519) {
        valid = s.size() == 64 && ed25519_verify(key.a.data(), ConstByteView(message, 69), s.data());
      } else {
        hash(HashKind::Sha256, ConstByteView(message, 69), digest);
        valid = ecdsa_pair_valid(kCurves[0], key.a, s, digest, 32);
      }
      break;
    }
  }
  return valid ? Verdict::Valid : Verdict::Invalid;
}

// --------------------------------------------------------------------------------------------------------------------------- certificates

struct CertificateParts {
  const TypeInfo* type = nullptr;
  PublicFields fields;            // the certified key
  SshCertificate info;
  ConstByteView signed_part;      // everything before the signature
  ConstByteView signature;
};

// Whether `packed` is whole strings, `per_entry` of them at a time.
bool packed_strings_whole(ConstByteView packed, uint32_t per_entry) {
  SshReader r(packed);
  while (r.ok() && r.remaining() != 0)
    for (uint32_t i = 0; i < per_entry; ++i) r.string(1u << 16);
  return r.ok();
}

// Takes a certificate blob apart (PROTOCOL.certkeys). Its signature is not looked at.
[[nodiscard]] Status read_certificate(ConstByteView blob, CertificateParts* out) {
  SshReader r(blob);
  const StringView name = r.text(64);
  if (!r.ok()) [[unlikely]] return Status::Corrupt;
  out->type = type_by_certificate(name);
  if (!out->type) return name.ends_with(StringView(kCertificateSuffix)) ? Status::Unsupported : Status::Corrupt;   // (ssh-ed448-cert-v01@openssh.com, ...)
  r.string(1024);   // the nonce
  if (!r.ok() || !read_public_fields(*out->type, r, &out->fields)) [[unlikely]] return Status::Corrupt;
  SshCertificate& info = out->info;
  info.serial = r.u64();
  info.type = r.u32();
  info.key_id = r.text(1u << 16);
  info.principals = r.string(1u << 18);
  info.valid_after = r.u64();
  info.valid_before = r.u64();
  info.critical_options = r.string(1u << 18);
  info.extensions = r.string(1u << 18);
  r.string(1u << 16);   // reserved
  info.signature_key = r.string(1u << 16);
  out->signed_part = blob.first(r.ok() ? r.position() : 0);
  out->signature = r.string(1u << 16);
  if (!r.ok() || r.remaining() != 0) [[unlikely]] return Status::Corrupt;
  if (info.type != SshCertificate::kUser && info.type != SshCertificate::kHost) [[unlikely]] return Status::Corrupt;
  if (!packed_strings_whole(info.principals, 1) || !packed_strings_whole(info.critical_options, 2) || !packed_strings_whole(info.extensions, 2)) [[unlikely]] {
    return Status::Corrupt;
  }
  return Status::Ok;
}

// Checks that `blob` is a user certificate for the key `plain_public`, signed by the authority it names.
[[nodiscard]] Status check_certificate(ConstByteView blob, ConstByteView plain_public, allocators::IAllocator& allocator) {
  CertificateParts parts;
  const Status s = read_certificate(blob, &parts);
  if (s != Status::Ok) return s;
  // The authority's signature first: a certificate that is not what its authority signed says nothing at all.
  const Verdict verdict = check_signature(parts.info.signature_key, parts.signature, parts.signed_part);
  if (verdict == Verdict::UnknownKeyType) return Status::Unsupported;
  if (verdict != Verdict::Valid) return Status::Corrupt;
  ByteBuffer certified(allocator);
  SshWriter w(&certified);
  write_public_blob(parts.fields, w);
  if (!w.ok()) [[unlikely]] return Status::OutOfMemory;
  if (!same_bytes(certified.view(), plain_public)) return Status::InvalidArgument;
  if (parts.info.type != SshCertificate::kUser) return Status::AccessDenied;
  return Status::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------- symmetric ciphers

void put_le32(ByteView out, uint64_t at, uint32_t v) {
  out[at] = static_cast<uint8_t>(v);
  out[at + 1] = static_cast<uint8_t>(v >> 8);
  out[at + 2] = static_cast<uint8_t>(v >> 16);
  out[at + 3] = static_cast<uint8_t>(v >> 24);
}

// AES in counter mode (NIST SP 800-38A 6.5) with a 16 byte big endian counter, in place.
void aes_ctr(const Aes& aes, const uint8_t iv[16], ByteView data) {
  uint8_t counter[16], stream[16];
  ByteView(counter, 16).copy_from(ConstByteView(iv, 16));
  uint32_t used = 16;
  for (uint8_t& b : data) {
    if (used == 16) {
      aes.encrypt_block(counter, stream);
      for (int i = 15; i >= 0; --i)
        if (++counter[i] != 0) break;
      used = 0;
    }
    b ^= stream[used++];
  }
  wipe(ByteView(stream, 16));
}

// The block ciphers key files are encrypted with in CBC mode. (Triple DES with an 8 byte key is single DES, with 16 bytes two-key.)
enum class BlockCipher : uint8_t { Aes, TripleDes };
struct CbcCipher {
  BlockCipher cipher;
  uint8_t key, block;
};

// CBC decryption in place over whole blocks. False for a key, IV or data size that does not fit the cipher.
[[nodiscard]] bool cbc_decrypt(const CbcCipher& spec, ConstByteView key, ConstByteView iv, ByteView data) {
  if (key.size() != spec.key || iv.size() != spec.block || data.size() % spec.block != 0) [[unlikely]] return false;
  if (spec.cipher == BlockCipher::Aes) {
    Aes aes;
    const bool ok = aes.set_key(key);
    if (ok) aes.cbc(iv.data(), data, true);
    wipe_object(aes);   // (its round keys: plain integers)
    return ok;
  }
  TripleDes des;
  const bool ok = des.set_key(key);
  if (ok) {
    // From the last block to the first, so that each block's predecessor is still ciphertext when it is needed.
    uint8_t plain[8];
    for (uint64_t at = data.size(); at >= 8; at -= 8) {
      const ByteView block = data.subview(at - 8, 8);
      des.decrypt_block(block.data(), plain);
      const ConstByteView chain = at >= 16 ? ConstByteView(data.subview(at - 16, 8)) : iv;
      for (uint32_t i = 0; i < 8; ++i) block[i] = plain[i] ^ chain[i];
    }
    wipe(ByteView(plain, 8));
  }
  wipe_object(des);   // (its subkeys: plain integers)
  return ok;
}

// The length of `data` without its PKCS #7 padding (RFC 5652 section 6.3). False if the padding is not one.
bool unpadded_length(ConstByteView data, uint32_t block, uint64_t* length) {
  if (data.empty() || data.size() % block != 0) return false;
  const uint8_t pad = data[data.size() - 1];
  if (pad == 0 || pad > block) return false;
  uint8_t wrong = 0;
  for (uint64_t i = data.size() - pad; i < data.size(); ++i) wrong |= data[i] ^ pad;
  if (wrong) return false;
  *length = data.size() - pad;
  return true;
}

struct CipherInfo {
  const char* name;
  uint8_t key, iv, block, tag;
  enum Mode : uint8_t { Ctr, Cbc, Gcm, ChaCha, TripleDesCbc } mode;
};
constexpr CipherInfo kCipherTable[] = {
    {"aes256-ctr", 32, 16, 16, 0, CipherInfo::Ctr},        {"aes192-ctr", 24, 16, 16, 0, CipherInfo::Ctr},
    {"aes128-ctr", 16, 16, 16, 0, CipherInfo::Ctr},        {"aes256-cbc", 32, 16, 16, 0, CipherInfo::Cbc},
    {"aes192-cbc", 24, 16, 16, 0, CipherInfo::Cbc},        {"aes128-cbc", 16, 16, 16, 0, CipherInfo::Cbc},
    {"aes256-gcm@openssh.com", 32, 12, 16, 16, CipherInfo::Gcm}, {"aes128-gcm@openssh.com", 16, 12, 16, 16, CipherInfo::Gcm},
    {"chacha20-poly1305@openssh.com", 64, 0, 8, 16, CipherInfo::ChaCha},
    {"3des-cbc", 24, 8, 8, 0, CipherInfo::TripleDesCbc},
};
const CipherInfo* cipher_by_name(StringView name) {
  for (const CipherInfo& c : kCipherTable)
    if (name.equals(StringView(c.name))) return &c;
  return nullptr;
}

// The ciphers of "DEK-Info:" (OpenSSL's names).
struct PemCipher {
  const char* name;
  CbcCipher cipher;
};
constexpr PemCipher kPemCiphers[] = {
    {"AES-128-CBC", {BlockCipher::Aes, 16, 16}},     {"AES-192-CBC", {BlockCipher::Aes, 24, 16}},      {"AES-256-CBC", {BlockCipher::Aes, 32, 16}},
    {"DES-EDE3-CBC", {BlockCipher::TripleDes, 24, 8}}, {"DES-EDE-CBC", {BlockCipher::TripleDes, 16, 8}}, {"DES-CBC", {BlockCipher::TripleDes, 8, 8}},
};

constexpr char kOpenSshMagic[] = "openssh-key-v1";   // (with its terminating zero: 15 bytes)
constexpr uint64_t kOpenSshMagicSize = 15;
constexpr char kPuttyMagic[] = "PuTTY-User-Key-File-";

// A passphrase as PKCS #12 wants it: UTF-16, big endian, two zero bytes at the end. Text that is not UTF-8 is taken byte by byte (as
// ISO 8859-1), which is what OpenSSL does with it.
[[nodiscard]] bool to_bmp_string(StringView passphrase, SecretBuffer* out) {
  if (!out->bytes.reserve_more(passphrase.size() * 2 + 2)) [[unlikely]] return false;
  const ConstByteView in = bytes_of(passphrase);
  bool utf8 = true;
  for (uint64_t i = 0; i < in.size() && utf8;) {
    const uint8_t lead = in[i];
    const uint32_t extra = lead < 0x80 ? 0 : (lead & 0xE0) == 0xC0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : (lead & 0xF8) == 0xF0 ? 3 : 4;
    if (extra == 4 || in.size() - i <= extra) {
      utf8 = false;
      break;
    }
    uint32_t code = extra == 0 ? lead : lead & (0x3F >> extra);
    for (uint32_t k = 1; k <= extra; ++k) {
      utf8 = utf8 && (in[i + k] & 0xC0) == 0x80;
      code = (code << 6) | (in[i + k] & 0x3F);
    }
    static constexpr uint32_t kSmallest[4] = {0, 0x80, 0x800, 0x10000};
    utf8 = utf8 && code >= kSmallest[extra] && code <= 0x10FFFF && (code < 0xD800 || code > 0xDFFF);
    if (!utf8) break;
    if (code >= 0x10000) {
      const uint32_t v = code - 0x10000, high = 0xD800 + (v >> 10), low = 0xDC00 + (v & 0x3FF);
      const uint8_t pair[4] = {static_cast<uint8_t>(high >> 8), static_cast<uint8_t>(high), static_cast<uint8_t>(low >> 8), static_cast<uint8_t>(low)};
      if (!out->bytes.append(ConstByteView(pair, 4))) [[unlikely]] return false;
    } else {
      const uint8_t unit[2] = {static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code)};
      if (!out->bytes.append(ConstByteView(unit, 2))) [[unlikely]] return false;
    }
    i += extra + 1;
  }
  if (!utf8) {
    wipe(out->bytes.writable_view());
    out->bytes.clear();
    for (uint8_t b : in) {
      const uint8_t unit[2] = {0, b};
      if (!out->bytes.append(ConstByteView(unit, 2))) [[unlikely]] return false;
    }
  }
  const uint8_t end[2] = {0, 0};
  return out->bytes.append(ConstByteView(end, 2));
}

// Whether `d` undoes `e` modulo the prime: 2^(e d) = 2. True for every private exponent that belongs to e (whichever of the two usual
// ways it was computed), and for a wrong one only by an accident of about one in the prime's size.
bool rsa_exponent_fits(ConstByteView prime, ConstByteView e, ConstByteView d) {
  MontRsaPrime m;
  MontRsaPrime::Num two, x;
  const uint8_t two_bytes[1] = {2};
  if (!m.init(prime) || !m.load(ConstByteView(two_bytes, 1), &two)) return false;
  m.to_mont(two, &two);
  m.pow(two, e, &x);
  m.pow_secret(x, d, &x);
  const bool fits = x == two;
  wipe_object(x);   // (plain integers)
  return fits;
}
// Whether `inverse` q = 1 modulo p (OpenSSH's iqmp, PKCS #1's coefficient).
bool rsa_coefficient_fits(ConstByteView p, ConstByteView q, ConstByteView inverse) {
  MontRsaPrime m;
  MontRsaPrime::Num a, b;
  if (!m.init(p)) return false;
  m.reduce(q, &a);
  m.reduce(inverse, &b);
  m.to_mont(a, &a);
  m.to_mont(b, &b);
  m.mul(a, b, &a);
  const bool fits = a == m.one();
  wipe_object(a);
  wipe_object(b);
  return fits;
}

}  // namespace

// Builds a key from the numbers of a file (a friend of SshPrivateKey; everything a parser hands it is checked here).
struct SshKeyReader {
  allocators::IAllocator& allocator;
  SharedPointer<SshPrivateKey> key;

  [[nodiscard]] Status begin() {
    key = SharedPointer<SshPrivateKey>::make(allocator, allocator);
    return key ? Status::Ok : Status::OutOfMemory;
  }

  [[nodiscard]] Status ed25519(ConstByteView seed, ConstByteView expected_public) {
    if (seed.size() != 32) [[unlikely]] return Status::Corrupt;
    uint8_t derived[32];
    ed25519_public_key(seed.data(), derived);
    if (!expected_public.empty() && !same_bytes(expected_public, ConstByteView(derived, 32))) [[unlikely]] return Status::Corrupt;
    key->kind_ = Kind::Ed25519;
    key->bits_ = 256;
    SshWriter w(&key->public_);
    w.string("ssh-ed25519");
    w.string(ConstByteView(derived, 32));
    if (!w.ok() || !key->secret_.reserve_more(32) || !key->secret_.append(seed)) [[unlikely]] return Status::OutOfMemory;
    return Status::Ok;
  }

  // `scalar` is the private number's magnitude; `point` the public point (04 | X | Y), or empty to have it computed.
  [[nodiscard]] Status ecdsa(const CurveInfo& curve, ConstByteView scalar, ConstByteView point) {
    const uint32_t size = ec_field_size(curve.curve);
    scalar = strip_zeros(scalar);
    if (scalar.empty() || scalar.size() > size) [[unlikely]] return Status::Corrupt;
    if (!key->secret_.reserve_more(size) || !key->secret_.put_zeros(size - scalar.size()) || !key->secret_.append(scalar)) [[unlikely]] return Status::OutOfMemory;
    uint8_t derived[kMaxEcPoint];
    if (!ec_public_key(curve.curve, key->secret_.view().data(), derived)) [[unlikely]] return Status::Corrupt;   // (zero, or not below the order)
    const ConstByteView computed(derived, ec_point_size(curve.curve));
    if (!point.empty() && !same_bytes(point, computed)) [[unlikely]] return Status::Corrupt;
    key->kind_ = curve.kind;
    key->bits_ = curve.curve == EcCurve::P521 ? 521 : size * 8;
    SshWriter w(&key->public_);
    w.string(type_of(curve.kind).plain);
    w.string(curve.name);
    w.string(computed);
    return w.ok() ? Status::Ok : Status::OutOfMemory;
  }

  // Magnitudes, big endian. The exponents d, dp, dq and the coefficient are computed again from the primes (and n = p q is checked). The
  // file's own d and coefficient (q^-1 mod p), where it has them, must fit: they are what ties the public exponent, which nothing else
  // in the private part repeats, to the key.
  [[nodiscard]] Status rsa(ConstByteView n, ConstByteView e, ConstByteView p, ConstByteView q, ConstByteView d, ConstByteView coefficient) {
    const uint32_t bits = rsa_modulus_bits(n);
    if (n.empty() || e.empty() || p.empty() || q.empty()) [[unlikely]] return Status::Corrupt;
    if (bits < 1024 || bits > kRsaMaxBits || n.size() > kRsaMaxBytes || e.size() > 8 || p.size() > kRsaMaxBytes || q.size() > kRsaMaxBytes) [[unlikely]] {
      return Status::Unsupported;   // (OpenSSH refuses RSA keys under 1024 bits too)
    }
    const uint32_t ne = static_cast<uint32_t>(e.size()), nn = static_cast<uint32_t>(n.size()), np = static_cast<uint32_t>(p.size()),
                   nq = static_cast<uint32_t>(q.size());
    SecretBuffer partial(allocator);
    const uint64_t partial_size = uint64_t{kRsaBlobHeader} + ne + nn + np + nq;
    if (!partial.bytes.put_zeros(partial_size)) [[unlikely]] return Status::OutOfMemory;
    ByteView blob = partial.bytes.writable_view();
    put_le32(blob, 0, kRsaPrivateMagic);
    put_le32(blob, 4, bits);
    put_le32(blob, 8, ne);
    put_le32(blob, 12, nn);
    put_le32(blob, 16, np);
    put_le32(blob, 20, nq);
    blob.subview(kRsaBlobHeader, ne).copy_from(e);
    blob.subview(kRsaBlobHeader + ne, nn).copy_from(n);
    blob.subview(kRsaBlobHeader + ne + nn, np).copy_from(p);
    blob.subview(kRsaBlobHeader + ne + nn + np, nq).copy_from(q);
    const uint64_t full = rsa_full_blob_size(ne, nn, np, nq);
    if (!key->secret_.put_zeros(full)) [[unlikely]] return Status::OutOfMemory;
    if (!rsa_complete(partial.bytes.view(), key->secret_.writable_view())) [[unlikely]] return Status::Corrupt;   // n is not p q, or e has no inverse
    if (!d.empty() && (!rsa_exponent_fits(p, e, d) || !rsa_exponent_fits(q, e, d))) [[unlikely]] return Status::Corrupt;
    if (!coefficient.empty() && !rsa_coefficient_fits(p, q, coefficient)) [[unlikely]] return Status::Corrupt;
    if (!d.empty()) {
      // The file's own d is kept (signing uses the exponents modulo the primes): d modulo (p-1)(q-1) and d modulo their least common
      // multiple are both in use, and the key is handed on (to an agent) as it came.
      RsaKeyParts parts;
      if (!rsa_parse_blob(key->secret_.view(), &parts)) [[unlikely]] return Status::Corrupt;
      const uint64_t offset = static_cast<uint64_t>(parts.private_exponent.data() - key->secret_.view().data());
      if (!pad_left(strip_zeros(d), key->secret_.writable_view().subview(offset, parts.private_exponent.size()))) [[unlikely]] return Status::Corrupt;
    }
    key->kind_ = Kind::Rsa;
    key->bits_ = bits;
    SshWriter w(&key->public_);
    w.string("ssh-rsa");
    w.mpint(e);
    w.mpint(n);
    return w.ok() ? Status::Ok : Status::OutOfMemory;
  }

  // Magnitudes, big endian; `y` may be empty to have it computed. The protocol signs with SHA-1 and sends r and s as 160 bit numbers
  // (RFC 4253 section 6.6), so q must have 160 bits: a FIPS 186-3 key with a longer q has no SSH signature (Unsupported, as in OpenSSH).
  [[nodiscard]] Status dsa(ConstByteView p, ConstByteView q, ConstByteView g, ConstByteView y, ConstByteView x) {
    p = strip_zeros(p), q = strip_zeros(q), g = strip_zeros(g), y = strip_zeros(y), x = strip_zeros(x);
    if (p.empty() || q.empty() || g.empty() || x.empty()) [[unlikely]] return Status::Corrupt;
    const uint32_t bits = rsa_modulus_bits(p);
    if (rsa_modulus_bits(q) != 160 || bits < 512 || bits > kFfcMaxBits) [[unlikely]] return Status::Unsupported;
    if (!(p[p.size() - 1] & 1) || !(q[q.size() - 1] & 1) || g.size() > p.size() || y.size() > p.size() || x.size() > 20) [[unlikely]] return Status::Corrupt;
    const uint64_t size = p.size();
    if (!key->secret_.reserve_more(20) || !key->secret_.put_zeros(20 - x.size()) || !key->secret_.append(x)) [[unlikely]] return Status::OutOfMemory;
    const ConstByteView x20 = key->secret_.view();
    // 0 < x < q, 1 < g < p, g has order q (g^q = 1: both numbers are public), and y = g^x.
    bool below = false;
    for (uint32_t i = 0; i < 20; ++i) {
      if (x20[i] != q[i]) {
        below = x20[i] < q[i];
        break;
      }
    }
    uint8_t g_padded[kFfcMaxBytes], power[kFfcMaxBytes], one[kFfcMaxBytes] = {};
    const ByteView gp(g_padded, size), result(power, size);
    one[size - 1] = 1;
    if (!below || !pad_left(g, gp) || same_bytes(gp, ConstByteView(one, size)) || same_bytes(gp, p)) [[unlikely]] return Status::Corrupt;
    bool g_below = false;
    for (uint64_t i = 0; i < size; ++i) {
      if (gp[i] != p[i]) {
        g_below = gp[i] < p[i];
        break;
      }
    }
    if (!g_below || !ffc_pow(p, gp, q, false, result) || !same_bytes(result, ConstByteView(one, size))) [[unlikely]] return Status::Corrupt;
    if (!ffc_pow(p, gp, x20, true, result)) [[unlikely]] return Status::Corrupt;
    if (!y.empty() && !same_bytes(strip_zeros(result), y)) [[unlikely]] return Status::Corrupt;
    key->kind_ = Kind::Dsa;
    key->bits_ = bits;
    SshWriter w(&key->public_);
    w.string("ssh-dss");
    w.mpint(p);
    w.mpint(q);
    w.mpint(g);
    w.mpint(result);
    return w.ok() ? Status::Ok : Status::OutOfMemory;
  }

  // A security key: the public key (an Ed25519 key, or a P-256 point) and what the authenticator needs to find the private one.
  [[nodiscard]] Status security_key(Kind kind, ConstByteView public_key, StringView application, uint8_t flags, ConstByteView handle, ConstByteView reserved) {
    if (application.empty() || application.size() > 1024 || handle.empty() || handle.size() > 4096 || reserved.size() > 4096) [[unlikely]] return Status::Corrupt;
    if (kind == Kind::SkEd25519 ? public_key.size() != 32 : !ec_point_valid(EcCurve::P256, public_key)) [[unlikely]] return Status::Corrupt;
    key->kind_ = kind;
    key->bits_ = 256;
    key->sk_flags_ = flags;
    SshWriter w(&key->public_);
    w.string(type_of(kind).plain);
    if (kind == Kind::SkEcdsaP256) w.string("nistp256");
    w.string(public_key);
    w.string(application);
    if (!w.ok() || !key->secret_.append(handle) || !key->sk_reserved_.append(reserved)) [[unlikely]] return Status::OutOfMemory;
    return Status::Ok;
  }

  // PKCS #1 RSAPrivateKey (RFC 8017 A.1.2).
  [[nodiscard]] Status pkcs1(ConstByteView der) {
    Der outer(der);
    Der in(outer.take(0x30));
    const uint32_t version = in.small_integer();
    const ConstByteView n = in.integer(), e = in.integer(), d = in.integer(), p = in.integer(), q = in.integer();
    in.integer();   // dp
    in.integer();   // dq
    const ConstByteView coefficient = in.integer();
    if (!outer.ok() || !in.ok()) [[unlikely]] return Status::Corrupt;
    if (version != 0) [[unlikely]] return Status::Unsupported;   // (1: more than two primes)
    return rsa(n, e, p, q, d, coefficient);
  }

  // OpenSSL's DSAPrivateKey ("DSA PRIVATE KEY"): version 0, p, q, g, y, x.
  [[nodiscard]] Status dsa_pem(ConstByteView der) {
    Der outer(der);
    Der in(outer.take(0x30));
    const uint32_t version = in.small_integer();
    const ConstByteView p = in.integer(), q = in.integer(), g = in.integer(), y = in.integer(), x = in.integer();
    if (!outer.ok() || !in.ok() || version != 0 || !in.empty() || !outer.empty() || y.empty()) [[unlikely]] return Status::Corrupt;
    return dsa(p, q, g, y, x);
  }

  // SEC 1 ECPrivateKey (RFC 5915). `curve` is the one PKCS #8 named, if any.
  [[nodiscard]] Status sec1(ConstByteView der, const CurveInfo* curve) {
    Der outer(der);
    Der in(outer.take(0x30));
    const uint32_t version = in.small_integer();
    const ConstByteView scalar = in.take(0x04);
    ConstByteView point;
    if (in.peek_tag() == 0xA0) {
      Der parameters(in.take(0xA0));
      const ConstByteView oid = parameters.take(0x06);
      if (!parameters.ok()) [[unlikely]] return Status::Corrupt;
      const CurveInfo* named = curve_by_oid(oid);
      if (!named) [[unlikely]] return Status::Unsupported;   // a curve SSH has no name for
      if (curve && curve != named) [[unlikely]] return Status::Corrupt;
      curve = named;
    }
    if (in.peek_tag() == 0xA1) {
      Der wrapped(in.take(0xA1));
      const ConstByteView bits = wrapped.take(0x03);
      if (!wrapped.ok() || bits.size() < 2 || bits[0] != 0) [[unlikely]] return Status::Corrupt;
      point = bits.subview(1);
    }
    if (!outer.ok() || !in.ok() || version != 1) [[unlikely]] return Status::Corrupt;
    // Nothing else belongs in it. (A damaged tag would otherwise hide the public key, the one thing the private key is checked against.)
    if (!in.empty() || !outer.empty()) [[unlikely]] return Status::Corrupt;
    if (!curve) [[unlikely]] return Status::Unsupported;   // (no named curve: explicit parameters are not read)
    return ecdsa(*curve, scalar, point);
  }

  // PKCS #8 PrivateKeyInfo (RFC 5208) or OneAsymmetricKey (RFC 5958).
  [[nodiscard]] Status pkcs8(ConstByteView der) {
    Der outer(der);
    Der in(outer.take(0x30));
    const uint32_t version = in.small_integer();
    Der algorithm(in.take(0x30));
    const ConstByteView oid = algorithm.take(0x06);
    const ConstByteView inner = in.take(0x04);
    if (!outer.ok() || !in.ok() || !algorithm.ok() || version > 1) [[unlikely]] return Status::Corrupt;
    if (same_bytes(oid, ConstByteView(kOidRsa))) return pkcs1(inner);
    if (same_bytes(oid, ConstByteView(kOidEcPublicKey))) {
      const CurveInfo* curve = nullptr;
      if (algorithm.peek_tag() == 0x06) {
        curve = curve_by_oid(algorithm.take(0x06));
        if (!curve) [[unlikely]] return Status::Unsupported;
      }
      return sec1(inner, curve);
    }
    if (same_bytes(oid, ConstByteView(kOidEd25519))) {   // RFC 8410 section 7: an OCTET STRING in the OCTET STRING
      Der wrapped(inner);
      const ConstByteView seed = wrapped.take(0x04);
      if (!wrapped.ok() || !wrapped.empty()) [[unlikely]] return Status::Corrupt;
      return ed25519(seed, ConstByteView());
    }
    if (same_bytes(oid, ConstByteView(kOidDsa))) {   // RFC 5480 / OpenSSL: the parameters p, q, g with the algorithm, x as an INTEGER inside
      Der parameters(algorithm.take(0x30));
      const ConstByteView p = parameters.integer(), q = parameters.integer(), g = parameters.integer();
      Der wrapped(inner);
      const ConstByteView x = wrapped.integer();
      if (!algorithm.ok() || !parameters.ok() || !parameters.empty() || !wrapped.ok() || !wrapped.empty()) [[unlikely]] return Status::Corrupt;
      return dsa(p, q, g, ConstByteView(), x);
    }
    return Status::Unsupported;   // X25519, Ed448, ...
  }

  // What one of the old encryptions gave back once the padding is off: without a check of their own, anything but a key means that the
  // passphrase was wrong (and when that is not it, the file is damaged: nothing in it can tell the two apart).
  static Status after_decryption(Status inner) { return inner == Status::Corrupt ? Status::LoginFailed : inner; }

  // A PEM file encrypted the old way (RFC 1421 headers; OpenSSL's PEM_do_header): `label` says what is inside.
  [[nodiscard]] Status legacy_pem(const Pem& pem, StringView passphrase) {
    StringView proc_type, dek_info, line, value;
    for (Lines lines(pem.headers); lines.next(&line);) {
      if (header_value(line, "Proc-Type", &value)) proc_type = value;
      else if (header_value(line, "DEK-Info", &value)) dek_info = value;
    }
    if (!proc_type.equals("4,ENCRYPTED")) [[unlikely]] return Status::Corrupt;
    const uint64_t comma = dek_info.find(',');
    if (comma == StringView::npos) [[unlikely]] return Status::Corrupt;
    const StringView cipher_name = dek_info.substr(0, comma).trimmed(), iv_hex = dek_info.substr(comma + 1).trimmed();
    const PemCipher* cipher = nullptr;
    for (const PemCipher& c : kPemCiphers)
      if (cipher_name.equals(StringView(c.name))) cipher = &c;
    if (!cipher) [[unlikely]] return Status::Unsupported;   // RC2, IDEA, Camellia, the CFB and OFB modes, ...
    uint8_t iv[16], derived[32];
    const ByteView iv_view(iv, cipher->cipher.block), key_view(derived, cipher->cipher.key);
    if (!unhex(iv_hex, iv_view)) [[unlikely]] return Status::Corrupt;
    SecretBuffer data(allocator);
    const Status decoded = decode_base64(pem.body, &data);
    if (decoded != Status::Ok) [[unlikely]] return decoded;
    if (data.bytes.size() % cipher->cipher.block != 0) [[unlikely]] return Status::Corrupt;
    if (passphrase.empty()) return Status::LoginRequired;
    // The key: MD5 over the passphrase and the first eight bytes of the IV, as often as needed (EVP_BytesToKey with one round).
    bool ok = evp_bytes_to_key(HashKind::Md5, bytes_of(passphrase), ConstByteView(iv, 8), 1, key_view);
    ok = ok && cbc_decrypt(cipher->cipher, key_view, iv_view, data.bytes.writable_view());
    wipe(ByteView(derived, sizeof derived));
    if (!ok) [[unlikely]] return Status::Corrupt;
    uint64_t length = 0;
    if (!unpadded_length(data.bytes.view(), cipher->cipher.block, &length)) return Status::LoginFailed;
    const ConstByteView der = data.bytes.view().first(length);
    if (pem.label.equals("RSA PRIVATE KEY")) return after_decryption(pkcs1(der));
    if (pem.label.equals("EC PRIVATE KEY")) return after_decryption(sec1(der, nullptr));
    if (pem.label.equals("DSA PRIVATE KEY")) return after_decryption(dsa_pem(der));
    if (pem.label.equals("PRIVATE KEY")) return after_decryption(pkcs8(der));
    return Status::Unsupported;
  }

  // PKCS #8 EncryptedPrivateKeyInfo (RFC 5958 section 3) with the schemes of RFC 8018 and RFC 7292.
  [[nodiscard]] Status pkcs8_encrypted(ConstByteView der, StringView passphrase) {
    Der outer(der);
    Der in(outer.take(0x30));
    Der algorithm(in.take(0x30));
    const ConstByteView scheme = algorithm.take(0x06);
    Der parameters(algorithm.take(0x30));
    const ConstByteView encrypted = in.take(0x04);
    if (!outer.ok() || !in.ok() || !algorithm.ok() || !parameters.ok() || !in.empty() || !outer.empty()) [[unlikely]] return Status::Corrupt;

    enum class Derivation : uint8_t { Pbkdf2, Scrypt, Pbkdf1, Pkcs12 } derivation;
    CbcCipher cipher{BlockCipher::Aes, 0, 0};
    HashKind prf = HashKind::Sha1;
    ConstByteView salt, iv;
    uint64_t iterations = 1, scrypt_n = 0, scrypt_r = 0, scrypt_p = 0;
    if (same_bytes(scheme, ConstByteView(kOidPbes2))) {
      Der kdf(parameters.take(0x30)), encryption(parameters.take(0x30));
      const ConstByteView kdf_oid = kdf.take(0x06);
      Der kdf_parameters(kdf.take(0x30));
      const ConstByteView cipher_oid = encryption.take(0x06);
      if (!parameters.ok() || !kdf.ok() || !encryption.ok() || !kdf_parameters.ok()) [[unlikely]] return Status::Corrupt;
      // The cipher: its IV is the parameter.
      if (cipher_oid.size() == sizeof kOidAesPrefix + 1 && same_bytes(cipher_oid.first(sizeof kOidAesPrefix), ConstByteView(kOidAesPrefix))) {
        const uint8_t arc = cipher_oid[sizeof kOidAesPrefix];
        if (arc != 2 && arc != 22 && arc != 42) [[unlikely]] return Status::Unsupported;   // ECB, CFB, OFB, GCM, the key wrap modes
        cipher = CbcCipher{BlockCipher::Aes, static_cast<uint8_t>(arc == 2 ? 16 : arc == 22 ? 24 : 32), 16};
      } else if (same_bytes(cipher_oid, ConstByteView(kOidDesEde3Cbc))) {
        cipher = CbcCipher{BlockCipher::TripleDes, 24, 8};
      } else if (same_bytes(cipher_oid, ConstByteView(kOidDesCbc))) {
        cipher = CbcCipher{BlockCipher::TripleDes, 8, 8};
      } else {
        return Status::Unsupported;   // RC2, RC5, Camellia, ARIA, ...
      }
      iv = encryption.take(0x04);
      if (!encryption.ok() || iv.size() != cipher.block) [[unlikely]] return Status::Corrupt;
      uint64_t key_length = cipher.key;
      if (same_bytes(kdf_oid, ConstByteView(kOidPbkdf2))) {
        derivation = Derivation::Pbkdf2;
        if (kdf_parameters.peek_tag() != 0x04) [[unlikely]] return kdf_parameters.peek_tag() == 0x30 ? Status::Unsupported : Status::Corrupt;   // (a salt from "another source")
        salt = kdf_parameters.take(0x04);
        iterations = kdf_parameters.number();
        if (kdf_parameters.peek_tag() == 0x02) key_length = kdf_parameters.number();
        if (kdf_parameters.peek_tag() == 0x30) {
          Der prf_algorithm(kdf_parameters.take(0x30));
          const ConstByteView prf_oid = prf_algorithm.take(0x06);
          if (!prf_algorithm.ok()) [[unlikely]] return Status::Corrupt;
          if (prf_oid.size() != sizeof kOidHmacPrefix + 1 || !same_bytes(prf_oid.first(sizeof kOidHmacPrefix), ConstByteView(kOidHmacPrefix))) [[unlikely]] return Status::Unsupported;
          switch (prf_oid[sizeof kOidHmacPrefix]) {
            case 7: prf = HashKind::Sha1; break;
            case 8: prf = HashKind::Sha224; break;
            case 9: prf = HashKind::Sha256; break;
            case 10: prf = HashKind::Sha384; break;
            case 11: prf = HashKind::Sha512; break;
            default: return Status::Unsupported;   // SHA-512/224, SHA-512/256, the GOST and SM3 MACs
          }
        }
        if (!kdf_parameters.ok() || !kdf_parameters.empty() || iterations == 0) [[unlikely]] return Status::Corrupt;
        if (iterations > kMaxPbkdfIterations) [[unlikely]] return Status::Unsupported;
      } else if (same_bytes(kdf_oid, ConstByteView(kOidScrypt))) {
        derivation = Derivation::Scrypt;
        salt = kdf_parameters.take(0x04);
        scrypt_n = kdf_parameters.number();
        scrypt_r = kdf_parameters.number();
        scrypt_p = kdf_parameters.number();
        if (kdf_parameters.peek_tag() == 0x02) key_length = kdf_parameters.number();
        if (!kdf_parameters.ok() || !kdf_parameters.empty() || scrypt_n < 2 || (scrypt_n & (scrypt_n - 1)) != 0 || scrypt_r == 0 || scrypt_p == 0) [[unlikely]] return Status::Corrupt;
        // (128 r (N + p + 2) bytes: checked factor by factor, so that nothing wraps.)
        if (scrypt_r > kMaxKdfMemory / 128 || scrypt_n > kMaxKdfMemory / (128 * scrypt_r) || scrypt_p > kMaxKdfMemory / (128 * scrypt_r) ||
            128 * scrypt_r * (scrypt_n + scrypt_p + 2) > kMaxKdfMemory) [[unlikely]] {
          return Status::Unsupported;
        }
      } else {
        return Status::Unsupported;
      }
      if (key_length != cipher.key) [[unlikely]] return Status::Corrupt;
      if (!parameters.empty()) [[unlikely]] return Status::Corrupt;
    } else {
      const bool md5_des = same_bytes(scheme, ConstByteView(kOidPbeMd5Des)), sha1_des = same_bytes(scheme, ConstByteView(kOidPbeSha1Des)),
                 three_key = same_bytes(scheme, ConstByteView(kOidPbeSha3Des)), two_key = same_bytes(scheme, ConstByteView(kOidPbeSha2Des));
      if (!md5_des && !sha1_des && !three_key && !two_key) [[unlikely]] return Status::Unsupported;   // the RC2 and RC4 schemes, ...
      derivation = (md5_des || sha1_des) ? Derivation::Pbkdf1 : Derivation::Pkcs12;
      prf = md5_des ? HashKind::Md5 : HashKind::Sha1;
      cipher = CbcCipher{BlockCipher::TripleDes, static_cast<uint8_t>(three_key ? 24 : two_key ? 16 : 8), 8};
      salt = parameters.take(0x04);
      iterations = parameters.number();
      if (!parameters.ok() || !parameters.empty() || iterations == 0 || (derivation == Derivation::Pbkdf1 && salt.size() != 8)) [[unlikely]] return Status::Corrupt;
      if (iterations > kMaxPbkdfIterations) [[unlikely]] return Status::Unsupported;
    }
    if (encrypted.empty() || encrypted.size() % cipher.block != 0) [[unlikely]] return Status::Corrupt;
    if (passphrase.empty()) return Status::LoginRequired;

    uint8_t material[32 + 16];
    const ByteView key_view(material, cipher.key), iv_view(material + 32, cipher.block);
    bool ok = false;
    bool out_of_memory = false;
    switch (derivation) {
      case Derivation::Pbkdf2:
        ok = pbkdf2(prf, bytes_of(passphrase), salt, static_cast<uint32_t>(iterations), key_view);
        iv_view.copy_from(iv);
        break;
      case Derivation::Scrypt:
        ok = scrypt(bytes_of(passphrase), salt, scrypt_n, static_cast<uint32_t>(scrypt_r), static_cast<uint32_t>(scrypt_p), allocator, key_view);
        out_of_memory = !ok;   // (the parameters were checked above)
        iv_view.copy_from(iv);
        break;
      case Derivation::Pbkdf1: {   // RFC 8018 section 6.1.1: sixteen bytes, the key and then the IV
        uint8_t both[16];
        ok = pbkdf1(prf, bytes_of(passphrase), salt, static_cast<uint32_t>(iterations), ByteView(both, 16));
        key_view.copy_from(ConstByteView(both, 8));
        iv_view.copy_from(ConstByteView(both + 8, 8));
        wipe(ByteView(both, 16));
        break;
      }
      case Derivation::Pkcs12: {
        SecretBuffer bmp(allocator);
        ok = to_bmp_string(passphrase, &bmp) && pkcs12_kdf(prf, 1, bmp.bytes.view(), salt, static_cast<uint32_t>(iterations), allocator, key_view) &&
             pkcs12_kdf(prf, 2, bmp.bytes.view(), salt, static_cast<uint32_t>(iterations), allocator, iv_view);
        out_of_memory = !ok;
        break;
      }
    }
    SecretBuffer plain(allocator);
    if (ok && (!plain.bytes.reserve_more(encrypted.size()) || !plain.bytes.append(encrypted))) {
      ok = false;
      out_of_memory = true;
    }
    ok = ok && cbc_decrypt(cipher, key_view, iv_view, plain.bytes.writable_view());
    wipe(ByteView(material, sizeof material));
    if (!ok) [[unlikely]] return out_of_memory ? Status::OutOfMemory : Status::Corrupt;
    uint64_t length = 0;
    if (!unpadded_length(plain.bytes.view(), cipher.block, &length)) return Status::LoginFailed;
    return after_decryption(pkcs8(plain.bytes.view().first(length)));
  }

  // A key as the agent protocol and OpenSSH's files hold it (sshkey_private_serialize): the type's name, then its fields.
  [[nodiscard]] Status agent_key(SshReader& r) {
    const StringView name = r.text(64);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    const TypeInfo* type = type_by_plain(name);
    Status s = Status::Unsupported;
    if (type) {
      switch (type->kind) {
        case Kind::Ed25519: {
          const ConstByteView pk = r.string(32), sk = r.string(64);
          if (!r.ok() || pk.size() != 32 || sk.size() != 64 || !same_bytes(sk.subview(32), pk)) [[unlikely]] return Status::Corrupt;
          return ed25519(sk.first(32), pk);
        }
        case Kind::Rsa: {
          const ConstByteView n = r.mpint(kRsaMaxBytes + 1), e = r.mpint(16), d = r.mpint(kRsaMaxBytes + 1), iqmp = r.mpint(kRsaMaxBytes + 1),
                              p = r.mpint(kRsaMaxBytes + 1), q = r.mpint(kRsaMaxBytes + 1);
          if (!r.ok() || d.empty() || iqmp.empty()) [[unlikely]] return Status::Corrupt;
          return rsa(n, e, p, q, d, iqmp);
        }
        case Kind::EcdsaP256:
        case Kind::EcdsaP384:
        case Kind::EcdsaP521: {
          const CurveInfo& curve = *curve_of(type->kind);
          const StringView curve_name = r.text(32);
          const ConstByteView point = r.string(kMaxEcPoint), scalar = r.mpint(kMaxEcField + 1);
          if (!r.ok() || !curve_name.equals(StringView(curve.name)) || point.empty()) [[unlikely]] return Status::Corrupt;
          return ecdsa(curve, scalar, point);
        }
        case Kind::Dsa: {
          const ConstByteView p = r.mpint(kFfcMaxBytes + 1), q = r.mpint(kFfcMaxBytes + 1), g = r.mpint(kFfcMaxBytes + 1), y = r.mpint(kFfcMaxBytes + 1),
                              x = r.mpint(kFfcMaxBytes + 1);
          if (!r.ok() || y.empty()) [[unlikely]] return Status::Corrupt;
          return dsa(p, q, g, y, x);
        }
        case Kind::SkEd25519:
        case Kind::SkEcdsaP256: {
          if (type->kind == Kind::SkEcdsaP256 && !r.text(32).equals("nistp256")) [[unlikely]] return Status::Corrupt;
          const ConstByteView public_key = r.string(kMaxEcPoint);
          const StringView application = r.text(1024);
          const uint8_t flags = r.u8();
          const ConstByteView handle = r.string(4096), reserved = r.string(4096);
          if (!r.ok()) [[unlikely]] return Status::Corrupt;
          return security_key(type->kind, public_key, application, flags, handle, reserved);
        }
      }
      return s;
    }
    type = type_by_certificate(name);
    if (!type) return Status::Unsupported;   // ssh-ed448, ssh-xmss@openssh.com, ...
    // The certificate forms: the certificate, then only what it does not say.
    const ConstByteView certificate = r.string(1u << 18);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    CertificateParts parts;
    s = read_certificate(certificate, &parts);
    if (s != Status::Ok) [[unlikely]] return s;
    if (parts.type != type) [[unlikely]] return Status::Corrupt;
    const PublicFields& f = parts.fields;
    switch (type->kind) {
      case Kind::Ed25519: {
        const ConstByteView pk = r.string(32), sk = r.string(64);
        if (!r.ok() || pk.size() != 32 || sk.size() != 64 || !same_bytes(sk.subview(32), pk)) [[unlikely]] return Status::Corrupt;
        s = ed25519(sk.first(32), pk);
        break;
      }
      case Kind::Rsa: {
        const ConstByteView d = r.mpint(kRsaMaxBytes + 1), iqmp = r.mpint(kRsaMaxBytes + 1), p = r.mpint(kRsaMaxBytes + 1), q = r.mpint(kRsaMaxBytes + 1);
        if (!r.ok() || d.empty() || iqmp.empty()) [[unlikely]] return Status::Corrupt;
        s = rsa(f.b, f.a, p, q, d, iqmp);
        break;
      }
      case Kind::EcdsaP256:
      case Kind::EcdsaP384:
      case Kind::EcdsaP521: {
        const ConstByteView scalar = r.mpint(kMaxEcField + 1);
        if (!r.ok()) [[unlikely]] return Status::Corrupt;
        s = ecdsa(*curve_of(type->kind), scalar, f.a);
        break;
      }
      case Kind::Dsa: {
        const ConstByteView x = r.mpint(kFfcMaxBytes + 1);
        if (!r.ok()) [[unlikely]] return Status::Corrupt;
        s = dsa(f.a, f.b, f.c, f.d, x);
        break;
      }
      case Kind::SkEd25519:
      case Kind::SkEcdsaP256: {
        ConstByteView public_key = f.a;
        if (type->kind == Kind::SkEd25519) public_key = r.string(32);
        const StringView application = r.text(1024);
        const uint8_t flags = r.u8();
        const ConstByteView handle = r.string(4096), reserved = r.string(4096);
        if (!r.ok()) [[unlikely]] return Status::Corrupt;
        s = security_key(type->kind, public_key, application, flags, handle, reserved);
        break;
      }
    }
    if (s != Status::Ok) [[unlikely]] return s;
    s = check_certificate(certificate, key->public_.view(), allocator);
    if (s == Status::InvalidArgument) [[unlikely]] return Status::Corrupt;   // (the private key is not the certified one)
    if (s != Status::Ok) [[unlikely]] return s;
    return key->certificate_.append(certificate) ? Status::Ok : Status::OutOfMemory;
  }

  // The private part of an openssh-key-v1 file, decrypted: two check numbers, the key, its comment, padding 1 2 3 ...
  [[nodiscard]] Status openssh_private(ConstByteView section, bool encrypted, ConstByteView outer_public) {
    SshReader r(section);
    const uint32_t check1 = r.u32(), check2 = r.u32();
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    if (check1 != check2) return encrypted ? Status::LoginFailed : Status::Corrupt;
    const Status s = agent_key(r);
    if (s != Status::Ok) [[unlikely]] return s;
    const StringView comment = r.text(1024);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    const uint64_t padding = r.remaining();
    const ConstByteView pad = r.raw(padding);
    if (padding >= 16) [[unlikely]] return Status::Corrupt;   // (less than a cipher block, counting up from 1)
    for (uint64_t i = 0; i < pad.size(); ++i)
      if (pad[i] != ((i + 1) & 0xFF)) [[unlikely]] return Status::Corrupt;
    // The public key in the clear must be this one (for a key with a certificate: the certificate).
    const ConstByteView shown = key->certificate_.view().empty() ? key->public_.view() : key->certificate_.view();
    if (!same_bytes(outer_public, shown)) [[unlikely]] return Status::Corrupt;
    if (!key->comment_.assign(comment)) [[unlikely]] return Status::OutOfMemory;
    return Status::Ok;
  }

  // An openssh-key-v1 file (PROTOCOL.key), base64 already taken off.
  [[nodiscard]] Status openssh(ConstByteView file, StringView passphrase) {
    if (file.size() < kOpenSshMagicSize || !same_bytes(file.first(kOpenSshMagicSize), bytes_of(StringView(kOpenSshMagic, kOpenSshMagicSize)))) [[unlikely]] {
      return Status::Corrupt;
    }
    SshReader r(file.subview(kOpenSshMagicSize));
    const StringView cipher_name = r.text(64), kdf_name = r.text(64);
    const ConstByteView kdf_options = r.string(4096);
    const uint32_t key_count = r.u32();
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    if (key_count != 1) [[unlikely]] return key_count == 0 ? Status::Corrupt : Status::Unsupported;
    const ConstByteView outer_public = r.string(1u << 18), encrypted = r.string(kMaxFile);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    const ConstByteView trailer = r.raw(r.remaining());   // the authentication tag of an AEAD cipher

    SecretBuffer plain(allocator);
    if (!plain.bytes.reserve_more(encrypted.size()) || !plain.bytes.append(encrypted)) [[unlikely]] return Status::OutOfMemory;
    ByteView data = plain.bytes.writable_view();
    if (cipher_name.equals("none")) {
      if (!kdf_name.equals("none") || !trailer.empty() || data.size() % 8 != 0) [[unlikely]] return Status::Corrupt;
      return openssh_private(plain.bytes.view(), false, outer_public);
    }
    const CipherInfo* cipher = cipher_by_name(cipher_name);
    if (!cipher) [[unlikely]] return Status::Unsupported;   // (arcfour, blowfish-cbc, cast128-cbc: gone from OpenSSH since 7.6)
    if (!kdf_name.equals("bcrypt")) [[unlikely]] return Status::Unsupported;
    SshReader options(kdf_options);
    const ConstByteView salt = options.string(1024);
    const uint32_t rounds = options.u32();
    if (!options.ok() || options.remaining() != 0 || salt.empty() || rounds == 0) [[unlikely]] return Status::Corrupt;
    if (trailer.size() != cipher->tag || data.empty() || data.size() % cipher->block != 0) [[unlikely]] return Status::Corrupt;
    if (rounds > kMaxBcryptRounds) [[unlikely]] return Status::Unsupported;
    if (passphrase.empty()) return Status::LoginRequired;

    uint8_t material[64 + 16];
    const uint32_t material_size = uint32_t{cipher->key} + cipher->iv;
    if (!bcrypt_pbkdf(passphrase.bytes(), salt, rounds, ByteView(material, material_size))) [[unlikely]] return Status::Corrupt;
    const ConstByteView cipher_key(material, cipher->key);
    const uint8_t* iv = material + cipher->key;
    bool opened = true;
    switch (cipher->mode) {
      case CipherInfo::Ctr:
      case CipherInfo::Cbc: {
        Aes aes;
        opened = aes.set_key(cipher_key);
        if (opened && cipher->mode == CipherInfo::Ctr) aes_ctr(aes, iv, data);
        else if (opened) aes.cbc(iv, data, true);
        wipe_object(aes);   // (its round keys: plain integers)
        break;
      }
      case CipherInfo::TripleDesCbc:
        opened = cbc_decrypt(CbcCipher{BlockCipher::TripleDes, 24, 8}, cipher_key, ConstByteView(iv, 8), data);
        break;
      case CipherInfo::Gcm: {
        AesGcm gcm;
        opened = gcm.set_key(cipher_key) && gcm.open(iv, ConstByteView(), data, trailer.data());
        wipe_object(gcm);
        break;
      }
      case CipherInfo::ChaCha: {
        // OpenSSH's construction (PROTOCOL.chacha20poly1305) with packet number 0 and no length field: the Poly1305 key is the first
        // key stream block of the main key (the first 32 bytes of the 64), the data is encrypted from block 1, the tag covers the
        // ciphertext alone.
        const uint8_t nonce[12] = {};
        uint8_t poly_key[32] = {}, tag[16];
        chacha20_xor(material, 0, nonce, ByteView(poly_key, 32));
        poly1305(poly_key, plain.bytes.view(), tag);
        opened = equal_constant_time(tag, trailer.data(), 16);
        if (opened) chacha20_xor(material, 1, nonce, data);
        wipe(ByteView(poly_key, 32));
        break;
      }
    }
    wipe(ByteView(material, sizeof material));
    if (!opened) return Status::LoginFailed;   // (the tag does not fit: the passphrase is wrong, or the file was changed)
    // Without a tag, a wrong passphrase that happens to give two equal check numbers (one in four billion) reads as a damaged file.
    return openssh_private(plain.bytes.view(), true, outer_public);
  }

  // PuTTY's own file (PuTTY manual, appendix C "PPK file format"):
  //   PuTTY-User-Key-File-3: ssh-ed25519          the version (1, 2 or 3) and the key type
  //   Encryption: none                            or aes256-cbc
  //   Comment: user@host
  //   Public-Lines: 2                             so many lines of base64: the public key blob
  //   Key-Derivation: Argon2id                    (version 3, encrypted) with Argon2-Memory, Argon2-Passes, Argon2-Parallelism, Argon2-Salt
  //   Private-Lines: 1                            so many lines of base64: the private fields, encrypted or not
  //   Private-MAC: <hex>                          HMAC over the type, the encryption, the comment, the public and the plain private part
  [[nodiscard]] Status putty(StringView text, StringView passphrase) {
    Lines lines(text);
    StringView line, value;
    // (Blank lines before the first header are not PuTTY's, but editors and mail leave them.)
    do {
      if (!lines.next(&line)) [[unlikely]] return Status::Corrupt;
    } while (line.trimmed().empty());
    const StringView magic(kPuttyMagic);
    if (!line.starts_with(magic) || line.size() < magic.size() + 2 || line[magic.size() + 1] != ':') [[unlikely]] return Status::Corrupt;
    const char version = line[magic.size()];
    const StringView type_name = line.substr(magic.size() + 2).trimmed();
    if (version < '1' || version > '3') [[unlikely]] return static_cast<uint32_t>(version - '0') < 10 ? Status::Unsupported : Status::Corrupt;
    StringView encryption, comment;
    if (!lines.next(&line) || !header_value(line, "Encryption", &encryption)) [[unlikely]] return Status::Corrupt;
    if (!lines.next(&line) || !header_value(line, "Comment", &comment)) [[unlikely]] return Status::Corrupt;
    const bool encrypted = encryption.equals("aes256-cbc");
    if (!encrypted && !encryption.equals("none")) [[unlikely]] return Status::Unsupported;

    // The base64 lines that follow a "<name>-Lines: n" header, decoded.
    const auto blob = [&](StringView name, SecretBuffer* out) -> Status {
      uint32_t count = 0;
      if (!header_value(line, name, &value) || !parse_decimal(value, &count)) [[unlikely]] return Status::Corrupt;
      if (count > kMaxFile / 64) [[unlikely]] return Status::Corrupt;
      const uint64_t from = lines.at;
      for (uint32_t i = 0; i < count; ++i)
        if (!lines.next(&line)) [[unlikely]] return Status::Corrupt;
      if (count == 0) return Status::Ok;
      return decode_base64(text.substr(from, lines.at - from), out);
    };
    SecretBuffer public_blob(allocator), private_blob(allocator);
    if (!lines.next(&line)) [[unlikely]] return Status::Corrupt;
    Status s = blob("Public-Lines", &public_blob);
    if (s != Status::Ok) [[unlikely]] return s;
    if (!lines.next(&line)) [[unlikely]] return Status::Corrupt;

    Argon2Parameters argon;
    uint8_t salt[64];
    if (version == '3' && encrypted) {
      StringView flavour, salt_hex;
      if (!header_value(line, "Key-Derivation", &flavour) || !lines.next(&line)) [[unlikely]] return Status::Corrupt;
      if (!header_value(line, "Argon2-Memory", &value) || !parse_decimal(value, &argon.memory_kib) || !lines.next(&line)) [[unlikely]] return Status::Corrupt;
      if (!header_value(line, "Argon2-Passes", &value) || !parse_decimal(value, &argon.passes) || !lines.next(&line)) [[unlikely]] return Status::Corrupt;
      if (!header_value(line, "Argon2-Parallelism", &value) || !parse_decimal(value, &argon.lanes) || !lines.next(&line)) [[unlikely]] return Status::Corrupt;
      if (!header_value(line, "Argon2-Salt", &salt_hex) || !lines.next(&line)) [[unlikely]] return Status::Corrupt;
      if (flavour.equals("Argon2id")) argon.kind = Argon2Kind::Id;
      else if (flavour.equals("Argon2i")) argon.kind = Argon2Kind::I;
      else if (flavour.equals("Argon2d")) argon.kind = Argon2Kind::D;
      else return Status::Unsupported;
      if ((salt_hex.size() & 1) || salt_hex.size() > 2 * sizeof salt || !unhex(salt_hex, ByteView(salt, salt_hex.size() / 2))) [[unlikely]] return Status::Corrupt;
      argon.salt = ConstByteView(salt, salt_hex.size() / 2);
      if (argon.passes == 0 || argon.lanes == 0 || argon.memory_kib / 8 < argon.lanes) [[unlikely]] return Status::Corrupt;
      if (argon.memory_kib > kMaxKdfMemory / 1024 || argon.passes > kMaxArgonPasses || argon.lanes > kMaxArgonLanes) [[unlikely]] return Status::Unsupported;
    }
    s = blob("Private-Lines", &private_blob);
    if (s != Status::Ok) [[unlikely]] return s;
    // The last line: the MAC (the first version could also have a plain SHA-1 instead: "Private-Hash").
    const bool sha256 = version == '3';
    const uint32_t mac_size = sha256 ? 32 : 20;
    uint8_t stored_mac[32], mac[32];
    StringView mac_hex;
    bool keyed = true;
    if (!lines.next(&line)) [[unlikely]] return Status::Corrupt;
    if (!header_value(line, "Private-MAC", &mac_hex)) {
      if (version != '1' || !header_value(line, "Private-Hash", &mac_hex)) [[unlikely]] return Status::Corrupt;
      keyed = false;
    }
    if (!unhex(mac_hex, ByteView(stored_mac, mac_size))) [[unlikely]] return Status::Corrupt;
    if (encrypted && (private_blob.bytes.size() == 0 || private_blob.bytes.size() % 16 != 0)) [[unlikely]] return Status::Corrupt;
    if (encrypted && passphrase.empty()) return Status::LoginRequired;

    // The cipher key, its IV and the MAC key.
    uint8_t material[80] = {};
    uint64_t mac_key_size = 0;
    const ByteView cipher_key(material, 32), iv(material + 32, 16);
    const uint8_t* mac_key = material + 48;
    if (sha256) {
      // Version 3: all three from Argon2 when there is a passphrase; no MAC key at all when there is none.
      if (encrypted) {
        argon.password = bytes_of(passphrase);
        if (!argon2(argon, allocator, ByteView(material, 80))) [[unlikely]] return Status::OutOfMemory;   // (the parameters were checked above)
        mac_key_size = 32;
      }
    } else {
      // Versions 1 and 2: the cipher key is SHA-1(0 || passphrase) || SHA-1(1 || passphrase), cut to 32 bytes, the IV is zero, and the
      // MAC key is SHA-1 of a fixed text and the passphrase (of the text alone without one).
      if (encrypted) {
        uint8_t digests[40];
        for (uint8_t i = 0; i < 2; ++i) {
          const uint8_t counter[4] = {0, 0, 0, i};
          Hasher h(HashKind::Sha1);
          h.update(ConstByteView(counter, 4));
          h.update(bytes_of(passphrase));
          h.finish(digests + 20 * i);
        }
        cipher_key.copy_from(ConstByteView(digests, 32));
        wipe(ByteView(digests, sizeof digests));
      }
      Hasher h(HashKind::Sha1);
      h.update(bytes_of(StringView("putty-private-key-file-mac-key")));
      if (encrypted) h.update(bytes_of(passphrase));
      h.finish(material + 48);
      mac_key_size = 20;
    }
    if (encrypted && !cbc_decrypt(CbcCipher{BlockCipher::Aes, 32, 16}, cipher_key, iv, private_blob.bytes.writable_view())) [[unlikely]] {
      wipe(ByteView(material, sizeof material));
      return Status::Corrupt;
    }
    // The MAC covers the plain private part, so it is also what tells a wrong passphrase.
    {
      SecretBuffer covered(allocator);
      SshWriter w(&covered.bytes);
      if (!covered.bytes.reserve_more(type_name.size() + encryption.size() + comment.size() + public_blob.bytes.size() + private_blob.bytes.size() + 20)) [[unlikely]] {
        wipe(ByteView(material, sizeof material));
        return Status::OutOfMemory;
      }
      if (version == '1') {
        w.raw(private_blob.bytes.view());
      } else {
        w.string(type_name);
        w.string(encryption);
        w.string(comment);
        w.string(public_blob.bytes.view());
        w.string(private_blob.bytes.view());
      }
      const HashKind kind = sha256 ? HashKind::Sha256 : HashKind::Sha1;
      if (keyed) hmac(kind, ConstByteView(mac_key, mac_key_size), covered.bytes.view(), mac);
      else hash(kind, covered.bytes.view(), mac);
      wipe(ByteView(material, sizeof material));
      if (!w.ok()) [[unlikely]] return Status::OutOfMemory;
    }
    if (!equal_constant_time(mac, stored_mac, mac_size)) return encrypted ? Status::LoginFailed : Status::Corrupt;

    // The key: its public fields from the public blob, the private ones from the private part (what follows them is padding).
    PublicFields f;
    bool known = false;
    if (!read_public_blob(public_blob.bytes.view(), &f, &known)) [[unlikely]] return known ? Status::Corrupt : Status::Unsupported;   // ssh-ed448, ssh-rsa1 files, ...
    if (!type_name.equals(StringView(f.type->plain))) [[unlikely]] return Status::Corrupt;
    SshReader r(private_blob.bytes.view());
    switch (f.type->kind) {
      case Kind::Rsa: {
        const ConstByteView d = r.mpint(kRsaMaxBytes + 1), p = r.mpint(kRsaMaxBytes + 1), q = r.mpint(kRsaMaxBytes + 1), iqmp = r.mpint(kRsaMaxBytes + 1);
        if (!r.ok() || d.empty() || iqmp.empty()) [[unlikely]] return Status::Corrupt;
        s = rsa(f.b, f.a, p, q, d, iqmp);
        break;
      }
      case Kind::Dsa: {
        const ConstByteView x = r.mpint(kFfcMaxBytes + 1);
        if (!r.ok()) [[unlikely]] return Status::Corrupt;
        s = dsa(f.a, f.b, f.c, f.d, x);
        break;
      }
      case Kind::EcdsaP256:
      case Kind::EcdsaP384:
      case Kind::EcdsaP521: {
        const ConstByteView scalar = r.mpint(kMaxEcField + 1);
        if (!r.ok()) [[unlikely]] return Status::Corrupt;
        s = ecdsa(*curve_of(f.type->kind), scalar, f.a);
        break;
      }
      case Kind::Ed25519: {
        // PuTTY keeps the seed as a little endian number without its high zero bytes: the seed's bytes in order, trailing zeros dropped.
        // Other writers (and PuTTY's own before 0.71) put the same number down as an mpint: big endian, a zero byte in front when its
        // high bit is set. Which of the two it is, the public key tells (the MAC has already said that the bytes are the writer's).
        const ConstByteView stored = r.string(33);
        uint8_t seed[32] = {};
        if (!r.ok()) [[unlikely]] return Status::Corrupt;
        if (stored.size() <= 32) {
          ByteView(seed, stored.size()).copy_from(stored);
          s = ed25519(ConstByteView(seed, 32), f.a);
        } else {
          s = Status::Corrupt;
        }
        if (s == Status::Corrupt) {
          const ConstByteView number = strip_zeros(stored);
          if (number.size() > 32) [[unlikely]] return Status::Corrupt;
          ByteView(seed, 32).fill(0);
          for (uint64_t i = 0; i < number.size(); ++i) seed[i] = number[number.size() - 1 - i];
          s = ed25519(ConstByteView(seed, 32), f.a);
        }
        wipe(ByteView(seed, 32));
        break;
      }
      case Kind::SkEd25519:
      case Kind::SkEcdsaP256:
        return Status::Unsupported;   // (PuTTY has no file form for security keys)
    }
    if (s != Status::Ok) [[unlikely]] return s;
    if (!same_bytes(key->public_.view(), public_blob.bytes.view())) [[unlikely]] return Status::Corrupt;   // (a public blob that is not written the one way)
    if (r.remaining() >= 16) [[unlikely]] return Status::Corrupt;   // (more than padding behind the key)
    return key->comment_.assign(comment) ? Status::Ok : Status::OutOfMemory;
  }
};

uint32_t SshCertificate::principal_count() const {
  SshReader r(principals);
  uint32_t count = 0;
  while (r.ok() && r.remaining() != 0) {
    r.string(1u << 16);
    count += r.ok();
  }
  return count;
}

StringView SshCertificate::principal(uint32_t index) const {
  SshReader r(principals);
  for (uint32_t i = 0; r.ok() && r.remaining() != 0; ++i) {
    const StringView name = r.text(1u << 16);
    if (r.ok() && i == index) return name;
  }
  return StringView();
}

bool ssh_signature_valid(ConstByteView public_key_blob, ConstByteView signature_blob, ConstByteView data) {
  return check_signature(public_key_blob, signature_blob, data) == Verdict::Valid;
}

SshPrivateKey::SshPrivateKey(allocators::IAllocator& allocator)
    : allocator_(allocator), public_(allocator), secret_(allocator), sk_reserved_(allocator), certificate_(allocator), comment_(allocator) {}

SshPrivateKey::~SshPrivateKey() { wipe(secret_.writable_view()); }

bool SshPrivateKey::is_encrypted(ConstByteView file) {
  if (file.size() > kMaxFile) return false;
  const StringView text(file);
  Pem pem;
  if (!find_pem(text, &pem)) {
    // PuTTY's file says it in its second line.
    Lines lines(text);
    StringView line, value;
    do {
      if (!lines.next(&line)) return false;
    } while (line.trimmed().empty());
    if (!line.starts_with(StringView(kPuttyMagic))) return false;
    return lines.next(&line) && header_value(line, "Encryption", &value) && !value.equals("none");
  }
  if (pem.label.equals("ENCRYPTED PRIVATE KEY")) return true;
  if (!pem.label.equals("OPENSSH PRIVATE KEY")) return pem.legacy_encrypted;
  // The cipher's name is in the first 15 + 4 + 29 bytes: decode the first base64 characters only (the public part: nothing secret).
  uint8_t head[96];
  char compact[128];
  uint32_t count = 0;
  for (char c : pem.body) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (count == sizeof compact) break;
    compact[count++] = c;
  }
  count &= ~3u;
  const int64_t length = base64_decode(compact, count, head, sizeof head);
  if (length < static_cast<int64_t>(kOpenSshMagicSize)) return false;
  const ConstByteView decoded(head, static_cast<uint64_t>(length));
  if (!same_bytes(decoded.first(kOpenSshMagicSize), bytes_of(StringView(kOpenSshMagic, kOpenSshMagicSize)))) return false;
  SshReader r(decoded.subview(kOpenSshMagicSize));
  const StringView cipher = r.text(64);
  return r.ok() && !cipher.equals("none");
}

Status SshPrivateKey::parse(ConstByteView file, StringView passphrase, allocators::IAllocator& allocator, SharedPointer<SshPrivateKey>* out) {
  *out = SharedPointer<SshPrivateKey>();
  if (file.size() > kMaxFile) [[unlikely]] return Status::Corrupt;
  const StringView text(file);
  SshKeyReader reader{allocator, SharedPointer<SshPrivateKey>()};
  Pem pem;
  Status s = Status::Ok;
  if (!find_pem(text, &pem)) {
    if (!text.trimmed().starts_with(StringView(kPuttyMagic))) return Status::Corrupt;
    s = reader.begin();
    if (s == Status::Ok) s = reader.putty(text, passphrase);
  } else {
    const bool openssh = pem.label.equals("OPENSSH PRIVATE KEY"), pkcs1 = pem.label.equals("RSA PRIVATE KEY"), sec1 = pem.label.equals("EC PRIVATE KEY"),
               dsa = pem.label.equals("DSA PRIVATE KEY"), pkcs8 = pem.label.equals("PRIVATE KEY"), encrypted_pkcs8 = pem.label.equals("ENCRYPTED PRIVATE KEY");
    if (!openssh && !pkcs1 && !sec1 && !dsa && !pkcs8 && !encrypted_pkcs8) {
      // Another kind of private key ("SSH2 ENCRYPTED PRIVATE KEY" of ssh.com, ...), or nothing that is a private key at all (a
      // certificate, a public key).
      return pem.label.ends_with(StringView("PRIVATE KEY")) ? Status::Unsupported : Status::Corrupt;
    }
    s = reader.begin();
    if (s != Status::Ok) [[unlikely]] return s;
    if (pem.legacy_encrypted) {
      // (Only OpenSSL's own PEM forms are encrypted this way; a file that claims it for another is not decoded as if it were plain.)
      s = (openssh || encrypted_pkcs8) ? Status::Corrupt : reader.legacy_pem(pem, passphrase);
    } else {
      SecretBuffer decoded(allocator);
      s = decode_base64(pem.body, &decoded);
      if (s != Status::Ok) [[unlikely]] return s;
      if (openssh) s = reader.openssh(decoded.bytes.view(), passphrase);
      else if (pkcs1) s = reader.pkcs1(decoded.bytes.view());
      else if (sec1) s = reader.sec1(decoded.bytes.view(), nullptr);
      else if (dsa) s = reader.dsa_pem(decoded.bytes.view());
      else if (pkcs8) s = reader.pkcs8(decoded.bytes.view());
      else s = reader.pkcs8_encrypted(decoded.bytes.view(), passphrase);
    }
  }
  if (s != Status::Ok) return s;
  *out = util::move(reader.key);
  return Status::Ok;
}

Status SshPrivateKey::parse_agent(ByteReader& in, allocators::IAllocator& allocator, SharedPointer<SshPrivateKey>* out) {
  *out = SharedPointer<SshPrivateKey>();
  if (!in.ok()) [[unlikely]] return Status::Corrupt;
  SshKeyReader reader{allocator, SharedPointer<SshPrivateKey>()};
  Status s = reader.begin();
  if (s != Status::Ok) [[unlikely]] return s;
  SshReader r(in.rest());
  s = reader.agent_key(r);
  if (s != Status::Ok) return s;
  if (!r.ok() || !in.skip(r.position())) [[unlikely]] return Status::Corrupt;
  *out = util::move(reader.key);
  return Status::Ok;
}

bool SshPrivateKey::serialize_agent(ByteBuffer* out) const {
  PublicFields f;
  bool known = false;
  if (!read_public_blob(public_.view(), &f, &known)) [[unlikely]] return false;
  const bool certified = has_certificate();
  SshWriter w(out);
  w.string(certified ? f.type->certificate : f.type->plain);
  if (certified) w.string(certificate_.view());
  switch (kind_) {
    case Kind::Ed25519: {
      // The "secret key" of the wire is the seed followed by the public key.
      w.string(f.a);
      w.u32(64);
      w.raw(secret_.view());
      w.raw(f.a);
      break;
    }
    case Kind::Rsa: {
      RsaKeyParts parts;
      if (!rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return false;
      if (!certified) {
        w.mpint(parts.modulus);
        w.mpint(parts.exponent);
      }
      w.mpint(parts.private_exponent);
      w.mpint(parts.coefficient);   // q^-1 mod p: OpenSSH's iqmp
      w.mpint(parts.prime1);
      w.mpint(parts.prime2);
      break;
    }
    case Kind::EcdsaP256:
    case Kind::EcdsaP384:
    case Kind::EcdsaP521:
      if (!certified) {
        w.string(curve_of(kind_)->name);
        w.string(f.a);
      }
      w.mpint(secret_.view());
      break;
    case Kind::Dsa:
      if (!certified) {
        w.mpint(f.a);
        w.mpint(f.b);
        w.mpint(f.c);
        w.mpint(f.d);
      }
      w.mpint(secret_.view());
      break;
    case Kind::SkEd25519:
    case Kind::SkEcdsaP256:
      if (kind_ == Kind::SkEcdsaP256 && !certified) w.string("nistp256");
      if (kind_ == Kind::SkEd25519 || !certified) w.string(f.a);
      w.string(f.application);
      w.u8(sk_flags_);
      w.string(secret_.view());
      w.string(sk_reserved_.view());
      break;
  }
  return w.ok();
}

StringView SshPrivateKey::plain_algorithm() const { return StringView(type_of(kind_).plain); }

StringView SshPrivateKey::algorithm() const { return StringView(has_certificate() ? type_of(kind_).certificate : type_of(kind_).plain); }

bool SshPrivateKey::plain_public_blob(ByteBuffer* blob) const { return !public_.view().empty() && blob->append(public_.view()); }

bool SshPrivateKey::public_blob(ByteBuffer* blob) const {
  if (has_certificate()) return blob->append(certificate_.view());
  return plain_public_blob(blob);
}

bool SshPrivateKey::fingerprint(uint8_t sha256[32]) const {
  if (public_.view().empty()) [[unlikely]] return false;
  hash(HashKind::Sha256, public_.view(), sha256);
  return true;
}

Status SshPrivateKey::set_certificate(ConstByteView cert_pub_file) {
  if (cert_pub_file.empty()) {
    certificate_.clear();
    return Status::Ok;
  }
  if (cert_pub_file.size() > kMaxFile) [[unlikely]] return Status::Corrupt;
  ByteBuffer decoded(allocator_);
  ConstByteView blob = cert_pub_file;
  // The file is a line of text ("<type> <base64> <comment>") unless it starts with the blob's first length, whose top byte is zero.
  if (cert_pub_file[0] != 0) {
    StringView line;
    for (Lines lines{StringView(cert_pub_file)}; lines.next(&line);) {
      line = line.trimmed();
      if (!line.empty() && !line.starts_with('#')) break;
      line = StringView();
    }
    uint64_t type_end = 0;
    while (type_end < line.size() && line[type_end] != ' ' && line[type_end] != '\t') ++type_end;
    const StringView type_name = line.substr(0, type_end), rest = line.substr(type_end).trimmed();
    uint64_t base64_end = 0;
    while (base64_end < rest.size() && rest[base64_end] != ' ' && rest[base64_end] != '\t') ++base64_end;
    if (type_name.empty() || base64_end == 0) [[unlikely]] return Status::Corrupt;
    const uint64_t capacity = base64_end / 4 * 3 + 3;
    if (!decoded.put_zeros(capacity)) [[unlikely]] return Status::OutOfMemory;
    const int64_t length = base64_decode(rest.data(), base64_end, decoded.writable_view().data(), capacity);
    if (length <= 0) [[unlikely]] return Status::Corrupt;
    decoded.truncate(static_cast<uint64_t>(length));
    blob = decoded.view();
    // The type in front must be the one inside.
    SshReader r(blob);
    if (!r.text(64).equals(type_name) || !r.ok()) [[unlikely]] return Status::Corrupt;
  }
  const Status s = check_certificate(blob, public_.view(), allocator_);
  if (s != Status::Ok) return s;
  ByteBuffer copy(allocator_);
  if (!copy.append(blob)) [[unlikely]] return Status::OutOfMemory;
  certificate_.clear();
  return certificate_.append(copy.view()) ? Status::Ok : Status::OutOfMemory;
}

bool SshPrivateKey::certificate(SshCertificate* out) const {
  if (!has_certificate()) return false;
  CertificateParts parts;
  if (read_certificate(certificate_.view(), &parts) != Status::Ok) [[unlikely]] return false;
  *out = parts.info;
  return true;
}

StringView SshPrivateKey::sk_application() const {
  if (!is_security_key()) return StringView();
  PublicFields f;
  bool known = false;
  return read_public_blob(public_.view(), &f, &known) ? f.application : StringView();
}

ConstByteView SshPrivateKey::sk_key_handle() const { return is_security_key() ? secret_.view() : ConstByteView(); }

namespace {

// The signature format a public key algorithm name asks for (the hash, for RSA), or null if the kind has no such name. `*certificate`
// says whether the name was a certificate form.
const char* signature_format(Kind kind, StringView algorithm, bool* certificate) {
  const TypeInfo& type = type_of(kind);
  *certificate = false;
  if (algorithm.equals(StringView(type.plain))) return type.plain;
  if (algorithm.equals(StringView(type.certificate))) {
    *certificate = true;
    return type.plain;
  }
  if (kind != Kind::Rsa) return nullptr;
  if (algorithm.equals(kRsaSha512)) return kRsaSha512;
  if (algorithm.equals(kRsaSha256)) return kRsaSha256;
  *certificate = true;
  if (algorithm.equals(kRsaSha512Cert)) return kRsaSha512;
  if (algorithm.equals(kRsaSha256Cert)) return kRsaSha256;
  return nullptr;
}

}  // namespace

bool SshPrivateKey::can_sign(StringView signature_algorithm) const {
  bool certificate = false;
  return signature_format(kind_, signature_algorithm, &certificate) != nullptr && (!certificate || has_certificate());
}

uint32_t SshPrivateKey::signature_algorithms(bool server_listed, StringView server_sig_algs, StringView out[3]) const {
  const TypeInfo& type = type_of(kind_);
  const bool certified = has_certificate();
  if (kind_ != Kind::Rsa) {
    out[0] = StringView(certified ? type.certificate : type.plain);
    return 1;
  }
  // (For a certificate the server's list is asked about the plain signature names too: that is what OpenSSH does, and its own list has
  // the certificate forms only since version 8.)
  const StringView sha512(certified ? kRsaSha512Cert : kRsaSha512), sha256(certified ? kRsaSha256Cert : kRsaSha256), sha1(certified ? type.certificate : type.plain);
  uint32_t count = 0;
  if (server_listed) {
    if (ssh_list_has(server_sig_algs, kRsaSha512)) out[count++] = sha512;
    if (ssh_list_has(server_sig_algs, kRsaSha256)) out[count++] = sha256;
    if (count == 0 && ssh_list_has(server_sig_algs, "ssh-rsa")) out[count++] = sha1;
  } else {
    out[count++] = sha256;
    out[count++] = sha1;
  }
  return count;
}

bool SshPrivateKey::sign(StringView signature_algorithm, ConstByteView data, IRandom& random, ByteBuffer* signature_blob) const {
  return try_sign(signature_algorithm, data, random, signature_blob) == Status::Ok;
}

Status SshPrivateKey::try_sign(StringView signature_algorithm, ConstByteView data, IRandom& random, ByteBuffer* signature_blob) const {
  bool certificate = false;
  const char* const format = signature_format(kind_, signature_algorithm, &certificate);
  if (!format || (certificate && !has_certificate()) || secret_.view().empty()) [[unlikely]] return Status::InvalidArgument;
  PublicFields f;
  bool known = false;
  if (!read_public_blob(public_.view(), &f, &known)) [[unlikely]] return Status::InvalidArgument;
  SshWriter w(signature_blob);
  uint8_t digest[kMaxHashSize];
  switch (kind_) {
    case Kind::Ed25519: {
      if (secret_.size() != 32) [[unlikely]] return Status::InvalidArgument;
      uint8_t signature[64];
      ed25519_sign(secret_.view().data(), f.a.data(), data, signature);
      w.string(format);
      w.string(ConstByteView(signature, 64));
      break;
    }
    case Kind::Rsa: {
      // RFC 8332: the key is "ssh-rsa" whatever the hash; the signature's name says which hash it was made with.
      const StringView name(format);
      const bool sha512 = name.equals(kRsaSha512), sha256 = name.equals(kRsaSha256);
      const HashKind kind = sha512 ? HashKind::Sha512 : sha256 ? HashKind::Sha256 : HashKind::Sha1;
      const RsaDigest digest_info = sha512 ? RsaDigest::Sha512 : sha256 ? RsaDigest::Sha256 : RsaDigest::Sha1;
      hash(kind, data, digest);
      RsaKeyParts parts;
      if (!rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return Status::InvalidArgument;
      const uint32_t size = (rsa_modulus_bits(parts.modulus) + 7) / 8;
      ByteBuffer signature(allocator_);
      if (!signature.put_zeros(size)) [[unlikely]] return Status::OutOfMemory;
      if (!rsa_sign(RsaPadding::Pkcs1V15, digest_info, kind, 0, parts, ConstByteView(digest, hash_size(kind)), random, signature.writable_view())) [[unlikely]] {
        return Status::IoError;
      }
      w.string(format);
      w.string(signature.view());
      break;
    }
    case Kind::EcdsaP256:
    case Kind::EcdsaP384:
    case Kind::EcdsaP521: {
      const CurveInfo* curve = curve_of(kind_);
      const uint32_t size = ec_field_size(curve->curve);
      if (secret_.size() != size) [[unlikely]] return Status::InvalidArgument;
      uint8_t rs[2 * kMaxEcField];
      hash(curve->hash, data, digest);
      if (!ecdsa_sign(curve->curve, secret_.view().data(), digest, hash_size(curve->hash), random, rs)) [[unlikely]] return Status::IoError;
      ByteBuffer inner(allocator_);
      SshWriter numbers(&inner);
      numbers.mpint(ConstByteView(rs, size));
      numbers.mpint(ConstByteView(rs + size, size));
      if (!numbers.ok()) [[unlikely]] return Status::OutOfMemory;
      w.string(format);
      w.string(inner.view());
      break;
    }
    case Kind::Dsa: {
      // RFC 4253 section 6.6: SHA-1, and r and s as two 160 bit numbers one after the other.
      uint8_t g[kFfcMaxBytes], rs[40];
      const ByteView g_padded(g, f.a.size());
      if (secret_.size() != 20 || !pad_left(f.c, g_padded)) [[unlikely]] return Status::InvalidArgument;
      hash(HashKind::Sha1, data, digest);
      if (!dsa_sign(DsaDomain{f.a, f.b, g_padded}, secret_.view(), ConstByteView(digest, 20), random, ByteView(rs, 40))) [[unlikely]] return Status::IoError;
      w.string(format);
      w.string(ConstByteView(rs, 40));
      break;
    }
    case Kind::SkEd25519:
    case Kind::SkEcdsaP256: {
      // The authenticator signs (PROTOCOL.u2f); what goes on the wire is its signature, its flags and its counter.
      ISecurityKeyDevice* const device = device_ ? device_ : security_key_device();
      if (!device) return Status::Unsupported;   // no authenticator: there is nothing here that could sign in its place
      SecurityKeyAssertion assertion;
      hash(HashKind::Sha256, data, digest);
      const bool ed = kind_ == Kind::SkEd25519;
      const Status s = device->get_assertion(ed ? SecurityKeyAlgorithm::Ed25519 : SecurityKeyAlgorithm::EcdsaP256, f.application, secret_.view(), digest, sk_flags_, &assertion);
      if (s != Status::Ok) return s == Status::NoMedia ? Status::Unsupported : s;
      ByteBuffer blob(allocator_);
      SshWriter b(&blob);
      b.string(format);
      if (ed) {
        b.string(ConstByteView(assertion.signature, 64));
      } else {
        ByteBuffer inner(allocator_);
        SshWriter numbers(&inner);
        numbers.mpint(ConstByteView(assertion.signature, 32));
        numbers.mpint(ConstByteView(assertion.signature + 32, 32));
        if (!numbers.ok()) [[unlikely]] return Status::OutOfMemory;
        b.string(inner.view());
      }
      b.u8(assertion.flags);
      b.u32(assertion.counter);
      if (!b.ok()) [[unlikely]] return Status::OutOfMemory;
      // An authenticator that holds another key (or answers nonsense) must not get as far as the server.
      if (check_signature(public_.view(), blob.view(), data) != Verdict::Valid) [[unlikely]] return Status::IoError;
      w.raw(blob.view());
      break;
    }
  }
  return w.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace network

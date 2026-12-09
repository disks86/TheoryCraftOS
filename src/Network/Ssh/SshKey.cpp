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
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "Utility/Move.hpp"

namespace network {

using filesystem::Status;
using namespace crypto;

namespace {

// The most rounds of the bcrypt KDF a key file may ask for. ssh-keygen writes 16 (24 since OpenSSH 9.4) unless told otherwise with -a; a
// file that asks for millions would keep the machine busy for hours, so it is refused as Unsupported.
constexpr uint32_t kMaxKdfRounds = 100000;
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

// ------------------------------------------------------------------------------------------------------------------------------------ PEM

struct Pem {
  StringView label;      // "OPENSSH PRIVATE KEY"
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
  if (body.contains(':')) {
    out->legacy_encrypted = body.contains(StringView("ENCRYPTED"));
    uint64_t blank = body.find(StringView("\n\n"));
    uint64_t skip = 2;
    const uint64_t blank_crlf = body.find(StringView("\r\n\r\n"));
    if (blank_crlf != StringView::npos && (blank == StringView::npos || blank_crlf < blank)) {
      blank = blank_crlf;
      skip = 4;
    }
    if (blank == StringView::npos) return false;
    body = body.substr(blank + skip);
  }
  out->body = body;
  return true;
}

// Decodes the base64 of a PEM body into `out` (reserved first: it may hold a private key).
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
    uint64_t skip = 0;
    while (skip < v.size() && v[skip] == 0) ++skip;
    return v.subview(skip);
  }
  // A small INTEGER (a version number); 0xFFFFFFFF with the reader in error for anything else.
  uint32_t small_integer() {
    const ConstByteView v = integer();
    if (!ok_ || v.size() > 2) {
      fail();
      return 0xFFFFFFFFu;
    }
    uint32_t value = 0;
    for (uint8_t b : v) value = (value << 8) | b;
    return value;
  }

 private:
  ConstByteView fail() {
    ok_ = false;
    return ConstByteView();
  }
  ConstByteView in_;
  bool ok_ = true;
};

bool same_bytes(ConstByteView a, ConstByteView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i]) return false;
  return true;
}

constexpr uint8_t kOidRsa[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};   // 1.2.840.113549.1.1.1 rsaEncryption
constexpr uint8_t kOidEcPublicKey[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};       // 1.2.840.10045.2.1
constexpr uint8_t kOidEd25519[] = {0x2B, 0x65, 0x70};                                   // 1.3.101.112
constexpr uint8_t kOidP256[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};        // 1.2.840.10045.3.1.7
constexpr uint8_t kOidP384[] = {0x2B, 0x81, 0x04, 0x00, 0x22};                          // 1.3.132.0.34
constexpr uint8_t kOidP521[] = {0x2B, 0x81, 0x04, 0x00, 0x23};                          // 1.3.132.0.35

struct CurveInfo {
  SshPrivateKey::Kind kind;
  EcCurve curve;
  HashKind hash;
  const char* algorithm;
  const char* name;
  ConstByteView oid;
};
const CurveInfo kCurves[] = {
    {SshPrivateKey::Kind::EcdsaP256, EcCurve::P256, HashKind::Sha256, "ecdsa-sha2-nistp256", "nistp256", ConstByteView(kOidP256)},
    {SshPrivateKey::Kind::EcdsaP384, EcCurve::P384, HashKind::Sha384, "ecdsa-sha2-nistp384", "nistp384", ConstByteView(kOidP384)},
    {SshPrivateKey::Kind::EcdsaP521, EcCurve::P521, HashKind::Sha512, "ecdsa-sha2-nistp521", "nistp521", ConstByteView(kOidP521)},
};
const CurveInfo* curve_of(SshPrivateKey::Kind kind) {
  for (const CurveInfo& c : kCurves)
    if (c.kind == kind) return &c;
  return nullptr;
}
const CurveInfo* curve_by_algorithm(StringView algorithm) {
  for (const CurveInfo& c : kCurves)
    if (algorithm.equals(StringView(c.algorithm))) return &c;
  return nullptr;
}
const CurveInfo* curve_by_oid(ConstByteView oid) {
  for (const CurveInfo& c : kCurves)
    if (same_bytes(oid, c.oid)) return &c;
  return nullptr;
}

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

struct CipherInfo {
  const char* name;
  uint8_t key, iv, block, tag;
  enum Mode : uint8_t { Ctr, Cbc, Gcm, ChaCha } mode;
};
constexpr CipherInfo kCipherTable[] = {
    {"aes256-ctr", 32, 16, 16, 0, CipherInfo::Ctr},        {"aes192-ctr", 24, 16, 16, 0, CipherInfo::Ctr},
    {"aes128-ctr", 16, 16, 16, 0, CipherInfo::Ctr},        {"aes256-cbc", 32, 16, 16, 0, CipherInfo::Cbc},
    {"aes192-cbc", 24, 16, 16, 0, CipherInfo::Cbc},        {"aes128-cbc", 16, 16, 16, 0, CipherInfo::Cbc},
    {"aes256-gcm@openssh.com", 32, 12, 16, 16, CipherInfo::Gcm}, {"aes128-gcm@openssh.com", 16, 12, 16, 16, CipherInfo::Gcm},
    {"chacha20-poly1305@openssh.com", 64, 0, 8, 16, CipherInfo::ChaCha},
};
const CipherInfo* cipher_by_name(StringView name) {
  for (const CipherInfo& c : kCipherTable)
    if (name.equals(StringView(c.name))) return &c;
  return nullptr;
}

constexpr char kOpenSshMagic[] = "openssh-key-v1";   // (with its terminating zero: 15 bytes)
constexpr uint64_t kOpenSshMagicSize = 15;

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
    key->kind_ = SshPrivateKey::Kind::Ed25519;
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
    uint64_t skip = 0;
    while (skip < scalar.size() && scalar[skip] == 0) ++skip;
    scalar = scalar.subview(skip);
    if (scalar.empty() || scalar.size() > size) [[unlikely]] return Status::Corrupt;
    if (!key->secret_.reserve_more(size) || !key->secret_.put_zeros(size - scalar.size()) || !key->secret_.append(scalar)) [[unlikely]] return Status::OutOfMemory;
    uint8_t derived[kMaxEcPoint];
    if (!ec_public_key(curve.curve, key->secret_.view().data(), derived)) [[unlikely]] return Status::Corrupt;   // (zero, or not below the order)
    const ConstByteView computed(derived, ec_point_size(curve.curve));
    if (!point.empty() && !same_bytes(point, computed)) [[unlikely]] return Status::Corrupt;
    key->kind_ = curve.kind;
    key->bits_ = curve.curve == EcCurve::P521 ? 521 : size * 8;
    SshWriter w(&key->public_);
    w.string(curve.algorithm);
    w.string(curve.name);
    w.string(computed);
    return w.ok() ? Status::Ok : Status::OutOfMemory;
  }

  // Magnitudes, big endian. The exponents d, dp, dq and the coefficient are computed again from the primes (and n = p q is checked).
  [[nodiscard]] Status rsa(ConstByteView n, ConstByteView e, ConstByteView p, ConstByteView q) {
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
    key->kind_ = SshPrivateKey::Kind::Rsa;
    key->bits_ = bits;
    SshWriter w(&key->public_);
    w.string("ssh-rsa");
    w.mpint(e);
    w.mpint(n);
    return w.ok() ? Status::Ok : Status::OutOfMemory;
  }

  // PKCS #1 RSAPrivateKey (RFC 8017 A.1.2).
  [[nodiscard]] Status pkcs1(ConstByteView der) {
    Der outer(der);
    Der in(outer.take(0x30));
    const uint32_t version = in.small_integer();
    const ConstByteView n = in.integer(), e = in.integer();
    in.integer();   // d
    const ConstByteView p = in.integer(), q = in.integer();
    in.integer();   // dp
    in.integer();   // dq
    in.integer();   // qinv
    if (!outer.ok() || !in.ok()) [[unlikely]] return Status::Corrupt;
    if (version != 0) [[unlikely]] return Status::Unsupported;   // (1: more than two primes)
    return rsa(n, e, p, q);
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
    return Status::Unsupported;   // DSA, X25519, Ed448, ...
  }

  // The private part of an openssh-key-v1 file, decrypted: two check numbers, the key, its comment, padding 1 2 3 ...
  [[nodiscard]] Status openssh_private(ConstByteView section, bool encrypted, ConstByteView outer_public) {
    SshReader r(section);
    const uint32_t check1 = r.u32(), check2 = r.u32();
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    if (check1 != check2) return encrypted ? Status::LoginFailed : Status::Corrupt;
    const StringView type = r.text(64);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    Status s = Status::Unsupported;
    if (type.equals("ssh-ed25519")) {
      const ConstByteView pk = r.string(32), sk = r.string(64);
      if (!r.ok() || pk.size() != 32 || sk.size() != 64 || !same_bytes(sk.subview(32), pk)) [[unlikely]] return Status::Corrupt;
      s = ed25519(sk.first(32), pk);
    } else if (type.equals("ssh-rsa")) {
      const ConstByteView n = r.mpint(kRsaMaxBytes + 1), e = r.mpint(16);
      r.mpint(kRsaMaxBytes + 1);   // d
      r.mpint(kRsaMaxBytes + 1);   // iqmp
      const ConstByteView p = r.mpint(kRsaMaxBytes + 1), q = r.mpint(kRsaMaxBytes + 1);
      if (!r.ok()) [[unlikely]] return Status::Corrupt;
      s = rsa(n, e, p, q);
    } else if (const CurveInfo* curve = curve_by_algorithm(type)) {
      const StringView name = r.text(32);
      const ConstByteView point = r.string(kMaxEcPoint), scalar = r.mpint(kMaxEcField + 1);
      if (!r.ok() || !name.equals(StringView(curve->name)) || point.empty()) [[unlikely]] return Status::Corrupt;
      s = ecdsa(*curve, scalar, point);
    } else {
      return Status::Unsupported;   // ssh-dss, security keys (sk-ssh-ed25519@openssh.com, ...), certificates, XMSS
    }
    if (s != Status::Ok) [[unlikely]] return s;
    const StringView comment = r.text(1024);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    const uint64_t padding = r.remaining();
    const ConstByteView pad = r.raw(padding);
    if (padding >= 16) [[unlikely]] return Status::Corrupt;   // (less than a cipher block, counting up from 1)
    for (uint64_t i = 0; i < pad.size(); ++i)
      if (pad[i] != ((i + 1) & 0xFF)) [[unlikely]] return Status::Corrupt;
    if (!same_bytes(outer_public, key->public_.view())) [[unlikely]] return Status::Corrupt;   // the public key in the clear is another one
    if (!key->comment_.assign(comment)) [[unlikely]] return Status::OutOfMemory;
    return Status::Ok;
  }

  // An openssh-key-v1 file (PROTOCOL.key), base64 already taken off.
  [[nodiscard]] Status openssh(ConstByteView file, StringView passphrase) {
    if (file.size() < kOpenSshMagicSize || !same_bytes(file.first(kOpenSshMagicSize), ConstByteView(reinterpret_cast<const uint8_t*>(kOpenSshMagic), kOpenSshMagicSize))) [[unlikely]] {
      return Status::Corrupt;
    }
    SshReader r(file.subview(kOpenSshMagicSize));
    const StringView cipher_name = r.text(64), kdf_name = r.text(64);
    const ConstByteView kdf_options = r.string(4096);
    const uint32_t key_count = r.u32();
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    if (key_count != 1) [[unlikely]] return key_count == 0 ? Status::Corrupt : Status::Unsupported;
    const ConstByteView outer_public = r.string(1u << 16), encrypted = r.string(kMaxFile);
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
    if (!cipher) [[unlikely]] return Status::Unsupported;   // 3des-cbc and other ciphers OpenSSH no longer writes
    if (!kdf_name.equals("bcrypt")) [[unlikely]] return Status::Unsupported;
    SshReader options(kdf_options);
    const ConstByteView salt = options.string(1024);
    const uint32_t rounds = options.u32();
    if (!options.ok() || options.remaining() != 0 || salt.empty() || rounds == 0) [[unlikely]] return Status::Corrupt;
    if (trailer.size() != cipher->tag || data.empty() || data.size() % cipher->block != 0) [[unlikely]] return Status::Corrupt;
    if (rounds > kMaxKdfRounds) [[unlikely]] return Status::Unsupported;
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
        wipe(ByteView(reinterpret_cast<uint8_t*>(&aes), sizeof aes));   // (its round keys: plain integers)
        break;
      }
      case CipherInfo::Gcm: {
        AesGcm gcm;
        opened = gcm.set_key(cipher_key) && gcm.open(iv, ConstByteView(), data, trailer.data());
        wipe(ByteView(reinterpret_cast<uint8_t*>(&gcm), sizeof gcm));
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
    const Status s = openssh_private(plain.bytes.view(), true, outer_public);
    // Without a tag, a wrong passphrase that happens to give two equal check numbers (one in four billion) reads as a damaged file.
    return s;
  }
};

SshPrivateKey::SshPrivateKey(allocators::IAllocator& allocator) : allocator_(allocator), public_(allocator), secret_(allocator), comment_(allocator) {}

SshPrivateKey::~SshPrivateKey() { wipe(secret_.writable_view()); }

bool SshPrivateKey::is_encrypted(ConstByteView file) {
  if (file.size() > kMaxFile) return false;
  Pem pem;
  if (!find_pem(StringView(file), &pem)) return false;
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
  if (!same_bytes(decoded.first(kOpenSshMagicSize), ConstByteView(reinterpret_cast<const uint8_t*>(kOpenSshMagic), kOpenSshMagicSize))) return false;
  SshReader r(decoded.subview(kOpenSshMagicSize));
  const StringView cipher = r.text(64);
  return r.ok() && !cipher.equals("none");
}

Status SshPrivateKey::parse(ConstByteView file, StringView passphrase, allocators::IAllocator& allocator, SharedPointer<SshPrivateKey>* out) {
  *out = SharedPointer<SshPrivateKey>();
  if (file.size() > kMaxFile) [[unlikely]] return Status::Corrupt;
  const StringView text(file);
  Pem pem;
  if (!find_pem(text, &pem)) {
    // (PuTTY's own format is recognised so that the user can be told to convert it.)
    return text.trimmed().starts_with(StringView("PuTTY-User-Key-File-")) ? Status::Unsupported : Status::Corrupt;
  }
  // The old PEM encryption (RFC 1421 headers, a key made with MD5 from the passphrase) and PKCS #8's PBES2 are not implemented: such a
  // file is reported as Unsupported, never decoded as if it were plain. `ssh-keygen -p -f file` rewrites it in OpenSSH's format.
  if (pem.label.equals("ENCRYPTED PRIVATE KEY") || pem.legacy_encrypted) return Status::Unsupported;
  const bool openssh = pem.label.equals("OPENSSH PRIVATE KEY"), pkcs1 = pem.label.equals("RSA PRIVATE KEY"), sec1 = pem.label.equals("EC PRIVATE KEY"),
             pkcs8 = pem.label.equals("PRIVATE KEY");
  if (!openssh && !pkcs1 && !sec1 && !pkcs8) {
    // "DSA PRIVATE KEY" (ssh-dss: no longer accepted by servers), and anything that is not a private key at all (a certificate, a public key).
    return pem.label.ends_with(StringView("PRIVATE KEY")) ? Status::Unsupported : Status::Corrupt;
  }
  SecretBuffer decoded(allocator);
  Status s = decode_base64(pem.body, &decoded);
  if (s != Status::Ok) [[unlikely]] return s;
  SshKeyReader reader{allocator, SharedPointer<SshPrivateKey>()};
  s = reader.begin();
  if (s != Status::Ok) [[unlikely]] return s;
  if (openssh) s = reader.openssh(decoded.bytes.view(), passphrase);
  else if (pkcs1) s = reader.pkcs1(decoded.bytes.view());
  else if (sec1) s = reader.sec1(decoded.bytes.view(), nullptr);
  else s = reader.pkcs8(decoded.bytes.view());
  if (s != Status::Ok) return s;
  *out = util::move(reader.key);
  return Status::Ok;
}

StringView SshPrivateKey::algorithm() const {
  if (kind_ == Kind::Ed25519) return StringView("ssh-ed25519");
  if (kind_ == Kind::Rsa) return StringView("ssh-rsa");
  const CurveInfo* curve = curve_of(kind_);
  return curve ? StringView(curve->algorithm) : StringView();
}

bool SshPrivateKey::public_blob(ByteBuffer* blob) const { return !public_.view().empty() && blob->append(public_.view()); }

bool SshPrivateKey::fingerprint(uint8_t sha256[32]) const {
  if (public_.view().empty()) [[unlikely]] return false;
  hash(HashKind::Sha256, public_.view(), sha256);
  return true;
}

bool SshPrivateKey::can_sign(StringView signature_algorithm) const {
  if (kind_ == Kind::Rsa) return signature_algorithm.equals("rsa-sha2-512") || signature_algorithm.equals("rsa-sha2-256") || signature_algorithm.equals("ssh-rsa");
  return signature_algorithm.equals(algorithm());
}

bool SshPrivateKey::sign(StringView signature_algorithm, ConstByteView data, IRandom& random, ByteBuffer* signature_blob) const {
  if (!can_sign(signature_algorithm) || secret_.view().empty()) [[unlikely]] return false;
  SshWriter w(signature_blob);
  switch (kind_) {
    case Kind::Ed25519: {
      SshReader pub(public_.view());
      pub.string(64);
      const ConstByteView pk = pub.string(32);
      if (!pub.ok() || pk.size() != 32 || secret_.size() != 32) [[unlikely]] return false;
      uint8_t signature[64];
      ed25519_sign(secret_.view().data(), pk.data(), data, signature);
      w.string(signature_algorithm);
      w.string(ConstByteView(signature, 64));
      return w.ok();
    }
    case Kind::Rsa: {
      // RFC 8332: the key is "ssh-rsa" whatever the hash; the signature's name says which hash it was made with.
      const bool sha512 = signature_algorithm.equals("rsa-sha2-512"), sha256 = signature_algorithm.equals("rsa-sha2-256");
      const HashKind kind = sha512 ? HashKind::Sha512 : sha256 ? HashKind::Sha256 : HashKind::Sha1;
      const RsaDigest digest_info = sha512 ? RsaDigest::Sha512 : sha256 ? RsaDigest::Sha256 : RsaDigest::Sha1;
      uint8_t digest[kMaxHashSize];
      hash(kind, data, digest);
      RsaKeyParts parts;
      if (!rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return false;
      const uint32_t size = (rsa_modulus_bits(parts.modulus) + 7) / 8;
      ByteBuffer signature(allocator_);
      if (!signature.put_zeros(size)) [[unlikely]] return false;
      if (!rsa_sign(RsaPadding::Pkcs1V15, digest_info, kind, 0, parts, ConstByteView(digest, hash_size(kind)), random, signature.writable_view())) [[unlikely]] {
        return false;
      }
      w.string(signature_algorithm);
      w.string(signature.view());
      return w.ok();
    }
    case Kind::EcdsaP256:
    case Kind::EcdsaP384:
    case Kind::EcdsaP521: {
      const CurveInfo* curve = curve_of(kind_);
      const uint32_t size = ec_field_size(curve->curve);
      if (secret_.size() != size) [[unlikely]] return false;
      uint8_t digest[kMaxHashSize], rs[2 * kMaxEcField];
      hash(curve->hash, data, digest);
      if (!ecdsa_sign(curve->curve, secret_.view().data(), digest, hash_size(curve->hash), random, rs)) [[unlikely]] return false;
      ByteBuffer inner(allocator_);
      SshWriter numbers(&inner);
      numbers.mpint(ConstByteView(rs, size));
      numbers.mpint(ConstByteView(rs + size, size));
      w.string(signature_algorithm);
      w.string(inner.view());
      return numbers.ok() && w.ok();
    }
  }
  return false;
}

}  // namespace network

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

#include "Network/Tls/TlsClientKey.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Kdf.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Network/Tls/TlsWire.hpp"

namespace network::tls {

using namespace crypto;

const char* key_load_status_name(KeyLoadStatus status) {
  switch (status) {
    case KeyLoadStatus::Ok: return "ok";
    case KeyLoadStatus::NeedPassword: return "the key needs a password";
    case KeyLoadStatus::WrongPassword: return "wrong password for the key";
    case KeyLoadStatus::Malformed: return "the certificate or key is damaged, or they do not belong together";
    case KeyLoadStatus::Unsupported: return "a key type or key encryption that is not supported";
    case KeyLoadStatus::OutOfMemory: return "out of memory";
  }
  return "";
}

namespace {

// ---- a small DER reader (X.690): one element at a time, definite lengths only
struct Der {
  ConstByteView data;
  uint64_t at = 0;
  bool ok = true;
  explicit Der(ConstByteView d) : data(d) {}
  bool done() const { return at == data.size(); }
  // The next element: its tag and its content. False (and !ok) at the end or on a malformed length.
  bool next(uint8_t* tag, ConstByteView* content) {
    uint8_t t = 0, l = 0;
    if (!data.try_get(at, &t) || !data.try_get(at + 1, &l)) [[unlikely]] return ok = false;
    uint64_t length = l, header = 2;
    if (l & 0x80) {
      const uint32_t count = l & 0x7F;
      if (count == 0 || count > 4) [[unlikely]] return ok = false;
      length = 0;
      for (uint32_t i = 0; i < count; ++i) {
        uint8_t b = 0;
        if (!data.try_get(at + 2 + i, &b)) [[unlikely]] return ok = false;
        length = length << 8 | b;
      }
      header += count;
    }
    if (length > data.size() - at - header || at + header > data.size()) [[unlikely]] return ok = false;
    *tag = t;
    *content = data.subview(at + header, length);
    at += header + length;
    return true;
  }
  bool expect(uint8_t want, ConstByteView* content) {
    uint8_t t = 0;
    if (!next(&t, content)) return false;
    if (t != want) [[unlikely]] return ok = false;
    return true;
  }
  // The next element if it has `want` as its tag; otherwise nothing is consumed.
  bool optional(uint8_t want, ConstByteView* content) {
    uint8_t t = 0;
    if (!data.try_get(at, &t) || t != want) return false;
    return expect(want, content);
  }
};

constexpr uint8_t kSequence = 0x30, kInteger = 0x02, kOctetString = 0x04, kOid = 0x06, kBitString = 0x03, kNull = 0x05;

bool oid_is(ConstByteView oid, ConstByteView want) { return oid.size() == want.size() && equal_constant_time(oid.data(), want.data(), static_cast<uint32_t>(want.size())); }

constexpr uint8_t kOidRsa[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};
constexpr uint8_t kOidEcPublicKey[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};
constexpr uint8_t kOidP256[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
constexpr uint8_t kOidP384[] = {0x2B, 0x81, 0x04, 0x00, 0x22};
constexpr uint8_t kOidPbes2[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0D};
constexpr uint8_t kOidPbkdf2[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0C};
constexpr uint8_t kOidHmacPrefix[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x02};   // .7 SHA-1, .8 SHA-224, .9 SHA-256, .10 SHA-384, .11 SHA-512
constexpr uint8_t kOidAesPrefix[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01};   // .2 AES-128-CBC, .22 AES-192-CBC, .42 AES-256-CBC
constexpr uint8_t kOidDesEde3Cbc[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x03, 0x07};

ConstByteView strip_zeros(ConstByteView v) {
  uint64_t skip = 0;
  while (skip + 1 < v.size() && v[skip] == 0) ++skip;
  return v.subview(skip);
}

// A byte buffer that is wiped when it goes away (decrypted key material).
struct Wiped {
  ByteBuffer bytes;
  explicit Wiped(allocators::IAllocator& a) : bytes(a) {}
  ~Wiped() { bytes.writable_view().fill(0); }
};

// ---- PEM

// The base64 body of the first "-----BEGIN <label>-----" block at or after `*from` (which moves past it) and the block's header lines
// ("Proc-Type: ..."). False if there is none.
bool pem_block(StringView text, StringView label, uint64_t* from, StringView* headers, StringView* body) {
  char begin[96], end[96];
  uint32_t nb = 0, ne = 0;
  for (const char* s = "-----BEGIN "; *s && nb < sizeof begin; ++s) begin[nb++] = *s;
  for (const char* s = "-----END "; *s && ne < sizeof end; ++s) end[ne++] = *s;
  for (char c : label) {
    if (nb + 6 >= sizeof begin || ne + 6 >= sizeof end) return false;
    begin[nb++] = c;
    end[ne++] = c;
  }
  for (const char* s = "-----"; *s; ++s) begin[nb++] = *s, end[ne++] = *s;
  const uint64_t start = text.find(StringView(begin, nb), *from);
  if (start == StringView::npos) return false;
  uint64_t content = start + nb;
  const uint64_t stop = text.find(StringView(end, ne), content);
  if (stop == StringView::npos) [[unlikely]] return false;
  StringView block = text.substr(content, stop - content);
  *from = stop + ne;
  // headers: lines with a ':' up to the first blank line
  *headers = StringView();
  if (block.contains(':')) {
    const uint64_t blank = block.find("\n\n") != StringView::npos ? block.find("\n\n") : block.find("\r\n\r\n");
    if (blank != StringView::npos) {
      *headers = block.first(blank);
      block = block.substr(blank);
    }
  }
  *body = block;
  return true;
}

bool base64(StringView text, ByteBuffer* out) {
  out->clear();
  if (!out->put_zeros(text.size() / 4 * 3 + 3)) [[unlikely]] return false;
  const int64_t n = base64_decode(text.data(), text.size(), out->writable_view().data(), out->size());
  if (n <= 0) [[unlikely]] return false;
  out->truncate(static_cast<uint64_t>(n));
  return true;
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Decrypts CBC `data` in place with AES (16, 24, 32 byte keys) or DES-EDE3 (24) and takes the PKCS #7 padding off. False on a bad length
// or bad padding (a wrong password, as a rule).
bool cbc_decrypt(bool des3, ConstByteView key, ConstByteView iv, ByteBuffer* data) {
  const uint32_t block = des3 ? 8 : 16;
  if (data->size() == 0 || data->size() % block || iv.size() != block) [[unlikely]] return false;
  ByteView d = data->writable_view();
  if (des3) {
    TripleDes cipher;
    if (!cipher.set_key(key)) [[unlikely]] return false;
    uint8_t chain[8], saved[8], out[8];
    ByteView(chain).copy_from(iv);
    for (uint64_t at = 0; at < d.size(); at += 8) {
      ByteView piece = d.subview(at, 8);
      ByteView(saved).copy_from(piece);
      cipher.decrypt_block(saved, out);
      for (uint32_t i = 0; i < 8; ++i) piece[i] = out[i] ^ chain[i];
      ByteView(chain).copy_from(ConstByteView(saved));
    }
  } else {
    Aes cipher;
    if (!cipher.set_key(key)) [[unlikely]] return false;
    uint8_t v[16];
    ByteView(v).copy_from(iv);
    cipher.cbc(v, d, true);
  }
  const uint8_t pad = d[d.size() - 1];
  if (pad == 0 || pad > block) [[unlikely]] return false;
  uint8_t bad = 0;
  for (uint32_t i = 0; i < pad; ++i) bad |= static_cast<uint8_t>(d[d.size() - 1 - i] ^ pad);
  if (bad) [[unlikely]] return false;
  data->truncate(data->size() - pad);
  return true;
}

// PKCS #8 EncryptedPrivateKeyInfo with PBES2 (RFC 8018 A.4): the PrivateKeyInfo into *plain.
KeyLoadStatus decrypt_pkcs8(ConstByteView der, StringView password, Wiped* plain) {
  Der outer(der);
  ConstByteView epki, alg, encrypted;
  if (!outer.expect(kSequence, &epki)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der e(epki);
  if (!e.expect(kSequence, &alg) || !e.expect(kOctetString, &encrypted)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der a(alg);
  ConstByteView oid, params;
  if (!a.expect(kOid, &oid)) [[unlikely]] return KeyLoadStatus::Malformed;
  if (!oid_is(oid, kOidPbes2)) [[unlikely]] return KeyLoadStatus::Unsupported;
  if (!a.expect(kSequence, &params)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der p(params);
  ConstByteView kdf, scheme;
  if (!p.expect(kSequence, &kdf) || !p.expect(kSequence, &scheme)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der k(kdf);
  ConstByteView kdf_oid, kdf_params, salt, iterations, key_length, prf;
  if (!k.expect(kOid, &kdf_oid)) [[unlikely]] return KeyLoadStatus::Malformed;
  if (!oid_is(kdf_oid, kOidPbkdf2)) [[unlikely]] return KeyLoadStatus::Unsupported;   // (scrypt)
  if (!k.expect(kSequence, &kdf_params)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der kp(kdf_params);
  if (!kp.expect(kOctetString, &salt) || !kp.expect(kInteger, &iterations)) [[unlikely]] return KeyLoadStatus::Malformed;
  (void)kp.optional(kInteger, &key_length);
  HashKind prf_hash = HashKind::Sha1;
  if (kp.optional(kSequence, &prf)) {
    Der pr(prf);
    ConstByteView prf_oid;
    if (!pr.expect(kOid, &prf_oid) || prf_oid.size() != sizeof kOidHmacPrefix + 1 || !oid_is(prf_oid.first(sizeof kOidHmacPrefix), kOidHmacPrefix)) [[unlikely]] {
      return KeyLoadStatus::Unsupported;
    }
    switch (prf_oid[sizeof kOidHmacPrefix]) {
      case 7: prf_hash = HashKind::Sha1; break;
      case 8: prf_hash = HashKind::Sha224; break;
      case 9: prf_hash = HashKind::Sha256; break;
      case 10: prf_hash = HashKind::Sha384; break;
      case 11: prf_hash = HashKind::Sha512; break;
      default: return KeyLoadStatus::Unsupported;
    }
  }
  const ConstByteView iter = strip_zeros(iterations);
  if (iter.empty() || iter.size() > 3) [[unlikely]] return KeyLoadStatus::Unsupported;   // (more than 16 million rounds: refused)
  uint32_t rounds = 0;
  for (uint8_t b : iter) rounds = rounds << 8 | b;
  if (rounds == 0) [[unlikely]] return KeyLoadStatus::Malformed;
  Der s(scheme);
  ConstByteView cipher_oid, iv;
  if (!s.expect(kOid, &cipher_oid) || !s.expect(kOctetString, &iv)) [[unlikely]] return KeyLoadStatus::Malformed;
  uint32_t key_bytes = 0;
  bool des3 = false;
  if (cipher_oid.size() == sizeof kOidAesPrefix + 1 && oid_is(cipher_oid.first(sizeof kOidAesPrefix), kOidAesPrefix)) {
    const uint8_t which = cipher_oid[sizeof kOidAesPrefix];
    key_bytes = which == 2 ? 16 : which == 22 ? 24 : which == 42 ? 32 : 0;
  } else if (oid_is(cipher_oid, kOidDesEde3Cbc)) {
    key_bytes = 24;
    des3 = true;
  }
  if (key_bytes == 0) [[unlikely]] return KeyLoadStatus::Unsupported;
  uint8_t key[32];
  if (!pbkdf2(prf_hash, password.bytes(), salt, rounds, ByteView(key, key_bytes))) [[unlikely]] return KeyLoadStatus::Malformed;
  plain->bytes.clear();
  if (!plain->bytes.append(encrypted)) [[unlikely]] return KeyLoadStatus::OutOfMemory;
  const bool ok = cbc_decrypt(des3, ConstByteView(key, key_bytes), iv, &plain->bytes);
  ByteView(key).fill(0);
  return ok ? KeyLoadStatus::Ok : KeyLoadStatus::WrongPassword;
}

// "Proc-Type: 4,ENCRYPTED" / "DEK-Info: <cipher>,<hex iv>" (RFC 1421, as OpenSSL writes it).
KeyLoadStatus decrypt_legacy(StringView headers, StringView password, Wiped* data) {
  const uint64_t at = headers.find("DEK-Info:");
  if (at == StringView::npos) [[unlikely]] return KeyLoadStatus::Malformed;
  StringView line = headers.substr(at + 9);
  const uint64_t eol = line.find('\n');
  if (eol != StringView::npos) line = line.first(eol);
  StringView name, hex;
  if (!line.trimmed().split_once(',', &name, &hex)) [[unlikely]] return KeyLoadStatus::Malformed;
  name = name.trimmed();
  hex = hex.trimmed();
  uint32_t key_bytes = 0;
  bool des3 = false;
  if (name.equals_ignore_case("AES-128-CBC")) key_bytes = 16;
  else if (name.equals_ignore_case("AES-192-CBC")) key_bytes = 24;
  else if (name.equals_ignore_case("AES-256-CBC")) key_bytes = 32;
  else if (name.equals_ignore_case("DES-EDE3-CBC")) key_bytes = 24, des3 = true;
  if (key_bytes == 0) [[unlikely]] return KeyLoadStatus::Unsupported;
  const uint32_t iv_bytes = des3 ? 8 : 16;
  if (hex.size() != iv_bytes * 2) [[unlikely]] return KeyLoadStatus::Malformed;
  uint8_t iv[16];
  for (uint32_t i = 0; i < iv_bytes; ++i) {
    const int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) [[unlikely]] return KeyLoadStatus::Malformed;
    iv[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  uint8_t key[32];
  if (!evp_bytes_to_key(HashKind::Md5, password.bytes(), ConstByteView(iv, 8), 1, ByteView(key, key_bytes))) [[unlikely]] return KeyLoadStatus::Malformed;
  const bool ok = cbc_decrypt(des3, ConstByteView(key, key_bytes), ConstByteView(iv, iv_bytes), &data->bytes);
  ByteView(key).fill(0);
  return ok ? KeyLoadStatus::Ok : KeyLoadStatus::WrongPassword;
}

void put_le32(ByteView blob, uint64_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) blob[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// The DER of an ECDSA-Sig-Value from r | s.
bool ecdsa_der(ConstByteView r, ConstByteView s, ByteBuffer* out) {
  out->clear();
  const ConstByteView parts[2] = {strip_zeros(r), strip_zeros(s)};
  uint64_t body = 0;
  for (const ConstByteView& p : parts) body += 2 + p.size() + ((p[0] & 0x80) ? 1 : 0);
  if (body > 0xFFFF) [[unlikely]] return false;
  bool ok = out->put8(kSequence);
  if (body >= 0x80) ok = ok && out->put8(body >= 0x100 ? 0x82 : 0x81);
  if (body >= 0x100) ok = ok && out->put8(static_cast<uint8_t>(body >> 8));
  ok = ok && out->put8(static_cast<uint8_t>(body));
  for (const ConstByteView& p : parts) {
    const bool pad = (p[0] & 0x80) != 0;
    ok = ok && out->put8(kInteger) && out->put8(static_cast<uint8_t>(p.size() + pad));
    if (pad) ok = ok && out->put8(0);
    ok = ok && out->append(p);
  }
  return ok;
}

bool is_pss(uint16_t s) { return s == tlswire::kSigPssSha256 || s == tlswire::kSigPssSha384 || s == tlswire::kSigPssSha512; }
bool is_pkcs1(uint16_t s) { return s == tlswire::kSigPkcs1Sha256 || s == tlswire::kSigPkcs1Sha384 || s == tlswire::kSigPkcs1Sha512; }

}  // namespace

ClientIdentity::ClientIdentity(allocators::IAllocator& allocator) : allocator_(allocator), chain_(allocator), secret_(allocator) {}

ClientIdentity::~ClientIdentity() { reset(); }

void ClientIdentity::reset() {
  secret_.writable_view().fill(0);
  secret_.clear();
  chain_.clear();
  chain_count_ = 0;
  kind_ = Kind::None;
  rsa_bits_ = 0;
}

ConstByteView ClientIdentity::certificate(uint32_t index) const {
  if (index >= chain_count_) return ConstByteView();
  return chain_.view().subview(chain_offset_[index], chain_size_[index]);
}

bool ClientIdentity::key_is_encrypted(StringView key_pem) {
  return key_pem.contains("ENCRYPTED PRIVATE KEY") || key_pem.contains("Proc-Type: 4,ENCRYPTED");
}

KeyLoadStatus ClientIdentity::load(StringView certificate_pem, StringView key_pem, StringView password) {
  reset();
  uint64_t from = 0;
  StringView headers, body;
  ByteBuffer der(allocator_);
  while (pem_block(certificate_pem, "CERTIFICATE", &from, &headers, &body)) {
    if (chain_count_ == kMaxChain) [[unlikely]] break;
    if (!base64(body, &der)) [[unlikely]] {
      reset();
      return KeyLoadStatus::Malformed;
    }
    if (chain_.size() + der.size() > 0xFFFFFF) [[unlikely]] {
      reset();
      return KeyLoadStatus::Malformed;
    }
    chain_offset_[chain_count_] = static_cast<uint32_t>(chain_.size());
    chain_size_[chain_count_] = static_cast<uint32_t>(der.size());
    if (!chain_.append(der.view())) [[unlikely]] {
      reset();
      return KeyLoadStatus::OutOfMemory;
    }
    ++chain_count_;
  }
  if (chain_count_ == 0) [[unlikely]] return KeyLoadStatus::Malformed;
  const KeyLoadStatus status = load_key(key_pem, password);
  if (status != KeyLoadStatus::Ok) [[unlikely]] {
    reset();
    return status;
  }
  if (!key_matches_certificate()) [[unlikely]] {
    reset();
    return KeyLoadStatus::Malformed;
  }
  return KeyLoadStatus::Ok;
}

// Forms: 1 PKCS #1 RSAPrivateKey, 2 SEC 1 ECPrivateKey, 3 PKCS #8 PrivateKeyInfo.
KeyLoadStatus ClientIdentity::load_key(StringView key_pem, StringView password) {
  struct Form {
    const char* label;
    uint32_t form;
  };
  static constexpr Form kForms[] = {{"RSA PRIVATE KEY", 1}, {"EC PRIVATE KEY", 2}, {"ENCRYPTED PRIVATE KEY", 4}, {"PRIVATE KEY", 3}};
  for (const Form& f : kForms) {
    uint64_t from = 0;
    StringView headers, body;
    // ("PRIVATE KEY" is also inside the other labels: match only a block whose BEGIN line is exactly it)
    while (pem_block(key_pem, f.label, &from, &headers, &body)) {
      Wiped der(allocator_);
      if (!base64(body, &der.bytes)) [[unlikely]] return KeyLoadStatus::Malformed;
      if (f.form == 4) {
        if (password.empty()) return KeyLoadStatus::NeedPassword;
        Wiped plain(allocator_);
        const KeyLoadStatus s = decrypt_pkcs8(der.bytes.view(), password, &plain);
        if (s != KeyLoadStatus::Ok) return s;
        const KeyLoadStatus k = key_from_der(3, plain.bytes.view());
        return k == KeyLoadStatus::Malformed ? KeyLoadStatus::WrongPassword : k;   // (decrypted, but not a key: the password was wrong)
      }
      if (headers.contains("ENCRYPTED")) {
        if (password.empty()) return KeyLoadStatus::NeedPassword;
        const KeyLoadStatus s = decrypt_legacy(headers, password, &der);
        if (s != KeyLoadStatus::Ok) return s;
        const KeyLoadStatus k = key_from_der(f.form, der.bytes.view());
        return k == KeyLoadStatus::Malformed ? KeyLoadStatus::WrongPassword : k;
      }
      return key_from_der(f.form, der.bytes.view());
    }
  }
  return KeyLoadStatus::Malformed;
}

KeyLoadStatus ClientIdentity::key_from_der(uint32_t form, ConstByteView der) {
  if (form == 1) return rsa_from_pkcs1(der);
  if (form == 2) return ec_from_sec1(der, -1);
  // PrivateKeyInfo ::= SEQUENCE { version, AlgorithmIdentifier, OCTET STRING privateKey, ... }
  Der outer(der);
  ConstByteView info, version, alg, key;
  if (!outer.expect(kSequence, &info)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der i(info);
  if (!i.expect(kInteger, &version) || !i.expect(kSequence, &alg) || !i.expect(kOctetString, &key)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der a(alg);
  ConstByteView oid, curve;
  if (!a.expect(kOid, &oid)) [[unlikely]] return KeyLoadStatus::Malformed;
  if (oid_is(oid, kOidRsa)) return rsa_from_pkcs1(key);
  if (oid_is(oid, kOidEcPublicKey)) {
    if (!a.expect(kOid, &curve)) [[unlikely]] return KeyLoadStatus::Unsupported;   // (explicit curve parameters)
    if (oid_is(curve, kOidP256)) return ec_from_sec1(key, 0);
    if (oid_is(curve, kOidP384)) return ec_from_sec1(key, 1);
    return KeyLoadStatus::Unsupported;
  }
  return KeyLoadStatus::Unsupported;
}

KeyLoadStatus ClientIdentity::rsa_from_pkcs1(ConstByteView der) {
  Der outer(der);
  ConstByteView seq;
  if (!outer.expect(kSequence, &seq)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der r(seq);
  ConstByteView f[6];   // version, n, e, d, p, q
  for (ConstByteView& v : f)
    if (!r.expect(kInteger, &v)) [[unlikely]] return KeyLoadStatus::Malformed;
  const ConstByteView n = strip_zeros(f[1]), e = strip_zeros(f[2]), p = strip_zeros(f[4]), q = strip_zeros(f[5]);
  const uint32_t bits = rsa_modulus_bits(n);
  if (bits < 1024 || n.size() > kRsaMaxBytes || e.empty() || e.size() > 8 || p.empty() || q.empty() || p.size() > kRsaMaxBytes || q.size() > kRsaMaxBytes) [[unlikely]] {
    return bits && bits < 1024 ? KeyLoadStatus::Unsupported : KeyLoadStatus::Malformed;
  }
  const uint32_t ne = static_cast<uint32_t>(e.size()), nn = static_cast<uint32_t>(n.size()), np = static_cast<uint32_t>(p.size()), nq = static_cast<uint32_t>(q.size());
  Wiped partial(allocator_);
  if (!partial.bytes.put_zeros(uint64_t{kRsaBlobHeader} + ne + nn + np + nq)) [[unlikely]] return KeyLoadStatus::OutOfMemory;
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
  secret_.clear();
  if (!secret_.put_zeros(rsa_full_blob_size(ne, nn, np, nq))) [[unlikely]] return KeyLoadStatus::OutOfMemory;
  if (!rsa_complete(partial.bytes.view(), secret_.writable_view())) [[unlikely]] return KeyLoadStatus::Malformed;
  kind_ = Kind::Rsa;
  rsa_bits_ = bits;
  return KeyLoadStatus::Ok;
}

// ECPrivateKey ::= SEQUENCE { version 1, OCTET STRING privateKey, [0] ECParameters OPTIONAL, [1] BIT STRING publicKey OPTIONAL }.
// `curve_hint`: 0 P-256, 1 P-384 (from PKCS #8), -1 from the [0] field.
KeyLoadStatus ClientIdentity::ec_from_sec1(ConstByteView der, int curve_hint) {
  Der outer(der);
  ConstByteView seq, version, scalar, params;
  if (!outer.expect(kSequence, &seq)) [[unlikely]] return KeyLoadStatus::Malformed;
  Der e(seq);
  if (!e.expect(kInteger, &version) || !e.expect(kOctetString, &scalar)) [[unlikely]] return KeyLoadStatus::Malformed;
  int curve = curve_hint;
  if (e.optional(0xA0, &params)) {
    Der p(params);
    ConstByteView oid;
    if (!p.expect(kOid, &oid)) [[unlikely]] return KeyLoadStatus::Unsupported;
    const int named = oid_is(oid, kOidP256) ? 0 : oid_is(oid, kOidP384) ? 1 : 2;
    if (named == 2) [[unlikely]] return KeyLoadStatus::Unsupported;
    if (curve >= 0 && curve != named) [[unlikely]] return KeyLoadStatus::Malformed;
    curve = named;
  }
  if (curve < 0) [[unlikely]] return KeyLoadStatus::Malformed;
  const uint32_t size = curve == 0 ? 32 : 48;
  const ConstByteView s = strip_zeros(scalar);
  if (s.size() > size) [[unlikely]] return KeyLoadStatus::Malformed;
  secret_.clear();
  if (!secret_.put_zeros(size)) [[unlikely]] return KeyLoadStatus::OutOfMemory;
  secret_.writable_view().subview(size - s.size()).copy_from(s);
  kind_ = curve == 0 ? Kind::EcP256 : Kind::EcP384;
  uint8_t point[kMaxEcPoint];
  if (!ec_public_key(curve == 0 ? EcCurve::P256 : EcCurve::P384, secret_.view().data(), point)) [[unlikely]] return KeyLoadStatus::Malformed;   // out of range
  return KeyLoadStatus::Ok;
}

bool ClientIdentity::key_matches_certificate() const {
  Certificate leaf;
  if (parse_certificate(certificate(0), &leaf) != CertStatus::Ok) [[unlikely]] return false;
  if (kind_ == Kind::Rsa) {
    RsaKeyParts parts;
    if (leaf.key_type != KeyType::Rsa || !rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return false;
    const ConstByteView a = strip_zeros(leaf.rsa_modulus), b = strip_zeros(parts.modulus);
    const ConstByteView ea = strip_zeros(leaf.rsa_exponent), eb = strip_zeros(parts.exponent);
    return a.size() == b.size() && equal_constant_time(a.data(), b.data(), static_cast<uint32_t>(a.size())) && ea.size() == eb.size() &&
           equal_constant_time(ea.data(), eb.data(), static_cast<uint32_t>(ea.size()));
  }
  const bool p256 = kind_ == Kind::EcP256;
  if (leaf.key_type != (p256 ? KeyType::EcP256 : KeyType::EcP384)) [[unlikely]] return false;
  const EcCurve curve = p256 ? EcCurve::P256 : EcCurve::P384;
  uint8_t point[kMaxEcPoint];
  if (!ec_public_key(curve, secret_.view().data(), point)) [[unlikely]] return false;
  const uint32_t n = ec_point_size(curve);
  return leaf.ec_point.size() == n && equal_constant_time(point, leaf.ec_point.data(), n);
}

uint16_t ClientIdentity::choose_scheme(ConstByteView peer_schemes, bool tls13) const {
  using namespace tlswire;
  uint16_t ours[6];
  uint32_t count = 0;
  switch (kind_) {
    case Kind::None: return 0;
    case Kind::EcP256: ours[count++] = kSigEcdsaP256; if (!tls13) ours[count++] = kSigEcdsaP384; break;   // (TLS 1.2 does not tie the hash to the curve)
    case Kind::EcP384: ours[count++] = kSigEcdsaP384; if (!tls13) ours[count++] = kSigEcdsaP256; break;
    case Kind::Rsa:
      ours[count++] = kSigPssSha256;
      ours[count++] = kSigPssSha384;
      if (tls13) ours[count++] = kSigPssSha512;
      if (!tls13) {
        ours[count++] = kSigPkcs1Sha256;
        ours[count++] = kSigPkcs1Sha384;
      }
      break;
  }
  if (peer_schemes.empty()) {   // RFC 5246 7.4.1.4.1: SHA-1 with the key's own algorithm, which we do not sign with; take SHA-256 of the same kind
    if (tls13) return 0;
    return kind_ == Kind::Rsa ? kSigPkcs1Sha256 : kSigEcdsaP256;
  }
  // (PSS with an RSA key needs 2 * hash + 2 bytes of modulus: always true from 1024 bits on)
  for (uint32_t i = 0; i < count; ++i)
    for (uint64_t at = 0; at + 1 < peer_schemes.size(); at += 2)
      if ((static_cast<uint16_t>(peer_schemes[at] << 8 | peer_schemes[at + 1])) == ours[i]) return ours[i];
  return 0;
}

bool ClientIdentity::sign_digest(uint16_t scheme, ConstByteView digest, IRandom& random, ByteBuffer* signature) const {
  using namespace tlswire;
  const HashKind hash = scheme_hash(scheme);
  if (digest.size() != hash_size(hash)) [[unlikely]] return false;
  signature->clear();
  if (kind_ == Kind::Rsa) {
    if (!is_pss(scheme) && !is_pkcs1(scheme)) [[unlikely]] return false;
    RsaKeyParts parts;
    if (!rsa_parse_blob(secret_.view(), &parts)) [[unlikely]] return false;
    if (!signature->put_zeros((rsa_bits_ + 7) / 8)) [[unlikely]] return false;
    const RsaDigest info = hash == HashKind::Sha384 ? RsaDigest::Sha384 : hash == HashKind::Sha512 ? RsaDigest::Sha512 : RsaDigest::Sha256;
    if (is_pss(scheme)) return rsa_sign(RsaPadding::Pss, RsaDigest::None, hash, hash_size(hash), parts, digest, random, signature->writable_view());
    return rsa_sign(RsaPadding::Pkcs1V15, info, hash, 0, parts, digest, random, signature->writable_view());
  }
  if (kind_ != Kind::EcP256 && kind_ != Kind::EcP384) [[unlikely]] return false;
  if (scheme != kSigEcdsaP256 && scheme != kSigEcdsaP384) [[unlikely]] return false;
  const EcCurve curve = kind_ == Kind::EcP256 ? EcCurve::P256 : EcCurve::P384;
  const uint32_t field = ec_field_size(curve);
  uint8_t rs[2 * kMaxEcField];
  if (!ecdsa_sign(curve, secret_.view().data(), digest.data(), static_cast<uint32_t>(digest.size()), random, rs)) [[unlikely]] return false;
  return ecdsa_der(ConstByteView(rs, field), ConstByteView(rs + field, field), signature);
}

}  // namespace network::tls

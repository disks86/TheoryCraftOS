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
#include "Process/WindowsCrypto.hpp"
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/Rsa.hpp"
#include "Utility/ByteBuffer.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kAccessViolation = 0xC0000005u, kInvalidParameter = 0xC000000Du, kNoResources = 0xC000009Au, kNotSupported = 0xC00000BBu,
                   kInvalidSignature = 0xC000A000u, kAuthTagMismatch = 0xC000A002u, kBufferTooSmall = 0xC0000023u;
constexpr uint32_t kWords = 14;
constexpr uint64_t kMaxData = 64ull << 20, kMaxIterations = 50000000ull, kMaxDerived = 4096;

// Some bytes of the program's memory, copied.
class UserBytes {
 public:
  explicit UserBytes(Process& p) : buffer_(p.files().allocator()), process_(p) {}
  // 0 or a status. A length of 0 leaves the buffer empty and does not look at the address.
  uint32_t fetch(uint64_t address, uint64_t length, uint64_t limit = kMaxData) {
    if (length > limit) return kInvalidParameter;
    if (length == 0) return kSuccess;
    if (!buffer_.put_zeros(length)) return kNoResources;
    return process_.read_user(address, buffer_.writable_view()) ? kSuccess : kAccessViolation;
  }
  ConstByteView view() const { return buffer_.view(); }
  ByteView writable() { return buffer_.writable_view(); }
  uint64_t size() const { return buffer_.size(); }
  bool zeroed(uint64_t length) { return buffer_.put_zeros(length); }

 private:
  ByteBuffer buffer_;
  Process& process_;
};

bool hash_kind(uint64_t code, crypto::HashKind* out) {
  switch (code) {
    case 0: *out = crypto::HashKind::Md5; return true;
    case 1: *out = crypto::HashKind::Sha1; return true;
    case 2: *out = crypto::HashKind::Sha256; return true;
    case 3: *out = crypto::HashKind::Sha384; return true;
    case 4: *out = crypto::HashKind::Sha512; return true;
    case 5: *out = crypto::HashKind::Sha224; return true;
    default: return false;
  }
}

class HostRandom final : public crypto::IRandom {
 public:
  explicit HostRandom(Process& p) : process_(p) {}
  bool fill(ByteView out) override { return process_.host().random_bytes(out); }

 private:
  Process& process_;
};

uint32_t put(Process& p, uint64_t address, ConstByteView bytes) { return p.write_user(address, bytes) ? kSuccess : kAccessViolation; }

uint32_t op_hash(Process& p, const uint64_t* w) {
  uint8_t digest[crypto::kMaxHashSize];
  UserBytes data(p), key(p);
  if (uint32_t s = data.fetch(w[3], w[4])) return s;
  uint32_t size = 0;
  if (w[1] == 6) {      // MD4
    if (w[2] & 1) return kNotSupported;
    crypto::md4(data.view(), digest);
    size = 16;
  } else {
    crypto::HashKind kind;
    if (!hash_kind(w[1], &kind)) return kInvalidParameter;
    size = crypto::hash_size(kind);
    if (w[2] & 1) {
      if (uint32_t s = key.fetch(w[5], w[6])) return s;
      crypto::hmac(kind, key.view(), data.view(), digest);
    } else {
      crypto::hash(kind, data.view(), digest);
    }
  }
  return put(p, w[7], ConstByteView(digest, size));
}

uint32_t op_pbkdf2(Process& p, const uint64_t* w) {
  crypto::HashKind kind;
  if (!hash_kind(w[1], &kind) || w[6] == 0 || w[6] > kMaxIterations || w[8] == 0 || w[8] > kMaxDerived) return kInvalidParameter;
  UserBytes password(p), salt(p);
  if (uint32_t s = password.fetch(w[2], w[3], 1 << 20)) return s;
  if (uint32_t s = salt.fetch(w[4], w[5], 1 << 20)) return s;
  ByteBuffer derived(p.files().allocator());
  if (!derived.put_zeros(w[8])) return kNoResources;
  const uint32_t hlen = crypto::hash_size(kind);
  ByteBuffer message(p.files().allocator());      // salt | INT(i)
  if (!message.put_zeros(salt.size() + 4)) return kNoResources;
  ByteView m = message.writable_view();
  for (uint64_t i = 0; i < salt.size(); ++i) m[i] = salt.view()[i];
  ByteView o = derived.writable_view();
  uint8_t u[crypto::kMaxHashSize], t[crypto::kMaxHashSize];
  for (uint64_t offset = 0, index = 1; offset < o.size(); offset += hlen, ++index) {
    m[salt.size()] = uint8_t(index >> 24); m[salt.size() + 1] = uint8_t(index >> 16); m[salt.size() + 2] = uint8_t(index >> 8); m[salt.size() + 3] = uint8_t(index);
    crypto::hmac(kind, password.view(), ConstByteView(m.data(), m.size()), u);
    for (uint32_t j = 0; j < hlen; ++j) t[j] = u[j];
    for (uint64_t it = 1; it < w[6]; ++it) {
      crypto::hmac(kind, password.view(), ConstByteView(u, hlen), u);
      for (uint32_t j = 0; j < hlen; ++j) t[j] ^= u[j];
    }
    for (uint32_t j = 0; j < hlen && offset + j < o.size(); ++j) o[offset + j] = t[j];
  }
  return put(p, w[7], derived.view());
}

// w[1..]: hash, mode (1: the input is the PRK already), ikm, len, salt, len, info, len, out length, out
uint32_t op_hkdf(Process& p, const uint64_t* w) {
  crypto::HashKind kind;
  if (!hash_kind(w[1], &kind) || w[9] == 0 || w[9] > kMaxDerived) return kInvalidParameter;
  UserBytes ikm(p), salt(p), info(p), out(p);
  if (uint32_t s = ikm.fetch(w[3], w[4], 1 << 20)) return s;
  if (uint32_t s = salt.fetch(w[5], w[6], 1 << 20)) return s;
  if (uint32_t s = info.fetch(w[7], w[8], 1 << 20)) return s;
  if (!out.zeroed(w[9])) return kNoResources;
  uint8_t prk[crypto::kMaxHashSize];
  const uint32_t hlen = crypto::hash_size(kind);
  if (w[2] & 1) {
    if (ikm.size() != hlen) return kInvalidParameter;
    for (uint32_t i = 0; i < hlen; ++i) prk[i] = ikm.view()[i];
  } else {
    crypto::hkdf_extract(kind, salt.view(), ikm.view(), prk);
  }
  if (!crypto::hkdf_expand(kind, ConstByteView(prk, hlen), info.view(), out.writable())) return kInvalidParameter;
  return put(p, w[10], out.view());
}

// w[1..]: mode (0 ECB, 1 CBC, 2 CFB-128, 3 CFB-8), encrypt, key, key len, iv (16 bytes, updated; 0 for ECB), in, out, length
uint32_t op_aes(Process& p, const uint64_t* w) {
  UserBytes key(p), data(p);
  if (w[1] > 3 || w[8] > kMaxData) return kInvalidParameter;
  if (uint32_t s = key.fetch(w[3], w[4], 32)) return s;
  crypto::Aes aes;
  if (!aes.set_key(key.view())) return kInvalidParameter;
  if (uint32_t s = data.fetch(w[6], w[8])) return s;
  const bool encrypt = w[2] != 0;
  uint8_t iv[16] = {};
  if (w[1] != 0) {
    if (w[5] == 0 || !p.read_user(w[5], ByteView(iv, 16))) return w[5] == 0 ? kInvalidParameter : kAccessViolation;
  }
  ByteView d = data.writable();
  if (w[1] < 2 && d.size() % 16 != 0) return kInvalidParameter;
  uint8_t next[16];      // the chaining value for the next call: the last block of ciphertext
  for (uint32_t i = 0; i < 16; ++i) next[i] = iv[i];
  if (w[1] == 0) {
    for (uint64_t off = 0; off < d.size(); off += 16) {
      uint8_t in[16], out[16];
      for (uint32_t i = 0; i < 16; ++i) in[i] = d[off + i];
      if (encrypt) aes.encrypt_block(in, out); else aes.decrypt_block(in, out);
      for (uint32_t i = 0; i < 16; ++i) d[off + i] = out[i];
    }
  } else if (w[1] == 3) {      // CFB with an 8 bit feedback: the register shifts by one byte of ciphertext
    for (uint64_t i = 0; i < d.size(); ++i) {
      uint8_t ks[16];
      aes.encrypt_block(next, ks);
      const uint8_t c = encrypt ? uint8_t(d[i] ^ ks[0]) : d[i];
      d[i] = uint8_t(d[i] ^ ks[0]);
      for (uint32_t j = 0; j < 15; ++j) next[j] = next[j + 1];
      next[15] = c;
    }
  } else {
    if (!encrypt && d.size() >= 16) for (uint32_t i = 0; i < 16; ++i) next[i] = d[d.size() - 16 + i];
    if (w[1] == 1) aes.cbc(iv, d, !encrypt); else aes.cfb128(iv, d, !encrypt);
    if (encrypt && d.size() >= 16) for (uint32_t i = 0; i < 16; ++i) next[i] = d[d.size() - 16 + i];
  }
  if (uint32_t s = put(p, w[7], data.view())) return s;
  if (w[1] != 0 && w[5] != 0) return put(p, w[5], ConstByteView(next, 16));
  return kSuccess;
}

// The modes of the 8-byte block ciphers over `d`, with `chain` the IV or chaining value (carried to the next call). Mode 0 ECB, 1 CBC,
// 2 CFB-64 (a last partial block uses part of the key stream and ends the chain), 3 CFB-8.
template <typename Cipher>
void run_block8(const Cipher& cipher, uint64_t mode, bool encrypt, ByteView d, uint8_t chain[8]) {
  uint8_t in[8], out[8];
  if (mode == 3) {      // the register shifts by one byte of ciphertext
    for (uint64_t i = 0; i < d.size(); ++i) {
      cipher.encrypt_block(chain, out);
      const uint8_t c = encrypt ? uint8_t(d[i] ^ out[0]) : d[i];
      d[i] = uint8_t(d[i] ^ out[0]);
      for (uint32_t j = 0; j < 7; ++j) chain[j] = chain[j + 1];
      chain[7] = c;
    }
    return;
  }
  if (mode == 2) {
    for (uint64_t off = 0; off < d.size(); off += 8) {
      cipher.encrypt_block(chain, out);
      const uint64_t n = d.size() - off < 8 ? d.size() - off : 8;
      for (uint64_t i = 0; i < n; ++i) {
        const uint8_t c = encrypt ? uint8_t(d[off + i] ^ out[i]) : d[off + i];
        d[off + i] = uint8_t(d[off + i] ^ out[i]);
        chain[i] = c;
      }
    }
    return;
  }
  for (uint64_t off = 0; off < d.size(); off += 8) {
    for (uint32_t i = 0; i < 8; ++i) in[i] = d[off + i];
    if (mode == 0) {
      if (encrypt) cipher.encrypt_block(in, out); else cipher.decrypt_block(in, out);
    } else if (encrypt) {
      for (uint32_t i = 0; i < 8; ++i) in[i] = uint8_t(in[i] ^ chain[i]);
      cipher.encrypt_block(in, out);
      for (uint32_t i = 0; i < 8; ++i) chain[i] = out[i];
    } else {
      cipher.decrypt_block(in, out);
      for (uint32_t i = 0; i < 8; ++i) {
        out[i] = uint8_t(out[i] ^ chain[i]);
        chain[i] = in[i];
      }
    }
    for (uint32_t i = 0; i < 8; ++i) d[off + i] = out[i];
  }
}

// The 8-byte block ciphers: DES, two-key and three-key triple DES, DESX and RC2. w[1..]: mode (0 ECB, 1 CBC, 2 CFB-64, 3 CFB-8),
// encrypt, key, key len, iv (8 bytes, updated with the chaining value for the next call; 0 for ECB), in, out, length (whole blocks for
// ECB and CBC), cipher (0 the DES family by key length: 8, 16 or 24 bytes; 1 DESX, 24 bytes; 2 RC2, 1 to 128 bytes), and for RC2 the
// effective key length in bits (1 to 1024).
uint32_t op_des(Process& p, const uint64_t* w) {
  UserBytes key(p), data(p);
  if (w[1] > 3 || w[8] > kMaxData || w[9] > 2) [[unlikely]] {
    return kInvalidParameter;
  }
  if (uint32_t s = key.fetch(w[3], w[4], 128)) [[unlikely]] {
    return s;
  }
  crypto::TripleDes des;
  crypto::Desx desx;
  crypto::Rc2 rc2;
  const bool keyed = w[9] == 0 ? des.set_key(key.view()) : w[9] == 1 ? desx.set_key(key.view())
                                                                     : w[10] <= 1024 && rc2.set_key(key.view(), uint32_t(w[10]));
  if (!keyed) [[unlikely]] {
    return kInvalidParameter;
  }
  if (uint32_t s = data.fetch(w[6], w[8])) [[unlikely]] {
    return s;
  }
  const uint64_t mode = w[1];
  uint8_t chain[8] = {};
  if (mode != 0) {
    if (w[5] == 0) [[unlikely]] {
      return kInvalidParameter;
    }
    if (!p.read_user(w[5], ByteView(chain, 8))) [[unlikely]] {
      return kAccessViolation;
    }
  }
  ByteView d = data.writable();
  if (mode < 2 && d.size() % 8 != 0) [[unlikely]] {
    return kInvalidParameter;
  }
  if (w[9] == 0) run_block8(des, mode, w[2] != 0, d, chain);
  else if (w[9] == 1) run_block8(desx, mode, w[2] != 0, d, chain);
  else run_block8(rc2, mode, w[2] != 0, d, chain);
  if (uint32_t s = put(p, w[7], data.view())) [[unlikely]] {
    return s;
  }
  if (mode != 0) return put(p, w[5], ConstByteView(chain, 8));
  return kSuccess;
}

// w: encrypt, key, key len, nonce, nonce len, aad, aad len, in, length, out, tag (16 bytes: written when encrypting, checked when decrypting)
uint32_t op_gcm(Process& p, const uint64_t* w) {
  UserBytes key(p), nonce(p), aad(p), data(p);
  if (uint32_t s = key.fetch(w[2], w[3], 32)) return s;
  if (w[5] != 12) return kNotSupported;
  if (uint32_t s = nonce.fetch(w[4], w[5])) return s;
  if (uint32_t s = aad.fetch(w[6], w[7], 1 << 20)) return s;
  if (uint32_t s = data.fetch(w[8], w[9])) return s;
  crypto::AesGcm gcm;
  if (!gcm.set_key(key.view())) return kInvalidParameter;      // (16 and 32 byte keys; AES-192 has no GCM here)
  uint8_t tag[16];
  if (w[1]) {
    gcm.seal(nonce.view().data(), aad.view(), data.writable(), tag);
    if (uint32_t s = put(p, w[10], data.view())) return s;
    return put(p, w[11], ConstByteView(tag, 16));
  }
  if (!p.read_user(w[11], ByteView(tag, 16))) return kAccessViolation;
  if (!gcm.open(nonce.view().data(), aad.view(), data.writable(), tag)) return kAuthTagMismatch;
  return put(p, w[10], data.view());
}

// w: sub-operation, curve, A, A len, B, B len, C, C len, out
// 1 new private scalar -> out   2 public point of A (private)   3 ECDH of A (private) with B (peer point) -> X   4 sign digest B with A (private) -> r|s   5 verify: public A, digest B, signature C
uint32_t op_ec(Process& p, const uint64_t* w) {
  if (w[2] > 1) return kInvalidParameter;
  const crypto::EcCurve curve = w[2] == 0 ? crypto::EcCurve::P256 : crypto::EcCurve::P384;
  const uint32_t fs = crypto::ec_field_size(curve), ps = crypto::ec_point_size(curve);
  UserBytes a(p), b(p), c(p);
  if (uint32_t s = a.fetch(w[3], w[4], 256)) return s;
  if (uint32_t s = b.fetch(w[5], w[6], 256)) return s;
  if (uint32_t s = c.fetch(w[7], w[8], 256)) return s;
  uint8_t out[crypto::kMaxEcPoint];
  switch (w[1]) {
    case 1: {
      HostRandom random(p);
      if (!crypto::ec_generate_private(curve, random, out)) return kNotSupported;
      return put(p, w[9], ConstByteView(out, fs));
    }
    case 2:
      if (a.size() != fs || !crypto::ec_public_key(curve, a.view().data(), out)) return kInvalidParameter;
      return put(p, w[9], ConstByteView(out, ps));
    case 3:
      if (a.size() != fs || !crypto::ec_ecdh(curve, a.view().data(), b.view(), out)) return kInvalidParameter;
      return put(p, w[9], ConstByteView(out, fs));
    case 4: {
      HostRandom random(p);
      if (a.size() != fs || b.size() == 0) return kInvalidParameter;
      if (!crypto::ecdsa_sign(curve, a.view().data(), b.view().data(), uint32_t(b.size()), random, out)) return kInvalidParameter;
      return put(p, w[9], ConstByteView(out, 2 * fs));
    }
    case 5:
      if (a.size() != ps || b.size() == 0 || c.size() != 2 * fs) return kInvalidSignature;
      return crypto::ecdsa_verify(curve, a.view(), b.view().data(), uint32_t(b.size()), c.view().first(fs), c.view().subview(fs, fs)) ? kSuccess : kInvalidSignature;
    default: return kInvalidParameter;
  }
}

// The DigestInfo of a PKCS #1 v1.5 signature from a hash code (6 MD4, 7 MD2, 255 none: the data is signed as it is).
bool rsa_digest_of(uint64_t code, crypto::RsaDigest* out) {
  static constexpr crypto::RsaDigest kByCode[] = {crypto::RsaDigest::Md5, crypto::RsaDigest::Sha1, crypto::RsaDigest::Sha256, crypto::RsaDigest::Sha384,
                                                  crypto::RsaDigest::Sha512, crypto::RsaDigest::Sha224, crypto::RsaDigest::Md4, crypto::RsaDigest::Md2};
  if (code == 255) { *out = crypto::RsaDigest::None; return true; }
  if (code >= sizeof kByCode / sizeof kByCode[0]) return false;
  *out = kByCode[code];
  return true;
}

// w: padding (0 PKCS #1 v1.5, 1 PSS), hash (rsa_digest_of's codes for PKCS #1), modulus, len, exponent, len, digest, signature, signature len,
// digest len (0: the hash's), PSS salt length + 1 (0: the hash's length)
uint32_t op_rsa(Process& p, const uint64_t* w) {
  crypto::HashKind kind = crypto::HashKind::Sha256;
  crypto::RsaDigest digest_kind = crypto::RsaDigest::None;
  if (w[1] > 1) return kInvalidParameter;
  if (w[1] == 1) {
    if (!hash_kind(w[2], &kind)) return kInvalidParameter;
  } else {
    if (!rsa_digest_of(w[2], &digest_kind)) return kInvalidParameter;
    if (w[2] < 6) hash_kind(w[2], &kind);
  }
  const uint64_t digest_length = w[10] ? w[10] : w[2] < 6 ? crypto::hash_size(kind) : 16;
  UserBytes modulus(p), exponent(p), digest(p), signature(p);
  if (uint32_t s = modulus.fetch(w[3], w[4], crypto::kRsaMaxBytes)) return s;
  if (uint32_t s = exponent.fetch(w[5], w[6], 16)) return s;
  if (uint32_t s = digest.fetch(w[7], digest_length, crypto::kRsaMaxBytes)) return s;
  if (uint32_t s = signature.fetch(w[8], w[9], crypto::kRsaMaxBytes)) return s;
  if (modulus.size() == 0 || exponent.size() == 0 || digest.size() == 0) return kInvalidParameter;
  const uint64_t salt = w[11] ? w[11] - 1 : crypto::hash_size(kind);
  if (salt > crypto::kRsaMaxBytes) return kInvalidParameter;
  return crypto::rsa_verify_ex(w[1] == 0 ? crypto::RsaPadding::Pkcs1V15 : crypto::RsaPadding::Pss, digest_kind, kind, uint32_t(salt), modulus.view(), exponent.view(),
                               digest.view(), signature.view())
             ? kSuccess : kInvalidSignature;
}

// RSA private keys, held by the program as BCRYPT_RSAKEY_BLOBs.
// w: sub-operation, key blob, len, in, len, out, capacity, padding (0 none, 1 PKCS #1 v1.5, 2 PSS, 3 OAEP), hash (PKCS #1: rsa_digest_of's codes),
//    parameter (OAEP label), len, salt length / bits, exponent / address of the 32-bit result length
// 1 generate a key of `bits` with exponent e -> full private blob (exactly crypto::rsa_generated_blob_size)
// 2 complete a private blob -> full private blob                  3 sign `in` (a digest) with a full private blob -> signature
// 4 decrypt `in` with a full private blob -> plaintext           5 encrypt `in` with any blob's public key -> ciphertext
uint32_t op_rsa_key(Process& p, const uint64_t* w) {
  UserBytes blob(p), input(p), parameter(p), out(p);
  if (w[1] == 1) {
    if (w[12] < crypto::kRsaMinBits || w[12] > crypto::kRsaMaxBits || w[13] < 3 || w[13] > 0xFFFFFFFFull || !(w[13] & 1)) return kInvalidParameter;
    const uint64_t size = crypto::rsa_generated_blob_size(uint32_t(w[12]), uint32_t(w[13]));
    if (w[7] < size) return kBufferTooSmall;
    if (!out.zeroed(size)) return kNoResources;
    HostRandom random(p);
    if (!crypto::rsa_generate(uint32_t(w[12]), uint32_t(w[13]), random, out.writable())) return kNotSupported;
    return put(p, w[6], out.view());
  }
  if (uint32_t s = blob.fetch(w[2], w[3], crypto::rsa_full_blob_size(4, crypto::kRsaMaxBytes, crypto::kRsaMaxBytes, crypto::kRsaMaxBytes))) return s;
  if (uint32_t s = input.fetch(w[4], w[5], crypto::kRsaMaxBytes)) return s;
  if (uint32_t s = parameter.fetch(w[10], w[11], 1 << 20)) return s;
  crypto::RsaKeyParts key;
  if (!crypto::rsa_parse_blob(blob.view(), &key)) return kInvalidParameter;
  auto give_length = [&](uint64_t length) -> uint32_t {
    const uint8_t value[4] = {uint8_t(length), uint8_t(length >> 8), uint8_t(length >> 16), uint8_t(length >> 24)};   // (little-endian, as the program reads it)
    return put(p, w[13], ConstByteView(value, 4));
  };
  const uint32_t k = (crypto::rsa_modulus_bits(key.modulus) + 7) / 8;
  crypto::HashKind kind = crypto::HashKind::Sha1;
  switch (w[1]) {
    case 2: {
      if (key.magic == crypto::kRsaPublicMagic) return kInvalidParameter;
      const uint64_t size = crypto::rsa_full_blob_size(uint32_t(key.exponent.size()), uint32_t(key.modulus.size()), uint32_t(key.prime1.size()), uint32_t(key.prime2.size()));
      if (w[7] < size) return kBufferTooSmall;
      if (!out.zeroed(size)) return kNoResources;
      if (!crypto::rsa_complete(blob.view(), out.writable())) return kInvalidParameter;
      if (uint32_t s = put(p, w[6], out.view())) return s;
      return give_length(size);
    }
    case 3: {
      if (key.magic != crypto::kRsaFullPrivateMagic || (w[8] != 1 && w[8] != 2)) return kInvalidParameter;
      crypto::RsaDigest digest = crypto::RsaDigest::None;
      if (w[8] == 1 ? !rsa_digest_of(w[9], &digest) : !hash_kind(w[9], &kind)) return kInvalidParameter;
      if (w[12] > crypto::kRsaMaxBytes) return kInvalidParameter;
      if (w[7] < k) return kBufferTooSmall;
      if (!out.zeroed(k)) return kNoResources;
      HostRandom random(p);
      if (!crypto::rsa_sign(w[8] == 1 ? crypto::RsaPadding::Pkcs1V15 : crypto::RsaPadding::Pss, digest, kind, uint32_t(w[12]), key, input.view(), random, out.writable()))
        return kInvalidParameter;
      if (uint32_t s = put(p, w[6], out.view())) return s;
      return give_length(k);
    }
    case 4:
    case 5: {
      if (w[8] == 2 || w[8] > 3 || (w[8] == 3 && !hash_kind(w[9], &kind))) return kInvalidParameter;
      const crypto::RsaEncryption padding = w[8] == 0 ? crypto::RsaEncryption::None : w[8] == 1 ? crypto::RsaEncryption::Pkcs1V15 : crypto::RsaEncryption::Oaep;
      if (!out.zeroed(k)) return kNoResources;
      if (w[1] == 5) {
        if (w[7] < k) return kBufferTooSmall;
        HostRandom random(p);
        if (!crypto::rsa_encrypt(padding, kind, parameter.view(), key.modulus, key.exponent, input.view(), random, out.writable())) return kInvalidParameter;
        if (uint32_t s = put(p, w[6], out.view())) return s;
        return give_length(k);
      }
      if (key.magic != crypto::kRsaFullPrivateMagic) return kInvalidParameter;
      const int64_t length = crypto::rsa_decrypt(padding, kind, parameter.view(), key, input.view(), out.writable());
      if (length < 0) return kInvalidParameter;
      if (uint64_t(length) > w[7]) { give_length(uint64_t(length)); return kBufferTooSmall; }
      if (uint32_t s = put(p, w[6], out.view().first(uint64_t(length)))) return s;
      return give_length(uint64_t(length));
    }
    default: return kInvalidParameter;
  }
}

}  // namespace

uint32_t nt_tcos_crypto(Process& p, const SyscallRequest& r) {
  if (!p.files().attached()) return kNotSupported;      // (no allocator: a process always has one)
  uint64_t w[kWords];
  for (uint32_t i = 0; i < kWords; ++i) if (!p.read_user_u64(r.args[0] + 8 * i, &w[i])) return kAccessViolation;
  switch (w[0]) {
    case 1: return op_hash(p, w);
    case 2: return op_pbkdf2(p, w);
    case 3: return op_hkdf(p, w);
    case 4: return op_aes(p, w);
    case 5: return op_gcm(p, w);
    case 6: return op_ec(p, w);
    case 7: return op_rsa(p, w);
    case 8: return op_rsa_key(p, w);
    case 9: return op_des(p, w);
    default: return kInvalidParameter;
  }
}

}  // namespace process::windowsabi

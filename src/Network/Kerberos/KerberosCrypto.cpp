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

#include "Network/Kerberos/KerberosCrypto.hpp"
#include "Crypto/Kdf.hpp"
#include "Crypto/Rc4.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace network::kerberos {

namespace {

void secure_zero(ByteView bytes) {
  for (uint8_t& b : bytes) __atomic_store_n(&b, uint8_t{0}, __ATOMIC_RELAXED);
}

bool is_aes_sha1(int32_t e) { return e == etype::kAes128Sha1 || e == etype::kAes256Sha1; }
bool is_aes_sha2(int32_t e) { return e == etype::kAes128Sha256 || e == etype::kAes256Sha384; }

void put_be32(uint8_t out[4], uint32_t v) {
  out[0] = uint8_t(v >> 24);
  out[1] = uint8_t(v >> 16);
  out[2] = uint8_t(v >> 8);
  out[3] = uint8_t(v);
}

// RFC 4757 section 3: the key usages rc4-hmac numbers differently.
uint32_t rc4_usage(uint32_t usage) {
  switch (usage) {
    case 3: return 8;    // AS-REP encrypted part
    case 9: return 8;    // TGS-REP encrypted part under the subkey
    case 23: return 13;  // (GSS-API sealing)
    default: return usage;
  }
}

// The three keys of one usage (RFC 3961 5.3 / RFC 8009 5): Kc for checksums, Ke for encryption, Ki for integrity.
struct UsageKeys {
  uint8_t kc[32] = {}, ke[32] = {}, ki[32] = {};
  uint32_t kc_size = 0, ke_size = 0, ki_size = 0;
  ~UsageKeys() {
    secure_zero(ByteView(kc));
    secure_zero(ByteView(ke));
    secure_zero(ByteView(ki));
  }
};

crypto::HashKind sha2_hash(int32_t e) { return e == etype::kAes256Sha384 ? crypto::HashKind::Sha384 : crypto::HashKind::Sha256; }

// Kc, Ke and Ki for `usage` (whichever `which` asks for: 'c', 'e', 'i').
bool usage_keys(const Key& base, uint32_t usage, UsageKeys* out) {
  uint8_t constant[5];
  put_be32(constant, usage);
  if (is_aes_sha1(base.etype)) {
    Key k;
    constant[4] = 0x99;
    if (!derive_key(base, ConstByteView(constant, 5), &k)) [[unlikely]] return false;
    (void)ByteView(out->kc).copy_from(k.view());
    out->kc_size = k.size;
    constant[4] = 0xAA;
    if (!derive_key(base, ConstByteView(constant, 5), &k)) [[unlikely]] return false;
    (void)ByteView(out->ke).copy_from(k.view());
    out->ke_size = k.size;
    constant[4] = 0x55;
    if (!derive_key(base, ConstByteView(constant, 5), &k)) [[unlikely]] return false;
    (void)ByteView(out->ki).copy_from(k.view());
    out->ki_size = k.size;
    return true;
  }
  if (is_aes_sha2(base.etype)) {
    const bool big = base.etype == etype::kAes256Sha384;
    const crypto::HashKind h = sha2_hash(base.etype);
    out->kc_size = big ? 24 : 16;
    out->ke_size = big ? 32 : 16;
    out->ki_size = big ? 24 : 16;
    constant[4] = 0x99;
    if (!kdf_hmac_sha2(h, base.view(), ConstByteView(constant, 5), out->kc_size * 8, ByteView(out->kc).first(out->kc_size))) [[unlikely]] return false;
    constant[4] = 0xAA;
    if (!kdf_hmac_sha2(h, base.view(), ConstByteView(constant, 5), out->ke_size * 8, ByteView(out->ke).first(out->ke_size))) [[unlikely]] return false;
    constant[4] = 0x55;
    return kdf_hmac_sha2(h, base.view(), ConstByteView(constant, 5), out->ki_size * 8, ByteView(out->ki).first(out->ki_size));
  }
  return false;
}

// The 16-byte HMAC-MD5 of `data` under `key`.
void hmac_md5(ConstByteView key, ConstByteView data, uint8_t out[16]) { crypto::hmac(crypto::HashKind::Md5, key, data, out); }

void le32(uint8_t out[4], uint32_t v) {
  out[0] = uint8_t(v);
  out[1] = uint8_t(v >> 8);
  out[2] = uint8_t(v >> 16);
  out[3] = uint8_t(v >> 24);
}

}  // namespace

// --- Types ---

bool etype_supported(int32_t e) { return key_size(e) != 0; }

uint32_t key_size(int32_t e) {
  switch (e) {
    case etype::kAes128Sha1:
    case etype::kAes128Sha256:
    case etype::kRc4Hmac: return 16;
    case etype::kAes256Sha1:
    case etype::kAes256Sha384: return 32;
    default: return 0;
  }
}

int32_t checksum_type_for(int32_t e) {
  switch (e) {
    case etype::kAes128Sha1: return cksumtype::kHmacSha1Aes128;
    case etype::kAes256Sha1: return cksumtype::kHmacSha1Aes256;
    case etype::kAes128Sha256: return cksumtype::kHmacSha256Aes128;
    case etype::kAes256Sha384: return cksumtype::kHmacSha384Aes256;
    case etype::kRc4Hmac: return cksumtype::kHmacMd5;
    default: return 0;
  }
}

uint32_t checksum_size(int32_t type) {
  switch (type) {
    case cksumtype::kHmacSha1Aes128:
    case cksumtype::kHmacSha1Aes256: return 12;
    case cksumtype::kHmacSha256Aes128:
    case cksumtype::kHmacMd5: return 16;
    case cksumtype::kHmacSha384Aes256: return 24;
    default: return 0;
  }
}

uint32_t encryption_overhead(int32_t e) {
  switch (e) {
    case etype::kAes128Sha1:
    case etype::kAes256Sha1: return 16 + 12;
    case etype::kAes128Sha256: return 16 + 16;
    case etype::kAes256Sha384: return 16 + 24;
    case etype::kRc4Hmac: return 16 + 8;
    default: return 0;
  }
}

Key& Key::operator=(const Key& other) {
  if (this != &other) {
    etype = other.etype;
    size = other.size;
    (void)ByteView(bytes).copy_from(ConstByteView(other.bytes));
  }
  return *this;
}

bool Key::set(int32_t type, ConstByteView value) {
  const uint32_t n = key_size(type);
  if (n == 0 || value.size() != n) [[unlikely]] return false;
  wipe();
  etype = type;
  size = n;
  return ByteView(bytes).copy_from(value);
}

void Key::wipe() {
  secure_zero(ByteView(bytes));
  size = 0;
}

// --- n-fold, CTS, derivation ---

void nfold(ConstByteView in, ByteView out) {
  // RFC 3961 5.1, as the MIT implementation computes it: the input rotated by 13 bits per copy, the copies (lcm(in, out) bytes of them)
  // added up in ones'-complement arithmetic, out.size() bytes at a time.
  const uint64_t inbytes = in.size(), outbytes = out.size();
  out.fill(0);
  if (inbytes == 0 || outbytes == 0) [[unlikely]] return;
  uint64_t a = inbytes, b = outbytes;
  while (b) {
    const uint64_t t = a % b;
    a = b;
    b = t;
  }
  const uint64_t lcm = inbytes / a * outbytes;
  const uint64_t inbits = inbytes << 3;
  uint32_t carry = 0;
  for (uint64_t i = lcm; i-- > 0;) {
    const uint64_t msbit = ((inbits - 1) + ((inbits + 13) * (i / inbytes)) + ((inbytes - (i % inbytes)) << 3)) % inbits;
    const uint32_t hi = in[((inbytes - 1) - (msbit >> 3)) % inbytes], lo = in[(inbytes - (msbit >> 3)) % inbytes];
    carry += (((hi << 8) | lo) >> ((msbit & 7) + 1)) & 0xFF;
    carry += out[i % outbytes];
    out[i % outbytes] = uint8_t(carry);
    carry >>= 8;
  }
  if (carry) {
    for (uint64_t i = outbytes; i-- > 0;) {
      carry += out[i];
      out[i] = uint8_t(carry);
      carry >>= 8;
    }
  }
}

bool cts_encrypt(ConstByteView key, ByteView data) {
  crypto::Aes aes;
  if (!aes.set_key(key) || data.size() < 16) [[unlikely]] return false;
  uint8_t prev[16] = {}, block[16];
  if (data.size() == 16) {
    (void)ByteView(block).copy_from(ConstByteView(data));
    aes.encrypt_block(block, data.data());
    return true;
  }
  const uint64_t blocks = (data.size() + 15) / 16, last = data.size() - 16 * (blocks - 1);   // last: 1..16 bytes
  for (uint64_t b = 0; b + 2 < blocks; ++b) {
    ByteView p = data.subview(16 * b, 16);
    for (uint32_t i = 0; i < 16; ++i) block[i] = p[i] ^ prev[i];
    aes.encrypt_block(block, prev);
    (void)p.copy_from(ConstByteView(prev));
  }
  // The last two blocks: C(n-1) = E(P(n-1) ^ prev), Cn = E(Pn padded with zeros ^ C(n-1)); written as Cn, then C(n-1) cut to the last
  // block's length.
  ByteView pn1 = data.subview(16 * (blocks - 2), 16), pn = data.subview(16 * (blocks - 1), last);
  uint8_t cn1[16], cn[16];
  for (uint32_t i = 0; i < 16; ++i) block[i] = pn1[i] ^ prev[i];
  aes.encrypt_block(block, cn1);
  for (uint32_t i = 0; i < 16; ++i) block[i] = (i < last ? pn[i] : uint8_t{0}) ^ cn1[i];
  aes.encrypt_block(block, cn);
  (void)pn1.copy_from(ConstByteView(cn));
  (void)pn.copy_from(ConstByteView(cn1).first(last));
  return true;
}

bool cts_decrypt(ConstByteView key, ByteView data) {
  crypto::Aes aes;
  if (!aes.set_key(key) || data.size() < 16) [[unlikely]] return false;
  uint8_t prev[16] = {}, block[16], plain[16];
  if (data.size() == 16) {
    (void)ByteView(block).copy_from(ConstByteView(data));
    aes.decrypt_block(block, data.data());
    return true;
  }
  const uint64_t blocks = (data.size() + 15) / 16, last = data.size() - 16 * (blocks - 1);
  for (uint64_t b = 0; b + 2 < blocks; ++b) {
    ByteView c = data.subview(16 * b, 16);
    (void)ByteView(block).copy_from(ConstByteView(c));
    aes.decrypt_block(block, plain);
    for (uint32_t i = 0; i < 16; ++i) c[i] = plain[i] ^ prev[i];
    (void)ByteView(prev).copy_from(ConstByteView(block));
  }
  ByteView first = data.subview(16 * (blocks - 2), 16), tail = data.subview(16 * (blocks - 1), last);
  // `first` holds Cn, `tail` the start of C(n-1). D = D(Cn) = (Pn padded) ^ C(n-1): C(n-1)'s missing bytes are D's.
  uint8_t d[16], cn1[16];
  (void)ByteView(block).copy_from(ConstByteView(first));
  aes.decrypt_block(block, d);
  for (uint32_t i = 0; i < 16; ++i) cn1[i] = i < last ? tail[i] : d[i];
  uint8_t pn[16];
  for (uint32_t i = 0; i < last; ++i) pn[i] = d[i] ^ cn1[i];
  aes.decrypt_block(cn1, plain);
  for (uint32_t i = 0; i < 16; ++i) first[i] = plain[i] ^ prev[i];
  (void)tail.copy_from(ConstByteView(pn).first(last));
  secure_zero(ByteView(d));
  secure_zero(ByteView(plain));
  return true;
}

bool derive_key(const Key& base, ConstByteView constant, Key* out) {
  const uint32_t n = key_size(base.etype);
  if (n == 0 || base.size != n) [[unlikely]] return false;
  uint8_t bytes[32];
  if (is_aes_sha1(base.etype)) {
    // DK = random-to-key(DR(base, constant)); DR: n-fold the constant to a block, then encrypt it again and again (one block: CBC with a
    // zero IV, which is ECB) until there are enough bytes. random-to-key is the identity for AES.
    crypto::Aes aes;
    if (!aes.set_key(base.view())) [[unlikely]] return false;
    uint8_t block[16];
    nfold(constant, ByteView(block));
    for (uint32_t have = 0; have < n; have += 16) {
      uint8_t next[16];
      aes.encrypt_block(block, next);
      (void)ByteView(block).copy_from(ConstByteView(next));
      (void)ByteView(bytes).subview(have, 16).copy_from(ConstByteView(block));
    }
  } else if (is_aes_sha2(base.etype)) {
    if (!kdf_hmac_sha2(sha2_hash(base.etype), base.view(), constant, n * 8, ByteView(bytes).first(n))) [[unlikely]] return false;
  } else {
    return false;
  }
  const bool ok = out->set(base.etype, ConstByteView(bytes).first(n));
  secure_zero(ByteView(bytes));
  return ok;
}

bool kdf_hmac_sha2(crypto::HashKind hash, ConstByteView key, ConstByteView label, uint32_t bits, ByteView out) {
  // SP 800-108 in counter mode with HMAC (RFC 8009 3): K1 = HMAC(key, 00000001 | label | 00 | k), its first k bits. One iteration covers every
  // key size RFC 8009 needs (k at most the hash's size).
  const uint32_t hs = crypto::hash_size(hash);
  if (bits % 8 != 0 || bits / 8 > hs || out.size() != bits / 8 || label.size() > 64) [[unlikely]] return false;
  uint8_t input[4 + 64 + 1 + 4], mac[64];
  ByteWriter w{ByteView(input)};
  w.be32(1);
  w.bytes(label);
  w.u8(0);
  w.be32(bits);
  if (!w.ok()) [[unlikely]] return false;
  crypto::hmac(hash, key, w.written(), mac);
  const bool ok = out.copy_from(ConstByteView(mac).first(bits / 8));
  secure_zero(ByteView(mac));
  return ok;
}

// --- string-to-key ---

bool string_to_key(allocators::IAllocator& allocator, int32_t e, StringView password, StringView salt, ConstByteView params, Key* out) {
  if (e == etype::kRc4Hmac) {
    // RFC 4757 2: MD4 of the password in UTF-16LE (the NT hash); the salt is not used.
    ByteBuffer unicode(allocator);
    if (!util::append_utf16le(&unicode, password)) [[unlikely]] return false;
    uint8_t hash[16];
    crypto::md4(unicode.view(), hash);
    secure_zero(unicode.writable_view());
    const bool ok = out->set(e, ConstByteView(hash));
    secure_zero(ByteView(hash));
    return ok;
  }
  if (!is_aes_sha1(e) && !is_aes_sha2(e)) [[unlikely]] return false;
  // s2kparams: the iteration count as four bytes big-endian (RFC 3962 4 / RFC 8009 4); 4096 and 32768 are the defaults.
  uint32_t iterations = is_aes_sha1(e) ? 4096 : 32768;
  if (!params.empty()) {
    if (params.size() != 4) [[unlikely]] return false;
    iterations = (uint32_t(params[0]) << 24) | (uint32_t(params[1]) << 16) | (uint32_t(params[2]) << 8) | params[3];
    // (zero means 2^32 in RFC 3962; a KDC asking for that, or for more than 16 million, gets no answer rather than a stalled client)
    if (iterations == 0 || iterations > (1u << 24)) [[unlikely]] return false;
  }
  const uint32_t n = key_size(e);
  uint8_t tkey[32];
  Key temporary;
  bool ok;
  if (is_aes_sha1(e)) {
    ok = crypto::pbkdf2(crypto::HashKind::Sha1, password.bytes(), salt.bytes(), iterations, ByteView(tkey).first(n)) && temporary.set(e, ConstByteView(tkey).first(n));
    ok = ok && derive_key(temporary, StringView("kerberos").bytes(), out);
  } else {
    // saltp = enctype name | 0x00 | salt; key = KDF-HMAC-SHA2(tkey, "kerberos", k)
    ByteBuffer saltp(allocator);
    const StringView name = e == etype::kAes128Sha256 ? StringView("aes128-cts-hmac-sha256-128") : StringView("aes256-cts-hmac-sha384-192");
    ok = saltp.append(name.bytes()) && saltp.put8(0) && saltp.append(salt.bytes());
    ok = ok && crypto::pbkdf2(sha2_hash(e), password.bytes(), saltp.view(), iterations, ByteView(tkey).first(n)) && temporary.set(e, ConstByteView(tkey).first(n));
    ok = ok && derive_key(temporary, StringView("kerberos").bytes(), out);
  }
  secure_zero(ByteView(tkey));
  return ok;
}

bool random_key(int32_t e, crypto::IRandom& random, Key* out) {
  const uint32_t n = key_size(e);
  uint8_t bytes[32];
  if (n == 0 || !random.fill(ByteView(bytes).first(n))) [[unlikely]] return false;
  const bool ok = out->set(e, ConstByteView(bytes).first(n));
  secure_zero(ByteView(bytes));
  return ok;
}

// --- encrypt / decrypt ---

bool encrypt(allocators::IAllocator& allocator, const Key& key, uint32_t usage, ConstByteView plain, crypto::IRandom& random, ByteBuffer* out) {
  (void)allocator;
  if (!key.valid() || key.size != key_size(key.etype)) [[unlikely]] return false;
  const uint64_t start = out->size();
  if (key.etype == etype::kRc4Hmac) {
    // checksum(16) | RC4(K3, confounder(8) | plain), K1 = HMAC-MD5(key, usage), checksum = HMAC-MD5(K1, confounder | plain), K3 = HMAC-MD5(K1, checksum)
    uint8_t t[4], k1[16], k3[16];
    le32(t, rc4_usage(usage));
    hmac_md5(key.view(), ConstByteView(t), k1);
    if (!out->put_zeros(16 + 8) || !out->append(plain)) [[unlikely]] return false;
    ByteView all = out->writable_view().subview(start);
    if (!random.fill(all.subview(16, 8))) [[unlikely]] return false;
    hmac_md5(ConstByteView(k1), ConstByteView(all).subview(16), all.first(16).data());
    hmac_md5(ConstByteView(k1), ConstByteView(all).first(16), k3);
    crypto::Rc4 rc4;
    const bool ok = rc4.set_key(ConstByteView(k3));
    if (ok) rc4.apply(all.subview(16));
    secure_zero(ByteView(k1));
    secure_zero(ByteView(k3));
    return ok;
  }
  UsageKeys keys;
  if (!usage_keys(key, usage, &keys)) [[unlikely]] return false;
  // C = CTS(Ke, confounder(16) | plain); then the HMAC: over confounder | plain (RFC 3962), over IV(zero) | C (RFC 8009).
  if (!out->put_zeros(16) || !out->append(plain)) [[unlikely]] return false;
  ByteView body = out->writable_view().subview(start);
  if (!random.fill(body.first(16))) [[unlikely]] return false;
  uint8_t mac[64];
  const uint64_t body_size = body.size();
  if (is_aes_sha1(key.etype)) {
    crypto::hmac(crypto::HashKind::Sha1, ConstByteView(keys.ki).first(keys.ki_size), ConstByteView(body), mac);
    if (!cts_encrypt(ConstByteView(keys.ke).first(keys.ke_size), body)) [[unlikely]] return false;
    return out->append(ConstByteView(mac).first(12));
  }
  if (!cts_encrypt(ConstByteView(keys.ke).first(keys.ke_size), body)) [[unlikely]] return false;
  const crypto::HashKind h = sha2_hash(key.etype);
  // HMAC(Ki, 16 zero bytes | C), written out as RFC 2104 since the input is in two pieces.
  {
    const uint32_t bs = crypto::hash_block_size(h), hs = crypto::hash_size(h);
    uint8_t ipad[128], opad[128], ih[64];
    for (uint32_t i = 0; i < bs; ++i) {
      const uint8_t k = i < keys.ki_size ? keys.ki[i] : 0;
      ipad[i] = k ^ 0x36;
      opad[i] = k ^ 0x5C;
    }
    const uint8_t zero_iv[16] = {};
    crypto::Hasher inner(h);
    inner.update(ConstByteView(ipad).first(bs));
    inner.update(ConstByteView(zero_iv));
    inner.update(out->view().subview(start, body_size));
    inner.finish(ih);
    crypto::Hasher outer(h);
    outer.update(ConstByteView(opad).first(bs));
    outer.update(ConstByteView(ih).first(hs));
    outer.finish(mac);
  }
  return out->append(ConstByteView(mac).first(keys.ki_size));
}

bool decrypt(allocators::IAllocator& allocator, const Key& key, uint32_t usage, ConstByteView cipher, ByteBuffer* out) {
  (void)allocator;
  if (!key.valid() || key.size != key_size(key.etype)) [[unlikely]] return false;
  const uint64_t start = out->size();
  if (key.etype == etype::kRc4Hmac) {
    if (cipher.size() < 16 + 8) [[unlikely]] return false;
    uint8_t t[4], k1[16], k3[16], check[16];
    le32(t, rc4_usage(usage));
    hmac_md5(key.view(), ConstByteView(t), k1);
    hmac_md5(ConstByteView(k1), cipher.first(16), k3);
    if (!out->append(cipher.subview(16))) [[unlikely]] return false;
    ByteView data = out->writable_view().subview(start);
    crypto::Rc4 rc4;
    bool ok = rc4.set_key(ConstByteView(k3));
    if (ok) rc4.apply(data);
    hmac_md5(ConstByteView(k1), ConstByteView(data), check);
    ok = ok && crypto::equal_constant_time(check, cipher.data(), 16);
    secure_zero(ByteView(k1));
    secure_zero(ByteView(k3));
    if (!ok) [[unlikely]] {
      secure_zero(data);
      out->truncate(start);
      return false;
    }
    // Drop the confounder.
    (void)data.copy_from(ConstByteView(data).subview(8));
    out->truncate(out->size() - 8);
    return true;
  }
  UsageKeys keys;
  if (!usage_keys(key, usage, &keys)) [[unlikely]] return false;
  const uint32_t h = is_aes_sha1(key.etype) ? 12 : keys.ki_size;
  if (cipher.size() < 16 + h) [[unlikely]] return false;
  const ConstByteView body = cipher.first(cipher.size() - h), mac = cipher.subview(cipher.size() - h);
  uint8_t expected[64];
  if (is_aes_sha2(key.etype)) {
    // HMAC over IV | C before decrypting.
    const crypto::HashKind hk = sha2_hash(key.etype);
    const uint32_t bs = crypto::hash_block_size(hk), hs = crypto::hash_size(hk);
    uint8_t ipad[128], opad[128], ih[64];
    for (uint32_t i = 0; i < bs; ++i) {
      const uint8_t k = i < keys.ki_size ? keys.ki[i] : 0;
      ipad[i] = k ^ 0x36;
      opad[i] = k ^ 0x5C;
    }
    const uint8_t zero_iv[16] = {};
    crypto::Hasher inner(hk);
    inner.update(ConstByteView(ipad).first(bs));
    inner.update(ConstByteView(zero_iv));
    inner.update(body);
    inner.finish(ih);
    crypto::Hasher outer(hk);
    outer.update(ConstByteView(opad).first(bs));
    outer.update(ConstByteView(ih).first(hs));
    outer.finish(expected);
    if (!crypto::equal_constant_time(expected, mac.data(), h)) [[unlikely]] return false;
  }
  if (!out->append(body)) [[unlikely]] return false;
  ByteView data = out->writable_view().subview(start);
  if (!cts_decrypt(ConstByteView(keys.ke).first(keys.ke_size), data)) [[unlikely]] {
    out->truncate(start);
    return false;
  }
  if (is_aes_sha1(key.etype)) {
    crypto::hmac(crypto::HashKind::Sha1, ConstByteView(keys.ki).first(keys.ki_size), ConstByteView(data), expected);
    if (!crypto::equal_constant_time(expected, mac.data(), 12)) [[unlikely]] {
      secure_zero(data);
      out->truncate(start);
      return false;
    }
  }
  (void)data.copy_from(ConstByteView(data).subview(16));   // the confounder goes
  out->truncate(out->size() - 16);
  return true;
}

// --- checksums ---

bool make_checksum(allocators::IAllocator& allocator, const Key& key, int32_t type, uint32_t usage, ConstByteView data, uint8_t out[24]) {
  (void)allocator;
  if (type != checksum_type_for(key.etype) || !key.valid()) [[unlikely]] return false;
  if (type == cksumtype::kHmacMd5) {
    // RFC 4757 4: Ksign = HMAC-MD5(key, "signaturekey\0"), HMAC-MD5(Ksign, MD5(usage | data)).
    uint8_t ksign[16], t[4], tmp[16];
    static constexpr uint8_t kSignatureKey[] = {'s', 'i', 'g', 'n', 'a', 't', 'u', 'r', 'e', 'k', 'e', 'y', 0};
    hmac_md5(key.view(), ConstByteView(kSignatureKey), ksign);
    le32(t, rc4_usage(usage));
    crypto::Hasher md5(crypto::HashKind::Md5);
    md5.update(ConstByteView(t));
    md5.update(data);
    md5.finish(tmp);
    hmac_md5(ConstByteView(ksign), ConstByteView(tmp), out);
    secure_zero(ByteView(ksign));
    return true;
  }
  UsageKeys keys;
  if (!usage_keys(key, usage, &keys)) [[unlikely]] return false;
  uint8_t mac[64];
  const crypto::HashKind h = is_aes_sha1(key.etype) ? crypto::HashKind::Sha1 : sha2_hash(key.etype);
  crypto::hmac(h, ConstByteView(keys.kc).first(keys.kc_size), data, mac);
  const uint32_t n = checksum_size(type);
  (void)ArrayView<uint8_t>(out, 24).copy_from(ConstByteView(mac).first(n));
  secure_zero(ByteView(mac));
  return true;
}

bool verify_checksum(allocators::IAllocator& allocator, const Key& key, int32_t type, uint32_t usage, ConstByteView data, ConstByteView checksum) {
  uint8_t expected[24];
  const uint32_t n = checksum_size(type);
  if (n == 0 || checksum.size() != n || !make_checksum(allocator, key, type, usage, data, expected)) [[unlikely]] return false;
  return crypto::equal_constant_time(expected, checksum.data(), n);
}

// --- PRF, PRF+ and KRB-FX-CF2 ---

uint32_t prf_size(int32_t e) {
  switch (e) {
    case etype::kAes128Sha1:
    case etype::kAes256Sha1: return 16;
    case etype::kAes128Sha256: return 32;
    case etype::kAes256Sha384: return 48;
    case etype::kRc4Hmac: return 20;
    default: return 0;
  }
}

bool prf(const Key& key, ConstByteView input, uint8_t out[48]) {
  if (!key.valid() || key.size != key_size(key.etype)) [[unlikely]] return false;
  if (key.etype == etype::kRc4Hmac) {
    crypto::hmac(crypto::HashKind::Sha1, key.view(), input, out);
    return true;
  }
  if (is_aes_sha1(key.etype)) {
    // tmp = SHA-1(input) cut to the block size; PRF = E(DK(key, "prf"), tmp) with a zero IV (one block).
    uint8_t digest[20];
    crypto::Hasher sha1(crypto::HashKind::Sha1);
    sha1.update(input);
    sha1.finish(digest);
    Key dk;
    crypto::Aes aes;
    const bool ok = derive_key(key, StringView("prf").bytes(), &dk) && aes.set_key(dk.view());
    if (ok) aes.encrypt_block(digest, out);
    secure_zero(ByteView(digest));
    return ok;
  }
  if (!is_aes_sha2(key.etype)) [[unlikely]] return false;
  // KDF-HMAC-SHA2(key, "prf", input, k) = HMAC(key, 00000001 | "prf" | 00 | input | k), k the hash's length in bits.
  const crypto::HashKind h = sha2_hash(key.etype);
  const uint32_t hs = crypto::hash_size(h), bs = crypto::hash_block_size(h);
  uint8_t ipad[128], opad[128], ih[64];
  for (uint32_t i = 0; i < bs; ++i) {
    const uint8_t k = i < key.size ? key.bytes[i] : 0;
    ipad[i] = k ^ 0x36;
    opad[i] = k ^ 0x5C;
  }
  const uint8_t head[8] = {0, 0, 0, 1, 'p', 'r', 'f', 0};
  uint8_t bits[4];
  put_be32(bits, hs * 8);
  crypto::Hasher inner(h);
  inner.update(ConstByteView(ipad).first(bs));
  inner.update(ConstByteView(head));
  inner.update(input);
  inner.update(ConstByteView(bits));
  inner.finish(ih);
  crypto::Hasher outer(h);
  outer.update(ConstByteView(opad).first(bs));
  outer.update(ConstByteView(ih).first(hs));
  outer.finish(out);
  secure_zero(ByteView(ipad));
  secure_zero(ByteView(opad));
  return true;
}

bool prf_plus(const Key& key, ConstByteView input, ByteView out) {
  const uint32_t step = prf_size(key.etype);
  if (step == 0 || input.size() > 256 || out.size() > uint64_t{step} * 255) [[unlikely]] return false;
  uint8_t counted[1 + 256], block[48];
  ByteView whole(counted, 1 + input.size());
  if (!whole.subview(1).copy_from(input)) [[unlikely]] return false;
  uint64_t have = 0;
  for (uint32_t round = 1; have < out.size(); ++round) {
    whole[0] = static_cast<uint8_t>(round);
    if (!prf(key, ConstByteView(whole), block)) [[unlikely]] return false;
    const uint64_t take = out.size() - have < step ? out.size() - have : step;
    (void)out.subview(have, take).copy_from(ConstByteView(block).first(take));
    have += take;
  }
  secure_zero(ByteView(block));
  return true;
}

bool fx_cf2(const Key& k1, const Key& k2, StringView pepper1, StringView pepper2, Key* out) {
  // random-to-key is the identity for the AES types and rc4-hmac: the key is the XOR of the two PRF+ streams, k1's key length long.
  const uint32_t n = key_size(k1.etype);
  if (n == 0 || !k2.valid()) [[unlikely]] return false;
  uint8_t a[32], b[32];
  bool ok = prf_plus(k1, pepper1.bytes(), ByteView(a).first(n)) && prf_plus(k2, pepper2.bytes(), ByteView(b).first(n));
  for (uint32_t i = 0; i < n; ++i) a[i] ^= b[i];
  ok = ok && out->set(k1.etype, ConstByteView(a).first(n));
  secure_zero(ByteView(a));
  secure_zero(ByteView(b));
  return ok;
}

}  // namespace network::kerberos

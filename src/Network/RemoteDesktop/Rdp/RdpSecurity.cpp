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

#include "Network/RemoteDesktop/Rdp/RdpSecurity.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint32_t kCertChainVersion1 = 1, kCertChainVersion2 = 2;
constexpr uint32_t kSignatureAlgRsa = 1, kKeyExchangeAlgRsa = 1;
constexpr uint16_t kBlobRsaKey = 0x0006, kBlobRsaSignature = 0x0008;
constexpr uint32_t kRsa1Magic = 0x31415352;
constexpr uint32_t kMaxChainCertificates = 16;

// The salts that reduce a 128-bit key to 40 or 56 bits (5.3.5.1).
constexpr uint8_t kSalt[3] = {0xD1, 0x26, 0x9E};
// The CBC initialization vector of FIPS (5.3.5.2).
constexpr uint8_t kFipsIv[8] = {0x12, 0x34, 0x56, 0x78, 0x90, 0xAB, 0xCD, 0xEF};

void wipe_bytes(uint8_t* p, uint64_t n) {
  volatile uint8_t* v = p;
  for (uint64_t i = 0; i < n; ++i) v[i] = 0;
}

void copy_bytes(uint8_t* to, const uint8_t* from, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) to[i] = from[i];
}

// SaltedHash(S, I) = MD5(S + SHA(I + S + ClientRandom + ServerRandom)) (5.3.5.1).
void salted_hash(ConstByteView secret, ConstByteView input, ConstByteView client_random, ConstByteView server_random, uint8_t out[16]) {
  uint8_t sha[20];
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(input);
  sha1.update(secret);
  sha1.update(client_random);
  sha1.update(server_random);
  sha1.finish(sha);
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(secret);
  md5.update(ConstByteView(sha, sizeof sha));
  md5.finish(out);
  wipe_bytes(sha, sizeof sha);
}

// Three salted hashes with the labels `a`, `aa`, `aaa` (as "A", "BB", "CCC" or "X", "YY", "ZZZ").
void triple_hash(ConstByteView secret, const uint8_t labels[3], ConstByteView client_random, ConstByteView server_random, uint8_t out[48]) {
  const uint8_t one[1] = {labels[0]}, two[2] = {labels[1], labels[1]}, three[3] = {labels[2], labels[2], labels[2]};
  salted_hash(secret, ConstByteView(one, 1), client_random, server_random, out);
  salted_hash(secret, ConstByteView(two, 2), client_random, server_random, out + 16);
  salted_hash(secret, ConstByteView(three, 3), client_random, server_random, out + 32);
}

// FinalHash(K) = MD5(K + ClientRandom + ServerRandom).
void final_hash(const uint8_t key[16], ConstByteView client_random, ConstByteView server_random, uint8_t out[16]) {
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(ConstByteView(key, 16));
  md5.update(client_random);
  md5.update(server_random);
  md5.finish(out);
}

// 40 and 56 bits: the first 64 bits with the salt over their front.
void reduce_key(uint8_t key[16], uint32_t method) {
  if (method == kEncryption40Bit) copy_bytes(key, kSalt, 3);
  else if (method == kEncryption56Bit) key[0] = kSalt[0];
}

uint8_t reverse_bits(uint8_t b) {
  b = static_cast<uint8_t>((b & 0xF0) >> 4 | (b & 0x0F) << 4);
  b = static_cast<uint8_t>((b & 0xCC) >> 2 | (b & 0x33) << 2);
  return static_cast<uint8_t>((b & 0xAA) >> 1 | (b & 0x55) << 1);
}

}  // namespace

// --- certificates ---------------------------------------------------------------------------------------------------------------------

bool parse_server_certificate(ConstByteView certificate, ServerKey* out) {
  ByteReader c(certificate);
  const uint32_t version = c.le32() & 0x7FFFFFFF;   // (the top bit says the certificate is temporary)
  if (!c.ok()) [[unlikely]] return false;
  *out = ServerKey();
  if (version == kCertChainVersion1) {
    // PROPRIETARYSERVERCERTIFICATE: dwSigAlgId, dwKeyAlgId, the RSA key blob, the signature blob.
    const uint32_t signature_alg = c.le32(), key_alg = c.le32();
    const uint16_t blob_type = c.le16();
    ByteReader key(c.take(c.le16()));
    const uint16_t signature_type = c.le16();
    const ConstByteView signature = c.take(c.le16());
    (void)signature;   // (made with Microsoft's published key: it proves nothing about the server)
    if (!c.ok() || signature_alg != kSignatureAlgRsa || key_alg != kKeyExchangeAlgRsa || blob_type != kBlobRsaKey || signature_type != kBlobRsaSignature) [[unlikely]]
      return false;
    // RSA_PUBLIC_KEY: magic "RSA1", keylen (the modulus field: the modulus and 8 zero bytes), bitlen, datalen, pubExp, the modulus.
    const uint32_t magic = key.le32(), key_length = key.le32(), bits = key.le32(), data_length = key.le32(), exponent = key.le32();
    if (!key.ok() || magic != kRsa1Magic || bits % 8 != 0 || bits / 8 < 64 || bits / 8 > kMaxModulusBytes || key_length != bits / 8 + 8 ||
        data_length >= key_length || exponent == 0) [[unlikely]]
      return false;
    out->modulus_bytes = bits / 8;
    const ConstByteView modulus_le = key.take(key_length);
    if (!key.ok()) [[unlikely]] return false;
    for (uint32_t i = 0; i < out->modulus_bytes; ++i) out->modulus[i] = modulus_le[out->modulus_bytes - 1 - i];
    for (int i = 0; i < 4; ++i) out->exponent[i] = static_cast<uint8_t>(exponent >> (24 - 8 * i));
    if (out->modulus[0] == 0) [[unlikely]] return false;   // (bitlen says how long the modulus is: no leading zero byte)
    return true;
  }
  if (version != kCertChainVersion2) [[unlikely]] return false;
  // X509 certificate chain: NumCertBlobs, then each certificate counted; the server's key is in the last one.
  const uint32_t count = c.le32();
  if (!c.ok() || count == 0 || count > kMaxChainCertificates) [[unlikely]] return false;
  ConstByteView leaf;
  for (uint32_t i = 0; i < count; ++i) leaf = c.take(c.le32());
  crypto::Certificate cert;
  if (!c.ok() || crypto::parse_certificate(leaf, &cert) != crypto::CertStatus::Ok || cert.key_type != crypto::KeyType::Rsa) [[unlikely]] return false;
  ConstByteView m = cert.rsa_modulus, e = cert.rsa_exponent;
  while (m.size() && m[0] == 0) m = m.subview(1);
  while (e.size() && e[0] == 0) e = e.subview(1);
  if (m.size() < 64 || m.size() > kMaxModulusBytes || e.size() == 0 || e.size() > 4) [[unlikely]] return false;
  out->modulus_bytes = static_cast<uint32_t>(m.size());
  (void)ByteView(out->modulus, out->modulus_bytes).copy_from(m);
  for (uint64_t i = 0; i < e.size(); ++i) out->exponent[4 - e.size() + i] = e[i];
  out->x509 = true;
  return true;
}

void server_key_fingerprint(const ServerKey& key, uint8_t out[32]) {
  crypto::Hasher sha(crypto::HashKind::Sha256);
  sha.update(key.modulus_view());
  sha.update(key.exponent_view());
  sha.finish(out);
}

bool rsa_encrypt_little_endian(const ServerKey& key, ConstByteView secret, crypto::IRandom& random, ByteBuffer* out) {
  const uint32_t k = key.modulus_bytes;
  if (k == 0 || k > kMaxModulusBytes || secret.size() >= k) [[unlikely]] return false;
  uint8_t message[kMaxModulusBytes], encrypted[kMaxModulusBytes];
  for (uint32_t i = 0; i < k; ++i) message[i] = 0;
  for (uint64_t i = 0; i < secret.size(); ++i) message[k - 1 - i] = secret[i];
  const bool ok = crypto::rsa_encrypt(crypto::RsaEncryption::None, crypto::HashKind::Sha1, ConstByteView(), key.modulus_view(), key.exponent_view(),
                                      ConstByteView(message, k), random, ByteView(encrypted, k));
  wipe_bytes(message, sizeof message);
  if (!ok) [[unlikely]] return false;
  bool appended = out->reserve_more(uint64_t{k} + 8);
  for (uint32_t i = 0; appended && i < k; ++i) appended = out->put8(encrypted[k - 1 - i]);
  return appended && out->put_zeros(8);
}

// --- the session keys -------------------------------------------------------------------------------------------------------------------

void RdpSecurity::wipe() {
  wipe_bytes(mac_key_, sizeof mac_key_);
  wipe_bytes(encrypt_key_, sizeof encrypt_key_);
  wipe_bytes(decrypt_key_, sizeof decrypt_key_);
  wipe_bytes(encrypt_initial_, sizeof encrypt_initial_);
  wipe_bytes(decrypt_initial_, sizeof decrypt_initial_);
  wipe_bytes(hmac_key_, sizeof hmac_key_);
  wipe_bytes(encrypt_chain_, sizeof encrypt_chain_);
  wipe_bytes(decrypt_chain_, sizeof decrypt_chain_);
  encrypt_rc4_.wipe();
  decrypt_rc4_.wipe();
  encrypt_des_ = crypto::TripleDes();
  decrypt_des_ = crypto::TripleDes();
  method_ = kEncryptionNone;
  key_bytes_ = 0;
  encrypt_uses_ = decrypt_uses_ = encrypt_total_ = decrypt_total_ = 0;
}

void RdpSecurity::fips_expand_key(const uint8_t in[21], uint8_t out[24]) {
  // As Windows does it: the bits of each byte reversed, cut into 24 groups of 7 (each in the top of a byte), reversed back, and the low bit
  // set for odd parity.
  uint8_t buf[22];
  for (int i = 0; i < 21; ++i) buf[i] = reverse_bits(in[i]);
  buf[21] = 0;
  for (uint32_t i = 0, b = 0; i < 24; ++i, b += 7) {
    const uint32_t p = b / 8, r = b % 8;
    const uint32_t c = (uint32_t{buf[p]} << 8 | buf[p + 1]) << r;   // (the 7 bits from byte p, and from p + 1 when they straddle it)
    out[i] = static_cast<uint8_t>((c >> 8) & 0xFE);
  }
  for (int i = 0; i < 24; ++i) {
    const uint8_t v = reverse_bits(out[i]);
    const uint8_t ones = static_cast<uint8_t>(__builtin_popcount(v & 0xFE));
    out[i] = static_cast<uint8_t>((v & 0xFE) | ((ones & 1) ^ 1));
  }
  wipe_bytes(buf, sizeof buf);
}

bool RdpSecurity::establish(uint32_t method, ConstByteView client_random, ConstByteView server_random, bool server_end) {
  wipe();
  if (client_random.size() != kRandomBytes || server_random.size() != kRandomBytes) [[unlikely]] return false;
  if (method == kEncryptionFips) {
    // 5.3.5.2: the encryption keys from halves of the randoms, the HMAC key from both.
    uint8_t encrypt_t[21], decrypt_t[21], encrypt_key[24], decrypt_key[24];
    crypto::Hasher sha(crypto::HashKind::Sha1);
    sha.update(client_random.subview(16, 16));
    sha.update(server_random.subview(16, 16));
    sha.finish(encrypt_t);
    encrypt_t[20] = encrypt_t[0];
    sha.update(client_random.first(16));
    sha.update(server_random.first(16));
    sha.finish(decrypt_t);
    decrypt_t[20] = decrypt_t[0];
    sha.update(ConstByteView(decrypt_t, 20));
    sha.update(ConstByteView(encrypt_t, 20));
    sha.finish(hmac_key_);
    fips_expand_key(encrypt_t, encrypt_key);
    fips_expand_key(decrypt_t, decrypt_key);
    const bool keyed = server_end ? encrypt_des_.set_key(ConstByteView(decrypt_key, 24)) && decrypt_des_.set_key(ConstByteView(encrypt_key, 24))
                                  : encrypt_des_.set_key(ConstByteView(encrypt_key, 24)) && decrypt_des_.set_key(ConstByteView(decrypt_key, 24));
    wipe_bytes(encrypt_t, sizeof encrypt_t);
    wipe_bytes(decrypt_t, sizeof decrypt_t);
    wipe_bytes(encrypt_key, sizeof encrypt_key);
    wipe_bytes(decrypt_key, sizeof decrypt_key);
    if (!keyed) [[unlikely]] return false;
    copy_bytes(encrypt_chain_, kFipsIv, 8);
    copy_bytes(decrypt_chain_, kFipsIv, 8);
    method_ = method;
    return true;
  }
  if (method != kEncryption40Bit && method != kEncryption56Bit && method != kEncryption128Bit) [[unlikely]] return false;
  // 5.3.5.1: PreMasterSecret, MasterSecret, SessionKeyBlob; the MAC key and the two RC4 keys.
  static const uint8_t kMasterLabels[3] = {'A', 'B', 'C'}, kBlobLabels[3] = {'X', 'Y', 'Z'};
  uint8_t premaster[48], master[48], blob[48];
  copy_bytes(premaster, client_random.data(), 24);
  copy_bytes(premaster + 24, server_random.data(), 24);
  triple_hash(ConstByteView(premaster, 48), kMasterLabels, client_random, server_random, master);
  triple_hash(ConstByteView(master, 48), kBlobLabels, client_random, server_random, blob);
  copy_bytes(mac_key_, blob, 16);
  uint8_t client_decrypt[16], client_encrypt[16];
  final_hash(blob + 16, client_random, server_random, client_decrypt);
  final_hash(blob + 32, client_random, server_random, client_encrypt);
  copy_bytes(encrypt_key_, server_end ? client_decrypt : client_encrypt, 16);
  copy_bytes(decrypt_key_, server_end ? client_encrypt : client_decrypt, 16);
  wipe_bytes(premaster, sizeof premaster);
  wipe_bytes(master, sizeof master);
  wipe_bytes(blob, sizeof blob);
  wipe_bytes(client_decrypt, sizeof client_decrypt);
  wipe_bytes(client_encrypt, sizeof client_encrypt);
  reduce_key(mac_key_, method);
  reduce_key(encrypt_key_, method);
  reduce_key(decrypt_key_, method);
  key_bytes_ = method == kEncryption128Bit ? 16 : 8;
  copy_bytes(encrypt_initial_, encrypt_key_, 16);
  copy_bytes(decrypt_initial_, decrypt_key_, 16);
  if (!encrypt_rc4_.set_key(ConstByteView(encrypt_key_, key_bytes_)) || !decrypt_rc4_.set_key(ConstByteView(decrypt_key_, key_bytes_))) [[unlikely]] {
    wipe();
    return false;
  }
  method_ = method;
  return true;
}

// --- MACs and key updates ----------------------------------------------------------------------------------------------------------------

void RdpSecurity::mac(ConstByteView key, ConstByteView data, const uint32_t* salted_count, uint8_t out[kSignatureBytes]) {
  uint8_t pad[48], sha[20], md5[16];
  const uint32_t n = static_cast<uint32_t>(data.size());
  const uint8_t length[4] = {static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n >> 16), static_cast<uint8_t>(n >> 24)};
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(key);
  for (uint8_t& b : pad) b = 0x36;
  sha1.update(ConstByteView(pad, 40));
  sha1.update(ConstByteView(length, 4));
  sha1.update(data);
  if (salted_count) {
    const uint32_t c = *salted_count;
    const uint8_t count[4] = {static_cast<uint8_t>(c), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 24)};
    sha1.update(ConstByteView(count, 4));
  }
  sha1.finish(sha);
  crypto::Hasher m(crypto::HashKind::Md5);
  m.update(key);
  for (uint8_t& b : pad) b = 0x5C;
  m.update(ConstByteView(pad, 48));
  m.update(ConstByteView(sha, 20));
  m.finish(md5);
  copy_bytes(out, md5, kSignatureBytes);
}

void RdpSecurity::update_key(ConstByteView initial, ByteView current, uint32_t method) {
  // 5.3.7: SHA(initial + pad1 + current), MD5(initial + pad2 + that), then RC4 of the result under itself.
  const uint64_t n = current.size();
  if (n != 8 && n != 16) [[unlikely]] return;
  uint8_t pad[48], sha[20], temp[16];
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(initial.first(n));
  for (uint8_t& b : pad) b = 0x36;
  sha1.update(ConstByteView(pad, 40));
  sha1.update(current);
  sha1.finish(sha);
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(initial.first(n));
  for (uint8_t& b : pad) b = 0x5C;
  md5.update(ConstByteView(pad, 48));
  md5.update(ConstByteView(sha, 20));
  md5.finish(temp);
  crypto::Rc4 rc4;
  if (rc4.set_key(ConstByteView(temp, n))) {
    rc4.apply(ByteView(temp, n));
    (void)current.copy_from(ConstByteView(temp, n));
  }
  if (method == kEncryption40Bit) copy_bytes(current.data(), kSalt, 3);
  else if (method == kEncryption56Bit) current[0] = kSalt[0];
  wipe_bytes(sha, sizeof sha);
  wipe_bytes(temp, sizeof temp);
}

// --- encrypting and decrypting ------------------------------------------------------------------------------------------------------------

bool RdpSecurity::encrypt(ByteBuffer* buffer, uint64_t offset, bool salted, uint8_t signature[kSignatureBytes], uint8_t* padding) {
  *padding = 0;
  if (offset > buffer->size()) [[unlikely]] return false;
  if (fips()) return encrypt_fips(buffer, offset, signature, padding);
  if (!active()) [[unlikely]] return false;
  if (encrypt_uses_ >= kKeyUpdateInterval) {
    update_key(ConstByteView(encrypt_initial_, key_bytes_), ByteView(encrypt_key_, key_bytes_), method_);
    if (!encrypt_rc4_.set_key(ConstByteView(encrypt_key_, key_bytes_))) [[unlikely]] return false;
    encrypt_uses_ = 0;
  }
  const ByteView data = buffer->writable_view().subview(offset);
  const uint32_t count = encrypt_total_;
  mac(ConstByteView(mac_key_, key_bytes_), data, salted ? &count : nullptr, signature);
  encrypt_rc4_.apply(data);
  ++encrypt_uses_;
  ++encrypt_total_;
  return true;
}

bool RdpSecurity::decrypt(ByteView data, const uint8_t signature[kSignatureBytes], uint8_t padding, bool salted, uint64_t* length) {
  if (fips()) return decrypt_fips(data, signature, padding, length);
  if (!active() || padding != 0) [[unlikely]] return false;
  if (decrypt_uses_ >= kKeyUpdateInterval) {
    update_key(ConstByteView(decrypt_initial_, key_bytes_), ByteView(decrypt_key_, key_bytes_), method_);
    if (!decrypt_rc4_.set_key(ConstByteView(decrypt_key_, key_bytes_))) [[unlikely]] return false;
    decrypt_uses_ = 0;
  }
  decrypt_rc4_.apply(data);
  const uint32_t count = decrypt_total_;
  ++decrypt_uses_;
  ++decrypt_total_;
  uint8_t check[kSignatureBytes];
  mac(ConstByteView(mac_key_, key_bytes_), data, salted ? &count : nullptr, check);
  *length = data.size();
  return crypto::equal_constant_time(check, signature, kSignatureBytes);
}

void RdpSecurity::fips_signature(ConstByteView data, uint32_t count, uint8_t out[kSignatureBytes]) const {
  // 5.3.6.2: First64Bits(HMAC-SHA1(key, data + count)).
  crypto::Hasher inner(crypto::HashKind::Sha1), outer(crypto::HashKind::Sha1);
  uint8_t pad[64], digest[20];
  for (int i = 0; i < 64; ++i) pad[i] = static_cast<uint8_t>((i < 20 ? hmac_key_[i] : 0) ^ 0x36);
  inner.update(ConstByteView(pad, 64));
  inner.update(data);
  const uint8_t c[4] = {static_cast<uint8_t>(count), static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count >> 16), static_cast<uint8_t>(count >> 24)};
  inner.update(ConstByteView(c, 4));
  inner.finish(digest);
  for (int i = 0; i < 64; ++i) pad[i] = static_cast<uint8_t>((i < 20 ? hmac_key_[i] : 0) ^ 0x5C);
  outer.update(ConstByteView(pad, 64));
  outer.update(ConstByteView(digest, 20));
  outer.finish(digest);
  copy_bytes(out, digest, kSignatureBytes);
  wipe_bytes(pad, sizeof pad);
}

bool RdpSecurity::encrypt_fips(ByteBuffer* buffer, uint64_t offset, uint8_t signature[kSignatureBytes], uint8_t* padding) {
  const uint64_t length = buffer->size() - offset;
  fips_signature(buffer->view().subview(offset), encrypt_total_, signature);
  const uint8_t pad = static_cast<uint8_t>((8 - length % 8) % 8);
  if (!buffer->put_zeros(pad)) [[unlikely]] return false;
  const ByteView data = buffer->writable_view().subview(offset);
  for (uint64_t at = 0; at + 8 <= data.size(); at += 8) {
    uint8_t block[8];
    for (int i = 0; i < 8; ++i) block[i] = static_cast<uint8_t>(data[at + i] ^ encrypt_chain_[i]);
    encrypt_des_.encrypt_block(block, encrypt_chain_);
    (void)data.subview(at, 8).copy_from(ConstByteView(encrypt_chain_, 8));
  }
  *padding = pad;
  ++encrypt_total_;
  return true;
}

bool RdpSecurity::decrypt_fips(ByteView data, const uint8_t signature[kSignatureBytes], uint8_t padding, uint64_t* length) {
  if (data.size() % 8 != 0 || padding > 7 || padding > data.size()) [[unlikely]] return false;
  for (uint64_t at = 0; at + 8 <= data.size(); at += 8) {
    uint8_t in[8], out[8];
    for (int i = 0; i < 8; ++i) in[i] = data[at + i];
    decrypt_des_.decrypt_block(in, out);
    for (int i = 0; i < 8; ++i) {
      data[at + i] = static_cast<uint8_t>(out[i] ^ decrypt_chain_[i]);
      decrypt_chain_[i] = in[i];
    }
  }
  *length = data.size() - padding;
  uint8_t check[kSignatureBytes];
  fips_signature(data.first(*length), decrypt_total_, check);
  ++decrypt_total_;
  return crypto::equal_constant_time(check, signature, kSignatureBytes);
}

}  // namespace network::remote::rdp

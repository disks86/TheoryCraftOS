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

#include "Database/MySql/MySqlAuth.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"

namespace database::mysql {

namespace {

struct Plugin {
  AuthMethod method;
  const char* name;
};
constexpr Plugin kPlugins[] = {
    {AuthMethod::Native, "mysql_native_password"},      {AuthMethod::CachingSha2, "caching_sha2_password"}, {AuthMethod::Sha256, "sha256_password"},
    {AuthMethod::ClearText, "mysql_clear_password"},    {AuthMethod::Ed25519, "client_ed25519"},
};

// One element of a DER encoding: its tag and its contents, taken off the front of `in`. False if it does not fit.
bool take_der(ConstByteView* in, uint8_t tag, ConstByteView* contents) {
  if (in->size() < 2 || (*in)[0] != tag) return false;
  uint64_t length = (*in)[1], at = 2;
  if (length & 0x80) {
    const uint64_t bytes = length & 0x7F;
    if (bytes == 0 || bytes > 4 || in->size() - at < bytes) [[unlikely]] return false;
    length = 0;
    for (const uint8_t b : in->subview(at, bytes)) length = (length << 8) | b;
    at += bytes;
  }
  if (in->size() - at < length) [[unlikely]] return false;
  *contents = in->subview(at, length);
  *in = in->subview(at + length);
  return true;
}

constexpr uint8_t kDerInteger = 0x02, kDerBitString = 0x03, kDerOid = 0x06, kDerSequence = 0x30;

// A SubjectPublicKeyInfo (RFC 5280) with an RSA key (RFC 8017): the numbers without leading zeros.
bool parse_rsa_key(ConstByteView der, ConstByteView* modulus, ConstByteView* exponent) {
  static const uint8_t kRsaOid[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};   // 1.2.840.113549.1.1.1
  ConstByteView info, algorithm, oid, bits, key;
  if (!take_der(&der, kDerSequence, &info) || !take_der(&info, kDerSequence, &algorithm) || !take_der(&algorithm, kDerOid, &oid)) return false;
  if (!StringView(oid).equals(StringView(ConstByteView(kRsaOid)))) return false;
  if (!take_der(&info, kDerBitString, &bits) || bits.empty() || bits[0] != 0) return false;
  bits = bits.dropped(1);
  if (!take_der(&bits, kDerSequence, &key) || !take_der(&key, kDerInteger, modulus) || !take_der(&key, kDerInteger, exponent)) return false;
  while (!modulus->empty() && (*modulus)[0] == 0) *modulus = modulus->dropped(1);
  while (!exponent->empty() && (*exponent)[0] == 0) *exponent = exponent->dropped(1);
  return !modulus->empty() && !exponent->empty();
}

// Overwrites secrets in a way the compiler does not drop.
void wipe(ByteView secret) {
  volatile uint8_t* p = secret.data();
  for (uint64_t i = 0; i < secret.size(); ++i) p[i] = 0;
}

}  // namespace

AuthMethod auth_method(StringView plugin) {
  for (const Plugin& p : kPlugins)
    if (plugin.equals(p.name)) return p.method;
  return AuthMethod::Unknown;
}

const char* auth_plugin_name(AuthMethod method) {
  for (const Plugin& p : kPlugins)
    if (p.method == method) return p.name;
  return "";
}

void native_password_proof(StringView password, ConstByteView nonce, uint8_t (&out)[20]) {
  uint8_t once[20], twice[20];
  crypto::hash(crypto::HashKind::Sha1, password.bytes(), once);
  crypto::hash(crypto::HashKind::Sha1, ConstByteView(once), twice);
  crypto::Hasher hasher(crypto::HashKind::Sha1);
  hasher.update(nonce);
  hasher.update(ConstByteView(twice));
  hasher.finish(out);
  for (uint32_t i = 0; i < 20; ++i) out[i] ^= once[i];
  wipe(ByteView(once));
  wipe(ByteView(twice));
}

void caching_sha2_proof(StringView password, ConstByteView nonce, uint8_t (&out)[32]) {
  uint8_t once[32], twice[32];
  crypto::hash(crypto::HashKind::Sha256, password.bytes(), once);
  crypto::hash(crypto::HashKind::Sha256, ConstByteView(once), twice);
  crypto::Hasher hasher(crypto::HashKind::Sha256);
  hasher.update(ConstByteView(twice));
  hasher.update(nonce);
  hasher.finish(out);
  for (uint32_t i = 0; i < 32; ++i) out[i] ^= once[i];
  wipe(ByteView(once));
  wipe(ByteView(twice));
}

DbStatus encrypt_password(StringView password, ConstByteView nonce, StringView pem, crypto::IRandom& random, ByteBuffer* out) {
  allocators::IAllocator& allocator = out->allocator();
  List<UniquePointer<ByteBuffer>> keys(allocator);
  ConstByteView modulus, exponent;
  if (nonce.empty() || !crypto::pem_blocks(pem, "PUBLIC KEY", allocator, &keys) || keys.count() == 0) [[unlikely]] return DbStatus::Protocol;
  if (!parse_rsa_key(keys[0]->view(), &modulus, &exponent)) [[unlikely]] return DbStatus::Protocol;
  const uint32_t bits = crypto::rsa_modulus_bits(modulus);
  if (bits < crypto::kRsaMinBits || bits > crypto::kRsaMaxBits || (modulus[modulus.size() - 1] & 1) == 0) [[unlikely]] return DbStatus::Protocol;
  const uint64_t size = (uint64_t{bits} + 7) / 8;
  constexpr uint64_t kOaepOverhead = 2 * 20 + 2;   // (two SHA-1 hashes and two bytes)
  if (password.size() + 1 > size - kOaepOverhead) [[unlikely]] return DbStatus::InvalidArgument;

  ByteBuffer mixed(allocator);
  if (!mixed.append(password.bytes()) || !mixed.put8(0)) [[unlikely]] return DbStatus::OutOfMemory;
  const ByteView text = mixed.writable_view();
  for (uint64_t i = 0; i < text.size(); ++i) text[i] ^= nonce[i % nonce.size()];
  out->clear();
  if (!out->put_zeros(size)) [[unlikely]] return DbStatus::OutOfMemory;
  const bool encrypted = crypto::rsa_encrypt(crypto::RsaEncryption::Oaep, crypto::HashKind::Sha1, ConstByteView(), modulus, exponent, mixed.view(), random, out->writable_view());
  wipe(text);
  return encrypted ? DbStatus::Ok : DbStatus::NotSupported;
}

}  // namespace database::mysql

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

#pragma once
#include <stdint.h>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Ffdh.hpp"
#include "Crypto/Random.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/StringView.hpp"

namespace network::tls {

// TLS 1.2 (RFC 5246, with RFC 5289 / 7905 suites) and TLS 1.3 (RFC 8446) building blocks: the cipher suite table, key derivation and the
// record protection (AEAD) layer. The handshake itself is in TlsSocket.

// The record protection of a suite: the AEAD ones (TLS 1.2 and 1.3), and AES-CBC with an HMAC (TLS 1.2 only, RFC 5246 6.2.3.2; encrypt-then-MAC when the
// server agrees to RFC 7366).
enum class AeadKind : uint8_t { Aes128Gcm, Aes256Gcm, ChaCha20Poly1305, Aes128Cbc, Aes256Cbc };
// The kind of server certificate a TLS 1.2 suite needs; Anon: none at all (the DH_anon and ECDH_anon suites, RFC 5246 A.5 and RFC 4492 2.5, which
// TlsSocket offers only with TlsConfig::anonymous).
enum class SuiteAuth : uint8_t { Any, Rsa, Ecdsa, Anon };
// The key exchange of a TLS 1.2 suite: elliptic-curve Diffie-Hellman (the ECDHE and ECDH_anon suites), or finite-field Diffie-Hellman with the group the
// server sends (DH_anon and DHE_RSA; RFC 7919's named groups when the server takes one the client offered).
enum class SuiteKx : uint8_t { Ecdhe, Dhe };

struct CipherSuite {
  uint16_t id;
  const char* name;
  AeadKind aead;
  crypto::HashKind hash;   // the PRF hash (TLS 1.2) or the HKDF hash (TLS 1.3)
  bool tls13;
  SuiteAuth auth;
  crypto::HashKind mac = crypto::HashKind::Sha256;   // the HMAC of the records of a CBC suite
  SuiteKx kx = SuiteKx::Ecdhe;
  bool cbc() const { return aead == AeadKind::Aes128Cbc || aead == AeadKind::Aes256Cbc; }
  bool anonymous() const { return auth == SuiteAuth::Anon; }
};
const CipherSuite* find_suite(uint16_t id);
constexpr uint32_t aead_key_size(AeadKind k) { return k == AeadKind::Aes128Gcm || k == AeadKind::Aes128Cbc ? 16 : 32; }

// Content types
constexpr uint8_t kChangeCipherSpec = 20, kAlert = 21, kHandshake = 22, kApplicationData = 23;
constexpr uint32_t kMaxPlaintext = 16384;
constexpr uint32_t kMaxRecordPayload = kMaxPlaintext + 2048;   // what a TLS 1.2 peer may send; TLS 1.3 allows 256 bytes of expansion
constexpr uint32_t kRecordHeader = 5;

// Protects (seal) or unprotects (open) records in one direction with one key set. Before keys are set the layer is inactive and records pass
// as they are. `seal` and `open` keep the record sequence number.
class RecordProtection {
 public:
  bool active() const { return active_; }
  void reset();
  // TLS 1.3: `iv` is the 12-byte write_iv. TLS 1.2 AES-GCM: `iv` is the 4-byte implicit salt (the explicit nonce is the sequence number);
  // TLS 1.2 ChaCha20-Poly1305: the 12-byte IV XORed with the sequence number. `iv_length` says which.
  bool set_keys(AeadKind kind, bool tls13, const uint8_t* key, const uint8_t* iv, uint32_t iv_length);
  // TLS 1.2 AES-CBC: the encryption key, the MAC key (as long as the MAC) and whether the MAC covers the ciphertext (encrypt-then-MAC). `random` makes the
  // IV of each record we send.
  bool set_cbc_keys(AeadKind kind, crypto::HashKind mac, const uint8_t* key, const uint8_t* mac_key, bool encrypt_then_mac, crypto::IRandom* random);
  // Builds the record for `plain` (header included) into `out`; returns its length, 0 if `capacity` is too small. Inactive: a plain record.
  uint32_t seal(uint8_t type, ConstByteView plain, uint8_t* out, uint32_t capacity);
  // Decrypts `payload` (the record without its header) in place. On success `*plain` is the plaintext inside the payload and `*type` the
  // content type (the real one for TLS 1.3). False if the record does not authenticate or is malformed. Inactive: the payload as it is.
  bool open(uint8_t header_type, uint8_t* payload, uint32_t length, ConstByteView* plain, uint8_t* type);
  uint64_t sequence() const { return sequence_; }

 private:
  bool active_ = false, tls13_ = false;
  AeadKind kind_ = AeadKind::Aes128Gcm;
  crypto::AesGcm gcm_;
  crypto::ChaCha20Poly1305 chacha_;
  // AES-CBC
  uint32_t seal_cbc(uint8_t type, ConstByteView plain, uint8_t* out, uint32_t capacity);
  bool open_cbc(uint8_t header_type, uint8_t* payload, uint32_t length, ConstByteView* plain);
  void cbc_mac(uint8_t type, uint32_t length_field, ConstByteView data, uint8_t* out) const;
  bool cbc() const { return kind_ == AeadKind::Aes128Cbc || kind_ == AeadKind::Aes256Cbc; }
  crypto::Aes aes_;
  crypto::HashKind mac_hash_ = crypto::HashKind::Sha256;
  uint8_t mac_key_[48] = {};
  uint32_t mac_size_ = 0;
  bool etm_ = false;
  crypto::IRandom* random_ = nullptr;
  uint8_t iv_[12] = {};
  uint32_t iv_length_ = 0;
  uint64_t sequence_ = 0;
};

// TLS 1.2 PRF (RFC 5246 5): P_hash(secret, label | seed1 | seed2). `out` of any length.
void tls12_prf(crypto::HashKind hash, ConstByteView secret, const char* label, ConstByteView seed1, ConstByteView seed2, ByteView out);

// TLS 1.3: HKDF-Expand-Label (RFC 8446 7.1) and Derive-Secret. `secret` is hash-length bytes; derive_secret's `transcript_hash` is hash-length too.
bool hkdf_expand_label(crypto::HashKind hash, ConstByteView secret, const char* label, ConstByteView context, ByteView out);
bool derive_secret(crypto::HashKind hash, ConstByteView secret, const char* label, ConstByteView transcript_hash, uint8_t* out);

// Keying material exporters. TLS 1.2 (RFC 5705 4): PRF(master_secret, label, client_random | server_random [| u16 length | context]) with the
// suite's PRF hash; `use_context` false leaves the context out entirely (which differs from an empty one). TLS 1.3 (RFC 8446 7.5):
// HKDF-Expand-Label(Derive-Secret(exporter_master_secret, label, ""), "exporter", Hash(context), length); no context and an empty one are the
// same. Labels of 1 to 249 bytes, contexts of up to 1024 bytes. False for anything out of range.
[[nodiscard]] bool tls12_export(crypto::HashKind prf_hash, ConstByteView master_secret, ConstByteView client_random, ConstByteView server_random, StringView label,
                                ConstByteView context, bool use_context, ByteView out);
[[nodiscard]] bool tls13_export(crypto::HashKind hash, ConstByteView exporter_master_secret, StringView label, ConstByteView context, ByteView out);

// ---- key exchange groups

// The NamedGroups (RFC 8446 4.2.7) this TLS speaks: X25519 and X448 (RFC 7748), the NIST curves, the Brainpool curves (RFC 7027 code points
// 26-28 for TLS 1.2, RFC 8734's 31-33 for TLS 1.3) and the finite-field groups of RFC 7919 (key shares in TLS 1.3; in TLS 1.2 a DHE suite's
// ServerKeyExchange carries the group's prime itself).
enum class GroupKind : uint8_t { X25519, X448, Ecdhe, Ffdhe };
struct GroupInfo {
  uint16_t id;
  GroupKind kind;
  crypto::EcCurve curve;     // Ecdhe
  crypto::FfdhGroup ffdh;    // Ffdhe
  bool tls12_ecdhe;          // may be the named curve of a TLS 1.2 ECDHE ServerKeyExchange (RFC 8422 5.4)
  bool tls13;                // may be a TLS 1.3 key share
  const char* name;          // the IANA / OpenSSL name ("x25519", "brainpoolP256r1tls13", "ffdhe2048")
};
// The group with this NamedGroup number; null for one this TLS does not have.
const GroupInfo* find_group(uint16_t id);
// The NamedGroup of an RFC 7919 group; null for the MODP groups, which TLS does not name.
const GroupInfo* find_ffdhe_group(crypto::FfdhGroup group);
// The bytes of a key share / ServerKeyExchange public value (X25519 32, X448 56, a curve's uncompressed point, an FFDHE prime's size) and of
// the shared secret in TLS 1.3's form (RFC 8446 7.4: the X coordinate; FFDHE left padded to the prime's size).
uint32_t group_share_bytes(const GroupInfo& group);
uint32_t group_secret_bytes(const GroupInfo& group);
constexpr uint32_t kMaxShareBytes = crypto::kMaxFfdhBytes, kMaxGroupSecretBytes = crypto::kMaxFfdhBytes;

// One end's ephemeral key in a group: the private key and the value sent (a TLS 1.3 key share, or the public value of a TLS 1.2 ECDHE
// ClientKeyExchange). Wiped when it goes away or is made again.
class KeyShare {
 public:
  KeyShare() = default;
  ~KeyShare();
  KeyShare(const KeyShare&) = delete;
  KeyShare& operator=(const KeyShare&) = delete;
  // A fresh key in `group` (find_group). False for an unknown group, a failed random source or no memory (FFDHE's arithmetic is allocated).
  [[nodiscard]] bool generate(uint16_t group, crypto::IRandom& random, allocators::IAllocator& allocator);
  bool ready() const { return info_ != nullptr; }
  uint16_t group() const { return info_ ? info_->id : 0; }
  const GroupInfo* info() const { return info_; }
  // group_share_bytes() bytes: X25519 / X448 u-coordinate, 04 | X | Y, or Y left padded to the prime's size (RFC 8446 4.2.8.1).
  ConstByteView public_value() const;
  // The shared secret with the peer's value into `out` (at least group_secret_bytes), its length into *length. False if the peer's value
  // has the wrong size or fails its group's check - X25519 / X448 an all-zero result (RFC 7748 6), a curve point not on the curve, FFDHE
  // 1 < Y < p - 1 (RFC 7919 5.1, RFC 8446 4.2.8.1) - or memory ran out; `out` is wiped then.
  [[nodiscard]] bool shared_secret(ConstByteView peer, allocators::IAllocator& allocator, ByteView out, uint32_t* length) const;
  void wipe();

 private:
  const GroupInfo* info_ = nullptr;
  uint8_t private_[crypto::kMaxEcField] = {};
  uint8_t public_[crypto::kMaxEcPoint] = {};
  uint32_t public_length_ = 0;
  crypto::FfdhKey ffdh_;
};

}  // namespace network::tls

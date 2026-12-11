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

// Standard RDP Security (MS-RDPBCGR 5.3): what protects a connection to a server that allows neither TLS nor CredSSP. The server sends a
// random and an RSA key (in a proprietary certificate or an X.509 chain, 2.2.1.4.3.1); the client sends its own random encrypted with that
// key (the Security Exchange PDU, 5.3.4); both ends derive the session keys from the two randoms (5.3.5) and encrypt every PDU after that:
// RC4 with 40-, 56- or 128-bit keys and an MD5/SHA-1 MAC (5.3.6, the salted MAC of 5.3.6.1.1 once both ends support it), the keys updated
// every 4096 packets (5.3.7); or, for FIPS 140-1, Triple DES in CBC mode with an HMAC-SHA-1 (5.3.5.2, 5.3.6.2).
//
// Nothing vouches for the server's key: a proprietary certificate is signed with a key Microsoft published (anyone can make one), and the
// X.509 chains come from the licensing hierarchy, not from a CA a client knows. The key is therefore put to the user (a fingerprint) as an
// unknown TLS certificate is, and remembered once accepted.
//
// The same key parsing serves licensing (Rdp/RdpLicensing.hpp), which encrypts its premaster secret with the licence server's key the same
// way.
#pragma once
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/Rc4.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::remote::rdp {

// Encryption methods (2.2.1.3.3 encryptionMethods, 2.2.1.4.3 encryptionMethod) and levels (2.2.1.4.3 encryptionLevel).
constexpr uint32_t kEncryptionNone = 0, kEncryption40Bit = 0x01, kEncryption128Bit = 0x02, kEncryption56Bit = 0x08, kEncryptionFips = 0x10;
constexpr uint32_t kEncryptionAll = kEncryption40Bit | kEncryption128Bit | kEncryption56Bit | kEncryptionFips;
constexpr uint32_t kLevelNone = 0, kLevelLow = 1, kLevelClientCompatible = 2, kLevelHigh = 3, kLevelFips = 4;

// Security header flags (2.2.8.1.1.2.1).
constexpr uint16_t kSecExchangePacket = 0x0001, kSecEncrypt = 0x0008, kSecInfoPacket = 0x0040, kSecLicensePacket = 0x0080, kSecLicenseEncrypt = 0x0200,
                   kSecRedirectionPacket = 0x0400, kSecSecureChecksum = 0x0800;
// Fast-path security flags (the two top bits of fpOutputHeader and fpInputHeader, 2.2.9.1.2 and 2.2.8.1.2).
constexpr uint8_t kFastPathSecureChecksum = 0x40, kFastPathEncrypted = 0x80;

constexpr uint32_t kRandomBytes = 32;
constexpr uint32_t kMaxModulusBytes = 512;   // (4096-bit keys: servers use 512 or 2048)

// A server's RSA public key, big-endian.
struct ServerKey {
  uint8_t modulus[kMaxModulusBytes] = {};
  uint32_t modulus_bytes = 0;
  uint8_t exponent[4] = {};
  bool x509 = false;          // it came from an X.509 chain (else a proprietary certificate)
  ConstByteView modulus_view() const { return ConstByteView(modulus, modulus_bytes); }
  ConstByteView exponent_view() const { return ConstByteView(exponent, 4); }
};

// A server certificate (2.2.1.4.3.1): a proprietary certificate (dwVersion 1: RSA key blob and signature blob) or an X.509 chain (dwVersion
// 2: the key is in the last certificate). The proprietary certificate's signature is not checked (see above). False if it is not valid.
[[nodiscard]] bool parse_server_certificate(ConstByteView certificate, ServerKey* out);
// SHA-256 over the modulus and the 4-byte exponent (both big-endian): what identifies the key to the user and to HostTrust.
void server_key_fingerprint(const ServerKey& key, uint8_t out[32]);
// `secret` (shorter than the modulus) encrypted as 5.3.4.1 says: read as a little-endian number, raised to the exponent, written little-endian
// and followed by 8 zero bytes; appended to `out`.
[[nodiscard]] bool rsa_encrypt_little_endian(const ServerKey& key, ConstByteView secret, crypto::IRandom& random, ByteBuffer* out);

// The keys and cipher state of one connection, for both directions.
class RdpSecurity {
 public:
  static constexpr uint32_t kSignatureBytes = 8;
  static constexpr uint32_t kKeyUpdateInterval = 4096;   // (packets per key, 5.3.7)

  RdpSecurity() = default;
  ~RdpSecurity() { wipe(); }
  RdpSecurity(const RdpSecurity&) = delete;
  RdpSecurity& operator=(const RdpSecurity&) = delete;

  // Derives the keys of `method` (one of the four) from the two 32-byte randoms. `server_end`: this end is the server (the tests): what the
  // client encrypts with is what it decrypts with. False for another method or randoms of the wrong size.
  [[nodiscard]] bool establish(uint32_t method, ConstByteView client_random, ConstByteView server_random, bool server_end = false);
  bool active() const { return method_ != kEncryptionNone; }
  uint32_t method() const { return method_; }
  bool fips() const { return method_ == kEncryptionFips; }
  // The bytes the security header of an encrypted PDU takes after the 4 flag bytes: the signature, and for FIPS the 4 bytes before it.
  uint32_t header_extra() const { return fips() ? 4 + kSignatureBytes : kSignatureBytes; }

  // Signs and encrypts `buffer` from `offset` to its end in place. FIPS: zeros are appended first up to a whole block and *padding says how
  // many (0 otherwise). `salted`: the salted MAC (non-FIPS). False if no keys are set or memory ran out.
  [[nodiscard]] bool encrypt(ByteBuffer* buffer, uint64_t offset, bool salted, uint8_t signature[kSignatureBytes], uint8_t* padding);
  // Decrypts `data` in place and checks `signature` over the first `data.size() - padding` bytes (FIPS: `data` is whole blocks and the
  // padding at most 7 bytes; `padding` must be 0 otherwise); *length gets that size. False if the sizes are wrong or the signature does not
  // match: the data cannot be trusted and the stream cannot go on.
  [[nodiscard]] bool decrypt(ByteView data, const uint8_t signature[kSignatureBytes], uint8_t padding, bool salted, uint64_t* length);

  // Packets encrypted and decrypted so far (the salted MAC's and FIPS's counts).
  uint32_t encrypted_count() const { return encrypt_total_; }
  uint32_t decrypted_count() const { return decrypt_total_; }

  // --- Pieces, public for the tests
  // 5.3.6.1: First64Bits(MD5(key + pad2 + SHA1(key + pad1 + length + data [+ count]))).
  static void mac(ConstByteView key, ConstByteView data, const uint32_t* salted_count, uint8_t out[kSignatureBytes]);
  // 5.3.7: the next key from the initial one and the current one (both `current.size()` bytes: 8 or 16); `method` sets the salt of 40 and 56 bits.
  static void update_key(ConstByteView initial, ByteView current, uint32_t method);
  // 5.3.5.2: 21 bytes (168 bits) spread over a 24-byte Triple DES key with a parity bit in each byte.
  static void fips_expand_key(const uint8_t in[21], uint8_t out[24]);

  void wipe();

 private:
  bool encrypt_fips(ByteBuffer* buffer, uint64_t offset, uint8_t signature[kSignatureBytes], uint8_t* padding);
  bool decrypt_fips(ByteView data, const uint8_t signature[kSignatureBytes], uint8_t padding, uint64_t* length);
  void fips_signature(ConstByteView data, uint32_t count, uint8_t out[kSignatureBytes]) const;

  uint32_t method_ = kEncryptionNone;
  uint32_t key_bytes_ = 0;   // 8 (40 and 56 bits) or 16 (128 bits)
  // RC4: the MAC key, the keys in use and the ones each began with.
  uint8_t mac_key_[16] = {}, encrypt_key_[16] = {}, decrypt_key_[16] = {}, encrypt_initial_[16] = {}, decrypt_initial_[16] = {};
  crypto::Rc4 encrypt_rc4_, decrypt_rc4_;
  uint32_t encrypt_uses_ = 0, decrypt_uses_ = 0;      // packets with the current key
  uint32_t encrypt_total_ = 0, decrypt_total_ = 0;    // packets in all
  // FIPS: Triple DES with the CBC chain carried from packet to packet, and the HMAC key.
  crypto::TripleDes encrypt_des_, decrypt_des_;
  uint8_t encrypt_chain_[8] = {}, decrypt_chain_[8] = {};
  uint8_t hmac_key_[20] = {};
};

}  // namespace network::remote::rdp

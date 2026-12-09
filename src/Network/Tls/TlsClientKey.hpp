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

// A TLS client's own certificate and private key, for servers that ask for one (CertificateRequest, RFC 8446 4.3.2 and RFC 5246 7.4.4):
// what TlsConfig::client_identity points at. Read from PEM text:
//   - the certificate: one or more "CERTIFICATE" blocks, the client's own first, then any intermediates (sent as they are);
//   - the key: "RSA PRIVATE KEY" (PKCS #1), "EC PRIVATE KEY" (SEC 1), "PRIVATE KEY" (PKCS #8 with an RSA or EC key), "ENCRYPTED PRIVATE KEY"
//     (PKCS #8 EncryptedPrivateKeyInfo with PBES2: PBKDF2 with HMAC-SHA-1/224/256/384/512 and AES-128/192/256-CBC or DES-EDE3-CBC), and the
//     old OpenSSL encryption of the first two ("Proc-Type: 4,ENCRYPTED", "DEK-Info: AES-128/192/256-CBC or DES-EDE3-CBC", the key made with
//     EVP_BytesToKey over MD5).
// Keys: RSA of 1024 to 16384 bits (signing with PKCS #1 v1.5 for TLS 1.2 and with PSS), ECDSA on P-256 and P-384. The private key must belong
// to the certificate's public key. Not read (Unsupported): Ed25519 and other curves, RSA-PSS-only keys (OID id-RSASSA-PSS), PBES1 and scrypt.
#pragma once
#include "Crypto/Random.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace network::tls {

enum class KeyLoadStatus : uint8_t {
  Ok,
  NeedPassword,     // the key is encrypted and the password is empty
  WrongPassword,    // it did not decrypt to a key (wrong password)
  Malformed,        // not PEM, no certificate, a key cut short or damaged, or a key that does not belong to the certificate
  Unsupported,      // a key type or an encryption that is not read (see above)
  OutOfMemory,
};
const char* key_load_status_name(KeyLoadStatus status);

class ClientIdentity {
 public:
  static constexpr uint32_t kMaxChain = 8;
  explicit ClientIdentity(allocators::IAllocator& allocator);
  ~ClientIdentity();   // the private key is overwritten
  ClientIdentity(const ClientIdentity&) = delete;
  ClientIdentity& operator=(const ClientIdentity&) = delete;

  // Reads the certificate chain and the private key; `password` opens an encrypted key. Anything held before is dropped first.
  [[nodiscard]] KeyLoadStatus load(StringView certificate_pem, StringView key_pem, StringView password);
  // Whether the key PEM is encrypted (wants a password).
  static bool key_is_encrypted(StringView key_pem);

  bool loaded() const { return kind_ != Kind::None; }
  uint32_t chain_length() const { return chain_count_; }
  ConstByteView certificate(uint32_t index) const;   // DER; empty past the end

  // The signature scheme (TLS numbering) to answer a request with: the best one this key can make among `peer_schemes` (big-endian u16 list,
  // as the signature_algorithms extension carries it; empty: the TLS 1.2 defaults of RFC 5246 7.4.1.4.1). TLS 1.3 refuses PKCS #1 v1.5 and
  // ties ECDSA to its curve; TLS 1.2 (`tls13` false) is limited to SHA-256 and SHA-384, the hashes a TLS 1.2 transcript is kept in. 0: none.
  uint16_t choose_scheme(ConstByteView peer_schemes, bool tls13) const;
  // Signs `digest` (the scheme's hash of what is signed) with `scheme`: the signature as TLS carries it (an ECDSA one DER-encoded) replaces
  // *signature. False for a scheme the key cannot make, a random source that fails, or no memory.
  [[nodiscard]] bool sign_digest(uint16_t scheme, ConstByteView digest, crypto::IRandom& random, ByteBuffer* signature) const;

 private:
  enum class Kind : uint8_t { None, Rsa, EcP256, EcP384 };
  void reset();
  KeyLoadStatus load_key(StringView key_pem, StringView password);
  KeyLoadStatus key_from_der(uint32_t form, ConstByteView der);
  KeyLoadStatus rsa_from_pkcs1(ConstByteView der);
  KeyLoadStatus ec_from_sec1(ConstByteView der, int curve_hint);
  bool key_matches_certificate() const;

  allocators::IAllocator& allocator_;
  ByteBuffer chain_;   // the certificates' DER, one after another
  uint32_t chain_offset_[kMaxChain] = {}, chain_size_[kMaxChain] = {};
  uint32_t chain_count_ = 0;
  Kind kind_ = Kind::None;
  ByteBuffer secret_;   // RSA: the full private key blob (crypto::rsa_complete); EC: the scalar, as long as the field
  uint32_t rsa_bits_ = 0;
};

}  // namespace network::tls

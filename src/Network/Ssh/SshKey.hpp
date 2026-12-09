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

// A user's SSH private key, read from a key file, for public key logins (RFC 4252 section 7).
//   Files: OpenSSH's own format ("-----BEGIN OPENSSH PRIVATE KEY-----", openssh-key-v1), plain or protected with a passphrase (the bcrypt KDF
//   with aes128/192/256-ctr, aes128/192/256-cbc, aes128/256-gcm@openssh.com or chacha20-poly1305@openssh.com); and the unencrypted PEM forms
//   "RSA PRIVATE KEY" (PKCS #1), "EC PRIVATE KEY" (SEC 1) and "PRIVATE KEY" (PKCS #8, with an RSA, EC or Ed25519 key in it).
//   Keys: ssh-ed25519; RSA of 1024 to 16384 bits (signing as rsa-sha2-512, rsa-sha2-256 or ssh-rsa); ecdsa-sha2-nistp256 / 384 / 521.
//   Not read (Status::Unsupported): PEM files encrypted the old way ("Proc-Type: 4,ENCRYPTED") or as PKCS #8 "ENCRYPTED PRIVATE KEY", DSA
//   keys, security keys (sk-...), certificates, PuTTY's .ppk, and files with more than one key.
#pragma once
#include "Crypto/Random.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace network {

class SshPrivateKey {
 public:
  enum class Kind : uint8_t { Ed25519, Rsa, EcdsaP256, EcdsaP384, EcdsaP521 };

  // Reads a key file's bytes.
  //   Ok             *out is the key
  //   LoginRequired  the file is protected with a passphrase and `passphrase` is empty
  //   LoginFailed    the passphrase is wrong (the file's two check numbers differ after decrypting, or its authentication tag is wrong)
  //   Corrupt        not a key file, or one that is cut short or damaged (also: a private key that does not belong to its public key)
  //   Unsupported    a format, cipher, KDF or key type that is not read (see above)
  //   OutOfMemory
  [[nodiscard]] static filesystem::Status parse(ConstByteView file, StringView passphrase, allocators::IAllocator& allocator, SharedPointer<SshPrivateKey>* out);
  // Whether the file wants a passphrase (false for anything that is not a key file).
  [[nodiscard]] static bool is_encrypted(ConstByteView file);

  // Use parse(). (Public for SharedPointer::make.)
  explicit SshPrivateKey(allocators::IAllocator& allocator);
  ~SshPrivateKey();   // the private key is overwritten
  SshPrivateKey(const SshPrivateKey&) = delete;
  SshPrivateKey& operator=(const SshPrivateKey&) = delete;

  Kind kind() const { return kind_; }
  // The key's type as the protocol names it: "ssh-ed25519", "ssh-rsa", "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp384" or "ecdsa-sha2-nistp521".
  StringView algorithm() const;
  // The comment kept in an OpenSSH file ("user@host"); empty for the PEM forms.
  StringView comment() const { return comment_.view(); }
  // The size of an RSA key's modulus in bits, of an EC key's field; 256 for Ed25519.
  uint32_t bits() const { return bits_; }
  // The public key as the protocol sends it (RFC 4253 6.6, RFC 5656 3.1, RFC 8709 4), appended to *blob. False if memory ran out.
  [[nodiscard]] bool public_blob(ByteBuffer* blob) const;
  // SHA-256 of the public key blob: what `ssh-keygen -l` shows (in base64) and servers log.
  [[nodiscard]] bool fingerprint(uint8_t sha256[32]) const;
  // Whether sign() can make a signature of this kind: the key's algorithm(), and for an RSA key also "rsa-sha2-256" and "rsa-sha2-512".
  bool can_sign(StringView signature_algorithm) const;
  // Signs `data`; the signature as the protocol sends it (the algorithm's name, then its bytes) is appended to *signature_blob.
  // False for an algorithm the key cannot sign with, a failing random source, or no memory.
  [[nodiscard]] bool sign(StringView signature_algorithm, ConstByteView data, crypto::IRandom& random, ByteBuffer* signature_blob) const;

 private:
  friend struct SshKeyReader;
  allocators::IAllocator& allocator_;
  Kind kind_ = Kind::Ed25519;
  uint32_t bits_ = 0;
  ByteBuffer public_;   // the public key blob
  ByteBuffer secret_;   // Ed25519: the 32 byte seed. ECDSA: the scalar, as long as the field. RSA: the full private key blob (crypto::rsa_complete).
  String comment_;
};

}  // namespace network

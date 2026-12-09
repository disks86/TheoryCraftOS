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

// A user's SSH private key, read from a key file (or handed over by an agent), for public key logins (RFC 4252 section 7).
//   Files:
//     - OpenSSH's own format ("-----BEGIN OPENSSH PRIVATE KEY-----", openssh-key-v1, PROTOCOL.key), plain or protected with a passphrase:
//       the bcrypt KDF with aes128/192/256-ctr, aes128/192/256-cbc, 3des-cbc, aes128/256-gcm@openssh.com or chacha20-poly1305@openssh.com.
//     - PEM: "RSA PRIVATE KEY" (PKCS #1), "EC PRIVATE KEY" (SEC 1), "DSA PRIVATE KEY" (OpenSSL's DSAPrivateKey) and "PRIVATE KEY" (PKCS #8,
//       with an RSA, EC, DSA or Ed25519 key in it). The first three may be encrypted the old way (RFC 1421 headers "Proc-Type: 4,ENCRYPTED"
//       and "DEK-Info": AES-128/192/256-CBC, DES-EDE3-CBC, DES-EDE-CBC or DES-CBC, the key made by OpenSSL's EVP_BytesToKey with MD5).
//     - "ENCRYPTED PRIVATE KEY" (PKCS #8 EncryptedPrivateKeyInfo): PBES2 (RFC 8018) with PBKDF2 (HMAC-SHA-1/224/256/384/512) or scrypt
//       (RFC 7914) and AES-128/192/256-CBC, DES-EDE3-CBC or DES-CBC; PBES1 pbeWithMD5AndDES-CBC and pbeWithSHA1AndDES-CBC; and PKCS #12's
//       pbeWithSHAAnd3-KeyTripleDES-CBC and pbeWithSHAAnd2-KeyTripleDES-CBC.
//     - PuTTY's .ppk, versions 1, 2 (AES-256-CBC, SHA-1 key derivation, HMAC-SHA-1) and 3 (Argon2id/Argon2i/Argon2d, HMAC-SHA-256), plain
//       or protected.
//   Keys: ssh-ed25519; RSA of 1024 to 16384 bits (signing as rsa-sha2-512, rsa-sha2-256 or ssh-rsa); ecdsa-sha2-nistp256 / 384 / 521;
//   ssh-dss (a 160 bit q: the only kind the protocol has a signature for); and the security key types sk-ssh-ed25519@openssh.com and
//   sk-ecdsa-sha2-nistp256@openssh.com, whose "private key" is a handle that a FIDO authenticator signs with (ISecurityKeyDevice).
//   A key can carry an OpenSSH certificate (set_certificate): it then logs in as the certificate.
//   Not read (Status::Unsupported): ssh-ed448 (no Ed448 in src/Crypto), XMSS, RSA with more than two primes, EC keys on curves SSH has
//   no name for or with explicit parameters, PEM and PKCS #8 ciphers other than those above (RC2, RC4, Camellia, ...), and OpenSSH files
//   with more than one key.
#pragma once
#include "Crypto/Random.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace network {

class ISecurityKeyDevice;

// What an OpenSSH certificate says (PROTOCOL.certkeys). The views point into the key that carries it.
struct SshCertificate {
  static constexpr uint32_t kUser = 1, kHost = 2;
  static constexpr uint64_t kForever = 0xFFFFFFFFFFFFFFFFull;
  uint64_t serial = 0;
  uint32_t type = 0;                 // kUser or kHost
  uint64_t valid_after = 0;          // seconds since 1970: valid from this second on ...
  uint64_t valid_before = 0;         // ... and before this one (kForever: no end)
  StringView key_id;
  ConstByteView principals;          // the user names it is good for, as packed strings (none: any user); see principal()
  ConstByteView critical_options;    // packed (name, data) pairs
  ConstByteView extensions;          // packed (name, data) pairs
  ConstByteView signature_key;       // the public key blob of the authority that signed it
  uint32_t principal_count() const;
  StringView principal(uint32_t index) const;   // empty past the end
  bool valid_at(uint64_t unix_seconds) const { return unix_seconds >= valid_after && unix_seconds < valid_before; }
};

// Whether `signature_blob` (the algorithm's name, then its bytes: RFC 4253 6.6, RFC 5656, RFC 8332, RFC 8709, PROTOCOL.u2f) is a signature
// of `data` by the plain public key `public_key_blob`. Key types: ssh-ed25519, ssh-rsa (signatures rsa-sha2-256, rsa-sha2-512, ssh-rsa),
// ecdsa-sha2-nistp256/384/521, ssh-dss, sk-ssh-ed25519@openssh.com and sk-ecdsa-sha2-nistp256@openssh.com.
[[nodiscard]] bool ssh_signature_valid(ConstByteView public_key_blob, ConstByteView signature_blob, ConstByteView data);

class SshPrivateKey {
 public:
  enum class Kind : uint8_t { Ed25519, Rsa, EcdsaP256, EcdsaP384, EcdsaP521, Dsa, SkEd25519, SkEcdsaP256 };

  // Reads a key file's bytes.
  //   Ok             *out is the key
  //   LoginRequired  the file is protected with a passphrase and `passphrase` is empty
  //   LoginFailed    the passphrase is wrong (the file's check numbers, authentication tag, MAC or padding do not come out right; for the
  //                  PEM and PKCS #8 encryptions, which have no check of their own, also when what was decrypted is not a key)
  //   Corrupt        not a key file, or one that is cut short or damaged (also: a private key that does not belong to its public key)
  //   Unsupported    a format, cipher, KDF or key type that is not read (see above), or KDF costs beyond the limits in SshKey.cpp
  //   OutOfMemory
  [[nodiscard]] static filesystem::Status parse(ConstByteView file, StringView passphrase, allocators::IAllocator& allocator, SharedPointer<SshPrivateKey>* out);
  // Whether the file wants a passphrase (false for anything that is not a key file).
  [[nodiscard]] static bool is_encrypted(ConstByteView file);

  // A key in the form the agent protocol carries it in SSH_AGENTC_ADD_IDENTITY (draft-ietf-sshm-ssh-agent 3.2; the same bytes OpenSSH's
  // key files hold): the key type's name, then the type's public and private fields. The comment that follows it on the wire is the
  // caller's. With a certificate it is the certificate form ("ssh-ed25519-cert-v01@openssh.com", the certificate, the private fields).
  // serialize_agent() appends to *out (which then holds the private key: wipe it) and is false only if memory ran out.
  [[nodiscard]] bool serialize_agent(ByteBuffer* out) const;
  // Reads that form, leaving `in` behind the key's last field. Ok, Corrupt (cut short, or numbers that are not a key), Unsupported (a
  // key type that is not read) or OutOfMemory; on anything but Ok the reader's position is not defined.
  [[nodiscard]] static filesystem::Status parse_agent(ByteReader& in, allocators::IAllocator& allocator, SharedPointer<SshPrivateKey>* out);

  // Use parse(). (Public for SharedPointer::make.)
  explicit SshPrivateKey(allocators::IAllocator& allocator);
  ~SshPrivateKey();   // the private key is overwritten
  SshPrivateKey(const SshPrivateKey&) = delete;
  SshPrivateKey& operator=(const SshPrivateKey&) = delete;

  Kind kind() const { return kind_; }
  // The key's type as the protocol names it: "ssh-ed25519", "ssh-rsa", "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp384", "ecdsa-sha2-nistp521",
  // "ssh-dss", "sk-ssh-ed25519@openssh.com" or "sk-ecdsa-sha2-nistp256@openssh.com"; with a certificate, the certificate's type
  // ("ssh-ed25519-cert-v01@openssh.com", "ssh-rsa-cert-v01@openssh.com", ...).
  StringView algorithm() const;
  // The same without regard to a certificate.
  StringView plain_algorithm() const;
  // The comment kept in an OpenSSH or PuTTY file ("user@host"); empty for the PEM forms. set_certificate() does not change it.
  StringView comment() const { return comment_.view(); }
  // The size of an RSA key's modulus in bits, of a DSA key's p, of an EC key's field; 256 for Ed25519.
  uint32_t bits() const { return bits_; }
  // The public key as the protocol sends it (RFC 4253 6.6, RFC 5656 3.1, RFC 8709 4, PROTOCOL.u2f), appended to *blob: the certificate
  // when the key carries one. False if memory ran out.
  [[nodiscard]] bool public_blob(ByteBuffer* blob) const;
  // The public key itself, whether or not there is a certificate.
  [[nodiscard]] bool plain_public_blob(ByteBuffer* blob) const;
  // SHA-256 of the plain public key blob: what `ssh-keygen -l` shows (in base64) and servers log (for a certificate too).
  [[nodiscard]] bool fingerprint(uint8_t sha256[32]) const;

  // Attaches a certificate: the contents of `<key>-cert.pub` (one line: the type, the certificate in base64, a comment), or the
  // certificate blob itself. An empty view takes the certificate off again (Ok).
  //   Ok            the key now logs in with the certificate (algorithm(), public_blob(), signature_algorithms())
  //   Corrupt       not a certificate, cut short or damaged, or the authority's signature on it is wrong
  //   Unsupported   a certificate type, or an authority key type, that is not known
  //   InvalidArgument  it certifies another key than this one
  //   AccessDenied  a host certificate (a user logs in with a user certificate only)
  //   OutOfMemory
  // Whether it is valid today is not checked here (the clock may not be set): see certificate() and SshCertificate::valid_at(); the
  // server decides in the end.
  [[nodiscard]] filesystem::Status set_certificate(ConstByteView cert_pub_file);
  bool has_certificate() const { return !certificate_.view().empty(); }
  // What the certificate says. False without one.
  [[nodiscard]] bool certificate(SshCertificate* out) const;

  // A security key's application ("ssh:"), flags (kSkUserPresence, kSkUserVerification, ...) and key handle; empty or 0 for other kinds.
  static constexpr uint8_t kSkUserPresence = 0x01, kSkUserVerification = 0x04, kSkForceOperation = 0x10, kSkResidentKey = 0x20;
  StringView sk_application() const;
  uint8_t sk_flags() const { return sk_flags_; }
  ConstByteView sk_key_handle() const;
  bool is_security_key() const { return kind_ == Kind::SkEd25519 || kind_ == Kind::SkEcdsaP256; }
  // The authenticator that signs for this security key (not owned; it must outlive the key's use). Without one, the system's
  // (network::security_key_device()) is asked.
  void set_security_key_device(ISecurityKeyDevice* device) { device_ = device; }

  // Whether sign() can make a signature under this public key algorithm name: the key's plain_algorithm() and its certificate type, and
  // for an RSA key also "rsa-sha2-256", "rsa-sha2-512" and their certificate forms ("rsa-sha2-256-cert-v01@openssh.com", ...).
  bool can_sign(StringView signature_algorithm) const;
  // The public key algorithm names to try a login with, best first, into `out` (static strings); the count. An RSA key signs with SHA-2
  // (RFC 8332): with what the server says it takes when it says so (`server_listed`: an RFC 8308 "server-sig-algs" came, and
  // `server_sig_algs` is it), with the old SHA-1 "ssh-rsa" only when the server lists that and no SHA-2 one; a server that says nothing is
  // asked for rsa-sha2-256, then for ssh-rsa. Every other key has one name. With a certificate these are the certificate forms. 0: the
  // server names its algorithms and none is one this key can sign with.
  uint32_t signature_algorithms(bool server_listed, StringView server_sig_algs, StringView out[3]) const;
  // Signs `data`; the signature as the protocol sends it (the signature format's name, then its bytes) is appended to *signature_blob.
  // `signature_algorithm` is a name can_sign() accepts; for a certificate form the signature is the plain one (PROTOCOL.certkeys).
  //   Ok
  //   InvalidArgument  an algorithm the key cannot sign with
  //   Unsupported      a security key and no authenticator is connected, or one that cannot do what the key needs (a PIN)
  //   AccessDenied     a security key: nobody touched the authenticator in time, or it does not know this key
  //   IoError          the random source or the authenticator failed
  //   OutOfMemory
  [[nodiscard]] filesystem::Status try_sign(StringView signature_algorithm, ConstByteView data, crypto::IRandom& random, ByteBuffer* signature_blob) const;
  // try_sign() == Ok.
  [[nodiscard]] bool sign(StringView signature_algorithm, ConstByteView data, crypto::IRandom& random, ByteBuffer* signature_blob) const;

 private:
  friend struct SshKeyReader;
  allocators::IAllocator& allocator_;
  Kind kind_ = Kind::Ed25519;
  uint8_t sk_flags_ = 0;
  uint32_t bits_ = 0;
  ISecurityKeyDevice* device_ = nullptr;
  ByteBuffer public_;        // the plain public key blob
  // Ed25519: the 32 byte seed. ECDSA: the scalar, as long as the field. RSA: the full private key blob (crypto::rsa_complete). DSA: x, as
  // long as q. Security keys: the key handle.
  ByteBuffer secret_;
  ByteBuffer sk_reserved_;   // a security key's "reserved" field, kept as it came
  ByteBuffer certificate_;   // the certificate blob, or empty
  String comment_;
};

}  // namespace network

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

// Who the two ends of an IPsec connection are, and how they prove it: identities as IKE carries them (ID payloads, RFC 7296 3.5 and
// RFC 2407 4.6.2, written as text the way strongSwan writes them), certificates from PEM, this end's private key (PEM in any of the forms
// SshKey.hpp reads, encrypted ones too) and the signatures IKE authenticates with - IKEv2's RSA (method 1), ECDSA (methods 9 to 11) and
// RFC 7427 digital signatures (method 14: PKCS #1 v1.5 with SHA-1/256/384/512, RSASSA-PSS with its parameters, ECDSA on P-256/384/521 with
// SHA-1/256/384/512, and Ed25519 as RFC 8420 has it), IKEv1's RSA signature over the bare hash - and the check of
// the server's certificate chain against the profile's CA, the system's roots or, failing both, the user (trust on first use).
#pragma once
#include "Crypto/X509.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/VpnTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace network {
class SshPrivateKey;
}

namespace network::vpn::ipsec {

// ---- identities

constexpr uint8_t kIdIpv4 = 1, kIdFqdn = 2, kIdRfc822 = 3, kIdIpv6 = 5, kIdDerAsn1Dn = 9, kIdKeyId = 11;

struct Identity {
  static constexpr uint32_t kMaxBytes = 512;
  uint8_t type = 0;
  uint8_t data[kMaxBytes] = {};
  uint32_t length = 0;
  ConstByteView view() const { return ConstByteView(data, length); }
  bool empty() const { return type == 0; }
  [[nodiscard]] bool set(uint8_t id_type, ConstByteView bytes);
};

// An identity from text, as strongSwan writes them: an IPv4 or IPv6 address; "@host.example" (FQDN, without the '@'); "@#0a1b..." (KEY_ID,
// hex); "user@example.com" (RFC822); "C=US, O=Example, CN=vpn" (DER_ASN1_DN; the attributes C, ST, L, O, OU, CN, SN, serialNumber, title,
// DC, E/emailAddress and UID, in the order written); anything else a FQDN. False for empty text or a DN that cannot be encoded.
[[nodiscard]] bool parse_identity(StringView text, Identity* out);
Identity identity_from_address(const IpAddress& address);
// Text for the log (a DN is shown as "DN of N bytes"); the length written, 0 if it does not fit.
uint32_t format_identity(uint8_t type, ConstByteView data, ArrayView<char> out);
// Does a received identity (type, data) match the expected one? Addresses exactly, FQDN / RFC822 ignoring case, DNs attribute by
// attribute (ignoring the string types and case), KEY_IDs exactly.
bool identity_matches(const Identity& expected, uint8_t type, ConstByteView data);

// ---- certificates

// Up to kMax DER certificates, kept in one buffer.
class CertificateSet {
 public:
  static constexpr uint32_t kMax = 10;
  explicit CertificateSet(allocators::IAllocator& allocator) : bytes_(allocator) {}
  [[nodiscard]] bool add(ConstByteView der);
  // Every "-----BEGIN CERTIFICATE-----" block of a PEM text; the number added (0: none, malformed, or no memory).
  uint32_t add_pem(StringView pem);
  uint32_t count() const { return count_; }
  ConstByteView at(uint32_t index) const;
  void clear() {
    bytes_.clear();
    count_ = 0;
  }

 private:
  ByteBuffer bytes_;
  uint32_t offsets_[kMax] = {}, lengths_[kMax] = {};
  uint32_t count_ = 0;
};

// SHA-1 of a certificate's subjectPublicKeyInfo (what IKE's CERTREQ names a CA by). False if the DER is not a certificate.
[[nodiscard]] bool certificate_spki_sha1(ConstByteView der, uint8_t (&out)[20]);

// Checks the server's chain (leaf first) as the profile says: against `ca_pem` if it is set (and nothing else), else against env.trust;
// when neither vouches for it (no CA anywhere, or an unknown root without a profile CA) the user is asked through
// env.secrets->confirm_identity(tofu_key, SHA-256 of the leaf). The leaf must carry `expected_name` (a host name or an address) unless it
// is empty or the user vouched for it. On success *leaf is the parsed leaf (pointing into `chain`). Otherwise TunnelError::ServerIdentity
// (or Internal) with the reason in *why. `what` begins the description the user is shown ("IKE certificate of " the expected name, ...).
TunnelError check_server_chain(const TunnelEnvironment& env, StringView ca_pem, const CertificateSet& chain, StringView expected_name, StringView tofu_key,
                               crypto::Certificate* leaf, const char** why, StringView what = StringView("IKE certificate of "));

// ---- signatures

enum class SignatureScheme : uint8_t {
  None, RsaPkcs1Sha1, RsaPkcs1Sha256, RsaPkcs1Sha384, RsaPkcs1Sha512, RsaPssSha256, RsaPssSha384, RsaPssSha512,
  EcdsaSha1, EcdsaSha256, EcdsaSha384, EcdsaSha512,
  Ed25519,   // RFC 8420: PureEdDSA over the AUTH octets themselves (no hash); only in RFC 7427 AUTH, when the peer announced kHashIdentity
};
const char* signature_scheme_name(SignatureScheme s);

// This end's private key.
class LocalKey {
 public:
  enum class Kind : uint8_t { None, Rsa, EcP256, EcP384, EcP521, Ed25519 };
  enum class Status : uint8_t { Ok, NeedsPassword, WrongPassword, Malformed, Unsupported, NoMemory };
  explicit LocalKey(allocators::IAllocator& allocator) : allocator_(allocator), secret_(allocator) {}
  ~LocalKey();
  LocalKey(const LocalKey&) = delete;
  LocalKey& operator=(const LocalKey&) = delete;
  // Reads a PEM private key (PKCS #1, SEC 1, PKCS #8, encrypted with `password`). RSA, ECDSA (P-256, P-384, P-521) and Ed25519 (PKCS #8,
  // RFC 8410) keys.
  [[nodiscard]] Status load(StringView pem, StringView password);
  Kind kind() const { return kind_; }
  uint32_t signature_bytes() const;
  // Signs the digest of `data` with `scheme`. ECDSA signatures are r | s (each the field's length); `der_ecdsa` gives a DER
  // Ecdsa-Sig-Value instead (RFC 7427). PSS uses a salt as long as the hash. SignatureScheme::Ed25519 (an Ed25519 key only) signs `data`
  // itself: 64 bytes. False when the scheme does not fit the key.
  [[nodiscard]] bool sign(SignatureScheme scheme, ConstByteView data, bool der_ecdsa, crypto::IRandom& random, ByteBuffer* out) const;
  // IKEv1 (RFC 2409 5.1): an RSA PKCS #1 v1.5 signature of the bare `hash` (no DigestInfo); ECDSA keys sign it as RFC 4754 says (r | s).
  // False for Ed25519 keys (IKEv1 has no method for them).
  [[nodiscard]] bool sign_raw(ConstByteView hash, crypto::IRandom& random, ByteBuffer* out) const;

 private:
  allocators::IAllocator& allocator_;
  Kind kind_ = Kind::None;
  ByteBuffer secret_;   // RSA: the full private key blob; ECDSA: the scalar, as long as the field; Ed25519: the seed, then the public key
};

// IKEv2 authentication methods (RFC 7296 3.8, RFC 4754, RFC 7427) and the SIGNATURE_HASH_ALGORITHMS hash numbers (RFC 7427 7).
constexpr uint8_t kAuthRsa = 1, kAuthPsk = 2, kAuthEcdsa256 = 9, kAuthEcdsa384 = 10, kAuthEcdsa521 = 11, kAuthDigitalSignature = 14;
// kHashIdentity (RFC 8420) means "no hash": what Ed25519 signs with.
constexpr uint16_t kHashSha1 = 1, kHashSha256 = 2, kHashSha384 = 3, kHashSha512 = 4, kHashIdentity = 5;
// A mask of announced hashes: bit n for hash number n.
constexpr uint32_t hash_bit(uint16_t h) { return h < 32 ? 1u << h : 0; }

// The AUTH payload's method and data proving this end signed `octets`. `peer_hashes` is the mask the peer announced (0: it announced
// none, so the methods before RFC 7427 are used); `prefer_pss` signs RSA with RSASSA-PSS when RFC 7427 is in use. The choice:
//   peer_hashes == 0: RSA -> method 1 (PKCS #1 v1.5, SHA-1); P-256 -> method 9 (SHA-256); P-384 -> method 10 (SHA-384); P-521 -> method 11
//                     (SHA-512), r | s; Ed25519 -> fails (RFC 8420 has no method without RFC 7427).
//   otherwise method 14, with the first hash the peer announced in this order:
//     RSA:     prefer_pss: PSS SHA-256, SHA-384, SHA-512 (MGF1 with the same hash, salt as long as the hash, trailer 1); otherwise, or when
//              none of those was announced, PKCS #1 v1.5 SHA-256, SHA-384, SHA-512, then SHA-1 (only if SHA-1 is all that is left).
//     ECDSA:   the curve's own hash (P-256 SHA-256, P-384 SHA-384, P-521 SHA-512) if announced, else SHA-256, SHA-384, SHA-512, then SHA-1.
//     Ed25519: Ed25519 if kHashIdentity was announced; fails otherwise.
//   It fails (false) when no announced hash fits the key.
[[nodiscard]] bool sign_ikev2_auth(const LocalKey& key, uint32_t peer_hashes, bool prefer_pss, ConstByteView octets, crypto::IRandom& random, uint8_t* method,
                                   ByteBuffer* data, SignatureScheme* used);
// Is `data` (of AUTH method `method`) a signature of `octets` by the key in `leaf`? *why says what is wrong. Methods 1, 9, 10, 11 and 14;
// for 14 the AlgorithmIdentifier is parsed in full (parameters included: NULL or absent for PKCS #1 v1.5, absent or NULL for ECDSA, absent
// for Ed25519; RSASSA-PSS-params with every field checked and the peer's salt length used) and must fit the certificate's key.
bool verify_ikev2_auth(const crypto::Certificate& leaf, uint8_t method, ConstByteView data, ConstByteView octets, SignatureScheme* used, const char** why);
// IKEv1: is `signature` the RSA (PKCS #1 v1.5, bare hash) or ECDSA (r | s; P-256, P-384, P-521) signature of `hash` by `leaf`?
bool verify_ikev1_signature(const crypto::Certificate& leaf, ConstByteView hash, ConstByteView signature);

// ---- pre-shared keys

// A PSK as strongSwan writes secrets: "0x" and hex digits, "0s" and base64, else the text's bytes. False for bad hex or base64 or an
// empty key. `out` is wiped by the caller.
[[nodiscard]] bool decode_psk(StringView text, ByteBuffer* out);

}  // namespace network::vpn::ipsec

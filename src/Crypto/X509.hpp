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
#include "Allocators/IAllocator.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Rsa.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace crypto {

// X.509 certificates (RFC 5280): parsing of the fields TLS needs, signature checks, and chain validation against a set of trust anchors.
// Parsed certificates only point into the DER bytes they were parsed from, which must stay valid.
//
// What is checked: the signatures along the chain (RSA PKCS#1 v1.5 and PSS, ECDSA on P-256 / P-384 / P-521 with SHA-256/384/512, SHA-1
// only if the options allow it; Ed25519, RFC 8410, over the TBSCertificate itself), validity dates, that issuers are CAs with the
// keyCertSign usage and a path length that is not exceeded, the leaf's extended key usage, and the host name or IP address against the subject alternative names. Critical extensions that are not understood
// make a certificate invalid. Not checked by verify_chain: revocation (check_revocation() below does CRLs; OCSP is not done), name constraints (a certificate with that extension marked critical is
// refused), certificate policies, RSA-PSS keys (id-RSASSA-PSS in the subjectPublicKeyInfo), and Ed448 (1.3.101.113): this system has no
// Ed448 implementation, so Ed448 keys parse as KeyType::Unsupported, Ed448 signatures as SignatureAlgorithm::Unknown, and a chain that
// needs one is refused with UnsupportedAlgorithm.

enum class KeyType : uint8_t { Unsupported, Rsa, EcP256, EcP384, EcP521, Ed25519 };
enum class SignatureAlgorithm : uint8_t {
  Unknown,
  RsaSha1, RsaSha256, RsaSha384, RsaSha512,
  RsaPssSha256, RsaPssSha384, RsaPssSha512,
  EcdsaSha1, EcdsaSha256, EcdsaSha384, EcdsaSha512,
  Ed25519,                             // RFC 8410: PureEdDSA over the TBSCertificate, no prehash
};

struct Certificate {
  ConstByteView der, tbs, issuer, subject, serial;
  ConstByteView signature_algorithm;   // the AlgorithmIdentifier as encoded
  ConstByteView signature;             // the BIT STRING's bytes
  SignatureAlgorithm sig_alg = SignatureAlgorithm::Unknown;
  uint64_t not_before = 0, not_after = 0;   // seconds since 1970
  KeyType key_type = KeyType::Unsupported;
  ConstByteView rsa_modulus, rsa_exponent;
  ConstByteView ec_point;              // EC keys: the SEC1 point (also kept for curves this code does not know)
  ConstByteView ed25519_key;           // Ed25519 keys: the 32 byte public key
  bool has_basic_constraints = false, is_ca = false;
  int32_t path_length = -1;            // -1: no limit
  bool has_key_usage = false;
  uint16_t key_usage = 0;              // bit n set when the KeyUsage bit n is (digitalSignature is bit 0, keyCertSign bit 5)
  bool has_ext_key_usage = false, server_auth = false;
  ConstByteView ext_key_usage;         // the ExtKeyUsageSyntax SEQUENCE's content (the OIDs), empty if none
  bool has_ns_cert_type = false;       // Netscape's certificate type extension (2.16.840.1.113730.1.1)
  uint8_t ns_cert_type = 0;            // its first byte: 0x80 SSL client, 0x40 SSL server, 0x20 S/MIME, ...
  ConstByteView san;                   // the GeneralNames SEQUENCE's content, empty if none
  ConstByteView subject_key_id, authority_key_id;
  ConstByteView crl_distribution_points;   // the CRLDistributionPoints SEQUENCE's content, empty if none

  static constexpr uint16_t kDigitalSignature = 1 << 0, kKeyEncipherment = 1 << 2, kKeyAgreement = 1 << 4, kKeyCertSign = 1 << 5, kCrlSign = 1 << 6;
  bool self_issued() const;            // issuer name == subject name
};

enum class CertStatus : uint8_t {
  Ok,
  Malformed,
  UnsupportedAlgorithm,
  UnknownCriticalExtension,
  NoCertificates,
  UntrustedRoot,         // no chain to a trust anchor was found
  BadSignature,
  NotYetValid,
  Expired,
  NotCa,                 // an issuer that is not a CA, or lacks keyCertSign
  PathLengthExceeded,
  BadLeafUsage,          // extended key usage without serverAuth
  HostnameMismatch,
  WeakKey,
  ChainTooLong,
  // check_revocation()
  Revoked,               // the issuer's CRL lists the certificate
  NoCrl,                 // no CRL from the issuer that covers the certificate (or the ones there only cover some revocation reasons)
  CrlExpired,            // the issuer's CRL is past its nextUpdate
  CrlNotYetValid,        // the issuer's CRL has a thisUpdate in the future
  CrlBadSignature,       // the issuer's CRL is not signed by the issuer's key
  CrlSignNotAllowed,     // the issuer's key usage leaves out cRLSign
};
const char* cert_status_name(CertStatus s);

// Parses one DER certificate. Malformed, UnknownCriticalExtension or Ok (unsupported key or signature algorithms parse but are
// flagged in key_type / sig_alg).
CertStatus parse_certificate(ConstByteView der, Certificate* out);

// Seconds since 1970 for a date (UTC); 0 on invalid fields.
uint64_t unix_time(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second);

// Checks that `cert` was signed by the key in `issuer`.
CertStatus verify_signature(const Certificate& cert, const Certificate& issuer);
// Checks a signature made with a certificate's key over a digest already computed (what TLS does with the handshake signature).
// `ecdsa_der` is a DER ECDSA-Sig-Value (P-256, P-384, P-521 keys). For RSA, `padding` selects PKCS#1 v1.5 or PSS. Always false for
// Ed25519 keys, which sign messages, not digests (verify_ed25519_signature).
bool verify_digest_signature(const Certificate& signer, bool ecdsa, RsaPadding padding, HashKind hash, const uint8_t* digest, ConstByteView signature);
// Checks an Ed25519 signature (64 bytes) made with the certificate's key over `message` itself (RFC 8032 PureEdDSA: TLS's ed25519 scheme,
// IKEv2's RFC 8420 AUTH). False if the key is not Ed25519.
bool verify_ed25519_signature(const Certificate& signer, ConstByteView message, ConstByteView signature);
// The curve of an EC key type (P256 for the others; check key_is_ec first).
bool key_is_ec(KeyType type);
EcCurve key_curve(KeyType type);
// Splits a DER ECDSA-Sig-Value into the integers' bytes (without the leading zero a positive INTEGER may carry).
bool parse_ecdsa_signature(ConstByteView der, ConstByteView* r, ConstByteView* s);

// Does the certificate's subject alternative name cover this DNS name (case-insensitive; "*.example.com" matches one label)? Or this IPv4 or IPv6 address?
bool certificate_matches_host(const Certificate& cert, const char* name);
bool certificate_matches_ipv4(const Certificate& cert, uint32_t address);
bool certificate_matches_ipv6(const Certificate& cert, const uint8_t (&address)[16]);

// Certificates the machine trusts. Entries are DER; add() copies, add_borrowed() keeps pointing at the caller's bytes (a certificate
// bundle compiled into the program).
class TrustStore {
 public:
  explicit TrustStore(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~TrustStore();
  TrustStore(const TrustStore&) = delete;
  TrustStore& operator=(const TrustStore&) = delete;

  bool add(ConstByteView der);
  bool add_borrowed(ConstByteView der);
  // Adds every "-----BEGIN CERTIFICATE-----" block of a PEM text; returns how many were added (0 if there were none or memory ran out).
  uint32_t add_pem(const char* text, uint64_t length);
  uint32_t count() const { return count_; }
  ConstByteView at(uint32_t index) const { return entries_[index].der; }

 private:
  struct Entry {
    ConstByteView der;
    bool owned = false;
  };
  bool grow();
  allocators::IAllocator& allocator_;
  Entry* entries_ = nullptr;
  uint32_t count_ = 0, capacity_ = 0;
};

struct VerifyOptions {
  uint64_t now = 0;                 // seconds since 1970; 0 skips the validity check (the machine has no trusted clock)
  const char* hostname = nullptr;   // checked against the leaf's SAN if set
  uint32_t ipv4 = 0;                // or this address, if nonzero and no hostname
  bool has_ipv6 = false;            // or this one, if set and there is neither of the others
  uint8_t ipv6[16] = {};
  bool allow_sha1 = false;
  uint32_t min_rsa_bits = 2048;
  uint32_t max_depth = 8;
  bool require_server_auth = true;
};

// Validates a chain as a TLS server sends it: certs[0] is the leaf, the others are intermediates in any order. The chain must end in a
// certificate that is in `trust` (a self-signed server certificate that was added to the store as it is is accepted on its own).
CertStatus verify_chain(const ConstByteView* certs, uint32_t count, const TrustStore& trust, const VerifyOptions& options, Certificate* leaf = nullptr);

// ---- certificate revocation lists (RFC 5280 section 5)

// A parsed CRL. It points into the DER it was parsed from, which must stay valid.
struct Crl {
  ConstByteView der, tbs, issuer;           // issuer: the Name as encoded
  ConstByteView signature_algorithm;        // the AlgorithmIdentifier as encoded
  ConstByteView signature;                  // the BIT STRING's bytes
  SignatureAlgorithm sig_alg = SignatureAlgorithm::Unknown;
  uint32_t version = 1;                     // 1 or 2
  uint64_t this_update = 0, next_update = 0;   // seconds since 1970; next_update 0: the CRL has none
  ConstByteView revoked;                    // the revokedCertificates SEQUENCE's content, empty if none
  ConstByteView authority_key_id;           // the authorityKeyIdentifier's keyIdentifier, empty if none
  bool delta = false;                       // deltaCRLIndicator: a delta CRL, not a complete one
  // issuingDistributionPoint (RFC 5280 5.2.5)
  bool has_idp = false;
  ConstByteView idp_name;                   // its distributionPoint: the DistributionPointName element, empty if none
  bool only_user = false, only_ca = false, only_attribute = false, indirect = false;
  bool has_only_reasons = false;
  uint16_t only_reasons = 0;                // ReasonFlags: bit n set when the ReasonFlags bit n is (keyCompromise is bit 1)
  static constexpr uint16_t kAllReasons = 0x1fe;   // bits 1 (keyCompromise) to 8 (aACompromise)
};

// Parses one DER CertificateList. Malformed; UnknownCriticalExtension when the CRL or one of its entries has a critical extension that is
// not handled (every field is still filled in: such a CRL cannot be used, as OpenSSL refuses it); or Ok. The critical CRL extensions
// handled are issuingDistributionPoint, authorityKeyIdentifier and deltaCRLIndicator (OpenSSL's set); of entry extensions, certificateIssuer.
CertStatus parse_crl(ConstByteView der, Crl* out);

// Checks that `crl` was signed by the key in `issuer` (Ok, BadSignature, UnsupportedAlgorithm).
CertStatus verify_crl_signature(const Crl& crl, const Certificate& issuer);

// Checks `leaf`, issued by `issuer`, against the CRLs in `crls` (each one DER CertificateList), as OpenSSL does with X509_V_FLAG_CRL_CHECK
// (the leaf only; the caller checks the chain). The CRLs that count are complete CRLs (delta CRLs are skipped) whose issuer name is the
// leaf's issuer, whose authority key identifier (when both have one) is the issuer's subject key identifier, and whose issuing distribution
// point (if any) covers the leaf: not onlyContainsAttributeCerts, not onlyContainsCACerts for a leaf that is no CA (onlyContainsUserCerts
// for one that is), not an indirect CRL (not supported), and a distribution point name that one of the leaf's CRL distribution points
// names (names compared as DER). Such a CRL must be signed by the issuer's key, the issuer's key usage (if any) must allow cRLSign, and with
// `now` != 0 (seconds since 1970) it must be current (thisUpdate <= now <= nextUpdate).
//   Revoked: a CRL that counts lists the leaf's serial number (an entry with the reason removeFromCRL does not count).
//   Ok: the CRLs that count do not list it and together cover every revocation reason (onlySomeReasons and the reasons of the leaf's
//       distribution point can each limit a CRL to some reasons).
//   Otherwise why no usable CRL was found: CrlBadSignature, CrlSignNotAllowed, UnknownCriticalExtension, UnsupportedAlgorithm, Malformed,
//   CrlExpired, CrlNotYetValid (in this order of precedence when several CRLs fail), or NoCrl.
CertStatus check_revocation(const Certificate& leaf, const Certificate& issuer, const ConstByteView* crls, uint32_t count, uint64_t now);

// Appends the decoded bytes of every "-----BEGIN <label>-----" ... "-----END <label>-----" block of a PEM text to `out`, in order. False
// if a block is not valid base64 or memory ran out (`out` then holds the blocks before it). No block at all is true, with nothing added.
[[nodiscard]] bool pem_blocks(StringView text, StringView label, allocators::IAllocator& allocator, List<UniquePointer<ByteBuffer>>* out);
// pem_blocks() for "X509 CRL": the CRLs of a PEM file (what OpenVPN's crl-verify reads), each a DER CertificateList for check_revocation().
[[nodiscard]] bool pem_crls(StringView text, allocators::IAllocator& allocator, List<UniquePointer<ByteBuffer>>* out);

// Base64 (standard alphabet, whitespace skipped). Returns the decoded length, or -1 if the text is not valid base64 or `out` is too small.
int64_t base64_decode(const char* text, uint64_t length, uint8_t* out, uint64_t capacity);

}  // namespace crypto

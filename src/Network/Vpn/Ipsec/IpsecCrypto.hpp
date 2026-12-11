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

// The cryptography IPsec shares between IKEv2 (RFC 7296), IKEv1 (RFC 2409) and ESP (RFC 4303): the algorithms both key exchanges can
// agree on, the Diffie-Hellman groups, the pseudo-random functions with IKEv2's prf+, the ciphers in the shapes IKE and ESP use them (CBC
// with an explicit IV; AES-GCM with a 16-byte ICV, RFC 4106 / RFC 5282; ChaCha20-Poly1305, RFC 7634) and the truncated HMACs (RFC 2404,
// RFC 4868), and proposals written the way strongSwan writes them ("aes256-sha256-modp2048", "aes128gcm16-prfsha256-ecp256").
#pragma once
#include <stdint.h>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/MlKem.hpp"
#include "Crypto/Random.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::ipsec {

// ---- algorithms

// AES-GCM with a 16, 12 or 8-byte ICV (RFC 4106 for ESP, RFC 5282 for IKEv2's SK payload).
enum class Encryption : uint8_t { None, AesCbc, AesGcm16, ChaCha20Poly1305, TripleDesCbc, AesGcm8, AesGcm12 };
enum class Prf : uint8_t { None, HmacSha1, HmacSha256, HmacSha384, HmacSha512 };
// HmacMd5_96 (RFC 2403) is for ESP only: GlobalProtect gateways may choose it; IKE never offers or accepts it.
enum class Integrity : uint8_t { None, HmacSha1_96, HmacSha256_128, HmacSha384_192, HmacSha512_256, HmacMd5_96 };
// The IANA numbers (IKEv2 transform type 4; IKEv1 uses the same numbers for the groups it shares). ML-KEM-512/768/1024 (35..37,
// draft-ietf-ipsecme-ikev2-mlkem) are key exchange methods of IKEv2 only, not Diffie-Hellman groups: DhKey and IKEv1 refuse them
// (dh_group_known is false), IKEv2 runs them through KeyExchange (ike_group_known). Curve25519 and Curve448 (31, 32: RFC 8031) are IKEv2's
// only: IKEv1 has no group description for them.
enum class DhGroup : uint16_t {
  None = 0, Modp1024 = 2, Modp1536 = 5, Modp2048 = 14, Modp3072 = 15, Modp4096 = 16, Ecp256 = 19, Ecp384 = 20, Ecp521 = 21, Curve25519 = 31, Curve448 = 32,
  MlKem512 = 35, MlKem768 = 36, MlKem1024 = 37
};

bool is_aead(Encryption e);
bool is_aes_gcm(Encryption e);
// The bytes of an AEAD's tag (16, 12 or 8; 0 for a CBC cipher).
uint32_t aead_icv_bytes(Encryption e);
// Bytes of key a cipher takes (`key_bits` for AES; 32 for ChaCha20, 24 for 3DES) plus the salt an AEAD takes from the key material (4).
uint32_t encryption_key_bytes(Encryption e, uint16_t key_bits);
uint32_t integrity_key_bytes(Integrity i);
uint32_t integrity_icv_bytes(Integrity i);
crypto::HashKind prf_hash(Prf p);
uint32_t prf_bytes(Prf p);
// The bytes of a group's public value (the KE payload's data) and of its shared secret (0 for ML-KEM, whose two ends send values of
// different sizes: KeyExchange::peer_bytes()).
uint32_t dh_public_bytes(DhGroup g);
uint32_t dh_shared_bytes(DhGroup g);
// The largest of them (MODP-4096: 512 bytes of each), for buffers that must hold any group's value.
constexpr uint32_t kMaxDhPublicBytes = 512, kMaxDhSharedBytes = 512;
bool dh_group_known(DhGroup g);
// A Diffie-Hellman group or ML-KEM: what IKEv2 can use as the KE of IKE_SA_INIT and CREATE_CHILD_SA (KeyExchange).
bool ike_group_known(DhGroup g);

// Names for the log ("AES-256-GCM", "HMAC-SHA256-128", "HMAC-MD5-96", "PRF-HMAC-SHA384", "ECP-256").
const char* encryption_name(Encryption e, uint16_t key_bits);
const char* integrity_name(Integrity i);
const char* prf_name(Prf p);
const char* dh_name(DhGroup g);

// ---- IKEv2 transform IDs (RFC 7296 3.3.2, IANA "IKEv2 Parameters")
namespace ikev2_id {
constexpr uint8_t kTransformEncr = 1, kTransformPrf = 2, kTransformInteg = 3, kTransformDh = 4, kTransformEsn = 5;
constexpr uint16_t kEncr3Des = 3, kEncrAesCbc = 12, kEncrAesGcm8 = 18, kEncrAesGcm12 = 19, kEncrAesGcm16 = 20, kEncrChaCha20Poly1305 = 28;
constexpr uint16_t kPrfHmacSha1 = 2, kPrfHmacSha256 = 5, kPrfHmacSha384 = 6, kPrfHmacSha512 = 7;
constexpr uint16_t kIntegSha1_96 = 2, kIntegSha256_128 = 12, kIntegSha384_192 = 13, kIntegSha512_256 = 14;
constexpr uint16_t kAttributeKeyLength = 14;
// The additional key exchanges of RFC 9370: transform types 6..12 (ADDKE1..ADDKE7), whose IDs are those of transform type 4; 0 is NONE.
constexpr uint8_t kTransformAddKe1 = 6, kTransformAddKe7 = 12;
// ML-KEM (FIPS 203) as IKEv2 key exchange methods (IANA "Transform Type 4", draft-ietf-ipsecme-ikev2-mlkem): the initiator's KE payload
// carries the encapsulation key, the responder's the ciphertext, the shared secret is the 32-byte K.
constexpr uint16_t kKeNone = 0, kKeMlKem512 = 35, kKeMlKem768 = 36, kKeMlKem1024 = 37;
}  // namespace ikev2_id
uint16_t ikev2_encryption_id(Encryption e);
uint16_t ikev2_prf_id(Prf p);
uint16_t ikev2_integrity_id(Integrity i);
Encryption encryption_from_ikev2(uint16_t id);
Prf prf_from_ikev2(uint16_t id);
Integrity integrity_from_ikev2(uint16_t id);

// ---- proposals

// The additional key exchanges a proposal offers (RFC 9370): for ADDKE n (index n - 1) the methods, best first, as transform type 4 IDs
// (ikev2_id::kKeNone: the exchange is optional). An ADDKE with no methods is not offered.
constexpr uint32_t kMaxAdditionalKe = 7;
struct AdditionalKeOffer {
  static constexpr uint32_t kMaxMethods = 8;
  uint16_t methods[kMaxAdditionalKe][kMaxMethods] = {};
  uint32_t counts[kMaxAdditionalKe] = {};
  bool any() const;
  // Every ADDKE offered may be NONE (a peer may choose none of them, or leave them out).
  bool all_optional() const;
  bool allows(uint32_t index, uint16_t method) const;
};
// One proposal: the algorithms of each kind this end accepts, best first (the peer picks one of each). For ESP, `groups` holds the PFS
// groups (none: no PFS) and `esn` which sequence number sizes are offered.
struct Proposal {
  static constexpr uint32_t kMax = 8;
  struct Cipher {
    Encryption encryption = Encryption::None;
    uint16_t key_bits = 0;
  };
  Cipher ciphers[kMax];
  uint32_t cipher_count = 0;
  Integrity integrities[kMax] = {};
  uint32_t integrity_count = 0;
  Prf prfs[kMax] = {};
  uint32_t prf_count = 0;
  DhGroup groups[kMax] = {};
  uint32_t group_count = 0;
  bool esn_off = true, esn_on = false;
  AdditionalKeOffer addke;   // IKE only
  bool aead() const { return cipher_count > 0 && is_aead(ciphers[0].encryption); }
};
struct ProposalList {
  static constexpr uint32_t kMax = 6;
  Proposal items[kMax];
  uint32_t count = 0;
};

// What two ends agreed on (one of each).
struct Suite {
  Encryption encryption = Encryption::None;
  uint16_t key_bits = 0;
  Integrity integrity = Integrity::None;
  Prf prf = Prf::None;
  DhGroup group = DhGroup::None;
  bool esn = false;
  // RFC 9370: the method chosen for each additional key exchange (ikev2_id::kKeNone: none), and which of them were negotiated at all (bit
  // n - 1 for ADDKE n), so that a chosen SA payload names each one, NONE included.
  uint16_t addke[kMaxAdditionalKe] = {};
  uint8_t addke_types = 0;
  bool has_addke() const;
};

enum class ProposalKind : uint8_t { Ike, Esp };
// Parses a strongSwan-style list: proposals separated by ',' (or spaces), each a '-'-separated list of algorithm names:
//   ciphers   aes128 aes192 aes256 (CBC), aes128gcm16 aes256gcm16 (also "aes128gcm", "aes256gcm"), aes128gcm12 aes256gcm8 and the
//             other sizes (a 12 or 8-byte ICV), chacha20poly1305, 3des
//   integrity sha1 (HMAC-SHA1-96), sha256 (HMAC-SHA2-256-128), sha384, sha512
//   prf       prfsha1 prfsha256 prfsha384 prfsha512 (IKE; absent: the PRF that goes with the integrity algorithm, or SHA-256..512 for AEAD)
//   groups    modp1024 modp1536 modp2048 modp3072 modp4096 ecp256 ecp384 ecp521 curve25519 (also "x25519"); for IKEv2 also mlkem512
//             mlkem768 mlkem1024 (ML-KEM as the main key exchange of IKE_SA_INIT, of rekeys, and as ESP's PFS group)
//   esn       esn noesn (ESP)
//   additional key exchanges (IKE, RFC 9370): ke1_<method> .. ke7_<method>, the method one of mlkem512 mlkem768 mlkem1024 or a group
//             above, or "none" (the exchange is optional): "aes256gcm16-prfsha384-ecp384-ke1_mlkem768-ke2_mlkem1024-ke2_none"
// A trailing '!' (strongSwan's "strict") is accepted and ignored. False (with *why) for an unknown name or a proposal that lacks a
// cipher, lacks integrity for a CBC cipher, or (IKE) lacks a group. `ikev1`: the proposals are for IKEv1 (L2TP/IPsec).
bool parse_proposals(StringView text, ProposalKind kind, ProposalList* out, const char** why, bool ikev1 = false);
// The proposals used when the profile names none (see IpsecSettings.hpp for the lists).
void default_ike_proposals(ProposalList* out);
void default_esp_proposals(ProposalList* out);
// IKEv1 defaults (the suites Windows and the common L2TP servers offer).
void default_ikev1_proposals(ProposalList* out);
void default_ikev1_esp_proposals(ProposalList* out);

// The names of the key exchange methods ("ML-KEM-768", or dh_name()), and whether this end can use one as an additional key exchange.
const char* ke_method_name(uint16_t method);
bool ke_method_known(uint16_t method);
bool ke_is_mlkem(uint16_t method);

// ---- PRF

// prf(key, data) into `out` (prf_bytes long).
void prf(Prf p, ConstByteView key, ConstByteView data, uint8_t* out);
// The same over the concatenation of up to four pieces.
void prf_parts(Prf p, ConstByteView key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView d, uint8_t* out);
// IKEv2's prf+ (RFC 7296 2.13): T1 = prf(K, S | 0x01), Tn = prf(K, Tn-1 | S | n). False if more than 255 blocks are asked for.
[[nodiscard]] bool prf_plus(Prf p, ConstByteView key, ConstByteView seed, ByteView out);

// ---- Diffie-Hellman

// One side of an exchange: a private value and its public value. The private value is wiped when the object goes away.
class DhKey {
 public:
  DhKey() = default;
  ~DhKey() { wipe(); }
  DhKey(const DhKey&) = delete;
  DhKey& operator=(const DhKey&) = delete;
  // A fresh private value for `group`. False for an unknown group or if the random source failed.
  [[nodiscard]] bool generate(DhGroup group, crypto::IRandom& random);
  DhGroup group() const { return group_; }
  // The public value as the KE payload carries it (MODP: the modulus' length, big-endian; ECP: x | y; Curve25519 and Curve448: the u
  // coordinate, RFC 8031 section 3).
  ConstByteView public_value() const { return ConstByteView(public_, public_bytes_); }
  // The shared secret with the peer's public value into `out` (dh_shared_bytes long). False for a peer value of the wrong length, out
  // of range (MODP 1 < y < p-1), not on the curve, or a low-order point.
  [[nodiscard]] bool shared_secret(ConstByteView peer, ByteView out) const;
  void wipe();

 private:
  DhGroup group_ = DhGroup::None;
  uint8_t private_[crypto::kMaxEcField] = {};   // (P-521's 66 bytes; a MODP exponent is at most 48, a Curve448 key 56)
  uint32_t private_bytes_ = 0;
  uint8_t public_[512] = {};                     // (MODP-4096)
  uint32_t public_bytes_ = 0;
};

// One additional key exchange (RFC 9370), either end's: a Diffie-Hellman group (DhKey) or ML-KEM, whose initiator sends the encapsulation
// key and whose responder answers with the ciphertext (draft-ietf-ipsecme-ikev2-mlkem). Secrets are wiped when it goes away.
class KeyExchange {
 public:
  static constexpr uint32_t kMaxPublicBytes = crypto::kMlKemMaxEncapsulationKeySize, kMaxSharedBytes = kMaxDhSharedBytes;
  KeyExchange() = default;
  ~KeyExchange() { wipe(); }
  KeyExchange(const KeyExchange&) = delete;
  KeyExchange& operator=(const KeyExchange&) = delete;
  // A fresh key pair for `method` (a transform type 4 ID). False for a method this end does not know or if the random source failed.
  [[nodiscard]] bool generate(uint16_t method, crypto::IRandom& random);
  uint16_t method() const { return method_; }
  // As the responder: the answer to the initiator's `peer` value for `method`. public_value() becomes this end's KE data (a DH public
  // value, the ML-KEM ciphertext) and the shared secret goes into the first shared_bytes() bytes of `out`. False for an unknown method,
  // a peer value of the wrong length or one that fails its checks (a group's, or FIPS 203 7.2's for an encapsulation key).
  [[nodiscard]] bool respond(uint16_t method, crypto::IRandom& random, ConstByteView peer, ByteView out);
  // What the KE payload carries after its 4-byte head.
  ConstByteView public_value() const;
  // The bytes the other end's value must have (initiator: a DH public value or an ML-KEM ciphertext; responder: what respond() took),
  // and of the shared secret.
  uint32_t peer_bytes() const;
  uint32_t shared_bytes() const;
  // The shared secret from the responder's value into the first shared_bytes() bytes of `out`. False for a value of the wrong length or
  // one the group refuses (an ML-KEM ciphertext of the right length always decapsulates: implicit rejection gives a wrong key). Initiator only.
  [[nodiscard]] bool complete(ConstByteView peer, ByteView out) const;
  void wipe();

 private:
  uint16_t method_ = 0;
  bool responder_ = false;
  DhKey dh_;
  uint8_t encapsulation_key_[kMaxPublicBytes] = {};   // (a responder's ciphertext)
  uint8_t decapsulation_key_[crypto::kMlKemMaxDecapsulationKeySize] = {};
};

// ---- ciphers

// A cipher with its key, in the two shapes IPsec uses: CBC with an IV that travels in front of the data, or an AEAD whose 12-byte nonce
// is the 4-byte salt from the key material and an 8-byte IV that travels with the data.
class Cipher {
 public:
  ~Cipher() { wipe(); }
  // `key` is encryption_key_bytes(e, key_bits) long (an AEAD's salt at its end). False otherwise.
  [[nodiscard]] bool set_key(Encryption e, uint16_t key_bits, ConstByteView key);
  Encryption encryption() const { return encryption_; }
  bool aead() const { return is_aead(encryption_); }
  // The IV carried with each message (CBC: a block; AEAD: 8 bytes).
  uint32_t iv_bytes() const;
  // What the plaintext must be padded to (CBC: the block; AEAD: 1).
  uint32_t block_bytes() const;
  // The AEAD tag's bytes (16, 12 or 8; 0 for CBC).
  uint32_t icv_bytes() const { return aead_icv_bytes(encryption_); }
  // CBC over whole blocks, in place.
  void cbc(const uint8_t* iv, ByteView data, bool decrypt) const;
  // AEAD: seals `data` in place and writes the tag, `tag` being icv_bytes() long (a shorter GCM tag is the first bytes of the full one,
  // RFC 4106 6); open() checks the tag (constant time) before it decrypts. A tag of another size: seal() writes nothing, open() is false.
  void seal(const uint8_t iv[8], ConstByteView aad, ByteView data, ByteView tag) const;
  [[nodiscard]] bool open(const uint8_t iv[8], ConstByteView aad, ByteView data, ConstByteView tag) const;
  void wipe();

 private:
  void nonce(const uint8_t iv[8], uint8_t out[12]) const;
  Encryption encryption_ = Encryption::None;
  crypto::Aes aes_;
  crypto::AesGcm gcm_;
  crypto::ChaCha20Poly1305 chacha_;
  crypto::TripleDes des3_;
  uint8_t salt_[4] = {};
};

// A truncated HMAC with its key.
class Mac {
 public:
  ~Mac() { wipe(); }
  [[nodiscard]] bool set_key(Integrity i, ConstByteView key);
  Integrity kind() const { return kind_; }
  uint32_t icv_bytes() const { return integrity_icv_bytes(kind_); }
  // The ICV of the concatenation of `a` and `b` (b may be empty) into `out` (icv_bytes long).
  void compute(ConstByteView a, ConstByteView b, uint8_t* out) const;
  // Constant-time check of `icv`.
  [[nodiscard]] bool verify(ConstByteView a, ConstByteView b, ConstByteView icv) const;
  void wipe();

 private:
  Integrity kind_ = Integrity::None;
  uint8_t key_[64] = {};
  uint32_t key_bytes_ = 0;
};

// Overwrites `bytes` so the compiler cannot drop it.
void wipe_bytes(ByteView bytes);

}  // namespace network::vpn::ipsec

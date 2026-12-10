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

// IKEv1 messages (ISAKMP, RFC 2408; the IPsec DOI, RFC 2407; IKE, RFC 2409) as L2TP/IPsec uses them: the header, the payload chain,
// SA payloads with their proposals and transforms (phase 1 for ISAKMP, phase 2 for ESP), the key derivation of RFC 2409 and the CBC
// encryption with its IV chain, NAT traversal's payloads (RFC 3947, and the draft numbers older servers use), and the Cisco/strongSwan
// IKE fragmentation that carries messages larger than a datagram.
#pragma once
#include <stdint.h>
#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::vpn::ipsec::ikev1 {

// ---- numbers
constexpr uint8_t kVersion = 0x10;
constexpr uint32_t kHeaderBytes = 28;
constexpr uint8_t kExchangeMain = 2, kExchangeInformational = 5, kExchangeQuick = 32;
constexpr uint8_t kFlagEncryption = 1, kFlagCommit = 2;
constexpr uint8_t kPayloadNone = 0, kPayloadSa = 1, kPayloadProposal = 2, kPayloadTransform = 3, kPayloadKe = 4, kPayloadId = 5, kPayloadCert = 6,
                  kPayloadCertReq = 7, kPayloadHash = 8, kPayloadSig = 9, kPayloadNonce = 10, kPayloadNotify = 11, kPayloadDelete = 12, kPayloadVendor = 13,
                  kPayloadNatD = 20, kPayloadNatOa = 21, kPayloadNatDDraft = 130, kPayloadNatOaDraft = 131, kPayloadFragment = 132;
constexpr uint32_t kDoiIpsec = 1, kSituationIdentityOnly = 1;
constexpr uint8_t kProtocolIsakmp = 1, kProtocolEsp = 3;
// (ESP transform IDs: RFC 2407 4.4.4, RFC 3602 for AES-CBC, RFC 4106 8.1 for AES-GCM with an 8, 12 or 16-byte ICV.)
constexpr uint8_t kTransformKeyIke = 1, kTransformEsp3Des = 3, kTransformEspAes = 12, kTransformEspAesGcm8 = 18, kTransformEspAesGcm12 = 19,
                  kTransformEspAesGcm16 = 20;
// Phase 1 attributes (RFC 2409 appendix A).
constexpr uint16_t kAttrEncryption = 1, kAttrHash = 2, kAttrAuthMethod = 3, kAttrGroup = 4, kAttrLifeType = 11, kAttrLifeDuration = 12, kAttrKeyLength = 14;
constexpr uint16_t kEncr3Des = 5, kEncrAes = 7;
constexpr uint16_t kHashSha1 = 2, kHashSha256 = 4, kHashSha384 = 5, kHashSha512 = 6;
constexpr uint16_t kAuthPsk = 1, kAuthRsaSig = 3, kAuthEcdsa256 = 9, kAuthEcdsa384 = 10, kAuthEcdsa521 = 11;
constexpr uint16_t kLifeSeconds = 1, kLifeKilobytes = 2;
// Phase 2 (ESP) attributes (RFC 2407 4.5).
constexpr uint16_t kAttrSaLifeType = 1, kAttrSaLifeDuration = 2, kAttrGroupDescription = 3, kAttrEncapsulation = 4, kAttrAuthAlgorithm = 5, kAttrEspKeyLength = 6;
constexpr uint16_t kEncapTunnel = 1, kEncapTransport = 2, kEncapUdpTunnel = 3, kEncapUdpTransport = 4, kEncapUdpTunnelDraft = 61443,
                   kEncapUdpTransportDraft = 61444;
constexpr uint16_t kAuthHmacSha1 = 2, kAuthHmacSha256 = 5, kAuthHmacSha384 = 6, kAuthHmacSha512 = 7;
// Notify messages.
constexpr uint16_t kNotifyInvalidPayloadType = 1, kNotifyNoProposalChosen = 14, kNotifyPayloadMalformed = 16, kNotifyInvalidKeyInformation = 17,
                   kNotifyInvalidIdInformation = 18, kNotifyAuthenticationFailed = 24, kNotifyInvalidHashInformation = 23, kNotifyInvalidSignature = 25,
                   kNotifyResponderLifetime = 24576, kNotifyReplayStatus = 24577, kNotifyInitialContact = 24578, kNotifyRUThere = 36136,
                   kNotifyRUThereAck = 36137;
// The IPsec DOI's ID types are those of IpsecIdentity.hpp (1 IPv4, 2 FQDN, 3 USER_FQDN, 5 IPv6, 9 DN, 11 KEY_ID).
constexpr uint8_t kCertX509Signature = 4;

// Vendor IDs.
extern const uint8_t kVendorNatTRfc3947[16];
extern const uint8_t kVendorNatTDraft02[16];
extern const uint8_t kVendorNatTDraft02n[16];
extern const uint8_t kVendorNatTDraft03[16];
extern const uint8_t kVendorDpd[16];
extern const uint8_t kVendorFragmentation[16];

const char* notify_name(uint16_t type);

// ---- header and payloads
struct Header {
  uint64_t cookie_i = 0, cookie_r = 0;
  uint8_t next_payload = 0, version = kVersion, exchange = 0, flags = 0;
  uint32_t message_id = 0, length = 0;
};
// False if short, not version 1.x, or a length longer than the message (a shorter one is taken: some peers pad datagrams).
bool parse_header(ConstByteView message, Header* out);
void write_header(const Header& h, uint8_t* out28);

struct Payload {
  uint8_t type = 0;
  ConstByteView body;     // without the generic header
  ConstByteView whole;    // with it (for the hashes that cover payloads as sent)
};
struct Payloads {
  static constexpr uint32_t kMax = 32;
  Payload items[kMax];
  uint32_t count = 0;
  const Payload* find(uint8_t type, uint32_t nth = 0) const;
  uint32_t count_of(uint8_t type) const;
};
// Walks the chain starting with `first`. Bytes after the last payload are allowed (an encrypted message's padding). False for a length
// that does not fit, a reserved byte that is not 0, or too many payloads.
bool parse_chain(uint8_t first, ConstByteView data, Payloads* out);

// Builds a chain into a buffer, fixing each payload's next field as the following one is added.
class ChainBuilder {
 public:
  explicit ChainBuilder(ByteBuffer& out) : out_(out) {}
  [[nodiscard]] bool add(uint8_t type, ConstByteView body) { return add2(type, body, ConstByteView()); }
  [[nodiscard]] bool add2(uint8_t type, ConstByteView a, ConstByteView b);
  uint8_t first() const { return first_; }
  // The offset of the payload added last (its generic header) in the buffer.
  uint64_t last_offset() const { return static_cast<uint64_t>(last_); }

 private:
  ByteBuffer& out_;
  uint8_t first_ = kPayloadNone;
  int64_t last_ = -1;
};

// ---- SA payloads
struct Transform {
  uint8_t number = 0, id = 0;
  // phase 1
  Encryption encryption = Encryption::None;
  uint16_t key_bits = 0;
  Prf prf = Prf::None;        // the HMAC of the negotiated hash
  uint16_t auth_method = 0;
  DhGroup group = DhGroup::None;
  // phase 2
  Integrity integrity = Integrity::None;
  uint16_t encapsulation = 0;
  // both
  uint32_t life_seconds = 0;
  uint32_t life_kilobytes = 0;
  bool unknown = false;   // an attribute or value this end does not take
};
struct ProposalIn {
  static constexpr uint32_t kMaxTransforms = 32;
  uint8_t number = 0, protocol = 0, spi_bytes = 0;
  uint8_t spi[16] = {};
  Transform transforms[kMaxTransforms];
  uint32_t count = 0;
};
struct SaIn {
  static constexpr uint32_t kMax = 8;
  uint32_t doi = 0, situation = 0;
  ProposalIn items[kMax];
  uint32_t count = 0;
};
// Parses an SA payload's body. False if malformed (a wrong DOI or situation included).
bool parse_sa(ConstByteView body, bool phase1, SaIn* out);

// The phase 1 SA payload's body offering every combination of the proposals' ciphers, hashes and groups with `auth_method` and a
// lifetime of `life_seconds` (0: none stated). False if out of memory or more than 64 transforms. With `chosen` only that transform, with
// its number and lifetimes, in proposal `proposal_number` (a responder's answer; `proposals` and `life_seconds` are then not used).
[[nodiscard]] bool build_phase1_sa(const ProposalList& proposals, uint16_t auth_method, uint32_t life_seconds, ByteBuffer* out,
                                   const Transform* chosen = nullptr, uint8_t proposal_number = 1);
// The phase 2 SA payload's body: one ESP proposal (with `spi`) whose transforms are every cipher / integrity combination, each with
// `encapsulation`, `group` (PFS; None: no attribute) and `life_seconds`. With `chosen` only that transform (a responder's answer).
[[nodiscard]] bool build_phase2_sa(const ProposalList& proposals, uint32_t spi, uint16_t encapsulation, DhGroup group, uint32_t life_seconds, ByteBuffer* out,
                                   const Transform* chosen = nullptr, uint8_t proposal_number = 1);
// Is the transform one this end offered? Phase 1: cipher, key size, hash, group, auth method; phase 2: cipher, key size, integrity
// (none for AES-GCM, whose transforms carry no Authentication Algorithm attribute).
bool phase1_acceptable(const ProposalList& offered, uint16_t auth_method, const Transform& t);
bool phase2_acceptable(const ProposalList& offered, const Transform& t);

// ---- keys (RFC 2409 5)
struct Phase1Keys {
  ~Phase1Keys() { wipe(); }
  Prf prf = Prf::None;
  uint32_t prf_bytes = 0;
  uint8_t skeyid[64] = {}, skeyid_d[64] = {}, skeyid_a[64] = {}, skeyid_e[64] = {};
  Cipher cipher;
  uint32_t block = 0;
  uint8_t last_block[16] = {};   // the last CBC block of the phase 1 exchange (IVs of later exchanges come from it)
  void wipe();
};
// SKEYID from the PSK (prf(psk, Ni | Nr)) or, for signatures, prf(Ni | Nr, g^xy); then SKEYID_d, _a, _e and the cipher's key, and the
// first IV, hash(g^xi | g^xr), into *iv. False if a size does not fit.
[[nodiscard]] bool derive_phase1(const Suite& suite, ConstByteView psk, ConstByteView ni, ConstByteView nr, ConstByteView shared, ConstByteView gxi, ConstByteView gxr,
                                 uint64_t cookie_i, uint64_t cookie_r, Phase1Keys* keys, uint8_t* iv);
// The IV of a new exchange after phase 1: hash(last phase 1 block | message ID), cut to the block.
void phase2_iv(const Phase1Keys& keys, uint32_t message_id, uint8_t* iv);
// KEYMAT for one direction (RFC 2409 5.5): prf(SKEYID_d, [g^xy] | protocol | SPI | Ni | Nr), expanded to `out`.
[[nodiscard]] bool derive_keymat(const Phase1Keys& keys, ConstByteView shared, uint8_t protocol, uint32_t spi, ConstByteView ni, ConstByteView nr, ByteView out);
// The hash of RFC 2409 5 (with the negotiated PRF).
void hash_parts(const Phase1Keys& keys, ConstByteView key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView d, uint8_t* out);

// ---- encryption
// A message from `header` (its next payload and length filled in here) and the chain `inner`: encrypted with `keys`' cipher in CBC from
// *iv (which becomes the last ciphertext block) when `encrypt`, else in the clear. Appends it to *out.
[[nodiscard]] bool seal(const Header& header, uint8_t first, ConstByteView inner, const Phase1Keys* keys, uint8_t* iv, ByteBuffer* out);
// Decrypts the body of an encrypted `message` (header flags E) into *plain with *iv (updated to its last ciphertext block). False if its
// length is not whole blocks.
[[nodiscard]] bool open(ConstByteView message, const Phase1Keys& keys, uint8_t* iv, ByteBuffer* plain);

// ---- fragmentation (the "FRAGMENTATION" vendor ID; payload 132: fragment ID, number from 1, flags with 1 = last)
// Cuts `message` into datagrams of at most `limit` bytes each, appended to *out with their lengths in lengths[] (at most kMaxFragments).
constexpr uint32_t kMaxFragments = 16;
[[nodiscard]] bool fragment(ConstByteView message, uint16_t fragment_id, uint32_t limit, ByteBuffer* out, uint32_t* lengths, uint32_t* count);
class FragmentAssembly {
 public:
  static constexpr uint32_t kMaxBytes = 64 * 1024;
  explicit FragmentAssembly(allocators::IAllocator& allocator) : store_(allocator) {}
  void reset();
  // Takes a datagram whose first payload is a fragment. 1: the whole message is in *joined; 0: waiting; -1: refused.
  int add(ConstByteView datagram, ByteBuffer* joined);

 private:
  ByteBuffer store_;
  uint64_t cookie_i_ = 0;
  uint16_t id_ = 0;
  bool active_ = false;
  uint8_t last_ = 0;
  uint32_t offsets_[kMaxFragments] = {}, lengths_[kMaxFragments] = {};
  uint32_t have_ = 0;
};

}  // namespace network::vpn::ipsec::ikev1

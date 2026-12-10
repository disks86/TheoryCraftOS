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

// IKEv2 messages on the wire (RFC 7296 section 3): the header, the payload chain, the SA payload's proposals, traffic selectors, notify
// payloads, and the Encrypted payload (SK, 3.14) with its fragmented form (SKF, RFC 7383). Parsing checks every length against the bytes
// it has; nothing here keeps state between messages except FragmentAssembly.
#pragma once
#include "Network/NetworkTypes.hpp"
#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::vpn::ipsec::ikev2 {

// ---- numbers

constexpr uint8_t kExchangeSaInit = 34, kExchangeAuth = 35, kExchangeCreateChild = 36, kExchangeInformational = 37;
// IKE_INTERMEDIATE (RFC 9242) and IKE_FOLLOWUP_KE (RFC 9370).
constexpr uint8_t kExchangeIntermediate = 43, kExchangeFollowupKe = 44;
constexpr uint8_t kFlagInitiator = 0x08, kFlagResponse = 0x20;
constexpr uint8_t kVersion = 0x20;
constexpr uint32_t kHeaderBytes = 28;

constexpr uint8_t kPayloadNone = 0, kPayloadSa = 33, kPayloadKe = 34, kPayloadIdi = 35, kPayloadIdr = 36, kPayloadCert = 37, kPayloadCertReq = 38,
                  kPayloadAuth = 39, kPayloadNonce = 40, kPayloadNotify = 41, kPayloadDelete = 42, kPayloadVendor = 43, kPayloadTsi = 44,
                  kPayloadTsr = 45, kPayloadSk = 46, kPayloadCp = 47, kPayloadEap = 48, kPayloadSkf = 53;

constexpr uint8_t kProtocolIke = 1, kProtocolAh = 2, kProtocolEsp = 3;

// Notify message types (RFC 7296 3.10.1 and later RFCs).
constexpr uint16_t kNotifyUnsupportedCriticalPayload = 1, kNotifyInvalidIkeSpi = 4, kNotifyInvalidMajorVersion = 5, kNotifyInvalidSyntax = 7,
                   kNotifyInvalidMessageId = 9, kNotifyInvalidSpi = 11, kNotifyNoProposalChosen = 14, kNotifyInvalidKePayload = 17,
                   kNotifyAuthenticationFailed = 24, kNotifySinglePairRequired = 34, kNotifyNoAdditionalSas = 35, kNotifyInternalAddressFailure = 36,
                   kNotifyFailedCpRequired = 37, kNotifyTsUnacceptable = 38, kNotifyInvalidSelectors = 39, kNotifyTemporaryFailure = 43,
                   kNotifyChildSaNotFound = 44, kNotifyUnacceptableAddresses = 40, kNotifyUnexpectedNatDetected = 41;
constexpr uint16_t kNotifyInitialContact = 16384, kNotifySetWindowSize = 16385, kNotifyAdditionalTsPossible = 16386, kNotifyNatDetectionSourceIp = 16388,
                   kNotifyNatDetectionDestinationIp = 16389, kNotifyCookie = 16390, kNotifyUseTransportMode = 16391, kNotifyRekeySa = 16393,
                   kNotifyEspTfcPaddingNotSupported = 16394, kNotifyNonFirstFragmentsAlso = 16395, kNotifyMobikeSupported = 16396,
                   kNotifyAdditionalIp4Address = 16397, kNotifyAdditionalIp6Address = 16398, kNotifyNoAdditionalAddresses = 16399,
                   kNotifyUpdateSaAddresses = 16400, kNotifyCookie2 = 16401, kNotifyNoNatsAllowed = 16402, kNotifyAuthLifetime = 16403, kNotifyFragmentationSupported = 16430, kNotifySignatureHashAlgorithms = 16431,
                   kNotifyIpcompSupported = 16387, kNotifyRedirectSupported = 16406, kNotifyRedirect = 16407, kNotifyRedirectedFrom = 16408;
// RFC 9242 3.1 and RFC 9370 2.2.4, 3.
// RFC 6023 4.
constexpr uint16_t kNotifyChildlessIkev2Supported = 16418;
constexpr uint16_t kNotifyIntermediateExchangeSupported = 16438, kNotifyAdditionalKeyExchange = 16441, kNotifyStateNotFound = 47;
// IPCOMP_SUPPORTED's transforms (RFC 7296 3.10.1, the IKEv2 registry): DEFLATE (RFC 2394), LZS (RFC 2395), LZJH (RFC 3051). Its data:
// CPI (2) | transform (1).
constexpr uint8_t kIpcompDeflate = 2, kIpcompLzs = 3, kIpcompLzjh = 4;
// The gateway identity types of REDIRECT and REDIRECTED_FROM (RFC 5685 9.2): type (1) | length (1) | identity [| nonce (REDIRECT in
// IKE_SA_INIT only)].
constexpr uint8_t kGatewayIpv4 = 1, kGatewayIpv6 = 2, kGatewayFqdn = 3;
// Error notifications are below 16384.
constexpr bool notify_is_error(uint16_t type) { return type != 0 && type < 16384; }
const char* notify_name(uint16_t type);

// Configuration payload (3.15).
constexpr uint8_t kCfgRequest = 1, kCfgReply = 2;
constexpr uint16_t kCfgInternalIp4Address = 1, kCfgInternalIp4Netmask = 2, kCfgInternalIp4Dns = 3, kCfgInternalIp6Address = 8, kCfgInternalIp6Dns = 10,
                   kCfgInternalIp4Subnet = 13, kCfgInternalIp6Subnet = 15, kCfgInternalDnsDomain = 25;

constexpr uint8_t kTsIpv4 = 7, kTsIpv6 = 8;
constexpr uint8_t kCertX509Signature = 4;
constexpr uint8_t kEapRequest = 1, kEapResponse = 2, kEapSuccess = 3, kEapFailure = 4;
constexpr uint8_t kEapTypeIdentity = 1, kEapTypeNak = 3, kEapTypeTls = 13, kEapTypeMsChapV2 = 26;
// EAP-TLS flags (RFC 5216 3.1): the TLS Message Length follows, more fragments follow, the server's Start.
constexpr uint8_t kEapTlsLength = 0x80, kEapTlsMore = 0x40, kEapTlsStart = 0x20;

// ---- header and payloads

struct Header {
  uint64_t spi_i = 0, spi_r = 0;
  uint8_t next_payload = 0, version = kVersion, exchange = 0, flags = 0;
  uint32_t message_id = 0, length = 0;
};
// Reads the header of `message`. False if it is short, not version 2.x, or its length is not the message's.
bool parse_header(ConstByteView message, Header* out);
void write_header(const Header& h, uint8_t* out28);

struct Payload {
  uint8_t type = 0;
  bool critical = false;
  uint8_t next = 0;           // for SK / SKF: the type of the first payload inside
  ConstByteView body;
};
struct Payloads {
  static constexpr uint32_t kMax = 64;
  Payload items[kMax];
  uint32_t count = 0;
  uint8_t unsupported_critical = 0;   // a payload type this end does not know that was marked critical (0: none)
  const Payload* find(uint8_t type, uint32_t nth = 0) const;
  uint32_t count_of(uint8_t type) const;
};
// Walks the chain that starts with a payload of type `first` over `data`. An SK or SKF payload ends it (and must be the last). False
// for a length that does not fit, a chain that does not end exactly at the end, or too many payloads.
bool parse_chain(uint8_t first, ConstByteView data, Payloads* out);

// Builds a chain of payloads into a buffer, fixing each one's next-payload field as the following one is added.
class ChainBuilder {
 public:
  explicit ChainBuilder(ByteBuffer& out) : out_(out) {}
  [[nodiscard]] bool add(uint8_t type, ConstByteView body, bool critical = false);
  // A payload whose body is the concatenation of two pieces.
  [[nodiscard]] bool add2(uint8_t type, ConstByteView a, ConstByteView b);
  uint8_t first() const { return first_; }

 private:
  ByteBuffer& out_;
  uint8_t first_ = kPayloadNone;
  int64_t last_ = -1;
};

// ---- notify

struct Notify {
  uint8_t protocol = 0;
  ConstByteView spi;
  uint16_t type = 0;
  ConstByteView data;
};
bool parse_notify(ConstByteView body, Notify* out);
// A notify payload body: protocol, SPI, type, data.
[[nodiscard]] bool build_notify(ByteBuffer* body, uint8_t protocol, ConstByteView spi, uint16_t type, ConstByteView data);

// ---- SA payloads

// A proposal as received.
struct ProposalIn {
  struct Transform {
    uint8_t type = 0;
    uint16_t id = 0;
    uint16_t key_bits = 0;   // the Key Length attribute (0: none)
    bool unknown_attribute = false;
  };
  static constexpr uint32_t kMaxTransforms = 48;
  uint8_t number = 0, protocol = 0;
  uint8_t spi[8] = {};
  uint8_t spi_bytes = 0;
  Transform transforms[kMaxTransforms];
  uint32_t transform_count = 0;
};
struct ProposalsIn {
  static constexpr uint32_t kMax = 16;
  ProposalIn items[kMax];
  uint32_t count = 0;
};
bool parse_sa(ConstByteView body, ProposalsIn* out);

// Builds an SA payload body offering `proposals` for `protocol` with this end's SPI (8 bytes for an IKE rekey, 4 for ESP, none for the
// first IKE_SA_INIT). `with_groups` puts the DH groups in (ESP: only when rekeying with PFS).
// `with_addke` (IKE_SA_INIT, rekeys): a proposal's additional key exchanges go in as transform types 6..12 (RFC 9370), and when all of
// them are optional the same proposal follows again without them, for a responder that does not know RFC 9370 (it skips proposals with
// unknown transform types, 2.2.1). Without it a proposal that needs an additional key exchange is left out, and the rest go in without
// them. ESP without groups (the child SA of IKE_AUTH) goes in without them whatever they are, as it goes without its groups (2.2.3).
[[nodiscard]] bool build_sa(ByteBuffer* body, uint8_t protocol, const ProposalList& proposals, ConstByteView spi, bool with_groups,
                            bool with_addke = false);
// An SA payload body with exactly one proposal carrying `suite` (what a responder answers with); each additional key exchange of
// suite.addke_types goes in with its choice, NONE included.
[[nodiscard]] bool build_sa_chosen(ByteBuffer* body, uint8_t protocol, uint8_t number, const Suite& suite, ConstByteView spi, bool with_group);
// The suite a responder chose: `in` must be one proposal of `protocol` with exactly one transform of each needed type, all of which this
// end offered in one of `ours`. `need_group`: the DH group must be there (IKE, PFS). On success *spi (*spi_bytes) is the peer's SPI.
// `allow_addke` (IKE_SA_INIT, rekeys): the answer may carry one transform of each additional key exchange type offered (RFC 9370
// 2.2.1); a type left out counts as NONE, which the matching proposal must allow; the methods chosen must not repeat each other or the
// main group. Without it any additional key exchange in the answer refuses it, and a proposal of `ours` that needs one does not match.
// ESP without a group (the child SA of IKE_AUTH) takes no additional key exchanges, and its proposals' are not asked for.
bool accept_chosen(const ProposalsIn& in, uint8_t protocol, const ProposalList& ours, bool need_group, Suite* suite, uint8_t* spi, uint8_t* spi_bytes,
                   bool allow_addke = false);
// As a responder: the first of the peer's proposals of `protocol` that one of `ours` can take, with the peer's first acceptable
// transform of each type. `group_needed`: the proposal must carry a DH group (IKE rekey; ESP with a KE). False if none fits.
// Additional key exchanges (RFC 9370, run in IKE_FOLLOWUP_KE): with a key exchange (`group_needed`), the peer's first method of each
// ADDKE type that the proposal of `ours` allows and that repeats no other choice; without one, only NONE. suite->addke_types names the
// types the peer offered (each answered, NONE included).
bool select_proposal(const ProposalsIn& in, uint8_t protocol, const ProposalList& ours, bool group_needed, Suite* suite, const ProposalIn** chosen);

// ---- IKE_INTERMEDIATE (RFC 9242 3.3)

// One step of the IntAuth chain: prf(SK_p, previous | A | P), where A is the IKE header and the Encrypted payload's header of one
// IKE_INTERMEDIATE message with their lengths as if it carried only the plaintext (no IV, padding, pad length or ICV; a fragmented
// message as if it had come whole: its header says SK, the Encrypted payload's next payload is the first inner payload's type), and P
// is that plaintext, the inner payloads. `header` is the message's 28-byte header (any of its fragments'), `sk_flags` the second byte
// of its Encrypted payload (the first fragment's), `first` the type of its first inner payload; *out gets prf_bytes(p). `previous`
// is empty for the first exchange. False for a header that is not 28 bytes or a plaintext too large for the length fields.
[[nodiscard]] bool intermediate_auth(Prf p, ConstByteView sk_p, ConstByteView previous, ConstByteView header, uint8_t sk_flags, uint8_t first,
                                     ConstByteView plain, uint8_t* out);

// ---- traffic selectors

struct TrafficSelector {
  bool v6 = false;
  uint8_t protocol = 0;
  uint16_t start_port = 0, end_port = 65535;
  uint8_t start[16] = {}, end[16] = {};
};
struct TrafficSelectors {
  static constexpr uint32_t kMax = 32;
  TrafficSelector items[kMax];
  uint32_t count = 0;
};
bool parse_ts(ConstByteView body, TrafficSelectors* out);
[[nodiscard]] bool build_ts(ByteBuffer* body, const TrafficSelectors& selectors);
// Everything: 0.0.0.0-255.255.255.255 and (with `v6`) ::-ffff:...:ffff, any protocol and port.
TrafficSelectors all_traffic(bool v4, bool v6);
// The smallest set of prefixes covering an address range, appended to `out` (up to `capacity`); the number added, or -1 if they do not fit.
int32_t range_to_prefixes(const TrafficSelector& ts, IpPrefix* out, uint32_t capacity);

// ---- the Encrypted payload

struct SkKeys {
  Cipher cipher;
  Mac mac;   // (unused with an AEAD)
  uint32_t icv_bytes() const { return cipher.aead() ? cipher.icv_bytes() : mac.icv_bytes(); }
};

// Datagrams of one message (one, or its fragments), kept for retransmission.
class Datagrams {
 public:
  static constexpr uint32_t kMax = 64;
  explicit Datagrams(allocators::IAllocator& allocator) : bytes_(allocator) {}
  void clear() {
    bytes_.clear();
    count_ = 0;
  }
  [[nodiscard]] bool add(ConstByteView datagram);
  // Appends one more datagram of `size` bytes to fill in; empty on failure.
  ByteView add_space(uint64_t size);
  uint32_t count() const { return count_; }
  ConstByteView at(uint32_t i) const;

 private:
  ByteBuffer bytes_;
  uint32_t offsets_[kMax + 1] = {};
  uint32_t count_ = 0;
};

// Encrypts the payload chain `inner` (whose first payload is of type `first`) into a message with `header` (its next payload and length
// are filled in here). With `fragment_limit` (the largest message, 0: no limit) a message larger than that is cut into SKF fragments
// (RFC 7383) of at most that size each; without it a message of any size is one datagram. False if memory ran out or the pieces would be
// more than Datagrams::kMax.
[[nodiscard]] bool seal(const Header& header, uint8_t first, ConstByteView inner, const SkKeys& keys, crypto::IRandom& random, uint32_t fragment_limit,
                        Datagrams* out);
// Opens the SK payload `sk` of `message` (a view into it): checks the ICV, decrypts, strips the padding, and appends the inner chain's
// bytes to *plain. For SKF, `sk` is the SKF payload and the piece is appended the same way. False if it does not authenticate or is malformed.
bool open(ConstByteView message, const Payload& sk, const SkKeys& keys, ByteBuffer* plain);

// Collects the fragments of one message (RFC 7383 2.6), each already opened.
class FragmentAssembly {
 public:
  static constexpr uint32_t kMaxFragments = 64, kMaxBytes = 128 * 1024;
  explicit FragmentAssembly(allocators::IAllocator& allocator) : store_(allocator) {}
  void reset();
  // Takes fragment `number` of `total` (whose plaintext piece is `piece`; the first fragment's `next` names the first inner payload) of
  // message `message_id`. Returns 1 when the message is whole (its chain in *joined, *first set), 0 while waiting, -1 if it is refused.
  int add(uint32_t message_id, bool response, uint16_t number, uint16_t total, uint8_t next, ConstByteView piece, ByteBuffer* joined, uint8_t* first);

 private:
  ByteBuffer store_;
  bool active_ = false, response_ = false;
  uint32_t message_id_ = 0;
  uint16_t total_ = 0;
  uint8_t first_ = 0;
  uint32_t offsets_[kMaxFragments] = {}, lengths_[kMaxFragments] = {};
  uint64_t have_ = 0;
};

}  // namespace network::vpn::ipsec::ikev2

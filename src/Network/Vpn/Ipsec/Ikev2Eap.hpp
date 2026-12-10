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

// The message formats and key derivations of the EAP methods IKEv2 signs in with besides EAP-MSCHAPv2 and EAP-TLS (Ikev2Tunnel.cpp
// runs the conversations):
//
//   PEAP version 0 ([MS-PEAP]): the EAP-TLV Extensions method's TLVs (2.2.8.1: Result, Cryptobinding), the cryptobinding keys
//   (3.1.5.5.2: IPMK and CMK from the tunnel key and the inner method's key, by PEAP's PRF+ with HMAC-SHA1), the Compound MAC
//   (3.1.5.5.1) and the Compound Session Key the MSK comes from (3.1.5.7). RFC 9427 2.5 keeps all of this for TLS 1.3.
//   EAP-TTLS version 0 (RFC 5281 10): AVPs, with or without a vendor ID, padded to four bytes.
//   EAP-MD5 (RFC 3748 5.4): MD5(identifier | password | challenge).
#pragma once
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::ipsec::eap {

// EAP types (RFC 3748 5, IANA) besides those in Ikev2Message.hpp.
constexpr uint8_t kTypeNotification = 2, kTypeMd5 = 4, kTypeGtc = 6, kTypeTtls = 21, kTypePeap = 25, kTypeExtensions = 33;

// ---- PEAP
constexpr uint16_t kTlvResult = 3, kTlvCryptobinding = 12, kTlvMandatory = 0x8000, kTlvTypeMask = 0x3FFF;
constexpr uint16_t kResultSuccess = 1, kResultFailure = 2;
constexpr uint32_t kCryptobindingBytes = 60;   // the whole TLV: type, length (56), reserved, version, received version, subtype, nonce, MAC
constexpr uint8_t kBindingRequest = 0, kBindingResponse = 1;
constexpr uint32_t kTunnelKeyBytes = 60, kInnerKeyBytes = 32, kIpmkBytes = 40, kCmkBytes = 20, kCskBytes = 128;

struct PeapTlvs {
  uint16_t result = 0;                 // the Result TLV's status (0: none)
  bool have_binding = false;
  uint8_t binding[kCryptobindingBytes] = {};   // the cryptobinding TLV as it came, header included
  uint16_t unknown_mandatory = 0;      // the type of a mandatory TLV this end does not know (0: none)
};
// The TLVs of an EAP-TLV Extensions message (what follows its type byte). False if one is truncated, a Result or cryptobinding TLV has
// the wrong length, or one comes twice. Unknown TLVs that are not mandatory are skipped.
[[nodiscard]] bool parse_peap_tlvs(ConstByteView tlvs, PeapTlvs* out);

// PRF+ of [MS-PEAP] 3.1.5.5.2.2: T1 = HMAC-SHA1(K, S | 1 | 0 | 0), Tn = HMAC-SHA1(K, Tn-1 | S | n | 0 | 0). False for a seed over 128
// bytes or an output over 255 blocks.
[[nodiscard]] bool peap_prf_plus(ConstByteView key, ConstByteView seed, ByteView out);
// IPMK and CMK from the tunnel key (the first 40 of its 60 bytes are used) and the inner session key (32 bytes: the inner method's
// MS-MPPE-Send-Key | MS-MPPE-Recv-Key as the peer sees them, zero-padded; all zero for a method without keys).
[[nodiscard]] bool peap_compound_keys(ConstByteView tunnel_key, ConstByteView inner_key, uint8_t (&ipmk)[kIpmkBytes], uint8_t (&cmk)[kCmkBytes]);
// The Compound MAC of a cryptobinding TLV (its MAC field is taken as zero): HMAC-SHA1(CMK, TLV | 25), PEAPv0 having no outer TLVs.
void peap_compound_mac(const uint8_t (&cmk)[kCmkBytes], const uint8_t (&binding)[kCryptobindingBytes], uint8_t (&mac)[20]);
// The Compound Session Key: PRF+(IPMK, "Session Key Generating Function" | 0, 128). Its first 64 bytes are the MSK.
[[nodiscard]] bool peap_compound_session_key(const uint8_t (&ipmk)[kIpmkBytes], uint8_t (&csk)[kCskBytes]);
// A cryptobinding TLV of `subtype` with `nonce` and its MAC filled in.
void peap_make_binding(uint8_t subtype, const uint8_t (&nonce)[32], const uint8_t (&cmk)[kCmkBytes], uint8_t (&out)[kCryptobindingBytes]);
// Whether a received cryptobinding TLV is a valid one of `subtype` (version 0) with the right MAC (compared in constant time).
[[nodiscard]] bool peap_check_binding(const uint8_t (&binding)[kCryptobindingBytes], uint8_t subtype, const uint8_t (&cmk)[kCmkBytes]);

// ---- EAP-TTLS
constexpr uint8_t kAvpVendor = 0x80, kAvpMandatory = 0x40;
constexpr uint32_t kVendorMicrosoft = 311;
constexpr uint32_t kAvpUserName = 1, kAvpUserPassword = 2, kAvpReplyMessage = 18;
constexpr uint32_t kAvpMsChapError = 2, kAvpMsChapChallenge = 11, kAvpMsChap2Response = 25, kAvpMsChap2Success = 26;   // (vendor 311)
struct Avp {
  uint32_t code = 0, vendor = 0;
  uint8_t flags = 0;
  ConstByteView data;
};
enum class AvpStatus : uint8_t { Ok, End, Malformed };
// The next AVP from `in`: Ok (*out set), End (nothing left), Malformed (a length that is too short or runs past the data).
[[nodiscard]] AvpStatus next_avp(ByteReader& in, Avp* out);
// Appends an AVP (`vendor` 0: none) and its padding. False when out of memory or for data over 16 MiB.
[[nodiscard]] bool put_avp(ByteBuffer& out, uint32_t code, uint32_t vendor, bool mandatory, ConstByteView data);

// ---- EAP-MD5
[[nodiscard]] bool md5_response(uint8_t identifier, ConstByteView password, ConstByteView challenge, uint8_t (&out)[16]);

}  // namespace network::vpn::ipsec::eap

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

// The message formats of the EAP methods IKEv2 signs in with besides EAP-MSCHAPv2 and the TLS methods' framing (Ikev2Tunnel.cpp runs the
// conversations; EAP-TLS, PEAP and EAP-TTLS's TLS run in Eap/EapTlsPeer, shared with PPP):
//
//   EAP-TTLS version 0 (RFC 5281 10): AVPs, with or without a vendor ID, padded to four bytes.
//   EAP-MD5 (RFC 3748 5.4): MD5(identifier | password | challenge).
#pragma once
#include "Network/Vpn/Eap/EapTlsPeer.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::eap {

// (The EAP types are in EapTlsPeer.hpp.)

// ---- EAP-TTLS
constexpr uint8_t kAvpVendor = 0x80, kAvpMandatory = 0x40;
constexpr uint32_t kVendorMicrosoft = 311;
constexpr uint32_t kAvpUserName = 1, kAvpUserPassword = 2, kAvpReplyMessage = 18;
constexpr uint32_t kAvpMsChapError = 2, kAvpMsChapChallenge = 11, kAvpMsChap2Response = 25, kAvpMsChap2Success = 26;   // (vendor 311)
// A password change after MS-CHAP-Error E=648 (RFC 2548 2.3.4, 2.3.6; vendor 311): MS-CHAP2-CPW (code 7, ident, Encrypted-Hash 16,
// Peer-Challenge 16, reserved 8, NT-Response 24, flags 2) and the 516-byte encrypted password in MS-CHAP-NT-Enc-PW pieces (code 6,
// ident, sequence number from 1, at most 243 bytes each: what fits a RADIUS attribute).
constexpr uint32_t kAvpMsChapNtEncPw = 6, kAvpMsChap2Cpw = 27, kNtEncPwPieceBytes = 243;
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

}  // namespace network::vpn::eap

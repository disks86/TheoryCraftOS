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

// MS-CHAPv2 (RFC 2759) and the MPPE keys made from it (RFC 3079): how PPTP, L2TP, SSTP and IKEv2's EAP-MSCHAPv2 sign in with a user name
// and password, and how PPTP's (and SSTP's crypto binding) keys come from that sign-in. MS-CHAPv2 rests on MD4 and DES and can be broken
// offline from a captured exchange: the protocols that use it inside TLS or IPsec (SSTP, L2TP/IPsec, IKEv2) are as strong as that
// outer layer; PPTP is not.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::mschapv2 {

constexpr uint32_t kChallengeBytes = 16, kNtResponseBytes = 24, kAuthenticatorResponseChars = 42;   // "S=" and 40 hex digits

// NtPasswordHash: MD4 of the password as UTF-16LE. The password is UTF-8 (at most 256 characters, as Windows allows); false if it is
// not valid UTF-8 or longer.
[[nodiscard]] bool nt_password_hash(StringView password, uint8_t (&hash)[16]);
// HashNtPasswordHash: MD4 of the hash.
void hash_nt_password_hash(const uint8_t (&hash)[16], uint8_t (&hash_hash)[16]);
// ChallengeHash: the first 8 bytes of SHA-1(peer challenge | authenticator challenge | user name). The user name is used without a
// Windows domain ("DOMAIN\user" -> "user"), as RFC 2759 section 4 says.
void challenge_hash(const uint8_t (&peer_challenge)[16], const uint8_t (&authenticator_challenge)[16], StringView user_name, uint8_t (&challenge)[8]);
// ChallengeResponse: the 8-byte challenge DES-encrypted under the three 7-byte thirds of the (zero-padded) 16-byte password hash.
void challenge_response(const uint8_t (&challenge)[8], const uint8_t (&password_hash)[16], uint8_t (&response)[24]);
// GenerateNTResponse (RFC 2759 8.1). False if the password is not usable (see nt_password_hash).
[[nodiscard]] bool generate_nt_response(const uint8_t (&authenticator_challenge)[16], const uint8_t (&peer_challenge)[16], StringView user_name, StringView password,
                                        uint8_t (&response)[24]);
// GenerateAuthenticatorResponse (RFC 2759 8.7): "S=" and 40 uppercase hex digits, what the server must answer with.
[[nodiscard]] bool generate_authenticator_response(StringView password, const uint8_t (&nt_response)[24], const uint8_t (&peer_challenge)[16],
                                                   const uint8_t (&authenticator_challenge)[16], StringView user_name, char (&out)[kAuthenticatorResponseChars]);
// CheckAuthenticatorResponse: true if `received` (the server's "S=..." text, hex in either case) is the one the password gives. Constant time.
[[nodiscard]] bool check_authenticator_response(StringView password, const uint8_t (&nt_response)[24], const uint8_t (&peer_challenge)[16],
                                                const uint8_t (&authenticator_challenge)[16], StringView user_name, StringView received);

// --- MPPE keys (RFC 3079 3.3, 3.4).
// GetMasterKey: 16 bytes from the hash of the password hash and the NT response.
void master_key(const uint8_t (&password_hash_hash)[16], const uint8_t (&nt_response)[24], uint8_t (&master)[16]);
// GetAsymmetricStartKey: the send or receive key of the client (`server` false) or the server, `length` bytes (8 or 16).
[[nodiscard]] bool asymmetric_start_key(const uint8_t (&master)[16], ByteView key, bool send, bool server);
// The 64-byte MSK EAP-MSCHAPv2 exports for IKEv2 (draft-kamath-pppext-eap-mschapv2 and RFC 3079): the server's MS-MPPE-Recv-Key and
// MS-MPPE-Send-Key, which are the client's send key then its receive key, then 32 zero bytes (as Windows, strongSwan and hostapd).
[[nodiscard]] bool eap_msk(StringView password, const uint8_t (&nt_response)[24], uint8_t (&msk)[64]);

// Takes the part of a user name after a "DOMAIN\" prefix.
StringView strip_domain(StringView user_name);

}  // namespace network::vpn::mschapv2

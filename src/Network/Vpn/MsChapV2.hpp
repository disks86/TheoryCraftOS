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
#include "Crypto/Random.hpp"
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

// --- Failure packets (RFC 2759 6): "E=eeeeeeeeee R=r C=cccccccccccccccccccccccccccccccc V=vvvvvvvvvv M=<msg>".
constexpr uint32_t kErrorRestrictedLogonHours = 646, kErrorAccountDisabled = 647, kErrorPasswordExpired = 648, kErrorNoDialinPermission = 649,
                   kErrorAuthenticationFailure = 691, kErrorChangingPassword = 709;
struct Failure {
  uint32_t error = kErrorAuthenticationFailure;   // E (691 when absent or not a number)
  bool retry = false;                             // R=1: the server takes another Response (691) or a Change-Password (648)
  bool have_challenge = false;                    // C: 32 hex digits, the challenge for the retry or the Change-Password
  uint8_t challenge[kChallengeBytes] = {};
  uint32_t version = 0;                           // V (3: this protocol; 0 when absent)
  StringView text;                                // M: runs to the end of the message
};
// Reads a failure message. Fields it does not know are skipped; a malformed field is taken as absent (as Windows and pppd do).
Failure parse_failure(StringView message);
// The value of the field `key` ("X=" at the start or after a space): to the next space, or for 'M' to the end. Empty if absent.
StringView message_field(StringView message, char key);

// --- Change-Password (RFC 2759 7 and 8.9 - 8.13; the packet layout of RFC 2433's version 2): what a client sends when the server answers
// a Response with E=648 R=1. The fields follow the code, identifier and length, and are the same in PPP (CHAP code 7) and EAP-MSCHAPv2
// (op code 7, draft-kamath-pppext-eap-mschapv2):
//   Encrypted-Password 516 | Encrypted-Hash 16 | Peer-Challenge 16 | Reserved 8 (zero) | NT-Response 24 | Flags 2 (zero)
constexpr uint32_t kPasswordBlockBytes = 516, kChangePasswordBytes = 516 + 16 + 16 + 8 + 24 + 2;
// NewPasswordEncryptedWithOldNtPasswordHash (8.9 - 8.11): the new password as UTF-16LE at the end of a 512-byte block of random bytes,
// its byte length (32 bits, little-endian), all RC4-encrypted with the old password's NT hash. False if the new password is not usable
// (see nt_password_hash) or the random source failed.
[[nodiscard]] bool encrypt_password_block(StringView new_password, const uint8_t (&old_password_hash)[16], crypto::IRandom& random, uint8_t (&block)[kPasswordBlockBytes]);
// The reverse, as the server does it: the password (UTF-16LE bytes) out of the block into `password` (at most 512 bytes), *length set.
// False for a length that is odd or larger than 512.
[[nodiscard]] bool decrypt_password_block(const uint8_t (&block)[kPasswordBlockBytes], const uint8_t (&old_password_hash)[16], uint8_t (&password)[512], uint32_t* length);
// OldNtPasswordHashEncryptedWithNewNtPasswordHash (8.12, 8.13): each half of the old hash DES-encrypted under 7 bytes of the new one.
void hash_encrypted_with_hash(const uint8_t (&hash)[16], const uint8_t (&key_hash)[16], uint8_t (&out)[16]);
// All the fields of a Change-Password packet into `out`, for `authenticator_challenge` (the failure's C): a fresh peer challenge and the
// NT response made with the new password (kept in `peer_challenge` and `nt_response`: the server's Success proves the new password with
// them, and the MPPE keys come from them). False if either password is not usable or the random source failed.
[[nodiscard]] bool change_password(StringView old_password, StringView new_password, StringView user_name, const uint8_t (&authenticator_challenge)[16],
                                   crypto::IRandom& random, uint8_t (&peer_challenge)[16], uint8_t (&nt_response)[24], uint8_t (&out)[kChangePasswordBytes]);

}  // namespace network::vpn::mschapv2

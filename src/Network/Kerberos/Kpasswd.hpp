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

// The Kerberos password-changing protocol (kpasswd, port 464), the messages: the request (a two-byte length, the protocol version, the AP-REQ
// for kadmin/changepw and a KRB-PRIV with the new password), the reply (the AP-REP and a KRB-PRIV with the result, or a KRB-ERROR), and the
// result: its code and string, and the password policy Active Directory puts in the string of a KRB5_KPASSWD_SOFTERROR.
//   Version 1 (draft-ietf-cat-kerb-chg-password-02, what MIT's krb5_change_password and Windows send to change one's own password): the
//     KRB-PRIV's user data is the new password itself.
//   Version 0xFF80 (RFC 3244, Set/Change Password): the user data is ChangePasswdData { newpasswd, targname, targrealm }; without a target
//     it changes the password of the ticket's client.
// Both versions reply with version 1. Over TCP the message has the four-byte length in front as KDC messages do (RFC 4120 7.2.2).
#pragma once
#include "Network/Kerberos/KerberosFast.hpp"

namespace network::kerberos {

constexpr uint16_t kKpasswdPort = 464;
namespace kpasswd {
constexpr uint16_t kVersionChange = 1, kVersionSet = 0xFF80;
// The result codes (RFC 3244 2).
constexpr uint16_t kSuccess = 0, kMalformed = 1, kHardError = 2, kAuthError = 3, kSoftError = 4, kAccessDenied = 5, kBadVersion = 6, kInitialFlagNeeded = 7;
}
// HostAddress types (RFC 4120 7.5.3): IPv4, IPv6, and the directional address of RFC 4120 8.1 (0: from the initiator).
namespace addr_type {
constexpr int32_t kIpv4 = 2, kDirectional = 3, kIpv6 = 24;
}
constexpr uint32_t kDomainPasswordComplex = 1;   // DOMAIN_PASSWORD_COMPLEX in the policy's properties

// --- Encoders
// ChangePasswdData { newpasswd [0], targname [1] (null: none), targrealm [2] (empty: none) }.
[[nodiscard]] bool encode_change_passwd_data(StringView password, const PrincipalName* target, StringView target_realm, ByteBuffer* out);
struct PrivFields {
  ConstByteView user_data;
  uint64_t timestamp = 0;
  uint32_t usec = 0;
  bool has_seq = false;
  uint32_t seq = 0;
  int32_t address_type = addr_type::kDirectional;
  ConstByteView address;   // the sender's (4 bytes for IPv4 and directional, 16 for IPv6)
};
// EncKrbPrivPart ([APPLICATION 28]) and KRB-PRIV ([APPLICATION 21]) around its encryption.
[[nodiscard]] bool encode_enc_krb_priv_part(const PrivFields& fields, ByteBuffer* out);
[[nodiscard]] bool encode_krb_priv(const EncryptedData& enc_part, ByteBuffer* out);
// The request: length, version, the AP-REQ's length, the AP-REQ, the KRB-PRIV.
[[nodiscard]] bool encode_kpasswd_request(uint16_t version, ConstByteView ap_req, ConstByteView krb_priv, ByteBuffer* out);

// --- Parsers
struct KpasswdReply {
  uint16_t version = 0;
  ConstByteView ap_rep;    // empty when the server answered with a KRB-ERROR
  ConstByteView body;      // the KRB-PRIV, or the KRB-ERROR
};
[[nodiscard]] bool parse_kpasswd_reply(ConstByteView message, KpasswdReply* out);
[[nodiscard]] bool parse_krb_priv(ConstByteView message, EncryptedData* out);
struct EncKrbPrivPart {
  ConstByteView user_data;
  bool has_timestamp = false;
  uint64_t timestamp = 0;
  uint32_t usec = 0;
  bool has_seq = false;
  uint32_t seq = 0;
};
[[nodiscard]] bool parse_enc_krb_priv_part(ConstByteView plain, EncKrbPrivPart* out);

// The password policy of a refused password (Active Directory's in a SOFTERROR's result string: 30 bytes, MIT's AD_POLICY_INFO).
struct PasswordPolicy {
  uint32_t min_length = 0;       // characters
  uint32_t history = 0;          // how many earlier passwords may not be used again
  uint32_t properties = 0;       // kDomainPasswordComplex...
  uint64_t max_age = 0;          // 100-nanosecond intervals (0: never expires)
  uint64_t min_age = 0;          // how long a password must be kept before it is changed again
};
struct KpasswdResult {
  uint16_t code = 0;
  ConstByteView text;            // the result string (UTF-8 text, or the policy)
  bool has_policy = false;
  PasswordPolicy policy;
};
// The result in a KRB-PRIV's user data (or a KRB-ERROR's e-data): the code (two bytes, big-endian) and the string.
[[nodiscard]] bool parse_kpasswd_result(ConstByteView data, KpasswdResult* out);
// The policy blob: two zero bytes, then min length, history and properties (four bytes each), max age and min age (eight each), big-endian.
[[nodiscard]] bool parse_password_policy(ConstByteView data, PasswordPolicy* out);
// The result in plain words for the user (appended): what happened and, for a refused password, the rules it must follow (from the policy) or
// what the server said (its string, when it is printable text).
[[nodiscard]] bool describe_kpasswd_result(const KpasswdResult& result, String* out);

}  // namespace network::kerberos

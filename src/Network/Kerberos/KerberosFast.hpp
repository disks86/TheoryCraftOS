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

// Kerberos armoring, FAST (RFC 6113 5.4), the messages: PA-FX-FAST requests (KrbFastArmoredReq with its KrbFastArmor, the req-checksum and the
// encrypted KrbFastReq) and replies (KrbFastArmoredRep, KrbFastResponse with the strengthen key and KrbFastFinished), PA-FX-COOKIE and
// PA-FX-ERROR (RFC 6113 5.2, 5.4.4), PA-ENCRYPTED-CHALLENGE (5.4.6), and Microsoft's PA-PAC-OPTIONS (MS-KILE 2.2.10). The exchanges that use
// them are KerberosClient's. Parsed values are views into the message; encoders append to a ByteBuffer.
#pragma once
#include "Network/Kerberos/KerberosMessages.hpp"

namespace network::kerberos {

namespace padata {
constexpr int32_t kFxCookie = 133, kFxFast = 136, kFxError = 137, kEncryptedChallenge = 138, kPacOptions = 167;
}
namespace usage {
constexpr uint32_t kKrbPriv = 13, kFastReqChecksum = 50, kFastEnc = 51, kFastRep = 52, kFastFinished = 53, kEncChallengeClient = 54,
                   kEncChallengeKdc = 55;
}
namespace err {
constexpr int32_t kPreauthExpired = 90, kMorePreauthDataRequired = 91, kUnknownCriticalFastOptions = 93;
}
// KrbFastArmor's armor-type: an AP-REQ with a ticket-granting ticket (a machine's, or the anonymous one of PKINIT, RFC 8062).
constexpr int32_t kFastArmorApRequest = 1;
// The peppers of KRB-FX-CF2 (RFC 6113 5.4.1.1, 5.4.3, 5.4.6).
constexpr const char* kPepperSubkeyArmor = "subkeyarmor";
constexpr const char* kPepperTicketArmor = "ticketarmor";
constexpr const char* kPepperClientChallenge = "clientchallengearmor";
constexpr const char* kPepperKdcChallenge = "kdcchallengearmor";
constexpr const char* kPepperChallengeLongTerm = "challengelongterm";
constexpr const char* kPepperStrengthenKey = "strengthenkey";
constexpr const char* kPepperReplyKey = "replykey";

// KERB-PA-PAC-OPTIONS flags (MS-KILE 2.2.10, bit 0 the most significant): the client understands claims; branch aware; forward to a full
// domain controller; resource-based constrained delegation (S4U2Proxy only).
namespace pac_option {
constexpr uint32_t kClaims = 1u << 31, kBranchAware = 1u << 30, kForwardToFullDc = 1u << 29, kResourceBasedDelegation = 1u << 28;
}
// FastOptions (RFC 6113 5.4.1): bits 0 to 15 are critical (a KDC that does not know one fails the request).
namespace fast_option {
constexpr uint32_t kHideClientNames = 1u << 30, kKdcFollowReferrals = 1u << 15;
}

// --- Encoders
// KrbFastReq { fast-options, padata, req-body }: `body` is a KDC-REQ-BODY's encoding.
[[nodiscard]] bool encode_fast_req(uint32_t fast_options, ArrayView<const PaData> padata, ConstByteView body, ByteBuffer* out);
// KrbFastArmor { armor-type, armor-value }.
[[nodiscard]] bool encode_fast_armor(int32_t type, ConstByteView value, ByteBuffer* out);
// PA-FX-FAST-REQUEST: armored-data [0] KrbFastArmoredReq { armor (an encoded KrbFastArmor; empty: none, as for a TGS-REQ), req-checksum,
// enc-fast-req }.
[[nodiscard]] bool encode_fx_fast_request(ConstByteView armor, int32_t checksum_type, ConstByteView checksum, const EncryptedData& enc_fast_req, ByteBuffer* out);
// KERB-PA-PAC-OPTIONS { flags }.
[[nodiscard]] bool encode_pac_options(uint32_t flags, ByteBuffer* out);
// SEQUENCE OF PA-DATA (METHOD-DATA), the e-data a KDC sends with errors.
[[nodiscard]] bool encode_method_data(ArrayView<const PaData> items, ByteBuffer* out);

// --- Parsers
// PA-FX-FAST-REPLY: armored-data [0] KrbFastArmoredRep { enc-fast-rep }.
[[nodiscard]] bool parse_fx_fast_reply(ConstByteView value, EncryptedData* out);

struct FastFinished {
  uint64_t timestamp = 0;
  uint32_t usec = 0;
  StringView crealm;
  PrincipalName cname;
  int32_t checksum_type = 0;
  ConstByteView checksum;
};
struct FastResponse {
  static constexpr uint32_t kMaxPadata = 12;
  PaData padata[kMaxPadata];
  uint32_t padata_count = 0;
  bool has_strengthen_key = false;
  int32_t strengthen_type = 0;
  ConstByteView strengthen_value;
  bool has_finished = false;
  FastFinished finished;
  uint32_t nonce = 0;
  // The padata of `type` (null if absent).
  const PaData* find(int32_t type) const;
};
// KrbFastResponse (the plaintext of enc-fast-rep).
[[nodiscard]] bool parse_fast_response(ConstByteView plain, FastResponse* out);
// PA-ENC-TS-ENC { patimestamp, pausec } (the plaintext of PA-ENC-TIMESTAMP and PA-ENCRYPTED-CHALLENGE).
[[nodiscard]] bool parse_pa_enc_ts(ConstByteView plain, uint64_t* seconds, uint32_t* usec);
// An EncryptedData on its own (PA-ENCRYPTED-CHALLENGE's value, PA-ENC-TIMESTAMP's).
[[nodiscard]] bool parse_encrypted_data(ConstByteView value, EncryptedData* out);
// PA-DATA of `type` in a list (null if absent).
const PaData* find_padata(ArrayView<const PaData> items, int32_t type);

}  // namespace network::kerberos

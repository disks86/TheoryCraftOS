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

// The Kerberos 5 messages a client sends and reads (RFC 4120 section 5): KDC-REQ (AS and TGS) with its body, KDC-REP and the encrypted
// part, AP-REQ with the Authenticator, AP-REP and its encrypted part, KRB-ERROR, and the pre-authentication data (PA-ENC-TIMESTAMP,
// ETYPE-INFO / ETYPE-INFO2, METHOD-DATA, PA-PAC-REQUEST of MS-KILE 2.2.3, the NTSTATUS in Windows' KERB-ERROR-DATA, MS-KILE 2.2.1).
// Parsed values are views into the message; encoders append to a ByteBuffer.
#pragma once
#include "Network/Kerberos/Der.hpp"
#include "Network/Kerberos/KerberosCrypto.hpp"
#include "Utility/String.hpp"

namespace network::kerberos {

constexpr int64_t kPvno = 5;

namespace msg {
constexpr int32_t kAsReq = 10, kAsRep = 11, kTgsReq = 12, kTgsRep = 13, kApReq = 14, kApRep = 15, kError = 30;
}
namespace name_type {
constexpr int32_t kPrincipal = 1, kSrvInst = 2, kSrvHst = 3, kEnterprise = 10;
}
namespace padata {
constexpr int32_t kTgsReq = 1, kEncTimestamp = 2, kPwSalt = 3, kEtypeInfo = 11, kEtypeInfo2 = 19, kPacRequest = 128;
}
namespace kdc_option {   // KDCOptions bits (bit 0 is the most significant)
constexpr uint32_t kForwardable = 1u << 30, kRenewable = 1u << 23, kCanonicalize = 1u << 16, kRenewableOk = 1u << 4;
}
namespace ap_option {
constexpr uint32_t kUseSessionKey = 1u << 30, kMutualRequired = 1u << 29;
}
namespace err {
constexpr int32_t kCPrincipalUnknown = 6, kSPrincipalUnknown = 7, kPrincipalNotUnique = 8, kPolicy = 12, kEtypeNoSupp = 14, kClientRevoked = 18,
                  kKeyExpired = 23, kPreauthFailed = 24, kPreauthRequired = 25, kBadIntegrity = 31, kTktExpired = 32, kSkew = 37,
                  kModified = 41, kResponseTooBig = 52, kGeneric = 60, kWrongRealm = 68;
}
namespace usage {
constexpr uint32_t kPaEncTimestamp = 1, kTicket = 2, kAsRep = 3, kTgsReqChecksum = 6, kTgsReqAuthenticator = 7, kTgsRepSessionKey = 8,
                   kTgsRepSubkey = 9, kApReqAuthenticator = 11, kApRepPart = 12;
}

// A principal name as it is on the wire: the type and up to kMaxComponents components.
struct PrincipalName {
  static constexpr uint32_t kMaxComponents = 8;
  int32_t type = 0;
  StringView components[kMaxComponents];
  uint32_t count = 0;
  // "a/b/c" (components joined with '/'), appended.
  [[nodiscard]] bool join(String* out) const;
  bool equals(const PrincipalName& other) const;
};

// "TERMSRV/host" into components at '/' (an enterprise name, type 10, stays one component).
[[nodiscard]] bool split_principal(int32_t type, StringView text, PrincipalName* out);

struct EncryptedData {
  int32_t etype = 0;
  bool has_kvno = false;
  uint32_t kvno = 0;
  ConstByteView cipher;
};

struct PaData {
  int32_t type = 0;
  ConstByteView value;
};

// --- Encoders (append to the writer)
void write_principal(DerWriter& w, const PrincipalName& name);
void write_encrypted(DerWriter& w, const EncryptedData& data);
void write_key(DerWriter& w, const Key& key);
void write_checksum(DerWriter& w, int32_t type, ConstByteView value);

struct KdcRequestBody {
  uint32_t options = 0;
  const PrincipalName* cname = nullptr;   // AS-REQ only
  StringView realm;
  const PrincipalName* sname = nullptr;
  uint64_t till = 0;
  uint32_t nonce = 0;
  ArrayView<const int32_t> etypes;
};
// KDC-REQ-BODY into `out` (its encoding is what a TGS-REQ's authenticator checksum covers).
[[nodiscard]] bool encode_kdc_req_body(const KdcRequestBody& body, ByteBuffer* out);
// AS-REQ ([APPLICATION 10]) or TGS-REQ ([APPLICATION 12]) around an encoded body.
[[nodiscard]] bool encode_kdc_req(bool tgs, ArrayView<const PaData> padata, ConstByteView body, ByteBuffer* out);
// PA-ENC-TS-ENC { patimestamp, pausec }.
[[nodiscard]] bool encode_pa_enc_ts(uint64_t seconds, uint32_t usec, ByteBuffer* out);
// KERB-PA-PAC-REQUEST { include-pac }.
[[nodiscard]] bool encode_pac_request(bool include, ByteBuffer* out);
// PA-DATA value of type 2: the EncryptedData of the timestamp.
[[nodiscard]] bool encode_encrypted_data(const EncryptedData& data, ByteBuffer* out);

struct AuthenticatorFields {
  StringView crealm;
  const PrincipalName* cname = nullptr;
  int32_t checksum_type = 0;            // 0: none
  ConstByteView checksum;
  uint32_t cusec = 0;
  uint64_t ctime = 0;
  const Key* subkey = nullptr;
  bool has_seq = false;
  uint32_t seq = 0;
};
[[nodiscard]] bool encode_authenticator(const AuthenticatorFields& fields, ByteBuffer* out);
// AP-REQ with the ticket (its whole encoding) and the encrypted authenticator.
[[nodiscard]] bool encode_ap_req(uint32_t ap_options, ConstByteView ticket, const EncryptedData& authenticator, ByteBuffer* out);

// --- Parsers (false: not valid DER of the right shape)
struct Ticket {
  StringView realm;
  PrincipalName sname;
  EncryptedData enc_part;
};
[[nodiscard]] bool parse_ticket(ConstByteView encoded, Ticket* out);

struct KdcReply {
  int32_t msg_type = 0;
  static constexpr uint32_t kMaxPadata = 8;
  PaData padata[kMaxPadata];
  uint32_t padata_count = 0;
  StringView crealm;
  PrincipalName cname;
  ConstByteView ticket;   // the Ticket's whole encoding
  EncryptedData enc_part;
};
[[nodiscard]] bool parse_kdc_rep(ConstByteView message, KdcReply* out);

struct EncKdcRepPart {
  int32_t key_type = 0;
  ConstByteView key_value;
  uint32_t nonce = 0;
  uint32_t flags = 0;
  uint64_t authtime = 0, starttime = 0, endtime = 0, renew_till = 0;
  bool has_starttime = false, has_renew_till = false;
  StringView srealm;
  PrincipalName sname;
};
// EncASRepPart ([APPLICATION 25]) or EncTGSRepPart ([APPLICATION 26]): either is taken for either reply, as RFC 4120 3.1.5 allows.
[[nodiscard]] bool parse_enc_kdc_rep_part(ConstByteView plain, EncKdcRepPart* out);

struct KrbError {
  int32_t error_code = 0;
  uint64_t stime = 0;
  uint32_t susec = 0;
  bool has_ctime = false;
  StringView crealm, realm, etext;
  bool has_crealm = false;
  PrincipalName cname, sname;
  ConstByteView edata;
  bool has_edata = false;
};
[[nodiscard]] bool parse_krb_error(ConstByteView message, KrbError* out);
// The message type of a Kerberos message by its application tag (0 if it is not one).
int32_t message_type(ConstByteView message);

struct EtypeInfoEntry {
  int32_t etype = 0;
  bool has_salt = false;
  StringView salt;
  ConstByteView s2kparams;
};
// METHOD-DATA (SEQUENCE OF PA-DATA): up to out.size() entries; *count how many.
[[nodiscard]] bool parse_method_data(ConstByteView data, ArrayView<PaData> out, uint32_t* count);
// ETYPE-INFO2 (or, with `old_form`, ETYPE-INFO, whose salt is an OCTET STRING): up to out.size() entries.
[[nodiscard]] bool parse_etype_info(ConstByteView data, bool old_form, ArrayView<EtypeInfoEntry> out, uint32_t* count);
// The NTSTATUS a Windows KDC put in the e-data (KERB-ERROR-DATA with KERB-EXT-ERROR, or a PA-PW-SALT holding one); 0 if none.
uint32_t windows_status(const KrbError& error);

struct EncApRepPart {
  uint64_t ctime = 0;
  uint32_t cusec = 0;
  bool has_subkey = false;
  int32_t subkey_type = 0;
  ConstByteView subkey_value;
  bool has_seq = false;
  uint32_t seq = 0;
};
// AP-REP: its encrypted part.
[[nodiscard]] bool parse_ap_rep(ConstByteView message, EncryptedData* out);
[[nodiscard]] bool parse_enc_ap_rep_part(ConstByteView plain, EncApRepPart* out);

}  // namespace network::kerberos

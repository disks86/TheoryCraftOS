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

// Server redirection (MS-RDPBCGR 2.2.13): a server of a load-balanced farm (a Connection Broker) tells the client
// to connect again, to another server or to the same one with a routing token, and to which session. The Server Redirection Packet
// (RDP_SERVER_REDIRECTION_PACKET, 2.2.13.1) comes in a Standard Security Server Redirection PDU (2.2.13.2.1: after a security header with
// SEC_REDIRECTION_PKT) or an Enhanced Security Server Redirection PDU (2.2.13.3.1: a share control PDU of type 10 with two pad bytes); both
// end up here as the packet itself.
//
// Also RDSTLS (2.2.17, 5.4.5.3), the security protocol a client uses with the target when the broker gave it a password encrypted for the
// target (LB_PASSWORD_IS_PK_ENCRYPTED): after TLS, the server's capabilities, the client's credentials (the redirection GUID, the user name,
// the domain and the encrypted password, all as the broker sent them) and the server's answer.
#pragma once
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network::remote::rdp {

// RedirFlags (2.2.13.1).
constexpr uint32_t kLbTargetNetAddress = 0x00000001, kLbLoadBalanceInfo = 0x00000002, kLbUserName = 0x00000004, kLbDomain = 0x00000008,
                   kLbPassword = 0x00000010, kLbDontStoreUserName = 0x00000020, kLbSmartcardLogon = 0x00000040, kLbNoRedirect = 0x00000080,
                   kLbTargetFqdn = 0x00000100, kLbTargetNetbiosName = 0x00000200, kLbTargetNetAddresses = 0x00000800, kLbClientTsvUrl = 0x00001000,
                   kLbServerTsvCapable = 0x00002000, kLbPasswordIsPkEncrypted = 0x00004000, kLbRedirectionGuid = 0x00008000,
                   kLbTargetCertificate = 0x00010000;

struct Redirection {
  explicit Redirection(allocators::IAllocator& allocator);
  ~Redirection() { password.writable_view().fill(0); }
  Redirection(const Redirection&) = delete;
  Redirection& operator=(const Redirection&) = delete;
  // Copies everything from `other`. False if memory ran out.
  [[nodiscard]] bool assign(const Redirection& other);
  void clear();

  uint32_t session_id = 0;
  uint32_t flags = 0;
  String target_address;               // LB_TARGET_NET_ADDRESS
  ByteBuffer load_balance_info;        // LB_LOAD_BALANCE_INFO: opaque, sent back as the X.224 routing token
  String user, domain;                 // LB_USERNAME, LB_DOMAIN
  ByteBuffer password;                 // LB_PASSWORD: as sent (UTF-16 with its terminating zero, or the encrypted blob)
  String target_fqdn, target_netbios;  // LB_TARGET_FQDN, LB_TARGET_NETBIOS_NAME
  String tsv_url;                      // LB_CLIENT_TSV_URL
  ByteBuffer guid;                     // LB_REDIRECTION_GUID: as sent (a GUID in base64, UTF-16), for RDSTLS
  ByteBuffer target_certificate;       // LB_TARGET_CERTIFICATE: the target's certificate (DER), taken out of its container
  List<String> target_addresses;       // LB_TARGET_NET_ADDRESSES
};

enum class RedirectionParse : uint8_t { Ok, Malformed, OutOfMemory };
// Parses a Server Redirection Packet from its Flags field on (any Pad after it is ignored).
RedirectionParse parse_redirection_packet(ConstByteView packet, Redirection* out);
// The DER certificate in a Target Certificate Container (2.2.13.1.2) given as base64 in UTF-16; empty `out` if there is no DER certificate
// element. False if the text or the container is not valid.
[[nodiscard]] bool parse_target_certificate(ConstByteView unicode_base64, ByteBuffer* out);

// --- RDSTLS (2.2.17)
constexpr uint32_t kProtocolRdstls = 0x00000004;
constexpr uint16_t kRdstlsVersion1 = 0x0001;
constexpr uint16_t kRdstlsTypeCapabilities = 0x0001, kRdstlsTypeAuthRequest = 0x0002, kRdstlsTypeAuthResponse = 0x0004;
constexpr uint16_t kRdstlsDataCapabilities = 0x0001, kRdstlsDataPassword = 0x0001, kRdstlsDataResultCode = 0x0001;
constexpr uint32_t kRdstlsSuccess = 0, kRdstlsAccessDenied = 0x00000005, kRdstlsLogonFailure = 0x0000052E, kRdstlsInvalidLogonHours = 0x00000530,
                   kRdstlsPasswordExpired = 0x00000532, kRdstlsAccountDisabled = 0x00000533, kRdstlsPasswordMustChange = 0x00000773,
                   kRdstlsAccountLockedOut = 0x00000775;
constexpr uint32_t kRdstlsCapabilitiesSize = 8, kRdstlsResponseSize = 10;

// The server's RDSTLS Capabilities PDU (8 bytes): true if it is one and supports version 1.
[[nodiscard]] bool rdstls_parse_capabilities(ConstByteView pdu);
// The Authentication Request PDU with Password Credentials, appended to `out`. `user` and `domain` as UTF-8 (sent as UTF-16 with their zero).
[[nodiscard]] bool rdstls_write_password_request(const Redirection& redirection, StringView user, StringView domain, ByteBuffer* out);
// The Authentication Response PDU (10 bytes): true with *result set if it is one.
[[nodiscard]] bool rdstls_parse_response(ConstByteView pdu, uint32_t* result);

}  // namespace network::remote::rdp

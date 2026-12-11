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

// Automatic reconnection (MS-RDPBCGR 5.5) and what the server says about the sign-in: the Save Session Info PDU (2.2.10.1) in its four
// forms - the logon notification (TS_LOGON_INFO, version 2 TS_LOGON_INFO_VERSION_2, the plain notification, and the extended form
// TS_LOGON_INFO_EXTENDED with the auto-reconnect cookie ARC_SC_PRIVATE_PACKET and the logon errors) - and the client's answer to the cookie on
// a new connection, ARC_CS_PRIVATE_PACKET (2.2.4.3): HMAC-MD5 over the new connection's client random keyed with the cookie's random bits.
#pragma once
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network::remote::rdp {

// infoType (2.2.10.1.1).
constexpr uint32_t kInfoTypeLogon = 0, kInfoTypeLogonLong = 1, kInfoTypeLogonPlainNotify = 2, kInfoTypeLogonExtended = 3;
// FieldsPresent (2.2.10.1.1.4).
constexpr uint32_t kLogonExAutoReconnectCookie = 0x00000001, kLogonExLogonErrors = 0x00000002;
// TS_LOGON_ERRORS_INFO ErrorNotificationType (2.2.10.1.1.4.1.1).
constexpr uint32_t kLogonFailedBadPassword = 0x00000000, kLogonFailedUpdatePassword = 0x00000001, kLogonFailedOther = 0x00000002, kLogonWarning = 0x00000003,
                   kLogonMsgDisconnectRefused = 0xFFFFFFF9, kLogonMsgNoPermission = 0xFFFFFFFA, kLogonMsgBumpOptions = 0xFFFFFFFB,
                   kLogonMsgReconnectOptions = 0xFFFFFFFC, kLogonMsgSessionTerminate = 0xFFFFFFFD, kLogonMsgSessionContinue = 0xFFFFFFFE;

constexpr uint32_t kArcPacketBytes = 28;   // ARC_SC_PRIVATE_PACKET and ARC_CS_PRIVATE_PACKET

// The server's auto-reconnect cookie (ARC_SC_PRIVATE_PACKET).
struct AutoReconnectCookie {
  bool valid = false;
  uint32_t version = 1;
  uint32_t logon_id = 0;
  uint8_t random[16] = {};
  void wipe();
};

struct LogonInfo {
  explicit LogonInfo(allocators::IAllocator& allocator) : user(allocator), domain(allocator) {}
  uint32_t type = 0;
  bool has_session_id = false;
  uint32_t session_id = 0;
  String user, domain;                 // (the logon notifications)
  bool has_cookie = false;
  AutoReconnectCookie cookie;
  bool has_errors = false;
  uint32_t error_type = 0, error_data = 0;
};

enum class LogonInfoParse : uint8_t { Ok, Malformed, OutOfMemory };
// A Save Session Info PDU's data (after the share data header): infoType and what follows it.
LogonInfoParse parse_save_session_info(ConstByteView data, LogonInfo* out);
// The ARC_CS_PRIVATE_PACKET for `cookie` on a connection whose client random is `client_random` (32 bytes: the Security Exchange's with
// Standard RDP Security, zeros with TLS), appended to `out`.
[[nodiscard]] bool write_arc_client_packet(const AutoReconnectCookie& cookie, ConstByteView client_random, ByteBuffer* out);
// The 16-byte SecurityVerifier of that packet.
void arc_security_verifier(const uint8_t random[16], ConstByteView client_random, uint8_t out[16]);

}  // namespace network::remote::rdp

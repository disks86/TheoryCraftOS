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

#include "Network/RemoteDesktop/Rdp/RdpAutoReconnect.hpp"
#include "Crypto/Crypto.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint32_t kLogonInfoDomainField = 52, kLogonInfoUserField = 512;
constexpr uint16_t kLogonInfoVersion2 = 1;
constexpr uint32_t kLogonInfoV2Size = 18, kLogonInfoV2TotalSize = 576, kLogonInfoV2Pad = 558;

// `units` (UTF-16, up to its first zero) as UTF-8.
bool utf16_text(ConstByteView units, String* out) {
  out->clear();
  uint64_t n = units.size() & ~uint64_t{1};
  for (uint64_t i = 0; i + 1 < n; i += 2)
    if (units[i] == 0 && units[i + 1] == 0) {
      n = i;
      break;
    }
  return util::append_utf8_from_utf16le(out, units.first(n));
}

bool read_cookie(ConstByteView field, AutoReconnectCookie* cookie) {
  ByteReader c(field);
  const uint32_t length = c.le32();
  cookie->version = c.le32();
  cookie->logon_id = c.le32();
  const bool ok = c.read_into(ByteView(cookie->random, 16));
  cookie->valid = ok && c.ok() && length == kArcPacketBytes && field.size() == kArcPacketBytes;
  return cookie->valid;
}

}  // namespace

void AutoReconnectCookie::wipe() {
  volatile uint8_t* p = random;
  for (int i = 0; i < 16; ++i) p[i] = 0;
  valid = false;
  logon_id = 0;
}

LogonInfoParse parse_save_session_info(ConstByteView data, LogonInfo* out) {
  ByteReader r(data);
  out->type = r.le32();
  out->has_session_id = out->has_cookie = out->has_errors = false;
  out->user.clear();
  out->domain.clear();
  if (!r.ok()) [[unlikely]] return LogonInfoParse::Malformed;
  switch (out->type) {
    case kInfoTypeLogon: {   // TS_LOGON_INFO: fixed fields of 52 and 512 bytes
      const uint32_t domain_bytes = r.le32();
      const ConstByteView domain = r.take(kLogonInfoDomainField);
      const uint32_t user_bytes = r.le32();
      const ConstByteView user = r.take(kLogonInfoUserField);
      out->session_id = r.le32();
      if (!r.ok() || domain_bytes > kLogonInfoDomainField || user_bytes > kLogonInfoUserField) [[unlikely]] return LogonInfoParse::Malformed;
      if (!utf16_text(domain.first(domain_bytes), &out->domain) || !utf16_text(user.first(user_bytes), &out->user)) [[unlikely]] return LogonInfoParse::OutOfMemory;
      out->has_session_id = true;
      return LogonInfoParse::Ok;
    }
    case kInfoTypeLogonLong: {   // TS_LOGON_INFO_VERSION_2: the counted strings after 558 bytes of padding
      const uint16_t version = r.le16();
      const uint32_t size = r.le32();
      out->session_id = r.le32();
      const uint32_t domain_bytes = r.le32(), user_bytes = r.le32();
      r.skip(kLogonInfoV2Pad);
      if (!r.ok() || version != kLogonInfoVersion2 || (size != kLogonInfoV2Size && size != kLogonInfoV2TotalSize) || domain_bytes > kLogonInfoDomainField ||
          user_bytes > kLogonInfoUserField) [[unlikely]]
        return LogonInfoParse::Malformed;
      const ConstByteView domain = r.take(domain_bytes), user = r.take(user_bytes);
      if (!r.ok()) [[unlikely]] return LogonInfoParse::Malformed;
      if (!utf16_text(domain, &out->domain) || !utf16_text(user, &out->user)) [[unlikely]] return LogonInfoParse::OutOfMemory;
      out->has_session_id = true;
      return LogonInfoParse::Ok;
    }
    case kInfoTypeLogonPlainNotify:   // (576 bytes of padding: the user signed in, nothing more)
      return LogonInfoParse::Ok;
    case kInfoTypeLogonExtended: {   // TS_LOGON_INFO_EXTENDED
      const uint16_t length = r.le16();
      const uint32_t fields = r.le32();
      if (!r.ok() || length < 6) [[unlikely]] return LogonInfoParse::Malformed;
      if (fields & kLogonExAutoReconnectCookie) {
        const ConstByteView field = r.take(r.le32());
        if (!r.ok() || !read_cookie(field, &out->cookie)) [[unlikely]] return LogonInfoParse::Malformed;
        out->has_cookie = true;
      }
      if (fields & kLogonExLogonErrors) {
        ByteReader e(r.take(r.le32()));
        out->error_type = e.le32();
        out->error_data = e.le32();
        if (!r.ok() || !e.ok()) [[unlikely]] return LogonInfoParse::Malformed;
        out->has_errors = true;
        // (ErrorNotificationData is the session's identifier for every notification but the logon failures.)
        if (out->error_type >= kLogonMsgDisconnectRefused) {
          out->has_session_id = true;
          out->session_id = out->error_data;
        }
      }
      return LogonInfoParse::Ok;   // (570 bytes of padding follow; servers do not all send all of them)
    }
    default:
      return LogonInfoParse::Malformed;
  }
}

void arc_security_verifier(const uint8_t random[16], ConstByteView client_random, uint8_t out[16]) {
  crypto::hmac(crypto::HashKind::Md5, ConstByteView(random, 16), client_random, out);
}

bool write_arc_client_packet(const AutoReconnectCookie& cookie, ConstByteView client_random, ByteBuffer* out) {
  if (!cookie.valid || client_random.size() != 32) [[unlikely]] return false;
  uint8_t verifier[16];
  arc_security_verifier(cookie.random, client_random, verifier);
  const bool ok = out->put32(kArcPacketBytes) && out->put32(cookie.version) && out->put32(cookie.logon_id) && out->append(ConstByteView(verifier, 16));
  volatile uint8_t* v = verifier;
  for (int i = 0; i < 16; ++i) v[i] = 0;
  return ok;
}

}  // namespace network::remote::rdp

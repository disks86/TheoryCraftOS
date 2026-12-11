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

#include "Network/RemoteDesktop/Rdp/RdpRedirection.hpp"
#include "Crypto/X509.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSecurity.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint32_t kMaxStringBytes = 2048;          // (a name, an address: far below this)
constexpr uint32_t kMaxBlobBytes = 64 * 1024;       // (the load balance info, the password, the GUID, the certificate's text)
constexpr uint32_t kMaxAddresses = 64;
constexpr uint32_t kElementTypeCertificate = 32, kEncodingAsn1Der = 1;

// A field with its 32-bit length in front.
bool read_blob(ByteReader& r, ConstByteView* out) {
  const uint32_t length = r.le32();
  if (!r.ok() || length > kMaxBlobBytes) [[unlikely]] return false;
  *out = r.take(length);
  return r.ok();
}

// A counted UTF-16 string with its terminating zero, as UTF-8 (without it).
RedirectionParse read_string(ByteReader& r, String* out) {
  const uint32_t length = r.le32();
  if (!r.ok() || length < 2 || length % 2 != 0 || length > kMaxStringBytes) [[unlikely]] return RedirectionParse::Malformed;
  const ConstByteView units = r.take(length);
  if (!r.ok() || units[length - 1] != 0 || units[length - 2] != 0) [[unlikely]] return RedirectionParse::Malformed;
  out->clear();
  ConstByteView text = units.first(length - 2);
  for (uint64_t i = 0; i + 1 < text.size(); i += 2)   // (some servers count more than one terminating zero)
    if (text[i] == 0 && text[i + 1] == 0) {
      text = text.first(i);
      break;
    }
  if (!util::append_utf8_from_utf16le(out, text)) [[unlikely]] return RedirectionParse::OutOfMemory;
  return RedirectionParse::Ok;
}

RedirectionParse read_bytes(ByteReader& r, ByteBuffer* out) {
  ConstByteView data;
  if (!read_blob(r, &data)) [[unlikely]] return RedirectionParse::Malformed;
  out->clear();
  if (!out->append(data)) [[unlikely]] return RedirectionParse::OutOfMemory;
  return RedirectionParse::Ok;
}

// The bytes of ASCII text as the characters base64_decode() takes (char and uint8_t have the same size and alignment, and the view outlives
// the call).
const char* as_chars(ConstByteView bytes) { return reinterpret_cast<const char*>(bytes.data()); }

bool copy_string(String* to, const String& from) { return to->assign(from.view()); }
bool copy_bytes(ByteBuffer* to, const ByteBuffer& from) {
  to->clear();
  return to->append(from.view());
}

bool put_unicode(ByteBuffer* out, StringView text) {
  ByteBuffer units(out->allocator());
  if (!util::append_utf16le(&units, text) || !units.put16(0) || units.size() > 0xFFFF) [[unlikely]] return false;
  return out->put16(static_cast<uint32_t>(units.size())) && out->append(units.view());
}

}  // namespace

Redirection::Redirection(allocators::IAllocator& allocator)
    : target_address(allocator),
      load_balance_info(allocator),
      user(allocator),
      domain(allocator),
      password(allocator),
      target_fqdn(allocator),
      target_netbios(allocator),
      tsv_url(allocator),
      guid(allocator),
      target_certificate(allocator),
      target_addresses(allocator) {}

void Redirection::clear() {
  session_id = flags = 0;
  target_address.clear();
  load_balance_info.clear();
  user.clear();
  domain.clear();
  password.writable_view().fill(0);
  password.clear();
  target_fqdn.clear();
  target_netbios.clear();
  tsv_url.clear();
  guid.clear();
  target_certificate.clear();
  target_addresses.clear();
}

bool Redirection::assign(const Redirection& other) {
  if (this == &other) return true;
  clear();
  session_id = other.session_id;
  flags = other.flags;
  bool ok = copy_string(&target_address, other.target_address) && copy_bytes(&load_balance_info, other.load_balance_info) && copy_string(&user, other.user) &&
            copy_string(&domain, other.domain) && copy_bytes(&password, other.password) && copy_string(&target_fqdn, other.target_fqdn) &&
            copy_string(&target_netbios, other.target_netbios) && copy_string(&tsv_url, other.tsv_url) && copy_bytes(&guid, other.guid) &&
            copy_bytes(&target_certificate, other.target_certificate);
  for (const String& a : other.target_addresses.view()) {
    String copy(load_balance_info.allocator());
    ok = ok && copy.assign(a.view()) && target_addresses.push_back(util::move(copy));
  }
  return ok;
}

bool parse_target_certificate(ConstByteView unicode_base64, ByteBuffer* out) {
  out->clear();
  // The base64 text as ASCII (it is UTF-16; anything else is not base64), without a terminating zero.
  if (unicode_base64.size() % 2 != 0) [[unlikely]] return false;
  ByteBuffer text(out->allocator());
  for (uint64_t i = 0; i + 1 < unicode_base64.size(); i += 2) {
    const uint32_t unit = unicode_base64[i] | (uint32_t{unicode_base64[i + 1]} << 8);
    if (unit == 0) break;
    if (unit >= 0x80) [[unlikely]] return false;
    if (!text.put8(static_cast<uint8_t>(unit))) [[unlikely]] return false;
  }
  ByteBuffer container(out->allocator());
  if (!container.put_zeros(text.size() / 4 * 3 + 3)) [[unlikely]] return false;
  const int64_t n = crypto::base64_decode(as_chars(text.view()), text.size(), container.writable_view().data(), container.size());
  if (n < 0) [[unlikely]] return false;
  container.truncate(static_cast<uint64_t>(n));
  // CERTIFICATE_META_ELEMENTs: type, encoding, size, the element.
  ByteReader r(container.view());
  while (r.remaining() > 0) {
    const uint32_t type = r.le32(), encoding = r.le32();
    const ConstByteView element = r.take(r.le32());
    if (!r.ok()) [[unlikely]] return false;
    if (type == kElementTypeCertificate && encoding == kEncodingAsn1Der && out->size() == 0) {
      if (!out->append(element)) [[unlikely]] return false;
    }
  }
  return true;
}

RedirectionParse parse_redirection_packet(ConstByteView packet, Redirection* out) {
  out->clear();
  ByteReader r(packet);
  const uint16_t flags = r.le16();
  const uint16_t length = r.le16();
  out->session_id = r.le32();
  out->flags = r.le32();
  if (!r.ok() || flags != kSecRedirectionPacket || length < 12) [[unlikely]] return RedirectionParse::Malformed;
  const uint32_t f = out->flags;
  RedirectionParse status = RedirectionParse::Ok;
  auto string_field = [&](uint32_t flag, String* field) {
    if (status == RedirectionParse::Ok && (f & flag)) status = read_string(r, field);
  };
  auto bytes_field = [&](uint32_t flag, ByteBuffer* field) {
    if (status == RedirectionParse::Ok && (f & flag)) status = read_bytes(r, field);
  };
  // In the order 2.2.13.1 gives them.
  string_field(kLbTargetNetAddress, &out->target_address);
  bytes_field(kLbLoadBalanceInfo, &out->load_balance_info);
  string_field(kLbUserName, &out->user);
  string_field(kLbDomain, &out->domain);
  bytes_field(kLbPassword, &out->password);
  string_field(kLbTargetFqdn, &out->target_fqdn);
  string_field(kLbTargetNetbiosName, &out->target_netbios);
  string_field(kLbClientTsvUrl, &out->tsv_url);
  bytes_field(kLbRedirectionGuid, &out->guid);
  if (status == RedirectionParse::Ok && (f & kLbTargetCertificate)) {
    ConstByteView text;
    if (!read_blob(r, &text)) [[unlikely]] return RedirectionParse::Malformed;
    if (!parse_target_certificate(text, &out->target_certificate)) [[unlikely]] return RedirectionParse::Malformed;
  }
  if (status == RedirectionParse::Ok && (f & kLbTargetNetAddresses)) {
    // TARGET_NET_ADDRESSES: the count, then each address counted.
    ConstByteView block;
    if (!read_blob(r, &block)) [[unlikely]] return RedirectionParse::Malformed;
    ByteReader a(block);
    const uint32_t count = a.le32();
    if (!a.ok() || count == 0 || count > kMaxAddresses) [[unlikely]] return RedirectionParse::Malformed;
    for (uint32_t i = 0; i < count && status == RedirectionParse::Ok; ++i) {
      String address(out->load_balance_info.allocator());
      status = read_string(a, &address);
      if (status == RedirectionParse::Ok && !out->target_addresses.push_back(util::move(address))) [[unlikely]] status = RedirectionParse::OutOfMemory;
    }
  }
  if (status != RedirectionParse::Ok) return status;
  // (The password is kept as it came: UTF-16 with its terminating zero, or a cookie only the target can read, encrypted for it or not.)
  if ((f & kLbPassword) && out->password.size() < 2) [[unlikely]] return RedirectionParse::Malformed;
  return RedirectionParse::Ok;   // (an 8-byte Pad may follow: it is ignored)
}

// --- RDSTLS ------------------------------------------------------------------------------------------------------------------------------

bool rdstls_parse_capabilities(ConstByteView pdu) {
  ByteReader r(pdu);
  const uint16_t version = r.le16(), type = r.le16(), data = r.le16(), supported = r.le16();
  return r.ok() && r.at_end() && version == kRdstlsVersion1 && type == kRdstlsTypeCapabilities && data == kRdstlsDataCapabilities && (supported & kRdstlsVersion1);
}

bool rdstls_write_password_request(const Redirection& redirection, StringView user, StringView domain, ByteBuffer* out) {
  if (redirection.guid.size() > 0xFFFF || redirection.password.size() > 0xFFFF) [[unlikely]] return false;
  return out->put16(kRdstlsVersion1) && out->put16(kRdstlsTypeAuthRequest) && out->put16(kRdstlsDataPassword) &&
         out->put16(static_cast<uint32_t>(redirection.guid.size())) && out->append(redirection.guid.view()) && put_unicode(out, user) && put_unicode(out, domain) &&
         out->put16(static_cast<uint32_t>(redirection.password.size())) && out->append(redirection.password.view());
}

bool rdstls_parse_response(ConstByteView pdu, uint32_t* result) {
  ByteReader r(pdu);
  const uint16_t version = r.le16(), type = r.le16(), data = r.le16();
  *result = r.le32();
  return r.ok() && r.at_end() && version == kRdstlsVersion1 && type == kRdstlsTypeAuthResponse && data == kRdstlsDataResultCode;
}

}  // namespace network::remote::rdp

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

#include "Network/Vpn/Ipsec/Ikev2Eap.hpp"

#include "Crypto/Crypto.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::eap {

namespace {
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
}  // namespace

AvpStatus next_avp(ByteReader& in, Avp* out) {
  if (in.at_end()) return AvpStatus::End;
  const uint32_t code = in.be32();
  const uint8_t flags = in.u8();
  const uint32_t length_high = in.u8();
  const uint32_t length = length_high << 16 | in.be16();
  const uint32_t header = (flags & kAvpVendor) ? 12 : 8;
  if (!in.ok() || length < header) [[unlikely]] return AvpStatus::Malformed;
  const uint32_t vendor = (flags & kAvpVendor) ? in.be32() : 0;
  const ConstByteView data = in.take(length - header);
  // (RFC 5281 10.2: each AVP is padded to four bytes; the last one's padding may be left out, as some servers do.)
  const uint32_t pad = (4 - (length & 3)) & 3;
  if (!in.ok()) [[unlikely]] return AvpStatus::Malformed;
  if (pad <= in.remaining()) (void)in.skip(pad);
  else if (!in.at_end()) [[unlikely]] return AvpStatus::Malformed;
  out->code = code;
  out->vendor = vendor;
  out->flags = flags;
  out->data = data;
  return AvpStatus::Ok;
}

bool put_avp(ByteBuffer& out, uint32_t code, uint32_t vendor, bool mandatory, ConstByteView data) {
  const uint32_t header = vendor ? 12 : 8;
  if (data.size() > 0xFFFFFF - header) [[unlikely]] return false;
  const uint32_t length = static_cast<uint32_t>(header + data.size());
  const uint8_t flags = static_cast<uint8_t>((vendor ? kAvpVendor : 0) | (mandatory ? kAvpMandatory : 0));
  const uint8_t head[8] = {static_cast<uint8_t>(code >> 24), static_cast<uint8_t>(code >> 16), static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code),
                           flags, static_cast<uint8_t>(length >> 16), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length)};
  const uint8_t vendor_id[4] = {static_cast<uint8_t>(vendor >> 24), static_cast<uint8_t>(vendor >> 16), static_cast<uint8_t>(vendor >> 8), static_cast<uint8_t>(vendor)};
  return out.append(ConstByteView(head)) && (!vendor || out.append(ConstByteView(vendor_id))) && out.append(data) && out.put_zeros((4 - (length & 3)) & 3);
}

bool md5_response(uint8_t identifier, ConstByteView password, ConstByteView challenge, uint8_t (&out)[16]) {
  if (password.size() > 1024 || challenge.size() > 255) [[unlikely]] return false;
  uint8_t data[1 + 1024 + 255];
  ByteWriter w{ByteView(data)};
  w.u8(identifier);
  w.bytes(password);
  w.bytes(challenge);
  crypto::hash(crypto::HashKind::Md5, w.written(), out);
  wipe(ByteView(data));
  return true;
}

}  // namespace network::vpn::eap

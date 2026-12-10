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

namespace network::vpn::ipsec::eap {

namespace {
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
constexpr char kIpmkLabel[] = "Inner Methods Compound Keys";
constexpr char kCskLabel[] = "Session Key Generating Function";
}  // namespace

bool parse_peap_tlvs(ConstByteView tlvs, PeapTlvs* out) {
  *out = PeapTlvs();
  ByteReader in(tlvs);
  while (!in.at_end()) {
    const uint16_t head = in.be16(), length = in.be16();
    const ConstByteView value = in.take(length);
    if (!in.ok()) [[unlikely]] return false;
    const uint16_t type = head & kTlvTypeMask;
    if (type == kTlvResult) {
      if (length != 2 || out->result) [[unlikely]] return false;
      out->result = static_cast<uint16_t>(value[0] << 8 | value[1]);
      if (out->result == 0) [[unlikely]] return false;
    } else if (type == kTlvCryptobinding) {
      if (length != kCryptobindingBytes - 4 || out->have_binding) [[unlikely]] return false;
      out->have_binding = true;
      ByteView(out->binding).first(4).copy_from(tlvs.subview(in.position() - length - 4, 4));
      ByteView(out->binding).subview(4).copy_from(value);
    } else if ((head & kTlvMandatory) && !out->unknown_mandatory) {
      out->unknown_mandatory = type ? type : kTlvTypeMask;
    }
  }
  return true;
}

bool peap_prf_plus(ConstByteView key, ConstByteView seed, ByteView out) {
  if (seed.size() > 128 || out.size() > 255 * 20) [[unlikely]] return false;
  uint8_t buffer[20 + 128 + 3];
  uint8_t t[20];
  uint64_t done = 0;
  for (uint32_t n = 1; done < out.size(); ++n) {
    ByteWriter w{ByteView(buffer)};
    if (n > 1) w.bytes(ConstByteView(t));
    w.bytes(seed);
    w.u8(static_cast<uint8_t>(n));
    w.u8(0);
    w.u8(0);
    crypto::hmac(crypto::HashKind::Sha1, key, w.written(), t);
    const uint64_t take = out.size() - done < 20 ? out.size() - done : 20;
    out.subview(done, take).copy_from(ConstByteView(t).first(take));
    done += take;
  }
  wipe(ByteView(t));
  wipe(ByteView(buffer));
  return true;
}

bool peap_compound_keys(ConstByteView tunnel_key, ConstByteView inner_key, uint8_t (&ipmk)[kIpmkBytes], uint8_t (&cmk)[kCmkBytes]) {
  if (tunnel_key.size() < 40) [[unlikely]] return false;
  uint8_t seed[sizeof kIpmkLabel - 1 + kInnerKeyBytes] = {};
  ByteView(seed).first(sizeof kIpmkLabel - 1).copy_from(StringView(kIpmkLabel).bytes());
  // ([MS-PEAP] 3.1.5.5.2.2: more than 32 bytes are cut; fewer are padded with zeros.)
  const uint64_t isk = inner_key.size() < kInnerKeyBytes ? inner_key.size() : kInnerKeyBytes;
  ByteView(seed).subview(sizeof kIpmkLabel - 1, isk).copy_from(inner_key.first(isk));
  uint8_t keys[60];
  const bool ok = peap_prf_plus(tunnel_key.first(40), ConstByteView(seed), ByteView(keys));
  ByteView(ipmk).copy_from(ConstByteView(keys).first(kIpmkBytes));
  ByteView(cmk).copy_from(ConstByteView(keys).subview(kIpmkBytes, kCmkBytes));
  wipe(ByteView(keys));
  wipe(ByteView(seed));
  return ok;
}

void peap_compound_mac(const uint8_t (&cmk)[kCmkBytes], const uint8_t (&binding)[kCryptobindingBytes], uint8_t (&mac)[20]) {
  uint8_t data[kCryptobindingBytes + 1];
  ByteView(data).first(kCryptobindingBytes).copy_from(ConstByteView(binding));
  ByteView(data).subview(kCryptobindingBytes - 20, 20).fill(0);
  data[kCryptobindingBytes] = kTypePeap;
  crypto::hmac(crypto::HashKind::Sha1, ConstByteView(cmk), ConstByteView(data), mac);
}

bool peap_compound_session_key(const uint8_t (&ipmk)[kIpmkBytes], uint8_t (&csk)[kCskBytes]) {
  // (The label with its terminating zero byte is the seed.)
  return peap_prf_plus(ConstByteView(ipmk), StringView(kCskLabel, sizeof kCskLabel).bytes(), ByteView(csk));
}

void peap_make_binding(uint8_t subtype, const uint8_t (&nonce)[32], const uint8_t (&cmk)[kCmkBytes], uint8_t (&out)[kCryptobindingBytes]) {
  ByteWriter w{ByteView(out)};
  w.be16(kTlvCryptobinding);
  w.be16(kCryptobindingBytes - 4);
  w.u8(0);   // reserved
  w.u8(0);   // version
  w.u8(0);   // received version
  w.u8(subtype);
  w.bytes(ConstByteView(nonce));
  w.zeros(20);
  uint8_t mac[20];
  peap_compound_mac(cmk, out, mac);
  ByteView(out).subview(kCryptobindingBytes - 20).copy_from(ConstByteView(mac));
}

bool peap_check_binding(const uint8_t (&binding)[kCryptobindingBytes], uint8_t subtype, const uint8_t (&cmk)[kCmkBytes]) {
  if (binding[5] != 0 || binding[7] != subtype) [[unlikely]] return false;   // ([MS-PEAP] 2.2.8.1.1: version 0; the received version is not checked)
  uint8_t mac[20];
  peap_compound_mac(cmk, binding, mac);
  return crypto::equal_constant_time(mac, binding + kCryptobindingBytes - 20, 20);
}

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

}  // namespace network::vpn::ipsec::eap

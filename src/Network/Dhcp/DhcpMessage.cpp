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

#include "Network/Dhcp/DhcpMessage.hpp"

namespace network::dhcp {

bool write_request_header(ByteWriter& out, const RequestHeader& header) {
  if (header.chaddr.size() > 16 || out.space() < kFixedSize) [[unlikely]] return false;
  out.u8(kBootRequest);
  out.u8(header.htype);
  out.u8(static_cast<uint8_t>(header.chaddr.size()));
  out.u8(0);  // hops
  out.be32(header.xid);
  out.be16(header.seconds);
  out.be16(header.flags);
  header.ciaddr.write(out);
  out.zeros(12);  // yiaddr, siaddr, giaddr
  out.bytes(header.chaddr);
  out.zeros(16 - header.chaddr.size() + kSnameSize + kFileSize);
  out.be32(kMagicCookie);
  return out.ok();
}

void write_option(ByteWriter& out, uint8_t code, ConstByteView value) {
  // RFC 3396 2: a value too long for one option goes in several of the same code, one after another.
  do {
    const uint64_t piece = value.size() > 255 ? 255 : value.size();
    out.u8(code);
    out.u8(static_cast<uint8_t>(piece));
    out.bytes(value.first(piece));
    value = value.subview(piece);
  } while (!value.empty());
}

void finish_message(ByteWriter& out) {
  out.u8(kOptionEnd);
  if (out.position() < kMinimumMessage) out.zeros(kMinimumMessage - out.position());
}

bool ReplyHeader::chaddr_is(ConstByteView hardware) const {
  if (hlen > 16 || hardware.size() != hlen) return false;
  return ConstByteView(chaddr).first(hlen).equals(hardware);
}

bool read_reply_header(ConstByteView message, ReplyHeader* header) {
  if (message.size() < kFixedSize) [[unlikely]] return false;
  ByteReader in(message);
  ReplyHeader h;
  h.op = in.u8();
  h.htype = in.u8();
  h.hlen = in.u8();
  in.skip(1);  // hops
  h.xid = in.be32();
  in.skip(4);  // seconds, flags
  h.ciaddr = Ipv4Address::read(in);
  h.yiaddr = Ipv4Address::read(in);
  h.siaddr = Ipv4Address::read(in);
  h.giaddr = Ipv4Address::read(in);
  in.read_into(ByteView(h.chaddr));
  in.skip(kSnameSize + kFileSize);
  const uint32_t cookie = in.be32();
  if (!in.ok() || cookie != kMagicCookie) [[unlikely]] return false;
  *header = h;
  return true;
}

bool gather_option(ConstByteView message, uint8_t code, ByteView out, uint32_t* length, bool* present, uint32_t* last_order) {
  uint32_t used = 0;
  bool found = false, room = true;
  uint32_t last = 0;
  const bool well_formed = for_each_option(message, [&](const OptionRef& option) {
    if (option.code != code) return true;
    found = true;
    last = option.order;
    if (option.value.size() > out.size() - used) [[unlikely]] {
      room = false;
      return false;
    }
    (void)out.subview(used, option.value.size()).copy_from(option.value);
    used += static_cast<uint32_t>(option.value.size());
    return true;
  });
  *length = used;
  *present = found;
  *last_order = last;
  return well_formed && room;
}

bool parse_classless_routes(ConstByteView value, ArrayView<StaticRoute> out, uint32_t* count, uint32_t* dropped) {
  *count = 0;
  *dropped = 0;
  if (value.empty()) [[unlikely]] return false;
  uint32_t kept = 0, over = 0;
  ByteReader in(value);
  while (!in.at_end()) {
    const uint8_t width = in.u8();
    if (width > 32) [[unlikely]] return false;
    const uint32_t significant = (uint32_t{width} + 7) / 8;
    uint8_t network[4] = {};
    const ConstByteView octets = in.take(significant);
    const Ipv4Address router = Ipv4Address::read(in);
    if (!in.ok()) [[unlikely]] return false;   // a descriptor or its router cut short
    (void)ByteView(network).first(significant).copy_from(octets);
    StaticRoute route;
    route.destination.address = IpAddress(Ipv4Address::make(network[0], network[1], network[2], network[3]));
    route.destination.length = width;
    route.destination.normalize();
    route.router = router;
    if (kept < out.size()) out[kept++] = route;
    else ++over;
  }
  *count = kept;
  *dropped = over;
  return true;
}

bool write_classless_routes(ArrayView<const StaticRoute> routes, ByteWriter& out) {
  for (const StaticRoute& route : routes) {
    if (route.destination.address.v6 || route.destination.length > 32) [[unlikely]] return false;
    const uint32_t significant = (uint32_t{route.destination.length} + 7) / 8;
    out.u8(route.destination.length);
    out.bytes(ConstByteView(route.destination.address.ipv4.octets).first(significant));
    route.router.write(out);
  }
  return out.ok();
}

bool parse_static_routes(ConstByteView value, ArrayView<StaticRoute> out, uint32_t* count, uint32_t* dropped) {
  *count = 0;
  *dropped = 0;
  if (value.empty() || value.size() % 8 != 0) [[unlikely]] return false;
  uint32_t kept = 0, over = 0;
  ByteReader in(value);
  while (!in.at_end()) {
    const Ipv4Address destination = Ipv4Address::read(in);
    const Ipv4Address router = Ipv4Address::read(in);
    // The class of the destination gives the mask (RFC 2132 5.8, RFC 791): A 0xxx /8, B 10xx /16, C 110x /24; D and E are not networks.
    const uint8_t first = destination.octets[0];
    const uint8_t length = first < 128 ? 8 : first < 192 ? 16 : first < 224 ? 24 : 0;
    if (destination.is_unspecified() || length == 0) {
      ++over;
      continue;
    }
    const uint32_t mask = ~(0xFFFFFFFFu >> length);
    StaticRoute route;
    route.destination.address = IpAddress(destination);
    route.destination.length = (destination.value() & ~mask) != 0 ? 32 : length;   // (host bits set: a route to that host)
    route.router = router;
    if (kept < out.size()) out[kept++] = route;
    else ++over;
  }
  *count = kept;
  *dropped = over;
  return in.ok();
}

namespace {
// A byte a name's label may hold in the dotted text form: printable, not a dot (which would change the name), not a space.
bool label_byte(uint8_t c) { return c > 0x20 && c < 0x7F && c != '.'; }
}  // namespace

bool parse_domain_search(ConstByteView value, ArrayView<char> out, uint32_t* used) {
  *used = 0;
  if (value.empty()) [[unlikely]] return false;
  uint32_t written = 0;
  uint64_t at = 0;
  while (at < value.size()) {
    // One name, starting at `at`; it ends at its terminating zero or at its first pointer, and the next name follows that.
    char name[256];
    uint32_t name_length = 0, wire_length = 0;
    uint64_t cursor = at;
    uint64_t next_name = 0;        // where the following name starts (set when this one's own bytes end)
    bool jumped = false;
    uint64_t limit = value.size(); // a pointer must go before the last place one was followed from (RFC 1035 4.1.4: to earlier data)
    for (;;) {
      uint8_t length = 0;
      if (!value.try_get(cursor, &length)) [[unlikely]] return false;
      if ((length & 0xC0) == 0xC0) {
        uint8_t low = 0;
        if (!value.try_get(cursor + 1, &low)) [[unlikely]] return false;
        const uint64_t target = (uint64_t{length & 0x3Fu} << 8) | low;
        // (strictly backwards from the pointer and from every earlier jump: the walk ends)
        if (target >= cursor || target >= limit) [[unlikely]] return false;
        if (!jumped) next_name = cursor + 2;
        jumped = true;
        limit = target;
        cursor = target;
        continue;
      }
      if ((length & 0xC0) != 0) [[unlikely]] return false;   // 0x40 and 0x80: reserved label types
      if (length == 0) {
        if (!jumped) next_name = cursor + 1;
        break;
      }
      ConstByteView label;
      if (!value.try_subview(cursor + 1, length, &label)) [[unlikely]] return false;
      wire_length += 1u + length;
      if (wire_length + 1 > 255) [[unlikely]] return false;   // RFC 1035 2.3.4: 255 bytes at most, the root's zero included
      if (name_length) name[name_length++] = '.';
      for (uint8_t c : label) {
        if (!label_byte(c)) [[unlikely]] return false;
        name[name_length++] = static_cast<char>(c);
      }
      cursor += 1u + length;
    }
    at = next_name;
    if (name_length == 0) continue;   // (the root alone names nothing to search)
    if (name_length + 1u > out.size() - written) [[unlikely]] return false;
    for (uint32_t i = 0; i < name_length; ++i) out[written + i] = name[i];
    out[written + name_length] = 0;
    written += name_length + 1;
  }
  *used = written;
  return true;
}

bool write_domain_search(ArrayView<const StringView> names, ByteWriter& out) {
  for (const StringView& name : names) {
    uint64_t start = 0;
    for (uint64_t i = 0; i <= name.size(); ++i) {
      if (i < name.size() && name[i] != '.') continue;
      const uint64_t length = i - start;
      if (length == 0 || length > 63) [[unlikely]] return false;
      out.u8(static_cast<uint8_t>(length));
      out.bytes(name.bytes().subview(start, length));
      start = i + 1;
    }
    out.u8(0);
  }
  return out.ok();
}

bool parse_domain_name(ConstByteView value, StringView* name) {
  uint64_t length = value.size();
  while (length > 0 && value[length - 1] == 0) --length;
  if (length == 0 || length > 255) [[unlikely]] return false;
  for (uint64_t i = 0; i < length; ++i)
    if (value[i] <= 0x20 || value[i] >= 0x7F) [[unlikely]] return false;
  *name = StringView(value.first(length));
  return true;
}

}  // namespace network::dhcp

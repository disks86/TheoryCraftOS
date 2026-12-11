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

#include "Network/Vpn/DhcpInform.hpp"
#include "Network/Checksum.hpp"
#include "Network/Vpn/IpPacket.hpp"

namespace network::vpn {

using namespace dhcp;

namespace {
constexpr uint8_t kProtocolUdp = 17;
constexpr uint8_t kTimeToLive = 128;   // (Windows' default TTL)
constexpr uint32_t kIpHeader = 20, kUdpHeader = 8;
// The parameters asked for, in Windows' order (see the header), then those Windows Vista and later add and this client applies.
constexpr uint8_t kWanted[] = {kOptionDns,        kOptionNetbiosNameServer, kOptionVendorSpecific,   kOptionSubnetMask, kOptionMsClasslessRoutes,
                               kOptionDomainName, kOptionClasslessRoutes,   kOptionStaticRoutes,     kOptionDomainSearch};
// The largest option value gathered (RFC 3396 pieces put together): more than a tunnel's packet holds.
constexpr uint32_t kMaxGathered = 1536;

void copy_name(StringView name, char (&out)[DhcpInformResult::kMaxDomainBytes]) {
  const uint64_t n = name.size() < sizeof out - 1 ? name.size() : sizeof out - 1;
  for (uint64_t i = 0; i < n; ++i) out[i] = name[i];
  out[n] = 0;
}
}  // namespace

void DhcpInformClient::start(Ipv4Address address, StringView host_name, crypto::IRandom& random, uint64_t now_ms) {
  host_name_bytes_ = 0;
  for (char c : host_name)
    if (host_name_bytes_ < kMaxHostName) host_name_[host_name_bytes_++] = c;
  uint8_t seed[4 + kTransmissions] = {};
  if (!random.fill(ByteView(seed))) [[unlikely]] {
    // (no randomness: still a transaction ID that differs between connections)
    seed[0] = static_cast<uint8_t>(now_ms >> 24);
    seed[1] = static_cast<uint8_t>(now_ms >> 16);
    seed[2] = static_cast<uint8_t>(now_ms >> 8);
    seed[3] = static_cast<uint8_t>(now_ms ^ address.octets[3]);
  }
  ByteReader in{ConstByteView(seed)};
  xid_ = in.be32();
  (void)in.read_into(ByteView(jitter_));
  address_ = address;
  sent_ = 0;
  started_ms_ = due_ms_ = now_ms;
  rejected_ = "";
  result_ = DhcpInformResult{};
  state_ = State::Waiting;
}

void DhcpInformClient::stop() {
  state_ = State::Idle;
  sent_ = 0;
  rejected_ = "";
}

uint64_t DhcpInformClient::delay_after(uint32_t transmission) const {
  // RFC 2131 4.1: 4 s before the first retransmission, doubling up to 64 s, each "randomized by the value of a uniform random number
  // chosen from the range -1 to +1" second.
  const uint32_t index = transmission > 0 ? transmission - 1 : 0;
  const uint64_t base = uint64_t{kFirstDelayMs} << (index < kTransmissions - 1 ? index : kTransmissions - 1);
  const uint32_t spread = (uint32_t{jitter_[index < kTransmissions ? index : kTransmissions - 1]} * (2 * kJitterMs)) / 255;   // 0 to 2000
  return base - kJitterMs + spread;
}

uint32_t DhcpInformClient::build_inform(uint32_t xid, Ipv4Address address, uint16_t seconds, StringView host_name, ByteView out) {
  ByteWriter w{out};
  RequestHeader header;
  header.xid = xid;
  header.seconds = seconds;
  header.flags = 0;
  header.ciaddr = address;
  header.htype = kHardwareType;
  header.chaddr = ConstByteView(kHardwareAddress);
  if (!write_request_header(w, header)) [[unlikely]] return 0;
  const uint8_t type[] = {kInform};
  write_option(w, kOptionMessageType, ConstByteView(type));
  uint8_t client_id[1 + sizeof kHardwareAddress] = {kHardwareType};
  (void)ByteView(client_id).subview(1).copy_from(ConstByteView(kHardwareAddress));
  write_option(w, kOptionClientId, ConstByteView(client_id));
  if (!host_name.empty()) write_option(w, kOptionHostName, host_name.first(host_name.size() < 255 ? host_name.size() : 255).bytes());
  write_option(w, kOptionVendorClass, StringView(kVendorClass).bytes());
  write_option(w, kOptionParameterRequest, ConstByteView(kWanted));
  finish_message(w);
  return w.ok() ? static_cast<uint32_t>(w.position()) : 0;
}

uint32_t DhcpInformClient::poll(uint64_t now_ms, ByteView out) {
  if (state_ != State::Waiting || now_ms < due_ms_) return 0;
  if (sent_ >= kTransmissions) {
    state_ = State::NoAnswer;
    return 0;
  }
  if (out.size() < kIpHeader + kUdpHeader) [[unlikely]] return 0;
  const uint64_t elapsed = (now_ms - started_ms_) / 1000;
  const uint16_t seconds = static_cast<uint16_t>(elapsed > 0xFFFF ? 0xFFFF : elapsed);
  const uint32_t length = build_inform(xid_, address_, seconds, StringView(host_name_, host_name_bytes_), out.subview(kIpHeader + kUdpHeader));
  if (length == 0) [[unlikely]] return 0;
  const uint32_t udp_length = kUdpHeader + length, total = kIpHeader + udp_length;

  // The UDP header, its checksum over the pseudo header (RFC 768), from port 68 to port 67.
  ByteView udp = out.subview(kIpHeader, udp_length);
  ByteWriter u{udp};
  u.be16(kClientPort);
  u.be16(kServerPort);
  u.be16(static_cast<uint16_t>(udp_length));
  u.be16(0);
  uint16_t sum = checksum_finish(checksum_add(pseudo_header_sum(address_, kBroadcastAddress, kProtocolUdp, static_cast<uint16_t>(udp_length)), udp));
  if (sum == 0) sum = 0xFFFF;
  udp[6] = static_cast<uint8_t>(sum >> 8);
  udp[7] = static_cast<uint8_t>(sum);

  // The IPv4 header: from the tunnel address to the limited broadcast address.
  ByteWriter ip{out.first(kIpHeader)};
  ip.u8(0x45);
  ip.u8(0);
  ip.be16(static_cast<uint16_t>(total));
  ip.be16(++ip_id_);
  ip.be16(0);
  ip.u8(kTimeToLive);
  ip.u8(kProtocolUdp);
  ip.be16(0);
  address_.write(ip);
  kBroadcastAddress.write(ip);
  const uint16_t header_sum = checksum_finish(checksum_add(0, out.first(kIpHeader)));
  out[10] = static_cast<uint8_t>(header_sum >> 8);
  out[11] = static_cast<uint8_t>(header_sum);

  ++sent_;
  due_ms_ = now_ms + delay_after(sent_);
  return total;
}

bool DhcpInformClient::take(ConstByteView ip_packet) {
  if (state_ == State::Idle) return false;
  PacketInfo info;
  if (!parse_packet(ip_packet, &info) || info.v6 || info.protocol != kProtocolUdp || info.fragment) return false;
  if (info.destination.ipv4 != address_ && !info.destination.ipv4.is_limited_broadcast()) return false;
  ConstByteView udp;
  if (!ip_packet.try_subview(info.header_bytes, info.total_bytes - info.header_bytes, &udp) || udp.size() < kUdpHeader) return false;
  ByteReader u{udp};
  const uint16_t source_port = u.be16(), destination_port = u.be16(), udp_length = u.be16(), checksum = u.be16();
  if (source_port != kServerPort || destination_port != kClientPort) return false;
  if (udp_length < kUdpHeader || udp_length > udp.size()) [[unlikely]] return false;
  const ConstByteView datagram = udp.first(udp_length);
  const ConstByteView message = datagram.subview(kUdpHeader);
  ReplyHeader header;
  if (!read_reply_header(message, &header) || header.op != kBootReply || header.xid != xid_) return false;
  // From here on the packet is this transaction's: it does not go to the network stack.
  if (checksum != 0 && checksum_finish(checksum_add(pseudo_header_sum(info.source.ipv4, info.destination.ipv4, kProtocolUdp, udp_length), datagram)) != 0)
      [[unlikely]] {
    rejected_ = "its UDP checksum is wrong";
    return true;
  }
  if (state_ != State::Waiting) return true;   // (a second answer, or one after giving up: the first answer stands)
  const char* why = "";
  if (!read_ack(message, xid_, &result_, &why)) {
    rejected_ = why;
    result_ = DhcpInformResult{};
    return true;
  }
  if (result_.server.is_unspecified()) result_.server = info.source.ipv4;
  rejected_ = "";
  state_ = State::Answered;
  return true;
}

bool DhcpInformClient::read_ack(ConstByteView message, uint32_t xid, DhcpInformResult* result, const char** why) {
  *result = DhcpInformResult{};
  ReplyHeader header;
  if (!read_reply_header(message, &header) || header.op != kBootReply || header.xid != xid) [[unlikely]] {
    *why = "it is not a reply to this DHCPINFORM";
    return false;
  }
  if (!header.chaddr_is(ConstByteView(kHardwareAddress))) [[unlikely]] {
    *why = "it is for another hardware address";
    return false;
  }
  uint8_t type = 0;
  Ipv4Address server = kAnyAddress;
  if (!for_each_option(message, [&](const OptionRef& option) {
        if (option.code == kOptionMessageType && option.value.size() == 1) type = option.value[0];
        if (option.code == kOptionServerId && option.value.size() == 4) {
          ByteReader in{option.value};
          server = Ipv4Address::read(in);
        }
        return true;
      })) [[unlikely]] {
    *why = "its options are malformed";
    return false;
  }
  if (type != kAck) [[unlikely]] {
    *why = "it is not a DHCPACK";
    return false;
  }
  result->server = server;

  uint8_t value[kMaxGathered];
  uint32_t length = 0, order = 0;
  bool present = false;

  // Classless routes: 121 and 249 both checked first ([MS-DHCPE] 3.1.5.2: an invalid one discards the message), the later one used.
  bool have_121 = false, have_249 = false;
  uint32_t order_121 = 0, order_249 = 0;
  dhcp::StaticRoute routes_249[DhcpInformResult::kMaxRoutes];
  uint32_t count_249 = 0, dropped_249 = 0;
  if (!gather_option(message, kOptionMsClasslessRoutes, ByteView(value), &length, &present, &order)) [[unlikely]] {
    *why = "option 249 is too long";
    return false;
  }
  if (present) {
    have_249 = true;
    order_249 = order;
    if (!parse_classless_routes(ConstByteView(value).first(length), ArrayView<dhcp::StaticRoute>(routes_249), &count_249, &dropped_249)) [[unlikely]] {
      *why = "its classless static routes (option 249) are invalid";
      return false;
    }
  }
  if (!gather_option(message, kOptionClasslessRoutes, ByteView(value), &length, &present, &order)) [[unlikely]] {
    *why = "option 121 is too long";
    return false;
  }
  uint32_t count = 0, dropped = 0;
  if (present) {
    have_121 = true;
    order_121 = order;
    if (!parse_classless_routes(ConstByteView(value).first(length), ArrayView<dhcp::StaticRoute>(result->routes), &count, &dropped)) [[unlikely]] {
      *why = "its classless static routes (option 121) are invalid";
      return false;
    }
  }
  if (have_249 && (!have_121 || order_249 > order_121)) {
    for (uint32_t i = 0; i < count_249; ++i) result->routes[i] = routes_249[i];
    result->route_count = count_249;
    result->routes_dropped = dropped_249;
    result->route_source = DhcpInformResult::RouteSource::Classless249;
  } else if (have_121) {
    result->route_count = count;
    result->routes_dropped = dropped;
    result->route_source = DhcpInformResult::RouteSource::Classless121;
  } else if (gather_option(message, kOptionStaticRoutes, ByteView(value), &length, &present, &order) && present &&
             parse_static_routes(ConstByteView(value).first(length), ArrayView<dhcp::StaticRoute>(result->routes), &count, &dropped)) {
    // (RFC 3442: only without classless routes; a malformed option 33 is left out, the rest of the message used)
    result->route_count = count;
    result->routes_dropped = dropped;
    result->route_source = DhcpInformResult::RouteSource::Classful33;
  }

  // DNS servers (option 6): a whole number of addresses; one that is not is left out.
  if (gather_option(message, kOptionDns, ByteView(value), &length, &present, &order) && present && length >= 4 && length % 4 == 0) {
    ByteReader in{ConstByteView(value).first(length)};
    while (!in.at_end()) {
      const Ipv4Address a = Ipv4Address::read(in);
      bool there = a.is_unspecified() || a.is_limited_broadcast();
      for (uint32_t i = 0; i < result->dns_count; ++i) there |= result->dns[i] == a;
      if (!there && result->dns_count < DhcpInformResult::kMaxDns) result->dns[result->dns_count++] = a;
    }
  }
  // The connection's DNS suffix (option 15).
  StringView name;
  if (gather_option(message, kOptionDomainName, ByteView(value), &length, &present, &order) && present &&
      parse_domain_name(ConstByteView(value).first(length), &name))
    copy_name(name, result->domain);
  // The domain search list (option 119); a malformed one is left out (RFC 3397 4).
  if (gather_option(message, kOptionDomainSearch, ByteView(value), &length, &present, &order) && present) {
    uint32_t used = 0;
    if (parse_domain_search(ConstByteView(value).first(length), ArrayView<char>(result->search, sizeof result->search), &used)) result->search_bytes = used;
    else result->search_bytes = 0;
  }
  return true;
}

}  // namespace network::vpn

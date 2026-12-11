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

#include "Network/Dhcp/DhcpClient.hpp"
#include "Network/Dhcp/DhcpMessage.hpp"

namespace network {

const char* dhcp_state_name(DhcpState state) {
  switch (state) {
    case DhcpState::Stopped:    return "stopped";
    case DhcpState::Selecting:  return "selecting";
    case DhcpState::Requesting: return "requesting";
    case DhcpState::Bound:      return "bound";
    case DhcpState::Renewing:   return "renewing";
    case DhcpState::Failed:     return "failed";
  }
  return "?";
}

namespace {
using namespace dhcp;
constexpr uint32_t kMaxAttempts = 6;
constexpr uint32_t kMinimumLeaseSeconds = 60;
}  // namespace

void DhcpClient::start() {
  if (state_ != DhcpState::Stopped && state_ != DhcpState::Failed) return;
  begin_discovery();
}

void DhcpClient::stop() {
  if (state_ == DhcpState::Bound || state_ == DhcpState::Renewing) listener_.on_lease_lost();
  state_ = DhcpState::Stopped;
  lease_ = IpConfiguration{};
}

void DhcpClient::begin_discovery() {
  // A transaction ID that differs between boots and attempts.
  xid_ = static_cast<uint32_t>(ip_.now_ms() * 2654435761u) ^ (uint32_t{mac_.bytes[4]} << 8) ^ mac_.bytes[5] ^ (xid_ + 1);
  state_ = DhcpState::Selecting;
  attempts_ = 0;
  send_discover();
}

// The fixed part (dhcp::write_request_header) and the options every message of this client carries.
void DhcpClient::build(ByteWriter& out, uint8_t type, bool broadcast_reply) const {
  RequestHeader header;
  header.xid = xid_;
  // Ask the server to answer by broadcast while we cannot receive unicast to an address we do not have yet.
  header.flags = broadcast_reply ? 0x8000 : 0;
  header.htype = 1;  // Ethernet
  header.chaddr = ConstByteView(mac_.bytes);
  (void)write_request_header(out, header);   // (the 576-byte buffer always has room: out.ok() is checked before sending)
  const uint8_t message_type[] = {type};
  write_option(out, kOptionMessageType, ConstByteView(message_type));
  uint8_t client_id[7] = {1};
  (void)ByteView(client_id).subview(1).copy_from(ConstByteView(mac_.bytes));
  write_option(out, kOptionClientId, ConstByteView(client_id));
  const uint8_t wanted[] = {kOptionSubnetMask, kOptionRouter, kOptionDns, kOptionLeaseTime, kOptionRenewalTime};
  write_option(out, kOptionParameterRequest, ConstByteView(wanted));
}

void DhcpClient::send_discover() {
  uint8_t message[576];
  ByteWriter out{ByteView(message)};
  build(out, kDiscover, true);
  finish_message(out);  // (BOOTP servers expect at least 300 bytes)
  if (out.ok()) socket_->send_from(kAnyAddress, kBroadcastAddress, kServerPort, out.written(), true);
  schedule_retry();
}

void DhcpClient::send_request(bool renewing) {
  uint8_t message[576];
  ByteWriter out{ByteView(message)};
  build(out, kRequest, !renewing);
  if (renewing) {
    out.patch_bytes(12, ConstByteView(lease_.address.octets));  // ciaddr: the address we are renewing
  } else {
    out.u8(kOptionRequestedAddress); out.u8(4);
    offered_.address.write(out);
    out.u8(kOptionServerId); out.u8(4);
    server_.write(out);
  }
  finish_message(out);
  if (out.ok()) {
    if (renewing) socket_->send_from(lease_.address, server_, kServerPort, out.written(), false);
    else socket_->send_from(kAnyAddress, kBroadcastAddress, kServerPort, out.written(), true);
  }
  schedule_retry();
}

void DhcpClient::schedule_retry() {
  // 2 s, 4 s, 8 s ... while discovering/requesting; every 10 s while renewing.
  const uint32_t delay = (state_ == DhcpState::Renewing) ? 10000 : (2000u << (attempts_ < 4 ? attempts_ : 4));
  next_action_ms_ = ip_.now_ms() + delay;
}

void DhcpClient::bind(const IpConfiguration& configuration, uint32_t lease_seconds, uint32_t t1_seconds) {
  const bool changed = !(lease_.address == configuration.address && lease_.gateway == configuration.gateway &&
                         lease_.netmask == configuration.netmask && lease_.dns == configuration.dns);
  lease_ = configuration;
  lease_seconds_ = lease_seconds < kMinimumLeaseSeconds ? kMinimumLeaseSeconds : lease_seconds;
  bound_at_ms_ = ip_.now_ms();
  const uint32_t t1 = (t1_seconds && t1_seconds < lease_seconds_) ? t1_seconds : lease_seconds_ / 2;
  t1_ms_ = uint64_t{t1} * 1000;
  state_ = DhcpState::Bound;
  attempts_ = renew_attempts_ = 0;
  if (changed) listener_.on_lease(lease_);
}

void DhcpClient::handle(ConstByteView message) {
  ReplyHeader header;
  if (message.size() < kFixedSize + 4 || !read_reply_header(message, &header)) return;
  if (header.op != kBootReply || header.xid != xid_) return;
  if (!header.chaddr_is(ConstByteView(mac_.bytes))) return;  // meant for another client
  const Ipv4Address yiaddr = header.yiaddr;

  uint8_t type = 0;
  Ipv4Address mask = kAnyAddress, router = kAnyAddress, dns = kAnyAddress, server = kAnyAddress;
  uint32_t lease = 0, renewal = 0;
  // (an option that runs past the end of the packet ends the scan: what came before it is used)
  (void)for_each_option(message, [&](const OptionRef& option) {
    const uint64_t size = option.value.size();
    ByteReader field(option.value);
    switch (option.code) {
      case kOptionMessageType:  if (size >= 1) type = field.u8(); break;
      case kOptionSubnetMask:   if (size >= 4) mask = Ipv4Address::read(field); break;
      case kOptionRouter:       if (size >= 4) router = Ipv4Address::read(field); break;  // the first one
      case kOptionDns:          if (size >= 4) dns = Ipv4Address::read(field); break;
      case kOptionServerId:     if (size >= 4) server = Ipv4Address::read(field); break;
      case kOptionLeaseTime:    if (size >= 4) lease = field.be32(); break;
      case kOptionRenewalTime:  if (size >= 4) renewal = field.be32(); break;
      default: break;
    }
    return true;
  });

  if (state_ == DhcpState::Selecting && type == kOffer) {
    offered_.address = yiaddr;
    offered_.netmask = mask;
    offered_.gateway = router;
    offered_.dns = dns;
    server_ = server;
    offered_lease_seconds_ = lease;
    offered_t1_seconds_ = renewal;
    state_ = DhcpState::Requesting;
    attempts_ = 0;
    send_request(false);
  } else if ((state_ == DhcpState::Requesting || state_ == DhcpState::Renewing) && type == kAck) {
    IpConfiguration granted = (state_ == DhcpState::Renewing) ? lease_ : offered_;
    if (state_ == DhcpState::Requesting || !yiaddr.is_unspecified()) granted.address = yiaddr;
    if (!mask.is_unspecified()) granted.netmask = mask;
    if (!router.is_unspecified()) granted.gateway = router;
    if (!dns.is_unspecified()) granted.dns = dns;
    bind(granted, lease ? lease : offered_lease_seconds_, renewal ? renewal : offered_t1_seconds_);
  } else if (type == kNak && (state_ == DhcpState::Requesting || state_ == DhcpState::Renewing)) {
    if (state_ == DhcpState::Renewing) listener_.on_lease_lost();
    lease_ = IpConfiguration{};
    begin_discovery();  // the server no longer honours this address: start over
  }
}

void DhcpClient::poll() {
  if (state_ == DhcpState::Stopped) return;
  uint8_t message[576];
  uint32_t length;
  while (socket_->receive_from(ByteView(message), nullptr, nullptr, &length))
    if (length <= sizeof(message)) handle(ConstByteView(message).first(length));

  const uint64_t now = ip_.now_ms();
  switch (state_) {
    case DhcpState::Selecting:
    case DhcpState::Requesting:
      if (now < next_action_ms_) break;
      if (++attempts_ >= kMaxAttempts) {
        state_ = DhcpState::Failed;
      } else if (state_ == DhcpState::Selecting) {
        send_discover();
      } else {
        send_request(false);
      }
      break;
    case DhcpState::Bound:
      if (now - bound_at_ms_ >= t1_ms_) {
        state_ = DhcpState::Renewing;
        send_request(true);
      }
      break;
    case DhcpState::Renewing:
      if (now - bound_at_ms_ >= uint64_t{lease_seconds_} * 1000) {  // lease expired: give the address up
        listener_.on_lease_lost();
        lease_ = IpConfiguration{};
        begin_discovery();
      } else if (now >= next_action_ms_) {
        ++renew_attempts_;
        send_request(true);
      }
      break;
    default:
      break;
  }
}

}  // namespace network

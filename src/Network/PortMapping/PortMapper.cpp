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

#include "Network/PortMapping/PortMapper.hpp"
#include "Kernel/Thread.hpp"
#include "Network/Http/HttpClient.hpp"
#include "Network/Http/HttpUrl.hpp"
#include "Network/PortMapping/NatPmp.hpp"
#include "Utility/Move.hpp"

namespace network {

const char* port_map_status_name(PortMapStatus status) {
  switch (status) {
    case PortMapStatus::Ok: return "ok";
    case PortMapStatus::InvalidArgument: return "invalid argument";
    case PortMapStatus::NoGateway: return "no gateway";
    case PortMapStatus::NoProtocol: return "no port mapping protocol";
    case PortMapStatus::Refused: return "refused";
    case PortMapStatus::NoResources: return "no resources";
    case PortMapStatus::Conflict: return "conflict";
    case PortMapStatus::GatewayFailure: return "gateway failure";
    case PortMapStatus::Network: return "network";
    case PortMapStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

const char* port_map_protocol_name(PortMapProtocol protocol) {
  switch (protocol) {
    case PortMapProtocol::None: return "none";
    case PortMapProtocol::Pcp: return "PCP";
    case PortMapProtocol::NatPmp: return "NAT-PMP";
    case PortMapProtocol::Upnp: return "UPnP";
  }
  return "?";
}

namespace {

constexpr uint32_t kMaxDatagram = 1500;
constexpr uint32_t kMaxHttpBody = 256 * 1024;     // a description is a few kilobytes
constexpr uint32_t kUpnpAttempts = 6;             // AddPortMapping requests for one mapping (other ports, a permanent lease, ...)
constexpr uint32_t kProbeSendAt[] = {0, 250, 600};   // when the first questions go out, in milliseconds
constexpr uint32_t kProbeGraceMs = 100;           // how long a better answer may follow a good one
constexpr uint32_t kMaxLocations = 3;
constexpr uint16_t kDiscardPort = 9;              // (RFC 863) the port a mapping is made for when only the external address is asked

SharedPointer<IUdpSocket> open_udp(INetworkStack& stack) {
  SharedPointer<IUdpSocket> socket = stack.udp_open_families(0, IpFamilies::V4);
  if (!socket) socket = stack.udp_open(0);
  return socket;
}

// Lets the stack receive (a serviced stack is polled by its own thread: this one would only contend for its lock).
void wait_a_little(INetworkStack& stack) {
  if (!stack.serviced()) stack.poll();
  kernel::sleep_us(200);
}

PortMapStatus pcp_status(uint8_t result) {
  switch (result) {
    case pcp::kSuccess: return PortMapStatus::Ok;
    case pcp::kNotAuthorized: return PortMapStatus::Refused;
    case pcp::kNoResources:
    case pcp::kUserExceededQuota:
    case pcp::kExcessiveRemotePeers: return PortMapStatus::NoResources;
    case pcp::kCannotProvideExternal: return PortMapStatus::Conflict;
    default: return PortMapStatus::GatewayFailure;   // (malformed, unsupported, network failure, address mismatch: this server will not do it)
  }
}

PortMapStatus natpmp_status(uint16_t result) {
  switch (result) {
    case natpmp::kSuccess: return PortMapStatus::Ok;
    case natpmp::kNotAuthorized: return PortMapStatus::Refused;
    case natpmp::kOutOfResources: return PortMapStatus::NoResources;
    default: return PortMapStatus::GatewayFailure;
  }
}

PortMapStatus upnp_status(uint32_t error) {
  switch (error) {
    case upnp::kErrorNotAuthorized: return PortMapStatus::Refused;
    case upnp::kErrorNoPortMapsAvailable: return PortMapStatus::NoResources;
    case upnp::kErrorConflictInMappingEntry:
    case upnp::kErrorConflictWithOtherMechanisms:
    case upnp::kErrorSamePortValuesRequired:
    case upnp::kErrorExternalPortOnlyWildcard:
    case upnp::kErrorWildcardNotPermittedInExternalPort: return PortMapStatus::Conflict;
    default: return PortMapStatus::GatewayFailure;
  }
}

// An http URL whose host is the gateway's address itself.
bool on_gateway(StringView url, Ipv4Address gateway, allocators::IAllocator& allocator) {
  HttpUrl parsed(allocator);
  IpAddress host;
  return parse_http_url(url, &parsed) && !parsed.https && parsed.literal_address(&host) && !host.v6 && host.ipv4 == gateway;
}

[[nodiscard]] bool append_endpoint(String* out, Ipv4Address address, uint16_t port) {
  bool ok = true;
  for (uint32_t i = 0; i < 4; ++i) ok = ok && (i == 0 || out->push_back('.')) && out->append_uint(address.octets[i]);
  return ok && out->push_back(':') && out->append_uint(port);
}

}  // namespace

struct PortMapper::Probe {
  explicit Probe(allocators::IAllocator& a) : location{String(a), String(a), String(a)} {}
  Pmp pmp = Pmp::None;
  uint32_t locations = 0;
  String location[kMaxLocations];   // where the gateway says its UPnP description is
};

struct PortMapper::HttpAnswer {
  explicit HttpAnswer(allocators::IAllocator& a) : body(a) {}
  uint32_t status = 0;
  String body;
};

PortMapper::PortMapper(allocators::IAllocator& allocator, crypto::IRandom& random)
    : allocator_(allocator), random_(random), gateways_{Gateway(allocator), Gateway(allocator), Gateway(allocator), Gateway(allocator)} {}

void PortMapper::set_ports(uint16_t pmp_port, uint16_t ssdp_port) {
  kernel::ScopedMutex lock(mutex_);
  pmp_port_ = pmp_port;
  ssdp_port_ = ssdp_port;
}

uint8_t PortMapper::random_byte() {
  uint8_t byte = 128;
  if (!random_.fill(ByteView(&byte, 1))) byte = 128;   // (no jitter then)
  return byte;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- what is known of a gateway

PortMapper::Gateway* PortMapper::find(const Target& target) {
  for (Gateway& gateway : gateways_)
    if (gateway.used && gateway.stack == target.stack && gateway.address == target.gateway) return &gateway;
  return nullptr;
}

PortMapper::Gateway* PortMapper::find_or_make(const Target& target) {
  if (Gateway* known = find(target)) return known;
  Gateway* place = nullptr;
  for (Gateway& gateway : gateways_) {
    if (gateway.probing) continue;
    if (!gateway.used) {
      place = &gateway;
      break;
    }
    if (!place || gateway.touched < place->touched) place = &gateway;
  }
  if (!place) return nullptr;   // (every one is being found out about right now)
  place->used = true;
  place->stack = target.stack;
  place->address = target.gateway;
  place->pmp = Pmp::Unknown;
  place->igd = Igd::Unknown;
  place->service = upnp::Service::None;
  place->control.clear();
  place->generation = 0;
  place->epoch = pcp::EpochState();
  return place;
}

void PortMapper::forget_gateways() {
  kernel::ScopedMutex lock(mutex_);
  for (Gateway& gateway : gateways_) {
    gateway.pmp = Pmp::Unknown;
    gateway.igd = Igd::Unknown;
    gateway.epoch = pcp::EpochState();
    if (!gateway.probing) gateway.used = false;   // (one that is being asked right now is filled in when the answer is there)
  }
}

PortMapProtocol PortMapper::known_protocol(INetworkStack& stack) {
  const IpConfiguration configuration = stack.configuration();
  kernel::ScopedMutex lock(mutex_);
  const Gateway* gateway = find(Target{&stack, configuration.gateway, configuration.address});
  if (!gateway) return PortMapProtocol::None;
  if (gateway->pmp == Pmp::Pcp) return PortMapProtocol::Pcp;
  if (gateway->pmp == Pmp::NatPmp) return PortMapProtocol::NatPmp;
  return gateway->igd == Igd::Present ? PortMapProtocol::Upnp : PortMapProtocol::None;
}

bool PortMapper::lost(const PortMapping& mapping) {
  if (!mapping.valid()) return true;
  kernel::ScopedMutex lock(mutex_);
  const Gateway* gateway = find(Target{mapping.stack, mapping.gateway, mapping.internal_address});
  return gateway && gateway->generation != mapping.generation;
}

void PortMapper::set_pmp(const Target& target, Pmp pmp) {
  const uint64_t now = target.stack->now_ms();
  kernel::ScopedMutex lock(mutex_);
  if (Gateway* gateway = find(target)) {
    gateway->pmp = pmp;
    gateway->pmp_ms = now;
  }
}

void PortMapper::set_igd_none(const Target& target) {
  const uint64_t now = target.stack->now_ms();
  kernel::ScopedMutex lock(mutex_);
  if (Gateway* gateway = find(target)) {
    gateway->igd = Igd::None;
    gateway->igd_ms = now;
  }
}

void PortMapper::note_epoch(const Target& target, uint32_t server_seconds, bool natpmp) {
  const uint64_t now_seconds = target.stack->now_ms() / 1000;
  kernel::ScopedMutex lock(mutex_);
  Gateway* gateway = find(target);
  if (!gateway) return;
  bool lost = false;
  if (natpmp) {
    lost = gateway->epoch.known && now_seconds >= gateway->epoch.client_seconds &&
           natpmp::epoch_went_back(gateway->epoch.server_seconds, now_seconds - gateway->epoch.client_seconds, server_seconds);
    gateway->epoch.known = true;
    gateway->epoch.server_seconds = server_seconds;
    gateway->epoch.client_seconds = now_seconds;
  } else {
    lost = pcp::epoch_lost(&gateway->epoch, server_seconds, now_seconds);
  }
  gateway->generation += lost;
}

PortMapStatus PortMapper::learn(const Target& target, bool need_igd, Known* known) {
  bool probe_pmp = false, probe_igd = false;
  {
    kernel::ScopedMutex lock(mutex_);
    Gateway* gateway = nullptr;
    for (;;) {
      gateway = find_or_make(target);
      if (gateway && !gateway->probing) break;
      learned_.wait(mutex_, 20000);   // another thread is asking this gateway: its answer serves this one too
    }
    gateway->touched = ++touches_;
    const uint64_t now = target.stack->now_ms();
    if (gateway->pmp == Pmp::None && now - gateway->pmp_ms > kForgetMs) gateway->pmp = Pmp::Unknown;
    if (gateway->igd == Igd::None && now - gateway->igd_ms > kForgetMs) gateway->igd = Igd::Unknown;
    probe_pmp = gateway->pmp == Pmp::Unknown;
    // UPnP is asked for when it is needed, and along with the others (the search then costs no time of its own).
    probe_igd = gateway->igd == Igd::Unknown && (need_igd || probe_pmp);
    if (!probe_pmp && !probe_igd) {
      known->pmp = gateway->pmp;
      known->igd = gateway->igd;
      known->service = gateway->service;
      known->generation = gateway->generation;
      return known->control.assign(gateway->control.view()) ? PortMapStatus::Ok : PortMapStatus::OutOfMemory;
    }
    gateway->probing = true;
  }
  Probe result(allocator_);
  probe(target, probe_pmp, probe_igd, need_igd, &result);
  // The description is read only when UPnP is what will be used: it was asked for, or nothing else answered.
  const bool check_igd = probe_igd && (need_igd || result.pmp == Pmp::None);
  upnp::Service service = upnp::Service::None;
  String control(allocator_);
  const bool has_igd = check_igd && find_service(target, result, &service, &control);
  const uint64_t now = target.stack->now_ms();
  PortMapStatus status = PortMapStatus::Ok;
  {
    kernel::ScopedMutex lock(mutex_);
    Gateway* gateway = find(target);
    if (gateway) {
      if (probe_pmp) {
        gateway->pmp = result.pmp;
        gateway->pmp_ms = now;
      }
      if (check_igd) {
        gateway->igd = has_igd && gateway->control.assign(control.view()) ? Igd::Present : Igd::None;
        gateway->igd_ms = now;
        gateway->service = service;
      }
      gateway->probing = false;
      known->pmp = gateway->pmp;
      known->igd = gateway->igd;
      known->service = gateway->service;
      known->generation = gateway->generation;
      if (!known->control.assign(gateway->control.view())) [[unlikely]] status = PortMapStatus::OutOfMemory;
    } else {
      status = PortMapStatus::Network;   // (cannot happen: an entry that is being asked stays)
    }
  }
  learned_.notify_all();
  return status;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the first questions

void PortMapper::probe(const Target& target, bool pmp, bool igd, bool wait_igd, Probe* result) {
  INetworkStack& stack = *target.stack;
  result->pmp = Pmp::None;
  result->locations = 0;
  SharedPointer<IUdpSocket> socket = open_udp(stack);
  if (!socket) [[unlikely]] return;
  uint16_t pmp_port = 0, ssdp_port = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    pmp_port = pmp_port_;
    ssdp_port = ssdp_port_;
  }
  // PCP's ANNOUNCE and NAT-PMP's question for the address change nothing in the gateway, and one of them is answered by whatever
  // listens on the port: a PCP server answers the first, a NAT-PMP one both (the first with "unsupported version").
  uint8_t announce[pcp::kHeaderBytes], address_request[2];
  ByteWriter announce_writer{ByteView(announce)}, address_writer{ByteView(address_request)};
  if (!pcp::write_announce_request(announce_writer, target.client) || !natpmp::write_address_request(address_writer)) [[unlikely]] return;
  String group_host(allocator_), gateway_host(allocator_), search(allocator_);
  if (igd && (!append_endpoint(&group_host, upnp::kSsdpGroup, ssdp_port) || !append_endpoint(&gateway_host, target.gateway, ssdp_port))) [[unlikely]] igd = false;

  uint8_t buffer[kMaxDatagram];
  const uint64_t start = stack.now_ms();
  uint32_t sent = 0;
  bool natpmp_seen = false;
  uint64_t natpmp_at = 0, location_at = 0;
  for (;;) {
    const uint64_t elapsed = stack.now_ms() - start;
    if (sent < sizeof kProbeSendAt / sizeof kProbeSendAt[0] && elapsed >= kProbeSendAt[sent]) {
      if (pmp && result->pmp == Pmp::None) {
        (void)socket->send_to(target.gateway, pmp_port, announce_writer.written());
        (void)socket->send_to(target.gateway, pmp_port, address_writer.written());
      }
      if (igd && result->locations == 0) {
        // To the group every UPnP device listens to, and to the gateway itself (UDA 1.1 allows a search sent to one device).
        for (uint32_t i = 0; i < upnp::kSearchTargetCount; ++i) {
          search.clear();
          if (upnp::append_search(&search, group_host.view(), upnp::search_target(i))) (void)socket->send_to(upnp::kSsdpGroup, ssdp_port, search.view().bytes());
          search.clear();
          if (upnp::append_search(&search, gateway_host.view(), upnp::search_target(i))) (void)socket->send_to(target.gateway, ssdp_port, search.view().bytes());
        }
      }
      ++sent;
    }
    Ipv4Address from;
    uint16_t from_port = 0;
    uint32_t length = 0;
    while (socket->receive_from(ByteView(buffer), &from, &from_port, &length)) {
      if (from != target.gateway || length > sizeof buffer) continue;   // (only the gateway's word counts)
      const ConstByteView datagram = ConstByteView(buffer).first(length);
      if (pmp && from_port == pmp_port) {
        pcp::Response answer;
        natpmp::Response old_answer;
        const pcp::ReplyKind kind = pcp::parse_response(datagram, &answer);
        if (kind == pcp::ReplyKind::Pcp) {
          note_epoch(target, answer.epoch_seconds, false);
          result->pmp = Pmp::Pcp;
        } else if (kind == pcp::ReplyKind::NatPmpOnly) {
          if (result->pmp == Pmp::None) result->pmp = Pmp::NatPmp;
        } else if (natpmp::parse_response(datagram, &old_answer) && old_answer.opcode == natpmp::kOpcodeAddress && old_answer.result != natpmp::kUnsupportedVersion) {
          // NAT-PMP is spoken; PCP's answer may still be on its way (a gateway that speaks both).
          note_epoch(target, old_answer.epoch_seconds, true);
          if (!natpmp_seen) natpmp_at = elapsed;
          natpmp_seen = true;
        }
        continue;
      }
      StringView location;
      if (!igd || result->locations == kMaxLocations || !upnp::parse_search_response(StringView(datagram), &location)) continue;
      if (!on_gateway(location, target.gateway, allocator_)) continue;
      bool repeated = false;
      for (uint32_t i = 0; i < result->locations; ++i) repeated |= result->location[i].view().equals(location);
      if (repeated || !result->location[result->locations].assign(location)) continue;
      if (result->locations == 0) location_at = elapsed;
      ++result->locations;
    }
    if (result->pmp == Pmp::None && natpmp_seen && elapsed >= natpmp_at + kProbeGraceMs) result->pmp = Pmp::NatPmp;
    const bool pmp_found = result->pmp != Pmp::None;
    const bool pmp_over = !pmp || pmp_found || elapsed >= (result->locations != 0 ? kProbePmpMs / 2 : kProbePmpMs);
    // (another device description of the same gateway may follow the first: a moment for it)
    const bool igd_over = !igd || (result->locations != 0 && elapsed >= location_at + kProbeGraceMs) || elapsed >= kProbeSsdpMs || (pmp_found && !wait_igd);
    if (pmp_over && igd_over) break;
    wait_a_little(stack);
  }
  if (result->pmp == Pmp::None && natpmp_seen) result->pmp = Pmp::NatPmp;
  socket->close();
}

bool PortMapper::find_service(const Target& target, const Probe& probe, upnp::Service* service, String* control) {
  for (uint32_t i = 0; i < probe.locations; ++i) {
    HttpAnswer answer(allocator_);
    if (!http(target, false, probe.location[i].view(), StringView(), StringView(), &answer) || answer.status != 200) continue;
    upnp::Description description(allocator_);
    if (!upnp::parse_description(answer.body.view(), probe.location[i].view(), &description)) continue;
    // The best service that is connected: the one that can tell the external address.
    for (uint32_t k = 0; k < description.count; ++k) {
      Ipv4Address address;
      if (!on_gateway(description.control[k].view(), target.gateway, allocator_)) continue;
      if (upnp_address(target, description.service[k], description.control[k].view(), &address) != PortMapStatus::Ok) continue;
      *service = description.service[k];
      return control->assign(description.control[k].view());
    }
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- PCP and NAT-PMP

template <typename Take>
bool PortMapper::exchange(const Target& target, ConstByteView request, uint32_t tries, Take take) {
  INetworkStack& stack = *target.stack;
  SharedPointer<IUdpSocket> socket = open_udp(stack);
  if (!socket) [[unlikely]] return false;
  uint16_t port = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    port = pmp_port_;
  }
  uint8_t buffer[kMaxDatagram];
  uint32_t sent = 0;
  uint64_t next = stack.now_ms();   // when to send again or, after the last time, to give up
  bool answered = false;
  while (!answered) {
    const uint64_t now = stack.now_ms();
    if (now >= next) {
      if (sent == tries) break;
      (void)socket->send_to(target.gateway, port, request);   // (one that cannot go out now is as good as lost: the next goes in its turn)
      next = now + pcp::retransmit_ms(kRetransmitMs, sent, random_byte());
      ++sent;
    }
    Ipv4Address from;
    uint16_t from_port = 0;
    uint32_t length = 0;
    while (!answered && socket->receive_from(ByteView(buffer), &from, &from_port, &length)) {
      if (from != target.gateway || from_port != port || length > sizeof buffer) continue;
      answered = take(ConstByteView(buffer).first(length));
    }
    if (!answered) wait_a_little(stack);
  }
  socket->close();
  return answered;
}

PortMapper::Outcome PortMapper::pcp_map(const Target& target, PortMapping* mapping, uint32_t lifetime_seconds) {
  Outcome outcome;
  outcome.status = PortMapStatus::Network;
  pcp::MapRequest request;
  ByteView(request.nonce).copy_from(ConstByteView(mapping->nonce));
  request.internal_port = mapping->internal_port;
  request.client = target.client;
  request.lifetime_seconds = lifetime_seconds;
  if (lifetime_seconds != 0) {   // (a removal names no external port or address: section 15)
    request.external_port = mapping->external_port;
    request.external_address = mapping->external_address;
  }
  uint8_t bytes[pcp::kHeaderBytes + pcp::kMapBytes];
  ByteWriter writer{ByteView(bytes)};
  if (!pcp::write_map_request(writer, request)) [[unlikely]] return outcome;
  pcp::Response answer;
  const bool answered = exchange(target, writer.written(), lifetime_seconds != 0 ? kRequestTries : kRequestTries - 1, [&](ConstByteView datagram) {
    pcp::Response response;
    const pcp::ReplyKind kind = pcp::parse_response(datagram, &response);
    if (kind == pcp::ReplyKind::NatPmpOnly || kind == pcp::ReplyKind::OtherVersion) {
      outcome.heard = Heard::NotThisProtocol;
      return true;
    }
    if (kind != pcp::ReplyKind::Pcp) return false;
    note_epoch(target, response.epoch_seconds, false);   // (of every answer, an ANNOUNCE that happens to arrive too)
    if (!pcp::answers(response, request)) return false;
    answer = response;
    outcome.heard = Heard::Answer;
    return true;
  });
  if (!answered || outcome.heard != Heard::Answer) return outcome;
  if (answer.result != pcp::kSuccess) {
    outcome.status = pcp_status(answer.result);
    return outcome;
  }
  if (lifetime_seconds == 0) {
    outcome.status = PortMapStatus::Ok;
    return outcome;
  }
  if (!answer.external_is_ipv4 || answer.external_address.is_unspecified() || answer.external_port == 0 || answer.lifetime_seconds == 0) [[unlikely]] {
    outcome.status = PortMapStatus::GatewayFailure;
    return outcome;
  }
  mapping->protocol = PortMapProtocol::Pcp;
  mapping->external_address = answer.external_address;
  mapping->external_port = answer.external_port;
  mapping->lifetime_seconds = answer.lifetime_seconds;
  outcome.status = PortMapStatus::Ok;
  return outcome;
}

PortMapper::Outcome PortMapper::natpmp_address(const Target& target, Ipv4Address* address) {
  Outcome outcome;
  outcome.status = PortMapStatus::Network;
  uint8_t bytes[2];
  ByteWriter writer{ByteView(bytes)};
  if (!natpmp::write_address_request(writer)) [[unlikely]] return outcome;
  natpmp::Response answer;
  const bool answered = exchange(target, writer.written(), kRequestTries, [&](ConstByteView datagram) {
    natpmp::Response response;
    if (!natpmp::parse_response(datagram, &response)) return false;
    note_epoch(target, response.epoch_seconds, true);
    if (response.opcode != natpmp::kOpcodeAddress) return false;
    answer = response;
    return true;
  });
  if (!answered) return outcome;
  outcome.heard = Heard::Answer;
  outcome.status = natpmp_status(answer.result);
  if (outcome.status != PortMapStatus::Ok) return outcome;
  if (answer.external_address.is_unspecified()) {   // (a gateway that has no address on its outer side yet)
    outcome.status = PortMapStatus::GatewayFailure;
    return outcome;
  }
  *address = answer.external_address;
  return outcome;
}

PortMapper::Outcome PortMapper::natpmp_map(const Target& target, PortMapping* mapping, uint32_t lifetime_seconds) {
  Outcome outcome;
  Ipv4Address address = mapping->external_address;
  if (lifetime_seconds != 0) {   // (the answer to a mapping request does not say the address)
    outcome = natpmp_address(target, &address);
    if (outcome.heard != Heard::Answer || outcome.status != PortMapStatus::Ok) return outcome;
  }
  outcome = Outcome();
  outcome.status = PortMapStatus::Network;
  uint8_t bytes[12];
  ByteWriter writer{ByteView(bytes)};
  if (!natpmp::write_map_request(writer, true, mapping->internal_port, lifetime_seconds != 0 ? mapping->external_port : 0, lifetime_seconds)) [[unlikely]] return outcome;
  natpmp::Response answer;
  const bool answered = exchange(target, writer.written(), lifetime_seconds != 0 ? kRequestTries : kRequestTries - 1, [&](ConstByteView datagram) {
    natpmp::Response response;
    if (!natpmp::parse_response(datagram, &response)) return false;
    note_epoch(target, response.epoch_seconds, true);
    if (response.opcode != natpmp::kOpcodeMapTcp) return false;
    if (response.result == natpmp::kSuccess && response.internal_port != mapping->internal_port) return false;   // (the answer to another request)
    answer = response;
    return true;
  });
  if (!answered) return outcome;
  outcome.heard = Heard::Answer;
  outcome.status = natpmp_status(answer.result);
  if (outcome.status != PortMapStatus::Ok || lifetime_seconds == 0) return outcome;
  if (answer.external_port == 0 || answer.lifetime_seconds == 0) [[unlikely]] {
    outcome.status = PortMapStatus::GatewayFailure;
    return outcome;
  }
  mapping->protocol = PortMapProtocol::NatPmp;
  mapping->external_address = address;
  mapping->external_port = answer.external_port;
  mapping->lifetime_seconds = answer.lifetime_seconds;
  return outcome;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- UPnP

bool PortMapper::http(const Target& target, bool post, StringView url, StringView soap_action, StringView body, HttpAnswer* answer) {
  HttpClient client(*target.stack, allocator_);
  client.set_timeouts(kHttpMs, kHttpMs);
  client.set_max_redirects(0);
  client.set_max_body(kMaxHttpBody);
  client.set_http3(Http3Mode::Off);
  // (gateways are small machines with small HTTP servers: nothing compressed, and the header UPnP asks a control point for)
  bool ok = client.add_header("User-Agent", "TheoryCraftOS/1.0 UPnP/1.1 PortMapper/1.0") && client.add_header("Accept-Encoding", "identity");
  if (post) ok = ok && client.add_header("SOAPAction", soap_action);
  if (!ok) [[unlikely]] return false;
  if (!client.start(post ? HttpMethod::Post : HttpMethod::Get, url, body.bytes(), post ? StringView("text/xml; charset=\"utf-8\"") : StringView())) return false;
  if (!client.run(kHttpMs)) return false;
  answer->status = client.status();
  return answer->body.assign(StringView(client.body()));
}

PortMapStatus PortMapper::soap(const Target& target, upnp::Service service, StringView control, StringView action, StringView body, upnp::SoapReply* reply) {
  String header(allocator_);
  if (!upnp::append_soap_action(&header, service, action)) [[unlikely]] return PortMapStatus::OutOfMemory;
  HttpAnswer answer(allocator_);
  if (!http(target, true, control, header.view(), body, &answer)) return PortMapStatus::Network;
  if (!upnp::parse_soap_reply(answer.body.view(), action, allocator_, reply)) [[unlikely]] return PortMapStatus::OutOfMemory;
  if (reply->error_code != 0) return PortMapStatus::Ok;   // a fault: the caller reads the code
  return answer.status == 200 && reply->answered ? PortMapStatus::Ok : PortMapStatus::GatewayFailure;
}

PortMapStatus PortMapper::upnp_address(const Target& target, upnp::Service service, StringView control, Ipv4Address* address) {
  String body(allocator_);
  if (!upnp::append_get_external_address(&body, service)) [[unlikely]] return PortMapStatus::OutOfMemory;
  upnp::SoapReply reply;
  const PortMapStatus status = soap(target, service, control, "GetExternalIPAddress", body.view(), &reply);
  if (status != PortMapStatus::Ok) return status;
  if (reply.error_code != 0) return upnp_status(reply.error_code);
  if (!reply.has_address || reply.address.is_unspecified()) return PortMapStatus::GatewayFailure;   // (not connected)
  *address = reply.address;
  return PortMapStatus::Ok;
}

PortMapStatus PortMapper::upnp_map(const Target& target, const Known& known, PortMapping* mapping, uint32_t lifetime_seconds, bool renewing) {
  Ipv4Address address;
  PortMapStatus status = upnp_address(target, known.service, known.control.view(), &address);
  if (status != PortMapStatus::Ok) return status;
  uint16_t external = mapping->external_port;
  uint32_t lease = lifetime_seconds;
  // A version 2 gateway is asked with AddAnyPortMapping, which gives another port when the one asked for is taken; a mapping that is
  // there already is renewed with AddPortMapping, which changes nothing else of it.
  bool any = known.service == upnp::Service::WanIp2 && !renewing;
  bool same_required = false;
  String body(allocator_);
  for (uint32_t attempt = 0; attempt < kUpnpAttempts; ++attempt) {
    body.clear();
    if (!upnp::append_add_port_mapping(&body, known.service, any, external, mapping->internal_port, target.client, lease)) [[unlikely]] return PortMapStatus::OutOfMemory;
    upnp::SoapReply reply;
    status = soap(target, known.service, known.control.view(), any ? StringView("AddAnyPortMapping") : StringView("AddPortMapping"), body.view(), &reply);
    if (status != PortMapStatus::Ok) return status;
    if (reply.error_code == 0) {
      if (any && reply.has_reserved_port && reply.reserved_port != 0) external = reply.reserved_port;
      mapping->protocol = PortMapProtocol::Upnp;
      mapping->external_address = address;
      mapping->external_port = external;
      mapping->lifetime_seconds = lease;
      return PortMapStatus::Ok;
    }
    switch (reply.error_code) {
      case upnp::kErrorOnlyPermanentLeases:   // this gateway's mappings have no end: one that stays until it is removed
        if (lease == 0) return PortMapStatus::GatewayFailure;
        lease = 0;
        break;
      case upnp::kErrorInvalidAction:
      case upnp::kErrorNotImplemented:        // a version 2 gateway without the action of version 2
        if (!any) return PortMapStatus::GatewayFailure;
        any = false;
        break;
      case upnp::kErrorConflictInMappingEntry:
      case upnp::kErrorConflictWithOtherMechanisms: {   // the port is somebody else's: another one
        if (same_required || renewing) return PortMapStatus::Conflict;
        uint8_t random[2] = {};
        if (!random_.fill(ByteView(random))) [[unlikely]] return PortMapStatus::Conflict;
        external = static_cast<uint16_t>(49152 + ((static_cast<uint32_t>(random[0]) << 8 | random[1]) & 16383));
        break;
      }
      case upnp::kErrorSamePortValuesRequired:   // this gateway only maps a port to the same port
        if (external == mapping->internal_port) return PortMapStatus::Conflict;
        external = mapping->internal_port;
        same_required = true;
        break;
      default: return upnp_status(reply.error_code);
    }
  }
  return PortMapStatus::Conflict;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the calls

PortMapStatus PortMapper::establish(const Target& target, PortMapping* mapping, uint32_t lifetime_seconds, bool has_nonce) {
  Known known(allocator_);
  PortMapStatus status = learn(target, false, &known);
  if (status != PortMapStatus::Ok) [[unlikely]] return status;
  // What the caller is told when no protocol gives the mapping: what the first one that answered said.
  PortMapStatus first = PortMapStatus::NoProtocol;
  if (known.pmp == Pmp::Pcp && has_nonce) {
    const Outcome outcome = pcp_map(target, mapping, lifetime_seconds);
    if (outcome.heard == Heard::Answer) {
      if (outcome.status == PortMapStatus::Ok) return PortMapStatus::Ok;
      first = outcome.status;
    } else if (outcome.heard == Heard::NotThisProtocol) {   // (the gateway was replaced, or its PCP turned off)
      set_pmp(target, Pmp::NatPmp);
      known.pmp = Pmp::NatPmp;
    } else {
      set_pmp(target, Pmp::None);
    }
  }
  if (known.pmp == Pmp::NatPmp) {
    const Outcome outcome = natpmp_map(target, mapping, lifetime_seconds);
    if (outcome.heard == Heard::Answer) {
      if (outcome.status == PortMapStatus::Ok) return PortMapStatus::Ok;
      if (first == PortMapStatus::NoProtocol) first = outcome.status;
    } else {
      set_pmp(target, Pmp::None);
    }
  }
  status = learn(target, true, &known);
  if (status != PortMapStatus::Ok) [[unlikely]] return first != PortMapStatus::NoProtocol ? first : status;
  if (known.igd == Igd::Present) {
    status = upnp_map(target, known, mapping, lifetime_seconds, false);
    if (status == PortMapStatus::Ok) return PortMapStatus::Ok;
    if (status == PortMapStatus::Network) set_igd_none(target);
    if (first == PortMapStatus::NoProtocol) first = status;
  }
  return first;
}

PortMapStatus PortMapper::map_tcp(INetworkStack& stack, uint16_t internal_port, uint16_t wanted_external_port, uint32_t lifetime_seconds, PortMapping* out) {
  if (!out) [[unlikely]] return PortMapStatus::InvalidArgument;
  *out = PortMapping();
  if (internal_port == 0 || lifetime_seconds == 0) [[unlikely]] return PortMapStatus::InvalidArgument;
  const IpConfiguration configuration = stack.configuration();
  if (!configuration.configured() || configuration.gateway.is_unspecified()) return PortMapStatus::NoGateway;
  const Target target{&stack, configuration.gateway, configuration.address};
  PortMapping mapping;
  mapping.stack = &stack;
  mapping.gateway = target.gateway;
  mapping.internal_address = target.client;
  mapping.internal_port = internal_port;
  mapping.external_port = wanted_external_port != 0 ? wanted_external_port : internal_port;
  const bool has_nonce = random_.fill(ByteView(mapping.nonce));   // (without one PCP cannot be spoken: the other protocols are)
  const PortMapStatus status = establish(target, &mapping, lifetime_seconds, has_nonce);
  if (status != PortMapStatus::Ok) return status;
  {
    kernel::ScopedMutex lock(mutex_);
    if (const Gateway* gateway = find(target)) mapping.generation = gateway->generation;
  }
  *out = mapping;
  return PortMapStatus::Ok;
}

PortMapStatus PortMapper::renew(PortMapping* mapping, uint32_t lifetime_seconds) {
  if (!mapping || !mapping->valid() || !mapping->stack || lifetime_seconds == 0) [[unlikely]] return PortMapStatus::InvalidArgument;
  const Target target{mapping->stack, mapping->gateway, mapping->internal_address};
  PortMapping renewed = *mapping;
  PortMapStatus status = PortMapStatus::Network;
  if (mapping->protocol == PortMapProtocol::Upnp) {
    if (mapping->lifetime_seconds == 0) return PortMapStatus::Ok;   // (it has no end)
    Known known(allocator_);
    status = learn(target, true, &known);
    if (status != PortMapStatus::Ok) [[unlikely]] return status;
    if (known.igd != Igd::Present) return PortMapStatus::Network;
    status = upnp_map(target, known, &renewed, lifetime_seconds, true);
  } else {
    const Outcome outcome = mapping->protocol == PortMapProtocol::Pcp ? pcp_map(target, &renewed, lifetime_seconds) : natpmp_map(target, &renewed, lifetime_seconds);
    status = outcome.heard == Heard::Answer ? outcome.status : outcome.heard == Heard::Silence ? PortMapStatus::Network : PortMapStatus::GatewayFailure;
  }
  if (status != PortMapStatus::Ok) return status;
  {
    kernel::ScopedMutex lock(mutex_);
    if (const Gateway* gateway = find(target)) renewed.generation = gateway->generation;
  }
  *mapping = renewed;
  return PortMapStatus::Ok;
}

PortMapStatus PortMapper::unmap(const PortMapping& mapping) {
  if (!mapping.valid() || !mapping.stack) [[unlikely]] return PortMapStatus::InvalidArgument;
  const Target target{mapping.stack, mapping.gateway, mapping.internal_address};
  PortMapping removed = mapping;
  if (mapping.protocol == PortMapProtocol::Upnp) {
    Known known(allocator_);
    PortMapStatus status = learn(target, true, &known);
    if (status != PortMapStatus::Ok) [[unlikely]] return status;
    if (known.igd != Igd::Present) return PortMapStatus::Network;
    String body(allocator_);
    if (!upnp::append_delete_port_mapping(&body, known.service, mapping.external_port)) [[unlikely]] return PortMapStatus::OutOfMemory;
    upnp::SoapReply reply;
    status = soap(target, known.service, known.control.view(), "DeletePortMapping", body.view(), &reply);
    if (status != PortMapStatus::Ok) return status;
    if (reply.error_code == 0 || reply.error_code == upnp::kErrorNoSuchEntry) return PortMapStatus::Ok;   // (gone already: as good)
    return upnp_status(reply.error_code);
  }
  const Outcome outcome = mapping.protocol == PortMapProtocol::Pcp ? pcp_map(target, &removed, 0) : natpmp_map(target, &removed, 0);
  return outcome.heard == Heard::Answer ? outcome.status : outcome.heard == Heard::Silence ? PortMapStatus::Network : PortMapStatus::GatewayFailure;
}

PortMapStatus PortMapper::external_address(INetworkStack& stack, Ipv4Address* address) {
  if (!address) [[unlikely]] return PortMapStatus::InvalidArgument;
  const IpConfiguration configuration = stack.configuration();
  if (!configuration.configured() || configuration.gateway.is_unspecified()) return PortMapStatus::NoGateway;
  const Target target{&stack, configuration.gateway, configuration.address};
  Known known(allocator_);
  PortMapStatus status = learn(target, false, &known);
  if (status != PortMapStatus::Ok) [[unlikely]] return status;
  PortMapStatus first = PortMapStatus::NoProtocol;
  if (known.pmp == Pmp::Pcp) {
    // PCP tells the address only with a mapping (RFC 6887, 11.6): a short one to the discard port, taken away again at once.
    PortMapping mapping;
    mapping.stack = &stack;
    mapping.gateway = target.gateway;
    mapping.internal_address = target.client;
    mapping.internal_port = kDiscardPort;
    // (One nonce for all of these: calls from several threads then ask for the same mapping, which a second nonce would be refused.)
    bool has_nonce = false;
    {
      kernel::ScopedMutex lock(mutex_);
      if (!has_address_nonce_) has_address_nonce_ = random_.fill(ByteView(address_nonce_));
      has_nonce = has_address_nonce_;
      ByteView(mapping.nonce).copy_from(ConstByteView(address_nonce_));
    }
    if (has_nonce) {
      const Outcome outcome = pcp_map(target, &mapping, 30);
      if (outcome.heard == Heard::Answer) {
        if (outcome.status == PortMapStatus::Ok) {
          *address = mapping.external_address;
          (void)pcp_map(target, &mapping, 0);
          return PortMapStatus::Ok;
        }
        first = outcome.status;
      } else if (outcome.heard == Heard::NotThisProtocol) {
        set_pmp(target, Pmp::NatPmp);
        known.pmp = Pmp::NatPmp;
      } else {
        set_pmp(target, Pmp::None);
      }
    }
  }
  if (known.pmp == Pmp::NatPmp) {
    const Outcome outcome = natpmp_address(target, address);
    if (outcome.heard == Heard::Answer) {
      if (outcome.status == PortMapStatus::Ok) return PortMapStatus::Ok;
      if (first == PortMapStatus::NoProtocol) first = outcome.status;
    } else {
      set_pmp(target, Pmp::None);
    }
  }
  status = learn(target, true, &known);
  if (status != PortMapStatus::Ok) [[unlikely]] return first != PortMapStatus::NoProtocol ? first : status;
  if (known.igd == Igd::Present) {
    status = upnp_address(target, known.service, known.control.view(), address);
    if (status == PortMapStatus::Ok) return PortMapStatus::Ok;
    if (status == PortMapStatus::Network) set_igd_none(target);
    if (first == PortMapStatus::NoProtocol) first = status;
  }
  return first;
}

}  // namespace network

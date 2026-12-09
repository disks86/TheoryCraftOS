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

// Ports of the NAT router this machine is behind, for the programs that must be reached from the outside (FTP's active mode, for one):
// asks the default gateway of an interface to send what arrives at one of its ports on to a port of this machine, and to take that away
// again. Three protocols are tried, the first that the gateway answers being kept for it:
//   - PCP (RFC 6887, Pcp.hpp), over UDP port 5351;
//   - NAT-PMP (RFC 6886, NatPmp.hpp), on the same port, when the gateway answers PCP with NAT-PMP's "unsupported version" or answers
//     NAT-PMP only;
//   - UPnP IGD (Upnp.hpp): the gateway is found with an SSDP search (to the multicast group and to the gateway itself), its description
//     is fetched over HTTP, and the WANIPConnection (or WANPPPConnection) service in it is told with SOAP. A gateway whose port is taken
//     (718) is asked for another, one that gives permanent leases only (725) is asked for one, and one of IGD version 2 is asked with
//     AddAnyPortMapping, which picks a free port by itself.
// A protocol that refuses the mapping (not authorized, no room) leaves the next one to be tried, and the first refusal is what the caller
// is told when none works.
//
// What a gateway speaks is found out once, with the three asked side by side: a gateway that speaks none costs kProbeSsdpMs (1.3 s), and
// that is remembered for kForgetMs (a minute), as is a gateway that stops answering. Every wait is bounded: a request is sent three times
// within 1.75 s (twice for a removal), an HTTP exchange may take two seconds.
// Mappings are not renewed here: map_tcp() says how long the gateway keeps the mapping, renew() asks for more, unmap() removes it.
// A gateway that starts again loses its mappings; its PCP epoch (or NAT-PMP's seconds since start) in every answer tells, and lost()
// says so for a mapping made before. (PCP's unsolicited ANNOUNCE is read when it arrives during an exchange; nothing listens for it in
// between, as nothing here lives longer than an exchange.)
//
// Only answers from the gateway's own address are taken, and the description and control URLs must be on that address too, so that
// nothing else on the network can stand in for it or send the requests elsewhere. Safe from any thread: calls for different mappings run
// side by side, and only the finding out is done by one thread at a time (the others wait for its result).
// Not supported: IPv6 (there is no NAT to map through), UDP mappings, PCP's PEER opcode and options, mappings for other machines.
#pragma once
#include "Crypto/Random.hpp"
#include "Kernel/Sync.hpp"
#include "Network/PortMapping/IPortMapper.hpp"
#include "Network/PortMapping/Pcp.hpp"
#include "Network/PortMapping/Upnp.hpp"
#include "Utility/String.hpp"

namespace network {

class PortMapper final : public IPortMapper {
 public:
  static constexpr uint32_t kForgetMs = 60000;        // how long "this gateway speaks no such protocol" is believed
  static constexpr uint32_t kRetransmitMs = 250;      // the wait after a request's first transmission; it doubles
  static constexpr uint32_t kRequestTries = 3;        // transmissions of a request (two for a removal)
  static constexpr uint32_t kProbePmpMs = 1000;       // how long PCP and NAT-PMP have to answer the first time (half of it once UPnP has answered)
  static constexpr uint32_t kProbeSsdpMs = 1300;      // ... and UPnP (devices wait up to a second before they answer a search)
  static constexpr uint32_t kHttpMs = 2000;           // one HTTP exchange with a UPnP gateway
  static constexpr uint32_t kMaxGateways = 4;         // gateways remembered (one per interface, and a few that came and went)

  // `random`: for PCP's nonces and the timing of retransmissions. It must outlive the mapper.
  PortMapper(allocators::IAllocator& allocator, crypto::IRandom& random);
  ~PortMapper() = default;
  PortMapper(const PortMapper&) = delete;
  PortMapper& operator=(const PortMapper&) = delete;

  // --- IPortMapper
  [[nodiscard]] PortMapStatus map_tcp(INetworkStack& stack, uint16_t internal_port, uint16_t wanted_external_port, uint32_t lifetime_seconds, PortMapping* out) override;
  [[nodiscard]] PortMapStatus renew(PortMapping* mapping, uint32_t lifetime_seconds) override;
  PortMapStatus unmap(const PortMapping& mapping) override;
  [[nodiscard]] PortMapStatus external_address(INetworkStack& stack, Ipv4Address* address) override;

  // The gateway has started again since the mapping was made (as far as its answers since then tell): the mapping is gone.
  [[nodiscard]] bool lost(const PortMapping& mapping);
  // Which protocol the gateway of `stack` is known to speak (None: not known, or none).
  [[nodiscard]] PortMapProtocol known_protocol(INetworkStack& stack);
  // Forgets what is known of every gateway (the interfaces were set up anew).
  void forget_gateways();

  // For tests against a gateway that cannot have the real ports: where PCP and NAT-PMP requests and SSDP searches are sent.
  void set_ports(uint16_t pmp_port, uint16_t ssdp_port);

 private:
  enum class Pmp : uint8_t { Unknown, Pcp, NatPmp, None };     // what answers on port 5351
  enum class Igd : uint8_t { Unknown, Present, None };         // UPnP
  struct Gateway {
    explicit Gateway(allocators::IAllocator& a) : control(a) {}
    bool used = false;
    bool probing = false;             // a thread is finding out what it speaks: the others wait
    INetworkStack* stack = nullptr;
    Ipv4Address address = kAnyAddress;
    Pmp pmp = Pmp::Unknown;
    Igd igd = Igd::Unknown;
    uint64_t pmp_ms = 0, igd_ms = 0;  // when that was found out
    upnp::Service service = upnp::Service::None;
    String control;                   // the service's control URL
    uint64_t touched = 0;             // (the least recently used one makes room)
    uint32_t generation = 0;          // counts the times the gateway was seen to have started again
    pcp::EpochState epoch;
  };
  // What a call works with: a copy, taken under the lock.
  struct Known {
    explicit Known(allocators::IAllocator& a) : control(a) {}
    Pmp pmp = Pmp::Unknown;
    Igd igd = Igd::Unknown;
    upnp::Service service = upnp::Service::None;
    String control;
    uint32_t generation = 0;
  };
  struct Target {
    INetworkStack* stack;
    Ipv4Address gateway;
    Ipv4Address client;
  };
  enum class Heard : uint8_t { Answer, Silence, NotThisProtocol };
  struct Outcome {
    Heard heard = Heard::Silence;
    PortMapStatus status = PortMapStatus::NoProtocol;
  };
  struct Probe;
  struct HttpAnswer;

  Gateway* find(const Target& target);                                   // (mutex_ held)
  Gateway* find_or_make(const Target& target);                           // (mutex_ held)
  // What is known of the gateway, found out first if `need_igd` asks for UPnP and that is not known, or else if nothing is.
  [[nodiscard]] PortMapStatus learn(const Target& target, bool need_igd, Known* known);
  void set_pmp(const Target& target, Pmp pmp);
  void set_igd_none(const Target& target);
  void note_epoch(const Target& target, uint32_t server_seconds, bool natpmp);
  [[nodiscard]] uint8_t random_byte();

  // Sends `request` to the gateway's port for PCP and NAT-PMP up to `tries` times and gives each datagram that comes back from there to
  // `take` (bool(ConstByteView): true when that was the answer). False when none was.
  template <typename Take> [[nodiscard]] bool exchange(const Target& target, ConstByteView request, uint32_t tries, Take take);
  // Asks what the gateway speaks: PCP and NAT-PMP (`pmp`) and UPnP (`igd`; `wait_igd`: also when one of the others has answered).
  void probe(const Target& target, bool pmp, bool igd, bool wait_igd, Probe* result);
  // The UPnP service of the gateway whose description is at one of the probe's locations: true when one that answers was found.
  [[nodiscard]] bool find_service(const Target& target, const Probe& probe, upnp::Service* service, String* control);

  [[nodiscard]] Outcome pcp_map(const Target& target, PortMapping* mapping, uint32_t lifetime_seconds);
  [[nodiscard]] Outcome natpmp_map(const Target& target, PortMapping* mapping, uint32_t lifetime_seconds);
  [[nodiscard]] Outcome natpmp_address(const Target& target, Ipv4Address* address);
  [[nodiscard]] PortMapStatus upnp_map(const Target& target, const Known& known, PortMapping* mapping, uint32_t lifetime_seconds, bool renewing);
  [[nodiscard]] PortMapStatus upnp_address(const Target& target, upnp::Service service, StringView control, Ipv4Address* address);
  // One SOAP action: Network when the gateway did not answer with one.
  [[nodiscard]] PortMapStatus soap(const Target& target, upnp::Service service, StringView control, StringView action, StringView body, upnp::SoapReply* reply);
  [[nodiscard]] bool http(const Target& target, bool post, StringView url, StringView soap_action, StringView body, HttpAnswer* answer);
  // Makes (or renews) `mapping` with the protocols the gateway speaks, in order.
  [[nodiscard]] PortMapStatus establish(const Target& target, PortMapping* mapping, uint32_t lifetime_seconds, bool has_nonce);

  allocators::IAllocator& allocator_;
  crypto::IRandom& random_;
  kernel::Mutex mutex_;               // gateways_ and the ports; never held while the network is waited for
  kernel::ConditionVariable learned_; // a gateway's `probing` ended
  Gateway gateways_[kMaxGateways];
  uint64_t touches_ = 0;
  uint8_t address_nonce_[12] = {};    // of the mappings external_address() makes for a moment
  bool has_address_nonce_ = false;
  uint16_t pmp_port_ = pcp::kServerPort;
  uint16_t ssdp_port_ = upnp::kSsdpPort;
};

}  // namespace network

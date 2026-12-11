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

// Several addresses on one interface (NetworkStack::add_address, as Linux's `ip addr add`): packets to each are received, ARP and neighbor
// discovery answer for each, source address selection (IPv4: the address on the next hop's subnet; IPv6: RFC 6724), UDP and TCP sockets bound
// to one address, a TCP connection answering from the address it was reached on, an unbound UDP socket answering from the address the
// question came to, raw sockets bound to one address, and the routing helpers that see the secondary subnets. Two stacks on a fake wire (NetworkHarness.hpp).
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "NetworkHarness.hpp"
#include "Network/NetworkStackSet.hpp"

static int g_failures = 0;
#define CHECK(c)                                                                \
  do {                                                                          \
    if (!(c)) {                                                                 \
      std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c);                \
      ++g_failures;                                                             \
    }                                                                           \
  } while (0)

static Ipv4Address v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { return Ipv4Address::make(a, b, c, d); }
static Ipv6Address v6(const char* text) {
  Ipv6Address a;
  if (!parse_ipv6(StringView(text), &a)) std::printf("bad test address %s\n", text);
  return a;
}

// What one frame on the wire says (IPv4 and ARP only): its type, the IP or ARP sender and target addresses, the IP protocol.
struct Seen {
  int from;
  uint16_t ether_type;
  uint16_t arp_operation;
  Ipv4Address source, destination;
  uint8_t protocol;
  Ipv6Address source6, destination6;
};
static Seen parse_frame(const std::vector<uint8_t>& f, int from) {
  Seen s{};
  s.from = from;
  if (f.size() < 14) return s;
  s.ether_type = static_cast<uint16_t>((f[12] << 8) | f[13]);
  if (s.ether_type == kEtherTypeArp && f.size() >= 14 + 28) {
    s.arp_operation = static_cast<uint16_t>((f[20] << 8) | f[21]);
    s.source = v4(f[28], f[29], f[30], f[31]);
    s.destination = v4(f[38], f[39], f[40], f[41]);
  } else if (s.ether_type == kEtherTypeIpv4 && f.size() >= 34) {
    s.protocol = f[23];
    s.source = v4(f[26], f[27], f[28], f[29]);
    s.destination = v4(f[30], f[31], f[32], f[33]);
  } else if (s.ether_type == kEtherTypeIpv6 && f.size() >= 54) {
    s.protocol = f[20];
    for (int i = 0; i < 16; ++i) {
      s.source6.bytes[i] = f[22 + i];
      s.destination6.bytes[i] = f[38 + i];
    }
  }
  return s;
}

// Moves bytes over a TCP connection both ways until each side has its message (or time runs out).
static bool exchange(Lan& lan, ITcpSocket& one, ITcpSocket& other, const char* message) {
  const uint32_t n = static_cast<uint32_t>(std::strlen(message));
  if (one.send(ConstByteView(reinterpret_cast<const uint8_t*>(message), n)) != n) return false;
  std::string got;
  if (!lan.run_until([&] {
        uint8_t buffer[256];
        const uint32_t k = other.receive(ByteView(buffer, sizeof buffer));
        got.append(reinterpret_cast<const char*>(buffer), k);
        return got.size() >= n;
      }, 5000))
    return false;
  return got == message;
}

// The accepted connection of `listener`, once the handshake is done.
static SharedPointer<ITcpSocket> accept_one(Lan& lan, ITcpSocket& listener, ITcpSocket& client) {
  SharedPointer<ITcpSocket> accepted;
  lan.run_until([&] {
    if (!accepted) accepted = listener.accept();
    return accepted && client.is_connected();
  }, 5000);
  return accepted;
}

static void test_ipv4() {
  Lan lan;
  lan.configure_static();   // A 10.0.0.1/24, B 10.0.0.2/24, gateway 10.0.0.254
  std::vector<Seen> frames;
  lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { frames.push_back(parse_frame(f, from)); };

  // --- adding and taking away
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(kAnyAddress), 24}));          // unspecified
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(v4(224, 0, 0, 9)), 24}));     // multicast
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(v4(127, 0, 0, 2)), 8}));      // the loopback
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(v4(10, 0, 0, 30)), 33}));     // a prefix past 32
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(10, 0, 0, 1)), 24}));       // the primary one: there already
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(10, 0, 0, 11)), 24}));
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(192, 168, 5, 1)), 24}));
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(10, 0, 0, 11)), 24}));      // twice counts once
  CHECK(lan.b.add_address(InterfaceAddress{IpAddress(v4(192, 168, 5, 2)), 24}));
  InterfaceAddress list[20];
  uint32_t n = lan.a.addresses(ArrayView<InterfaceAddress>(list));
  CHECK(n == 3);
  CHECK(list[0] == (InterfaceAddress{IpAddress(v4(10, 0, 0, 1)), 24}));
  CHECK(list[1] == (InterfaceAddress{IpAddress(v4(10, 0, 0, 11)), 24}));
  CHECK(list[2] == (InterfaceAddress{IpAddress(v4(192, 168, 5, 1)), 24}));
  CHECK(lan.a.has_address(IpAddress(v4(10, 0, 0, 11))) && lan.a.has_address(IpAddress(v4(192, 168, 5, 1))) && !lan.a.has_address(IpAddress(v4(10, 0, 0, 12))));
  {  // a full table refuses the next one, and taking one away makes room
    Lan full;
    full.configure_static();
    for (uint8_t i = 0; i < INetworkStack::kMaxSecondaryAddresses; ++i) CHECK(full.a.add_address(InterfaceAddress{IpAddress(v4(172, 16, 0, uint8_t(10 + i))), 16}));
    CHECK(!full.a.add_address(InterfaceAddress{IpAddress(v4(172, 16, 0, 99)), 16}));
    CHECK(full.a.remove_address(IpAddress(v4(172, 16, 0, 12))));
    CHECK(!full.a.remove_address(IpAddress(v4(172, 16, 0, 12))));
    CHECK(!full.a.remove_address(IpAddress(v4(10, 0, 0, 1))));   // (the primary one is not a secondary one)
    CHECK(full.a.add_address(InterfaceAddress{IpAddress(v4(172, 16, 0, 99)), 16}));
    CHECK(full.a.addresses(ArrayView<InterfaceAddress>(list)) == 1 + INetworkStack::kMaxSecondaryAddresses);
    CHECK(list[3].address == IpAddress(v4(172, 16, 0, 13)));      // (the order is kept)
    full.a.clear_secondary_addresses();
    CHECK(full.a.addresses(ArrayView<InterfaceAddress>(list)) == 1);
  }

  // --- source address selection
  CHECK(lan.a.source_for(v4(10, 0, 0, 2)) == v4(10, 0, 0, 1));         // the primary address's subnet
  CHECK(lan.a.source_for(v4(192, 168, 5, 2)) == v4(192, 168, 5, 1));   // a secondary address's subnet
  CHECK(lan.a.source_for(v4(8, 8, 8, 8)) == v4(10, 0, 0, 1));          // through the gateway, which is on the primary's subnet
  CHECK(lan.a.source_for(v4(10, 0, 0, 11)) == v4(10, 0, 0, 11));       // to itself: the address itself
  CHECK(lan.a.source_for(v4(127, 0, 0, 1)) == v4(127, 0, 0, 1));
  CHECK(lan.a.source_address(IpAddress(v4(192, 168, 5, 9))) == IpAddress(v4(192, 168, 5, 1)));
  CHECK(lan.a.is_local_address(IpAddress(v4(192, 168, 5, 1))) && !lan.a.is_local_address(IpAddress(v4(192, 168, 5, 2))));

  // --- ARP and ICMP echo for each address: answered from the address asked about
  uint32_t rtt = 0;
  for (const Ipv4Address target : {v4(10, 0, 0, 1), v4(10, 0, 0, 11), v4(192, 168, 5, 1)}) {
    frames.clear();
    CHECK(lan.b.ping(target, 2000, &rtt));
    bool arp_answered = false, echo_from_target = false;
    for (const Seen& s : frames) {
      arp_answered |= s.from == 0 && s.ether_type == kEtherTypeArp && s.arp_operation == 2 && s.source == target;
      echo_from_target |= s.from == 0 && s.ether_type == kEtherTypeIpv4 && s.protocol == kProtocolIcmp && s.source == target;
    }
    CHECK(echo_from_target);
    CHECK(arp_answered || target == v4(10, 0, 0, 1));   // (B may know the primary address already)
  }
  // B reaches 192.168.5.1 from its own address on that subnet, on the link (no gateway asked for).
  bool asked_gateway = false, b_from_secondary = false;
  for (const Seen& s : frames) {
    asked_gateway |= s.from == 1 && s.ether_type == kEtherTypeArp && s.destination == v4(10, 0, 0, 254);
    b_from_secondary |= s.from == 1 && s.ether_type == kEtherTypeIpv4 && s.source == v4(192, 168, 5, 2) && s.destination == v4(192, 168, 5, 1);
  }
  CHECK(!asked_gateway && b_from_secondary);

  // --- UDP, unbound: a datagram to each address arrives, says where it came to, and the answer leaves from there
  {
    SharedPointer<IUdpSocket> server = lan.a.udp_open(7000);
    SharedPointer<IUdpSocket> client = lan.b.udp_open(0);
    CHECK(server && client);
    for (const Ipv4Address target : {v4(10, 0, 0, 1), v4(10, 0, 0, 11), v4(192, 168, 5, 1)}) {
      const uint8_t question[] = {'q', target.octets[3]};
      CHECK(client->send_to_ip(IpAddress(target), 7000, ConstByteView(question, sizeof question)));
      IpAddress from, to;
      uint16_t from_port = 0;
      uint32_t length = 0;
      uint8_t buffer[64];
      CHECK(lan.run_until([&] { return server->receive_from_to(ByteView(buffer, sizeof buffer), &from, &from_port, &to, &length); }, 2000));
      CHECK(to == IpAddress(target) && length == 2 && buffer[1] == target.octets[3]);
      const uint8_t answer[] = {'a', target.octets[3]};
      CHECK(server->send_to_ip(from, from_port, ConstByteView(answer, sizeof answer)));
      IpAddress answered_from;
      CHECK(lan.run_until([&] { return client->receive_from_ip(ByteView(buffer, sizeof buffer), &answered_from, &from_port, &length); }, 2000));
      CHECK(answered_from == IpAddress(target));   // (the client would not take an answer from elsewhere as the one it asked)
    }
  }

  // --- UDP bound to one address: only datagrams to it, sent from it; sockets on two addresses share a port
  {
    SharedPointer<IUdpSocket> bound = lan.a.udp_open_at(IpAddress(v4(10, 0, 0, 11)), 7001, IpFamilies::Both);
    CHECK(bound && bound->local_ip() == IpAddress(v4(10, 0, 0, 11)));
    SharedPointer<IUdpSocket> other = lan.a.udp_open_at(IpAddress(v4(10, 0, 0, 1)), 7001, IpFamilies::V4);
    CHECK(other);                                                                       // another address, the same port
    CHECK(!lan.a.udp_open_at(IpAddress(v4(10, 0, 0, 11)), 7001, IpFamilies::V4));      // the same address and port
    CHECK(!lan.a.udp_open(7001));                                                       // "any address" overlaps both
    CHECK(!lan.a.udp_open_at(IpAddress(v4(10, 9, 9, 9)), 7002, IpFamilies::V4));       // not an address of this host
    SharedPointer<IUdpSocket> client = lan.b.udp_open(0);
    const uint8_t one[] = {1}, two[] = {2};
    CHECK(client->send_to(v4(10, 0, 0, 1), 7001, ConstByteView(one, 1)));
    CHECK(client->send_to(v4(10, 0, 0, 11), 7001, ConstByteView(two, 1)));
    lan.step(20);
    uint8_t buffer[16];
    IpAddress from, to;
    uint16_t port = 0;
    uint32_t length = 0;
    CHECK(bound->receive_from_to(ByteView(buffer, sizeof buffer), &from, &port, &to, &length) && buffer[0] == 2 && to == IpAddress(v4(10, 0, 0, 11)));
    CHECK(bound->pending() == 0);
    CHECK(other->receive_from_to(ByteView(buffer, sizeof buffer), &from, &port, &to, &length) && buffer[0] == 1 && to == IpAddress(v4(10, 0, 0, 1)));
    // Sending: from the bound address, also to a destination the primary address would serve.
    frames.clear();
    CHECK(bound->send_to(v4(10, 0, 0, 2), port, ConstByteView(one, 1)));
    lan.step(5);
    IpAddress answered_from;
    CHECK(client->receive_from_ip(ByteView(buffer, sizeof buffer), &answered_from, &port, &length) && answered_from == IpAddress(v4(10, 0, 0, 11)));
    CHECK(!bound->send_to_ip(IpAddress(v6("2001:db8::1")), 9, ConstByteView(one, 1)));   // (no IPv6 from an IPv4 address)
  }

  // --- TCP: a connection reached on a secondary address answers from it
  {
    SharedPointer<ITcpSocket> listener = lan.a.tcp_open();
    CHECK(listener->listen(8000));
    SharedPointer<ITcpSocket> client = lan.b.tcp_open();
    frames.clear();
    CHECK(client->connect(v4(10, 0, 0, 11), 8000));
    SharedPointer<ITcpSocket> accepted = accept_one(lan, *listener, *client);
    CHECK(accepted && accepted->local_ip() == IpAddress(v4(10, 0, 0, 11)));
    CHECK(client->remote_ip() == IpAddress(v4(10, 0, 0, 11)) && client->local_ip() == IpAddress(v4(10, 0, 0, 2)));
    if (accepted) {
      CHECK(exchange(lan, *client, *accepted, "to the secondary address"));
      CHECK(exchange(lan, *accepted, *client, "and back from it"));
    }
    bool wrong_source = false, any = false;
    for (const Seen& s : frames)
      if (s.from == 0 && s.ether_type == kEtherTypeIpv4 && s.protocol == kProtocolTcp) {
        any = true;
        wrong_source |= !(s.source == v4(10, 0, 0, 11));
      }
    CHECK(any && !wrong_source);
    // A second connection on the primary address to the same listener: its own local address.
    SharedPointer<ITcpSocket> client2 = lan.b.tcp_open();
    CHECK(client2->connect(v4(10, 0, 0, 1), 8000));
    SharedPointer<ITcpSocket> accepted2 = accept_one(lan, *listener, *client2);
    CHECK(accepted2 && accepted2->local_ip() == IpAddress(v4(10, 0, 0, 1)));
    if (accepted2) CHECK(exchange(lan, *accepted2, *client2, "primary"));
  }

  // --- TCP bound to an address: a listener takes only connections to it, a client leaves from it
  {
    SharedPointer<ITcpSocket> listener = lan.a.tcp_open();
    CHECK(!listener->bind_address(IpAddress(v4(10, 0, 0, 77))));   // not ours
    CHECK(listener->bind_address(IpAddress(v4(10, 0, 0, 11))));
    CHECK(listener->listen(8100));
    CHECK(listener->local_ip() == IpAddress(v4(10, 0, 0, 11)));
    SharedPointer<ITcpSocket> other = lan.a.tcp_open();
    CHECK(other->bind_address(IpAddress(v4(10, 0, 0, 1))) && other->listen(8100));   // another address, the same port
    SharedPointer<ITcpSocket> any = lan.a.tcp_open();
    CHECK(!any->listen(8100));                                                         // any address overlaps them
    SharedPointer<ITcpSocket> refused = lan.b.tcp_open();
    CHECK(refused->connect(v4(10, 0, 0, 1), 8100));
    SharedPointer<ITcpSocket> got_other = accept_one(lan, *other, *refused);
    CHECK(got_other && got_other->local_ip() == IpAddress(v4(10, 0, 0, 1)));
    CHECK(!listener->accept());                                                        // (that one went to the other listener)
    SharedPointer<ITcpSocket> client = lan.b.tcp_open();
    CHECK(client->connect(v4(10, 0, 0, 11), 8100));
    SharedPointer<ITcpSocket> accepted = accept_one(lan, *listener, *client);
    CHECK(accepted && accepted->local_ip() == IpAddress(v4(10, 0, 0, 11)));

    // A client bound to 192.168.5.1 connects to B's primary address 10.0.0.2: B answers to 192.168.5.1, on its own secondary subnet.
    SharedPointer<ITcpSocket> b_listener = lan.b.tcp_open();
    CHECK(b_listener->listen(8200));
    SharedPointer<ITcpSocket> bound_client = lan.a.tcp_open();
    CHECK(bound_client->bind_address(IpAddress(v4(192, 168, 5, 1))));
    CHECK(bound_client->connect(v4(10, 0, 0, 2), 8200));
    SharedPointer<ITcpSocket> b_accepted = accept_one(lan, *b_listener, *bound_client);
    CHECK(b_accepted && b_accepted->remote_ip() == IpAddress(v4(192, 168, 5, 1)) && b_accepted->local_ip() == IpAddress(v4(10, 0, 0, 2)));
    CHECK(bound_client->local_ip() == IpAddress(v4(192, 168, 5, 1)));
    if (b_accepted) CHECK(exchange(lan, *bound_client, *b_accepted, "bound client"));
    // A socket bound to an IPv4 address cannot connect to an IPv6 one.
    SharedPointer<ITcpSocket> mixed = lan.a.tcp_open();
    CHECK(mixed->bind_address(IpAddress(v4(10, 0, 0, 11))) && !mixed->connect_ip(IpAddress(v6("2001:db8::2")), 80));
  }

  // --- an address taken away is no longer answered for
  CHECK(lan.a.remove_address(IpAddress(v4(10, 0, 0, 11))));
  CHECK(!lan.b.ping(v4(10, 0, 0, 11), 300, &rtt));
  CHECK(lan.b.ping(v4(192, 168, 5, 1), 2000, &rtt));
  CHECK(!lan.a.send_ip_from_to(IpAddress(v4(10, 0, 0, 11)), IpAddress(v4(10, 0, 0, 2)), kProtocolUdp, ConstByteView()));   // (no longer ours)

  // --- broadcasts on a secondary subnet are taken; a /31 has none
  {
    SharedPointer<IUdpSocket> server = lan.a.udp_open(7100);
    SharedPointer<IUdpSocket> client = lan.b.udp_open(0);
    const uint8_t hello[] = {'b'};
    CHECK(client->send_to(v4(192, 168, 5, 255), 7100, ConstByteView(hello, 1)));
    lan.step(10);
    uint8_t buffer[8];
    IpAddress from, to;
    uint16_t port = 0;
    uint32_t length = 0;
    CHECK(server->receive_from_to(ByteView(buffer, sizeof buffer), &from, &port, &to, &length) && to == IpAddress(v4(192, 168, 5, 255)));
    CHECK(from == IpAddress(v4(192, 168, 5, 2)));
  }
  if (g_failures == 0) std::printf("multi-address IPv4: ok\n");
}

static void test_ipv6() {
  Lan lan;
  lan.configure_static();
  lan.a.set_manual_ipv6(true);
  lan.b.set_manual_ipv6(true);
  lan.a.configure6(v6("2001:db8:1::1"), 64, kIpv6Any, kIpv6Any);
  lan.b.configure6(v6("2001:db8:1::2"), 64, kIpv6Any, kIpv6Any);
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(v6("fe80::99")), 64}));   // (the link-local address comes from the MAC address)
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(v6("ff02::1")), 64}));
  CHECK(!lan.a.add_address(InterfaceAddress{IpAddress(v6("2001:db8::5")), 129}));
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v6("2001:db8:1::11")), 64}));
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v6("fd00:5::1")), 64}));
  CHECK(lan.b.add_address(InterfaceAddress{IpAddress(v6("fd00:5::2")), 64}));
  InterfaceAddress list[20];
  CHECK(lan.a.addresses(ArrayView<InterfaceAddress>(list)) == 4);   // 10.0.0.1, 2001:db8:1::1, 2001:db8:1::11, fd00:5::1
  CHECK(list[1] == (InterfaceAddress{IpAddress(v6("2001:db8:1::1")), 64}) && list[3] == (InterfaceAddress{IpAddress(v6("fd00:5::1")), 64}));

  // RFC 6724: the destination itself (rule 1), the scope (rule 2), the label (rule 6), the longest prefix (rule 8), the primary one on a tie.
  CHECK(lan.a.source_for6(v6("fd00:5::1")) == v6("fd00:5::1"));
  CHECK(lan.a.source_for6(v6("fd00:5::2")) == v6("fd00:5::1"));
  CHECK(lan.a.source_for6(v6("fd00:77::1")) == v6("fd00:5::1"));          // (a unique local destination: the unique local label)
  CHECK(lan.a.source_for6(v6("2001:db8:2::1")) == v6("2001:db8:1::1"));    // (a global one: the global label; the primary wins the tie)
  CHECK(lan.a.source_for6(v6("2001:db8:1::99")) == v6("2001:db8:1::1"));   // (both share the /64 with it: the primary one)
  CHECK(lan.a.source_for6(v6("fe80::2")).is_link_local());                  // (link scope)
  CHECK(lan.a.source_for6(v6("ff02::1")).is_link_local());
  CHECK(lan.a.source_for6(v6("ff0e::1")) == v6("2001:db8:1::1"));          // (a global multicast group)
  {  // rule 8 decides between two global addresses: the longer common prefix, counted up to each address's own prefix length
    Lan other;
    other.a.set_manual_ipv6(true);
    other.a.configure6(v6("2001:db8:aaaa::1"), 48, kIpv6Any, kIpv6Any);
    CHECK(other.a.add_address(InterfaceAddress{IpAddress(v6("2001:db8:bbbb::1")), 48}));
    CHECK(other.a.source_for6(v6("2001:db8:bbbb:1::5")) == v6("2001:db8:bbbb::1"));
    CHECK(other.a.source_for6(v6("2001:db8:aaab::5")) == v6("2001:db8:aaaa::1"));
    // Without a global address a global destination has no source (a link-local one cannot reach it).
    Lan bare;
    bare.a.set_manual_ipv6(true);
    CHECK(bare.a.add_address(InterfaceAddress{IpAddress(v6("fd00:1::1")), 64}));   // (turns IPv6 on for the manual stack)
    CHECK(bare.a.source_for6(v6("fd00:1::2")) == v6("fd00:1::1"));
    CHECK(bare.a.configuration6().link_local_ready);
  }

  // Neighbor discovery and echo for each address (B solicits each; A answers for the secondary ones too).
  std::vector<Seen> frames;
  lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { frames.push_back(parse_frame(f, from)); };
  uint32_t rtt = 0;
  for (const char* text : {"2001:db8:1::1", "2001:db8:1::11", "fd00:5::1"}) {
    const Ipv6Address target = v6(text);
    frames.clear();
    CHECK(lan.b.ping6(target, 2000, &rtt));
    bool advertised = false, echoed = false;
    for (const Seen& s : frames) {
      advertised |= s.from == 0 && s.ether_type == kEtherTypeIpv6 && s.protocol == kProtocolIcmpv6 && s.source6 == target && !(s.destination6 == target);
      echoed |= s.from == 0 && s.ether_type == kEtherTypeIpv6 && s.source6 == target;
    }
    CHECK(echoed && advertised);
  }

  // TCP over IPv6 to a secondary address, and a UDP socket bound to one.
  SharedPointer<ITcpSocket> listener = lan.a.tcp_open();
  CHECK(listener->listen_families(8300, IpFamilies::V6));
  SharedPointer<ITcpSocket> client = lan.b.tcp_open();
  CHECK(client->connect_ip(IpAddress(v6("fd00:5::1")), 8300));
  SharedPointer<ITcpSocket> accepted = accept_one(lan, *listener, *client);
  CHECK(accepted && accepted->local_ip() == IpAddress(v6("fd00:5::1")));
  CHECK(client->local_ip() == IpAddress(v6("fd00:5::2")));   // (B's source selection: the address on that subnet)
  if (accepted) CHECK(exchange(lan, *accepted, *client, "over IPv6"));
  SharedPointer<IUdpSocket> bound = lan.a.udp_open_at(IpAddress(v6("2001:db8:1::11")), 7200, IpFamilies::Both);
  SharedPointer<IUdpSocket> peer = lan.b.udp_open(0);
  CHECK(bound && peer);
  const uint8_t ping[] = {'p'};
  CHECK(peer->send_to_ip(IpAddress(v6("2001:db8:1::1")), 7200, ConstByteView(ping, 1)));    // (not the bound address: not for it)
  CHECK(peer->send_to_ip(IpAddress(v6("2001:db8:1::11")), 7200, ConstByteView(ping, 1)));
  lan.step(20);
  uint8_t buffer[8];
  IpAddress from;
  uint16_t port = 0;
  uint32_t length = 0;
  CHECK(bound->receive_from_ip(ByteView(buffer, sizeof buffer), &from, &port, &length) && bound->pending() == 0);
  CHECK(bound->send_to_ip(from, port, ConstByteView(ping, 1)));
  lan.step(10);
  IpAddress answered;
  CHECK(peer->receive_from_ip(ByteView(buffer, sizeof buffer), &answered, &port, &length) && answered == IpAddress(v6("2001:db8:1::11")));
  CHECK(!bound->send_to(v4(10, 0, 0, 2), port, ConstByteView(ping, 1)));   // (no IPv4 from an IPv6 address)
  if (g_failures == 0) std::printf("multi-address IPv6: ok\n");
}

// Raw sockets bound to one address (Linux's raw_v4_match / raw_v6_match, and what raw_sendmsg sends from): a bound socket hears only packets sent
// to its address and sends from it, an unbound one hears packets to every address and sends from the route's, a connected one hears only its
// peer; a whole IPv4 packet (IP_HDRINCL) keeps the source address its header names, and a zero one becomes the bound address.
constexpr uint8_t kTestProtocol = 253;      // (RFC 3692's experimental protocol: nothing in the stack answers it)

// Takes every packet waiting at `socket`: the senders and the addresses they were sent to.
static std::vector<std::pair<IpAddress, IpAddress>> drain(IRawSocket& socket) {
  std::vector<std::pair<IpAddress, IpAddress>> got;
  uint8_t buffer[256];
  IpAddress from, to;
  uint16_t port = 0;
  uint32_t length = 0;
  while (socket.receive_from_to(ByteView(buffer, sizeof buffer), &from, &port, &to, &length)) got.emplace_back(from, to);
  return got;
}

static void test_raw_ipv4() {
  Lan lan;
  lan.configure_static();
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(10, 0, 0, 11)), 24}));
  CHECK(lan.b.add_address(InterfaceAddress{IpAddress(v4(10, 0, 0, 12)), 24}));
  std::vector<Seen> frames;
  lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { frames.push_back(parse_frame(f, from)); };
  SharedPointer<IRawSocket> bound = lan.a.raw_open(false, kTestProtocol, RawKind::Packets, 0);
  SharedPointer<IRawSocket> unbound = lan.a.raw_open(false, kTestProtocol, RawKind::Packets, 0);
  SharedPointer<IRawSocket> connected = lan.a.raw_open(false, kTestProtocol, RawKind::Packets, 0);
  SharedPointer<IRawSocket> peer = lan.b.raw_open(false, kTestProtocol, RawKind::Packets, 0);
  SharedPointer<IRawSocket> peer_secondary = lan.b.raw_open(false, kTestProtocol, RawKind::Packets, 0);
  CHECK(bound && unbound && connected && peer && peer_secondary);
  if (!bound || !unbound || !connected || !peer || !peer_secondary) return;
  bound->set_local(IpAddress(v4(10, 0, 0, 11)), true);
  connected->set_peer(IpAddress(v4(10, 0, 0, 2)));
  peer_secondary->set_local(IpAddress(v4(10, 0, 0, 12)), true);
  CHECK(bound->local_ip() == IpAddress(v4(10, 0, 0, 11)) && unbound->local_ip().is_unspecified());

  // --- receiving: B sends to the primary address and to the secondary one, from its primary one and from its secondary one
  const uint8_t message[] = {1, 2, 3, 4};
  CHECK(peer->send_to_ip(IpAddress(v4(10, 0, 0, 1)), 0, ConstByteView(message, 4)));
  lan.step(20);
  CHECK(peer->send_to_ip(IpAddress(v4(10, 0, 0, 11)), 0, ConstByteView(message, 4)));
  lan.step(20);
  CHECK(peer_secondary->send_to_ip(IpAddress(v4(10, 0, 0, 11)), 0, ConstByteView(message, 4)));
  lan.step(20);
  const auto at_bound = drain(*bound), at_unbound = drain(*unbound), at_connected = drain(*connected);
  CHECK(at_bound.size() == 2);      // (both sent to 10.0.0.11; the one to 10.0.0.1 is not for it)
  for (const auto& [from, to] : at_bound) CHECK(to == IpAddress(v4(10, 0, 0, 11)));
  CHECK(at_bound.size() == 2 && at_bound[0].first == IpAddress(v4(10, 0, 0, 2)) && at_bound[1].first == IpAddress(v4(10, 0, 0, 12)));
  CHECK(at_unbound.size() == 3);    // (an unbound one hears all of them)
  CHECK(at_unbound.size() == 3 && at_unbound[0].second == IpAddress(v4(10, 0, 0, 1)) && at_unbound[1].second == IpAddress(v4(10, 0, 0, 11)));
  CHECK(at_connected.size() == 2);  // (connected to 10.0.0.2: not the one from 10.0.0.12)
  for (const auto& [from, to] : at_connected) CHECK(from == IpAddress(v4(10, 0, 0, 2)));

  // --- sending: the bound one from its address, the unbound one from the route's
  frames.clear();
  CHECK(bound->send_to_ip(IpAddress(v4(10, 0, 0, 2)), 0, ConstByteView(message, 4)));
  lan.step(20);
  CHECK(unbound->send_to_ip(IpAddress(v4(10, 0, 0, 2)), 0, ConstByteView(message, 4)));
  lan.step(20);
  std::vector<Ipv4Address> sources;
  for (const Seen& s : frames)
    if (s.from == 0 && s.ether_type == kEtherTypeIpv4 && s.protocol == kTestProtocol) sources.push_back(s.source);
  CHECK(sources.size() == 2 && sources[0] == v4(10, 0, 0, 11) && sources[1] == v4(10, 0, 0, 1));
  const auto at_peer = drain(*peer);
  CHECK(at_peer.size() == 2 && at_peer[0].first == IpAddress(v4(10, 0, 0, 11)) && at_peer[1].first == IpAddress(v4(10, 0, 0, 1)));
  CHECK(drain(*peer_secondary).empty());      // (bound to 10.0.0.12: neither was sent there)

  // --- a source named for one packet comes first (sendmsg's IP_PKTINFO)
  frames.clear();
  CHECK(bound->send_from_to(IpAddress(v4(10, 0, 0, 1)), IpAddress(v4(10, 0, 0, 2)), ConstByteView(message, 4)));
  lan.step(20);
  sources.clear();
  for (const Seen& s : frames)
    if (s.from == 0 && s.ether_type == kEtherTypeIpv4 && s.protocol == kTestProtocol) sources.push_back(s.source);
  CHECK(sources.size() == 1 && sources[0] == v4(10, 0, 0, 1));
  (void)drain(*peer);

  // --- IP_HDRINCL: the header's source address is sent; a zero one becomes the bound address
  bound->set_header_included(true);
  uint8_t packet[24] = {0x45, 0, 0, 24, 0, 0, 0, 0, 64, kTestProtocol, 0, 0, 0, 0, 0, 0, 10, 0, 0, 2, 9, 8, 7, 6};
  frames.clear();
  CHECK(bound->send_to_ip(IpAddress(v4(10, 0, 0, 2)), 0, ConstByteView(packet, sizeof packet)));      // (source 0.0.0.0)
  lan.step(20);
  packet[12] = 10, packet[13] = 0, packet[14] = 0, packet[15] = 1;
  CHECK(bound->send_to_ip(IpAddress(v4(10, 0, 0, 2)), 0, ConstByteView(packet, sizeof packet)));      // (source 10.0.0.1)
  lan.step(20);
  sources.clear();
  for (const Seen& s : frames)
    if (s.from == 0 && s.ether_type == kEtherTypeIpv4 && s.protocol == kTestProtocol) sources.push_back(s.source);
  CHECK(sources.size() == 2 && sources[0] == v4(10, 0, 0, 11) && sources[1] == v4(10, 0, 0, 1));
  bound->set_header_included(false);

  // --- bound again to nothing: it hears every address once more
  bound->set_local(IpAddress(), false);
  CHECK(peer->send_to_ip(IpAddress(v4(10, 0, 0, 1)), 0, ConstByteView(message, 4)));
  lan.step(20);
  CHECK(drain(*bound).size() == 1);
  if (g_failures == 0) std::printf("multi-address raw IPv4: ok\n");
}

static void test_raw_ipv6() {
  Lan lan;
  lan.configure_static();
  lan.a.set_manual_ipv6(true);
  lan.b.set_manual_ipv6(true);
  lan.a.configure6(v6("2001:db8:1::1"), 64, kIpv6Any, kIpv6Any);
  lan.b.configure6(v6("2001:db8:1::2"), 64, kIpv6Any, kIpv6Any);
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v6("2001:db8:1::11")), 64}));
  std::vector<Seen> frames;
  lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { frames.push_back(parse_frame(f, from)); };
  SharedPointer<IRawSocket> bound = lan.a.raw_open(true, kTestProtocol, RawKind::Packets, 0);
  SharedPointer<IRawSocket> unbound = lan.a.raw_open(true, kTestProtocol, RawKind::Packets, 0);
  SharedPointer<IRawSocket> peer = lan.b.raw_open(true, kTestProtocol, RawKind::Packets, 0);
  CHECK(bound && unbound && peer);
  if (!bound || !unbound || !peer) return;
  bound->set_local(IpAddress(v6("2001:db8:1::11")), true);
  lan.step(50);   // (neighbor discovery settles)

  const uint8_t message[] = {5, 6, 7, 8};
  CHECK(peer->send_to_ip(IpAddress(v6("2001:db8:1::1")), 0, ConstByteView(message, 4)));
  lan.step(50);
  CHECK(peer->send_to_ip(IpAddress(v6("2001:db8:1::11")), 0, ConstByteView(message, 4)));
  lan.step(50);
  CHECK(peer->send_to_ip(IpAddress(v6("ff02::1")), 0, ConstByteView(message, 4)));      // (all nodes: a group address)
  lan.step(50);
  const auto at_bound = drain(*bound), at_unbound = drain(*unbound);
  // (to the bound address, and to the group: rawv6's inet6_mc_check passes a group the socket has no membership list for, mc_all being on)
  CHECK(at_bound.size() == 2 && at_bound[0].second == IpAddress(v6("2001:db8:1::11")) && at_bound[1].second == IpAddress(v6("ff02::1")));
  CHECK(at_unbound.size() == 3 && at_unbound[0].second == IpAddress(v6("2001:db8:1::1")));

  frames.clear();
  CHECK(bound->send_to_ip(IpAddress(v6("2001:db8:1::2")), 0, ConstByteView(message, 4)));
  lan.step(50);
  CHECK(unbound->send_to_ip(IpAddress(v6("2001:db8:1::2")), 0, ConstByteView(message, 4)));
  lan.step(50);
  CHECK(bound->send_from_to(IpAddress(v6("2001:db8:1::1")), IpAddress(v6("2001:db8:1::2")), ConstByteView(message, 4)));      // (IPV6_PKTINFO's)
  lan.step(50);
  std::vector<Ipv6Address> sources;
  for (const Seen& s : frames)
    if (s.from == 0 && s.ether_type == kEtherTypeIpv6 && s.protocol == kTestProtocol) sources.push_back(s.source6);
  CHECK(sources.size() == 3 && sources[0] == v6("2001:db8:1::11") && sources[1] == v6("2001:db8:1::1") && sources[2] == v6("2001:db8:1::1"));
  const auto at_peer = drain(*peer);
  CHECK(at_peer.size() == 3 && at_peer[0].first == IpAddress(v6("2001:db8:1::11")));
  CHECK(!bound->send_from_to(IpAddress(v4(10, 0, 0, 1)), IpAddress(v6("2001:db8:1::2")), ConstByteView(message, 4)));      // (no IPv4 source)
  if (g_failures == 0) std::printf("multi-address raw IPv6: ok\n");
}

// The routing helpers see the secondary subnets (a stack set with one interface is enough).
static void test_routing() {
  Lan lan;
  lan.configure_static();
  CHECK(!stack_on_network(lan.a, IpAddress(v4(192, 168, 5, 9))));
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(192, 168, 5, 1)), 24}));
  CHECK(stack_on_network(lan.a, IpAddress(v4(192, 168, 5, 9))));
  CHECK(stack_has_subnet(lan.a, IpAddress(v4(192, 168, 5, 9))) && stack_has_subnet(lan.a, IpAddress(v4(10, 0, 0, 9))));
  CHECK(!stack_has_subnet(lan.a, IpAddress(v4(192, 168, 6, 9))) && !stack_has_subnet(lan.a, IpAddress(v4(255, 255, 255, 255))));
  CHECK(lan.a.add_address(InterfaceAddress{IpAddress(v4(172, 20, 0, 1)), 0}));   // (a /0 is no subnet to route by)
  CHECK(!stack_has_subnet(lan.a, IpAddress(v4(8, 8, 8, 8))));
  if (g_failures == 0) std::printf("multi-address routing: ok\n");
}

int main() {
  test_ipv4();
  test_ipv6();
  test_raw_ipv4();
  test_raw_ipv6();
  test_routing();
  if (g_failures) {
    std::printf("NetworkMultiAddressTest: %d failed\n", g_failures);
    return 1;
  }
  std::printf("NetworkMultiAddressTest: all passed\n");
  return 0;
}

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

// WireGuardTestServer: a WireGuard server on the host for a TheoryCraftOS guest (in QEMU) to connect to, for end-to-end tests of the
// WireGuard VPN client. No root, no TUN device, no kernel module: it listens on a real UDP socket of the host and runs the network behind
// the tunnel in user space, with TheoryCraftOS's own network stack (NetworkStack on a TunnelInterface, as tests/VpnHarness.hpp does) and
// the WireGuard peer of tests/WireGuardPeer.hpp (written from the whitepaper, independently of the client).
//
// Build:   tests/run_host_tests.sh WireGuardTestServer        (builds $TMPDIR/tcos-host-tests/WireGuardTestServer, does not run it)
// Run:     $TMPDIR/tcos-host-tests/WireGuardTestServer [options]
//
//   --port N               UDP port to listen on, IPv4 and IPv6 (default 51820). From a QEMU guest with user networking (slirp) the host
//                          is 10.0.2.2, so the guest's Endpoint is 10.0.2.2:51820.
//   --server-private KEY   the server's private key, base64 (default below)
//   --client-public KEY    the one client's public key it accepts, base64 (default below)
//   --psk KEY              a preshared key, base64 (default: none)
//   --under-load           answer every initiation without a valid MAC2 with a cookie reply (tests the client's cookie handling)
//   --verbose              log handshakes and a line of counters every 10 s
//   --print-config         print the client's wg-quick configuration for these keys and exit
//
// Default keys (test keys, published here: never use them for anything real):
//   server private  8LoxLWO9Zc9j9R5YnffBBaF2a8WomHKaegRoEMKk2l8=    server public  uvnl8CMKWpUklym1ObfBcOaXFUZ6D1ECQUA4o/UYu3w=
//   client private  OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=    client public  wr2ZQeTr9R3jg1WicHOVNYcEjbEox4DOIE6OnpTci1A=
//   a preshared key to use with --psk: BDEgAu2aFnEE4g7dzHJFWxhzB3+TMmmQ6Hy1l02NvSs=
//
// Inside the tunnel:
//   server  10.66.0.1/24 and fd66::1/64: answers ICMP echo (ping) and ICMPv6 echo, and runs a TCP echo and a UDP echo on port 7
//   client  10.66.0.2/32 and fd66::2/128 (its Address lines), DNS none; AllowedIPs 10.66.0.0/24, fd66::/64
// The client's configuration (wg-quick), as --print-config writes it:
//   [Interface]
//   PrivateKey = OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=
//   Address = 10.66.0.2/32, fd66::2/128
//   [Peer]
//   PublicKey = uvnl8CMKWpUklym1ObfBcOaXFUZ6D1ECQUA4o/UYu3w=
//   AllowedIPs = 10.66.0.0/24, fd66::/64
//   Endpoint = 10.0.2.2:51820
//   PersistentKeepalive = 25
//
// The server stops on SIGINT or SIGTERM and prints its counters.
#include <arpa/inet.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <netinet/in.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/NetworkStack.hpp"
#include "Network/Vpn/TunnelInterface.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"
#include "WireGuardPeer.hpp"

using namespace network;
using namespace network::vpn;

namespace {

constexpr const char* kServerPrivate = "8LoxLWO9Zc9j9R5YnffBBaF2a8WomHKaegRoEMKk2l8=";
constexpr const char* kClientPublic = "wr2ZQeTr9R3jg1WicHOVNYcEjbEox4DOIE6OnpTci1A=";
constexpr const char* kClientPrivate = "OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=";

volatile sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? aligned_alloc(64, (size + 63) / 64 * 64) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    if (alignment < 64) alignment = 64;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { free(p); }
};

struct HostClock final : hardware::IClock {
  const char* name() const override { return "host monotonic clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint64_t now_us() const override {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000 + uint64_t(t.tv_nsec) / 1000;
  }
};

bool key_arg(const char* text, wgtest::Bytes* out) {
  uint8_t k[32];
  if (!wireguard_key_from_base64(StringView(text), k)) return false;
  *out = wgtest::Bytes(k, k + 32);
  return true;
}

std::string base64_of(const wgtest::Bytes& key) {
  HostAllocator a;
  String s(a);
  uint8_t k[32];
  memcpy(k, key.data(), 32);
  if (!wireguard_key_to_base64(k, &s)) return std::string();
  return std::string(s.view().data(), s.view().size());
}

// The host's address of a datagram as TheoryCraftOS's (an IPv4-mapped IPv6 address becomes IPv4).
wgtest::Endpoint from_sockaddr(const sockaddr_in6& s) {
  wgtest::Endpoint e;
  e.port = ntohs(s.sin6_port);
  if (IN6_IS_ADDR_V4MAPPED(&s.sin6_addr)) {
    const uint8_t* b = s.sin6_addr.s6_addr + 12;
    e.address = IpAddress(Ipv4Address::make(b[0], b[1], b[2], b[3]));
  } else {
    Ipv6Address a;
    memcpy(a.bytes, s.sin6_addr.s6_addr, 16);
    e.address = IpAddress(a);
  }
  return e;
}

sockaddr_in6 to_sockaddr(const wgtest::Endpoint& e) {
  sockaddr_in6 s{};
  s.sin6_family = AF_INET6;
  s.sin6_port = htons(e.port);
  if (e.address.v6) {
    memcpy(s.sin6_addr.s6_addr, e.address.ipv6.bytes, 16);
  } else {
    s.sin6_addr.s6_addr[10] = s.sin6_addr.s6_addr[11] = 0xFF;
    memcpy(s.sin6_addr.s6_addr + 12, e.address.ipv4.octets, 4);
  }
  return s;
}

void print_config(const std::string& server_public, const char* psk, uint16_t port) {
  std::printf("[Interface]\nPrivateKey = %s\nAddress = 10.66.0.2/32, fd66::2/128\n\n[Peer]\nPublicKey = %s\n", kClientPrivate, server_public.c_str());
  if (psk) std::printf("PresharedKey = %s\n", psk);
  std::printf("AllowedIPs = 10.66.0.0/24, fd66::/64\nEndpoint = 10.0.2.2:%u\nPersistentKeepalive = 25\n", port);
}

}  // namespace

int main(int argc, char** argv) {
  uint16_t port = 51820;
  const char* server_private = kServerPrivate;
  const char* client_public = kClientPublic;
  const char* psk_text = nullptr;
  bool under_load = false, verbose = false, only_config = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool has_value = i + 1 < argc;
    if (a == "--port" && has_value) port = static_cast<uint16_t>(atoi(argv[++i]));
    else if (a == "--server-private" && has_value) server_private = argv[++i];
    else if (a == "--client-public" && has_value) client_public = argv[++i];
    else if (a == "--psk" && has_value) psk_text = argv[++i];
    else if (a == "--under-load") under_load = true;
    else if (a == "--verbose") verbose = true;
    else if (a == "--print-config") only_config = true;
    else {
      std::fprintf(stderr, "usage: %s [--port N] [--server-private KEY] [--client-public KEY] [--psk KEY] [--under-load] [--verbose] [--print-config]\n", argv[0]);
      return 2;
    }
  }

  wgtest::Peer peer;
  wgtest::Bytes server_key, client_key, psk;
  if (!key_arg(server_private, &server_key) || !key_arg(client_public, &client_key) || (psk_text && !key_arg(psk_text, &psk))) {
    std::fprintf(stderr, "a key is not a WireGuard key (44 characters of base64)\n");
    return 2;
  }
  peer.random = [](uint8_t* p, size_t n) {
    while (n) {
      const ssize_t got = getrandom(p, n, 0);
      if (got <= 0) abort();
      p += got;
      n -= static_cast<size_t>(got);
    }
  };
  peer.configure(server_key, client_key, psk_text ? &psk : nullptr);
  const std::string server_public = base64_of(peer.public_key);
  if (only_config) {
    print_config(server_public, psk_text, port);
    return 0;
  }
  peer.under_load = under_load;
  peer.log = [&](const std::string& s) {
    if (verbose) std::fprintf(stderr, "wg: %s\n", s.c_str());
  };

  // The network behind the tunnel.
  HostAllocator alloc;
  HostClock clock;
  TunnelInterface tunnel(alloc);
  NetworkStack inner(tunnel, clock, alloc);
  inner.set_manual_ipv6(true);
  if (!tunnel.initialize() || !inner.initialize()) {
    std::fprintf(stderr, "the inner network stack did not start\n");
    return 1;
  }
  TunnelAddresses far;
  far.ipv4 = Ipv4Address::make(10, 66, 0, 1);
  far.ipv4_prefix = 24;
  parse_ipv6("fd66::1", &far.ipv6);
  far.ipv6_prefix = 64;
  far.mtu = kWireGuardDefaultMtu;
  tunnel.set_up(far);
  IpConfiguration c;
  c.address = far.ipv4;
  c.netmask = netmask_from_length(24);
  c.gateway = Ipv4Address::make(10, 66, 0, 254);
  inner.configure(c);
  inner.configure6(far.ipv6, 64, TunnelInterface::kPeerLinkLocal, kIpv6Any);
  SharedPointer<ITcpSocket> listener = inner.tcp_open();
  SharedPointer<IUdpSocket> udp_echo = inner.udp_open(7);
  if (!listener || !listener->listen(7) || !udp_echo) {
    std::fprintf(stderr, "the echo services did not start\n");
    return 1;
  }
  std::vector<SharedPointer<ITcpSocket>> connections;

  // The host's UDP socket, IPv4 and IPv6.
  const int fd = socket(AF_INET6, SOCK_DGRAM, 0);
  const int zero = 0;
  sockaddr_in6 any{};
  any.sin6_family = AF_INET6;
  any.sin6_addr = in6addr_any;
  any.sin6_port = htons(port);
  if (fd < 0 || setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero) != 0 || bind(fd, reinterpret_cast<sockaddr*>(&any), sizeof any) != 0) {
    std::perror("UDP socket");
    return 1;
  }
  peer.send_udp = [&](const wgtest::Bytes& d, const wgtest::Endpoint& to) {
    const sockaddr_in6 s = to_sockaddr(to);
    if (sendto(fd, d.data(), d.size(), 0, reinterpret_cast<const sockaddr*>(&s), sizeof s) < 0 && verbose) std::perror("sendto");
  };
  peer.deliver = [&](const wgtest::Bytes& p) { tunnel.deliver(ConstByteView(p.data(), p.size())); };

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  std::printf("WireGuardTestServer: listening on UDP port %u; server public key %s; tunnel 10.66.0.1/24, fd66::1/64%s%s\n", port,
              server_public.c_str(), psk_text ? "; preshared key" : "", under_load ? "; under load" : "");
  std::fflush(stdout);

  uint64_t next_report = clock.now_ms() + 10000;
  while (!g_stop) {
    pollfd p{fd, POLLIN, 0};
    (void)::poll(&p, 1, 5);
    peer.now_ms = clock.now_ms();
    peer.wall_seconds = static_cast<uint64_t>(time(nullptr));
    tunnel.set_time(peer.now_ms);
    for (;;) {
      uint8_t buffer[2048];
      sockaddr_in6 from{};
      socklen_t from_length = sizeof from;
      const ssize_t n = recvfrom(fd, buffer, sizeof buffer, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &from_length);
      if (n <= 0) break;
      peer.receive(buffer, static_cast<size_t>(n), from_sockaddr(from));
    }
    inner.poll();
    uint8_t packet[hardware::kEthernetMaxFrame];
    uint32_t length = 0;
    while (tunnel.take_outbound(ByteView(packet), &length)) peer.send_inner(packet, length);
    // The echo services.
    for (SharedPointer<ITcpSocket> s; (s = listener->accept());) connections.push_back(s);
    for (auto& s : connections) {
      uint8_t data[4096];
      const uint32_t n = s->receive(ByteView(data));
      for (uint32_t w = 0; w < n;) {
        const uint32_t k = s->send(ConstByteView(data + w, n - w));
        if (!k) break;
        w += k;
      }
      if (s->peer_closed() && s->state() == TcpState::CloseWait) s->close();
    }
    for (;;) {
      uint8_t data[2048];
      IpAddress from;
      uint16_t from_port = 0;
      uint32_t n = 0;
      if (!udp_echo->receive_from_ip(ByteView(data), &from, &from_port, &n)) break;
      udp_echo->send_to_ip(from, from_port, ConstByteView(data, n < sizeof data ? n : sizeof data));
    }
    if (verbose && peer.now_ms >= next_report) {
      next_report = peer.now_ms + 10000;
      std::fprintf(stderr, "wg: initiations %lu, cookies %lu, handshakes %lu, data %lu, keepalives %lu, rejected %lu, replays %lu\n",
                   (unsigned long)peer.initiations, (unsigned long)peer.cookies_sent, (unsigned long)peer.handshakes, (unsigned long)peer.data_packets,
                   (unsigned long)peer.keepalives, (unsigned long)peer.rejected, (unsigned long)peer.replays);
    }
  }
  close(fd);
  std::printf("WireGuardTestServer: initiations %lu, handshakes %lu, data packets %lu, keepalives %lu, rejected %lu\n", (unsigned long)peer.initiations,
              (unsigned long)peer.handshakes, (unsigned long)peer.data_packets, (unsigned long)peer.keepalives, (unsigned long)peer.rejected);
  return 0;
}

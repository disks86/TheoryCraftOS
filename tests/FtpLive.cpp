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

// Command-line FTPS client for trying FtpFileSystem against real servers (and tests/ftps_test_server.py) on the machine's own sockets:
//   FtpLive [--user U] [--password P] [--pin HEX] [--ask | --confirm] [--security auto|explicit|implicit|plain] [--active] [--limit N]
//           [--nat PMPPORT SSDPPORT] [--active-address interface|mapped|IP] [--active-ports FIRST LAST]
//           [--proxy socks5|socks4a|http HOST:PORT] [--proxy-user U] [--proxy-password P] COMMAND ARGS...
//   ls PATH | stat PATH | cat PATH | put PATH LOCALFILE | write PATH TEXT | append PATH TEXT | rm PATH | mkdir PATH | mv FROM TO | truncate PATH SIZE | range PATH OFFSET LENGTH
//   touch PATH SECONDS | readonly PATH 0|1 | chmod PATH OCTAL | home PATH | pair PATH OTHERPATH | interleave PATH TEXT MORETEXT
// PATH is a path in the FTPS filesystem: /server[:port]/dir/file (port 990: implicit TLS; an IPv6 server is /[::1]:port/...). `info` connects.
// --active: the server connects back for the data (PORT, EPRT). --limit: how many connections the server may have. --proxy: through that
// proxy. ls and stat print the Unix permissions as mode=OCTAL when the server tells them. home prints the folder the login starts in. pair
// reads two files in turns, both open at once, and prints their sizes and whether any transfer had to be started again. interleave writes
// TEXT, lists the file's folder, writes MORETEXT, with the file open all the while. --pin: the certificate
// fingerprint (SHA-256 of the DER, hex) to expect from the first server in the path. --ask: the server's certificate is not trusted until
// confirmed (the command then fails with "untrusted host"); --confirm: the same, and the certificate the server showed is printed and
// confirmed before the command runs. --security: how the server is talked to (plain: no TLS at all). touch sets the modification time
// (seconds since 1970). --nat: this machine is behind a NAT router at 127.0.0.1 that takes PCP and NAT-PMP on the first port and SSDP
// searches on the second (tests/portmap_test_gateway.py), and active mode asks it for a port (FtpActiveAddress::Mapped, as loopback
// addresses do not look like NAT). --active-address: the address active mode tells the server (the interface's, the router's, or the one
// given); --active-ports: the ports active mode listens on. Exit 0 on success; 1 with the status on failure; 2 for bad arguments.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>
#include "PosixNetwork.hpp"
#include <vector>
#include "Crypto/Random.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Ftp/FtpFileSystem.hpp"
#include "Network/PortMapping/PortMapper.hpp"

using namespace network;
using namespace filesystem;

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t) override { return size ? malloc(size) : nullptr; }
  void deallocate(void* p) override { free(p); }
};

struct UrandomEntropy final : crypto::IEntropySource {
  bool read(ByteView out) override {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
  }
};

// A TCP socket of the machine, over IPv4 or IPv6, that can also listen (PosixTcpSocket connects over IPv4 only).
struct LiveSocket final : ITcpSocket {
  allocators::IAllocator& allocator;
  int fd = -1;
  bool connected = false, listening = false, failed_flag = false, closed_by_peer = false, shut = false;
  IpAddress remote;
  uint16_t remote_port_number = 0, local_port_number = 0;

  explicit LiveSocket(allocators::IAllocator& a) : allocator(a) {}
  ~LiveSocket() { if (fd >= 0) ::close(fd); }
  void update() const {
    LiveSocket* self = const_cast<LiveSocket*>(this);
    if (fd < 0 || connected || listening || failed_flag) return;
    pollfd p{fd, POLLOUT, 0};
    if (::poll(&p, 1, 0) > 0) {
      int err = 0;
      socklen_t l = sizeof err;
      getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l);
      if (err || (p.revents & (POLLERR | POLLHUP))) self->failed_flag = true;
      else self->connected = true;
    }
  }
  static socklen_t fill(const IpAddress& address, uint16_t port, sockaddr_storage* out) {
    memset(out, 0, sizeof *out);
    if (address.v6) {
      sockaddr_in6* a = reinterpret_cast<sockaddr_in6*>(out);
      a->sin6_family = AF_INET6;
      a->sin6_port = htons(port);
      memcpy(&a->sin6_addr, address.ipv6.bytes, 16);
      return sizeof *a;
    }
    sockaddr_in* a = reinterpret_cast<sockaddr_in*>(out);
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    a->sin_addr.s_addr = htonl(address.ipv4.value());
    return sizeof *a;
  }
  static IpAddress read(const sockaddr_storage& from) {
    if (from.ss_family == AF_INET6) {
      Ipv6Address a{};
      memcpy(a.bytes, &reinterpret_cast<const sockaddr_in6*>(&from)->sin6_addr, 16);
      return IpAddress(a);
    }
    const uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in*>(&from)->sin_addr.s_addr);
    return IpAddress(Ipv4Address::make(ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255));
  }
  TcpState state() const override { update(); return failed_flag ? TcpState::Closed : listening ? TcpState::Listen : connected ? TcpState::Established : TcpState::SynSent; }
  bool connect(Ipv4Address address, uint16_t port) override { return connect_ip(IpAddress(address), port); }
  bool connect_ip(const IpAddress& address, uint16_t port) override {
    if (fd >= 0) return false;
    fd = ::socket(address.v6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    sockaddr_storage a;
    const socklen_t length = fill(address, port, &a);
    remote = address;
    remote_port_number = port;
    const int r = ::connect(fd, reinterpret_cast<sockaddr*>(&a), length);
    return r == 0 || errno == EINPROGRESS;
  }
  bool listen(uint16_t port) override { return listen_families(port, IpFamilies::Both); }
  bool listen_families(uint16_t port, IpFamilies families) override {
    if (fd >= 0 || port == 0) return false;
    const bool v6 = families != IpFamilies::V4;
    fd = ::socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const int only = families == IpFamilies::V6;
    if (v6) setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &only, sizeof only);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    sockaddr_storage a;
    const socklen_t length = fill(v6 ? IpAddress(kIpv6Any) : IpAddress(kAnyAddress), port, &a);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), length) != 0 || ::listen(fd, 8) != 0) {
      ::close(fd);
      fd = -1;
      return false;
    }
    listening = true;
    local_port_number = port;
    return true;
  }
  SharedPointer<ITcpSocket> accept() override {
    if (!listening) return SharedPointer<ITcpSocket>();
    sockaddr_storage from;
    socklen_t length = sizeof from;
    const int got = ::accept(fd, reinterpret_cast<sockaddr*>(&from), &length);
    if (got < 0) return SharedPointer<ITcpSocket>();
    fcntl(got, F_SETFL, O_NONBLOCK);
    SharedPointer<ITcpSocket> made = SharedPointer<ITcpSocket>::make_as<LiveSocket>(allocator, allocator);
    if (!made) { ::close(got); return made; }
    LiveSocket* s = static_cast<LiveSocket*>(made.get());
    s->fd = got;
    s->connected = true;
    s->remote = read(from);
    if (s->remote.v6) {   // (an IPv4 peer on a socket for both: ::ffff:a.b.c.d)
      const uint8_t* b = s->remote.ipv6.bytes;
      bool mapped = b[10] == 0xFF && b[11] == 0xFF;
      for (int k = 0; k < 10; ++k) mapped = mapped && b[k] == 0;
      if (mapped) s->remote = IpAddress(Ipv4Address::make(b[12], b[13], b[14], b[15]));
    }
    s->local_port_number = local_port_number;
    return made;
  }
  uint32_t send(ConstByteView data) override {
    update();
    if (!connected || shut) return 0;
    const ssize_t n = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
    if (n < 0) { if (errno != EAGAIN && errno != EWOULDBLOCK) failed_flag = true; return 0; }
    return static_cast<uint32_t>(n);
  }
  uint32_t receive(ByteView buffer) override {
    update();
    if (!connected || buffer.size() == 0) return 0;
    const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
    if (n == 0) { closed_by_peer = true; return 0; }
    if (n < 0) { if (errno != EAGAIN && errno != EWOULDBLOCK) failed_flag = true; return 0; }
    return static_cast<uint32_t>(n);
  }
  uint32_t available() const override {
    int n = 0;
    if (fd >= 0 && !listening) ioctl(fd, FIONREAD, &n);
    return n > 0 ? static_cast<uint32_t>(n) : 0;
  }
  uint32_t unsent_or_unacknowledged() const override {
    int n = 0;
    if (fd >= 0 && !listening) ioctl(fd, TIOCOUTQ, &n);
    return n > 0 ? static_cast<uint32_t>(n) : 0;
  }
  bool is_connected() const override { update(); return connected && !failed_flag && !shut; }
  bool peer_closed() const override { return closed_by_peer; }
  bool failed() const override { update(); return failed_flag; }
  void close() override { if (fd >= 0 && !shut && !listening) { ::shutdown(fd, SHUT_WR); shut = true; } }
  void abort() override { if (fd >= 0) { ::close(fd); fd = -1; } failed_flag = true; listening = false; }
  uint16_t local_port() const override { return local_port_number; }
  Ipv4Address remote_address() const override { return remote.v6 ? kAnyAddress : remote.ipv4; }
  uint16_t remote_port() const override { return remote_port_number; }
  IpAddress remote_ip() const override { return remote; }
};

// A UDP socket for talking to the test's NAT router on this machine. Datagrams for anywhere else (the SSDP multicast group) are not
// sent: the test stays on the loopback interface and asks nothing of the routers of the network this machine happens to be on.
struct LoopbackUdpSocket final : IUdpSocket {
  int fd = -1;
  uint16_t port = 0;
  LoopbackUdpSocket() {
    fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof sa;
    if (fd >= 0 && (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0 || getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &length) != 0)) close();
    if (fd >= 0) port = ntohs(sa.sin_port);
  }
  ~LoopbackUdpSocket() { close(); }
  uint16_t local_port() const override { return port; }
  bool send_to(Ipv4Address address, uint16_t to_port, ConstByteView data) override {
    if (fd < 0) return false;
    if (!address.is_loopback()) return true;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(to_port);
    sa.sin_addr.s_addr = htonl(address.value());
    return ::sendto(fd, data.data(), data.size(), 0, reinterpret_cast<sockaddr*>(&sa), sizeof sa) == static_cast<ssize_t>(data.size());
  }
  bool receive_from(ByteView buffer, Ipv4Address* from_address, uint16_t* from_port, uint32_t* length) override {
    if (fd < 0) return false;
    sockaddr_in sa{};
    socklen_t size = sizeof sa;
    const ssize_t n = ::recvfrom(fd, buffer.data(), buffer.size(), MSG_TRUNC, reinterpret_cast<sockaddr*>(&sa), &size);
    if (n < 0) return false;
    if (from_address) *from_address = Ipv4Address::from_value(ntohl(sa.sin_addr.s_addr));
    if (from_port) *from_port = ntohs(sa.sin_port);
    if (length) *length = static_cast<uint32_t>(n);
    return true;
  }
  uint32_t pending() const override {
    if (fd < 0) return 0;
    pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, 0) > 0 && (p.revents & POLLIN) ? 1 : 0;
  }
  void close() override {
    if (fd >= 0) ::close(fd);
    fd = -1;
  }
};

// The machine's own sockets as a network stack: names from the operating system's resolver, IPv4 and IPv6.
struct LiveStack final : INetworkStack {
  kernel::RecursiveMutex m;
  allocators::IAllocator& allocator;
  PosixResolver resolver;
  bool nat = false;   // behind the test's NAT router (--nat): the interface is the loopback one, and the router is on it too
  explicit LiveStack(allocators::IAllocator& a) : allocator(a), resolver(a) {}
  kernel::RecursiveMutex& mutex() override { return m; }
  void poll() override {}
  uint64_t now_ms() const override { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000ull + t.tv_nsec / 1000000; }
  IpConfiguration configuration() const override {
    IpConfiguration c;
    if (nat) {
      c.address = c.gateway = Ipv4Address::make(127, 0, 0, 1);
      c.netmask = Ipv4Address::make(255, 0, 0, 0);
    }
    return c;
  }
  void configure(const IpConfiguration&) override {}
  void start_dhcp() override {}
  const IDhcpClient& dhcp() const override { abort(); }
  bool wait_for_address(uint32_t) override { return true; }
  bool resolve(StringView name, uint32_t, Ipv4Address* address) override {
    SharedPointer<IDnsQuery> q = resolver.query(name);
    if (!q || q->status() != DnsStatus::Resolved) return false;
    *address = q->address();
    return true;
  }
  bool resolve_ip(StringView name, uint32_t timeout, IpAddress* address, bool prefer_ipv6) override {
    if (prefer_ipv6) {
      const std::string host(name.data(), name.size());
      addrinfo hints{};
      hints.ai_family = AF_INET6;
      hints.ai_socktype = SOCK_STREAM;
      addrinfo* found = nullptr;
      if (getaddrinfo(host.c_str(), nullptr, &hints, &found) == 0 && found) {
        Ipv6Address a{};
        memcpy(a.bytes, &reinterpret_cast<sockaddr_in6*>(found->ai_addr)->sin6_addr, 16);
        *address = IpAddress(a);
        freeaddrinfo(found);
        return true;
      }
      if (found) freeaddrinfo(found);
    }
    Ipv4Address v4;
    if (!resolve(name, timeout, &v4)) return false;
    *address = IpAddress(v4);
    return true;
  }
  IDnsResolver& dns() override { return resolver; }
  bool ping(Ipv4Address, uint32_t, uint32_t*) override { return false; }
  SharedPointer<IUdpSocket> udp_open(uint16_t) override {
    if (!nat) return SharedPointer<IUdpSocket>();
    return SharedPointer<IUdpSocket>::make_as<LoopbackUdpSocket>(allocator);
  }
  SharedPointer<ITcpSocket> tcp_open() override { return SharedPointer<ITcpSocket>::make_as<LiveSocket>(allocator, allocator); }
  // (the operating system picks the source address; for active mode only the loopback addresses are known here)
  Ipv6Configuration configuration6() const override {
    Ipv6Configuration c;
    c.link_local_ready = true;
    return c;
  }
};

static uint64_t host_clock(void*) { return static_cast<uint64_t>(time(nullptr)); }

static int fail(const char* what, Status s) {
  printf("FAILED %s: %s\n", what, status_name(s));
  return 1;
}

int main(int argc, char** argv) {
  HeapAllocator alloc;
  LiveStack stack(alloc);
  SingleStackNetwork net(stack);
  UrandomEntropy urandom;
  crypto::DrbgRandom rng(urandom);
  if (!rng.initialize()) { fprintf(stderr, "no entropy\n"); return 2; }
  HostTrust trust(alloc);
  FtpEnvironment env;
  env.random = &rng;
  env.trust = &trust;
  PortMapper mapper(alloc, rng);
  FtpFileSystem fs(net, alloc, env);
  set_unix_clock(host_clock, nullptr);   // (the year of a listing's "Jan  2 12:34" is told from it)
  std::string user, password, pin, security, proxy_kind, proxy_host, proxy_user, proxy_password;
  bool have_user = false, ask = false, confirm = false, active = false;
  uint32_t limit = 0;
  std::string active_address;
  unsigned long first_port = 0, last_port = 0;
  int i = 1;
  for (; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--user" && i + 1 < argc) { user = argv[++i]; have_user = true; }
    else if (a == "--password" && i + 1 < argc) { password = argv[++i]; have_user = true; }
    else if (a == "--pin" && i + 1 < argc) { pin = argv[++i]; }
    else if (a == "--ask") { ask = true; }
    else if (a == "--confirm") { ask = confirm = true; }
    else if (a == "--security" && i + 1 < argc) { security = argv[++i]; }
    else if (a == "--active") { active = true; }
    else if (a == "--nat" && i + 2 < argc) {
      const unsigned long pmp = strtoul(argv[++i], nullptr, 10), ssdp = strtoul(argv[++i], nullptr, 10);
      if (pmp == 0 || pmp > 65535 || ssdp == 0 || ssdp > 65535) { fprintf(stderr, "bad --nat ports\n"); return 2; }
      stack.nat = true;
      mapper.set_ports(static_cast<uint16_t>(pmp), static_cast<uint16_t>(ssdp));
      fs.set_port_mapper(&mapper);
      if (active_address.empty()) active_address = "mapped";
    }
    else if (a == "--active-address" && i + 1 < argc) { active_address = argv[++i]; }
    else if (a == "--active-ports" && i + 2 < argc) { first_port = strtoul(argv[++i], nullptr, 10); last_port = strtoul(argv[++i], nullptr, 10); }
    else if (a == "--limit" && i + 1 < argc) { limit = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10)); }
    else if (a == "--proxy" && i + 2 < argc) { proxy_kind = argv[++i]; proxy_host = argv[++i]; }
    else if (a == "--proxy-user" && i + 1 < argc) { proxy_user = argv[++i]; }
    else if (a == "--proxy-password" && i + 1 < argc) { proxy_password = argv[++i]; }
    else break;
  }
  if (i >= argc) {
    fprintf(stderr, "usage: FtpLive [--user U] [--password P] [--pin HEX] [--ask | --confirm] [--security auto|explicit|implicit|plain] [--active] [--limit N] "
                    "[--proxy socks5|socks4a|http HOST:PORT] [--proxy-user U] [--proxy-password P] COMMAND ARGS...\n");
    return 2;
  }
  const std::string cmd = argv[i++];
  auto arg = [&](int k) { return k < argc ? std::string(argv[k]) : std::string(); };
  const std::string path = arg(i);
  if (path.size() > 1) {   // the login is for the server named first in the path
    const size_t slash = path.find('/', 1);
    const StringView host(path.data() + 1, (slash == std::string::npos ? path.size() : slash) - 1);
    if (have_user) fs.set_credentials(host, StringView(user.data(), user.size()), StringView(password.data(), password.size()));
    if (!pin.empty() && pin.size() == 64) {
      uint8_t fp[32];
      for (int k = 0; k < 32; ++k) fp[k] = static_cast<uint8_t>(strtoul(pin.substr(k * 2, 2).c_str(), nullptr, 16));
      String key(alloc);
      FtpFileSystem::trust_key(host, &key);
      trust.check(key.view(), fp);
    }
    if (!security.empty()) {
      if (security == "auto") fs.set_security(host, FtpSecurity::Auto);
      else if (security == "explicit") fs.set_security(host, FtpSecurity::ExplicitTls);
      else if (security == "implicit") fs.set_security(host, FtpSecurity::ImplicitTls);
      else if (security == "plain") fs.set_security(host, FtpSecurity::Plain);
      else { fprintf(stderr, "unknown security %s\n", security.c_str()); return 2; }
    }
    if (!active_address.empty()) {
      IpAddress fixed;
      const FtpActiveAddress mode = active_address == "interface" ? FtpActiveAddress::Interface : active_address == "mapped" ? FtpActiveAddress::Mapped : FtpActiveAddress::Fixed;
      if (mode == FtpActiveAddress::Fixed) {
        const StringView text(active_address.data(), active_address.size());
        Ipv4Address v4;
        Ipv6Address v6;
        if (parse_ipv4(text, &v4)) fixed = IpAddress(v4);
        else if (parse_ipv6(text, &v6)) fixed = IpAddress(v6);
        else { fprintf(stderr, "bad --active-address\n"); return 2; }
      }
      if (!fs.set_active_address(host, mode, fixed)) { fprintf(stderr, "bad --active-address\n"); return 2; }
    }
    if (first_port || last_port) {
      if (first_port > 65535 || last_port > 65535 || !fs.set_active_ports(host, static_cast<uint16_t>(first_port), static_cast<uint16_t>(last_port))) { fprintf(stderr, "bad --active-ports\n"); return 2; }
    }
    if (active) fs.set_data_mode(host, FtpDataMode::Active);
    if (limit) fs.set_connection_limit(host, limit);
    if (!proxy_kind.empty()) {
      ProxySettings proxy(alloc);
      proxy.kind = proxy_kind == "socks5" ? ProxyKind::Socks5 : proxy_kind == "socks4a" ? ProxyKind::Socks4a : proxy_kind == "http" ? ProxyKind::HttpConnect : ProxyKind::None;
      const size_t colon = proxy_host.rfind(':');
      if (proxy.kind == ProxyKind::None || colon == std::string::npos) { fprintf(stderr, "bad proxy\n"); return 2; }
      proxy.port = static_cast<uint16_t>(strtoul(proxy_host.c_str() + colon + 1, nullptr, 10));
      if (!proxy.host.assign(StringView(proxy_host.data(), colon)) || !proxy.user.assign(StringView(proxy_user.data(), proxy_user.size())) ||
          !proxy.password.assign(StringView(proxy_password.data(), proxy_password.size()))) { fprintf(stderr, "out of memory\n"); return 2; }
      fs.set_proxy(host, proxy);
    }
    if (ask) {
      String key(alloc);
      if (!FtpFileSystem::trust_key(host, &key) || !trust.ask_first(key.view())) { fprintf(stderr, "out of memory\n"); return 2; }
      if (confirm) {   // what a program does that asks its user: connect, show what the server offered, take the answer, connect again
        const std::string top = path.substr(0, slash == std::string::npos ? path.size() : slash);
        DirectoryEntry e;
        const Status first = fs.stat(StringView(top.data(), top.size()), &e);
        uint8_t offered[32];
        bool changed = false;
        if (first == Status::UntrustedHost && trust.pending(key.view(), offered, &changed)) {
          printf("pending ");
          for (uint8_t b : offered) printf("%02x", b);
          printf(" changed=%d\n", changed ? 1 : 0);
          if (!trust.confirm(key.view())) return fail("confirm", first);
        }
      }
    }
  }
  auto sv = [](const std::string& s) { return StringView(s.data(), s.size()); };
  auto mode_text = [](const DirectoryEntry& e) {
    char text[32] = "";
    if (e.unix_mode_known) snprintf(text, sizeof text, " mode=%04o", static_cast<unsigned>(e.unix_mode));
    return std::string(text);
  };
  if (cmd == "home") {
    String home(alloc);
    const size_t slash = path.find('/', 1);
    const Status st = fs.home_folder(StringView(path.data() + 1, (slash == std::string::npos ? path.size() : slash) - 1), &home);
    return st == Status::Ok ? (printf("home %s\n", home.c_str()), 0) : fail("home_folder", st);
  }
  if (cmd == "chmod") {
    MetadataChange change;
    change.set_unix_mode = true;
    change.unix_mode = static_cast<uint16_t>(strtoul(arg(i + 1).c_str(), nullptr, 8));
    const Status st = fs.set_metadata(sv(path), change);
    return st == Status::Ok ? 0 : fail("set_metadata", st);
  }
  if (cmd == "pair") {   // two files open at once, read in turns: on two connections neither transfer is disturbed
    UniquePointer<IFile> f[2];
    const std::string paths[2] = {path, arg(i + 1)};
    std::string data[2];
    for (int k = 0; k < 2; ++k) {
      const Status st = fs.open_file(sv(paths[k]), OpenMode::Read, &f[k]);
      if (st != Status::Ok) return fail("open_file", st);
    }
    std::vector<uint8_t> buffer(50000);
    bool more = true;
    while (more) {
      more = false;
      for (int k = 0; k < 2; ++k) {
        uint64_t got = 0;
        const Status st = f[k]->read(data[k].size(), ByteView(buffer.data(), buffer.size()), &got);
        if (st != Status::Ok) return fail("read", st);
        data[k].append(reinterpret_cast<const char*>(buffer.data()), got);
        more = more || got != 0;
      }
    }
    for (int k = 0; k < 2; ++k) {
      const std::string out = arg(i + 2 + k);
      if (out.empty()) continue;
      FILE* o = fopen(out.c_str(), "wb");
      if (!o) { fprintf(stderr, "cannot write %s\n", out.c_str()); return 2; }
      fwrite(data[k].data(), 1, data[k].size(), o);
      fclose(o);
    }
    printf("pair %llu %llu\n", (unsigned long long)data[0].size(), (unsigned long long)data[1].size());
    return 0;
  }
  if (cmd == "interleave") {   // a file kept open for writing while its folder is listed
    UniquePointer<IFile> f;
    Status st = fs.open_file(sv(path), OpenMode::CreateTruncate, &f);
    if (st != Status::Ok) return fail("open_file", st);
    const std::string first = arg(i + 1), second = arg(i + 2), folder = path.substr(0, path.rfind('/'));
    uint64_t wrote = 0;
    st = f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(first.data()), first.size()), &wrote);
    if (st != Status::Ok) return fail("write", st);
    UniquePointer<IDirectory> dir;
    st = fs.open_directory(sv(folder), &dir);
    if (st != Status::Ok) return fail("open_directory", st);
    st = f->write(first.size(), ConstByteView(reinterpret_cast<const uint8_t*>(second.data()), second.size()), &wrote);
    if (st != Status::Ok) return fail("write more", st);
    st = f->flush();
    if (st != Status::Ok) return fail("flush", st);
    printf("interleaved %llu bytes\n", (unsigned long long)(first.size() + second.size()));
    return 0;
  }
  if (cmd == "info") {
    UniquePointer<IDirectory> dir;
    const Status st = fs.open_directory(sv(path), &dir);
    return st == Status::Ok ? (printf("connected\n"), 0) : fail("connect", st);
  }
  if (cmd == "ls") {
    UniquePointer<IDirectory> dir;
    Status s = fs.open_directory(sv(path), &dir);
    if (s != Status::Ok) return fail("open_directory", s);
    DirectoryEntry e;
    while ((s = dir->next(&e)) == Status::Ok)
      printf("%s%s %llu mtime=%llu%s\n", e.name.c_str(), e.type == NodeType::Directory ? "/" : "", (unsigned long long)e.size, (unsigned long long)e.modified, mode_text(e).c_str());
    return s == Status::EndOfDirectory ? 0 : fail("next", s);
  }
  if (cmd == "stat") {
    DirectoryEntry e;
    const Status s = fs.stat(sv(path), &e);
    if (s != Status::Ok) return fail("stat", s);
    printf("%s %s %llu mtime=%llu%s%s\n", e.name.c_str(), e.type == NodeType::Directory ? "directory" : "file", (unsigned long long)e.size, (unsigned long long)e.modified,
           e.read_only ? " read-only" : "", mode_text(e).c_str());
    return 0;
  }
  if (cmd == "cat") {
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), OpenMode::Read, &f);
    if (s != Status::Ok) return fail("open_file", s);
    uint64_t offset = 0;
    uint8_t buf[100000];
    for (;;) {
      uint64_t got = 0;
      s = f->read(offset, ByteView(buf, sizeof buf), &got);
      if (s != Status::Ok) return fail("read", s);
      if (got == 0) break;
      fwrite(buf, 1, got, stdout);
      offset += got;
    }
    return 0;
  }
  if (cmd == "range") {   // reads LENGTH bytes at OFFSET, the way a player seeks
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), OpenMode::Read, &f);
    if (s != Status::Ok) return fail("open_file", s);
    const uint64_t offset = strtoull(arg(i + 1).c_str(), nullptr, 10), length = strtoull(arg(i + 2).c_str(), nullptr, 10);
    std::string data(length, '\0');
    uint64_t got = 0;
    s = f->read(offset, ByteView(reinterpret_cast<uint8_t*>(data.data()), length), &got);
    if (s != Status::Ok) return fail("read", s);
    fwrite(data.data(), 1, got, stdout);
    return 0;
  }
  if (cmd == "put" || cmd == "write" || cmd == "append") {
    std::string data;
    if (cmd == "put") {
      FILE* in = fopen(arg(i + 1).c_str(), "rb");
      if (!in) { fprintf(stderr, "cannot read %s\n", arg(i + 1).c_str()); return 2; }
      char buf[65536];
      size_t n;
      while ((n = fread(buf, 1, sizeof buf, in)) > 0) data.append(buf, n);
      fclose(in);
    } else {
      data = arg(i + 1);
    }
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), cmd == "append" ? OpenMode::CreateOrOpen : OpenMode::CreateTruncate, &f);
    if (s != Status::Ok) return fail("open_file", s);
    uint64_t wrote = 0;
    s = f->write(cmd == "append" ? f->size() : 0, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()), &wrote);
    if (s != Status::Ok || wrote != data.size()) return fail("write", s);
    s = f->flush();
    if (s != Status::Ok) return fail("flush", s);
    printf("wrote %llu bytes\n", (unsigned long long)wrote);
    return 0;
  }
  if (cmd == "truncate") {
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), OpenMode::ReadWrite, &f);
    if (s != Status::Ok) return fail("open_file", s);
    s = f->resize(strtoull(arg(i + 1).c_str(), nullptr, 10));
    return s == Status::Ok ? 0 : fail("resize", s);
  }
  if (cmd == "touch" || cmd == "readonly" || cmd == "created") {
    MetadataChange change;
    const uint64_t value = strtoull(arg(i + 1).c_str(), nullptr, 10);
    if (cmd == "touch") { change.set_modified = true; change.modified = value; }
    else if (cmd == "readonly") { change.set_read_only = true; change.read_only = value != 0; }
    else { change.set_created = true; change.created = value; }
    const Status s = fs.set_metadata(sv(path), change);
    return s == Status::Ok ? 0 : fail("set_metadata", s);
  }
  if (cmd == "rm") { const Status s = fs.remove(sv(path)); return s == Status::Ok ? 0 : fail("remove", s); }
  if (cmd == "mkdir") { const Status s = fs.create_directory(sv(path)); return s == Status::Ok ? 0 : fail("create_directory", s); }
  if (cmd == "mv") { const Status s = fs.rename(sv(path), sv(arg(i + 1))); return s == Status::Ok ? 0 : fail("rename", s); }
  fprintf(stderr, "unknown command %s\n", cmd.c_str());
  return 2;
}

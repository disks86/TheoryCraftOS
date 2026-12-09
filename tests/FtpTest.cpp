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

// FtpFileSystem against a scripted FTP server on a network of its own (no sockets of the machine): whole conversations of plain FTP (log-in,
// FEAT, passive and active data connections over IPv4 and IPv6, REST, MFMT / MFF / SITE CHMOD, MLSD and LIST, PWD, a SOCKS5 proxy), what it
// makes of replies that are cut short or have a bit flipped, the parsers and formatters by themselves, and several connections to one server
// used from several threads at once (run under the address and the thread sanitizer), and active mode from behind a NAT router that is an
// object of the test too (tests/FakeGateway.hpp: PCP, NAT-PMP, UPnP), through the kernel's PortMapper. The TLS side is tried against a real
// server by tests/ftps_live.sh.
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeGateway.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Ftp/FtpFileSystem.hpp"
#include "Network/PortMapping/PortMapper.hpp"

using namespace network;
using filesystem::DirectoryEntry;
using filesystem::IDirectory;
using filesystem::IFile;
using filesystem::MetadataChange;
using filesystem::NodeType;
using filesystem::OpenMode;
using filesystem::Status;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct CountingRandom final : crypto::IRandom {
  std::atomic<uint32_t> next{1};
  bool fill(ByteView out) override { for (uint8_t& b : out) b = static_cast<uint8_t>(next.fetch_add(37)); return true; }
};

static StringView view_of(const std::string& s) { return StringView(s.data(), s.size()); }
static std::string str(StringView s) { return std::string(s.data(), s.size()); }

// ---------------------------------------------------------------------------------------------------------------------------------------- the network

struct FakeSocket;
// The far end of a socket: what the server (or the proxy) does with what the client sends.
struct Endpoint {
  virtual ~Endpoint() = default;
  virtual void on_bytes(FakeSocket& socket, const std::string& bytes) = 0;
  virtual void on_close(FakeSocket&) {}
};
// What listens on a port of the far side.
struct Listener {
  virtual ~Listener() = default;
  virtual std::shared_ptr<Endpoint> on_connect(FakeSocket& socket) = 0;   // null: refused
};

struct FakeNet {
  std::recursive_mutex m;   // everything on the far side, and every socket's buffers
  TestAllocator& allocator;
  std::map<std::pair<bool, uint16_t>, Listener*> listeners;       // (IPv6?, port) of the far side
  std::map<uint16_t, FakeSocket*> client_listeners;               // the ports the client listens on
  std::map<std::string, Ipv4Address> names4;
  std::map<std::string, Ipv6Address> names6;
  std::atomic<uint64_t> clock{1000};
  std::vector<std::string> connects;                              // what IServerNetwork::connect was asked for
  // Where the machines are (the tests of active mode behind NAT move them): the client, the server over IPv4, and the address a PORT
  // command of the client must name.
  Ipv4Address client4 = Ipv4Address::make(10, 0, 0, 2), server4 = Ipv4Address::make(10, 0, 0, 5), advertised4 = Ipv4Address::make(10, 0, 0, 2);
  fakegw::FakeGateway* gateway = nullptr;                         // the NAT router the client is behind, if any
  explicit FakeNet(TestAllocator& a) : allocator(a) {}
};

static const Ipv4Address kServer4 = Ipv4Address::make(10, 0, 0, 5);
static const Ipv4Address kClient4 = Ipv4Address::make(10, 0, 0, 2);
static const Ipv4Address kProxy4 = Ipv4Address::make(10, 0, 0, 9);
static const Ipv6Address kServer6 = Ipv6Address::make(0x2001, 0xdb8, 0, 0, 0, 0, 0, 5);
static const Ipv6Address kClient6 = Ipv6Address::make(0x2001, 0xdb8, 0, 0, 0, 0, 0, 2);

struct FakeSocket final : ITcpSocket {
  FakeNet& net;
  std::string rx;
  bool connected = false, listening = false, rx_eof = false, failed_flag = false, closed = false, reset_on_send = false;
  std::shared_ptr<Endpoint> peer;
  IpAddress remote;
  uint16_t remote_port_number = 0, local_port_number = 0;
  std::deque<SharedPointer<ITcpSocket>> backlog;
  std::function<void()> on_done;   // once: the client is finished with it (read to the end, closed, dropped)

  explicit FakeSocket(FakeNet& n) : net(n) {}
  ~FakeSocket() { abort(); }
  void done() {
    if (on_done) {
      std::function<void()> f;
      f.swap(on_done);
      f();
    }
  }
  // (far side) bytes for the client
  void deliver(const std::string& bytes) { rx += bytes; }
  void end() { rx_eof = true; reset_on_send = true; }

  TcpState state() const override { return failed_flag ? TcpState::Closed : listening ? TcpState::Listen : connected ? TcpState::Established : TcpState::Closed; }
  bool connect(Ipv4Address address, uint16_t port) override { return connect_ip(IpAddress(address), port); }
  bool connect_ip(const IpAddress& address, uint16_t port) override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    remote = address;
    remote_port_number = port;
    const bool to_gateway = !address.v6 && net.gateway && address.ipv4 == net.gateway->address;
    const bool known = address.v6 ? address.ipv6 == kServer6 : (address.ipv4 == net.server4 || address.ipv4 == kProxy4 || to_gateway);
    auto found = net.listeners.find({address.v6, port});
    // (the gateway's HTTP server is the only thing at the gateway's address, and it is nowhere else)
    if (!known || found == net.listeners.end() || to_gateway != (port == 5000) || (to_gateway && (!net.gateway->upnp || net.gateway->http_dead))) {
      failed_flag = true;   // (refused; the caller sees it when it waits)
      return true;
    }
    peer = found->second->on_connect(*this);
    if (!peer) failed_flag = true;
    else connected = true;
    return true;
  }
  bool listen(uint16_t port) override { return listen_families(port, IpFamilies::Both); }
  bool listen_families(uint16_t port, IpFamilies) override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    if (port == 0 || connected || net.client_listeners.count(port)) return false;
    net.client_listeners[port] = this;
    listening = true;
    local_port_number = port;
    return true;
  }
  SharedPointer<ITcpSocket> accept() override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    if (backlog.empty()) return SharedPointer<ITcpSocket>();
    SharedPointer<ITcpSocket> s = backlog.front();
    backlog.pop_front();
    return s;
  }
  uint32_t send(ConstByteView data) override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    if (!connected || closed || failed_flag) return 0;
    if (reset_on_send) {   // the far side had closed: a reset comes back
      failed_flag = true;
      return 0;
    }
    const std::shared_ptr<Endpoint> to = peer;
    to->on_bytes(*this, std::string(reinterpret_cast<const char*>(data.data()), data.size()));
    return static_cast<uint32_t>(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    if (failed_flag || buffer.size() == 0) return 0;
    const size_t n = rx.size() < buffer.size() ? rx.size() : static_cast<size_t>(buffer.size());
    for (size_t i = 0; i < n; ++i) buffer[i] = static_cast<uint8_t>(rx[i]);
    rx.erase(0, n);
    if (rx.empty() && rx_eof) done();
    return static_cast<uint32_t>(n);
  }
  uint32_t available() const override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    return static_cast<uint32_t>(rx.size());
  }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    return connected && !failed_flag;
  }
  bool peer_closed() const override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    return rx_eof && rx.empty();
  }
  bool failed() const override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    return failed_flag;
  }
  void close() override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    if (!connected || closed) return;
    closed = true;
    const std::shared_ptr<Endpoint> to = peer;
    if (to) to->on_close(*this);
    done();
  }
  void abort() override {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    if (listening) {
      auto found = net.client_listeners.find(local_port_number);
      if (found != net.client_listeners.end() && found->second == this) net.client_listeners.erase(found);
      listening = false;
      backlog.clear();
    }
    if (connected && !closed) {
      closed = true;
      const std::shared_ptr<Endpoint> to = peer;
      if (to) to->on_close(*this);
    }
    peer.reset();
    failed_flag = true;
    done();
  }
  uint16_t local_port() const override { return local_port_number; }
  Ipv4Address remote_address() const override { return remote.v6 ? kAnyAddress : remote.ipv4; }
  uint16_t remote_port() const override { return remote_port_number; }
  IpAddress remote_ip() const override { return remote; }
};

struct NoResolver final : IDnsResolver {
  struct Query final : IDnsQuery {
    DnsStatus status() const override { return DnsStatus::NotFound; }
    Ipv4Address address() const override { return kAnyAddress; }
    uint32_t ttl_seconds() const override { return 0; }
  };
  allocators::IAllocator& allocator;
  explicit NoResolver(allocators::IAllocator& a) : allocator(a) {}
  SharedPointer<IDnsQuery> query(StringView) override { return SharedPointer<IDnsQuery>::make_as<Query>(allocator); }
  void clear_cache() override {}
  uint32_t cache_size() const override { return 0; }
};

struct FakeStack final : INetworkStack, IStackProvider {
  FakeNet& net;
  kernel::RecursiveMutex stack_mutex;
  NoResolver resolver;
  bool has_ipv6 = true;
  explicit FakeStack(FakeNet& n) : net(n), resolver(n.allocator) {}
  kernel::RecursiveMutex& mutex() override { return stack_mutex; }
  void poll() override {}
  // Every look at the clock moves it by 50 ms, so that a wait for something that never comes is over after a few hundred looks.
  uint64_t now_ms() const override { return net.clock.fetch_add(50); }
  IpConfiguration configuration() const override {
    IpConfiguration c;
    c.address = net.client4;
    c.netmask = Ipv4Address::make(255, 255, 255, 0);
    if (net.gateway) c.gateway = net.gateway->address;
    return c;
  }
  void configure(const IpConfiguration&) override {}
  void start_dhcp() override {}
  const IDhcpClient& dhcp() const override { abort(); }
  bool wait_for_address(uint32_t) override { return true; }
  bool resolve(StringView name, uint32_t, Ipv4Address* address) override {
    if (parse_ipv4(name, address)) return true;
    std::lock_guard<std::recursive_mutex> lock(net.m);
    auto found = net.names4.find(str(name));
    if (found == net.names4.end()) return false;
    *address = found->second;
    return true;
  }
  bool resolve_ip(StringView name, uint32_t timeout, IpAddress* address, bool prefer_ipv6) override {
    Ipv6Address literal;
    if (parse_ipv6(name, &literal)) {
      *address = IpAddress(literal);
      return true;
    }
    {
      std::lock_guard<std::recursive_mutex> lock(net.m);
      auto found = net.names6.find(str(name));
      if (found != net.names6.end() && (prefer_ipv6 || !net.names4.count(str(name)))) {
        *address = IpAddress(found->second);
        return true;
      }
    }
    Ipv4Address v4;
    if (!resolve(name, timeout, &v4)) return false;
    *address = IpAddress(v4);
    return true;
  }
  IDnsResolver& dns() override { return resolver; }
  bool ping(Ipv4Address, uint32_t, uint32_t*) override { return false; }
  SharedPointer<IUdpSocket> udp_open(uint16_t) override {
    if (!net.gateway) return SharedPointer<IUdpSocket>();
    return SharedPointer<IUdpSocket>::make_as<fakegw::GatewayUdpSocket>(net.allocator, *net.gateway, net.client4);
  }
  SharedPointer<ITcpSocket> tcp_open() override { return SharedPointer<ITcpSocket>::make_as<FakeSocket>(net.allocator, net); }
  Ipv6Configuration configuration6() const override {
    Ipv6Configuration c;
    if (has_ipv6) {
      c.link_local = Ipv6Address::make(0xfe80, 0, 0, 0, 0, 0, 0, 2);
      c.link_local_ready = true;
      c.global = kClient6;
      c.global_ready = true;
    }
    return c;
  }
  // IStackProvider
  uint32_t count() const override { return 1; }
  INetworkStack* at(uint32_t index) const override { return index == 0 ? const_cast<FakeStack*>(this) : nullptr; }
};

// The kernel's connector for one stack (SingleStackNetwork), with a note of what it was asked for.
struct FakeNetwork final : IServerNetwork {
  FakeStack& stack;
  SingleStackNetwork real;
  explicit FakeNetwork(FakeStack& s) : stack(s), real(s) {}
  Status connect(StringView host, uint16_t port, uint32_t timeout, SharedPointer<ITcpSocket>* socket, INetworkStack** out_stack) override {
    {
      std::lock_guard<std::recursive_mutex> lock(stack.net.m);
      stack.net.connects.push_back(str(host) + ":" + std::to_string(port));
    }
    return real.connect(host, port, timeout, socket, out_stack);
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------------- the server

struct Node {
  bool directory = false;
  std::string data;
  uint32_t mode = 0644;
  uint64_t modified = 1704198896;   // 2024-01-02 12:34:56
};

struct FakeFtpServer;

struct Session final : Endpoint, std::enable_shared_from_this<Session> {
  FakeFtpServer& server;
  FakeSocket* control;
  bool v6;
  std::string line, user, rename_from, upload_path;
  bool logged_in = false, uploading = false, append = false;
  uint64_t rest = 0;
  FakeSocket* data = nullptr;          // a passive data connection the client made
  uint16_t passive_port = 0;
  bool active = false;
  uint16_t active_port = 0;
  Ipv4Address active_address = kAnyAddress;   // what PORT named
  std::string upload;
  Session(FakeFtpServer& s, FakeSocket& c, bool is_v6) : server(s), control(&c), v6(is_v6) {}
  void on_bytes(FakeSocket& socket, const std::string& bytes) override;
  void on_close(FakeSocket& socket) override;
  void reply(const std::string& text);
  void handle(const std::string& command);
  bool open_data_connection();
  void close_passive();
};

struct DataEnd final : Endpoint {
  std::shared_ptr<Session> session;
  explicit DataEnd(std::shared_ptr<Session> s) : session(std::move(s)) {}
  void on_bytes(FakeSocket&, const std::string& bytes) override { if (session->uploading) session->upload += bytes; }
  void on_close(FakeSocket& socket) override;
};

struct PassiveListener final : Listener {
  std::weak_ptr<Session> session;
  std::shared_ptr<Endpoint> on_connect(FakeSocket& socket) override {
    std::shared_ptr<Session> s = session.lock();
    if (!s || s->data) return nullptr;
    s->data = &socket;
    return std::make_shared<DataEnd>(s);
  }
};

struct FakeFtpServer final : Listener {
  FakeNet& net;
  uint16_t port;
  // What the server is like.
  std::string banner = "220 Welcome\r\n";
  std::map<std::string, std::string> users{{"alice", "secret"}};
  bool anonymous = true, user_needs_no_password = false, wants_account = false;
  std::vector<std::string> features{"MLST type*;size*;modify*;perm*;UNIX.mode*;", "MDTM", "MFMT", "REST STREAM", "UTF8", "EPSV", "EPRT"};
  bool has_feat = true, has_epsv = true, has_pasv = true, has_port = true, has_eprt = true, has_mlsd = true, has_mlst = true, has_site_chmod = true, has_mff = false,
       has_mfmt = true, has_mdtm = true, pasv_without_brackets = false, long_login = false;
  std::string pwd_reply = "257 \"/home/alice\" is the current directory\r\n";
  std::map<std::string, Node> files;
  // Scripted replies: the next replies to a verb, as they go on the wire ("@close": the connection is closed instead).
  std::map<std::string, std::deque<std::string>> script;
  bool drop_next_command = false;      // the next command on any connection is answered "421" and the connection closed
  // A fault in the n-th reply from now (0: the next): cut after `cut` bytes and the connection closed, or bit `flip` of it flipped.
  int64_t fault_at = -1;
  int64_t fault_cut = -1, fault_flip = -1;
  // What happened.
  std::vector<std::string> log;
  int sessions = 0, open_sessions = 0, transfers = 0, most_transfers = 0, most_sessions = 0;
  int through_gateway = 0;             // active data connections made to the NAT router's address
  uint64_t replies = 0;
  std::vector<std::shared_ptr<PassiveListener>> passive;
  uint16_t next_passive = 30000;

  FakeFtpServer(FakeNet& n, uint16_t p) : net(n), port(p) {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    net.listeners[{false, port}] = this;
    net.listeners[{true, port}] = this;
    files["/"].directory = true;
    files["/home"].directory = true;
    files["/home/alice"].directory = true;
    files["/hello.txt"].data = "hello ftp\n";
    files["/sub"].directory = true;
    files["/sub"].mode = 02755;
    files["/sub/inner.txt"].data = "nested";
    files["/sub/inner.txt"].mode = 0600;
    files["/tool"].data = "#!";
    files["/tool"].mode = 04755;
  }
  ~FakeFtpServer() {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    net.listeners.erase({false, port});
    net.listeners.erase({true, port});
    for (auto& p : passive)
      for (auto it = net.listeners.begin(); it != net.listeners.end();)
        if (it->second == p.get()) it = net.listeners.erase(it);
        else ++it;
  }
  std::shared_ptr<Endpoint> on_connect(FakeSocket& socket) override {
    ++sessions;
    ++open_sessions;
    if (open_sessions > most_sessions) most_sessions = open_sessions;
    std::shared_ptr<Session> s = std::make_shared<Session>(*this, socket, socket.remote.v6);
    s->reply(banner);
    return s;
  }
  // How many of the commands logged start with `prefix`.
  int count(const std::string& prefix) {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    int n = 0;
    for (const std::string& l : log) n += l.compare(0, prefix.size(), prefix) == 0;
    return n;
  }
  std::string joined() {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    std::string all;
    for (const std::string& l : log) all += l + "|";
    return all;
  }
  void clear_log() {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    log.clear();
  }
  std::string file(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    auto found = files.find(path);
    return found == files.end() ? std::string("<missing>") : found->second.data;
  }
  uint32_t mode(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    return files[path].mode;
  }
};

void DataEnd::on_close(FakeSocket& socket) {
  Session& s = *session;
  if (s.data == &socket) s.data = nullptr;
  if (s.uploading) {   // the end of an upload
    s.uploading = false;
    Node& node = s.server.files[s.upload_path];
    node.data = s.append ? node.data + s.upload : s.upload;
    s.upload.clear();
    s.reply("226 Transfer complete\r\n");
  }
}

void Session::reply(const std::string& text) {
  if (!control) return;
  std::string out = text;
  FakeFtpServer& sv = server;
  const uint64_t index = sv.replies++;
  bool close_after = false;
  if (sv.fault_at >= 0 && static_cast<uint64_t>(sv.fault_at) == index) {
    sv.fault_at = -1;
    if (sv.fault_cut >= 0) {
      out = out.substr(0, static_cast<size_t>(sv.fault_cut) < out.size() ? static_cast<size_t>(sv.fault_cut) : out.size());
      close_after = true;
    } else if (sv.fault_flip >= 0 && !out.empty()) {
      const size_t bit = static_cast<size_t>(sv.fault_flip) % (out.size() * 8);
      out[bit / 8] = static_cast<char>(out[bit / 8] ^ (1 << (bit % 8)));
    }
  }
  control->deliver(out);
  if (close_after) control->end();
}

void Session::on_bytes(FakeSocket&, const std::string& bytes) {
  line += bytes;
  for (;;) {
    const size_t end = line.find("\r\n");
    if (end == std::string::npos) break;
    const std::string command = line.substr(0, end);
    line.erase(0, end + 2);
    handle(command);
  }
}

void Session::on_close(FakeSocket& socket) {
  if (control == &socket) {
    control = nullptr;
    --server.open_sessions;
    close_passive();
  }
}

void Session::close_passive() {
  if (passive_port) {
    server.net.listeners.erase({false, passive_port});
    server.net.listeners.erase({true, passive_port});
    passive_port = 0;
  }
}

static std::string time_value(uint64_t seconds) {
  const filesystem::CivilTime t = filesystem::civil_from_unix(seconds);
  char text[32];
  snprintf(text, sizeof text, "%04u%02u%02u%02u%02u%02u", static_cast<unsigned>(t.year), t.month, t.day, t.hour, t.minute, t.second);
  return text;
}

static std::string mode_string(const Node& n) {
  std::string s = n.directory ? "d" : "-";
  const char* letters = "rwxrwxrwx";
  for (int i = 0; i < 9; ++i) s += (n.mode & (0400 >> i)) ? letters[i] : '-';
  if (n.mode & 04000) s[3] = (n.mode & 0100) ? 's' : 'S';
  if (n.mode & 02000) s[6] = (n.mode & 0010) ? 's' : 'S';
  if (n.mode & 01000) s[9] = (n.mode & 0001) ? 't' : 'T';
  return s;
}

static std::string facts(const Node& n, const std::string& name) {
  char mode[16];
  snprintf(mode, sizeof mode, "%04o", n.mode);
  return std::string("type=") + (n.directory ? "dir" : "file") + ";size=" + std::to_string(n.data.size()) + ";modify=" + time_value(n.modified) + ";perm=" +
         (n.directory ? "flcdmpe" : "adfrw") + ";UNIX.mode=" + mode + "; " + name;
}

bool Session::open_data_connection() {
  if (data) return true;
  if (!active) return false;
  // Active mode: connect to the port the client listens on. A connection to the NAT router's outer address arrives where the router
  // has that port mapped to at this moment (nowhere, if it has not); the router leaves the source address as it is.
  uint16_t target = active_port;
  if (!v6 && server.net.gateway && active_address == server.net.gateway->external) {
    target = server.net.gateway->forward(active_port);
    ++server.through_gateway;
    if (target == 0) return false;
  }
  auto found = server.net.client_listeners.find(target);
  if (found == server.net.client_listeners.end()) return false;
  SharedPointer<ITcpSocket> made = SharedPointer<ITcpSocket>::make_as<FakeSocket>(server.net.allocator, server.net);
  FakeSocket* socket = static_cast<FakeSocket*>(made.get());
  socket->remote = v6 ? IpAddress(kServer6) : IpAddress(server.net.server4);
  socket->remote_port_number = 20;
  socket->connected = true;
  socket->peer = std::make_shared<DataEnd>(shared_from_this());
  data = socket;
  found->second->backlog.push_back(made);
  return true;
}

void Session::handle(const std::string& command) {
  FakeFtpServer& sv = server;
  sv.log.push_back(command);
  const size_t space = command.find(' ');
  std::string verb = command.substr(0, space);
  for (char& ch : verb) ch = static_cast<char>(toupper(ch));
  const std::string argument = space == std::string::npos ? "" : command.substr(space + 1);
  if (sv.drop_next_command) {
    sv.drop_next_command = false;
    reply("421 Timeout: closing control connection\r\n");
    if (control) control->end();
    return;
  }
  auto scripted = sv.script.find(verb);
  if (scripted != sv.script.end() && !scripted->second.empty()) {
    const std::string text = scripted->second.front();
    scripted->second.pop_front();
    if (text == "@close") {
      if (control) control->end();
    } else {
      reply(text);
    }
    return;
  }
  auto exists = [&](const std::string& path) { return sv.files.count(path) != 0; };
  if (verb == "USER") {
    user = argument;
    logged_in = false;
    if (sv.wants_account) return reply("332 Need account for login\r\n");
    if (sv.user_needs_no_password) {
      logged_in = true;
      return reply("230 Logged in\r\n");
    }
    return reply("331 Password required\r\n");
  }
  if (verb == "PASS") {
    const bool anonymous = user == "anonymous" && sv.anonymous;
    auto found = sv.users.find(user);
    if (!anonymous && (found == sv.users.end() || found->second != argument)) return reply("530 Login incorrect\r\n");
    logged_in = true;
    return reply(sv.long_login ? "230-Welcome,\r\n 230 is not the end\r\n230-nor is this\r\n230 Logged in\r\n" : "230 Logged in\r\n");
  }
  if (verb == "AUTH") return reply("502 No TLS here\r\n");
  if (verb == "QUIT") {
    reply("221 Bye\r\n");
    if (control) control->end();
    return;
  }
  if (!logged_in) return reply("530 Please log in\r\n");
  if (verb == "PWD") return reply(sv.pwd_reply);
  if (verb == "TYPE") return reply("200 Type set\r\n");
  if (verb == "NOOP") return reply("200 Fine\r\n");
  if (verb == "OPTS") return reply("200 UTF8 on\r\n");
  if (verb == "FEAT") {
    if (!sv.has_feat) return reply("502 No FEAT\r\n");
    std::string text = "211-Features:\r\n";
    for (const std::string& f : sv.features) text += " " + f + "\r\n";
    return reply(text + "211 End\r\n");
  }
  if (verb == "EPSV" || verb == "PASV") {
    if (verb == "EPSV" ? !sv.has_epsv : (!sv.has_pasv || v6)) return reply("500 Not understood\r\n");
    close_passive();
    data = nullptr;
    active = false;
    passive_port = sv.next_passive++;
    std::shared_ptr<PassiveListener> l = std::make_shared<PassiveListener>();
    l->session = shared_from_this();
    sv.passive.push_back(l);
    sv.net.listeners[{v6, passive_port}] = l.get();
    if (verb == "EPSV") return reply("229 Entering Extended Passive Mode (|||" + std::to_string(passive_port) + "|)\r\n");
    // (the address is a private one the client could not reach: it must use the server's)
    const std::string numbers = "192,168,77,1," + std::to_string(passive_port >> 8) + "," + std::to_string(passive_port & 255);
    return reply(sv.pasv_without_brackets ? "227 Entering Passive Mode " + numbers + "\r\n" : "227 Entering Passive Mode (" + numbers + ").\r\n");
  }
  if (verb == "PORT") {
    unsigned h[6] = {};
    if (!sv.has_port) return reply("500 Not understood\r\n");
    if (v6 || sscanf(argument.c_str(), "%u,%u,%u,%u,%u,%u", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5]) != 6) return reply("501 Bad PORT\r\n");
    active_address = Ipv4Address::make(static_cast<uint8_t>(h[0]), static_cast<uint8_t>(h[1]), static_cast<uint8_t>(h[2]), static_cast<uint8_t>(h[3]));
    if (active_address != sv.net.advertised4) return reply("501 Not your address\r\n");
    close_passive();
    data = nullptr;
    active = true;
    active_port = static_cast<uint16_t>(h[4] * 256 + h[5]);
    return reply("200 PORT command successful\r\n");
  }
  if (verb == "EPRT") {
    if (!sv.has_eprt) return reply("500 Not understood\r\n");
    // |family|address|port|
    const size_t a = argument.find('|', 1), b = a == std::string::npos ? a : argument.find('|', a + 1);
    if (argument.empty() || argument[0] != '|' || b == std::string::npos || argument.back() != '|') return reply("501 Bad EPRT\r\n");
    const std::string family = argument.substr(1, a - 1), address = argument.substr(a + 1, b - a - 1), port_text = argument.substr(b + 1, argument.size() - b - 2);
    Ipv4Address a4;
    Ipv6Address a6;
    const bool ok = family == "1" ? (!v6 && parse_ipv4(view_of(address), &a4) && a4 == sv.net.advertised4) : family == "2" ? (v6 && parse_ipv6(view_of(address), &a6) && a6 == kClient6) : false;
    if (!ok) return reply("522 Network protocol not supported, use (1,2)\r\n");
    close_passive();
    data = nullptr;
    active = true;
    active_address = family == "1" ? a4 : kAnyAddress;
    active_port = static_cast<uint16_t>(atoi(port_text.c_str()));
    return reply("200 EPRT command successful\r\n");
  }
  if (verb == "REST") {
    rest = strtoull(argument.c_str(), nullptr, 10);
    return reply("350 Restarting at " + argument + "\r\n");
  }
  if (verb == "RETR" || verb == "LIST" || verb == "MLSD") {
    const uint64_t from = rest;
    rest = 0;
    if (verb == "MLSD" && !sv.has_mlsd) return reply("500 Not understood\r\n");
    std::string body;
    if (verb == "RETR") {
      if (!exists(argument) || sv.files[argument].directory) return reply("550 No such file\r\n");
      const std::string& all = sv.files[argument].data;
      body = from < all.size() ? all.substr(from) : std::string();
    } else {
      const std::string folder = argument.empty() ? "/" : argument;
      if (!exists(folder) || !sv.files[folder].directory) return reply("550 No such folder\r\n");
      const std::string prefix = folder == "/" ? "/" : folder + "/";
      if (verb == "MLSD") body += facts(sv.files[folder], ".").replace(0, 8, "type=cdir") + "\r\n";
      for (const auto& [path, node] : sv.files) {
        if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0 || path.find('/', prefix.size()) != std::string::npos) continue;
        const std::string name = path.substr(prefix.size());
        if (verb == "MLSD") body += facts(node, name) + "\r\n";
        else body += mode_string(node) + "   1 alice    users    " + std::to_string(node.data.size()) + " Jan 02  2024 " + name + "\r\n";
      }
    }
    if (!open_data_connection()) return reply("425 Can't open data connection\r\n");
    reply("150 Here it comes\r\n");
    ++sv.transfers;
    if (sv.transfers > sv.most_transfers) sv.most_transfers = sv.transfers;
    FakeFtpServer* counted = &sv;
    data->on_done = [counted] { --counted->transfers; };
    data->deliver(body);
    data->end();
    data = nullptr;
    close_passive();
    active = false;
    return reply("226 Transfer complete\r\n");
  }
  if (verb == "STOR" || verb == "APPE") {
    if (user == "anonymous") return reply("550 Not for you\r\n");
    if (!open_data_connection()) return reply("425 Can't open data connection\r\n");
    uploading = true;
    append = verb == "APPE";
    upload_path = argument;
    upload.clear();
    close_passive();
    active = false;
    return reply("150 Send it\r\n");
  }
  if (verb == "MLST") {
    if (!sv.has_mlst) return reply("500 Not understood\r\n");
    if (!exists(argument)) return reply("550 No such file\r\n");
    return reply("250-Listing " + argument + "\r\n " + facts(sv.files[argument], argument) + "\r\n250 End\r\n");
  }
  if (verb == "MDTM") {
    if (!sv.has_mdtm) return reply("500 Not understood\r\n");
    if (!exists(argument)) return reply("550 No such file\r\n");
    return reply("213 " + time_value(sv.files[argument].modified) + "\r\n");
  }
  if (verb == "MFMT") {
    const size_t gap = argument.find(' ');
    uint64_t seconds = 0;
    if (!sv.has_mfmt) return reply("500 Not understood\r\n");
    if (gap == std::string::npos || !FtpFileSystem::parse_time_value(view_of(argument.substr(0, gap)), &seconds)) return reply("501 Bad time\r\n");
    if (!exists(argument.substr(gap + 1))) return reply("550 No such file\r\n");
    sv.files[argument.substr(gap + 1)].modified = seconds;
    return reply("213 Modify=" + argument.substr(0, gap) + "; " + argument.substr(gap + 1) + "\r\n");
  }
  if (verb == "MFF") {
    if (!sv.has_mff) return reply("500 Not understood\r\n");
    const size_t gap = argument.find("; ");
    if (gap == std::string::npos) return reply("501 Bad facts\r\n");
    const std::string path = argument.substr(gap + 2), fact = argument.substr(0, gap);
    if (!exists(path)) return reply("550 No such file\r\n");
    uint64_t seconds = 0;
    if (fact.compare(0, 10, "UNIX.mode=") == 0) sv.files[path].mode = static_cast<uint32_t>(strtoul(fact.c_str() + 10, nullptr, 8));
    else if (fact.compare(0, 7, "modify=") == 0 && FtpFileSystem::parse_time_value(view_of(fact.substr(7)), &seconds)) sv.files[path].modified = seconds;
    else return reply("504 Fact not supported\r\n");
    return reply("213 " + fact + "; " + path + "\r\n");
  }
  if (verb == "SITE") {
    unsigned mode = 0;
    char path[512] = {};
    if (!sv.has_site_chmod) return reply("500 SITE not understood\r\n");
    if (sscanf(argument.c_str(), "CHMOD %o %511[^\r]", &mode, path) != 2) return reply("501 Bad SITE\r\n");
    if (!exists(path)) return reply("550 No such file\r\n");
    if (user == "anonymous") return reply("550 Not for you\r\n");
    sv.files[path].mode = mode;
    return reply("200 SITE CHMOD command successful\r\n");
  }
  if (verb == "MKD") {
    if (exists(argument)) return reply("550 Exists\r\n");
    sv.files[argument].directory = true;
    std::string quoted;
    for (char ch : argument) quoted += ch == '"' ? std::string("\"\"") : std::string(1, ch);
    return reply("257 \"" + quoted + "\" created\r\n");
  }
  if (verb == "DELE" || verb == "RMD") {
    if (!exists(argument)) return reply("550 No such file\r\n");
    for (const auto& [path, node] : sv.files)
      if (path.size() > argument.size() + 1 && path.compare(0, argument.size() + 1, argument + "/") == 0) return reply("550 Not empty\r\n");
    sv.files.erase(argument);
    return reply("250 Gone\r\n");
  }
  if (verb == "RNFR") {
    if (!exists(argument)) return reply("550 No such file\r\n");
    rename_from = argument;
    return reply("350 Ready for RNTO\r\n");
  }
  if (verb == "RNTO") {
    if (rename_from.empty()) return reply("503 RNFR first\r\n");
    sv.files[argument] = sv.files[rename_from];
    sv.files.erase(rename_from);
    rename_from.clear();
    return reply("250 Renamed\r\n");
  }
  reply("500 Not understood\r\n");
}

// A SOCKS5 proxy (no login) in front of the far side.
struct FakeProxy final : Listener {
  FakeNet& net;
  std::vector<std::string> log;
  struct End final : Endpoint {
    FakeProxy& proxy;
    std::string buffer;
    bool greeted = false;
    std::shared_ptr<Endpoint> target;
    explicit End(FakeProxy& p) : proxy(p) {}
    void on_bytes(FakeSocket& socket, const std::string& bytes) override {
      if (target) return target->on_bytes(socket, bytes);
      buffer += bytes;
      if (!greeted) {
        if (buffer.size() < 2 || buffer.size() < 2u + static_cast<uint8_t>(buffer[1])) return;
        buffer.erase(0, 2u + static_cast<uint8_t>(buffer[1]));
        greeted = true;
        socket.deliver(std::string("\x05\x00", 2));
      }
      if (buffer.size() < 5) return;
      const uint8_t type = static_cast<uint8_t>(buffer[3]);
      const size_t length = type == 1 ? 4 : type == 4 ? 16 : 1u + static_cast<uint8_t>(buffer[4]);
      if (buffer.size() < 4 + length + 2) return;
      const uint16_t port = static_cast<uint16_t>(static_cast<uint8_t>(buffer[4 + length]) << 8 | static_cast<uint8_t>(buffer[4 + length + 1]));
      bool v6 = type == 4, known = false;
      std::string name;
      if (type == 3) {
        name = buffer.substr(5, length - 1);
        known = proxy.net.names4.count(name) || proxy.net.names6.count(name);
        v6 = !proxy.net.names4.count(name);
      } else if (type == 1) {
        name = std::to_string(static_cast<uint8_t>(buffer[4])) + "." + std::to_string(static_cast<uint8_t>(buffer[5])) + "." + std::to_string(static_cast<uint8_t>(buffer[6])) + "." +
               std::to_string(static_cast<uint8_t>(buffer[7]));
        known = name == "10.0.0.5";
      } else {
        name = "ipv6";
        known = true;
      }
      proxy.log.push_back(name + ":" + std::to_string(port));
      auto found = proxy.net.listeners.find({v6, port});
      std::string answer("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10);
      if (!known || found == proxy.net.listeners.end()) {
        answer[1] = 4;   // host unreachable
        socket.deliver(answer);
        return;
      }
      socket.remote = v6 ? IpAddress(kServer6) : IpAddress(kServer4);   // (what the server sees does not matter here)
      socket.deliver(answer);
      target = found->second->on_connect(socket);
    }
    void on_close(FakeSocket& socket) override { if (target) target->on_close(socket); }
  };
  explicit FakeProxy(FakeNet& n) : net(n) {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    net.listeners[{false, 1080}] = this;
  }
  ~FakeProxy() {
    std::lock_guard<std::recursive_mutex> lock(net.m);
    net.listeners.erase({false, 1080});
  }
  std::shared_ptr<Endpoint> on_connect(FakeSocket&) override { return std::make_shared<End>(*this); }
};

// ---------------------------------------------------------------------------------------------------------------------------------------- helpers

// A network, a server at 10.0.0.5:21 (and [2001:db8::5]:21, "ftp.test", "six.test" with an IPv6 address only) and a filesystem that talks
// plain FTP to it as alice.
struct World {
  TestAllocator allocator;
  FakeNet net{allocator};
  FakeStack stack{net};
  FakeNetwork network{stack};
  CountingRandom random;
  HostTrust trust{allocator};
  std::unique_ptr<FakeFtpServer> server;
  std::unique_ptr<FtpFileSystem> fs;
  // Behind NAT (`nat` given: what the router speaks, as in "pcp natpmp upnp upnp2", or "" for nothing): the client is 192.168.1.50 behind
  // the router 192.168.1.1, whose outer address is 203.0.113.7, and the server is at 203.0.113.5 on the internet.
  std::unique_ptr<fakegw::FakeGateway> gateway;
  std::unique_ptr<fakegw::GatewayHttpListener<Listener, Endpoint, FakeSocket>> gateway_http;
  std::unique_ptr<PortMapper> mapper;
  explicit World(const char* host = "10.0.0.5", bool login = true, const char* nat = nullptr) {
    net.names4["ftp.test"] = kServer4;
    net.names6["six.test"] = kServer6;
    if (nat) {
      const std::string speaks = nat;
      gateway = std::make_unique<fakegw::FakeGateway>();
      gateway->pcp = speaks.find("pcp") != std::string::npos;
      gateway->natpmp = speaks.find("natpmp") != std::string::npos;
      gateway->upnp = speaks.find("upnp") != std::string::npos;
      gateway->igd_version = speaks.find("upnp2") != std::string::npos ? 2 : 1;
      gateway->clock_ms = [this] { return net.clock.load(); };
      gateway_http = std::make_unique<fakegw::GatewayHttpListener<Listener, Endpoint, FakeSocket>>(*gateway);
      net.gateway = gateway.get();
      net.listeners[{false, 5000}] = gateway_http.get();
      net.client4 = Ipv4Address::make(192, 168, 1, 50);
      net.server4 = Ipv4Address::make(203, 0, 113, 5);
      net.advertised4 = gateway->external;
      mapper = std::make_unique<PortMapper>(allocator, random);
    }
    server = std::make_unique<FakeFtpServer>(net, 21);
    FtpEnvironment environment;
    environment.random = &random;
    environment.trust = &trust;
    fs = std::make_unique<FtpFileSystem>(network, allocator, environment);
    fs->set_security(host, FtpSecurity::Plain);
    if (login) fs->set_credentials(host, "alice", "secret");
    if (mapper) fs->set_port_mapper(mapper.get());
  }
  ~World() {
    fs.reset();
    mapper.reset();
    server.reset();
  }
};

static Status list(FtpFileSystem& fs, const std::string& path, std::vector<DirectoryEntry>* out = nullptr) {
  UniquePointer<IDirectory> dir;
  const Status s = fs.open_directory(view_of(path), &dir);
  if (s != Status::Ok) return s;
  DirectoryEntry e;
  while (dir->next(&e) == Status::Ok)
    if (out) out->push_back(e);
  return Status::Ok;
}

static const DirectoryEntry* find(const std::vector<DirectoryEntry>& entries, const char* name) {
  for (const DirectoryEntry& e : entries)
    if (e.name.view().equals(name)) return &e;
  return nullptr;
}

static Status read_all(FtpFileSystem& fs, const std::string& path, std::string* out, uint64_t chunk = 4096) {
  UniquePointer<IFile> f;
  Status s = fs.open_file(view_of(path), OpenMode::Read, &f);
  if (s != Status::Ok) return s;
  out->clear();
  std::vector<uint8_t> buffer(chunk);
  for (;;) {
    uint64_t got = 0;
    s = f->read(out->size(), ByteView(buffer.data(), buffer.size()), &got);
    if (s != Status::Ok) return s;
    if (got == 0) return Status::Ok;
    out->append(reinterpret_cast<const char*>(buffer.data()), got);
  }
}

static Status write_all(FtpFileSystem& fs, const std::string& path, const std::string& data, OpenMode mode = OpenMode::CreateTruncate, uint64_t chunk = 4096) {
  UniquePointer<IFile> f;
  Status s = fs.open_file(view_of(path), mode, &f);
  if (s != Status::Ok) return s;
  uint64_t at = mode == OpenMode::CreateTruncate ? 0 : f->size();
  for (size_t done = 0; done < data.size();) {
    const size_t n = data.size() - done < chunk ? data.size() - done : static_cast<size_t>(chunk);
    uint64_t wrote = 0;
    s = f->write(at, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()) + done, n), &wrote);
    if (s != Status::Ok) return s;
    done += n;
    at += n;
  }
  return f->flush();
}

static std::string pattern(size_t size, uint32_t seed) {
  std::string s(size, '\0');
  uint32_t x = seed * 2654435761u + 1;
  for (char& ch : s) {
    x = x * 1664525u + 1013904223u;
    ch = static_cast<char>(x >> 24);
  }
  return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- parsers

static void test_parsers() {
  TestAllocator a;
  uint16_t port = 0;
  // 227 and 229.
  CHECK(FtpFileSystem::parse_passive_reply(227, "Entering Passive Mode (192,168,1,2,19,137).", &port) && port == 19 * 256 + 137);
  CHECK(FtpFileSystem::parse_passive_reply(227, "Entering Passive Mode 10,0,0,5,4,1", &port) && port == 1025);            // (no brackets)
  CHECK(FtpFileSystem::parse_passive_reply(227, "=10,0,0,5,255,255", &port) && port == 65535);
  CHECK(!FtpFileSystem::parse_passive_reply(227, "Entering Passive Mode 10,0,0,5,4", &port) && !FtpFileSystem::parse_passive_reply(227, "(10,0,0,5,0,0)", &port));
  CHECK(!FtpFileSystem::parse_passive_reply(227, "(10,0,0,256,4,1)", &port) && !FtpFileSystem::parse_passive_reply(227, "", &port) && !FtpFileSystem::parse_passive_reply(227, "(", &port));
  CHECK(FtpFileSystem::parse_passive_reply(229, "Entering Extended Passive Mode (|||6446|)", &port) && port == 6446);
  CHECK(FtpFileSystem::parse_passive_reply(229, "(!!!65535!)", &port) && port == 65535);
  CHECK(!FtpFileSystem::parse_passive_reply(229, "(|||65536|)", &port) && !FtpFileSystem::parse_passive_reply(229, "(|||0|)", &port) && !FtpFileSystem::parse_passive_reply(229, "(||6446|)", &port) &&
        !FtpFileSystem::parse_passive_reply(229, "(|||6446", &port) && !FtpFileSystem::parse_passive_reply(229, "|||6446|", &port) && !FtpFileSystem::parse_passive_reply(229, "(|||", &port) &&
        !FtpFileSystem::parse_passive_reply(229, "(|||123456|)", &port) && !FtpFileSystem::parse_passive_reply(228, "(|||6446|)", &port));

  // Hosts.
  StringView name;
  bool v6 = false;
  Ipv6Address address;
  CHECK(FtpFileSystem::parse_host("ftp.example.org", 21, &name, &port, &v6, &address) && name.equals("ftp.example.org") && port == 21 && !v6);
  CHECK(FtpFileSystem::parse_host("ftp.example.org:2121", 21, &name, &port, &v6, &address) && name.equals("ftp.example.org") && port == 2121 && !v6);
  CHECK(FtpFileSystem::parse_host("10.0.0.5:990", 21, &name, &port, &v6, &address) && name.equals("10.0.0.5") && port == 990 && !v6);
  CHECK(FtpFileSystem::parse_host("[::1]", 21, &name, &port, &v6, &address) && name.equals("::1") && port == 21 && v6 && address == kIpv6Loopback);
  CHECK(FtpFileSystem::parse_host("[::1]:2121", 21, &name, &port, &v6, &address) && name.equals("::1") && port == 2121 && v6 && address == kIpv6Loopback);
  CHECK(FtpFileSystem::parse_host("[2001:db8::5]:65535", 21, &name, &port, &v6, &address) && port == 65535 && v6 && address == kServer6);
  CHECK(FtpFileSystem::parse_host("2001:db8::5", 21, &name, &port, &v6, &address) && name.equals("2001:db8::5") && port == 21 && v6 && address == kServer6);   // (bare)
  CHECK(FtpFileSystem::parse_host("[::ffff:10.0.0.5]:21", 990, &name, &port, &v6, &address) && v6 && port == 21);
  CHECK(!FtpFileSystem::parse_host("", 21, &name, &port, &v6, &address) && !FtpFileSystem::parse_host("[::1", 21, &name, &port, &v6, &address) &&
        !FtpFileSystem::parse_host("[]", 21, &name, &port, &v6, &address) && !FtpFileSystem::parse_host("[ftp.example.org]", 21, &name, &port, &v6, &address) &&
        !FtpFileSystem::parse_host("[::1]2121", 21, &name, &port, &v6, &address) && !FtpFileSystem::parse_host("[::1]:", 21, &name, &port, &v6, &address) &&
        !FtpFileSystem::parse_host("[::1]:0", 21, &name, &port, &v6, &address) && !FtpFileSystem::parse_host("[::1]:65536", 21, &name, &port, &v6, &address) &&
        !FtpFileSystem::parse_host("[::1]:21x", 21, &name, &port, &v6, &address) && !FtpFileSystem::parse_host("[10.0.0.5]", 21, &name, &port, &v6, &address));
  CHECK(!FtpFileSystem::parse_host("::1:35290", 21, &name, &port, &v6, &address) && !FtpFileSystem::parse_host("a:b:21", 21, &name, &port, &v6, &address));   // (brackets are needed)
  CHECK(FtpFileSystem::parse_host("name:70000", 21, &name, &port, &v6, &address) && name.equals("name:70000") && port == 21);   // (not a port: part of the name, as before)
  {
    String key(a);
    CHECK(FtpFileSystem::trust_key("Example.ORG", &key) && key.view().equals("ftps:example.org:21"));
    CHECK(FtpFileSystem::trust_key("example.org:990", &key) && key.view().equals("ftps:example.org:990"));
    CHECK(FtpFileSystem::trust_key("[2001:DB8::5]:2121", &key) && key.view().equals("ftps:[2001:db8::5]:2121"));
    CHECK(FtpFileSystem::trust_key("::1", &key) && key.view().equals("ftps:[::1]:21"));
  }

  // PORT and EPRT.
  {
    String out(a);
    CHECK(FtpFileSystem::append_port_argument(&out, Ipv4Address::make(192, 0, 2, 1), 6446) && out.view().equals("192,0,2,1,25,46"));
    out.clear();
    CHECK(FtpFileSystem::append_port_argument(&out, Ipv4Address::make(255, 255, 255, 255), 65535) && out.view().equals("255,255,255,255,255,255"));
    out.clear();
    CHECK(!FtpFileSystem::append_port_argument(&out, kClient4, 0) && out.empty());
    CHECK(FtpFileSystem::append_eprt_argument(&out, IpAddress(Ipv4Address::make(132, 235, 1, 2)), 6275) && out.view().equals("|1|132.235.1.2|6275|"));   // (RFC 2428's example)
    out.clear();
    CHECK(FtpFileSystem::append_eprt_argument(&out, IpAddress(Ipv6Address::make(0x1080, 0, 0, 0, 8, 0x800, 0x200C, 0x417A)), 5282) && out.view().equals("|2|1080:0:0:0:8:800:200c:417a|5282|"));
    out.clear();
    CHECK(FtpFileSystem::append_eprt_argument(&out, IpAddress(kIpv6Loopback), 65535) && out.view().equals("|2|0:0:0:0:0:0:0:1|65535|"));
    out.clear();
    CHECK(!FtpFileSystem::append_eprt_argument(&out, IpAddress(kIpv6Loopback), 0) && out.empty());
    // What is written is an address the parser reads back.
    for (uint32_t i = 0; i < 200; ++i) {
      uint16_t g[8];
      for (uint32_t k = 0; k < 8; ++k) g[k] = static_cast<uint16_t>((i * 7919u + k * 104729u) * (i % 3 == 0 ? 0u : 2654435761u) >> 11);
      const Ipv6Address made = Ipv6Address::make(g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7]);
      out.clear();
      CHECK(FtpFileSystem::append_eprt_argument(&out, IpAddress(made), static_cast<uint16_t>(i + 1)));
      const StringView text = out.view();
      const uint64_t bar = text.find('|', 3);
      Ipv6Address back;
      CHECK(bar != StringView::npos && parse_ipv6(text.substr(3, bar - 3), &back) && back == made);
    }
  }

  // PWD.
  {
    String path(a);
    CHECK(FtpFileSystem::parse_pwd_reply("\"/home/alice\" is the current directory", &path) && path.view().equals("/home/alice"));
    CHECK(FtpFileSystem::parse_pwd_reply("\"/\"", &path) && path.view().equals("/"));
    CHECK(FtpFileSystem::parse_pwd_reply("\"/a \"\"quoted\"\" name\" is current", &path) && path.view().equals("/a \"quoted\" name"));
    CHECK(FtpFileSystem::parse_pwd_reply("\"/ends with \"\"\"", &path) && path.view().equals("/ends with \""));
    CHECK(FtpFileSystem::parse_pwd_reply("/no/quotes is the current directory", &path) && path.view().equals("/no/quotes"));
    CHECK(!FtpFileSystem::parse_pwd_reply("\"/unfinished", &path) && path.empty());
    CHECK(!FtpFileSystem::parse_pwd_reply("\"/unfinished\"\"", &path) && !FtpFileSystem::parse_pwd_reply("\"\"", &path) && !FtpFileSystem::parse_pwd_reply("", &path) &&
          !FtpFileSystem::parse_pwd_reply("\"relative\"", &path) && !FtpFileSystem::parse_pwd_reply("is the current directory", &path) && !FtpFileSystem::parse_pwd_reply("\"", &path));
  }

  // Mode strings.
  {
    uint16_t mode = 0;
    CHECK(FtpFileSystem::parse_unix_mode_string("-rw-r--r--", &mode) && mode == 0644);
    CHECK(FtpFileSystem::parse_unix_mode_string("drwxr-xr-x", &mode) && mode == 0755);
    CHECK(FtpFileSystem::parse_unix_mode_string("----------", &mode) && mode == 0);
    CHECK(FtpFileSystem::parse_unix_mode_string("-rwsr-sr-t", &mode) && mode == 07755);
    CHECK(FtpFileSystem::parse_unix_mode_string("-rwSr-Sr-T", &mode) && mode == 07644);
    CHECK(FtpFileSystem::parse_unix_mode_string("drwxrwxrwt", &mode) && mode == 01777);
    CHECK(FtpFileSystem::parse_unix_mode_string("-rwxr-sr-x", &mode) && mode == 02755);
    CHECK(FtpFileSystem::parse_unix_mode_string("-rw-r--r--+", &mode) && mode == 0644 && FtpFileSystem::parse_unix_mode_string("lrwxrwxrwx.", &mode) && mode == 0777);
    CHECK(!FtpFileSystem::parse_unix_mode_string("-rw-r--r-", &mode) && !FtpFileSystem::parse_unix_mode_string("", &mode) && !FtpFileSystem::parse_unix_mode_string("-rw-r--r--++", &mode) &&
          !FtpFileSystem::parse_unix_mode_string("-wr-r--r--", &mode) && !FtpFileSystem::parse_unix_mode_string("-rws--t---", &mode) && !FtpFileSystem::parse_unix_mode_string("-rwtr--r--", &mode) &&
          !FtpFileSystem::parse_unix_mode_string("-rw-r--r-s", &mode) && !FtpFileSystem::parse_unix_mode_string("-RW-r--r--", &mode));
    DirectoryEntry e;
    CHECK(FtpFileSystem::parse_list_line("-rwsr-xr-x   1 root     root          1234 Jan 02  2020 tool", &e) && e.unix_mode_known && e.unix_mode == 04755 && !e.read_only);
    CHECK(FtpFileSystem::parse_list_line("drwxrwsr-t   2 root     root          4096 Jan 02  2020 shared", &e) && e.unix_mode_known && e.unix_mode == 03775 && e.type == NodeType::Directory);
    CHECK(FtpFileSystem::parse_list_line("-r--r-----+  1 root     root             5 Jan 02  2020 acl", &e) && e.unix_mode_known && e.unix_mode == 0440 && e.read_only);
    CHECK(FtpFileSystem::parse_list_line("-rw-r--r--@@ 1 root     root             5 Jan 02  2020 odd", &e) && !e.unix_mode_known && e.unix_mode == 0);
    CHECK(FtpFileSystem::parse_list_line("10-02-24  09:15AM              123456 my file.bin", &e) && !e.unix_mode_known);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;size=5;UNIX.mode=0644; a", &e) && e.unix_mode_known && e.unix_mode == 0644);
    CHECK(FtpFileSystem::parse_mlsx_line("Type=dir;unix.MODE=2775;UNIX.owner=7; d", &e) && e.unix_mode_known && e.unix_mode == 02775);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;UNIX.mode=100755; f", &e) && e.unix_mode_known && e.unix_mode == 0755);   // (with the file type's bits)
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;UNIX.mode=7777; f", &e) && e.unix_mode_known && e.unix_mode == 07777);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;UNIX.mode=0648; f", &e) && !e.unix_mode_known && e.unix_mode == 0);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;UNIX.mode=; f", &e) && !e.unix_mode_known);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;unix.mode=0o640; f", &e) && e.unix_mode_known && e.unix_mode == 0640);   // (pyftpdlib)
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;unix.mode=0o; f", &e) && !e.unix_mode_known && FtpFileSystem::parse_mlsx_line("type=file;unix.mode=0o9; f", &e) && !e.unix_mode_known &&
          FtpFileSystem::parse_mlsx_line("type=file;unix.mode=0o0o7; f", &e) && !e.unix_mode_known);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;UNIX.mode=12345670; f", &e) && !e.unix_mode_known);
    CHECK(FtpFileSystem::parse_mlsx_line("type=file;size=5; f", &e) && !e.unix_mode_known);
  }

  // FEAT.
  {
    const FtpFeatures f = FtpFileSystem::parse_features("Features:\n MLST type*;size*;modify*;\n MDTM\n MFMT\n REST STREAM\n UTF8\n EPSV\n EPRT\n AUTH TLS\n MFF modify;UNIX.group;UNIX.mode;\nEnd");
    CHECK(f.mlst && f.mdtm && f.mfmt && f.rest_stream && f.utf8 && f.epsv && f.eprt && f.auth_tls && f.mff_modify && f.mff_unix_mode);
    const FtpFeatures g = FtpFileSystem::parse_features("Features:\n mlst Type*;\n MFF Modify;\n AUTH SSL\n REST\n SIZE\n MFMTX\n XMDTM\nEnd");
    CHECK(g.mlst && g.mff_modify && !g.mff_unix_mode && !g.auth_tls && !g.rest_stream && !g.mfmt && !g.mdtm && !g.utf8 && !g.epsv && !g.eprt);
    const FtpFeatures h = FtpFileSystem::parse_features("");
    CHECK(!h.mlst && !h.mfmt && !h.mff_modify && !h.mff_unix_mode);
    CHECK(f.mlst && !f.mlst_unix_mode && !f.mlst_unix_mode_on);
    const FtpFeatures m1 = FtpFileSystem::parse_features(" MLST type*;size*;UNIX.mode;\r\n"), m2 = FtpFileSystem::parse_features(" MLST Type*;unix.MODE*;Size\r\n"),
                      m3 = FtpFileSystem::parse_features(" MLST ;;*;UNIX.mod;UNIX.mode\r\n"), m4 = FtpFileSystem::parse_features(" MLST\r\n");
    CHECK(m1.mlst_unix_mode && !m1.mlst_unix_mode_on && m2.mlst_unix_mode && m2.mlst_unix_mode_on && m3.mlst_unix_mode && !m3.mlst_unix_mode_on && m4.mlst && !m4.mlst_unix_mode);
    const FtpFeatures k = FtpFileSystem::parse_features(" AUTH TLS-C;TLS;SSL\r\n MFF UNIX.mode\r\n");
    CHECK(k.auth_tls && k.mff_unix_mode && !k.mff_modify);
  }

  // Cut short anywhere, and with any one bit flipped: nothing is read past the end (the sanitizers watch), and what a parser accepts
  // makes sense.
  const char* samples[] = {
      "Entering Passive Mode (192,168,1,2,19,137).",
      "Entering Extended Passive Mode (|||6446|)",
      "\"/home/alice \"\"x\"\"\" is the current directory",
      "[2001:db8::5]:2121",
      "ftp.example.org:2121",
      "-rwsr-sr-t+",
      "Features:\n MLST type*;size*;\n MFF modify;UNIX.mode;\n AUTH TLS\n REST STREAM\nEnd",
      "type=file;size=1234;modify=20240102123456;perm=adfrw;UNIX.mode=0644; some name.txt",
      "-rwsr-xr-x   1 ftp      ftp          1234 Jan 02 12:34 report final.txt",
  };
  for (const char* sample : samples) {
    const size_t length = strlen(sample);
    for (size_t cut = 0; cut <= length; ++cut) {
      for (int flip = -1; flip < static_cast<int>(cut * 8); ++flip) {
        // (an exact-size heap copy, so that one byte too far is seen)
        std::unique_ptr<char[]> copy(new char[cut ? cut : 1]);
        memcpy(copy.get(), sample, cut);
        if (flip >= 0) copy[flip / 8] = static_cast<char>(copy[flip / 8] ^ (1 << (flip % 8)));
        const StringView text(copy.get(), cut);
        uint16_t p = 0, mode = 0xFFFF;
        if (FtpFileSystem::parse_passive_reply(227, text, &p)) CHECK(p != 0);
        p = 0;
        if (FtpFileSystem::parse_passive_reply(229, text, &p)) CHECK(p != 0);
        String path(a);
        if (FtpFileSystem::parse_pwd_reply(text, &path)) CHECK(!path.empty() && path[0] == '/' && path.size() <= cut);
        else CHECK(path.empty());
        StringView host_name;
        bool is_v6 = false;
        Ipv6Address a6;
        p = 0;
        if (FtpFileSystem::parse_host(text, 21, &host_name, &p, &is_v6, &a6)) CHECK(!host_name.empty() && p != 0 && host_name.size() <= cut);
        if (FtpFileSystem::parse_unix_mode_string(text, &mode)) CHECK(mode <= 07777);
        (void)FtpFileSystem::parse_features(text);
        DirectoryEntry e;
        if (FtpFileSystem::parse_mlsx_line(text, &e)) CHECK(!e.name.empty() && e.unix_mode <= 07777 && (e.unix_mode_known || e.unix_mode == 0));
        if (FtpFileSystem::parse_list_line(text, &e)) CHECK(!e.name.empty() && e.unix_mode <= 07777 && (e.unix_mode_known || e.unix_mode == 0));
        String key(a);
        CHECK(FtpFileSystem::trust_key(text, &key) && key.view().starts_with("ftps:"));
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- conversations

static void test_login() {
  {
    World w;
    std::vector<DirectoryEntry> entries;
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok);
    // The whole conversation, in order, and nothing about TLS in it (the caller chose plain FTP).
    CHECK(w.server->joined() == "USER alice|PASS secret|PWD|TYPE I|FEAT|OPTS UTF8 ON|EPSV|MLSD /|");
    CHECK(entries.size() == 4 && find(entries, "hello.txt") && find(entries, "hello.txt")->size == 10 && find(entries, "hello.txt")->modified == 1704198896 &&
          find(entries, "hello.txt")->unix_mode_known && find(entries, "hello.txt")->unix_mode == 0644);
    CHECK(find(entries, "sub") && find(entries, "sub")->type == NodeType::Directory && find(entries, "sub")->unix_mode == 02755 && find(entries, "tool") &&
          find(entries, "tool")->unix_mode == 04755 && find(entries, "home"));
    CHECK(w.server->sessions == 1);
    // The connection is kept.
    CHECK(list(*w.fs, "/10.0.0.5/sub", &entries) == Status::Ok && w.server->sessions == 1 && w.server->count("USER") == 1);
    CHECK(list(*w.fs, "/10.0.0.5/nothing") == Status::NotFound);
  }
  {   // anonymous
    World w("10.0.0.5", false);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->joined().compare(0, 32, "USER anonymous|PASS tcos@|PWD|TY") == 0);
  }
  {   // anonymous refused: a login is required
    World w("10.0.0.5", false);
    w.server->anonymous = false;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::LoginRequired);
    w.fs->set_credentials("10.0.0.5", "alice", "wrong");
    CHECK(list(*w.fs, "/10.0.0.5") == Status::LoginFailed);
    w.fs->set_credentials("10.0.0.5", "bob", "secret");
    CHECK(list(*w.fs, "/10.0.0.5") == Status::LoginFailed);
    w.fs->set_credentials("10.0.0.5", "alice", "secret");
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
    CHECK(w.fs->security("10.0.0.5") == FtpSecurity::Plain);
  }
  {   // a server that takes the user without a password (230 to USER): no PASS is sent
    World w;
    w.server->user_needs_no_password = true;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("PASS") == 0);
  }
  {   // a server that wants an account (332): there is none to give, and no ACCT or PASS is made up
    World w;
    w.server->wants_account = true;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::LoginFailed && w.server->count("ACCT") == 0 && w.server->count("PASS") == 0);
  }
  {   // 332 after the password
    World w;
    w.server->script["PASS"] = {"332 Need account for login\r\n"};
    CHECK(list(*w.fs, "/10.0.0.5") == Status::LoginFailed && w.server->count("ACCT") == 0);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // multi-line replies: the banner, the login (with lines that look like the end and are not), FEAT
    World w;
    w.server->banner = "220-Welcome to the server\r\n220-Second line\r\n  220 indented\r\n220 Ready\r\n";
    w.server->long_login = true;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("MLSD") == 1);
  }
  {   // "120 service ready in a moment" before the banner
    World w;
    w.server->banner = "120 Service ready in 1 minute\r\n220 Ready\r\n";
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // not an FTP server, a server that is full, one that says nothing useful
    World w;
    w.server->banner = "SSH-2.0-OpenSSH_9.6\r\n";
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Network);
    w.server->banner = "421 Too many users\r\n";
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Network);
    w.server->banner = "554 Go away\r\n";
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Unsupported);
    w.server->banner = "220 Welcome\r\n";
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // TLS wanted (the default) and a server without it: refused before the user name goes anywhere
    World w;
    w.fs->set_security("10.0.0.5", FtpSecurity::Auto);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Unsupported && w.server->joined() == "AUTH TLS|");
    w.fs->set_security("10.0.0.5", FtpSecurity::ExplicitTls);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Unsupported && w.server->count("USER") == 0 && w.server->count("PASS") == 0);
    w.fs->set_security("10.0.0.5", FtpSecurity::Plain);
    w.server->clear_log();
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("AUTH") == 0 && w.server->count("PBSZ") == 0 && w.server->count("PROT") == 0);
  }
  {   // by name, and on another port
    World w("ftp.test");
    CHECK(list(*w.fs, "/ftp.test") == Status::Ok);
    FakeFtpServer other(w.net, 2121);
    w.fs->set_security("ftp.test:2121", FtpSecurity::Plain);
    CHECK(list(*w.fs, "/ftp.test:2121") == Status::Ok && other.sessions == 1 && other.count("USER anonymous") == 1);
    CHECK(list(*w.fs, "/nowhere.test") == Status::Network);
    std::vector<DirectoryEntry> servers;
    CHECK(list(*w.fs, "/", &servers) == Status::Ok && servers.size() == 3 && find(servers, "ftp.test:2121"));
    w.fs->forget("ftp.test:2121");
    w.fs->forget("nowhere.test");
    servers.clear();
    CHECK(list(*w.fs, "/", &servers) == Status::Ok && servers.size() == 1 && other.open_sessions == 0);
  }
}

static void test_home_folder() {
  TestAllocator a;
  {
    World w;
    String home(a);
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Ok && home.view().equals("/home/alice"));
    CHECK(w.server->joined() == "USER alice|PASS secret|PWD|TYPE I|FEAT|OPTS UTF8 ON|");
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Ok && home.view().equals("/home/alice") && w.server->count("PWD") == 1);   // (asked once a connection)
  }
  {   // quotes in the name
    World w;
    w.server->pwd_reply = "257 \"/home/the \"\"boss\"\"\" is your home\r\n";
    String home(a);
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Ok && home.view().equals("/home/the \"boss\""));
  }
  {   // a server without PWD, and one that answers it with nonsense
    World w;
    w.server->pwd_reply = "502 Not implemented\r\n";
    String home(a);
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Unsupported && home.empty());
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);   // (everything else works)
    w.fs->forget("10.0.0.5");
    w.fs->set_security("10.0.0.5", FtpSecurity::Plain);
    w.server->pwd_reply = "257 \"unfinished\r\n";
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Unsupported && home.empty());
  }
  {   // the statuses a listing would give
    World w("10.0.0.5", false);
    w.server->anonymous = false;
    String home(a);
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::LoginRequired);
    w.fs->set_credentials("10.0.0.5", "alice", "wrong");
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::LoginFailed);
    CHECK(w.fs->home_folder("10.9.9.9", &home) == Status::Network);
    CHECK(w.fs->home_folder("", &home) == Status::InvalidArgument);
    w.fs->set_security("10.0.0.5", FtpSecurity::Auto);
    CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Unsupported);   // (no TLS on that server)
  }
}

static void test_reconnect() {
  {   // the server closes an idle connection with 421: the call connects again and goes through
    World w;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->sessions == 1);
    w.server->drop_next_command = true;
    DirectoryEntry e;
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.size == 10 && w.server->sessions == 2 && w.server->count("USER") == 2);
    w.server->drop_next_command = true;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->sessions == 3);
    w.server->drop_next_command = true;
    std::string data;
    CHECK(read_all(*w.fs, "/10.0.0.5/hello.txt", &data) == Status::Ok && data == "hello ftp\n" && w.server->sessions == 4);
    w.server->drop_next_command = true;
    CHECK(w.fs->create_directory("/10.0.0.5/made") == Status::Ok && w.server->sessions == 5);
    w.server->drop_next_command = true;
    CHECK(write_all(*w.fs, "/10.0.0.5/made/new.txt", "abc") == Status::Ok && w.server->file("/made/new.txt") == "abc");
  }
  {   // the server closes it without a word
    World w;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
    w.server->script["MLST"] = {"@close"};
    DirectoryEntry e;
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && w.server->sessions == 2);
  }
  {   // a file that was open when the connection went: reading goes on where it was
    World w;
    w.server->files["/big.bin"].data = pattern(20000, 1);
    UniquePointer<IFile> f;
    CHECK(w.fs->open_file("/10.0.0.5/big.bin", OpenMode::Read, &f) == Status::Ok);
    std::string got(20000, '\0');
    uint64_t n = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(got.data()), 5000), &n) == Status::Ok && n == 5000);
    DirectoryEntry e;
    w.server->drop_next_command = true;
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok);   // (takes the connection, finds it closing, connects again)
    CHECK(f->read(5000, ByteView(reinterpret_cast<uint8_t*>(got.data()) + 5000, 15000), &n) == Status::Ok && n == 15000 && got == w.server->file("/big.bin"));
    CHECK(w.server->count("REST 5000") == 1);
  }
}

static void test_data_modes() {
  {   // passive: EPSV; a server without it is asked PASV, and not EPSV again on that connection
    World w;
    w.server->has_epsv = false;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && list(*w.fs, "/10.0.0.5/sub") == Status::Ok);
    CHECK(w.server->count("EPSV") == 1 && w.server->count("PASV") == 2 && w.server->count("PORT") == 0);
    CHECK(w.fs->data_mode("10.0.0.5") == FtpDataMode::Passive && w.fs->data_mode("never.seen") == FtpDataMode::Passive);
    w.server->pasv_without_brackets = true;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // a server that refuses both: active, once, and from then on for the connection
    World w;
    w.server->has_epsv = w.server->has_pasv = false;
    std::string data;
    CHECK(read_all(*w.fs, "/10.0.0.5/hello.txt", &data) == Status::Ok && data == "hello ftp\n");
    CHECK(w.server->count("EPSV") == 1 && w.server->count("PASV") == 1 && w.server->count("PORT 10,0,0,2,") == 1);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && write_all(*w.fs, "/10.0.0.5/up.txt", "over an active connection") == Status::Ok);
    CHECK(w.server->file("/up.txt") == "over an active connection");
    CHECK(w.server->count("EPSV") == 1 && w.server->count("PASV") == 1 && w.server->count("PORT") >= 3 && w.server->count("EPRT") == 0);
    CHECK(w.fs->data_mode("10.0.0.5") == FtpDataMode::Passive);   // (what was chosen stays what was chosen)
    // A new connection starts with what was chosen again.
    w.server->drop_next_command = true;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("EPSV") == 2);
  }
  {   // refused both ways: the error, and no endless trying
    World w;
    w.server->has_epsv = w.server->has_pasv = w.server->has_port = w.server->has_eprt = false;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Unsupported);
    CHECK(w.server->count("EPSV") == 1 && w.server->count("PASV") == 1 && w.server->count("PORT") == 1 && w.server->count("EPRT") == 1);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Unsupported && w.server->count("PASV") == 1 && w.server->count("PORT") == 2);
  }
  {   // a passive reply that is no 5xx (421 aside) is an error, not a reason to turn around
    World w;
    w.server->script["EPSV"] = {"229 Entering Extended Passive Mode (|||x|)\r\n", "500 Not understood\r\n"};
    w.server->script["PASV"] = {"227 Entering Passive Mode (nonsense)\r\n", "425 Cannot open a port\r\n"};
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Network && list(*w.fs, "/10.0.0.5") == Status::Network && w.server->count("PORT") == 0);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // active, chosen: PORT with this machine's address, and the server connects
    World w;
    w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
    CHECK(w.fs->data_mode("10.0.0.5") == FtpDataMode::Active && w.fs->security("10.0.0.5") == FtpSecurity::Plain);
    std::vector<DirectoryEntry> entries;
    std::string data;
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok && entries.size() == 4);
    CHECK(read_all(*w.fs, "/10.0.0.5/sub/inner.txt", &data) == Status::Ok && data == "nested");
    CHECK(write_all(*w.fs, "/10.0.0.5/sub/new.bin", pattern(50000, 3)) == Status::Ok && w.server->file("/sub/new.bin") == pattern(50000, 3));
    CHECK(w.server->count("EPSV") == 0 && w.server->count("PASV") == 0 && w.server->count("EPRT") == 0 && w.server->count("PORT 10,0,0,2,") >= 3);
    CHECK(w.net.client_listeners.empty());   // (no listening port is left behind)
  }
  {   // active, and the server never connects (425): an error, the listener gone, and the next call works
    World w;
    w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
    w.server->script["MLSD"] = {"425 Can't open data connection\r\n"};
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Network && w.net.client_listeners.empty());
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.net.client_listeners.empty());
    // It says it is sending and never connects.
    w.server->script["MLSD"] = {"150 Here it comes\r\n", "150 Here it comes\r\n"};   // (the call tries twice when the connection goes)
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Network && w.net.client_listeners.empty());
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // PORT refused: EPRT; both refused: passive, once, and from then on
    World w;
    w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
    w.server->has_port = false;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("PORT") == 1 && w.server->count("EPRT |1|10.0.0.2|") == 1 && w.server->count("EPSV") == 0);
    w.server->has_eprt = false;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("EPSV") == 1);
    w.server->clear_log();
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->joined() == "EPSV|MLSD /|");
    CHECK(w.net.client_listeners.empty());
  }
}

static void test_ipv6() {
  {   // by address, in brackets, with and without a port
    World w("[2001:db8::5]");
    std::vector<DirectoryEntry> entries;
    std::string data;
    CHECK(list(*w.fs, "/[2001:db8::5]", &entries) == Status::Ok && entries.size() == 4);
    CHECK(read_all(*w.fs, "/[2001:db8::5]/hello.txt", &data) == Status::Ok && data == "hello ftp\n");
    CHECK(write_all(*w.fs, "/[2001:db8::5]/six.txt", "over IPv6") == Status::Ok && w.server->file("/six.txt") == "over IPv6");
    // EPSV, never PASV; "EPSV ALL" is not sent.
    CHECK(w.server->count("EPSV") >= 3 && w.server->count("EPSV ALL") == 0 && w.server->count("PASV") == 0 && w.server->count("PORT") == 0);
    CHECK(w.net.connects.size() == 1 && w.net.connects[0] == "2001:db8::5:21");   // (the control connection; the data connections go straight to its address)
    FakeFtpServer other(w.net, 2121);
    w.fs->set_security("[2001:db8::5]:2121", FtpSecurity::Plain);
    CHECK(list(*w.fs, "/[2001:db8::5]:2121") == Status::Ok && other.sessions == 1);
    w.fs->forget("[2001:db8::5]:2121");   // (its connection closes before that server goes)
    w.fs->set_security("2001:db8::5", FtpSecurity::Plain);   // (the bare address is a server of its own name, at the same place)
    CHECK(list(*w.fs, "/2001:db8::5") == Status::Ok);
  }
  {   // a server that refuses EPSV over IPv6: there is no PASV to fall back to, so active (EPRT) it is
    World w("[2001:db8::5]");
    w.server->has_epsv = false;
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok && w.server->count("PASV") == 0 && w.server->count("EPRT |2|2001:db8:0:0:0:0:0:2|") == 1);
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok && w.server->count("EPSV") == 1 && w.server->count("EPRT") == 2);   // (active is kept for the connection)
  }
  {   // active over IPv6: EPRT with family 2, never PORT
    World w("[2001:db8::5]");
    w.fs->set_data_mode("[2001:db8::5]", FtpDataMode::Active);
    std::string data;
    CHECK(read_all(*w.fs, "/[2001:db8::5]/hello.txt", &data) == Status::Ok && data == "hello ftp\n");
    CHECK(write_all(*w.fs, "/[2001:db8::5]/six.txt", pattern(9000, 6)) == Status::Ok && w.server->file("/six.txt") == pattern(9000, 6));
    CHECK(w.server->count("PORT") == 0 && w.server->count("EPSV") == 0 && w.server->count("EPRT |2|2001:db8:0:0:0:0:0:2|") >= 2 && w.net.client_listeners.empty());
  }
  {   // a name with an IPv6 address only
    World w("six.test");
    CHECK(list(*w.fs, "/six.test") == Status::Ok && w.server->count("EPSV") == 1 && w.server->count("PASV") == 0);
  }
  {   // no IPv6 on this machine, or no stacks given: not reachable
    World w("[2001:db8::5]");
    w.stack.has_ipv6 = false;
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Network && w.server->sessions == 0);
    w.stack.has_ipv6 = true;
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok);
    // Brackets around something that is no address: no such server.
    w.fs->set_security("[ftp.test]", FtpSecurity::Plain);
    CHECK(list(*w.fs, "/[ftp.test]") == Status::Network && list(*w.fs, "/[::1") == Status::Network);
    // The connector itself: an address with and without brackets, a name with an IPv6 address only, and what is neither.
    SharedPointer<ITcpSocket> socket;
    INetworkStack* stack = nullptr;
    SingleStackNetwork direct(w.stack);
    CHECK(direct.connect("[2001:db8::5]", 21, 1000, &socket, &stack) == Status::Ok && stack == &w.stack && socket && socket->remote_ip() == IpAddress(kServer6));
    CHECK(direct.connect("2001:db8::5", 21, 1000, &socket, &stack) == Status::Ok && socket->remote_ip().v6);
    CHECK(direct.connect("six.test", 21, 1000, &socket, &stack) == Status::Ok && socket->remote_ip() == IpAddress(kServer6));
    CHECK(direct.connect("ftp.test", 21, 1000, &socket, &stack) == Status::Ok && socket->remote_ip() == IpAddress(kServer4));
    CHECK(direct.connect("2001:db8::5", 22, 1000, &socket, &stack) == Status::Network && direct.connect("2001:db8::77", 21, 1000, &socket, &stack) == Status::Network);
    CHECK(direct.connect("[2001:db8::5", 21, 1000, &socket, &stack) == Status::Network && direct.connect("[]", 21, 1000, &socket, &stack) == Status::Network &&
          direct.connect("", 21, 1000, &socket, &stack) == Status::Network && direct.connect("[ftp.test]", 21, 1000, &socket, &stack) == Status::Network);
    w.stack.has_ipv6 = false;
    CHECK(direct.connect("2001:db8::5", 21, 1000, &socket, &stack) == Status::Network && direct.connect("six.test", 21, 1000, &socket, &stack) == Status::Network);
    Ipv6Address parsed;
    CHECK(parse_ipv6_host("[::1]", &parsed) && parsed == kIpv6Loopback && parse_ipv6_host("::1", &parsed) && !parse_ipv6_host("[::1", &parsed) && !parse_ipv6_host("::1]", &parsed) &&
          !parse_ipv6_host("[", &parsed) && !parse_ipv6_host("", &parsed) && !parse_ipv6_host("[[::1]]", &parsed) && !parse_ipv6_host("[::1]:21", &parsed));
    w.stack.has_ipv6 = true;
    socket = SharedPointer<ITcpSocket>();
  }
}

static void test_transfers() {
  World w;
  const std::string big = pattern(300000, 9);
  w.server->files["/big.bin"].data = big;
  {   // read in order: one RETR, no REST
    std::string data;
    CHECK(read_all(*w.fs, "/10.0.0.5/big.bin", &data, 7001) == Status::Ok && data == big);
    CHECK(w.server->count("RETR /big.bin") == 1 && w.server->count("REST") == 0);
  }
  {   // read from the middle, back and forth: REST each time the position jumps
    w.server->clear_log();
    UniquePointer<IFile> f;
    CHECK(w.fs->open_file("/10.0.0.5/big.bin", OpenMode::Read, &f) == Status::Ok && f->size() == big.size());
    uint8_t buffer[1000];
    uint64_t got = 0;
    CHECK(f->read(123456, ByteView(buffer), &got) == Status::Ok && got == 1000 && memcmp(buffer, big.data() + 123456, 1000) == 0);
    CHECK(f->read(124456, ByteView(buffer), &got) == Status::Ok && got == 1000 && memcmp(buffer, big.data() + 124456, 1000) == 0);   // (follows on: the same transfer)
    CHECK(w.server->count("REST 123456") == 1 && w.server->count("RETR") == 1);
    CHECK(f->read(5, ByteView(buffer), &got) == Status::Ok && got == 1000 && memcmp(buffer, big.data() + 5, 1000) == 0);
    CHECK(w.server->count("REST 5") == 1 && w.server->count("RETR") == 2);
    CHECK(f->read(0, ByteView(buffer), &got) == Status::Ok && got == 1000 && memcmp(buffer, big.data(), 1000) == 0);
    CHECK(w.server->count("REST") == 2 && w.server->count("RETR") == 3);   // (from the start: no REST)
    CHECK(f->read(299500, ByteView(buffer), &got) == Status::Ok && got == 500 && memcmp(buffer, big.data() + 299500, 500) == 0);
    CHECK(f->read(300000, ByteView(buffer), &got) == Status::Ok && got == 0 && f->read(999999, ByteView(buffer), &got) == Status::Ok && got == 0);
    // A server without REST.
    w.server->script["REST"] = {"502 No REST\r\n"};
    CHECK(f->read(77, ByteView(buffer), &got) == Status::Unsupported);
    CHECK(f->read(77, ByteView(buffer), &got) == Status::Ok && got == 1000 && memcmp(buffer, big.data() + 77, 1000) == 0);
  }
  {   // upload, append, truncate
    w.server->clear_log();
    CHECK(write_all(*w.fs, "/10.0.0.5/up.bin", big, OpenMode::CreateTruncate, 9999) == Status::Ok && w.server->file("/up.bin") == big);
    CHECK(w.server->count("STOR /up.bin") == 1 && w.server->count("APPE") == 0);
    CHECK(write_all(*w.fs, "/10.0.0.5/up.bin", "tail", OpenMode::CreateOrOpen) == Status::Ok && w.server->file("/up.bin") == big + "tail" && w.server->count("APPE /up.bin") == 1);
    UniquePointer<IFile> f;
    uint64_t n = 0;
    CHECK(w.fs->open_file("/10.0.0.5/up.bin", OpenMode::ReadWrite, &f) == Status::Ok);
    CHECK(f->write(17, ConstByteView(reinterpret_cast<const uint8_t*>("x"), 1), &n) == Status::Unsupported);   // (FTP cannot write into the middle)
    CHECK(f->resize(5) == Status::Unsupported && f->resize(0) == Status::Ok && w.server->file("/up.bin").empty());
    f = UniquePointer<IFile>();
    // An empty file is made when a new one is closed without a write.
    CHECK(w.fs->open_file("/10.0.0.5/empty.txt", OpenMode::CreateOrOpen, &f) == Status::Ok && w.server->file("/empty.txt") == "<missing>");
    f = UniquePointer<IFile>();
    CHECK(w.server->file("/empty.txt").empty());
    CHECK(w.fs->open_file("/10.0.0.5/hello.txt", OpenMode::Read, &f) == Status::Ok && f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>("x"), 1), &n) == Status::ReadOnly);
    f = UniquePointer<IFile>();
    CHECK(w.fs->open_file("/10.0.0.5/sub", OpenMode::Read, &f) == Status::IsADirectory && w.fs->open_file("/10.0.0.5/none", OpenMode::Read, &f) == Status::NotFound);
  }
  {   // the server says the upload failed at its end: the flush says so
    w.server->script["STOR"] = {"553 Not allowed\r\n"};
    CHECK(write_all(*w.fs, "/10.0.0.5/denied.txt", "x") == Status::AccessDenied);
  }
  {   // the folder commands
    CHECK(w.fs->create_directory("/10.0.0.5/made") == Status::Ok && w.fs->create_directory("/10.0.0.5/made") == Status::AlreadyExists);
    CHECK(w.fs->rename("/10.0.0.5/hello.txt", "/10.0.0.5/made/moved.txt") == Status::Ok && w.server->file("/made/moved.txt") == "hello ftp\n");
    CHECK(w.fs->rename("/10.0.0.5/tool", "/10.0.0.5/made/moved.txt") == Status::AlreadyExists && w.fs->rename("/10.0.0.5/none", "/10.0.0.5/x") == Status::NotFound);
    CHECK(w.fs->remove("/10.0.0.5/made") == Status::NotEmpty && w.fs->remove("/10.0.0.5/made/moved.txt") == Status::Ok && w.fs->remove("/10.0.0.5/made") == Status::Ok);
    CHECK(w.fs->remove("/10.0.0.5/tool") == Status::Ok && w.fs->remove("/10.0.0.5/tool") == Status::NotFound);
    CHECK(w.fs->create_directory("/10.0.0.5/a\r\nDELE x") == Status::InvalidPath && w.server->count("DELE x") == 0);
  }
}

static void test_metadata() {
  MetadataChange touch;
  touch.set_modified = true;
  touch.modified = 1000000000;
  MetadataChange chmod;
  chmod.set_unix_mode = true;
  chmod.unix_mode = 0640;
  DirectoryEntry e;
  {   // MFMT, and stat by MLST
    World w;
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", touch) == Status::Ok && w.server->count("MFMT 20010909014640 /hello.txt") == 1);
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.modified == 1000000000 && e.size == 10 && e.unix_mode_known && e.unix_mode == 0644 && e.name.view().equals("hello.txt"));
    CHECK(w.server->count("MLST /hello.txt") == 1 && w.server->count("MDTM") == 0);
    CHECK(w.fs->set_metadata("/10.0.0.5/none", touch) == Status::NotFound);
    // SITE CHMOD (this server's FEAT has no MFF).
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Ok && w.server->count("SITE CHMOD 640 /hello.txt") == 1 && w.server->mode("/hello.txt") == 0640);
    chmod.unix_mode = 04755;
    CHECK(w.fs->set_metadata("/10.0.0.5/sub/inner.txt", chmod) == Status::Ok && w.server->count("SITE CHMOD 4755 /sub/inner.txt") == 1 && w.server->mode("/sub/inner.txt") == 04755);
    chmod.unix_mode = 0;
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Ok && w.server->count("SITE CHMOD 000 /hello.txt") == 1 && w.server->mode("/hello.txt") == 0);
    chmod.unix_mode = 0640;
    CHECK(w.fs->set_metadata("/10.0.0.5/none", chmod) == Status::NotFound && w.server->count("MFF") == 0);
    // Both at once.
    MetadataChange both = touch;
    both.set_unix_mode = true;
    both.unix_mode = 0600;
    both.modified = 86400;
    CHECK(w.fs->set_metadata("/10.0.0.5/tool", both) == Status::Ok && w.server->mode("/tool") == 0600 && w.fs->stat("/10.0.0.5/tool", &e) == Status::Ok && e.modified == 86400 && e.unix_mode == 0600);
    // What FTP has nothing for.
    MetadataChange read_only;
    read_only.set_read_only = true;
    MetadataChange nothing;
    CHECK(w.fs->set_metadata("/10.0.0.5/tool", read_only) == Status::Unsupported && w.fs->set_metadata("/10.0.0.5/tool", nothing) == Status::Ok);
    CHECK(w.fs->set_metadata("/10.0.0.5", chmod) == Status::Unsupported && w.fs->set_metadata("/", chmod) == Status::Unsupported);
  }
  {   // not the user's file: 550 from a file that exists is "denied"
    World w("10.0.0.5", false);
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::AccessDenied && w.server->mode("/hello.txt") == 0644);
  }
  {   // permissions the server tells only when asked: asked for once per connection; not asked when they come anyway or are not on offer
    World w;
    w.server->features = {"MLST type*;size*;modify*;perm*;UNIX.mode;"};
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("OPTS MLST type;size;modify;perm;UNIX.mode;") == 1);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("OPTS MLST") == 1);
    World on, none;
    none.server->features = {"MLST type*;size*;modify*;"};
    CHECK(list(*on.fs, "/10.0.0.5") == Status::Ok && on.server->count("OPTS MLST") == 0 && list(*none.fs, "/10.0.0.5") == Status::Ok && none.server->count("OPTS MLST") == 0);
    World refuses;   // (a server that will not: the listing works all the same)
    refuses.server->features = {"MLST type*;UNIX.mode;"};
    refuses.server->script["OPTS"] = {"200 UTF8 on\r\n", "501 No\r\n"};
    CHECK(list(*refuses.fs, "/10.0.0.5") == Status::Ok);
  }
  {   // MFF when FEAT lists it with UNIX.mode; and for the time on a server without MFMT
    World w;
    w.server->has_mff = true;
    w.server->has_mfmt = false;
    w.server->features = {"MLST type*;", "MFF modify;UNIX.group;UNIX.mode;"};
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Ok && w.server->count("MFF UNIX.mode=0640; /hello.txt") == 1 && w.server->count("SITE") == 0 &&
          w.server->mode("/hello.txt") == 0640);
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", touch) == Status::Ok && w.server->count("MFF modify=20010909014640; /hello.txt") == 1 && w.server->count("MFMT") == 0);
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.modified == 1000000000 && e.unix_mode == 0640);
    CHECK(w.fs->set_metadata("/10.0.0.5/none", chmod) == Status::NotFound);
  }
  {   // MFF without the UNIX.mode fact: SITE CHMOD
    World w;
    w.server->has_mff = true;
    w.server->features = {"MLST type*;", "MFF modify;"};
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Ok && w.server->count("MFF") == 0 && w.server->count("SITE CHMOD 640 /hello.txt") == 1);
  }
  {   // neither: Unsupported, for real, found out once
    World w;
    w.server->has_site_chmod = false;
    w.server->has_mfmt = false;
    w.server->features = {"MLST type*;"};
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Unsupported && w.server->count("SITE CHMOD") == 1 && w.server->mode("/hello.txt") == 0644);
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Unsupported && w.server->count("SITE CHMOD") == 1);
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", touch) == Status::Unsupported && w.server->count("MFMT") == 0 && w.server->count("MFF") == 0);
    // Both asked, one impossible: nothing is changed.
    MetadataChange both = touch;
    both.set_unix_mode = true;
    w.server->has_site_chmod = true;
    w.fs->forget("10.0.0.5");
    w.fs->set_security("10.0.0.5", FtpSecurity::Plain);
    w.fs->set_credentials("10.0.0.5", "alice", "secret");
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", both) == Status::Unsupported && w.server->count("SITE CHMOD") == 1);
  }
  {   // no FEAT at all: LIST, and neither MFMT nor MDTM is tried
    World w;
    w.server->has_feat = w.server->has_mlsd = w.server->has_mlst = false;
    std::vector<DirectoryEntry> entries;
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok && w.server->count("LIST /") == 1 && w.server->count("MLSD") == 0);
    CHECK(entries.size() == 4 && find(entries, "tool") && find(entries, "tool")->unix_mode_known && find(entries, "tool")->unix_mode == 04755 && find(entries, "tool")->size == 2 &&
          find(entries, "sub") && find(entries, "sub")->unix_mode == 02755 && find(entries, "sub")->type == NodeType::Directory &&
          find(entries, "hello.txt")->modified == 1704153600);   // (LIST has the day only: 2024-01-02 00:00)
    CHECK(w.fs->stat("/10.0.0.5/sub/inner.txt", &e) == Status::Ok && e.size == 6 && e.unix_mode == 0600 && e.modified == 1704153600 && w.server->count("MDTM") == 0);
    CHECK(w.fs->set_metadata("/10.0.0.5/hello.txt", touch) == Status::Unsupported && w.fs->set_metadata("/10.0.0.5/hello.txt", chmod) == Status::Ok);
  }
  {   // LIST with MDTM in FEAT: stat has the second
    World w;
    w.server->has_mlsd = w.server->has_mlst = false;
    w.server->features = {"MDTM", "MFMT", "REST STREAM"};
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.modified == 1704198896 && w.server->count("MDTM /hello.txt") == 1);
    CHECK(w.fs->stat("/10.0.0.5/sub", &e) == Status::Ok && e.type == NodeType::Directory && w.server->count("MDTM") == 1);   // (files only)
    w.server->script["MDTM"] = {"213 nonsense\r\n", "550 No\r\n"};
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.modified == 1704153600 && w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.modified == 1704153600);
    CHECK(w.fs->stat("/10.0.0.5/none", &e) == Status::NotFound);
  }
  {   // FEAT promises MLST and the server knows no MLSD: LIST, and no MLSD again on that connection
    World w;
    w.server->has_mlsd = false;
    std::vector<DirectoryEntry> entries;
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok && entries.size() == 4 && w.server->count("MLSD") == 1 && w.server->count("LIST") == 1);
    CHECK(list(*w.fs, "/10.0.0.5/sub") == Status::Ok && w.server->count("MLSD") == 1 && w.server->count("LIST") == 2);
    CHECK(list(*w.fs, "/10.0.0.5/none") == Status::NotFound);
  }
}

// One round of everything, whatever comes of it.
static void exercise(World& w, const std::string& host = "10.0.0.5") {
  const std::string root = "/" + host;
  std::vector<DirectoryEntry> entries;
  std::string data;
  DirectoryEntry e;
  TestAllocator a;
  String home(a);
  MetadataChange change;
  change.set_modified = true;
  change.modified = 1000000000;
  change.set_unix_mode = true;
  change.unix_mode = 0600;
  (void)w.fs->home_folder(view_of(host), &home);
  (void)list(*w.fs, root, &entries);
  (void)w.fs->stat(view_of(root + "/hello.txt"), &e);
  (void)read_all(*w.fs, root + "/hello.txt", &data);
  (void)write_all(*w.fs, root + "/w.txt", "written");
  (void)w.fs->set_metadata(view_of(root + "/hello.txt"), change);
  (void)w.fs->create_directory(view_of(root + "/d"));
  (void)w.fs->rename(view_of(root + "/w.txt"), view_of(root + "/d/w.txt"));
  (void)w.fs->remove(view_of(root + "/d/w.txt"));
  (void)w.fs->remove(view_of(root + "/d"));
}

static void test_broken_replies() {
  // How many replies a round takes when all is well.
  uint64_t replies = 0;
  {
    World w;
    exercise(w);
    replies = w.server->replies;
    CHECK(replies > 25 && w.server->sessions == 1 && w.server->file("/w.txt") == "<missing>" && w.server->mode("/hello.txt") == 0600);
  }
  // Each reply in turn cut short (and the connection closed), at several places; then each with one bit flipped, in its code, its separator
  // and its text. Whatever the calls answer, none hangs or reads what is not there, and afterwards the server can be used again.
  int runs = 0;
  for (int active = 0; active < 2; ++active) {
    for (uint64_t at = 0; at < replies; ++at) {
      for (int kind = 0; kind < 14; ++kind) {
        World w;
        if (active) w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
        w.server->fault_at = static_cast<int64_t>(at);
        static constexpr int kCuts[6] = {0, 1, 3, 4, 9, 1000000};        // (the last: whole, then closed)
        static constexpr int kFlips[8] = {0, 5, 8 + 2, 16 + 4, 24 + 0, 24 + 3, 32 + 1, 8 * 11 + 6};
        if (kind < 6) w.server->fault_cut = kCuts[kind];
        else w.server->fault_flip = kFlips[kind - 6];
        exercise(w);
        w.server->fault_at = -1;
        w.server->script.clear();
        std::vector<DirectoryEntry> entries;
        Status s = list(*w.fs, "/10.0.0.5", &entries);
        if (s != Status::Ok) s = list(*w.fs, "/10.0.0.5", &entries);   // (the first may find the connection broken)
        CHECK(s == Status::Ok && find(entries, "hello.txt"));
        CHECK(w.net.client_listeners.empty());
        ++runs;
      }
    }
  }
  CHECK(runs > 500);
  {   // a reply that never ends, one that is one endless line, and silence: an error after the wait, not for ever
    World w;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok);
    // (a command that loses its connection is tried once more on a new one: both tries meet the same)
    w.server->script["MLST"] = {"250-Listing\r\n type=file; /hello.txt\r\n", "250-Listing\r\n type=file; /hello.txt\r\n"};
    DirectoryEntry e;
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Network);
    w.server->script["MLST"] = {std::string("250 ") + std::string(20000, 'x'), std::string("250 ") + std::string(20000, 'x')};
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Network);
    w.server->script["MLST"] = {"", ""};
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Network);
    w.server->script["MLST"] = {"25\r\n", "abc\r\n", "999 What\r\n", "2500 Too long a code\r\n", "\r\n", "1\r\n", "250\r\n"};
    for (int i = 0; i < 3; ++i) CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Network);
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::NotFound);   // ("250" with nothing in it)
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.size == 10);
    // A remark before the reply ("1xx") is passed over.
    w.server->script["MLST"] = {"110 Restart marker\r\n250-Listing\r\n type=file;size=77; /hello.txt\r\n250 End\r\n"};
    CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.size == 77);
  }
  {   // listings that are cut short or damaged
    World w;
    w.server->has_mlsd = w.server->has_mlst = false;
    w.server->features = {};
    std::vector<DirectoryEntry> entries;
    w.server->script["LIST"] = {"550 No such folder\r\n", "450 No files found\r\n", "226 Nothing was sent\r\n"};
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::NotFound);
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok && entries.empty());   // (how some servers say "empty")
    CHECK(list(*w.fs, "/10.0.0.5", &entries) != Status::Ok);
    CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok && entries.size() == 4);
  }
}

static void test_proxy() {
  TestAllocator a;
  {
    World w("ftp.test");
    FakeProxy proxy(w.net);
    ProxySettings settings(a);
    settings.kind = ProxyKind::Socks5;
    CHECK(settings.host.assign("10.0.0.9"));
    w.fs->set_proxy("ftp.test", settings);
    std::vector<DirectoryEntry> entries;
    std::string data;
    CHECK(list(*w.fs, "/ftp.test", &entries) == Status::Ok && entries.size() == 4);
    CHECK(read_all(*w.fs, "/ftp.test/hello.txt", &data) == Status::Ok && data == "hello ftp\n");
    CHECK(write_all(*w.fs, "/ftp.test/via.txt", "through the proxy") == Status::Ok && w.server->file("/via.txt") == "through the proxy");
    // The control connection and every data connection went to the proxy, and through it to the server by its name.
    CHECK(proxy.log.size() >= 4 && proxy.log[0] == "ftp.test:21" && proxy.log[1].compare(0, 11, "ftp.test:30") == 0);
    for (const std::string& c : w.net.connects) CHECK(c == "10.0.0.9:1080");
    CHECK(w.net.connects.size() == proxy.log.size());
    // Active mode cannot work through a proxy: refused, not tried.
    w.fs->set_data_mode("ftp.test", FtpDataMode::Active);
    w.server->clear_log();
    CHECK(list(*w.fs, "/ftp.test") == Status::Unsupported && w.server->count("PORT") == 0 && w.server->count("EPRT") == 0 && w.server->count("EPSV") == 0);
    String home(a);
    CHECK(w.fs->home_folder("ftp.test", &home) == Status::Ok);   // (the control connection is fine)
    // ... nor is it what a server that refuses passive mode is turned to.
    w.fs->set_data_mode("ftp.test", FtpDataMode::Passive);
    w.server->has_epsv = w.server->has_pasv = false;
    CHECK(list(*w.fs, "/ftp.test") == Status::Unsupported && w.server->count("PORT") == 0 && w.server->count("EPRT") == 0);
    w.server->has_epsv = true;
    // A proxy that is not there; then no proxy again.
    CHECK(settings.host.assign("10.0.0.77"));
    w.fs->set_proxy("ftp.test", settings);
    CHECK(list(*w.fs, "/ftp.test") == Status::Network);
    settings.kind = ProxyKind::None;
    w.fs->set_proxy("ftp.test", settings);
    const size_t before = proxy.log.size();
    CHECK(list(*w.fs, "/ftp.test") == Status::Ok && proxy.log.size() == before);
  }
  {   // a server the proxy cannot find
    World w("gone.test");
    FakeProxy proxy(w.net);
    ProxySettings settings(a);
    settings.kind = ProxyKind::Socks5;
    CHECK(settings.host.assign("10.0.0.9"));
    w.fs->set_proxy("gone.test", settings);
    const Status s = list(*w.fs, "/gone.test");
    CHECK(s == Status::NotFound || s == Status::Network);
    CHECK(proxy.log.size() == 1 && w.server->sessions == 0);
  }
  {   // an IPv6 server through the proxy: EPSV, and the data connection through the proxy too
    World w("[2001:db8::5]");
    FakeProxy proxy(w.net);
    ProxySettings settings(a);
    settings.kind = ProxyKind::Socks5;
    CHECK(settings.host.assign("10.0.0.9"));
    w.fs->set_proxy("[2001:db8::5]", settings);
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok && proxy.log.size() == 2 && w.server->count("EPSV") == 1);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- several connections

static void test_connections() {
  {   // the limit is kept between 1 and 10
    World w;
    CHECK(w.fs->connection_limit("10.0.0.5") == 1 && w.fs->connection_limit("never.seen") == 1);
    w.fs->set_connection_limit("10.0.0.5", 0);
    CHECK(w.fs->connection_limit("10.0.0.5") == 1);
    w.fs->set_connection_limit("10.0.0.5", 77);
    CHECK(w.fs->connection_limit("10.0.0.5") == 10);
    w.fs->set_connection_limit("10.0.0.5", 3);
    CHECK(w.fs->connection_limit("10.0.0.5") == 3 && w.fs->security("10.0.0.5") == FtpSecurity::Plain);
  }
  const std::string one = pattern(60000, 11), two = pattern(60000, 12);
  {   // one connection, two files read in turns: each gives way to the other and starts again where it was (REST)
    World w;
    w.server->files["/one.bin"].data = one;
    w.server->files["/two.bin"].data = two;
    UniquePointer<IFile> f, g;
    CHECK(w.fs->open_file("/10.0.0.5/one.bin", OpenMode::Read, &f) == Status::Ok && w.fs->open_file("/10.0.0.5/two.bin", OpenMode::Read, &g) == Status::Ok);
    std::string got_one(60000, '\0'), got_two(60000, '\0');
    for (uint64_t at = 0; at < 60000; at += 10000) {
      uint64_t n = 0;
      CHECK(f->read(at, ByteView(reinterpret_cast<uint8_t*>(got_one.data()) + at, 10000), &n) == Status::Ok && n == 10000);
      CHECK(g->read(at, ByteView(reinterpret_cast<uint8_t*>(got_two.data()) + at, 10000), &n) == Status::Ok && n == 10000);
    }
    CHECK(got_one == one && got_two == two && w.server->sessions == 1 && w.server->most_sessions == 1 && w.server->count("REST 10000") == 2 && w.server->count("REST 50000") == 2);
    {   // a file being written, its folder listed in between by the same thread, more written: nothing waits, every byte arrives
      UniquePointer<IFile> out;
      uint64_t wrote = 0;
      std::vector<DirectoryEntry> entries;
      CHECK(w.fs->connection_limit("10.0.0.5") == 1);
      CHECK(w.fs->open_file("/10.0.0.5/sub/copy.bin", OpenMode::CreateTruncate, &out) == Status::Ok);
      CHECK(out->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(two.data()), 25000), &wrote) == Status::Ok && wrote == 25000);
      CHECK(list(*w.fs, "/10.0.0.5/sub", &entries) == Status::Ok && find(entries, "copy.bin") && find(entries, "copy.bin")->size == 25000);
      CHECK(out->write(25000, ConstByteView(reinterpret_cast<const uint8_t*>(two.data()) + 25000, 20000), &wrote) == Status::Ok && wrote == 20000);
      CHECK(list(*w.fs, "/10.0.0.5/sub") == Status::Ok && w.fs->create_directory("/10.0.0.5/sub/dir") == Status::Ok);
      CHECK(out->write(45000, ConstByteView(reinterpret_cast<const uint8_t*>(two.data()) + 45000, 15000), &wrote) == Status::Ok && wrote == 15000);
      out = UniquePointer<IFile>();
      CHECK(w.server->file("/sub/copy.bin") == two && w.server->sessions == 1);
    }
    // An upload that gives way is completed, and goes on by appending.
    UniquePointer<IFile> up;
    uint64_t n = 0;
    DirectoryEntry e;
    CHECK(w.fs->open_file("/10.0.0.5/up.bin", OpenMode::CreateTruncate, &up) == Status::Ok);
    CHECK(up->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(one.data()), 30000), &n) == Status::Ok && n == 30000);
    CHECK(w.fs->stat("/10.0.0.5/up.bin", &e) == Status::Ok && e.size == 30000);
    CHECK(up->write(30000, ConstByteView(reinterpret_cast<const uint8_t*>(one.data()) + 30000, 30000), &n) == Status::Ok && n == 30000 && up->flush() == Status::Ok);
    CHECK(w.server->file("/up.bin") == one && w.server->count("STOR /up.bin") == 1 && w.server->count("APPE /up.bin") == 1);
  }
  {   // two connections: both transfers run at once, undisturbed, and a third call takes its turn on one of them
    World w;
    w.fs->set_connection_limit("10.0.0.5", 2);
    w.server->files["/one.bin"].data = one;
    w.server->files["/two.bin"].data = two;
    UniquePointer<IFile> f, g;
    CHECK(w.fs->open_file("/10.0.0.5/one.bin", OpenMode::Read, &f) == Status::Ok && w.fs->open_file("/10.0.0.5/two.bin", OpenMode::Read, &g) == Status::Ok);
    std::string got_one(60000, '\0'), got_two(60000, '\0');
    for (uint64_t at = 0; at < 60000; at += 10000) {
      uint64_t n = 0;
      CHECK(f->read(at, ByteView(reinterpret_cast<uint8_t*>(got_one.data()) + at, 10000), &n) == Status::Ok && n == 10000);
      CHECK(g->read(at, ByteView(reinterpret_cast<uint8_t*>(got_two.data()) + at, 10000), &n) == Status::Ok && n == 10000);
    }
    CHECK(got_one == one && got_two == two && w.server->sessions == 2 && w.server->most_sessions == 2 && w.server->most_transfers == 2 && w.server->count("REST") == 0);
    CHECK(w.server->count("USER alice") == 2 && w.server->count("PASS secret") == 2);   // (the same login on both)
    f = UniquePointer<IFile>();
    g = UniquePointer<IFile>();
    // Lowering the limit closes what is above it; forget() closes the rest.
    w.fs->set_connection_limit("10.0.0.5", 1);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && list(*w.fs, "/10.0.0.5") == Status::Ok);
    CHECK(w.server->open_sessions == 1);
    w.fs->forget("10.0.0.5");
    CHECK(w.server->open_sessions == 0);
  }
  {   // forget() with files open and transfers under way: every connection closes, the files answer "network" from then on
    World w;
    w.fs->set_connection_limit("10.0.0.5", 3);
    w.server->files["/one.bin"].data = one;
    UniquePointer<IFile> f, up;
    uint8_t buffer[100];
    uint64_t n = 0;
    CHECK(w.fs->open_file("/10.0.0.5/one.bin", OpenMode::Read, &f) == Status::Ok && f->read(0, ByteView(buffer), &n) == Status::Ok);
    CHECK(w.fs->open_file("/10.0.0.5/up.bin", OpenMode::CreateTruncate, &up) == Status::Ok && up->write(0, ConstByteView(buffer), &n) == Status::Ok);
    CHECK(w.server->open_sessions == 2);
    w.fs->forget("10.0.0.5");
    CHECK(w.server->open_sessions == 0 && w.server->file("/up.bin").size() == 100);   // (the upload was completed with what had been written)
    CHECK(f->read(100, ByteView(buffer), &n) == Status::Network && up->write(100, ConstByteView(buffer), &n) == Status::Network);
    // New credentials do the same to the files of the old ones.
    w.fs->set_security("10.0.0.5", FtpSecurity::Plain);
    w.fs->set_credentials("10.0.0.5", "alice", "secret");
    UniquePointer<IFile> again;
    CHECK(w.fs->open_file("/10.0.0.5/one.bin", OpenMode::Read, &again) == Status::Ok && again->read(0, ByteView(buffer), &n) == Status::Ok && w.server->open_sessions == 1);
    w.fs->set_credentials("10.0.0.5", "alice", "secret");
    CHECK(w.server->open_sessions == 0 && again->read(100, ByteView(buffer), &n) == Status::Network);
  }
}

// A point every thread must reach before any goes on.
struct Barrier {
  std::mutex m;
  int waiting = 0, wanted;
  explicit Barrier(int n) : wanted(n) {}
  void arrive() {
    {
      std::lock_guard<std::mutex> lock(m);
      ++waiting;
    }
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(m);
        if (waiting >= wanted) return;
      }
      std::this_thread::yield();
    }
  }
};

static void test_threads() {
  constexpr int kThreads = 4;
  {   // as many connections as transfers: all of them under way at the same moment, none in another's way
    World w;
    w.fs->set_connection_limit("10.0.0.5", kThreads);
    std::vector<std::string> contents;
    for (int i = 0; i < kThreads; ++i) {
      contents.push_back(pattern(200000 + i * 1000, 100 + i));
      w.server->files["/file" + std::to_string(i)].data = contents.back();
    }
    Barrier barrier(kThreads);
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
      threads.emplace_back([&, i] {
        UniquePointer<IFile> f;
        const std::string path = "/10.0.0.5/file" + std::to_string(i);
        CHECK(w.fs->open_file(view_of(path), OpenMode::Read, &f) == Status::Ok);
        if (!f) return barrier.arrive();
        std::string got;
        uint8_t buffer[3000];
        uint64_t n = 0;
        CHECK(f->read(0, ByteView(buffer), &n) == Status::Ok && n == sizeof buffer);
        got.append(reinterpret_cast<const char*>(buffer), n);
        barrier.arrive();   // (every thread has its transfer open now)
        for (;;) {
          const Status s = f->read(got.size(), ByteView(buffer), &n);
          CHECK(s == Status::Ok);
          if (s != Status::Ok || n == 0) break;
          got.append(reinterpret_cast<const char*>(buffer), n);
        }
        CHECK(got == contents[i]);
      });
    }
    for (std::thread& t : threads) t.join();
    std::lock_guard<std::recursive_mutex> lock(w.net.m);
    CHECK(w.server->sessions == kThreads && w.server->most_transfers == kThreads && w.server->transfers == 0);
    int rests = 0;
    for (const std::string& l : w.server->log) rests += l.compare(0, 4, "REST") == 0;
    CHECK(rests == 0);   // (no transfer had to give way)
  }
  {   // fewer connections than threads, and everything at once: downloads, uploads, listings, stats, changes. Calls wait for each other or
      // take a connection from a file between its calls; every file arrives whole.
    World w;
    w.fs->set_connection_limit("10.0.0.5", 2);
    std::vector<std::string> contents;
    for (int i = 0; i < kThreads; ++i) {
      contents.push_back(pattern(120000 + i * 777, 200 + i));
      w.server->files["/file" + std::to_string(i)].data = contents.back();
    }
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
      threads.emplace_back([&, i] {
        std::string got;
        const std::string name = "/10.0.0.5/file" + std::to_string(i), up = "/10.0.0.5/up" + std::to_string(i);
        CHECK(read_all(*w.fs, name, &got, 2500) == Status::Ok && got == contents[i]);
        CHECK(write_all(*w.fs, up, contents[i], OpenMode::CreateTruncate, 3500) == Status::Ok);
        CHECK(read_all(*w.fs, up, &got, 50000) == Status::Ok && got == contents[i]);
      });
    }
    threads.emplace_back([&] {
      for (int round = 0; round < 60; ++round) {
        std::vector<DirectoryEntry> entries;
        DirectoryEntry e;
        CHECK(list(*w.fs, "/10.0.0.5", &entries) == Status::Ok && find(entries, "hello.txt"));
        CHECK(w.fs->stat("/10.0.0.5/hello.txt", &e) == Status::Ok && e.size == 10);
        MetadataChange change;
        change.set_unix_mode = true;
        change.unix_mode = static_cast<uint16_t>(0600 + (round & 7));
        CHECK(w.fs->set_metadata("/10.0.0.5/tool", change) == Status::Ok);
      }
    });
    threads.emplace_back([&] {
      TestAllocator a;
      for (int round = 0; round < 200; ++round) {
        String home(a);
        CHECK(w.fs->home_folder("10.0.0.5", &home) == Status::Ok && home.view().equals("/home/alice"));
        CHECK(w.fs->connection_limit("10.0.0.5") == 2 && w.fs->data_mode("10.0.0.5") == FtpDataMode::Passive);
      }
    });
    for (std::thread& t : threads) t.join();
    std::lock_guard<std::recursive_mutex> lock(w.net.m);
    for (int i = 0; i < kThreads; ++i) CHECK(w.server->files["/up" + std::to_string(i)].data == contents[i]);
    CHECK(w.server->most_sessions == 2 && w.server->sessions == 2 && w.server->transfers == 0);
  }
  {   // the server forgotten, its login changed and its mode switched while transfers run: calls fail or succeed, nothing breaks, and at the
      // end the server is as usable as ever
    World w;
    w.fs->set_connection_limit("10.0.0.5", 3);
    const std::string content = pattern(150000, 300);
    w.server->files["/file"].data = content;
    std::atomic<bool> stop{false};
    std::atomic<int> whole{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; ++i) {
      threads.emplace_back([&, i] {
        while (!stop.load()) {
          std::string got;
          const Status s = read_all(*w.fs, "/10.0.0.5/file", &got, 1500);
          if (s == Status::Ok) {
            CHECK(got == content);
            ++whole;
          } else {
            CHECK(s == Status::Network || s == Status::LoginRequired || s == Status::LoginFailed || s == Status::Unsupported || s == Status::AccessDenied || s == Status::NotFound);
          }
          const std::string up = "/10.0.0.5/up" + std::to_string(i);
          (void)write_all(*w.fs, up, content.substr(0, 20000), OpenMode::CreateTruncate, 900);
        }
      });
    }
    threads.emplace_back([&] {
      for (int round = 0; round < 40; ++round) {
        switch (round % 4) {
          case 0: w.fs->set_credentials("10.0.0.5", "alice", "secret"); break;
          case 1: w.fs->set_data_mode("10.0.0.5", round % 8 == 1 ? FtpDataMode::Active : FtpDataMode::Passive); break;
          case 2: w.fs->set_connection_limit("10.0.0.5", 1 + round % 3); break;
          default:
            w.fs->forget("10.0.0.5");
            w.fs->set_security("10.0.0.5", FtpSecurity::Plain);
            w.fs->set_credentials("10.0.0.5", "alice", "secret");
            w.fs->set_connection_limit("10.0.0.5", 3);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
      }
      // Leave it in a state in which a read can go through, and let one.
      w.fs->set_security("10.0.0.5", FtpSecurity::Plain);
      w.fs->set_credentials("10.0.0.5", "alice", "secret");
      const int before = whole.load();
      for (int i = 0; i < 20000 && whole.load() == before; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      stop = true;
    });
    for (std::thread& t : threads) t.join();
    CHECK(whole.load() > 0);
    std::string got;
    CHECK(read_all(*w.fs, "/10.0.0.5/file", &got) == Status::Ok && got == content);
    w.fs->forget("10.0.0.5");
    std::lock_guard<std::recursive_mutex> lock(w.net.m);
    CHECK(w.server->open_sessions == 0 && w.net.client_listeners.empty());
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- active mode behind NAT

// The ports the PORT commands in the server's log named.
static std::vector<uint16_t> port_arguments(FakeFtpServer& server) {
  std::lock_guard<std::recursive_mutex> lock(server.net.m);
  std::vector<uint16_t> ports;
  for (const std::string& l : server.log) {
    unsigned h[6] = {};
    if (sscanf(l.c_str(), "PORT %u,%u,%u,%u,%u,%u", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5]) == 6) ports.push_back(static_cast<uint16_t>(h[4] * 256 + h[5]));
  }
  return ports;
}

static void test_nat() {
  static const char* const kHost = "203.0.113.5";
  const std::string root = std::string("/") + kHost;
  {   // who is behind NAT
    const auto v4 = [](uint8_t a, uint8_t b, uint8_t c, uint8_t d) { return IpAddress(Ipv4Address::make(a, b, c, d)); };
    const IpAddress internet = v4(203, 0, 113, 5);
    CHECK(FtpFileSystem::behind_nat(v4(192, 168, 1, 50), internet) && FtpFileSystem::behind_nat(v4(10, 1, 2, 3), internet) && FtpFileSystem::behind_nat(v4(172, 16, 0, 1), internet));
    CHECK(FtpFileSystem::behind_nat(v4(172, 31, 255, 254), internet) && FtpFileSystem::behind_nat(v4(100, 64, 0, 1), internet) && FtpFileSystem::behind_nat(v4(100, 127, 255, 254), internet));
    CHECK(FtpFileSystem::behind_nat(v4(169, 254, 7, 7), internet));
    // A public address of one's own; the neighbours of the private ranges.
    CHECK(!FtpFileSystem::behind_nat(v4(198, 51, 100, 2), internet) && !FtpFileSystem::behind_nat(v4(172, 15, 0, 1), internet) && !FtpFileSystem::behind_nat(v4(172, 32, 0, 1), internet));
    CHECK(!FtpFileSystem::behind_nat(v4(100, 63, 0, 1), internet) && !FtpFileSystem::behind_nat(v4(100, 128, 0, 1), internet) && !FtpFileSystem::behind_nat(v4(11, 0, 0, 1), internet));
    CHECK(!FtpFileSystem::behind_nat(v4(192, 169, 0, 1), internet) && !FtpFileSystem::behind_nat(v4(169, 253, 0, 1), internet));
    // A server that is not on the internet: the same network, this machine, a link-local one, none at all.
    const IpAddress home = v4(192, 168, 1, 50);
    CHECK(!FtpFileSystem::behind_nat(home, v4(192, 168, 1, 9)) && !FtpFileSystem::behind_nat(home, v4(10, 0, 0, 5)) && !FtpFileSystem::behind_nat(home, v4(127, 0, 0, 1)));
    CHECK(!FtpFileSystem::behind_nat(home, v4(169, 254, 1, 1)) && !FtpFileSystem::behind_nat(home, v4(100, 64, 1, 1)) && !FtpFileSystem::behind_nat(home, v4(0, 0, 0, 0)));
    CHECK(!FtpFileSystem::behind_nat(home, v4(224, 0, 0, 1)) && !FtpFileSystem::behind_nat(home, v4(255, 255, 255, 255)));
    CHECK(!FtpFileSystem::behind_nat(IpAddress(kClient6), IpAddress(kServer6)) && !FtpFileSystem::behind_nat(home, IpAddress(kServer6)) && !FtpFileSystem::behind_nat(IpAddress(kClient6), internet));
  }
  {   // the settings
    World w;
    IpAddress fixed;
    uint16_t first = 0, last = 0;
    CHECK(w.fs->active_address("10.0.0.5", &fixed) == FtpActiveAddress::Automatic && fixed.is_unspecified());
    w.fs->active_ports("10.0.0.5", &first, &last);
    CHECK(first == 49152 && last == 65535);
    w.fs->active_ports("never.seen", &first, &last);
    CHECK(first == 49152 && last == 65535 && w.fs->active_address("never.seen") == FtpActiveAddress::Automatic);
    CHECK(!w.fs->set_active_address("10.0.0.5", FtpActiveAddress::Fixed) && !w.fs->set_active_address("10.0.0.5", FtpActiveAddress::Fixed, IpAddress(Ipv4Address::make(224, 0, 0, 1))));
    CHECK(w.fs->active_address("10.0.0.5") == FtpActiveAddress::Automatic);
    CHECK(w.fs->set_active_address("10.0.0.5", FtpActiveAddress::Fixed, IpAddress(Ipv4Address::make(198, 51, 100, 77))));
    CHECK(w.fs->active_address("10.0.0.5", &fixed) == FtpActiveAddress::Fixed && fixed == IpAddress(Ipv4Address::make(198, 51, 100, 77)));
    CHECK(w.fs->set_active_address("10.0.0.5", FtpActiveAddress::Interface) && w.fs->active_address("10.0.0.5", &fixed) == FtpActiveAddress::Interface && fixed.is_unspecified());
    CHECK(w.fs->set_active_address("10.0.0.5", FtpActiveAddress::Mapped) && w.fs->active_address("10.0.0.5") == FtpActiveAddress::Mapped);
    CHECK(!w.fs->set_active_ports("10.0.0.5", 0, 100) && !w.fs->set_active_ports("10.0.0.5", 5001, 5000));
    w.fs->active_ports("10.0.0.5", &first, &last);
    CHECK(first == 49152 && last == 65535);
    CHECK(w.fs->set_active_ports("10.0.0.5", 50000, 50009));
    w.fs->active_ports("10.0.0.5", &first, &last);
    CHECK(first == 50000 && last == 50009 && w.fs->security("10.0.0.5") == FtpSecurity::Plain);   // (the other settings stay)
    w.fs->forget("10.0.0.5");
    w.fs->active_ports("10.0.0.5", &first, &last);
    CHECK(first == 49152 && w.fs->active_address("10.0.0.5") == FtpActiveAddress::Automatic);
  }
  // Behind a router of each kind: the server is told the router's outer address and the port mapped there, connects to it, and the
  // mapping is gone when the data connection is.
  for (const char* speaks : {"pcp", "natpmp", "upnp", "upnp2", "pcp natpmp upnp"}) {
    World w(kHost, true, speaks);
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    std::vector<DirectoryEntry> entries;
    std::string data;
    CHECK(list(*w.fs, root, &entries) == Status::Ok && entries.size() == 4);
    CHECK(w.gateway->maps == 1 && w.gateway->unmaps == 1 && w.gateway->mapping_count() == 0);
    CHECK(read_all(*w.fs, root + "/sub/inner.txt", &data) == Status::Ok && data == "nested");
    CHECK(write_all(*w.fs, root + "/sub/new.bin", pattern(50000, 3)) == Status::Ok && w.server->file("/sub/new.bin") == pattern(50000, 3));
    CHECK(w.server->count("PORT 203,0,113,7,") >= 3 && w.server->count("PORT") == w.server->count("PORT 203,0,113,7,") && w.server->count("EPRT") == 0);
    CHECK(w.server->count("EPSV") == 0 && w.server->count("PASV") == 0 && w.server->through_gateway >= 3);
    CHECK(w.gateway->maps >= 3 && w.gateway->maps == w.gateway->unmaps && w.gateway->mapping_count() == 0 && w.net.client_listeners.empty());
    // The mapping is there for as long as the data connection: a file in the middle of being read holds it.
    {
      w.server->files["/big.bin"].data = pattern(300000, 9);
      UniquePointer<IFile> file;
      CHECK(w.fs->open_file(view_of(root + "/big.bin"), OpenMode::Read, &file) == Status::Ok);
      std::vector<uint8_t> buffer(1000);
      uint64_t got = 0;
      CHECK(file && file->read(0, ByteView(buffer.data(), buffer.size()), &got) == Status::Ok && got > 0);
      CHECK(w.gateway->mapping_count() == 1 && w.gateway->renewals == 0);
      // Half of the mapping's hour later it is asked for again (a router that gives permanent leases has nothing to renew).
      w.net.clock += 1900 * 1000;
      CHECK(file->read(got, ByteView(buffer.data(), buffer.size()), &got) == Status::Ok && got > 0);
      CHECK(w.gateway->mapping_count() == 1 && w.gateway->renewals == 1);
      CHECK(file->read(2000, ByteView(buffer.data(), buffer.size()), &got) == Status::Ok && w.gateway->renewals == 1);
      file = UniquePointer<IFile>();
      CHECK(w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.net.client_listeners.empty());
    }
    // ... and a server that is forgotten in the middle of it gives it back too.
    {
      UniquePointer<IFile> file;
      CHECK(w.fs->open_file(view_of(root + "/big.bin"), OpenMode::Read, &file) == Status::Ok);
      std::vector<uint8_t> buffer(1000);
      uint64_t got = 0;
      CHECK(file && file->read(0, ByteView(buffer.data(), buffer.size()), &got) == Status::Ok && w.gateway->mapping_count() == 1);
      w.fs->forget(kHost);
      CHECK(w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.net.client_listeners.empty());
    }
  }
  {   // every way a data connection can fail to come about gives the mapping back
    World w(kHost, true, "pcp");
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    // The server never connects (425), or says it is sending and does not connect.
    w.server->script["MLSD"] = {"425 Can't open data connection\r\n"};
    CHECK(list(*w.fs, root) == Status::Network && w.gateway->maps == 1 && w.gateway->mapping_count() == 0 && w.net.client_listeners.empty());
    w.server->script["MLSD"] = {"150 Here it comes\r\n", "150 Here it comes\r\n"};
    CHECK(list(*w.fs, root) == Status::Network && w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.net.client_listeners.empty());
    // The transfer command is refused.
    std::string data;
    CHECK(read_all(*w.fs, root + "/missing.txt", &data) == Status::NotFound && w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps);
    // The control connection goes while the port is being told, and while the transfer is asked for.
    w.server->script["PORT"] = {"@close", "@close"};
    CHECK(list(*w.fs, root) == Status::Network && w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.net.client_listeners.empty());
    w.server->script["MLSD"] = {"@close", "@close"};
    CHECK(list(*w.fs, root) == Status::Network && w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.net.client_listeners.empty());
    // PORT is not taken (a 4xx reply: no other way is tried).
    w.server->script["PORT"] = {"421 Busy\r\n", "421 Busy\r\n"};
    CHECK(list(*w.fs, root) != Status::Ok && w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps);
    // The router's port stops leading anywhere before the server connects (the router started again).
    w.server->script.clear();
    CHECK(list(*w.fs, root) == Status::Ok);
    const int through = w.server->through_gateway;
    w.gateway->lifetime_cap = 1;
    w.gateway->mangle_udp = [&](std::vector<uint8_t>&) { w.gateway->mappings.clear(); };
    CHECK(list(*w.fs, root) == Status::Network && w.server->through_gateway > through && w.net.client_listeners.empty());
    w.gateway->mangle_udp = nullptr;
    w.gateway->lifetime_cap = 0;
    CHECK(list(*w.fs, root) == Status::Ok && w.gateway->mapping_count() == 0 && w.net.client_listeners.empty());
  }
  {   // the server refuses PORT and EPRT with the router's address: the mapping is given back, and passive mode it is
    World w(kHost, true, "natpmp");
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    w.server->has_port = false;
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT 203,0,113,7,") == 1 && w.server->count("EPRT |1|203.0.113.7|") == 1 && w.server->count("EPSV") == 0);
    CHECK(w.gateway->maps == 1 && w.gateway->unmaps == 1);
    w.server->has_eprt = false;
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("EPSV") == 1 && w.gateway->maps == 2 && w.gateway->unmaps == 2 && w.gateway->mapping_count() == 0);
    CHECK(list(*w.fs, root) == Status::Ok && w.gateway->maps == 2 && w.net.client_listeners.empty());   // (passive for the rest of the connection)
  }
  {   // a router that speaks none of the protocols: found out once, then passive mode, for this connection and (remembered by the mapper) the next
    World w(kHost, true, "");
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT") == 0 && w.server->count("EPRT") == 0 && w.server->count("EPSV") == 1);
    const int asked = w.gateway->pmp_datagrams;
    CHECK(asked == 6 && w.net.client_listeners.empty());
    std::string data;
    CHECK(read_all(*w.fs, root + "/hello.txt", &data) == Status::Ok && data == "hello ftp\n" && w.gateway->pmp_datagrams == asked && w.server->count("PORT") == 0);
    w.server->drop_next_command = true;   // (a new connection starts with active mode again: the mapper says no at once)
    (void)list(*w.fs, root);
    CHECK(list(*w.fs, root) == Status::Ok && w.server->sessions >= 2 && w.gateway->pmp_datagrams == asked && w.server->count("PORT") == 0);
    // ... and when the server has no passive mode either, that is the end of it.
    World none(kHost, true, "");
    none.fs->set_data_mode(kHost, FtpDataMode::Active);
    none.server->has_epsv = none.server->has_pasv = false;
    CHECK(list(*none.fs, root) != Status::Ok && none.server->count("PORT") == 0 && none.net.client_listeners.empty());
  }
  {   // a router that refuses, or has no room: passive mode too, and nothing is left mapped
    for (uint8_t code : {pcp::kNotAuthorized, pcp::kNoResources, pcp::kNetworkFailure}) {
      World w(kHost, true, "pcp");
      w.fs->set_data_mode(kHost, FtpDataMode::Active);
      w.gateway->pcp_results = {code};
      CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT") == 0 && w.server->count("EPSV") == 1 && w.gateway->mapping_count() == 0 && w.net.client_listeners.empty());
    }
    World upnp(kHost, true, "upnp");
    upnp.fs->set_data_mode(kHost, FtpDataMode::Active);
    upnp.gateway->upnp_errors = {606};
    CHECK(list(*upnp.fs, root) == Status::Ok && upnp.server->count("PORT") == 0 && upnp.server->count("EPSV") == 1 && upnp.gateway->mapping_count() == 0);
    // The router gives another port than the one listened on (718 to the first): that one is told.
    World other(kHost, true, "upnp");
    other.fs->set_data_mode(kHost, FtpDataMode::Active);
    other.fs->set_active_ports(kHost, 50000, 50000) ? (void)0 : (void)++g_failed;
    other.gateway->taken = {50000};
    CHECK(list(*other.fs, root) == Status::Ok && other.server->count("PORT 203,0,113,7,") == 1 && other.server->count("PORT 203,0,113,7,195,80") == 0);
    CHECK(other.gateway->maps == 1 && other.gateway->unmaps == 1 && other.server->through_gateway == 1);
  }
  {   // passive mode asks the router for nothing
    World w(kHost, true, "pcp upnp");
    CHECK(list(*w.fs, root) == Status::Ok && w.gateway->pmp_datagrams == 0 && w.gateway->searches == 0 && w.server->count("EPSV") == 1);
  }
  {   // no mapper: Automatic is the interface's address (which this server takes, though a real one behind the router could not reach it)
    World w(kHost, true, "pcp");
    w.fs->set_port_mapper(nullptr);
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    w.net.advertised4 = w.net.client4;
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT 192,168,1,50,") == 1 && w.gateway->pmp_datagrams == 0);
    // ... while Mapped without one cannot be done: passive.
    CHECK(w.fs->set_active_address(kHost, FtpActiveAddress::Mapped));
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT") == 1 && w.server->count("EPSV") == 1 && w.net.client_listeners.empty());
  }
  {   // Interface: the interface's address even behind NAT, and the router is left alone
    World w(kHost, true, "pcp");
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    CHECK(w.fs->set_active_address(kHost, FtpActiveAddress::Interface));
    w.net.advertised4 = w.net.client4;
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT 192,168,1,50,") == 1 && w.gateway->pmp_datagrams == 0 && w.gateway->maps == 0);
  }
  {   // Fixed: the address the user named, a port of the range the user forwards, and the router is not asked
    World w(kHost, true, "pcp upnp");
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    CHECK(w.fs->set_active_address(kHost, FtpActiveAddress::Fixed, IpAddress(Ipv4Address::make(198, 51, 100, 77))) && w.fs->set_active_ports(kHost, 50000, 50003));
    w.net.advertised4 = Ipv4Address::make(198, 51, 100, 77);
    std::string data;
    for (int i = 0; i < 12; ++i) CHECK(read_all(*w.fs, root + "/hello.txt", &data) == Status::Ok && data == "hello ftp\n");
    const std::vector<uint16_t> ports = port_arguments(*w.server);
    bool in_range = ports.size() == 12, varied = false;
    for (uint16_t port : ports) {
      in_range = in_range && port >= 50000 && port <= 50003;
      varied = varied || port != ports[0];
    }
    CHECK(in_range && varied && w.server->count("PORT 198,51,100,77,") == 12 && w.gateway->pmp_datagrams == 0 && w.gateway->searches == 0 && w.gateway->maps == 0);
    // A range of one port: that port; taken by somebody else: no data connection.
    CHECK(w.fs->set_active_ports(kHost, 50010, 50010));
    w.server->clear_log();
    CHECK(read_all(*w.fs, root + "/hello.txt", &data) == Status::Ok && w.server->count("PORT 198,51,100,77,195,90") == 1);
    FakeSocket other(w.net);
    CHECK(other.listen(50010));
    CHECK(read_all(*w.fs, root + "/hello.txt", &data) == Status::Network && w.server->count("PORT") == 1);
    other.abort();
    CHECK(read_all(*w.fs, root + "/hello.txt", &data) == Status::Ok && w.net.client_listeners.empty());
    // An IPv6 address for a server reached over IPv4 does not fit: the interface's.
    CHECK(w.fs->set_active_address(kHost, FtpActiveAddress::Fixed, IpAddress(kClient6)));
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    w.net.advertised4 = w.net.client4;
    w.server->clear_log();
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT 192,168,1,50,") == 1);
  }
  {   // the port range without NAT, and with a mapping: the router is asked for the same number
    World w(kHost, true, "pcp");
    w.fs->set_data_mode(kHost, FtpDataMode::Active);
    CHECK(w.fs->set_active_ports(kHost, 50020, 50020));
    CHECK(list(*w.fs, root) == Status::Ok && w.server->count("PORT 203,0,113,7,195,100") == 1);
  }
  {   // Mapped: the router is asked although the addresses do not look like NAT (a private server behind another router, say)
    World w("10.0.0.5", true, "natpmp");
    w.net.client4 = kClient4;
    w.net.server4 = kServer4;
    w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
    CHECK(w.fs->set_active_address("10.0.0.5", FtpActiveAddress::Mapped));
    w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && w.server->count("PORT 203,0,113,7,") == 1 && w.gateway->maps == 1 && w.gateway->unmaps == 1);
  }
  {   // not behind NAT (a private server on the same network, a public address of one's own): as ever, and the router is not asked
    World w("10.0.0.5", true, "pcp upnp");
    w.net.client4 = kClient4;
    w.net.server4 = kServer4;
    w.net.advertised4 = kClient4;
    w.fs->set_data_mode("10.0.0.5", FtpDataMode::Active);
    std::string data;
    CHECK(list(*w.fs, "/10.0.0.5") == Status::Ok && read_all(*w.fs, "/10.0.0.5/hello.txt", &data) == Status::Ok);
    CHECK(w.server->count("PORT 10,0,0,2,") == 2 && w.gateway->pmp_datagrams == 0 && w.gateway->searches == 0 && w.gateway->maps == 0);
    World open(kHost, true, "pcp upnp");
    open.net.client4 = open.net.advertised4 = Ipv4Address::make(198, 51, 100, 2);
    open.fs->set_data_mode(kHost, FtpDataMode::Active);
    CHECK(list(*open.fs, root) == Status::Ok && open.server->count("PORT 198,51,100,2,") == 1 && open.gateway->pmp_datagrams == 0);
  }
  {   // IPv6 has no NAT: EPRT with the interface's address, whatever is set for IPv4
    World w("[2001:db8::5]", true, "pcp upnp");
    w.fs->set_data_mode("[2001:db8::5]", FtpDataMode::Active);
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok && w.server->count("EPRT |2|2001:db8:0:0:0:0:0:2|") == 1 && w.gateway->pmp_datagrams == 0 && w.gateway->searches == 0);
    CHECK(w.fs->set_active_address("[2001:db8::5]", FtpActiveAddress::Mapped));
    w.fs->set_data_mode("[2001:db8::5]", FtpDataMode::Active);
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok && w.server->count("EPRT |2|2001:db8:0:0:0:0:0:2|") == 2 && w.gateway->pmp_datagrams == 0);
    CHECK(w.fs->set_active_address("[2001:db8::5]", FtpActiveAddress::Fixed, IpAddress(Ipv4Address::make(198, 51, 100, 77))));
    w.fs->set_data_mode("[2001:db8::5]", FtpDataMode::Active);
    CHECK(list(*w.fs, "/[2001:db8::5]") == Status::Ok && w.server->count("EPRT |2|2001:db8:0:0:0:0:0:2|") == 3);
  }
  {   // through a proxy active mode stays impossible, mapper or not
    World w("ftp.test", true, "pcp");
    FakeProxy proxy(w.net);
    ProxySettings settings(w.allocator);
    settings.kind = ProxyKind::Socks5;
    settings.port = 1080;
    CHECK(settings.host.assign("10.0.0.9"));
    w.fs->set_proxy("ftp.test", settings);
    w.fs->set_data_mode("ftp.test", FtpDataMode::Active);
    CHECK(w.fs->set_active_address("ftp.test", FtpActiveAddress::Mapped));
    w.fs->set_data_mode("ftp.test", FtpDataMode::Active);
    CHECK(list(*w.fs, "/ftp.test") == Status::Unsupported && w.server->count("PORT") == 0 && w.gateway->pmp_datagrams == 0);
  }
  // Replies cut short and with bits flipped, with every data connection going through the router: whatever the calls answer, no mapping
  // and no listening port is left behind.
  {
    uint64_t replies = 0;
    {
      World w(kHost, true, "pcp");
      w.fs->set_data_mode(kHost, FtpDataMode::Active);
      exercise(w, kHost);
      replies = w.server->replies;
      CHECK(replies > 25 && w.gateway->maps >= 3 && w.gateway->maps == w.gateway->unmaps);
    }
    int runs = 0;
    for (uint64_t at = 0; at < replies; ++at) {
      for (int kind = 0; kind < 6; ++kind) {
        World w(kHost, true, kind % 2 ? "upnp" : "pcp");
        w.fs->set_data_mode(kHost, FtpDataMode::Active);
        w.server->fault_at = static_cast<int64_t>(at);
        static constexpr int kCuts[3] = {0, 3, 1000000};
        static constexpr int kFlips[3] = {5, 8 + 2, 32 + 1};
        if (kind < 3) w.server->fault_cut = kCuts[kind];
        else w.server->fault_flip = kFlips[kind - 3];
        exercise(w, kHost);
        w.server->fault_at = -1;
        w.server->script.clear();
        if (w.gateway->mapping_count() != 0 || w.gateway->maps != w.gateway->unmaps) printf("  reply %llu, kind %d: a mapping is left\n", static_cast<unsigned long long>(at), kind);
        CHECK(w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.net.client_listeners.empty());
        std::vector<DirectoryEntry> entries;
        Status s = list(*w.fs, root, &entries);
        if (s != Status::Ok) s = list(*w.fs, root, &entries);
        CHECK(s == Status::Ok && find(entries, "hello.txt") && w.gateway->mapping_count() == 0);
        ++runs;
      }
    }
    CHECK(runs > 150);
  }
  {   // several connections, each with data connections of its own through the router, from several threads
    constexpr int kThreads = 4;
    for (const char* speaks : {"pcp", "upnp2"}) {
      World w(kHost, true, speaks);
      w.fs->set_data_mode(kHost, FtpDataMode::Active);
      w.fs->set_connection_limit(kHost, kThreads);
      std::vector<std::string> contents;
      for (int i = 0; i < kThreads; ++i) {
        contents.push_back(pattern(100000 + i * 1000, 200 + i));
        std::lock_guard<std::recursive_mutex> lock(w.net.m);
        w.server->files["/file" + std::to_string(i)].data = contents.back();
      }
      std::atomic<int> wrong{0};
      std::vector<std::thread> threads;
      for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
          for (int round = 0; round < 6; ++round) {
            std::string data;
            if (read_all(*w.fs, root + "/file" + std::to_string(i), &data, 10000) != Status::Ok || data != contents[i]) ++wrong;
            if (write_all(*w.fs, root + "/up" + std::to_string(i), contents[i]) != Status::Ok) ++wrong;
            if (list(*w.fs, root) != Status::Ok) ++wrong;
          }
        });
      }
      for (std::thread& t : threads) t.join();
      CHECK(wrong.load() == 0 && w.server->count("PORT 203,0,113,7,") == w.server->count("PORT") && w.server->count("EPSV") == 0);
      CHECK(w.gateway->mapping_count() == 0 && w.gateway->maps == w.gateway->unmaps && w.gateway->maps >= kThreads * 18 && w.net.client_listeners.empty());
    }
  }
}

int main() {
  test_parsers();
  test_login();
  test_home_folder();
  test_reconnect();
  test_data_modes();
  test_ipv6();
  test_transfers();
  test_metadata();
  test_broken_replies();
  test_proxy();
  test_connections();
  test_threads();
  test_nat();
  if (g_failed) {
    printf("FtpTest: %d FAILED\n", g_failed.load());
    return 1;
  }
  printf("FtpTest: all passed\n");
  return 0;
}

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

#include "Network/Vpn/OpenVpn/OpenVpnLink.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnProtocol.hpp"

namespace network::vpn::openvpn {

namespace {
constexpr uint32_t kProxyTimeoutMs = 30000, kMaxProxyReply = 8192;

bool append_ipv4(String* out, Ipv4Address a) {
  for (int i = 0; i < 4; ++i)
    if ((i && !out->push_back('.')) || !out->append_uint(a.octets[i])) [[unlikely]] return false;
  return true;
}

bool append_address(String* out, const IpAddress& a) {
  if (!a.v6) return append_ipv4(out, a.ipv4);
  char text[64];
  const uint32_t n = format_ipv6(a.ipv6, ArrayView<char>(text));
  return out->push_back('[') && out->append(StringView(text, n)) && out->push_back(']');
}

// The value of `name`="..." (or name=token) in a Digest challenge.
StringView challenge_parameter(StringView challenge, StringView name) {
  for (uint64_t at = 0; at < challenge.size();) {
    const uint64_t found = challenge.find(name, at);
    if (found == StringView::npos) return StringView();
    const uint64_t after = found + name.size();
    const bool starts = found == 0 || challenge[found - 1] == ' ' || challenge[found - 1] == ',' || challenge[found - 1] == '\t';
    if (!starts || after >= challenge.size() || challenge[after] != '=') {
      at = after;
      continue;
    }
    uint64_t v = after + 1;
    if (v < challenge.size() && challenge[v] == '"') {
      const uint64_t end = challenge.find('"', v + 1);
      if (end == StringView::npos) return StringView();
      return challenge.substr(v + 1, end - v - 1);
    }
    uint64_t end = v;
    while (end < challenge.size() && challenge[end] != ',' && challenge[end] != ' ') ++end;
    return challenge.substr(v, end - v);
  }
  return StringView();
}

// MD5 of the parts joined by ':', in lower-case hexadecimal.
void md5_hex(const StringView* parts, int count, char out[33]) {
  crypto::Hasher h(crypto::HashKind::Md5);
  for (int i = 0; i < count; ++i) {
    if (i) h.update(StringView(":").bytes());
    h.update(parts[i].bytes());
  }
  uint8_t digest[16];
  h.finish(digest);
  static constexpr char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 16; ++i) {
    out[2 * i] = kHex[digest[i] >> 4];
    out[2 * i + 1] = kHex[digest[i] & 15];
  }
  out[32] = 0;
  ByteView(digest).fill(0);
}
}  // namespace

Link::Link(INetworkStack& stack, allocators::IAllocator& allocator)
    : stack_(stack), allocator_(allocator), host_(allocator), in_(allocator), http_challenge_(allocator) {}

Link::~Link() {
  if (tcp_socket_) tcp_socket_->abort();
  if (udp_) udp_->close();
}

void Link::fail(const char* why, TunnelError error) {
  if (status_ == Status::Failed) return;
  status_ = Status::Failed;
  failure_ = why;
  failure_error_ = error;
}

bool Link::open(const IpAddress& server, uint16_t port, bool tcp, const ProxySpec& proxy, StringView server_host, uint64_t now_ms) {
  if (tcp_socket_) tcp_socket_->abort();
  if (udp_) udp_->close();
  tcp_socket_ = SharedPointer<ITcpSocket>();
  udp_ = SharedPointer<IUdpSocket>();
  in_.clear();
  server_ = server;
  port_ = port;
  tcp_ = tcp;
  proxy_ = proxy;
  heard_ = false;
  wants_credentials_ = false;
  http_sent_credentials_ = false;
  failure_ = "";
  failure_error_ = TunnelError::None;
  started_ms_ = now_ms;
  host_.clear();
  if (!(server_host.empty() ? append_address(&host_, server) : host_.assign(server_host))) [[unlikely]] return false;
  if (proxy.kind == ProxyKind::Http && !tcp) [[unlikely]] {
    fail("an HTTP proxy carries only TCP: set the connection to TCP", TunnelError::Configuration);
    return false;
  }
  status_ = Status::Connecting;
  const bool via_tcp = tcp || proxy.kind != ProxyKind::None;   // (SOCKS UDP ASSOCIATE keeps a TCP connection to the proxy)
  if (!via_tcp) {
    udp_ = stack_.udp_open_families(0, server.v6 ? IpFamilies::V6 : IpFamilies::V4);
    if (!udp_) [[unlikely]] {
      fail("no UDP socket could be opened", TunnelError::Internal);
      return false;
    }
    phase_ = Phase::Open;
    status_ = Status::Ready;
    return true;
  }
  tcp_socket_ = stack_.tcp_open();
  const IpAddress target = proxy.kind == ProxyKind::None ? server : proxy.address;
  const uint16_t target_port = proxy.kind == ProxyKind::None ? port : proxy.port;
  if (!tcp_socket_ || !tcp_socket_->connect_ip(target, target_port)) [[unlikely]] {
    fail("no TCP connection could be started", TunnelError::Unreachable);
    return false;
  }
  phase_ = Phase::TcpConnecting;
  return true;
}

uint32_t Link::path_payload() const {
  // a 1500-byte path: IPv4 20 + UDP 8, IPv6 40 + UDP 8; a SOCKS relay adds its header (10 or 22 bytes)
  const bool v6 = proxy_.kind == ProxyKind::Socks5 && !tcp_ ? relay_.v6 : server_.v6;
  uint32_t n = v6 ? 1452 : 1472;
  if (proxy_.kind == ProxyKind::Socks5 && !tcp_) n -= server_.v6 ? 22 : 10;
  if (tcp_) n -= 2;   // (the length in front of each packet)
  return n;
}

uint32_t Link::unsent() const { return tcp_socket_ ? tcp_socket_->unsent_or_unacknowledged() : 0; }

void Link::close() {
  if (tcp_socket_) tcp_socket_->close();
  if (udp_) udp_->close();
}

void Link::poll(uint64_t now_ms) {
  if (status_ != Status::Connecting) return;
  advance(now_ms);
  if (status_ == Status::Connecting && now_ms - started_ms_ > kProxyTimeoutMs) {
    fail(proxy_.kind == ProxyKind::None ? "the server did not accept the TCP connection" : "the proxy did not answer", TunnelError::Unreachable);
  }
}

void Link::advance(uint64_t now_ms) {
  (void)now_ms;
  if (tcp_socket_->failed()) [[unlikely]] {
    fail(proxy_.kind == ProxyKind::None ? "the TCP connection to the server failed" : "the TCP connection to the proxy failed", TunnelError::Unreachable);
    return;
  }
  if (phase_ == Phase::TcpConnecting) {
    if (!tcp_socket_->is_connected()) return;
    if (proxy_.kind == ProxyKind::None) {
      phase_ = Phase::Open;
      status_ = Status::Ready;
      return;
    }
    if (proxy_.kind == ProxyKind::Http) {
      if (!send_http_connect()) [[unlikely]] return fail("out of memory", TunnelError::Internal);
      phase_ = Phase::HttpConnect;
    } else {
      // methods: no authentication, and user name / password when there is one
      const uint8_t with[4] = {5, 2, 0, 2}, without[3] = {5, 1, 0};
      const ConstByteView greeting = proxy_.user.empty() ? ConstByteView(without) : ConstByteView(with);
      if (tcp_socket_->send(greeting) != greeting.size()) [[unlikely]] return fail("the proxy connection has no room", TunnelError::Internal);
      phase_ = Phase::SocksGreeting;
    }
  }
  // read what the proxy said
  uint8_t buffer[1024];
  for (uint32_t n; (n = tcp_socket_->receive(ByteView(buffer))) > 0;) {
    if (in_.size() + n > kMaxProxyReply || !in_.append(ConstByteView(buffer, n))) [[unlikely]] return fail("the proxy's answer is too long", TunnelError::Protocol);
    if (phase_ == Phase::Open) break;
  }
  const ConstByteView got = in_.view();
  switch (phase_) {
    case Phase::HttpConnect:
      handle_http_reply();
      return;
    case Phase::SocksGreeting: {
      if (got.size() < 2) return;
      if (got[0] != 5) [[unlikely]] return fail("the proxy is not a SOCKS 5 proxy", TunnelError::Protocol);
      const uint8_t method = got[1];
      in_.clear();
      if (method == 0) {
        if (!send_socks_request()) [[unlikely]] return fail("the proxy connection has no room", TunnelError::Internal);
        phase_ = Phase::SocksRequest;
        return;
      }
      if (method == 2 && !proxy_.user.empty()) {
        // RFC 1929: 1, the user name, the password (each up to 255 bytes)
        if (proxy_.user.size() > 255 || proxy_.password.size() > 255) [[unlikely]] return fail("the proxy user name or password is too long", TunnelError::Configuration);
        uint8_t request[3 + 255 + 255];
        uint32_t at = 0;
        request[at++] = 1;
        request[at++] = static_cast<uint8_t>(proxy_.user.size());
        ByteView(request).subview(at, proxy_.user.size()).copy_from(proxy_.user.bytes());
        at += static_cast<uint32_t>(proxy_.user.size());
        request[at++] = static_cast<uint8_t>(proxy_.password.size());
        ByteView(request).subview(at, proxy_.password.size()).copy_from(proxy_.password.bytes());
        at += static_cast<uint32_t>(proxy_.password.size());
        const bool sent = tcp_socket_->send(ConstByteView(request, at)) == at;
        ByteView(request).fill(0);
        if (!sent) [[unlikely]] return fail("the proxy connection has no room", TunnelError::Internal);
        phase_ = Phase::SocksAuth;
        return;
      }
      if (method == 2) {
        wants_credentials_ = true;
        return fail("the SOCKS proxy wants a user name and password", TunnelError::Authentication);
      }
      return fail("the SOCKS proxy accepts none of the offered authentication methods", TunnelError::Unsupported);
    }
    case Phase::SocksAuth:
      if (got.size() < 2) return;
      if (got[1] != 0) [[unlikely]] return fail("the SOCKS proxy refused the user name or password", TunnelError::Authentication);
      in_.clear();
      if (!send_socks_request()) [[unlikely]] return fail("the proxy connection has no room", TunnelError::Internal);
      phase_ = Phase::SocksRequest;
      return;
    case Phase::SocksRequest: {
      if (got.size() < 4) return;
      if (got[0] != 5) [[unlikely]] return fail("the SOCKS proxy's reply is malformed", TunnelError::Protocol);
      if (got[1] != 0) [[unlikely]] {
        static constexpr const char* kReasons[] = {
            "",
            "the SOCKS proxy failed",
            "the SOCKS proxy's rules do not allow the connection",
            "the SOCKS proxy cannot reach the network",
            "the SOCKS proxy cannot reach the server",
            "the server refused the SOCKS proxy's connection",
            "the SOCKS proxy's connection timed out",
            "the SOCKS proxy does not support the command",
            "the SOCKS proxy does not support the address type",
        };
        return fail(got[1] < 9 ? kReasons[got[1]] : "the SOCKS proxy refused the connection", got[1] == 7 || got[1] == 8 ? TunnelError::Unsupported : TunnelError::Unreachable);
      }
      IpAddress bound;
      uint16_t bound_port = 0;
      uint64_t end = 0;
      if (!parse_socks_address(got, 3, &bound, &bound_port, &end)) return;   // (more to come, or malformed: failed already)
      if (!tcp_) {
        // UDP ASSOCIATE: datagrams go to the relay the proxy named (its own address if it named 0.0.0.0)
        relay_ = bound.is_unspecified() ? proxy_.address : bound;
        relay_port_ = bound_port;
        udp_ = stack_.udp_open_families(0, relay_.v6 ? IpFamilies::V6 : IpFamilies::V4);
        if (!udp_) [[unlikely]] return fail("no UDP socket could be opened", TunnelError::Internal);
        in_.clear();
      } else {
        // what came after the reply is already the server's
        ByteBuffer rest(allocator_);
        if (!rest.append(got.subview(end))) [[unlikely]] return fail("out of memory", TunnelError::Internal);
        in_.clear();
        if (!in_.append(rest.view())) [[unlikely]] return fail("out of memory", TunnelError::Internal);
      }
      phase_ = Phase::Open;
      status_ = Status::Ready;
      return;
    }
    default:
      return;
  }
}

bool Link::send_http_connect() {
  String request(allocator_);
  bool ok = request.append("CONNECT ") && request.append(host_.view()) && request.push_back(':') && request.append_uint(port_) && request.append(" HTTP/1.0\r\nHost: ") &&
            request.append(host_.view()) && request.push_back(':') && request.append_uint(port_) && request.append("\r\nUser-Agent: OpenVPN\r\n");
  if (ok && !proxy_.user.empty() && !http_challenge_.empty()) {
    const StringView challenge = http_challenge_.view();
    if (challenge.size() >= 6 && challenge.substr(0, 6).equals_ignore_case("Digest")) {
      // RFC 2617 Digest with MD5 (qop "auth" when offered)
      const StringView realm = challenge_parameter(challenge, "realm"), nonce = challenge_parameter(challenge, "nonce"),
                       opaque = challenge_parameter(challenge, "opaque"), qop = challenge_parameter(challenge, "qop");
      const bool use_qop = qop.find(StringView("auth")) != StringView::npos;
      String uri(allocator_);
      ok = uri.append(host_.view()) && uri.push_back(':') && uri.append_uint(port_);
      char ha1[33], ha2[33], response[33];
      const StringView a1[] = {proxy_.user, realm, proxy_.password}, a2[] = {"CONNECT", uri.view()};
      md5_hex(a1, 3, ha1);
      md5_hex(a2, 2, ha2);
      static constexpr char kCnonce[] = "0a4f113b";
      if (use_qop) {
        const StringView parts[] = {StringView(ha1, 32), nonce, "00000001", kCnonce, "auth", StringView(ha2, 32)};
        md5_hex(parts, 6, response);
      } else {
        const StringView parts[] = {StringView(ha1, 32), nonce, StringView(ha2, 32)};
        md5_hex(parts, 3, response);
      }
      ok = ok && request.append("Proxy-Authorization: Digest username=\"") && request.append(proxy_.user) && request.append("\", realm=\"") && request.append(realm) &&
           request.append("\", nonce=\"") && request.append(nonce) && request.append("\", uri=\"") && request.append(uri.view()) && request.append("\", response=\"") &&
           request.append(StringView(response, 32)) && request.push_back('"');
      if (use_qop) ok = ok && request.append(", qop=auth, nc=00000001, cnonce=\"") && request.append(kCnonce) && request.push_back('"');
      if (!opaque.empty()) ok = ok && request.append(", opaque=\"") && request.append(opaque) && request.push_back('"');
      ok = ok && request.append("\r\n");
      for (char& c : ha1) c = 0;
    } else {
      // Basic: base64 of "user:password"
      String pair(allocator_), encoded(allocator_);
      ok = ok && pair.append(proxy_.user) && pair.push_back(':') && pair.append(proxy_.password) && append_base64(pair.view().bytes(), &encoded) &&
           request.append("Proxy-Authorization: Basic ") && request.append(encoded.view()) && request.append("\r\n");
      for (uint64_t i = 0; i < pair.size(); ++i) pair.set(i, 0);
    }
    http_sent_credentials_ = true;
  }
  ok = ok && request.append("\r\n");
  const ConstByteView bytes = request.view().bytes();
  ok = ok && tcp_socket_->send(bytes) == bytes.size();
  for (uint64_t i = 0; i < request.size(); ++i) request.set(i, 0);
  return ok;
}

bool Link::handle_http_reply() {
  const StringView text(in_.view());
  const uint64_t end = text.find(StringView("\r\n\r\n"));
  if (end == StringView::npos) return true;
  // "HTTP/1.x 200 ..."
  StringView status_line = text.substr(0, text.find(StringView("\r\n")));
  uint64_t code = 0;
  StringView version, rest, code_text;
  if (!status_line.split_once(' ', &version, &rest) || !version.starts_with("HTTP/")) [[unlikely]] {
    fail("the HTTP proxy's answer is not HTTP", TunnelError::Protocol);
    return false;
  }
  if (!rest.split_once(' ', &code_text, &rest)) code_text = rest;   // (no reason phrase)
  if (!code_text.parse_uint(&code)) [[unlikely]] {
    fail("the HTTP proxy's answer is not HTTP", TunnelError::Protocol);
    return false;
  }
  if (code == 407) {
    // Proxy-Authenticate: take a Digest challenge over a Basic one
    StringView headers = text.substr(0, end), line;
    bool digest = false;
    while (headers.next_token('\n', &line)) {
      StringView name, value;
      if (!line.trimmed().split_once(':', &name, &value) || !name.trimmed().equals_ignore_case("Proxy-Authenticate")) continue;
      value = value.trimmed();
      const bool is_digest = value.size() >= 6 && value.substr(0, 6).equals_ignore_case("Digest");
      const bool is_basic = value.size() >= 5 && value.substr(0, 5).equals_ignore_case("Basic");
      if (is_digest && !digest) {
        digest = true;
        if (!http_challenge_.assign(value)) [[unlikely]] return false;
      } else if (is_basic && !digest) {
        if (!http_challenge_.assign("Basic")) [[unlikely]] return false;
      } else if (!is_digest && !is_basic && http_challenge_.empty()) {
        if (!http_challenge_.assign(value)) [[unlikely]] return false;
      }
    }
    const StringView scheme = http_challenge_.view();
    if (!(scheme.starts_with("Digest") || scheme.starts_with("digest") || scheme.equals_ignore_case("Basic"))) {
      fail("the HTTP proxy wants an authentication method that is not supported (only Basic and Digest are)", TunnelError::Unsupported);
      return false;
    }
    if (http_sent_credentials_) {
      fail("the HTTP proxy refused the user name or password", TunnelError::Authentication);
      return false;
    }
    wants_credentials_ = true;
    fail("the HTTP proxy wants a user name and password", TunnelError::Authentication);
    return false;
  }
  if (code < 200 || code > 299) [[unlikely]] {
    fail("the HTTP proxy refused to connect to the server", TunnelError::Unreachable);
    return false;
  }
  // past the headers: the server's bytes
  ByteBuffer rest_bytes(allocator_);
  if (!rest_bytes.append(in_.view().subview(end + 4))) [[unlikely]] return false;
  in_.clear();
  if (!in_.append(rest_bytes.view())) [[unlikely]] return false;
  phase_ = Phase::Open;
  status_ = Status::Ready;
  return true;
}

bool Link::send_socks_request() {
  // VER 5, CMD (1 CONNECT, 3 UDP ASSOCIATE), RSV, the address
  uint8_t request[4 + 1 + 255 + 2];
  uint32_t at = 0;
  request[at++] = 5;
  request[at++] = tcp_ ? 1 : 3;
  request[at++] = 0;
  const IpAddress target = tcp_ ? server_ : IpAddress(server_.v6 ? IpAddress(kIpv6Any) : IpAddress(kAnyAddress));
  const uint16_t target_port = tcp_ ? port_ : 0;
  if (target.v6) {
    request[at++] = 4;
    for (int i = 0; i < 16; ++i) request[at++] = target.ipv6.bytes[i];
  } else {
    request[at++] = 1;
    for (int i = 0; i < 4; ++i) request[at++] = target.ipv4.octets[i];
  }
  request[at++] = static_cast<uint8_t>(target_port >> 8);
  request[at++] = static_cast<uint8_t>(target_port);
  return tcp_socket_->send(ConstByteView(request, at)) == at;
}

bool Link::parse_socks_address(ConstByteView data, uint64_t at, IpAddress* address, uint16_t* port, uint64_t* end) {
  if (data.size() <= at) return false;
  const uint8_t type = data[at];
  uint64_t length = 0;
  if (type == 1) length = 4;
  else if (type == 4) length = 16;
  else if (type == 3) {
    if (data.size() <= at + 1) return false;
    length = 1 + data[at + 1];
  } else {
    fail("the SOCKS proxy's reply is malformed", TunnelError::Protocol);
    return false;
  }
  if (data.size() < at + 1 + length + 2) return false;
  if (type == 1) {
    Ipv4Address a;
    for (int i = 0; i < 4; ++i) a.octets[i] = data[at + 1 + i];
    *address = IpAddress(a);
  } else if (type == 4) {
    Ipv6Address a;
    for (int i = 0; i < 16; ++i) a.bytes[i] = data[at + 1 + i];
    *address = IpAddress(a);
  } else {
    *address = IpAddress();   // a name: the proxy's own address is used
  }
  *port = static_cast<uint16_t>(data[at + 1 + length] << 8 | data[at + 2 + length]);
  *end = at + 1 + length + 2;
  return true;
}

bool Link::send(ConstByteView packet) {
  if (status_ != Status::Ready || packet.size() > kMaxPacket) [[unlikely]] return false;
  if (!tcp_) {
    if (proxy_.kind != ProxyKind::Socks5) return udp_->send_to_ip(server_, port_, packet);
    // RFC 1928 7: RSV RSV FRAG, the destination, the data
    uint8_t datagram[22 + kMaxPacket];
    uint32_t at = 0;
    datagram[at++] = 0;
    datagram[at++] = 0;
    datagram[at++] = 0;
    if (server_.v6) {
      datagram[at++] = 4;
      for (int i = 0; i < 16; ++i) datagram[at++] = server_.ipv6.bytes[i];
    } else {
      datagram[at++] = 1;
      for (int i = 0; i < 4; ++i) datagram[at++] = server_.ipv4.octets[i];
    }
    datagram[at++] = static_cast<uint8_t>(port_ >> 8);
    datagram[at++] = static_cast<uint8_t>(port_);
    ByteView(datagram).subview(at, packet.size()).copy_from(packet);
    return udp_->send_to_ip(relay_, relay_port_, ConstByteView(datagram, at + packet.size()));
  }
  // TCP: the length, then the packet, both or neither
  if (tcp_socket_->unsent_or_unacknowledged() > 12 * 1024) return false;
  const uint8_t length[2] = {static_cast<uint8_t>(packet.size() >> 8), static_cast<uint8_t>(packet.size())};
  uint8_t frame[2 + kMaxPacket];
  ByteView(frame).first(2).copy_from(ConstByteView(length));
  ByteView(frame).subview(2, packet.size()).copy_from(packet);
  return tcp_socket_->send(ConstByteView(frame, 2 + packet.size())) == 2 + packet.size();
}

bool Link::receive(ByteBuffer* packet) {
  if (status_ != Status::Ready) return false;
  if (!tcp_) {
    uint8_t datagram[22 + kMaxPacket];
    for (;;) {
      IpAddress from;
      uint16_t from_port = 0;
      uint32_t length = 0;
      if (!udp_->receive_from_ip(ByteView(datagram), &from, &from_port, &length)) return false;
      if (length > sizeof datagram) continue;   // (too large for OpenVPN: dropped)
      ConstByteView data(datagram, length);
      if (proxy_.kind == ProxyKind::Socks5) {
        if (from != relay_ || from_port != relay_port_) continue;
        IpAddress source;
        uint16_t source_port = 0;
        uint64_t end = 0;
        if (data.size() < 4 || data[2] != 0) continue;   // (fragments are not used by any relay OpenVPN works with)
        const Status before = status_;
        if (!parse_socks_address(data, 3, &source, &source_port, &end)) {
          status_ = before;   // (a malformed datagram is dropped, not the link)
          continue;
        }
        if (source != server_ || source_port != port_) continue;
        data = data.subview(end);
      } else if (from != server_ || from_port != port_) {
        continue;   // (not the server's: dropped)
      }
      packet->clear();
      if (!packet->append(data)) [[unlikely]] return false;
      heard_ = true;
      return true;
    }
  }
  // TCP: read what has come, then take one whole frame
  uint8_t buffer[2048];
  while (in_.size() < 2 + kMaxPacket + 2048) {
    const uint32_t n = tcp_socket_->receive(ByteView(buffer));
    if (n == 0) break;
    if (!in_.append(ConstByteView(buffer, n))) [[unlikely]] return false;
  }
  const ConstByteView got = in_.view();
  if (got.size() < 2) {
    if (tcp_socket_->peer_closed() || tcp_socket_->failed()) fail("the server closed the TCP connection", TunnelError::Unreachable);
    return false;
  }
  const uint32_t length = static_cast<uint32_t>(got[0]) << 8 | got[1];
  if (length == 0 || length > kMaxPacket) [[unlikely]] {
    fail("the server sent a packet of a size OpenVPN never sends", TunnelError::Protocol);
    return false;
  }
  if (got.size() < 2 + length) {
    if (tcp_socket_->peer_closed() || tcp_socket_->failed()) fail("the server closed the TCP connection", TunnelError::Unreachable);
    return false;
  }
  packet->clear();
  if (!packet->append(got.subview(2, length))) [[unlikely]] return false;
  // the rest moves to the front
  const uint64_t rest = got.size() - 2 - length;
  ByteView all = in_.writable_view();
  for (uint64_t i = 0; i < rest; ++i) all[i] = all[2 + length + i];
  in_.truncate(rest);
  heard_ = true;
  return true;
}

}  // namespace network::vpn::openvpn

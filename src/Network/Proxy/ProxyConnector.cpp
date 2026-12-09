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

#include "Network/Proxy/ProxyConnector.hpp"
#include "Kernel/Thread.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Utility/Move.hpp"

namespace network {

using filesystem::Status;

bool ProxySettings::assign(const ProxySettings& other) {
  if (!host.assign(other.host.view()) || !user.assign(other.user.view()) || !password.assign(other.password.view())) [[unlikely]] {
    kind = ProxyKind::None;
    return false;
  }
  kind = other.kind;
  port = other.port;
  return true;
}

namespace proxy {

namespace {

constexpr uint32_t kMaxHttpHead = 8192;

// A name a proxy can be handed: not empty, at most 255 bytes, no control characters or spaces (they would end a line or a C string early).
bool sound_name(StringView text) {
  if (text.empty() || text.size() > 255) return false;
  for (char c : text)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) return false;
  return true;
}

// A user name or password for a header or a NUL-terminated field: no control characters.
bool sound_secret(StringView text) {
  for (char c : text)
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) return false;
  return true;
}

bool put_text(ByteBuffer* out, StringView text) { return out->append(text.bytes()); }

bool put_base64(ByteBuffer* out, ConstByteView bytes) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  uint64_t i = 0;
  for (; i + 3 <= bytes.size(); i += 3) {
    const uint32_t v = (uint32_t{bytes[i]} << 16) | (uint32_t{bytes[i + 1]} << 8) | bytes[i + 2];
    const uint8_t quad[4] = {static_cast<uint8_t>(kAlphabet[v >> 18]), static_cast<uint8_t>(kAlphabet[(v >> 12) & 63]),
                             static_cast<uint8_t>(kAlphabet[(v >> 6) & 63]), static_cast<uint8_t>(kAlphabet[v & 63])};
    if (!out->append(ConstByteView(quad, 4))) [[unlikely]] return false;
  }
  const uint64_t rest = bytes.size() - i;
  if (rest == 0) return true;
  const uint32_t v = (uint32_t{bytes[i]} << 16) | (rest == 2 ? uint32_t{bytes[i + 1]} << 8 : 0);
  const uint8_t quad[4] = {static_cast<uint8_t>(kAlphabet[v >> 18]), static_cast<uint8_t>(kAlphabet[(v >> 12) & 63]),
                           static_cast<uint8_t>(rest == 2 ? kAlphabet[(v >> 6) & 63] : '='), static_cast<uint8_t>('=')};
  return out->append(ConstByteView(quad, 4));
}

Parse need_more(uint64_t have, uint64_t wanted, uint32_t* need) {
  *need = static_cast<uint32_t>(wanted - have);
  return Parse::NeedMore;
}

}  // namespace

bool socks5_greeting(bool with_login, ByteBuffer* out) {
  const uint8_t plain[] = {5, 1, 0}, login[] = {5, 2, 0, 2};
  return out->append(with_login ? ConstByteView(login, 4) : ConstByteView(plain, 3));
}

Parse parse_socks5_method(ConstByteView reply, uint8_t* method, uint32_t* need) {
  if (reply.size() < 2) return need_more(reply.size(), 2, need);
  if (reply.size() != 2 || reply[0] != 5) [[unlikely]] return Parse::Bad;
  *method = reply[1];
  return Parse::Done;
}

bool socks5_login(StringView user, StringView password, ByteBuffer* out) {
  if (user.empty() || user.size() > 255 || password.size() > 255) [[unlikely]] return false;
  return out->put8(1) && out->put8(static_cast<uint8_t>(user.size())) && put_text(out, user) && out->put8(static_cast<uint8_t>(password.size())) &&
         put_text(out, password);
}

Parse parse_socks5_login(ConstByteView reply, bool* accepted, uint32_t* need) {
  if (reply.size() < 2) return need_more(reply.size(), 2, need);
  if (reply.size() != 2 || reply[0] != 1) [[unlikely]] return Parse::Bad;
  *accepted = reply[1] == 0;
  return Parse::Done;
}

bool socks5_connect(StringView host, uint16_t port, ByteBuffer* out) {
  if (!sound_name(host)) [[unlikely]] return false;
  const uint8_t head[] = {5, 1, 0};
  if (!out->append(ConstByteView(head, 3))) [[unlikely]] return false;
  Ipv4Address v4;
  Ipv6Address v6;
  bool ok;
  if (parse_ipv4(host, &v4)) ok = out->put8(1) && out->append(ConstByteView(v4.octets, 4));
  else if (parse_ipv6(host, &v6)) ok = out->put8(4) && out->append(ConstByteView(v6.bytes, 16));
  else ok = out->put8(3) && out->put8(static_cast<uint8_t>(host.size())) && put_text(out, host);
  return ok && out->put8(static_cast<uint8_t>(port >> 8)) && out->put8(static_cast<uint8_t>(port));
}

Parse parse_socks5_reply(ConstByteView reply, uint8_t* code, uint32_t* need) {
  // VER REP RSV ATYP BND.ADDR BND.PORT; the address is 4 or 16 bytes, or a length byte and that many.
  if (reply.size() < 5) {
    if ((reply.size() >= 1 && reply[0] != 5) || (reply.size() >= 3 && reply[2] != 0)) [[unlikely]] return Parse::Bad;
    return need_more(reply.size(), 5, need);
  }
  if (reply[0] != 5 || reply[2] != 0) [[unlikely]] return Parse::Bad;
  uint64_t total = 0;
  switch (reply[3]) {
    case 1: total = 4 + 4 + 2; break;
    case 4: total = 4 + 16 + 2; break;
    case 3: total = 4 + 1 + uint64_t{reply[4]} + 2; break;
    default: return Parse::Bad;
  }
  if (reply.size() < total) return need_more(reply.size(), total, need);
  if (reply.size() != total) [[unlikely]] return Parse::Bad;
  *code = reply[1];
  return Parse::Done;
}

Status socks5_status(uint8_t code) {
  switch (code) {
    case 0: return Status::Ok;
    case 2: return Status::AccessDenied;   // connection not allowed by ruleset
    case 4: return Status::NotFound;       // host unreachable (what a proxy says for a name that does not resolve)
    case 7:                                // command not supported
    case 8: return Status::Unsupported;    // address type not supported
    default: return Status::Network;       // general failure, network unreachable, connection refused, TTL expired, unassigned codes
  }
}

bool socks4a_connect(StringView host, uint16_t port, StringView user, ByteBuffer* out) {
  if (!sound_name(host) || user.size() > 255 || !sound_secret(user)) [[unlikely]] return false;
  Ipv4Address v4;
  const bool literal = parse_ipv4(host, &v4);
  const uint8_t invalid[4] = {0, 0, 0, 1};
  const uint8_t head[] = {4, 1, static_cast<uint8_t>(port >> 8), static_cast<uint8_t>(port)};
  if (!out->append(ConstByteView(head, 4)) || !out->append(literal ? ConstByteView(v4.octets, 4) : ConstByteView(invalid, 4)) || !put_text(out, user) ||
      !out->put8(0)) [[unlikely]] {
    return false;
  }
  return literal || (put_text(out, host) && out->put8(0));
}

Parse parse_socks4_reply(ConstByteView reply, uint8_t* code, uint32_t* need) {
  if (reply.size() >= 1 && reply[0] != 0) [[unlikely]] return Parse::Bad;
  if (reply.size() < 8) return need_more(reply.size(), 8, need);
  if (reply.size() != 8) [[unlikely]] return Parse::Bad;
  *code = reply[1];
  return Parse::Done;
}

Status socks4_status(uint8_t code) {
  switch (code) {
    case 90: return Status::Ok;
    case 91: return Status::AccessDenied;   // request rejected or failed
    case 92:                                // the proxy could not ask the client's identd
    case 93: return Status::LoginFailed;    // the user id is not the one identd reports
    default: return Status::Network;
  }
}

bool http_connect(StringView host, uint16_t port, StringView user, StringView password, ByteBuffer* out) {
  if (!sound_name(host) || !sound_secret(user) || !sound_secret(password) || user.find(':') != StringView::npos) [[unlikely]] return false;
  Ipv6Address v6;
  const bool bracket = parse_ipv6(host, &v6);
  String target(out->allocator());
  if ((bracket && !target.push_back('[')) || !target.append(host) || (bracket && !target.push_back(']')) || !target.push_back(':') ||
      !target.append_uint(port)) [[unlikely]] {
    return false;
  }
  if (!put_text(out, "CONNECT ") || !put_text(out, target.view()) || !put_text(out, " HTTP/1.1\r\nHost: ") || !put_text(out, target.view()) ||
      !put_text(out, "\r\nProxy-Connection: keep-alive\r\n")) [[unlikely]] {
    return false;
  }
  if (!user.empty()) {
    ByteBuffer pair(out->allocator());
    if (!put_text(&pair, user) || !pair.put8(':') || !put_text(&pair, password) || !put_text(out, "Proxy-Authorization: Basic ") ||
        !put_base64(out, pair.view()) || !put_text(out, "\r\n")) [[unlikely]] {
      return false;
    }
    pair.writable_view().fill(0);
  }
  return put_text(out, "\r\n");
}

Parse parse_http_reply(ConstByteView reply, uint32_t* status, uint32_t* need) {
  // "HTTP/1.x SP ddd ..." checked as far as it has arrived, so that something that is not HTTP is refused at once.
  static constexpr char kStart[] = "HTTP/1.";
  for (uint64_t i = 0; i < 7 && i < reply.size(); ++i)
    if (reply[i] != static_cast<uint8_t>(kStart[i])) [[unlikely]] return Parse::Bad;
  if (reply.size() > 7 && uint32_t(reply[7] - '0') >= 10) [[unlikely]] return Parse::Bad;
  if (reply.size() > 8 && reply[8] != ' ') [[unlikely]] return Parse::Bad;
  for (uint64_t i = 9; i < 12 && i < reply.size(); ++i)
    if (uint32_t(reply[i] - '0') >= 10) [[unlikely]] return Parse::Bad;
  if (reply.size() > 12 && reply[12] != ' ' && reply[12] != '\r' && reply[12] != '\n') [[unlikely]] return Parse::Bad;
  // The head ends with the first empty line (CR LF CR LF; bare LFs are taken too).
  const uint64_t n = reply.size();
  uint64_t end = 0;   // one past the empty line, 0 while there is none
  for (uint64_t i = 12; i + 1 < n && end == 0; ++i) {
    if (reply[i] != '\n') continue;
    if (reply[i + 1] == '\n') end = i + 2;
    else if (reply[i + 1] == '\r' && i + 2 < n && reply[i + 2] == '\n') end = i + 3;
  }
  if (end == 0) {
    if (n >= kMaxHttpHead) [[unlikely]] return Parse::Bad;
    *need = 1;   // (one byte at a time: nothing behind the head may be taken off the socket)
    return Parse::NeedMore;
  }
  if (end != n) [[unlikely]] return Parse::Bad;   // (more than a head)
  *status = uint32_t(reply[9] - '0') * 100 + uint32_t(reply[10] - '0') * 10 + uint32_t(reply[11] - '0');
  return Parse::Done;
}

Status http_status(uint32_t status, bool sent_login) {
  if (status >= 200 && status < 300) return Status::Ok;
  switch (status) {
    case 407: return sent_login ? Status::LoginFailed : Status::LoginRequired;
    case 401:
    case 403: return Status::AccessDenied;
    case 404: return Status::NotFound;
    case 405:
    case 501: return Status::Unsupported;   // (a server that is not a proxy, or one without CONNECT)
    default: return Status::Network;        // 502, 503, 504: the proxy could not reach the server; anything else
  }
}

}  // namespace proxy

namespace {

using proxy::Parse;

struct Wire {
  INetworkStack& stack;
  ITcpSocket& socket;
  uint32_t timeout_ms;

  [[nodiscard]] Status send(ConstByteView data) {
    const uint64_t deadline = stack.now_ms() + timeout_ms;
    while (!data.empty()) {
      if (socket.failed()) [[unlikely]] return Status::Network;
      const uint32_t n = socket.send(data);
      if (n > 0) {
        data = data.subview(n);
        continue;
      }
      if (stack.now_ms() > deadline) [[unlikely]] return Status::Network;
      stack.poll();
      kernel::sleep_us(100);
    }
    return Status::Ok;
  }

  // Appends exactly `count` bytes to `into`.
  [[nodiscard]] Status receive(ByteBuffer* into, uint32_t count) {
    const uint64_t deadline = stack.now_ms() + timeout_ms;
    const uint64_t start = into->size();
    if (!into->put_zeros(count)) [[unlikely]] return Status::OutOfMemory;
    uint32_t done = 0;
    while (done < count) {
      const uint32_t n = socket.receive(into->writable_view().subview(start + done, count - done));
      if (n > 0) {
        done += n;
        continue;
      }
      if (socket.failed() || (socket.peer_closed() && socket.available() == 0) || stack.now_ms() > deadline) [[unlikely]] return Status::Network;
      stack.poll();
      kernel::sleep_us(100);
    }
    return Status::Ok;
  }

  // Reads a reply piece by piece until `parse` has all of it.
  template <typename ParseFunction>
  [[nodiscard]] Status read_reply(ByteBuffer* reply, ParseFunction&& parse) {
    reply->clear();
    for (;;) {
      uint32_t need = 0;
      const Parse p = parse(reply->view(), &need);
      if (p == Parse::Done) return Status::Ok;
      if (p == Parse::Bad || need == 0) [[unlikely]] return Status::Network;
      const Status s = receive(reply, need);
      if (s != Status::Ok) [[unlikely]] return s;
    }
  }
};

Status talk_socks5(Wire& wire, const ProxySettings& settings, StringView host, uint16_t port, allocators::IAllocator& allocator) {
  const bool with_login = !settings.user.empty();
  ByteBuffer out(allocator), in(allocator);
  if (!proxy::socks5_greeting(with_login, &out)) [[unlikely]] return Status::OutOfMemory;
  Status s = wire.send(out.view());
  if (s != Status::Ok) [[unlikely]] return s;
  uint8_t method = 0xFF;
  s = wire.read_reply(&in, [&](ConstByteView v, uint32_t* need) { return proxy::parse_socks5_method(v, &method, need); });
  if (s != Status::Ok) [[unlikely]] return s;
  if (method == 2 && with_login) {
    out.clear();
    if (!proxy::socks5_login(settings.user.view(), settings.password.view(), &out)) [[unlikely]] return Status::InvalidArgument;
    s = wire.send(out.view());
    out.writable_view().fill(0);
    if (s != Status::Ok) [[unlikely]] return s;
    bool accepted = false;
    s = wire.read_reply(&in, [&](ConstByteView v, uint32_t* need) { return proxy::parse_socks5_login(v, &accepted, need); });
    if (s != Status::Ok) [[unlikely]] return s;
    if (!accepted) return Status::LoginFailed;
  } else if (method == 0xFF) {
    return with_login ? Status::Unsupported : Status::LoginRequired;   // (with a login offered: it wants a method that is not here, GSSAPI say)
  } else if (method != 0) {
    return Status::Network;   // a method that was not offered
  }
  out.clear();
  if (!proxy::socks5_connect(host, port, &out)) [[unlikely]] return Status::InvalidArgument;
  s = wire.send(out.view());
  if (s != Status::Ok) [[unlikely]] return s;
  uint8_t code = 1;
  s = wire.read_reply(&in, [&](ConstByteView v, uint32_t* need) { return proxy::parse_socks5_reply(v, &code, need); });
  if (s != Status::Ok) [[unlikely]] return s;
  return proxy::socks5_status(code);
}

Status talk_socks4a(Wire& wire, const ProxySettings& settings, StringView host, uint16_t port, allocators::IAllocator& allocator) {
  ByteBuffer out(allocator), in(allocator);
  if (!proxy::socks4a_connect(host, port, settings.user.view(), &out)) [[unlikely]] return Status::InvalidArgument;
  Status s = wire.send(out.view());
  if (s != Status::Ok) [[unlikely]] return s;
  uint8_t code = 91;
  s = wire.read_reply(&in, [&](ConstByteView v, uint32_t* need) { return proxy::parse_socks4_reply(v, &code, need); });
  if (s != Status::Ok) [[unlikely]] return s;
  return proxy::socks4_status(code);
}

Status talk_http(Wire& wire, const ProxySettings& settings, StringView host, uint16_t port, allocators::IAllocator& allocator) {
  ByteBuffer out(allocator), in(allocator);
  if (!proxy::http_connect(host, port, settings.user.view(), settings.password.view(), &out)) [[unlikely]] return Status::InvalidArgument;
  Status s = wire.send(out.view());
  out.writable_view().fill(0);
  if (s != Status::Ok) [[unlikely]] return s;
  uint32_t status = 0;
  s = wire.read_reply(&in, [&](ConstByteView v, uint32_t* need) { return proxy::parse_http_reply(v, &status, need); });
  if (s != Status::Ok) [[unlikely]] return s;
  return proxy::http_status(status, !settings.user.empty());
}

}  // namespace

Status proxy_connect(IServerNetwork& network, const ProxySettings& settings, StringView host, uint16_t port, uint32_t timeout_ms,
                     SharedPointer<ITcpSocket>* out, INetworkStack** stack) {
  if (settings.kind == ProxyKind::None) return network.connect(host, port, timeout_ms, out, stack);
  // An IPv6 address in square brackets goes to the proxy as the address it is (the requests below put it in their own form).
  if (host.size() > 2 && host[0] == '[' && host[host.size() - 1] == ']') host = host.substr(1, host.size() - 2);
  if (settings.host.empty() || host.empty() || port == 0) [[unlikely]] return Status::InvalidArgument;
  SharedPointer<ITcpSocket> socket;
  INetworkStack* via = nullptr;
  Status s = network.connect(settings.host.view(), settings.effective_port(), timeout_ms, &socket, &via);
  if (s != Status::Ok) [[unlikely]] return s;
  if (!socket || !via) [[unlikely]] return Status::Network;
  Wire wire{*via, *socket, timeout_ms};
  allocators::IAllocator& allocator = settings.host.allocator();
  switch (settings.kind) {
    case ProxyKind::Socks5: s = talk_socks5(wire, settings, host, port, allocator); break;
    case ProxyKind::Socks4a: s = talk_socks4a(wire, settings, host, port, allocator); break;
    case ProxyKind::HttpConnect: s = talk_http(wire, settings, host, port, allocator); break;
    case ProxyKind::None: s = Status::InvalidArgument; break;
  }
  if (s != Status::Ok) {
    socket->abort();
    return s;
  }
  *out = util::move(socket);
  *stack = via;
  return Status::Ok;
}

}  // namespace network

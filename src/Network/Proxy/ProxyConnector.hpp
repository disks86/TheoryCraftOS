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

// Opens a TCP connection to a server, directly or through a proxy: SOCKS5 (RFC 1928, with no authentication or a user name and password,
// RFC 1929), SOCKS4a, or an HTTP proxy's CONNECT method (RFC 9110 9.3.6, with Basic Proxy-Authorization). The server's name goes to the proxy
// as it is (the proxy looks it up); IPv4 and IPv6 literals go as addresses. After a successful call the socket carries the server's bytes only:
// nothing of the server's first data is read here.
#pragma once
#include "FileSystem/FileSystemTypes.hpp"
#include "Network/ServerNetwork.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network {

enum class ProxyKind : uint8_t { None, Socks5, Socks4a, HttpConnect };

struct ProxySettings {
  explicit ProxySettings(allocators::IAllocator& allocator) : host(allocator), user(allocator), password(allocator) {}
  ProxyKind kind = ProxyKind::None;
  String host;              // the proxy's name or address
  uint16_t port = 0;        // 0: the usual one of the kind (1080 for SOCKS, 8080 for HTTP)
  String user, password;    // empty user: no login (SOCKS4a sends the user as its user id and has no password)
  // Takes over every field of `other`. False if memory ran out (then the settings are of kind None).
  [[nodiscard]] bool assign(const ProxySettings& other);
  // The port to connect to.
  uint16_t effective_port() const { return port != 0 ? port : kind == ProxyKind::HttpConnect ? uint16_t{8080} : uint16_t{1080}; }
};

// Opens a TCP connection to host:port: directly (kind None) or through the proxy. `timeout_ms` bounds the connection to the proxy (or the
// server) and then each wait for the proxy's answers. *stack is the network stack the socket belongs to (the one to poll while using it).
//   Ok
//   Network          the proxy (or, directly, the server) cannot be found or reached, the connection broke, the proxy answered nonsense or
//                    says that it cannot reach the server
//   NotFound         the proxy says that the server's name does not resolve or the host is unreachable (SOCKS5 "host unreachable", HTTP 404)
//   LoginRequired    the proxy wants a login and the settings have none
//   LoginFailed      the proxy refused the user name and password (SOCKS5 authentication failure, SOCKS4 user id refused, HTTP 407 when
//                    credentials were sent)
//   AccessDenied     the proxy refuses to connect to this server (SOCKS5 "not allowed by ruleset", SOCKS4 "rejected", HTTP 403)
//   Unsupported      the proxy cannot do what is asked (no authentication method in common, command or address type not supported)
//   InvalidArgument  a name, user name or password the protocol cannot carry (empty, longer than 255 bytes, or with control characters)
[[nodiscard]] filesystem::Status proxy_connect(IServerNetwork& network, const ProxySettings& proxy, StringView host, uint16_t port, uint32_t timeout_ms,
                                               SharedPointer<ITcpSocket>* out, INetworkStack** stack);

// The messages of the proxy protocols, apart from the socket (and for the tests). The parsers never read past what they are given:
// NeedMore says how many bytes, at least, are missing in *need.
namespace proxy {

enum class Parse : uint8_t { Done, NeedMore, Bad };

// SOCKS5. The greeting offers "no authentication" and, with `with_login`, "user name and password".
[[nodiscard]] bool socks5_greeting(bool with_login, ByteBuffer* out);
// The method the server chose (0 none, 2 user name and password, 0xFF none acceptable).
[[nodiscard]] Parse parse_socks5_method(ConstByteView reply, uint8_t* method, uint32_t* need);
// RFC 1929. False if the user name is empty, or it or the password is longer than 255 bytes.
[[nodiscard]] bool socks5_login(StringView user, StringView password, ByteBuffer* out);
[[nodiscard]] Parse parse_socks5_login(ConstByteView reply, bool* accepted, uint32_t* need);
// The CONNECT request: an IPv4 or IPv6 literal as an address, anything else as a domain name. False if the name is empty or longer than 255.
[[nodiscard]] bool socks5_connect(StringView host, uint16_t port, ByteBuffer* out);
// The reply to it, whole (the bound address is read and dropped): *code is its REP field.
[[nodiscard]] Parse parse_socks5_reply(ConstByteView reply, uint8_t* code, uint32_t* need);
filesystem::Status socks5_status(uint8_t code);

// SOCKS4a: an IPv4 literal goes as the address (plain SOCKS4), any other name behind the invalid address 0.0.0.1.
[[nodiscard]] bool socks4a_connect(StringView host, uint16_t port, StringView user, ByteBuffer* out);
[[nodiscard]] Parse parse_socks4_reply(ConstByteView reply, uint8_t* code, uint32_t* need);
filesystem::Status socks4_status(uint8_t code);

// HTTP CONNECT. An IPv6 literal is put in brackets. With a user name the request carries "Proxy-Authorization: Basic".
[[nodiscard]] bool http_connect(StringView host, uint16_t port, StringView user, StringView password, ByteBuffer* out);
// The response's head, up to and with the empty line: *status is the three digit code. Bad for anything that is not an HTTP/1.x status line,
// a head of more than 8 KiB, or bytes behind the head.
[[nodiscard]] Parse parse_http_reply(ConstByteView reply, uint32_t* status, uint32_t* need);
filesystem::Status http_status(uint32_t status, bool sent_login);

}  // namespace proxy

}  // namespace network

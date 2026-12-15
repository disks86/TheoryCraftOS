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

#include "Database/Net/NetworkTransport.hpp"
#include "Database/Net/TdsHandshakeSocket.hpp"
#include "Kernel/Thread.hpp"
#include "Stream/Tcp/TcpStream.hpp"

namespace database {

using network::INetworkStack;
using network::ITcpSocket;
using network::TcpState;

DbStatus NetworkTransport::fail(DbError* error, DbStatus status, const char* text) {
  if (error) error->set(status, text);
  return status;
}

// Why the server's certificate was refused, for the person who has to decide what to do about it.
static const char* certificate_problem(crypto::CertStatus status) {
  switch (status) {
    case crypto::CertStatus::UntrustedRoot: case crypto::CertStatus::NoCertificates: case crypto::CertStatus::BadSignature:
      return "the server's certificate is not signed by anyone this system trusts";
    case crypto::CertStatus::HostnameMismatch: return "the server's certificate is for another host";
    case crypto::CertStatus::Expired: return "the server's certificate has expired";
    case crypto::CertStatus::NotYetValid: return "the server's certificate is not valid yet (is the clock right?)";
    case crypto::CertStatus::WeakKey: return "the key in the server's certificate is too short to be safe";
    default: return "the server's certificate is not valid";
  }
}

DbStatus NetworkTransport::open(const Endpoint& endpoint, const TlsProbe* probe, UniquePointer<stream::IStream>* stream, bool* encrypted, DbError* error) {
  *encrypted = false;
  SharedPointer<ITcpSocket> socket;
  INetworkStack* stack = nullptr;
  if (network_.connect(endpoint.host, endpoint.port, endpoint.timeout_ms, &socket, &stack) != filesystem::Status::Ok || !socket || !stack) [[unlikely]]
    return fail(error, DbStatus::ConnectFailed, "the server could not be found or reached");
  const uint64_t deadline = stack->now_ms() + endpoint.timeout_ms;

  SharedPointer<ITcpSocket> line = socket;   // what the stream will use: the socket itself, or TLS on top of it
  const bool required = tls_required(endpoint.tls);
  const bool try_tls = probe && endpoint.tls != TlsMode::Disable && (has_tls_ || required);
  if (try_tls) {
    if (!has_tls_) [[unlikely]] {
      socket->abort();
      return fail(error, DbStatus::TlsFailed, "TLS is required and this system has no TLS configuration");
    }
    // Ask in the clear, and read the one byte that answers.
    ConstByteView pending = probe->request;
    while (!pending.empty()) {
      const uint32_t sent = socket->send(pending);
      pending = pending.subview(sent);
      if (!pending.empty()) {
        if (socket->failed() || stack->now_ms() >= deadline) [[unlikely]] return fail(error, DbStatus::ConnectionLost, "the connection broke while asking for TLS");
        stack->poll();
        kernel::sleep_us(200);
      }
    }
    uint8_t answer = 0;
    for (;;) {
      if (socket->receive(ByteView(&answer, 1)) == 1) break;
      if (socket->failed() || socket->peer_closed()) [[unlikely]] return fail(error, DbStatus::ConnectionLost, "the server closed the connection");
      if (stack->now_ms() >= deadline) return fail(error, DbStatus::Timeout, "the server did not answer in time");
      stack->poll();
      kernel::sleep_us(200);
    }
    if (answer == probe->accept) {
      const DbStatus status = handshake(endpoint, TlsFraming::None, *stack, socket, &line, error);
      if (status != DbStatus::Ok) [[unlikely]] return status;
      *encrypted = true;
    } else if (required) [[unlikely]] {
      socket->abort();
      return fail(error, DbStatus::TlsFailed, "the server does not do TLS and it is required");
    }
  }
  *stream = UniquePointer<stream::IStream>::make_as<stream::TcpStream>(allocator_, *stack, line);
  if (!*stream) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  return DbStatus::Ok;
}

DbStatus NetworkTransport::handshake(const Endpoint& endpoint, TlsFraming framing, INetworkStack& stack, const SharedPointer<ITcpSocket>& socket, SharedPointer<ITcpSocket>* line,
                                     DbError* error) {
  network::TlsConfig config = tls_;
  String name(allocator_);
  if (!name.assign(endpoint.host)) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  // A certificate names an address in another way than a host, and an address is not a name to ask for (RFC 6066 3).
  network::Ipv4Address ipv4;
  network::Ipv6Address ipv6;
  config.server_name = nullptr;
  if (network::parse_ipv4(endpoint.host, &ipv4)) {
    config.server_ipv4 = ipv4.value();
  } else if (network::parse_ipv6_host(endpoint.host, &ipv6)) {
    config.has_server_ipv6 = true;
    config.server_ipv6 = ipv6;
  } else {
    config.server_name = name.c_str();
  }
  config.handshake_timeout_ms = endpoint.timeout_ms;
  config.alpn = endpoint.alpn;
  if (!tls_verified(endpoint.tls)) {   // the user asked for encryption whoever the server is (see TlsMode)
    config.verify_certificates = false;
    config.skip_hostname_check = true;
  }
  SharedPointer<TdsHandshakeSocket> framed;
  SharedPointer<ITcpSocket> below = socket;
  if (framing == TlsFraming::TdsPrelogin) {
    config.allow_tls13 = false;   // (TDS 7 has no place for what TLS 1.3 sends after the handshake)
    framed = SharedPointer<TdsHandshakeSocket>::make(allocator_, allocator_, socket);
    if (!framed) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
    below = framed;
  }
  SharedPointer<network::TlsSocket> secure = SharedPointer<network::TlsSocket>::make(allocator_, stack, allocator_, config, below);
  if (!secure) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  const uint64_t deadline = stack.now_ms() + endpoint.timeout_ms;
  while (!secure->is_connected() || (framed && !framed->pump())) {
    if (secure->failed() || secure->state() == TcpState::Closed) [[unlikely]] {
      if (secure->error() == network::TlsError::Certificate) return fail(error, DbStatus::TlsFailed, certificate_problem(secure->certificate_status()));
      return fail(error, DbStatus::TlsFailed, "the TLS handshake with the server failed");
    }
    if (stack.now_ms() >= deadline) [[unlikely]] return fail(error, DbStatus::TlsFailed, "the TLS handshake with the server took too long");
    stack.poll();
    kernel::sleep_us(200);
  }
  if (framed) framed->finish_handshake();
  if (endpoint.tls_unique) {
    endpoint.tls_unique->clear();
    if (!endpoint.tls_unique->append(secure->tls_unique())) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  }
  *line = util::move(secure);
  return DbStatus::Ok;
}

DbStatus NetworkTransport::start_tls(const Endpoint& endpoint, TlsFraming framing, UniquePointer<stream::IStream>* stream, DbError* error) {
  if (!*stream) [[unlikely]] return fail(error, DbStatus::InvalidArgument, "there is no connection to encrypt");
  if (!has_tls_) [[unlikely]] {
    (*stream)->close();
    return fail(error, DbStatus::TlsFailed, "this system has no TLS configuration");
  }
  // Every stream this transport gives out is a TcpStream (see open()), and the interface says that only those may be handed in here.
  stream::TcpStream& plain = static_cast<stream::TcpStream&>(**stream);
  INetworkStack& stack = plain.stack();
  SharedPointer<ITcpSocket> socket = plain.release_socket();
  if (!socket) [[unlikely]] return fail(error, DbStatus::Closed, "the connection is closed");
  return secure(endpoint, framing, stack, socket, stream, error);
}

DbStatus NetworkTransport::restart_tls(const Endpoint& endpoint, UniquePointer<stream::IStream>* stream, DbError* error) {
  if (!*stream) [[unlikely]] return fail(error, DbStatus::InvalidArgument, "there is no connection to encrypt");
  // As in start_tls(). What is below a stream with TLS is always a TlsSocket (see handshake()).
  stream::TcpStream& old = static_cast<stream::TcpStream&>(**stream);
  INetworkStack& stack = old.stack();
  const SharedPointer<ITcpSocket> line = old.release_socket();
  if (!line) [[unlikely]] return fail(error, DbStatus::Closed, "the connection is closed");
  const SharedPointer<ITcpSocket> socket = static_cast<network::TlsSocket&>(*line).release_inner();
  if (!socket) [[unlikely]] {
    line->abort();
    return fail(error, DbStatus::Protocol, "the server wants TLS to start anew in the middle of something");
  }
  return secure(endpoint, TlsFraming::None, stack, socket, stream, error);
}

DbStatus NetworkTransport::secure(const Endpoint& endpoint, TlsFraming framing, INetworkStack& stack, const SharedPointer<ITcpSocket>& socket, UniquePointer<stream::IStream>* stream, DbError* error) {
  SharedPointer<ITcpSocket> line;
  const DbStatus status = handshake(endpoint, framing, stack, socket, &line, error);
  if (status != DbStatus::Ok) [[unlikely]] {
    socket->abort();
    return status;
  }
  UniquePointer<stream::IStream> encrypted = UniquePointer<stream::IStream>::make_as<stream::TcpStream>(allocator_, stack, line);
  if (!encrypted) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  *stream = util::move(encrypted);
  return DbStatus::Ok;
}

DbStatus NetworkTransport::datagram(StringView host, uint16_t port, ConstByteView request, uint32_t timeout_ms, ByteBuffer* reply) {
  switch (network_.udp_exchange(host, port, request, timeout_ms, reply)) {
    case filesystem::Status::Ok: return DbStatus::Ok;
    case filesystem::Status::InvalidArgument: return DbStatus::InvalidArgument;
    case filesystem::Status::OutOfMemory: return DbStatus::OutOfMemory;
    case filesystem::Status::Unsupported: return DbStatus::NotSupported;
    default: return DbStatus::Timeout;   // (not found, not reached and no answer are the same to it)
  }
}

}  // namespace database

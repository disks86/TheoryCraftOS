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

#pragma once
#include "Database/DatabaseTypes.hpp"
#include "Stream/IStream.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace database {

// How the bytes of a TLS handshake travel when a protocol does not simply put TLS records on the line.
enum class TlsFraming : uint8_t {
  None,          // TLS records, from the first byte (MySQL after its SSLRequest, and anything that starts with TLS)
  TdsPrelogin,   // SQL Server: each flight of the handshake in TDS packets of type 0x12; plain TLS records once the handshake is done
};

// Where to connect.
struct Endpoint {
  StringView host;
  uint16_t port = 0;
  uint32_t timeout_ms = 10000;   // for connecting and for the TLS handshake
  TlsMode tls = TlsMode::Prefer;
  const char* alpn = nullptr;    // the application protocol to name in the TLS handshake ("tds/8.0"), for servers that want one
  ByteBuffer* tls_unique = nullptr;   // gets the connection's "tls-unique" channel binding (RFC 5929) from start_tls(); stays empty when there is none (TLS 1.3)
};

// How a protocol asks for TLS before anything else is said: the bytes it sends in the clear, and the one byte of the answer that means "yes,
// start TLS now" (PostgreSQL: the SSLRequest and 'S'). Any other answer byte means no TLS on this connection.
struct TlsProbe {
  ConstByteView request;
  uint8_t accept = 0;
};

// How a driver gets a byte stream to the server, so that it need not know about the network stack (and so that tests can supply a stream of
// their own). The stream is blocking and has read and write timeouts (IStream::set_read_timeout).
class IDatabaseTransport {
 public:
  // Opens the stream. With `endpoint.tls` other than Disable and a `probe`, the probe is sent first and, when the server accepts, TLS is
  // started on the same connection: `*encrypted` says whether it was. Require with a server that says no is TlsFailed. `error` (may be
  // nullptr) gets the details of a failure.
  virtual DbStatus open(const Endpoint& endpoint, const TlsProbe* probe, UniquePointer<stream::IStream>* stream, bool* encrypted, DbError* error) = 0;
  // Starts TLS now on a stream that open() gave without it, for protocols that talk before they encrypt. On success `*stream` is the encrypted stream
  // (the one it was is part of it); on a failure it is closed. `endpoint` is the one the stream was opened with: its host is checked against the
  // certificate unless its TlsMode says any certificate will do (Prefer, RequireUnverified).
  virtual DbStatus start_tls(const Endpoint& endpoint, TlsFraming framing, UniquePointer<stream::IStream>* stream, DbError* error) {
    (void)endpoint;
    (void)framing;
    (void)stream;
    if (error) error->set(DbStatus::TlsFailed, "this system has no TLS configuration");
    return DbStatus::TlsFailed;
  }
  // Starts TLS once more, from the beginning, on a stream that has it already: the old session ends without a word, and the new one is made on the same
  // connection (an Oracle listener that hands the connection to another process wants that). Otherwise like start_tls().
  virtual DbStatus restart_tls(const Endpoint& endpoint, UniquePointer<stream::IStream>* stream, DbError* error) {
    return start_tls(endpoint, TlsFraming::None, stream, error);   // (which fails, or is of a transport for tests)
  }
  // Sends one UDP datagram to `host` and appends the one that comes back within `timeout_ms` to `reply` (SQL Server's directory of instances). A
  // datagram can be lost: ask again after a Timeout. NotSupported where there is no such thing.
  virtual DbStatus datagram(StringView host, uint16_t port, ConstByteView request, uint32_t timeout_ms, ByteBuffer* reply) {
    (void)host;
    (void)port;
    (void)request;
    (void)timeout_ms;
    (void)reply;
    return DbStatus::NotSupported;
  }
  // Can start_tls() work at all? (With TlsMode::Prefer a driver stays with a plain connection when it cannot.)
  virtual bool can_encrypt() const { return false; }

 protected:
  constexpr IDatabaseTransport() = default;
  ~IDatabaseTransport() = default;
};

}  // namespace database

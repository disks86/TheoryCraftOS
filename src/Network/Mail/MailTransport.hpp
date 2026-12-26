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

// Mail transport for the Email application: outgoing messages go through SMTP (RFC 5321), incoming messages are read from an IMAP mailbox
// (RFC 3501) with UID FETCH, a POP3 mailbox (RFC 1939) with UIDL and RETR, or an Exchange mailbox through EWS (SOAP over HTTP/HTTPS). An
// Exchange account sends through EWS too. SMTP, IMAP and POP3 connections are plain TCP, TLS from the first byte, or upgraded with STARTTLS.
// The server certificate is checked against the trusted roots when the environment has them, otherwise against HostTrust (the certificate seen
// first). IMAP and POP3 message bodies are MIME text/plain, with base64, quoted-printable, RFC 2047 header words and multipart text parts
// understood on receive.
#pragma once
#include "Crypto/Random.hpp"
#include "Crypto/X509.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Network/HostTrust.hpp"
#include "Network/Mail/MailTypes.hpp"
#include "Network/ServerNetwork.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace network {
namespace mail {

struct MailEnvironment {
  crypto::IRandom* random = nullptr;            // required for TLS
  const crypto::TrustStore* roots = nullptr;    // trusted certificate authorities; when null HostTrust remembers the certificate
  HostTrust* trust = nullptr;                   // used when `roots` is null
  uint64_t (*unix_seconds)(void* context) = nullptr;
  void* clock_context = nullptr;
};

class IMailTransport {
 public:
  ~IMailTransport() = default;   // (not virtual: the kernel has no operator delete; UniquePointer destroys the concrete type)
  // Sends one message through SMTP, or through Exchange EWS for an Exchange account. True only when the server accepted the whole message (the
  // reply to DATA was 2xx, or EWS reported success). `error` says why when it returns false.
  virtual bool send(const MailAccount& account, const OutgoingMail& message, String* error) = 0;
  // The same, stopping as soon as `cancelled` returns true (or the connection wait ends). A transport that cannot stop early finishes the 3-argument call.
  virtual bool send(const MailAccount& account, const OutgoingMail& message, String* error, MailCancelCheck cancelled, void* cancel_context) {
    (void)cancelled;
    (void)cancel_context;
    return send(account, message, error);
  }
  // Reads the messages of INBOX through IMAP, POP3 or Exchange EWS (per account.incoming_protocol). `out` is cleared first; true only when the
  // server answered every command and the whole mailbox was fetched.
  virtual bool receive(const MailAccount& account, List<IncomingMail>* out, String* error) = 0;
  virtual bool receive(const MailAccount& account, List<IncomingMail>* out, String* error, MailCancelCheck cancelled, void* cancel_context) {
    (void)cancelled;
    (void)cancel_context;
    return receive(account, out, error);
  }
};

class MailTransport final : public IMailTransport {
 public:
  MailTransport(IServerNetwork& network, allocators::IAllocator& allocator, const MailEnvironment& environment);
  bool send(const MailAccount& account, const OutgoingMail& message, String* error) override;
  bool send(const MailAccount& account, const OutgoingMail& message, String* error, MailCancelCheck cancelled, void* cancel_context) override;
  bool receive(const MailAccount& account, List<IncomingMail>* out, String* error) override;
  bool receive(const MailAccount& account, List<IncomingMail>* out, String* error, MailCancelCheck cancelled, void* cancel_context) override;

 private:
  IServerNetwork& network_;
  allocators::IAllocator& allocator_;
  MailEnvironment environment_;
};

}  // namespace mail
}  // namespace network

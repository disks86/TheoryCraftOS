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

// The mail account and message values shared by the Email application and the SMTP/IMAP transport.
#pragma once
#include "Utility/String.hpp"

namespace network {
namespace mail {

enum class MailSecurity : uint8_t { Plain, StartTls, ImplicitTls };

// Returns true when the work must stop (the user chose Cancel or the window is closing).
using MailCancelCheck = bool (*)(void* context);

// "Plain", "STARTTLS" or "TLS", for the account settings list.
const char* mail_security_name(MailSecurity security);

struct MailAccount {
  explicit MailAccount(allocators::IAllocator& allocator)
      : address(allocator), user(allocator), password(allocator), smtp_host(allocator), imap_host(allocator) {}
  String address, user, password, smtp_host, imap_host;
  uint16_t smtp_port = 587, imap_port = 993;
  MailSecurity smtp_security = MailSecurity::StartTls, imap_security = MailSecurity::ImplicitTls;

  bool has_smtp() const { return !smtp_host.empty() && smtp_port != 0; }
  bool has_imap() const { return !imap_host.empty() && imap_port != 0; }
  bool copy_from(const MailAccount& other) {
    smtp_port = other.smtp_port;
    imap_port = other.imap_port;
    smtp_security = other.smtp_security;
    imap_security = other.imap_security;
    return address.assign(other.address.view()) && user.assign(other.user.view()) && password.assign(other.password.view()) &&
           smtp_host.assign(other.smtp_host.view()) && imap_host.assign(other.imap_host.view());
  }
};

struct OutgoingMail {
  explicit OutgoingMail(allocators::IAllocator& allocator) : from(allocator), to(allocator), cc(allocator), subject(allocator), body(allocator) {}
  String from, to, cc, subject, body;   // `to` and `cc` are comma-separated addresses
};

struct IncomingMail {
  explicit IncomingMail(allocators::IAllocator& allocator)
      : from(allocator), to(allocator), cc(allocator), subject(allocator), body(allocator), remote_id(allocator), message_id(allocator) {}
  String from, to, cc, subject, body;
  String remote_id;     // the server's UID (decimal) for the message in INBOX
  String message_id;    // the Message-ID header, when there is one
  bool read = false;    // the IMAP \Seen flag
};

}  // namespace mail
}  // namespace network

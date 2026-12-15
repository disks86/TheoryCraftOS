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

// A login to SQL Server with an account of Windows (MS-TDS calls it integrated or SSPI): the tokens that go into LOGIN7 and the SSPI messages after it. A
// user of a domain gets a Kerberos ticket for the server (the service MSSQLSvc/host:port) from the domain's KDC with the password, which then never goes
// to the server, and offers it through SPNEGO as Windows does, with the server's proof that it is the right one checked. Where there is no ticket to be had (no KDC
// answers, the KDC does not know the server's name, the server is given by its address, the account is one of the server's own machine) it is NTLMv2.
// Both are tied to the service, and with TLS before version 1.3 to the connection (what SQL Server calls Extended Protection).
#pragma once
#include "Crypto/Random.hpp"
#include "Database/DatabaseTypes.hpp"
#include "Network/Kerberos/Gss.hpp"
#include "Network/Smb/Ntlm.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::sqlserver {

// What the system has for such logins. Without a random source there are none; without a way to KDCs they are all NTLM.
struct WindowsServices {
  crypto::IRandom* random = nullptr;
  network::kerberos::IKdcTransport* kdc = nullptr;
  uint64_t (*filetime)(void* context) = nullptr;   // the time as a Windows FILETIME (100 ns since 1601), 0 if it is not known
  void* context = nullptr;
};

// One login on one connection.
class WindowsSignIn {
 public:
  WindowsSignIn(allocators::IAllocator& allocator, const WindowsServices& services)
      : allocator_(allocator), services_(services), tickets_(allocator), ntlm_(allocator), gss_(allocator, *services.random), user_(allocator), domain_(allocator), password_(allocator), service_(allocator),
        mechanisms_(allocator) {}
  ~WindowsSignIn() { password_.wipe(); }
  WindowsSignIn(const WindowsSignIn&) = delete;
  WindowsSignIn& operator=(const WindowsSignIn&) = delete;

  // The first token, for LOGIN7. `user` is DOMAIN\user, user@domain.example or (an account of the server's machine, or of the domain its name is in) just
  // user; `tls_unique` the channel binding of the connection, or empty. May ask a KDC and wait for it. On a failure `error` says why.
  [[nodiscard]] DbStatus start(StringView user, StringView password, StringView host, uint16_t port, ConstByteView tls_unique, ByteBuffer* token, DbError* error);
  // A token of the server; the answer goes to `token`, which stays empty when there is nothing more to say.
  [[nodiscard]] DbStatus receive(ConstByteView from_server, ByteBuffer* token, DbError* error);

  // The ticket was taken, else NTLM was used.
  bool kerberos() const { return step_ == Step::KerberosDone; }
  StringView service() const { return service_.view(); }

 private:
  enum class Step : uint8_t { Idle, NtlmChallenge, SpnegoAnswer, SpnegoNtlmChallenge, SpnegoNtlmEnd, NtlmDone, KerberosDone };

  static uint64_t unix_now(void* self);
  // False when it is to be NTLM, with `*status` Ok, or when the login cannot work, with `*status` saying how.
  bool start_kerberos(StringView host, uint16_t port, ByteBuffer* token, DbStatus* status, DbError* error);
  [[nodiscard]] bool set_service(StringView host, uint16_t port);
  DbStatus start_ntlm(ByteBuffer* token, DbError* error);
  DbStatus answer_challenge(ConstByteView challenge, ByteBuffer* token, DbError* error);
  network::NtlmCredentials credentials() const;

  allocators::IAllocator& allocator_;
  WindowsServices services_;
  network::kerberos::TicketCache tickets_;
  network::NtlmClient ntlm_;
  network::kerberos::GssKerberosInitiator gss_;
  String user_, domain_, password_, service_;
  ByteBuffer mechanisms_;       // the list offered through SPNEGO, which its MICs cover
  uint8_t binding_[16] = {};
  bool bound_ = false;
  Step step_ = Step::Idle;
};

}  // namespace database::sqlserver

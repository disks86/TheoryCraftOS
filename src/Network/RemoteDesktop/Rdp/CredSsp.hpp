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

// CredSSP (MS-CSSP), the client side: how an RDP client with Network Level Authentication proves who it is over the TLS connection before
// the server starts a session for it, and hands the server the user's password. The messages are TSRequest structures (DER, MS-CSSP 2.2.1)
// carrying NTLM tokens (MS-NLMP; NTLMv2 with key exchange, signing and sealing: what Windows servers require of CredSSP), then the
// binding to the TLS server's public key (pubKeyAuth: for versions 5 and later the SHA-256 hash with the client nonce, MS-CSSP 3.1.5.1.1;
// for 2 to 4 the key itself, the server answering with its first byte plus one) and finally the TSCredentials with the password
// (TSPasswordCreds, encrypted with the NTLM session's sealing key).
//
// With Kerberos (set_kerberos(): a way to the KDCs, the ticket cache and the server's name as typed) the client first gets a ticket for
// TERMSRV/<host> and offers it through SPNEGO (RFC 4178), as Windows does: a NegTokenInit offering MS Kerberos, Kerberos and NTLM with the
// AP-REQ as the optimistic token, the AP-REP checked (mutual authentication), mechListMIC exchanged where RFC 4178 asks for it, and the
// binding and the credentials wrapped with the GSS-API Kerberos mechanism (RFC 4121 Wrap tokens). A server that picks NTLM from the list is
// followed into NTLM inside SPNEGO (with mechListMIC). Without a ticket (no KDC answers, the realm is unknown, the KDC does not know the
// server's name, the host is an address) the client uses NTLM as before (bare NTLMSSP tokens, which Windows' Negotiate package takes). A
// password the KDC refuses ends start() with LogonFailed, as the server's refusal would.
//
//   CredSspClient c(...);
//   c.set_kerberos(...);                                                   optional
//   c.start(credentials, workstation, server_public_key, &out);              send out
//   loop: read one TSRequest from the server (tsrequest_size() says how long it is), receive(it, &out); send out if not empty;
//         until the result is Done (signed in) or Failed (error(), status()).
#pragma once
#include "Crypto/Random.hpp"
#include "Network/Kerberos/KerberosClient.hpp"
#include "Network/Smb/Ntlm.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

enum class CredSspResult : uint8_t { Continue, Done, Failed };

enum class CredSspError : uint8_t {
  None,
  Malformed,        // the server's TSRequest is not valid DER of the right shape
  Ntlm,             // the server's NTLM challenge is not valid
  LogonFailed,      // the server's errorCode says the user name or password was refused (status())
  ServerError,      // the server's errorCode is something else (status())
  BadServerKey,     // the server's pubKeyAuth does not match its TLS key: someone is in between
  OutOfMemory,
  Kerberos,         // the Kerberos or SPNEGO exchange with the server failed (the server rejected the ticket, its AP-REP is not valid)
};

// Which sign-in CredSSP used.
enum class CredSspMechanism : uint8_t { None, Ntlm, SpnegoKerberos, SpnegoNtlm };

class CredSspClient {
 public:
  static constexpr uint32_t kVersion = 6;
  // `filetime` gives the time as a Windows FILETIME for NTLM (null: 0, the server's time is used when it sends one).
  CredSspClient(allocators::IAllocator& allocator, crypto::IRandom& random, uint64_t (*filetime)(void* context), void* context);
  ~CredSspClient();
  CredSspClient(const CredSspClient&) = delete;
  CredSspClient& operator=(const CredSspClient&) = delete;

  // Sign in with Kerberos where a ticket can be had: `transport` reaches the KDCs, `cache` keeps the tickets between connections, `host` is
  // the server's name as typed (the ticket is for TERMSRV/<host>), `unix_now` the time. Everything must outlive the client. Before start().
  void set_kerberos(kerberos::IKdcTransport* transport, kerberos::TicketCache* cache, StringView host, uint64_t (*unix_now)(void* context), void* context);

  // The first TSRequest (version 6 with the NTLM NEGOTIATE_MESSAGE, or SPNEGO with the Kerberos AP-REQ) appended to `out`. False if memory
  // ran out, or the KDC refused the user (error() LogonFailed or ServerError, status() the NTSTATUS that matches). `server_public_key` is the subjectPublicKey of the TLS
  // server's certificate (the BIT STRING's contents: for RSA the RSAPublicKey DER); the credentials and the key are copied.
  [[nodiscard]] bool start(const NtlmCredentials& credentials, StringView workstation, ConstByteView server_public_key, ByteBuffer* out);
  // One whole TSRequest from the server. What to send back (if anything) is appended to `out`.
  CredSspResult receive(ConstByteView ts_request, ByteBuffer* out);

  CredSspError error() const { return error_; }
  // The NTSTATUS of the server's errorCode (0 if it sent none): 0xC000006D STATUS_LOGON_FAILURE, 0xC0000234 STATUS_ACCOUNT_LOCKED_OUT, ...
  uint32_t status() const { return status_; }
  // The protocol version both ends use (the lower of the two), once the server has answered.
  uint32_t version() const { return version_; }
  CredSspMechanism mechanism() const { return mechanism_; }
  // Why Kerberos was not used (Ok if it was, or was never tried) and the KDC's error code then.
  kerberos::KrbStatus kerberos_status() const { return kerberos_status_; }
  int32_t kerberos_error() const { return kerberos_error_; }

  // How long the TSRequest that starts `prefix` is (its whole DER encoding), once enough of it is there: 0 while the length is not known yet,
  // ~0 if it is not a DER SEQUENCE (or is longer than kMaxTsRequest).
  static constexpr uint64_t kMaxTsRequest = 65536;
  static uint64_t tsrequest_size(ConstByteView prefix);
  // The subjectPublicKey (BIT STRING contents, without the unused-bits byte) of a DER certificate; empty if it cannot be found.
  static ConstByteView subject_public_key(ConstByteView certificate);

 private:
  struct State;
  CredSspResult failed(CredSspError error);
  // Gets the ticket and makes the SPNEGO NegTokenInit; false with *fall_back when NTLM is to be used instead.
  bool start_kerberos(StringView user, StringView domain, StringView password, ByteBuffer* token, bool* fall_back);
  CredSspResult spnego_response(ConstByteView nego_token, ByteBuffer* out);
  CredSspResult send_binding(ConstByteView nego_token, ByteBuffer* out);

  allocators::IAllocator& allocator_;
  crypto::IRandom& random_;
  uint64_t (*filetime_)(void*);
  void* context_;
  UniquePointer<State> state_;
  CredSspError error_ = CredSspError::None;
  uint32_t status_ = 0, version_ = kVersion;
  CredSspMechanism mechanism_ = CredSspMechanism::None;
  kerberos::IKdcTransport* kdc_ = nullptr;
  kerberos::TicketCache* tickets_ = nullptr;
  StringView kerberos_host_;
  uint64_t (*unix_now_)(void*) = nullptr;
  void* unix_context_ = nullptr;
  kerberos::KrbStatus kerberos_status_ = kerberos::KrbStatus::Ok;
  int32_t kerberos_error_ = 0;
};

}  // namespace network::remote::rdp

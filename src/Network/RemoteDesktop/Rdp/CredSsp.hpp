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
//   CredSspClient c(...);
//   c.start(credentials, workstation, server_public_key, &out);              send out
//   loop: read one TSRequest from the server (tsrequest_size() says how long it is), receive(it, &out); send out if not empty;
//         until the result is Done (signed in) or Failed (error(), status()).
#pragma once
#include "Crypto/Random.hpp"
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
};

class CredSspClient {
 public:
  static constexpr uint32_t kVersion = 6;
  // `filetime` gives the time as a Windows FILETIME for NTLM (null: 0, the server's time is used when it sends one).
  CredSspClient(allocators::IAllocator& allocator, crypto::IRandom& random, uint64_t (*filetime)(void* context), void* context);
  ~CredSspClient();
  CredSspClient(const CredSspClient&) = delete;
  CredSspClient& operator=(const CredSspClient&) = delete;

  // The first TSRequest (version 6 with the NTLM NEGOTIATE_MESSAGE) appended to `out`. `server_public_key` is the subjectPublicKey of the TLS
  // server's certificate (the BIT STRING's contents: for RSA the RSAPublicKey DER); the credentials and the key are copied.
  [[nodiscard]] bool start(const NtlmCredentials& credentials, StringView workstation, ConstByteView server_public_key, ByteBuffer* out);
  // One whole TSRequest from the server. What to send back (if anything) is appended to `out`.
  CredSspResult receive(ConstByteView ts_request, ByteBuffer* out);

  CredSspError error() const { return error_; }
  // The NTSTATUS of the server's errorCode (0 if it sent none): 0xC000006D STATUS_LOGON_FAILURE, 0xC0000234 STATUS_ACCOUNT_LOCKED_OUT, ...
  uint32_t status() const { return status_; }
  // The protocol version both ends use (the lower of the two), once the server has answered.
  uint32_t version() const { return version_; }

  // How long the TSRequest that starts `prefix` is (its whole DER encoding), once enough of it is there: 0 while the length is not known yet,
  // ~0 if it is not a DER SEQUENCE (or is longer than kMaxTsRequest).
  static constexpr uint64_t kMaxTsRequest = 65536;
  static uint64_t tsrequest_size(ConstByteView prefix);
  // The subjectPublicKey (BIT STRING contents, without the unused-bits byte) of a DER certificate; empty if it cannot be found.
  static ConstByteView subject_public_key(ConstByteView certificate);

 private:
  struct State;
  CredSspResult failed(CredSspError error);

  allocators::IAllocator& allocator_;
  crypto::IRandom& random_;
  uint64_t (*filetime_)(void*);
  void* context_;
  UniquePointer<State> state_;
  CredSspError error_ = CredSspError::None;
  uint32_t status_ = 0, version_ = kVersion;
};

}  // namespace network::remote::rdp

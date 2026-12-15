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

// NTLM authentication (MS-NLMP), the client side, NTLMv2 only: the three messages (negotiate, the server's challenge, authenticate) and the
// session key that SMB signs with. Also anonymous logins (no user, no password). The messages are the bare NTLMSSP tokens; wrapping them
// in SPNEGO is for the caller.
//
// With set_confidentiality() (what CredSSP needs; SMB leaves it off) the client also asks for key exchange, signing, sealing and the version
// field, and after authenticate() seals and unseals messages as MS-NLMP 3.4.3 and 3.4.4.2 describe (NtlmSecurity).
#pragma once
#include "Crypto/Random.hpp"
#include "Crypto/Rc4.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network {

struct NtlmCredentials {
  StringView user;       // empty for an anonymous login
  StringView domain;     // may be empty
  StringView password;
  bool anonymous() const { return user.empty() && password.empty(); }
};

// Message confidentiality and integrity after an NTLM login with extended session security (MS-NLMP 3.4: GSS_WrapEx / GSS_UnwrapEx): the
// signing and sealing keys of both directions derived from the exported session key, an RC4 state per direction that continues from
// message to message, and the sequence numbers. A sealed message is the 16-byte signature (version 1, the checksum, the sequence number)
// followed by the encrypted message, as CredSSP carries it.
class NtlmSecurity {
 public:
  static constexpr uint32_t kSignatureSize = 16;
  NtlmSecurity() = default;
  ~NtlmSecurity() { wipe(); }
  NtlmSecurity(const NtlmSecurity&) = delete;
  NtlmSecurity& operator=(const NtlmSecurity&) = delete;

  // Sets the keys from the exported session key (16 bytes). `client`: this end is the client (it seals with the client-to-server keys).
  // `key_exchange`: NTLMSSP_NEGOTIATE_KEY_EXCH was negotiated (the checksum is then encrypted too); `key_bits` 128, 56 or 40: the sealing key's
  // strength (NTLMSSP_NEGOTIATE_128 / _56 / neither). Sequence numbers start at 0.
  void start(const uint8_t exported_session_key[16], bool client, bool key_exchange, uint32_t key_bits);
  bool active() const { return active_; }
  // Appends the signature and then `message` encrypted to `out`. False if not started or memory ran out.
  [[nodiscard]] bool seal(ConstByteView message, ByteBuffer* out);
  // Takes what the other end sealed (signature, then the encrypted message) and appends the message to `out`. False if not started, it is
  // shorter than a signature, or its signature is wrong (the message did not come from the other end, or not in this order).
  [[nodiscard]] bool unseal(ConstByteView sealed, ByteBuffer* out);
  // GSS_GetMICEx / GSS_VerifyMICEx (MS-NLMP 3.4.4): the 16-byte signature of `message` alone (SPNEGO's mechListMIC), in the same sequence
  // and RC4 key stream as seal() and unseal().
  [[nodiscard]] bool sign(ConstByteView message, ByteBuffer* out);
  [[nodiscard]] bool verify(ConstByteView message, ConstByteView signature);
  // The four keys (16 bytes each; the sealing keys are 5 or 7 significant bytes for 40- and 56-bit strength), for the tests.
  const uint8_t* sign_key_out() const { return sign_out_; }
  const uint8_t* seal_key_out() const { return seal_out_key_; }
  void wipe();

  // SIGNKEY / SEALKEY (MS-NLMP 3.4.5.2 and 3.4.5.3) into `out` (16 bytes).
  static void sign_key(const uint8_t exported_session_key[16], bool client_to_server, uint8_t out[16]);
  static void seal_key(const uint8_t exported_session_key[16], bool client_to_server, uint32_t key_bits, uint8_t out[16]);

 private:
  uint8_t sign_out_[16] = {}, sign_in_[16] = {}, seal_out_key_[16] = {};
  crypto::Rc4 seal_out_, seal_in_;
  uint32_t sequence_out_ = 0, sequence_in_ = 0;
  bool key_exchange_ = false, active_ = false;
};

// The hash of a channel binding as NTLM and the GSS-API carry it (RFC 4121 4.1.1.2, MS-NLMP 2.2.2.1): MD5 of a gss_channel_bindings_struct with no addresses and
// the application data "<type>:<data>", e.g. "tls-unique:" and the Finished message.
[[nodiscard]] bool channel_binding_hash(allocators::IAllocator& allocator, StringView type, ConstByteView data, uint8_t out[16]);

class NtlmClient {
 public:
  explicit NtlmClient(allocators::IAllocator& allocator) : allocator_(allocator), negotiate_(allocator) {}
  ~NtlmClient();
  NtlmClient(const NtlmClient&) = delete;
  NtlmClient& operator=(const NtlmClient&) = delete;

  // Ask for key exchange, signing, sealing and send the version field (call before negotiate()). Off by default.
  void set_confidentiality(bool on) { confidential_ = on; }
  // What the login is for (MS-NLMP 3.1.5.1.2), so that nobody in between can use it for another service or over another connection: the service's
  // principal name ("MSSQLSvc/db.example.com:1433") and the hash of the TLS channel binding (channel_binding_hash(); empty for none). Both must stay
  // valid until authenticate(). Sent only to a server whose challenge has target information.
  void set_binding(StringView service, ConstByteView channel_binding) {
    service_ = service;
    channel_binding_ = channel_binding;
  }
  // The NEGOTIATE_MESSAGE to send first (appended to `out`).
  bool negotiate(ByteBuffer* out);
  // Given the server's CHALLENGE_MESSAGE, appends the AUTHENTICATE_MESSAGE to `out` and works out the session key. `now_filetime` is the time as a
  // Windows FILETIME (100 ns since 1601), used when the server did not state one; `workstation` is this machine's name. False if the
  // challenge is not valid.
  bool authenticate(ConstByteView challenge, const NtlmCredentials& credentials, StringView workstation, uint64_t now_filetime, crypto::IRandom& random,
                    ByteBuffer* out);

  // The key both sides know after authenticating (16 bytes; with key exchange the exported session key); only if the login was not anonymous.
  bool has_session_key() const { return have_key_; }
  const uint8_t* session_key() const { return session_key_; }
  // The flags of the AUTHENTICATE_MESSAGE (what both sides agreed on).
  uint32_t negotiated_flags() const { return flags_; }
  // After authenticate() with set_confidentiality() and a server that agreed to sealing: messages to and from the server. Null otherwise.
  NtlmSecurity* security() { return security_.active() ? &security_ : nullptr; }

  // --- Pieces, public for the tests
  // NTOWFv2: HMAC-MD5 of the user name (upper case) and domain under MD4 of the password.
  static bool ntowf_v2(allocators::IAllocator& allocator, const NtlmCredentials& credentials, uint8_t out[16]);
  // The NTLMv2 response for `target_info` (the AV pairs the server sent, empty for none) with the given client challenge and time: the 16-byte
  // proof, then the client blob. Appended to `out`. `session_base_key` gets HMAC-MD5(NTOWFv2, proof).
  static bool ntlm_v2_response(allocators::IAllocator& allocator, const uint8_t ntowf[16], const uint8_t server_challenge[8], const uint8_t client_challenge[8], uint64_t filetime,
                               ConstByteView target_info, ByteBuffer* out, uint8_t session_base_key[16]);

 private:
  allocators::IAllocator& allocator_;
  ByteBuffer negotiate_;
  StringView service_;
  ConstByteView channel_binding_;
  bool have_key_ = false, confidential_ = false;
  uint32_t flags_ = 0;
  uint8_t session_key_[16] = {};
  NtlmSecurity security_;
};

}  // namespace network

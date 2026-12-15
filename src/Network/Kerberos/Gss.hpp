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

// The GSS-API Kerberos mechanism (RFC 4121, with RFC 4757 7 for rc4-hmac) on the initiator's side, and SPNEGO (RFC 4178) tokens.
//
// GssKerberosInitiator turns a service ticket into the initial context token (an AP-REQ asking for mutual authentication, whose
// authenticator carries the 0x8003 checksum with the context flags, a fresh subkey and a sequence number) and checks the acceptor's
// AP-REP (or reports its KRB-ERROR). GssKerberosSecurity then wraps, unwraps, signs and verifies messages: RFC 4121's Wrap and MIC tokens
// (with the acceptor's subkey when it sent one, the AcceptorSubkey flag, and the "extra count" and "right rotation count" Windows uses:
// EC 0 and RRC 28 for a sealed Wrap token, either taken on receipt), or RFC 4757's tokens for rc4-hmac.
#pragma once
#include "Network/Kerberos/KerberosClient.hpp"

namespace network::kerberos {

namespace gss_flag {
constexpr uint32_t kDelegation = 1, kMutual = 2, kReplay = 4, kSequence = 8, kConfidentiality = 16, kIntegrity = 32;
}

// Object identifiers in their DER encoding (tag, length, value).
extern const uint8_t kOidKrb5[11];      // 1.2.840.113554.1.2.2
extern const uint8_t kOidMsKrb5[11];    // 1.2.840.48018.1.2.2 (what Windows offers first)
extern const uint8_t kOidNtlm[12];      // 1.3.6.1.4.1.311.2.2.10
extern const uint8_t kOidSpnego[8];     // 1.3.6.1.5.5.2

// RFC 2743 3.1's framing of a context token: [APPLICATION 0] { mechanism OID, then the inner token }.
[[nodiscard]] bool gss_frame(ConstByteView oid, ConstByteView inner, ByteBuffer* out);
// The OID (its encoding) and what follows it; false if `token` is not framed that way.
[[nodiscard]] bool gss_unframe(ConstByteView token, ConstByteView* oid, ConstByteView* inner);

class GssKerberosSecurity {
 public:
  // `key`: the acceptor's subkey (then `acceptor_subkey`), else the initiator's subkey, else the session key. Sequence numbers start at
  // the authenticator's (this end, as initiator, sends) and the AP-REP's (it receives).
  void start(const Key& key, bool initiator, bool acceptor_subkey, uint64_t send_sequence, uint64_t receive_sequence);
  bool active() const { return active_; }
  const Key& key() const { return key_; }

  // A Wrap token for `message` (sealed when `confidential`), appended to `out`.
  [[nodiscard]] bool wrap(allocators::IAllocator& allocator, crypto::IRandom& random, ConstByteView message, bool confidential, ByteBuffer* out);
  // The message in a Wrap token from the other end (its checksum, direction and sequence number checked), appended to `out`.
  [[nodiscard]] bool unwrap(allocators::IAllocator& allocator, ConstByteView token, ByteBuffer* out, bool* confidential = nullptr);
  // A MIC token for `message`, appended; and the check of one.
  [[nodiscard]] bool get_mic(allocators::IAllocator& allocator, ConstByteView message, ByteBuffer* out);
  [[nodiscard]] bool verify_mic(allocators::IAllocator& allocator, ConstByteView message, ConstByteView token);
  void wipe() { key_.wipe(); active_ = false; }

 private:
  bool rc4() const { return key_.etype == etype::kRc4Hmac; }
  bool wrap_rc4(allocators::IAllocator& allocator, crypto::IRandom& random, ConstByteView message, bool confidential, ByteBuffer* out);
  bool unwrap_rc4(allocators::IAllocator& allocator, ConstByteView token, ByteBuffer* out, bool* confidential);
  bool mic_rc4(ConstByteView message, ByteBuffer* out);
  bool verify_mic_rc4(ConstByteView message, ConstByteView token);
  bool check_sequence(uint64_t sequence);

  Key key_;
  bool initiator_ = true, acceptor_subkey_ = false, active_ = false;
  uint64_t send_ = 0, receive_ = 0;
};

enum class GssStatus : uint8_t { Continue, Complete, Failed };

class GssKerberosInitiator {
 public:
  GssKerberosInitiator(allocators::IAllocator& allocator, crypto::IRandom& random) : allocator_(allocator), random_(random) {}
  ~GssKerberosInitiator() { subkey_.wipe(); session_key_.wipe(); }
  GssKerberosInitiator(const GssKerberosInitiator&) = delete;
  GssKerberosInitiator& operator=(const GssKerberosInitiator&) = delete;

  // The initial context token for `ticket` at time `now` (the KDC's time), with the context flags `flags` (gss_flag; delegation is never
  // asked for), appended to `out`.
  // `channel_binding`: the hash that ties it to a TLS connection (network::channel_binding_hash(), 16 bytes), or empty.
  [[nodiscard]] bool init(const Credential& ticket, uint64_t now, uint32_t flags, ByteBuffer* out, ConstByteView channel_binding = ConstByteView());
  // The acceptor's token: an AP-REP whose encrypted part repeats this end's time (Complete: security() is ready), or a KRB-ERROR (Failed,
  // error_code()), or anything else (Failed, error_code() 0).
  GssStatus step(ConstByteView token);
  GssKerberosSecurity& security() { return security_; }
  int32_t error_code() const { return error_code_; }
  bool complete() const { return complete_; }

 private:
  allocators::IAllocator& allocator_;
  crypto::IRandom& random_;
  Key session_key_, subkey_;
  uint64_t ctime_ = 0;
  uint32_t cusec_ = 0, sequence_ = 0;
  bool started_ = false, complete_ = false;
  int32_t error_code_ = 0;
  GssKerberosSecurity security_;
};

// --- SPNEGO (RFC 4178)

namespace neg_state {
constexpr int32_t kAcceptCompleted = 0, kAcceptIncomplete = 1, kReject = 2, kRequestMic = 3;
}

// NegTokenInit (framed with the SPNEGO OID) offering `mechanisms` (OID encodings, the preferred first) with the optimistic token for the
// first; `mech_list` gets the DER of the MechTypeList, which the mechListMIC covers.
[[nodiscard]] bool encode_neg_token_init(ArrayView<const ConstByteView> mechanisms, ConstByteView mech_token, ByteBuffer* out, ByteBuffer* mech_list);
// NegTokenResp ([1]); state < 0, an empty mechanism, token or MIC are left out.
[[nodiscard]] bool encode_neg_token_resp(int32_t state, ConstByteView supported_mech, ConstByteView response_token, ConstByteView mic, ByteBuffer* out);

struct NegTokenResp {
  bool has_state = false;
  int32_t state = 0;
  ConstByteView supported_mech;   // the OID's encoding (empty if left out)
  ConstByteView response_token, mic;
};
[[nodiscard]] bool parse_neg_token_resp(ConstByteView token, NegTokenResp* out);

}  // namespace network::kerberos

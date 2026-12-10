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

// The peer (client) side of the TLS-based EAP methods, for whatever carries EAP: PPP (Ppp/PppEngine, for PPTP, SSTP and L2TP) and IKEv2
// (Ipsec/Ikev2Tunnel can take this class in place of its own EAP-TLS code). The carrier answers EAP-Request/Identity itself and hands
// each Request of type 13 or 25 to TlsPeer::request(), sending back the type data it writes, then tells it of EAP-Success or -Failure.
//
//   EAP-TLS   RFC 5216 (TLS 1.2) and RFC 9190 (TLS 1.3): the TLS client (Network/Tls/TlsSocket) runs over a StreamPipe whose bytes travel
//             in EAP-TLS fragments (L and M flags, empty responses as acknowledgements); the server's certificate goes to IServerCheck
//             before this end's last flight; with TLS 1.3 only the protected success indication (one 0x00 byte of application data)
//             makes EAP-Success believable. MSK = the first 64 bytes of the key material (RFC 5216 2.3, RFC 9190 2.3).
//   PEAPv0    [MS-PEAP] (v20240423): phase 1 is EAP-TLS with type 25 (3.1.5.4; with TLS 1.3 the key material comes from the exporter
//             with context 0x19, RFC 9427 2.1); phase 2 carries the inner method compressed as 3.1.5.6 says (IInnerMethod: EAP-MSCHAPv2
//             or EAP-GTC; or EAP-TLS, which this class runs itself as a second TlsPeer with TlsPeerConfig::inner_identity: Windows'
//             "Smart card or other certificate" inside PEAP, its ISK the inner MSK's first 32 bytes, 3.1.5.5.2.2), the Capabilities
//             method (2.2.8.3, phase 2 fragmentation offered), an Expanded Nak for SoH (2.2.8.2; see below), and
//             the EAP TLV Extensions method (2.2.8.1) with the Result TLV and the Cryptobinding TLV, processed as 3.2.5.4.7 lists it.
//             Crypto binding (3.1.5.5): TK from phase 1, ISK from the inner method, IPMK and CMK by PRF+, the Compound MAC over the TLV,
//             the EAP type and the PEAP start packet's Outer TLVs; the keys (3.1.5.7) are the CSK when the binding was done, else the
//             TLS key material. Fast reconnect (3.1.5.5.2.2, 3.2.5.4.7 step 4): when the TLS session was resumed, a Result TLV before
//             any inner method is accepted, the IPMK and CMK being the TK's first 40 and next 20 bytes; without a resumed session (or
//             with allow_fast_reconnect off) it is answered with a failure Result TLV. SoH is not sent (an Expanded Nak).
//   PEAPv1    draft-josefsson-pppext-eap-tls-eap-05 (with TlsPeerConfig::peap_max_version 1): the server's start packet names its highest
//             version and this end answers with the lower of it and its own (every response then carries it); phase 2 carries whole EAP
//             packets (no compression); the server ends phase 2 with a tunneled EAP-Success or EAP-Failure (believed only after the inner
//             method finished; answered with an empty PEAP response, as wpa_supplicant does) or with a Result TLV as in version 0 (no
//             crypto binding: [MS-PEAP]'s binding is version 0's). Keys: TLS-PRF(master secret, "client PEAP encryption",
//             client.random | server.random) as the draft says, or with peap_v1_eap_label the "client EAP encryption" that hostapd's
//             servers use; with TLS 1.3, RFC 9427's exporter as for version 0.
// Statement of Health ([MS-PEAP] 2.2.8.2, [MS-SOH]) is not sent: an SoH request is answered with the Expanded Nak of 3.2.5.4.5 (what a
// peer with isSoHEnabled false sends, and what Windows 10 and 11, which have no NAP agent, send). NAP was deprecated in Windows Server
// 2012 R2 and removed from Windows Server 2016 and Windows 10; an SoH from this system could only carry its own name and version and no
// System Health Agent data, which a NAP server treats as a client that is not NAP-capable, the same outcome as the Nak, while a
// fabricated antivirus or firewall state would be a lie. A mandatory SoH TLV (2.2.4) discards the request, as the specification says.
//   EAP-TTLS  version 0, RFC 5281 (TLS 1.3: RFC 9427): once the handshake is done this end speaks first, with the AVPs ITtlsInner makes
//             from the implicit challenge ("ttls challenge", 17 bytes: RFC 5281 11.1); the server's AVPs go to it in turn. MSK: TLS-PRF
//             (master secret, "ttls keying material", client.random | server.random) (RFC 5281 8), with TLS 1.3 the exporter of RFC 9427
//             2.1 with type 21.
//
// Session resumption (RFC 5216 2.1.2, RFC 9190 2.1.2 and 5.7, RFC 9427 2.3): with TlsPeerConfig::sessions and session_name, TLS 1.3
// tickets and TLS 1.2 sessions (IDs and tickets) are kept under the name and offered on the next conversation; a resumed handshake shows
// no certificate, so IServerCheck is not asked (the session was checked when it was made). A session whose conversation fails (a TLS
// alert, a refused certificate, EAP-Failure, or a TlsPeer destroyed before success) is forgotten.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Crypto/Random.hpp"
#include "Network/INetworkStack.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::tls {
class ClientIdentity;
}
namespace network {
class TlsSessionCache;
}

namespace network::vpn::eap {

// EAP codes and method types (RFC 3748, IANA).
constexpr uint8_t kCodeRequest = 1, kCodeResponse = 2, kCodeSuccess = 3, kCodeFailure = 4;
constexpr uint8_t kTypeIdentity = 1, kTypeNotification = 2, kTypeNak = 3, kTypeMd5 = 4, kTypeGtc = 6, kTypeTls = 13, kTypeTtls = 21, kTypePeap = 25,
                  kTypeMsChapV2 = 26, kTypeExtensions = 33, kTypeExpanded = 254;

// Who decides whether the EAP server's certificate is acceptable (the profile's CA, the system's roots, or the user).
class IServerCheck {
 public:
  // The server's certificate (DER, the leaf) once the TLS handshake has shown it, before this end's last flight goes out. None to go on;
  // otherwise the error, with the reason in *why.
  virtual TunnelError check_eap_server(ConstByteView leaf, const char** why) = 0;

 protected:
  IServerCheck() = default;
  ~IServerCheck() = default;
};

// PEAP's inner method ([MS-PEAP] 3.2.5.4.2): the Identity, and EAP-MSCHAPv2 or EAP-GTC. (Inner EAP-TLS is run by TlsPeer itself; the
// Identity still comes from here.)
class IInnerMethod {
 public:
  // One inner request, decompressed ([MS-PEAP] 3.1.5.6): its identifier, type and data. The response's type octet and data (no header:
  // PEAP compresses it) go into *response. False: nothing is sent back (the request is ignored, or the method ran out of memory).
  virtual bool inner_request(uint8_t identifier, uint8_t type, ConstByteView data, ByteBuffer* response) = 0;
  // isEAPAuthSuccess ([MS-PEAP] 3.1.7.2): the inner method ended in success. *isk is then the peer's ISK (3.1.5.5.2.2: InnerMPPESendKey |
  // InnerMPPERecvKey, the first 32 bytes, padded with zeros; all zeros for a method without keys).
  virtual bool inner_succeeded(uint8_t (&isk)[32]) = 0;

 protected:
  IInnerMethod() = default;
  ~IInnerMethod() = default;
};

// EAP-TTLS's inner sign-in (RFC 5281 11.2: PAP, MS-CHAPv2, ...), carried as AVPs.
class ITtlsInner {
 public:
  // The handshake is done: the AVPs this end sends first, made with the implicit challenge (17 bytes of the TLS keys, RFC 5281 11.1).
  // False: the sign-in cannot go on (*why says why).
  virtual bool ttls_begin(ConstByteView challenge, ByteBuffer* avps, TunnelError* error, const char** why) = 0;
  // AVPs from the server: true to go on, with *reply the AVPs to send back (empty: an empty response); false: the sign-in failed.
  virtual bool ttls_answer(ConstByteView avps, ByteBuffer* reply, TunnelError* error, const char** why) = 0;
  // The inner sign-in is done as far as this end can tell (PAP sent; MS-CHAPv2's Success checked): EAP-Success may be believed.
  virtual bool ttls_done() = 0;

 protected:
  ITtlsInner() = default;
  ~ITtlsInner() = default;
};

struct TlsPeerConfig {
  INetworkStack* transport = nullptr;               // the TLS client's clock (now_ms); required
  uint64_t (*wall_clock)(void* context) = nullptr;  // seconds since 1970 for certificate dates (null: not checked)
  void* wall_clock_context = nullptr;
  crypto::IRandom* random = nullptr;                // required
  // This end's certificate and key, sent when the server asks for one. EAP-TLS needs it; PEAP sends it only if given (3.1.5.4).
  const tls::ClientIdentity* identity = nullptr;
  IServerCheck* server_check = nullptr;             // required
  IInnerMethod* inner = nullptr;                    // PEAP: required
  ITtlsInner* ttls = nullptr;                       // EAP-TTLS: required
  TlsSessionCache* sessions = nullptr;              // sessions to resume and keep (null: none)
  const char* session_name = nullptr;               // what they are kept under (never sent); with `sessions`
  bool allow_fast_reconnect = true;                 // PEAP: accept a Result TLV without an inner method after a resumed session
  uint8_t inner_type = kTypeMsChapV2;               // the inner method's EAP type (InnerEapType, 3.2.3): MS-CHAPv2, GTC or TLS
  const tls::ClientIdentity* inner_identity = nullptr;   // PEAP with inner EAP-TLS: the certificate and key it signs in with (required)
  uint8_t peap_max_version = 0;                     // PEAP: the highest version spoken (0, Windows' and FreeRADIUS'; or 1)
  bool peap_v1_eap_label = false;                   // PEAPv1 keys with "client EAP encryption" (hostapd) instead of the draft's label
  uint32_t fragment_bytes = 1000;                   // the most TLS data in one response (200 to 16384)
  bool require_crypto_binding = false;              // PEAP: refuse a server that does not do crypto binding (isCryptoRequired)
  uint32_t handshake_timeout_ms = 10 * 60 * 1000;   // (the carrier's own sign-in timer is what normally ends a dead conversation)
};

class TlsPeer {
 public:
  enum class Status : uint8_t {
    Respond,   // *response holds the type data to send
    Ignore,    // send nothing ([MS-PEAP] 3.1.5.1: packets that break the rules are silently discarded)
    Failed,    // the conversation is over: error() and error_text() say why (*response may hold a last message, a TLS alert, to send)
  };
  static constexpr uint32_t kMaxMessage = 128 * 1024;   // the most a fragmented TLS message set may hold
  static constexpr uint32_t kMaxOuterTlvs = 1024;

  TlsPeer(allocators::IAllocator& allocator, const TlsPeerConfig& config);
  ~TlsPeer();
  TlsPeer(const TlsPeer&) = delete;
  TlsPeer& operator=(const TlsPeer&) = delete;

  // One EAP-Request of type kTypeTls or kTypePeap with `identifier`: `data` is what follows the type octet (flags, [length], data). The
  // response's type data (the type octet first) replaces *response when the result is Respond (or Failed with a message).
  [[nodiscard]] Status request(uint8_t type, uint8_t identifier, ConstByteView data, ByteBuffer* response);
  // EAP-Success arrived. True if the method really finished (EAP-TLS: the handshake is done, and with TLS 1.3 the success indication came;
  // PEAP: this end sent a success Result TLV), with msk() then set; false if it is not to be believed (error() says why).
  [[nodiscard]] bool success();
  // EAP-Failure arrived: error() and error_text() then say what is known (a refused certificate, the inner method's failure, ...).
  void failure();

  uint8_t method() const { return method_; }                  // kTypeTls, kTypePeap, or 0 before the first request
  bool started() const { return method_ != 0; }
  bool succeeded() const { return have_msk_; }
  ConstByteView msk() const { return have_msk_ ? ConstByteView(msk_) : ConstByteView(); }   // 64 bytes once succeeded()
  bool crypto_bound() const { return crypto_bound_; }        // PEAP: the Cryptobinding TLVs were exchanged
  bool resumed() const { return resumed_; }                  // the TLS session was resumed
  bool fast_reconnect() const { return fast_reconnect_; }    // PEAP: the server skipped the inner method on the resumed session
  bool inner_failed() const { return inner_failed_; }        // PEAP: the server's Result TLV said failure
  uint8_t peap_version() const { return peap_version_; }     // PEAP: the version agreed (0 or 1)
  // PEAP with inner EAP-TLS: what that one used ("EAP-TLS (TLS 1.3, ...)"), once its handshake is done (else empty).
  StringView inner_description() const;
  uint16_t tls_version() const { return tls_version_; }      // 0x0303 or 0x0304 once the handshake is done
  TunnelError error() const { return error_; }
  StringView error_text() const { return error_text_.view(); }
  // "EAP-TLS (TLS 1.3, TLS_AES_128_GCM_SHA256)", "PEAP (TLS 1.2, ...)": what was used.
  StringView description() const { return description_.view(); }

 private:
  struct Tls;
  enum class Peap : uint8_t { Phase1, Tunnel, IdentitySent, InnerRunning, SuccessSent, FailureSent };

  Status fail(TunnelError e, StringView why);
  bool begin(uint8_t type);
  Status take_input(uint8_t flags, uint32_t total, ConstByteView piece, ByteBuffer* response);
  Status pump(ByteBuffer* response);
  Status tls_failed(ByteBuffer* response);
  Status send_output(ByteBuffer* response);
  Status send_fragment(ByteBuffer* response);
  Status empty_response(ByteBuffer* response);
  Status phase2(ConstByteView message);
  Status tlv_request(uint8_t identifier, ConstByteView tlvs);
  bool seal_inner(ConstByteView plain);
  bool seal_full(uint8_t identifier, uint8_t type, ConstByteView body);
  bool key_material(uint8_t (&out)[128]);
  void set_description();
  void forget_session();
  StringView method_name() const;
  Status ttls_data(ConstByteView avps);
  bool seal_response(uint8_t identifier, ConstByteView typed);
  Status inner_tls_step(uint8_t identifier, ConstByteView body);
  bool inner_done(uint8_t (&isk)[32]);
  Status v1_result(bool success);

  allocators::IAllocator& allocator_;
  TlsPeerConfig config_;
  UniquePointer<Tls> tls_;
  UniquePointer<TlsPeer> inner_tls_;   // PEAP's inner EAP-TLS
  uint8_t method_ = 0;
  uint8_t peap_version_ = 0;
  uint8_t identifier_ = 0;
  Peap peap_ = Peap::Phase1;
  ByteBuffer in_;              // a TLS message set being put together from the server's fragments
  uint64_t in_expected_ = 0;   // its TLS Message Length (0: not given)
  ByteBuffer out_;             // what TLS sent, going out in fragments
  uint64_t out_at_ = 0;
  ByteBuffer outer_tlvs_;      // PEAP: the start packet's Outer TLVs (2.2.6.2), part of the Compound MAC's data
  ByteBuffer scratch_;
  bool server_checked_ = false, success_indication_ = false, crypto_bound_ = false, inner_failed_ = false;
  bool have_msk_ = false, resumed_ = false, fast_reconnect_ = false, ttls_started_ = false;
  uint16_t tls_version_ = 0;
  uint8_t isk_[32] = {}, msk_[64] = {}, ipmk_[40] = {};
  TunnelError error_ = TunnelError::None;
  String error_text_, description_;
};

// [MS-PEAP] arithmetic, exposed for the tests (the specification's sample data in 4.4).
namespace peap {
// PRF+ of 3.1.5.5.2.2: T1 | T2 | ... with Tn = HMAC-SHA1(K, Tn-1 | S | n | 0x00 | 0x00), cut to out.size() (at most 255 * 20 bytes).
[[nodiscard]] bool prf_plus(ConstByteView key, ConstByteView seed, ByteView out);
// IPMK and CMK (3.1.5.5.2.2) from TK (at least its first 40 bytes) and the ISK.
[[nodiscard]] bool compound_keys(ConstByteView tk, const uint8_t (&isk)[32], uint8_t (&ipmk)[40], uint8_t (&cmk)[20]);
// The Compound MAC (3.1.5.5.1) of a Cryptobinding TLV (60 bytes; its Compound_MAC field is taken as zeros), the EAP type and the Outer TLVs.
[[nodiscard]] bool compound_mac(const uint8_t (&cmk)[20], ConstByteView tlv, uint8_t eap_type, ConstByteView outer_tlvs, uint8_t (&mac)[20]);
// The CSK (3.1.5.7): PRF+(IPMK, "Session Key Generating Function" 0x00, 128).
[[nodiscard]] bool session_key(const uint8_t (&ipmk)[40], uint8_t (&csk)[128]);
}  // namespace peap

}  // namespace network::vpn::eap

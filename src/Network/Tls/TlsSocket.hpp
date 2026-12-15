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
#include "Crypto/Random.hpp"
#include "Crypto/X509.hpp"
#include "Network/ByteRing.hpp"
#include "Network/INetworkStack.hpp"
#include "Network/Tls/TlsKeys.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace network {

class TlsSessionCache;
namespace tls {
class ClientIdentity;
}

enum class TlsError : uint8_t {
  None,
  Transport,      // the TCP connection failed or closed before the handshake was done
  Timeout,        // the handshake took too long
  Protocol,       // the peer sent something that is not valid TLS, or in the wrong order
  Alert,          // the peer sent a fatal alert (alert_received())
  BadRecord,      // a record failed authentication or was too large
  Certificate,    // the server's certificate was refused (certificate_status())
  Unsupported,    // no version, cipher suite, group or signature algorithm in common
  Internal,       // out of memory, or no random numbers
  Truncated,      // the connection was closed without close_notify (after the handshake)
};

struct TlsConfig {
  const char* server_name = nullptr;           // sent as SNI and checked against the certificate; copied
  uint32_t server_ipv4 = 0;                    // checked against the certificate's IP addresses when there is no name (connect() fills it in)
  bool has_server_ipv6 = false;                // the same for an IPv6 server (connect_ip() fills it in)
  Ipv6Address server_ipv6 = kIpv6Any;
  // INSECURE: with neither a name nor an address to check (an inner socket without server_name), accept a certificate whatever host it names.
  // Without this the handshake fails then: a valid certificate for some other host proves nothing.
  bool skip_hostname_check = false;
  const crypto::TrustStore* trust = nullptr;   // the certificates to trust (must outlive the socket)
  // INSECURE: accept any certificate (only passive eavesdropping is then prevented). The default is to verify.
  bool verify_certificates = true;
  // The current time as seconds since 1970 for certificate dates, or null to skip the date checks.
  uint64_t (*clock)(void* context) = nullptr;
  void* clock_context = nullptr;
  crypto::IRandom* random = nullptr;           // required (must outlive the socket)
  bool allow_tls12 = true, allow_tls13 = true;
  // TLS 1.2 suites with AES-CBC and an HMAC, tried only after the AEAD ones (and with encrypt-then-MAC, RFC 7366, when the server has it): for servers - old
  // printers and file servers - that offer nothing else.
  bool allow_cbc_suites = true;
  bool require_extended_master_secret = false; // TLS 1.2: refuse servers that do not do RFC 7627
  // INSECURE against an active attacker: anonymous Diffie-Hellman, for protocols that use TLS without identities (VNC's VeNCrypt TLSNone, TLSVnc and
  // TLSPlain, and its old "Anonymous TLS" type). Only the TLS 1.2 DH_anon and ECDH_anon suites are offered and taken (RFC 5246 A.5, RFC 4492 2.5;
  // TLS 1.3 has none), the server sends no certificate and nothing proves who it is: the connection is safe from eavesdroppers only. Never set it
  // for anything that has a server certificate to check. Without it these suites are never offered, and a server that picks one is refused.
  bool anonymous = false;
  // Anonymous finite-field Diffie-Hellman: the smallest prime taken from the server, in bits (libvncserver and Vino make 1024-bit groups; the largest
  // taken is 8192 bits).
  uint32_t min_dh_bits = 1024;
  // Only these cipher suites (TLS numbers) are offered and taken, of the ones above (empty: all of them). Must outlive the socket.
  ArrayView<const uint16_t> suites;
  // Offer `suites` in the order given (a client's preference, as an OpenSSL cipher string sets it) instead of this TLS's own order.
  bool suites_in_order = false;
  // The key exchange groups to offer (TLS NamedGroup numbers: X25519 0x001d, X448 0x001e, P-256 0x0017, P-384 0x0018, P-521 0x0019, the
  // Brainpool curves 0x001a-0x001c for TLS 1.2 and 0x001f-0x0021 for TLS 1.3, ffdhe2048-ffdhe8192 0x0100-0x0104), best first; TLS 1.3 sends
  // a key share for the first of them it can use, and a server that picks another is given one after its HelloRetryRequest. An FFDHE group
  // also has the TLS 1.2 DHE_RSA suites offered (RFC 7919). Groups this TLS does not have are left out (at most 16 are kept). Empty: X25519,
  // P-256 and P-384, with key shares for X25519 and P-256. Must outlive the socket.
  ArrayView<const uint16_t> groups;
  uint32_t min_rsa_bits = 2048;
  bool allow_sha1_certificates = false;
  uint32_t handshake_timeout_ms = 30000;
  const char* alpn = nullptr;                  // one application protocol to offer ("http/1.1", "ipp"); copied
  // Sessions are kept in it and resumed when the same server is connected to again (see TlsSession.hpp): TLS 1.3 tickets (RFC 8446 4.6.1), TLS 1.2
  // session IDs (RFC 5246 7.3) and session tickets (RFC 5077). Must outlive the socket. null: no resumption. A connection that checks certificates
  // only resumes a session whose certificate was checked when it was made.
  TlsSessionCache* sessions = nullptr;
  // The name sessions are kept under when server_name is not set (a TLS connection inside another protocol, such as EAP-TLS); never sent. Copied.
  // With neither name, nothing is resumed.
  const char* session_name = nullptr;
  // This end's certificate and key (Network/Tls/TlsClientKey.hpp), sent when the server asks for one; must outlive the socket. null: an empty
  // Certificate answers a request (the server decides whether that will do).
  const tls::ClientIdentity* client_identity = nullptr;
};

// A TLS client connection that looks like a TCP socket: everything that takes an ITcpSocket (the print transports, HTTP, ...) can be given a
// TlsSocket instead. Over an inner TCP connection, polled like it: the handshake and the record layer advance whenever one of the calls below
// is made while the network stack is being polled. is_connected() (and state() == Established) only turn true once the handshake is done and
// the server's certificate was accepted; send() before that returns 0. TLS 1.2 and 1.3 with ECDHE (X25519, P-256, P-384 by default; X448, P-521,
// Brainpool and the RFC 7919 FFDHE groups with TlsConfig::groups) and AEAD suites
// (AES-GCM, ChaCha20-Poly1305, and AES-CBC with HMAC for TLS 1.2 servers that have nothing better); a client certificate (TlsConfig::client_identity) when the
// server asks for one, the keying material exporter (RFC 5705, RFC 8446 7.5), and session resumption with TlsConfig::sessions (TLS 1.3 tickets, TLS 1.2
// session IDs and RFC 5077 tickets); with TlsConfig::anonymous only, anonymous (EC)DH for protocols without server identities. 0-RTT,
// renegotiation and SSL 3.0 / TLS 1.0 / 1.1 are not supported.
class TlsSocket final : public ITcpSocket {
 public:
  // `inner` is an existing connection (connected or connecting); leave it empty and call connect() to have the socket opened for you.
  TlsSocket(INetworkStack& stack, allocators::IAllocator& allocator, const TlsConfig& config, SharedPointer<ITcpSocket> inner = SharedPointer<ITcpSocket>());
  ~TlsSocket();
  TlsSocket(const TlsSocket&) = delete;
  TlsSocket& operator=(const TlsSocket&) = delete;

  // ITcpSocket
  TcpState state() const override;
  bool connect(Ipv4Address address, uint16_t port) override { return connect_ip(IpAddress(address), port); }
  bool connect_ip(const IpAddress& address, uint16_t port) override;
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override;
  uint32_t receive(ByteView buffer) override;
  uint32_t available() const override;
  uint32_t unsent_or_unacknowledged() const override;
  bool is_connected() const override;
  bool peer_closed() const override;
  bool failed() const override;
  void close() override;
  void abort() override;
  uint16_t local_port() const override { return inner_ ? inner_->local_port() : 0; }
  Ipv4Address remote_address() const override { return inner_ ? inner_->remote_address() : Ipv4Address(); }
  IpAddress remote_ip() const override { return inner_ ? inner_->remote_ip() : IpAddress(); }
  uint16_t remote_port() const override { return inner_ ? inner_->remote_port() : 0; }

  // Ends TLS without a word to the server and gives the connection below back as it is, for a protocol that starts TLS anew on the same line. Records are read
  // whole and never further, so nothing that comes behind them is lost. Empty when the handshake is not done or something is still to be sent.
  [[nodiscard]] SharedPointer<ITcpSocket> release_inner();

  // TLS details
  bool handshake_complete() const { return state_ == St::Open || state_ == St::Closed; }
  // The TCP connection to the server was made (the handshake started): a failure before that is the network's, not TLS's.
  bool reached_server() const { return reached_server_; }
  TlsError error() const { return error_; }
  uint8_t alert_received() const { return alert_received_; }
  crypto::CertStatus certificate_status() const { return cert_status_; }
  uint16_t protocol_version() const { return tls13_ ? 0x0304 : 0x0303; }   // meaningful once the handshake is done
  const char* cipher_suite_name() const { return suite_ ? suite_->name : ""; }
  // The suite agreed is an anonymous one (TlsConfig::anonymous): the server's identity was not checked, there is no certificate.
  bool anonymous() const { return suite_ && suite_->anonymous(); }
  // Finite-field Diffie-Hellman (TLS 1.2 DH_anon and DHE_RSA): the size of the server's prime in bits (0 for elliptic curves); for the
  // status of a connection.
  uint32_t dh_bits() const { return dh_bits_; }
  // The NamedGroup the key exchange used (RFC 8446 4.2.7: x25519 0x001d, x448 0x001e, an ECDHE curve, ffdhe2048 0x0100, ...), once the server
  // chose it; 0 before that, and for a TLS 1.2 DHE group of the server's own (dh_bits() tells its size).
  uint16_t key_exchange_group() const { return key_exchange_group_; }
  const char* alpn_selected() const { return alpn_selected_; }
  // The handshake was a resumption (a TLS 1.3 ticket, or a TLS 1.2 session ID or ticket): the certificate was not sent again
  // (server_certificate() is empty; it was checked when the session was made).
  bool resumed() const { return resumed_; }
  bool extended_master_secret() const { return ems_; }
  bool encrypt_then_mac() const { return etm_; }   // TLS 1.2 CBC: the MAC covers the ciphertext
  // The server's certificate (DER) once the handshake is done: what a program that pins certificates compares.
  ConstByteView server_certificate() const { return server_certificate_.view(); }
  // Every certificate the server presented (DER), in the order it sent them: index 0 is server_certificate(), then whatever intermediates
  // it sent. Empty past the end, before the handshake is done, and after a resumption.
  uint32_t server_chain_length() const;
  ConstByteView server_chain_certificate(uint32_t index) const;
  // The server asked for a certificate and was sent ours (with a CertificateVerify).
  bool client_certificate_sent() const { return client_certificate_sent_; }
  // Keying material for `label` (RFC 5705 for TLS 1.2, RFC 8446 7.5 for 1.3) into `out`, once the handshake is done. `use_context` false: no
  // context at all (TLS 1.2 tells that apart from an empty one). False before the handshake, or for a label or context out of range.
  // The "tls-unique" channel binding (RFC 5929 3): the first Finished message of a TLS 1.2 handshake, which ties a login inside the connection to it.
  // Empty before the handshake is done, and for TLS 1.3, which has none.
  ConstByteView tls_unique() const { return handshake_complete() && !tls13_ ? ConstByteView(first_finished_).first(first_finished_length_) : ConstByteView(); }
  [[nodiscard]] bool export_keying_material(StringView label, ConstByteView context, bool use_context, ByteView out) const;

 private:
  enum class St : uint8_t {
    Idle, Connecting, ServerHello,
    EncryptedExtensions, CertificateOrRequest13, Certificate13, CertificateVerify13, Finished13,
    Certificate12, KeyExchange12, RequestOrDone12, Done12, ChangeCipherSpec12, Finished12,
    Open, Closed, Failed,
  };
  struct Handshake;

  void pump();                      // all the work: send queued bytes, read and process records, advance the handshake
  bool read_records();
  bool handle_record(uint8_t type, uint8_t* payload, uint32_t length);
  bool handle_handshake_data(ConstByteView data);
  bool handle_message(uint8_t type, ConstByteView body, ConstByteView whole);
  bool handle_alert(ConstByteView data);
  void flush();
  bool start_handshake();
  bool send_record(uint8_t type, ConstByteView data);
  bool send_handshake(const uint8_t* message, uint32_t length);
  void send_alert(uint8_t level, uint8_t description);
  void fail(TlsError error, uint8_t alert);
  bool build_client_hello(bool retry);

  bool on_server_hello(ConstByteView body, ConstByteView whole);
  bool on_hello_retry_request(ConstByteView body, ConstByteView whole, uint16_t suite_id, uint16_t group, ConstByteView cookie);
  bool derive_handshake_keys_13(ConstByteView shared);
  bool on_encrypted_extensions(ConstByteView body);
  bool suite_allowed(uint16_t id) const;
  // The groups offered (TlsConfig::groups, or the default ones): how many, into out.
  static constexpr uint32_t kMaxOfferedGroups = 16;
  uint32_t offered_groups(uint16_t (&out)[kMaxOfferedGroups]) const;
  bool group_offered(uint16_t group) const;
  bool offers_ffdhe() const;               // an FFDHE group is offered (then so are the DHE_RSA suites)
  bool suite_offered(uint16_t id) const;   // the ClientHello had it
  bool on_certificate(ConstByteView body, bool tls13);
  bool on_certificate_verify(ConstByteView body);
  bool on_finished_13(ConstByteView body, ConstByteView whole);
  bool set_keys_12(tls::RecordProtection& side, bool client_write);
  bool on_server_key_exchange(ConstByteView body);
  bool on_server_key_exchange_dh(ConstByteView body);
  bool dh_key_exchange(ByteBuffer* message, uint8_t* shared, uint32_t* shared_length);
  bool ec_key_exchange(ByteBuffer* message, uint8_t* shared, uint32_t* shared_length);
  bool finish_client_flight_12(uint16_t client_scheme);
  bool on_server_hello_done();
  bool on_finished_12(ConstByteView body, ConstByteView whole);
  bool on_new_session_ticket_12(ConstByteView body);
  bool on_server_hello_12_resumption(uint16_t suite_id, bool have_ems, bool have_etm);
  void store_session_12();
  bool take_session_12();
  // The name sessions are kept under: the SNI name, else TlsConfig::session_name; null when there is neither.
  const char* session_key() const { return config_.server_name ? config_.server_name : (session_name_[0] ? session_name_ : nullptr); }
  bool on_post_handshake(uint8_t type, ConstByteView body);
  bool verify_signature_with_leaf(uint16_t scheme, const uint8_t* digest_content, uint32_t content_length, ConstByteView signature, bool tls13);
  bool set_traffic_keys(tls::RecordProtection& side, const uint8_t* secret);
  void transcript_hash(uint8_t* out);
  void transcript_add(ConstByteView message);
  bool update_keys_13(bool send_side);
  void finish_handshake();

  INetworkStack& stack_;
  // Guards this connection's state (its own: TLS work - the handshake's arithmetic, record encryption - is not done under the stack's lock, so
  // connections do it at the same time). Taken before the inner TCP socket's.
  mutable kernel::RecursiveMutex lock_;
  allocators::IAllocator& allocator_;
  TlsConfig config_;
  char server_name_[256] = {};
  char session_name_[256] = {};
  char alpn_[32] = {};
  SharedPointer<ITcpSocket> inner_;
  St state_ = St::Idle;
  TlsError error_ = TlsError::None;
  uint8_t alert_received_ = 0;
  crypto::CertStatus cert_status_ = crypto::CertStatus::Ok;
  uint64_t started_ms_ = 0;

  UniquePointer<Handshake> hs_;
  ByteBuffer server_certificate_;
  ByteBuffer presented_chain_;   // the server's certificates as the Certificate message lists them: a u24 length, then the DER, each
  ByteBuffer server_chain_;      // presented_chain_ once the handshake is done
  const tls::CipherSuite* suite_ = nullptr;
  bool tls13_ = false, ems_ = false, etm_ = false;
  uint32_t dh_bits_ = 0;
  uint16_t key_exchange_group_ = 0;
  char alpn_selected_[32] = {};
  uint8_t first_finished_[12] = {};   // TLS 1.2: see tls_unique()
  uint32_t first_finished_length_ = 0;
  tls::RecordProtection read_, write_;
  // after the handshake (TLS 1.3 key updates)
  uint8_t client_traffic_secret_[48] = {}, server_traffic_secret_[48] = {};
  uint8_t resumption_master_[48] = {};   // TLS 1.3: what the tickets the server sends later are made from
  bool have_resumption_ = false, resumed_ = false;
  // the exporter: TLS 1.3 the exporter master secret; TLS 1.2 the master secret and the two randoms (client, server)
  uint8_t export_secret_[48] = {}, export_randoms_[64] = {};
  bool have_export_ = false, client_certificate_sent_ = false;
  bool on_certificate_request(ConstByteView body, bool tls13);
  bool send_client_certificate(bool tls13, uint16_t* scheme);
  bool send_certificate_verify(uint16_t scheme, ConstByteView digest);

  // record input
  uint8_t rx_[tls::kRecordHeader + tls::kMaxRecordPayload + 64];
  uint32_t rx_length_ = 0;
  uint8_t tx_[tls::kRecordHeader + tls::kMaxPlaintext + 512];
  ByteBuffer handshake_data_;
  uint32_t handshake_pos_ = 0;   // bytes of handshake_data_ already processed
  bool pumping_ = false;
  bool reached_server_ = false;
  network::ByteRing in_, out_;
  bool peer_closed_ = false, sent_close_ = false;
};

}  // namespace network

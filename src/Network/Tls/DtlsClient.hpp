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

// A DTLS 1.2 client (RFC 6347) over any datagram transport: RDP's lossy UDP multitransport tunnel (Rdp/RdpMultitransport.hpp) secures
// itself with it. It shares the TLS 1.2 pieces of TlsSocket: the cipher suite table, the PRF and key derivation (Tls/TlsKeys.hpp), the
// ECDHE key exchange groups, and the checks of the server's Certificate and ServerKeyExchange signature (Tls/TlsCertificate.hpp).
//
// The record layer: the 13-byte DTLS header (type, version 0xFEFD, epoch, 48-bit sequence number, length); epoch 0 in the clear, epoch 1
// after ChangeCipherSpec with the suite's AEAD (AES-GCM with the explicit nonce epoch|sequence, RFC 5288 / 6347 4.1.2.1; ChaCha20-Poly1305
// with the nonce XORed with it, RFC 7905), the additional data being epoch|sequence|type|version|length. Records that fail to authenticate
// are dropped silently (4.1.2.7), and a sliding window of 64 sequence numbers drops replays (4.1.2.6). Several records may share a
// datagram, and none spans two.
//
// The handshake (4.2): ClientHello; a HelloVerifyRequest's cookie is echoed in a second ClientHello (the first and the HelloVerifyRequest
// are left out of the Finished hash); ServerHello, Certificate, ServerKeyExchange (ECDHE: X25519, P-256, P-384), CertificateRequest
// (answered with an empty Certificate), ServerHelloDone; then ClientKeyExchange, ChangeCipherSpec and Finished, and the server's
// ChangeCipherSpec and Finished. Handshake messages carry message_seq and may come in fragments (any order, overlapping), reassembled
// before use; this end fragments its own to fit max_datagram. Flights are sent again when the retransmission timer runs out (1 s, doubled
// up to 60 s; kMaxRetransmits times, then the handshake fails with Timeout) or when the server's previous flight comes again (4.2.4).
// Extended master secret (RFC 7627) and empty renegotiation_info are offered. Suites: ECDHE with ECDSA or RSA, AES-128/256-GCM and
// ChaCha20-Poly1305 (no CBC suites, no DTLS 1.0, no resumption, no client certificate).
#pragma once
#include "Network/Tls/TlsKeys.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace network {

// Where the client's datagrams go. False if one could not be sent now (it counts as lost).
class IDtlsTransport {
 public:
  virtual bool dtls_send(ConstByteView datagram) = 0;

 protected:
  ~IDtlsTransport() = default;
};

class DtlsClient {
 public:
  static constexpr uint32_t kInitialTimeoutMs = 1000, kMaxTimeoutMs = 60000, kMaxRetransmits = 7;
  static constexpr uint32_t kRecordHeader = 13, kHandshakeHeader = 12;
  static constexpr uint32_t kMaxHandshakeMessage = 64 * 1024;
  static constexpr uint32_t kMaxPendingMessages = 8;
  static constexpr uint64_t kMaxIncoming = 1u << 20;   // application data received and not taken

  // `max_datagram`: the largest datagram the transport carries (at least 256). config.random is required; config.verify_certificates and
  // trust work as for TlsSocket (with verification off, the caller compares server_certificate() with what it trusts).
  DtlsClient(allocators::IAllocator& allocator, const TlsConfig& config, IDtlsTransport& transport, uint32_t max_datagram);
  ~DtlsClient();
  DtlsClient(const DtlsClient&) = delete;
  DtlsClient& operator=(const DtlsClient&) = delete;

  // Sends the first ClientHello. False if it could not be made.
  [[nodiscard]] bool start(uint64_t now_ms);
  // A datagram from the server. False once the connection failed (error()).
  bool receive(ConstByteView datagram, uint64_t now_ms);
  // The retransmission timer. False once the connection failed.
  bool poll(uint64_t now_ms);

  bool handshake_complete() const { return state_ == State::Open; }
  bool failed() const { return state_ == State::Failed; }
  bool closed() const { return state_ == State::Closed; }
  TlsError error() const { return error_; }
  uint8_t alert_received() const { return alert_received_; }
  crypto::CertStatus certificate_status() const { return cert_status_; }
  const char* cipher_suite_name() const { return suite_ ? suite_->name : ""; }
  bool extended_master_secret() const { return ems_; }
  ConstByteView server_certificate() const { return leaf_.view(); }
  uint32_t retransmissions() const { return retransmissions_; }

  // The most application data one record (and so one send()) carries.
  uint32_t max_application_data() const;
  // Sends one record of application data. False if the handshake is not done, `data` is longer than max_application_data(), or the
  // transport refused it (the data is lost, as datagrams are).
  bool send(ConstByteView data);
  // The next record of application data received, appended to `out`; false if none.
  bool take(ByteBuffer* out);
  // Sends close_notify; nothing more is sent or taken.
  void close();

 private:
  enum class State : uint8_t { Idle, WaitServerHello, WaitServerHelloDone, WaitFinished, Open, Failed, Closed };
  struct Pending;     // a handshake message being reassembled
  struct Handshake;   // what the handshake keeps until it is done

  bool fail(TlsError error, uint8_t alert);
  bool send_client_hello();
  bool handle_record(uint8_t type, uint16_t epoch, uint64_t sequence, ByteView fragment, uint64_t now_ms);
  bool handle_handshake_fragment(ConstByteView data, uint64_t now_ms);
  bool handle_message(uint8_t type, ConstByteView body, ConstByteView whole, uint64_t now_ms);
  bool on_hello_verify_request(ConstByteView body, uint64_t now_ms);
  bool on_server_hello(ConstByteView body);
  bool on_certificate(ConstByteView body);
  bool on_server_key_exchange(ConstByteView body);
  bool on_server_hello_done(uint64_t now_ms);
  bool on_finished(ConstByteView body);
  // Adds a handshake message (with the DTLS header written for it) to the transcript and the flight. `epoch1`: sent after
  // ChangeCipherSpec.
  bool queue_message(uint8_t type, ConstByteView body, bool epoch1);
  bool queue_change_cipher_spec();
  bool send_flight(uint64_t now_ms);
  // Appends one sealed record to `datagram` (flushing it first when the record does not fit).
  bool emit_record(ByteBuffer* datagram, uint8_t type, bool epoch1, ConstByteView plain);
  bool flush_datagram(ByteBuffer* datagram);
  bool seal(uint8_t type, uint16_t epoch, uint64_t sequence, ConstByteView plain, ByteBuffer* out);
  bool open(uint8_t type, uint16_t epoch, uint64_t sequence, ByteView fragment, ConstByteView* plain);
  bool replayed(uint64_t sequence) const;
  void mark_received(uint64_t sequence);
  bool derive_keys();

  allocators::IAllocator& allocator_;
  TlsConfig config_;
  IDtlsTransport& transport_;
  uint32_t max_datagram_;
  State state_ = State::Idle;
  TlsError error_ = TlsError::None;
  uint8_t alert_received_ = 0;
  crypto::CertStatus cert_status_ = crypto::CertStatus::Ok;
  const tls::CipherSuite* suite_ = nullptr;
  bool ems_ = false;
  UniquePointer<Handshake> hs_;
  ByteBuffer leaf_;
  ByteBuffer incoming_;   // [u32 length][data] records of application data
  uint64_t incoming_read_ = 0;

  // record layer
  uint16_t write_epoch_ = 0, read_epoch_ = 0;
  uint64_t write_sequence_[2] = {0, 0};
  uint64_t read_highest_ = 0, read_window_ = 0;   // the replay window of the read epoch (bit i: highest - i seen)
  bool read_any_ = false;
  crypto::AesGcm write_gcm_, read_gcm_;
  crypto::ChaCha20Poly1305 write_chacha_, read_chacha_;
  uint8_t write_iv_[12] = {}, read_iv_[12] = {};
  bool keys_ready_ = false;

  // flights and the timer
  ByteBuffer flight_;      // [u8 kind][u32 length][bytes]: kind 0 handshake (epoch 0), 1 ChangeCipherSpec, 2 handshake (epoch 1)
  uint64_t timer_due_ms_ = 0;
  uint32_t timeout_ms_ = kInitialTimeoutMs;
  uint32_t attempts_ = 0, retransmissions_ = 0;
  uint64_t last_resend_ms_ = 0;
  uint16_t send_message_seq_ = 0, receive_message_seq_ = 0;
};

}  // namespace network

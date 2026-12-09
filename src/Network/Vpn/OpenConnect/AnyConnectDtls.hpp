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

// The DTLS client of the AnyConnect data channel (RFC 6347 records and handshake), in the two forms the servers use:
//
//   Resume  - Cisco's legacy DTLS: an abbreviated handshake (RFC 5246 7.3) that resumes a session neither side ever negotiated: the
//             client made up the master secret and sent it in X-DTLS-Master-Secret over HTTPS, the server named the session in
//             X-DTLS-Session-ID and the suite in X-DTLS-CipherSuite (or X-DTLS12-CipherSuite). Version 0x0100 is the pre-standard
//             "DTLS 0.9" of Cisco ASA and OpenSSL's DTLS1_BAD_VER: DTLS 1.0 with the TLS 1.0 PRF (MD5 and SHA-1), handshake messages hashed
//             without their DTLS header, and a ChangeCipherSpec that carries (and uses up) a handshake message sequence number.
//             Version 0xFEFD is DTLS 1.2.
//   Psk     - ocserv's PSK-NEGOTIATE: a full DTLS 1.2 handshake with plain PSK key exchange (RFC 4279), identity "psk", the key being
//             32 bytes exported from the HTTPS session (RFC 5705, "EXPORTER-openconnect-psk"); the ClientHello's session id carries
//             X-DTLS-App-ID so that the server finds the session. Extended master secret (RFC 7627) when the server agrees.
//
// Records: AES-CBC with HMAC-SHA1/SHA-256 (explicit IV) or AES-GCM (RFC 5288); a 64-record replay window (RFC 6347 4.1.2.6); records
// that fail authentication are dropped. Handshake flights are retransmitted with a doubling timer, and a retransmitted server flight is
// answered with ours again.
#pragma once
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::anyconnect {

// Where the DTLS client's datagrams go and its application data comes out.
class IDtlsTransport {
 public:
  virtual bool send_datagram(ConstByteView datagram) = 0;
  virtual void deliver(ConstByteView application_data) = 0;

 protected:
  IDtlsTransport() = default;
  ~IDtlsTransport() = default;
};

struct DtlsSuiteInfo {
  uint16_t id;
  const char* name;              // as AnyConnect headers name it (OpenSSL's names)
  bool gcm;
  uint8_t key_bytes;
  crypto::HashKind mac;          // CBC: the record HMAC
  crypto::HashKind prf;          // DTLS 1.2: the PRF and Finished hash
  bool psk;                      // a PSK suite (PSK-NEGOTIATE)
  bool dtls09;                   // usable with DTLS 0.9
};
// The suite of that name (as in X-DTLS-CipherSuite / X-DTLS12-CipherSuite), or null.
const DtlsSuiteInfo* find_dtls_suite(StringView name);
const DtlsSuiteInfo* find_dtls_suite(uint16_t id);

class DtlsClient {
 public:
  enum class Mode : uint8_t { Resume, Psk };
  enum class State : uint8_t { Idle, Handshaking, Established, Failed, Closed };
  static constexpr uint16_t kDtls09 = 0x0100, kDtls12 = 0xFEFD;

  struct Config {
    Mode mode = Mode::Resume;
    uint16_t version = kDtls12;
    uint16_t suite = 0;                  // Resume: the suite the server chose
    uint8_t master_secret[48] = {};      // Resume
    uint8_t session_id[32] = {};         // Resume: X-DTLS-Session-ID; Psk: X-DTLS-App-ID
    uint32_t session_id_length = 0;
    uint8_t psk[32] = {};                // Psk
  };

  DtlsClient(crypto::IRandom& random, IDtlsTransport& transport, allocators::IAllocator& allocator);
  ~DtlsClient();
  DtlsClient(const DtlsClient&) = delete;
  DtlsClient& operator=(const DtlsClient&) = delete;

  // Sends the ClientHello. False (and Failed) for a configuration that cannot work (an unknown suite, a suite the version lacks).
  [[nodiscard]] bool start(const Config& config, uint64_t now_ms);
  // A datagram from the server: handshake progress, or application data passed to the transport's deliver().
  void receive(ConstByteView datagram, uint64_t now_ms);
  // Retransmits the last flight when its timer runs out.
  void tick(uint64_t now_ms);
  // Sends `data` as one application-data record. False if not Established or the transport refused it.
  bool send_application(ConstByteView data);
  // Sends a close_notify alert (when Established) and becomes Closed.
  void close();

  State state() const { return state_; }
  const char* failure() const { return failure_; }
  // The bytes a record adds to what it carries at most (header, IV or nonce, MAC or tag, padding).
  uint32_t overhead() const;
  const DtlsSuiteInfo* suite() const { return suite_; }
  uint16_t version() const { return config_.version; }
  bool extended_master_secret() const { return ems_; }
  uint64_t records_dropped() const { return dropped_; }
  uint64_t replays_dropped() const { return replays_; }

 private:
  struct Direction {
    crypto::Aes aes;
    crypto::AesGcm gcm;
    uint8_t mac_key[48] = {};
    uint8_t salt[4] = {};
    bool active = false;
  };
  enum class Wait : uint8_t { ServerHello, ServerHelloDone, ChangeCipherSpec, Finished, Done };

  bool fail(const char* why, uint8_t alert);
  bool send_client_hello();
  bool send_record(uint8_t type, ConstByteView payload, ByteBuffer* flight);
  bool add_handshake(uint8_t type, ConstByteView body, ByteBuffer* flight);
  void add_transcript(uint8_t type, uint16_t sequence, ConstByteView body);
  void transcript_digest(uint8_t* out, uint32_t* length) const;
  bool finished_data(const char* label, uint8_t out[12]) const;
  void prf(ConstByteView secret, const char* label, ConstByteView seed1, ConstByteView seed2, ByteView out) const;
  bool derive_keys();
  bool send_final_flight();
  void handle_record(uint8_t type, uint16_t epoch, uint64_t sequence, ConstByteView fragment, uint64_t now_ms, bool* resent);
  void handle_handshake(ConstByteView body, bool* resent);
  bool handle_message(uint8_t type, uint16_t sequence, ConstByteView body);
  bool on_server_hello(ConstByteView body);
  bool on_hello_verify(ConstByteView body);
  bool on_server_finished(ConstByteView body);
  bool seal(uint8_t type, ConstByteView plain, uint64_t sequence, ByteBuffer* out);
  bool open(uint8_t type, uint16_t version, uint16_t epoch, uint64_t sequence, ConstByteView fragment, ByteBuffer* plain);
  bool replay_check(uint64_t sequence) const;
  void replay_accept(uint64_t sequence);
  void resend(uint64_t now_ms);
  void wipe();

  crypto::IRandom& random_;
  IDtlsTransport& transport_;
  allocators::IAllocator& allocator_;
  Config config_;
  const DtlsSuiteInfo* suite_ = nullptr;
  State state_ = State::Idle;
  Wait wait_ = Wait::ServerHello;
  const char* failure_ = "";
  uint8_t client_random_[32] = {}, server_random_[32] = {}, master_[48] = {};
  uint8_t cookie_[255] = {};
  uint32_t cookie_length_ = 0;
  bool ems_offered_ = false, ems_ = false, reneg_offered_ = false;
  // record layer
  uint16_t write_epoch_ = 0, read_epoch_ = 0;
  uint64_t write_sequence_[2] = {};
  Direction write_, read_;
  uint64_t window_top_ = 0, window_bits_ = 0;
  bool window_seen_ = false;
  // handshake
  uint16_t send_message_seq_ = 0, receive_message_seq_ = 0;
  ByteBuffer transcript_, reassembly_, have_, flight_, scratch_;
  uint8_t fragment_type_ = 0;
  uint32_t fragment_length_ = 0;
  bool reassembling_ = false;
  uint64_t retransmit_at_ = 0, timeout_ms_ = 1000, now_ms_ = 0;
  uint64_t dropped_ = 0, replays_ = 0;
};

}  // namespace network::vpn::anyconnect

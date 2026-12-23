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

// HDCP 2.x through the GSC (docs/Hardware/Intel/GuCHuC.GscServices.md 2): the transmitter's side of the firmware conversation. The GSC
// holds the transmitter keys and computes every cryptographic value; the display driver carries the HDCP messages between the sink
// (DDC/AUX) and the calls below, in the order of the HDCP 2.x transmitter state machine (2.2):
//   initiate_session -> verify_receiver_cert -> verify_h_prime -> store_pairing_info (when km was not stored) -> initiate_locality_check /
//   verify_l_prime (repeated up to the HDCP limit) -> get_session_key -> [repeaters: verify_repeater, verify_m_prime] ->
//   enable_authentication; close_session on disable or failure.
//
// The messages are the same on display version 14 and later (GSC, client 18, through UcHdcpGscTransport) and before (the CSME through the
// mei HDCP driver: an IUcHdcpTransport the platform's mei component implements, integration request R9).
//
// Threads: UcHdcp serialises its calls with one mutex (one request buffer); the GSC transport is also serialised by UcGsc.
#pragma once
#include <stdint.h>
#include "Crypto/Random.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

inline constexpr uint8_t kGscClientHdcp = 18;
inline constexpr uint32_t kHdcpApiVersion = 0x00010000;
inline constexpr uint32_t kHdcpHeaderBytes = 16, kHdcpPortBytes = 4;
inline constexpr uint32_t kHdcpMaxMessageBytes = 4096 - kGscHeaderBytes;   // 2.1
inline constexpr uint32_t kHdcpGscAttempts = 20;                           // 2.1: "pending" resubmissions

// Command ids (2.2).
inline constexpr uint32_t kHdcpInitiateSession = 0x31000, kHdcpVerifyReceiverCert = 0x31001, kHdcpSendHPrime = 0x31002,
                          kHdcpSendPairingInfo = 0x31003, kHdcpInitLocalityCheck = 0x31004, kHdcpValidateLocality = 0x31005,
                          kHdcpGetSessionKey = 0x31006, kHdcpEnableAuth = 0x31007, kHdcpVerifyRepeater = 0x31008,
                          kHdcpRepeaterStreamManagement = 0x31009, kHdcpCloseSession = 0x3100A;

// Field sizes (2.2).
inline constexpr uint32_t kHdcpRtxBytes = 8, kHdcpCapsBytes = 3, kHdcpCertBytes = 522, kHdcpRrxBytes = 8, kHdcpEkpubKmBytes = 128,
                          kHdcpEkhKmBytes = 16, kHdcpMBytes = 16, kHdcpHPrimeBytes = 32, kHdcpRnBytes = 8, kHdcpLPrimeBytes = 32,
                          kHdcpEdkeyKsBytes = 16, kHdcpRivBytes = 8, kHdcpRxInfoBytes = 2, kHdcpSeqNumBytes = 3, kHdcpVHalfBytes = 16,
                          kHdcpReceiverIdBytes = 5, kHdcpMaxReceivers = 31, kHdcpMPrimeBytes = 32;

// Status codes (2.3).
inline constexpr uint32_t kHdcpStatusSuccess = 0, kHdcpStatusInternal = 0x1000, kHdcpStatusUnknown = 0x1001, kHdcpStatusWrongApi = 0x1002,
                          kHdcpStatusInvalidFunction = 0x1003, kHdcpStatusInvalidLength = 0x1004, kHdcpStatusInvalidParams = 0x1005,
                          kHdcpStatusAuthFailed = 0x1006, kHdcpStatusCertFailed = 0x6006, kHdcpStatusRevoked = 0x6007,
                          kHdcpStatusHPrimeMismatch = 0x6008, kHdcpStatusTopologyTooLarge = 0x600A, kHdcpStatusVPrimeMismatch = 0x600B,
                          kHdcpStatusLPrimeMismatch = 0x600C, kHdcpStatusLocalityExhausted = 0x6015, kHdcpStatusInvalidPort = 0x603A,
                          kHdcpStatusNotIntegratedPort = 0x603C, kHdcpStatusSinkNotCapable = 0x6041, kHdcpStatusInvalidStreamCount = 0x6042;
// The name of a status the document lists; "HDCP error" for the rest of 0x6000..0x6042, "unknown" otherwise.
const char* uc_hdcp_firmware_status_name(uint32_t status);

enum class UcHdcpProtocol : uint8_t { Hdmi = 1, DisplayPort = 2 };
enum class UcHdcpTranscoder : uint8_t { A, B, C, D, Edp, Dsi0, Dsi1 };

// The 4-byte port id (2.2).
struct UcHdcpPort {
  uint8_t type = 1;             // 1: integrated
  uint8_t physical_port = 0;    // the DDI index, before display version 12 only
  uint8_t transcoder = 0;       // display version 12 and later only
};
UcHdcpPort uc_hdcp_port(uint8_t display_version, uint8_t ddi_index, UcHdcpTranscoder transcoder);

// A whole request: header (length = port + data), port, data. False if it does not fit.
[[nodiscard]] bool uc_hdcp_write_request(ByteWriter& out, uint32_t command, const UcHdcpPort& port, ConstByteView data);
struct UcHdcpReply {
  uint32_t api = 0, command = 0, status = 0, length = 0;
  UcHdcpPort port;
  ConstByteView data;           // what follows the port
};
// False if `bytes` is shorter than header and port, or `length` does not cover the port or runs past `bytes`.
[[nodiscard]] bool uc_hdcp_read_reply(ConstByteView bytes, UcHdcpReply* out);

enum class UcHdcpStatus : uint8_t {
  Ok,
  NotReady,         // GSC firmware or its proxy not running; the mei component is not bound
  TransportError,   // the GSC or mei exchange failed
  Pending,          // still "pending" after the resubmissions
  BadReply,         // header, command id or length not what the request asks for
  FirmwareStatus,   // the firmware answered a non-zero status (last_firmware_status())
  BadArgument,      // a field of the wrong size, too many receivers or streams
  OutOfMemory,
};
const char* uc_hdcp_status_name(UcHdcpStatus status);

class IUcHdcpTransport {
 public:
  // One request and its reply; `reply_bytes` gets the reply's length.
  [[nodiscard]] virtual UcHdcpStatus exchange(ConstByteView request, ByteView reply, uint32_t* reply_bytes) = 0;

 protected:
  ~IUcHdcpTransport() = default;
};

// 2.1: GSC client 18, a new random host session handle per message (client bits 63:56 zero), input at offset 0 and output at 4096 of the
// GSC's message buffer, "pending" resubmitted up to 20 times 50 ms apart. Needs the GSC firmware loaded and its proxy running.
class UcHdcpGscTransport final : public IUcHdcpTransport {
 public:
  UcHdcpGscTransport(UcGsc& gsc, crypto::IRandom& random) : gsc_(gsc), random_(random) {}
  [[nodiscard]] UcHdcpStatus exchange(ConstByteView request, ByteView reply, uint32_t* reply_bytes) override;

 private:
  UcGsc& gsc_;
  crypto::IRandom& random_;
};

struct UcHdcpAkeInit {
  uint8_t r_tx[kHdcpRtxBytes] = {};
  uint8_t tx_caps[kHdcpCapsBytes] = {};
};
struct UcHdcpKm {
  bool km_stored = false;                        // the receiver knows km: send AKE_Stored_km with e_kh_km and m
  uint8_t e_kpub_km[kHdcpEkpubKmBytes] = {};     // !km_stored: AKE_No_Stored_km
  uint8_t e_kh_km[kHdcpEkhKmBytes] = {};         // km_stored
  uint8_t m[kHdcpMBytes] = {};                   // km_stored
};
struct UcHdcpSessionKey {
  uint8_t e_dkey_ks[kHdcpEdkeyKsBytes] = {};
  uint8_t r_iv[kHdcpRivBytes] = {};
};
struct UcHdcpRepeaterAck {
  bool content_type_supported = false;
  uint8_t v_low[kHdcpVHalfBytes] = {};
};
struct UcHdcpStream {
  uint8_t stream_id = 0, type = 0;
};

class UcHdcp {
 public:
  explicit UcHdcp(IUcHdcpTransport& transport) : transport_(transport) {}
  UcHdcp(const UcHdcp&) = delete;
  UcHdcp& operator=(const UcHdcp&) = delete;

  [[nodiscard]] UcHdcpStatus initiate_session(const UcHdcpPort& port, UcHdcpProtocol protocol, UcHdcpAkeInit* out);
  // `certificate` 522 bytes, `r_rx` 8, `rx_caps` 3.
  [[nodiscard]] UcHdcpStatus verify_receiver_cert(const UcHdcpPort& port, ConstByteView certificate, ConstByteView r_rx, ConstByteView rx_caps,
                                                  UcHdcpKm* out);
  [[nodiscard]] UcHdcpStatus verify_h_prime(const UcHdcpPort& port, ConstByteView h_prime);
  [[nodiscard]] UcHdcpStatus store_pairing_info(const UcHdcpPort& port, ConstByteView e_kh_km);
  [[nodiscard]] UcHdcpStatus initiate_locality_check(const UcHdcpPort& port, uint8_t (&r_n)[kHdcpRnBytes]);
  [[nodiscard]] UcHdcpStatus verify_l_prime(const UcHdcpPort& port, ConstByteView l_prime);
  [[nodiscard]] UcHdcpStatus get_session_key(const UcHdcpPort& port, UcHdcpSessionKey* out);
  // `receiver_ids`: 5 bytes per downstream receiver, at most 31 (the request always carries room for 31, the rest zero).
  [[nodiscard]] UcHdcpStatus verify_repeater(const UcHdcpPort& port, ConstByteView rx_info, ConstByteView seq_num_v, ConstByteView v_prime_high,
                                             ConstByteView receiver_ids, UcHdcpRepeaterAck* out);
  [[nodiscard]] UcHdcpStatus verify_m_prime(const UcHdcpPort& port, ConstByteView seq_num_m, ConstByteView m_prime, ArrayView<const UcHdcpStream> streams);
  [[nodiscard]] UcHdcpStatus enable_authentication(const UcHdcpPort& port, uint8_t stream_type);
  [[nodiscard]] UcHdcpStatus close_session(const UcHdcpPort& port);

  // The firmware's status of the last request that got a reply (0 when it succeeded).
  uint32_t last_firmware_status();

 private:
  // Sends `command` with `data` after the port and checks the reply: same API and command, status 0, and a length of the port plus one of
  // `reply_sizes`. `out` gets the reply's data.
  [[nodiscard]] UcHdcpStatus call_locked(uint32_t command, const UcHdcpPort& port, ConstByteView data, ArrayView<const uint32_t> reply_sizes,
                                         ConstByteView* out);

  IUcHdcpTransport& transport_;
  kernel::Mutex mutex_;
  uint32_t last_status_ = 0;
  uint8_t request_[kHdcpMaxMessageBytes] = {};
  uint8_t reply_[kHdcpMaxMessageBytes] = {};
  uint8_t data_[kHdcpMaxMessageBytes] = {};
};

}  // namespace hardware::intel_uc

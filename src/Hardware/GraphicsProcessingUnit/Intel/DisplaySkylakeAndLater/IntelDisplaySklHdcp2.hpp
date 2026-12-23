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

// HDCP 2.2 / 2.3 (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.14, 12.14.1, 12.14.3).
//
// The authentication itself runs in firmware (the ME's HDCP client before version 14, the GSC firmware from 14); the driver relays
// messages between the receiver and the firmware and then switches the link encryption on. Layers, from the bottom:
//
//   IHdcp2Firmware                 one request and its reply. IntelDisplaySklHdcp2MeFirmware sends them through the ME's HDCP client
//                                  (IMeiHdcpClient, the MEI bus driver's); IntelDisplaySklHdcp2GscFirmware wraps them in the GSC
//                                  memory header (HECI address 18, marker 0xA578875A, a random host session id) and submits them
//                                  through the media GT (IGscHeciSubmit, the GuC/HuC unit's), resending a "pending" reply with its
//                                  handle up to 20 times, 50 ms apart (GuCHuC.md 8.12)
//   hdcp2fw::*                     the 16-byte command header, the port id and the eleven commands of the table in 12.14.3
//   IHdcp2Sink                     the receiver's messages: DPCD 0x69000 (IntelDisplaySklHdcp2DpSink) or the HDMI DDC at 0x3A
//                                  (IntelDisplaySklHdcp2HdmiSink); message ids, sizes, offsets and time-outs are the HDCP 2.2
//                                  specification's (the document defers to it; the status file lists them)
//   IntelDisplaySklHdcp2           the sequence of 12.14.3: AKE, locality check (3 tries), session key, stream type, the repeater
//                                  (receiver ID list, seq_num_V, V, stream management with seq_num_M), Enable auth, the 200 ms wait
//                                  after SKE, the link encryption, the MST stream selects with their type check, three attempts
//                                  with Close session between them; the 500 ms link check with the topology re-run; the disable
//
// Thread context only (the waits sleep, up to 3 s for a repeater's receiver ID list). One object serves every unit; its mutex covers
// each call, and the message buffers are members so that the kernel stack stays small.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

// ------------------------------------------------------------------ the receiver's messages (HDCP 2.2 specification)
namespace hdcp2msg {
inline constexpr uint8_t kAkeInit = 2, kAkeSendCert = 3, kAkeNoStoredKm = 4, kAkeStoredKm = 5, kAkeSendHPrime = 7,
                         kAkeSendPairingInfo = 8, kLcInit = 9, kLcSendLPrime = 10, kSkeSendEks = 11, kRepeaterAuthSendReceiverIdList = 12,
                         kRepeaterAuthSendAck = 15, kRepeaterAuthStreamManage = 16, kRepeaterAuthStreamReady = 17;
// Sizes with the id byte.
inline constexpr uint32_t kAkeInitSize = 12, kAkeSendCertSize = 534, kAkeNoStoredKmSize = 129, kAkeStoredKmSize = 33,
                          kAkeSendHPrimeSize = 33, kAkeSendPairingInfoSize = 17, kLcInitSize = 9, kLcSendLPrimeSize = 33,
                          kSkeSendEksSize = 25, kRepeaterAuthSendAckSize = 17, kRepeaterAuthStreamReadySize = 33;
inline constexpr uint32_t kCertBytes = 522, kRBytes = 8, kCapsBytes = 3, kEkpubKmBytes = 128, kEkhKmBytes = 16, kMBytes = 16,
                          kHPrimeBytes = 32, kLPrimeBytes = 32, kEdkeyKsBytes = 16, kRivBytes = 8, kVPrimeBytes = 16, kVBytes = 16,
                          kMPrimeBytes = 32, kReceiverIdBytes = 5, kSeqNumBytes = 3;
inline constexpr uint32_t kMaxDevices = 31, kMaxStreams = 63;
// RepeaterAuth_Send_ReceiverID_List: id, RxInfo (2), seq_num_V (3), V' (16), then 5 bytes per receiver.
inline constexpr uint32_t kReceiverIdListHeader = 1 + 2 + kSeqNumBytes + kVPrimeBytes;
inline constexpr uint32_t kReceiverIdListMax = kReceiverIdListHeader + kMaxDevices * kReceiverIdBytes;
// RepeaterAuth_Stream_Manage: id, seq_num_M (3), k (2), k x {stream id, type}.
inline constexpr uint32_t stream_manage_size(uint32_t k) { return 1 + kSeqNumBytes + 2 + 2 * k; }
inline constexpr uint32_t kSeqNumMax = 0xFFFFFF;
// RxCaps: byte 0 version 2; byte 2 bit 1 HDCP capable (DP), bit 0 repeater.
inline constexpr uint8_t kRxCapsVersion = 0x02, kRxCapsCapable = 1u << 1, kRxCapsRepeater = 1u << 0;
// Message time-outs (µs).
inline constexpr uint64_t kCertTimeoutUs = 100'000, kHPrimeNoStoredTimeoutUs = 1'000'000, kHPrimeStoredTimeoutUs = 200'000,
                          kPairingTimeoutUs = 200'000, kLPrimeDpTimeoutUs = 16'000, kLPrimeHdmiTimeoutUs = 20'000,
                          kReceiverIdListTimeoutUs = 3'000'000, kStreamReadyTimeoutUs = 100'000;
}  // namespace hdcp2msg

namespace hdcp2dp {
inline constexpr uint32_t kRtx = 0x69000, kTxCaps = 0x69008, kCertRx = 0x6900B, kRrx = 0x69215, kRxCaps = 0x6921D, kEkpubKm = 0x69220,
                          kEkhKmWrite = 0x692A0, kM = 0x692B0, kHPrime = 0x692C0, kEkhKmRead = 0x692E0, kRn = 0x692F0, kLPrime = 0x692F8,
                          kEdkeyKs = 0x69318, kRiv = 0x69328, kRxInfo = 0x69330, kSeqNumV = 0x69332, kVPrime = 0x69335,
                          kReceiverIdList = 0x69345, kV = 0x693E0, kSeqNumM = 0x693F0, kK = 0x693F3, kStreamIdType = 0x693F5,
                          kMPrime = 0x69473, kRxStatus = 0x69493, kStreamType = 0x69494;
inline constexpr uint8_t kRxStatusHPrimeAvailable = 1u << 0, kRxStatusPairingAvailable = 1u << 1, kRxStatusReady = 1u << 2,
                         kRxStatusReauthRequest = 1u << 3, kRxStatusLinkFailure = 1u << 4;
inline constexpr uint64_t kPollUs = 5'000;
}  // namespace hdcp2dp

namespace hdcp2hdmi {
inline constexpr uint8_t kAddress = 0x3A;
inline constexpr uint8_t kVersion = 0x50, kWriteMessage = 0x60, kRxStatus = 0x70, kReadMessage = 0x80;
inline constexpr uint8_t kVersionHdcp22 = 1u << 2;
// RxStatus (2 bytes, little-endian): message size [9:0], READY 10, REAUTH_REQ 11.
inline constexpr uint16_t kRxStatusSizeMask = 0x3FF, kRxStatusReady = 1u << 10, kRxStatusReauthRequest = 1u << 11;
inline constexpr uint64_t kPollUs = 1'000;
}  // namespace hdcp2hdmi

// RxInfo of a repeater (big-endian): depth [11:9], device count [8:4], max devices exceeded 3, max cascade exceeded 2, an HDCP 2.0
// repeater downstream 1, an HDCP 1.x device downstream 0.
struct Hdcp2RxInfo {
  uint8_t depth = 0, device_count = 0;
  bool max_devices_exceeded = false, max_cascade_exceeded = false, hdcp20_repeater_downstream = false, hdcp1_device_downstream = false;
};
[[nodiscard]] Hdcp2RxInfo hdcp2_rx_info(const uint8_t (&rx_info)[2]);

struct Hdcp2RxStatus {
  bool reauth_request = false, link_failure = false, ready = false;
};

class IHdcp2Sink {
 public:
  virtual bool hdmi() const = 0;
  // HDCP 2.2 at all (DP: RxCaps version 2 with the capable bit; HDMI: HDCP2Version bit 2), and a repeater when the receiver says so
  // here (DP; HDMI learns it from AKE_Send_Cert).
  [[nodiscard]] virtual bool read_caps(bool* capable, bool* repeater) = 0;
  // `message` starts with its id byte.
  [[nodiscard]] virtual HdcpStatus write_message(ConstByteView message) = 0;
  // Message `id` into `out` (the id byte first), within `timeout_us`; `*size` the bytes it has. Timeout when it did not come.
  [[nodiscard]] virtual HdcpStatus read_message(uint8_t id, ByteView out, uint64_t timeout_us, uint64_t* size) = 0;
  // DP: the content stream type at 0x69494. HDMI carries it in the firmware's Enable auth: nothing to do.
  [[nodiscard]] virtual bool write_stream_type(uint8_t type) = 0;
  [[nodiscard]] virtual bool read_rx_status(Hdcp2RxStatus* status) = 0;

 protected:
  IHdcp2Sink() = default;
  ~IHdcp2Sink() = default;
};

class IntelDisplaySklHdcp2DpSink final : public IHdcp2Sink {
 public:
  IntelDisplaySklHdcp2DpSink(IDpcdAux& aux, driver::ITimeSource& time) : aux_(aux), time_(time) {}
  bool hdmi() const override { return false; }
  bool read_caps(bool* capable, bool* repeater) override;
  HdcpStatus write_message(ConstByteView message) override;
  HdcpStatus read_message(uint8_t id, ByteView out, uint64_t timeout_us, uint64_t* size) override;
  bool write_stream_type(uint8_t type) override;
  bool read_rx_status(Hdcp2RxStatus* status) override;

 private:
  [[nodiscard]] HdcpStatus wait_status(uint8_t bit, uint64_t timeout_us);
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
};

class IntelDisplaySklHdcp2HdmiSink final : public IHdcp2Sink {
 public:
  IntelDisplaySklHdcp2HdmiSink(II2cBus& ddc, driver::ITimeSource& time) : ddc_(ddc), time_(time) {}
  bool hdmi() const override { return true; }
  bool read_caps(bool* capable, bool* repeater) override;
  HdcpStatus write_message(ConstByteView message) override;
  HdcpStatus read_message(uint8_t id, ByteView out, uint64_t timeout_us, uint64_t* size) override;
  bool write_stream_type(uint8_t) override { return true; }
  bool read_rx_status(Hdcp2RxStatus* status) override;

 private:
  [[nodiscard]] bool read(uint8_t offset, ByteView out);
  [[nodiscard]] bool read_status_word(uint16_t* word);
  II2cBus& ddc_;
  driver::ITimeSource& time_;
  uint8_t write_buffer_[1 + hdcp2msg::kAkeNoStoredKmSize] = {};
};

// ------------------------------------------------------------------ the firmware
class IHdcp2Firmware {
 public:
  // The ME HDCP client is connected (before 14), or the GSC firmware is loaded with its proxy set up (14+).
  virtual bool ready() const = 0;
  // One request and its reply; false when the transport failed (no reply). `*reply_size` the bytes of `reply` filled.
  [[nodiscard]] virtual bool exchange(ConstByteView request, ByteView reply, uint64_t* reply_size) = 0;

 protected:
  IHdcp2Firmware() = default;
  ~IHdcp2Firmware() = default;
};

// The MEI bus driver's HDCP client (before version 14).
class IMeiHdcpClient {
 public:
  virtual bool connected() const = 0;
  [[nodiscard]] virtual bool send(ConstByteView message) = 0;
  [[nodiscard]] virtual bool receive(ByteView out, uint64_t* size) = 0;

 protected:
  IMeiHdcpClient() = default;
  ~IMeiHdcpClient() = default;
};

class IntelDisplaySklHdcp2MeFirmware final : public IHdcp2Firmware {
 public:
  explicit IntelDisplaySklHdcp2MeFirmware(IMeiHdcpClient& client) : client_(client) {}
  bool ready() const override { return client_.connected(); }
  bool exchange(ConstByteView request, ByteView reply, uint64_t* reply_size) override;

 private:
  IMeiHdcpClient& client_;
};

// The GuC/HuC unit's GSC submission: a GSC_HECI_CMD_PKT on the GSC command streamer with these buffers, waited for (1 s).
class IGscHeciSubmit {
 public:
  virtual bool proxy_ready() const = 0;
  [[nodiscard]] virtual bool submit(ConstByteView in, ByteView out) = 0;

 protected:
  IGscHeciSubmit() = default;
  ~IGscHeciSubmit() = default;
};

namespace gschdr {
inline constexpr uint32_t kSize = 36;
inline constexpr uint32_t kValidityMarker = 0xA578875Au;
inline constexpr uint8_t kClientHdcp = 18;
inline constexpr uint16_t kHeaderVersion = 1;
inline constexpr uint32_t kFlagPending = 1u << 0;
inline constexpr uint32_t kMarker = 0, kClient = 4, kVersion = 6, kHostSession = 8, kGscHandle = 16, kMessageSize = 24, kFlags = 28,
                          kStatus = 32;
}  // namespace gschdr

class IntelDisplaySklHdcp2GscFirmware final : public IHdcp2Firmware {
 public:
  static constexpr uint32_t kPendingRetries = 20;
  static constexpr uint64_t kPendingDelayUs = 50'000;
  static constexpr uint32_t kMaxRequest = 600, kMaxReply = 256;

  IntelDisplaySklHdcp2GscFirmware(IGscHeciSubmit& gsc, driver::ITimeSource& time, IHdcpRandom& random)
      : gsc_(gsc), time_(time), random_(random) {}
  bool ready() const override { return gsc_.proxy_ready(); }
  bool exchange(ConstByteView request, ByteView reply, uint64_t* reply_size) override;

 private:
  IGscHeciSubmit& gsc_;
  driver::ITimeSource& time_;
  IHdcpRandom& random_;
  kernel::Mutex lock_;
  uint8_t in_[gschdr::kSize + kMaxRequest] = {};
  uint8_t out_[gschdr::kSize + kMaxReply] = {};
};

namespace hdcp2fw {
inline constexpr uint32_t kApiVersion = 0x00010000;
inline constexpr uint32_t kHeaderSize = 16, kPortIdSize = 4, kPrefix = kHeaderSize + kPortIdSize;
inline constexpr uint32_t kInitiateSession = 0x31000, kVerifyReceiverCert = 0x31001, kAkeSendHPrime = 0x31002, kSendPairingInfo = 0x31003,
                          kInitLocalityCheck = 0x31004, kValidateLocality = 0x31005, kGetSessionKey = 0x31006, kEnableAuth = 0x31007,
                          kVerifyRepeater = 0x31008, kRepeaterAuthStreamRequest = 0x31009, kCloseSession = 0x3100A;
inline constexpr uint8_t kPortTypeIntegrated = 1;
inline constexpr uint8_t kProtocolHdmi = 1, kProtocolDp = 2;
inline constexpr uint32_t kReceiverIdsBytes = 155;   // the Verify repeater request's fixed field
inline constexpr uint32_t kMaxRequest = 600, kMaxReply = 256;
}  // namespace hdcp2fw

struct Hdcp2PortId {
  uint8_t type = hdcp2fw::kPortTypeIntegrated;
  uint8_t physical_port = 0;   // before 12: DDI B-F = 1-5, DDI A = 7
  uint8_t transcoder = 0;      // 12+: A-D = 0x10-0x13
};
[[nodiscard]] bool hdcp2_port_id(const DisplayInfo& info, uint8_t port, uint8_t transcoder, Hdcp2PortId* out);

// ------------------------------------------------------------------ the transmitter
struct Hdcp2Stream {
  uint8_t transcoder = 0, pipe = 0;
  uint8_t stream_id = 0;        // the stream id of RepeaterAuth_Stream_Manage (the MST VC payload id; 0 for SST)
};

struct Hdcp2Link {
  uint8_t port = 0, transcoder = 0;
  bool hdmi = false, edp = false, mst = false;
  uint8_t content_type = 0;                 // 0 or 1
  ArrayView<const Hdcp2Stream> streams;     // MST: the link's streams (each gets its stream select); SST: empty
  ArrayView<const HdcpKsv> revoked;         // revoked receiver ids (SRM)
};

class IntelDisplaySklHdcp2 {
 public:
  static constexpr uint32_t kAttempts = 3, kLocalityTries = 3;
  static constexpr uint64_t kSkeToSignallingUs = 200'000, kEncryptTimeoutUs = 50'000, kStreamTimeoutUs = 50'000,
                            kSignallingOffDelayUs = 6;

  IntelDisplaySklHdcp2(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IHdcp2Firmware* firmware)
      : r_(registers), time_(time), info_(info), fw_(firmware) {}

  // The whole of 12.14.3 steps 1-11 (three attempts, Close session between them).
  [[nodiscard]] HdcpStatus enable(const Hdcp2Link& link, IHdcp2Sink& sink);
  // Every 500 ms (and on a CP_IRQ): encrypting, and the receiver asks neither for reauthentication nor reports a link failure; a
  // repeater's new receiver ID list re-runs the repeater step only. On a failure the link is torn down and authenticated again; the
  // result is that authentication's.
  [[nodiscard]] HdcpStatus check_link(const Hdcp2Link& link, IHdcp2Sink& sink);
  [[nodiscard]] HdcpStatus disable(const Hdcp2Link& link);
  bool enabled(const Hdcp2Link& link) const;
  // Exposed for the tests.
  uint32_t seq_num_m(const Hdcp2Link& link) const;

 private:
  struct State {
    bool on = false, session = false, repeater = false, encrypting = false, list_seen = false;
    uint32_t seq_num_v = 0, seq_num_m = 0;
    uint8_t streams = 0;     // transcoders whose stream select is set
    uint64_t ske_us = 0;
  };
  [[nodiscard]] HdcpStatus attempt(const Hdcp2Link& link, const HdcpUnit& unit, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st);
  [[nodiscard]] HdcpStatus ake(const Hdcp2Link& link, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st);
  [[nodiscard]] HdcpStatus locality(const Hdcp2PortId& port, IHdcp2Sink& sink);
  [[nodiscard]] HdcpStatus repeater(const Hdcp2Link& link, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st);
  [[nodiscard]] HdcpStatus stream_manage(const Hdcp2Link& link, const Hdcp2PortId& port, IHdcp2Sink& sink, State& st);
  [[nodiscard]] HdcpStatus streams_on(const Hdcp2Link& link, State& st);
  // Undo: stream selects, the encryption request (50 ms wait), signalling, Close session. DisableTimeout when encryption stayed on.
  HdcpStatus teardown(const Hdcp2Link& link, const HdcpUnit& unit, const Hdcp2PortId& port, State& st);
  // A firmware command: `payload` after the port id; the reply's payload (after its port id) of exactly `reply_payload` bytes or
  // more, copied to `out` when given.
  [[nodiscard]] HdcpStatus command(uint32_t id, const Hdcp2PortId& port, ConstByteView payload, uint32_t reply_payload, ByteView out);
  [[nodiscard]] bool revoked(const Hdcp2Link& link, ConstByteView id) const;
  void signalling(const Hdcp2Link& link, bool on);
  uint32_t stream_status_reg(const Hdcp2Stream& s) const;
  uint32_t auth_stream_reg(const Hdcp2Link& link, const Hdcp2Stream& s) const;

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IHdcp2Firmware* fw_;
  mutable kernel::Mutex lock_;
  State state_[6];
  uint8_t request_[hdcp2fw::kMaxRequest] = {};
  uint8_t reply_[hdcp2fw::kMaxReply] = {};
  uint8_t message_[hdcp2msg::kAkeSendCertSize] = {};
};

}  // namespace hardware::intel_display_skl

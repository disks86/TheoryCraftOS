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

// DisplayPort MST on Haswell and Broadwell (docs/Hardware/Intel/DisplayLegacy.md section 12.24; the general model in
// DisplaySkylakeAndLater.md 12.5.5): up to three streams, one per pipe, on DDI port B, C or D.
//
//   - The sideband message layer of the DisplayPort standard (1.2, "sideband messages"), as far as a source driving the first branch
//     device needs it: the message transaction header with its CRC4, the body chunks with their CRC8, the reply assembly over several
//     transactions, the LINK_ADDRESS request and reply (the branch's ports) and ALLOCATE_PAYLOAD (the stream's bandwidth through the
//     branch). MstSidebandChannel carries them over the DOWN_REQ (0x1000) and DOWN_REP (0x1400) windows with DOWN_REP_MSG_RDY in
//     DEVICE_SERVICE_IRQ_VECTOR_ESI0 (0x2003). Every reply is untrusted: decoding checks the framing, both CRCs and every length.
//   - PBN and time slots (12.5.5: "the PBN formula of the DisplayPort standard, 64 slots per MTP, slot 0 reserved").
//   - IntelDisplayLegacyDdiMst: one port in MST mode and its streams. The sink side (payload table 0x1C0-0x1C2 and its update status
//     0x2C0, ALLOCATE_PAYLOAD) and the source side (DP_TP_CTL MST mode and force-ACT, DP_TP_STATUS ACT sent, TRANS_DDI_FUNC_CTL mode 3
//     with DP_VC_PAYLOAD_ALLOC, TRANS_CLK_SEL of every stream transcoder) in the per-stream enable and disable order of 12.24.
//   - IntelDisplayLegacyDdiMstEncoder: a stream as an IModeSetEncoder of the Haswell/Broadwell mode set (12.4), which writes the stream's
//     transcoder timing and its M/N with TU = the slot count between the encoder's pre_enable and enable.
//
// Part 1 and part 2 of a payload change follow the order of 12.24: adding, part 1 is the sink's payload table entry (written before
// the transcoder starts) and part 2 the ALLOCATE_PAYLOAD message once ACT was handled; removing, part 1 is ALLOCATE_PAYLOAD with PBN 0
// and part 2 the payload table entry with no slots. Payloads sit back to back from slot 1 in the order they were added; removing one
// moves the later ones down (the DisplayPort standard's rule for the sink's table; the source's VC payload table does the same).
//
// Concurrency: used under the family unit's mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

namespace mst {
// DPCD (DisplayPort 1.2 standard; 0x1C0-0x1C2 and 0x2C0 are named in section 12.24).
inline constexpr uint32_t kMstmCap = 0x021;                   // bit 0 MST_CAP
inline constexpr uint32_t kMstmCtrl = 0x111;                  // bit 0 MST_EN, bit 1 UP_REQ_EN, bit 2 UPSTREAM_IS_SRC
inline constexpr uint32_t kPayloadAllocateSet = 0x1C0;        // VC payload id, then start slot (0x1C1) and slot count (0x1C2)
inline constexpr uint32_t kPayloadTableUpdateStatus = 0x2C0;  // bit 0 table updated (write 1 to clear), bit 1 ACT handled
inline constexpr uint32_t kDownRequest = 0x1000;              // DOWN_REQ window
inline constexpr uint32_t kDownReply = 0x1400;                // DOWN_REP window
inline constexpr uint32_t kServiceIrqEsi0 = 0x2003;           // DEVICE_SERVICE_IRQ_VECTOR_ESI0
inline constexpr uint8_t kMstCap = 0x01, kMstEnable = 0x01, kUpRequestEnable = 0x02, kUpstreamIsSource = 0x04;
inline constexpr uint8_t kTableUpdated = 0x01, kActHandled = 0x02;
inline constexpr uint8_t kDownReplyReady = 0x10;              // ESI0 bit 4 DOWN_REP_MSG_RDY (write 1 to clear)
inline constexpr uint32_t kWindowBytes = 48;                  // one message transaction: header and body chunk
inline constexpr uint32_t kMaxBodyBytes = 512;                // an assembled reply body (LINK_ADDRESS of 15 ports is 347)
inline constexpr uint8_t kRequestLinkAddress = 0x01, kRequestAllocatePayload = 0x11, kRequestRemoteI2cRead = 0x22;
inline constexpr uint32_t kMaxI2cWrites = 3;                  // REMOTE_I2C_READ: the write count is a two-bit field
inline constexpr uint32_t kMaxI2cReadBytes = 255;             // and the read length one byte
inline constexpr uint32_t kSlotsPerMtp = 64;                  // slot 0 carries the MTP header (8b/10b)
inline constexpr uint32_t kMaxStreams = 3;                    // one per pipe on Haswell/Broadwell
inline constexpr uint32_t kMaxPorts = 16;                     // ports of one branch (4-bit port numbers)
inline constexpr uint64_t kActSentTimeoutUs = 1000;           // DP_TP_STATUS ACT sent (section 12.24 step 4)
inline constexpr uint64_t kSinkTimeoutUs = 3'000'000;         // payload table updated / ACT handled in the sink
inline constexpr uint64_t kReplyTimeoutUs = 4'000'000;        // a sideband reply
inline constexpr uint64_t kSinkPollUs = 1000;
}  // namespace mst

// --- Sideband messages (DisplayPort 1.2 standard)

// The CRC4 of a message transaction header: polynomial x^4 + x + 1 over the first `nibbles` nibbles of `data` (high nibble first),
// with four zero bits appended. The header's last nibble holds it.
[[nodiscard]] uint8_t sideband_header_crc4(ConstByteView data, uint32_t nibbles);
// The CRC8 of a body chunk: polynomial x^8 + x^7 + x^6 + x^4 + x^2 + 1 over every byte, with eight zero bits appended.
[[nodiscard]] uint8_t sideband_body_crc8(ConstByteView data);

struct SidebandHeader {
  uint8_t lct = 1;               // link count total: 1 is the branch device the source is connected to
  uint8_t lcr = 0;               // link count remaining (lct - 1 on a down request)
  uint8_t rad[15] = {};          // relative address: the output port at each hop, lct - 1 of them
  bool broadcast = false;
  bool path_message = false;
  uint8_t body_bytes = 0;        // this transaction's body chunk with its CRC8 (1 to 63)
  bool start = true;             // SOMT
  bool end = true;               // EOMT
  uint8_t sequence = 0;          // 0 or 1
};
// Header bytes for `lct`: 3 plus one byte per two RAD nibbles.
[[nodiscard]] constexpr uint32_t sideband_header_bytes(uint8_t lct) { return 3u + lct / 2u; }
// Appends the header (CRC4 computed). False for lct 0 or above 15, lcr above 15, a body of 0 or above 63 bytes, a RAD nibble above 15.
[[nodiscard]] bool encode_sideband_header(const SidebandHeader& header, ByteWriter& out);
// Decodes the header at the start of `data`. False when `data` is shorter than the header, lct is 0 or the CRC4 does not match.
[[nodiscard]] bool decode_sideband_header(ConstByteView data, SidebandHeader* header, uint32_t* header_bytes);

// One down request in a single transaction: the header for `path` (body_bytes filled in), `body`, its CRC8. Returns the bytes written
// to `out`; empty when the request does not fit the 48-byte window or `out`.
[[nodiscard]] Optional<uint32_t> build_sideband_request(const SidebandHeader& path, ConstByteView body, ByteView out);
// Request bodies. LINK_ADDRESS: the request identifier alone. ALLOCATE_PAYLOAD: the output port, the VC payload id (1 to 63), the PBN,
// no SDP streams. Empty when a field does not fit or `out` is short.
[[nodiscard]] Optional<uint32_t> link_address_request_body(ByteView out);
[[nodiscard]] Optional<uint32_t> allocate_payload_request_body(uint8_t port, uint8_t vcpi, uint16_t pbn, ByteView out);

// REMOTE_I2C_READ (DisplayPort 1.2 standard, the I2C bus of the device behind a branch output port): the write transactions before
// the read (the EDID offset and the E-DDC segment pointer), each followed by a repeated start, then one read.
struct MstI2cWrite {
  uint8_t address = 0;           // 7 bits
  ConstByteView bytes;           // 1 to 255 bytes
};
// Body: the request identifier; port 7:4 and the write count 1:0; per write the address (6:0), its length, the bytes and a byte with
// no-stop (bit 4: a repeated start follows) and the transaction delay 3:0 (0); then the read address and the read length. Empty when
// a field does not fit (port above 15, more than three writes, an empty or longer write, a read of 0 bytes, an address above 0x7F) or
// `out` is short.
[[nodiscard]] Optional<uint32_t> remote_i2c_read_request_body(uint8_t port, ArrayView<const MstI2cWrite> writes, uint8_t read_address,
                                                              uint32_t read_bytes, ByteView out);
struct MstRemoteI2cReply {
  uint8_t port = 0;
  ConstByteView bytes;           // a view into the reply's data
};
// The ACK data of REMOTE_I2C_READ: port 3:0, the byte count, the bytes. False when the reply is shorter than its count.
[[nodiscard]] bool parse_remote_i2c_read_reply(ConstByteView data, MstRemoteI2cReply* reply);

// Collects the transactions of one reply (SOMT first, EOMT last, one sequence number) into one body without the chunk CRCs.
class SidebandReplyAssembler {
 public:
  enum class Step : uint8_t { More, Done, Bad };
  void reset() { size_ = 0, started_ = false; }
  // One transaction as read from the DOWN_REP window (`data` may run past the transaction: the rest is ignored). Bad: a broken header,
  // a CRC8 mismatch, a chunk running past `data`, a transaction without SOMT first or with another sequence number, or a body larger
  // than kMaxBodyBytes. After Bad or Done the next transaction must start a new reply.
  [[nodiscard]] Step add(ConstByteView data);
  [[nodiscard]] ConstByteView body() const { return ConstByteView(body_, size_); }
  [[nodiscard]] const SidebandHeader& header() const { return header_; }

 private:
  uint8_t body_[mst::kMaxBodyBytes] = {};
  uint32_t size_ = 0;
  bool started_ = false;
  SidebandHeader header_;
};

struct SidebandReply {
  bool nak = false;
  uint8_t request = 0;             // the request identifier the reply answers
  uint8_t nak_reason = 0;          // NAK: the reason code (after the 16-byte GUID)
  uint8_t nak_data = 0;
  ConstByteView data;              // ACK: the reply's fields after the first byte (a view into the assembled body)
};
// Splits an assembled reply body. False when it is empty, or a NAK shorter than its 19 bytes.
[[nodiscard]] bool parse_sideband_reply(ConstByteView body, SidebandReply* reply);

struct MstAllocatePayloadReply {
  uint8_t port = 0;
  uint8_t vcpi = 0;
  uint16_t allocated_pbn = 0;
};
[[nodiscard]] bool parse_allocate_payload_reply(ConstByteView data, MstAllocatePayloadReply* reply);

enum class MstPeer : uint8_t { None = 0, Source = 1, Branch = 2, SstSink = 3, LegacyConverter = 4 };
struct MstPort {
  uint8_t number = 0;
  bool input = false;
  MstPeer peer = MstPeer::None;
  bool message_capable = false;    // MCS
  bool plugged = false;            // DDPS: a device is plugged in downstream
  bool legacy_plugged = false;     // output ports: the legacy device plug status
  uint8_t dpcd_revision = 0;       // output ports
  uint8_t peer_guid[16] = {};
  uint8_t sdp_streams = 0, sdp_stream_sinks = 0;
};
struct MstLinkAddress {
  uint8_t guid[16] = {};
  uint8_t port_count = 0;
  MstPort ports[mst::kMaxPorts];
};
// False when the reply is shorter than its port count says or a field runs past it.
[[nodiscard]] bool parse_link_address_reply(ConstByteView data, MstLinkAddress* reply);

// Sends down requests to the branch device and collects its replies, over AUX. One request at a time.
class MstSidebandChannel {
 public:
  MstSidebandChannel(IDpcdAux& aux, driver::ITimeSource& time) : aux_(aux), time_(time) {}
  MstSidebandChannel(const MstSidebandChannel&) = delete;
  MstSidebandChannel& operator=(const MstSidebandChannel&) = delete;
  // `body` to the device at `path` (lct 1: the first branch), then its reply. LinkFailed: an AUX access failed; Timeout: no
  // DOWN_REP_MSG_RDY within 4 s; InvalidArgument: a request that does not fit one transaction, or a reply that breaks the framing,
  // carries another sequence number or answers another request. A NAK is returned as a reply (`reply->nak`).
  [[nodiscard]] DisplayStatus transact(const SidebandHeader& path, ConstByteView body, SidebandReply* reply);
  [[nodiscard]] uint8_t next_sequence() const { return sequence_; }

 private:
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
  uint8_t sequence_ = 0;
  SidebandReplyAssembler assembler_;
};

// --- Bandwidth (DisplaySkylakeAndLater.md 12.5.5, the DisplayPort standard's PBN)

// PBN of a stream: the pixel clock (kHz) times the bits per pixel, in units of 54/64 MB/s, with the standard's 0.6 % margin, rounded up.
[[nodiscard]] uint32_t mst_pbn(uint32_t clock_khz, uint32_t bits_per_pixel);
// PBN one time slot carries on an 8b/10b link (rate_khz per lane times lanes divided by 54000: HBR2 x4 40).
[[nodiscard]] uint32_t mst_pbn_per_slot(uint32_t rate_khz, uint32_t lanes);
// Time slots for `pbn` on that link, rounded up; empty when the link carries none or the stream needs more than 63 slots.
[[nodiscard]] Optional<uint32_t> mst_slots(uint32_t pbn, uint32_t rate_khz, uint32_t lanes);

// --- The port and its streams

class IntelDisplayLegacyDdiMst {
 public:
  // `settings`: the port (B to D), the lanes of `link`, reversal; the transcoder and pipe come with each stream.
  IntelDisplayLegacyDdiMst(const DisplayIo& io, IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link,
                           const DdiDpSettings& settings);
  IntelDisplayLegacyDdiMst(const IntelDisplayLegacyDdiMst&) = delete;
  IntelDisplayLegacyDdiMst& operator=(const IntelDisplayLegacyDdiMst&) = delete;

  // The sink's MST capability (MSTM_CAP), SET_POWER D0, MST mode in the sink (MSTM_CTRL: MST_EN and UPSTREAM_IS_SRC; up requests are
  // not enabled because nothing here answers them), the payload table cleared (VC id 0, start 0, all 63 slots) and its update
  // awaited, then LINK_ADDRESS of the first branch device. WrongPlatform off Haswell/Broadwell; InvalidArgument for port A or E or a
  // lane count the link does not have; WrongState while a stream runs; NotAvailable when the sink is not MST capable; LinkFailed or
  // Timeout from the sink. On a failure MST mode is switched off in the sink again.
  [[nodiscard]] DisplayStatus probe(MstLinkAddress* topology);
  // MST mode off in the sink (MSTM_CTRL 0). WrongState while a stream runs.
  [[nodiscard]] DisplayStatus stop();
  // Whether the last probe() succeeded and stop() has not been called since: the sink runs in MST mode.
  [[nodiscard]] bool probed() const { return probed_; }
  // LINK_ADDRESS of the first branch again (the plug state of its ports), with the streams left as they are. WrongState before a
  // successful probe(); LinkFailed for a NAK or a reply that does not parse; the channel's errors otherwise.
  [[nodiscard]] DisplayStatus link_address(MstLinkAddress* topology);
  // REMOTE_I2C_READ on the I2C bus behind branch output port `port`: `writes` (each followed by a repeated start), then a read of
  // out.size() bytes (1 to 255) from `read_address`. Ok with `out` filled; NotAvailable for a NAK (nothing answers on that bus);
  // InvalidArgument for a request that does not fit, or a reply for another port or with another byte count; WrongState before
  // probe(); the channel's errors otherwise.
  [[nodiscard]] DisplayStatus remote_i2c_read(uint8_t port, ArrayView<const MstI2cWrite> writes, uint8_t read_address, ByteView out);

  // Section 12.24 per-stream enable, steps 1 to 3: the first stream brings the port up (SET_POWER D0, MSTM_CTRL again, the DDI port
  // enable of 12.8 with DP_TP_CTL in MST mode and link training), then the stream's slots go into the sink's payload table (part 1:
  // the update status cleared, 0x1C0-0x1C2 written, "table updated" awaited), then TRANS_CLK_SEL = the port and TRANS_MSA_MISC. The
  // stream gets VC payload id transcoder + 1 and the slots after the streams already there. InvalidArgument for a transcoder that is
  // not the pipe's own or is the eDP one, a branch port above 15, or zero slots; WrongState when the transcoder already streams, three
  // streams run, the slots do not fit, or `slots` is not what `pbn` needs on the link; LinkFailed/Timeout from the sink (the port is
  // taken down again if this was the first stream).
  [[nodiscard]] DisplayStatus stream_pre_enable(const EncoderContext& context, uint8_t branch_port, uint32_t pbn, uint32_t slots);
  // Step 4: TRANS_DDI_FUNC_CTL in mode 3 with enable, ACT sent cleared, DP_VC_PAYLOAD_ALLOC, ACT sent within 1 ms (once more with
  // DP_TP_CTL force-ACT when it did not come), ACT handled in the sink, ALLOCATE_PAYLOAD (part 2; a NAK or a reply for another port or
  // VC id is LinkFailed), TRANSCONF enable. A failure runs the stream's disable. WrongState for a stream without pre-enable.
  [[nodiscard]] DisplayStatus stream_enable(const EncoderContext& context);
  // Per-stream disable: TRANSCONF off and its state, ALLOCATE_PAYLOAD with PBN 0 (part 1), ACT sent cleared, DP_VC_PAYLOAD_ALLOC
  // cleared, ACT sent awaited, the payload table entry with no slots (part 2), TRANS_DDI_FUNC_CTL off, the panel fitter off,
  // TRANS_CLK_SEL none; the later streams move down; the last stream takes the port down as for SST. Every step runs; the first
  // failure is returned. Ok and nothing written for a transcoder that does not stream.
  [[nodiscard]] DisplayStatus stream_disable(const EncoderContext& context);

  [[nodiscard]] uint32_t streams() const { return count_; }
  [[nodiscard]] uint32_t used_slots() const;
  // The first slot of the transcoder's payload (1 to 63); empty when it does not stream.
  [[nodiscard]] Optional<uint32_t> start_slot(uint8_t transcoder) const;
  [[nodiscard]] bool port_up() const { return port_.ready(); }
  // DP_TP_STATUS: the streams the port reports enabled (17:16 on Haswell, where bit 18 must be zero; 18:16 on Broadwell) and the
  // payload mapping field of VC 0 to 2.
  [[nodiscard]] uint32_t status_streams() const;
  [[nodiscard]] uint32_t status_payload_mapping(uint32_t vc) const;
  [[nodiscard]] const Dpcd::Capabilities& caps() const { return caps_; }
  [[nodiscard]] const DpLinkConfig& link() const { return link_; }
  [[nodiscard]] uint8_t port() const { return settings_.port; }

 private:
  struct Stream {
    uint8_t transcoder = 0;
    uint8_t pipe = 0;
    uint8_t vcpi = 0;
    uint8_t branch_port = 0;
    uint16_t pbn = 0;
    uint8_t slots = 0;
    uint32_t bpc = 8;
    bool hsync_high = false, vsync_high = false;
    bool function_on = false;     // TRANS_DDI_FUNC_CTL enabled
    bool allocated = false;       // part 2 done (ALLOCATE_PAYLOAD acknowledged)
  };

  [[nodiscard]] Stream* find(uint8_t transcoder);
  [[nodiscard]] const Stream* find(uint8_t transcoder) const;
  [[nodiscard]] uint32_t start_of(uint32_t index) const;
  [[nodiscard]] DisplayStatus set_mst_mode(bool on);
  [[nodiscard]] DisplayStatus write_payload_table(uint8_t vcpi, uint32_t start, uint32_t slots);
  [[nodiscard]] DisplayStatus wait_sink(uint8_t bits);
  [[nodiscard]] DisplayStatus trigger_act();
  [[nodiscard]] DisplayStatus allocate_payload(const Stream& stream, uint16_t pbn);
  void remove(uint32_t index);

  DisplayIo io_;
  IDpcdAux& aux_;
  Dpcd::Capabilities caps_;
  DpLinkConfig link_;
  DdiDpSettings settings_;
  IntelDisplayLegacyDdiDp port_;
  MstSidebandChannel channel_;
  Stream streams_[mst::kMaxStreams];   // in payload order: streams_[0] starts at slot 1
  uint32_t count_ = 0;
  bool probed_ = false;
};

// The I2C bus of the monitor behind a branch output port as an II2cBus (for the EDID reader): the messages of one transfer become one
// REMOTE_I2C_READ, so a transfer must be up to three writes followed by one read of at most 255 bytes; anything else is refused.
class IntelDisplayLegacyMstRemoteI2c final : public II2cBus {
 public:
  IntelDisplayLegacyMstRemoteI2c(IntelDisplayLegacyDdiMst& mst, uint8_t port) : mst_(mst), port_(port) {}
  bool transfer(ArrayView<Message> messages) override;
  [[nodiscard]] DisplayStatus last_status() const { return status_; }

 private:
  IntelDisplayLegacyDdiMst& mst_;
  uint8_t port_;
  DisplayStatus status_ = DisplayStatus::Ok;
};

// A stream on an MST port as an encoder of the Haswell/Broadwell mode set. `branch_port`: the branch device's output port the
// stream's sink hangs on (from IntelDisplayLegacyDdiMst::probe).
class IntelDisplayLegacyDdiMstEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacyDdiMstEncoder(IntelDisplayLegacyDdiMst& mst, uint8_t branch_port) : mst_(mst), branch_port_(branch_port) {}
  [[nodiscard]] uint32_t outputs() const override { return kOutputDdiA << mst_.port(); }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::DisplayPort; }
  [[nodiscard]] Optional<DpLinkConfig> dp_link() const override { return mst_.link(); }
  [[nodiscard]] Optional<uint8_t> dp_port() const override { return mst_.port(); }
  [[nodiscard]] bool dp_enhanced_framing() const override { return true; }
  [[nodiscard]] Optional<uint32_t> dp_mst_slots(const DisplayMode& mode, uint32_t bpc) const override;
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override { return mst_.stream_enable(context); }
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override { return mst_.stream_disable(context); }
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext&) override { return DisplayStatus::Ok; }

 private:
  IntelDisplayLegacyDdiMst& mst_;
  uint8_t branch_port_;
};

}  // namespace hardware::intel_display_legacy

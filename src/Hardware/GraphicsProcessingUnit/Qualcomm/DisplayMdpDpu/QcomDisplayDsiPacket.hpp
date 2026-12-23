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

// DSI command DMA packets (docs/Hardware/Qualcomm/DisplayMdpDpu.md 13.1): building a batch of MIPI DSI packets in the host's buffer
// layout ([hdr1, hdr2, hdr0, flags], long payloads padded with 0xff to 4 bytes, bit 7 on the last packet of the batch, bit 6 on long
// packets, bit 5 on read requests), and taking a read response apart from the 16-byte read-back window (the RDBK_DATA registers
// read in reverse order, each byte-swapped), including the long-read chunking of 13.1 step 6.
//
// The data types are MIPI DSI's; the unit needs only which are long and which expect a response.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

namespace dsi_type {
// Requests.
inline constexpr uint8_t kGenericShortWrite0 = 0x03, kGenericShortWrite1 = 0x13, kGenericShortWrite2 = 0x23, kGenericRead0 = 0x04,
                         kGenericRead1 = 0x14, kGenericRead2 = 0x24, kDcsShortWrite0 = 0x05, kDcsShortWrite1 = 0x15, kDcsRead = 0x06,
                         kSetMaxReturnPacketSize = 0x37, kNullPacket = 0x09, kBlankingPacket = 0x19, kGenericLongWrite = 0x29,
                         kDcsLongWrite = 0x39, kPictureParameterSet = 0x0a, kCompressedPixelStream = 0x0b;
// Responses (byte 0 of the read-back data).
inline constexpr uint8_t kAckErrorReport = 0x02, kEndOfTransmission = 0x08, kGenericShortRead1 = 0x11, kGenericShortRead2 = 0x12,
                         kGenericLongRead = 0x1a, kDcsLongRead = 0x1c, kDcsShortRead1 = 0x21, kDcsShortRead2 = 0x22;
}  // namespace dsi_type

// MIPI DSI long packet data types (null, blanking, generic and DCS long writes, PPS, compressed and packed pixel streams).
bool dsi_type_is_long(uint8_t type);
// DCS read and generic reads with 0, 1 or 2 parameters (13.1: the flags byte's bit 5).
bool dsi_type_is_read(uint8_t type);

namespace dsi_flags {
inline constexpr uint8_t kLastPacket = 1u << 7, kLongPacket = 1u << 6, kResponseExpected = 1u << 5;
}

struct DsiPacket {
  uint8_t channel = 0;     // virtual channel 0 .. 3
  uint8_t type = 0;        // 6-bit data type
  ConstByteView payload;   // long: the payload (up to 0xffff bytes); short: 0, 1 or 2 parameter bytes
};

enum class DsiPacketError : uint8_t {
  None,
  BadArgument,   // channel above 3, type above 0x3f, a short packet with more than two parameters, a payload above 0xffff, no packet
  NoSpace,       // the batch does not fit the buffer
  TooLong,       // a broadcast batch above kDsiBroadcastBatchLimit bytes
};

// 13.1: the longest batch sent to both links at once (the downstream driver's limit).
inline constexpr uint32_t kDsiBroadcastBatchLimit = 240;

// The bytes one packet takes in the buffer (4, or 4 plus the payload padded to 4); 0 for a packet BadArgument would refuse.
uint32_t dsi_packet_bytes(const DsiPacket& packet);
// The batch into `out` (bit 7 on its last packet only). `*length` is the byte count for DMA_LEN.
[[nodiscard]] DsiPacketError build_dsi_batch(ArrayView<const DsiPacket> packets, bool broadcast, ByteView out, uint32_t* length);

// The 16-byte read-back window from the four RDBK_DATA register values (`rdbk[0]` = RDBK_DATA0): reverse order, each byte-swapped,
// so window[0] is the oldest byte still held.
void dsi_read_window(const uint32_t (&rdbk)[4], uint8_t (&window)[16]);

enum class DsiReadError : uint8_t {
  None,
  AckError,      // the panel answered with an acknowledge-and-error report (error_report())
  BadResponse,   // an unknown response type, a count that fits no response, a short answer of the wrong length
};

// The passes of one read (13.1 steps 5 and 6). Reads of 1 or 2 bytes are one short read; longer reads raise the maximum return size by
// 10, then 14 at a time, re-issuing the whole read, and keep the bytes that are new in the window each time.
class DsiReadAssembler {
 public:
  static constexpr uint32_t kFirstChunk = 10, kChunk = 14;

  explicit DsiReadAssembler(ByteView rx) : rx_(rx) {}

  bool done() const { return done_; }
  bool short_read() const { return rx_.size() <= 2; }
  // The maximum return packet size for the next pass (it grows).
  uint32_t next_max_return();
  // One pass's window. `count` is RDBK_DATA_CTRL COUNT (the bytes received), or 0 on hosts that do not report it.
  [[nodiscard]] DsiReadError take(const uint8_t (&window)[16], uint32_t count);
  // The bytes stored in `rx` (fewer than asked when the panel had fewer).
  uint32_t received() const { return stored_; }
  // The two bytes of the last acknowledge-and-error report seen (an error answer, or a report appended to a good answer); 0 if none.
  uint16_t error_report() const { return error_report_; }

 private:
  ByteView rx_;
  uint32_t stored_ = 0;
  uint32_t max_return_ = 0;
  uint32_t cap_ = kChunk;
  uint16_t error_report_ = 0;
  bool done_ = false;
};

}  // namespace hardware::qcom_display

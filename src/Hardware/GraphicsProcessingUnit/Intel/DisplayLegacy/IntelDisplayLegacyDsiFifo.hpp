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

// The generic packet FIFO of the Valleyview/Cherryview MIPI DSI controller (docs/Hardware/Intel/DisplayLegacy.md section 12.22.4) and
// the special packets of MIPI_DPI_CONTROL (12.22, "Special packet send").
//
// A DSI packet is a 3-byte header (data type 5:0 and virtual channel 7:6, then two parameters for a short packet or the 16-bit word
// count for a long one) and, for a long packet, its payload. `send` puts it on the low-power or the high-speed register pair of a port;
// `read` sends a read request and collects the reply from the same data register. The ports are numbered 0 (port A) and 1 (port C).
//
// Concurrency: one user at a time per controller (the family unit's mode-set lock, or the backlight's lock around DCS commands).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_legacy {

// MIPI DSI data types the VBT sequences and the DCS backlight use.
namespace dsi_type {
inline constexpr uint8_t kGenericShortWrite0 = 0x03;
inline constexpr uint8_t kGenericShortWrite1 = 0x13;
inline constexpr uint8_t kGenericShortWrite2 = 0x23;
inline constexpr uint8_t kGenericRead0 = 0x04;
inline constexpr uint8_t kGenericRead1 = 0x14;
inline constexpr uint8_t kGenericRead2 = 0x24;
inline constexpr uint8_t kGenericLongWrite = 0x29;
inline constexpr uint8_t kDcsShortWrite0 = 0x05;
inline constexpr uint8_t kDcsShortWrite1 = 0x15;
inline constexpr uint8_t kDcsRead = 0x06;
inline constexpr uint8_t kDcsLongWrite = 0x39;
}  // namespace dsi_type

// Whether a data type is a long packet (a word count and a payload follow the data type).
[[nodiscard]] constexpr bool dsi_long_packet(uint8_t type) {
  return type == dsi_type::kGenericLongWrite || type == dsi_type::kDcsLongWrite;
}

enum class DsiTransfer : uint8_t { LowPower, HighSpeed };

// The three header bytes of a packet: byte 0 = data type | channel << 6.
struct DsiPacketHeader {
  uint8_t bytes[3] = {0, 0, 0};
  // The control register value: byte 2 << 16 | byte 1 << 8 | byte 0.
  [[nodiscard]] uint32_t control() const { return uint32_t{bytes[2]} << 16 | uint32_t{bytes[1]} << 8 | bytes[0]; }
};
[[nodiscard]] DsiPacketHeader dsi_short_header(uint8_t type, uint8_t channel, uint8_t parameter0, uint8_t parameter1);
[[nodiscard]] DsiPacketHeader dsi_long_header(uint8_t type, uint8_t channel, uint16_t word_count);

class DsiPacketFifo {
 public:
  explicit DsiPacketFifo(const DisplayIo& io) : io_(io) {}

  // A short packet (no payload) or a long packet with `payload` (at most 65535 bytes). Waits up to 50 ms for room in the data FIFO
  // before the payload and in the control FIFO before the header: Timeout leaves nothing half-sent in the control FIFO (the payload
  // words already written stay in the data FIFO until the next header). InvalidArgument for a port other than 0 or 1, a payload
  // given to a short type or too long for the word count.
  [[nodiscard]] DisplayStatus send(uint8_t port, DsiTransfer transfer, uint8_t type, uint8_t channel, ConstByteView payload);
  // A read request (short packet with up to two parameters): GEN_READ_DATA_AVAIL is cleared, the request sent, the bit waited for
  // (50 ms), then `reply.size()` bytes read from the data register four at a time. Timeout when no reply comes.
  [[nodiscard]] DisplayStatus read(uint8_t port, DsiTransfer transfer, uint8_t type, uint8_t channel, ConstByteView parameters, ByteView reply);
  // Waits up to 100 ms until the four FIFO-empty bits of MIPI_GEN_FIFO_STAT are set (after a VBT packet, before a port disable).
  [[nodiscard]] DisplayStatus wait_empty(uint8_t port);
  // A special packet (TURN_ON, SHUTDOWN, ... of MIPI_DPI_CONTROL) in LP or HS mode: SPL_PKT_SENT_INTERRUPT cleared, the command
  // written, the interrupt bit waited for (100 ms). Timeout when it does not come (the sequences go on, as the reference does).
  [[nodiscard]] DisplayStatus special_packet(uint8_t port, uint32_t command, DsiTransfer transfer);

  static constexpr uint64_t kFifoTimeoutUs = 50000;
  static constexpr uint64_t kEmptyTimeoutUs = 100000;
  static constexpr uint64_t kSpecialTimeoutUs = 100000;
  static constexpr uint64_t kPollUs = 100;

 private:
  [[nodiscard]] DisplayStatus write_header(uint8_t port, DsiTransfer transfer, const DsiPacketHeader& header);
  DisplayIo io_;
};

}  // namespace hardware::intel_display_legacy

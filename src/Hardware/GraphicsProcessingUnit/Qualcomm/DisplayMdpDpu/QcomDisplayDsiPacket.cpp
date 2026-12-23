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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPacket.hpp"

namespace hardware::qcom_display {

bool dsi_type_is_long(uint8_t type) {
  switch (type) {
    case dsi_type::kNullPacket:
    case dsi_type::kBlankingPacket:
    case dsi_type::kGenericLongWrite:
    case dsi_type::kDcsLongWrite:
    case dsi_type::kPictureParameterSet:
    case dsi_type::kCompressedPixelStream:
    case 0x0c: case 0x1c: case 0x2c: case 0x0d: case 0x1d: case 0x3d: case 0x0e: case 0x1e: case 0x2e: case 0x3e:   // pixel streams
      return true;
    default:
      return false;
  }
}

bool dsi_type_is_read(uint8_t type) {
  return type == dsi_type::kDcsRead || type == dsi_type::kGenericRead0 || type == dsi_type::kGenericRead1 || type == dsi_type::kGenericRead2;
}

uint32_t dsi_packet_bytes(const DsiPacket& packet) {
  if (packet.channel > 3 || packet.type > 0x3f) [[unlikely]] return 0;
  if (!dsi_type_is_long(packet.type)) return packet.payload.size() <= 2 ? 4u : 0u;
  if (packet.payload.size() > 0xffff) [[unlikely]] return 0;
  return 4u + ((static_cast<uint32_t>(packet.payload.size()) + 3u) & ~3u);
}

DsiPacketError build_dsi_batch(ArrayView<const DsiPacket> packets, bool broadcast, ByteView out, uint32_t* length) {
  *length = 0;
  if (packets.empty()) [[unlikely]] return DsiPacketError::BadArgument;
  uint64_t total = 0;
  for (const DsiPacket& packet : packets) {
    const uint32_t bytes = dsi_packet_bytes(packet);
    if (bytes == 0) [[unlikely]] return DsiPacketError::BadArgument;
    total += bytes;
  }
  if (broadcast && total > kDsiBroadcastBatchLimit) [[unlikely]] return DsiPacketError::TooLong;
  if (total > out.size()) [[unlikely]] return DsiPacketError::NoSpace;
  uint64_t at = 0;
  for (uint64_t i = 0; i < packets.size(); ++i) {
    const DsiPacket& packet = packets[i];
    const bool is_long = dsi_type_is_long(packet.type);
    const uint8_t hdr0 = static_cast<uint8_t>(packet.channel << 6 | packet.type);
    uint8_t hdr1 = 0, hdr2 = 0;
    if (is_long) {
      hdr1 = static_cast<uint8_t>(packet.payload.size());
      hdr2 = static_cast<uint8_t>(packet.payload.size() >> 8);
    } else {
      (void)packet.payload.try_get(0, &hdr1);
      (void)packet.payload.try_get(1, &hdr2);
    }
    uint8_t flags = 0;
    flags |= i + 1 == packets.size() ? dsi_flags::kLastPacket : 0;
    flags |= is_long ? dsi_flags::kLongPacket : 0;
    flags |= dsi_type_is_read(packet.type) ? dsi_flags::kResponseExpected : 0;
    out[at] = hdr1, out[at + 1] = hdr2, out[at + 2] = hdr0, out[at + 3] = flags;
    at += 4;
    if (is_long) {
      ByteView body = out.subview(at, (packet.payload.size() + 3) & ~uint64_t{3});
      body.fill(0xff);
      (void)body.copy_from(packet.payload);
      at += body.size();
    }
  }
  *length = static_cast<uint32_t>(total);
  return DsiPacketError::None;
}

void dsi_read_window(const uint32_t (&rdbk)[4], uint8_t (&window)[16]) {
  uint32_t at = 0;
  for (uint32_t i = 4; i > 0; --i) {
    const uint32_t value = rdbk[i - 1];
    window[at++] = static_cast<uint8_t>(value >> 24);
    window[at++] = static_cast<uint8_t>(value >> 16);
    window[at++] = static_cast<uint8_t>(value >> 8);
    window[at++] = static_cast<uint8_t>(value);
  }
}

uint32_t DsiReadAssembler::next_max_return() {
  if (short_read()) {
    max_return_ = static_cast<uint32_t>(rx_.size());
    return max_return_;
  }
  const uint32_t remaining = static_cast<uint32_t>(rx_.size()) - stored_;
  const uint32_t limit = stored_ == 0 ? kFirstChunk : cap_;
  max_return_ = stored_ + (remaining < limit ? remaining : limit);
  return max_return_;
}

DsiReadError DsiReadAssembler::take(const uint8_t (&window)[16], uint32_t count) {
  if (done_ || max_return_ == 0) [[unlikely]] return DsiReadError::BadResponse;
  const ConstByteView w(window);
  // The response proper, then possibly an appended 4-byte acknowledge-and-error report.
  const uint32_t expected = short_read() ? 4u : max_return_ + 6u;
  const uint32_t total = count != 0 ? count : expected;
  const uint32_t report = count != 0 && count == expected + 4 ? 4u : 0u;
  if (total < 4) [[unlikely]] return DsiReadError::BadResponse;
  // Window index of stream byte `p` (the window holds the last 16 bytes received).
  const auto in_window = [&](uint32_t p, uint8_t* out) -> bool {
    if (p >= total || p + 16 < total) return false;
    return w.try_get(p + 16 - total, out);
  };
  const uint32_t end = total - report;   // end of the response proper
  if (report != 0) {
    uint8_t type = 0, lo = 0, hi = 0;
    if (in_window(end, &type) && type == dsi_type::kAckErrorReport && in_window(end + 1, &lo) && in_window(end + 2, &hi))
      error_report_ = static_cast<uint16_t>(lo | hi << 8);
  }
  if (stored_ == 0) {
    uint8_t type = 0, b1 = 0, b2 = 0;
    if (!in_window(0, &type) || !in_window(1, &b1) || !in_window(2, &b2)) {
      // Only an appended report can push the header of a first long pass out of the window; the count then gives the length.
      if (report == 0 || short_read() || end < 6 || end - 6 > max_return_) [[unlikely]] return DsiReadError::BadResponse;
      const uint32_t word_count = end - 6;
      for (uint32_t i = 0; i < word_count; ++i) {
        uint8_t byte = 0;
        if (!in_window(4 + i, &byte)) [[unlikely]] return DsiReadError::BadResponse;
        rx_[i] = byte;
      }
      stored_ = word_count;
      done_ = word_count < max_return_ || stored_ == rx_.size();
      return DsiReadError::None;
    }
    if (type == dsi_type::kAckErrorReport) [[unlikely]] {
      error_report_ = static_cast<uint16_t>(b1 | b2 << 8);
      done_ = true;
      return DsiReadError::AckError;
    }
    const bool short1 = type == dsi_type::kGenericShortRead1 || type == dsi_type::kDcsShortRead1;
    const bool short2 = type == dsi_type::kGenericShortRead2 || type == dsi_type::kDcsShortRead2;
    if (short1 || short2) {
      // A short answer: one or two bytes (also when more were asked and the panel has no more).
      const uint32_t length = short2 ? 2u : 1u;
      if (end != 4 && count != 0) [[unlikely]] return DsiReadError::BadResponse;
      if (length > rx_.size()) [[unlikely]] return DsiReadError::BadResponse;
      rx_[0] = b1;
      if (length == 2) rx_[1] = b2;
      stored_ = length;
      done_ = true;
      return DsiReadError::None;
    }
    if (type != dsi_type::kGenericLongRead && type != dsi_type::kDcsLongRead) [[unlikely]] return DsiReadError::BadResponse;
    if (short_read() || end < 6) [[unlikely]] return DsiReadError::BadResponse;
    // A long answer: the word count may be below what was asked (the panel has fewer bytes); never above.
    const uint32_t word_count = static_cast<uint32_t>(b1 | b2 << 8);
    if (word_count > max_return_ || word_count != end - 6) [[unlikely]] return DsiReadError::BadResponse;
    for (uint32_t i = 0; i < word_count; ++i) {
      uint8_t byte = 0;
      if (!in_window(4 + i, &byte)) [[unlikely]] return DsiReadError::BadResponse;
      rx_[i] = byte;
    }
    stored_ = word_count;
    done_ = word_count < max_return_ || stored_ == rx_.size();
    return DsiReadError::None;
  }
  // Later passes: the header scrolled out; the new bytes are stream positions 4 + stored .. 4 + max_return.
  if (end != max_return_ + 6) [[unlikely]] return DsiReadError::BadResponse;
  uint32_t got = stored_;
  while (got < max_return_) {
    uint8_t byte = 0;
    if (!in_window(4 + got, &byte)) break;
    rx_[got++] = byte;
  }
  if (got != max_return_) {
    // An appended report pushed the oldest new bytes out of the window: ask again in smaller steps from what is stored.
    if (report == 0 || cap_ == kFirstChunk) [[unlikely]] return DsiReadError::BadResponse;
    cap_ = kFirstChunk;
    return DsiReadError::None;
  }
  stored_ = got;
  done_ = stored_ == rx_.size();
  return DsiReadError::None;
}

}  // namespace hardware::qcom_display

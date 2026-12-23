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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kAllEmpty = dsi::kLpCtrlFifoEmpty | dsi::kHsCtrlFifoEmpty | dsi::kLpDataFifoEmpty | dsi::kHsDataFifoEmpty;

const reg::Reg& data_register(DsiTransfer transfer) {
  return transfer == DsiTransfer::HighSpeed ? dsi::kMipiHsGenData : dsi::kMipiLpGenData;
}
const reg::Reg& control_register(DsiTransfer transfer) {
  return transfer == DsiTransfer::HighSpeed ? dsi::kMipiHsGenCtrl : dsi::kMipiLpGenCtrl;
}
uint32_t data_full(DsiTransfer transfer) {
  return transfer == DsiTransfer::HighSpeed ? dsi::kHsDataFifoFull : dsi::kLpDataFifoFull;
}
uint32_t control_full(DsiTransfer transfer) {
  return transfer == DsiTransfer::HighSpeed ? dsi::kHsCtrlFifoFull : dsi::kLpCtrlFifoFull;
}

bool read_type(uint8_t type) {
  return type == dsi_type::kGenericRead0 || type == dsi_type::kGenericRead1 || type == dsi_type::kGenericRead2 || type == dsi_type::kDcsRead;
}

}  // namespace

DsiPacketHeader dsi_short_header(uint8_t type, uint8_t channel, uint8_t parameter0, uint8_t parameter1) {
  DsiPacketHeader header;
  header.bytes[0] = static_cast<uint8_t>((type & 0x3Fu) | (channel & 3u) << 6);
  header.bytes[1] = parameter0;
  header.bytes[2] = parameter1;
  return header;
}

DsiPacketHeader dsi_long_header(uint8_t type, uint8_t channel, uint16_t word_count) {
  return dsi_short_header(type, channel, static_cast<uint8_t>(word_count & 0xFF), static_cast<uint8_t>(word_count >> 8));
}

DisplayStatus DsiPacketFifo::write_header(uint8_t port, DsiTransfer transfer, const DsiPacketHeader& header) {
  const uint32_t full = control_full(transfer);
  if (!io_.wait(dsi::kMipiGenFifoStat, full, 0, kFifoTimeoutUs, kPollUs, port)) [[unlikely]] return DisplayStatus::Timeout;
  io_.write(control_register(transfer), header.control(), port);
  return DisplayStatus::Ok;
}

DisplayStatus DsiPacketFifo::send(uint8_t port, DsiTransfer transfer, uint8_t type, uint8_t channel, ConstByteView payload) {
  if (port > 1 || channel > 3) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!dsi_long_packet(type)) {
    // A short packet carries up to two parameters in its header.
    if (payload.size() > 2) [[unlikely]] return DisplayStatus::InvalidArgument;
    const uint8_t p0 = payload.size() > 0 ? payload[0] : 0;
    const uint8_t p1 = payload.size() > 1 ? payload[1] : 0;
    return write_header(port, transfer, dsi_short_header(type, channel, p0, p1));
  }
  if (payload.size() > 0xFFFF) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Step 1: the payload in little-endian words, the last one zero-padded.
  if (!payload.empty()) {
    if (!io_.wait(dsi::kMipiGenFifoStat, data_full(transfer), 0, kFifoTimeoutUs, kPollUs, port)) [[unlikely]] return DisplayStatus::Timeout;
    const reg::Reg& data = data_register(transfer);
    for (uint64_t offset = 0; offset < payload.size(); offset += 4) {
      uint32_t word = 0;
      const ConstByteView chunk = payload.subview(offset).at_most(4);
      for (uint64_t i = 0; i < chunk.size(); ++i) word |= uint32_t{chunk[i]} << (8 * i);
      io_.write(data, word, port);
    }
  }
  // Step 3.
  return write_header(port, transfer, dsi_long_header(type, channel, static_cast<uint16_t>(payload.size())));
}

DisplayStatus DsiPacketFifo::read(uint8_t port, DsiTransfer transfer, uint8_t type, uint8_t channel, ConstByteView parameters, ByteView reply) {
  if (port > 1 || channel > 3 || !read_type(type) || parameters.size() > 2) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Step 2: clear the read-data bit before the request.
  io_.write(dsi::kMipiIntrStat, dsi::kGenReadDataAvail, port);
  const uint8_t p0 = parameters.size() > 0 ? parameters[0] : 0;
  const uint8_t p1 = parameters.size() > 1 ? parameters[1] : 0;
  const DisplayStatus sent = write_header(port, transfer, dsi_short_header(type, channel, p0, p1));
  if (sent != DisplayStatus::Ok) [[unlikely]] return sent;
  // Step 4.
  if (!io_.wait(dsi::kMipiIntrStat, dsi::kGenReadDataAvail, dsi::kGenReadDataAvail, kFifoTimeoutUs, kPollUs, port)) [[unlikely]] {
    return DisplayStatus::Timeout;
  }
  const reg::Reg& data = data_register(transfer);
  for (uint64_t offset = 0; offset < reply.size(); offset += 4) {
    const uint32_t word = io_.read(data, port);
    const ByteView chunk = reply.subview(offset).at_most(4);
    for (uint64_t i = 0; i < chunk.size(); ++i) chunk[i] = static_cast<uint8_t>(word >> (8 * i));
  }
  return DisplayStatus::Ok;
}

DisplayStatus DsiPacketFifo::wait_empty(uint8_t port) {
  if (port > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  return io_.wait(dsi::kMipiGenFifoStat, kAllEmpty, kAllEmpty, kEmptyTimeoutUs, kPollUs, port) ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus DsiPacketFifo::special_packet(uint8_t port, uint32_t command, DsiTransfer transfer) {
  if (port > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t value = transfer == DsiTransfer::LowPower ? (command | dsi::kDpiLpMode) : (command & ~dsi::kDpiLpMode);
  io_.write(dsi::kMipiIntrStat, dsi::kSplPktSentInterrupt, port);
  io_.write(dsi::kMipiDpiControl, value, port);
  return io_.wait(dsi::kMipiIntrStat, dsi::kSplPktSentInterrupt, dsi::kSplPktSentInterrupt, kSpecialTimeoutUs, kPollUs, port)
             ? DisplayStatus::Ok
             : DisplayStatus::Timeout;
}

}  // namespace hardware::intel_display_legacy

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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAnx9805.hpp"

namespace hardware::nv_evo {
namespace {

// Main block registers.
constexpr uint8_t kMainReset = 0x07, kMainError = 0xf7;
constexpr uint8_t kResetDdc = 1u << 4, kResetAux = 1u << 2;
// DDC block registers.
constexpr uint8_t kDdcAddress = 0x40, kDdcSegment = 0x41, kDdcOffset = 0x42, kDdcControl = 0x43, kDdcLength = 0x44, kDdcLengthHi = 0x45;
constexpr uint8_t kDdcStatus = 0x46, kDdcData = 0x47, kDdcBusy = 1u << 4;
constexpr uint8_t kDdcSetup = 5, kDdcStart = 1, kDdcStop = 0;
// AUX block registers.
constexpr uint8_t kAuxMode = 0xe4, kAuxRequest = 0xe5, kAuxAddr0 = 0xe6, kAuxAddr1 = 0xe7, kAuxAddr2 = 0xe8, kAuxStart = 0xe9, kAuxData = 0xf0;
constexpr uint8_t kLinkRate = 0xa0, kLinkLanes = 0xa1, kLinkEnable = 0xa2, kLinkTrain = 0xa8, kTrainFailed = 0x70;
// EDID addresses on the DDC block.
constexpr uint8_t kEdidAddress = 0x50, kSegmentAddress = 0x30;

constexpr uint8_t kAuxI2cRead = 1, kAuxMot = 4, kAuxNativeWrite = 8, kAuxNativeRead = 9;   // DP AUX request codes

}  // namespace

NvEvoStatus nv_evo_anx9805_addresses(uint8_t link_type, NvEvoAnx9805Addresses& out) {
  switch (link_type) {
    case kNvEvoAnx9805LinkA: out = {0x39, 0x3d, 0x38}; return NvEvoStatus::Ok;
    case kNvEvoAnx9805LinkB: out = {0x3b, 0x3f, 0x3c}; return NvEvoStatus::Ok;
    default: return NvEvoStatus::BadArgument;
  }
}

NvEvoStatus NvEvoAnx9805::init(uint8_t link_type) {
  if (const NvEvoStatus s = nv_evo_anx9805_addresses(link_type, addr_); s != NvEvoStatus::Ok) [[unlikely]] return s;
  ready_ = true;
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Registers

NvEvoStatus NvEvoAnx9805::read_reg(uint8_t block, uint8_t reg, uint8_t& value) {
  uint8_t index = reg;
  II2cBus::Message m[2];
  m[0].address = block;
  m[0].data = ByteView(&index, 1);
  m[1].address = block;
  m[1].read = true;
  m[1].data = ByteView(&value, 1);
  if (!bus_.transfer(ArrayView<II2cBus::Message>(m, 2))) [[unlikely]] return NvEvoStatus::NoDevice;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAnx9805::write_reg(uint8_t block, uint8_t reg, uint8_t value) {
  uint8_t bytes[2] = {reg, value};
  II2cBus::Message m;
  m.address = block;
  m.data = ByteView(bytes, 2);
  if (!bus_.transfer(ArrayView<II2cBus::Message>(&m, 1))) [[unlikely]] return NvEvoStatus::NoDevice;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAnx9805::pulse(uint8_t bit) {
  uint8_t v = 0;
  if (const NvEvoStatus s = read_reg(addr_.main, kMainReset, v); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = write_reg(addr_.main, kMainReset, static_cast<uint8_t>(v | bit)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return write_reg(addr_.main, kMainReset, static_cast<uint8_t>(v & ~bit));
}

NvEvoStatus NvEvoAnx9805::wait_clear(uint8_t block, uint8_t reg, uint8_t mask, uint32_t polls, uint8_t& last) {
  for (uint32_t i = 0; i < polls; ++i) {
    if (const NvEvoStatus s = read_reg(block, reg, last); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if ((last & mask) == 0) return NvEvoStatus::Ok;
    time_.delay_us(kPollUs);
  }
  return NvEvoStatus::Timeout;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// DDC block

NvEvoStatus NvEvoAnx9805::ddc_read(uint8_t segment, uint8_t offset, ByteView out) {
  if (out.size() > kMaxDdcBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  const struct {
    uint8_t reg, value;
  } setup[] = {{kDdcAddress, static_cast<uint8_t>(kEdidAddress << 1)}, {kDdcSegment, segment}, {kDdcOffset, offset},
               {kDdcLength, static_cast<uint8_t>(out.size())}, {kDdcLengthHi, 0}, {kDdcControl, kDdcStart}};
  for (const auto& w : setup) {
    if (const NvEvoStatus s = write_reg(addr_.ddc, w.reg, w.value); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  for (uint64_t k = 0; k < out.size(); ++k) {
    uint8_t status = 0;
    if (const NvEvoStatus s = wait_clear(addr_.ddc, kDdcStatus, kDdcBusy, kPolls, status); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (const NvEvoStatus s = read_reg(addr_.ddc, kDdcData, out[k]); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAnx9805::ddc_xfer(ArrayView<const II2cBus::Message> messages) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = pulse(kResetDdc); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = write_reg(addr_.ddc, kDdcControl, kDdcSetup); s != NvEvoStatus::Ok) [[unlikely]] return s;
  time_.delay_us(kDdcSettleUs);
  uint8_t segment = 0, offset = 0;
  NvEvoStatus result = NvEvoStatus::Ok;
  for (const II2cBus::Message& m : messages) {
    if (!m.read && m.data.size() == 1 && m.address == kEdidAddress) {
      offset = m.data[0];
    } else if (!m.read && m.data.size() == 1 && m.address == kSegmentAddress) {
      segment = m.data[0];
    } else if (m.read && m.address == kEdidAddress) {
      result = ddc_read(segment, offset, m.data);
      if (result != NvEvoStatus::Ok) [[unlikely]] break;
      offset = static_cast<uint8_t>(offset + m.data.size());
    } else [[unlikely]] {
      result = NvEvoStatus::Unsupported;   // the block only does EDID reads
      break;
    }
  }
  // Stop the block whatever happened; a failure to stop is reported only when the transfer itself went well.
  const NvEvoStatus stop = write_reg(addr_.ddc, kDdcControl, kDdcStop);
  return result != NvEvoStatus::Ok ? result : stop;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// AUX block

NvEvoStatus NvEvoAnx9805::aux_body(uint8_t type, uint32_t address, ByteView data) {
  if (const NvEvoStatus s = pulse(kResetAux); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = write_reg(addr_.main, kMainError, 1); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = write_reg(addr_.aux, kAuxMode, 0x80); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const bool read = (type & 1u) != 0;
  if (!read) {
    for (uint64_t n = 0; n < data.size(); ++n) {
      if (const NvEvoStatus s = write_reg(addr_.aux, static_cast<uint8_t>(kAuxData + n), data[n]); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
  }
  const struct {
    uint8_t reg, value;
  } request[] = {{kAuxRequest, static_cast<uint8_t>((data.size() - 1u) << 4 | (type & 0x0fu))},
                 {kAuxAddr0, static_cast<uint8_t>(address)},
                 {kAuxAddr1, static_cast<uint8_t>(address >> 8)},
                 {kAuxAddr2, static_cast<uint8_t>((address >> 16) & 0x0fu)},
                 {kAuxStart, 1}};
  for (const auto& w : request) {
    if (const NvEvoStatus s = write_reg(addr_.aux, w.reg, w.value); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  uint8_t last = 0;
  if (const NvEvoStatus s = wait_clear(addr_.aux, kAuxStart, 1u, kPolls, last); s != NvEvoStatus::Ok) [[unlikely]] return s;
  uint8_t error = 0;
  if (const NvEvoStatus s = read_reg(addr_.main, kMainError, error); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (error & 1u) [[unlikely]] return NvEvoStatus::BusError;
  if (read) {
    for (uint64_t n = 0; n < data.size(); ++n) {
      if (const NvEvoStatus s = read_reg(addr_.aux, static_cast<uint8_t>(kAuxData + n), data[n]); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAnx9805::aux(uint8_t type, uint32_t address, ByteView data) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  if (data.empty() || data.size() > kMaxAuxBytes || address > 0x100000u - data.size()) [[unlikely]] return NvEvoStatus::BadArgument;
  const NvEvoStatus result = aux_body(type, address, data);
  // Clear the error flag at the end whatever happened.
  const NvEvoStatus finish = write_reg(addr_.main, kMainError, 1);
  return result != NvEvoStatus::Ok ? result : finish;
}

NvEvoStatus NvEvoAnx9805::read_dpcd(uint32_t address, ByteView out) {
  for (uint64_t done = 0; done < out.size();) {
    const uint64_t left = out.size() - done;
    const uint64_t n = left < kMaxAuxBytes ? left : kMaxAuxBytes;
    if (address > 0xfffffu - done) [[unlikely]] return NvEvoStatus::BadArgument;
    if (const NvEvoStatus s = aux(kAuxNativeRead, address + static_cast<uint32_t>(done), out.subview(done, n)); s != NvEvoStatus::Ok) [[unlikely]] return s;
    done += n;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAnx9805::write_dpcd(uint32_t address, ConstByteView data) {
  uint8_t chunk[kMaxAuxBytes];
  for (uint64_t done = 0; done < data.size();) {
    const uint64_t left = data.size() - done;
    const uint64_t n = left < kMaxAuxBytes ? left : kMaxAuxBytes;
    if (address > 0xfffffu - done) [[unlikely]] return NvEvoStatus::BadArgument;
    ByteView view(chunk, n);
    if (!view.copy_from(data.subview(done, n))) [[unlikely]] return NvEvoStatus::BadArgument;
    if (const NvEvoStatus s = aux(kAuxNativeWrite, address + static_cast<uint32_t>(done), view); s != NvEvoStatus::Ok) [[unlikely]] return s;
    done += n;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAnx9805::aux_i2c_xfer(ArrayView<const II2cBus::Message> messages) {
  for (uint64_t i = 0; i < messages.size(); ++i) {
    const II2cBus::Message& m = messages[i];
    if (m.data.empty() || m.address > 0x7f) [[unlikely]] return NvEvoStatus::Unsupported;
    const bool last_message = i + 1 == messages.size();
    for (uint64_t done = 0; done < m.data.size();) {
      const uint64_t left = m.data.size() - done;
      const uint64_t n = left < kMaxAuxBytes ? left : kMaxAuxBytes;
      const bool last_chunk = last_message && done + n == m.data.size();
      const uint8_t type = static_cast<uint8_t>((m.read ? kAuxI2cRead : 0u) | (last_chunk ? 0u : kAuxMot));
      if (const NvEvoStatus s = aux(type, m.address, m.data.subview(done, n)); s != NvEvoStatus::Ok) [[unlikely]] return s;
      done += n;
    }
  }
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Link training

NvEvoStatus NvEvoAnx9805::train(uint8_t link_bw, uint8_t lanes, bool enhanced_framing) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool rate_ok = link_bw == 0x06 || link_bw == 0x0a || link_bw == 0x14;
  const bool lanes_ok = lanes == 1 || lanes == 2 || lanes == 4;
  if (!rate_ok || !lanes_ok) [[unlikely]] return NvEvoStatus::BadArgument;
  const struct {
    uint8_t reg, value;
  } setup[] = {{kLinkRate, link_bw}, {kLinkLanes, static_cast<uint8_t>(lanes | (enhanced_framing ? 0x80u : 0u))}, {kLinkEnable, 1},
               {kLinkTrain, 1}};
  for (const auto& w : setup) {
    if (const NvEvoStatus s = write_reg(addr_.aux, w.reg, w.value); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  uint8_t last = 0;
  if (const NvEvoStatus s = wait_clear(addr_.aux, kLinkTrain, 1u, kTrainPolls, last); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (last & kTrainFailed) [[unlikely]] return NvEvoStatus::TrainingFailed;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo

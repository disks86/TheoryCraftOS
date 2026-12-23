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
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"

namespace hardware::amd_video {

bool page_align(uint64_t bytes, uint64_t* out) {
  if (bytes > UINT64_MAX - (kGpuPage - 1)) [[unlikely]] return false;
  *out = (bytes + kGpuPage - 1) & ~(kGpuPage - 1);
  return true;
}

bool uvd_layout(UvdModel model, uint32_t ucode_bytes, uint32_t max_sessions, uint64_t buffer_address, UvdLayout* out) {
  if (model == UvdModel::None || model == UvdModel::Uvd22) [[unlikely]] return false;   // UVD 2.2 is laid out by the radeon model
  if (max_sessions != 10 && max_sessions != 40) [[unlikely]] return false;
  uint64_t firmware_end = 0;
  if (!page_align(uint64_t{ucode_bytes} + 8, &firmware_end) || firmware_end <= kFirmwareOffset) [[unlikely]] return false;
  UvdLayout layout;
  layout.max_sessions = max_sessions;
  layout.window[0].offset = kFirmwareOffset;
  layout.window[0].bytes = firmware_end - kFirmwareOffset;
  layout.window[1].offset = firmware_end;
  layout.window[1].bytes = kUvdHeapBytes;
  layout.window[2].offset = firmware_end + kUvdHeapBytes;
  layout.window[2].bytes = kUvdStackBytes + kUvdSessionBytes * max_sessions;
  layout.buffer_bytes = layout.window[2].offset + layout.window[2].bytes;
  const bool absolute = model == UvdModel::Uvd31 || model == UvdModel::Uvd42;
  if (absolute && (buffer_address >= kAddress40 || layout.buffer_bytes > kAddress40 - buffer_address)) [[unlikely]] return false;
  for (CacheWindow& w : layout.window) {
    if (absolute) {
      w.offset_register = static_cast<uint32_t>((buffer_address + w.offset) >> 3);
      w.size_register = static_cast<uint32_t>(w.bytes >> 3);
    } else {
      if (w.bytes > UINT32_MAX || (w.offset >> 3) > UINT32_MAX) [[unlikely]] return false;
      w.offset_register = static_cast<uint32_t>(w.offset >> 3);
      w.size_register = static_cast<uint32_t>(w.bytes);
    }
  }
  *out = layout;
  return true;
}

bool vce_layout(VceModel model, uint32_t pipes, uint64_t buffer_address, VceLayout* out) {
  uint64_t firmware = 0, data = 0;
  switch (model) {
    case VceModel::Vce10: firmware = kVce1FirmwareBytes, data = kVce1DataBytes; break;
    case VceModel::Vce20: firmware = kVce2FirmwareBytes, data = kVce2DataBytes; break;
    case VceModel::Vce30: firmware = kVce3FirmwareBytes, data = kVce3DataBytes; break;
    case VceModel::Vce40: firmware = kVce4FirmwareBytes + kFirmwareOffset, data = kVce4DataBytes; break;
    case VceModel::None: return false;
  }
  if (pipes < 1 || pipes > (model == VceModel::Vce30 ? 2u : 1u)) [[unlikely]] return false;
  VceLayout layout;
  layout.pipes = pipes;
  layout.buffer_bytes = firmware + pipes * (kVceStackBytes + data);
  if (model == VceModel::Vce10) {
    // Absolute window offsets in 32-bit registers: the buffer is 32 KiB aligned and lies below 4 GiB.
    if ((buffer_address & (32 * 1024 - 1)) != 0 || buffer_address > UINT32_MAX || layout.buffer_bytes > UINT32_MAX - buffer_address)
        [[unlikely]] {
      return false;
    }
  }
  if (model == VceModel::Vce40) {
    // 48-bit BARs: bits 39:8 in the 40-bit register, 47:40 in the 64-bit register's low byte.
    if (buffer_address >= (uint64_t{1} << 48) || layout.buffer_bytes > (uint64_t{1} << 48) - buffer_address) [[unlikely]] return false;
    layout.bar = static_cast<uint32_t>(buffer_address >> 8);
    layout.bar_high = static_cast<uint32_t>((buffer_address >> 40) & 0xFF);
    CacheWindow* w = layout.window[0];
    for (uint32_t i = 0; i < 3; ++i) {
      w[i].offset = i == 0 ? kFirmwareOffset : w[i - 1].offset + w[i - 1].bytes;
      w[i].bytes = i == 0 ? kVce4FirmwareBytes : i == 1 ? kVceStackBytes : kVce4DataBytes;
      w[i].offset_register = (static_cast<uint32_t>(w[i].offset) & ~0x0F000000u) | (i << 24);
      w[i].size_register = static_cast<uint32_t>(w[i].bytes);
    }
    *out = layout;
    return true;
  }
  if ((buffer_address >> 8) > UINT32_MAX || buffer_address >= kAddress40) [[unlikely]] return false;
  layout.bar = static_cast<uint32_t>(buffer_address >> 8);
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    CacheWindow* w = layout.window[pipe];
    w[0].offset = kFirmwareOffset;
    w[0].bytes = firmware - kFirmwareOffset;
    w[1].offset = firmware + pipe * (kVceStackBytes + data);
    w[1].bytes = kVceStackBytes;
    w[2].offset = w[1].offset + kVceStackBytes;
    w[2].bytes = data;
    const uint32_t mask = pipe == 0 ? 0x7FFFFFFFu : 0x0FFFFFFFu;
    for (uint32_t i = 0; i < 3; ++i) {
      const uint64_t value = model == VceModel::Vce10 ? buffer_address + w[i].offset : w[i].offset;
      w[i].offset_register = static_cast<uint32_t>(value) & (model == VceModel::Vce10 ? 0xFFFFFFFFu : mask);
      w[i].size_register = static_cast<uint32_t>(w[i].bytes);
    }
  }
  *out = layout;
  return true;
}

bool vcn_layout(VcnModel model, uint32_t ucode_bytes, bool psp_load, uint64_t log_bytes, VcnLayout* out) {
  if (model == VcnModel::None) [[unlikely]] return false;
  const bool vcn4_or_later = model != VcnModel::Vcn10 && model != VcnModel::Vcn20 && model != VcnModel::Vcn25 && model != VcnModel::Vcn30;
  uint64_t firmware_bytes = 0;
  if (!page_align(uint64_t{ucode_bytes} + (vcn4_or_later ? 8 : 4), &firmware_bytes)) [[unlikely]] return false;
  uint64_t shared_struct = kVcnFwSharedBytes;
  if (vcn4_or_later) shared_struct = model == VcnModel::Vcn40 || model == VcnModel::Vcn403 || model == VcnModel::Vcn405 ? kVcn4FwSharedBytes
                                                                                                                         : kVcn5FwSharedBytes;
  // The log follows the structure at its page-aligned end (the fw_log member points there).
  uint64_t struct_bytes = 0, log_part = 0;
  if (log_bytes > UINT32_MAX || !page_align(shared_struct, &struct_bytes) || !page_align(log_bytes, &log_part)) [[unlikely]] return false;
  const uint64_t shared_bytes = struct_bytes + log_part;
  if (firmware_bytes > UINT32_MAX) [[unlikely]] return false;
  VcnLayout layout;
  layout.firmware_part = psp_load ? 0 : firmware_bytes;
  layout.firmware.offset = psp_load ? 0 : kFirmwareOffset;
  layout.firmware.bytes = firmware_bytes;
  layout.firmware.offset_register = static_cast<uint32_t>(layout.firmware.offset >> 3);
  layout.firmware.size_register = static_cast<uint32_t>(firmware_bytes);
  layout.stack.offset = layout.firmware_part;
  layout.stack.bytes = kVcnStackBytes;
  layout.stack.size_register = static_cast<uint32_t>(kVcnStackBytes);
  layout.context.offset = layout.stack.offset + kVcnStackBytes;
  layout.context.bytes = kVcnContextBytes;
  layout.context.size_register = static_cast<uint32_t>(kVcnContextBytes);
  layout.shared.offset = layout.context.offset + kVcnContextBytes;
  layout.shared.bytes = shared_bytes;
  layout.shared.size_register = static_cast<uint32_t>(shared_bytes);
  layout.log_offset = log_bytes != 0 ? struct_bytes : 0;
  layout.buffer_bytes = layout.shared.offset + shared_bytes;
  *out = layout;
  return true;
}

bool uvd_segment_ok(uint64_t address, uint64_t bytes) {
  if (bytes == 0 || address >= kAddress40 || bytes > kAddress40 - address) [[unlikely]] return false;
  return (address >> 28) == ((address + bytes - 1) >> 28);
}

bool uvd_same_segment(uint64_t vcpu_buffer, uint64_t address, uint64_t bytes) {
  return uvd_segment_ok(address, bytes) && (address >> 28) == (vcpu_buffer >> 28);
}

bool vce_low4g_ok(uint64_t address, uint64_t bytes) {
  constexpr uint64_t k4G = uint64_t{1} << 32;
  return bytes != 0 && address < k4G && bytes <= k4G - address;
}

}  // namespace hardware::amd_video

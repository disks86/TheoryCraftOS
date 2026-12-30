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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdmaPackets.hpp"

namespace hardware::amd_navi4x::sdma7 {
namespace {

constexpr uint32_t header(uint32_t opcode, uint32_t sub_opcode) { return (opcode & 0xFF) | ((sub_opcode & 0xFF) << 8); }
constexpr uint32_t low(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t high(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

// The last byte of [start, start + bytes) does not wrap the 64-bit address space (bytes >= 1).
constexpr bool range_fits(uint64_t start, uint64_t bytes) { return bytes - 1 <= ~uint64_t{0} - start; }

}  // namespace

Optional<uint32_t> dcc_copy_control(const CopyCompression& c) {
  if (c.data_format > 0x3F || c.number_type > 0x7 || c.max_compressed_block > 0x3) [[unlikely]] return {};
  const uint32_t write_mode = c.write_compression_disabled ? kWriteModeUncompressed : kWriteModeCompressed;
  return c.data_format | (c.number_type << 9) | (kReadModeDecompressed << 16) | (write_mode << 18) | (c.max_compressed_block << 24) |
         (1u << 26);
}

bool encode_copy(ArrayView<uint32_t> out, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t compression, bool tmz) {
  if (out.size() != kCopyDwords || bytes == 0 || bytes > kMaxCopyBytes || !range_fits(source, bytes) ||
      !range_fits(destination, bytes)) [[unlikely]] {
    return false;
  }
  out[0] = header(kOpCopy, kSubCopyLinear) | kCopyCpv | (tmz ? kCopyTmz : 0u);
  out[1] = static_cast<uint32_t>(bytes - 1);   // count [29:0]
  out[2] = 0;                                  // no endian swap, default cache policies
  out[3] = low(source);
  out[4] = high(source);
  out[5] = low(destination);
  out[6] = high(destination);
  out[7] = compression;
  return true;
}

bool encode_write(ArrayView<uint32_t> out, uint64_t destination, ArrayView<const uint32_t> data) {
  if (data.size() == 0 || data.size() > kMaxWriteDwords || out.size() != kWriteHeaderDwords + data.size() || (destination & 3) != 0 ||
      !range_fits(destination, data.size() * 4)) [[unlikely]] {
    return false;
  }
  out[0] = header(kOpWrite, kSubWriteLinear);
  out[1] = low(destination);
  out[2] = high(destination);
  out[3] = static_cast<uint32_t>(data.size() - 1);
  uint64_t at = kWriteHeaderDwords;
  for (const uint32_t word : data) out[at++] = word;
  return true;
}

bool encode_fill(ArrayView<uint32_t> out, uint64_t destination, uint32_t value, uint64_t bytes) {
  if (out.size() != kFillDwords || bytes == 0 || bytes > kMaxFillBytes || (bytes & 3) != 0 || (destination & 3) != 0 ||
      !range_fits(destination, bytes)) [[unlikely]] {
    return false;
  }
  out[0] = header(kOpConstFill, 0) | kFillCompress | kFillSizeDword;
  out[1] = low(destination);
  out[2] = high(destination);
  out[3] = value;
  out[4] = static_cast<uint32_t>(bytes - 1);   // count [29:0]
  return true;
}

bool encode_pte_gen(ArrayView<uint32_t> out, uint64_t destination, uint64_t flags, uint64_t first_value, uint32_t increment,
                    uint32_t count) {
  if (out.size() != kPteGenDwords || count == 0 || count > kMaxPteGenEntries || (destination & 7) != 0 ||
      !range_fits(destination, uint64_t{count} * 8)) [[unlikely]] {
    return false;
  }
  out[0] = header(kOpPtePde, kSubPtePdeGen);
  out[1] = low(destination);
  out[2] = high(destination);
  out[3] = low(flags);
  out[4] = high(flags);
  out[5] = low(first_value);
  out[6] = high(first_value);
  out[7] = increment;
  out[8] = 0;
  out[9] = count - 1;
  return true;
}

bool encode_gcr(ArrayView<uint32_t> out, uint64_t base, uint64_t limit, uint32_t control, uint32_t vmid) {
  if (out.size() != kGcrDwords || base >= kVaLimit || limit >= kVaLimit || ((base | limit) & 0x7F) != 0 || limit < base ||
      control >= (1u << kGcrControlBits) || vmid > 15) [[unlikely]] {
    return false;
  }
  out[0] = header(kOpGcrReq, 0);
  out[1] = low(base) & ~0x7Fu;                                         // base VA [31:7]
  out[2] = (high(base) & 0xFFFF) | ((control & 0xFFFF) << 16);         // base VA [47:32], control [15:0]
  out[3] = (control >> 16) | (low(limit) & ~0x7Fu);                    // control [18:16], limit VA [31:7]
  out[4] = (high(limit) & 0xFFFF) | (vmid << 24);                      // limit VA [47:32], VMID
  return true;
}

bool encode_copy_run(ArrayView<uint32_t> out, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t compression, bool tmz) {
  if (bytes == 0 || out.size() != copy_run_dwords(bytes) || !range_fits(source, bytes) || !range_fits(destination, bytes)) [[unlikely]] {
    return false;
  }
  uint64_t done = 0;
  for (uint64_t at = 0; at < out.size(); at += kCopyDwords) {
    const uint64_t left = bytes - done;
    const uint64_t chunk = left < kMaxCopyBytes ? left : kMaxCopyBytes;
    if (!encode_copy(out.subview(at, kCopyDwords), source + done, destination + done, chunk, compression, tmz)) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

bool encode_fill_run(ArrayView<uint32_t> out, uint64_t destination, uint32_t value, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || out.size() != fill_run_dwords(bytes) || !range_fits(destination, bytes)) [[unlikely]] {
    return false;
  }
  uint64_t done = 0;
  for (uint64_t at = 0; at < out.size(); at += kFillDwords) {
    const uint64_t left = bytes - done;
    const uint64_t chunk = left < kMaxFillBytes ? left : kMaxFillBytes;
    if (!encode_fill(out.subview(at, kFillDwords), destination + done, value, chunk)) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

}  // namespace hardware::amd_navi4x::sdma7

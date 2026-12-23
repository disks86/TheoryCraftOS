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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xFirmware.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {
namespace {

ByteReader extension(ConstByteView file) {
  ByteReader reader(file);
  (void)reader.skip(amd_fw::kCommonHeaderBytes);
  return reader;
}

// An optional part: an empty view when its size is 0, otherwise it must lie inside the file.
[[nodiscard]] bool optional_slice(ConstByteView file, uint32_t offset, uint32_t bytes, ConstByteView* out) {
  if (bytes == 0) {
    *out = ConstByteView();
    return true;
  }
  return driver::firmware_slice(file, offset, bytes, out);
}

}  // namespace

HeaderError parse_rs64(ConstByteView file, Rs64Image* out) {
  amd_fw::GfxV2 gfx;
  const HeaderError error = amd_fw::parse_gfx_v2(file, &gfx);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (gfx.header.header_minor != 0) [[unlikely]] return HeaderError::BadVersion;
  Rs64Image image;
  image.header = gfx.header;
  image.feature_version = gfx.feature_version;
  image.code = gfx.ucode;
  image.data = gfx.data;
  image.start_address = gfx.start_address;
  *out = image;
  return HeaderError::None;
}

HeaderError parse_mes(ConstByteView file, MesImage* out) {
  MesImage m;
  const HeaderError error = amd_fw::parse_common(file, &m.header, nullptr);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (m.header.header_major != 1 || m.header.header_minor != 0) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = extension(file);
  m.code_version = reader.le32();
  const uint32_t code_size = reader.le32(), code_offset = reader.le32();
  m.data_version = reader.le32();
  const uint32_t data_size = reader.le32(), data_offset = reader.le32();
  const uint32_t code_lo = reader.le32(), code_hi = reader.le32();
  const uint32_t data_lo = reader.le32(), data_hi = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (!driver::firmware_slice(file, code_offset, code_size, &m.code) || !driver::firmware_slice(file, data_offset, data_size, &m.data))
      [[unlikely]] {
    return HeaderError::BadOffset;
  }
  m.code_start_address = (uint64_t{code_hi} << 32) | code_lo;
  m.data_start_address = (uint64_t{data_hi} << 32) | data_lo;
  *out = m;
  return HeaderError::None;
}

HeaderError parse_imu(ConstByteView file, ImuImage* out) {
  ImuImage m;
  const HeaderError error = amd_fw::parse_common(file, &m.header, nullptr);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (m.header.header_major != 1 || m.header.header_minor != 0) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = extension(file);
  const uint32_t iram_size = reader.le32();
  (void)reader.le32();   // IRAM offset: the kernel takes the IRAM at the common microcode offset instead (8.1)
  const uint32_t dram_size = reader.le32();
  (void)reader.le32();   // DRAM offset: likewise, the DRAM follows the IRAM
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  const uint64_t base = m.header.ucode_array_offset_bytes;
  if (!driver::firmware_slice(file, base, iram_size, &m.iram) || !driver::firmware_slice(file, base + iram_size, dram_size, &m.dram))
      [[unlikely]] {
    return HeaderError::BadOffset;
  }
  if ((iram_size | dram_size) & 3u) [[unlikely]] return HeaderError::BadOffset;   // both are streamed as dwords
  m.version = m.header.ucode_version;
  *out = m;
  return HeaderError::None;
}

HeaderError parse_sdma(ConstByteView file, SdmaImage* out) {
  SdmaImage m;
  const HeaderError error = amd_fw::parse_common(file, &m.header, nullptr);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (m.header.header_major != 3 || m.header.header_minor != 0) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = extension(file);
  m.feature_version = reader.le32();
  const uint32_t code_offset = reader.le32(), code_size = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (code_size == 0 || !driver::firmware_slice(file, code_offset, code_size, &m.code)) [[unlikely]] return HeaderError::BadOffset;
  *out = m;
  return HeaderError::None;
}

HeaderError parse_rlc(ConstByteView file, RlcImage* out) {
  RlcImage r;
  const HeaderError error = amd_fw::parse_common(file, &r.header, &r.code);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (r.header.header_major != 2 || r.header.header_minor > 2) [[unlikely]] return HeaderError::BadVersion;
  if (r.code.size() & 3u) [[unlikely]] return HeaderError::BadOffset;
  r.minor = r.header.header_minor;
  ByteReader reader = extension(file);
  r.feature_version = reader.le32();
  r.jt_offset = reader.le32();
  r.jt_size = reader.le32();
  r.save_and_restore_offset = reader.le32();
  r.clear_state_descriptor_offset = reader.le32();
  r.avail_scratch_ram_locations = reader.le32();
  r.reg_restore_list_size = reader.le32();
  r.reg_list_format_start = reader.le32();
  r.reg_list_format_separate_start = reader.le32();
  r.starting_offsets_start = reader.le32();
  const uint32_t format_size = reader.le32(), format_offset = reader.le32();
  const uint32_t list_size = reader.le32(), list_offset = reader.le32();
  const uint32_t format_separate_size = reader.le32(), format_separate_offset = reader.le32();
  const uint32_t separate_size = reader.le32(), separate_offset = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (!optional_slice(file, format_offset, format_size, &r.reg_list_format) || !optional_slice(file, list_offset, list_size, &r.reg_list) ||
      !optional_slice(file, format_separate_offset, format_separate_size, &r.reg_list_format_separate) ||
      !optional_slice(file, separate_offset, separate_size, &r.reg_list_separate)) [[unlikely]] {
    return HeaderError::BadOffset;
  }
  if (r.minor >= 1) {
    r.direct_reg_list_length = reader.le32();
    RlcSubImage* parts[3] = {&r.save_restore_cntl, &r.save_restore_gpm, &r.save_restore_srm};
    for (RlcSubImage* part : parts) {
      part->version = reader.le32();
      part->feature_version = reader.le32();
      const uint32_t size = reader.le32(), offset = reader.le32();
      if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
      if (!optional_slice(file, offset, size, &part->bytes)) [[unlikely]] return HeaderError::BadOffset;
    }
  }
  if (r.minor >= 2) {
    const uint32_t iram_size = reader.le32(), iram_offset = reader.le32();
    const uint32_t dram_size = reader.le32(), dram_offset = reader.le32();
    if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
    if (!optional_slice(file, iram_offset, iram_size, &r.iram) || !optional_slice(file, dram_offset, dram_size, &r.dram)) [[unlikely]] {
      return HeaderError::BadOffset;
    }
    if ((iram_size | dram_size) & 3u) [[unlikely]] return HeaderError::BadOffset;
  }
  *out = r;
  return HeaderError::None;
}

}  // namespace hardware::amd_navi4x

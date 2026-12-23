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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xFirmwareFiles.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi2x {

using amd_fw::HeaderError;

namespace {

constexpr uint32_t kCommonBytes = amd_fw::kCommonHeaderBytes;
// RLC v2.x: the v2.0 extension is 18 words after the common header; v2.1 adds 13, v2.2 4, v2.3 8, v2.4 10 (FirmwarePspSmu.md 8.3).
constexpr uint32_t kRlcV20End = kCommonBytes + 18 * 4;
constexpr uint32_t kRlcV21End = kRlcV20End + 13 * 4;
constexpr uint32_t kRlcV22End = kRlcV21End + 4 * 4;
constexpr uint32_t kRlcV23End = kRlcV22End + 8 * 4;
constexpr uint32_t kRlcV24End = kRlcV23End + 10 * 4;

// A part of the file at (offset, size) from the file start; size 0 is an empty part.
bool part(ConstByteView file, uint32_t offset, uint32_t size, ConstByteView* out) {
  if (size == 0) {
    *out = ConstByteView();
    return true;
  }
  return driver::firmware_slice(file, offset, size, out);
}

}  // namespace

HeaderError parse_rlc_v2(ConstByteView file, RlcImages* out) {
  amd_fw::CommonHeader header;
  RlcImages r;
  HeaderError error = amd_fw::parse_common(file, &header, &r.g);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (header.header_major != 2) [[unlikely]] return HeaderError::BadVersion;
  r.minor = header.header_minor;
  const uint16_t minor = r.minor > 4 ? 4 : r.minor;
  static constexpr uint32_t kEnd[] = {kRlcV20End, kRlcV21End, kRlcV22End, kRlcV23End, kRlcV24End};
  if (file.size() < kEnd[minor]) [[unlikely]] return HeaderError::Truncated;
  ByteReader reader(file.subview(kCommonBytes));
  r.feature_version = reader.le32();
  (void)reader.skip(kRlcV20End - kCommonBytes - 4);   // jump table, save/restore and register-list words (not used by the PSP path)
  if (minor >= 1) {
    (void)reader.skip(4);   // reg_list_format_direct_reg_list_length
    uint32_t sizes[3] = {}, offsets[3] = {};
    uint32_t* versions[3] = {&r.restore_cntl_version, &r.restore_gpm_version, &r.restore_srm_version};
    uint32_t* features[3] = {&r.restore_cntl_feature, &r.restore_gpm_feature, &r.restore_srm_feature};
    for (uint32_t i = 0; i < 3; ++i) {
      *versions[i] = reader.le32();
      *features[i] = reader.le32();
      sizes[i] = reader.le32();
      offsets[i] = reader.le32();
    }
    if (!part(file, offsets[0], sizes[0], &r.restore_cntl) || !part(file, offsets[1], sizes[1], &r.restore_gpm) ||
        !part(file, offsets[2], sizes[2], &r.restore_srm)) [[unlikely]] {
      return HeaderError::BadOffset;
    }
  }
  if (minor >= 2) {
    const uint32_t iram_size = reader.le32(), iram_offset = reader.le32();
    const uint32_t dram_size = reader.le32(), dram_offset = reader.le32();
    if (!part(file, iram_offset, iram_size, &r.iram) || !part(file, dram_offset, dram_size, &r.dram)) [[unlikely]] return HeaderError::BadOffset;
  }
  if (minor >= 3) {
    r.rlcp_version = reader.le32();
    r.rlcp_feature = reader.le32();
    const uint32_t p_size = reader.le32(), p_offset = reader.le32();
    r.rlcv_version = reader.le32();
    r.rlcv_feature = reader.le32();
    const uint32_t v_size = reader.le32(), v_offset = reader.le32();
    if (!part(file, p_offset, p_size, &r.rlcp) || !part(file, v_offset, v_size, &r.rlcv)) [[unlikely]] return HeaderError::BadOffset;
  }
  if (minor >= 4) {
    for (ConstByteView& tap : r.tap_delays) {
      const uint32_t size = reader.le32(), offset = reader.le32();
      if (!part(file, offset, size, &tap)) [[unlikely]] return HeaderError::BadOffset;
    }
  }
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  *out = r;
  return HeaderError::None;
}

HeaderError dmcub_psp_image(ConstByteView file, ConstByteView* out, uint32_t* version) {
  amd_fw::CommonHeader header;
  ConstByteView payload;
  const HeaderError error = amd_fw::parse_common(file, &header, &payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (header.header_major != 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader(file.subview(kCommonBytes));
  const uint32_t inst_const_bytes = reader.le32();
  (void)reader.le32();   // bss_data_bytes: placed by the display driver, not the PSP
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  ConstByteView image;
  if (inst_const_bytes == 0 || !driver::firmware_slice(payload, 0, inst_const_bytes, &image)) [[unlikely]] return HeaderError::BadOffset;
  *out = image;
  *version = header.ucode_version;
  return HeaderError::None;
}

}  // namespace hardware::amd_navi2x

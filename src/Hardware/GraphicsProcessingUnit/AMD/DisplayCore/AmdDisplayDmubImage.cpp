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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_display {

namespace {

constexpr uint32_t kCommonHeaderBytes = 32;
constexpr uint32_t kDmcubHeaderBytes = kCommonHeaderBytes + 8;   // + inst_const_bytes, bss_data_bytes
constexpr uint32_t kFooters[] = {256, 512, 1932};

uint32_t le32_at(ConstByteView bytes, uint64_t offset) {
  ConstByteView word;
  if (!bytes.try_subview(offset, 4, &word)) [[unlikely]] return 0;
  return uint32_t(word[0]) | uint32_t(word[1]) << 8 | uint32_t(word[2]) << 16 | uint32_t(word[3]) << 24;
}

AmdDisplayDmubMeta meta_at(ConstByteView bytes, uint64_t offset) {
  AmdDisplayDmubMeta meta;
  ConstByteView block;
  if (!bytes.try_subview(offset, kDmubMetaBytes, &block)) [[unlikely]] return meta;
  ByteReader reader(block);
  if (reader.le32() != kDmubMetaMagic) return meta;
  meta.fw_region_size = reader.le32();
  meta.trace_buffer_size = reader.le32();
  meta.fw_version = reader.le32();
  meta.dal_fw = reader.u8();
  reader.skip(3);
  meta.shared_state_size = reader.le32();
  meta.shared_state_features = reader.le16();
  reader.skip(2);
  meta.feature_bits = reader.le32();
  meta.found = reader.ok();
  return meta;
}

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

}  // namespace

AmdDisplayDmubMeta amd_display_find_dmub_meta(ConstByteView inst_const, ConstByteView bss_data) {
  if (bss_data.size() > 0) {
    if (bss_data.size() < uint64_t(kDmubMetaOffsetFromBssEnd) + kDmubMetaBytes) return {};
    return meta_at(bss_data, bss_data.size() - kDmubMetaOffsetFromBssEnd - kDmubMetaBytes);
  }
  for (uint64_t end_offset = 0; end_offset < 16; ++end_offset) {
    if (inst_const.size() < kDmubMetaBytes + end_offset) break;
    const AmdDisplayDmubMeta meta = meta_at(inst_const, inst_const.size() - end_offset - kDmubMetaBytes);
    if (meta.found) return meta;
  }
  return {};
}

AmdDisplayDmubImageError amd_display_parse_dmub_image(ConstByteView file, AmdDisplayDmubImage* out) {
  if (file.size() < kDmcubHeaderBytes) [[unlikely]] return AmdDisplayDmubImageError::Truncated;
  const uint32_t size_bytes = le32_at(file, 0);
  const uint32_t header_size = le32_at(file, 4);
  const uint32_t ucode_version = le32_at(file, 16);
  const uint32_t payload_offset = le32_at(file, 24);
  const uint32_t inst_const_bytes = le32_at(file, 32);
  const uint32_t bss_data_bytes = le32_at(file, 36);
  if (header_size < kDmcubHeaderBytes) [[unlikely]] return AmdDisplayDmubImageError::BadHeader;
  if (size_bytes > file.size()) [[unlikely]] return AmdDisplayDmubImageError::Truncated;
  if (payload_offset < header_size) [[unlikely]] return AmdDisplayDmubImageError::BadLayout;
  // inst_const then bss_data from the payload offset: check without overflow.
  const uint64_t payload_bytes = uint64_t(inst_const_bytes) + bss_data_bytes;
  if (payload_offset > file.size() || payload_bytes > file.size() - payload_offset) [[unlikely]] return AmdDisplayDmubImageError::Truncated;
  if (inst_const_bytes < kDmubPspHeaderBytes + kFooters[0]) [[unlikely]] return AmdDisplayDmubImageError::BadLayout;

  AmdDisplayDmubImage image;
  image.ucode_version = ucode_version;
  image.inst_const_signed = file.subview(payload_offset, inst_const_bytes);
  image.bss_data = file.subview(uint64_t(payload_offset) + inst_const_bytes, bss_data_bytes);
  // The footer size is not in the file: the first footer with which the metadata is found wins, else 256.
  image.footer_bytes = kFooters[0];
  for (uint32_t footer : kFooters) {
    if (inst_const_bytes < kDmubPspHeaderBytes + footer) break;
    const ConstByteView body = image.inst_const_signed.subview(kDmubPspHeaderBytes, inst_const_bytes - kDmubPspHeaderBytes - footer);
    const AmdDisplayDmubMeta meta = amd_display_find_dmub_meta(body, image.bss_data);
    if (meta.found) {
      image.footer_bytes = footer;
      image.meta = meta;
      break;
    }
  }
  image.inst_const = image.inst_const_signed.subview(kDmubPspHeaderBytes, inst_const_bytes - kDmubPspHeaderBytes - image.footer_bytes);
  *out = image;
  return AmdDisplayDmubImageError::Ok;
}

bool amd_display_dmub_layout(const AmdDisplayDmubImage& image, uint32_t vbios_bytes, AmdDisplayDmubLayout* out) {
  AmdDisplayDmubLayout layout;
  if (image.inst_const.size() > 0xFFFFFFFFu || image.bss_data.size() > 0xFFFFFFFFu) [[unlikely]] return false;
  layout.inst_const_bytes = uint32_t(image.inst_const.size());
  layout.bss_bytes = uint32_t(image.bss_data.size());
  layout.vbios_bytes = vbios_bytes;
  const bool meta = image.meta.found;
  layout.trace_bytes = meta && image.meta.trace_buffer_size != 0 ? image.meta.trace_buffer_size : kDmubDefaultTraceBytes;
  layout.fw_state_bytes = meta && image.meta.fw_region_size != 0 ? image.meta.fw_region_size : kDmubDefaultRegionBytes;
  const uint32_t meta_shared = meta ? image.meta.shared_state_size : 0;
  layout.shared_state_bytes = meta_shared > kDmubSharedStateDefaultBytes ? meta_shared : kDmubSharedStateDefaultBytes;

  const uint64_t sizes[kDmubWindowCount] = {
      layout.inst_const_bytes, kDmubStackBytes,       layout.bss_bytes,         vbios_bytes,
      kDmubMailboxBytes,       layout.trace_bytes,    layout.fw_state_bytes,    kDmubScratchBytes,
      kDmubFams2ConfigV2Bytes, layout.shared_state_bytes, kDmubLsdmaBytes,      kDmubCursorOffloadV1Bytes,
  };
  uint64_t top = 0;
  for (uint32_t i = 0; i < kDmubWindowCount; ++i) {
    const uint64_t size = align_up(sizes[i], 64);   // every input is below 2^32: no wrap in 64 bits
    if (size > 0xFFFFFFFFu) [[unlikely]] return false;
    const uint64_t base = align_up(top, 256);
    layout.window[i].offset = base;
    layout.window[i].size = uint32_t(size);
    top = base + size;
  }
  layout.total_bytes = align_up(top, 4096);
  *out = layout;
  return true;
}

}  // namespace hardware::amd_display

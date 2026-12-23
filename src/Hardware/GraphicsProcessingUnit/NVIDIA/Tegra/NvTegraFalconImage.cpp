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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFalconImage.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr uint64_t round_chunk(uint64_t bytes) { return (bytes + kFalconChunkBytes - 1) & ~uint64_t{kFalconChunkBytes - 1}; }

// A section of `size` bytes at `base + offset` must end inside `limit`; the chunks the DMA moves for it end at `base + offset + round(size)`.
bool section_inside(uint64_t base, const NvTegraFalconSection& section, uint64_t limit, uint64_t* chunk_end) {
  const uint64_t start = base + section.offset;   // (32-bit values: no 64-bit overflow)
  if (start > limit || section.size > limit - start) [[unlikely]] return false;
  *chunk_end = start + round_chunk(section.size);
  return true;
}

uint64_t larger(uint64_t a, uint64_t b) { return a > b ? a : b; }

}  // namespace

const char* falcon_image_error_name(NvTegraFalconImageError error) {
  switch (error) {
    case NvTegraFalconImageError::None: return "ok";
    case NvTegraFalconImageError::Truncated: return "truncated";
    case NvTegraFalconImageError::BadMagic: return "bad magic";
    case NvTegraFalconImageError::BadVersion: return "bad version";
    case NvTegraFalconImageError::BadSize: return "bad size";
    case NvTegraFalconImageError::BadOsHeader: return "bad OS header";
    case NvTegraFalconImageError::BadSection: return "bad code or data section";
    case NvTegraFalconImageError::BadFce: return "bad FCE";
    case NvTegraFalconImageError::BadDescriptor: return "bad RISC-V descriptor";
  }
  return "?";
}

NvTegraFalconImageError parse_falcon_image(ConstByteView image, bool vic, NvTegraFalconImage* out) {
  *out = NvTegraFalconImage{};
  ByteReader header(image);
  const uint32_t magic = header.le32();
  const uint32_t version = header.le32();
  const uint32_t size = header.le32();
  const uint32_t os_header_offset = header.le32();
  const uint32_t os_data_offset = header.le32();
  const uint32_t os_size = header.le32();
  const uint32_t fce_header_offset = vic ? header.le32() : 0;
  const uint32_t fce_data_offset = vic ? header.le32() : 0;
  if (!header.ok()) [[unlikely]] return NvTegraFalconImageError::Truncated;
  if (magic != kFalconMagicNvidia && magic != kFalconMagicAlt) [[unlikely]] return NvTegraFalconImageError::BadMagic;
  if (version != 1) [[unlikely]] return NvTegraFalconImageError::BadVersion;
  // The size field names the image; the file may be longer (padding), never shorter.
  const uint32_t header_bytes = vic ? kFalconVicHeaderBytes : kFalconBinHeaderBytes;
  if (size > image.size() || size < header_bytes) [[unlikely]] return NvTegraFalconImageError::BadSize;
  // The payload [os_data_offset, os_data_offset + os_size) lies inside; DMATRFBASE takes it >> 8, so it must be 256-byte aligned.
  if (os_data_offset > size || os_size > size - os_data_offset || (os_data_offset & (kFalconChunkBytes - 1)) != 0) [[unlikely]] {
    return NvTegraFalconImageError::BadOsHeader;
  }
  if (os_header_offset > size || kFalconOsHeaderBytes > size - os_header_offset) [[unlikely]] return NvTegraFalconImageError::BadOsHeader;
  ByteReader os(image.subview(os_header_offset, kFalconOsHeaderBytes));
  out->code.offset = os.le32();
  out->code.size = os.le32();
  out->data.offset = os.le32();
  out->data.size = os.le32();
  if (!os.ok()) [[unlikely]] return NvTegraFalconImageError::Truncated;   // (cannot happen: the window was checked)
  out->bin_data_offset = os_data_offset;
  // Code and data inside the image (the chunks past their ends read the zero padding of the buffer).
  uint64_t code_end = 0, data_end = 0;
  if (out->code.size == 0 || !section_inside(os_data_offset, out->code, size, &code_end) || !section_inside(os_data_offset, out->data, size, &data_end))
      [[unlikely]] {
    return NvTegraFalconImageError::BadSection;
  }
  out->load_bytes = larger(round_chunk(image.size()), larger(code_end, data_end));
  if (!vic) return NvTegraFalconImageError::None;

  // VIC's FCE words (8.2): byte offsets from the start of the image.
  out->new_vic_firmware = fce_data_offset == 0 || fce_data_offset == kFceNone;
  if (out->new_vic_firmware) return NvTegraFalconImageError::None;
  if (fce_header_offset > size || kFceSizeOffset + 4 > size - fce_header_offset) [[unlikely]] return NvTegraFalconImageError::BadFce;
  ByteReader fce(image.subview(fce_header_offset + kFceSizeOffset, 4));
  const uint32_t fce_size = fce.le32();
  // VIC_SET_FCE_UCODE_OFFSET takes the address >> 8: the FCE data must be 256-byte aligned to be addressable.
  if (!fce.ok() || fce_size == 0 || fce_data_offset > size || fce_size > size - fce_data_offset || (fce_data_offset & (kFalconChunkBytes - 1)) != 0)
      [[unlikely]] {
    return NvTegraFalconImageError::BadFce;
  }
  out->fce_present = true;
  out->fce_size = fce_size;
  out->fce_data_offset = fce_data_offset;
  return NvTegraFalconImageError::None;
}

NvTegraFalconImageError parse_riscv_descriptor(ConstByteView descriptor, uint64_t image_bytes, NvTegraFalconImage* out) {
  *out = NvTegraFalconImage{};
  ByteReader reader(descriptor);
  (void)reader.skip(uint64_t{kRiscvDescriptorReservedWords} * 4);
  out->data.offset = reader.le32();
  out->data.size = reader.le32();
  out->code.offset = reader.le32();
  out->code.size = reader.le32();
  if (!reader.ok()) [[unlikely]] return NvTegraFalconImageError::Truncated;
  if (image_bytes == 0 || image_bytes > UINT32_MAX) [[unlikely]] return NvTegraFalconImageError::BadSize;
  uint64_t code_end = 0, data_end = 0;
  if (out->code.size == 0 || !section_inside(0, out->code, image_bytes, &code_end) || !section_inside(0, out->data, image_bytes, &data_end)) [[unlikely]] {
    return NvTegraFalconImageError::BadDescriptor;
  }
  out->bin_data_offset = 0;
  out->new_vic_firmware = true;
  out->load_bytes = larger(round_chunk(image_bytes), larger(code_end, data_end));
  return NvTegraFalconImageError::None;
}

}  // namespace hardware::nv_tegra

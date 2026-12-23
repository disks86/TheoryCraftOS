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

// The firmware images of the host1x Falcon engines (docs/Hardware/Nvidia/Tegra.md 8.2): the bin header, the OS header, VIC's FCE words and the
// RISC-V descriptor of the Tegra264 VIC. Images are untrusted: every offset is checked, so that every 256-byte DMA chunk the boot moves (8.3)
// lies inside the buffer the image is copied into (load_bytes()).
//
//   NvTegraFalconImage image;
//   if (parse_falcon_image(bytes, /*vic=*/true, &image) != NvTegraFalconImageError::None) return -EINVAL;
//   image.code.offset, image.data.size, image.fce_present, ...
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kFalconMagicNvidia = 0x10de, kFalconMagicAlt = 0x10fe;
inline constexpr uint32_t kFalconBinHeaderBytes = 24;        // 6 words
inline constexpr uint32_t kFalconVicHeaderBytes = 32;        // + the FCE header and data offsets (words 6 and 7)
inline constexpr uint32_t kFalconOsHeaderBytes = 16;
inline constexpr uint32_t kFceNone = 0xa5a5a5a5;             // FCE data offset of firmware without a separate FCE (also 0)
inline constexpr uint32_t kFceSizeOffset = 8;                // the FCE size is the u32 at FCE header + 8
inline constexpr uint32_t kRiscvDescriptorReservedWords = 74;
inline constexpr uint32_t kRiscvDescriptorBytes = (kRiscvDescriptorReservedWords + 4) * 4;
inline constexpr uint32_t kFalconChunkBytes = 256;

struct NvTegraFalconSection {
  uint32_t offset = 0;   // from bin_data_offset
  uint32_t size = 0;
};

struct NvTegraFalconImage {
  uint32_t bin_data_offset = 0;     // os_data_offset (0 for a RISC-V image): what DMATRFBASE points at
  NvTegraFalconSection code, data;
  // VIC Falcon firmware with a separate FCE (8.2): its size and where its data starts (from the start of the image).
  bool fce_present = false;
  uint32_t fce_size = 0;
  uint32_t fce_data_offset = 0;
  // VIC: the FCE data offset field was 0 or 0xa5a5a5a5 ("new" firmware, 7.5: context isolation possible).
  bool new_vic_firmware = false;
  // The bytes the engine may fetch from the image's buffer: every section rounded up to whole 256-byte chunks, at least the image.
  uint64_t load_bytes = 0;
};

enum class NvTegraFalconImageError : uint8_t { None, Truncated, BadMagic, BadVersion, BadSize, BadOsHeader, BadSection, BadFce, BadDescriptor };
const char* falcon_image_error_name(NvTegraFalconImageError error);

// A Falcon image (bin header, OS header; with `vic`, the FCE words). The size field must not exceed the file (the file may carry padding).
[[nodiscard]] NvTegraFalconImageError parse_falcon_image(ConstByteView image, bool vic, NvTegraFalconImage* out);
// A RISC-V image of `image_bytes` described by its `.desc` file (code and data offsets from the start of the image).
[[nodiscard]] NvTegraFalconImageError parse_riscv_descriptor(ConstByteView descriptor, uint64_t image_bytes, NvTegraFalconImage* out);

}  // namespace hardware::nv_tegra

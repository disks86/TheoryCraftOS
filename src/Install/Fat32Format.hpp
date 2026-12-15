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

// Makes a new, empty FAT32 volume (Microsoft's FAT specification, "fatgen103", the layout mkfs.fat -F 32 and Windows' format make): the boot
// sector with its backup in sector 6, the FSInfo sector with its backup in sector 7, two FATs, and a root directory of one cluster that holds
// the volume label. The first data cluster starts on a cluster boundary of the partition, so that clusters line up with flash pages.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/StorageDevice/IStorageDevice.hpp"
#include "Utility/StringView.hpp"

namespace install {

enum class FormatStatus : uint8_t {
  Ok,
  BadBlockSize,   // the device's blocks are not 512 to 4096 bytes and a power of two
  TooSmall,       // fewer than the 65525 clusters that make a volume FAT32 (some 33 MiB with 512-byte sectors)
  TooLarge,       // more than FAT32 can address (fat32_max_blocks)
  OutOfRange,     // the volume does not lie within the device
  IoError,
  OutOfMemory,
};

const char* format_status_name(FormatStatus status);

struct Fat32Geometry {
  uint32_t bytes_per_sector = 0;
  uint32_t sectors_per_cluster = 0;
  uint32_t reserved_sectors = 0;
  uint32_t fat_sectors = 0;        // of each of the two FATs
  uint32_t total_sectors = 0;
  uint32_t cluster_count = 0;
};

// The layout a volume of `block_count` blocks of `block_size` bytes gets. Cluster sizes follow Windows' defaults (4 KiB up to 8 GiB, 8 KiB up
// to 16 GiB, 16 KiB up to 32 GiB, 32 KiB above), made smaller where that leaves too few clusters for FAT32.
[[nodiscard]] FormatStatus plan_fat32(uint32_t block_size, uint64_t block_count, Fat32Geometry* out);

// Formats the `block_count` blocks of `device` from `first_block`. `label` is up to 11 characters (made upper case; characters a short name
// cannot hold become '_'); empty gives "NO NAME". `volume_id` is the serial number the volume reports.
[[nodiscard]] FormatStatus format_fat32(allocators::IAllocator& allocator, hardware::IStorageDevice& device, uint64_t first_block, uint64_t block_count,
                                        StringView label, uint32_t volume_id);

}  // namespace install

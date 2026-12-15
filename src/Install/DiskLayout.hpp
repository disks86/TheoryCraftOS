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

// The partition layout of an installed system, and the GUID Partition Table that describes it (UEFI 2.10, section 5.3).
//
// An installed disk has two partitions, both FAT32 (see docs/Installer.md):
//   1. the EFI system partition, 512 MiB: the kernel (EFI/BOOT/BOOTX64.EFI) and the CPU microcode (firmware/), which the firmware starts from;
//   2. the primary partition, the rest of the disk (at most what FAT32 can address): "/" of the running system.
// Both start on a 1 MiB boundary, as every partitioning tool does today, so that they line up with the erase blocks of flash and the
// physical sectors of disks with 4 KiB sectors.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/StorageDevice/IStorageDevice.hpp"
#include "Hardware/StorageDevice/Partition/PartitionTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace install {

// The partition type GUIDs, as stored on disk (the first three fields little-endian).
// EFI System Partition: C12A7328-F81F-11D2-BA4B-00A0C93EC93B.
inline constexpr hardware::Guid kEfiSystemPartitionType = {{0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B}};
// Microsoft basic data (what a FAT volume that is not the ESP is): EBD0A0A2-B9E5-4433-87C0-68B6B72699C7.
inline constexpr hardware::Guid kBasicDataPartitionType = {{0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7}};

// A GUID of random bytes made a version 4 (random) GUID: RFC 9562 section 5.4 (the version in the high nibble of the third field, which is
// stored little-endian, so byte 7; the variant in byte 8).
hardware::Guid random_guid(const uint8_t (&random)[16]);

// One partition to write into the table.
struct GptPartition {
  hardware::Guid type;
  hardware::Guid unique;
  uint64_t first_block = 0;
  uint64_t last_block = 0;     // inclusive, as GPT stores it
  uint64_t attributes = 0;
  StringView name;             // ASCII, at most 36 characters
};

enum class LayoutStatus : uint8_t {
  Ok,
  BadBlockSize,     // not 512 to 4096 bytes and a power of two
  TooSmall,         // the disk cannot hold the two partitions with room for a system (kMinimumDiskBytes)
};

// Where the partitions of an installation go on a disk.
struct InstallLayout {
  uint32_t block_size = 0;
  uint64_t block_count = 0;
  uint64_t esp_first = 0, esp_blocks = 0;
  uint64_t root_first = 0, root_blocks = 0;
  uint64_t unused_blocks = 0;      // left free at the end: past what FAT32 can address on a very large disk, and the alignment slack
};

inline constexpr uint64_t kAlignmentBytes = 1ull << 20;
inline constexpr uint64_t kEspBytes = 512ull << 20;
// The smallest disk an installation is allowed on: the ESP, and a primary partition with room for the system's files (some 600 MiB today) and
// for the user's.
inline constexpr uint64_t kMinimumDiskBytes = 2ull << 30;

// The most a FAT32 volume can hold with sectors of `block_size` bytes: its sector count is a 32-bit field, and it has fewer than 0x0FFFFFF5
// clusters of at most 32 KiB.
uint64_t fat32_max_blocks(uint32_t block_size);

[[nodiscard]] LayoutStatus plan_install_layout(uint32_t block_size, uint64_t block_count, InstallLayout* out);

// The protective MBR, both GPT headers and both partition entry arrays for `partitions`, written to `device` (which has the block size and
// count the layout was planned for). Everything else on the disk is left as it was. The entry array has the usual 128 entries of 128 bytes.
// False when a partition lies outside the usable blocks or overlaps another, when there are more than 128, or when a write fails.
[[nodiscard]] bool write_gpt(allocators::IAllocator& allocator, hardware::IStorageDevice& device, const hardware::Guid& disk_guid, ArrayView<const GptPartition> partitions);

// The partition table's own blocks: the first (2 + array) and the last (1 + array) blocks of the disk. Zeroing them before anything else is
// written means that a disk whose installation stopped half-way does not show the old table any more.
[[nodiscard]] bool erase_partition_tables(allocators::IAllocator& allocator, hardware::IStorageDevice& device);

// Zeroes `count` blocks from `lba`: by the device when it can (StorageInfo::write_zeroes), else by writing zeros a piece at a time.
[[nodiscard]] bool zero_blocks(allocators::IAllocator& allocator, hardware::IStorageDevice& device, uint64_t lba, uint64_t count);

}  // namespace install

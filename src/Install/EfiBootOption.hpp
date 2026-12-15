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

// The firmware's side of an installation: UEFI device paths and load options (UEFI 2.10, sections 3.1.3 and 10.3).
//
//  - A boot entry ("Boot####", with "BootOrder" saying which comes first) is an EFI_LOAD_OPTION: attributes, a description, and a device path
//    to the program to start. The installer makes one the way efibootmgr does: the short form, HD(partition, GPT, GUID, start, size) followed
//    by File(\EFI\BOOT\BOOTX64.EFI), which the firmware finds on whatever controller the disk is on.
//  - At start-up the kernel asks the firmware for the device path of the partition it was loaded from; its HD node names the partition by its
//    GPT GUID, which is how the system knows which disk it runs from (hardware::boot_partition).
#pragma once
#include <stdint.h>
#include "Hardware/StorageDevice/Partition/PartitionTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace install {

// A partition as a device path's Hard Drive node names it (MEDIA_DEVICE_PATH, MEDIA_HARDDRIVE_DP), GPT partitions only.
struct HardDriveNode {
  uint32_t partition_number = 0;   // 1-based
  uint64_t start_block = 0;        // in the disk's logical blocks
  uint64_t block_count = 0;
  hardware::Guid partition_guid;
};

// The Hard Drive node of a GPT partition in `device_path` (a whole device path, ended by its End node). False when there is none, the path
// is malformed (a node shorter than its header or running past the data) or the partition is an MBR one.
[[nodiscard]] bool find_hard_drive_node(ConstByteView device_path, HardDriveNode* out);

constexpr uint32_t kLoadOptionActive = 0x00000001;

// An EFI_LOAD_OPTION: `description` (ASCII), the device path HD(`partition`)/File(`file_path`)/End, no optional data. `file_path` uses
// backslashes, as the firmware's file system does ("\EFI\BOOT\BOOTX64.EFI").
[[nodiscard]] bool build_load_option(StringView description, const HardDriveNode& partition, StringView file_path, ByteBuffer* out);

struct LoadOptionInfo {
  uint32_t attributes = 0;
  FixedString<128> description;      // ASCII; other characters become '?'
  bool has_partition = false;
  HardDriveNode partition;
};

// Reads a load option (as GetVariable returns "Boot####"). False when it is malformed.
[[nodiscard]] bool parse_load_option(ConstByteView option, LoadOptionInfo* out);

// "BootOrder" with `number` first and every other entry after it in its old order (a repeat of `number` taken out). An odd-sized old value
// is treated as empty.
[[nodiscard]] bool boot_order_with_first(ConstByteView order, uint16_t number, ByteBuffer* out);

// The UCS-2 name of a boot variable, "Boot" and four upper-case hex digits, NUL-terminated.
void boot_variable_name(uint16_t number, uint16_t (&name)[9]);

// A GUID as text, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B" (the first three fields stored little-endian).
void format_guid(const hardware::Guid& guid, FixedString<37>* out);

// The architecture's removable-media boot program (UEFI 2.10, 3.5.1.1): "\EFI\BOOT\BOOTX64.EFI" on x86-64, BOOTAA64 on ARM64, BOOTRISCV64,
// BOOTLOONGARCH64.
StringView default_boot_program();

}  // namespace install

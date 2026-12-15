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

// Which partition the system was started from. The kernel asks the firmware, before anything else, for the device path of the volume it was
// loaded from (EFI_LOADED_IMAGE_PROTOCOL.DeviceHandle); its Hard Drive node names a GPT partition by its unique GUID (install::find_hard_drive_node).
// The disk that holds that partition is the boot disk: its primary partition becomes "/" even when it is a USB stick (a system started from
// an installation stick runs from it), its EFI system partition is the one mounted as "/EFI", and the installer never offers it as a target.
// Unknown when the firmware did not say, or the partition is an MBR one (the system then picks its volumes as before).
#pragma once
#include "Hardware/StorageDevice/Partition/PartitionTypes.hpp"

namespace hardware {

// Set once, at start-up, before other threads run.
void set_boot_partition(const Guid& partition);
// The partition's GUID; false while it is not known.
bool boot_partition(Guid* out);

}  // namespace hardware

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


#pragma once
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace filesystem {

// Opens `folder`/`name` for reading.
[[nodiscard]] inline Status open_firmware_in(IFileSystem& files, allocators::IAllocator& allocator, StringView folder, StringView name, UniquePointer<IFile>* out) {
  String path(allocator);
  if (!path.assign(folder) || !path.append("/") || !path.append(name)) [[unlikely]] return Status::OutOfMemory;
  const Status status = files.open_file(path.view(), OpenMode::Read, out);
  return status == Status::Ok && !*out ? Status::IoError : status;
}

// Opens a device's firmware file: the one the user put in /firmware on the primary partition, else the one the system came with on the boot volume.
// `name` is relative ("intel/vpu/vpu_40xx_v1.bin"); the caller has checked that it does not leave the folder. When neither opens, the first one's status.
[[nodiscard]] inline Status open_firmware(IFileSystem& files, allocators::IAllocator& allocator, StringView name, UniquePointer<IFile>* out) {
  const Status users = open_firmware_in(files, allocator, layout::kFirmware, name, out);
  if (users == Status::Ok) return users;
  return open_firmware_in(files, allocator, layout::kBootFirmware, name, out) == Status::Ok ? Status::Ok : users;
}

}  // namespace filesystem

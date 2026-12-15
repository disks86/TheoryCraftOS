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

#include "Hardware/NeuralProcessingUnit/NpuFirmwareFile.hpp"
#include "FileSystem/FirmwareFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {

namespace {
constexpr uint64_t kMaxFirmwareBytes = 32ull << 20;
// The user's files, then those the system came with.
constexpr const char* kAmdFolders[] = {filesystem::layout::kLinuxFirmwareAmdNpu, filesystem::layout::kBootFirmwareAmdNpu};
}

bool npu_read_firmware_file(filesystem::IFileSystem& file_system, allocators::IAllocator& allocator, StringView folder, StringView name, ByteBuffer& out) {
  UniquePointer<filesystem::IFile> file;
  out.clear();
  if (filesystem::open_firmware_in(file_system, allocator, folder, name, &file) != filesystem::Status::Ok) return false;
  const uint64_t size = file->size();
  if (size == 0 || size > kMaxFirmwareBytes || !out.put_zeros(size)) return false;
  uint64_t got = 0;
  if (file->read(0, out.writable_view(), &got) == filesystem::Status::Ok && got == size) return true;
  out.clear();
  return false;
}

bool amd_xdna_read_firmware(filesystem::IFileSystem& file_system, allocators::IAllocator& allocator, const AmdXdnaIdentity& identity, ByteBuffer& firmware,
                            ByteBuffer& certificate, FixedString<48>* name_used) {
  constexpr StringView kPrefix("amdnpu/");
  certificate.clear();
  if (!identity.valid() || !identity.firmware_dir || !StringView(identity.firmware_dir).starts_with(kPrefix)) return false;
  // (the driver's path ends in a slash)
  StringView id = StringView(identity.firmware_dir).substr(kPrefix.size());
  if (!id.empty() && id[id.size() - 1] == '/') id = id.first(id.size() - 1);
  const AmdXdnaLayout& layout = amd_xdna_layout(identity.model);
  for (const char* base : kAmdFolders) {
    String folder(allocator);
    if (!folder.assign(base) || !folder.append("/") || !folder.append(id)) [[unlikely]] return false;
    // (the two images of a part come from the same folder)
    if (layout.cert_firmware && !npu_read_firmware_file(file_system, allocator, folder.view(), StringView(layout.cert_firmware), certificate)) continue;
    for (const char* name : layout.firmware_names) {
      if (!name || !npu_read_firmware_file(file_system, allocator, folder.view(), StringView(name), firmware)) continue;
      if (name_used) {
        name_used->assign(id);
        name_used->append("/");
        name_used->append(name);
      }
      return true;
    }
  }
  certificate.clear();
  return false;
}

}  // namespace hardware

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
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaHw.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware {

// Reads an NPU's firmware image `folder`/`name` into `out`. False if it is not there, empty or implausibly large (the largest firmware is a few MiB).
[[nodiscard]] bool npu_read_firmware_file(filesystem::IFileSystem& file_system, allocators::IAllocator& allocator, StringView folder, StringView name, ByteBuffer& out);

// Reads an AMD NPU's firmware from /Linux/lib/firmware/amdnpu/<id>_<revision>, else from the boot volume's (the files the system comes with), the first of the model's files that is there, and says which ("17f0_11/npu_7.sbin").
// `certificate` gets the second image of the parts that need one. False if something is missing.
[[nodiscard]] bool amd_xdna_read_firmware(filesystem::IFileSystem& file_system, allocators::IAllocator& allocator, const AmdXdnaIdentity& identity, ByteBuffer& firmware,
                                          ByteBuffer& certificate, FixedString<48>* name_used);

}  // namespace hardware

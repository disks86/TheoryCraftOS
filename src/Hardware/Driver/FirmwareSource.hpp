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

// Where a driver unit's firmware images come from. A unit asks for an image by the relative name linux-firmware uses ("amdgpu/navi10_smc.bin",
// "nvidia/tu102/gsp/gsp.bin", "qcom/a660_sqe.fw", "arm/mali/arch10.8/mali_csffw.bin"); the system keeps them in the firmware folder under those names, so a
// copy of linux-firmware can be dropped in as it is.
//
// This is the existing reader generalised, not a new one: SystemFirmwareSource is the Wi-Fi drivers' FileSystemFirmwareSource (name validation, the system
// volume's /firmware then the boot volume's, the 16 MiB limit) behind the driver-unit interface. Units never open files themselves.
//
// Images are untrusted input: parse them with ByteReader (Utility/ByteStream.hpp) and firmware_slice() below, never with pointer arithmetic, and test the
// parser with truncated and bit-flipped images.
#pragma once
#include <stdint.h>
#include "Hardware/WirelessInterface/WifiFirmwareSource.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::driver {

class IFirmwareSource {
 public:
  // Replaces `out` with the whole image called `name`. False if there is none (or it is empty, too large, or the name leaves the firmware folder): the
  // unit then reports the image's name in its status and does not start what needs it.
  [[nodiscard]] virtual bool read(StringView name, ByteBuffer& out) = 0;
  // The first of `names` that is there (newest file name first, as the Linux drivers try them). `used`, if given, gets its index.
  [[nodiscard]] bool read_first(ArrayView<const StringView> names, ByteBuffer& out, uint32_t* used = nullptr) {
    for (uint32_t i = 0; i < names.size(); ++i) {
      if (read(names[i], out)) {
        if (used) *used = i;
        return true;
      }
    }
    return false;   // (a missing image is an ordinary outcome on a machine without that firmware installed)
  }

 protected:
  constexpr IFirmwareSource() = default;
  ~IFirmwareSource() = default;
};

// The system's firmware folder.
class SystemFirmwareSource final : public IFirmwareSource {
 public:
  SystemFirmwareSource(filesystem::IFileSystem& file_system, allocators::IAllocator& allocator) : files_(file_system, allocator) {}
  bool read(StringView name, ByteBuffer& out) override {
    FixedString<200> text;
    if (!wifi_firmware_name_valid(name) || !text.assign(name)) [[unlikely]] return false;
    return files_.read(text.c_str(), out);
  }

 private:
  FileSystemFirmwareSource files_;
};

// Images that are already in memory: built into the kernel image, handed over by a boot loader, or a test's.
class MemoryFirmwareSource final : public IFirmwareSource {
 public:
  struct Image {
    StringView name;
    ConstByteView bytes;
  };
  explicit MemoryFirmwareSource(ArrayView<const Image> images) : images_(images) {}
  bool read(StringView name, ByteBuffer& out) override {
    for (const Image& image : images_) {
      if (!image.name.equals(name)) continue;
      out.clear();
      return !image.bytes.empty() && out.append(image.bytes);
    }
    return false;
  }

 private:
  ArrayView<const Image> images_;
};

// The part [offset, offset + bytes) of an image, as headers describe sections ("code at 0x100, 0x4000 bytes"). False when it does not lie inside, with no
// wrap-around for any pair of values.
[[nodiscard]] inline bool firmware_slice(ConstByteView image, uint64_t offset, uint64_t bytes, ConstByteView* out) {
  return image.try_subview(offset, bytes, out);
}

}  // namespace hardware::driver

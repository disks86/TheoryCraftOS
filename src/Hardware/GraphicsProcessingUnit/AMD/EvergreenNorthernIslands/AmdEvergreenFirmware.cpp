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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFirmware.hpp"

namespace hardware::amd_evergreen {

const char* firmware_error_name(FirmwareError error) {
  switch (error) {
    case FirmwareError::None: return "none";
    case FirmwareError::Missing: return "missing";
    case FirmwareError::WrongSize: return "wrong size";
  }
  return "?";
}

bool big_endian_word(ConstByteView bytes, uint64_t index, uint32_t* value) {
  ConstByteView w;
  if (index > (UINT64_MAX / 4) || !bytes.try_subview(index * 4, 4, &w)) [[unlikely]] return false;
  *value = (uint32_t{w[0]} << 24) | (uint32_t{w[1]} << 16) | (uint32_t{w[2]} << 8) | w[3];
  return true;
}

AmdEvergreenFirmware::AmdEvergreenFirmware(allocators::IAllocator& allocator)
    : pfp_(allocator), me_(allocator), rlc_(allocator), mc_(allocator), smc_(allocator) {}

void AmdEvergreenFirmware::release() {
  for (ByteBuffer* b : buffers_) b->clear();
}

FirmwareError AmdEvergreenFirmware::load(driver::IFirmwareSource& source, const AmdEvergreenChip& chip) {
  release();
  constexpr FirmwareImage kOrder[kImages] = {FirmwareImage::Pfp, FirmwareImage::Me, FirmwareImage::Rlc, FirmwareImage::Mc,
                                             FirmwareImage::Smc};
  for (const FirmwareImage image : kOrder) {
    const char* name = chip.firmware_name(image);
    if (name == nullptr) continue;   // the chip has no image of this kind
    ByteBuffer& out = buffer(image);
    if (!source.read(StringView(name), out)) {
      out.clear();
      if (image == FirmwareImage::Smc) continue;   // optional: DPM falls back to the profile method
      failed_ = image;
      release();
      return FirmwareError::Missing;
    }
    const uint64_t size = chip.firmware_size(image);
    const uint64_t expected = image == FirmwareImage::Smc ? (size + 3) & ~uint64_t{3} : size * 4;
    if (out.size() != expected) [[unlikely]] {
      failed_ = image;
      release();
      return FirmwareError::WrongSize;
    }
  }
  return FirmwareError::None;
}

bool AmdEvergreenFirmware::word(FirmwareImage image, uint32_t index, uint32_t* value) const {
  return big_endian_word(bytes(image), index, value);
}

}  // namespace hardware::amd_evergreen

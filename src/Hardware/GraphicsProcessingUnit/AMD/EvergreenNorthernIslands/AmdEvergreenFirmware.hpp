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

// The firmware files of docs/Hardware/AMD/EvergreenNorthernIslands.md 8.1: PFP, ME, RLC, MC (BTC and Cayman) and SMC (the discrete
// chips), legacy header-less images of big-endian words. Loads them through the shared IFirmwareSource, checks every size and keeps
// the bytes for the loaders (AmdEvergreenMicrocode). Files are untrusted: only their sizes are relied on, and words are read through
// the bounds-checked view.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_evergreen {

enum class FirmwareError : uint8_t {
  None,
  Missing,       // a required image (PFP, ME, RLC; MC on BTC and Cayman) is not there: the driver refuses to start (8.1, 7.1 step 7)
  WrongSize,     // an image of another size than 8.1 states (any of the five)
  // (a read that fails for lack of memory is reported by the source as a missing image)
};
const char* firmware_error_name(FirmwareError error);

class AmdEvergreenFirmware {
 public:
  explicit AmdEvergreenFirmware(allocators::IAllocator& allocator);
  AmdEvergreenFirmware(const AmdEvergreenFirmware&) = delete;
  AmdEvergreenFirmware& operator=(const AmdEvergreenFirmware&) = delete;

  // Every image of the chip. On an error nothing stays loaded and `failed()` names the image. A missing SMC file is not an error: DPM
  // is then unavailable (has(Smc) false) and power management uses the profile method (8.1).
  [[nodiscard]] FirmwareError load(driver::IFirmwareSource& source, const AmdEvergreenChip& chip);
  void release();

  bool has(FirmwareImage image) const { return !buffer(image).view().empty(); }
  FirmwareImage failed() const { return failed_; }
  ConstByteView bytes(FirmwareImage image) const { return buffer(image).view(); }
  // Word i of a word image (PFP, ME, RLC, MC), big-endian in the file; the count is bytes / 4.
  uint32_t word_count(FirmwareImage image) const { return static_cast<uint32_t>(bytes(image).size() / 4); }
  [[nodiscard]] bool word(FirmwareImage image, uint32_t index, uint32_t* value) const;
  // DPM possible: both the SMC and the RLC image are there (8.1).
  bool dpm_possible() const { return has(FirmwareImage::Smc) && has(FirmwareImage::Rlc); }

 private:
  static constexpr uint32_t kImages = 5;
  const ByteBuffer& buffer(FirmwareImage image) const { return *buffers_[static_cast<uint32_t>(image)]; }
  ByteBuffer& buffer(FirmwareImage image) { return *buffers_[static_cast<uint32_t>(image)]; }
  ByteBuffer pfp_, me_, rlc_, mc_, smc_;
  ByteBuffer* buffers_[kImages] = {&pfp_, &me_, &rlc_, &mc_, &smc_};
  FirmwareImage failed_ = FirmwareImage::Pfp;
};

// Big-endian dword i of `bytes`; false past the end.
[[nodiscard]] bool big_endian_word(ConstByteView bytes, uint64_t index, uint32_t* value);

}  // namespace hardware::amd_evergreen

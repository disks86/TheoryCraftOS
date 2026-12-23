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

// The two A2xx microcode images (docs/Hardware/Qualcomm/AdrenoA2xx.md 8): finding them, checking them, and what they say about the CP.
//
// Both are little-endian dword arrays whose dword 0 is not uploaded. The PM4 (ME) image is one header dword plus whole 3-dword instructions (KGSL
// rejects any other size); its dword 1 is the version, 0 in the legacy images that have no protected mode. The PFP image is one header dword plus
// one-dword instructions; dword 5 is reported as its version. Images are untrusted input: every rule is checked before anything is uploaded.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a2xx {

inline constexpr uint32_t kMeInstructionDwords = 3;
inline constexpr uint32_t kMeRamInstructions = 768;    // what the linux-firmware PM4 images fill (8)
inline constexpr uint32_t kPfpRamInstructions = 288;
// The A225 IOMMU sync lock needs PM4 >= 0x225011 and PFP >= 0x225002 (8).
inline constexpr uint32_t kSyncLockPm4Version = 0x225011, kSyncLockPfpVersion = 0x225002;

enum class ImageRule : uint8_t {
  Ok,
  Empty,          // no microcode after the header dword
  NotDwords,      // not a whole number of dwords
  NotInstructions,// PM4: not 4 + 12 x n bytes
  TooLarge,       // more instructions than the microcode RAM holds
};
const char* image_rule_name(ImageRule rule);
// The PM4 rule: 4 + 12 x n bytes with 1 <= n <= 768.
[[nodiscard]] ImageRule check_pm4_image(ConstByteView file);
// The PFP rule: 4 + 4 x n bytes with 1 <= n <= 288.
[[nodiscard]] ImageRule check_pfp_image(ConstByteView file);

enum class FirmwareError : uint8_t {
  None,
  NoSource,      // no firmware source on this image (or not yet mounted)
  MissingPm4,
  MissingPfp,
  BadPm4,
  BadPfp,
  OutOfMemory,
};
const char* firmware_error_name(FirmwareError error);

// Both images of a chip, read and checked.
class AdrenoA2xxFirmware {
 public:
  explicit AdrenoA2xxFirmware(allocators::IAllocator& allocator) : pm4_file_(allocator), pfp_file_(allocator) {}

  // Reads the chip's images: "qcom/<name>" then "<name>" for the PM4 image, then the PFP image from the location that worked first (8). On failure
  // nothing is kept and missing_name() names the image that was missing or bad.
  [[nodiscard]] FirmwareError load(driver::IFirmwareSource* source, const ChipIdentity& chip);
  // Takes images from memory that the caller keeps alive (tests, built-in images); the same checks.
  [[nodiscard]] FirmwareError adopt(ConstByteView pm4, ConstByteView pfp);

  bool loaded() const { return loaded_; }
  const adreno_cs::FirmwareImage& pm4() const { return pm4_; }
  const adreno_cs::FirmwareImage& pfp() const { return pfp_; }
  // PM4 dword 1 / PFP dword 5.
  uint32_t pm4_version() const { return pm4_version_; }
  uint32_t pfp_version() const { return pfp_version_; }
  // Legacy PM4 (version word 0): no protected mode (CP_ME_INIT dword 15 = 0, no CP_SET_PROTECTED_MODE).
  bool supports_protection() const { return pm4_version_ != 0; }
  // A225 with new enough microcode: the CP_TEST_TWO_MEMS / CP_WAIT_FOR_ME lock KGSL uses around SoC-IOMMU switches.
  bool supports_iommu_sync_lock(const ChipInfo& chip) const {
    return chip.a225 && pm4_version_ >= kSyncLockPm4Version && pfp_version_ >= kSyncLockPfpVersion;
  }
  // The location index that worked (0 "qcom/<name>", 1 "<name>").
  uint32_t location() const { return location_; }
  const char* missing_name() const { return missing_; }
  void release();

 private:
  [[nodiscard]] FirmwareError parse();
  ByteBuffer pm4_file_, pfp_file_;
  ConstByteView pm4_view_, pfp_view_;
  adreno_cs::FirmwareImage pm4_, pfp_;
  uint32_t pm4_version_ = 0, pfp_version_ = 0;
  uint32_t location_ = 0;
  const char* missing_ = "";
  bool loaded_ = false;
};

}  // namespace hardware::adreno_a2xx

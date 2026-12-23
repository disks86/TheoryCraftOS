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

// The two microcode images of an A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 8): read once at start, kept for every resume and recovery.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a3xx {

enum class FirmwareStatus : uint8_t { Ok, NoSource, Missing, BadImage };
const char* firmware_status_name(FirmwareStatus status);

class AdrenoA3xxFirmware {
 public:
  explicit AdrenoA3xxFirmware(allocators::IAllocator& allocator) : pm4_file_(allocator), pfp_file_(allocator) {}
  AdrenoA3xxFirmware(const AdrenoA3xxFirmware&) = delete;
  AdrenoA3xxFirmware& operator=(const AdrenoA3xxFirmware&) = delete;

  // Reads the chip's PM4 and PFP files (8.1: "qcom/<name>" first, then "<name>"). On failure `failed_name()` names the file that is missing or bad and
  // nothing is kept.
  [[nodiscard]] FirmwareStatus load(driver::IFirmwareSource* source, const ChipInfo& chip);
  bool loaded() const { return loaded_; }
  const adreno_cs::FirmwareImage& pm4() const { return pm4_; }
  const adreno_cs::FirmwareImage& pfp() const { return pfp_; }
  // The version words (8.2: PM4 dword 1, PFP dword 5; 0 when the image is too short to have one). Diagnostic only.
  uint32_t pm4_version() const { return pm4_version_; }
  uint32_t pfp_version() const { return pfp_version_; }
  const char* failed_name() const { return failed_; }
  void release();

 private:
  ByteBuffer pm4_file_, pfp_file_;
  adreno_cs::FirmwareImage pm4_, pfp_;
  uint32_t pm4_version_ = 0, pfp_version_ = 0;
  const char* failed_ = "";
  bool loaded_ = false;
};

}  // namespace hardware::adreno_a3xx

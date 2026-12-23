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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFirmware.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a2xx {

namespace {

// "qcom/<name>" (location 0) or "<name>" (location 1).
bool read_at(driver::IFirmwareSource& source, StringView name, uint32_t location, ByteBuffer& out) {
  if (location == 1) return source.read(name, out);
  FixedString<128> prefixed;
  if (!prefixed.append(StringView("qcom/")) || !prefixed.append(name)) [[unlikely]] return false;
  return source.read(prefixed.view(), out);
}

}  // namespace

const char* image_rule_name(ImageRule rule) {
  switch (rule) {
    case ImageRule::Ok: return "ok";
    case ImageRule::Empty: return "no microcode";
    case ImageRule::NotDwords: return "not whole dwords";
    case ImageRule::NotInstructions: return "not whole 3-dword instructions";
    case ImageRule::TooLarge: return "larger than the microcode RAM";
  }
  return "?";
}

ImageRule check_pm4_image(ConstByteView file) {
  if (file.size() % 4 != 0) [[unlikely]] return ImageRule::NotDwords;
  if (file.size() <= 4) [[unlikely]] return ImageRule::Empty;
  if ((file.size() - 4) % (kMeInstructionDwords * 4) != 0) [[unlikely]] return ImageRule::NotInstructions;
  if ((file.size() - 4) / (kMeInstructionDwords * 4) > kMeRamInstructions) [[unlikely]] return ImageRule::TooLarge;
  return ImageRule::Ok;
}

ImageRule check_pfp_image(ConstByteView file) {
  if (file.size() % 4 != 0) [[unlikely]] return ImageRule::NotDwords;
  if (file.size() <= 4) [[unlikely]] return ImageRule::Empty;
  if ((file.size() - 4) / 4 > kPfpRamInstructions) [[unlikely]] return ImageRule::TooLarge;
  return ImageRule::Ok;
}

const char* firmware_error_name(FirmwareError error) {
  switch (error) {
    case FirmwareError::None: return "ok";
    case FirmwareError::NoSource: return "no firmware source";
    case FirmwareError::MissingPm4: return "no PM4 image";
    case FirmwareError::MissingPfp: return "no PFP image";
    case FirmwareError::BadPm4: return "bad PM4 image";
    case FirmwareError::BadPfp: return "bad PFP image";
    case FirmwareError::OutOfMemory: return "out of memory";
  }
  return "?";
}

void AdrenoA2xxFirmware::release() {
  pm4_file_.clear();
  pfp_file_.clear();
  pm4_view_ = ConstByteView();
  pfp_view_ = ConstByteView();
  pm4_ = adreno_cs::FirmwareImage();
  pfp_ = adreno_cs::FirmwareImage();
  pm4_version_ = pfp_version_ = 0;
  loaded_ = false;
}

FirmwareError AdrenoA2xxFirmware::load(driver::IFirmwareSource* source, const ChipIdentity& chip) {
  release();
  missing_ = chip.pm4_firmware();
  if (!source) [[unlikely]] return FirmwareError::NoSource;
  uint32_t location = 0;
  if (!read_at(*source, chip.pm4_firmware(), 0, pm4_file_)) {
    location = 1;
    if (!read_at(*source, chip.pm4_firmware(), 1, pm4_file_)) [[unlikely]] return FirmwareError::MissingPm4;
  }
  // Linux remembers the location that worked and tries it first for the next image.
  missing_ = chip.info().pfp_firmware;
  if (!read_at(*source, chip.info().pfp_firmware, location, pfp_file_) && !read_at(*source, chip.info().pfp_firmware, 1 - location, pfp_file_))
      [[unlikely]] {
    release();
    return FirmwareError::MissingPfp;
  }
  location_ = location;
  pm4_view_ = pm4_file_.view();
  pfp_view_ = pfp_file_.view();
  const FirmwareError error = parse();
  if (error != FirmwareError::None) [[unlikely]] {
    const char* bad = error == FirmwareError::BadPm4 ? chip.pm4_firmware() : chip.info().pfp_firmware;
    release();
    missing_ = bad;
    return error;
  }
  missing_ = "";
  return FirmwareError::None;
}

FirmwareError AdrenoA2xxFirmware::adopt(ConstByteView pm4, ConstByteView pfp) {
  release();
  pm4_view_ = pm4;
  pfp_view_ = pfp;
  const FirmwareError error = parse();
  if (error != FirmwareError::None) [[unlikely]] {
    release();
    missing_ = error == FirmwareError::BadPm4 ? "pm4" : "pfp";
    return error;
  }
  missing_ = "";
  return FirmwareError::None;
}

FirmwareError AdrenoA2xxFirmware::parse() {
  if (check_pm4_image(pm4_view_) != ImageRule::Ok || !pm4_.parse(pm4_view_)) [[unlikely]] return FirmwareError::BadPm4;
  if (check_pfp_image(pfp_view_) != ImageRule::Ok || !pfp_.parse(pfp_view_)) [[unlikely]] return FirmwareError::BadPfp;
  const Optional<uint32_t> pm4_version = adreno_cs::pm4_version(pm4_);
  if (!pm4_version) [[unlikely]] return FirmwareError::BadPm4;
  pm4_version_ = *pm4_version;
  // PFP dword 5 is informational; an image shorter than 6 dwords has no version word (0).
  const Optional<uint32_t> pfp_version = adreno_cs::pfp_version(pfp_);
  pfp_version_ = pfp_version ? *pfp_version : 0;
  loaded_ = true;
  return FirmwareError::None;
}

}  // namespace hardware::adreno_a2xx

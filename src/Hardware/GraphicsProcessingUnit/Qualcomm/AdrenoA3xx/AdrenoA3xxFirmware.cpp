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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFirmware.hpp"

namespace hardware::adreno_a3xx {

const char* firmware_status_name(FirmwareStatus status) {
  switch (status) {
    case FirmwareStatus::Ok: return "ok";
    case FirmwareStatus::NoSource: return "no firmware source";
    case FirmwareStatus::Missing: return "missing";
    case FirmwareStatus::BadImage: return "bad image";
  }
  return "?";
}

void AdrenoA3xxFirmware::release() {
  pm4_ = adreno_cs::FirmwareImage();
  pfp_ = adreno_cs::FirmwareImage();
  pm4_file_.clear();
  pfp_file_.clear();
  pm4_version_ = pfp_version_ = 0;
  loaded_ = false;
}

FirmwareStatus AdrenoA3xxFirmware::load(driver::IFirmwareSource* source, const ChipInfo& chip) {
  release();
  failed_ = chip.pm4_firmware;
  if (!source) [[unlikely]] return FirmwareStatus::NoSource;
  if (!adreno_cs::read_firmware(*source, chip.pm4_firmware, pm4_file_)) [[unlikely]] return FirmwareStatus::Missing;
  if (!pm4_.parse(pm4_file_.view())) [[unlikely]] {
    release();
    return FirmwareStatus::BadImage;
  }
  failed_ = chip.pfp_firmware;
  if (!adreno_cs::read_firmware(*source, chip.pfp_firmware, pfp_file_)) [[unlikely]] {
    release();
    return FirmwareStatus::Missing;
  }
  if (!pfp_.parse(pfp_file_.view())) [[unlikely]] {
    release();
    return FirmwareStatus::BadImage;
  }
  const Optional<uint32_t> pm4_version = adreno_cs::pm4_version(pm4_);
  const Optional<uint32_t> pfp_version = adreno_cs::pfp_version(pfp_);
  pm4_version_ = pm4_version.has_value() ? pm4_version.value() : 0;
  pfp_version_ = pfp_version.has_value() ? pfp_version.value() : 0;
  failed_ = "";
  loaded_ = true;
  return FirmwareStatus::Ok;
}

}  // namespace hardware::adreno_a3xx

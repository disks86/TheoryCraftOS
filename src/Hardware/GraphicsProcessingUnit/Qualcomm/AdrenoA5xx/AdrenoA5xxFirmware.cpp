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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a5xx {

const char* firmware_status_name(FirmwareStatus status) {
  switch (status) {
    case FirmwareStatus::Ok: return "ok";
    case FirmwareStatus::NoSource: return "no firmware source";
    case FirmwareStatus::Missing: return "firmware file missing";
    case FirmwareStatus::BadImage: return "bad firmware image";
    case FirmwareStatus::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

FirmwareStatus AdrenoA5xxFirmware::load_cp_image(driver::IFirmwareSource& source, allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map,
                                                 const char* name, AdrenoA5xxGpuBuffer& out, bool* where_am_i) {
  ByteBuffer file(allocator);
  if (!adreno_cs::read_firmware(source, StringView(name), file)) [[unlikely]] {
    missing_ = name;
    return FirmwareStatus::Missing;
  }
  adreno_cs::FirmwareImage image;
  if (!image.parse(file.view())) [[unlikely]] return FirmwareStatus::BadImage;
  if (where_am_i) *where_am_i = adreno_cs::check_a5xx_pfp(image).where_am_i;
  const ConstByteView loaded = image.loaded_bytes();
  if (!out.create(allocator, map, loaded.size(), kMapReadOnly)) [[unlikely]] return FirmwareStatus::OutOfMemory;
  if (!out.view().first(loaded.size()).copy_from(loaded)) [[unlikely]] {
    (void)out.release(map);
    return FirmwareStatus::OutOfMemory;
  }
  out.clean();
  return FirmwareStatus::Ok;
}

FirmwareStatus AdrenoA5xxFirmware::load_gpmu(driver::IFirmwareSource& source, allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const char* name) {
  ByteBuffer file(allocator);
  if (!adreno_cs::read_firmware(source, StringView(name), file)) [[unlikely]] {
    missing_ = name;
    return FirmwareStatus::Missing;
  }
  GpmuFirmware gpmu;
  if (!gpmu.parse(file.view())) {
    // Section 8: no IB, the GPMU load and start are skipped and the GPU runs without GPMU features.
    gpmu_error_ = gpmu.error();
    return FirmwareStatus::Ok;
  }
  if (!gpmu_ib_.create(allocator, map, gpmu_ib_bytes(gpmu.microcode_dwords()), kMapReadOnly)) [[unlikely]] return FirmwareStatus::OutOfMemory;
  const uint32_t dwords = build_gpmu_load_ib(gpmu, gpmu_ib_.view());
  if (dwords == 0) [[unlikely]] {
    (void)gpmu_ib_.release(map);
    return FirmwareStatus::BadImage;
  }
  gpmu_ib_.clean();
  gpmu_ib_dwords_ = dwords;
  return FirmwareStatus::Ok;
}

FirmwareStatus AdrenoA5xxFirmware::load(driver::IFirmwareSource* source, allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const ChipInfo& chip) {
  if (loaded_) return FirmwareStatus::Ok;
  missing_ = nullptr;
  if (!source) [[unlikely]] {
    missing_ = kPm4Firmware;
    return FirmwareStatus::NoSource;
  }
  gpmu_error_ = GpmuImageError::None;
  FirmwareStatus status = load_cp_image(*source, allocator, map, kPm4Firmware, pm4_, nullptr);
  if (status == FirmwareStatus::Ok) status = load_cp_image(*source, allocator, map, kPfpFirmware, pfp_, &where_am_i_);
  if (status == FirmwareStatus::Ok && chip.has_gpmu()) status = load_gpmu(*source, allocator, map, chip.gpmu_firmware);
  if (status != FirmwareStatus::Ok) [[unlikely]] {
    const char* missing = missing_;
    (void)release(map);
    missing_ = missing;
    return status;
  }
  loaded_ = true;
  return FirmwareStatus::Ok;
}

bool AdrenoA5xxFirmware::release(IAdrenoA5xxGpuMap& map) {
  const bool a = pm4_.release(map);
  const bool b = pfp_.release(map);
  const bool c = gpmu_ib_.release(map);
  gpmu_ib_dwords_ = 0;
  where_am_i_ = false;
  loaded_ = false;
  return a && b && c;
}

}  // namespace hardware::adreno_a5xx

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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFirmware.hpp"

namespace hardware::adreno_a8xx {
namespace {

constexpr uint8_t kKgslMajor = 8;

StringView name_or_empty(const char* name) { return name ? StringView(name) : StringView(); }

// A dword image with at least one loaded dword (section 8: the first dword is a header and is not loaded).
bool dword_image(ConstByteView file) {
  adreno_cs::FirmwareImage image;
  return image.parse(file) && image.loaded_dwords() > 0;
}

}  // namespace

FirmwareNames firmware_names(const ChipInfo& chip) {
  FirmwareNames names;
  const adreno_gmu::ChipInfo* gmu = gmu_chip(chip);
  if (!gmu) [[unlikely]] return names;
  names.sqe = name_or_empty(gmu->sqe_firmware);
  names.gmu = name_or_empty(gmu->gmu_firmware);
  names.aqe = has_aqe(chip) ? name_or_empty(gmu->aqe_firmware) : StringView();
  names.zap = name_or_empty(gmu->zap_firmware);
  return names;
}

const char* firmware_status_name(FirmwareStatus status) {
  switch (status) {
    case FirmwareStatus::Ok: return "ok";
    case FirmwareStatus::NoSource: return "no firmware source";
    case FirmwareStatus::NoSqe: return "no SQE firmware";
    case FirmwareStatus::NoGmu: return "no GMU firmware";
    case FirmwareStatus::BadSqe: return "SQE firmware is not a dword image";
    case FirmwareStatus::BadAqe: return "AQE firmware is not a dword image";
    case FirmwareStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

FirmwareStatus read_firmware_files(driver::IFirmwareSource* source, const ChipInfo& chip, FirmwareFiles* out) {
  out->has_aqe = false;
  out->missing = StringView();
  out->sqe.clear();
  out->gmu.clear();
  out->aqe.clear();
  const FirmwareNames names = firmware_names(chip);
  if (!source) [[unlikely]] {
    out->missing = names.sqe;
    return FirmwareStatus::NoSource;
  }
  if (names.sqe.empty() || !adreno_cs::read_firmware(*source, names.sqe, out->sqe)) [[unlikely]] {
    out->missing = names.sqe;
    return FirmwareStatus::NoSqe;
  }
  if (!dword_image(out->sqe.view())) [[unlikely]] return FirmwareStatus::BadSqe;
  if (names.gmu.empty() || !adreno_cs::read_firmware(*source, names.gmu, out->gmu)) [[unlikely]] {
    out->missing = names.gmu;
    return FirmwareStatus::NoGmu;
  }
  // The AQE is loaded whenever its file exists (section 8); without it the GPU runs without AQE.
  if (!names.aqe.empty() && adreno_cs::read_firmware(*source, names.aqe, out->aqe)) {
    if (!dword_image(out->aqe.view())) [[unlikely]] return FirmwareStatus::BadAqe;
    out->has_aqe = true;
  }
  return FirmwareStatus::Ok;
}

RecordSizes record_sizes(const ChipInfo& chip, ConstByteView sqe_file) {
  RecordSizes sizes;
  sizes.fixed_bytes = fixed_record_bytes(chip);
  sizes.record_bytes = sizes.fixed_bytes;
  const bool aqe = has_aqe(chip);
  sizes.aqe_bytes = aqe ? kDefaultAqeRecordBytes : 0;

  adreno_cs::FirmwareImage image;
  if (!image.parse(sqe_file)) return sizes;
  uint64_t record = 0, aqe_record = 0;
  sizes.table = adreno_cs::preempt_record_from_table(image, kKgslMajor, chip.kgsl_minor, chip.gmem_bytes, &record, &aqe_record);
  if (sizes.table != adreno_cs::PreemptTableStatus::Found) return sizes;
  sizes.table_bytes = page_round_up(record);
  sizes.table_aqe_bytes = page_round_up(aqe_record);
  sizes.table_differs = sizes.table_bytes != sizes.fixed_bytes;
  sizes.record_bytes = sizes.table_bytes > sizes.fixed_bytes ? sizes.table_bytes : sizes.fixed_bytes;
  if (aqe && sizes.table_aqe_bytes != 0) sizes.aqe_bytes = sizes.table_aqe_bytes;
  return sizes;
}

}  // namespace hardware::adreno_a8xx

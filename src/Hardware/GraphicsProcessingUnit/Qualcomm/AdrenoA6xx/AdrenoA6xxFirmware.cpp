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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a6xx {

const char* sqe_load_name(SqeLoad status) {
  switch (status) {
    case SqeLoad::Ok: return "ok";
    case SqeLoad::NoSource: return "no firmware source";
    case SqeLoad::NotFound: return "not found";
    case SqeLoad::BadImage: return "bad image";
    case SqeLoad::TooOld: return "too old";
    case SqeLoad::NoMemory: return "out of memory";
  }
  return "unknown";
}

SqeLoadReport load_sqe(driver::IFirmwareSource* source, allocators::IAllocator& allocator, const ChipInfo& chip, AdrenoA6xxGpuMemory& memory,
                       adreno_gmu::AdrenoGmuSqe& sqe) {
  SqeLoadReport report;
  report.name = chip.entry ? chip.entry->sqe_firmware : nullptr;
  sqe.release(memory);
  if (!chip.entry || !chip.gmu || !report.name) [[unlikely]] {
    report.status = SqeLoad::BadImage;
    return report;
  }
  if (!source) [[unlikely]] {
    report.status = SqeLoad::NoSource;
    return report;
  }
  ByteBuffer file(allocator);
  if (!adreno_gmu::read_firmware(*source, StringView(report.name), file, &report.lookup)) [[unlikely]] {
    report.status = SqeLoad::NotFound;
    return report;
  }
  // The split first, so that a bad file is told apart from an old one (load() answers BadImage for both kinds of parse failure).
  adreno_gmu::SqeImage image;
  if (adreno_gmu::parse_sqe(file.view(), &image) != adreno_gmu::SqeStatus::Ok) [[unlikely]] {
    report.status = SqeLoad::BadImage;
    return report;
  }
  report.version_word = image.version_word;
  switch (sqe.load(memory, *chip.gmu, file.view(), ConstByteView())) {
    case adreno_gmu::AdrenoGmuSqe::Status::Ok: break;
    case adreno_gmu::AdrenoGmuSqe::Status::TooOld: report.status = SqeLoad::TooOld; return report;
    case adreno_gmu::AdrenoGmuSqe::Status::NoMemory: report.status = SqeLoad::NoMemory; return report;
    case adreno_gmu::AdrenoGmuSqe::Status::BadImage:
    case adreno_gmu::AdrenoGmuSqe::Status::NotLoaded: report.status = SqeLoad::BadImage; return report;
  }
  // The buffer was written through the CPU's cacheable view: make it reach memory before CP_SQE_INSTR_BASE points at it.
  if (!memory.clean_at(sqe.sqe_address())) [[unlikely]] {
    sqe.release(memory);
    report.status = SqeLoad::NoMemory;
    return report;
  }
  report.where_am_i = sqe.supports_where_am_i();
  report.status = SqeLoad::Ok;
  return report;
}

const char* rgmu_load_name(RgmuLoad status) {
  switch (status) {
    case RgmuLoad::Ok: return "ok";
    case RgmuLoad::NotRgmu: return "no RGMU image for this chip";
    case RgmuLoad::NoSource: return "no firmware source";
    case RgmuLoad::NotFound: return "not found";
    case RgmuLoad::BadImage: return "not a raw RGMU image";
  }
  return "unknown";
}

RgmuLoadReport load_rgmu_firmware(driver::IFirmwareSource* source, const ChipInfo& chip, ByteBuffer& out) {
  RgmuLoadReport report;
  out.clear();
  report.name = chip.entry ? chip.entry->gmu_firmware : nullptr;
  if (!chip.entry || !chip.gmu || chip.gmu->power != adreno_gmu::PowerControl::Rgmu || !report.name) [[unlikely]] {
    report.status = RgmuLoad::NotRgmu;
    return report;
  }
  if (!source) [[unlikely]] {
    report.status = RgmuLoad::NoSource;
    return report;
  }
  if (!adreno_gmu::read_firmware(*source, StringView(report.name), out, &report.lookup)) [[unlikely]] {
    out.clear();
    report.status = RgmuLoad::NotFound;
    return report;
  }
  adreno_gmu::AdrenoGmuImage image;
  if (image.parse_raw(out.view()) != adreno_gmu::GmuImageStatus::Ok) [[unlikely]] {
    out.clear();
    report.status = RgmuLoad::BadImage;
    return report;
  }
  report.status = RgmuLoad::Ok;
  return report;
}

adreno_gmu::SpeedBinStatus read_speed_bin(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipInfo& chip, const ConstByteView* cell, adreno_gmu::SpeedBin* out) {
  return adreno_gmu::read_speed_bin(map, *chip.gmu, cell, chip.entry->speed_bins, out);
}

uint64_t chip_id_parameter(const ChipInfo& chip, const adreno_gmu::SpeedBin& bin) {
  const uint64_t id = chip.chip_id;
  return chip.entry->revn == 0 ? id | uint64_t{bin.reported} << 32 : id;
}

}  // namespace hardware::adreno_a6xx

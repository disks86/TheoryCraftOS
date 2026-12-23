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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

static_assert(g6::kCpMeCntl == g7::kCpMeCntl && g6::kCpPfpUcodeAddr == g7::kCpPfpUcodeAddr && g6::kCpCeUcodeAddr == g7::kCpCeUcodeAddr);
static_assert(g6::kCpMeRamWaddr == g7::kCpMeRamWaddr && g6::kCpMeRamData == g7::kCpMeRamData);
constexpr uint32_t kGraphicsHalt = g6::kCpMeCntl_CpMeHalt.mask() | g6::kCpMeCntl_CpPfpHalt.mask() | g6::kCpMeCntl_CpCeHalt.mask();
constexpr uint32_t kComputeHalt = g7::kCpMecCntl_MecMe1Halt.mask() | g7::kCpMecCntl_MecMe2Halt.mask();
constexpr uint32_t kSettleUs = 50;

}  // namespace

const char* cp_load_status_name(CpLoadStatus status) {
  switch (status) {
    case CpLoadStatus::Loaded: return "loaded";
    case CpLoadStatus::MissingImage: return "CP firmware missing";
    case CpLoadStatus::EmptyImage: return "CP firmware empty";
  }
  return "unknown";
}

void AmdSiCp::halt_graphics(bool halt) {
  access_.write(g6::kCpMeCntl, halt ? kGraphicsHalt : 0);
  if (halt && access_.generation() == Generation::Gfx6) access_.write(g6::kScratchUmsk, 0);
  access_.time().delay_us(kSettleUs);
}

void AmdSiCp::halt_compute(bool halt) {
  if (access_.generation() != Generation::Gfx7) return;
  access_.write(g7::kCpMecCntl, halt ? kComputeHalt : 0);
  if (!halt) access_.time().delay_us(kSettleUs);
}

void AmdSiCp::load_image(uint32_t address_register, uint32_t data_register, const AmdSiFirmwareImage& image) {
  access_.write(address_register, 0);
  const uint32_t words = image.word_count();
  for (uint32_t i = 0; i < words; ++i) access_.write(data_register, image.word(i));
  const bool version = access_.generation() == Generation::Gfx7 && !image.legacy();
  access_.write(address_register, version ? image.ucode_version() : 0);
}

CpLoadResult AmdSiCp::load(const AmdSiFirmware& firmware) {
  CpLoadResult result;
  const bool gfx7 = access_.generation() == Generation::Gfx7;
  const bool second_mec = gfx7 && chip_info(chip_).mec_count > 1;
  // Every image first, so that a missing one leaves the engines as they were.
  constexpr FirmwareKind kNeeded[] = {FirmwareKind::Pfp, FirmwareKind::Ce, FirmwareKind::Me, FirmwareKind::Mec, FirmwareKind::Mec2};
  for (const FirmwareKind kind : kNeeded) {
    if ((kind == FirmwareKind::Mec && !gfx7) || (kind == FirmwareKind::Mec2 && !second_mec)) continue;
    const AmdSiFirmwareImage& image = firmware.image(kind);
    if (!image.present()) [[unlikely]] {
      result.missing = kind;
      return result;
    }
    if (image.word_count() == 0) [[unlikely]] {
      result.status = CpLoadStatus::EmptyImage;
      result.missing = kind;
      return result;
    }
  }
  // Step 1.
  access_.write(g6::kCpMeCntl, kGraphicsHalt);
  if (!gfx7) access_.write(g6::kScratchUmsk, 0);
  access_.time().delay_us(kSettleUs);
  if (gfx7) access_.write(g7::kCpMecCntl, kComputeHalt);
  // Steps 2 to 4.
  const AmdSiFirmwareImage& pfp = firmware.image(FirmwareKind::Pfp);
  const AmdSiFirmwareImage& ce = firmware.image(FirmwareKind::Ce);
  const AmdSiFirmwareImage& me = firmware.image(FirmwareKind::Me);
  load_image(g6::kCpPfpUcodeAddr, g6::kCpPfpUcodeData, pfp);
  load_image(g6::kCpCeUcodeAddr, g6::kCpCeUcodeData, ce);
  load_image(g6::kCpMeRamWaddr, g6::kCpMeRamData, me);
  result.pfp_words = pfp.word_count();
  result.ce_words = ce.word_count();
  result.me_words = me.word_count();
  if (!gfx7) {
    access_.write(g6::kCpPfpUcodeAddr, 0);
    access_.write(g6::kCpCeUcodeAddr, 0);
    access_.write(g6::kCpMeRamWaddr, 0);
    access_.write(g6::kCpMeRamRaddr, 0);
  } else {
    // Step 5.
    const AmdSiFirmwareImage& mec = firmware.image(FirmwareKind::Mec);
    load_image(g7::kCpMecMe1UcodeAddr, g7::kCpMecMe1UcodeData, mec);
    result.mec_words = mec.word_count();
    if (second_mec) {
      const AmdSiFirmwareImage& mec2 = firmware.image(FirmwareKind::Mec2);
      load_image(g7::kCpMecMe2UcodeAddr, g7::kCpMecMe2UcodeData, mec2);
      result.mec2_words = mec2.word_count();
    }
  }
  result.status = CpLoadStatus::Loaded;
  return result;
}

}  // namespace hardware::amd_si

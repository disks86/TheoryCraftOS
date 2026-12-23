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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;

// A loaded word image of exactly the chip's size.
bool image_ready(const AmdEvergreenChip& chip, const AmdEvergreenFirmware& firmware, FirmwareImage image) {
  return firmware.has(image) && firmware.word_count(image) == chip.firmware_size(image);
}

// Writes every word of `image` to `data` (an auto-incrementing port).
void stream_words(driver::IRegisterSpace& mmio, const AmdEvergreenFirmware& firmware, FirmwareImage image, uint32_t data) {
  const uint32_t count = firmware.word_count(image);
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t word = 0;
    if (!firmware.word(image, i, &word)) [[unlikely]] return;   // (cannot happen: i < count)
    mmio.write32(data, word);
  }
}

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

}  // namespace

bool load_cp_microcode(AmdEvergreenHardware& hw, const AmdEvergreenFirmware& firmware) {
  if (!image_ready(hw.chip, firmware, FirmwareImage::Pfp) || !image_ready(hw.chip, firmware, FirmwareImage::Me)) [[unlikely]] {
    return false;
  }
  driver::IRegisterSpace& mmio = hw.mmio;
  // Step 1.
  mmio.write32(eg::kCpMeCntl, eg::kCpMeCntl_CpMeHalt.mask() | eg::kCpMeCntl_CpPfpHalt.mask());
  if (hw.chip.cayman_path()) {
    mmio.write32(eg::kScratchUmsk, 0);
  } else {
    // Step 2 (Evergreen path).
    uint32_t cntl = eg::kCpRbCntl_RbNoUpdate.mask() | (15u << eg::kCpRbCntl_RbBlkszShift) | (3u << eg::kCpRbCntl_RbBufszShift);
    if (kBigEndianHost) cntl |= eg::kCpRbCntl_BufSwap32bit.mask();
    mmio.write32(eg::kCpRbCntl, cntl);
  }
  // Step 3.
  mmio.write32(eg::kCpPfpUcodeAddr, 0);
  stream_words(mmio, firmware, FirmwareImage::Pfp, eg::kCpPfpUcodeData);
  mmio.write32(eg::kCpPfpUcodeAddr, 0);
  // Step 4.
  mmio.write32(eg::kCpMeRamWaddr, 0);
  stream_words(mmio, firmware, FirmwareImage::Me, eg::kCpMeRamData);
  mmio.write32(eg::kCpPfpUcodeAddr, 0);
  mmio.write32(eg::kCpMeRamWaddr, 0);
  mmio.write32(eg::kCpMeRamRaddr, 0);
  return true;
}

bool load_rlc(AmdEvergreenHardware& hw, const AmdEvergreenFirmware& firmware, const RlcBufferAddresses* igp_buffers) {
  const AmdEvergreenChip& chip = hw.chip;
  if (!image_ready(chip, firmware, FirmwareImage::Rlc)) [[unlikely]] return false;
  if (chip.igp() && igp_buffers == nullptr) [[unlikely]] return false;
  driver::IRegisterSpace& mmio = hw.mmio;
  // Step 1.
  mmio.write32(eg::kRlcCntl, 0);
  mmio.write32(eg::kRlcHbCntl, 0);
  if (chip.igp()) {
    // Step 2.
    if (chip.is(Family::Aruba)) {
      const ChipConfig& config = chip.config();
      const uint32_t fused = (mmio.read32(eg::kCcGcShaderPipeConfig) >> 16) | (0xFFFFFFFFu << config.simds_per_se);
      const uint32_t active = static_cast<uint32_t>(__builtin_popcount(~fused));
      if (active == uint32_t{config.simds_per_se} * config.shader_engines) {
        mmio.write32(eg::kTnRlcLbAlwaysActiveSimdMask, 3u | (3u << (16 * config.shader_engines)));
        mmio.write32(eg::kTnRlcLbParams, 0x00601004);
        mmio.write32(eg::kTnRlcLbInitSimdMask, 0xFFFFFFFF);
        mmio.write32(eg::kTnRlcLbCntrInit, 0);
        mmio.write32(eg::kTnRlcLbCntrMax, 0x00002000);
      }
    } else {
      mmio.write32(eg::kRlcHbWptrLsbAddr, 0);
      mmio.write32(eg::kRlcHbWptrMsbAddr, 0);
    }
    mmio.write32(eg::kTnRlcSaveAndRestoreBase, static_cast<uint32_t>(igp_buffers->save_restore >> 8));
    mmio.write32(eg::kTnRlcClearStateRestoreBase, static_cast<uint32_t>(igp_buffers->clear_state >> 8));
  } else {
    // Step 3.
    for (const uint32_t r : {eg::kRlcHbBase, eg::kRlcHbRptr, eg::kRlcHbWptr, eg::kRlcHbWptrLsbAddr, eg::kRlcHbWptrMsbAddr}) {
      mmio.write32(r, 0);
    }
  }
  // Step 4.
  mmio.write32(eg::kRlcMcCntl, 0);
  mmio.write32(eg::kRlcUcodeCntl, 0);
  // Step 5.
  const uint32_t count = firmware.word_count(FirmwareImage::Rlc);
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t word = 0;
    if (!firmware.word(FirmwareImage::Rlc, i, &word)) [[unlikely]] return false;
    mmio.write32(eg::kRlcUcodeAddr, i);
    mmio.write32(eg::kRlcUcodeData, word);
  }
  mmio.write32(eg::kRlcUcodeAddr, 0);
  // Step 6.
  uint32_t cntl = eg::kRlcCntl_RlcEnable.mask();
  if (chip.igp()) cntl |= eg::kRlcCntl_GfxPowerGatingEnable.mask() | eg::kRlcCntl_GfxPowerGatingSrc.mask();
  mmio.write32(eg::kRlcCntl, cntl);
  return true;
}

void stop_rlc(AmdEvergreenHardware& hw) { hw.mmio.write32(eg::kRlcCntl, 0); }

ArrayView<const tables::IoDebugEntry> mc_io_debug_table(const AmdEvergreenChip& chip) {
  switch (chip.family()) {
    case Family::Barts: return tables::kBartsIoDebug;
    case Family::Turks: return tables::kTurksIoDebug;
    case Family::Caicos: return tables::kCaicosIoDebug;
    case Family::Cayman: return tables::kCaymanIoDebug;
    default: return {};
  }
}

McFirmwareOutcome load_mc_firmware(AmdEvergreenHardware& hw, const AmdEvergreenFirmware& firmware) {
  McFirmwareOutcome outcome;
  const AmdEvergreenChip& chip = hw.chip;
  if (!chip.has_mc_firmware()) return outcome;
  if (!image_ready(chip, firmware, FirmwareImage::Mc)) [[unlikely]] {
    outcome.result = McFirmwareResult::NoImage;
    return outcome;
  }
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t type = (mmio.read32(ni::kMcSeqMisc0) & ni::kMcSeqMisc0_McSeqMisc0Gddr5Mask) >> 28;
  if (type != ni::kMcSeqMisc0_McSeqMisc0Gddr5Value) {
    outcome.result = McFirmwareResult::NotGddr5;
    return outcome;
  }
  if ((mmio.read32(ni::kMcSeqSupCntl) & ni::kMcSeqSupCntl_Run.mask()) != 0) {
    outcome.result = McFirmwareResult::AlreadyRunning;
    return outcome;
  }
  // Step 1.
  mmio.write32(ni::kMcSeqSupCntl, 0x8);
  mmio.write32(ni::kMcSeqSupCntl, 0x10);
  // Step 2.
  for (const tables::IoDebugEntry& pair : mc_io_debug_table(chip)) {
    mmio.write32(ni::kMcSeqIoDebugIndex, pair.index);
    mmio.write32(ni::kMcSeqIoDebugData, pair.data);
  }
  // Step 3.
  stream_words(mmio, firmware, FirmwareImage::Mc, ni::kMcSeqSupPgm);
  // Step 4.
  mmio.write32(ni::kMcSeqSupCntl, 0x8);
  mmio.write32(ni::kMcSeqSupCntl, 0x4);
  mmio.write32(ni::kMcSeqSupCntl, 0x1);
  // Step 5: a time-out is not an error (8.4); it is reported to the caller for the log.
  const uint32_t done = ni::kMcIoPadCntlD0_MemFallOutCmd.mask();
  outcome.training_complete = mmio.poll32(ni::kMcIoPadCntlD0, done, done, hw.time, defs::kUsecTimeout, 1);
  outcome.result = McFirmwareResult::Loaded;
  return outcome;
}

bool AmdEvergreenSmc::upload(const AmdEvergreenFirmware& firmware) {
  const AmdEvergreenChip& chip = hw_.chip;
  if (!chip.has_smc_firmware() || !firmware.has(FirmwareImage::Smc)) [[unlikely]] return false;
  const ConstByteView file = firmware.bytes(FirmwareImage::Smc);
  const uint32_t bytes = chip.firmware_size(FirmwareImage::Smc);
  if (file.size() < bytes) [[unlikely]] return false;
  const ArrayView<const uint32_t> vectors = chip.smc_vectors();
  if (vectors.empty()) [[unlikely]] return false;
  if (bytes > sram_.limit() || defs::kSmcFirmwareAddress > sram_.limit() - bytes) [[unlikely]] return false;   // checked before step 1
  // Step 1.
  halt();
  // Step 2.
  sram_.clear();
  // Step 3 (the SRAM limit is checked by the window before anything is written).
  if (!sram_.copy_big_endian(defs::kSmcFirmwareAddress, file.first(bytes))) [[unlikely]] return false;
  // Step 4: the vector words are already the big-endian dwords for 0x218.. (Dpm companion section 5).
  for (uint32_t i = 0; i < vectors.size(); ++i) hw_.mmio.write32(defs::kSmcIsrFfd8Ffdb + 4 * i, vectors[i]);
  return true;
}

void AmdEvergreenSmc::halt() {
  hw_.mmio.clear_bits32(defs::kSmcIo, defs::kSmcIoRstN);
  hw_.mmio.clear_bits32(defs::kSmcIo, defs::kSmcIoClkEn);
}

void AmdEvergreenSmc::start() {
  hw_.mmio.set_bits32(defs::kSmcIo, defs::kSmcIoClkEn);
  hw_.mmio.set_bits32(defs::kSmcIo, defs::kSmcIoRstN);
}

bool AmdEvergreenSmc::running() {
  const uint32_t io = hw_.mmio.read32(defs::kSmcIo);
  constexpr uint32_t kBoth = defs::kSmcIoClkEn | defs::kSmcIoRstN;
  return (io & kBoth) == kBoth;
}

SmcResponse AmdEvergreenSmc::send(uint8_t message) {
  SmcResponse response;
  if (!running()) [[unlikely]] return response;
  hw_.mmio.update32(defs::kSmcMsg, eg::kSmcMsg_HostSmcMsg.mask(), message);
  response.sent = true;
  uint32_t last = 0;
  const bool answered = driver::IRegisterSpace::poll(hw_.time, defs::kUsecTimeout, 1, [&] {
    last = hw_.mmio.read32(defs::kSmcMsg);
    return eg::kSmcMsg_HostSmcResp.take(last) != 0;
  });
  response.value = answered ? static_cast<uint8_t>(eg::kSmcMsg_HostSmcResp.take(last)) : 0;
  return response;
}

bool AmdEvergreenSmc::wait_for_inactive() {
  return hw_.mmio.poll32(defs::kSmcIo, defs::kSmcIoStopMode, defs::kSmcIoStopMode, hw_.time, defs::kUsecTimeout, 1);
}

bool AmdEvergreenSmc::table_address(uint32_t header_offset, uint16_t* address) {
  const bool cayman_only = header_offset == kFanTable || header_offset == kCacTable || header_offset == kMcArbDramAutoRefreshTable ||
                           header_offset == kSpllTable;
  const bool known = header_offset == kSoftRegisters || header_offset == kStateTable || header_offset == kMcRegisterTable || cayman_only;
  if (!known || (cayman_only && !hw_.chip.is(Family::Cayman))) [[unlikely]] return false;
  uint32_t value = 0;
  if (!sram_.read(defs::kSmcFirmwareAddress + header_offset, &value)) [[unlikely]] return false;
  *address = static_cast<uint16_t>(value & 0xFFFF);
  return true;
}

}  // namespace hardware::amd_evergreen

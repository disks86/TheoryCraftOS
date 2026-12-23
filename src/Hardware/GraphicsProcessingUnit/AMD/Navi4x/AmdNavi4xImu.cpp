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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xImu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xTables.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {
namespace {

// Streams a little-endian dword image to a data register (the image size is a multiple of 4, checked by the parsers).
void stream(AmdNavi4xMmio& mmio, reg::Reg data, ConstByteView bytes) {
  ByteReader reader(bytes);
  while (reader.remaining() >= 4) mmio.write(data, reader.le32());
}

void load_ram(AmdNavi4xMmio& mmio, reg::Reg addr, reg::Reg data, ConstByteView bytes, uint32_t version) {
  mmio.write(addr, 0);
  stream(mmio, data, bytes);
  mmio.write(addr, version);
}

}  // namespace

bool program_imu_rlc_ram(AmdNavi4xMmio& mmio, uint64_t vram_start, uint64_t vram_end) {
  uint32_t words[kImuRamEntryCount];
  for (uint32_t i = 0; i < kImuRamEntryCount; ++i) {
    words[i] = mmio.word(kImuRamEntries[i].reg);
    if (words[i] == kNoWord) [[unlikely]] return false;
  }
  mmio.write(reg::kGfxImuRlcRamIndex, 2);
  for (uint32_t i = 0; i < kImuRamEntryCount; ++i) {
    const ImuRamEntry& entry = kImuRamEntries[i];
    uint32_t value = entry.value;
    if (entry.patch == ImuPatch::kFbStart) value = static_cast<uint32_t>(vram_start >> 24);
    if (entry.patch == ImuPatch::kFbEnd) value = static_cast<uint32_t>(vram_end >> 24);
    mmio.write(reg::kGfxImuRlcRamAddrHigh, 0);
    mmio.write(reg::kGfxImuRlcRamAddrLow, words[i] | entry.address_mask);
    mmio.write(reg::kGfxImuRlcRamData, value);
  }
  mmio.write(reg::kGfxImuRlcRamAddrHigh, 0);
  mmio.write(reg::kGfxImuRlcRamAddrLow, 0);
  mmio.write(reg::kGfxImuRlcRamData, 0);
  (void)mmio.update(reg::kGfxImuRlcRamIndex, reg::kGfxImuRlcRamIndex_RamValid.mask(), reg::kGfxImuRlcRamIndex_RamValid.mask());
  return true;
}

void imu_load(AmdNavi4xMmio& mmio, const ImuImage& image) {
  load_ram(mmio, reg::kGfxImuIRamAddr, reg::kGfxImuIRamData, image.iram, image.version);
  load_ram(mmio, reg::kGfxImuDRamAddr, reg::kGfxImuDRamData, image.dram, image.version);
}

void imu_setup(AmdNavi4xMmio& mmio, bool debug_mode) {
  mmio.write(reg::kGfxImuC2pmsgAccessCtrl0, 0x00FFFFFFu);
  mmio.write(reg::kGfxImuC2pmsgAccessCtrl1, 0x0000FFFFu);
  if (debug_mode) {
    (void)mmio.update(reg::kGfxImuC2pmsg16, 1u, 1u);
    (void)mmio.update(reg::kGfxImuScratch10, 0x20010007u, 0x20010007u);
  }
}

bool imu_start(AmdNavi4xMmio& mmio) {
  (void)mmio.update(reg::kGfxImuCoreCtrl, 1u, 0u);
  return mmio.poll(reg::kGfxImuGfxResetCtrl, 0x1Fu, 0x1Fu);
}

void rlc_direct_load(AmdNavi4xMmio& mmio, const RlcImage& image) {
  mmio.write(reg::kRlcGpmUcodeAddr, kRlcGpmUcodeStart);
  stream(mmio, reg::kRlcGpmUcodeData, image.code);
  mmio.write(reg::kRlcGpmUcodeAddr, image.header.ucode_version);
  if (image.minor < 2) return;
  load_ram(mmio, reg::kRlcLx6IramAddr, reg::kRlcLx6IramData, image.iram, image.header.ucode_version);
  load_ram(mmio, reg::kRlcLx6DramAddr, reg::kRlcLx6DramData, image.dram, image.header.ucode_version);
  const uint32_t mask = reg::kRlcLx6Cntl_PdebugEnable.mask() | reg::kRlcLx6Cntl_Breset.mask();
  (void)mmio.update(reg::kRlcLx6Cntl, mask, reg::kRlcLx6Cntl_PdebugEnable.mask());
}

bool program_rlc_bootloader(AmdNavi4xMmio& mmio, uint64_t entry_address, uint64_t vram_base, uint32_t entry_bytes) {
  if (entry_address < vram_base || entry_bytes > reg::kGfxImuRlcBootloaderSize_Size.mask()) [[unlikely]] return false;
  const uint64_t address = entry_address - vram_base;
  mmio.write(reg::kGfxImuRlcBootloaderAddrHi, static_cast<uint32_t>(address >> 32));
  mmio.write(reg::kGfxImuRlcBootloaderAddrLo, static_cast<uint32_t>(address));
  mmio.write(reg::kGfxImuRlcBootloaderSize, entry_bytes);
  return true;
}

void backdoor_start_without_dpm(AmdNavi4xMmio& mmio) {
  const uint32_t threads = reg::kRlcGpmThreadEnable_Thread0Enable.mask() | reg::kRlcGpmThreadEnable_Thread1Enable.mask();
  (void)mmio.update(reg::kRlcGpmThreadEnable, threads, threads);
  (void)mmio.write_field(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32, 1);
}

}  // namespace hardware::amd_navi4x

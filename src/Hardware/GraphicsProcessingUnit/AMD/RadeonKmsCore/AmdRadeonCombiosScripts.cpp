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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyRegisters.hpp"

namespace hardware::amd_radeon {

namespace {

namespace lr = legacy::radeon_reg;

constexpr uint32_t kMemPowerUpComplete = 0x3, kMemPowerUpCompleteR300 = 0xf;   // 8.3 masks of MEM_STR_CNTL
constexpr uint32_t kSdramModeKeep = 0xffff0000, kSdramResetKeep = 0x6fffffff;     // 8.3
constexpr uint32_t kMemAddressMappingMask = 0xff00;                                // 4.3: MEM_CNTL bits 15:8
constexpr uint8_t kMappingNoDoubling = 0x25;
constexpr uint8_t kSil164Address = 0x38;
// LegacyDisplay 8.2: the built-in SiI 164 set-up, register and value.
constexpr uint8_t kSil164Init[5][2] = {{0x08, 0x30}, {0x09, 0x00}, {0x0a, 0x90}, {0x0c, 0x89}, {0x08, 0x3b}};

}  // namespace

const char* script_status_name(ScriptStatus status) {
  switch (status) {
    case ScriptStatus::Ok: return "ok";
    case ScriptStatus::Absent: return "absent";
    case ScriptStatus::Truncated: return "truncated";
    case ScriptStatus::Malformed: return "malformed";
    case ScriptStatus::I2cFailed: return "I2C write failed";
    case ScriptStatus::NoI2c: return "no I2C path";
  }
  return "?";
}

// ---- 8.1

ScriptStatus AmdRadeonCombiosScripts::run_mmio(uint32_t offset) {
  if (offset == 0) return ScriptStatus::Absent;
  for (;;) {   // every entry consumes at least 2 bytes of the image, so a read past its end ends the loop
    uint16_t word = 0;
    if (!rom_.u16(offset, &word)) [[unlikely]] return ScriptStatus::Truncated;
    if (word == 0) return ScriptStatus::Ok;
    offset += 2;
    const uint32_t command = word >> 13;
    const uint32_t reg = word & 0x1fffu;
    switch (command) {
      case 0:
      case 1: {
        uint32_t value = 0;
        if (!rom_.u32(offset, &value)) [[unlikely]] return ScriptStatus::Truncated;
        if ((reg & 3) != 0) [[unlikely]] return ScriptStatus::Malformed;
        access_.write(reg, value);
        offset += 4;
        break;
      }
      case 2:
      case 3: {
        uint32_t and_mask = 0, or_mask = 0;
        if (!rom_.u32(offset, &and_mask) || !rom_.u32(offset + 4, &or_mask)) [[unlikely]] return ScriptStatus::Truncated;
        if ((reg & 3) != 0) [[unlikely]] return ScriptStatus::Malformed;
        access_.write(reg, (access_.read(reg) & and_mask) | or_mask);
        offset += 8;
        break;
      }
      case 4: {
        uint16_t us = 0;
        if (!rom_.u16(offset, &us)) [[unlikely]] return ScriptStatus::Truncated;
        access_.time().delay_us(us);
        offset += 2;
        break;
      }
      case 5: {
        uint16_t count = 0;
        if (!rom_.u16(offset, &count)) [[unlikely]] return ScriptStatus::Truncated;
        offset += 2;
        bool done = false;
        if (reg == kMmioWaitPll) {
          for (uint32_t i = 0; i < count && !done; ++i) done = (access_.pll_read(lr::kRadeonClkPwrmgtCntl) & lr::kRadeonMcBusy) == 0;
        } else if (reg == kMmioWaitMc) {
          for (uint32_t i = 0; i < count && !done; ++i) done = (access_.read(lr::kRadeonMcStatus) & lr::kRadeonMcIdle) != 0;
        } else [[unlikely]] {
          return ScriptStatus::Malformed;
        }
        wait_timeouts_ += done ? 0 : 1;
        break;
      }
      default: [[unlikely]] return ScriptStatus::Malformed;
    }
  }
}

// ---- 8.2

ScriptStatus AmdRadeonCombiosScripts::run_pll(uint32_t offset) {
  if (offset == 0) return ScriptStatus::Absent;
  for (;;) {
    uint8_t byte = 0;
    if (!rom_.u8(offset, &byte)) [[unlikely]] return ScriptStatus::Truncated;
    if (byte == 0) return ScriptStatus::Ok;
    ++offset;
    const uint32_t command = byte >> 6;
    const uint32_t reg = byte & 0x3fu;
    if (command == 0) {
      uint32_t value = 0;
      if (!rom_.u32(offset, &value)) [[unlikely]] return ScriptStatus::Truncated;
      access_.pll_write(reg, value);
      offset += 4;
      continue;
    }
    if (command == 1) {
      uint8_t shift = 0, and_mask = 0, or_mask = 0;
      if (!rom_.u8(offset, &shift) || !rom_.u8(offset + 1, &and_mask) || !rom_.u8(offset + 2, &or_mask)) [[unlikely]] {
        return ScriptStatus::Truncated;
      }
      if (shift >= 4) [[unlikely]] return ScriptStatus::Malformed;   // a byte position a 32-bit register does not have
      const uint32_t bits = shift * 8u;
      const uint32_t value = access_.pll_read(reg);
      const uint32_t old_byte = (value >> bits) & 0xffu;
      const uint32_t new_byte = (old_byte & and_mask) | or_mask;
      access_.pll_write(reg, (value & ~(0xffu << bits)) | (new_byte << bits));
      offset += 3;
      continue;
    }
    // Commands 2 and 3: a wait chosen by the register field.
    bool done = true;
    switch (reg) {
      case 1: access_.time().delay_us(150); break;
      case 2: access_.time().delay_us(1000); break;
      case 3:
        done = false;
        for (uint32_t i = 0; i < kPllPolls && !done; ++i) done = (access_.pll_read(lr::kRadeonClkPwrmgtCntl) & lr::kRadeonMcBusy) == 0;
        break;
      case 4:
        done = false;
        for (uint32_t i = 0; i < kPllPolls && !done; ++i) done = (access_.pll_read(lr::kRadeonClkPwrmgtCntl) & lr::kRadeonDllReady) != 0;
        break;
      case 5: {
        const uint32_t value = access_.pll_read(lr::kRadeonClkPwrmgtCntl);
        if ((value & lr::kRadeonCgNo1Debug0) != 0) {
          access_.pll_write(lr::kRadeonClkPwrmgtCntl, value & ~lr::kRadeonCgNo1Debug0);
          access_.time().delay_us(10'000);
        }
        break;
      }
      default: [[unlikely]] return ScriptStatus::Malformed;
    }
    wait_timeouts_ += done ? 0 : 1;
  }
}

// ---- 8.3

ScriptStatus AmdRadeonCombiosScripts::run_ram_reset(uint32_t offset) {
  if (offset == 0) return ScriptStatus::Absent;
  const uint32_t complete = access_.chip().r300_class() ? kMemPowerUpCompleteR300 : kMemPowerUpComplete;
  for (;;) {
    uint8_t byte = 0;
    if (!rom_.u8(offset, &byte)) [[unlikely]] return ScriptStatus::Truncated;
    if (byte == 0xff) return ScriptStatus::Ok;
    ++offset;
    if (byte == 0x0f) {
      bool done = false;
      for (uint32_t i = 0; i < kRamPowerUpPolls && !done; ++i) done = (access_.read(lr::kRadeonMemStrCntl) & complete) == complete;
      wait_timeouts_ += done ? 0 : 1;
      continue;
    }
    uint16_t mode = 0;
    if (!rom_.u16(offset, &mode)) [[unlikely]] return ScriptStatus::Truncated;
    offset += 2;
    access_.write(lr::kRadeonMemSdramModeReg, (access_.read(lr::kRadeonMemSdramModeReg) & kSdramModeKeep) | mode);
    access_.write(lr::kRadeonMemSdramModeReg, (access_.read(lr::kRadeonMemSdramModeReg) & kSdramResetKeep) | uint32_t{byte} << 24);
  }
}

// ---- 4.3

bool AmdRadeonCombiosScripts::probe_memory(uint32_t mib) {
  if (mib == 0) return false;
  for (uint32_t i = mib; i-- > 0;) {
    const uint32_t index = kFrameBufferIndex | i << 20;
    access_.write_through_index(index, kProbePattern);
    if (access_.read_through_index(index) != kProbePattern) return false;
  }
  return true;
}

bool AmdRadeonCombiosScripts::memory_size(uint32_t* bytes) {
  const AmdRadeonChip& chip = access_.chip();
  if (chip.igp()) return false;
  const bool probe_chip = chip.before(Family::R200) && !chip.rn50();
  uint32_t mib = 0;
  const uint32_t detected = rom_.table(CombiosTable::DetectedMem);
  uint8_t revision = 0;
  if (detected != 0 && rom_.u8(detected, &revision) && revision < 3) {
    uint32_t mem_cntl = 0;
    uint16_t size = 0;
    if (rom_.u32(detected + 1, &mem_cntl) && rom_.u16(detected + 5, &size)) {
      if (probe_chip) access_.write(lr::kRadeonMemCntl, mem_cntl);
      mib = size;
    }
  }
  const uint32_t config = rom_.table(CombiosTable::MemConfig);
  if (mib == 0 && config != 0 && rom_.u8(config - 1, &revision)) {
    if (revision == 0 && probe_chip) {
      for (uint32_t at = config;; at += 2) {
        uint8_t size = 0, mapping = 0;
        if (!rom_.u8(at, &size) || size == 0 || !rom_.u8(at + 1, &mapping)) break;
        uint32_t candidate = mapping == kMappingNoDoubling ? size : size * 2u;
        if ((access_.read(lr::kRadeonMemCntl) & lr::kRv100HalfMode) != 0) candidate /= 2;
        access_.update(lr::kRadeonMemCntl, kMemAddressMappingMask, uint32_t{mapping} << 8);
        (void)access_.read(lr::kRadeonMemCntl);   // read back, so the mapping is in effect before the probe
        if (probe_memory(candidate)) {
          mib = candidate;
          break;
        }
      }
    } else {
      uint8_t first = 0;
      if (rom_.u8(config, &first)) mib = revision == 0 ? first : first * 2u;
    }
  }
  if (mib == 0) return false;
  if (mib >= 4096) [[unlikely]] return false;   // DETECTED_MEM can claim up to 0xffff MiB: CONFIG_MEMSIZE holds bytes in 32 bits
  const uint32_t size = mib << 20;
  access_.write(lr::kRadeonConfigMemsize, size);
  if (bytes != nullptr) *bytes = size;
  return true;
}

// ---- 8.4

bool AmdRadeonCombiosScripts::dyn_clk_hangs_on_resume(const AmdRadeonChip& chip) {
  const uint16_t vendor = chip.subsystem_vendor(), sub = chip.subsystem_device();
  if (chip.is(Family::RS480) && vendor == 0x103c) return sub == 0x308b || sub == 0x30a4 || sub == 0x30ae || sub == 0x280a;
  return chip.is(Family::RS400) && vendor == 0x1179 && sub == 0xff31;
}

ScriptStatus AmdRadeonCombiosScripts::board_init(bool resume, uint32_t* memory_bytes) {
  if (memory_bytes != nullptr) *memory_bytes = 0;
  const auto step = [](ScriptStatus status) { return status == ScriptStatus::Ok || status == ScriptStatus::Absent; };
  ScriptStatus status = run_mmio(rom_.table(CombiosTable::AsicInit1));
  if (!step(status)) [[unlikely]] return status;
  status = run_pll(rom_.table(CombiosTable::PllInit));
  if (!step(status)) [[unlikely]] return status;
  status = run_mmio(rom_.table(CombiosTable::AsicInit2));
  if (!step(status)) [[unlikely]] return status;
  if (!access_.chip().igp()) {
    status = run_mmio(rom_.table(CombiosTable::AsicInit4));
    if (!step(status)) [[unlikely]] return status;
    status = run_ram_reset(rom_.table(CombiosTable::RamReset));
    if (!step(status)) [[unlikely]] return status;
    status = run_mmio(rom_.table(CombiosTable::AsicInit3));
    if (!step(status)) [[unlikely]] return status;
    uint32_t bytes = 0;
    if (memory_size(&bytes) && memory_bytes != nullptr) *memory_bytes = bytes;
  }
  if (!(resume && dyn_clk_hangs_on_resume(access_.chip()))) {
    status = run_pll(rom_.table(CombiosTable::DynClk1));
    if (!step(status)) [[unlikely]] return status;
  }
  return ScriptStatus::Ok;
}

// ---- Section 6

ScriptStatus AmdRadeonCombiosScripts::i2c_write(const ExternalTmds& tmds, uint8_t slave, uint8_t reg, uint8_t value) {
  if (i2c_ == nullptr || !tmds.bus.valid()) [[unlikely]] return ScriptStatus::NoI2c;
  if (!i2c_->write_register(tmds.bus, slave, reg, value)) [[unlikely]] return ScriptStatus::I2cFailed;
  return ScriptStatus::Ok;
}

ScriptStatus AmdRadeonCombiosScripts::run_igp_tmds(uint32_t offset, const ExternalTmds& tmds) {
  uint8_t count = 0;
  if (!rom_.u8(offset + 3, &count)) [[unlikely]] return ScriptStatus::Truncated;
  uint32_t at = offset + 4;
  for (uint32_t i = 0; i < count; ++i) {
    uint16_t word = 0;
    if (!rom_.u16(at, &word)) [[unlikely]] return ScriptStatus::Truncated;
    at += 2;
    const uint32_t command = word >> 13;
    const uint32_t argument = word & 0x1fffu;
    switch (command) {
      case 0: {
        uint32_t value = 0;
        if (!rom_.u32(at, &value)) [[unlikely]] return ScriptStatus::Truncated;
        access_.write(argument * 4, value);
        at += 4;
        break;
      }
      case 2: {
        uint32_t and_mask = 0, or_mask = 0;
        if (!rom_.u32(at, &and_mask) || !rom_.u32(at + 4, &or_mask)) [[unlikely]] return ScriptStatus::Truncated;
        access_.write(argument * 4, (access_.read(argument * 4) & and_mask) | or_mask);
        at += 8;
        break;
      }
      case 3:
      case 4: {
        uint16_t delay = 0;
        if (!rom_.u16(at, &delay)) [[unlikely]] return ScriptStatus::Truncated;
        access_.time().delay_us(command == 3 ? delay : uint64_t{delay} * 1000);
        at += 2;
        break;
      }
      case 6: {
        uint8_t reg = 0, value = 0;
        if (!rom_.u8(at + 1, &reg) || !rom_.u8(at + 2, &value)) [[unlikely]] return ScriptStatus::Truncated;
        at += 3;   // one skipped byte, the register, the value
        const ScriptStatus status = i2c_write(tmds, static_cast<uint8_t>((argument & 0xff) >> 1), reg, value);
        if (status != ScriptStatus::Ok) [[unlikely]] return status;
        break;
      }
      default: [[unlikely]] return ScriptStatus::Malformed;
    }
  }
  return ScriptStatus::Ok;
}

ScriptStatus AmdRadeonCombiosScripts::run_ext_tmds(uint32_t offset, const ExternalTmds& tmds) {
  for (;;) {   // every entry consumes at least 2 bytes of the image
    uint16_t word = 0;
    if (!rom_.u16(offset, &word)) [[unlikely]] return ScriptStatus::Truncated;
    if (word == 0xffff) return ScriptStatus::Ok;
    offset += 2;
    const uint32_t command = word >> 13;
    const uint32_t argument = word & 0x1fffu;
    switch (command) {
      case 0: {
        // The companion notes that the reference driver does not step over this dword; a correct parser skips it.
        uint32_t value = 0;
        if (!rom_.u32(offset, &value)) [[unlikely]] return ScriptStatus::Truncated;
        access_.write(argument * 4, value);
        offset += 4;
        break;
      }
      case 2:
      case 5: {
        uint32_t and_mask = 0, or_mask = 0;
        if (!rom_.u32(offset, &and_mask) || !rom_.u32(offset + 4, &or_mask)) [[unlikely]] return ScriptStatus::Truncated;
        offset += 8;
        if (command == 2) {
          access_.write(argument * 4, (access_.read(argument * 4) & and_mask) | or_mask);
        } else {
          if (argument > AmdRadeonRegisterAccess::kPllIndexMask) [[unlikely]] return ScriptStatus::Malformed;
          access_.pll_write(argument, (access_.pll_read(argument) & and_mask) | or_mask);
        }
        break;
      }
      case 4: {
        uint16_t us = 0;
        if (!rom_.u16(offset, &us)) [[unlikely]] return ScriptStatus::Truncated;
        access_.time().delay_us(us);
        offset += 2;
        break;
      }
      case 6: {
        uint8_t value = 0;
        if (!rom_.u8(offset, &value)) [[unlikely]] return ScriptStatus::Truncated;
        offset += 1;
        if (argument > 0xff) [[unlikely]] return ScriptStatus::Malformed;   // I2C registers are 8 bits
        const ScriptStatus status = i2c_write(tmds, tmds.slave, static_cast<uint8_t>(argument), value);
        if (status != ScriptStatus::Ok) [[unlikely]] return status;
        break;
      }
      default: break;   // 1, 3, 7: skipped without data
    }
  }
}

ScriptStatus AmdRadeonCombiosScripts::external_tmds_init(const ExternalTmds& tmds) {
  if (!tmds.present) return ScriptStatus::Absent;
  if (access_.chip().igp()) {
    const uint32_t on = rom_.table(CombiosTable::TmdsPowerOn);
    uint8_t revision = 0;
    if (on != 0 && rom_.u8(on, &revision) && revision > 1) return run_igp_tmds(on, tmds);
  } else {
    const uint32_t info = rom_.table(CombiosTable::ExtTmdsInfo);
    if (info != 0) return run_ext_tmds(info + 10, tmds);
  }
  for (const auto& write : kSil164Init) {
    const ScriptStatus status = i2c_write(tmds, kSil164Address, write[0], write[1]);
    if (status != ScriptStatus::Ok) [[unlikely]] return status;
  }
  return ScriptStatus::Ok;
}

}  // namespace hardware::amd_radeon

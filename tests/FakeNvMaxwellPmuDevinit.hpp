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

// An unposted GM200+ board (FakeNvMaxwellBoard) whose VBIOS carries the PMU devinit of docs/Hardware/Nvidia/MaxwellPascal.md 7.2, and
// the PMU that runs it. Written from 7.2 steps 1-7 and the Falcon unit's document, not from the unit's code.
//
// The image (install_pmu_vbios): an option ROM for the board's device ID with a BIT header at 0x100 and the tokens
//   'I' version 1, 0x1c bytes at 0x200: the devinit tables at +0x14 / +0x16 (kTables, 0x20 bytes) and the boot scripts at +0x18 /
//       +0x1a (kBootScripts, 0x10 bytes); every other pointer 0;
//   'p' version 2, 4 bytes at 0x240: the falcon application table at kFalconTable, header {1, 6, 6, 2, 2, 0x3c}, entry 0 DEVINIT
//       (type 0x04, target 1, descriptor kDevinitApp) and entry 1 PRE_OS (type 0x01, target 1, descriptor kPreOsApp); without
//       `pre_os` entry 1 has type 0x02 (no PRE_OS); without `devinit` entry 0 has type 0x02 too (no DEVINIT application);
//   two application descriptors of 7.2 step 2: boot code 0x40 bytes, main code 0x80 bytes, data at +0x30 + 0xc0. DEVINIT starts at
//       IMEM 0x100 with its arguments at DMEM 0x800 and its data (0x200 bytes) loaded at DMEM 0x800, so that the argument block is
//       part of the data: DMEM 0x808 = P = 0x900, P + 0x08 = 0xa00 (the tables' slot), P + 0x10 = 0xb00 (the boot scripts' slot) (step
//       5). PRE_OS starts at IMEM 0x1200 (its IMEM base 0x1000), its data (0x40 bytes) at DMEM 0x900.
//
// The PMU (FakeNvMaxwellPmuDevinit) is the Falcon unit's model (tests/FakeNvFalcon.hpp, read only) at 0x10a000 with the chip's reset
// (GM200..GP100: PMC_ENABLE bit 0x2000; GP102+: falcon 0x3c0 bit 0). Its firmware (the CPU start callback), as 7.2 describes it:
//   P1. A start at DEVINIT's entry (0x10a104 = 0x100) checks what the host loaded (the boot code at IMEM 0, the main code secure
//       after it, the data at DMEM 0x800, the tables at 0xa00 and the boot scripts at 0xb00, all byte for byte from the image)
//       and that 0x10a040 held 0x5000 at the start (step 6). Then it runs the boot scripts, which set 0x02240c bit 1 (the bit 7.2 step 1
//       tests), and halts with 0x10a040 bit 13 set (step 6's completion), unless `completes` is false (it keeps running).
//   P2. A start at PRE_OS's entry (0x1200) checks its code and data and keeps running (step 7: no completion is waited for).
//   P3. Any other start is a violation, unless `next` takes it (the ACR's HS model on the same PMU, tests/FakeNvMaxwellAcr.hpp).
#pragma once
#include <stdint.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"

namespace nvmtest {

inline constexpr uint32_t kPmuRomBytes = 0x8000;
inline constexpr uint32_t kPmuFalconTable = 0x1100, kPmuDevinitApp = 0x1200, kPmuPreOsApp = 0x1800, kPmuTables = 0x1c00,
                          kPmuBootScripts = 0x1d00;
inline constexpr uint32_t kPmuTablesBytes = 0x20, kPmuBootScriptsBytes = 0x10;
inline constexpr uint32_t kDevinitEntry = 0x100, kDevinitArgs = 0x800, kDevinitData = 0x800, kDevinitDataBytes = 0x200;
inline constexpr uint32_t kPreOsImemBase = 0x1000, kPreOsEntry = 0x1200, kPreOsData = 0x900, kPreOsDataBytes = 0x40;
inline constexpr uint32_t kDevinitTablesSlot = 0xa00, kDevinitScriptsSlot = 0xb00;
inline constexpr uint32_t kBootBytes = 0x40, kCodeBytes = 0x80, kDataOffset = 0xc0;

struct PmuVbiosOptions {
  bool devinit = true;   // the falcon table has a DEVINIT entry
  bool pre_os = true;    // and a PRE_OS entry
  bool init = true;      // BIT 'I' is there
  bool falcons = true;   // BIT 'p' is there
};

// The bytes of the image, so that the PMU model can compare what the host loaded.
inline std::vector<uint8_t> pmu_vbios(uint16_t device_id, const PmuVbiosOptions& o = {}) {
  nvvbiostest::VbiosBuilder b(kPmuRomBytes);
  b.image(0, kPmuRomBytes / 512, 0x00, true, 0x40, device_id);
  std::vector<nvvbiostest::Token> tokens;
  if (o.init) tokens.push_back({'I', 1, 0x1c, 0x200});
  if (o.falcons) tokens.push_back({'p', 2, 4, 0x240});
  b.bit(0x100, tokens);
  b.u16(0x200 + 0x14, kPmuTables);
  b.u16(0x200 + 0x16, kPmuTablesBytes);
  b.u16(0x200 + 0x18, kPmuBootScripts);
  b.u16(0x200 + 0x1a, kPmuBootScriptsBytes);
  b.u32(0x240, kPmuFalconTable);
  b.bytes(kPmuFalconTable, {1, 6, 6, 2, 2, 0x3c});
  b.bytes(kPmuFalconTable + 6, {o.devinit ? uint8_t{0x04} : uint8_t{0x02}, 1});
  b.u32(kPmuFalconTable + 8, kPmuDevinitApp);
  b.bytes(kPmuFalconTable + 12, {o.pre_os ? uint8_t{0x01} : uint8_t{0x02}, 1});
  b.u32(kPmuFalconTable + 14, kPmuPreOsApp);
  const auto descriptor = [&b](uint32_t at, uint32_t entry, uint32_t args, uint32_t imem_base, uint32_t data_dmem, uint32_t data_bytes,
                               uint8_t seed) {
    b.u32(at + 0x08, entry);
    b.u32(at + 0x0c, args);
    b.u32(at + 0x10, imem_base);
    b.u32(at + 0x18, 0);
    b.u32(at + 0x1c, kBootBytes);
    b.u32(at + 0x20, kCodeBytes);
    b.u32(at + 0x24, kDataOffset);
    b.u32(at + 0x28, data_dmem);
    b.u32(at + 0x2c, data_bytes);
    for (uint32_t i = 0; i < kDataOffset + data_bytes; ++i) b.u8(at + 0x30 + i, static_cast<uint8_t>(seed + 7 * i));
  };
  descriptor(kPmuDevinitApp, kDevinitEntry, kDevinitArgs, 0, kDevinitData, kDevinitDataBytes, 0x11);
  descriptor(kPmuPreOsApp, kPreOsEntry, 0, kPreOsImemBase, kPreOsData, kPreOsDataBytes, 0x5a);
  // The argument block inside DEVINIT's data (7.2 step 5): args + 0x08 = P, P + 0x08 the tables' slot, P + 0x10 the scripts' slot.
  const uint32_t data = kPmuDevinitApp + 0x30 + kDataOffset;
  b.u32(data + (kDevinitArgs - kDevinitData) + 0x08, 0x900);
  b.u32(data + (0x900 - kDevinitData) + 0x08, kDevinitTablesSlot);
  b.u32(data + (0x900 - kDevinitData) + 0x10, kDevinitScriptsSlot);
  for (uint32_t i = 0; i < kPmuTablesBytes; ++i) b.u8(kPmuTables + i, static_cast<uint8_t>(0xe0 + i));
  for (uint32_t i = 0; i < kPmuBootScriptsBytes; ++i) b.u8(kPmuBootScripts + i, static_cast<uint8_t>(0x30 + i));
  b.fix_checksum(0, kPmuRomBytes, kPmuRomBytes - 1);
  return b.rom;
}

inline void install_pmu_vbios(FakeNvMaxwellBoard& board, const PmuVbiosOptions& o = {}) {
  const std::vector<uint8_t> rom = pmu_vbios(static_cast<uint16_t>(board.pci.info().device_id), o);
  for (size_t at = 0; at + 3 < rom.size(); at += 4) {
    const uint32_t word = uint32_t{rom[at]} | uint32_t{rom[at + 1]} << 8 | uint32_t{rom[at + 2]} << 16 | uint32_t{rom[at + 3]} << 24;
    board.bar0.poke(0x300000 + at, word);
  }
}

class FakeNvMaxwellPmuDevinit {
 public:
  // `pmu` is the PMU falcon on the board (the ACR model's, when the test has one); without it the model makes its own.
  explicit FakeNvMaxwellPmuDevinit(FakeNvMaxwellBoard& board, drivertest::FakeNvFalcon* pmu = nullptr)
      : board_(board), rom_(pmu_vbios(static_cast<uint16_t>(board.pci.info().device_id))) {
    if (!pmu) {
      using namespace hardware::nv_falcon;
      NvFalconChip chip;
      NvFalconConfig config;
      if (!nv_falcon_chip(board.chipset, &chip) || nv_falcon_config(chip, NvFalconEngine::Pmu, NvFalconEngineSpec{}, &config) != NvFalconStatus::Ok) {
        violations_.push_back("no PMU configuration for the board");
      }
      drivertest::FakeNvFalcon::Options o;
      o.base = config.base;
      o.falcon2 = config.falcon2;
      o.pmc_mask = config.pmc_enable;
      o.engine_reset = config.engine_reset;
      o.fbif = config.fbif;
      o.imem_bytes = 0x8000;
      o.dmem_bytes = 0x4000;
      own_ = std::make_unique<drivertest::FakeNvFalcon>(board.gpu, o);
      pmu = own_.get();
    }
    pmu_ = pmu;
    next = pmu->on_start;
    pmu->on_start = [this](drivertest::FakeNvFalcon& f) { started(f); };
  }
  FakeNvMaxwellPmuDevinit(const FakeNvMaxwellPmuDevinit&) = delete;
  FakeNvMaxwellPmuDevinit& operator=(const FakeNvMaxwellPmuDevinit&) = delete;

  bool completes = true;                                   // P1
  std::function<void(drivertest::FakeNvFalcon&)> next;    // P3
  uint32_t devinit_runs = 0, pre_os_starts = 0;

  drivertest::FakeNvFalcon& pmu() { return *pmu_; }
  std::vector<std::string> violations() const {
    std::vector<std::string> all = violations_;
    for (const std::string& v : pmu_->violations()) all.push_back(v);
    return all;
  }

 private:
  std::vector<uint8_t> rom(uint32_t at, uint32_t bytes) const { return std::vector<uint8_t>(rom_.begin() + at, rom_.begin() + at + bytes); }
  // The code and data of the application at `descriptor` where 7.2 step 2 puts them: boot code non-secure, main code secure.
  void check_app(drivertest::FakeNvFalcon& f, uint32_t descriptor, uint32_t imem, uint32_t data_dmem, uint32_t data_bytes, const char* name) {
    const uint32_t program = descriptor + 0x30;
    if (f.imem(imem, kBootBytes) != rom(program, kBootBytes)) violations_.push_back(std::string(name) + ": boot code not in IMEM");
    if (f.imem(imem + kBootBytes, kCodeBytes) != rom(program + kBootBytes, kCodeBytes))
      violations_.push_back(std::string(name) + ": main code not in IMEM");
    // The main code's upload starts inside the boot code's last block; the block after it holds main code only.
    if (!f.imem_secure((imem + kBootBytes) / 256 + 1))
      violations_.push_back(std::string(name) + ": main code not loaded secure");
    if (f.dmem(data_dmem, data_bytes) != rom(program + kDataOffset, data_bytes)) violations_.push_back(std::string(name) + ": data not in DMEM");
  }

  void started(drivertest::FakeNvFalcon& f) {
    const uint32_t entry = f.boot_vector_at_start();
    if (entry == kDevinitEntry) {
      ++devinit_runs;
      check_app(f, kPmuDevinitApp, 0, kDevinitData, kDevinitDataBytes, "DEVINIT");
      if (f.dmem(kDevinitTablesSlot, kPmuTablesBytes) != rom(kPmuTables, kPmuTablesBytes))
        violations_.push_back("DEVINIT: the init tables not at the slot 0x08 address");
      if (f.dmem(kDevinitScriptsSlot, kPmuBootScriptsBytes) != rom(kPmuBootScripts, kPmuBootScriptsBytes))
        violations_.push_back("DEVINIT: the boot scripts not at the slot 0x10 address");
      const uint32_t mailbox = static_cast<uint32_t>(board_.bar0.peek(0x10a040));
      if (mailbox != 0x5000) violations_.push_back("DEVINIT started without 0x10a040 = 0x5000");
      if (!completes) return;
      board_.bar0.poke(0x02240c, board_.bar0.peek(0x02240c) | 0x2);   // what the boot scripts do (7.2 step 1)
      f.halt(mailbox | 0x2000);
      return;
    }
    if (entry == kPreOsEntry) {
      ++pre_os_starts;
      // PRE_OS: boot code at its IMEM base, main code after it (it is loaded the same way, 7.2 step 7).
      check_app(f, kPmuPreOsApp, kPreOsImemBase, kPreOsData, kPreOsDataBytes, "PRE_OS");
      return;
    }
    if (next) {
      next(f);
      return;
    }
    violations_.push_back("PMU started at an entry no application has");
  }

  FakeNvMaxwellBoard& board_;
  std::vector<uint8_t> rom_;
  std::unique_ptr<drivertest::FakeNvFalcon> own_;
  drivertest::FakeNvFalcon* pmu_ = nullptr;
  std::vector<std::string> violations_;
};

}  // namespace nvmtest

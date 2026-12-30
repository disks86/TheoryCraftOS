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

// Host tests only: a model of one Falcon/RISC-V engine aperture of host1x (docs/Hardware/Nvidia/Tegra.md 5.8, 6.5, 8.3, 8.4), written from the
// document's register table and sequences with literal offsets (it includes none of the unit's headers).
//
// What it does: DMACTL reports scrubbing for a number of reads, then 0. A write of DMATRFCMD moves one 256-byte chunk from "bus memory"
// (DMATRFBASE << 8) + DMATRFFBOFFS into IMEM or DMEM at DMATRFMOFFS, after checking that the chunk lies inside a live allocation of the DmaArena
// (a device that reads outside its image is a violation). FALCON_CPUCTL.STARTCPU starts the Falcon: IDLESTATE reads 0 from then on. The RISC-V start
// (RISCV_CPUCTL.STARTCPU at 0x1788) sets ACTIVE_STAT and, when the firmware is "ready", clears DEBUGINFO. The boot-ROM start (0x4388) records the
// stage's three addresses, sets RETCODE to PASS and clears DEBUGINFO. Method writes (0x40 then 0x44) are recorded. OFA's safety RAM reports done
// after a request. Every register write goes to the shared EventLog as "w <offset> <value>" (hex), so a test can check the order across the
// resource calls too.
//
// Assumptions of this model (from the same agent as the driver; where both could be wrong together):
// - DMATRFCMD's FULL bit is never set unless `full_stuck`, IDLE is always set unless `idle_never`: the DMA finishes inside the write.
// - DMATRFCMD must carry SIZE 6 (256 bytes) and DMACTX 1 (8.3); anything else is a violation.
// - Starting a core before the DMA was idle-checked is not detectable; the model checks that IRQMSET, IRQDEST and ITFEN were written before STARTCPU.
// - A method before the core was started is a violation; IDLESTATE stays 0 after a method unless `idle_never`.
// - The boot ROM checks that DEBUGINFO holds 0xabcd1234, BCR_CTRL selects RISC-V and BCR_DMACFG has LOCK when it is started.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraEngine final : public hardware::driver::IRegisterSpace {
 public:
  struct Stage {
    uint64_t manifest, code, data;
  };

  FakeNvTegraEngine(DmaArena& arena, EventLog* log) : imem(0x10000), dmem(0x10000), arena_(arena), log_(log) {}

  // Switches.
  uint32_t scrub_reads = 2;      // reads of DMACTL that still show scrubbing
  bool scrub_stuck = false;
  bool full_stuck = false;
  bool idle_never = false;       // DMATRFCMD.IDLE never set
  bool core_busy = false;        // IDLESTATE never 0 after the start (and after methods)
  bool riscv_ready = true;       // the RISC-V firmware clears DEBUGINFO when it starts
  bool riscv_inactive = false;   // ACTIVE_STAT never set
  bool boot_rom_pass = true;
  bool safety_ram_stuck = false;
  bool dead = false;
  // The engine behind an IOMMU: its DMA addresses are IOVAs, turned into bus addresses here (an untranslatable one returns false). Unset: bus addresses.
  std::function<bool(uint64_t iova, uint64_t* bus)> translate;

  // What happened.
  std::vector<uint8_t> imem, dmem;
  std::vector<std::pair<uint32_t, uint32_t>> methods;   // (method word, data)
  std::vector<Stage> stages;
  std::vector<std::string> violations;
  uint32_t chunks = 0, imem_chunks = 0, dmem_chunks = 0;
  bool falcon_started = false, riscv_started = false;
  uint32_t starts = 0;

  uint32_t reg(uint32_t offset) const {
    auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
  }
  void poke(uint32_t offset, uint32_t value) { regs_[offset] = value; }
  // A new power cycle: the core is reset (what the engine reset or the clock going away does to it).
  void power_cycle() {
    falcon_started = riscv_started = false;
    regs_.clear();
    scrub_reads = 2;
  }

  uint64_t length() const override { return 0x40000; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (bytes != 4 || (offset & 3) != 0) violations.push_back("access of " + std::to_string(bytes) + " bytes at " + hex(offset));
    if (dead) return 0xFFFFFFFFu;
    const uint32_t o = static_cast<uint32_t>(offset);
    switch (o) {
      case 0x110c: {   // DMACTL
        uint32_t value = reg(o) & ~0x6u;
        if (scrub_stuck || scrub_reads != 0) value |= 0x6;
        if (scrub_reads != 0) --scrub_reads;
        return value;
      }
      case 0x1118: return (full_stuck ? 1u : 0u) | (idle_never ? 0u : 2u);   // DMATRFCMD
      case 0x104c: return core_busy || (!falcon_started && !riscv_started) ? 1u : 0u;   // IDLESTATE (0 = idle)
      case 0x1788: return reg(o) | (riscv_started && !riscv_inactive ? 0x80u : 0u);
      case 0x3324: return reg(0x3320) == 1 && !safety_ram_stuck ? 1u : 0u;
      default: return reg(o);
    }
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    if (bytes != 4 || (offset & 3) != 0) violations.push_back("access of " + std::to_string(bytes) + " bytes at " + hex(offset));
    const uint32_t o = static_cast<uint32_t>(offset);
    const uint32_t value = static_cast<uint32_t>(value64);
    if (log_) log_->add("w " + hex(o) + " " + hex(value));
    if (dead) return;
    regs_[o] = value;
    switch (o) {
      case 0x1118: dma(value); break;
      case 0x1100:   // FALCON_CPUCTL
        if (value & 2) start(false);
        break;
      case 0x1788:   // RISCV_CPUCTL
        if (value & 1) start(true);
        break;
      case 0x4388:   // boot ROM RISCV_CPUCTL
        if (value & 1) boot_rom();
        break;
      case 0x44:   // UCLASS_METHOD_DATA
        if (!falcon_started && !riscv_started) violations.push_back("method before the core runs");
        methods.push_back({reg(0x40), value});
        break;
      default: break;
    }
  }

 private:
  void dma(uint32_t command) {
    if (((command >> 8) & 7) != 6) violations.push_back("DMATRFCMD size " + hex(command));
    if (((command >> 12) & 7) != 1) violations.push_back("DMATRFCMD ctx " + hex(command));
    const bool to_imem = (command & 0x10) != 0;
    uint64_t address = (uint64_t{reg(0x1110)} << 8) + reg(0x111c);
    const uint32_t at = reg(0x1114);
    if (translate && !translate(address, &address)) {
      violations.push_back("DMA at an IOVA the IOMMU does not map: " + hex((uint64_t{reg(0x1110)} << 8) + reg(0x111c)));
      return;
    }
    if (!arena_.device_range_ok(address, 256)) {
      violations.push_back("DMA outside the image at " + hex(address));
      return;
    }
    std::vector<uint8_t>& memory = to_imem ? imem : dmem;
    if (at > memory.size() - 256) {
      violations.push_back("DMA past the end of the core's memory at " + hex(at));
      return;
    }
    memcpy(memory.data() + at, reinterpret_cast<const void*>(address), 256);
    ++chunks;
    ++(to_imem ? imem_chunks : dmem_chunks);
  }

  void start(bool riscv) {
    if (reg(0x1010) == 0 || reg(0x101c) == 0 || (reg(0x1048) & 3) != 3) violations.push_back("core started before IRQMSET, IRQDEST and ITFEN");
    if (riscv) {
      if ((reg(0x1a68) & 0x10) == 0) violations.push_back("RISC-V started without CORE_SELECT_RISCV");
      if (reg(0x1780) != 0x100000 || reg(0x1784) != 0) violations.push_back("RISC-V boot vector " + hex(reg(0x1780)));
      if (reg(0x1094) != 0xabcd1234) violations.push_back("RISC-V started without the DEBUGINFO pattern");
      riscv_started = true;
      if (riscv_ready) regs_[0x1094] = 0;
    } else {
      if (reg(0x1104) != 0) violations.push_back("BOOTVEC " + hex(reg(0x1104)));
      falcon_started = true;
    }
    ++starts;
  }

  void boot_rom() {
    if (reg(0x1094) != 0xabcd1234) violations.push_back("boot ROM started without the DEBUGINFO pattern");
    if ((reg(0x4668) & 0x10) == 0) violations.push_back("boot ROM started without CORE_SELECT_RISCV");
    if ((reg(0x466c) & 0x80000000u) == 0 || (reg(0x466c) & 3) != 0) violations.push_back("BCR_DMACFG " + hex(reg(0x466c)));
    if (reg(0x4694) != 1u << 16) violations.push_back("BCR_DMACFG_SEC " + hex(reg(0x4694)));
    const auto pair = [&](uint32_t lo) { return (uint64_t{reg(lo + 4)} << 32 | reg(lo)) << 8; };
    stages.push_back({pair(0x4670), pair(0x4678), pair(0x4680)});
    regs_[0x465c] = boot_rom_pass ? 3 : 1;
    if (boot_rom_pass) regs_[0x1094] = 0;
    riscv_started = boot_rom_pass;   // the firmware runs and takes methods
    ++starts;
  }

  DmaArena& arena_;
  EventLog* log_;
  std::map<uint32_t, uint32_t> regs_;
};

}  // namespace drivertest

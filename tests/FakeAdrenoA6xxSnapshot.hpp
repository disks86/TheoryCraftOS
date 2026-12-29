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

// Host tests only: the Adreno A6xx GPU register block as the state-capture procedures of docs/Hardware/Qualcomm/AdrenoA6xx.md 6.4-6.6 see it
// (written from the document, not from the driver):
//
// - banked registers: a register of a cluster row of Tables.md section 5 reads value(reg, CP_APERTURE_CNTL_CD, RB_SUB_BLOCK_SEL_CNTL_CD) (the
//   select only matters for the RB rows, 0x8800-0x8fff); the RB_RAC / RB_RBP lists likewise depend on the select;
// - the HLSQ aperture (HLSQ_DBG_AHB_READ_APERTURE + n, n < 0x800) reads value(n, HLSQ_DBG_READ_SEL);
// - the indexed CP pairs: writing ADDR sets the index, every DATA read gives value(index++, port);
// - the debug controllers (GX at 0x600 here, CX in a separate model): TRACE_BUF2 / TRACE_BUF1 read value(SEL, 2 / 1) when SEL_A..D are equal,
//   0xdead otherwise;
// - the VBIF test bus: VBIF_TEST_BUS_OUT reads value(CTRL1, the CTRL0 last written of the bus last written, which), only with VBIF_CLKON
//   FORCE_ON_TESTBUS set and TEST_BUS_OUT_CTRL 1;
// - the crash dumper: CP_CRASH_DUMP_CNTL = 1 runs the script (16-byte entries) found in the GPU memory model, through the same register semantics
//   (writes and reads as the CP would make them), then sets CP_CRASH_DUMP_STATUS bit 1; `dumper_hang` never finishes.
// Every other register is plain storage. Each register access is counted, so a test can tell CPU reads from dumper reads.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSnapshotTables.hpp"

namespace drivertest {

inline uint32_t a6xx_banked_value(uint32_t reg, uint32_t key) { return (reg * 0x9e3779b1u) ^ (key * 0x85ebca6bu) ^ 0x5a5a0000u; }

class FakeAdrenoA6xxBankedGpu final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeAdrenoA6xxBankedGpu(FakeAdrenoGmuGpuMemory* memory = nullptr) : memory_(memory) {}

  bool dumper_hang = false;
  uint32_t dumper_runs = 0, cpu_reads = 0, cpu_writes = 0;
  std::vector<std::pair<uint32_t, uint32_t>> writes_log;   // CPU writes (reg, value)

  uint64_t length() const override { return 0x40000; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (bytes != 4 || (offset & 3)) return ~uint64_t{0};
    ++cpu_reads;
    return reg_read(static_cast<uint32_t>(offset / 4));
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes != 4 || (offset & 3)) return;
    ++cpu_writes;
    writes_log.emplace_back(static_cast<uint32_t>(offset / 4), static_cast<uint32_t>(value));
    reg_write(static_cast<uint32_t>(offset / 4), static_cast<uint32_t>(value), true);
  }
  uint32_t peek(uint32_t reg) const {
    auto it = regs_.find(reg);
    return it == regs_.end() ? 0 : it->second;
  }
  void poke(uint32_t reg, uint32_t value) { regs_[reg] = value; }

  static bool is_cluster_register(uint32_t reg) {
    for (const auto& c : hardware::adreno_a6xx::snapshot::kClusters)
      for (const auto& r : c.ranges)
        if (reg >= r.first && reg <= r.last) return true;
    return false;
  }
  static bool is_rb_register(uint32_t reg) { return reg >= 0x8800 && reg < 0x9000; }

  // The expected value of a cluster register under an aperture / select.
  static uint32_t cluster_value(uint32_t reg, uint32_t aperture, uint32_t select) {
    return a6xx_banked_value(reg, aperture | (is_rb_register(reg) ? (select + 1) << 20 : 0));
  }

 private:
  uint32_t reg_read(uint32_t reg) {
    using namespace hardware::adreno_a6xx::reg::gpu;
    if (is_cluster_register(reg)) return cluster_value(reg, peek(kCpApertureCntlCd), peek(kRbSubBlockSelCntlCd));
    if (reg >= 0x8e00 && reg < 0x8e80 && reg != kRbSubBlockSelCntlCd && reg != kRbSubBlockSelCntlHost)
      return a6xx_banked_value(reg, 0x700 + peek(kRbSubBlockSelCntlCd));
    if (reg >= kHlsqDbgAhbReadAperture && reg < kHlsqDbgAhbReadAperture + 0x800)
      return a6xx_banked_value(reg - kHlsqDbgAhbReadAperture, 0x10000 + peek(kHlsqDbgReadSel));
    for (uint32_t p = 0; p < 5; ++p) {
      if (reg == kPorts[p] + 1) return a6xx_banked_value(index_[p]++, 0x20000 + p);
    }
    if (reg == kCpRoqThresholds2) return roq_thresholds_2;
    if (reg == kDbgcCfgDbgbusTraceBuf2 || reg == kDbgcCfgDbgbusTraceBuf1) {
      const uint32_t a = peek(kDbgcCfgDbgbusSelA);
      if (a != peek(kDbgcCfgDbgbusSelB) || a != peek(kDbgcCfgDbgbusSelC) || a != peek(kDbgcCfgDbgbusSelD)) return 0xdead;
      return a6xx_banked_value(a, reg == kDbgcCfgDbgbusTraceBuf2 ? 0x30002 : 0x30001);
    }
    if (reg == kVbifTestBusOut) {
      if (!(peek(kVbifClkon) & 2) || peek(kVbifTestBusOutCtrl) != 1) return 0xbad;
      return a6xx_banked_value(last_ctrl1_, 0x40000 ^ last_ctrl0_value_ ^ (last_bus_ << 28));
    }
    return peek(reg);
  }

  void reg_write(uint32_t reg, uint32_t value, bool cpu) {
    using namespace hardware::adreno_a6xx::reg::gpu;
    regs_[reg] = value;
    for (uint32_t p = 0; p < 5; ++p)
      if (reg == kPorts[p]) index_[p] = value;
    if (reg == kVbifTestBus1Ctrl0 || reg == kVbifTestBus2Ctrl0) {
      last_bus_ = reg == kVbifTestBus1Ctrl0 ? 1 : 2;
      last_ctrl0_value_ = value;
    }
    if (reg == kVbifTestBus1Ctrl1 || reg == kVbifTestBus2Ctrl1) last_ctrl1_ = value;
    if (reg == kCpCrashDumpCntl && cpu) {
      if (value & 1) run_dumper();
      else regs_[kCpCrashDumpStatus] = 0;
    }
  }

  uint8_t* host(uint64_t address, uint64_t bytes) {
    if (!memory_) return nullptr;
    for (auto& [start, data] : memory_->buffers) {
      if (address >= start && address - start <= data.size() && bytes <= data.size() - (address - start)) return data.data() + (address - start);
    }
    return nullptr;
  }

  void run_dumper() {
    using namespace hardware::adreno_a6xx::reg::gpu;
    ++dumper_runs;
    if (dumper_hang) return;
    uint64_t script = uint64_t{peek(kCpCrashDumpScriptBase)} | uint64_t{peek(kCpCrashDumpScriptBase + 1)} << 32;
    for (;;) {
      const uint8_t* entry = host(script, 16);
      if (!entry) return;
      uint64_t word0, word1;
      memcpy(&word0, entry, 8);
      memcpy(&word1, entry + 8, 8);
      if (word1 == 0) break;
      const uint32_t reg = static_cast<uint32_t>(word1 >> 44);
      const uint32_t count = static_cast<uint32_t>(word1 & 0x1fffff);
      if (word1 & (uint64_t{1} << 21)) {
        reg_write(reg, static_cast<uint32_t>(word0), false);
      } else {
        uint8_t* out = host(word0, uint64_t{count} * 4);
        if (!out) return;
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t value = reg_read(reg + i);
          memcpy(out + uint64_t{i} * 4, &value, 4);
        }
      }
      script += 16;
    }
    regs_[kCpCrashDumpStatus] = 1u << 1;
  }

  static constexpr uint32_t kPorts[5] = {hardware::adreno_a6xx::reg::gpu::kCpSqeStatAddr, hardware::adreno_a6xx::reg::gpu::kCpDrawStateAddr,
                                         hardware::adreno_a6xx::reg::gpu::kCpSqeUcodeDbgAddr, hardware::adreno_a6xx::reg::gpu::kCpRoqDbgAddr,
                                         hardware::adreno_a6xx::reg::gpu::kCpMemPoolDbgAddr};

 public:
  uint32_t roq_thresholds_2 = 0x02000140;   // >> 14: 0x800 words
  static uint32_t port_value(uint32_t port, uint32_t index) { return a6xx_banked_value(index, 0x20000 + port); }

 private:
  FakeAdrenoGmuGpuMemory* memory_;
  std::map<uint32_t, uint32_t> regs_;
  uint32_t index_[5]{};
  uint32_t last_bus_ = 0, last_ctrl0_value_ = 0, last_ctrl1_ = 0;
};

// The CX debug controller (`cx_dbgc` region, registers from 0).
class FakeAdrenoA6xxCxDbgc final : public hardware::driver::IRegisterSpace {
 public:
  uint64_t length() const override { return 0x1000; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    using namespace hardware::adreno_a6xx::reg::cx_dbgc;
    const uint32_t reg = static_cast<uint32_t>(offset / 4);
    if (bytes != 4) return ~uint64_t{0};
    if (reg == kCfgDbgbusTraceBuf2 || reg == kCfgDbgbusTraceBuf1) {
      const uint32_t a = regs_[kCfgDbgbusSelA];
      if (a != regs_[kCfgDbgbusSelB] || a != regs_[kCfgDbgbusSelC] || a != regs_[kCfgDbgbusSelD]) return 0xdead;
      return a6xx_banked_value(a, reg == kCfgDbgbusTraceBuf2 ? 0x50002 : 0x50001);
    }
    return regs_[reg];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 4) regs_[static_cast<uint32_t>(offset / 4)] = static_cast<uint32_t>(value);
  }
  uint32_t peek(uint32_t reg) { return regs_[reg]; }

 private:
  std::map<uint32_t, uint32_t> regs_;
};

}  // namespace drivertest

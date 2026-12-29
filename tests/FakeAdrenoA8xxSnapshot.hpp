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

// A model of what the A8xx state capture reads (docs/Hardware/Qualcomm/AdrenoA8xx.md section 15, "GPU state capture"), hooked onto the banked GPU
// model (FakeAdrenoA8xxGpu.on_read and FakeAdrenoA8xxCp.also_on_write):
//
//   - Every register nobody wrote reads as a pattern of (register, pipe, slice, cluster, context, RB sub-block when a cluster is selected), so a value shows which selection
//     the driver had made when it read it. Over AHB the selection is CP_APERTURE_CNTL_HOST and RB_SUB_BLOCK_SEL_CNTL_HOST; in a crash-dumper script
//     CP_APERTURE_CNTL_CD and RB_SUB_BLOCK_SEL_CNTL_CD as the script wrote them.
//   - The indexed ports: writing ADDR sets the index of that (pipe, slice); each DATA read returns the pattern of the index, then increments it.
//     A memory-pool read without the stabilise bit (bit 2 of CP_CHICKEN_DBG_PIPE, or of the slice's CP_SLICE_CHICKEN_DBG_PIPE) is counted.
//   - SP_READ_SEL (one register, written by the host or by a script) selects what the SP_AHB_READ_APERTURE window (0xc000..) returns.
//   - DBGC (0x600..) and CX_DBGC: TRACE_BUF2 / TRACE_BUF1 return the pattern of the block and index in SEL_D; a read when SEL_D was not written
//     twice with the same value after the last SEL_A write is counted. OVER bits 27:24 return the side value. CX_DBGC block 3: TRACE_BUF3
//     returns the low or high half for IDX 0x1918 / 0x1a1b. CX_DBGC is reached in the GPU block (0x18400..) or through `cx_dbgc_space()`.
//   - The DBGC trace buffer: STATUS as `trace_status`; RD_DATA the pattern of RD_ADDR.
//   - The crash dumper: CP_CRASH_DUMP_CNTL = 1 runs the script at SCRIPT_BASE at once (through the board's memory): writes go to the model,
//     reads store values in memory, and the end entry's read of CP_CRASH_DUMP_STATUS stores the status (bit 1 set: assumed to be set by the time
//     the end entry runs) at the sentinel. `cd_mode` makes it hang (nothing runs, the sentinel stays) or end without bit 1.
//
// Assumption M1: an unsliced register read with USESLICEID 1 and the first enabled slice equals the read with USESLICEID 0 (the model's slice
// field is 0 either way when the first enabled slice is 0, which holds for every catalog chip).
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include "FakeAdrenoA8xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSnapshotTables.hpp"

namespace drivertest {

class FakeAdrenoA8xxSnapshot {
 public:
  enum class CdMode { Run, Hang, Incomplete };
  static constexpr uint32_t kSpWindow = 0xc000, kSpWindowDwords = 0x1000;
  static constexpr uint32_t kDbgc = 0x600, kCxDbgc = 0x18400, kDbgcRegs = 0x100;
  // Relative debug-bus registers (both blocks).
  static constexpr uint32_t kSelA = 0x00, kSelD = 0x03, kIdx = 0x1e, kOver = 0x26, kTraceBuf1 = 0x2f, kTraceBuf2 = 0x30, kTraceBuf3 = 0x31, kCntlt = 0x04;

  FakeAdrenoA8xxSnapshot(FakeAdrenoA8xxBoard& board, const hardware::adreno_a8xx::snapshot::FamilyTables& family) : board_(board) {
    for (const auto* list : {&family.indexed, &family.mem_pool}) {
      for (const hardware::adreno_a8xx::snapshot::IndexedEntry& e : *list) addr_of_[e.data] = e.addr;
    }
    for (const auto& e : family.mem_pool) pool_data_.insert(e.data);
    board_.rig.gpu.on_read = [this](uint32_t reg, uint32_t pipe, uint32_t slice, uint32_t value) { return host_read(reg, pipe, slice, value); };
    board_.cp->also_on_write = [this](uint32_t reg, uint32_t pipe, uint32_t slice, uint32_t value) { host_write(reg, pipe, slice, value); };
  }
  ~FakeAdrenoA8xxSnapshot() {
    board_.rig.gpu.on_read = nullptr;
    board_.cp->also_on_write = nullptr;
  }

  // --- The patterns (the tests compute the expected values with them).
  static uint32_t mix(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
  }
  // The RB sub-block select only matters inside a cluster selection (cluster 0: it is not part of the value).
  static uint32_t pattern(uint32_t reg, uint32_t pipe, uint32_t slice, uint32_t cluster, uint32_t context, uint32_t sub) {
    sub = cluster != 0 ? sub : 0;
    return mix(reg * 0x9e3779b1u ^ pipe << 28 ^ slice << 24 ^ cluster << 20 ^ context << 18 ^ sub << 12 ^ 0x5a5a);
  }
  static uint32_t index_pattern(uint32_t data_reg, uint32_t pipe, uint32_t slice, uint32_t index) {
    return mix(data_reg ^ pipe << 28 ^ slice << 24 ^ index * 0x10001u ^ 0x1d);
  }
  static uint32_t sp_pattern(uint32_t select, uint32_t offset) { return mix(select * 0x2545f491u ^ offset ^ 0x77); }
  static uint32_t bus_pattern(uint32_t bus, uint32_t block, uint32_t index, uint32_t which) {
    return mix(bus << 30 ^ block << 16 ^ index << 4 ^ which ^ 0x3c3c);
  }
  static uint32_t bus_side(uint32_t bus, uint32_t block, uint32_t index) { return (block + index + bus) & 0xf; }
  static uint32_t trace_pattern(uint32_t address) { return mix(address ^ 0x7ace); }

  // --- Switches and counters.
  CdMode cd_mode = CdMode::Run;
  uint32_t trace_status = 0;
  bool cx_in_gpu_block = true;        // false: CX_DBGC answers only through cx_dbgc_space()
  uint32_t unstable_pool_reads = 0;   // memory-pool reads without the stabilise bit
  uint32_t bad_selects = 0;           // debug-bus reads without SEL_D written twice
  uint32_t scripts = 0;               // crash-dumper scripts run
  uint32_t script_reads = 0;          // dwords the scripts read
  uint32_t ahb_window_reads = 0;      // SP window reads over AHB
  std::set<uint32_t> blocks_read[2];  // debug-bus blocks with a TRACE_BUF read, per bus

  // An IRegisterSpace for a separate `cx_dbgc` region (its byte 0 is CX_DBGC register 0).
  class CxSpace final : public hardware::driver::IRegisterSpace {
   public:
    explicit CxSpace(FakeAdrenoA8xxSnapshot& owner) : owner_(owner) {}
    uint64_t read(uint64_t offset, uint8_t) override { return owner_.bus_read(1, static_cast<uint32_t>(offset / 4)); }
    void write(uint64_t offset, uint8_t, uint64_t value) override { owner_.bus_write(1, static_cast<uint32_t>(offset / 4), static_cast<uint32_t>(value)); }
    uint64_t length() const override { return 0x1000; }

   private:
    FakeAdrenoA8xxSnapshot& owner_;
  };
  CxSpace& cx_dbgc_space() { return cx_space_; }

 private:
  struct Bus {
    uint32_t sel_a = 0, sel_d = 0, sel_d_writes = 0, idx = 0;
    bool armed = false;   // CNTLT was written (the debug-bus set-up): reads before are a plain register dump
  };

  static uint32_t ap_pipe(uint32_t ap) { return (ap >> 12) & 0xf; }
  static uint32_t ap_slice(uint32_t ap) { return (ap & (1u << 23)) ? (ap >> 16) & 0x7 : 0; }
  static uint32_t ap_cluster(uint32_t ap) { return (ap >> 8) & 0xf; }
  static uint32_t ap_context(uint32_t ap) { return (ap >> 4) & 0x3; }

  uint32_t bus_read(uint32_t bus, uint32_t rel) {
    std::lock_guard<std::mutex> guard(mutex_);
    Bus& b = bus_[bus];
    const uint32_t block = (b.sel_d >> 16) & 0x1ff, index = b.sel_d & 0xff;
    switch (rel) {
      case kTraceBuf1:
      case kTraceBuf2:
        if (!b.armed) return 0;
        if (b.sel_d_writes < 2 || b.sel_d != b.sel_a) ++bad_selects;
        blocks_read[bus].insert(block);
        return bus_pattern(bus, block, index, rel);
      case kTraceBuf3:
        if (!b.armed) return 0;
        if (b.sel_d_writes < 2) ++bad_selects;
        blocks_read[bus].insert(block);
        return b.idx == 0x1918 ? bus_pattern(bus, block, index, 0x31) : b.idx == 0x1a1b ? bus_pattern(bus, block, index, 0x32) : 0xdead;
      case kOver:
        return bus_side(bus, block, index) << 24;
      default:
        return 0;
    }
  }
  void bus_write(uint32_t bus, uint32_t rel, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    Bus& b = bus_[bus];
    if (rel == kSelA) {
      b.sel_a = value;
      b.sel_d_writes = 0;
    } else if (rel == kSelD) {
      if (b.sel_d_writes != 0 && b.sel_d != value) b.sel_d_writes = 0;
      b.sel_d = value;
      ++b.sel_d_writes;
    } else if (rel == kIdx) {
      b.idx = value;
    } else if (rel == kCntlt) {
      b.armed = true;
    }
  }

  // The registers with behaviour (debug buses, trace buffer, indexed ports, SP window), the same over AHB and in a script. `sliced`: the access
  // used USESLICEID.
  bool special_read(uint32_t reg, uint32_t pipe, uint32_t slice, bool sliced, uint32_t* out) {
    namespace g = hardware::adreno_a8xx::reg::gpu;
    if (reg >= kDbgc && reg < kDbgc + kDbgcRegs) {
      if (reg == g::kDbgcTraceBufferStatus) {
        *out = trace_status;
      } else if (reg == g::kDbgcDbgTraceBufferRdData) {
        std::lock_guard<std::mutex> guard(mutex_);
        *out = trace_pattern(trace_addr_);
      } else {
        *out = bus_read(0, reg - kDbgc);
      }
      return true;
    }
    if (cx_in_gpu_block && reg >= kCxDbgc && reg < kCxDbgc + kDbgcRegs) {
      *out = bus_read(1, reg - kCxDbgc);
      return true;
    }
    const auto idx = addr_of_.find(reg);
    if (idx != addr_of_.end()) {
      const auto key = std::make_tuple(idx->second, pipe, slice);
      bool armed;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        armed = armed_.count(key) != 0;
      }
      // Only the reads after the driver set the index are the pool capture (a plain list may read the port too).
      if (armed && pool_data_.count(reg) != 0) {
        const uint32_t chicken = sliced ? board_.rig.gpu.peek(g::kCpSliceChickenDbgPipe, pipe, slice) : board_.rig.gpu.peek(g::kCpChickenDbgPipe, pipe);
        std::lock_guard<std::mutex> guard(mutex_);
        if ((chicken & 4) == 0) ++unstable_pool_reads;
      }
      std::lock_guard<std::mutex> guard(mutex_);
      *out = index_pattern(reg, pipe, slice, index_[key]++);
      return true;
    }
    if (reg >= kSpWindow && reg < kSpWindow + kSpWindowDwords) {
      std::lock_guard<std::mutex> guard(mutex_);
      *out = sp_pattern(sp_select_, reg - kSpWindow);
      return true;
    }
    return false;
  }

  uint32_t host_read(uint32_t reg, uint32_t pipe, uint32_t slice, uint32_t value) {
    namespace g = hardware::adreno_a8xx::reg::gpu;
    const uint32_t ap = board_.rig.gpu.aperture();
    uint32_t special = 0;
    if (special_read(reg, pipe, slice, (ap & (1u << 23)) != 0, &special)) {
      if (reg >= kSpWindow && reg < kSpWindow + kSpWindowDwords) {
        std::lock_guard<std::mutex> guard(mutex_);
        ++ahb_window_reads;
      }
      return special;
    }
    if (board_.rig.gpu.written(reg, pipe, slice) || reg == g::kCpCrashDumpStatus) return value;
    uint32_t sub;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      sub = host_sub_;
    }
    return pattern(reg, pipe, slice, ap_cluster(ap), ap_context(ap), sub);
  }

  void host_write(uint32_t reg, uint32_t pipe, uint32_t slice, uint32_t value) {
    namespace g = hardware::adreno_a8xx::reg::gpu;
    if (reg >= kDbgc && reg < kDbgc + kDbgcRegs) {
      if (reg == g::kDbgcDbgTraceBufferRdAddr) {
        std::lock_guard<std::mutex> guard(mutex_);
        trace_addr_ = value;
        return;
      }
      bus_write(0, reg - kDbgc, value);
      return;
    }
    if (cx_in_gpu_block && reg >= kCxDbgc && reg < kCxDbgc + kDbgcRegs) {
      bus_write(1, reg - kCxDbgc, value);
      return;
    }
    if (addr_of_.size() != 0) {
      for (const auto& [data, addr] : addr_of_) {
        if (addr == reg) {
          std::lock_guard<std::mutex> guard(mutex_);
          index_[std::make_tuple(addr, pipe, slice)] = value;
          armed_.insert(std::make_tuple(addr, pipe, slice));
          break;
        }
      }
    }
    if ((reg == g::kCpChickenDbgPipe || reg == g::kCpSliceChickenDbgPipe) && (value & 4) == 0) {
      // The pool capture ended: later reads of the ports (a plain list) are not checked.
      std::lock_guard<std::mutex> guard(mutex_);
      armed_.clear();
    }
    if (reg == g::kSpReadSel) {
      std::lock_guard<std::mutex> guard(mutex_);
      sp_select_ = value;
    } else if (reg == g::kRbSubBlockSelCntlHost) {
      std::lock_guard<std::mutex> guard(mutex_);
      host_sub_ = value;
    } else if (reg == g::kCpCrashDumpCntl && (value & 1) != 0) {
      run_script();
    } else if (reg == g::kCpCrashDumpCntl && value == 0) {
      board_.rig.gpu.poke(g::kCpCrashDumpStatus, 0);
    }
  }

  static uint64_t load64(const uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
  }
  void store32(uint64_t address, uint32_t value) {
    uint8_t* p = board_.resolve(address, 4);
    if (p) memcpy(p, &value, 4);
  }

  void run_script() {
    namespace g = hardware::adreno_a8xx::reg::gpu;
    if (cd_mode == CdMode::Hang) return;
    ++scripts;
    const uint64_t base = uint64_t{board_.rig.gpu.peek(g::kCpCrashDumpScriptBase)} | uint64_t{board_.rig.gpu.peek(g::kCpCrashDumpScriptBase + 1)} << 32;
    const uint32_t status = cd_mode == CdMode::Incomplete ? 0u : 2u;
    for (uint32_t entry = 0; entry < 4096; ++entry) {
      const uint8_t* p = board_.resolve(base + uint64_t{entry} * 16, 16);
      if (!p) return;
      const uint64_t q0 = load64(p), q1 = load64(p + 8);
      if (q1 == 0) return;
      const uint32_t reg = static_cast<uint32_t>(q1 >> 44);
      if ((q1 & (uint64_t{1} << 21)) != 0) {
        const uint32_t value = static_cast<uint32_t>(q0);
        if (reg == g::kCpApertureCntlCd) cd_ap_ = value;
        else if (reg == g::kRbSubBlockSelCntlCd) cd_sub_ = value;
        else if (reg == g::kSpReadSel) {
          std::lock_guard<std::mutex> guard(mutex_);
          sp_select_ = value;
        }
        continue;
      }
      const uint32_t count = static_cast<uint32_t>(q1 & 0x1fffff);
      if (reg == g::kCpCrashDumpStatus) {
        board_.rig.gpu.poke(g::kCpCrashDumpStatus, status);
        store32(q0, status);
        continue;
      }
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t value = 0;
        const uint32_t r = reg + i, pipe = ap_pipe(cd_ap_), slice = ap_slice(cd_ap_);
        if (special_read(r, pipe, slice, (cd_ap_ & (1u << 23)) != 0, &value)) {
        } else if (board_.rig.gpu.written(r, pipe, slice) || r == g::kCpCrashDumpStatus) {
          value = board_.rig.gpu.peek(r, pipe, slice);   // what the host wrote, as an AHB read sees it
        } else {
          value = pattern(r, pipe, slice, ap_cluster(cd_ap_), ap_context(cd_ap_), cd_sub_);
        }
        store32(q0 + uint64_t{i} * 4, value);
        ++script_reads;
      }
    }
  }

  FakeAdrenoA8xxBoard& board_;
  std::map<uint32_t, uint32_t> addr_of_;     // DATA register -> ADDR register
  std::set<uint32_t> pool_data_;
  std::mutex mutex_;
  std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> index_;   // (ADDR, pipe, slice) -> index
  std::set<std::tuple<uint32_t, uint32_t, uint32_t>> armed_;              // ADDR written by the driver
  Bus bus_[2];
  uint32_t sp_select_ = 0, host_sub_ = 0, cd_ap_ = 0, cd_sub_ = 0, trace_addr_ = 0;
  CxSpace cx_space_{*this};
};

}  // namespace drivertest

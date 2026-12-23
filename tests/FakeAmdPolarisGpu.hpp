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

// A model of the register BAR of a GFX8 chip for the host tests of the AmdPolaris unit, written from
// docs/Hardware/AMD/VolcanicIslandsPolaris.md section 6 and its KernelRegisters companion. It is not a GPU: it keeps the state the
// document says the driver relies on.
//
//  - Direct registers are storage (all-ones on every read when dead()).
//  - The indirect pairs of 6.1 each keep their own space: SMC (discrete SMC_IND_INDEX_11 / _DATA_11 with SMC_IND_ACCESS_CNTL bit 11
//    auto-increment by 4; APU MP0PUB 0x180 / 0x181), PCIE, UVD context (index kept to 9 bits), DIDT, GC_CAC, MC IO debug. An index
//    write yields the thread, so that two unlocked users of one pair interleave and the tests see it.
//  - The video BIOS: SMC ROM_INDEX sets the ROM pointer, every SMC data read with index ROM_DATA returns the next ROM dword.
//  - RLC GPM scratch and SRM ARAM: address register, then auto-incrementing data writes (kept per address).
//  - GRBM_GFX_INDEX selects the bank of RLC_SERDES_CU_MASTER_BUSY (busy for `cu_busy_reads` reads per SE/SH) and of the SQ data.
//  - SQ_IND_DATA answers sq_value(se, sh, cu, simd, wave, index), with AUTO_INCR stepping the index.
//  - RLC_SAFE_MODE: a write with CMD set is acknowledged (CMD reads 0) after `safe_mode_ack_reads` reads, unless `safe_mode_stuck`;
//    MESSAGE 1 sets RLC_GPM_STAT GFX_CLOCK_STATUS and GFX_POWER_STATUS unless `gpm_status_stuck`, MESSAGE 0 clears them.
//  - SMC mailbox (6.5; APUs the SMU 8 registers 0x1C0 / 0x1D0 / 0x1E0): the response reads 1 at the start; a write of SMC_MESSAGE_0 answers `smc_response` (default 1, 0xFE for
//    messages in `unsupported`) and records (message, argument).
//  - IH_RB_CNTL written with WPTR_OVERFLOW_CLEAR clears IH_RB_WPTR.RB_OVERFLOW (14.1), unless `ih_overflow_stuck`.
//  - Banked registers (6.2): one registered with bank_grbm() keeps a value per (SE, SH) that GRBM_GFX_INDEX selects (SE bits 23:16,
//    SH bits 15:8); a write with SE_BROADCAST_WRITES (bit 31) or SH_BROADCAST_WRITES (bit 29) goes to every bank of that dimension
//    (4 SEs, 2 SHs), a read with a broadcast bit reads index 0 of that dimension. One registered with bank_srbm() keeps a value per
//    SRBM_GFX_CNTL value (ME, pipe, queue, VMID). Every write is also logged with both selections (selected_writes()).
// Assumptions not in the document: the acknowledge timing, the SQ data pattern, the reset values (0 except SMC_RESP_0).
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

namespace fakepolaris {

namespace reg = hardware::amd_polaris::reg;

// malloc behind IAllocator, with failure injection: the allocation numbered `fail_at` (0 = the first) and every later one fail while
// `fail_at` is not -1.
class TestAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return take() ? malloc(size ? size : 1) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!take()) return nullptr;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
  int64_t fail_at = -1;
  int64_t count = 0;

 private:
  bool take() { return fail_at < 0 || count++ < fail_at; }
};

inline uint32_t sq_value(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, uint32_t index) {
  return (se << 30) | (sh << 29) | (cu << 25) | (simd << 23) | (wave << 19) | (index & 0x7FFFF);
}

class FakeAmdPolarisGpu final : public hardware::driver::IRegisterSpace {
 public:
  struct Write {
    uint32_t index, value;
  };
  struct SelectedWrite {
    uint32_t index, value, grbm, srbm;
  };

  explicit FakeAmdPolarisGpu(bool apu = false) : apu_(apu) { mm_[response_register()] = 1; }

  // --- configuration and inspection (under the model's lock)
  void set_dead(bool dead) { std::lock_guard<std::mutex> g(m_); dead_ = dead; }
  void poke(uint32_t index, uint32_t value) { std::lock_guard<std::mutex> g(m_); mm_[index] = value; }
  uint32_t peek(uint32_t index) { std::lock_guard<std::mutex> g(m_); return mm_[index]; }
  uint32_t smc(uint32_t address) { std::lock_guard<std::mutex> g(m_); return smc_[address]; }
  void set_smc(uint32_t address, uint32_t value) { std::lock_guard<std::mutex> g(m_); smc_[address] = value; }
  uint32_t space(uint32_t index_register, uint32_t address) { std::lock_guard<std::mutex> g(m_); return spaces_[index_register][address]; }
  void set_space(uint32_t index_register, uint32_t address, uint32_t value) { std::lock_guard<std::mutex> g(m_); spaces_[index_register][address] = value; }
  void set_rom(std::vector<uint32_t> rom) { std::lock_guard<std::mutex> g(m_); rom_ = std::move(rom); }
  uint32_t scratch(uint32_t address) { std::lock_guard<std::mutex> g(m_); return scratch_[address]; }
  uint32_t aram(uint32_t address) { std::lock_guard<std::mutex> g(m_); return aram_[address]; }
  std::vector<Write> writes() { std::lock_guard<std::mutex> g(m_); return writes_; }
  std::vector<uint32_t> writes_to(uint32_t index) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<uint32_t> out;
    for (const Write& w : writes_) if (w.index == index) out.push_back(w.value);
    return out;
  }
  uint32_t read_count(uint32_t index) { std::lock_guard<std::mutex> g(m_); return reads_[index]; }
  void clear_log() { std::lock_guard<std::mutex> g(m_); writes_.clear(); reads_.clear(); selected_writes_.clear(); }
  std::vector<std::pair<uint32_t, uint32_t>> messages() { std::lock_guard<std::mutex> g(m_); return messages_; }
  std::vector<SelectedWrite> selected_writes() { std::lock_guard<std::mutex> g(m_); return selected_writes_; }
  void bank_grbm(uint32_t index) { std::lock_guard<std::mutex> g(m_); grbm_banked_.insert(index); }
  void bank_srbm(uint32_t index) { std::lock_guard<std::mutex> g(m_); srbm_banked_.insert(index); }
  uint32_t peek_grbm(uint32_t index, uint32_t se, uint32_t sh) { std::lock_guard<std::mutex> g(m_); return grbm_banks_[index][bank_key(se, sh)]; }
  void poke_grbm(uint32_t index, uint32_t se, uint32_t sh, uint32_t value) { std::lock_guard<std::mutex> g(m_); grbm_banks_[index][bank_key(se, sh)] = value; }
  uint32_t peek_srbm(uint32_t index, uint32_t srbm) { std::lock_guard<std::mutex> g(m_); return srbm_banks_[index][srbm]; }
  void poke_srbm(uint32_t index, uint32_t srbm, uint32_t value) { std::lock_guard<std::mutex> g(m_); srbm_banks_[index][srbm] = value; }
  // The writes of `index` made while SRBM_GFX_CNTL held `srbm`.
  std::vector<uint32_t> writes_to_srbm(uint32_t index, uint32_t srbm) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<uint32_t> out;
    for (const SelectedWrite& w : selected_writes_) if (w.index == index && w.srbm == srbm) out.push_back(w.value);
    return out;
  }
  static constexpr uint32_t kBankSes = 4, kBankShs = 2;

  uint32_t cu_busy_reads = 0;      // reads of RLC_SERDES_CU_MASTER_BUSY per SE/SH before it shows idle
  bool cu_busy_stuck = false;
  uint32_t noncu_busy = 0;         // RLC_SERDES_NONCU_MASTER_BUSY value
  uint32_t safe_mode_ack_reads = 1;
  bool safe_mode_stuck = false;
  bool gpm_status_stuck = false;
  uint32_t smc_response = 1;
  bool smc_mailbox_stuck = false;  // SMC_RESP_0 stays 0 after a message
  std::set<uint32_t> unsupported;
  bool yield_on_index = true;
  bool ih_overflow_stuck = false;
  uint32_t cu_busy_polls_seen[8][2] = {};

  // --- IRegisterSpace
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::unique_lock<std::mutex> g(m_);
    if (dead_ || bytes != 4 || (offset & 3)) return 0xFFFFFFFFu;
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    ++reads_[index];
    const uint32_t se = (mm_[reg::kGrbmGfxIndex] >> 16) & 0xFF, sh = (mm_[reg::kGrbmGfxIndex] >> 8) & 0xFF;
    const uint32_t cu = mm_[reg::kGrbmGfxIndex] & 0xFF;
    if (index == smc_data()) return smc_data_read();
    for (const uint32_t pair : kPairs) {
      if (index == pair + 1) return spaces_[pair][mm_[pair]];
    }
    if (index == reg::kRlcSerdesCuMasterBusy) {
      if (se < 8 && sh < 2) {
        uint32_t& seen = cu_busy_polls_seen[se][sh];
        ++seen;
        return cu_busy_stuck || seen <= cu_busy_reads ? 0x1u : 0u;
      }
      return 0;
    }
    if (index == reg::kRlcSerdesNoncuMasterBusy) return noncu_busy;
    if (grbm_banked_.count(index)) {
      const uint32_t select = mm_[reg::kGrbmGfxIndex];
      const uint32_t rse = (select & (1u << 31)) ? 0 : se, rsh = (select & (1u << 29)) ? 0 : sh;
      return grbm_banks_[index][bank_key(rse, rsh)];
    }
    if (srbm_banked_.count(index)) return srbm_banks_[index][mm_[reg::kSrbmGfxCntl]];
    if (index == reg::kRlcSafeMode) {
      if (safe_mode_pending_ && !safe_mode_stuck && ++safe_mode_reads_ > safe_mode_ack_reads) {
        safe_mode_pending_ = false;
        mm_[reg::kRlcSafeMode] &= ~1u;
      }
      return mm_[reg::kRlcSafeMode];
    }
    if (index == reg::kSqIndData) {
      const uint32_t word = mm_[reg::kSqIndIndex];
      const uint32_t value = sq_value(se, sh, cu, (word >> 4) & 3, word & 0xF, word >> 16);
      if (word & (1u << 12)) mm_[reg::kSqIndIndex] = word + (1u << 16);
      return value;
    }
    return mm_[index];
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    std::unique_lock<std::mutex> g(m_);
    if (dead_ || bytes != 4 || (offset & 3)) return;
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    writes_.push_back({index, value});
    selected_writes_.push_back({index, value, mm_[reg::kGrbmGfxIndex], mm_[reg::kSrbmGfxCntl]});
    if (grbm_banked_.count(index)) {
      const uint32_t select = mm_[reg::kGrbmGfxIndex];
      const bool all_se = (select & (1u << 31)) != 0, all_sh = (select & (1u << 29)) != 0;
      const uint32_t wse = (select >> 16) & 0xFF, wsh = (select >> 8) & 0xFF;
      for (uint32_t s = 0; s < kBankSes; ++s) {
        for (uint32_t h = 0; h < kBankShs; ++h) {
          if ((all_se || s == wse) && (all_sh || h == wsh)) grbm_banks_[index][bank_key(s, h)] = value;
        }
      }
      if (!all_se && wse >= kBankSes) grbm_banks_[index][bank_key(wse, wsh)] = value;
      return;
    }
    if (srbm_banked_.count(index)) {
      srbm_banks_[index][mm_[reg::kSrbmGfxCntl]] = value;
      return;
    }
    if (index == smc_index() || index == reg::kPcieIndex || index == reg::kUvdCtxIndex || index == reg::kDidtIndIndex ||
        index == reg::kGcCacIndIndex || index == reg::kMcSeqIoDebugIndex) {
      mm_[index] = index == reg::kUvdCtxIndex ? (value & 0x1FF) : value;
      if (index == smc_index() && value == reg::kRomIndex) rom_pointer_armed_ = true;
      if (yield_on_index) {
        g.unlock();
        std::this_thread::yield();
      }
      return;
    }
    if (index == smc_data()) {
      const uint32_t address = mm_[smc_index()];
      if (address == reg::kRomIndex) rom_pointer_ = value / 4;
      smc_[address] = value;
      if (!apu_ && (mm_[reg::kSmcIndAccessCntl] & (1u << 11))) mm_[smc_index()] = address + 4;
      return;
    }
    for (const uint32_t pair : kPairs) {
      if (index == pair + 1) {
        spaces_[pair][mm_[pair]] = value;
        return;
      }
    }
    if (index == reg::kRlcGpmScratchData) {
      scratch_[mm_[reg::kRlcGpmScratchAddr]++] = value;
      return;
    }
    if (index == reg::kRlcSrmAramData) {
      aram_[mm_[reg::kRlcSrmAramAddr]++] = value;
      return;
    }
    if (index == reg::kRlcSafeMode) {
      mm_[index] = value;
      if (value & 1u) {
        safe_mode_pending_ = true;
        safe_mode_reads_ = 0;
        const uint32_t message = (value >> 1) & 0xF;
        if (!gpm_status_stuck) {
          if (message == 1) mm_[reg::kRlcGpmStat] |= 0x6u;
          else mm_[reg::kRlcGpmStat] &= ~0x6u;
        }
      }
      return;
    }
    if (index == reg::kRlcSerdesCuMasterBusy || index == reg::kRlcSerdesNoncuMasterBusy) return;
    if (index == message_register()) {
      mm_[index] = value;
      messages_.push_back({value, mm_[argument_register()]});
      mm_[response_register()] = smc_mailbox_stuck ? 0 : (unsupported.count(value) ? 0xFEu : smc_response);
      return;
    }
    // 14.1: a write of IH_RB_CNTL with WPTR_OVERFLOW_CLEAR clears IH_RB_WPTR.RB_OVERFLOW (unless `ih_overflow_stuck`).
    if (index == reg::kIhRbCntl && (value & (1u << 31)) && !ih_overflow_stuck) mm_[reg::kIhRbWptr] &= ~1u;
    mm_[index] = value;
  }

  uint64_t length() const override { return 0x40000; }

 private:
  static constexpr uint32_t kPairs[] = {reg::kPcieIndex, reg::kUvdCtxIndex, reg::kDidtIndIndex, reg::kGcCacIndIndex, reg::kMcSeqIoDebugIndex};
  // 6.5: SMC_MESSAGE_0 / SMC_RESP_0 / SMC_MSG_ARG_0 on discrete parts; the SMU 8 registers 0x1C0 / 0x1D0 / 0x1E0 on APUs (the
  // FirmwarePspSmu unit's layout for Carrizo and Stoney).
  uint32_t message_register() const { return apu_ ? 0x1C0u : reg::kSmcMessage0; }
  uint32_t response_register() const { return apu_ ? 0x1D0u : reg::kSmcResp0; }
  uint32_t argument_register() const { return apu_ ? 0x1E0u : reg::kSmcMsgArg0; }
  uint32_t smc_index() const { return apu_ ? reg::kMp0pubIndIndex : reg::kSmcIndIndex11; }
  uint32_t smc_data() const { return apu_ ? reg::kMp0pubIndData : reg::kSmcIndData11; }
  uint32_t smc_data_read() {
    const uint32_t address = mm_[smc_index()];
    if (address == reg::kRomData) {
      const uint32_t word = rom_pointer_ < rom_.size() ? rom_[rom_pointer_] : 0xFFFFFFFFu;
      ++rom_pointer_;
      return word;
    }
    const uint32_t value = smc_[address];
    if (!apu_ && (mm_[reg::kSmcIndAccessCntl] & (1u << 11))) mm_[smc_index()] = address + 4;
    return value;
  }

  std::mutex m_;
  bool apu_;
  bool dead_ = false;
  std::map<uint32_t, uint32_t> mm_, smc_, scratch_, aram_, reads_;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> spaces_;
  std::vector<uint32_t> rom_;
  uint32_t rom_pointer_ = 0;
  bool rom_pointer_armed_ = false;
  bool safe_mode_pending_ = false;
  uint32_t safe_mode_reads_ = 0;
  std::vector<Write> writes_;
  std::vector<std::pair<uint32_t, uint32_t>> messages_;
  static uint32_t bank_key(uint32_t se, uint32_t sh) { return (se << 8) | sh; }
  std::set<uint32_t> grbm_banked_, srbm_banked_;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> grbm_banks_, srbm_banks_;
  std::vector<SelectedWrite> selected_writes_;
};

}  // namespace fakepolaris

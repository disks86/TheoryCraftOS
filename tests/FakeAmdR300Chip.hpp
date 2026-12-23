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

// A register model of an R300-R500 Radeon's index/data spaces, written from docs/Hardware/AMD/R300.md 6.3 and 6.4 (not from the
// driver): the PLL pair 0x0008/0x000C, the PCIE pair 0x0030/0x0034 with the chip's index mask, and the memory-controller pair of the family (R420 0x01F8/0x01FC,
// RV515/R520 and RS600 0x0070/0x0074, RS400/RS480 0x0168/0x016C, RS690/RS740 0x0078/0x007C), each decoding the index the way the
// document gives it and refusing a data write whose index lacks the write enable. Hooks let a test give an indirect register a
// behaviour (a self-clearing bit, an idle status).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

enum class FakeMc : uint8_t { None, R420, Rv515, Rs600, Rs400, Rs690 };

class FakeAmdR300Spaces {
 public:
  struct Write {
    uint32_t reg, value;
  };

  FakeAmdR300Spaces(RegisterModel& model, FakeMc mc, uint32_t pcie_mask) : model_(model), mc_(mc), pcie_mask_(pcie_mask) {
    model_.define(0x0034).on_read([this](uint64_t) -> uint64_t { return pcie_read(); });
    model_.define(0x0034).on_write([this](uint64_t value) { pcie_write(static_cast<uint32_t>(value)); });
    // 6.2: PLL index in the low byte of 0x0008 (bits 5:0, bit 7 write enable), data at 0x000C.
    model_.define(0x000C).on_read([this](uint64_t) -> uint64_t { std::lock_guard<std::mutex> g(lock_); return pll_regs_[pll_index()]; });
    model_.define(0x000C).on_write([this](uint64_t value) {
      const uint32_t index = static_cast<uint32_t>(model_.peek(0x0008));
      std::lock_guard<std::mutex> g(lock_);
      if ((index & 0x80) == 0) { ++errors_; return; }
      pll_regs_[index & 0x3F] = static_cast<uint32_t>(value);
      pll_log_.push_back({index & 0x3Fu, static_cast<uint32_t>(value)});
    });
    if (mc_ == FakeMc::None) return;
    model_.define(data_reg()).on_read([this](uint64_t) -> uint64_t { return mc_access(false, 0); });
    model_.define(data_reg()).on_write([this](uint64_t value) { (void)mc_access(true, static_cast<uint32_t>(value)); });
  }

  uint32_t mc(uint32_t reg) const { std::lock_guard<std::mutex> g(lock_); auto f = mc_regs_.find(reg); return f == mc_regs_.end() ? 0 : f->second; }
  void set_mc(uint32_t reg, uint32_t value) { std::lock_guard<std::mutex> g(lock_); mc_regs_[reg] = value; }
  uint32_t pcie(uint32_t reg) const { std::lock_guard<std::mutex> g(lock_); auto f = pcie_regs_.find(reg); return f == pcie_regs_.end() ? 0 : f->second; }
  void set_pcie(uint32_t reg, uint32_t value) { std::lock_guard<std::mutex> g(lock_); pcie_regs_[reg] = value; }
  uint32_t pll(uint32_t reg) const { std::lock_guard<std::mutex> g(lock_); auto f = pll_regs_.find(reg); return f == pll_regs_.end() ? 0 : f->second; }
  void set_pll(uint32_t reg, uint32_t value) { std::lock_guard<std::mutex> g(lock_); pll_regs_[reg] = value; }
  std::vector<Write> pll_writes() const { std::lock_guard<std::mutex> g(lock_); return pll_log_; }
  std::vector<Write> mc_writes() const { std::lock_guard<std::mutex> g(lock_); return mc_log_; }
  std::vector<Write> pcie_writes() const { std::lock_guard<std::mutex> g(lock_); return pcie_log_; }
  std::vector<uint32_t> mc_writes_to(uint32_t reg) const {
    std::lock_guard<std::mutex> g(lock_);
    std::vector<uint32_t> out;
    for (const Write& w : mc_log_) if (w.reg == reg) out.push_back(w.value);
    return out;
  }
  std::vector<uint32_t> pcie_writes_to(uint32_t reg) const {
    std::lock_guard<std::mutex> g(lock_);
    std::vector<uint32_t> out;
    for (const Write& w : pcie_log_) if (w.reg == reg) out.push_back(w.value);
    return out;
  }
  // Data accesses with an index that did not allow them (a write without the write enable, a read with it on RV515).
  uint32_t protocol_errors() const { std::lock_guard<std::mutex> g(lock_); return errors_; }
  void clear_logs() { std::lock_guard<std::mutex> g(lock_); mc_log_.clear(), pcie_log_.clear(), pll_log_.clear(); }

  // Called for each MC read with the stored value; returns what the chip answers (the stored value is not changed).
  void on_mc_read(std::function<uint32_t(uint32_t reg, uint32_t value)> hook) { std::lock_guard<std::mutex> g(lock_); mc_read_hook_ = std::move(hook); }
  void on_pcie_read(std::function<uint32_t(uint32_t reg, uint32_t value)> hook) { std::lock_guard<std::mutex> g(lock_); pcie_read_hook_ = std::move(hook); }

 private:
  uint32_t pll_index() const { return static_cast<uint32_t>(model_.peek(0x0008)) & 0x3Fu; }
  uint32_t index_reg() const {
    switch (mc_) {
      case FakeMc::R420: return 0x01F8;
      case FakeMc::Rs400: return 0x0168;
      case FakeMc::Rs690: return 0x0078;
      default: return 0x0070;
    }
  }
  uint32_t data_reg() const { return index_reg() + 4; }

  // The index decode of 6.4: register number and whether the index allows a write / a read.
  void decode(uint32_t index, uint32_t* reg, bool* write_ok, bool* read_ok) const {
    switch (mc_) {
      case FakeMc::R420: *reg = index & 0x7F, *write_ok = (index & 0x100) != 0, *read_ok = true; break;
      case FakeMc::Rs400: *reg = index & 0xFF, *write_ok = (index & 0x100) != 0, *read_ok = true; break;
      case FakeMc::Rs690: *reg = index & 0x1FF, *write_ok = (index & 0x200) != 0, *read_ok = true; break;
      case FakeMc::Rs600: *reg = index & 0xFFFF, *write_ok = (index & (1u << 23)) != 0 && (index & (1u << 21)) != 0, *read_ok = (index & (1u << 21)) != 0; break;
      case FakeMc::Rv515:
        *reg = index & 0xFFFF;
        *write_ok = (index & 0xFF0000) == 0xFF0000;
        *read_ok = (index & 0xFF0000) == 0x7F0000;
        break;
      case FakeMc::None: *reg = 0, *write_ok = false, *read_ok = false; break;
    }
  }

  uint32_t mc_access(bool write, uint32_t value) {
    const uint32_t index = static_cast<uint32_t>(model_.peek(index_reg()));
    uint32_t reg = 0;
    bool write_ok = false, read_ok = false;
    decode(index, &reg, &write_ok, &read_ok);
    std::function<uint32_t(uint32_t, uint32_t)> hook;
    uint32_t stored = 0;
    {
      std::lock_guard<std::mutex> g(lock_);
      if (write) {
        if (!write_ok) { ++errors_; return 0; }
        mc_regs_[reg] = value;
        mc_log_.push_back({reg, value});
        return 0;
      }
      if (!read_ok) { ++errors_; return 0xFFFFFFFFu; }
      stored = mc_regs_[reg];
      hook = mc_read_hook_;
    }
    return hook ? hook(reg, stored) : stored;
  }

  uint32_t pcie_read() {
    const uint32_t reg = static_cast<uint32_t>(model_.peek(0x0030)) & pcie_mask_;
    std::function<uint32_t(uint32_t, uint32_t)> hook;
    uint32_t stored = 0;
    {
      std::lock_guard<std::mutex> g(lock_);
      stored = pcie_regs_[reg];
      hook = pcie_read_hook_;
    }
    return hook ? hook(reg, stored) : stored;
  }
  void pcie_write(uint32_t value) {
    const uint32_t index = static_cast<uint32_t>(model_.peek(0x0030));
    std::lock_guard<std::mutex> g(lock_);
    if ((index & ~pcie_mask_) != 0) ++errors_;   // the driver must mask the index itself
    const uint32_t reg = index & pcie_mask_;
    pcie_regs_[reg] = value;
    pcie_log_.push_back({reg, value});
  }

  RegisterModel& model_;
  FakeMc mc_;
  uint32_t pcie_mask_;
  mutable std::mutex lock_;
  std::map<uint32_t, uint32_t> mc_regs_, pcie_regs_, pll_regs_;
  std::vector<Write> mc_log_, pcie_log_, pll_log_;
  uint32_t errors_ = 0;
  std::function<uint32_t(uint32_t, uint32_t)> mc_read_hook_, pcie_read_hook_;
};

}  // namespace drivertest

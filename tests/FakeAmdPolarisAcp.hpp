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
// The audio co-processor of docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.4 for the AmdPolaris host tests: a register BAR in front of
// FakeAmdPolarisGpu that owns the ACP dword indices 0x5000 to 0x5288 and behaves as the document describes.
//
//  - ACP_SOFT_RESET: setting SoftResetAud sets SoftResetAudDone after `reset_ack_reads` reads (never with `reset_stuck`); clearing the
//    request clears the acknowledge.
//  - ACP_STATUS bit 0 follows ACP_CONTROL.ClkEn (frozen with `clock_stuck`).
//  - MEM_SHUT_DOWN_STS_LO / _HI read all ones (0xFFFFFFFF, 0xFFFF) unless `bank_stuck`; the requested bank bits are kept.
//  - ACP_SRBM_Targ_Idx_Data stores into the SRAM at the address last written to ACP_SRBM_Targ_Idx_Addr.
//  - ACP_DMA_CNTL_n: setting DMAChRun marks the channel active in ACP_DMA_CH_STS and records the start (with the ATU writes before
//    it); DMAChRst makes it idle unless the channel is in `stuck_channels`; clearing DMAChRun alone leaves it active (the transfer in
//    flight), so that the driver's reset handshake is exercised.
//  - ACP_EXTERNAL_INTR_STAT is write-one-to-clear; raise() sets bits as the hardware would.
// Assumptions not in the document: the acknowledgements come at once (after the configured reads); the index register does not
// auto-increment.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"

namespace fakepolaris {

class FakeAmdPolarisAcp final : public hardware::driver::IRegisterSpace {
 public:
  struct Start {
    uint32_t channel, control;
    uint32_t atu_writes;     // ACP_DAGB_ATU_CTRL writes of 1 seen so far
  };
  static constexpr uint32_t kFirst = 0x5000, kLast = 0x5288;

  explicit FakeAmdPolarisAcp(FakeAmdPolarisGpu& gpu, uint64_t length = 0x40000) : gpu_(gpu), length_(length) {}

  uint32_t reset_ack_reads = 2;
  bool reset_stuck = false;
  bool clock_stuck = false;
  bool bank_stuck = false;
  std::set<uint32_t> stuck_channels;

  uint32_t reg(uint32_t index) { std::lock_guard<std::mutex> g(m_); return regs_[index]; }
  void set_reg(uint32_t index, uint32_t value) { std::lock_guard<std::mutex> g(m_); regs_[index] = value; }
  uint32_t sram(uint32_t offset) { std::lock_guard<std::mutex> g(m_); return sram_[offset]; }
  std::vector<Start> starts() { std::lock_guard<std::mutex> g(m_); return starts_; }
  std::vector<std::pair<uint32_t, uint32_t>> writes() { std::lock_guard<std::mutex> g(m_); return writes_; }
  std::vector<uint32_t> writes_to(uint32_t index) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<uint32_t> out;
    for (const auto& w : writes_) if (w.first == index) out.push_back(w.second);
    return out;
  }
  void clear_log() { std::lock_guard<std::mutex> g(m_); writes_.clear(); starts_.clear(); }
  void raise(uint32_t channel) { std::lock_guard<std::mutex> g(m_); regs_[0x515E] |= 1u << (16 + channel); }
  void set_active(uint32_t channel, bool active) {
    std::lock_guard<std::mutex> g(m_);
    if (active) regs_[0x5072] |= 1u << channel; else regs_[0x5072] &= ~(1u << channel);
  }
  // The 64-bit byte counter of a stream (high and low registers).
  void set_counter(uint32_t high, uint32_t low, uint64_t value) {
    std::lock_guard<std::mutex> g(m_);
    regs_[high] = static_cast<uint32_t>(value >> 32);
    regs_[low] = static_cast<uint32_t>(value);
  }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    if (index < kFirst || index > kLast || bytes != 4) return gpu_.read(offset, bytes);
    std::lock_guard<std::mutex> g(m_);
    if (index == 0x5134 && (regs_[index] & (1u << 8)) && !reset_stuck && ++reset_reads_ >= reset_ack_reads) regs_[index] |= 1u << 24;
    if (index == 0x51FA) return bank_stuck ? 0x7FFFFFFFu : 0xFFFFFFFFu;
    if (index == 0x51FB) return bank_stuck ? 0x7FFFu : 0xFFFFu;
    return regs_[index];
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    if (index < kFirst || index > kLast || bytes != 4) {
      gpu_.write(offset, bytes, value64);
      return;
    }
    const uint32_t value = static_cast<uint32_t>(value64);
    std::lock_guard<std::mutex> g(m_);
    writes_.push_back({index, value});
    if (index == 0x5134) {
      if (!(value & (1u << 8))) {
        regs_[index] = value & ~(1u << 24);
      } else {
        if (!(regs_[index] & (1u << 8))) reset_reads_ = 0;
        regs_[index] = (value & ~(1u << 24)) | (regs_[index] & (1u << 24));
      }
      return;
    }
    if (index == 0x5131) {
      regs_[index] = value;
      if (!clock_stuck) regs_[0x5133] = value & 1u;
      return;
    }
    if (index == 0x51A0) {
      sram_[regs_[0x519F]] = value;
      return;
    }
    if (index == 0x515E) {
      regs_[index] &= ~value;
      return;
    }
    if (index == 0x510F && value == 1) ++atu_writes_;
    if (index >= 0x5000 && index < 0x5010) {
      const uint32_t channel = index - 0x5000;
      const uint32_t old = regs_[index];
      regs_[index] = value;
      if ((value & 2u) && !(old & 2u)) {
        regs_[0x5072] |= 1u << channel;
        starts_.push_back({channel, value, atu_writes_});
      }
      if ((value & 1u) && !stuck_channels.count(channel)) regs_[0x5072] &= ~(1u << channel);
      return;
    }
    regs_[index] = value;
  }

  uint64_t length() const override { return length_; }

 private:
  FakeAmdPolarisGpu& gpu_;
  uint64_t length_;
  std::mutex m_;
  std::map<uint32_t, uint32_t> regs_;
  std::map<uint32_t, uint32_t> sram_;
  std::vector<std::pair<uint32_t, uint32_t>> writes_;
  std::vector<Start> starts_;
  uint32_t reset_reads_ = 0;
  uint32_t atu_writes_ = 0;
};

}  // namespace fakepolaris

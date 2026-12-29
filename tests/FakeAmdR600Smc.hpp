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

// A model of the R7xx system management controller as docs/Hardware/AMD/R600R700.md section 8.4 describes it, on the BAR 2
// register model: 64 KiB of SMC RAM behind SMC_SRAM_ADDR / SMC_SRAM_DATA, SMC_IO, SMC_MSG and the ten vector registers.
//
// Assumptions of this model (from the document, not from hardware):
//   - SMC_SRAM_ADDR bits 15:0 hold the byte address; the driver must set SMC_SRAM_AUTO_INC_DIS (bit 16) on every address write (an
//     address write without it is counted as a violation) and the address must be a multiple of 4 (else a violation, no access).
//   - SMC_SRAM_DATA reads or writes the four bytes at the address, the first byte of SMC memory in bits 31:24.
//   - SMC_IO: the SMC runs when SMC_RST_N (bit 0) and SMC_CLK_EN (bit 11) are both set. A RAM or vector write while it runs is a
//     violation (the load procedure stops it first), except a RAM write after a Halt message (0x10) and before Resume (0x11): the
//     state change of R600R700.Dpm.md 7.10 copies the driver state while the firmware is halted. Halt sets SMC_STOP_MODE (bit 2) and
//     Resume clears it (the "inactive" the state change waits for; `halt_sets_stop_mode` false models firmware that never stops).
//   - SMC_MSG: a write of HOST_SMC_MSG while the SMC runs clears HOST_SMC_RESP and answers after `answer_after_reads` reads of the
//     register with `answer` (0x01 OK by default, 0xFF failed, 0 = never answers). A message while it does not run is never answered.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdR600Smc {
 public:
  static constexpr uint32_t kAddr = 0x200, kData = 0x204, kIo = 0x208, kMsg = 0x20C, kVectors = 0x218;

  explicit FakeAmdR600Smc(RegisterModel& bar) : bar_(bar), ram_(0x10000, 0) {
    bar_.define(kAddr).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      if ((v & (1u << 16)) == 0) violations_.push_back("address write without SMC_SRAM_AUTO_INC_DIS");
      address_ = static_cast<uint32_t>(v & 0xFFFF);
      if (address_ & 3) violations_.push_back("unaligned SMC address");
    });
    bar_.define(kData)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          if (running_locked() && !halted_) violations_.push_back("SMC RAM written while running");
          if (address_ & 3) return;
          for (uint32_t i = 0; i < 4; ++i) ram_[address_ + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
          ++data_writes_;
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          if (address_ & 3) return 0;
          uint32_t w = 0;
          for (uint32_t i = 0; i < 4; ++i) w = w << 8 | ram_[address_ + i];
          return w;
        });
    bar_.define(kIo).reset_value(0);
    for (uint32_t i = 0; i < 10; ++i) {
      bar_.define(kVectors + 4 * i).on_write([this](uint64_t) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (running_locked()) violations_.push_back("vector written while running");
      });
    }
    bar_.define(kMsg)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          messages_.push_back(static_cast<uint8_t>(v & 0xFF));
          if ((v & 0xFF) == 0x10 && running_locked()) {
            halted_ = true;
            // The firmware stops: SMC_STOP_MODE (bit 2) reads set until Resume.
            if (halt_sets_stop_mode) bar_.poke(kIo, bar_.peek(kIo) | (1u << 2));
          }
          if ((v & 0xFF) == 0x11) {
            halted_ = false;
            bar_.poke(kIo, bar_.peek(kIo) & ~uint64_t{1u << 2});
          }
          pending_ = running_locked() && answer_ != 0;
          reads_left_ = answer_after_reads;
          response_ = 0;
        })
        .on_read([this](uint64_t current) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          if (pending_) {
            if (reads_left_ == 0) {
              response_ = answer_;
              pending_ = false;
            } else {
              --reads_left_;
            }
          }
          return (current & ~uint64_t{0xFF00}) | uint64_t{response_} << 8;
        });
  }

  bool running() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return running_locked();
  }
  uint8_t ram(uint32_t address) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return ram_[address];
  }
  void fill_ram(uint8_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint8_t& b : ram_) b = value;
  }
  std::vector<uint8_t> messages() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return messages_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  uint64_t data_writes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return data_writes_;
  }
  void set_answer(uint8_t answer) {
    std::lock_guard<std::mutex> guard(mutex_);
    answer_ = answer;
  }

  uint32_t answer_after_reads = 3;
  bool halt_sets_stop_mode = true;   // false: the firmware never reports itself inactive after Halt

 private:
  bool running_locked() const {
    const uint64_t io = bar_.peek(kIo);
    return (io & 1) != 0 && (io & (1u << 11)) != 0;
  }

  RegisterModel& bar_;
  mutable std::mutex mutex_;
  std::vector<uint8_t> ram_;
  uint32_t address_ = 0;
  uint8_t answer_ = 0x01;
  uint8_t response_ = 0;
  bool pending_ = false;
  bool halted_ = false;
  uint32_t reads_left_ = 0;
  uint64_t data_writes_ = 0;
  std::vector<uint8_t> messages_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest

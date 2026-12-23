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

// The Sandy Bridge power-controller mailbox (Gen6SandyBridge.md 5.7, 6.6) as a model on a register space.
//
// Assumptions of this model:
//  - A write of GEN6_PCODE_MAILBOX with bit 31 set runs the command in bits 7:0 at once (unless `never_completes`): DATA is replaced by the
//    answer, the mailbox reads the completion code with bit 31 clear.
//  - Commands 0x04 (store the RC6 voltage IDs from DATA bits 23:0), 0x05 (answer them), 0x08 (store a minimum-frequency entry: GPU ratio
//    bits 7:0, CPU ratio 15:8, ring 23:16), 0x09 (answer the CPU ratio of the GPU ratio in DATA bits 7:0), 0x0C (answer the overclocking
//    word). Anything else completes with code 1 (illegal command). `fail_code`, when non-zero, is returned for every command instead.
//  - DATA1 must be written 0 before each command (counted in `data1_nonzero` otherwise).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelGen6Pcode {
 public:
  static constexpr uint32_t kMailbox = 0x138124, kData = 0x138128, kData1 = 0x13812C;

  explicit FakeIntelGen6Pcode(RegisterModel& regs) : regs_(regs) {
    regs_.define(kMailbox).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
  }

  struct State {
    uint32_t vids = 0x00302929;          // RC6 41 (450 mV), RC6p 41, RC6pp 48
    uint32_t overclock = 0;
    std::map<uint8_t, uint8_t> table;    // GPU ratio -> CPU ratio
    std::vector<uint32_t> entries;       // every 0x08 data word in order
    std::vector<uint32_t> commands;      // every command word
    uint32_t vid_writes = 0;
    uint32_t data1_nonzero = 0;
    uint32_t fail_code = 0;
    bool never_completes = false;
  };
  template <class F>
  void with(F&& f) {
    std::lock_guard<std::mutex> g(m_);
    f(s_);
  }
  State snapshot() {
    std::lock_guard<std::mutex> g(m_);
    return s_;
  }

 private:
  void run(uint32_t word) {
    if ((word & (1u << 31)) == 0) return;
    uint32_t data = static_cast<uint32_t>(regs_.peek(kData));
    const uint32_t data1 = static_cast<uint32_t>(regs_.peek(kData1));
    uint32_t code = 0;
    bool complete = true;
    {
      std::lock_guard<std::mutex> g(m_);
      s_.commands.push_back(word);
      s_.data1_nonzero += data1 != 0;
      if (s_.never_completes) {
        complete = false;
      } else if (s_.fail_code != 0) {
        code = s_.fail_code;
      } else {
        switch (word & 0xFFu) {
          case 0x04: s_.vids = data & 0xFFFFFFu; ++s_.vid_writes; break;
          case 0x05: data = s_.vids; break;
          case 0x08:
            s_.entries.push_back(data);
            s_.table[static_cast<uint8_t>(data)] = static_cast<uint8_t>(data >> 8);
            break;
          case 0x09: data = s_.table.count(static_cast<uint8_t>(data)) ? s_.table[static_cast<uint8_t>(data)] : 0u; break;
          case 0x0C: data = s_.overclock; break;
          default: code = 1; break;
        }
      }
    }
    if (!complete) return;   // bit 31 stays set
    regs_.poke(kData, data);
    regs_.poke(kMailbox, code);
  }

  RegisterModel& regs_;
  std::mutex m_;
  State s_;
};

}  // namespace drivertest

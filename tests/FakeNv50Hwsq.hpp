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

// The PBUS hardware sequencer as docs/Hardware/Nvidia/NV50Tesla.md 15.2 describes it, over a RegisterModel BAR0: a write of the trigger
// value to 0x130c runs the words found at the chip's code address (0x1400 on G80-G92, 0x080000 on G94+), byte by byte, and the model
// records what the script did as text lines ("w 0x4028 0x80010000", "flag 16 = 1", "event 0 = 1", "wait 8", "end").
//
// Assumptions of this model:
//  - the script runs at once when 0x130c is written; 0x1308 bit 8 reads 0 afterwards (or stays 1 forever with `hang`);
//  - an event wait for FB_PAUSED (0) is satisfied when flag 16 has the state the wait asks for (pause takes effect at once); a wait for
//    any other event is satisfied at once;
//  - register writes reach the register model (its hooks run); while flag 16 is 1 the model records "paused" with every write, so a test
//    can tell which writes happened with memory paused;
//  - an opcode outside the 15.2 table ends the run with "bad 0x..".
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace nv50test {

class FakeNv50Hwsq {
 public:
  FakeNv50Hwsq(drivertest::RegisterModel& bar0, uint32_t code, uint32_t max_words, uint32_t trigger)
      : bar0_(bar0), code_(code), max_words_(max_words), trigger_(trigger) {
    bar0_.define(0x00130c).on_write([this](uint64_t value) {
      if (value == trigger_) run();
    });
  }

  bool hang = false;
  std::vector<std::string> log;
  uint32_t runs = 0;
  bool memory_paused = false;

  bool logged(const std::string& line) const {
    for (const std::string& l : log) {
      if (l == line) return true;
    }
    return false;
  }
  // The position of `line` in the log, or -1.
  int position(const std::string& line) const {
    for (size_t i = 0; i < log.size(); ++i) {
      if (log[i] == line) return static_cast<int>(i);
    }
    return -1;
  }

 private:
  static std::string hex(uint64_t v) {
    char buffer[24];
    snprintf(buffer, sizeof buffer, "0x%llx", static_cast<unsigned long long>(v));
    return buffer;
  }
  uint8_t byte(uint32_t at) const { return static_cast<uint8_t>(bar0_.peek(code_ + (at & ~3u)) >> (8 * (at & 3))); }

  void run() {
    ++runs;
    log.clear();
    const uint32_t limit = max_words_ * 4;
    uint32_t data = 0, address = 0;
    uint32_t at = 0;
    while (at < limit) {
      const uint8_t op = byte(at);
      if (op == 0x7f) {
        log.push_back("end");
        break;
      }
      if (op == 0xe2 || op == 0xe0) {
        uint32_t v = 0;
        for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{byte(at + 1 + i)} << (8 * i);
        at += 5;
        if (op == 0xe2) {
          data = v;
        } else {
          address = v;
          write(address, data);
        }
        continue;
      }
      if (op == 0x42 || op == 0x40) {
        const uint32_t v = uint32_t{byte(at + 1)} | uint32_t{byte(at + 2)} << 8;
        at += 3;
        if (op == 0x42) {
          data = (data & 0xffff0000u) | v;
        } else {
          address = (address & 0xffff0000u) | v;
          write(address, data);
        }
        continue;
      }
      if (op == 0x5f) {
        log.push_back("event " + std::to_string(byte(at + 1)) + " = " + std::to_string(byte(at + 2)));
        at += 3;
        continue;
      }
      if (op >= 0x80 && op < 0xe0) {
        const uint32_t flag = op & 0x1f;
        if (op < 0xa0) {
          log.push_back("release " + std::to_string(flag));
          if (flag == 16) memory_paused = false;
        } else {
          const bool state = op < 0xc0;   // 0xa0: override to 1, 0xc0: override to 0
          log.push_back("flag " + std::to_string(flag) + " = " + (state ? "1" : "0"));
          if (flag == 16) memory_paused = state;
        }
        ++at;
        continue;
      }
      if (op < 0x40) {
        const uint64_t len = op & 3, shift = (op >> 2) & 0xf;
        log.push_back("wait " + std::to_string(len << (2 * shift)));
        ++at;
        continue;
      }
      log.push_back("bad " + hex(op));
      break;
    }
    bar0_.poke(0x001308, hang ? 0x100 : 0);
  }
  void write(uint32_t address, uint32_t value) {
    log.push_back("w " + hex(address) + " " + hex(value) + (memory_paused ? " paused" : ""));
    bar0_.write32(address, value);
  }

  drivertest::RegisterModel& bar0_;
  uint32_t code_, max_words_, trigger_;
};

}  // namespace nv50test

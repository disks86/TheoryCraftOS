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

// Host tests only: a model of the CP crash dumper, written from docs/Hardware/Qualcomm/AdrenoGmu.md section 10.14 (not from the driver).
//
// Writing CP_CRASH_DUMP_CNTL = 1 makes the model read CP_CRASH_DUMP_SCRIPT_BASE (64-bit), walk the script in GPU memory 16 bytes at a time
// and execute it against the GPU register model, then set CP_CRASH_DUMP_STATUS bit 1. CNTL = 0 clears the status.
//
// Assumptions of this model:
// - An entry whose word 1 has bit 21 set is a register write of word 0's low 32 bits to register bits 63:44 (the count field must be 1);
//   otherwise it reads `word1 & 0x1fffff` dwords from that register on into GPU memory at word 0. Word 1 == 0 ends the script.
// - The CP stops (and never reports done) at an entry it cannot execute: an address outside every GPU buffer, or a script that runs past the
//   end of its buffer. `hang = true` models a CP that never finishes.
// - Reading registers through the dumper has no side effects on them (peek, not read).
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoGmuCrashDumper {
 public:
  bool hang = false;
  uint32_t runs = 0, writes_done = 0, reads_done = 0;
  bool bad_script = false;

  FakeAdrenoGmuCrashDumper(RegisterModel& gpu, FakeAdrenoGmuGpuMemory& memory, bool a8xx)
      : gpu_(gpu), memory_(memory), base_(a8xx ? 0x842 : 0x900), cntl_(a8xx ? 0x844 : 0x902), status_(a8xx ? 0x845 : 0x903) {
    gpu_.define(W(cntl_)).on_write([this](uint64_t value) {
      if (value & 1) {
        run();
      } else {
        gpu_.poke(W(status_), 0);
      }
    });
  }

 private:
  static uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

  // The host bytes behind [address, address + bytes) of one GPU buffer, or null.
  uint8_t* host(uint64_t address, uint64_t bytes) {
    for (auto& [start, data] : memory_.buffers) {
      if (address >= start && address - start <= data.size() && bytes <= data.size() - (address - start)) return data.data() + (address - start);
    }
    return nullptr;
  }

  void run() {
    ++runs;
    if (hang) return;
    uint64_t script = gpu_.peek(W(base_)) | gpu_.peek(W(base_ + 1)) << 32;
    for (;;) {
      const uint8_t* entry = host(script, 16);
      if (!entry) {
        bad_script = true;
        return;
      }
      uint64_t word0, word1;
      memcpy(&word0, entry, 8);
      memcpy(&word1, entry + 8, 8);
      if (word1 == 0) break;
      const uint32_t reg = static_cast<uint32_t>(word1 >> 44);
      const uint32_t count = static_cast<uint32_t>(word1 & 0x1fffff);
      if (word1 & (uint64_t{1} << 21)) {
        if (count != 1) {
          bad_script = true;
          return;
        }
        gpu_.poke(W(reg), static_cast<uint32_t>(word0));
        ++writes_done;
      } else {
        uint8_t* out = host(word0, uint64_t{count} * 4);
        if (!out) {
          bad_script = true;
          return;
        }
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t value = static_cast<uint32_t>(gpu_.peek(W(reg + i)));
          memcpy(out + i * 4, &value, 4);
        }
        ++reads_done;
      }
      script += 16;
    }
    gpu_.poke(W(status_), 1u << 1);
  }

  RegisterModel& gpu_;
  FakeAdrenoGmuGpuMemory& memory_;
  uint32_t base_, cntl_, status_;
};

}  // namespace drivertest

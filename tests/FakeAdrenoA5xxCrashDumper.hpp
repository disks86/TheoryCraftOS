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

// A model of the A5xx crash dumper (docs/Hardware/Qualcomm/AdrenoA5xx.md 15 "State capture"), written from the document's entry table and
// run sequence. Writing 1 to CP_CRASH_DUMP_CNTL makes it walk the script at CP_CRASH_SCRIPT_BASE through the GPU map and set bit 2.
//
// Assumptions of this model:
//   - An entry with bit 21 of word 1 set is a register write (value in word 0); otherwise it is a read of `word 1 & 0x1FFFFF` dwords into the
//     address in word 0. Two zero words end the script. The document gives the encodings, not how the CP tells them apart.
//   - Reads of HLSQ_DBG_AHB_READ_APERTURE return (HLSQ_DBG_READ_SEL << 8) ^ index, so a test can tell which block was selected; reads of any
//     other register return the register model's value at consecutive registers.
//   - The script runs at once (inside the write); `never_finish` keeps bit 2 clear for the timeout path.
//   - An entry or destination outside every mapping stops the walk and counts a fault.
#pragma once
#include <stdint.h>
#include <string.h>
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace drivertest {

class FakeAdrenoA5xxCrashDumper {
 public:
  FakeAdrenoA5xxCrashDumper(RegisterModel& gpu, FakeAdrenoA5xxGpuMap& map) : gpu_(gpu), map_(map) {
    using namespace hardware::adreno_a5xx;
    gpu_.define(reg::byte(reg::kCpCrashDumpCntl)).on_write([this](uint64_t value) {
      if ((value & 1) == 0) return;
      ++runs;
      execute();
      if (!never_finish) gpu_.poke(reg::byte(reg::kCpCrashDumpCntl), value | (1u << 2));
    });
  }

  bool never_finish = false;
  uint32_t runs = 0;
  uint32_t faults = 0;
  uint32_t writes = 0, reads = 0;
  uint32_t last_sel = 0;

 private:
  static uint64_t load64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
  }
  void execute() {
    using namespace hardware::adreno_a5xx;
    const uint64_t base = gpu_.peek(reg::byte(reg::kCpCrashScriptBaseLo)) | gpu_.peek(reg::byte(reg::kCpCrashScriptBaseHi)) << 32;
    for (uint32_t i = 0; i < 65536; ++i) {
      const uint8_t* entry = map_.translate(base + uint64_t{i} * 16, 16);
      if (!entry) {
        ++faults;
        return;
      }
      const uint64_t w0 = load64(entry), w1 = load64(entry + 8);
      if (w0 == 0 && w1 == 0) return;
      const uint32_t r = static_cast<uint32_t>(w1 >> 44);
      if (w1 & (uint64_t{1} << 21)) {
        ++writes;
        if (r == reg::kHlsqDbgReadSel) last_sel = static_cast<uint32_t>(w0);
        gpu_.poke(reg::byte(r), static_cast<uint32_t>(w0));
        continue;
      }
      const uint32_t count = static_cast<uint32_t>(w1 & 0x1FFFFF);
      uint8_t* out = map_.translate(w0, uint64_t{count} * 4);
      if (!out) {
        ++faults;
        return;
      }
      ++reads;
      for (uint32_t k = 0; k < count; ++k) {
        const uint32_t v = r == reg::kHlsqDbgAhbReadAperture ? ((last_sel << 8) ^ k) : static_cast<uint32_t>(gpu_.peek(reg::byte(r + k)));
        memcpy(out + uint64_t{k} * 4, &v, 4);
      }
    }
  }
  RegisterModel& gpu_;
  FakeAdrenoA5xxGpuMap& map_;
};

}  // namespace drivertest

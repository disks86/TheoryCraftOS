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

// Runs a 3D state stream built by the driver through the front-end model (FakeVivGcFe.hpp) the way the core would: the words are placed
// at a GPU address, an END is appended, and the FE executes them from the start with a prefetch covering the whole buffer. The test then
// reads the state writes in order, the last value of each state, the draw commands and the FE's violations (a STALL without its
// semaphore, an unknown opcode, a command running past the end).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeVivGcFe.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"

namespace drivertest {

class FakeVivGcStream {
 public:
  static constexpr uint32_t kBase = 0x10000000;
  static constexpr uint32_t kWords = 16384;

  FakeVivGcStream() : words_(kWords, 0) {}
  hardware::viv_gc::VivGcCommandWriter writer() { return hardware::viv_gc::VivGcCommandWriter(ArrayView<uint32_t>(words_.data(), kWords - 2)); }

  // Executes what `w` wrote (which must come from writer()) followed by END. True when the FE reached the END without a violation.
  bool run(const hardware::viv_gc::VivGcCommandWriter& w) {
    const uint32_t used = w.position();
    words_[used] = 0x10000000;   // END
    words_[used + 1] = 0;
    fe = FakeVivGcFe();
    fe.memory = [this](uint32_t address, uint32_t count) -> const uint32_t* {
      if (address < kBase || (address - kBase) / 4 + count > kWords) return nullptr;
      return words_.data() + (address - kBase) / 4;
    };
    const FakeVivGcFe::Stop stop = fe.start(kBase, (used + 2) / 2);
    for (const std::string& v : fe.violations) printf("  FE: %s\n", v.c_str());
    return stop == FakeVivGcFe::Stop::End && fe.violations.empty();
  }

  // The index in fe.writes of the first write to `offset` at or after `from`, or -1.
  int find(uint32_t offset, int from = 0) const {
    for (int i = from; i < static_cast<int>(fe.writes.size()); ++i)
      if (fe.writes[i].first == offset) return i;
    return -1;
  }

  FakeVivGcFe fe;

 private:
  std::vector<uint32_t> words_;
};

}  // namespace drivertest

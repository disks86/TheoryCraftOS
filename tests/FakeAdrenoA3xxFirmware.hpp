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

// Host tests only: a firmware source holding made-up A3xx microcode files (the real images are not redistributable and not needed: the model only
// checks that the words reach the ports in order). Records every name asked for.
#pragma once
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"

namespace drivertest {

struct FakeAdrenoA3xxFirmware final : hardware::driver::IFirmwareSource {
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
  std::vector<std::string> asked;

  // A file of `dwords` little-endian words: word i = base + i (word 1 is the PM4 version, word 5 the PFP version).
  static std::vector<uint8_t> image(uint32_t base, uint32_t dwords) {
    std::vector<uint8_t> out;
    for (uint32_t i = 0; i < dwords; ++i)
      for (int s = 0; s < 32; s += 8) out.push_back(static_cast<uint8_t>((base + i) >> s));
    return out;
  }
  // The two files of a chip family under "qcom/".
  void add_family(const char* pm4, const char* pfp, uint32_t dwords = 9) {
    files.push_back({std::string("qcom/") + pm4, image(0x1000, dwords)});
    files.push_back({std::string("qcom/") + pfp, image(0x2000, dwords)});
  }

  bool read(StringView name, ByteBuffer& out) override {
    const std::string wanted(name.data(), name.size());
    asked.push_back(wanted);
    for (const auto& [n, data] : files) {
      if (n == wanted) {
        out.clear();
        return out.append(ConstByteView(data.data(), data.size()));
      }
    }
    return false;
  }
};

}  // namespace drivertest

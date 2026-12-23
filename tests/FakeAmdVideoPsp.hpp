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

// Host tests only: the PSP side of the AMD video unit (hardware::amd_video::AmdVideoPsp), written from docs/Hardware/AMD/VideoCodecs.md
// section 7.7 and VideoCodecs.Sequences.md sections 4.2 and 6.5.
//
// Assumptions of this model: every command answers at once with the configured result (`accept`, `accept_jpeg`, `accept_mmhub`); each
// call is counted and its arguments kept, and, when an SRAM view is given, the records the PSP was asked to load are copied out at the
// time of the call (so a test sees what the PSP saw, not what the buffer held later).
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"

namespace drivertest {

class FakeAmdVideoPsp final : public hardware::amd_video::AmdVideoPsp {
 public:
  bool accept = true, accept_jpeg = true, accept_mmhub = true;
  uint32_t calls = 0, instance = 0xFF, bytes = 0;
  uint64_t address = 0;
  uint32_t jpeg_calls = 0, jpeg_instance = 0xFF, jpeg_bytes = 0;
  uint64_t jpeg_address = 0;
  uint32_t mmhub_calls = 0;
  // Optional: the SRAM buffer the unit records into; the JPEG load copies the bytes it names into `jpeg_records`.
  const uint32_t* sram = nullptr;
  uint32_t sram_dwords = 0;
  std::vector<uint32_t> jpeg_records;

  bool load_dpg_sram(uint32_t inst, uint64_t addr, uint32_t size) override {
    ++calls, instance = inst, address = addr, bytes = size;
    return accept;
  }
  bool load_jpeg_dpg_sram(uint32_t inst, uint64_t addr, uint32_t size) override {
    ++jpeg_calls, jpeg_instance = inst, jpeg_address = addr, jpeg_bytes = size;
    jpeg_records.clear();
    for (uint32_t i = 0; sram != nullptr && i < size / 4 && i < sram_dwords; ++i) jpeg_records.push_back(sram[i]);
    return accept_jpeg;
  }
  bool set_mmhub_eco_security_level() override {
    ++mmhub_calls;
    return accept_mmhub;
  }
};

}  // namespace drivertest

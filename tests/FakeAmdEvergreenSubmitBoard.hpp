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

// The board of the submission tests: the register model of FakeAmdEvergreenGpu, 2 MiB of "GTT" above 4 GiB (so the bits 39:32 words
// matter) holding the write-back page, the GFX ring, both DMA rings, a data area and the IB pool, and the engine models of
// FakeAmdEvergreenEngines.hpp reading it.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdEvergreenEngines.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"

namespace drivertest {

struct FakeAmdEvergreenSubmitBoard {
  static constexpr uint64_t kBase = 0x12'2000'0000ull;
  static constexpr uint32_t kWb = 0, kGfxRing = 64u << 10, kDma0Ring = 128u << 10, kDma1Ring = 192u << 10, kData = 256u << 10,
                            kPool = 1u << 20, kBytes = 2u << 20;
  static constexpr uint32_t kGfxRingBytes = 64u << 10, kDmaRingBytes = 64u << 10;

  explicit FakeAmdEvergreenSubmitBoard(const hardware::amd_evergreen::AmdEvergreenChip& chip)
      : gpu(chip), words(kBytes / 4, 0), cp(gpu.mmio, memory), dma0(gpu.mmio, memory, 0), dma1(gpu.mmio, memory, 1) {
    memory.map(kBase, words.data(), kBytes);
  }
  ArrayView<uint32_t> view(uint32_t offset, uint32_t bytes) { return ArrayView<uint32_t>(words.data() + offset / 4, bytes / 4); }
  ArrayView<uint32_t> writeback() { return view(kWb, 4096); }
  uint32_t word(uint32_t offset) const { return words[offset / 4]; }
  uint64_t gpu_address(uint32_t offset) const { return kBase + offset; }

  FakeAmdEvergreenGpu gpu;
  std::vector<uint32_t> words;
  FakeAmdEvergreenMemory memory;
  FakeAmdEvergreenCp cp;
  FakeAmdEvergreenDma dma0;
  FakeAmdEvergreenDma dma1;
};

// A sink that collects words.
struct WordSink {
  std::vector<uint32_t> w;
  void write(uint32_t v) { w.push_back(v); }
};

}  // namespace drivertest

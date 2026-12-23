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

// Host tests only: a register BAR of an amdgpu device as AmdgpuCore.md 5.2, 6.2 and 6.4 describe it. The PCIE index/data pair (with its
// index-high register) reaches a sparse indirect space (SMN), MM_INDEX/MM_INDEX_HI/MM_DATA reach a sparse VRAM, and a frame-buffer BAR
// shows the start of the same VRAM. Both spaces are separate from the register model's own storage, so a test can see that an access
// went the way the document says.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "RegisterModel.hpp"

namespace amdcoretest {

class FakeAmdCoreDevice {
 public:
  // `bar_words`: the register BAR's length in 32-bit words.
  explicit FakeAmdCoreDevice(uint64_t bar_words) : bar("amdgpu-mmio", bar_words * 4), aperture("amdgpu-fb", kApertureBytes) {
    using namespace hardware::amd_core;
    bar.define(fixed_reg::kPcieData * 4)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(lock);
          smn[pcie_address()] = static_cast<uint32_t>(v);
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(lock);
          const auto it = smn.find(pcie_address());
          return it == smn.end() ? 0 : it->second;
        });
    bar.define(fixed_reg::kMmData * 4)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(lock);
          vram[vram_address()] = static_cast<uint32_t>(v);
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(lock);
          return vram_word(vram_address());
        });
    for (uint64_t at = 0; at < kApertureBytes; at += 4) {
      aperture.define(at).on_read([this, at](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> g(lock);
        return vram_word(at);
      });
    }
  }

  uint64_t pcie_address() const {
    using namespace hardware::amd_core;
    return bar.peek(fixed_reg::kPcieIndex * 4) | (bar.peek(fixed_reg::kPcieIndexHi * 4) & 0xFF) << 32;
  }
  uint64_t vram_address() const {
    using namespace hardware::amd_core;
    const uint64_t index = bar.peek(fixed_reg::kMmIndex * 4);
    return (index & 0x7FFFFFFFu) | bar.peek(fixed_reg::kMmIndexHi * 4) << 31;
  }
  uint32_t vram_word(uint64_t address) const {
    const auto it = vram.find(address);
    return it == vram.end() ? 0 : it->second;
  }
  void put_vram(uint64_t address, const std::vector<uint8_t>& bytes) {
    std::lock_guard<std::mutex> g(lock);
    for (size_t i = 0; i < bytes.size(); i += 4) {
      uint32_t w = 0;
      for (size_t k = 0; k < 4 && i + k < bytes.size(); ++k) w |= uint32_t{bytes[i + k]} << (8 * k);
      vram[address + i] = w;
    }
  }

  static constexpr uint64_t kApertureBytes = 256;
  drivertest::RegisterModel bar;
  drivertest::RegisterModel aperture;
  mutable std::mutex lock;
  std::map<uint64_t, uint32_t> smn;    // indirect space, by byte address
  std::map<uint64_t, uint32_t> vram;   // VRAM, by byte address
};

}  // namespace amdcoretest

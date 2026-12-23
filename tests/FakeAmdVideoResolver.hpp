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

// A process address space for the AMD video command-stream checkers: user virtual ranges, the device address each starts at, and the
// bytes the CPU sees there. Read-only once built, so several threads may resolve through it at once.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoChecker.hpp"

namespace amd_video_test {

class FakeAmdVideoResolver final : public hardware::amd_video::IIbResolver {
 public:
  struct Mapping {
    uint64_t va = 0, bytes = 0, device = 0;
    std::vector<uint8_t> cpu;   // `bytes` long, zero-filled
  };

  // Adds a mapping and returns its index (for writing its contents).
  size_t map(uint64_t va, uint64_t bytes, uint64_t device) {
    Mapping m;
    m.va = va, m.bytes = bytes, m.device = device;
    m.cpu.assign(bytes, 0);
    mappings_.push_back(static_cast<Mapping&&>(m));
    return mappings_.size() - 1;
  }
  void put32(size_t mapping, uint64_t offset, uint32_t value) { memcpy(&mappings_[mapping].cpu[offset], &value, 4); }
  void put32s(size_t mapping, uint64_t offset, std::initializer_list<uint32_t> values) {
    for (uint32_t v : values) put32(mapping, offset, v), offset += 4;
  }
  Mapping& mapping(size_t index) { return mappings_[index]; }
  // Makes the CPU view of a mapping shorter than the mapping (a buffer the CPU can only partly see).
  void limit_cpu(size_t mapping, uint64_t bytes) { cpu_limit_.resize(mappings_.size(), UINT64_MAX), cpu_limit_[mapping] = bytes; }

  bool resolve(uint64_t address, hardware::amd_video::IbBuffer* out) override {
    for (size_t i = 0; i < mappings_.size(); ++i) {
      const Mapping& m = mappings_[i];
      if (address < m.va || address - m.va >= m.bytes) continue;
      const uint64_t at = address - m.va;
      out->device_address = m.device + at;
      out->bytes = m.bytes - at;
      uint64_t visible = m.bytes;
      if (i < cpu_limit_.size() && cpu_limit_[i] < visible) visible = cpu_limit_[i];
      out->cpu = at < visible ? ConstByteView(m.cpu.data() + at, visible - at) : ConstByteView();
      return true;
    }
    return false;
  }

 private:
  std::vector<Mapping> mappings_;
  std::vector<uint64_t> cpu_limit_;
};

// A radeon submission's relocation list: buffer index -> device address, size and the bytes the CPU sees.
class FakeAmdVideoRelocs final : public hardware::amd_video::IRelocResolver {
 public:
  size_t add(uint64_t bytes, uint64_t device) {
    FakeAmdVideoResolver::Mapping m;
    m.bytes = bytes, m.device = device;
    m.cpu.assign(bytes, 0);
    buffers_.push_back(static_cast<FakeAmdVideoResolver::Mapping&&>(m));
    return buffers_.size() - 1;
  }
  FakeAmdVideoResolver::Mapping& buffer(size_t index) { return buffers_[index]; }
  void put32(size_t index, uint64_t offset, uint32_t value) { memcpy(&buffers_[index].cpu[offset], &value, 4); }
  void put32s(size_t index, uint64_t offset, std::initializer_list<uint32_t> values) {
    for (uint32_t v : values) put32(index, offset, v), offset += 4;
  }

  bool resolve(uint32_t index, uint64_t offset, hardware::amd_video::IbBuffer* out) override {
    if (index >= buffers_.size()) return false;
    const FakeAmdVideoResolver::Mapping& m = buffers_[index];
    out->device_address = m.device + offset;
    out->bytes = offset < m.bytes ? m.bytes - offset : 0;
    out->cpu = offset < m.bytes ? ConstByteView(m.cpu.data() + offset, m.bytes - offset) : ConstByteView();
    return true;
  }

 private:
  std::vector<FakeAmdVideoResolver::Mapping> buffers_;
};

}  // namespace amd_video_test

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

// A model of the GPU side of the Nv30 buffer manager (docs/Hardware/Nvidia/NV30NV40.md sections 9 and 15): VRAM as a byte array, a GART
// aperture whose mappings point at system pages (bus address = pointer, as on the identity-mapped machine), M2MF page copies that really
// move bytes between the two, PFB tile regions that remember their request (and are only allowed to change while nothing else of the GPU
// runs: the model checks that no copy is queued), a reference counter that the test advances or lets run, and failure injection for every
// operation. BAR1 is a register space over the VRAM bytes.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Buffer.hpp"

namespace nv30buffer {

using namespace hardware::nv_nv30;

class Bar1 final : public hardware::driver::IRegisterSpace {
 public:
  explicit Bar1(std::vector<uint8_t>& vram, uint64_t bytes) : vram_(vram), bytes_(bytes) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    uint64_t v = 0;
    for (uint8_t i = 0; i < bytes; ++i) v |= uint64_t{vram_.at(offset + i)} << (8 * i);
    return v;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    for (uint8_t i = 0; i < bytes; ++i) vram_.at(offset + i) = static_cast<uint8_t>(value >> (8 * i));
  }
  uint64_t length() const override { return bytes_; }

 private:
  std::vector<uint8_t>& vram_;
  uint64_t bytes_;
};

class Backend final : public Nv30BufferBackend {
 public:
  Backend(uint64_t vram_bytes, uint64_t aperture_bytes, uint32_t regions)
      : vram(vram_bytes, 0xa5), aperture(aperture_bytes), regions(regions) {}

  // --- the model's state -----------------------------------------------------------------------------------------------------------
  std::vector<uint8_t> vram;
  uint64_t aperture;
  std::vector<Nv30TileRequest> regions;
  std::map<uint64_t, std::vector<uint64_t>> mappings;   // aperture offset -> pages
  uint32_t emitted = 0, completed = 0;
  bool auto_complete = true;            // wait() lets the GPU reach the sequence
  uint32_t copies = 0, region_writes = 0, maps = 0, waits = 0;
  uint64_t copied_bytes = 0;
  int fail_map_after = -1, fail_copy_after = -1, fail_region_after = -1, fail_wait_after = -1, fail_fence_after = -1;
  bool pending_copy = false;            // a copy queued and not fenced yet
  bool region_while_busy = false;       // set when a region changed with a copy queued

  static bool take(int& counter) {
    if (counter < 0) return false;
    if (counter == 0) {
      counter = -1;
      return true;
    }
    --counter;
    return false;
  }

  // --- Nv30BufferBackend -----------------------------------------------------------------------------------------------------------
  Nv30Status set_tile_region(uint32_t index, const Nv30TileRequest& request) override {
    if (index >= regions.size()) return Nv30Status::BadArgument;
    if (take(fail_region_after)) return Nv30Status::Timeout;
    if (pending_copy || completed != emitted) region_while_busy = true;
    regions[index] = request;
    ++region_writes;
    return Nv30Status::Ok;
  }
  Optional<uint64_t> gart_map(ArrayView<const uint64_t> pages) override {
    if (take(fail_map_after)) return {};
    const uint64_t bytes = pages.size() * kNv30PageBytes;
    uint64_t at = 0;
    for (const auto& [start, list] : mappings) {
      if (start - at >= bytes) break;
      at = start + list.size() * kNv30PageBytes;
    }
    if (at > aperture || aperture - at < bytes) return {};
    std::vector<uint64_t> list;
    for (uint64_t p : pages) {
      if (p % kNv30PageBytes != 0 || p >= (uint64_t{1} << 32)) return {};
      list.push_back(p);
    }
    mappings[at] = list;
    ++maps;
    return at;
  }
  Nv30Status gart_unmap(uint64_t offset) override {
    return mappings.erase(offset) == 1 ? Nv30Status::Ok : Nv30Status::BadArgument;
  }
  Nv30Status copy(bool src_vram, uint64_t src, bool dst_vram, uint64_t dst, uint64_t bytes) override {
    if (take(fail_copy_after)) return Nv30Status::Timeout;
    const Optional<Nv30Copy> c = nv30_page_copy(src_vram, src, dst_vram, dst, bytes);
    if (!c.has_value()) return Nv30Status::BadArgument;
    for (uint64_t off = 0; off < bytes; ++off) {
      uint8_t* from = at(src_vram, src + off);
      uint8_t* to = at(dst_vram, dst + off);
      if (from == nullptr || to == nullptr) return Nv30Status::BadArgument;
      *to = *from;
    }
    ++copies;
    copied_bytes += bytes;
    pending_copy = true;
    return Nv30Status::Ok;
  }
  Nv30Status fence(uint32_t* sequence) override {
    if (take(fail_fence_after)) return Nv30Status::Timeout;
    *sequence = ++emitted;
    pending_copy = false;
    return Nv30Status::Ok;
  }
  bool fence_done(uint32_t sequence) override { return static_cast<int32_t>(completed - sequence) >= 0; }
  Nv30Status wait(uint32_t sequence) override {
    ++waits;
    if (take(fail_wait_after)) return Nv30Status::Timeout;
    if (!fence_done(sequence)) {
      if (!auto_complete) return Nv30Status::Timeout;
      completed = sequence;
    }
    return Nv30Status::Ok;
  }

  // The byte at a GPU address of either aperture; null outside every mapping.
  uint8_t* at(bool in_vram, uint64_t address) {
    if (in_vram) return address < vram.size() ? &vram[address] : nullptr;
    auto it = mappings.upper_bound(address);
    if (it == mappings.begin()) return nullptr;
    --it;
    const uint64_t page = (address - it->first) / kNv30PageBytes;
    if (page >= it->second.size()) return nullptr;
    return hardware::driver::dma_pointer(it->second[page]) + (address - it->first) % kNv30PageBytes;
  }
};

}  // namespace nv30buffer

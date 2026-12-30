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

// Host tests only: a GC 11 command processor that runs a kernel gfx / compute ring when its 64-bit doorbell is written (the write pointer
// in dwords). It executes type-3 packets: NOP (and the one-word padding NOP), SET_UCONFIG_REG into the register model, WRITE_DATA to a
// register (DST_SEL 0) or to memory (DST_SEL 5), INDIRECT_BUFFER (from the IB memory it was given), RELEASE_MEM (32 or 64 bits). Every
// other opcode is counted in `skipped` and passed over by its count. Memory is the write-back page and the IB page. `stalled` ignores
// the doorbell. Every ring-level packet (header and body) is recorded in `packets`, in ring order, for the tests to decode.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"
#include "Utility/ArrayView.hpp"

namespace drivertest {

class FakeAmdNavi3xCp {
 public:
  FakeAmdNavi3xCp(RegisterModel& mmio, RegisterModel& doorbells, uint32_t doorbell_slot, ArrayView<uint32_t> ring, std::vector<uint32_t>& wb,
                  uint64_t wb_gpu, std::vector<uint32_t>& ib, uint64_t ib_gpu)
      : FakeAmdNavi3xCp(mmio, doorbells, doorbell_slot, ring, ArrayView<uint32_t>(wb.data(), wb.size()), wb_gpu,
                        ArrayView<uint32_t>(ib.data(), ib.size()), ib_gpu) {}
  // Over memory the driver allocated itself (the write-back page and an IB area in its GTT memory).
  FakeAmdNavi3xCp(RegisterModel& mmio, RegisterModel& doorbells, uint32_t doorbell_slot, ArrayView<uint32_t> ring, ArrayView<uint32_t> wb,
                  uint64_t wb_gpu, ArrayView<uint32_t> ib, uint64_t ib_gpu)
      : mmio_(mmio), ring_(ring), wb_(wb), wb_gpu_(wb_gpu), ib_(ib), ib_gpu_(ib_gpu) {
    doorbells.define(uint64_t{doorbell_slot} * 4).width(8).on_write([this](uint64_t value) { run_ring(value); });
  }
  void set_rptr_slot(uint32_t slot) { rptr_slot_ = slot; }
  // The queue was programmed again from its MQD (a resume): the engine reads from ring word 0.
  void restart() { rptr_ = 0; }
  bool stalled = false;
  // Called with each ring-level packet after it ran (a KIQ model maps queues with it: MAP_QUEUES loads a fresh MQD).
  std::function<void(const std::vector<uint32_t>&)> on_packet;
  uint32_t skipped = 0, bad = 0, ibs = 0, fences = 0;
  std::vector<std::vector<uint32_t>> packets;
  // The recorded packets with type-3 opcode `opcode`.
  std::vector<std::vector<uint32_t>> packets_of(uint32_t opcode) const {
    std::vector<std::vector<uint32_t>> out;
    for (const auto& p : packets)
      if (!p.empty() && ((p[0] >> 8) & 0xFF) == opcode) out.push_back(p);
    return out;
  }

 private:
  uint32_t* memory(uint64_t address) {
    if ((address & 3) != 0) return nullptr;
    if (address >= wb_gpu_ && (address - wb_gpu_) / 4 < wb_.size()) return &wb_[(address - wb_gpu_) / 4];
    if (address >= ib_gpu_ && (address - ib_gpu_) / 4 < ib_.size()) return &ib_[(address - ib_gpu_) / 4];
    return nullptr;
  }
  void store(uint64_t address, uint32_t value) {
    uint32_t* at = memory(address);
    if (at == nullptr) {
      ++bad;
      return;
    }
    // The driver reads fence and pointer slots with atomic loads from other threads, as it reads the CP's DMA writes: store them
    // atomically, so the model is race-free under ThreadSanitizer.
    __atomic_store_n(at, value, __ATOMIC_RELEASE);
  }
  void run_ring(uint64_t wptr) {
    if (stalled) return;
    while (rptr_ < wptr) {
      const Stream at{ring_, rptr_, true};
      const uint64_t used = execute(at, wptr - rptr_);
      std::vector<uint32_t> words;
      for (uint64_t i = 0; i < used && i < 64; ++i) words.push_back(at(i));
      packets.push_back(words);
      rptr_ += used;
      if (on_packet) on_packet(packets.back());
    }
    if (wb_.size() >= 2 && rptr_slot_ < wb_.size() - 1) {
      __atomic_store_n(&wb_[rptr_slot_], static_cast<uint32_t>(rptr_), __ATOMIC_RELEASE);
      __atomic_store_n(&wb_[rptr_slot_ + 1], static_cast<uint32_t>(rptr_ >> 32), __ATOMIC_RELEASE);
    }
  }
  // Words from `start` of a ring (wrapping) or of the IB memory.
  struct Stream {
    ArrayView<uint32_t> view;
    uint64_t start;
    bool wrap;
    uint32_t operator()(uint64_t i) const {
      const uint64_t at = start + i;
      if (wrap) return view[at & (view.size() - 1)];
      return at < view.size() ? view[at] : 0;
    }
  };
  // Executes the packet at word 0 of `at`; returns its size in words.
  uint64_t execute(const Stream& at, uint64_t limit) {
    const uint32_t header = at(0);
    if ((header >> 30) != 3) {
      ++bad;
      return limit;
    }
    const uint32_t count = (header >> 16) & 0x3FFF;
    const uint32_t opcode = (header >> 8) & 0xFF;
    if (opcode == 0x10 && count == 0x3FFF) return 1;   // padding NOP
    const uint64_t words = uint64_t{count} + 2;
    switch (opcode) {
      case 0x79:   // SET_UCONFIG_REG
        for (uint32_t i = 0; i + 1 < count + 1; ++i) mmio_.write32((uint64_t{0xC000} + at(1) + i) * 4, at(2 + i));
        break;
      case 0x37: {   // WRITE_DATA
        const uint32_t dst = (at(1) >> 8) & 0xF;
        if (dst == 0) {
          for (uint32_t i = 0; i + 3 < count + 1; ++i) mmio_.write32((uint64_t{at(2)} + i) * 4, at(4 + i));
        } else if (dst == 5) {
          const uint64_t address = at(2) | uint64_t{at(3)} << 32;
          for (uint32_t i = 0; i + 3 < count + 1; ++i) store(address + 4ull * i, at(4 + i));
        } else {
          ++skipped;
        }
        break;
      }
      case 0x3F: {   // INDIRECT_BUFFER
        ++ibs;
        const uint64_t address = at(1) | uint64_t{at(2)} << 32;
        const uint32_t size = at(3) & 0xFFFFF;
        if (address < ib_gpu_ || (address - ib_gpu_) / 4 + size > ib_.size()) {
          ++bad;
          break;
        }
        const uint64_t base = (address - ib_gpu_) / 4;
        uint64_t done = 0;
        while (done < size) done += execute(Stream{ib_, base + done, false}, size - done);
        break;
      }
      case 0x49: {   // RELEASE_MEM
        ++fences;
        const uint32_t data_sel = at(2) >> 29;
        const uint64_t address = at(3) | uint64_t{at(4)} << 32;
        store(address, at(5));
        if (data_sel == 2) store(address + 4, at(6));
        break;
      }
      default:
        ++skipped;
        break;
    }
    return words;
  }

  RegisterModel& mmio_;
  ArrayView<uint32_t> ring_;
  ArrayView<uint32_t> wb_;
  uint64_t wb_gpu_;
  ArrayView<uint32_t> ib_;
  uint64_t ib_gpu_;
  uint64_t rptr_ = 0;
  uint32_t rptr_slot_ = 0xFFFFFFFFu;
};

}  // namespace drivertest

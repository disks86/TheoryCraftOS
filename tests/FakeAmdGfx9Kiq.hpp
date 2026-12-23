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

// Host tests only: a model of the GFX9 kernel interface queue (docs/Hardware/AMD/Vega.md 10.1, 10.6, 10.7), written from the document
// and AmdgpuCore.Packets.md (opcodes and field positions), not from the driver code. It executes the PM4 packets the KIQ ring carries
// when its 64-bit doorbell is written with the new write pointer (in dwords):
//   - NOP (opcode 0x10): skipped; the one-word padding NOP (count 0x3FFF) takes one word;
//   - WRITE_DATA (0x37): DST_SEL [11:8] 0 writes the register (dword index in the next word) into the register BAR model, 5 writes the
//     data words to memory at the 64-bit address;
//   - COPY_DATA (0x40): SRC_SEL [3:0] 0 (register) to DST_SEL 5 (memory); 32 bits;
//   - SET_RESOURCES (0xA0), MAP_QUEUES (0xA2), UNMAP_QUEUES (0xA3): recorded whole (header included) in packets(); MAP_QUEUES and
//     UNMAP_QUEUES are also passed to an optional hook (a test makes an HQD active or inactive there).
// After a batch it writes the read pointer (dwords) to the ring's read-pointer slot.
//
// Assumptions of this model: memory is only the write-back page set (one GPU range mapped onto a host array); any other address is a
// violation (counted, not written). Packets are executed in the doorbell write that publishes them, in the writer's thread (the model
// takes its own lock to read the ring and releases it before it writes the register BAR or calls a hook). set_hung(true) makes it ignore
// doorbells, like a KIQ whose firmware stopped.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace amdgfx9test {

class FakeAmdGfx9Kiq {
 public:
  static constexpr uint8_t kNop = 0x10, kWriteData = 0x37, kCopyData = 0x40, kSetResources = 0xA0, kMapQueues = 0xA2, kUnmapQueues = 0xA3;

  // `bar` is the register BAR model; `doorbell_dword` the KIQ doorbell (dword index): the model watches byte offset doorbell_dword * 4.
  FakeAmdGfx9Kiq(drivertest::RegisterModel& bar, uint32_t doorbell_dword) : doorbells("doorbells", 0x4000), bar_(bar) {
    doorbells.define(uint64_t{doorbell_dword} * 4).width(8).on_write([this](uint64_t value) { run(value); });
  }

  // The ring (host words of a power-of-two ring) and the write-back memory with its GPU address; `rptr_slot` the read-pointer slot.
  void attach(uint32_t* ring, uint32_t ring_words, uint32_t* writeback, uint32_t writeback_words, uint64_t writeback_gpu, uint32_t rptr_slot) {
    std::lock_guard<std::mutex> guard(mutex_);
    ring_ = ring;
    ring_mask_ = ring_words - 1;
    wb_ = writeback;
    wb_words_ = writeback_words;
    wb_gpu_ = writeback_gpu;
    rptr_slot_ = rptr_slot;
  }
  void set_hung(bool hung) {
    std::lock_guard<std::mutex> guard(mutex_);
    hung_ = hung;
  }
  // Called for every MAP_QUEUES / UNMAP_QUEUES packet, without the model's lock.
  std::function<void(const std::vector<uint32_t>&)> queue_hook;

  std::vector<std::vector<uint32_t>> packets() {
    std::lock_guard<std::mutex> guard(mutex_);
    return packets_;
  }
  uint32_t violations() {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

  drivertest::RegisterModel doorbells;

 private:
  struct Effect {
    enum Kind { kRegister, kQueue } kind;
    uint64_t offset = 0;
    uint32_t value = 0;
    std::vector<uint32_t> packet;
  };

  bool memory_write(uint64_t address, uint32_t value) {
    if (address < wb_gpu_ || (address & 3) != 0 || (address - wb_gpu_) / 4 >= wb_words_) {
      ++violations_;
      return false;
    }
    __atomic_store_n(&wb_[(address - wb_gpu_) / 4], value, __ATOMIC_RELEASE);
    return true;
  }

  void run(uint64_t wptr) {
    std::vector<Effect> effects;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (hung_ || ring_ == nullptr) return;
      while (rptr_ != wptr) {
        const uint32_t header = ring_[rptr_ & ring_mask_];
        if ((header >> 30) != 3) {   // only type-3 packets are expected on the KIQ
          ++violations_;
          rptr_ = wptr;
          break;
        }
        const uint32_t count = (header >> 16) & 0x3FFF;
        const uint8_t opcode = static_cast<uint8_t>((header >> 8) & 0xFF);
        const uint32_t words = (opcode == kNop && count == 0x3FFF) ? 1 : count + 2;
        std::vector<uint32_t> packet;
        for (uint32_t i = 0; i < words; ++i) packet.push_back(ring_[(rptr_ + i) & ring_mask_]);
        rptr_ += words;
        execute(opcode, packet, &effects);
      }
      wb_[rptr_slot_] = static_cast<uint32_t>(rptr_);
    }
    for (const Effect& effect : effects) {
      if (effect.kind == Effect::kRegister) {
        bar_.write(effect.offset, 4, effect.value);
      } else if (queue_hook) {
        queue_hook(effect.packet);
      }
    }
  }

  void execute(uint8_t opcode, const std::vector<uint32_t>& p, std::vector<Effect>* effects) {
    switch (opcode) {
      case kNop: return;
      case kWriteData: {
        if (p.size() < 5) break;
        const uint32_t dst = (p[1] >> 8) & 0xF;
        if (dst == 0) {
          effects->push_back({Effect::kRegister, 4ull * (p[2] & 0x3FFFF), p[4], {}});
          return;
        }
        if (dst == 5) {
          const uint64_t address = (uint64_t{p[3]} << 32) | (p[2] & ~3u);
          for (size_t i = 4; i < p.size(); ++i) memory_write(address + 4 * (i - 4), p[i]);
          return;
        }
        break;
      }
      case kCopyData: {
        if (p.size() != 6 || (p[1] & 0xF) != 0 || ((p[1] >> 8) & 0xF) != 5) break;
        // A register read happens in the writer's thread here; RegisterModel locks itself.
        const uint32_t value = static_cast<uint32_t>(bar_.peek(4ull * (p[2] & 0x3FFFF)));
        memory_write((uint64_t{p[5]} << 32) | (p[4] & ~3u), value);
        return;
      }
      case kSetResources:
        packets_.push_back(p);
        return;
      case kMapQueues:
      case kUnmapQueues:
        packets_.push_back(p);
        effects->push_back({Effect::kQueue, 0, 0, p});
        return;
      default: break;
    }
    ++violations_;
  }

  std::mutex mutex_;
  drivertest::RegisterModel& bar_;
  uint32_t* ring_ = nullptr;
  uint32_t ring_mask_ = 0;
  uint32_t* wb_ = nullptr;
  uint32_t wb_words_ = 0;
  uint64_t wb_gpu_ = 0;
  uint32_t rptr_slot_ = 0;
  uint64_t rptr_ = 0;
  bool hung_ = false;
  uint32_t violations_ = 0;
  std::vector<std::vector<uint32_t>> packets_;
};

}  // namespace amdgfx9test

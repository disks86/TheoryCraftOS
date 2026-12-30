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

// Host tests only: a model of the GFX9 command engines behind the doorbell BAR (docs/Hardware/AMD/Vega.md 4.3, 10.1, 10.6, 13.1),
// written from the document and AmdgpuCore.Packets.md (opcodes and field positions):
//   - every 64-bit doorbell of the first two doorbell pages is watched; a write names the ring whose doorbell it is (the test's resolver
//     returns the ring's words, its type and where its read pointer goes) and carries the new write pointer: dwords for the CP rings,
//     bytes for SDMA (10.1);
//   - CP rings (graphics, compute, KIQ) run type-3 packets: NOP (0x10; the one-word padding NOP with count 0x3FFF), WRITE_DATA (0x37:
//     DST_SEL 0 register, 5 memory), COPY_DATA (0x40: register to memory), SET_UCONFIG_REG (0x79: register 0xC000 + offset),
//     SET_RESOURCES / MAP_QUEUES / UNMAP_QUEUES (0xA0 / 0xA2 / 0xA3, recorded), and the preamble packets of 7.9 (PREAMBLE_CNTL 0x4A,
//     CONTEXT_CONTROL 0x28, SET_CONTEXT_REG 0x69, CLEAR_STATE 0x12, SET_BASE 0x11), which are counted; WAIT_REG_MEM (0x3C) on a
//     register, with OPERATION 1 (write REG0, then wait on REG1) or 0 (wait only): the wait is checked once the writes before it have
//     landed, and an unmet wait stalls the ring (nothing after it runs: a fence behind it never lands); INVALIDATE_TLBS (0x98) and
//     DMA_DATA (0x50), which are recorded;
//   - SDMA rings run NOP (op 0, count in bits 29:16) and WRITE linear (op 2, sub-op 0: address, count - 1, data);
//   - a graphics ring runs only while CP_ME_CNTL is 0 (the pipe started, 7.6), a compute ring or the KIQ only while CP_MEC_CNTL is 0, and
//     a compute ring only once a MAP_QUEUES named its doorbell (10.6) and no UNMAP_QUEUES took it away again;
//   - a doorbell made "dead" by the test is ignored (an engine whose firmware stopped).
// Memory writes go through the test's translator (GPU address to host words); an address it does not know is a violation.
//
// Assumptions of this model: packets are executed in the doorbell write that publishes them, in the writer's thread; the model takes its
// own lock to read the ring and releases it before it writes the register BAR or the write-back memory.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"

namespace amdgfx9test {

class FakeAmdGfx9Engines {
 public:
  static constexpr uint64_t kDoorbellBytes = 0x2000;   // both doorbell pages (10.12: SDMA 4.0.x page queues in the second)
  enum class Kind { kGfx, kCompute, kKiq, kSdma };
  struct RingView {
    uint32_t* words = nullptr;
    uint32_t size_words = 0;          // a power of two
    Kind kind = Kind::kGfx;
    std::function<void(uint64_t)> write_rptr;   // the engine's read-pointer write-back (dwords, or bytes for SDMA)
  };
  using Resolver = std::function<bool(uint32_t doorbell_dword, RingView* out)>;
  using Translator = std::function<uint32_t*(uint64_t gpu_address)>;

  FakeAmdGfx9Engines(drivertest::RegisterModel& bar, uint64_t cp_me_cntl_byte, uint64_t cp_mec_cntl_byte)
      : doorbells("doorbells", kDoorbellBytes), bar_(bar), me_cntl_(cp_me_cntl_byte), mec_cntl_(cp_mec_cntl_byte) {
    for (uint64_t at = 0; at < kDoorbellBytes; at += 8) {
      doorbells.define(at).width(8).on_write([this, at](uint64_t value) { run(static_cast<uint32_t>(at / 4), value); });
    }
  }

  Resolver resolve;
  Translator translate;

  void set_dead(uint32_t doorbell_dword, bool dead) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (dead) dead_.insert(doorbell_dword); else dead_.erase(doorbell_dword);
  }
  // Forget the per-ring read pointers and mappings (the engines were reset or powered off: a fini, a suspend).
  void reset_engines() {
    std::lock_guard<std::mutex> guard(mutex_);
    rptr_.clear();
    mapped_.clear();
  }
  std::vector<std::vector<uint32_t>> queue_packets() {
    std::lock_guard<std::mutex> guard(mutex_);
    return queue_packets_;
  }
  uint32_t opcode_count(uint8_t opcode) {
    std::lock_guard<std::mutex> guard(mutex_);
    return opcodes_[opcode];
  }
  std::vector<std::vector<uint32_t>> wait_packets() {
    std::lock_guard<std::mutex> guard(mutex_);
    return wait_packets_;
  }
  std::vector<std::vector<uint32_t>> tlb_packets() {
    std::lock_guard<std::mutex> guard(mutex_);
    return tlb_packets_;
  }
  std::vector<std::vector<uint32_t>> dma_packets() {
    std::lock_guard<std::mutex> guard(mutex_);
    return dma_packets_;
  }
  uint32_t stalls() {
    std::lock_guard<std::mutex> guard(mutex_);
    return stalls_;
  }
  uint32_t violations() {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  uint32_t ignored() {
    std::lock_guard<std::mutex> guard(mutex_);
    return ignored_;
  }
  bool mapped(uint32_t doorbell_dword) {
    std::lock_guard<std::mutex> guard(mutex_);
    return mapped_.count(doorbell_dword) != 0;
  }

  drivertest::RegisterModel doorbells;

 private:
  struct Effect {
    bool memory = false;
    uint64_t address = 0;   // register byte offset, or GPU address
    uint32_t value = 0;
    bool wait = false;      // a register wait: (register & mask) == value, else the ring stalls here
    uint32_t mask = 0;
  };

  void run(uint32_t doorbell, uint64_t wptr) {
    RingView ring;
    if (!resolve || !resolve(doorbell, &ring) || ring.words == nullptr || ring.size_words == 0) {
      std::lock_guard<std::mutex> guard(mutex_);
      ++violations_;   // a doorbell no ring owns
      return;
    }
    const bool sdma = ring.kind == Kind::kSdma;
    const uint64_t target = sdma ? wptr / 4 : wptr;
    // The engine's run state comes from the register BAR (read outside the model's lock).
    const bool gfx_running = bar_.peek(me_cntl_) == 0;
    const bool mec_running = bar_.peek(mec_cntl_) == 0;
    std::vector<Effect> effects;
    uint64_t done = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      const bool runs = !dead_.count(doorbell) && (sdma || (ring.kind == Kind::kGfx ? gfx_running : mec_running)) &&
                        (ring.kind != Kind::kCompute || mapped_.count(doorbell));
      if (!runs) {
        ++ignored_;
        return;
      }
      uint64_t& rptr = rptr_[doorbell];
      const uint32_t mask = ring.size_words - 1;
      while (rptr < target) {
        const uint32_t words = sdma ? sdma_packet(ring.words, mask, rptr, &effects) : pm4_packet(ring.words, mask, rptr, &effects);
        if (words == 0) {
          ++violations_;
          rptr = target;
          break;
        }
        rptr += words;
      }
      done = rptr;
    }
    for (const Effect& e : effects) {
      if (e.wait) {
        if ((static_cast<uint32_t>(bar_.read(e.address, 4)) & e.mask) != (e.value & e.mask)) {   // the CP reads the register
          std::lock_guard<std::mutex> guard(mutex_);
          ++stalls_;
          break;   // the CP keeps polling; nothing after the wait runs
        }
        continue;
      }
      if (!e.memory) {
        bar_.write(e.address, 4, e.value);
        continue;
      }
      uint32_t* host = translate ? translate(e.address) : nullptr;
      if (host == nullptr || (e.address & 3) != 0) {
        std::lock_guard<std::mutex> guard(mutex_);
        ++violations_;
        continue;
      }
      __atomic_store_n(host, e.value, __ATOMIC_RELEASE);
    }
    if (ring.write_rptr) ring.write_rptr(sdma ? done * 4 : done);
  }

  // One type-3 packet at `at`: its length in words (0: not a packet this model knows).
  uint32_t pm4_packet(const uint32_t* r, uint32_t mask, uint64_t at, std::vector<Effect>* effects) {
    const uint32_t header = r[at & mask];
    if ((header >> 30) != 3) return 0;
    const uint32_t count = (header >> 16) & 0x3FFF;
    const uint8_t opcode = static_cast<uint8_t>((header >> 8) & 0xFF);
    if (opcode == 0x10 && count == 0x3FFF) return 1;
    const uint32_t words = count + 2;
    std::vector<uint32_t> p;
    for (uint32_t i = 0; i < words; ++i) p.push_back(r[(at + i) & mask]);
    ++opcodes_[opcode];
    switch (opcode) {
      case 0x10:   // NOP
      case 0x4A:   // PREAMBLE_CNTL
      case 0x28:   // CONTEXT_CONTROL
      case 0x69:   // SET_CONTEXT_REG
      case 0x12:   // CLEAR_STATE
      case 0x11:   // SET_BASE
        return words;
      case 0x37: {   // WRITE_DATA
        if (p.size() < 5) return 0;
        const uint32_t dst = (p[1] >> 8) & 0xF;
        if (dst == 0) {
          for (size_t i = 4; i < p.size(); ++i) effects->push_back({false, 4ull * ((p[2] & 0x3FFFF) + (i - 4)), p[i]});
          return words;
        }
        if (dst == 5) {
          const uint64_t address = (uint64_t{p[3]} << 32) | (p[2] & ~3u);
          for (size_t i = 4; i < p.size(); ++i) effects->push_back({true, address + 4 * (i - 4), p[i]});
          return words;
        }
        return 0;
      }
      case 0x40: {   // COPY_DATA, register to memory, 32 bits
        if (p.size() != 6 || (p[1] & 0xF) != 0 || ((p[1] >> 8) & 0xF) != 5) return 0;
        const uint32_t value = static_cast<uint32_t>(bar_.peek(4ull * (p[2] & 0x3FFFF)));
        effects->push_back({true, (uint64_t{p[5]} << 32) | (p[4] & ~3u), value});
        return words;
      }
      case 0x79: {   // SET_UCONFIG_REG
        if (p.size() < 3) return 0;
        const uint32_t offset = p[1] & 0xFFFF;
        for (size_t i = 2; i < p.size(); ++i) effects->push_back({false, 4ull * (0xC000u + offset + (i - 2)), p[i]});
        return words;
      }
      case 0x3C: {   // WAIT_REG_MEM on registers
        if (p.size() != 7 || ((p[1] >> 4) & 3) != 0) return 0;
        const uint32_t operation = (p[1] >> 6) & 3;
        if (operation == 1) {
          effects->push_back({false, 4ull * (p[2] & 0x3FFFF), p[4]});
          effects->push_back({false, 4ull * (p[3] & 0x3FFFF), p[4], true, p[5]});
        } else if (operation == 0) {
          effects->push_back({false, 4ull * (p[2] & 0x3FFFF), p[4], true, p[5]});
        } else {
          return 0;
        }
        wait_packets_.push_back(p);
        return words;
      }
      case 0x98:   // INVALIDATE_TLBS
        if (p.size() != 2) return 0;
        tlb_packets_.push_back(p);
        return words;
      case 0x50:   // DMA_DATA
        if (p.size() != 7) return 0;
        dma_packets_.push_back(p);
        return words;
      case 0xA0:   // SET_RESOURCES
        queue_packets_.push_back(p);
        return words;
      case 0xA2:   // MAP_QUEUES: DOORBELL_OFFSET [27:2] of the third word
        if (p.size() < 3) return 0;
        queue_packets_.push_back(p);
        mapped_.insert((p[2] >> 2) & 0x3FFFFFF);
        return words;
      case 0xA3:   // UNMAP_QUEUES: DOORBELL_OFFSET0 [27:2] of the third word
        if (p.size() < 3) return 0;
        queue_packets_.push_back(p);
        mapped_.erase((p[2] >> 2) & 0x3FFFFFF);
        return words;
      default:
        return 0;
    }
  }

  uint32_t sdma_packet(const uint32_t* r, uint32_t mask, uint64_t at, std::vector<Effect>* effects) {
    const uint32_t header = r[at & mask];
    const uint8_t op = static_cast<uint8_t>(header & 0xFF);
    const uint8_t sub = static_cast<uint8_t>((header >> 8) & 0xFF);
    if (op == 0) return 1 + ((header >> 16) & 0x3FFF);   // NOP: the count is the words that follow
    if (op == 2 && sub == 0) {                            // WRITE linear
      const uint64_t address = (uint64_t{r[(at + 2) & mask]} << 32) | r[(at + 1) & mask];
      const uint32_t n = (r[(at + 3) & mask] & 0xFFFFF) + 1;
      for (uint32_t i = 0; i < n; ++i) effects->push_back({true, address + 4ull * i, r[(at + 4 + i) & mask]});
      ++sdma_writes_;
      return 4 + n;
    }
    return 0;
  }

  std::mutex mutex_;
  drivertest::RegisterModel& bar_;
  uint64_t me_cntl_, mec_cntl_;
  std::map<uint32_t, uint64_t> rptr_;
  std::set<uint32_t> mapped_, dead_;
  std::map<uint8_t, uint32_t> opcodes_;
  std::vector<std::vector<uint32_t>> queue_packets_, wait_packets_, tlb_packets_, dma_packets_;
  uint32_t violations_ = 0, ignored_ = 0, sdma_writes_ = 0, stalls_ = 0;
};

}  // namespace amdgfx9test

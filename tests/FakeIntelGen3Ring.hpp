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

// A model of the Gen2/Gen3 render command streamer for the Gen3 unit's tests, written from docs/Hardware/Intel/Gen3.md 5.3, 5.4, 10.1
// to 10.3: RING_HEAD/TAIL/START/CTL, the masked MI_MODE with its idle bit, and, when the ring is valid and the driver writes TAIL, the
// execution of the ring from HEAD to TAIL: MI_NOOP, MI_FLUSH, MI_STORE_DWORD_INDEX into the status page, MI_BATCH_BUFFER_START (recorded,
// not followed), the two blits of the i830 workaround (recorded), MI_USER_INTERRUPT (IIR bit 1, if IMR lets it through). An unknown
// command is recorded as an instruction error (EIR bit 0) and stops the streamer.
//
// Two ways to find the ring and the status page: the CPU views the test sets (`ring`, `status`), or, when `gtt` is set, the registers
// themselves, as the hardware does (5.3, 9.2, 10.2): the ring at the GGTT address in RING_START with the size in RING_CTL bits 20:12,
// the status page at HWS_PGA (a physical address on Gen2/915/945, a GGTT address on G33/Pineview), every GGTT address translated through
// the GTT entries (9.2 entry format). An access through an invalid entry stops the streamer with a page table error (EIR bit 4).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelGen3Ring {
 public:
  struct Batch {
    uint32_t address;   // dword 1 as written (bit 0: non-secure)
    uint32_t header;
  };
  struct Blit {
    uint32_t header;
    std::vector<uint32_t> dwords;
  };

  RegisterModel& mmio;
  uint32_t* ring = nullptr;        // the CPU view of the ring the driver uses
  uint32_t ring_bytes = 0;
  uint8_t* status = nullptr;       // the status page
  bool execute = true;             // false: a hung streamer that never moves HEAD
  bool gen3 = true;
  std::vector<Batch> batches;
  std::vector<Blit> blits;
  std::vector<uint32_t> flushes;
  uint32_t stores_to_scratch = 0, stores_to_seqno = 0, user_interrupts = 0;
  // Translation through the GTT (see the top of the file).
  RegisterModel* gtt = nullptr;
  uint64_t gtt_offset = 0;       // Gen2: 0x10000 inside MMADR
  bool g33 = false;              // 36-bit entries, GGTT status page
  uint32_t page_faults = 0;
  // Called for each MI_BATCH_BUFFER_START with the batch's GGTT address (FakeIntelGen3Render follows the batch there); the batch is only
  // recorded without one.
  std::function<void(uint64_t)> on_batch;

  explicit FakeIntelGen3Ring(RegisterModel& m) : mmio(m) {
    namespace reg = hardware::intel_gen3::reg;
    mmio.define(reg::kRingCtl).on_write([this](uint64_t) {});
    mmio.define(reg::kMiMode).on_write([this](uint64_t v) {
      // Masked: bits 31:16 select which of 15:0 change. Bit 9 (idle) is read-only: set while the ring is stopped or empty.
      const uint32_t mask = static_cast<uint32_t>(v >> 16), value = static_cast<uint32_t>(v) & 0xFFFFu;
      mode_ = (mode_ & ~mask) | (value & mask);
      publish_mode();
    });
    mmio.define(reg::kRingTail).on_write([this](uint64_t v) {
      if (!execute || (this->mmio.peek(reg::kRingCtl) & 1u) == 0 || (!ring && !gtt)) return;
      run(static_cast<uint32_t>(v) & reg::kTailAddr);
    });
    publish_mode();
  }

  uint32_t mode() const { return mode_; }
  // The CPU pointer of a GGTT address, null through an invalid entry or without a GTT.
  uint8_t* translate(uint64_t ggtt) { return gtt ? ggtt_pointer(ggtt) : nullptr; }

 private:
  void publish_mode() {
    namespace reg = hardware::intel_gen3::reg;
    uint32_t v = mode_ & ~reg::kMiModeIdle;
    const uint32_t head = static_cast<uint32_t>(mmio.peek(reg::kRingHead)) & reg::kHeadAddr;
    const uint32_t tail = static_cast<uint32_t>(mmio.peek(reg::kRingTail)) & reg::kTailAddr;
    if ((mode_ & reg::kMiModeStop) || head == tail) v |= reg::kMiModeIdle;
    mmio.poke(reg::kMiMode, v);
  }
  // The CPU pointer of a GGTT address (9.2 entry format), null through an invalid entry.
  uint8_t* ggtt_pointer(uint64_t ggtt) {
    const uint32_t entry = static_cast<uint32_t>(gtt->peek(gtt_offset + (ggtt >> 12) * 4));
    if ((entry & 1u) == 0) return nullptr;
    uint64_t address = entry & 0xFFFFF000u;
    if (g33) address |= uint64_t{entry & 0xF0u} << 28;
    return hardware::driver::dma_pointer(address) + (ggtt & 0xFFFu);
  }
  bool fault_ = false;
  uint32_t next(uint32_t& head) {
    uint32_t d = 0;
    if (gtt) {
      const uint8_t* p = ggtt_pointer(ring_start_ + head);
      if (!p) {
        fault_ = true;
      } else {
        memcpy(&d, p, 4);
      }
    } else {
      d = ring[head / 4];
    }
    head = (head + 4) % ring_bytes;
    return d;
  }
  void store_status(uint32_t offset, uint32_t value) {
    if (status && offset + 4 <= 4096) memcpy(status + offset, &value, 4);
  }
  uint64_t ring_start_ = 0;
  void locate() {
    namespace reg = hardware::intel_gen3::reg;
    ring_start_ = mmio.peek(reg::kRingStart) & 0xFFFFF000u;
    ring_bytes = static_cast<uint32_t>(mmio.peek(reg::kRingCtl) & 0x1FF000u) + 4096;
    const uint64_t hws = mmio.peek(reg::kHwsPga) & 0xFFFFF000u;
    status = g33 ? ggtt_pointer(hws) : hardware::driver::dma_pointer(hws);
  }
  void run(uint32_t tail) {
    namespace reg = hardware::intel_gen3::reg;
    namespace mi = hardware::intel_gen3::mi;
    if (gtt) locate();
    fault_ = false;
    uint32_t head = static_cast<uint32_t>(mmio.peek(reg::kRingHead)) & reg::kHeadAddr;
    while (head != tail) {
      const uint32_t h = next(head);
      if (fault_) {
        ++page_faults;
        mmio.poke_bits(reg::kEir, reg::kErrPageTable);
        break;
      }
      if (h == mi::kMiNoop) continue;
      if ((h & 0xFF800000u) == mi::kMiFlush && (h & ~0x3Fu) == mi::kMiFlush) {
        flushes.push_back(h);
        continue;
      }
      if (h == mi::kMiStoreDwordIndex) {
        const uint32_t offset = next(head), value = next(head);
        store_status(offset, value);
        stores_to_scratch += offset == 0x200;
        stores_to_seqno += offset == 0x100;
        continue;
      }
      if ((h & ~0xC0u) == mi::kMiBatchBufferStart) {
        batches.push_back({next(head), h});
        if (on_batch) on_batch(batches.back().address & ~3u);
        continue;
      }
      if (h == mi::kMiUserInterrupt) {
        ++user_interrupts;
        if ((mmio.peek(reg::kImr) & reg::kIrqUser) == 0) mmio.poke_bits(reg::kIir, reg::kIrqUser);
        continue;
      }
      if ((h >> 29) == 2) {   // 2D client: length in bits 7:0
        Blit b{h, {}};
        for (uint32_t i = 0; i < (h & 0xFFu) + 1; ++i) b.dwords.push_back(next(head));
        blits.push_back(b);
        continue;
      }
      mmio.poke_bits(reg::kEir, reg::kErrInstruction);
      mmio.poke(reg::kIpehr, h);
      break;
    }
    mmio.poke(reg::kRingHead, head);
    publish_mode();
  }

  uint32_t mode_ = 0;
};

}  // namespace drivertest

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

// A model of the Navi 1x command processor consuming one PM4 ring, written from docs/Hardware/AMD/Navi1x.md 10.1, 10.4 and 10.5 and the
// opcode table of Navi1x.Structures.md (not from the unit's code). It runs when the ring's doorbell (or write-pointer register) is written:
// from its own read pointer to the new write pointer it decodes type-3 packets and carries out the ones the kernel side uses, writes its read
// pointer to the ring's read-pointer slot, and records every packet so that a test can compare the words with the document.
//
// Assumptions of this model:
// - WRITE_DATA: DST_SEL 0 writes registers (dword index; WR_ONE_ADDR keeps the address for every data word), DST_SEL 5 writes memory.
// - COPY_DATA: SRC_SEL 0 (register) to DST_SEL 5 (memory), one dword.
// - WAIT_REG_MEM: OPERATION 1 writes the reference to address 0 (a register) before waiting on address 1; a register wait (MEM_SPACE 0)
//   that is not satisfied when the packet is reached stalls the ring for good (the model has no time of its own), which a test uses to make
//   a fence time out. The comparison is (value & mask) == (reference & mask): with OPERATION 1 the reference is also the written value
//   (a TLB request whose acknowledge is one bit of it).
// - SET_UCONFIG_REG writes the registers from dword index 0xC000 + offset.
// - QUERY_STATUS writes its 64-bit value to its address; UNMAP_QUEUES with ACTION 3 (preempt without unmapping) writes its sequence (payload
//   dword 5) to its fence address (payload dwords 3 and 4) once the queue is preempted, unless `preempt_hangs`; the other KIQ packets
//   (SET_RESOURCES, MAP_QUEUES, other UNMAP_QUEUES actions, INVALIDATE_TLBS) are only recorded.
// - The one-dword NOP 0xFFFF1000 and longer NOPs are skipped.
// - RELEASE_MEM with DST_SEL 0 writes its value to memory: DATA_SEL 1 the low dword, 2 both dwords (10.4).
// - With `run_ibs`, INDIRECT_BUFFER (0x3F) and INDIRECT_BUFFER_CNST (0x33) run the buffer's packets from memory (size from control
//   [19:0]), recorded in `ib_packets`; a buffer that leaves memory counts in `bad_memory`. Without it they are only recorded.
// - With `memory_waits`, a WAIT_REG_MEM on memory compares like a register wait and stalls the ring when it fails.
// - `hang` makes the CP consume nothing (a dead engine): the fence is never written.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace navi1xtest {

class FakeAmdNavi1xCp {
 public:
  struct Packet {
    uint8_t opcode;
    std::vector<uint32_t> words;   // header included
  };
  using Memory = std::function<uint32_t*(uint64_t gpu_address)>;

  static constexpr uint8_t kNop = 0x10, kWriteData = 0x37, kWaitRegMem = 0x3C, kCopyData = 0x40, kSetUconfigReg = 0x79;
  static constexpr uint8_t kIndirectBufferCnst = 0x33, kIndirectBuffer = 0x3F, kReleaseMem = 0x49;
  static constexpr uint8_t kInvalidateTlbs = 0x98, kSetResources = 0xA0, kMapQueues = 0xA2, kUnmapQueues = 0xA3, kQueryStatus = 0xA4;

  FakeAmdNavi1xCp(uint32_t* ring, uint32_t ring_words, drivertest::RegisterModel& bar, Memory memory)
      : ring_(ring), mask_(ring_words - 1), bar_(bar), memory_(std::move(memory)) {}

  // The ring's read-pointer slot (the CP writes its read pointer there, in dwords).
  void set_read_pointer_slot(uint32_t* slot) { rptr_slot_ = slot; }

  // The doorbell: the new write pointer in dwords.
  void doorbell(uint64_t wptr) {
    if (hang) return;
    while (!stalled && (rptr_ & mask_) != (wptr & mask_)) {
      const uint32_t header = word(0);
      const uint32_t type = header >> 30;
      if (type == 2) {
        advance(1);
        continue;
      }
      if (type != 3) {
        ++bad_packets;
        stalled = true;
        break;
      }
      const uint32_t count = (header >> 16) & 0x3FFF;
      const uint8_t opcode = static_cast<uint8_t>(header >> 8);
      if (opcode == kNop) {
        advance(count == 0x3FFF ? 1 : count + 2);
        continue;
      }
      Packet p{opcode, {}};
      for (uint32_t i = 0; i < count + 2; ++i) p.words.push_back(word(i));
      if (!execute(p)) {
        stalled = true;
        break;
      }
      packets.push_back(p);
      advance(count + 2);
    }
    if (rptr_slot_ != nullptr) *rptr_slot_ = static_cast<uint32_t>(rptr_ & mask_);
  }

  std::vector<Packet> of(uint8_t opcode) const {
    std::vector<Packet> out;
    for (const Packet& p : packets)
      if (p.opcode == opcode) out.push_back(p);
    return out;
  }

  std::vector<Packet> packets;
  std::vector<Packet> ib_packets;
  bool run_ibs = false;
  bool memory_waits = false;
  bool hang = false;
  bool preempt_hangs = false;
  bool stalled = false;
  uint32_t bad_packets = 0;
  uint32_t bad_memory = 0;

 private:
  uint32_t word(uint32_t i) const { return ring_[(rptr_ + i) & mask_]; }
  void advance(uint32_t n) { rptr_ += n; }
  void store(uint64_t address, uint32_t value) {
    uint32_t* at = memory_(address);
    if (at == nullptr) {
      ++bad_memory;
      return;
    }
    // The driver polls these slots from other threads (fences, write-back reads): store as the device's DMA would, atomically.
    __atomic_store_n(at, value, __ATOMIC_RELEASE);
  }

  bool load(uint64_t address, uint32_t* value) {
    uint32_t* at = memory_(address);
    if (at == nullptr) {
      ++bad_memory;
      return false;
    }
    *value = __atomic_load_n(at, __ATOMIC_ACQUIRE);
    return true;
  }

  // The packets of an indirect buffer (no nesting: the kernel side chains none).
  void run_ib(uint64_t address, uint32_t size) {
    uint32_t i = 0;
    while (i < size) {
      uint32_t head = 0;
      if (!load(address + 4ull * i, &head)) return;
      if ((head >> 30) == 2) {
        ++i;
        continue;
      }
      if ((head >> 30) != 3) {
        ++bad_packets;
        return;
      }
      const uint32_t count = (head >> 16) & 0x3FFF;
      Packet p{static_cast<uint8_t>(head >> 8), {}};
      if (p.opcode == kNop) {
        i += count == 0x3FFF ? 1 : count + 2;
        continue;
      }
      if (i + count + 2 > size) {
        ++bad_packets;
        return;
      }
      for (uint32_t k = 0; k < count + 2; ++k) {
        uint32_t v = 0;
        if (!load(address + 4ull * (i + k), &v)) return;
        p.words.push_back(v);
      }
      if (p.opcode != kIndirectBuffer && p.opcode != kIndirectBufferCnst) execute(p);
      ib_packets.push_back(p);
      i += count + 2;
    }
  }

  bool execute(const Packet& p) {
    const std::vector<uint32_t>& w = p.words;
    switch (p.opcode) {
      case kWriteData: {
        const uint32_t control = w[1];
        const uint32_t dst = (control >> 8) & 0xF;
        const bool one_address = (control >> 16) & 1;
        const uint64_t address = uint64_t{w[2]} | uint64_t{w[3]} << 32;
        for (size_t i = 4; i < w.size(); ++i) {
          const uint64_t step = one_address ? 0 : i - 4;
          if (dst == 0) bar_.write32((w[2] + step) * 4, w[i]);
          if (dst == 5) store(address + 4 * step, w[i]);
        }
        return true;
      }
      case kCopyData: {
        if ((w[1] & 0xF) == 0 && ((w[1] >> 8) & 0xF) == 5) store(uint64_t{w[4]} | uint64_t{w[5]} << 32, bar_.read32(uint64_t{w[2]} * 4));
        return true;
      }
      case kWaitRegMem: {
        const uint32_t control = w[1];
        const uint32_t function = control & 7, space = (control >> 4) & 3, operation = (control >> 6) & 3;
        uint32_t poll = w[2];
        if (operation == 1) {
          bar_.write32(uint64_t{w[2]} * 4, w[4]);
          poll = w[3];
        }
        if (space != 0) {
          if (!memory_waits) return true;   // memory waits pass unless a test asks for them
          uint32_t value = 0;
          if (!load(uint64_t{w[2]} | uint64_t{w[3]} << 32, &value)) return false;
          return function != 3 || (value & w[5]) == (w[4] & w[5]);
        }
        const uint32_t value = bar_.read32(uint64_t{poll} * 4) & w[5];
        return function != 3 || value == (w[4] & w[5]);
      }
      case kSetUconfigReg: {
        for (size_t i = 2; i < w.size(); ++i) bar_.write32((0xC000ull + w[1] + (i - 2)) * 4, w[i]);
        return true;
      }
      case kUnmapQueues: {
        if ((w[1] & 3) == 3 && !preempt_hangs) store(uint64_t{w[3]} | uint64_t{w[4]} << 32, w[5]);
        return true;
      }
      case kQueryStatus: {
        const uint64_t address = uint64_t{w[3]} | uint64_t{w[4]} << 32;
        store(address, w[5]);
        store(address + 4, w[6]);
        return true;
      }
      case kReleaseMem: {
        const uint32_t data_sel = w[2] >> 29, dst_sel = (w[2] >> 16) & 3;
        const uint64_t address = uint64_t{w[3]} | uint64_t{w[4]} << 32;
        if (dst_sel == 0 && (data_sel == 1 || data_sel == 2)) store(address, w[5]);
        if (dst_sel == 0 && data_sel == 2) store(address + 4, w[6]);
        return true;
      }
      case kIndirectBuffer:
      case kIndirectBufferCnst: {
        if (run_ibs) run_ib(uint64_t{w[1]} | uint64_t{w[2]} << 32, w[3] & 0xFFFFF);
        return true;
      }
      default: return true;
    }
  }

  uint32_t* ring_;
  uint32_t mask_;
  drivertest::RegisterModel& bar_;
  Memory memory_;
  uint32_t* rptr_slot_ = nullptr;
  uint64_t rptr_ = 0;
};

}  // namespace navi1xtest

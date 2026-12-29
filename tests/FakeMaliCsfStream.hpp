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

// A model of a Mali CSF command-stream interface for host tests of the render-pass encoders (MaliCsfFramebuffer, MaliCsfDraw): it runs a user
// stream's register moves and LOAD_MULTIPLEs against descriptor memory and records every other instruction with the register file as it was when
// the instruction was reached. Written from docs/Hardware/Arm/MaliValhallCsf.Commands.md, not from the unit's generated tables, so that a wrong
// table shows up as a wrong decode:
//
//   - opcode in bits 63:56 (MOVE48 1, MOVE32 2, WAIT 3, LOAD_MULTIPLE 20, the others recorded);
//   - MOVE48 / MOVE32: destination register in bits 55:48, the immediate below (48 or 32 bits; MOVE48 writes the pair);
//   - LOAD_MULTIPLE: base register 55:48, address register pair 47:40, mask 31:16, signed offset 15:0; register base + i takes the 32-bit word at
//     address + offset + 4 i for every set bit i.
//
// execute() also runs the control flow and the stores of the incremental-render handler (MaliCsfIncremental) against writable memory:
//
//   - BRANCH 22: signed offset 15:0 in instructions from the next one, condition 31:28 (Lequal 0, Greater 1, Equal 2, Nequal 3, Less 4, Gequal 5,
//     Always 6) on the 32-bit register 47:40 compared as signed against zero;
//   - STORE_MULTIPLE 21: the LOAD_MULTIPLE layout, register base + i stored at address + offset + 4 i;
//   - SYNC_ADD64 51: data register pair 39:32 added to the u64 at the address pair 47:40.
//
// Assumptions (the document does not say them): LOAD_MULTIPLE takes the word at 4 i for bit i (not packed by set bits; the encoders use contiguous
// masks only); loads complete at once (the stream's WAIT is recorded, not modelled).
#pragma once
#include <stdint.h>
#include <vector>

namespace fake_mali_csf {

// GPU-visible memory at a GPU VA, filled with 0xCD so that an unwritten word is visible.
struct Memory {
  uint64_t va;
  std::vector<uint8_t> host;
  Memory(uint64_t gpu_va, uint64_t bytes) : va(gpu_va), host(bytes, 0xCD) {}
  bool contains(uint64_t address, uint64_t bytes) const { return address >= va && address - va <= host.size() && bytes <= host.size() - (address - va); }
  uint32_t word_at(uint64_t address) const {
    if (!contains(address, 4)) return 0xDEADBEEFu;
    const uint64_t at = address - va;
    return uint32_t{host[at]} | uint32_t{host[at + 1]} << 8 | uint32_t{host[at + 2]} << 16 | uint32_t{host[at + 3]} << 24;
  }
  uint32_t word(uint64_t base, uint32_t w) const { return word_at(base + uint64_t{w} * 4); }
  uint64_t word64(uint64_t base, uint32_t w) const { return uint64_t{word(base, w)} | uint64_t{word(base, w + 1)} << 32; }
  void put(uint64_t address, uint32_t value) {
    if (!contains(address, 4)) return;
    const uint64_t at = address - va;
    for (uint32_t i = 0; i < 4; ++i) host[at + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  // Bits h..l of word w.
  uint32_t bits(uint64_t base, uint32_t w, uint32_t high, uint32_t low) const {
    const uint32_t v = word(base, w);
    const uint32_t width = high - low + 1;
    return width >= 32 ? v : (v >> low) & ((1u << width) - 1);
  }
};

struct Event {
  uint32_t opcode;
  uint64_t word;
  std::vector<uint32_t> regs;   // the register file when the instruction was reached
  uint64_t reg64(uint32_t r) const { return uint64_t{regs[r]} | uint64_t{regs[r + 1]} << 32; }
};

struct Stream {
  std::vector<uint32_t> regs = std::vector<uint32_t>(128, 0xFEEDFACEu);
  std::vector<Event> events;
  bool bad_load = false;   // a LOAD_MULTIPLE outside every memory given

  uint64_t reg64(uint32_t r) const { return uint64_t{regs[r]} | uint64_t{regs[r + 1]} << 32; }

  template <typename Words>
  void run(const Words& words, const std::vector<const Memory*>& memories) {
    for (uint64_t w : words) {
      const uint32_t op = static_cast<uint32_t>(w >> 56);
      const uint32_t dst = static_cast<uint32_t>((w >> 48) & 0xFF);
      if (op == 0) continue;
      if (op == 1) {
        regs[dst] = static_cast<uint32_t>(w);
        regs[dst + 1] = static_cast<uint32_t>((w >> 32) & 0xFFFF);
        continue;
      }
      if (op == 2) {
        regs[dst] = static_cast<uint32_t>(w);
        continue;
      }
      if (op == 20) {
        const uint32_t address_reg = static_cast<uint32_t>((w >> 40) & 0xFF);
        const uint32_t mask = static_cast<uint32_t>((w >> 16) & 0xFFFF);
        const int64_t offset = static_cast<int16_t>(w & 0xFFFF);
        const uint64_t address = reg64(address_reg) + static_cast<uint64_t>(offset);
        for (uint32_t i = 0; i < 16; ++i) {
          if (((mask >> i) & 1) == 0) continue;
          const Memory* m = nullptr;
          for (const Memory* c : memories)
            if (c->contains(address + 4 * i, 4)) m = c;
          if (m == nullptr) {
            bad_load = true;
            continue;
          }
          regs[dst + i] = m->word_at(address + 4 * i);
        }
      }
      events.push_back(Event{op, w, regs});
    }
  }
  // Runs `words` from the first instruction with BRANCH, STORE_MULTIPLE and SYNC_ADD64 modelled; memories may be written. False when the
  // stream ran past `max_steps` instructions or branched outside itself.
  template <typename Words>
  bool execute(const Words& words, const std::vector<Memory*>& memories, uint32_t max_steps = 100000) {
    std::vector<uint64_t> code;
    for (uint64_t w : words) code.push_back(w);
    auto memory_at = [&](uint64_t address) -> Memory* {
      for (Memory* m : memories)
        if (m->contains(address, 4)) return m;
      return nullptr;
    };
    uint64_t pc = 0;
    for (uint32_t step = 0; pc < code.size(); ++step) {
      if (step >= max_steps) return false;
      const uint64_t w = code[pc++];
      const uint32_t op = static_cast<uint32_t>(w >> 56);
      const uint32_t dst = static_cast<uint32_t>((w >> 48) & 0xFF);
      const uint32_t address_reg = static_cast<uint32_t>((w >> 40) & 0xFF);
      if (op == 0) continue;
      if (op == 1) {
        regs[dst] = static_cast<uint32_t>(w);
        regs[dst + 1] = static_cast<uint32_t>((w >> 32) & 0xFFFF);
        continue;
      }
      if (op == 2) {
        regs[dst] = static_cast<uint32_t>(w);
        continue;
      }
      events.push_back(Event{op, w, regs});
      if (op == 20 || op == 21) {
        const uint32_t mask = static_cast<uint32_t>((w >> 16) & 0xFFFF);
        const uint64_t address = reg64(address_reg) + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(w & 0xFFFF)));
        for (uint32_t i = 0; i < 16; ++i) {
          if (((mask >> i) & 1) == 0) continue;
          Memory* m = memory_at(address + 4 * i);
          if (m == nullptr) {
            bad_load = true;
            continue;
          }
          if (op == 20)
            regs[dst + i] = m->word_at(address + 4 * i);
          else
            m->put(address + 4 * i, regs[dst + i]);
        }
        if (op == 20) events.back().regs = regs;
      } else if (op == 51) {
        const uint32_t data = static_cast<uint32_t>((w >> 32) & 0xFF);
        const uint64_t address = reg64(address_reg);
        Memory* m = memory_at(address);
        if (m == nullptr || !m->contains(address, 8)) {
          bad_load = true;
          continue;
        }
        const uint64_t value = (uint64_t{m->word_at(address)} | uint64_t{m->word_at(address + 4)} << 32) + reg64(data);
        m->put(address, static_cast<uint32_t>(value));
        m->put(address + 4, static_cast<uint32_t>(value >> 32));
      } else if (op == 22) {
        const int32_t value = static_cast<int32_t>(regs[address_reg]);
        const uint32_t condition = static_cast<uint32_t>((w >> 28) & 0xF);
        const bool taken = condition == 0 ? value <= 0 : condition == 1 ? value > 0 : condition == 2 ? value == 0 : condition == 3 ? value != 0
                         : condition == 4 ? value < 0 : condition == 5 ? value >= 0 : condition == 6;
        if (taken) {
          const int64_t target = static_cast<int64_t>(pc) + static_cast<int16_t>(w & 0xFFFF);
          if (target < 0 || static_cast<uint64_t>(target) > code.size()) return false;
          pc = static_cast<uint64_t>(target);
        }
      }
    }
    return true;
  }
  // The events with `opcode`, in order.
  std::vector<const Event*> find(uint32_t opcode) const {
    std::vector<const Event*> out;
    for (const Event& e : events)
      if (e.opcode == opcode) out.push_back(&e);
    return out;
  }
};

}  // namespace fake_mali_csf

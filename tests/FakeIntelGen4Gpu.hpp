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

// Host tests only: a small model of a Gen4/G4X/Ironlake command streamer (docs/Hardware/Intel/Gen4Gen5.md 10.1 to 10.4), written from the
// document's command format: it runs the ring from the HEAD register to the TAIL register and does what the commands of a request do to
// memory the test can see.
//
// Assumptions of this model:
//  - Command lengths from 10.1: MI client opcodes below 0x10 (bits 28:23) are one dword; others carry "length - 2" in bits 5:0; the 2D and
//    render clients carry it in bits 7:0. MI_NOOP may carry an ID (bit 22).
//  - MI_STORE_DWORD_INDEX (0x10800001) writes its value at the byte offset of dword 1 in the status page; MI_USER_INTERRUPT sets the
//    ring's user bit in the identity register given (IIR bit 1 / 25 on 965 and G4X, GTIIR bit 0 / 5 on Ironlake).
//  - A command that would run past the end of the ring is a violation (10.3: commands do not wrap); TAIL must be qword aligned.
//  - HEAD ends at TAIL (with the wrap count of bits 31:21 incremented on each wrap); ACTHD follows the GGTT address of the last command.
//  - MI_BATCH_BUFFER_START is recorded (ring, header, address) when a log is given; the batch itself is not run here, but handed to
//    `on_batch` when the test gives one (the 3D pipeline model of FakeIntelGen4Render.hpp runs it there).
//  - Everything else (flushes, PIPE_CONTROL, MI_SET_CONTEXT) is parsed for its length only.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

// One MI_BATCH_BUFFER_START the streamer met: the ring's register base, the header and the batch address.
struct BatchStart {
  uint32_t ring = 0;
  uint32_t header = 0;
  uint32_t address = 0;
};

struct IntelGen4CommandStreamer {
  IntelGen4CommandStreamer(RegisterModel& regs, uint32_t base, uint32_t* ring, uint32_t ring_bytes, uint32_t* status, uint32_t iir,
                           uint32_t user_bit)
      : regs(regs), base(base), ring(ring), ring_bytes(ring_bytes), status(status), iir(iir), user_bit(user_bit) {}

  static uint32_t length(uint32_t header) {
    const uint32_t client = header >> 29;
    if (client == 0) {
      const uint32_t opcode = (header >> 23) & 0x3F;
      return opcode < 0x10 ? 1u : (header & 0x3Fu) + 2u;
    }
    return (header & 0xFFu) + 2u;
  }

  // Runs everything up to TAIL. Returns the number of commands.
  uint32_t run() {
    const uint32_t tail = static_cast<uint32_t>(regs.peek(base + 0x30)) & 0x001FFFF8u;
    uint32_t head_reg = static_cast<uint32_t>(regs.peek(base + 0x34));
    uint32_t head = head_reg & 0x001FFFFCu;
    uint32_t wraps = head_reg >> 21;
    if ((regs.peek(base + 0x30) & 7) != 0) ++violations;
    uint32_t commands = 0;
    while (head != tail) {
      const uint32_t header = ring[head / 4];
      const uint32_t n = length(header);
      if (head + n * 4 > ring_bytes) {   // a command across the end
        ++violations;
        break;
      }
      if (header == 0x10800001u) {
        const uint32_t offset = ring[head / 4 + 1];
        if (offset < 4096 && (offset & 3) == 0) __atomic_store_n(&status[offset / 4], ring[head / 4 + 2], __ATOMIC_RELEASE);
        else ++violations;
        if (offset == 0x100) last_sequence_store = ring[head / 4 + 2];
        if (offset == 0x100) ++sequence_stores;
        if (offset == 0x200) ++dummy_stores;
      } else if ((header & ~0x100u) == 0x18800080u) {   // MI_BATCH_BUFFER_START from the GTT (bit 8: non-secure)
        if (batch_log) batch_log->push_back(BatchStart{base, header, ring[head / 4 + 1]});
        // (the batch runs where the streamer meets it: before the request's breadcrumb that follows it in the ring)
        if (on_batch && *on_batch) (*on_batch)(BatchStart{base, header, ring[head / 4 + 1]});
      } else if (header == 0x01000000u) {
        regs.poke_bits(iir, user_bit);
        ++user_interrupts;
      }
      ++commands;
      regs.poke(base + 0x74, ring_ggtt + head);
      head += n * 4;
      if (head == ring_bytes) {
        head = 0;
        ++wraps;
      }
    }
    regs.poke(base + 0x34, (wraps << 21) | head);
    return commands;
  }

  RegisterModel& regs;
  uint32_t base;
  uint32_t* ring;
  uint32_t ring_bytes;
  uint32_t* status;
  uint32_t iir;
  uint32_t user_bit;
  uint32_t ring_ggtt = 0;
  uint32_t violations = 0;
  uint32_t sequence_stores = 0, dummy_stores = 0, user_interrupts = 0;
  uint32_t last_sequence_store = 0;
  std::vector<BatchStart>* batch_log = nullptr;   // where batch starts are recorded (null: not recorded)
  const std::function<void(const BatchStart&)>* on_batch = nullptr;   // runs each batch (null or empty: batches are not run)
};

}  // namespace drivertest

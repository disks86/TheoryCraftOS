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

// A model of the front end of a Vivante GC core (GCSeries.md section 10), written from the document's command table and the WAIT/LINK
// protocol, not from the driver: it fetches 32-bit words from memory through a translation the test supplies, executes them, and records
// what a real FE would make the rest of the core see (state writes in order, events raised, the pipe selected).
//
// Assumptions of this model:
//   - Commands are decoded by their opcode in bits 31:27 and their lengths are those of the section 10 table (LOAD_STATE ALIGN(1 + COUNT, 2),
//     DRAW_2D 2 + 2 * COUNT (COUNT 0 = 256), DRAW_PRIMITIVES 4, DRAW_INDEXED_PRIMITIVES 6, CALL 4, DRAW_INSTANCED 4, everything else 2).
//   - The FE only executes what it prefetched: a start or LINK with PREFETCH p makes [target, target + 8p) fetchable, and every command
//     executed must lie inside the window opened by the last jump. A command outside it is a violation ("prefetch too short").
//   - A WAIT followed by a LINK back to that WAIT (optionally with one LOAD_STATE between them, galcore's 64K_L2_CACHE loop) is the idle
//     loop: run() stops there with Stop::Idle. resume() refetches that WAIT with the idle loop's prefetch, as the FE does on its next pass.
//   - END stops the FE (Stop::End) and raises EVENT_ID when EVENT_ENABLE is set. GL_EVENT (0x3804) raises its EVENT_ID.
//   - A STALL must carry the token of the last GL_SEMAPHORE_TOKEN load; otherwise a violation ("STALL without its semaphore").
//   - LINK addresses must be 8-byte aligned; any unknown opcode faults (Stop::Fault).
//   - Fence out (FENCE_64BIT): the write of GL_FENCE_OUT_DATA_LOW (0x386C) stores (DATA_HIGH << 32) | DATA_LOW as one 64-bit word at
//     GL_FENCE_OUT_ADDRESS through `memory_write`; BLT_FENCE_OUT_DATA_LOW (0x140A8) does the same with the BLT states and must come inside
//     BLT_ENABLE = 1 (otherwise a violation). A misaligned or unmapped fence address is a violation.
//   - WAIT_FENCE: mode bits 17:16 must be 2 (greater or equal). When the 64-bit word at ADDRESS is below the reference
//     (FE_FENCE_WAIT_DATA_HIGH/LOW), run() stops with Stop::FenceWait and resume_fence() re-executes that command.
//   - Descriptor mode (the async BLT FE and the MCFE): run_buffer(start, end) executes [start, end) and stops with Stop::Drained exactly at
//     `end`; WAIT, LINK, END and CALL inside such a buffer are violations (those FEs have no WAIT/LINK), opcode 0x16 EVENT raises its event.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace drivertest {

class FakeVivGcFe {
 public:
  enum class Stop { Idle, End, Fault, Limit, FenceWait, Drained };
  struct Event {
    uint32_t id;
    uint32_t source;   // GL_EVENT bits 7:5 (FROM_FE 1, FROM_PE 2, FROM_BLT 4) or 0 for END
  };

  // Returns a pointer to `words` consecutive 32-bit words at a GPU address, or nullptr when unmapped.
  std::function<const uint32_t*(uint32_t gpu_address, uint32_t words)> memory;
  // The same for the fence writes (nullptr: unmapped or read-only).
  std::function<uint32_t*(uint32_t gpu_address, uint32_t words)> memory_write;

  std::vector<std::pair<uint32_t, uint32_t>> writes;   // (state byte offset, value) in execution order
  std::map<uint32_t, uint32_t> state;                    // the last value of each state
  std::vector<Event> events;
  std::vector<std::string> violations;
  std::vector<uint32_t> draws;                           // opcodes of draw commands executed
  struct Draw2d {
    size_t writes_before;                                // state writes executed before this DRAW_2D (an index into `writes`)
    std::vector<uint32_t> rectangles;                    // TOP_LEFT, BOTTOM_RIGHT word pairs
  };
  std::vector<Draw2d> draws_2d;                          // every DRAW_2D, for the 2D engine model
  uint32_t idle_wait = 0;                                // the WAIT of the idle loop run() stopped at
  uint32_t idle_units = 2;
  uint32_t end_address = 0;                              // the address of the END run() stopped at
  uint32_t executed = 0;
  uint32_t fence_wait_address = 0;                       // the WAIT_FENCE run() stopped at
  std::vector<std::pair<uint32_t, uint64_t>> fence_writes;   // (address, value) of each fence out
  std::vector<uint32_t> semaphores_sent, semaphores_waited;  // MCFE SEND/WAIT_SEMAPHORE ids

  Stop start(uint32_t address, uint32_t prefetch, uint32_t limit = 100000) { return run(address, prefetch, limit); }
  // The FE's next pass over the idle WAIT it stopped at.
  Stop resume(uint32_t limit = 100000) { return run(idle_wait, idle_units, limit); }
  // Re-executes the WAIT_FENCE run() stopped at, in the window that was open then.
  Stop resume_fence(uint32_t limit = 100000) { return run_window(fence_wait_address, fence_window_start_, fence_window_end_, limit); }
  // A command buffer of a descriptor FE.
  Stop run_buffer(uint32_t start, uint32_t end, uint32_t limit = 100000) {
    descriptor_mode_ = true;
    const Stop stop = run_window(start, start, end, limit);
    descriptor_mode_ = false;
    return stop;
  }

  uint32_t state_or(uint32_t offset, uint32_t fallback) const {
    auto found = state.find(offset);
    return found == state.end() ? fallback : found->second;
  }
  // The writes to one state, in order.
  std::vector<uint32_t> writes_to(uint32_t offset) const {
    std::vector<uint32_t> out;
    for (const auto& [o, v] : writes)
      if (o == offset) out.push_back(v);
    return out;
  }
  void clear_record() { writes.clear(), events.clear(), draws.clear(), draws_2d.clear(), fence_writes.clear(), semaphores_sent.clear(), semaphores_waited.clear(); }

 private:
  static constexpr uint32_t kGlEvent = 0x3804, kGlSemaphoreToken = 0x3808;
  static constexpr uint32_t kGlFenceOutAddress = 0x3868, kGlFenceOutLow = 0x386C, kGlFenceOutHigh = 0x3898;
  static constexpr uint32_t kBltFenceOutAddress = 0x140A4, kBltFenceOutLow = 0x140A8, kBltFenceOutHigh = 0x140B4, kBltEnable = 0x140B8;
  static constexpr uint32_t kFenceWaitLow = 0x7E8, kFenceWaitHigh = 0x7F4;

  static uint32_t length(uint32_t header) {
    switch (header >> 27) {
      case 0x01: return (1 + ((header >> 16) & 0x3FF) + 1) & ~1u;
      case 0x04: {
        uint32_t count = (header >> 8) & 0xFF;
        if (count == 0) count = 256;
        return 2 + 2 * count + (((header >> 16) & 0x7FF) + 1) / 2 * 2;
      }
      case 0x05: return 4;
      case 0x06: return 6;
      case 0x0A: return 4;
      case 0x0C: return 4;
      case 0x02: case 0x03: case 0x07: case 0x08: case 0x09: case 0x0B: case 0x0D: case 0x0F: case 0x10: case 0x11: case 0x13: case 0x16:
        return 2;
      default: return 0;
    }
  }

  const uint32_t* fetch(uint32_t address, uint32_t words) {
    if (address < window_start_ || address > window_end_ || words * 4 > window_end_ - address) {
      violations.push_back("prefetch too short: command at " + hex(address) + " outside [" + hex(window_start_) + ", " + hex(window_end_) + ")");
      return nullptr;
    }
    const uint32_t* at = load(address, words);
    if (!at) violations.push_back("fetch of unmapped address " + hex(address));
    return at;
  }

  // Reads `words` words the way a device does: each word once, with acquire order (the CPU publishes the WAIT -> LINK patch with a
  // release store), into a copy that stays valid until the fourth load after it.
  const uint32_t* load(uint32_t address, uint32_t words) {
    const uint32_t* at = memory ? memory(address, words) : nullptr;
    if (!at) return nullptr;
    std::vector<uint32_t>& copy = copies_[next_copy_++ % 4];
    copy.resize(words);
    for (uint32_t i = 0; i < words; ++i) copy[i] = __atomic_load_n(&at[i], __ATOMIC_ACQUIRE);
    return copy.data();
  }

  bool is_idle_loop(uint32_t wait_address) {
    const uint32_t* next = load(wait_address + 8, 2);
    if (!next) return false;
    uint32_t link_at = wait_address + 8;
    uint32_t units = 2;
    if ((next[0] >> 27) == 0x01) {   // one LOAD_STATE between WAIT and LINK (64K_L2_CACHE)
      const uint32_t words = length(next[0]);
      link_at += words * 4;
      units += words / 2;
      next = load(link_at, 2);
      if (!next) return false;
    }
    if ((next[0] >> 27) != 0x08 || next[1] != wait_address) return false;
    idle_units = units;
    return true;
  }

  Stop run(uint32_t address, uint32_t prefetch, uint32_t limit) { return run_window(address, address, address + prefetch * 8, limit); }

  uint64_t read64(uint32_t address) {
    const uint32_t* at = load(address, 2);
    if (!at) {
      violations.push_back("WAIT_FENCE on unmapped address " + hex(address));
      return 0;
    }
    return uint64_t{at[0]} | (uint64_t{at[1]} << 32);
  }

  void fence_out(uint32_t address_state, uint32_t high_state, uint32_t low_value) {
    const uint32_t address = state_or(address_state, 0);
    const uint64_t value = (uint64_t{state_or(high_state, 0)} << 32) | low_value;
    uint32_t* at = (address & 7) == 0 && memory_write ? memory_write(address, 2) : nullptr;
    if (!at) {
      violations.push_back("fence out to bad address " + hex(address));
      return;
    }
    __atomic_store_n(reinterpret_cast<uint64_t*>(at), value, __ATOMIC_RELEASE);   // the device writes the 64-bit word whole
    fence_writes.emplace_back(address, value);
  }

  Stop run_window(uint32_t address, uint32_t start, uint32_t end, uint32_t limit) {
    window_start_ = start;
    window_end_ = end;
    for (uint32_t step = 0; step < limit; ++step) {
      if (descriptor_mode_ && address == window_end_) return Stop::Drained;
      const uint32_t* header_word = fetch(address, 1);
      if (!header_word) return Stop::Fault;
      const uint32_t header = header_word[0];
      const uint32_t words = length(header);
      if (words == 0) {
        violations.push_back("unknown opcode " + hex(header >> 27) + " at " + hex(address));
        return Stop::Fault;
      }
      const uint32_t* command = fetch(address, words);
      if (!command) return Stop::Fault;
      ++executed;
      switch (header >> 27) {
        case 0x01: {
          const uint32_t count = (header >> 16) & 0x3FF, offset = (header & 0xFFFF) * 4;
          if (count == 0) violations.push_back("LOAD_STATE with COUNT 0 at " + hex(address));
          for (uint32_t i = 0; i < count; ++i) write_state(offset + 4 * i, command[1 + i]);
          break;
        }
        case 0x02:
          if (descriptor_mode_) violations.push_back("END in a descriptor buffer at " + hex(address));
          if (header & (1u << 8)) events.push_back({header & 0x1F, 0});
          end_address = address;
          return Stop::End;
        case 0x07:
          if (descriptor_mode_) violations.push_back("WAIT in a descriptor buffer at " + hex(address));
          if (!descriptor_mode_ && is_idle_loop(address)) {
            idle_wait = address;
            return Stop::Idle;
          }
          break;
        case 0x08: {
          if (descriptor_mode_) violations.push_back("LINK in a descriptor buffer at " + hex(address));
          const uint32_t target = command[1], units = header & 0xFFFF;
          if ((target & 7) != 0 || units == 0) {
            violations.push_back("bad LINK at " + hex(address));
            return Stop::Fault;
          }
          address = target;
          window_start_ = target;
          window_end_ = target + units * 8;
          continue;
        }
        case 0x09:
          if ((command[1] & 0x1F1F) != (last_semaphore_ & 0x1F1F) || !semaphore_pending_)
            violations.push_back("STALL without its semaphore at " + hex(address));
          semaphore_pending_ = false;
          break;
        case 0x0F: {
          if (((header >> 16) & 3) != 2) violations.push_back("WAIT_FENCE with mode " + hex((header >> 16) & 3) + " at " + hex(address));
          if ((command[1] & 7) != 0) violations.push_back("WAIT_FENCE on misaligned address at " + hex(address));
          const uint64_t reference = (uint64_t{state_or(kFenceWaitHigh, 0)} << 32) | state_or(kFenceWaitLow, 0);
          if (read64(command[1]) < reference) {
            fence_wait_address = address;
            fence_window_start_ = window_start_, fence_window_end_ = window_end_;
            return Stop::FenceWait;
          }
          break;
        }
        case 0x16: {
          const uint32_t op = (header >> 16) & 0x3FF, argument = header & 0xFFFF;
          if (command[1] != 0x18000000u) violations.push_back("opcode 0x16 without its NOP word at " + hex(address));
          if (op == 0x006) events.push_back({argument & 0x1F, 0});
          else if (op == 0x002) semaphores_sent.push_back(argument);
          else if (op == 0x003) semaphores_waited.push_back(argument);
          else violations.push_back("unknown opcode 0x16 sub-opcode " + hex(op));
          break;
        }
        case 0x04: {
          draws.push_back(header >> 27);
          uint32_t count = (header >> 8) & 0xFF;
          if (count == 0) count = 256;
          draws_2d.push_back({writes.size(), std::vector<uint32_t>(command + 2, command + 2 + 2 * count)});
          break;
        }
        case 0x05: case 0x06: case 0x0C: case 0x10: case 0x11:
          draws.push_back(header >> 27);
          break;
        default:
          break;
      }
      address += words * 4;
    }
    return Stop::Limit;
  }

  void write_state(uint32_t offset, uint32_t value) {
    writes.emplace_back(offset, value);
    state[offset] = value;
    if (offset == kGlEvent) events.push_back({value & 0x1F, (value >> 5) & 7});
    if (offset == kGlSemaphoreToken) last_semaphore_ = value, semaphore_pending_ = true;
    if (offset == kGlFenceOutLow) fence_out(kGlFenceOutAddress, kGlFenceOutHigh, value);
    if (offset == kBltFenceOutLow) {
      if (state_or(kBltEnable, 0) != 1) violations.push_back("BLT fence out outside BLT_ENABLE");
      fence_out(kBltFenceOutAddress, kBltFenceOutHigh, value);
    }
  }

  static std::string hex(uint32_t value) {
    char text[16];
    snprintf(text, sizeof text, "0x%x", value);
    return text;
  }

  std::vector<uint32_t> copies_[4];
  uint32_t next_copy_ = 0;
  uint32_t window_start_ = 0, window_end_ = 0;
  uint32_t fence_window_start_ = 0, fence_window_end_ = 0;
  uint32_t last_semaphore_ = 0;
  bool semaphore_pending_ = false;
  bool descriptor_mode_ = false;
};

}  // namespace drivertest

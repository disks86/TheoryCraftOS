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

// Host tests only: the job manager of a Bifrost GPU, on top of FakeMaliBifrostGpu, written from docs/Hardware/Arm/MaliBifrost.md sections 9, 10 and 14
// and the Descriptors companion, not from the driver. Chains really run: the model walks the address space's page tables (Mali LPAE or AArch64 4K, in
// DmaArena memory, whose bus addresses are host addresses) and executes Null, Write value and Cache flush jobs; other job types complete without effect.
//
// Assumptions of this model (each a reading of the document, with a switch where the driver must cope with the other outcome):
//   - JS_COMMAND_NEXT = START takes the _NEXT registers at once when the slot is idle (JS_COMMAND_NEXT reads 0 again); otherwise the chain waits there
//     (JS_COMMAND_NEXT reads 1, JOB_INT_JS_STATE bit js + 16) until the running chain ends. JS_COMMAND_NEXT = NOP drops a waiting chain.
//   - A chain runs `chain_delay_us` after it started. On success: header word 0 of each job = DONE, JS_STATUS = DONE, RAWSTAT bit js.
//   - A job type above 10 or 0 fails the chain with JOB_CONFIG_FAULT (0x40). `fail_next` fails the next chain that runs with that code instead.
//   - A failed or stopped chain sets RAWSTAT bit js + 16 and JS_STATUS, JS_HEAD = JS_TAIL = the job it ended at; the chain waiting in _NEXT does not
//     start by itself after a failure: the driver either drops it (NOP) or starts it again (START).
//   - A translation fault (an unmapped job or write target) stalls the chain: AS_FAULTSTATUS = 0xC0 + level, AS_FAULTADDRESS, MMU RAWSTAT bit as. A
//     FLUSH_PT, FLUSH_MEM or UNLOCK on that address space retries the walk after `chain_delay_us`; disabling the address space (UPDATE with ADRMODE
//     UNMAPPED) fails the chain with the fault code (`bus_fault` raises bit as + 16 as well).
//   - JS_COMMAND SOFT_STOP / HARD_STOP end the running chain at once (STOPPED with JS_TAIL = the job not yet run, TERMINATED); the conditional forms 4 to 7
//     act only when CONFIG bit 11 equals 0 (4, 5) or 1 (6, 7). `ignore_stops` makes the slot deaf to them (a hung GPU: only a reset helps).
//   - `hang_chains` chains (counted down as they start) never finish by themselves.
//   - A GPU reset drops every chain and clears JOB_INT_RAWSTAT.
//   - The graphics jobs (compute / vertex 4 and 5, tiler 7, fragment 9) run no shader, but the descriptors they start from must be mapped: the Draw's
//     Renderer State (64 bytes) and Thread Storage (32 bytes) of a compute, vertex or tiler job, a tiler job's Tiler Context (192 bytes), a fragment
//     job's framebuffer (the tagged pointer's address, 128 bytes); an unmapped one is a translation fault like an unmapped job. Each job walked is
//     recorded in `walked` (slot, address space, address, type).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliBifrostGpu.hpp"

namespace drivertest {

class FakeMaliBifrostJobManager {
 public:
  struct Started {
    uint32_t slot;
    uint64_t head;
    uint32_t config;
    uint64_t affinity;
    uint32_t flush_id;
  };

  // --- Switches
  uint64_t chain_delay_us = 50;
  uint32_t hang_chains = 0;
  uint8_t fail_next = 0;
  bool ignore_stops = false;
  bool bus_fault = false;
  std::function<void(uint32_t line)> raise;   // 0 job, 1 mmu: called (unlocked) when a cause is raised

  // --- What happened
  struct Walked {
    uint32_t slot;
    uint32_t as;
    uint64_t va;
    uint32_t type;
  };
  std::vector<Started> started;
  std::vector<Walked> walked;
  uint32_t jobs_run = 0, cache_flush_jobs = 0, faults = 0, soft_stops = 0, hard_stops = 0;

  FakeMaliBifrostJobManager(FakeMaliBifrostGpu& gpu, DmaArena& arena) : gpu_(gpu), arena_(arena) {
    RegisterModel& r = gpu_.regs;
    for (uint32_t js = 0; js < 3; ++js) {
      for (uint32_t offset : {mbr::kJsHeadLo, mbr::kJsHeadHi, mbr::kJsTailLo, mbr::kJsTailHi, mbr::kJsAffinityLo, mbr::kJsAffinityHi, mbr::kJsConfig,
                              mbr::kJsStatus, mbr::kJsFlushId})
        r.define(mbr::js(js, offset)).read_only();
      r.define(mbr::js(js, mbr::kJsCommand)).on_write([this, js](uint64_t v) { command(js, static_cast<uint32_t>(v)); });
      r.define(mbr::js(js, mbr::kJsCommandNext)).on_write([this, js](uint64_t v) { command_next(js, static_cast<uint32_t>(v)); });
    }
    r.define(mbr::kJobIntJsState).read_only();
    r.define(mbr::kJobIntClear).on_write([this](uint64_t v) { sample_state(static_cast<uint32_t>(v)); });
    gpu_.on_reset = [this] { reset(); };
    gpu_.on_as_command = [this](uint32_t as, uint32_t cmd) { as_command(as, cmd); };
  }
  ~FakeMaliBifrostJobManager() {
    gpu_.on_reset = nullptr;
    gpu_.on_as_command = nullptr;
  }

  bool active(uint32_t js) {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[js].active;
  }
  bool queued(uint32_t js) {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[js].queued;
  }
  bool stalled(uint32_t js) {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[js].stalled;
  }

  // The address `va` of address space `as` translated through the latched TRANSTAB (nullptr if unmapped), for tests that look at GPU memory.
  uint8_t* host_address(uint32_t as, uint64_t va, uint32_t bytes) {
    uint32_t level = 0;
    return translate(as, va, bytes, &level);
  }

 private:
  struct Slot {
    bool active = false, queued = false, stalled = false, hanging = false;
    uint64_t current = 0;    // the job the chain is at
    uint32_t config = 0;
    uint64_t generation = 0;
  };

  uint32_t as_of(uint32_t js) const { return slots_[js].config & 0xF; }

  // Section 9: a four-level walk of 4 KiB tables from TRANSTAB. Nullptr on an invalid entry (`level` says where).
  uint8_t* translate(uint32_t as, uint64_t va, uint32_t bytes, uint32_t* level) {
    const FakeMaliBifrostGpu::AsState& s = gpu_.as_state[as];
    const uint32_t adrmode = static_cast<uint32_t>(s.transcfg & 0xF);
    const bool aarch64 = adrmode == 6;
    if (adrmode == mbr::kAsTranscfgAdrmodeUnmapped) return nullptr;
    if (!aarch64 && (s.transtab & 3) != 3) return nullptr;   // (LPAE: ADRMODE table walk in TRANSTAB)
    uint64_t table = s.transtab & 0x000FFFFFFFFFF000ull;
    for (uint32_t l = 0; l < 4; ++l) {
      *level = l;
      const uint32_t shift = 39 - 9 * l;
      const uint64_t index = (va >> shift) & 511;
      if (!arena_.device_range_ok(table, 4096)) return nullptr;
      uint64_t entry;
      memcpy(&entry, reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(table)) + index * 8, 8);
      const uint32_t type = entry & 3;
      const uint64_t address = entry & 0x0000FFFFFFFFF000ull;
      const bool leaf = l == 3 ? (aarch64 ? type == 3 : type == 1) : (l > 0 && type == 1);
      if (leaf) {
        const uint64_t pa = address + (va & ((uint64_t{1} << shift) - 1));
        if (!arena_.device_range_ok(pa, bytes)) return nullptr;
        return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(pa));
      }
      if (type != 3 || l == 3) return nullptr;
      table = address;
    }
    return nullptr;
  }

  static uint64_t load64(const uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
  }
  static uint32_t load32(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
  }

  void set_head_tail(uint32_t js, uint64_t address) {
    gpu_.regs.poke(mbr::js(js, mbr::kJsHeadLo), static_cast<uint32_t>(address));
    gpu_.regs.poke(mbr::js(js, mbr::kJsHeadHi), static_cast<uint32_t>(address >> 32));
    gpu_.regs.poke(mbr::js(js, mbr::kJsTailLo), static_cast<uint32_t>(address));
    gpu_.regs.poke(mbr::js(js, mbr::kJsTailHi), static_cast<uint32_t>(address >> 32));
  }

  void update_state() {   // (mutex_ held) the live JS_STATE bits; JOB_INT_JS_STATE shows what CLEAR sampled
    live_state_ = 0;
    for (uint32_t js = 0; js < 3; ++js) live_state_ |= (slots_[js].active ? 1u << js : 0) | (slots_[js].queued ? 1u << (js + 16) : 0);
  }

  void sample_state(uint32_t cleared) {
    std::lock_guard<std::mutex> guard(mutex_);
    update_state();
    uint32_t sampled = static_cast<uint32_t>(gpu_.regs.peek(mbr::kJobIntJsState));
    for (uint32_t js = 0; js < 3; ++js) {
      const uint32_t bits = 0x10001u << js;
      if (cleared & bits) sampled = (sampled & ~bits) | (live_state_ & bits);
    }
    gpu_.regs.poke(mbr::kJobIntJsState, sampled);
  }

  // (mutex_ held) the _NEXT registers become the running chain.
  void take_next(uint32_t js) {
    Slot& s = slots_[js];
    RegisterModel& r = gpu_.regs;
    const uint64_t head = r.peek(mbr::js(js, mbr::kJsHeadNextLo)) | r.peek(mbr::js(js, mbr::kJsHeadNextHi)) << 32;
    const uint64_t affinity = r.peek(mbr::js(js, mbr::kJsAffinityNextLo)) | r.peek(mbr::js(js, mbr::kJsAffinityNextHi)) << 32;
    s.config = static_cast<uint32_t>(r.peek(mbr::js(js, mbr::kJsConfigNext)));
    const uint32_t flush_id = static_cast<uint32_t>(r.peek(mbr::js(js, mbr::kJsFlushIdNext)));
    r.poke(mbr::js(js, mbr::kJsConfig), s.config);
    r.poke(mbr::js(js, mbr::kJsAffinityLo), static_cast<uint32_t>(affinity));
    r.poke(mbr::js(js, mbr::kJsAffinityHi), static_cast<uint32_t>(affinity >> 32));
    r.poke(mbr::js(js, mbr::kJsCommandNext), 0);
    r.poke(mbr::js(js, mbr::kJsStatus), mbr::exception::kActive);
    set_head_tail(js, head);
    s.active = true;
    s.queued = false;
    s.stalled = false;
    s.current = head;
    s.hanging = hang_chains != 0;
    if (hang_chains) --hang_chains;
    started.push_back(Started{js, head, s.config, affinity, flush_id});
    schedule(js);
  }

  void schedule(uint32_t js) {   // (mutex_ held)
    const uint64_t generation = ++slots_[js].generation;
    gpu_.time.at(chain_delay_us, [this, js, generation] { run(js, generation); });
  }

  void command_next(uint32_t js, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    Slot& s = slots_[js];
    if (value == mbr::kJsCommandStart) {
      if (!s.active) {
        take_next(js);
      } else {
        s.queued = true;
      }
    } else if (value == mbr::kJsCommandNop) {
      s.queued = false;
    }
  }

  // (mutex_ held) ends the running chain with `code`; returns the line to raise (or -1).
  int end_chain(uint32_t js, uint32_t code, bool error) {
    Slot& s = slots_[js];
    s.active = false;
    s.stalled = false;
    ++s.generation;
    gpu_.regs.poke(mbr::js(js, mbr::kJsStatus), code);
    if (error) {
      set_head_tail(js, s.current);
      gpu_.regs.poke_bits(mbr::kJobIntRawstat, 1u << (js + 16));
    } else {
      gpu_.regs.poke_bits(mbr::kJobIntRawstat, 1u << js);
      if (s.queued) take_next(js);
    }
    return 0;
  }

  void command(uint32_t js, uint32_t value) {
    int line = -1;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      Slot& s = slots_[js];
      if (!s.active || ignore_stops) return;
      const bool flag = (s.config & mbr::kJsConfigJobChainFlag) != 0;
      bool soft = false, hard = false;
      switch (value) {
        case mbr::kJsCommandSoftStop: soft = true; break;
        case mbr::kJsCommandHardStop: hard = true; break;
        case 4: soft = !flag; break;
        case mbr::kJsCommandHardStop0: hard = !flag; break;
        case 6: soft = flag; break;
        case mbr::kJsCommandHardStop1: hard = flag; break;
        default: return;
      }
      if (soft) {
        ++soft_stops;
        line = end_chain(js, mbr::exception::kStopped, true);
      } else if (hard) {
        ++hard_stops;
        line = end_chain(js, mbr::exception::kTerminated, true);
      }
    }
    if (line >= 0 && raise) raise(static_cast<uint32_t>(line));
  }

  void run(uint32_t js, uint64_t generation) {
    int line = -1;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      Slot& s = slots_[js];
      if (!s.active || s.generation != generation || s.hanging) return;
      if (fail_next) {
        const uint8_t code = fail_next;
        fail_next = 0;
        line = end_chain(js, code, true);
      } else {
        line = execute(js);
      }
    }
    if (line >= 0 && raise) raise(static_cast<uint32_t>(line));
  }

  int fault(uint32_t js, uint64_t address, uint32_t level) {   // (mutex_ held)
    Slot& s = slots_[js];
    const uint32_t as = as_of(js);
    s.stalled = true;
    ++faults;
    gpu_.set_as_fault(as, mbr::exception::kTranslationFault0 + level, address);
    gpu_.regs.poke_bits(mbr::kMmuIntRawstat, (1u << as) | (bus_fault ? 1u << (as + 16) : 0));
    return 1;
  }

  int execute(uint32_t js) {   // (mutex_ held)
    Slot& s = slots_[js];
    const uint32_t as = as_of(js);
    for (uint32_t guard = 0; guard < 4096 && s.current != 0; ++guard) {
      uint32_t level = 0;
      uint8_t* job = translate(as, s.current, 64, &level);
      if (!job) return fault(js, s.current, level);
      const uint32_t type = (load32(job + 16) >> 1) & 0x7F;
      const uint64_t next = load64(job + 24);
      if (type == 0 || type > 10) return end_chain(js, mbr::exception::kJobConfigFault, true);
      // The descriptors a graphics job starts from (Draw @64 in compute / vertex jobs, @128 in tiler jobs: State @+56, Thread Storage @+112).
      struct Pointer {
        uint64_t va;
        uint32_t bytes;
      };
      Pointer needed[3] = {};
      uint32_t count = 0;
      if (type == 4 || type == 5 || type == 7) {
        uint8_t* whole = translate(as, s.current, type == 7 ? 256 : 192, &level);
        if (!whole) return fault(js, s.current, level);
        const uint32_t draw = type == 7 ? 128 : 64;
        needed[count++] = {load64(job + draw + 56), 64};
        needed[count++] = {load64(job + draw + 112), 32};
        if (type == 7) needed[count++] = {load64(job + 72), 192};
      } else if (type == 9) {
        needed[count++] = {load64(job + 40) & ~uint64_t{63}, 128};
      }
      for (uint32_t k = 0; k < count; ++k) {
        if (!translate(as, needed[k].va, needed[k].bytes, &level)) return fault(js, needed[k].va, level);
      }
      walked.push_back(Walked{js, as, s.current, type});
      if (type == 2) {
        const uint64_t target = load64(job + 32);
        const uint32_t kind = load32(job + 40);
        const uint64_t immediate = load64(job + 48);
        static constexpr uint32_t kWidth[8] = {0, 8, 8, 8, 1, 2, 4, 8};
        if (kind == 0 || kind > 7) return end_chain(js, mbr::exception::kJobConfigFault, true);
        uint8_t* p = translate(as, target, kWidth[kind], &level);
        if (!p) return fault(js, target, level);
        uint64_t value = kind == 3 ? 0 : kind == 1 || kind == 2 ? gpu_.time.now_us() : immediate;
        memcpy(p, &value, kWidth[kind]);
      } else if (type == 3) {
        ++cache_flush_jobs;
      }
      const uint32_t done = mbr::exception::kDone;
      memcpy(job, &done, 4);
      ++jobs_run;
      s.current = next;
    }
    return end_chain(js, mbr::exception::kDone, false);
  }

  void as_command(uint32_t as, uint32_t cmd) {
    int line = -1;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      for (uint32_t js = 0; js < 3; ++js) {
        Slot& s = slots_[js];
        if (!s.active || as_of(js) != as) continue;
        if (cmd == mbr::kAsCommandUpdate && (gpu_.as_state[as].transcfg & 0xF) == mbr::kAsTranscfgAdrmodeUnmapped) {
          // The address space went away under the chain (stalled, or about to retry after the flush that preceded the disable).
          line = end_chain(js, static_cast<uint32_t>(gpu_.regs.peek(mbr::as(as, mbr::kAsFaultstatus)) & 0xFF), true);
        } else if (s.stalled && (cmd == mbr::kAsCommandFlushPt || cmd == mbr::kAsCommandFlushMem || cmd == mbr::kAsCommandUnlock)) {
          s.stalled = false;
          schedule(js);
        }
      }
    }
    if (line >= 0 && raise) raise(static_cast<uint32_t>(line));
  }

  void reset() {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint32_t js = 0; js < 3; ++js) {
      Slot& s = slots_[js];
      const uint64_t generation = s.generation + 1;
      s = Slot();
      s.generation = generation;
      gpu_.regs.poke(mbr::js(js, mbr::kJsCommandNext), 0);
      gpu_.regs.poke(mbr::js(js, mbr::kJsStatus), 0);
    }
    gpu_.regs.poke(mbr::kJobIntRawstat, 0);
    gpu_.regs.poke(mbr::kMmuIntRawstat, 0);
    gpu_.regs.poke(mbr::kJobIntJsState, 0);
  }

  FakeMaliBifrostGpu& gpu_;
  DmaArena& arena_;
  std::mutex mutex_;
  Slot slots_[3];
  uint32_t live_state_ = 0;
};

}  // namespace drivertest

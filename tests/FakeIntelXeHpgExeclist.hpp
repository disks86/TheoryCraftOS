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

// Host tests only: the direct execlist port of each engine of the board model (docs/Hardware/Intel/XeHPG.md 10.3) with the context
// status buffer of version 12.50 and later (MemoryAndSubmission.md 10.3.4), for the default-context recording of 7.1 step 18 (10.2).
//
// A write of 1 to EXECLIST_CONTROL (base + 0x550) loads the descriptor in the submission queue (base + 0x510 / 0x514). The model then
// runs the context at once:
//  - the context image is found through the GGTT model (the descriptor's bits 31:12), its register state (page 1) parsed for the LRI
//    table, RING_START / RING_HEAD / RING_TAIL read from it;
//  - the ring is walked from HEAD to TAIL; MI_BATCH_BUFFER_START runs the batch it names (GGTT); every MI_LOAD_REGISTER_IMM of the
//    batch is logged; other commands are skipped by their length;
//  - the context is saved: RING_HEAD = TAIL in the image, and the registers the batch loaded are written as (offset, value) pairs from
//    dword 0x300 of the register-state page, where the model keeps the engine state the real hardware saves in a layout of its own;
//  - two CSB entries are written into the engine's status page (RING_HWS_PGA, base + 0x80): the promotion (idle to active, a new
//    queue: high dword bit 1 with "switched away from none", bits 25:10 all ones) and the completion (switch detail 0, high dword the
//    software context ID << 10), each at the next of the 12 entries, the write pointer in dword 0x2F.
//
// Assumptions: one element per submission (the unit submits one context at a time, 10.3); the model does not run MI_LOAD_REGISTER_REG,
// MI_MATH or 3D state (they are skipped); `silent` engines never answer (the GPU hung); `preempt` engines report the context switched
// out with a non-zero switch detail (not complete).
//
// With `gpu` set (FakeIntelXeHpgGpu.hpp) the ring is executed by that command-streamer model instead (PPGTT from PDP0, the ring size
// from RING_CTL); a context that hangs there is promoted but never switched out (no completion entry), as a hung engine would be, and
// its HEAD stays at the command that hung. Without `gpu` the LRI-only walk above runs.
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <utility>
#include <vector>
#include "FakeIntelXeHpgGpu.hpp"
#include "RegisterModel.hpp"

namespace xehpgtest {

class FakeXeHpgExeclists {
 public:
  struct EngineLog {
    std::vector<uint64_t> descriptors;                    // every descriptor loaded, in order
    std::vector<std::pair<uint32_t, uint32_t>> loads;     // every MI_LOAD_REGISTER_IMM pair the batches ran
    uint32_t batches = 0;                                 // MI_BATCH_BUFFER_START commands run
    std::vector<std::vector<uint32_t>> saved;             // per load: the register-state page as saved (what a template copies)
  };

  FakeXeHpgExeclists(drivertest::RegisterModel& regs, drivertest::RegisterModel& gtt) : regs_(regs), gtt_(gtt) {}

  // `base` is the engine's offset in BAR 0, `gt_base` its MMIO base within its GT (the offsets the context image holds).
  void install(uint32_t base, uint32_t gt_base) {
    std::unique_ptr<Engine>& slot = engines_[base];
    slot = std::make_unique<Engine>();
    slot->base = base;
    slot->gt_base = gt_base;
    Engine* e = slot.get();
    regs_.define(base + 0x550).on_write([this, e](uint64_t v) {
      if ((v & 1u) != 0) load(*e);
    });
  }

  EngineLog* log(uint32_t base) {
    auto found = engines_.find(base);
    return found == engines_.end() ? nullptr : &found->second->log;
  }
  void set_silent(uint32_t base, bool silent) {
    if (auto found = engines_.find(base); found != engines_.end()) found->second->silent = silent;
  }
  void set_preempt(uint32_t base, bool preempt) {
    if (auto found = engines_.find(base); found != engines_.end()) found->second->preempt = preempt;
  }
  FakeXeHpgGpu* gpu = nullptr;

  uint32_t submissions() const {
    uint32_t n = 0;
    for (const auto& [base, e] : engines_) n += static_cast<uint32_t>(e->log.descriptors.size());
    return n;
  }

  static constexpr uint32_t kSavedPairsDword = 0x300;

 private:
  struct Engine {
    uint32_t base = 0, gt_base = 0;
    bool silent = false, preempt = false;
    EngineLog log;
  };

  // The CPU address behind a GGTT address (bus addresses are host addresses in the tests); null for an entry that is not present.
  uint32_t* word(uint64_t ggtt) const {
    const uint64_t entry = gtt_.peek((ggtt >> 12) * 8);
    if ((entry & 1u) == 0) return nullptr;
    const uint64_t address = (entry & 0x0000FFFFFFFFF000ull) + (ggtt & 0xFFC);
    return reinterpret_cast<uint32_t*>(address);   // test-only: DmaArena memory, dword aligned
  }

  void load(Engine& e) {
    const uint64_t descriptor = regs_.peek(e.base + 0x510) | (regs_.peek(e.base + 0x514) << 32);
    e.log.descriptors.push_back(descriptor);
    if (e.silent) return;
    const uint64_t image = descriptor & 0xFFFFF000u;
    const uint64_t state = image + 4096;
    // The LRI table: register offset (engine-relative) -> the dword of its value.
    std::map<uint32_t, uint32_t> table;
    for (uint32_t i = 0; i < 1024;) {
      uint32_t* h = word(state + 4 * i);
      if (!h) return;
      if (*h == 0) { ++i; continue; }
      if ((*h >> 23) != 0x22) break;
      const uint32_t n = ((*h & 0xFF) + 1) / 2;
      for (uint32_t k = 0; k < n && i + 2 + 2 * k < 1024; ++k) {
        const uint32_t* offset = word(state + 4 * (i + 1 + 2 * k));
        if (!offset) continue;
        // MI_LRI_LRM_CS_MMIO (bit 19): the offsets are relative to the engine that runs the image, so an image made from another engine's
        // default (the default context is kept per class, 10.4.4) names that engine's registers and the hardware remaps them.
        uint32_t reg = *offset - e.gt_base;
        if ((*h & (1u << 19)) != 0 && is_engine_base(*offset & ~0xFFFu)) reg = *offset & 0xFFFu;
        table[reg] = i + 2 + 2 * k;
      }
      i += 1 + 2 * n;
    }
    auto value = [&](uint32_t reg) -> uint32_t* {
      auto found = table.find(reg);
      return found == table.end() ? nullptr : word(state + 4 * found->second);
    };
    uint32_t* start = value(0x38);
    uint32_t* head = value(0x34);
    uint32_t* tail = value(0x30);
    if (!start || !head || !tail) return;
    if (gpu) {
      uint32_t* ctl = value(0x3c);
      uint32_t* pdp_low = value(0x270);
      uint32_t* pdp_high = value(0x274);
      FakeXeHpgGpu::Context c;
      c.engine = e.base;
      c.pphwsp = image;
      c.pml4 = (pdp_low && pdp_high) ? (uint64_t{*pdp_high} << 32) | *pdp_low : 0;
      c.ring = *start & 0xFFFFF000u;
      c.ring_bytes = ctl ? ((((*ctl >> 12) & 0x1FF) + 1) * 4096) : 4096;
      uint32_t h = *head & 0x1FFFFC;
      const bool done = gpu->run_ring(c, &h, *tail & 0x1FFFFC);
      *head = (*head & ~0x1FFFFCu) | h;
      const uint32_t id = static_cast<uint32_t>(descriptor >> 39) & 0xFFFF;
      csb(e, 0, (0xFFFFu << 10) | 2u);
      if (!done) return;   // hung: running for ever
      csb(e, e.preempt ? 1u : 0u, id << 10);
      return;
    }
    std::vector<std::pair<uint32_t, uint32_t>> loaded;
    for (uint32_t at = *head & 0x1FFFFC; at < (*tail & 0x1FFFFC);) {
      const uint32_t* h = word(*start + at);
      if (!h) return;
      if (*h == 0) { at += 4; continue; }
      const uint32_t length = ((*h & 0xFF) + 2) * 4;
      if ((*h >> 23) == 0x31) {   // MI_BATCH_BUFFER_START
        const uint32_t* low = word(*start + at + 4);
        const uint32_t* high = word(*start + at + 8);
        if (!low || !high) return;
        run_batch(e, (uint64_t{*high & 0xFFFF} << 32) | *low, &loaded);
      }
      at += length;
    }
    // The save: HEAD caught up with TAIL, the loaded registers kept.
    *head = *tail & 0x1FFFFC;
    for (uint32_t k = 0; k < loaded.size() && kSavedPairsDword + 2 * k + 1 < 1024; ++k) {
      uint32_t* a = word(state + 4 * (kSavedPairsDword + 2 * k));
      uint32_t* b = word(state + 4 * (kSavedPairsDword + 2 * k + 1));
      if (a && b) {
        *a = loaded[k].first;
        *b = loaded[k].second;
      }
    }
    std::vector<uint32_t>& saved = e.log.saved.emplace_back();
    for (uint32_t i = 1024; i < 2 * 1024; ++i) {
      const uint32_t* w = word(image + 4 * i);
      saved.push_back(w ? *w : 0);
    }
    const uint32_t software_id = static_cast<uint32_t>(descriptor >> 39) & 0xFFFF;
    csb(e, 0, (0xFFFFu << 10) | 2u);
    csb(e, e.preempt ? 1u : 0u, software_id << 10);
  }

  void run_batch(Engine& e, uint64_t batch, std::vector<std::pair<uint32_t, uint32_t>>* loaded) {
    ++e.log.batches;
    for (uint32_t i = 0; i < 16 * 1024;) {
      const uint32_t* h = word(batch + 4 * i);
      if (!h) return;
      const uint32_t header = *h;
      if (header == 0) { ++i; continue; }
      if ((header >> 23) == 0x0A) return;   // MI_BATCH_BUFFER_END
      const uint32_t type = header >> 29;
      const uint32_t opcode = (header >> 23) & 0x3F;
      const uint32_t length = (type == 0 && opcode < 0x10) ? 1 : (header & 0xFF) + 2;
      if (type == 0 && opcode == 0x22) {   // MI_LOAD_REGISTER_IMM
        for (uint32_t k = 0; k + 1 < length - 1; k += 2) {
          const uint32_t* offset = word(batch + 4 * (i + 1 + k));
          const uint32_t* v = word(batch + 4 * (i + 2 + k));
          if (offset && v) {
            e.log.loads.emplace_back(*offset, *v);
            loaded->emplace_back(*offset, *v);
          }
        }
      }
      i += length;
    }
  }

  bool is_engine_base(uint32_t base) const {
    for (const auto& [key, e] : engines_)
      if (e->gt_base == base) return true;
    return false;
  }

  void csb(Engine& e, uint32_t low, uint32_t high) {
    uint32_t* page = word(regs_.peek(e.base + 0x80) & 0xFFFFF000u);
    if (!page) return;
    const uint32_t next = (page[0x2F] + 1) % 12;
    page[0x10 + 2 * next] = low;
    page[0x10 + 2 * next + 1] = high;
    __atomic_store_n(&page[0x2F], next, __ATOMIC_RELEASE);
  }

  drivertest::RegisterModel& regs_;
  drivertest::RegisterModel& gtt_;
  std::map<uint32_t, std::unique_ptr<Engine>> engines_;
};

}  // namespace xehpgtest

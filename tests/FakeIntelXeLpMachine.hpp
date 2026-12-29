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

// Host tests only: a whole Xe-LP GPU for the bring-up of docs/Hardware/Intel/Gen12XeLP.md 7.1, written from the document and not from
// the driver. It is the GT register model of FakeIntelXeLpGt.hpp with, on top:
//  - the configuration registers 7.1 step 4 reads (GMCH control GGMS 1: 2 MiB of entries, 1 GiB of GGTT; GMS 2; BDSM), as a small
//    register space, and the GGTT half of BAR 0 (FakeIntelMemGtt, 8-byte entries);
//  - the fuses (7.2): one slice, six DSS, VCS0 and VCS2, VECS0;
//  - every present engine's registers (7.3: the masked RING_MODE, MI_MODE, CMD_CCTL and CONTEXT_STATUS_PTR; HWS_PGA, EIR, EMR, ESR,
//    the whitelist), with MI_MODE reading "idle" (bit 9) so a stop (15.4) ends at once;
//  - the resets of 15.4 and 15.5: RESET_CTL answers a request with "ready", GDRST clears itself, the SFC forced locks acknowledge;
//  - the PCODE mailbox (6.4 and 15.3): command 0x7e (DG1 initialisation status) reads 1 while `pcode_ready`, 0x1a reads RPe 10, 0x08
//    takes a ring table row, 0x0c reads 0;
//  - RPS (15.3): RP_STATE_CAP 0x145998 = RP0 22, RP1 12, RPn 6; FREQ_INFO_REC 0x145ef0 = 12; CTC_MODE 0xa26c = 0 and RPM_CONFIG0
//    0xd00 = 19.2 MHz;
//  - DG1 (4.1): GSMBASE and DSMBASE at the top of a 4 GiB BAR 2;
//  - execution (10.3, 10.4, 12.0): writing EXECLIST_CONTROL (base + 0x550) bit 0 loads the descriptor in EXECLIST_SQ_CONTENTS port 0
//    (base + 0x510). The model follows the descriptor's GGTT address through the GGTT window to the context image, checks the image is
//    in device memory, sets the ring head to the tail in the register state (the ring has run), and writes two CSB entries to the status
//    page HWS_PGA points at: the promotion (low bit 0 set, switched-away ID 0x7ff) and the completion (switched-away ID = the descriptor's
//    software ID, switched-to 0x7ff idle), with the write pointer (dword 0x2f) following. `hang` stops after the promotion; `preempted`
//    reports detail 5 (preempted) instead of a completion. Each run keeps the ring's dwords from RING_START (register state after base +
//    0x38) up to the tail, and when the ring starts a batch (MI_BATCH_BUFFER_START, 0x18800001 with a 48-bit address) the batch's dwords
//    up to its MI_BATCH_BUFFER_END, with whether the start was a PPGTT one (bit 8);
//  - the breadcrumb: an MI_STORE_DWORD_IMM to a GGTT address in the ring is carried out (not when `hang` or `preempted`);
//  - run_context(): the same run for the GuC model (FakeIntelXeLpGuc.hpp), without the CSB;
//  - `on_batch` (optional): called with the engine base and the batch's dwords when a run starts a batch, before the completion is
//    posted (a test's model of what the batch does, PXP's KCR_SIP for example).
//
// Assumptions (readings of the document, not measurements): the context image's register state starts one page after the image start
// (10.4.1); RING_HEAD is the value after the register offset base + 0x34 in that state, RING_TAIL after base + 0x30; the bus address
// a DmaBuffer reports is its host address (DmaMemory.hpp on the host), so a GGTT entry's page address is a host pointer.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelMemRig.hpp"
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

namespace drivertest {

struct FakeIntelXeLpMachine {
  static constexpr uint32_t kRender = 0x2000, kBlitter = 0x22000, kVcs0 = 0x1c0000, kVcs2 = 0x1d0000, kVecs0 = 0x1c8000;
  static constexpr uint32_t kEngines[] = {kRender, kBlitter, kVcs0, kVcs2, kVecs0};
  static constexpr uint32_t kGdrst = 0x941c;
  static constexpr uint64_t kGgttEntries = 256 * 1024;
  static constexpr uint64_t kMiB = 1ull << 20, kGiB = 1ull << 30;
  static constexpr uint32_t kGmchControl = 0x50, kBdsmLow = 0xc0, kBdsmHigh = 0xc4;
  static constexpr uint32_t kGsmBase = 0x108100, kDsmBase = 0x1080c0;

  explicit FakeIntelXeLpMachine(hardware::intel_mem::Platform platform, uint64_t arena_bytes = 48ull << 20)
      : gt(platform), regs(gt.regs), gtt(kGgttEntries, 8), config("config", 256), arena(arena_bytes),
        dg1(platform == hardware::intel_mem::Platform::Dg1) {
    config.define(kGmchControl).width(2).reset_value((2u << 8) | (1u << 6));
    config.define(kBdsmLow).reset_value(0x7b800001u);
    config.define(kBdsmHigh).reset_value(0);
    gt.set_fuses(0x0, 0x00, 0x1, 0x3f, 0x000A);   // six DSS; VCS1 and VCS3 fused off (VCS0, VCS2, VECS0 present)
    if (dg1) {
      const uint64_t gsm = bar2_bytes - 8 * kMiB, dsm = bar2_bytes - 72 * kMiB;
      regs.poke(kGsmBase, static_cast<uint32_t>(gsm));
      regs.poke(kGsmBase + 4, static_cast<uint32_t>(gsm >> 32));
      regs.poke(kDsmBase, static_cast<uint32_t>(dsm));
      regs.poke(kDsmBase + 4, static_cast<uint32_t>(dsm >> 32));
    }
    define_mailbox();
    define_rps();
    define_reset();
    for (uint32_t base : kEngines) define_engine(base);
  }

  // ------------------------------------------------------------------ state a test sets
  bool pcode_ready = true;
  bool hang = false;
  bool preempted = false;
  bool reset_ready = true;
  std::function<void(uint32_t, const std::vector<uint32_t>&)> on_batch;
  uint64_t bar2_bytes = 4 * kGiB;

  // ------------------------------------------------------------------ what a test reads
  struct Run {
    uint32_t engine;          // the engine base
    uint64_t descriptor;
    bool restore_inhibit;     // CTX_CONTEXT_CONTROL had restore inhibit set
    bool in_device_memory;
    uint32_t tail;            // the ring tail the context carried
    std::vector<uint32_t> ring;    // the ring's dwords up to the tail
    std::vector<uint32_t> batch;   // the batch the ring started, up to and with its MI_BATCH_BUFFER_END
    bool batch_ppgtt = false;
  };
  std::vector<Run> runs() {
    std::lock_guard<std::mutex> g(m_);
    return runs_;
  }
  uint32_t gdrst_writes() {
    std::lock_guard<std::mutex> g(m_);
    return gdrst_seen_;
  }
  std::vector<uint32_t> ring_table() {
    std::lock_guard<std::mutex> g(m_);
    return ring_;
  }
  // Leaves `engine` looking busy, as a previous owner might (7.1 step 5): ring valid with head != tail.
  void leave_running(uint32_t base) {
    regs.poke(base + 0x3c, 0x1u);
    regs.poke(base + 0x34, 0x100u);
    regs.poke(base + 0x30, 0x200u);
  }
  // A host pointer for a GGTT address, or null when the entry is not present or not in device memory.
  uint8_t* host_of(uint64_t ggtt, uint64_t bytes) {
    const uint64_t index = ggtt >> 12;
    if (index >= kGgttEntries) return nullptr;
    const uint64_t entry = gtt.entry(index);
    if ((entry & 1u) == 0) return nullptr;
    const uint64_t address = (entry & 0x3FFFFFFFF000ull) + (ggtt & 0xFFF);
    if (!arena.device_range_ok(address, bytes)) return nullptr;
    return reinterpret_cast<uint8_t*>(address);
  }

  FakeIntelXeLpGt gt;
  RegisterModel& regs;
  FakeIntelMemGtt gtt;
  RegisterModel config;
  DmaArena arena;
  const bool dg1;

 private:
  void define_mailbox() {
    using hardware::intel_mem::IntelMemPcode;
    regs.define(IntelMemPcode::kData0);
    regs.define(IntelMemPcode::kData1);
    regs.define(IntelMemPcode::kMailbox).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0) return;
      const uint32_t command = static_cast<uint32_t>(v) & 0xFFu;
      if (command == 0x7e) regs.poke(IntelMemPcode::kData0, pcode_ready ? 1u : 0u);
      if (command == 0x1a) regs.poke(IntelMemPcode::kData0, 0x0a00u);
      if (command == 0x08) {
        std::lock_guard<std::mutex> g(m_);
        ring_.push_back(static_cast<uint32_t>(regs.peek(IntelMemPcode::kData0)));
      }
      if (command == 0x0c) regs.poke(IntelMemPcode::kData0, 0);
      regs.poke(IntelMemPcode::kMailbox, 0);
    });
  }
  void define_rps() {
    gt.plain(0x145998, 0x00060c16u);
    gt.plain(0x145ef0, 0x00000c00u);
    gt.plain(0xa26c, 0);
    gt.plain(0xd00, 0);
  }
  void define_reset() {
    regs.define(kGdrst).on_write([this](uint64_t) {
      {
        std::lock_guard<std::mutex> g(m_);
        ++gdrst_seen_;
      }
      regs.poke(kGdrst, 0);
    });
    for (uint32_t base : {kVcs0, kVcs2}) {
      gt.plain(base + 0x890, 0);
      gt.plain(base + 0x2914, 0);
      regs.define(base + 0x88c).on_write([this, base](uint64_t v) {
        if (v & 1u) regs.poke(base + 0x890, regs.peek(base + 0x890) | 2u);
      });
    }
    gt.plain(kVecs0 + 0x2014, 0);
    gt.plain(kVecs0 + 0x2018, 0);
    regs.define(kVecs0 + 0x201c).on_write([this](uint64_t v) { regs.poke(kVecs0 + 0x2018, (v & 1u) ? 1u : 0u); });
    for (uint32_t msg : {0x8000u, 0x8004u, 0x800cu, 0x8010u, 0x80c0u}) gt.plain(msg, 0);
  }
  void define_engine(uint32_t base) {
    gt.masked(base + 0x29c);          // RING_MODE
    gt.masked(base + 0x9c, 0x200);    // MI_MODE: idle
    gt.masked(base + 0xc4);           // CMD_CCTL
    gt.masked(base + 0x3a0);          // CONTEXT_STATUS_PTR
    gt.plain(base + 0x80);            // HWS_PGA
    gt.plain(base + 0x98);
    gt.plain(base + 0xa8, 0xFFFFFFFFu);
    regs.define(base + 0xb0).write_one_to_clear(0xFFFFFFFFu);
    gt.plain(base + 0xb4);
    gt.plain(base + 0xb8);
    for (uint32_t i = 0; i < 12; ++i) gt.plain(base + 0x4d0 + 4 * i);
    for (uint32_t i = 0; i < 4; ++i) gt.plain(base + 0x510 + 4 * i);
    const uint32_t ctl = base + 0xd0;   // RESET_CTL
    regs.define(ctl).on_write([this, ctl](uint64_t v) {
      if (v == 0x00010001u) regs.poke(ctl, reset_ready ? 0x3u : 0x1u);
      if (v == 0x00010000u) regs.poke(ctl, 0);
    });
    regs.define(base + 0x550).on_write([this, base](uint64_t v) {
      if (v & 1u) execute(base);
    });
  }

  static int32_t slot_after(const uint32_t* state, uint32_t dwords, uint32_t offset) {
    for (uint32_t i = 0; i + 1 < dwords; ++i)
      if (state[i] == offset) return static_cast<int32_t>(i + 1);
    return -1;
  }

  void post(uint32_t* page, uint32_t low, uint32_t high) {
    const uint32_t write = (page[0x2f] + 1) % 12;
    page[0x10 + 2 * write] = low;
    page[0x10 + 2 * write + 1] = high;
    page[0x2f] = write;
  }

  void read_ring(uint64_t ring_ggtt, Run& run) {
    const uint8_t* ring = host_of(ring_ggtt, run.tail);
    if (!ring || run.tail == 0) return;
    run.ring.resize(run.tail / 4);
    memcpy(run.ring.data(), ring, run.tail);
    if (run.ring.size() < 3 || (run.ring[0] & ~0x100u) != 0x18800001u) return;
    run.batch_ppgtt = (run.ring[0] & 0x100u) != 0;
    const uint64_t address = run.ring[1] | (uint64_t{run.ring[2] & 0xFFFFu} << 32);
    for (uint32_t i = 0; i < 4096; ++i) {
      const uint8_t* word = host_of(address + 4ull * i, 4);
      if (!word) return;
      uint32_t value;
      memcpy(&value, word, 4);
      run.batch.push_back(value);
      if (value == 0x05000000u) return;
    }
  }

  // The commands of the ring this model carries out: MI_STORE_DWORD_IMM with the GGTT bit (0x10400002: address low, high, value), the
  // breadcrumb a context under GuC submission ends with. Every other command is skipped by its length (MI commands below opcode 0x10 are
  // one dword, the rest and every 3D command carry their length in bits 7:0 plus 2).
  void run_stores(const std::vector<uint32_t>& ring) {
    for (size_t i = 0; i < ring.size();) {
      const uint32_t dw = ring[i];
      if (dw == 0x10400002u && i + 3 < ring.size()) {
        const uint64_t address = ring[i + 1] | (uint64_t{ring[i + 2] & 0xFFFFu} << 32);
        if (uint8_t* word = host_of(address, 4)) memcpy(word, &ring[i + 3], 4);
        i += 4;
        continue;
      }
      const uint32_t type = dw >> 29, opcode = (dw >> 23) & 0x3Fu;
      i += (type == 0 && opcode < 0x10) ? 1 : (dw & 0xFFu) + 2;
    }
  }

  void execute(uint32_t base) {
    const uint64_t descriptor = regs.peek(base + 0x510) | (regs.peek(base + 0x514) << 32);
    run_context(base, descriptor, true);
  }

 public:
  // Runs the context `descriptor` on the engine at `base`: the ring runs to its tail (with its breadcrumb stores, unless `hang`), the
  // run is recorded, and with `post_csb` the CSB entries of an execlist submission are written. The GuC model calls it with `post_csb`
  // false: under GuC submission the host sees no CSB.
  void run_context(uint32_t base, uint64_t descriptor, bool post_csb) {
    const uint64_t image = descriptor & 0xFFFFF000ull;
    const uint32_t sw_id = static_cast<uint32_t>(descriptor >> 37) & 0x7FFu;
    Run run{base, descriptor, false, false, 0, {}, {}, false};
    uint8_t* state_bytes = host_of(image + 4096, 4096);
    run.in_device_memory = state_bytes != nullptr && host_of(image, 4096) != nullptr;
    if (state_bytes) {
      uint32_t state[1024];
      memcpy(state, state_bytes, sizeof state);
      const int32_t control = slot_after(state, 64, base + 0x244);
      run.restore_inhibit = control >= 0 && (state[control] & 1u) && (state[control] & (1u << 16));
      const int32_t head = slot_after(state, 64, base + 0x34);
      const int32_t tail = slot_after(state, 64, base + 0x30);
      if (head >= 0 && tail >= 0) {
        run.tail = state[tail];
        state[head] = state[tail];   // the ring ran to its tail
      }
      const int32_t start = slot_after(state, 64, base + 0x38);
      if (start >= 0 && run.tail % 4 == 0 && run.tail <= 4096) read_ring(state[start] & ~0xFFFu, run);

      memcpy(state_bytes, state, sizeof state);
    }
    if (!run.batch.empty() && on_batch) on_batch(base, run.batch);
    if (!hang && !preempted) run_stores(run.ring);
    {
      std::lock_guard<std::mutex> g(m_);
      runs_.push_back(run);
    }
    if (!post_csb) return;
    uint8_t* page_bytes = host_of(regs.peek(base + 0x80) & ~0xFFFull, 4096);
    if (!page_bytes) return;
    uint32_t page[1024];
    memcpy(page, page_bytes, sizeof page);
    post(page, 1u | (sw_id << 15), 0x7FFu << 15);                                       // promoted from idle
    if (preempted) post(page, 0x7FFu << 15, 5u | (sw_id << 15));                       // switched away: preempted
    else if (!hang) post(page, 0x7FFu << 15, sw_id << 15);                             // completed, idle after it
    memcpy(page_bytes, page, sizeof page);
  }

 private:
  std::mutex m_;
  std::vector<Run> runs_;
  std::vector<uint32_t> ring_;
  uint32_t gdrst_seen_ = 0;
};

}  // namespace drivertest

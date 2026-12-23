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

// Host tests only: a model of a Mali Midgard GPU's register window, written from docs/Hardware/Arm/MaliMidgard.md and its Registers companion
// (not from the driver), on drivertest::RegisterModel. It covers the GPU control block (identification and feature registers, the GPU
// interrupt, GPU_COMMAND with soft and hard reset, the cycle counter and cache cleans), the power controller (PWRON/PWROFF/READY/PWRTRANS of
// shader cores, tiler and L2) and the MMU (the MMU interrupt registers, the address-space commands with their lock regions, and a page-table
// walker over the Mali LPAE format in DmaArena memory) and the three job slots (current and NEXT chains, the job interrupt, JS_STATE, stops;
// the test decides when a chain completes and with which status).
//
// Assumptions of this model (each a reading of the document, not a measured fact):
//   - A soft or hard reset completes reset_delay_us after GPU_COMMAND (0: at once), clears every READY bitmap, the job and MMU interrupt masks
//     and every address-space register, stops the cycle counter, and sets GPU_IRQ_RAWSTAT bit 8. GPU_IRQ_MASK survives the reset: kbase unmasks
//     RESET_COMPLETED before the reset and waits for that interrupt (section 7 step 3), which only works if the mask is kept.
//   - A power-on request completes power_delay_us later (READY |= request AND PRESENT), a power-off at once (READY &= ~request) unless a
//     PWRTRANS bitmap is told to stay busy. Shader cores or the tiler powered while the L2 is not ready are a violation (7 step 8 order).
//   - On a part without PWRON_DURING_PWROFF_TRANS (v4) a PWRON write while that block's PWRTRANS is non-zero is a violation (15.2).
//   - AS commands: FLUSH_PT and FLUSH_MEM need a LOCK since the last command on the AS (9.4); a command written while AS_STATUS is active is
//     a violation; UPDATE loads TRANSTAB and MEMATTR into the walker. AS_TRANSCFG and the other Bifrost-only registers must not be touched.
//   - The walker: ADRMODE 3 walks four levels of 512 entries from TRANSTAB[39:12]; 0b11 is a table at levels 0 to 2, 0b01 a block at level 2
//     or a page at level 3; anything else (0b11 at level 3, a level-1 block, an invalid entry) is a translation fault 0xC0 + level. ADRMODE 0
//     faults every access. Read and write permissions are bits 6 and 7; execute-never bits 54:53.
//   - Performance counters (15.4, Counters companion): PRFCNT_SAMPLE in manual mode (PRFCNT_CONFIG mode 1) produces a dump "in the L2"
//     and raises PRFCNT_SAMPLE_COMPLETED; the dump reaches memory (at PRFCNT_BASE, translated through the AS of PRFCNT_CONFIG[7:4]) only at
//     the next CLEAN_CACHES / CLEAN_INV_CACHES. The dump has the block order of the companion (v5: job manager, tiler, one memory block per
//     L2 slice, one shader-core block per position up to the highest SHADER_PRESENT bit; v4: eight blocks per core group). Every block's
//     header word 2 is its enable register's low 16 bits; an enabled counter n of block b reads (b << 8) | n, a disabled one 0; reserved
//     blocks read 0. With issue 8186 (T600 r0p0_15dev0, GPU_ID 0x69560001) a non-zero PRFCNT_TILER_EN while PRFCNT_CONFIG is 0 is a violation.
//   - Job slots (10.1, 10.2, 10.4, 14.2): JS_COMMAND_NEXT = START queues the NEXT registers (reads 1 while queued); an idle slot takes the
//     chain at once: HEAD/AFFINITY/CONFIG become the current chain's, JS_STATUS reads 0x08 ACTIVE, and JS_HEAD_NEXT reads 0 from then on
//     (the "taken" test the driver makes after a NOP; kbase's eviction check, not stated by the document). START while a chain is queued,
//     or a NEXT register written while one is queued, is a violation. complete() ends the current chain: DONE sets JOB_IRQ_RAWSTAT bit j
//     and the slot takes its NEXT chain at once; a failure (any other code) sets bit 16 + j, JS_STATUS = the code, and the slot takes no
//     NEXT chain until bit 16 + j is cleared (the document's NOP-then-restart after a failure implies it). JOB_IRQ_JS_STATE is live (bit j:
//     a current chain, bit 16 + j: a queued one). SOFT_STOP stops the current chain at once with STOPPED and JS_TAIL = head + tail_step
//     (unless soft_stop_ignored); HARD_STOP with TERMINATED. SOFT_STOP_n/HARD_STOP_n (v5 only; a violation on v4) act only when the
//     current chain's JOB_CHAIN_FLAG is n. JS_XAFFINITY_NEXT must not be written. With slot2_exclusive (8987), a chain on slot 2 at the same
//     time as one on slot 0 or 1 is a violation. lose_done_irq[j] (10883): the next completion raises no DONE bit and the promoted chain
//     shows JS_STATUS 0. A reset drops every chain.
#pragma once
#include <stdint.h>
#include <algorithm>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

struct FakeMaliMidgardConfig {
  uint32_t gpu_id = 0x08602000;             // T860 r2p0
  uint32_t l2_features = 0x07120206;        // 64-byte lines, 2 ways, 256 KiB, 128-bit bus
  uint32_t core_features = 0;
  uint32_t tiler_features = 0x0809;         // 512-byte bins, 8 levels
  uint32_t mem_features = 0x1;
  uint32_t mmu_features = 0x2830;           // 48 VA bits, 40 PA bits
  uint32_t as_present = 0xFF, js_present = 0x7;
  uint32_t js_features[3] = {0x206, 0xB6, 0x16};   // slot 0: null, write value, fragment; 1: + compute, vertex, tiler; 2: + compute
  uint32_t thread_max_threads = 256, thread_max_workgroup_size = 256, thread_max_barrier_size = 256, thread_features = 0x0A040400;
  uint32_t texture_features[4] = {0x00FE001E, 0x0000FFFF, 0x9F81FFFF, 0};
  uint64_t shader_present = 0xF, tiler_present = 0x1, l2_present = 0x1;
  bool pwron_during_pwroff = true;          // v5 (PWRON_DURING_PWROFF_TRANS); false: v4
};

class FakeMaliMidgardGpu {
 public:
  using Config = FakeMaliMidgardConfig;

  // Failure switches.
  bool soft_reset_works = true;
  bool hard_reset_works = true;
  uint64_t reset_delay_us = 0;
  uint64_t power_delay_us = 0;
  bool l2_never_ready = false, shaders_never_ready = false, tiler_never_ready = false;
  bool shader_pwrtrans_stuck = false, tiler_pwrtrans_stuck = false, l2_pwrtrans_stuck = false;
  bool as_stuck = false;   // AS_STATUS reads active for ever
  bool prfcnt_sample_works = true;   // false: PRFCNT_SAMPLE never raises PRFCNT_SAMPLE_COMPLETED
  bool clean_works = true;           // false: CLEAN_CACHES never raises CLEAN_CACHES_COMPLETED
  bool soft_stop_ignored[3] = {};    // a soft stop on this slot has no effect (9435: it waits for the compute endpoint)
  bool hard_stop_ignored[3] = {};    // a hard stop on this slot has no effect (a hung slot)
  bool lose_done_irq[3] = {};        // 10883: the next DONE of the slot raises no interrupt
  bool slot2_exclusive = false;      // 8987: slot 2 must never run with slots 0 or 1
  uint64_t tail_step = 0x40;         // JS_TAIL of a soft-stopped chain = its head + tail_step

  RegisterModel regs;

  FakeMaliMidgardGpu(FakeDriverTime& time, DmaArena* memory = nullptr, EventLog* log = nullptr, Config config = Config())
      : regs("gpu", 0x4000, log), time_(time), memory_(memory), config_(config) {
    namespace r = hardware::mali_midgard::reg;
    regs.define(r::kGpuId).reset_value(config.gpu_id).read_only();
    regs.define(r::kL2Features).reset_value(config.l2_features).read_only();
    regs.define(r::kSuspendSize).reset_value(config.core_features).read_only();
    regs.define(r::kTilerFeatures).reset_value(config.tiler_features).read_only();
    regs.define(r::kMemFeatures).reset_value(config.mem_features).read_only();
    regs.define(r::kMmuFeatures).reset_value(config.mmu_features).read_only();
    regs.define(r::kAsPresent).reset_value(config.as_present).read_only();
    regs.define(r::kJsPresent).reset_value(config.js_present).read_only();
    for (uint32_t i = 0; i < 3; ++i) regs.define(r::kJs0Features + 4 * i).reset_value(config.js_features[i]).read_only();
    regs.define(r::kThreadMaxThreads).reset_value(config.thread_max_threads).read_only();
    regs.define(r::kThreadMaxWorkgroupSize).reset_value(config.thread_max_workgroup_size).read_only();
    regs.define(r::kThreadMaxBarrierSize).reset_value(config.thread_max_barrier_size).read_only();
    regs.define(r::kThreadFeatures).reset_value(config.thread_features).read_only();
    for (uint32_t i = 0; i < 4; ++i) regs.define(r::kTextureFeatures0 + 4 * i).reset_value(config.texture_features[i]).read_only();
    define_pair(r::kShaderPresentLo, config.shader_present);
    define_pair(r::kTilerPresentLo, config.tiler_present);
    define_pair(r::kL2PresentLo, config.l2_present);

    // GPU interrupt.
    regs.define(r::kGpuIrqRawstat).read_only();
    regs.define(r::kGpuIrqClear).clears(r::kGpuIrqRawstat);
    regs.define(r::kGpuIrqStatus).read_only().on_read([this](uint64_t) { return regs.peek(hardware::mali_midgard::reg::kGpuIrqRawstat) & regs.peek(hardware::mali_midgard::reg::kGpuIrqMask); });
    regs.define(r::kGpuCommand).on_write([this](uint64_t v) { gpu_command(static_cast<uint32_t>(v)); });
    regs.define(r::kCycleCountLo).read_only().on_read([this](uint64_t) { return cycle_count_ & 0xFFFFFFFFu; });
    regs.define(r::kCycleCountHi).read_only().on_read([this](uint64_t) { return cycle_count_ >> 32; });
    regs.define(r::kTimestampLo).read_only().on_read([this](uint64_t) { return timestamp_ & 0xFFFFFFFFu; });
    regs.define(r::kTimestampHi).read_only().on_read([this](uint64_t) { return timestamp_ >> 32; });

    // Power controller.
    define_power(r::kShaderPresentLo, r::kShaderReadyLo, r::kShaderPwronLo, r::kShaderPwroffLo, r::kShaderPwrtransLo, "shader");
    define_power(r::kTilerPresentLo, r::kTilerReadyLo, r::kTilerPwronLo, r::kTilerPwroffLo, r::kTilerPwrtransLo, "tiler");
    define_power(r::kL2PresentLo, r::kL2ReadyLo, r::kL2PwronLo, r::kL2PwroffLo, r::kL2PwrtransLo, "l2");

    // Job and MMU interrupts.
    regs.define(r::kJobIrqRawstat).read_only();
    regs.define(r::kJobIrqStatus).read_only().on_read([this](uint64_t) { return regs.peek(hardware::mali_midgard::reg::kJobIrqRawstat) & regs.peek(hardware::mali_midgard::reg::kJobIrqMask); });
    regs.define(r::kJobIrqClear).clears(r::kJobIrqRawstat).on_write([this](uint64_t) { for (uint32_t j = 0; j < 3; ++j) release_stall(j); });
    regs.define(r::kJobIrqMask);
    regs.define(r::kJobIrqJsState).read_only().on_read([this](uint64_t) { return js_state(); });
    for (uint32_t slot = 0; slot < 3; ++slot) define_slot(slot);
    regs.define(r::kMmuIrqRawstat).read_only();
    regs.define(r::kMmuIrqClear).clears(r::kMmuIrqRawstat);
    regs.define(r::kMmuIrqStatus).read_only().on_read([this](uint64_t) { return regs.peek(hardware::mali_midgard::reg::kMmuIrqRawstat) & regs.peek(hardware::mali_midgard::reg::kMmuIrqMask); });

    // Address spaces.
    for (uint32_t as = 0; as < 8; ++as) {
      const uint32_t base = r::as_base(as);
      regs.define(base + r::kAsStatus).read_only().on_read([this](uint64_t) -> uint64_t { return as_stuck ? 1 : 0; });
      regs.define(base + r::kAsCommand).on_write([this, as](uint64_t v) { as_command(as, static_cast<uint32_t>(v)); });
      regs.define(base + r::kAsFaultstatus).read_only();
      for (uint32_t off : {r::kAsTranscfgLo, r::kAsTranscfgHi, r::kAsFaultextraLo, r::kAsFaultextraHi}) forbid(base + off, "AS_TRANSCFG / AS_FAULTEXTRA (Bifrost only)");
    }
    // Performance counters.
    regs.define(r::kPrfcntConfig);
    regs.define(r::kPrfcntTilerEn).on_write([this](uint64_t v) {
      namespace r2 = hardware::mali_midgard::reg;
      if (config_.gpu_id == 0x69560001u && v != 0 && regs.peek(r2::kPrfcntConfig) == 0) violation("PRFCNT_TILER_EN before PRFCNT_CONFIG (8186)");
    });
    forbid(r::kCoherencyFeatures, "COHERENCY_FEATURES (not on Midgard)");
    forbid(r::kCoherencyEnable, "COHERENCY_ENABLE (not on Midgard)");
    forbid(r::kAfbcFeatures, "AFBC_FEATURES (not on Midgard)");
    forbid(r::kThreadTlsAlloc, "THREAD_TLS_ALLOC (not on Midgard)");
    forbid(r::kLatestFlushId, "LATEST_FLUSH_ID (no flush reduction)");
  }

  // --- What the model saw.
  struct AsCommandRecord {
    uint32_t as;
    uint32_t command;
    uint64_t lockaddr;   // the region locked before it (0 for UPDATE / UNLOCK / NOP without a lock)
  };
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> all = violations_;
    for (const std::string& v : regs.violations()) all.push_back(v);
    return all;
  }
  std::vector<AsCommandRecord> as_commands() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return as_commands_;
  }
  uint32_t resets() const { return resets_; }
  uint32_t soft_reset_requests() const { return soft_requests_; }
  uint32_t hard_reset_requests() const { return hard_requests_; }
  bool cycle_counter_running() const { return cycle_running_; }
  void set_cycle_count(uint64_t value) { cycle_count_ = value; }
  void set_timestamp(uint64_t value) { timestamp_ = value; }
  uint64_t live_transtab(uint32_t as) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return live_transtab_[as];
  }
  uint64_t live_memattr(uint32_t as) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return live_memattr_[as];
  }

  // --- Job slots.
  struct StartRecord {
    uint32_t slot;
    uint64_t head, affinity;
    uint32_t config;
  };
  std::vector<StartRecord> starts() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return starts_;
  }
  bool slot_running(uint32_t slot) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[slot].current;
  }
  bool slot_queued(uint32_t slot) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[slot].queued;
  }
  uint64_t slot_head(uint32_t slot) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[slot].head;
  }
  uint32_t slot_config(uint32_t slot) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[slot].config;
  }
  std::vector<uint32_t> slot_commands(uint32_t slot) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[slot].commands;
  }
  // The current chain of `slot` ends: DONE (0x01), or a failure with `code`; `fault_job` is what JS_HEAD reads then (0: the chain's head).
  // False when the slot runs nothing. The caller raises the "job" line.
  bool complete(uint32_t slot, uint8_t code = 0x01, uint64_t fault_job = 0) {
    std::lock_guard<std::mutex> guard(mutex_);
    Slot& s = slots_[slot];
    if (!s.current) return false;
    end_current_locked(slot, code, fault_job ? fault_job : s.head, s.head);
    return true;
  }
  uint32_t job_irq_line() const {
    namespace r = hardware::mali_midgard::reg;
    return static_cast<uint32_t>(regs.peek(r::kJobIrqRawstat) & regs.peek(r::kJobIrqMask));
  }

  // --- The walker (9.2).
  struct Translation {
    bool ok = false;
    uint64_t physical = 0;
    uint8_t fault = 0;        // 0xC0 + level for a translation fault, 0xC8 + level for a permission fault
    uint64_t entry = 0;
    uint32_t level = 0;
  };
  enum class Access : uint8_t { kRead, kWrite, kExecute };
  Translation translate(uint32_t as, uint64_t va, Access access = Access::kRead) const {
    Translation t;
    const uint64_t transtab = live_transtab(as);
    if ((transtab & 3) != 3) {
      t.fault = 0xC0;
      return t;
    }
    uint64_t table = transtab & 0x000000FFFFFFF000ull;
    for (uint32_t level = 0; level < 4; ++level) {
      const uint32_t shift = 39 - 9 * level;
      const uint64_t index = (va >> shift) & 0x1FF;
      uint64_t entry = 0;
      if (!read_entry(table + index * 8, &entry)) {
        t.fault = static_cast<uint8_t>(0xD0 + level);   // a table outside memory: a translation-table bus fault
        return t;
      }
      t.entry = entry;
      t.level = level;
      const uint64_t type = entry & 3;
      if (type == 3 && level < 3) {
        table = entry & 0x000000FFFFFFF000ull;
        continue;
      }
      if (type != 1 || level < 2) {
        t.fault = static_cast<uint8_t>(0xC0 + level);
        return t;
      }
      const bool readable = (entry >> 6) & 1, writable = (entry >> 7) & 1, no_execute = ((entry >> 53) & 3) == 3;
      if ((access == Access::kRead && !readable) || (access == Access::kWrite && !writable) || (access == Access::kExecute && (no_execute || !readable))) {
        t.fault = static_cast<uint8_t>(0xC8 + level);
        return t;
      }
      const uint64_t page_mask = (uint64_t{1} << shift) - 1;
      t.physical = (entry & 0x000000FFFFFFF000ull & ~page_mask) | (va & page_mask);
      t.ok = true;
      return t;
    }
    t.fault = 0xC3;
    return t;
  }

  // An MMU fault on `as` (14.3): AS_FAULTSTATUS, AS_FAULTADDRESS and MMU_IRQ_RAWSTAT bit `as` (page fault) or 16 + `as` (bus fault). The
  // caller raises the "mmu" line.
  void raise_mmu_fault(uint32_t as, uint64_t address, uint32_t fault_status, bool bus_fault = false) {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t base = r::as_base(as);
    regs.poke(base + r::kAsFaultstatus, fault_status);
    regs.poke(base + r::kAsFaultaddressLo, address & 0xFFFFFFFFu);
    regs.poke(base + r::kAsFaultaddressHi, address >> 32);
    regs.poke_bits(r::kMmuIrqRawstat, bus_fault ? (1u << (16 + as)) : (1u << as));
  }
  // A GPU access in `as` that faults the way the walker says (a translation or permission fault raises the page-fault bit), or succeeds.
  bool access(uint32_t as, uint64_t va, Access kind = Access::kRead) {
    const Translation t = translate(as, va, kind);
    if (t.ok) return true;
    raise_mmu_fault(as, va, t.fault | (kind == Access::kWrite ? 2u << 8 : 1u << 8));
    return false;
  }
  uint32_t mmu_irq_line() const {
    namespace r = hardware::mali_midgard::reg;
    return static_cast<uint32_t>(regs.peek(r::kMmuIrqRawstat) & regs.peek(r::kMmuIrqMask));
  }

 private:
  void violation(const std::string& what) {
    std::lock_guard<std::mutex> guard(mutex_);
    violations_.push_back(what);
  }
  struct Slot {
    bool current = false, queued = false, stalled = false, flag = false, hide_status = false;
    uint64_t head = 0, affinity = 0;
    uint32_t config = 0;
    std::vector<uint32_t> commands;
  };
  bool v5() const {
    const uint16_t product = static_cast<uint16_t>(config_.gpu_id >> 16);
    return !(product == 0x6956 || product == 0x0600 || product == 0x0620 || product == 0x0720);
  }
  uint32_t js_state() const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t state = 0;
    for (uint32_t j = 0; j < 3; ++j) state |= (slots_[j].current ? 1u << j : 0u) | (slots_[j].queued ? 1u << (16 + j) : 0u);
    return state;
  }
  void define_slot(uint32_t slot) {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t base = r::slot_base(slot);
    for (uint32_t off : {r::kJsHeadLo, r::kJsHeadHi, r::kJsTailLo, r::kJsTailHi, r::kJsAffinityLo, r::kJsAffinityHi, r::kJsConfig, r::kJsStatus})
      regs.define(base + off).read_only();
    for (uint32_t off : {r::kJsHeadNextLo, r::kJsHeadNextHi, r::kJsAffinityNextLo, r::kJsAffinityNextHi, r::kJsConfigNext}) {
      regs.define(base + off).on_write([this, slot](uint64_t) {
        bool queued;
        {
          std::lock_guard<std::mutex> guard(mutex_);
          queued = slots_[slot].queued;
        }
        if (queued) violation("NEXT register of slot " + std::to_string(slot) + " written while a chain is queued");
      });
    }
    regs.define(base + r::kJsCommandNext).on_write([this, slot](uint64_t v) { command_next(slot, static_cast<uint32_t>(v)); });
    regs.define(base + r::kJsCommand).on_write([this, slot](uint64_t v) { command(slot, static_cast<uint32_t>(v)); });
    forbid(base + r::kJsXaffinityNext, "JS_XAFFINITY_NEXT (never written)");
    forbid(base + r::kJsFlushIdNext, "JS_FLUSH_ID_NEXT (no flush reduction)");
  }
  void command_next(uint32_t slot, uint32_t value) {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t base = r::slot_base(slot);
    std::lock_guard<std::mutex> guard(mutex_);
    Slot& s = slots_[slot];
    if (value == r::kJsCommandStart) {
      if (s.queued) violations_.push_back("START on slot " + std::to_string(slot) + " while a chain is queued");
      s.queued = true;
      if (regs.peek(base + r::kJsHeadNextLo) == 0 && regs.peek(base + r::kJsHeadNextHi) == 0) violations_.push_back("START with HEAD_NEXT = 0");
      try_promote_locked(slot);
    } else if (value == r::kJsCommandNop) {
      s.queued = false;
    } else {
      violations_.push_back("JS_COMMAND_NEXT " + std::to_string(value));
    }
    regs.poke(base + r::kJsCommandNext, s.queued ? 1 : 0);
  }
  void command(uint32_t slot, uint32_t value) {
    namespace r = hardware::mali_midgard::reg;
    std::lock_guard<std::mutex> guard(mutex_);
    Slot& s = slots_[slot];
    s.commands.push_back(value);
    bool soft = false, hard = false;
    switch (value) {
      case r::kJsCommandSoftStop: soft = true; break;
      case r::kJsCommandHardStop: hard = true; break;
      case r::kJsCommandSoftStop0: case r::kJsCommandSoftStop1: case r::kJsCommandHardStop0: case r::kJsCommandHardStop1: {
        if (!v5()) violations_.push_back("flagged stop on a v4 part");
        const bool flag = value == r::kJsCommandSoftStop1 || value == r::kJsCommandHardStop1;
        if (s.current && s.flag != flag) return;   // the other chain: no effect
        soft = value == r::kJsCommandSoftStop0 || value == r::kJsCommandSoftStop1;
        hard = !soft;
        break;
      }
      default: violations_.push_back("JS_COMMAND " + std::to_string(value)); return;
    }
    if (!s.current) return;
    if (soft && !soft_stop_ignored[slot]) end_current_locked(slot, r::kExceptionStopped, s.head, s.head + tail_step);
    if (hard && !hard_stop_ignored[slot]) end_current_locked(slot, r::kExceptionTerminated, s.head, s.head);
  }
  void end_current_locked(uint32_t slot, uint8_t code, uint64_t head_reads, uint64_t tail) {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t base = r::slot_base(slot);
    Slot& s = slots_[slot];
    s.current = false;
    regs.poke(base + r::kJsHeadLo, head_reads & 0xFFFFFFFFu);
    regs.poke(base + r::kJsHeadHi, head_reads >> 32);
    regs.poke(base + r::kJsTailLo, tail & 0xFFFFFFFFu);
    regs.poke(base + r::kJsTailHi, tail >> 32);
    if (code == r::kExceptionDone) {
      const bool lost = lose_done_irq[slot];
      lose_done_irq[slot] = false;
      regs.poke(base + r::kJsStatus, lost ? 0 : code);
      if (!lost) regs.poke_bits(r::kJobIrqRawstat, 1u << slot);
      s.hide_status = lost;
      try_promote_locked(slot);
      return;
    }
    regs.poke(base + r::kJsStatus, code);
    regs.poke_bits(r::kJobIrqRawstat, 1u << (16 + slot));
    s.stalled = true;
  }
  void try_promote_locked(uint32_t slot) {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t base = r::slot_base(slot);
    Slot& s = slots_[slot];
    if (s.current || !s.queued || s.stalled) return;
    s.current = true;
    s.queued = false;
    s.head = regs.peek(base + r::kJsHeadNextLo) | (regs.peek(base + r::kJsHeadNextHi) << 32);
    s.affinity = regs.peek(base + r::kJsAffinityNextLo) | (regs.peek(base + r::kJsAffinityNextHi) << 32);
    s.config = static_cast<uint32_t>(regs.peek(base + r::kJsConfigNext));
    s.flag = ((s.config >> 11) & 1) != 0;
    regs.poke(base + r::kJsHeadLo, s.head & 0xFFFFFFFFu);
    regs.poke(base + r::kJsHeadHi, s.head >> 32);
    regs.poke(base + r::kJsAffinityLo, s.affinity & 0xFFFFFFFFu);
    regs.poke(base + r::kJsAffinityHi, s.affinity >> 32);
    regs.poke(base + r::kJsConfig, s.config);
    regs.poke(base + r::kJsStatus, s.hide_status ? 0 : r::kExceptionActive);
    s.hide_status = false;
    regs.poke(base + r::kJsHeadNextLo, 0);
    regs.poke(base + r::kJsHeadNextHi, 0);
    regs.poke(base + r::kJsCommandNext, 0);
    starts_.push_back({slot, s.head, s.affinity, s.config});
    if (slot2_exclusive && ((slot == 2 && (slots_[0].current || slots_[1].current)) || (slot != 2 && slots_[2].current)))
      violations_.push_back("slot 2 runs with slot 0 or 1 (8987)");
  }
  void release_stall(uint32_t slot) {
    namespace r = hardware::mali_midgard::reg;
    std::lock_guard<std::mutex> guard(mutex_);
    Slot& s = slots_[slot];
    if (!s.stalled || ((regs.peek(r::kJobIrqRawstat) >> (16 + slot)) & 1) != 0) return;
    s.stalled = false;
    try_promote_locked(slot);
  }
  void define_pair(uint32_t lo, uint64_t value) {
    regs.define(lo).reset_value(value & 0xFFFFFFFFu).read_only();
    regs.define(lo + 4).reset_value(value >> 32).read_only();
  }
  void forbid(uint32_t offset, const char* what) {
    regs.define(offset).on_read([this, what](uint64_t v) { violation(std::string("read ") + what); return v; }).on_write([this, what](uint64_t) { violation(std::string("write ") + what); });
  }
  void define_power(uint32_t present, uint32_t ready, uint32_t pwron, uint32_t pwroff, uint32_t pwrtrans, const char* name) {
    namespace r = hardware::mali_midgard::reg;
    regs.define(ready).read_only();
    regs.define(ready + 4).read_only();
    regs.define(pwrtrans).read_only();
    regs.define(pwrtrans + 4).read_only();
    regs.define(pwron).on_write([this, present, ready, pwrtrans, name](uint64_t v) {
      const std::string block = name;
      if (!config_.pwron_during_pwroff && regs.peek(pwrtrans) != 0) violation("PWRON of " + block + " while a power-off is in progress (v4)");
      if (block != "l2" && regs.peek(r::kL2ReadyLo) == 0) violation("PWRON of " + block + " before the L2 is ready");
      const bool never = (block == "l2" && l2_never_ready) || (block == "shader" && shaders_never_ready) || (block == "tiler" && tiler_never_ready);
      if (never) return;
      const uint64_t value = v & regs.peek(present);
      auto done = [this, ready, value] { regs.poke_bits(ready, value); };
      if (power_delay_us) time_.at(power_delay_us, done);
      else done();
    });
    regs.define(pwroff).on_write([this, ready, pwrtrans, name](uint64_t v) {
      const std::string block = name;
      regs.poke_bits(ready, 0, v);
      const bool stuck = (block == "l2" && l2_pwrtrans_stuck) || (block == "shader" && shader_pwrtrans_stuck) || (block == "tiler" && tiler_pwrtrans_stuck);
      if (stuck) regs.poke(pwrtrans, v);
    });
    regs.define(pwron + 4);
    regs.define(pwroff + 4);
  }
  void gpu_command(uint32_t command) {
    namespace r = hardware::mali_midgard::reg;
    switch (command) {
      case r::kGpuCommandSoftReset:
        ++soft_requests_;
        if (soft_reset_works) schedule_reset();
        break;
      case r::kGpuCommandHardReset:
        ++hard_requests_;
        if (hard_reset_works) schedule_reset();
        break;
      case r::kGpuCommandCycleCountStart:
        if (cycle_running_) violation("CYCLE_COUNT_START while running");
        cycle_running_ = true;
        break;
      case r::kGpuCommandCycleCountStop:
        if (!cycle_running_) violation("CYCLE_COUNT_STOP while stopped");
        cycle_running_ = false;
        break;
      case r::kGpuCommandCleanCaches:
      case r::kGpuCommandCleanInvCaches:
        ++cleans_;
        if (!pending_dump_.empty()) {
          if (!write_virtual(dump_as_, dump_va_, pending_dump_)) violation("performance-counter dump outside the mapped buffer");
          pending_dump_.clear();
          ++dumps_written_;
        }
        if (clean_works) regs.poke_bits(r::kGpuIrqRawstat, r::kGpuIrqCleanCachesCompleted);
        break;
      case r::kGpuCommandNop: break;
      case r::kGpuCommandPrfcntClear: ++prfcnt_clears_; break;
      case r::kGpuCommandPrfcntSample: prfcnt_sample(); break;
      default: violation("GPU_COMMAND " + std::to_string(command)); break;
    }
  }
  void schedule_reset() {
    auto done = [this] { do_reset(); };
    if (reset_delay_us) time_.at(reset_delay_us, done);
    else done();
  }
  void do_reset() {
    namespace r = hardware::mali_midgard::reg;
    for (uint32_t off : {r::kShaderReadyLo, r::kTilerReadyLo, r::kL2ReadyLo, r::kShaderPwrtransLo, r::kTilerPwrtransLo, r::kL2PwrtransLo,
                         r::kJobIrqMask, r::kMmuIrqMask, r::kJobIrqRawstat, r::kMmuIrqRawstat})
      regs.poke(off, 0);
    for (uint32_t as = 0; as < 8; ++as) {
      const uint32_t base = r::as_base(as);
      for (uint32_t off : {r::kAsTranstabLo, r::kAsTranstabHi, r::kAsMemattrLo, r::kAsMemattrHi, r::kAsLockaddrLo, r::kAsLockaddrHi}) regs.poke(base + off, 0);
    }
    {
      std::lock_guard<std::mutex> guard(mutex_);
      for (uint32_t as = 0; as < 8; ++as) live_transtab_[as] = live_memattr_[as] = 0, locked_[as] = false;
      for (Slot& slot : slots_) slot.current = slot.queued = slot.stalled = slot.hide_status = false;
    }
    for (uint32_t slot = 0; slot < 3; ++slot) {
      const uint32_t base = r::slot_base(slot);
      for (uint32_t off : {r::kJsCommandNext, r::kJsStatus, r::kJsHeadNextLo, r::kJsHeadNextHi}) regs.poke(base + off, 0);
    }
    cycle_running_ = false;
    ++resets_;
    regs.poke_bits(r::kGpuIrqRawstat, r::kGpuIrqResetCompleted);
  }
  void as_command(uint32_t as, uint32_t command) {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t base = r::as_base(as);
    if (as_stuck) violation("AS_COMMAND while AS_STATUS is active");
    if (((config_.as_present >> as) & 1) == 0) violation("AS_COMMAND on an absent address space");
    const uint64_t lockaddr = regs.peek(base + r::kAsLockaddrLo) | (regs.peek(base + r::kAsLockaddrHi) << 32);
    std::lock_guard<std::mutex> guard(mutex_);
    switch (command) {
      case r::kAsCommandLock: locked_[as] = true; return;   // (not recorded: the record of the next command carries the region)
      case r::kAsCommandUpdate:
        live_transtab_[as] = regs.peek(base + r::kAsTranstabLo) | (regs.peek(base + r::kAsTranstabHi) << 32);
        live_memattr_[as] = regs.peek(base + r::kAsMemattrLo) | (regs.peek(base + r::kAsMemattrHi) << 32);
        as_commands_.push_back({as, command, 0});
        return;
      case r::kAsCommandFlushPt:
      case r::kAsCommandFlushMem:
        if (!locked_[as]) violations_.push_back("FLUSH without a LOCK on AS " + std::to_string(as));
        as_commands_.push_back({as, command, lockaddr});
        locked_[as] = false;
        return;
      case r::kAsCommandUnlock:
        as_commands_.push_back({as, command, lockaddr});
        locked_[as] = false;
        return;
      case r::kAsCommandNop: return;
      default: violations_.push_back("AS_COMMAND " + std::to_string(command)); return;
    }
  }
  uint32_t dump_blocks(std::vector<int>* types) const {
    // 0 job manager, 1 tiler, 2 shader core, 3 memory, -1 reserved.
    const uint16_t product = static_cast<uint16_t>(config_.gpu_id >> 16);
    const bool v4 = product == 0x6956 || product == 0x0600 || product == 0x0620 || product == 0x0720;
    if (!v4) {
      types->push_back(0);
      types->push_back(1);
      const uint32_t slices = ((config_.mem_features >> 8) & 0xF) + 1;
      for (uint32_t i = 0; i < slices; ++i) types->push_back(3);
      for (uint32_t core = 0; core < 64 && (config_.shader_present >> core) != 0; ++core) types->push_back(((config_.shader_present >> core) & 1) ? 2 : -1);
    } else {
      // Group g: the cores from L2_PRESENT bit g to the next set bit (the last group takes the rest).
      std::vector<uint32_t> starts;
      for (uint32_t b = 0; b < 64; ++b) if ((config_.l2_present >> b) & 1) starts.push_back(b);
      for (size_t g = 0; g < starts.size(); ++g) {
        const uint32_t end = g + 1 < starts.size() ? starts[g + 1] : 64;
        uint32_t found = 0;
        for (uint32_t core = starts[g]; core < end && found < 4; ++core) if ((config_.shader_present >> core) & 1) ++found;
        for (uint32_t i = 0; i < 4; ++i) types->push_back(i < found ? 2 : -1);
        types->push_back(1);
        types->push_back(3);
        types->push_back(-1);
        types->push_back(g == 0 ? 0 : -1);
      }
    }
    return static_cast<uint32_t>(types->size());
  }
  void prfcnt_sample() {
    namespace r = hardware::mali_midgard::reg;
    const uint32_t config = static_cast<uint32_t>(regs.peek(r::kPrfcntConfig));
    if ((config & 0xF) != 1) {
      violation("PRFCNT_SAMPLE without manual mode");
      return;
    }
    dump_as_ = (config >> 4) & 0xF;
    dump_va_ = regs.peek(r::kPrfcntBaseLo) | (regs.peek(r::kPrfcntBaseHi) << 32);
    std::vector<int> types;
    const uint32_t blocks = dump_blocks(&types);
    pending_dump_.assign(size_t{blocks} * 256, 0);
    const uint32_t enables[4] = {static_cast<uint32_t>(regs.peek(r::kPrfcntJmEn)), static_cast<uint32_t>(regs.peek(r::kPrfcntTilerEn)),
                                 static_cast<uint32_t>(regs.peek(r::kPrfcntShaderEn)), static_cast<uint32_t>(regs.peek(r::kPrfcntMmuL2En))};
    for (uint32_t b = 0; b < blocks; ++b) {
      if (types[b] < 0) continue;
      const uint32_t enable = enables[types[b]];
      auto put = [&](uint32_t index, uint32_t value) {
        for (uint32_t i = 0; i < 4; ++i) pending_dump_[size_t{b} * 256 + index * 4 + i] = static_cast<uint8_t>(value >> (8 * i));
      };
      put(2, enable & 0xFFFF);
      for (uint32_t n = 4; n < 64; ++n) put(n, ((enable >> (n / 4)) & 1) ? ((b << 8) | n) : 0);
    }
    if (prfcnt_sample_works) regs.poke_bits(r::kGpuIrqRawstat, r::kGpuIrqPrfcntSampleCompleted);
  }
  bool write_virtual(uint32_t as, uint64_t va, const std::vector<uint8_t>& bytes) {
    for (size_t done = 0; done < bytes.size();) {
      const Translation t = translate(as, va + done, Access::kWrite);
      if (!t.ok) return false;
      const size_t in_page = 4096 - ((va + done) & 0xFFF);
      const size_t n = std::min(in_page, bytes.size() - done);
      if (!memory_ || !memory_->device_range_ok(t.physical, n)) return false;
      for (size_t i = 0; i < n; ++i) reinterpret_cast<uint8_t*>(t.physical)[i] = bytes[done + i];   // (test code: DmaArena memory)
      done += n;
    }
    return true;
  }
  bool read_entry(uint64_t address, uint64_t* entry) const {
    if (!memory_ || !memory_->device_range_ok(address, 8)) return false;
    *entry = *reinterpret_cast<const uint64_t*>(address);   // (test code: DmaArena memory is mapped at its bus address)
    return true;
  }

  FakeDriverTime& time_;
  DmaArena* memory_;
  Config config_;
  mutable std::mutex mutex_;
  std::vector<std::string> violations_;
  std::vector<AsCommandRecord> as_commands_;
  Slot slots_[3];
  std::vector<StartRecord> starts_;
  uint64_t live_transtab_[8] = {}, live_memattr_[8] = {};
  bool locked_[8] = {};
  uint32_t resets_ = 0, soft_requests_ = 0, hard_requests_ = 0;
  bool cycle_running_ = false;
  uint64_t cycle_count_ = 0, timestamp_ = 0;
  std::vector<uint8_t> pending_dump_;
  uint32_t dump_as_ = 0;
  uint64_t dump_va_ = 0;
  uint32_t cleans_ = 0, dumps_written_ = 0, prfcnt_clears_ = 0;

 public:
  uint32_t cleans() const { return cleans_; }
  uint32_t dumps_written() const { return dumps_written_; }
  uint32_t prfcnt_clears() const { return prfcnt_clears_; }
};

}  // namespace drivertest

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

// Host tests only: a model of a Mali Valhall job-manager GPU (v9) behind driver::IRegisterSpace, written from docs/Hardware/Arm/MaliValhallJm.md
// sections 5, 7, 9 and 14 (not from the driver): the GPU control registers with the reset, power, cache and cycle-counter commands and the `gpu`
// interrupt bits; the MMU registers with the address-space commands, and a page-table walker for both formats of 9.2 that reads the tables the
// driver built in DmaArena memory; the job manager (5.2, 10): three job slots with their running and NEXT chains, a chain executor that walks the job
// headers through the address space of JS_CONFIG and runs null, write value and cache flush jobs, and the `job` interrupt bits.
//
// Assumptions of this model (each a reading of the document, not a measurement):
//   - A reset (SOFT or HARD) completes at once: RESET_COMPLETED is set in GPU_IRQ_RAWSTAT before the command write returns, every power domain is
//     off, the configuration registers and the address spaces are back at their reset values, GPU_IRQ_MASK and MMU_IRQ_MASK are 0.
//   - PWRON sets the READY bits of present units at once (PWRTRANS stays 0); PWROFF clears them at once. `*_power_stuck` switches keep READY clear,
//     `power_off_stuck` keeps PWRTRANS set after a PWROFF.
//   - CLEAN_CACHES / CLEAN_INV_CACHES set CLEAN_CACHES_COMPLETED at once (switch `clean_completes`).
//   - AS_STATUS bit 0 reads 0 unless `as_stuck[n]`; a command written while it reads 1 is a violation. UPDATE copies TRANSTAB, MEMATTR and TRANSCFG
//     into the configuration the walker uses. FLUSH_PT and FLUSH_MEM need a LOCK before them (a violation otherwise) and release it.
//   - LPAE (TRANSCFG ADRMODE 0): TRANSTAB bits 1:0 must be 3; tables are type 3, leaves type 1 at every level; bit 6 readable, bit 7 writable, bits 53
//     and 54 both set: no execute. AArch64 (ADRMODE 6): tables 3, blocks 1 at levels 1 and 2, pages 3 at level 3; AF (bit 10) must be set; AP[2]
//     (bit 7) read-only; XN bits 53/54. Input bits = 55 - INA_BITS. ADRMODE 1: unmapped (every access faults).
//   - GPU_IRQ_STATUS = RAWSTAT & MASK, MMU_IRQ_STATUS likewise; the CLEAR registers clear RAWSTAT bits.
//   - Job slots. JS_COMMAND_NEXT reads what was written (START until the chain moves to the running registers, then 0). A START with the slot idle
//     starts the chain at once: HEAD/AFFINITY/CONFIG/FLUSH_ID take the NEXT values. A running chain executes at once (switch `hold_jobs`: only
//     when run_slot() is called). Each job is read through the AS of JS_CONFIG[3:0]: 128-byte aligned, index = position from 1, dependencies on
//     earlier jobs (violations otherwise). Null and cache flush jobs do nothing visible (counted); write value jobs store their value (cycle
//     counter, timestamp, zero as 64 bits, immediates of 8/16/32/64 bits); other types are counted as "unmodelled" and complete. Each finished job's
//     header gets exception status 1 (DONE) unless JS_CONFIG bit 15 is set. A job at an address in `hang_at` never finishes; one in `fail_at`
//     fails with that code; a translation fault fails the job with its code and raises the MMU fault for the AS.
//   - At the end of a chain the done bit (n) is set and the queued chain starts at once. A failure sets bit 16 + n, writes JS_STATUS and halts the
//     slot: the queued chain starts only when that bit is cleared through JOB_IRQ_CLEAR, and only if JS_COMMAND_NEXT still reads START.
//   - JS_COMMAND: SOFT_STOP stops the running chain at its current job (JS_STATUS STOPPED, JS_TAIL = JS_HEAD = that job), HARD_STOP ends it
//     (TERMINATED); both set the failed bit. The _0/_1 forms act only on a chain whose JOB_CHAIN_FLAG matches.
//   - JOB_IRQ_JS_STATE is latched by every write to JOB_IRQ_CLEAR: bit n a chain is running, bit 16 + n JS_COMMAND_NEXT is not 0.
//   - Writing a NEXT register of a slot while JS_COMMAND_NEXT is not 0 is a violation (section 6), as is touching an absent slot.
//   - PERFCNT_SAMPLE (15.5) writes one sample at once (switch `sample_completes`) through the AS of PRFCNT_CONFIG[7:4] at PRFCNT_BASE: blocks of 64
//     entries of 4 bytes in the order job manager, tiler, one memory-system block per L2 slice (MEM_FEATURES[11:8] + 1), one shader-core block per
//     index below the highest present core + 1 (an absent core's block is zero). Entry 2 of a block is its PRFCNT_*_EN value; entries 4..63 hold
//     (sample number << 20) | (block << 8) | entry where the enable bit of the entry's group of four (bit entry / 4) is set, else 0. A sample with
//     PRFCNT_CONFIG mode 0, or one that does not translate, is a violation and writes nothing (switch `sample_writes` off: the bit only).
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "RegisterModel.hpp"
#include "Utility/Optional.hpp"

namespace drivertest {

// The tile buffers of one fragment job, handed to a shading model (FakeMaliValhallJmShading.hpp) that bins the primitives of the job's Tiler
// Context, runs the frame shaders and the fragment programs, and writes the results into these buffers. The GPU model fills them first (clear
// values, the depth preload, the test-program colour preload) and writes them back afterwards: every pixel of a tile the shading model marks dirty,
// and clean tiles where the target's Clean Tile Write Enable is set.
struct MaliValhallJmTileBuffers {
  uint32_t width = 0, height = 0, tile_size = 16;
  uint32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;   // the job's pixels inside the framebuffer's bounding box
  uint32_t render_targets = 0;
  std::vector<uint8_t>* colour[8] = {};    // RGBA8 tile-buffer contents per framebuffer pixel (internal R8G8B8A8); null: a target not modelled
  std::vector<float>* depth = nullptr;     // per framebuffer pixel; null without a modelled depth buffer
  std::vector<uint8_t>* dirty = nullptr;   // one byte per tile, row-major, tiles_x() per row
  uint32_t pre_frame[2] = {}, post_frame = 0;
  uint64_t frame_shader_dcds = 0;
  uint32_t unmodelled = 0;                 // things the shading model met and could not model (added to FragmentSeen::unmodelled_targets)
  uint32_t tiles_x() const { return (width + tile_size - 1) / tile_size; }
};

// A shading model attached to the GPU model (FakeMaliValhallJmGpu::shading). Both calls answer 0, an exception code, or kShadingMemoryFault with
// the translation fault's code in *code and its address in *fault_at.
inline constexpr uint32_t kShadingMemoryFault = 0xFFFFFFFFu;
class IFakeMaliValhallJmShading {
 public:
  virtual ~IFakeMaliValhallJmShading() = default;
  // A malloc vertex job the GPU model has checked: shade its vertices and bin its primitives into the job's Tiler Context.
  virtual uint32_t vertex_job(uint32_t as, uint64_t job, const uint8_t (&record)[384], uint32_t* code, uint64_t* fault_at) = 0;
  // A fragment job: the primitives binned into `tiler` (0: none) and the frame shaders the GPU model does not run itself.
  virtual uint32_t fragment_job(uint32_t as, uint64_t tiler, MaliValhallJmTileBuffers& buffers, uint32_t* code, uint64_t* fault_at) = 0;
};

class FakeMaliValhallJmGpu {
 public:
  // Set by a test that runs compiled programs (FakeMaliValhallJmShading.hpp); null: malloc vertex jobs are only checked, nothing is binned.
  IFakeMaliValhallJmShading* shading = nullptr;
  void report_violation(const std::string& text) { violation(text); }
  struct Config {
    uint32_t gpu_id = 0x90010010;          // G57 r0p1
    uint32_t l2_features = 0x07120206, tiler_features = 0x809, mem_features = 0x0, mmu_features = 0x2830, thread_features = 0x40046000;
    uint32_t coherency_features = 0x1, afbc_features = 0, thread_max_threads = 0, thread_max_workgroup_size = 0, thread_max_barrier_size = 0;
    uint64_t shader_present = 0x1F, tiler_present = 0x1, l2_present = 0x1, stack_present = 0x1;
    uint32_t as_present = 0xFF, js_present = 0x7;
    uint32_t texture_features0 = 0x00FE001E;
    uint32_t js_features[3] = {0x20E, 0x1FE, 0x7E};
    // Reset values of the configuration registers.
    uint32_t jm_config = 0x00000104, shader_config = 0, tiler_config = 0x1, l2_mmu_config = 0x0003FFE0;
  };
  static Config g57_r0p1() { return Config(); }
  static Config g68_r1p1() {
    Config c;
    c.gpu_id = 0x92041010;
    c.l2_mmu_config = 0x0001FFE0;
    return c;
  }

  static constexpr uint64_t kWindowBytes = 0x4000;

  FakeMaliValhallJmGpu() : FakeMaliValhallJmGpu(Config()) {}
  explicit FakeMaliValhallJmGpu(const Config& config, EventLog* log = nullptr, DmaArena* memory = nullptr)
      : config_(config), memory_(memory), regs_("mali", kWindowBytes, log) {
    using namespace hardware::mali_valhall_jm;
    auto ro = [&](uint32_t offset, uint32_t value) { regs_.define(offset).reset_value(value).read_only(); };
    ro(reg::kGpuId, config.gpu_id);
    ro(reg::kL2Features, config.l2_features);
    ro(reg::kTilerFeatures, config.tiler_features);
    ro(reg::kMemFeatures, config.mem_features);
    ro(reg::kMmuFeatures, config.mmu_features);
    ro(reg::kThreadFeatures, config.thread_features);
    ro(reg::kAfbcFeatures, config.afbc_features);
    ro(reg::kCoherencyFeatures, config.coherency_features);
    ro(reg::kThreadMaxThreads, config.thread_max_threads);
    ro(reg::kThreadMaxWorkgroupSize, config.thread_max_workgroup_size);
    ro(reg::kThreadMaxBarrierSize, config.thread_max_barrier_size);
    ro(reg::texture_features(0), config.texture_features0);
    for (uint32_t i = 0; i < 3; ++i) ro(reg::js_features(i), config.js_features[i]);
    ro(reg::kShaderPresent, static_cast<uint32_t>(config.shader_present));
    ro(reg::kShaderPresent + 4, static_cast<uint32_t>(config.shader_present >> 32));
    ro(reg::kTilerPresent, static_cast<uint32_t>(config.tiler_present));
    ro(reg::kTilerPresent + 4, static_cast<uint32_t>(config.tiler_present >> 32));
    ro(reg::kL2Present, static_cast<uint32_t>(config.l2_present));
    ro(reg::kL2Present + 4, static_cast<uint32_t>(config.l2_present >> 32));
    ro(reg::kStackPresent, static_cast<uint32_t>(config.stack_present));
    ro(reg::kAsPresent, config.as_present);
    ro(reg::kJsPresent, config.js_present);
    regs_.define(reg::kJmConfig).reset_value(config.jm_config);
    regs_.define(reg::kShaderConfig).reset_value(config.shader_config);
    regs_.define(reg::kTilerConfig).reset_value(config.tiler_config);
    regs_.define(reg::kL2MmuConfig).reset_value(config.l2_mmu_config);
    // GPU interrupts.
    regs_.define(reg::kGpuIrqClear).clears(reg::kGpuIrqRawstat);
    regs_.define(reg::kGpuIrqStatus).on_read([this](uint64_t) { return regs_.peek(hardware::mali_valhall_jm::reg::kGpuIrqRawstat) & regs_.peek(hardware::mali_valhall_jm::reg::kGpuIrqMask); });
    regs_.define(reg::kGpuCommand).on_write([this](uint64_t value) { gpu_command(static_cast<uint32_t>(value)); });
    // The 64-bit counters move by `counter_step` on every read of a LO word.
    regs_.define(reg::kCycleCount).on_read([this](uint64_t) { return counter_lo(cycles_); });
    regs_.define(reg::kCycleCount + 4).on_read([this](uint64_t) { return counter_hi(cycles_); });
    regs_.define(reg::kTimestamp).on_read([this](uint64_t) { return counter_lo(timestamp_); });
    regs_.define(reg::kTimestamp + 4).on_read([this](uint64_t) { return counter_hi(timestamp_); });
    // Power.
    power_domain(reg::kL2Pwron, reg::kL2Pwroff, reg::kL2Ready, reg::kL2Pwrtrans, config.l2_present, &l2_power_stuck);
    power_domain(reg::kShaderPwron, reg::kShaderPwroff, reg::kShaderReady, reg::kShaderPwrtrans, config.shader_present, &shader_power_stuck);
    power_domain(reg::kTilerPwron, reg::kTilerPwroff, reg::kTilerReady, reg::kTilerPwrtrans, config.tiler_present, &tiler_power_stuck);
    power_domain(reg::kStackPwron, reg::kStackPwroff, reg::kStackReady, reg::kStackPwrtrans, config.stack_present, &stack_power_stuck);
    // MMU.
    regs_.define(reg::kMmuIrqClear).clears(reg::kMmuIrqRawstat);
    regs_.define(reg::kMmuIrqStatus).on_read([this](uint64_t) { return regs_.peek(hardware::mali_valhall_jm::reg::kMmuIrqRawstat) & regs_.peek(hardware::mali_valhall_jm::reg::kMmuIrqMask); });
    for (uint32_t n = 0; n < 16; ++n) {
      const uint32_t base = reg::address_space(n);
      regs_.define(base + reg::kAsStatus).on_read([this, n](uint64_t) -> uint64_t { return as_stuck[n] ? 1 : 0; });
      regs_.define(base + reg::kAsCommand).on_write([this, n](uint64_t value) { as_command(n, static_cast<uint32_t>(value)); });
    }
    // Job control.
    regs_.define(reg::kJobIrqClear).clears(reg::kJobIrqRawstat).on_write([this](uint64_t) { job_irq_cleared(); });
    regs_.define(reg::kJobIrqStatus).on_read([this](uint64_t) { return regs_.peek(hardware::mali_valhall_jm::reg::kJobIrqRawstat) & regs_.peek(hardware::mali_valhall_jm::reg::kJobIrqMask); });
    regs_.define(reg::kJobIrqRawstat).read_only();
    regs_.define(reg::kJobIrqJsState).read_only();
    for (uint32_t n = 0; n < kSlots; ++n) {
      const uint32_t base = reg::job_slot(n);
      for (uint32_t offset : {reg::kJsHead, reg::kJsHead + 4, reg::kJsTail, reg::kJsTail + 4, reg::kJsAffinity, reg::kJsAffinity + 4, reg::kJsConfig,
                              reg::kJsStatus, reg::kJsFlushId})
        regs_.define(base + offset).read_only();
      for (uint32_t offset : {reg::kJsHeadNext, reg::kJsHeadNext + 4, reg::kJsAffinityNext, reg::kJsAffinityNext + 4, reg::kJsConfigNext,
                              reg::kJsFlushIdNext, reg::kJsXaffinityNext})
        regs_.define(base + offset).on_write([this, n](uint64_t) { next_written(n); });
      regs_.define(base + reg::kJsCommandNext).on_write([this, n](uint64_t value) { command_next(n, static_cast<uint32_t>(value)); });
      regs_.define(base + reg::kJsCommand).on_write([this, n](uint64_t value) { slot_command(n, static_cast<uint32_t>(value)); });
    }
  }

  RegisterModel& registers() { return regs_; }
  const Config& config() const { return config_; }

  // --- Switches.
  bool soft_reset_works = true, hard_reset_works = true, clean_completes = true, sample_completes = true;
  bool sample_writes = true;   // false: PERFCNT_SAMPLE only raises its bit (tests of the interrupt bit alone)
  bool protected_mode_works = true;   // false: SET_PROTECTED_MODE is ignored (GPU_STATUS bit 7 stays 0)
  bool l2_power_stuck = false, shader_power_stuck = false, tiler_power_stuck = false, stack_power_stuck = false, power_off_stuck = false;
  bool as_stuck[16] = {};
  uint32_t counter_step = 1;
  // Called (unlocked) after the model raised a `gpu` or `mmu` interrupt bit.
  std::function<void()> on_gpu_interrupt, on_mmu_interrupt;

  // Job slots.
  bool hold_jobs = false;                       // chains run only in run_slot()
  std::vector<uint64_t> hang_at;                // jobs that never finish
  std::vector<std::pair<uint64_t, uint32_t>> fail_at;   // jobs that fail with a code
  bool reset_clears_hangs = false;              // a GPU reset forgets hang_at (the hang was transient)
  std::function<void()> on_job_interrupt;

  // --- What happened.
  uint32_t soft_resets() const { return soft_resets_; }
  uint32_t hard_resets() const { return hard_resets_; }
  uint32_t cleans() const { return cleans_; }
  uint32_t samples() const { return samples_; }
  uint32_t cache_flush_jobs() const { std::lock_guard<std::mutex> guard(mutex_); return cache_flush_jobs_; }
  uint32_t unmodelled_jobs() const { std::lock_guard<std::mutex> guard(mutex_); return unmodelled_jobs_; }
  bool cycle_counter_running() const { return (regs_.peek(hardware::mali_valhall_jm::reg::kGpuStatus) & (1u << 6)) != 0; }
  struct AsCommand {
    uint32_t as, command;
    uint64_t lockaddr;   // the region LOCK took (for a flush: the region it released)
  };
  std::vector<AsCommand> as_commands() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return as_commands_;
  }
  void clear_as_commands() {
    std::lock_guard<std::mutex> guard(mutex_);
    as_commands_.clear();
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> out = violations_;
    for (const std::string& v : regs_.violations()) out.push_back(v);
    return out;
  }
  struct AsState {
    uint64_t transtab = 0, memattr = 0, transcfg = 0;
    bool updated = false;
  };
  AsState as_state(uint32_t n) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return active_[n];
  }

  static constexpr uint32_t kSlots = 3;
  struct StartedChain {
    uint32_t slot;
    uint64_t head, affinity;
    uint32_t config, flush_id;
    bool in_protected_mode;   // GPU_STATUS bit 7 when it started
  };
  uint32_t protected_entries() const { return protected_entries_; }
  bool in_protected_mode() const { return (regs_.peek(hardware::mali_valhall_jm::reg::kGpuStatus) & (1u << 7)) != 0; }
  std::vector<StartedChain> started_chains() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return started_;
  }
  struct RunJob {
    uint32_t slot;
    uint64_t address;
    uint32_t type;
  };
  std::vector<RunJob> jobs_run() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return jobs_run_;
  }
  uint32_t jobs_of_type(uint32_t type) const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t count = 0;
    for (const RunJob& j : jobs_run_) count += j.type == type;
    return count;
  }
  uint32_t stops(bool hard) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return hard ? hard_stops_ : soft_stops_;
  }
  bool slot_active(uint32_t n) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return slots_[n].active;
  }
  // Runs the running chain of slot n (with hold_jobs).
  void run_slot(uint32_t n) { execute(n); }
  // A hang at `address` ends: the job finishes next time its slot runs.
  void release_hang(uint64_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (size_t i = 0; i < hang_at.size(); ++i)
      if (hang_at[i] == address) hang_at.erase(hang_at.begin() + static_cast<long>(i)), --i;
  }

  // The GPU lost its power (its domain, clock or reset): everything is back at its reset value, RESET_COMPLETED not set.
  void power_lost() { reset_device(); }

  // --- The device acting by itself.
  void raise_gpu_fault(uint32_t status, uint64_t address, bool multiple) {
    using namespace hardware::mali_valhall_jm;
    regs_.poke(reg::kGpuFaultStatus, status);
    regs_.poke(reg::kGpuFaultAddress, static_cast<uint32_t>(address));
    regs_.poke(reg::kGpuFaultAddress + 4, static_cast<uint32_t>(address >> 32));
    regs_.poke_bits(reg::kGpuIrqRawstat, 1u | (multiple ? 1u << 7 : 0u));
    if (on_gpu_interrupt) on_gpu_interrupt();
  }
  // A page fault (or a bus fault) in address space `as` at `address` with AS_FAULTSTATUS `status`.
  void raise_mmu_fault(uint32_t as, uint64_t address, uint32_t status, bool bus = false) {
    using namespace hardware::mali_valhall_jm;
    const uint32_t base = reg::address_space(as);
    regs_.poke(base + reg::kAsFaultstatus, status);
    regs_.poke(base + reg::kAsFaultaddress, static_cast<uint32_t>(address));
    regs_.poke(base + reg::kAsFaultaddress + 4, static_cast<uint32_t>(address >> 32));
    regs_.poke_bits(reg::kMmuIrqRawstat, bus ? 1u << (16 + as) : 1u << as);
    if (on_mmu_interrupt) on_mmu_interrupt();
  }

  // The walker of 9.2 over the configuration the last UPDATE of `as` installed. Empty: a fault (`fault` gets the exception code of 5.4).
  Optional<uint64_t> translate(uint32_t as, uint64_t va, bool write, bool execute, uint32_t* fault = nullptr) {
    AsState state;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      state = active_[as];
    }
    uint32_t dummy = 0;
    uint32_t& code = fault ? *fault : dummy;
    const uint64_t mode = state.transcfg & 0xF;
    if (!state.updated || mode == 1) { code = 0xC0; return {}; }
    const bool lpae = mode == 0;
    if (!lpae && mode != 6) { violation("unsupported ADRMODE"); code = 0xC0; return {}; }
    if (lpae && (state.transtab & 3) != 3) violation("LPAE TRANSTAB without table mode bits");
    if (!lpae) {
      const uint64_t ina = (state.transcfg >> 6) & 0x1F;
      const uint64_t bits = 55 - ina;
      if (bits < 64 && (va >> bits) != 0) { code = 0xE0; return {}; }
    } else if ((va >> 48) != 0) { code = 0xE0; return {}; }
    uint64_t table = state.transtab & 0x0000FFFFFFFFF000ULL;
    for (uint32_t level = 0; level < 4; ++level) {
      const uint64_t index = (va >> (39 - 9 * level)) & 0x1FF;
      uint64_t entry = 0;
      if (!load64(table + index * 8, &entry)) { violation("table outside device memory"); code = 0xD0 + (level < 3 ? level : 3); return {}; }
      const uint64_t type = entry & 3;
      const uint64_t span = uint64_t{1} << (12 + 9 * (3 - level));
      bool leaf = false;
      if (lpae) {
        if (type == 0 || type == 2) { code = 0xC0 + level; return {}; }
        if (type == 3 && level == 3) { violation("LPAE page with type 3 (Mali uses 1 at the last level)"); code = 0xC3; return {}; }
        leaf = type == 1;
      } else {
        if ((type & 1) == 0) { code = 0xC0 + level; return {}; }
        if (level == 3) {
          if (type != 3) { code = 0xC3; return {}; }
          leaf = true;
        } else {
          leaf = type == 1;
          if (leaf && level == 0) { code = 0xC0; return {}; }
        }
      }
      if (!leaf) {
        table = entry & 0x0000FFFFFFFFF000ULL;
        continue;
      }
      const bool no_execute = ((entry >> 53) & 3) == 3;
      if (lpae) {
        if (!write && !execute && (entry & (1u << 6)) == 0) { code = 0xC8 + level; return {}; }
        if (write && (entry & (1u << 7)) == 0) { code = 0xC8 + level; return {}; }
      } else {
        if ((entry & (1u << 10)) == 0) { code = 0xD8 + level; return {}; }
        if (write && (entry & (1u << 7)) != 0) { code = 0xC8 + level; return {}; }
      }
      if (execute && no_execute) { code = 0xC8 + level; return {}; }
      return ((entry & 0x0000FFFFFFFFF000ULL) & ~(span - 1)) | (va & (span - 1));
    }
    code = 0xC3;
    return {};
  }
  // A 32-bit access by the GPU through `as`; false on a fault (the caller raises it).
  bool gpu_write32(uint32_t as, uint64_t va, uint32_t value, uint32_t* fault = nullptr) {
    const Optional<uint64_t> pa = translate(as, va, true, false, fault);
    if (!pa.has_value() || !in_memory(*pa, 4)) return false;
    uint8_t* p = hardware::driver::dma_pointer(*pa);
    for (uint32_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
    return true;
  }
  bool gpu_read32(uint32_t as, uint64_t va, uint32_t* value, uint32_t* fault = nullptr) {
    const Optional<uint64_t> pa = translate(as, va, false, false, fault);
    if (!pa.has_value() || !in_memory(*pa, 4)) return false;
    const uint8_t* p = hardware::driver::dma_pointer(*pa);
    *value = uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
    return true;
  }

 private:
  void violation(const std::string& text) {
    std::lock_guard<std::mutex> guard(mutex_);
    violations_.push_back(text);
  }
  bool in_memory(uint64_t address, uint64_t bytes) const { return memory_ ? memory_->device_range_ok(address, bytes) : address != 0; }
  bool load64(uint64_t address, uint64_t* value) const {
    if ((address & 7) != 0 || !in_memory(address, 8)) return false;
    const uint8_t* p = hardware::driver::dma_pointer(address);
    uint64_t v = 0;
    for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{p[i]} << (8 * i);
    *value = v;
    return true;
  }
  uint64_t counter_lo(uint64_t& counter) {
    std::lock_guard<std::mutex> guard(mutex_);
    counter += counter_step;
    return static_cast<uint32_t>(counter);
  }
  uint64_t counter_hi(uint64_t& counter) {
    std::lock_guard<std::mutex> guard(mutex_);
    return static_cast<uint32_t>(counter >> 32);
  }
  void power_domain(uint32_t on, uint32_t off, uint32_t ready, uint32_t trans, uint64_t present, bool* stuck) {
    for (uint32_t half = 0; half < 2; ++half) {
      const uint32_t shift = 32 * half;
      const uint32_t present_half = static_cast<uint32_t>(present >> shift);
      regs_.define(on + 4 * half).on_write([this, ready, trans, half, present_half, stuck](uint64_t value) {
        if (*stuck) return;
        regs_.poke_bits(ready + 4 * half, value & present_half);
        regs_.poke_bits(trans + 4 * half, 0, value & present_half);
      });
      regs_.define(off + 4 * half).on_write([this, ready, trans, half, present_half](uint64_t value) {
        regs_.poke_bits(ready + 4 * half, 0, value & present_half);
        if (power_off_stuck) regs_.poke_bits(trans + 4 * half, value & present_half);
      });
    }
  }
  void reset_device() {
    using namespace hardware::mali_valhall_jm;
    regs_.reset();   // configuration, power, masks, AS registers, job slots back to their reset values
    std::lock_guard<std::mutex> guard(mutex_);
    for (AsState& a : active_) a = AsState();
    for (bool& l : locked_) l = false;
    for (Slot& slot : slots_) slot = Slot();
    if (reset_clears_hangs) hang_at.clear();
  }

  // --- Job slots.
  struct Slot {
    bool active = false;    // a chain is in the running registers
    bool halted = false;    // a failure waits for its bit to be cleared
    uint64_t job = 0;       // the job the running chain is at
    uint32_t index = 0;     // jobs of the running chain finished so far
  };
  bool slot_present(uint32_t n) const { return n < kSlots && (config_.js_present & (1u << n)) != 0; }
  uint64_t peek64(uint32_t offset) const { return regs_.peek(offset) | (regs_.peek(offset + 4) << 32); }
  void poke64(uint32_t offset, uint64_t value) {
    regs_.poke(offset, static_cast<uint32_t>(value));
    regs_.poke(offset + 4, static_cast<uint32_t>(value >> 32));
  }
  void next_written(uint32_t n) {
    using namespace hardware::mali_valhall_jm;
    if (!slot_present(n)) violation("NEXT register of an absent job slot written");
    if (regs_.peek(reg::job_slot(n) + reg::kJsCommandNext) != 0) violation("NEXT register written while JS_COMMAND_NEXT is not 0");
  }
  // Moves the queued chain into the running registers if the slot can take it. True: it started (and is to be executed).
  bool try_start_locked(uint32_t n) {
    using namespace hardware::mali_valhall_jm;
    Slot& slot = slots_[n];
    const uint32_t base = reg::job_slot(n);
    if (slot.active || slot.halted || regs_.peek(base + reg::kJsCommandNext) != reg::kJsCommandStart) return false;
    const uint64_t head = peek64(base + reg::kJsHeadNext);
    poke64(base + reg::kJsHead, head);
    poke64(base + reg::kJsTail, 0);
    poke64(base + reg::kJsAffinity, peek64(base + reg::kJsAffinityNext));
    regs_.poke(base + reg::kJsConfig, regs_.peek(base + reg::kJsConfigNext));
    regs_.poke(base + reg::kJsFlushId, regs_.peek(base + reg::kJsFlushIdNext));
    regs_.poke(base + reg::kJsCommandNext, 0);
    regs_.poke(base + reg::kJsStatus, 0x08);   // ACTIVE
    const uint32_t config = static_cast<uint32_t>(regs_.peek(base + reg::kJsConfig));
    if ((config_.as_present & (1u << (config & 0xF))) == 0) violations_.push_back("chain started in an absent address space");
    const bool protected_now = (regs_.peek(reg::kGpuStatus) & (1u << 7)) != 0;
    // 15.7 step 5: a chain in protected mode must not write its descriptors back.
    if (protected_now && (config & (1u << 15)) == 0) violations_.push_back("chain started in protected mode without DISABLE_DESCRIPTOR_WR_BK");
    started_.push_back({n, head, peek64(base + reg::kJsAffinity), config, static_cast<uint32_t>(regs_.peek(base + reg::kJsFlushId)), protected_now});
    slot.active = true;
    slot.job = head;
    slot.index = 0;
    return true;
  }
  void command_next(uint32_t n, uint32_t value) {
    using namespace hardware::mali_valhall_jm;
    if (!slot_present(n)) { violation("JS_COMMAND_NEXT of an absent job slot written"); return; }
    if (value != reg::kJsCommandStart && value != reg::kJsCommandNop) violation("JS_COMMAND_NEXT with a value other than NOP or START");
    bool run = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      run = value == reg::kJsCommandStart && try_start_locked(n);
    }
    if (run && !hold_jobs) execute(n);
  }
  void job_irq_cleared() {
    using namespace hardware::mali_valhall_jm;
    uint32_t start = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      const uint64_t raw = regs_.peek(reg::kJobIrqRawstat);
      uint32_t state = 0;
      for (uint32_t n = 0; n < kSlots; ++n) {
        Slot& slot = slots_[n];
        if (slot.halted && ((raw >> (16 + n)) & 1) == 0) {
          slot.halted = false;
          if (try_start_locked(n)) start |= 1u << n;
        }
      }
      for (uint32_t n = 0; n < kSlots; ++n) {
        state |= slots_[n].active ? 1u << n : 0u;
        state |= regs_.peek(reg::job_slot(n) + reg::kJsCommandNext) != 0 ? 1u << (16 + n) : 0u;
      }
      regs_.poke(reg::kJobIrqJsState, state);
    }
    if (!hold_jobs)
      for (uint32_t n = 0; n < kSlots; ++n)
        if (start & (1u << n)) execute(n);
  }
  void slot_command(uint32_t n, uint32_t command) {
    using namespace hardware::mali_valhall_jm;
    if (!slot_present(n)) { violation("JS_COMMAND of an absent job slot written"); return; }
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      Slot& slot = slots_[n];
      const uint32_t base = reg::job_slot(n);
      const uint32_t flag = (static_cast<uint32_t>(regs_.peek(base + reg::kJsConfig)) >> 11) & 1;
      bool soft = false, hard = false;
      switch (command) {
        case reg::kJsCommandNop: break;
        case reg::kJsCommandSoftStop: soft = true; break;
        case reg::kJsCommandHardStop: hard = true; break;
        case reg::kJsCommandSoftStop0: soft = flag == 0; break;
        case reg::kJsCommandHardStop0: hard = flag == 0; break;
        case reg::kJsCommandSoftStop1: soft = flag == 1; break;
        case reg::kJsCommandHardStop1: hard = flag == 1; break;
        default: violations_.push_back("unknown JS_COMMAND"); break;
      }
      if (slot.active && (soft || hard)) {
        (soft ? soft_stops_ : hard_stops_)++;
        regs_.poke(base + reg::kJsStatus, soft ? 0x03 : 0x04);
        poke64(base + reg::kJsHead, slot.job);
        poke64(base + reg::kJsTail, slot.job);
        slot.active = false;
        slot.halted = true;
        regs_.poke_bits(reg::kJobIrqRawstat, 1u << (16 + n));
        raise = true;
      }
    }
    if (raise && on_job_interrupt) on_job_interrupt();
  }
  bool gpu_read(uint32_t as, uint64_t va, uint8_t* out, uint32_t bytes, uint32_t* fault) {
    for (uint32_t i = 0; i < bytes; i += 4) {
      uint32_t word = 0;
      if (!gpu_read32(as, va + i, &word, fault)) return false;
      for (uint32_t k = 0; k < 4 && i + k < bytes; ++k) out[i + k] = static_cast<uint8_t>(word >> (8 * k));
    }
    return true;
  }
  bool gpu_write(uint32_t as, uint64_t va, uint64_t value, uint32_t bytes, uint32_t* fault) {
    for (uint32_t i = 0; i < bytes; ++i) {
      const Optional<uint64_t> pa = translate(as, va + i, true, false, fault);
      if (!pa.has_value() || !in_memory(*pa, 1)) return false;
      *hardware::driver::dma_pointer(*pa) = static_cast<uint8_t>(value >> (8 * i));
    }
    return true;
  }
  static uint64_t field(const uint8_t* bytes, uint32_t bit, uint32_t width) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < width; ++i) value |= uint64_t((bytes[(bit + i) / 8] >> ((bit + i) % 8)) & 1) << i;
    return value;
  }
 public:
  // --- Compute jobs (10.5, 11.1 to 11.4, 11.10). The model checks the descriptors a compute job reaches as the document lays them out, then runs a
  // test program: the 16 bytes at the Shader Program's binary are {kFakeProgramMagic, op, handle, 0}. Op 1 stores, for every invocation, the
  // value gx + 1000 gy + 1000000 gz (global IDs, the workgroup offsets included) as a 32-bit word at the invocation's linear position in the
  // dispatch, into the buffer named by `handle` ((table << 24) | index) through the resource table. Anything else is DATA_INVALID_FAULT (0x58).
  static constexpr uint32_t kFakeProgramMagic = 0x4B414D46;   // "FMAK"
  static constexpr uint32_t kFakeOpStoreGlobalId = 1;
  uint64_t compute_invocations() const { std::lock_guard<std::mutex> guard(mutex_); return compute_invocations_; }
  uint32_t compute_jobs() const { std::lock_guard<std::mutex> guard(mutex_); return compute_jobs_; }
  struct ComputeSeen {
    uint32_t size[3], count[3], offset[3];
    bool merging;
    uint32_t task_increment, task_axis, fau_count;
    uint32_t tls_size, wls_instances_log2, wls_scale;
    uint64_t resources, shader, thread_storage, fau;
    uint32_t register_allocation;
  };
  ComputeSeen last_compute() const { std::lock_guard<std::mutex> guard(mutex_); return last_compute_; }

  // --- Fragment jobs (10.5, 11.8). The model walks the tagged framebuffer pointer to the Framebuffer Parameters, the ZS/CRC extension and the
  // Render Targets as the companion lays them out, checks the tile-buffer rules of 11.8 (tile size 16..256, every target's internal buffer offset
  // plus its bytes per pixel x samples x tile size inside the colour buffer allocation, the job's bounds inside the framebuffer's), and renders a
  // pass without primitives: every tile is clean, so a target is written only when Write Enable and Clean Tile Write Enable are both set, and it
  // receives its clear value at every pixel of the job's tiles that lies inside the framebuffer's bounding box. Modelled writebacks: internal
  // R8G8B8A8 to Color Format R8 / R8G8 / R8G8B8 / R8G8B8A8 (memory slot i = the channel Swizzle[i] names in the Color 0 word, 0 or 1 for the
  // constants), RAW internal formats to RAWn (the first n/8 bytes of the clear words), linear and 16x16 U-interleaved block formats, single
  // sampled; depth D32 (the Z Clear bits) and stencil S8 (S Clear) the same way. A target outside these is counted in `unmodelled_targets`.
  struct FragmentSeen {
    uint32_t bound_tiles[4];        // min x, min y, max x, max y of the job
    uint32_t width, height, bound[4];
    uint32_t tile_size, colour_allocation, render_targets, sample_count, sample_pattern;
    uint64_t tiler, sample_locations, frame_shader_dcds;
    uint32_t pre_frame[2], post_frame;
    bool extension;
    uint64_t pixels_written;
    uint32_t unmodelled_targets;
    uint32_t frame_shaders_checked;   // frame-shader Draw records walked (modes other than Never)
    uint64_t preloaded_pixels;        // pixels the colour preload frame shader (test op 2) put into render target 0's tile buffer
  };
  uint32_t fragment_jobs() const { std::lock_guard<std::mutex> guard(mutex_); return fragment_jobs_; }
  FragmentSeen last_fragment() const { std::lock_guard<std::mutex> guard(mutex_); return last_fragment_; }

  // --- Frame shaders (11.8). For every frame-shader mode other than Never the fragment job reads that Draw record of the array the Framebuffer
  // Parameters point at, and checks it as a Draw record of a fragment shader (Shader Program type Shader, stage fragment; a Depth/stencil
  // descriptor of type Depth/stencil; blend descriptors readable). A colour preload (pre-frame 0) in mode Always or Early ZS Always whose test
  // program is {kFakeProgramMagic, kFakeOpPreloadTexture, handle} reads, for every pixel of the job, the texel at the same (x, y) of the texture
  // named by `handle` (a Texture of format RGBA8_UNORM in component order RGBA, its Swizzle applied, with one generic plane of clump RAW32, linear
  // or U-interleaved) into render target 0's tile buffer; the target is then written back where Write Enable is set and either the Draw record has
  // no Clean Fragment Write or the target has Clean Tile Write Enable. Mode Intersect runs only on tiles with primitives: never in this model.
  static constexpr uint32_t kFakeOpPreloadTexture = 2;

  // --- Malloc vertex jobs (11.5, 11.6). The model reads the 384-byte job as the companion lays it out and checks it: a draw mode the enumeration
  // has, a non-zero count, indices with an index type (and the index range readable) and none without, restart only when indexed, a 64-byte aligned
  // Tiler Context that reads, the allocation strides of 11.5 (packet = attribute + 16 with a varying shader, else 16 and 0), the Draw record's
  // vertex packet flag, Shader Programs of the vertex stage for the position (warp limit half) and varying (full) environments, the fragment
  // environment's program of the fragment stage, a Depth/stencil descriptor, and the blend descriptors. Without `shading` no vertex is shaded and
  // nothing is binned; with it the shading model runs the programs and bins the triangles for the fragment job.
  struct MallocVertexSeen {
    uint32_t draw_mode, index_type, point_size_format, index_count, instance_count, instance_offset;
    int32_t base_vertex;
    bool rotating, low_cull, high_cull, secondary, restart;
    uint32_t packet_stride, attribute_stride;
    uint32_t scissor[4];
    uint32_t primitive_size;
    uint64_t tiler, indices, position_shader, varying_shader, fragment_shader, depth_stencil, blend;
    uint32_t blend_count, flags0, flags1;
  };
  uint32_t malloc_vertex_jobs() const { std::lock_guard<std::mutex> guard(mutex_); return malloc_vertex_jobs_; }
  MallocVertexSeen last_malloc_vertex() const { std::lock_guard<std::mutex> guard(mutex_); return last_malloc_vertex_; }

  // --- Fullscreen jobs (11.5, type 12). The model reads the 128-byte job and checks it: a draw mode the enumeration has, 1..64 vertices, no index
  // type, the scissor array disabled, a 64-byte aligned Draw record that reads and whose vertex array is in memory (packet flag clear) at a 64-byte
  // aligned address with all 2048 bytes of the fullscreen vertex array readable, a 64-byte aligned Tiler Context that reads, a scissor that is not
  // upside down, and the Draw record's fragment parts (check_fragment_draw). Nothing is rasterized.
  struct FullscreenSeen {
    uint32_t draw_mode, index_type, vertex_count;
    bool low_cull, high_cull, scissor_array;
    uint64_t draw, tiler, vertex_array, fragment_shader, depth_stencil;
    uint32_t scissor[4];
    uint32_t first_position[4], first_texcoord[4];   // vertex 0 of the vertex array
  };
  uint32_t fullscreen_jobs() const { std::lock_guard<std::mutex> guard(mutex_); return fullscreen_jobs_; }
  FullscreenSeen last_fullscreen() const { std::lock_guard<std::mutex> guard(mutex_); return last_fullscreen_; }

 private:
  static uint32_t model_u_interleaved(uint32_t x, uint32_t y) {
    // Index bits from most to least significant: y3, x3^y3, y2, x2^y2, y1, x1^y1, y0, x0^y0 (9.6).
    uint32_t index = 0;
    for (int bit = 3; bit >= 0; --bit) {
      const uint32_t xb = (x >> bit) & 1, yb = (y >> bit) & 1;
      index = (index << 2) | (yb << 1) | (xb ^ yb);
    }
    return index;
  }
  // The address of pixel (x, y) of a surface; `bpp` bytes per pixel.
  static uint64_t surface_address(uint32_t block_format, uint64_t base, uint64_t row_stride, uint32_t bpp, uint32_t x, uint32_t y) {
    if (block_format == 2) return base + uint64_t{y} * row_stride + uint64_t{x} * bpp;   // linear
    return base + uint64_t{y / 16} * row_stride + uint64_t{x / 16} * 256 * bpp + uint64_t{model_u_interleaved(x % 16, y % 16)} * bpp;
  }
  uint32_t run_fragment(uint32_t as, uint64_t job, bool* mmu_fault, uint32_t* fault_code, uint64_t* fault_va) {
    uint32_t code = 0;
    auto memory_fault = [&](uint64_t va) {
      *mmu_fault = true;
      *fault_code = code;
      *fault_va = va;
      return code;
    };
    uint8_t payload[32] = {};
    if (!gpu_read(as, job + 32, payload, 32, &code)) return memory_fault(job + 32);
    FragmentSeen seen{};
    seen.bound_tiles[0] = static_cast<uint32_t>(field(payload, 0, 12));
    seen.bound_tiles[1] = static_cast<uint32_t>(field(payload, 16, 12));
    seen.bound_tiles[2] = static_cast<uint32_t>(field(payload, 32, 12));
    seen.bound_tiles[3] = static_cast<uint32_t>(field(payload, 48, 12));
    const uint64_t pointer = field(payload, 64, 64);
    if ((pointer & 1) == 0) { violation("fragment job framebuffer pointer without the type tag (bit 0)"); return 0x58; }
    const uint64_t fbd = pointer & ~uint64_t{63};
    seen.extension = (pointer >> 1) & 1;
    seen.render_targets = static_cast<uint32_t>((pointer >> 2) & 0xF) + 1;
    uint8_t params[64] = {};
    if (!gpu_read(as, fbd, params, 64, &code)) return memory_fault(fbd);
    seen.pre_frame[0] = static_cast<uint32_t>(field(params, 0, 3));
    seen.pre_frame[1] = static_cast<uint32_t>(field(params, 3, 3));
    seen.post_frame = static_cast<uint32_t>(field(params, 6, 3));
    seen.sample_locations = field(params, 128, 64);
    seen.frame_shader_dcds = field(params, 192, 64);
    seen.width = static_cast<uint32_t>(field(params, 256, 16)) + 1;
    seen.height = static_cast<uint32_t>(field(params, 272, 16)) + 1;
    for (uint32_t i = 0; i < 4; ++i) seen.bound[i] = static_cast<uint32_t>(field(params, 288 + 16 * i, 16));
    seen.sample_count = 1u << field(params, 352, 3);
    seen.sample_pattern = static_cast<uint32_t>(field(params, 355, 3));
    seen.tile_size = 1u << field(params, 361, 4);
    const uint32_t rt_count = static_cast<uint32_t>(field(params, 371, 4)) + 1;
    seen.colour_allocation = static_cast<uint32_t>(field(params, 376, 8)) << 10;
    const bool has_extension = field(params, 405, 1) != 0;
    seen.tiler = field(params, 448, 64);
    if (rt_count != seen.render_targets) violation("render-target count of the framebuffer pointer differs from the Framebuffer Parameters");
    if (has_extension != seen.extension) violation("ZS/CRC extension bit of the framebuffer pointer differs from the Framebuffer Parameters");
    if (seen.tile_size < 16 || seen.tile_size > 256) violation("effective tile size outside 16..256");
    if ((seen.pre_frame[0] | seen.pre_frame[1] | seen.post_frame) != 0 && (seen.frame_shader_dcds == 0 || (seen.frame_shader_dcds & 63) != 0))
      violation("frame shader mode without a 64-byte aligned array of Draw records");
    if (seen.sample_locations == 0) violation("framebuffer without sample locations");
    if (seen.bound[2] >= seen.width || seen.bound[3] >= seen.height || seen.bound[0] > seen.bound[2] || seen.bound[1] > seen.bound[3])
      violation("framebuffer bounding box outside the framebuffer");
    if (seen.bound_tiles[2] > seen.bound[2] / 16 || seen.bound_tiles[3] > seen.bound[3] / 16 || seen.bound_tiles[0] > seen.bound_tiles[2] ||
        seen.bound_tiles[1] > seen.bound_tiles[3])
      violation("fragment job bounds outside the framebuffer's bounding box");
    const uint32_t min_x = std::max(seen.bound_tiles[0] * 16, seen.bound[0]), min_y = std::max(seen.bound_tiles[1] * 16, seen.bound[1]);
    const uint32_t max_x = std::min(seen.bound_tiles[2] * 16 + 15, seen.bound[2]), max_y = std::min(seen.bound_tiles[3] * 16 + 15, seen.bound[3]);
    // Frame shaders: the Draw records, and the colour preload's texels.
    std::vector<uint8_t> preload;   // RGBA8 per framebuffer pixel, filled for the job's pixels
    bool preload_clean_write = true;
    {
      const uint32_t modes[3] = {seen.pre_frame[0], seen.pre_frame[1], seen.post_frame};
      for (uint32_t i = 0; i < 3; ++i) {
        if (modes[i] == 0 || seen.frame_shader_dcds == 0) continue;
        uint8_t dcd[128] = {};
        const uint64_t va = seen.frame_shader_dcds + 128ull * i;
        if (!gpu_read(as, va, dcd, 128, &code)) return memory_fault(va);
        ++seen.frame_shaders_checked;
        uint64_t fault_at = 0;
        const uint32_t result = check_fragment_draw(as, dcd, "frame shader", &code, &fault_at);
        if (result == kMemoryFault) return memory_fault(fault_at);
        if (result != 0) return result;
        if (i == 0 && (modes[0] == 1 || modes[0] == 3)) {
          preload_clean_write = field(dcd, 9, 1) != 0;
          const uint32_t ran = run_preload(as, dcd, seen.width, seen.height, min_x, min_y, max_x, max_y, preload, &seen.preloaded_pixels, &code,
                                       &fault_at);
          if (ran == kMemoryFault) return memory_fault(fault_at);
          if (ran == kCompiledProgram) preload.clear();
          else if (ran != 0) return ran;
        }
      }
    }
    uint64_t offset = fbd + 128;
    uint64_t written = 0;
    const uint32_t tile = seen.tile_size >= 16 && seen.tile_size <= 256 ? seen.tile_size : 16;
    MaliValhallJmTileBuffers buffers;
    buffers.width = seen.width;
    buffers.height = seen.height;
    buffers.tile_size = tile;
    buffers.min_x = min_x;
    buffers.min_y = min_y;
    buffers.max_x = max_x;
    buffers.max_y = max_y;
    buffers.render_targets = rt_count;
    buffers.pre_frame[0] = seen.pre_frame[0];
    buffers.pre_frame[1] = seen.pre_frame[1];
    buffers.post_frame = seen.post_frame;
    buffers.frame_shader_dcds = seen.frame_shader_dcds;
    std::vector<uint8_t> dirty(uint64_t{buffers.tiles_x()} * ((seen.height + tile - 1) / tile), 0);
    buffers.dirty = &dirty;
    auto tile_dirty = [&](uint32_t x, uint32_t y) { return dirty[uint64_t{y / tile} * buffers.tiles_x() + x / tile] != 0; };
    // Depth and stencil: the depth tile buffer (D32 at Z Clear, or preloaded from memory with Z Preload Enable).
    uint8_t ext[64] = {};
    bool depth_modelled = false, zs_clean_write = false;
    std::vector<float> depth;
    if (seen.extension) {
      if (!gpu_read(as, offset, ext, 64, &code)) return memory_fault(offset);
      zs_clean_write = field(ext, 31, 1) != 0;
      const uint32_t zs_format = static_cast<uint32_t>(field(ext, 0, 4)), zs_block = static_cast<uint32_t>(field(ext, 4, 4));
      depth_modelled = zs_format == 14 && (zs_block == 1 || zs_block == 2) && field(ext, 8, 2) == 0;
      if (depth_modelled) {
        const uint32_t clear_bits = static_cast<uint32_t>(field(params, 416, 32));
        float clear;
        memcpy(&clear, &clear_bits, 4);
        depth.assign(uint64_t{seen.width} * seen.height, clear);
        if (field(params, 403, 1)) {   // Z Preload Enable
          const uint64_t base = field(ext, 256, 64), stride = field(ext, 320, 32);
          for (uint32_t y = min_y; y <= max_y; ++y)
            for (uint32_t x = min_x; x <= max_x; ++x) {
              const uint64_t va = surface_address(zs_block, base, stride, 4, x, y);
              uint32_t bits = 0;
              if (!gpu_read32(as, va, &bits, &code)) return memory_fault(va);
              memcpy(&depth[uint64_t{y} * seen.width + x], &bits, 4);
            }
        }
        buffers.depth = &depth;
      } else if (zs_format != 0 && (field(params, 403, 1) || field(params, 402, 1))) {
        ++seen.unmodelled_targets;
      }
    }
    // Colour: internal R8G8B8A8 targets written back to R8 .. R8G8B8A8 get a tile buffer, starting at the clear value (or the test preload).
    static constexpr uint32_t kRawBytes[16] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256};
    uint8_t rts[8][64] = {};
    std::vector<uint8_t> colour[8];
    const uint64_t rt_base = offset + (seen.extension ? 64 : 0);
    for (uint32_t i = 0; i < rt_count && i < 8; ++i) {
      const uint64_t va = rt_base + 64ull * i;
      if (!gpu_read(as, va, rts[i], 64, &code)) return memory_fault(va);
      const uint8_t* rt = rts[i];
      const uint32_t internal_offset = static_cast<uint32_t>(field(rt, 4, 12)) << 4;
      const uint32_t internal = static_cast<uint32_t>(field(rt, 26, 6));
      const uint32_t tib_bytes = internal >= 32 && internal <= 36 ? (1u << (internal - 32)) : internal == 18 ? 8 : internal == 16 ? 2 : 4;
      if (uint64_t{internal_offset} + uint64_t{tib_bytes} * seen.sample_count * seen.tile_size > seen.colour_allocation)
        violation("render target's tile-buffer space beyond the colour buffer allocation");
      const uint32_t writeback = static_cast<uint32_t>(field(rt, 35, 5)), block = static_cast<uint32_t>(field(rt, 40, 4));
      if (internal != 1 || writeback < 16 || writeback > 19 || (block != 1 && block != 2) || field(rt, 44, 2) != 0) continue;
      if (i == 0 && !preload.empty()) {
        colour[i] = preload;
      } else {
        colour[i].assign(uint64_t{seen.width} * seen.height * 4, 0);
        for (uint64_t p = 0; p < uint64_t{seen.width} * seen.height; ++p)
          for (uint32_t c = 0; c < 4; ++c) colour[i][p * 4 + c] = static_cast<uint8_t>(field(rt, 384 + 8 * c, 8));
      }
      buffers.colour[i] = &colour[i];
    }
    if (shading != nullptr) {
      uint64_t fault_at = 0;
      const uint32_t result = shading->fragment_job(as, seen.tiler, buffers, &code, &fault_at);
      seen.unmodelled_targets += buffers.unmodelled;
      if (result == kMemoryFault) return memory_fault(fault_at);
      if (result != 0) return result;
    }
    // Write back depth (D32) and stencil (the S8 clear only).
    if (seen.extension) {
      const uint32_t zs_block = static_cast<uint32_t>(field(ext, 4, 4));
      if (field(params, 402, 1) && depth_modelled) {
        const uint64_t base = field(ext, 256, 64), stride = field(ext, 320, 32);
        for (uint32_t y = min_y; y <= max_y; ++y)
          for (uint32_t x = min_x; x <= max_x; ++x) {
            if (!zs_clean_write && !tile_dirty(x, y)) continue;
            const uint64_t va = surface_address(zs_block, base, stride, 4, x, y);
            uint32_t bits;
            memcpy(&bits, &depth[uint64_t{y} * seen.width + x], 4);
            if (!gpu_write(as, va, bits, 4, &code)) return memory_fault(va);
            ++written;
          }
      }
      const uint32_t s_format = static_cast<uint32_t>(field(ext, 16, 4)), s_block = static_cast<uint32_t>(field(ext, 20, 4));
      if (field(params, 392, 1) && zs_clean_write && s_format != 0) {
        if (s_format == 1 && (s_block == 1 || s_block == 2) && field(ext, 24, 2) == 0) {
          const uint64_t base = field(ext, 384, 64), stride = field(ext, 448, 32);
          const uint32_t clear = static_cast<uint32_t>(field(params, 384, 8));
          for (uint32_t y = min_y; y <= max_y; ++y)
            for (uint32_t x = min_x; x <= max_x; ++x) {
              const uint64_t va = surface_address(s_block, base, stride, 1, x, y);
              if (!gpu_write(as, va, clear, 1, &code)) return memory_fault(va);
              ++written;
            }
        } else {
          ++seen.unmodelled_targets;
        }
      }
    }
    // Write back colour: dirty tiles always, clean tiles with Clean Tile Write Enable (or a test preload without Clean Fragment Write).
    for (uint32_t i = 0; i < rt_count && i < 8; ++i) {
      const uint8_t* rt = rts[i];
      const bool preloaded = i == 0 && !preload.empty();
      if (field(rt, 32, 1) == 0) continue;   // Write Enable
      const bool write_clean = field(rt, 63, 1) != 0 || (preloaded && !preload_clean_write);
      const uint32_t internal = static_cast<uint32_t>(field(rt, 26, 6));
      const uint32_t writeback = static_cast<uint32_t>(field(rt, 35, 5));
      const uint32_t block = static_cast<uint32_t>(field(rt, 40, 4));
      const uint32_t msaa = static_cast<uint32_t>(field(rt, 44, 2));
      const uint32_t swizzle = static_cast<uint32_t>(field(rt, 48, 12));
      const uint64_t base = field(rt, 256, 64), stride = field(rt, 320, 32);
      uint8_t clear[16] = {};
      for (uint32_t b = 0; b < 16; ++b) clear[b] = static_cast<uint8_t>(field(rt, 384 + 8 * b, 8));
      uint8_t pixel[16] = {};
      uint32_t bpp = 0;
      if (internal == 1 && writeback >= 16 && writeback <= 19) {
        bpp = writeback - 15;
      } else if (internal >= 32 && internal <= 36 && writeback < 8) {
        bpp = kRawBytes[writeback];
        for (uint32_t b = 0; b < bpp; ++b) pixel[b] = clear[b];
      }
      bool any_dirty = false;
      for (uint8_t d : dirty) any_dirty |= d != 0;
      if (!write_clean && !any_dirty) continue;
      if (bpp == 0 || (block != 1 && block != 2) || msaa != 0) { ++seen.unmodelled_targets; continue; }
      if (block == 2 && stride < uint64_t{seen.width} * bpp) violation("linear render target row stride below width x bytes per pixel");
      if (buffers.colour[i] == nullptr && (preloaded || any_dirty)) { ++seen.unmodelled_targets; continue; }
      for (uint32_t y = min_y; y <= max_y; ++y)
        for (uint32_t x = min_x; x <= max_x; ++x) {
          if (!write_clean && !tile_dirty(x, y)) continue;
          const uint64_t va = surface_address(block, base, stride, bpp, x, y);
          if (buffers.colour[i] != nullptr) {
            const uint8_t* tib = &colour[i][(uint64_t{y} * seen.width + x) * 4];
            for (uint32_t slot = 0; slot < bpp; ++slot) {
              const uint32_t channel = (swizzle >> (3 * slot)) & 7;
              pixel[slot] = channel < 4 ? tib[channel] : channel == 5 ? 0xFF : 0;
            }
          }
          for (uint32_t b = 0; b < bpp; ++b)
            if (!gpu_write(as, va + b, pixel[b], 1, &code)) return memory_fault(va + b);
          ++written;
        }
    }
    seen.pixels_written = written;
    std::lock_guard<std::mutex> guard(mutex_);
    last_fragment_ = seen;
    ++fragment_jobs_;
    return 0;
  }

  static constexpr uint32_t kMemoryFault = kShadingMemoryFault;   // a helper's "translation fault at *fault_at" (code in *code)
  static constexpr uint32_t kCompiledProgram = 0xFFFFFFFEu;       // run_preload: not a test program; the shading model runs it
  // Helpers report a translation fault through *fault_at (a local of the job being run: slots run concurrently).
  bool read_or_fault(uint32_t as, uint64_t va, uint8_t* out, uint32_t bytes, uint32_t* code, uint64_t* fault_at) {
    if (gpu_read(as, va, out, bytes, code)) return true;
    *fault_at = va;
    return false;
  }
  // A Shader Program of `stage` at `address`; its record in `program`. 0, kMemoryFault or DATA_INVALID_FAULT (0x58).
  uint32_t check_program(uint32_t as, uint64_t address, uint32_t stage, const char* what, uint8_t (&program)[32], uint32_t* code,
                         uint64_t* fault_at) {
    if (address == 0 || (address & 31) != 0) { violation(std::string(what) + ": Shader Program pointer 0 or not 32-byte aligned"); return 0x58; }
    if (!read_or_fault(as, address, program, 32, code, fault_at)) return kMemoryFault;
    if (field(program, 0, 4) != 8 || field(program, 4, 4) != stage) { violation(std::string(what) + ": Shader Program of another stage"); return 0x58; }
    return 0;
  }
  // The parts of a Draw record a fragment shader reaches: its environment's program, the Depth/stencil descriptor, the blend descriptors.
  uint32_t check_fragment_draw(uint32_t as, const uint8_t* draw, const char* what, uint32_t* code, uint64_t* fault_at) {
    const uint64_t depth_stencil = field(draw, 320, 64);
    const uint32_t blend_count = static_cast<uint32_t>(field(draw, 384, 4));
    const uint64_t blend = field(draw, 388, 60) << 4;
    const uint64_t shader = field(draw + 64, 320, 64);
    if (depth_stencil == 0 || (depth_stencil & 31) != 0) { violation(std::string(what) + ": Draw record without an aligned Depth/stencil"); return 0x58; }
    uint8_t zs[32] = {};
    if (!read_or_fault(as, depth_stencil, zs, 32, code, fault_at)) return kMemoryFault;
    if (field(zs, 0, 4) != 7) { violation(std::string(what) + ": Depth/stencil descriptor of another type"); return 0x58; }
    if (blend_count > 8 || (blend_count != 0 && blend == 0)) { violation(std::string(what) + ": blend count without blend descriptors"); return 0x58; }
    for (uint32_t i = 0; i < blend_count; ++i) {
      uint8_t record[16] = {};
      if (!read_or_fault(as, blend + 16ull * i, record, 16, code, fault_at)) return kMemoryFault;
    }
    if (shader != 0) {
      uint8_t program[32] = {};
      const uint32_t result = check_program(as, shader, 2, what, program, code, fault_at);
      if (result != 0) return result;
    }
    return 0;
  }
  // The colour preload's test program: texels of an RGBA8 texture into `out` (RGBA per framebuffer pixel) for the job's pixels.
  uint32_t run_preload(uint32_t as, const uint8_t* dcd, uint32_t fb_width, uint32_t fb_height, uint32_t min_x, uint32_t min_y, uint32_t max_x,
                       uint32_t max_y, std::vector<uint8_t>& out, uint64_t* pixels, uint32_t* code, uint64_t* fault_at) {
    const uint8_t* env = dcd + 64;
    const uint64_t resources = field(env, 256, 64);
    uint8_t program[32] = {};
    const uint32_t checked = check_program(as, field(env, 320, 64), 2, "colour preload", program, code, fault_at);
    if (checked != 0) return checked;
    uint8_t code_bytes[16] = {};
    const uint64_t binary = field(program, 64, 64);
    if (binary == 0) return 0x58;
    if (!read_or_fault(as, binary, code_bytes, 16, code, fault_at)) return kMemoryFault;
    if (field(code_bytes, 0, 32) != kFakeProgramMagic && shading != nullptr) return kCompiledProgram;   // the shading model runs it
    if (field(code_bytes, 0, 32) != kFakeProgramMagic || field(code_bytes, 32, 32) != kFakeOpPreloadTexture) return 0x58;
    const uint32_t handle = static_cast<uint32_t>(field(code_bytes, 64, 32));
    const uint64_t table = resources & ~uint64_t{63};
    const uint32_t entries = static_cast<uint32_t>(resources & 63), table_number = handle >> 24, index = handle & 0xFFFFFF;
    if (table == 0 || table_number >= entries) return 0x58;
    uint8_t entry[16] = {};
    if (!read_or_fault(as, table + 16ull * table_number, entry, 16, code, fault_at)) return kMemoryFault;
    const uint64_t descriptors = field(entry, 0, 56), descriptors_bytes = field(entry, 64, 64);
    if (field(entry, 56, 1) != 1 || descriptors == 0 || (uint64_t{index} + 1) * 32 > descriptors_bytes) return 0x58;
    uint8_t texture[32] = {};
    if (!read_or_fault(as, descriptors + 32ull * index, texture, 32, code, fault_at)) return kMemoryFault;
    const uint32_t word = static_cast<uint32_t>(field(texture, 10, 22));
    if (field(texture, 0, 4) != 2) { violation("colour preload: texture handle names no Texture descriptor"); return 0x58; }
    if (((word >> 12) & 0xFF) != 187 || (word & 0xFFF) != 0) return 0x58;   // only RGBA8_UNORM, RGBA order is modelled
    const uint32_t width = static_cast<uint32_t>(field(texture, 32, 16)) + 1, height = static_cast<uint32_t>(field(texture, 48, 16)) + 1;
    const uint32_t swizzle = static_cast<uint32_t>(field(texture, 64, 12));
    const uint64_t surfaces = field(texture, 128, 64);
    if (surfaces == 0 || (surfaces & 31) != 0) { violation("colour preload: texture planes not 32-byte aligned"); return 0x58; }
    uint8_t plane[32] = {};
    if (!read_or_fault(as, surfaces, plane, 32, code, fault_at)) return kMemoryFault;
    if (field(plane, 0, 4) != 10 || field(plane, 4, 4) != 1 || field(plane, 24, 8) != 2) return 0x58;   // a generic RAW32 plane
    const uint32_t ordering = static_cast<uint32_t>(field(plane, 8, 4));
    if (ordering != 1 && ordering != 2) return 0x58;
    const uint64_t pointer = field(plane, 64, 64), row_stride = field(plane, 128, 32), plane_size = field(plane, 32, 32);
    out.assign(uint64_t{fb_width} * fb_height * 4, 0);
    for (uint32_t y = min_y; y <= max_y; ++y)
      for (uint32_t x = min_x; x <= max_x; ++x) {
        if (x >= width || y >= height) continue;
        // Linear: row by row; U-interleaved: 16x16 tiles of 1 KiB (ordering 1 is the block format's 1, linear 2 its 2).
        const uint64_t va = surface_address(ordering, pointer, row_stride, 4, x, y);
        if (va + 4 > pointer + plane_size) { violation("colour preload: texel outside the plane's size"); return 0x58; }
        uint8_t texel[4] = {};
        if (!read_or_fault(as, va, texel, 4, code, fault_at)) return kMemoryFault;
        uint8_t* tile = &out[(uint64_t{y} * fb_width + x) * 4];
        for (uint32_t c = 0; c < 4; ++c) {
          const uint32_t source = (swizzle >> (3 * c)) & 7;
          tile[c] = source < 4 ? texel[source] : source == 5 ? 0xFF : 0;
        }
        ++*pixels;
      }
    return 0;
  }
  uint32_t run_fullscreen(uint32_t as, uint64_t job, bool* mmu_fault, uint32_t* fault_code, uint64_t* fault_va) {
    uint32_t code = 0;
    auto memory_fault = [&](uint64_t va) {
      *mmu_fault = true;
      *fault_code = code;
      *fault_va = va;
      return code;
    };
    uint8_t rec[128] = {};
    if (!gpu_read(as, job, rec, 128, &code)) return memory_fault(job);
    FullscreenSeen seen{};
    const uint8_t* prim = rec + 32;
    seen.draw_mode = static_cast<uint32_t>(field(prim, 0, 8));
    seen.index_type = static_cast<uint32_t>(field(prim, 8, 3));
    seen.low_cull = field(prim, 16, 1) != 0;
    seen.high_cull = field(prim, 17, 1) != 0;
    seen.scissor_array = field(prim, 21, 1) != 0;
    seen.vertex_count = static_cast<uint32_t>(field(prim, 96, 32));
    seen.draw = field(rec + 48, 0, 64);
    seen.tiler = field(rec + 56, 0, 64);
    for (uint32_t i = 0; i < 4; ++i) seen.scissor[i] = static_cast<uint32_t>(field(rec + 104, 16 * i, 16));
    auto publish = [&] {
      std::lock_guard<std::mutex> guard(mutex_);
      last_fullscreen_ = seen;
      ++fullscreen_jobs_;
    };
    const bool mode_ok = (seen.draw_mode >= 1 && seen.draw_mode <= 6) || (seen.draw_mode >= 8 && seen.draw_mode <= 14);
    if (!mode_ok || seen.vertex_count == 0 || seen.vertex_count > 64) { publish(); violation("fullscreen job: draw mode or vertex count"); return 0x58; }
    if (seen.index_type != 0) violation("fullscreen job with an index type");
    if (seen.scissor_array) violation("fullscreen job with the scissor array enabled");
    if (seen.scissor[0] > seen.scissor[2] || seen.scissor[1] > seen.scissor[3]) violation("scissor minimum above its maximum");
    if (seen.draw == 0 || (seen.draw & 63) != 0) { publish(); violation("fullscreen job without a 64-byte aligned Draw record"); return 0x58; }
    if (seen.tiler == 0 || (seen.tiler & 63) != 0) { publish(); violation("fullscreen job without a 64-byte aligned Tiler Context"); return 0x58; }
    uint8_t tiler[192] = {};
    if (!gpu_read(as, seen.tiler, tiler, 192, &code)) { publish(); return memory_fault(seen.tiler); }
    uint8_t draw[128] = {};
    if (!gpu_read(as, seen.draw, draw, 128, &code)) { publish(); return memory_fault(seen.draw); }
    seen.depth_stencil = field(draw, 320, 64);
    seen.fragment_shader = field(draw + 64, 320, 64);
    if (field(draw, 64, 1) != 0) { publish(); violation("fullscreen Draw record names the vertex packet"); return 0x58; }
    seen.vertex_array = field(draw, 64 + 6, 58) << 6;
    if (seen.vertex_array == 0) { publish(); violation("fullscreen Draw record without a vertex array"); return 0x58; }
    uint8_t vertices[2048] = {};
    if (!gpu_read(as, seen.vertex_array, vertices, 2048, &code)) { publish(); return memory_fault(seen.vertex_array); }
    for (uint32_t c = 0; c < 4; ++c) {
      seen.first_position[c] = static_cast<uint32_t>(field(vertices, 32 * c, 32));
      seen.first_texcoord[c] = static_cast<uint32_t>(field(vertices + 1024, 32 * c, 32));
    }
    publish();
    uint64_t fault_at = 0;
    const uint32_t result = check_fragment_draw(as, draw, "fullscreen", &code, &fault_at);
    if (result == kMemoryFault) return memory_fault(fault_at);
    return result;
  }
  uint32_t run_malloc_vertex(uint32_t as, uint64_t job, bool* mmu_fault, uint32_t* fault_code, uint64_t* fault_va) {
    uint32_t code = 0;
    auto memory_fault = [&](uint64_t va) {
      *mmu_fault = true;
      *fault_code = code;
      *fault_va = va;
      return code;
    };
    uint8_t rec[384] = {};
    if (!gpu_read(as, job, rec, 384, &code)) return memory_fault(job);
    MallocVertexSeen seen{};
    const uint8_t* prim = rec + 32;
    seen.draw_mode = static_cast<uint32_t>(field(prim, 0, 8));
    seen.index_type = static_cast<uint32_t>(field(prim, 8, 3));
    seen.point_size_format = static_cast<uint32_t>(field(prim, 11, 2));
    seen.rotating = field(prim, 15, 1) != 0;
    seen.low_cull = field(prim, 16, 1) != 0;
    seen.high_cull = field(prim, 17, 1) != 0;
    seen.secondary = field(prim, 18, 1) != 0;
    seen.restart = field(prim, 19, 1) != 0;
    seen.base_vertex = static_cast<int32_t>(static_cast<uint32_t>(field(prim, 32, 32)));
    seen.instance_offset = static_cast<uint32_t>(field(prim, 64, 32));
    seen.index_count = static_cast<uint32_t>(field(prim, 96, 32));
    seen.instance_count = static_cast<uint32_t>(field(rec + 48, 0, 32));
    seen.packet_stride = static_cast<uint32_t>(field(rec + 52, 0, 16));
    seen.attribute_stride = static_cast<uint32_t>(field(rec + 52, 16, 16));
    seen.tiler = field(rec + 56, 0, 64);
    for (uint32_t i = 0; i < 4; ++i) seen.scissor[i] = static_cast<uint32_t>(field(rec + 104, 16 * i, 16));
    seen.primitive_size = static_cast<uint32_t>(field(rec + 112, 0, 32));
    seen.indices = field(rec + 120, 0, 64);
    const uint8_t* draw = rec + 128;
    seen.flags0 = static_cast<uint32_t>(field(draw, 0, 32));
    seen.flags1 = static_cast<uint32_t>(field(draw, 32, 32));
    seen.depth_stencil = field(draw, 320, 64);
    seen.blend_count = static_cast<uint32_t>(field(draw, 384, 4));
    seen.blend = field(draw, 388, 60) << 4;
    seen.fragment_shader = field(draw + 64, 320, 64);
    seen.position_shader = field(rec + 256, 320, 64);
    seen.varying_shader = field(rec + 320, 320, 64);
    {
      std::lock_guard<std::mutex> guard(mutex_);
      last_malloc_vertex_ = seen;
      ++malloc_vertex_jobs_;
    }
    const bool mode_ok = (seen.draw_mode >= 1 && seen.draw_mode <= 6) || (seen.draw_mode >= 8 && seen.draw_mode <= 14);
    if (!mode_ok) { violation("malloc vertex job with a draw mode v9 does not have"); return 0x58; }
    if (seen.index_count == 0 || seen.instance_count == 0) { violation("malloc vertex job without vertices or instances"); return 0x58; }
    static constexpr uint32_t kIndexBytes[8] = {0, 1, 2, 4, 0, 0, 0, 0};
    const uint32_t index_bytes = kIndexBytes[seen.index_type];
    if ((index_bytes == 0) != (seen.indices == 0) || (seen.index_type > 3)) { violation("index buffer and index type disagree"); return 0x58; }
    if (seen.restart && index_bytes == 0) violation("primitive restart without indices");
    if (index_bytes != 0) {
      if ((seen.indices & (index_bytes - 1)) != 0) violation("index buffer not aligned to its index size");
      const uint64_t last = seen.indices + uint64_t{seen.index_count} * index_bytes - 1;
      uint8_t probe[4] = {};
      if (!gpu_read(as, seen.indices & ~uint64_t{3}, probe, 4, &code)) return memory_fault(seen.indices);
      if (!gpu_read(as, last & ~uint64_t{3}, probe, 4, &code)) return memory_fault(last);
    }
    if (seen.tiler == 0 || (seen.tiler & 63) != 0) { violation("malloc vertex job without a 64-byte aligned Tiler Context"); return 0x58; }
    uint8_t tiler[192] = {};
    if (!gpu_read(as, seen.tiler, tiler, 192, &code)) return memory_fault(seen.tiler);
    if (seen.secondary ? (seen.attribute_stride == 0 || seen.packet_stride != seen.attribute_stride + 16)
                       : (seen.packet_stride != 16 || seen.attribute_stride != 0))
      violation("vertex packet allocation strides break 11.5");
    if (field(draw, 64, 1) != 1) violation("IDVS Draw record without the vertex packet flag");
    if (seen.scissor[0] > seen.scissor[2] || seen.scissor[1] > seen.scissor[3]) violation("scissor minimum above its maximum");
    uint8_t program[32] = {};
    uint64_t fault_at = 0;
    uint32_t result = check_program(as, seen.position_shader, 3, "position shader", program, &code, &fault_at);
    if (result == kMemoryFault) return memory_fault(fault_at);
    if (result != 0) return result;
    if (field(program, 8, 2) != 1) violation("position shader without the half warp limit");
    if (seen.secondary) {
      result = check_program(as, seen.varying_shader, 3, "varying shader", program, &code, &fault_at);
      if (result == kMemoryFault) return memory_fault(fault_at);
      if (result != 0) return result;
      if (field(program, 8, 2) != 0) violation("varying shader without the full warp limit");
    }
    result = check_fragment_draw(as, draw, "draw", &code, &fault_at);
    if (result == kMemoryFault) return memory_fault(fault_at);
    if (result != 0 || shading == nullptr) return result;
    result = shading->vertex_job(as, job, rec, &code, &fault_at);
    if (result == kShadingMemoryFault) return memory_fault(fault_at);
    return result;
  }

  // 0: done; otherwise the exception code.
  uint32_t run_compute(uint32_t as, uint64_t job, bool* mmu_fault, uint32_t* fault_code, uint64_t* fault_va) {
    uint8_t payload[96] = {};
    uint32_t code = 0;
    auto memory_fault = [&](uint64_t va) {
      *mmu_fault = true;
      *fault_code = code;
      *fault_va = va;
      return code;
    };
    if (!gpu_read(as, job + 32, payload, 96, &code)) return memory_fault(job + 32);
    ComputeSeen seen{};
    for (uint32_t a = 0; a < 3; ++a) {
      seen.size[a] = static_cast<uint32_t>(field(payload, 10 * a, 10)) + 1;
      seen.count[a] = static_cast<uint32_t>(field(payload, 64 + 32 * a, 32));
      seen.offset[a] = static_cast<uint32_t>(field(payload, 160 + 32 * a, 32));
    }
    seen.merging = field(payload, 31, 1) != 0;
    seen.task_increment = static_cast<uint32_t>(field(payload, 32, 14));
    seen.task_axis = static_cast<uint32_t>(field(payload, 46, 2));
    const uint8_t* env = payload + 32;
    seen.fau_count = static_cast<uint32_t>(field(env, 32, 8));
    seen.resources = field(env, 256, 64);
    seen.shader = field(env, 320, 64);
    seen.thread_storage = field(env, 384, 64);
    seen.fau = field(env, 448, 64);
    if (seen.task_increment == 0) violation("compute job with task increment 0");
    if (seen.task_axis > 2) violation("compute job with an unknown task axis");
    if (seen.count[0] == 0 || seen.count[1] == 0 || seen.count[2] == 0) violation("compute job with a zero workgroup count");
    if (seen.fau_count != 0 && seen.fau == 0) violation("FAU count without an FAU address");
    if ((seen.resources & 63) % 4 != 0) violation("resource table count not padded to 4");
    if (seen.shader == 0 || (seen.shader & 31) != 0) {
      violation("Shader Program pointer 0 or not 32-byte aligned");
      return 0x58;
    }
    if (seen.thread_storage == 0 || (seen.thread_storage & 63) != 0) {
      violation("compute job without a 64-byte aligned Local Storage descriptor");
      return 0x58;
    }
    uint8_t program[32] = {}, storage[32] = {};
    if (!gpu_read(as, seen.shader, program, 32, &code)) return memory_fault(seen.shader);
    if (!gpu_read(as, seen.thread_storage, storage, 32, &code)) return memory_fault(seen.thread_storage);
    seen.register_allocation = static_cast<uint32_t>(field(program, 30, 2));
    seen.tls_size = static_cast<uint32_t>(field(storage, 0, 5));
    seen.wls_instances_log2 = static_cast<uint32_t>(field(storage, 32, 5));
    seen.wls_scale = static_cast<uint32_t>(field(storage, 40, 5));
    {
      std::lock_guard<std::mutex> guard(mutex_);
      last_compute_ = seen;
      ++compute_jobs_;
    }
    if (field(program, 0, 4) != 8 || field(program, 4, 4) != 1) {
      violation("compute job whose Shader Program is not a compute shader");
      return 0x58;
    }
    if (seen.register_allocation != 0 && seen.register_allocation != 2) violation("Shader Program register allocation neither 0 nor 2");
    if (field(storage, 124, 4) != 1) violation("Local Storage TLS address mode not packed");
    const uint64_t tls_base = field(storage, 64, 48);
    if (seen.tls_size != 0 && (tls_base == 0 || (tls_base & 4095) != 0)) violation("TLS base 0 or not 4 KiB aligned");
    const uint64_t binary = field(program, 64, 64);
    uint8_t code_bytes[16] = {};
    if (binary == 0) return 0x58;
    if (!gpu_read(as, binary, code_bytes, 16, &code)) return memory_fault(binary);
    if (field(code_bytes, 0, 32) != kFakeProgramMagic || field(code_bytes, 32, 32) != kFakeOpStoreGlobalId) return 0x58;
    const uint32_t handle = static_cast<uint32_t>(field(code_bytes, 64, 32));
    // The buffer named by the handle: resource entry `table`, then descriptor `index` of its array, a Buffer of type Simple.
    const uint64_t table = seen.resources & ~uint64_t{63};
    const uint32_t entries = static_cast<uint32_t>(seen.resources & 63);
    const uint32_t table_number = handle >> 24, index = handle & 0xFFFFFF;
    if (table == 0 || table_number >= entries) return 0x58;
    uint8_t entry[16] = {};
    if (!gpu_read(as, table + 16ull * table_number, entry, 16, &code)) return memory_fault(table + 16ull * table_number);
    const uint64_t descriptors = field(entry, 0, 56);
    const uint64_t descriptors_bytes = field(entry, 64, 64);
    if (field(entry, 56, 1) != 1 || descriptors == 0 || (uint64_t{index} + 1) * 32 > descriptors_bytes) return 0x58;
    uint8_t buffer[32] = {};
    if (!gpu_read(as, descriptors + 32ull * index, buffer, 32, &code)) return memory_fault(descriptors + 32ull * index);
    if (field(buffer, 0, 4) != 9 || field(buffer, 4, 4) != 1) return 0x58;
    const uint64_t buffer_size = field(buffer, 32, 32), buffer_address = field(buffer, 64, 64);
    const uint64_t width = uint64_t{seen.size[0]} * seen.count[0], height = uint64_t{seen.size[1]} * seen.count[1];
    uint64_t invocations = 0;
    for (uint32_t wz = 0; wz < seen.count[2]; ++wz)
      for (uint32_t wy = 0; wy < seen.count[1]; ++wy)
        for (uint32_t wx = 0; wx < seen.count[0]; ++wx)
          for (uint32_t lz = 0; lz < seen.size[2]; ++lz)
            for (uint32_t ly = 0; ly < seen.size[1]; ++ly)
              for (uint32_t lx = 0; lx < seen.size[0]; ++lx) {
                const uint64_t x = uint64_t{wx} * seen.size[0] + lx, y = uint64_t{wy} * seen.size[1] + ly, z = uint64_t{wz} * seen.size[2] + lz;
                const uint64_t gx = x + uint64_t{seen.offset[0]} * seen.size[0], gy = y + uint64_t{seen.offset[1]} * seen.size[1],
                               gz = z + uint64_t{seen.offset[2]} * seen.size[2];
                const uint64_t linear = x + width * (y + height * z);
                if (4 * linear + 4 > buffer_size) return 0x58;   // out of the buffer's bounds
                if (!gpu_write(as, buffer_address + 4 * linear, gx + 1000 * gy + 1000000 * gz, 4, &code)) return memory_fault(buffer_address + 4 * linear);
                ++invocations;
              }
    std::lock_guard<std::mutex> guard(mutex_);
    compute_invocations_ += invocations;
    return 0;
  }

  // Runs the running chain of slot n until it ends, fails or hangs. The memory is read and written without the model's lock (translate() takes it).
  void execute(uint32_t n) {
    using namespace hardware::mali_valhall_jm;
    const uint32_t base = reg::job_slot(n);
    uint64_t job;
    uint32_t config, index;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!slots_[n].active) return;
      job = slots_[n].job;
      index = slots_[n].index;
      config = static_cast<uint32_t>(regs_.peek(base + reg::kJsConfig));
    }
    const uint32_t as = config & 0xF;
    const bool write_back = (config & (1u << 15)) == 0;
    uint32_t status = 0x01;   // DONE
    bool hung = false, mmu_fault = false;
    uint32_t fault_code = 0;
    uint64_t fault_va = 0;
    for (uint32_t guard_count = 0; job != 0; ++guard_count) {
      if (guard_count > 70000) { violation("job chain does not end"); status = 0x40; break; }
      {
        std::lock_guard<std::mutex> guard(mutex_);
        bool hang = false;
        for (uint64_t h : hang_at) hang |= h == job;
        if (hang) { hung = true; slots_[n].job = job; slots_[n].index = index; break; }
      }
      if ((job & 127) != 0) { violation("job record not 128-byte aligned"); status = 0x40; break; }
      uint8_t header[32 + 24] = {};
      uint32_t code = 0;
      if (!gpu_read(as, job, header, 32, &code)) { status = code; mmu_fault = true; fault_code = code; fault_va = job; break; }
      const uint32_t type = static_cast<uint32_t>(field(header, 129, 7));
      const uint32_t job_index = static_cast<uint32_t>(field(header, 144, 16));
      const uint32_t dep1 = static_cast<uint32_t>(field(header, 160, 16)), dep2 = static_cast<uint32_t>(field(header, 176, 16));
      const uint64_t next = field(header, 192, 64);
      ++index;
      if (job_index == 0 || dep1 >= job_index || dep2 >= job_index) violation("job dependency not on an earlier job");
      uint32_t fail = 0;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        for (const auto& f : fail_at) if (f.first == job) fail = f.second;
        jobs_run_.push_back({n, job, type});
      }
      if (fail == 0 && type == 2) {   // write value
        if (!gpu_read(as, job + 32, header + 32, 24, &code)) { fail = code; mmu_fault = true; fault_code = code; fault_va = job + 32; }
        else {
          const uint64_t target = field(header + 32, 0, 64);
          const uint32_t kind = static_cast<uint32_t>(field(header + 32, 64, 32));
          const uint64_t immediate = field(header + 32, 128, 64);
          static constexpr uint32_t kWidth[8] = {0, 8, 8, 8, 1, 2, 4, 8};
          if (kind == 0 || kind > 7) fail = 0x40;
          else {
            uint64_t value = immediate;
            {
              std::lock_guard<std::mutex> guard(mutex_);
              if (kind == 1) value = cycles_;
              if (kind == 2) value = timestamp_;
            }
            if (kind == 3) value = 0;
            if ((target & (kWidth[kind] - 1)) != 0) fail = 0x56;   // INSTR_ALIGN_FAULT stands in for a misaligned write (not documented)
            else if (!gpu_write(as, target, value, kWidth[kind], &code)) { fail = code; mmu_fault = true; fault_code = code; fault_va = target; }
          }
        }
      } else if (fail == 0 && type == 3) {
        std::lock_guard<std::mutex> guard(mutex_);
        ++cache_flush_jobs_;
      } else if (fail == 0 && type == 4) {
        fail = run_compute(as, job, &mmu_fault, &fault_code, &fault_va);
      } else if (fail == 0 && type == 9) {
        fail = run_fragment(as, job, &mmu_fault, &fault_code, &fault_va);
      } else if (fail == 0 && type == 11) {
        fail = run_malloc_vertex(as, job, &mmu_fault, &fault_code, &fault_va);
      } else if (fail == 0 && type == 12) {
        fail = run_fullscreen(as, job, &mmu_fault, &fault_code, &fault_va);
      } else if (fail == 0 && type != 1 && type != 0) {
        std::lock_guard<std::mutex> guard(mutex_);
        ++unmodelled_jobs_;
      }
      if (fail != 0) {
        status = fail;
        if (write_back) {
          uint32_t ignored = 0;
          (void)gpu_write(as, job, fail, 4, &ignored);
          (void)gpu_write(as, job + 8, mmu_fault ? fault_va : job, 8, &ignored);
        }
        std::lock_guard<std::mutex> guard(mutex_);
        slots_[n].job = job;
        break;
      }
      if (write_back) {
        uint32_t ignored = 0;
        (void)gpu_write(as, job, 0x01, 4, &ignored);
      }
      job = next;
    }
    if (hung) return;
    if (mmu_fault) raise_mmu_fault(as, fault_va, fault_code);
    uint32_t start = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      Slot& slot = slots_[n];
      slot.active = false;
      poke64(base + reg::kJsHead, slot.job);
      regs_.poke(base + reg::kJsStatus, status);
      if (status == 0x01) {
        regs_.poke_bits(reg::kJobIrqRawstat, 1u << n);
        if (try_start_locked(n)) start = 1;
      } else {
        slot.halted = true;
        regs_.poke_bits(reg::kJobIrqRawstat, 1u << (16 + n));
      }
    }
    if (on_job_interrupt) on_job_interrupt();
    if (start && !hold_jobs) execute(n);
  }
  void gpu_command(uint32_t command) {
    using namespace hardware::mali_valhall_jm;
    bool raise = false;
    switch (command) {
      case reg::kGpuCommandSoftReset:
      case reg::kGpuCommandHardReset: {
        const bool works = command == reg::kGpuCommandSoftReset ? soft_reset_works : hard_reset_works;
        (command == reg::kGpuCommandSoftReset ? soft_resets_ : hard_resets_)++;
        if (!works) return;
        reset_device();
        regs_.poke_bits(reg::kGpuIrqRawstat, 1u << 8);
        raise = true;
        break;
      }
      case reg::kGpuCommandSetProtectedMode: {
        // 15.7 entry: every slot empty, the counters off, the shader cores down, and no full (ACE) coherency.
        std::lock_guard<std::mutex> guard(mutex_);
        for (uint32_t n = 0; n < kSlots; ++n) {
          if (slots_[n].active || regs_.peek(reg::job_slot(n) + reg::kJsCommandNext) != 0) violations_.push_back("SET_PROTECTED_MODE with a job slot busy");
        }
        if ((regs_.peek(reg::kPrfcntConfig) & 0xF) != 0) violations_.push_back("SET_PROTECTED_MODE with the performance counters on");
        if (regs_.peek(reg::kCoherencyEnable) == 1) violations_.push_back("SET_PROTECTED_MODE with ACE coherency");
        if (regs_.peek(reg::kShaderReady) != 0 || regs_.peek(reg::kShaderReady + 4) != 0) violations_.push_back("SET_PROTECTED_MODE with shader cores powered");
        ++protected_entries_;
        if (protected_mode_works) regs_.poke_bits(reg::kGpuStatus, 1u << 7);
        break;
      }
      case reg::kGpuCommandCycleCountStart: regs_.poke_bits(reg::kGpuStatus, 1u << 6); break;
      case reg::kGpuCommandCycleCountStop: regs_.poke_bits(reg::kGpuStatus, 0, 1u << 6); break;
      case reg::kGpuCommandCleanCaches:
      case reg::kGpuCommandCleanInvCaches:
        ++cleans_;
        if (clean_completes) {
          regs_.poke_bits(reg::kGpuIrqRawstat, 1u << 17);
          raise = true;
        }
        break;
      case reg::kGpuCommandPerfcntSample:
        ++samples_;
        if (sample_completes) {
          if (sample_writes) write_sample();
          regs_.poke_bits(reg::kGpuIrqRawstat, 1u << 16);
          raise = true;
        }
        break;
      default: break;
    }
    if (raise && on_gpu_interrupt) on_gpu_interrupt();
  }
  void write_sample() {
    using namespace hardware::mali_valhall_jm;
    const uint32_t config = static_cast<uint32_t>(regs_.peek(reg::kPrfcntConfig));
    if ((config & 0xF) == 0) {
      violation("PERFCNT_SAMPLE with the counters off");
      return;
    }
    const uint32_t as = (config >> 4) & 0xF;
    const uint64_t base = regs_.peek(reg::kPrfcntBase) | (regs_.peek(reg::kPrfcntBase + 4) << 32);
    const uint32_t slices = ((config_.mem_features >> 8) & 0xF) + 1;
    const uint32_t cores = config_.shader_present ? 64 - static_cast<uint32_t>(__builtin_clzll(config_.shader_present)) : 0;
    const uint32_t blocks = 2 + slices + cores;
    for (uint32_t b = 0; b < blocks; ++b) {
      uint32_t enable;
      bool present = true;
      if (b == 0) enable = static_cast<uint32_t>(regs_.peek(reg::kPrfcntJmEn));
      else if (b == 1) enable = static_cast<uint32_t>(regs_.peek(reg::kPrfcntTilerEn));
      else if (b < 2 + slices) enable = static_cast<uint32_t>(regs_.peek(reg::kPrfcntMmuL2En));
      else {
        enable = static_cast<uint32_t>(regs_.peek(reg::kPrfcntShaderEn));
        present = ((config_.shader_present >> (b - 2 - slices)) & 1) != 0;
      }
      for (uint32_t e = 0; e < 64; ++e) {
        uint32_t value = 0;
        if (present && e == 2) value = enable;
        else if (present && e >= 4 && ((enable >> (e / 4)) & 1)) value = (samples_ << 20) | (b << 8) | e;
        uint32_t fault = 0;
        if (!gpu_write32(as, base + (uint64_t{b} * 64 + e) * 4, value, &fault)) {
          violation("counter sample does not translate");
          return;
        }
      }
    }
  }
  void as_command(uint32_t n, uint32_t command) {
    using namespace hardware::mali_valhall_jm;
    const uint32_t base = reg::address_space(n);
    const uint64_t lockaddr = regs_.peek(base + reg::kAsLockaddr) | (regs_.peek(base + reg::kAsLockaddr + 4) << 32);
    AsState next;
    next.transtab = regs_.peek(base + reg::kAsTranstab) | (regs_.peek(base + reg::kAsTranstab + 4) << 32);
    next.memattr = regs_.peek(base + reg::kAsMemattr) | (regs_.peek(base + reg::kAsMemattr + 4) << 32);
    next.transcfg = regs_.peek(base + reg::kAsTranscfg) | (regs_.peek(base + reg::kAsTranscfg + 4) << 32);
    next.updated = true;
    std::lock_guard<std::mutex> guard(mutex_);
    if (as_stuck[n]) violations_.push_back("AS command while AS_ACTIVE");
    if ((config_.as_present & (1u << n)) == 0) violations_.push_back("command to an absent address space");
    as_commands_.push_back({n, command, lockaddr});
    switch (command) {
      case reg::kAsCommandUpdate: active_[n] = next; break;
      case reg::kAsCommandLock:
        if ((lockaddr & 0x3F) < 14 || (lockaddr & 0x3F) > 47) violations_.push_back("LOCKADDR size outside 14..47");
        locked_[n] = true;
        break;
      case reg::kAsCommandUnlock: locked_[n] = false; break;
      case reg::kAsCommandFlushPt:
      case reg::kAsCommandFlushMem:
        if (!locked_[n]) violations_.push_back("flush without a LOCK");
        locked_[n] = false;
        break;
      case reg::kAsCommandNop: break;
      default: violations_.push_back("unknown AS command"); break;
    }
  }

  Config config_;
  DmaArena* memory_;
  RegisterModel regs_;
  mutable std::mutex mutex_;
  uint32_t soft_resets_ = 0, hard_resets_ = 0, cleans_ = 0, samples_ = 0, protected_entries_ = 0;
  uint64_t cycles_ = 0, timestamp_ = 0;
  AsState active_[16];
  bool locked_[16] = {};
  std::vector<AsCommand> as_commands_;
  Slot slots_[kSlots];
  std::vector<StartedChain> started_;
  std::vector<RunJob> jobs_run_;
  uint32_t soft_stops_ = 0, hard_stops_ = 0, cache_flush_jobs_ = 0, unmodelled_jobs_ = 0, compute_jobs_ = 0;
  uint64_t compute_invocations_ = 0;
  ComputeSeen last_compute_{};
  FragmentSeen last_fragment_{};
  uint32_t fragment_jobs_ = 0;
  MallocVertexSeen last_malloc_vertex_{};
  uint32_t malloc_vertex_jobs_ = 0;
  FullscreenSeen last_fullscreen_{};
  uint32_t fullscreen_jobs_ = 0;
  std::vector<std::string> violations_;
};

}  // namespace drivertest

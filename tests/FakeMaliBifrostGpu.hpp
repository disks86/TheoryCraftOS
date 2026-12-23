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

// Host tests only: a model of the register window of an Arm Mali Bifrost GPU, written from docs/Hardware/Arm/MaliBifrost.md and its Registers companion
// (sections 5, 6, 7, 9, 14, 15), not from the driver. It is a RegisterModel whose registers behave as the document says, so that the driver's sequences
// can be checked by their exact writes and by what the "GPU" did.
//
// Assumptions of this model (each a reading of the document, with a switch where the driver must cope with the other outcome):
//   - GPU_INT_STAT, JOB_INT_STAT and MMU_INT_STAT read RAWSTAT & MASK; the _CLEAR registers clear RAWSTAT bits written as 1.
//   - GPU_CMD SOFT_RESET / HARD_RESET: after `reset_delay_us` of the fake clock the GPU is back at its reset state (every domain off, config registers at
//     their reset values, address spaces unconfigured, COHERENCY_ENABLE at `coherency_reset`) and RAWSTAT bit 8 sets. `soft_reset_never_completes` and
//     `hard_reset_never_completes` keep the bit from setting. A reset while protected mode is on leaves it on when `protected_survives_reset`.
//   - PWRON_LO: the domains in the bitmap (masked by PRESENT) become READY after `power_delay_us`, with PWRTRANS set meanwhile; `stuck_on` keeps the bits
//     of a domain from becoming ready. PWROFF_LO clears READY after `power_delay_us`; `stuck_off` keeps PWRTRANS set.
//   - GPU_CMD CLEAN_CACHES / CLEAN_INV_CACHES set RAWSTAT bit 17 after `clean_delay_us` (`clean_never_completes`: never).
//   - GPU_CMD CYCLE_COUNT_START / STOP set and clear GPU_STATUS bit 6, and the cycle counter counts the fake clock's microseconds while it is set.
//   - AS_COMMAND: AS_STATUS bit 0 reads 1 for `as_busy_reads` reads after every command (`as_stuck`: for ever). UPDATE latches TRANSTAB, MEMATTR and
//     TRANSCFG as the address space's active configuration; LOCK records the region; FLUSH_PT and FLUSH_MEM end it.
//   - A reset sets PERFCNT_BASE, PERFCNT_CFG and the four PRFCNT_*_EN registers back to 0 (the configuration is lost, section 15). PERFCNT_CLEAR and
//     PERFCNT_SAMPLE are left to `on_command` (FakeMaliBifrostCounters.hpp); without one they do nothing.
#pragma once
#include <stdint.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

namespace drivertest {

namespace mbr = hardware::mali_bifrost::reg;

class FakeMaliBifrostGpu {
 public:
  struct Config {
    uint32_t gpu_id = 0x74021000;   // Mali-G52 r1 r1p0 by default (arch 7.4, product 2, revision 0x1000)
    uint32_t l2_features = 0x07120206, core_features = 0x00000002, tiler_features = 0x00000809, mem_features = 0x00000101, mmu_features = 0x00002830;
    uint32_t as_present = 0xFF, js_present = 0x7;
    uint32_t thread_max_threads = 0, thread_max_workgroup_size = 0, thread_max_barrier_size = 0, thread_features = 0, thread_tls_alloc = 0;
    uint32_t texture_features[4] = {0x00FE001E, 0x0000FFFF, 0x9F81FFFF, 0};
    uint32_t afbc_features = 0;
    uint32_t js_features[3] = {0x20E, 0x1FE, 0x7E};
    uint32_t shader_present = 0x3, tiler_present = 1, l2_present = 1, stack_present = 0x1;
    uint32_t coherency_features = 0x1;   // ACE-Lite
    uint32_t coherency_reset = 31;
    uint32_t jm_config_reset = 0, shader_config_reset = 0, tiler_config_reset = 0, l2_mmu_config_reset = 0;
  };

  // --- Switches (see the assumptions above).
  uint64_t reset_delay_us = 20;
  bool soft_reset_never_completes = false;
  bool hard_reset_never_completes = false;
  bool protected_survives_reset = false;
  uint64_t power_delay_us = 5;
  uint32_t stuck_on_l2 = 0, stuck_on_shader = 0, stuck_on_tiler = 0;
  uint32_t stuck_off_l2 = 0, stuck_off_shader = 0, stuck_off_tiler = 0;
  uint64_t clean_delay_us = 30;
  bool clean_never_completes = false;
  uint32_t as_busy_reads = 1;
  bool as_stuck = false;

  struct AsState {
    uint64_t transtab = 0, memattr = 0, transcfg = 0;   // the latched (active) configuration
    bool locked = false;
    uint64_t lockaddr = 0;
    uint32_t busy_reads_left = 0;
    std::vector<uint32_t> commands;
    std::vector<uint64_t> flushed_regions;   // LOCKADDR values of the regions ended by a flush
  };

  RegisterModel regs;
  FakeDriverTime& time;
  Config config;
  uint32_t soft_resets = 0, hard_resets = 0, cleans = 0, clean_invalidates = 0;
  bool protected_mode = false;
  AsState as_state[16];
  // Hooks for the job manager model (FakeMaliBifrostJobManager.hpp): a reset completed; an AS_COMMAND was written (after it took effect).
  std::function<void()> on_reset;
  std::function<void(uint32_t as, uint32_t command)> on_as_command;
  // Every GPU_CMD written, after the model's own handling (the counter model takes PERFCNT_CLEAR and PERFCNT_SAMPLE here).
  std::function<void(uint32_t command)> on_command;

  explicit FakeMaliBifrostGpu(FakeDriverTime& clock) : FakeMaliBifrostGpu(clock, Config{}) {}
  FakeMaliBifrostGpu(FakeDriverTime& clock, const Config& cfg, EventLog* log = nullptr) : regs("gpu", mbr::kWindowBytes, log), time(clock), config(cfg) {
    build();
  }

  // Product presets: GPU_ID values of section 1 (arch major, arch minor, product major; revision given).
  static uint32_t gpu_id(uint32_t arch_major, uint32_t arch_minor, uint32_t product_major, uint16_t revision) {
    return arch_major << 28 | arch_minor << 24 | product_major << 16 | revision;
  }

  uint32_t ready(uint32_t domain_ready_lo) const { return static_cast<uint32_t>(regs.peek(domain_ready_lo)); }
  uint32_t raw_gpu_irq() const { return static_cast<uint32_t>(regs.peek(mbr::kGpuIntRawstat)); }
  // The device raises a GPU interrupt cause (a fault, for instance).
  void raise_gpu(uint32_t bits) { regs.poke_bits(mbr::kGpuIntRawstat, bits); }
  void set_gpu_fault(uint32_t status, uint64_t address) {
    regs.poke(mbr::kGpuFaultStatus, status);
    regs.poke(mbr::kGpuFaultAddressLo, static_cast<uint32_t>(address));
    regs.poke(mbr::kGpuFaultAddressHi, static_cast<uint32_t>(address >> 32));
  }
  void set_as_fault(uint32_t as, uint32_t status, uint64_t address) {
    regs.poke(mbr::as(as, mbr::kAsFaultstatus), status);
    regs.poke(mbr::as(as, mbr::kAsFaultaddressLo), static_cast<uint32_t>(address));
    regs.poke(mbr::as(as, mbr::kAsFaultaddressHi), static_cast<uint32_t>(address >> 32));
  }

 private:
  void irq_block(uint32_t raw, uint32_t clear, uint32_t mask, uint32_t stat) {
    regs.define(raw);
    regs.define(clear).write_one_to_clear().clears(raw);
    regs.define(mask);
    regs.define(stat).read_only().on_read([this, raw, mask](uint64_t) { return regs.peek(raw) & regs.peek(mask); });
  }

  void power_domain(uint32_t present, uint32_t ready, uint32_t pwron, uint32_t pwroff, uint32_t trans, const uint32_t* stuck_on, const uint32_t* stuck_off) {
    regs.define(ready).read_only();
    regs.define(trans).read_only();
    regs.define(pwron).on_write([=, this](uint64_t value) {
      const uint32_t bits = static_cast<uint32_t>(value) & static_cast<uint32_t>(regs.peek(present));
      regs.poke_bits(trans, bits);
      time.at(power_delay_us, [=, this] {
        const uint32_t good = bits & ~*stuck_on;
        regs.poke_bits(ready, good);
        regs.poke_bits(trans, 0, good);
      });
    });
    regs.define(pwroff).on_write([=, this](uint64_t value) {
      const uint32_t bits = static_cast<uint32_t>(value) & static_cast<uint32_t>(regs.peek(present));
      regs.poke_bits(trans, bits);
      time.at(power_delay_us, [=, this] {
        regs.poke_bits(ready, 0, bits);
        regs.poke_bits(trans, 0, bits & ~*stuck_off);
      });
    });
  }

  void reset_state() {
    for (uint32_t r : {mbr::kShaderReadyLo, mbr::kTilerReadyLo, mbr::kL2ReadyLo, mbr::kShaderPwrtransLo, mbr::kTilerPwrtransLo, mbr::kL2PwrtransLo}) regs.poke(r, 0);
    regs.poke(mbr::kJmConfig, config.jm_config_reset);
    regs.poke(mbr::kShaderConfig, config.shader_config_reset);
    regs.poke(mbr::kTilerConfig, config.tiler_config_reset);
    regs.poke(mbr::kL2MmuConfig, config.l2_mmu_config_reset);
    regs.poke(mbr::kCoherencyEnable, config.coherency_reset);
    regs.poke(mbr::kGpuStatus, protected_mode ? mbr::kGpuStatusProtectedModeActive : 0);
    for (uint32_t r : {mbr::kPerfcntBaseLo, mbr::kPerfcntBaseHi, mbr::kPerfcntCfg, mbr::kPrfcntJmEn, mbr::kPrfcntShaderEn, mbr::kPrfcntTilerEn,
                       mbr::kPrfcntMmuL2En})
      regs.poke(r, 0);
    cycles();
    cycle_running_ = false;   // (a reset stops the cycle counter: GPU_STATUS bit 6 reads 0)
    for (AsState& s : as_state) s = AsState();
    if (on_reset) on_reset();
  }

  void build() {
    const Config& c = config;
    auto ro = [this](uint32_t offset, uint32_t value) { regs.define(offset).reset_value(value).read_only(); };
    ro(mbr::kGpuId, c.gpu_id);
    ro(mbr::kL2Features, c.l2_features);
    ro(mbr::kCoreFeatures, c.core_features);
    ro(mbr::kTilerFeatures, c.tiler_features);
    ro(mbr::kMemFeatures, c.mem_features);
    ro(mbr::kMmuFeatures, c.mmu_features);
    ro(mbr::kAsPresent, c.as_present);
    ro(mbr::kJsPresent, c.js_present);
    ro(mbr::kThreadMaxThreads, c.thread_max_threads);
    ro(mbr::kThreadMaxWorkgroupSize, c.thread_max_workgroup_size);
    ro(mbr::kThreadMaxBarrierSize, c.thread_max_barrier_size);
    ro(mbr::kThreadFeatures, c.thread_features);
    ro(mbr::kThreadTlsAlloc, c.thread_tls_alloc);
    for (uint32_t n = 0; n < 4; ++n) ro(mbr::texture_features(n), c.texture_features[n]);
    ro(mbr::kAfbcFeatures, c.afbc_features);
    for (uint32_t n = 0; n < 16; ++n) ro(mbr::js_features(n), n < 3 ? c.js_features[n] : 0);
    ro(mbr::kShaderPresentLo, c.shader_present);
    ro(mbr::kShaderPresentHi, 0);
    ro(mbr::kTilerPresentLo, c.tiler_present);
    ro(mbr::kTilerPresentHi, 0);
    ro(mbr::kL2PresentLo, c.l2_present);
    ro(mbr::kL2PresentHi, 0);
    ro(mbr::kStackPresentLo, c.stack_present);
    ro(mbr::kStackPresentHi, 0);
    ro(mbr::kCoherencyFeatures, c.coherency_features);
    regs.define(mbr::kCoherencyEnable).reset_value(c.coherency_reset);
    regs.define(mbr::kGpuStatus).read_only();
    regs.define(mbr::kGpuFaultStatus).read_only();
    regs.define(mbr::kLatestFlushId).read_only();
    regs.define(mbr::kJmConfig).reset_value(c.jm_config_reset);
    regs.define(mbr::kShaderConfig).reset_value(c.shader_config_reset);
    regs.define(mbr::kTilerConfig).reset_value(c.tiler_config_reset);
    regs.define(mbr::kL2MmuConfig).reset_value(c.l2_mmu_config_reset);

    irq_block(mbr::kGpuIntRawstat, mbr::kGpuIntClear, mbr::kGpuIntMask, mbr::kGpuIntStat);
    irq_block(mbr::kJobIntRawstat, mbr::kJobIntClear, mbr::kJobIntMask, mbr::kJobIntStat);
    irq_block(mbr::kMmuIntRawstat, mbr::kMmuIntClear, mbr::kMmuIntMask, mbr::kMmuIntStat);

    power_domain(mbr::kL2PresentLo, mbr::kL2ReadyLo, mbr::kL2PwronLo, mbr::kL2PwroffLo, mbr::kL2PwrtransLo, &stuck_on_l2, &stuck_off_l2);
    power_domain(mbr::kShaderPresentLo, mbr::kShaderReadyLo, mbr::kShaderPwronLo, mbr::kShaderPwroffLo, mbr::kShaderPwrtransLo, &stuck_on_shader, &stuck_off_shader);
    power_domain(mbr::kTilerPresentLo, mbr::kTilerReadyLo, mbr::kTilerPwronLo, mbr::kTilerPwroffLo, mbr::kTilerPwrtransLo, &stuck_on_tiler, &stuck_off_tiler);

    // The cycle counter: counts fake microseconds while running.
    regs.define(mbr::kCycleCountLo).read_only().on_read([this](uint64_t) { return cycles() & 0xFFFFFFFFu; });
    regs.define(mbr::kCycleCountHi).read_only().on_read([this](uint64_t) { return cycles() >> 32; });
    regs.define(mbr::kTimestampLo).read_only().on_read([this](uint64_t) { return time.now_us() & 0xFFFFFFFFu; });
    regs.define(mbr::kTimestampHi).read_only().on_read([this](uint64_t) { return time.now_us() >> 32; });

    regs.define(mbr::kGpuCmd).on_write([this](uint64_t value) {
      gpu_command(static_cast<uint32_t>(value));
      if (on_command) on_command(static_cast<uint32_t>(value));
    });
    for (uint32_t r : {mbr::kPerfcntBaseLo, mbr::kPerfcntBaseHi, mbr::kPerfcntCfg, mbr::kPrfcntJmEn, mbr::kPrfcntShaderEn, mbr::kPrfcntTilerEn,
                       mbr::kPrfcntMmuL2En})
      regs.define(r);

    for (uint32_t as = 0; as < 16; ++as) {
      regs.define(mbr::as(as, mbr::kAsStatus)).read_only().on_read([this, as](uint64_t) -> uint64_t {
        AsState& s = as_state[as];
        if (as_stuck) return 1;
        if (s.busy_reads_left) {
          --s.busy_reads_left;
          return 1;
        }
        return 0;
      });
      regs.define(mbr::as(as, mbr::kAsCommand)).on_write([this, as](uint64_t value) { as_command(as, static_cast<uint32_t>(value)); });
      regs.define(mbr::as(as, mbr::kAsFaultstatus)).read_only();
      regs.define(mbr::as(as, mbr::kAsFaultaddressLo)).read_only();
      regs.define(mbr::as(as, mbr::kAsFaultaddressHi)).read_only();
    }
  }

  uint64_t cycles() {
    if (cycle_running_) cycle_base_ += time.now_us() - cycle_since_, cycle_since_ = time.now_us();
    return cycle_base_;
  }

  void gpu_command(uint32_t value) {
    switch (value) {
      case mbr::kGpuCmdSoftReset:
      case mbr::kGpuCmdHardReset: {
        const bool hard = value == mbr::kGpuCmdHardReset;
        hard ? ++hard_resets : ++soft_resets;
        if (!protected_survives_reset) protected_mode = false;
        const bool completes = hard ? !hard_reset_never_completes : !soft_reset_never_completes;
        time.at(reset_delay_us, [this, completes] {
          reset_state();
          if (completes) regs.poke_bits(mbr::kGpuIntRawstat, mbr::kGpuIrqResetCompleted);
        });
        break;
      }
      case mbr::kGpuCmdCleanCaches:
      case mbr::kGpuCmdCleanInvCaches:
        value == mbr::kGpuCmdCleanCaches ? ++cleans : ++clean_invalidates;
        if (!clean_never_completes) time.at(clean_delay_us, [this] { regs.poke_bits(mbr::kGpuIntRawstat, mbr::kGpuIrqCleanCachesCompleted); });
        break;
      case mbr::kGpuCmdCycleCountStart:
        cycles();
        cycle_running_ = true;
        cycle_since_ = time.now_us();
        regs.poke_bits(mbr::kGpuStatus, mbr::kGpuStatusCycleCountActive);
        break;
      case mbr::kGpuCmdCycleCountStop:
        cycles();
        cycle_running_ = false;
        regs.poke_bits(mbr::kGpuStatus, 0, mbr::kGpuStatusCycleCountActive);
        break;
      case mbr::kGpuCmdSetProtectedMode:
        protected_mode = true;
        regs.poke_bits(mbr::kGpuStatus, mbr::kGpuStatusProtectedModeActive);
        break;
      default: break;
    }
  }

  void as_command(uint32_t as, uint32_t value) {
    AsState& s = as_state[as];
    s.commands.push_back(value);
    s.busy_reads_left = as_busy_reads;
    switch (value) {
      case mbr::kAsCommandUpdate:
        s.transtab = regs.peek(mbr::as(as, mbr::kAsTranstabLo)) | regs.peek(mbr::as(as, mbr::kAsTranstabHi)) << 32;
        s.memattr = regs.peek(mbr::as(as, mbr::kAsMemattrLo)) | regs.peek(mbr::as(as, mbr::kAsMemattrHi)) << 32;
        s.transcfg = regs.peek(mbr::as(as, mbr::kAsTranscfgLo)) | regs.peek(mbr::as(as, mbr::kAsTranscfgHi)) << 32;
        break;
      case mbr::kAsCommandLock:
        s.locked = true;
        s.lockaddr = regs.peek(mbr::as(as, mbr::kAsLockaddrLo)) | regs.peek(mbr::as(as, mbr::kAsLockaddrHi)) << 32;
        break;
      case mbr::kAsCommandUnlock: s.locked = false; break;
      case mbr::kAsCommandFlushPt:
      case mbr::kAsCommandFlushMem:
        if (s.locked) s.flushed_regions.push_back(s.lockaddr);
        s.locked = false;
        break;
      default: break;
    }
    if (on_as_command) on_as_command(as, value);
  }

  bool cycle_running_ = false;
  uint64_t cycle_base_ = 0, cycle_since_ = 0;
};

}  // namespace drivertest

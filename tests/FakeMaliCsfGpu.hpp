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

// Host test model of the register window of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md sections 5, 7, 9.4, 14, 15.5), written from the
// document with its own offsets (it does not include the unit's generated header), on drivertest::RegisterModel:
//   - identification and feature registers set from a Config,
//   - GPU_IRQ RAWSTAT / CLEAR / MASK / STATUS, GPU_CMD soft reset, FLUSH_CACHES and FLUSH_PA_RANGE completing after a delay,
//   - v10..v13 L2 power (L2_PWRON / L2_PWROFF with PWRTRANS while the transition runs),
//   - v14 PWR_CONTROL: PWR_STATUS, PWR_COMMAND (POWER_UP / POWER_DOWN / DELEGATE / RETRACT / RESET_SOFT / INSPECT), per-domain READY and PWRTRANS,
//   - the MMU: AS_COMMAND with AS_STATUS busy for a few reads, and a record of each command with the registers it took.
//
// Assumptions of this model (where the document leaves the behaviour open):
//   - A completion arrives `*_delay_us` of driver-waited time after the command (FakeDriverTime::at); 0 = at once. "never" switches drop it.
//   - A 64-bit write takes effect when its HI half is written (the document: write LO then HI).
//   - A POWER_UP / POWER_DOWN of a delegated domain, or of one whose ALLOW bit is clear, changes nothing and sets PWR_IRQ bit 30
//     (COMMAND_NOT_ALLOWED; section 19 leaves 30 versus 6 open: `not_allowed_bit` picks).
//   - DELEGATE sets DELEGATED(d) and clears ALLOW(d); RETRACT the reverse, both after `delegation_delay_us`.
//   - Soft reset leaves the L2 and the domains off and every AS register 0.
// Thread-safe through RegisterModel; hooks run with the model unlocked.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeMaliCsfGpu {
 public:
  struct Config {
    uint32_t gpu_id = 0xA8670000;           // G610 (10.8, prod 7)
    uint32_t l2_features = 0x07120206, core_features = 0, tiler_features = 0x809, mem_features = 0x1, mmu_features = 0x2830;
    uint32_t as_present = 0xFF, csf_id = 0x40A4501, revidr = 0, thread_features = 0x4000400, coherency_features = 1;
    uint32_t thread_max_threads = 2048, thread_max_workgroup = 1024, thread_max_barrier = 1024;
    uint64_t gpu_features = 0, shader_present = 0x50005, tiler_present = 1, l2_present = 1;
    uint32_t prfcnt_features = 0;
  };
  struct AsCommand {
    uint32_t as;
    uint32_t command;
    uint64_t transtab, memattr, transcfg, lockaddr;
  };

  explicit FakeMaliCsfGpu(const Config& config, FakeDriverTime* time = nullptr, EventLog* log = nullptr)
      : model_("gpu", 0x200000, log), time_(time), config_(config) {
    build();
  }

  RegisterModel& registers() { return model_; }
  const Config& config() const { return config_; }

  // --- Failure and timing switches.
  bool reset_never = false, flush_never = false, l2_never = false, pa_flush_never = false;
  uint64_t reset_delay_us = 200, flush_delay_us = 30, l2_delay_us = 300, pwr_delay_us = 300, delegation_delay_us = 50;
  uint32_t as_busy_reads = 1;               // AS_STATUS reads ACTIVE this many times after a command
  bool as_stuck = false;                    // AS_STATUS stays ACTIVE
  uint32_t as_stuck_at_command = 0;         // when not 0: counts AS commands down, and the AS gets stuck (as_stuck) at the one that reaches 0
  bool l2_trans_stuck = false;              // L2_PWRTRANS (v10..v13) reads non-zero for ever
  uint32_t not_allowed_bit = 30;
  uint64_t inspect_value = 0x5A5A;

  // --- What happened.
  uint32_t soft_resets = 0, hard_resets = 0;
  std::vector<uint32_t> flushes;            // GPU_CMD values of FLUSH_CACHES and FLUSH_PA_RANGE
  std::vector<AsCommand> as_commands;
  std::vector<uint32_t> pwr_commands;
  uint64_t read64(uint32_t offset) const { return model_.peek(offset) | model_.peek(offset + 4) << 32; }
  void set64(uint32_t offset, uint64_t value) {
    model_.poke(offset, value & 0xFFFFFFFF);
    model_.poke(offset + 4, value >> 32);
  }
  void raise_gpu_irq(uint32_t bits) { model_.poke_bits(kGpuIrqRawstat, bits); }
  void raise_mmu_fault(uint32_t as, uint32_t status, uint64_t address) {
    model_.poke(kAsBase + kAsStride * as + 0x1C, status);
    set64(kAsBase + kAsStride * as + 0x20, address);
    model_.poke_bits(kMmuIrqRawstat, 1u << as);
  }
  uint64_t pwr_status() const { return read64(kPwrStatus); }
  void set_pwr_status(uint64_t value) { set64(kPwrStatus, value); }

  static constexpr uint32_t kGpuIrqRawstat = 0x20, kGpuIrqClear = 0x24, kGpuIrqMask = 0x28, kGpuIrqStatus = 0x2C, kGpuCmd = 0x30;
  static constexpr uint32_t kL2Present = 0x120, kL2Ready = 0x160, kL2Pwron = 0x1A0, kL2Pwroff = 0x1E0, kL2Pwrtrans = 0x220;
  static constexpr uint32_t kPwrIrqRawstat = 0x800, kPwrIrqClear = 0x804, kPwrIrqMask = 0x808, kPwrStatus = 0x820, kPwrCommand = 0x828, kPwrCmdarg = 0x830;
  static constexpr uint32_t kMmuIrqRawstat = 0x2000, kMmuIrqClear = 0x2004, kMmuIrqMask = 0x2008, kMmuIrqStatus = 0x200C;
  static constexpr uint32_t kAsBase = 0x2400, kAsStride = 0x40;
  static constexpr uint64_t kAllowSoftReset = uint64_t{1} << 33, kRetractPending = uint64_t{1} << 43, kInspectPending = uint64_t{1} << 44;
  // PWR domains: number, register base.
  static constexpr uint32_t domain_base(uint32_t domain) {
    return domain == 0 ? 0x900 : domain == 1 ? 0x940 : domain == 8 ? 0xA00 : domain == 9 ? 0xA40 : domain == 14 ? 0xB80 : domain == 15 ? 0xBC0 : 0;
  }

 private:
  bool v14() const { return (config_.gpu_id >> 28) == 14; }
  void later(uint64_t delay, std::function<void()> action) {
    if (time_ && delay) time_->at(delay, std::move(action));
    else action();
  }
  void define64(uint32_t offset, uint64_t value) {
    model_.define(offset).reset_value(value & 0xFFFFFFFF);
    model_.define(offset + 4).reset_value(value >> 32);
  }
  void irq_block(uint32_t base) {
    model_.define(base + 4).write_one_to_clear().clears(base);
    model_.define(base + 0xC).on_read([this, base](uint64_t) { return model_.peek(base) & model_.peek(base + 8); });
  }

  void build() {
    model_.define(0x000).reset_value(config_.gpu_id);
    model_.define(0x004).reset_value(config_.l2_features);
    model_.define(0x008).reset_value(config_.core_features);
    model_.define(0x00C).reset_value(config_.tiler_features);
    model_.define(0x010).reset_value(config_.mem_features);
    model_.define(0x014).reset_value(config_.mmu_features);
    model_.define(0x018).reset_value(config_.as_present);
    model_.define(0x01C).reset_value(config_.csf_id);
    define64(0x060, config_.gpu_features);
    model_.define(0x068).reset_value(config_.prfcnt_features);
    model_.define(0x0A0).reset_value(config_.thread_max_threads);
    model_.define(0x0A4).reset_value(config_.thread_max_workgroup);
    model_.define(0x0A8).reset_value(config_.thread_max_barrier);
    model_.define(0x0AC).reset_value(config_.thread_features);
    model_.define(0x280).reset_value(config_.revidr);
    model_.define(0x300).reset_value(config_.coherency_features);
    // TIMESTAMP_OFFSET (RW), CYCLE_COUNT and TIMESTAMP (5.1): plain values a test pokes.
    define64(0x088, 0);
    define64(0x090, 0);
    define64(0x098, 0);
    if (v14()) {
      define64(0x900, config_.l2_present);
      define64(0x940, config_.tiler_present);
      define64(0xA00, config_.shader_present);
      define64(kPwrStatus, uint64_t{0x3} | (uint64_t{1} << 8) | kAllowSoftReset);   // ALLOW_L2, _TILER, _SHADER, soft reset allowed
    } else {
      define64(0x100, config_.shader_present);
      define64(0x110, config_.tiler_present);
      define64(kL2Present, config_.l2_present);
      model_.define(kL2Pwrtrans).on_read([this](uint64_t v) { return l2_trans_stuck ? 1 : v; });
    }
    irq_block(kGpuIrqRawstat);
    irq_block(0x1000);
    irq_block(kMmuIrqRawstat);
    irq_block(kPwrIrqRawstat);
    model_.define(kGpuCmd).on_write([this](uint64_t value) { gpu_command(static_cast<uint32_t>(value)); });
    model_.define(kL2Pwron + 4).on_write([this](uint64_t) { l2_power(true); });
    model_.define(kL2Pwroff + 4).on_write([this](uint64_t) { l2_power(false); });
    model_.define(kPwrCommand).on_write([this](uint64_t value) { pwr_command(static_cast<uint32_t>(value)); });
    for (uint32_t as = 0; as < 16; ++as) {
      const uint32_t base = kAsBase + kAsStride * as;
      model_.define(base + 0x18).on_write([this, as](uint64_t value) { as_command(as, static_cast<uint32_t>(value)); });
      model_.define(base + 0x28).on_read([this, as](uint64_t) -> uint64_t {
        if (as_stuck) return 1;
        if (as_busy_left_[as]) {
          --as_busy_left_[as];
          return 1;
        }
        return 0;
      });
    }
  }

  void gpu_command(uint32_t value) {
    const uint32_t command = value & 0xFF, payload = value >> 8;
    if (command == 1) {
      if (payload == 2) ++hard_resets; else ++soft_resets;
      if (reset_never) return;
      later(reset_delay_us, [this] {
        model_.poke(kL2Ready, 0);
        model_.poke(kL2Ready + 4, 0);
        for (uint32_t as = 0; as < 16; ++as)
          for (uint32_t r = 0; r < 0x40; r += 4) model_.poke(kAsBase + kAsStride * as + r, 0);
        model_.poke_bits(kGpuIrqRawstat, 1u << 8);
      });
    } else if (command == 4) {
      flushes.push_back(value);
      if (!flush_never) later(flush_delay_us, [this] { model_.poke_bits(kGpuIrqRawstat, 1u << 17); });
    } else if (command == 8) {
      flushes.push_back(value);
      if (!pa_flush_never) later(flush_delay_us, [this] { model_.poke_bits(kGpuIrqRawstat, 1u << 20); });
    }
  }

  void l2_power(bool on) {
    const uint64_t mask = read64(on ? kL2Pwron : kL2Pwroff) & config_.l2_present;
    set64(kL2Pwrtrans, mask);
    if (l2_never) return;
    later(l2_delay_us, [this, on, mask] {
      const uint64_t ready = read64(kL2Ready);
      set64(kL2Ready, on ? ready | mask : ready & ~mask);
      set64(kL2Pwrtrans, 0);
    });
  }

  void pwr_command(uint32_t value) {
    pwr_commands.push_back(value);
    const uint32_t command = value & 0xFF, domain = (value >> 8) & 0xF;
    const uint64_t allow = uint64_t{1} << domain, delegated = uint64_t{1} << (16 + domain);
    const uint32_t base = domain_base(domain);
    if (command == 0x31) {
      if (!(pwr_status() & kAllowSoftReset)) return;
      if (reset_never) return;
      later(reset_delay_us, [this] {
        for (uint32_t d : {0u, 1u, 8u}) set64(domain_base(d) + 8, 0);
        set_pwr_status((pwr_status() | 0x103) & ~((uint64_t{1} << 16) | (uint64_t{1} << 17) | (uint64_t{1} << 24)));
        model_.poke_bits(kPwrIrqRawstat, 1u << 3);
      });
      return;
    }
    if (command == 0x10 || command == 0x11) {
      if (!(pwr_status() & allow) || (pwr_status() & delegated) || base == 0) {
        model_.poke_bits(kPwrIrqRawstat, 1u << not_allowed_bit);
        return;
      }
      const uint64_t mask = read64(kPwrCmdarg) & read64(base);
      set64(base + 0x10, mask);
      later(pwr_delay_us, [this, base, mask, command] {
        const uint64_t ready = read64(base + 8);
        set64(base + 8, command == 0x10 ? ready | mask : ready & ~mask);
        set64(base + 0x10, 0);
      });
      return;
    }
    if (command == 0x20 || command == 0x21) {
      later(delegation_delay_us, [this, command, allow, delegated] {
        const uint64_t s = pwr_status();
        set_pwr_status(command == 0x20 ? (s & ~allow) | delegated : (s & ~delegated) | allow);
      });
      return;
    }
    if (command == 0xF0) {
      set_pwr_status(pwr_status() | kInspectPending);
      later(pwr_delay_us, [this] {
        set64(kPwrCmdarg, inspect_value);
        set_pwr_status(pwr_status() & ~kInspectPending);
      });
    }
  }

  void as_command(uint32_t as, uint32_t value) {
    const uint32_t base = kAsBase + kAsStride * as;
    as_commands.push_back({as, value & 0xFF, read64(base), read64(base + 8), read64(base + 0x30), read64(base + 0x10)});
    as_busy_left_[as] = as_busy_reads;
    if (as_stuck_at_command != 0 && --as_stuck_at_command == 0) as_stuck = true;
  }

  RegisterModel model_;
  FakeDriverTime* time_;
  Config config_;
  uint32_t as_busy_left_[16] = {};
};

}  // namespace drivertest

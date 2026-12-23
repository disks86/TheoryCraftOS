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

// What the CPU does to a GC core's host interface directly (GCSeries.md sections 6 and 7): the access rules (relocated and posted PM
// registers, the FE status double read), the soft-reset loop, the internal clock divider, the hardware initialisation run after every
// reset and resume, and the choice of the linear window. Every wait goes through the ITimeSource. Not synchronized: the owner (the core)
// serializes, and nothing here runs in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"

namespace hardware::viv_gc {

// Section 7 "Linear window": the window base and whether FAST_CLEAR had to go.
struct LinearWindow {
  uint64_t memory_base = 0;
  bool disable_fast_clear = false;
};
// `command_area_physical` is the physical address of the command-buffer area; the rule rounds it down to 128 MiB itself.
LinearWindow choose_linear_window(const VivGcIdentity& identity, uint64_t command_area_physical);

class VivGcHardware {
 public:
  static constexpr uint64_t kResetTimeoutUs = 1'000'000;   // section 7: retry the reset for at most one second
  static constexpr uint64_t kResetHoldUs = 10;             // 10 to 20 us with SOFT_RESET set
  static constexpr uint32_t kPulseEaterBase = 0x01590880;
  static constexpr uint32_t kMaxFreqScale = 6;

  VivGcHardware(driver::IRegisterSpace& registers, const VivGcIdentity& identity, driver::ITimeSource& time)
      : registers_(registers), identity_(identity), time_(time) {}

  driver::IRegisterSpace& registers() { return registers_; }
  const VivGcIdentity& identity() const { return identity_; }

  // --- Section 6 access rules
  uint32_t read(uint32_t offset) { return registers_.read32(offset); }
  void write(uint32_t offset, uint32_t value) { registers_.write32(offset, value); }
  // FE_DMA_STATUS .. FE_AUTO_FLUSH (0x65C-0x670) can return stale data on the first read: read twice, use the second.
  uint32_t read_fe(uint32_t offset);
  // The PM block (0x100-0x10F): relocated by +0x100 on GC300 before revision 0x2000; every write is read back before going on.
  uint32_t read_pm(uint32_t offset) { return registers_.read32(offset + identity_.pm_offset()); }
  void write_pm(uint32_t offset, uint32_t value);

  // --- Section 7 "Power-up and reset". Repeats steps 1-10 until they pass, for at most kResetTimeoutUs; false: the core is unusable (EBUSY).
  // Afterwards the caller sets the clock and forgets MMU and pipe state.
  [[nodiscard]] bool soft_reset(uint32_t freq_scale);
  uint32_t reset_attempts() const { return reset_attempts_; }

  // --- Section 7 "Clock setting", internal divider (cores without DYNAMIC_FREQUENCY_SCALING): FSCALE_VAL = 1 << (6 - freq_scale), written
  // with FSCALE_CMD_LOAD and then without, the other bits as read. False for a freq_scale above 6 (nothing written).
  [[nodiscard]] bool set_internal_clock(uint32_t freq_scale);
  // The WAIT delay of the idle loop: clamp(core_rate >> (15 - freq_scale), 200, 0xFFFF).
  static uint32_t fe_wait_cycles(uint64_t core_rate, uint32_t freq_scale);

  // --- Section 7 "Hardware initialisation" (after every reset and every resume).
  void initialize();
  // The PM_MODULE_CONTROLS "disable gating" bits section 7 step 2 sets for this core.
  uint32_t module_gating_disables() const;
  // The PM_PULSE_EATER value step 6 writes (needs the current register for revisions above 0x5420 with PIPE_3D).
  uint32_t pulse_eater_value();

  // --- Linear window (MMUv1 restore writes it; section 9).
  void write_linear_window(uint32_t memory_base);

  // --- Section 10: start the FE at `address` (FE_COMMAND_ADDRESS, then FE_COMMAND_CONTROL = ENABLE | PREFETCH; in kernel-secure mode also
  // MMUv2_SEC_COMMAND_CONTROL = ENABLE | PREFETCH). False for a prefetch of 0 or above 0xFFFF 64-bit words (nothing written). The address is
  // 8-byte aligned except for the sync-point restart, which follows Linux's FE_DMA_ADDRESS + 2 (section 10).
  [[nodiscard]] bool start_fe(uint32_t address, uint32_t prefetch_words64);

  // --- Idle (section 7 and 10): every bit of the idle mask set.
  bool idle();
  [[nodiscard]] bool wait_idle(uint64_t timeout_us, uint64_t interval_us);

 private:
  driver::IRegisterSpace& registers_;
  const VivGcIdentity& identity_;
  driver::ITimeSource& time_;
  uint32_t reset_attempts_ = 0;
};

}  // namespace hardware::viv_gc

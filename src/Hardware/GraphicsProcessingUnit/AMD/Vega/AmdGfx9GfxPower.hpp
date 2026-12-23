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

// Graphics clock gating, graphics power gating and load balancing per watt of docs/Hardware/AMD/Vega.md:
//   - 15.2: the MGCG, 3D CGCG and CGCG sequences, inside RLC safe mode (6.3), enabled in the order MGCG, 3D CGCG, CGCG and disabled in
//     the reverse order, each only when the chip's clock-gating set (AmdGfx9Chip clock_gating_flags) has it, and skipped on a VF;
//   - 7.7 step 6 and 15.3: the jump-table restore and the power-gating parameters of the Raven family and Renoir, and the run-time
//     power-gating switch with its GFXOFF handshake (GC 9.2.1 only toggles GFXOFF);
//   - 7.7 step 8 and 15.3: the LBPW thresholds of GC 9.1.0/9.2.2 and 9.4.0, the always-on CU masks of 11.8, and the enable.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"

namespace hardware::amd_gfx9 {

// 15.2 values.
inline constexpr uint32_t kCgcgIdleThreshold = 0x36;
inline constexpr uint32_t kCgcgIdleThreshold941 = 0x2000;   // GC 9.4.1
inline constexpr uint32_t kCglsRepCompensationDelay = 0xF;
inline constexpr uint32_t kCgPollFrequency = 0x100;
inline constexpr uint32_t kCgIdlePollCount = 0x90;
// 15.3 power-gating parameters.
inline constexpr uint32_t kPgIdlePollCount = 0x60;
inline constexpr uint32_t kPgDelayValue = 0x40101010;       // POWER_UP 0x10, POWER_DOWN 0x10, CMD_PROPAGATE 0x10, MEM_SLEEP 0x40
inline constexpr uint32_t kPgSerdesCmdDelay = 4;
inline constexpr uint32_t kPgCgcgActiveBeforeCgpg = 0xFF;
inline constexpr uint32_t kPgGrbmRegSaveIdleThreshold = 0x55F0;
inline constexpr uint32_t kPwrGfxoffStatusRlc = 2;
// 11.8 always-on CUs.
inline constexpr uint32_t kPgAlwaysOnCusPerSh = 2;

// The LBPW values of the table of 15.3 for one GC version.
struct LbpwValues {
  uint32_t thr_config_1, thr_config_2, thr_config_3, thr_config_4, counter_max;
};
// GC 9.1.0 / 9.2.2 and GC 9.4.0; nothing for the others (they do not program LBPW).
Optional<LbpwValues> lbpw_values(Chip chip);
// RLC_LB_ALWAYS_ACTIVE_CU_MASK candidates per SH (11.8): 4 on an APU, 8 on Vega 12, 12 otherwise.
uint32_t lb_always_active_count(Chip chip);
// The first `count` set bits of `mask`.
uint32_t first_cus(uint32_t mask, uint32_t count);

class AmdGfx9GfxPower {
 public:
  explicit AmdGfx9GfxPower(AmdGfx9Gc& gc) : gc_(gc) {}
  AmdGfx9GfxPower(const AmdGfx9GfxPower&) = delete;
  AmdGfx9GfxPower& operator=(const AmdGfx9GfxPower&) = delete;

  // 15.2: all graphics clock gating on or off, in the documented order, inside one safe-mode section. A VF writes nothing (the host
  // owns clock gating) and gets kOk. A safe-mode failure is returned with nothing changed.
  [[nodiscard]] GcStatus set_clock_gating(bool enable);
  // The three sequences on their own (each inside safe mode; nothing is written when the chip's set lacks the feature or on a VF).
  [[nodiscard]] GcStatus set_medium_grain(bool enable);
  [[nodiscard]] GcStatus set_3d_coarse_grain(bool enable);
  [[nodiscard]] GcStatus set_coarse_grain(bool enable);

  // 7.7 step 6 and the 15.3 initialisation, for the power-gating set `pg_flags` (power_gating_flags(chip, gfxoff)). `cp_table_address`
  // is the CP jump table (256-byte aligned). Nothing to do (kOk, no write) when no graphics power-gating feature is set or on a VF;
  // kBadArgument for an unaligned table, kBadRegister when the PWR block has no base.
  [[nodiscard]] GcStatus init_power_gating(uint32_t pg_flags, uint64_t cp_table_address);
  // 15.3 run time: power gating on (gate) or off. `gfxoff` is the SMU owner's GFXOFF control; it is required where GFXOFF is part of
  // the sequence (GC 9.1.0, 9.2.2, 9.3.0 and 9.2.1), kBadArgument without it there.
  [[nodiscard]] GcStatus set_power_gating(bool gate, uint32_t pg_flags, IGfxoffControl* gfxoff);

  // 7.7 step 8 / 15.3: program the LBPW registers and the always-on CU masks from the CU discovery of 11.8 (`config`, `cus`). kOk with
  // nothing written on chips without LBPW values or on a VF.
  [[nodiscard]] GcStatus init_lbpw(const GcConfig& config, const CuInfo& cus);
  // RLC_LB_CNTL.LOAD_BALANCE_ENABLE.
  void enable_lbpw(bool enable);

 private:
  void medium_grain(bool enable);
  void coarse_grain_3d(bool enable);
  void coarse_grain(bool enable);
  void write_if_changed(reg::Reg r, uint32_t value);
  void update_if_changed(reg::Reg r, uint32_t mask, uint32_t value);
  void poll_cntl_for_cgcg();

  AmdGfx9Gc& gc_;
};

}  // namespace hardware::amd_gfx9

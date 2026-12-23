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

// The GC 9.4.2 (Aldebaran) specifics of docs/Hardware/AMD/Vega.md 15.4, and the debug-trap setup it gives for the older GC 9 parts:
//   - the power brake (bare metal, after CP resume): GC_THROTTLE_CTRL, GC_THROTTLE_CTRL1 and PWRBRK_STALL_PATTERN_CTRL through the GC
//     CAC indirect pair, with full broadcast;
//   - the SQ watchdog: SQ_TIMEOUT_CONFIG once per SE, the report-only period rule, the per-CU SQ_TIMEOUT_STATUS walk that clears every
//     CU it visits, the driver's wave-slot rule, and the wave register reads through SQ_IND_INDEX / SQ_IND_DATA;
//   - the debug traps of GC 9.0-9.4.1 (SPI_GDBG_TRAP_CONFIG with the KFD VMIDs, TRAP_MASK and TRAP_DATA0/1 cleared).
// The SQ_CONFIG1 bit of 15.4 is AmdGfx9Gc::init_sq_config. Locking: every SE/SH/CU selection is an AmdGfx9Gc::IndexSelection, which
// holds the GRBM_GFX_INDEX lock; the CAC index / data pair is used only inside that selection, so two power-brake calls cannot interleave.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc942Registers.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kPwrbrkEndStep = 0x12;          // 15.4 power brake
inline constexpr uint32_t kSqWatchdogMaxPeriod = 0x23;    // 15.4: report-only PERIOD_SEL range 1..0x23
inline constexpr uint32_t kSqTimeoutSlots = 32;           // 15.4: i = 0..31

// 15.4 wave register indices (SQ_IND_INDEX.INDEX).
enum class WaveRegister : uint16_t {
  kStatus = 0x12, kIbSts = 0x17, kPcLo = 0x18, kPcHi = 0x19, kInstDw0 = 0x1A, kInstDw1 = 0x1B, kExecLo = 0x27E, kExecHi = 0x27F,
};
// The dump of one wave (15.4 "Wave register reads").
struct WaveDump {
  uint32_t status = 0, ib_sts = 0, inst_dw0 = 0, inst_dw1 = 0;
  uint64_t pc = 0, exec = 0;
};
// One CU whose SQ_TIMEOUT_STATUS was non-zero.
struct SqTimeoutReport {
  uint32_t se = 0, sh = 0, cu = 0;
  uint32_t status = 0;
};
// A wave slot named by the driver's rule of 15.4.
struct WaveSlot {
  uint32_t simd = 0, wave = 0;
};

// 15.4 SQ_TIMEOUT_CONFIG value: TIMEOUT_FATAL_DISABLE and PERIOD_SEL; in report-only mode a period outside 1..0x23 becomes 0x23. Absent
// for a period PERIOD_SEL cannot hold (above 63) in fatal mode.
Optional<uint32_t> sq_timeout_config_value(bool fatal_disable, uint32_t period);
// 15.4 driver rule: for each i in 0..31 with (i << 1) & status non-zero, SIMD i / waves_per_simd and wave i mod waves_per_simd, in
// increasing i. Writes at most out.size() slots and returns how many there are (0 for waves_per_simd 0). Which bit belongs to which
// wave is an open gap of the document (section 19, status file G-SQTIMEOUT): this is the reference driver's reading, not a settled
// hardware layout.
uint32_t timeout_wave_slots(uint32_t status, uint32_t waves_per_simd, ArrayView<WaveSlot> out);
// SQ_IND_INDEX for a wave register read: WAVE_ID | SIMD_ID | FORCE_READ | INDEX.
constexpr uint32_t sq_ind_index_value(uint32_t simd, uint32_t wave, WaveRegister r) {
  using namespace reg::gc;
  return kSqIndIndex_WaveId.place(wave) | kSqIndIndex_SimdId.place(simd) | kSqIndIndex_ForceRead.place(1) |
         kSqIndIndex_Index.place(static_cast<uint32_t>(r));
}

class AmdGfx9Aldebaran {
 public:
  explicit AmdGfx9Aldebaran(AmdGfx9Gc& gc) : gc_(gc) {}
  AmdGfx9Aldebaran(const AmdGfx9Aldebaran&) = delete;
  AmdGfx9Aldebaran& operator=(const AmdGfx9Aldebaran&) = delete;

  // 15.4 power brake. kBadArgument on any chip but Aldebaran; kOk with nothing written on a VF (bare metal only).
  [[nodiscard]] GcStatus enable_power_brake();
  // 15.4 SQ watchdog: SQ_TIMEOUT_CONFIG once per SE. kBadArgument on another chip, for no SE, or for a fatal period above 63.
  [[nodiscard]] GcStatus enable_sq_watchdog(const GcConfig& config, bool fatal_disable, uint32_t period);
  // 15.4 reporting: every SE / SH / CU is selected, its SQ_TIMEOUT_STATUS read and then cleared (written 0) whether or not it was set.
  // The non-zero ones go to `out` (at most out.size()); returns how many CUs reported, which may exceed out.size(). 0 on another chip.
  uint32_t collect_sq_timeouts(const GcConfig& config, ArrayView<SqTimeoutReport> out);
  // 15.4 wave register reads for one wave, with that CU selected (SQ_IND_INDEX through the RLC path on a VF). kBadArgument for a
  // SIMD above 3 or a wave above 15.
  [[nodiscard]] GcStatus dump_wave(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, WaveDump* out);

  // 15.4 debug traps of GC 9.0-9.4.1: SPI_GDBG_TRAP_CONFIG = VMID_SEL (first_kfd_vmid..15) | TRAP_EN, SPI_GDBG_TRAP_MASK = 0,
  // SPI_GDBG_TRAP_DATA0/1 = 0. kBadArgument on GC 9.4.2, whose registers are in no Vega document (status file G-GDBG942).
  [[nodiscard]] GcStatus init_debug_traps();

 private:
  [[nodiscard]] GcStatus read_wave_register(uint32_t simd, uint32_t wave, WaveRegister r, uint32_t* value);

  AmdGfx9Gc& gc_;
};

}  // namespace hardware::amd_gfx9

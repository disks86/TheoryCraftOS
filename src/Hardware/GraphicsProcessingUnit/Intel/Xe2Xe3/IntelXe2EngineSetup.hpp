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
// Engine defaults of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 7.5, 7.2 step 14): the registers every engine is programmed
// with after a reset, the status-page address, the engine timing defaults, and the idle-delay adjustment of workarounds 16023105232
// and 14025941587.
//
// Every register here is an engine register (offset from the engine's base, 3.1; media engines are reached at + 0x380000, which
// engine_mmio_base() includes). The caller holds the engine's forcewake well (7.2: all wells of the GT from step 11 on).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"

namespace hardware::intel_xe2 {

// 7.5: the values written. The masked registers carry their enable bits in 31:16.
struct Xe2EngineDefaults {
  uint32_t cmd_cctl = 0;          // RING_CMD_CCTL (masked): write-override MOCS 13:8, read-override MOCS 6:1
  uint32_t hwstam = 0;            // RING_HWSTAM: 0xFFFFFFFF
  uint32_t gfx_mode = 0;          // GFX_MODE (masked): bit 3, bit 13 with MSI-X
  bool write_csfe = false;        // version 20.01 and later (every version of this document)
  uint32_t csfe_chicken1 = 0;     // CSFE_CHICKEN1 (masked): bit 7
};
// `msix`: the device's interrupts are MSI-X.
Xe2EngineDefaults engine_defaults(const Xe2Identity& identity, EngineId id, bool msix);

// The value of RING_CMD_CCTL for MOCS indices (write-override and read-override), masked.
constexpr uint32_t cmd_cctl_value(uint32_t write_index, uint32_t read_index) {
  constexpr uint32_t kFields = (0x3Fu << 8) | (0x3Fu << 1);
  return (kFields << 16) | ((write_index & 0x3Fu) << 8) | ((read_index & 0x3Fu) << 1);
}

// RCU_MODE (0x14800, masked, global) bit 0: compute engines enabled. Written once, through the first render or compute engine.
inline constexpr uint32_t kRcuModeComputeEnable = (1u << 16) | 1u;

// Writes the defaults of 7.5 to one engine in the order of the table: RING_CMD_CCTL, RING_HWSTAM, GFX_MODE, CSFE_CHICKEN1, and for
// the first render or compute engine RCU_MODE. `rcu_mode_written` is the device's flag for "once": set when this call wrote RCU_MODE,
// left alone otherwise (clear it after a GT reset, when the register must be written again).
void program_engine_defaults(IntelXe2Mmio& mmio, const Xe2Identity& identity, EngineId id, bool msix, bool* rcu_mode_written);

// 7.2 step 14: the GGTT address of the engine's 4 KiB hardware status page goes to RING_HWS_PGA (base + 0x80). False (nothing
// written) for an address that is not 4 KiB aligned or not below 4 GiB.
[[nodiscard]] bool program_status_page(IntelXe2Mmio& mmio, EngineId id, uint64_t ggtt_address);

// 7.5: engine timing defaults (the GuC enforces them; 10.6 and GuCHuC.md).
struct Xe2EngineTimeouts {
  uint32_t job_timeout_ms = 5000;
  uint32_t timeslice_us = 1000;
  uint32_t preempt_timeout_us = 640'000;
};
inline constexpr uint32_t kGscMinPreemptTimeoutUs = 600'000;
Xe2EngineTimeouts engine_timeouts(EngineId id);
// A user-requested preemption time-out for an engine: the GSC engine is never given less than 600 ms.
uint32_t clamp_preempt_timeout(EngineId id, uint32_t requested_us);

// --- Idle delay (7.5)
inline constexpr uint32_t kIdleInhibitSwitch = 1u << 31;         // RING_IDLEDLY bit 31
inline constexpr uint32_t kIdleDelayMask = (1u << 21) - 1;       // RING_IDLEDLY bits 20:0, units of 8 timestamp bases
inline constexpr uint32_t kMaxCountMask = (1u << 20) - 1;        // RING_PWRCTX_MAXCNT bits 19:0, units of 640 ns
inline constexpr uint64_t kMaxCountUnitNs = 640;
inline constexpr uint64_t kMinIdleDelayNs = 5000;               // workaround 14025941587

struct Xe2IdleDelay {
  bool changed = false;       // the register needs the new value
  uint32_t idledly = 0;       // the RING_IDLEDLY value to write (other bits as read)
};
// The adjustment of 7.5 for one engine: 14025941587 raises the delay to at least 5000 ns (rounded up to whole units), then
// 16023105232 clears bit 31 and, when the delay is not strictly below the max-count time, lowers it to the largest whole number of
// units strictly below it (0 when the max count is 0). 16023105232 wins where the two conflict. Without a valid clock nothing changes.
Xe2IdleDelay adjust_idle_delay(uint32_t idledly, uint32_t maxcnt, const Xe2Clock& clock, bool wa_min_14025941587,
                               bool wa_below_16023105232);
// Reads RING_IDLEDLY and RING_PWRCTX_MAXCNT of the engine, writes the adjusted RING_IDLEDLY when it changed. Returns whether it wrote.
bool apply_idle_delay(IntelXe2Mmio& mmio, EngineId id, const Xe2Clock& clock, bool wa_min_14025941587, bool wa_below_16023105232);

}  // namespace hardware::intel_xe2

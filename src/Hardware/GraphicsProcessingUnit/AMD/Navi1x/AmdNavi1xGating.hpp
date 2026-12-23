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

// The clock-gating sequences of Navi1x.md 15.4, selected by the chip's feature flags of 15.3: graphics (fine-grain, medium-grain with its
// light sleep and the TCP/SM workaround, 3D coarse-grain, coarse-grain, the idle interrupts, all in RLC safe mode), the GFXOFF register
// side, SDMA clock gating and light sleep, ATHUB, MMHUB 2.0 and HDP 5.0. The SMU side of GFXOFF and of ATHUB power gating is not here
// (15.6). Every read-modify-write writes only when the value changes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kCgcgIdleThreshold = 0x36;
inline constexpr uint32_t kCglsDelay = 0xF;
inline constexpr uint32_t kWptrPollFrequency = 0x100, kWptrIdlePollCount = 0x90;
inline constexpr uint32_t kCgttKeepOff = 0xFF000000u;
inline constexpr uint32_t kSdmaInstanceStride = 4 * 0x600;   // 5.2: instance 1 at + 0x600 dwords
inline constexpr uint32_t kSdmaInstances = 2;

// The registers of the medium-grain workaround for a chip: 24 TCP control registers (20 on Navi 12) and the four SM control registers.
struct CgtsWorkaround {
  uint32_t tcp[24];
  uint32_t tcp_count;
  uint32_t sm[4];
};
CgtsWorkaround cgts_workaround(Chip chip);

// 15.4: the whole graphics update. Returns the safe-mode outcome (the writes happen in every case, see AmdNavi1xGc::in_safe_mode).
[[nodiscard]] SafeModeStatus gfx_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable);
// 15.4 "Graphics power-off", register side: when allowed, the RLC-SMU handshake enabled (RLC_PG_CNTL bit 23 clear) and
// GFX_POWER_GATING_ENABLE set; when not, GFX_POWER_GATING_ENABLE cleared (bit 23 is set only by rlc_start() when GFXOFF is not used).
void gfx_power_gating(AmdNavi1xGc& gc, bool allow);
// RLC_PERFMON_CLK_CNTL.PERFMON_CLOCK_STATE while counters are sampled.
void perfmon_clock(AmdNavi1xGc& gc, bool keep_running);

// 15.4 SDMA: SOFT_OVERRIDE0..7 cleared to gate (MGCG), MEM_POWER_OVERRIDE for light sleep (SDMA 5.0.0, 5.0.2, 5.0.5).
void sdma_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable);
// 15.4 ATHUB (2.0.0, 2.0.2): CG_ENABLE and CG_MEM_LS_ENABLE by the chip's flags.
void athub_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable);
// 15.4 MMHUB 2.0 (2.0.0, 2.0.2; nothing on a virtual function or on another MMHUB version).
void mmhub_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable);
// 15.4 HDP 5.0: memory power (light sleep) and medium-grain clock gating.
void hdp_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable);
// 15.4: HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE at hardware init.
void hdp_init(AmdNavi1xGc& gc);

}  // namespace hardware::amd_navi1x

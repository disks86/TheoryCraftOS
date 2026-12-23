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

// GFX clock and power gating and the GC resets of a GC 11 part (Navi3x.md 15.3, 15.4):
//   - GFX clock gating per supported flag (coarse grain and light sleep, their 3D variants, medium grain, repeater and SRAM fine grain)
//     inside RLC safe mode, with the CP poll and GUI-idle interrupt setup and the SDMA CGCG interrupt that coarse grain needs;
//   - RLC-controlled GFX power gating (with RLC_PG_DELAY_3 on the APUs);
//   - the CP index mutex, the per-queue resets of the MMIO path (gfx queue by CP_VMID_RESET, compute queue by dequeue and SPI reset),
//     the gfx and compute pipe resets for a queue that does not come back, the GFX soft reset (steps 1 to 9) and the idle test.
//
// The SDMA queue reset and the SDMA engine soft reset are AmdNavi3xSdma's; the MES RESET frame is AmdgpuCore's (AmdCoreMes). Mode 1,
// mode 2 and BACO go through the SMU (FirmwarePspSmu). Like AmdNavi3xGc nothing here locks: the holder of the GC lock calls these, and every
// function that selects a bank (GRBM_GFX_CNTL, GRBM_GFX_INDEX) restores select 0 / broadcast before it returns, on failure paths too.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

enum class PowerStatus : uint8_t {
  kOk,
  kNotApplicable,   // the chip does not support what was asked (no GFX PG flag): nothing written
  kSafeMode,        // the RLC did not acknowledge safe mode: nothing written
  kMutex,           // the CP index mutex could not be taken
  kTimeout,         // a queue, the VMID reset or a pipe did not go idle in time (the sequence was finished and the bank restored)
  kBadConfig,       // a pipe, queue or instance out of range
};
const char* power_status_name(PowerStatus status);

// --- 15.3 clock gating ----------------------------------------------------------------------------------------------------------------
struct GfxClockGatingReport {
  uint32_t applied = 0;       // the CgFlag bits of the GFX features that were switched
  bool perf_clock_skipped = false;   // the chip has PERF, but RLC_PERFMON_CLK_CNTL has no index in the companion (Open gaps)
};
inline constexpr uint32_t kCgcgIdleThreshold = 0x36, kCglsRepCompensationDelay = 0xF;
inline constexpr uint32_t kWptrPollFrequency = 0x100, kWptrIdlePollCount = 0x90;
inline constexpr uint32_t kGfxCgFlags = kCgGfxCgcg | kCgGfxCgls | kCgGfxMgcg | kCgGfxRfgcg | kCgGfxFgcg | kCgGfxPerf | kCgGfx3dCgcg | kCgGfx3dCgls;

// Enables (or disables) every GFX clock-gating feature of `chip` (15.3 table) inside one RLC safe-mode scope, in the order of 15.3:
// coarse grain (overrides, RLC_CGCG_CGLS_CTRL and _3D, CP_RB_WPTR_POLL_CNTL, GUI-idle interrupts, SDMAn_RLC_CGCG_CTRL.CGCG_INT_ENABLE for
// `sdma_instances`), medium grain, repeater fine grain, SRAM fine grain. Disabling writes the opposite values (overrides set, enables
// cleared, interrupts off; the poll setting is left). kNotApplicable when the chip has none of these flags.
[[nodiscard]] PowerStatus set_gfx_clock_gating(AmdNavi3xGc& gc, driver::ITimeSource& time, const ChipInfo& chip, bool enable,
                                               uint32_t sdma_instances, GfxClockGatingReport* report = nullptr);

// --- 15.3 power gating ----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kRlcPgDelay3Apu = 0x1388;
// RLC_PG_CNTL.GFX_POWER_GATING_ENABLE in safe mode; when enabling on an APU, RLC_PG_DELAY_3 = 0x1388 first. kNotApplicable on a chip
// without the GFX PG flag (the discrete parts).
[[nodiscard]] PowerStatus set_gfx_power_gating(AmdNavi3xGc& gc, driver::ITimeSource& time, const ChipInfo& chip, bool enable);

// --- 15.4 resets ----------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kCpMutexClient = 4;
inline constexpr uint32_t kCpMutexLocked = 0x9, kCpMutexRelease = 0x8;   // REQUEST 1 | CLIENTID 4, REQUEST 0 | CLIENTID 4
// CP_GFX_INDEX_MUTEX: write 0x9 and read back until it reads 0x9 (retried every microsecond up to the usec timeout).
[[nodiscard]] bool cp_index_mutex_acquire(AmdNavi3xGc& gc, driver::ITimeSource& time);
// Write 0x8 and read back until it no longer reads 0x9.
[[nodiscard]] bool cp_index_mutex_release(AmdNavi3xGc& gc, driver::ITimeSource& time);

// Gfx queue (ME 0, pipe 0..1, queue 0..1): safe mode, the mutex, the queue selected, its VMID (user queue: CP_GFX_HQD_VMID; a kernel
// queue uses VMID 0), SE broadcast writes, CP_VMID_RESET = (1 << vmid) | (1 << queue) in the pipe's queue field, poll CP_GFX_HQD_ACTIVE
// until 0, the mutex released, the banks restored, safe mode left.
[[nodiscard]] PowerStatus reset_gfx_queue(AmdNavi3xGc& gc, driver::ITimeSource& time, uint32_t pipe, uint32_t queue, bool user_queue);
// Compute queue (ME 1, pipe 0..3, queue 0..7): CP_HQD_DEQUEUE_REQUEST = 2, SPI_COMPUTE_QUEUE_RESET = 1, poll CP_HQD_ACTIVE until 0.
[[nodiscard]] PowerStatus reset_compute_queue(AmdNavi3xGc& gc, driver::ITimeSource& time, const ChipInfo& chip, uint32_t pipe, uint32_t queue);
// The gfx pipe of a queue whose reset failed: PFP_PIPEn_RESET and ME_PIPEn_RESET set then cleared in CP_ME_CNTL, then poll the queue's
// CP_VMID_RESET bit (16 + 8 x pipe + queue) and its CP_GFX_HQD_ACTIVE until clear. The caller then remaps the other kernel queues.
[[nodiscard]] PowerStatus reset_gfx_pipe(AmdNavi3xGc& gc, driver::ITimeSource& time, uint32_t pipe, uint32_t queue);
// A compute pipe: RS64: MEC_PIPEn_RESET set in CP_MEC_RS64_CNTL, CP_HQD_ACTIVE = 0 and CP_HQD_DEQUEUE_REQUEST = 0 on each queue of the
// pipe, the reset cleared. F32: CP_MEC_CNTL.MEC_ME1_PIPEn_RESET set then cleared.
[[nodiscard]] PowerStatus reset_compute_pipe(AmdNavi3xGc& gc, const ChipInfo& chip, uint32_t pipe, bool rs64);

// 15.4 GFX soft reset, steps 1 to 9 (the CP restart and the MES RESUME of step 10 are the bring-up's). `gfx_pipes` the gfx pipes in use.
// On a timeout the remaining steps still run (the CP is halted and the interrupts and safe mode restored), and kTimeout is returned.
[[nodiscard]] PowerStatus gfx_soft_reset(AmdNavi3xGc& gc, driver::ITimeSource& time, const ChipInfo& chip, uint32_t gfx_pipes);
// GRBM_STATUS.GUI_ACTIVE = 0.
[[nodiscard]] bool gfx_idle(AmdNavi3xGc& gc);

// --- 15.1 HDP 6, ATHUB 3 and MMHUB 3 clock gating -------------------------------------------------------------------------------------
// The block's registers: `mmio` the register BAR (byte offsets), `bases` the block's segment bases in dwords (IP discovery), `version`
// the block's IP version from discovery (it selects the register index).
struct GatingBlock {
  driver::IRegisterSpace& mmio;
  ArrayView<const uint32_t> bases;
  amd_core::IpVersion version;
};
// HDP 6 (0.0, 0.1, 1.0, 1.1, 4.0): HDP_CLK_CNTL.RC_MEM_CLK_SOFT_OVERRIDE = 1 (0xD8, 0xD5 on HDP 6.1.0); every ATOMIC / RC power enable and
// mode of HDP_MEM_POWER_CTRL (0xD4) cleared; when enabling, one mode (SD, else LS, else DS, from the chip's flags) set for both ATOMIC
// and RC with both _CTRL_EN bits; the override cleared last. kNotApplicable when the chip has no HDP LS / DS / SD flag (nothing written),
// kBadConfig for an HDP version outside 6.x or a segment without a base.
[[nodiscard]] PowerStatus set_hdp_clock_gating(const GatingBlock& hdp, const ChipInfo& chip, bool enable);
// ATHUB 3 (3.0.x, 3.3.0, 3.4.2): ATHUB_MISC_CNTL (0x75; 0xD7 on 3.0.1; 0xD8 on 3.3.0 and 3.4.2) CG_ENABLE [6] for the ATHUB MGCG flag and
// CG_MEM_LS_ENABLE [7] for the ATHUB LS flag, set when enabling and cleared when disabling. kNotApplicable without either flag.
[[nodiscard]] PowerStatus set_athub_clock_gating(const GatingBlock& athub, const ChipInfo& chip, bool enable);
// MMHUB 3 (3.0.0, 3.0.1, 3.3.x): MM_ATC_L2_MISC_CG ENABLE [18] for the MC MGCG flag and MEM_LS_ENABLE [19] for the MC LS flag. kNotApplicable
// without either flag (Navi 33 / MMHUB 3.0.2 has none), kBadConfig for an MMHUB the companion gives no index for (3.0.2, 3.4.x).
[[nodiscard]] PowerStatus set_mmhub_clock_gating(const GatingBlock& mmhub, const ChipInfo& chip, bool enable);

}  // namespace hardware::amd_navi3x

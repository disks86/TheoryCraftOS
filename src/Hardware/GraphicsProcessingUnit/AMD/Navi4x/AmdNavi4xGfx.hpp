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

// The graphics core steps of docs/Hardware/AMD/Navi4x.md section 7.3 that are register sequences of their own: the autoload wait (step
// 2), golden registers (3), topology and harvesting (7.6), RS64 start addresses (8.3), SH_MEM per VMID (7), the RLC (7.3.1), the command
// processor doorbell ranges, halt and un-halt (7.3.2), the RLC_CP_SCHEDULERS byte (7.3.4, 7.4) and the interrupt enables (11).
//
// Every poll is 1 us steps up to the device time-out (6.8); a function that can time out returns false and leaves the registers as the
// steps before the poll left them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"

namespace hardware::amd_navi4x {

// --- 7.3 step 2: PSP or backdoor load. CP_STAT = 0 and RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE = 1.
[[nodiscard]] bool wait_autoload_complete(AmdNavi4xMmio& mmio, uint64_t timeout_us = kDeviceTimeoutUs);

// --- 7.3 step 3
struct GoldenContext {
  uint8_t silicon_revision = 0;
  bool emulation = false;
  bool virtual_function = false;
};
struct GoldenEntry {
  reg::Reg reg;
  uint32_t mask, value;
  bool revision0_only;
};
inline constexpr GoldenEntry kGoldenEntries[] = {
    {reg::kDbMemConfig, 0x00008000, 0x00008000, false},
    {reg::kDbMemConfig, 0x0000000F, 0x0000000F, true},
    {reg::kCbHwControl1, 0x03000000, 0x03000000, true},
    {reg::kGl2cCtrl5, 0x00000070, 0x00000020, true},
};
// Read-modify-writes the entries that apply. Returns how many were written (0 under emulation or as a VF).
uint32_t apply_golden(AmdNavi4xMmio& mmio, const GoldenContext& context);

// --- 7.6
struct AddrConfig {
  uint32_t pipes = 0, packers = 0, pipe_interleave_bytes = 0, max_compressed_frags = 0, rb_per_se = 0, shader_engines = 0;
};
AddrConfig decode_addr_config(uint32_t gb_addr_config);

inline constexpr uint32_t kMaxShaderEngines = 8;
inline constexpr uint32_t kMaxArraysPerEngine = 2;
// Limits from the discovery GC table.
struct TopologyLimits {
  uint32_t shader_engines = 0, arrays_per_engine = 0, max_cu_per_array = 0, rb_per_engine = 0;
};
struct Topology {
  uint32_t active_arrays = 0;                                     // bit SE * arrays + SA
  uint32_t rb_mask = 0, rb_count = 0;
  uint32_t cu_bitmap[kMaxShaderEngines][kMaxArraysPerEngine] = {};   // two CU bits per active WGP
  uint32_t cu_count = 0;
};
// False when the limits do not fit (more engines or arrays than the tables, more than 32 arrays or backends, more than 32 CUs per array,
// an odd CU count per array or backends that do not divide among the arrays). The WGP registers are read per (SE, SA) through `index`.
[[nodiscard]] bool read_topology(AmdNavi4xMmio& mmio, GfxIndex& index, const TopologyLimits& limits, Topology* out);

// --- 8.3 start addresses
enum class Rs64Engine : uint8_t { kPfp, kMe, kMec };
// Program every pipe's PRGRM_CNTR_START(_HI) with `start`, then pulse the pipe resets (set, write, clear, write) in CP_ME_CNTL /
// CP_MEC_RS64_CNTL. PFP and ME: 2 pipes; MEC: `mec_pipes` (4 after a PSP load, 2 after a backdoor load).
void program_rs64_start(AmdNavi4xMmio& mmio, GrbmBanks& banks, Rs64Engine engine, uint64_t start, uint32_t mec_pipes = 4);

// --- 7.3 step 7: SH_MEM_CONFIG / SH_MEM_BASES for VMIDs 0..15, then the compute VMIDs from `first_compute_vmid` (8 on GC 12.0.x).
// ADDRESS_MODE 0 (64-bit) and ALIGNMENT_MODE 3 (unaligned) are the encodings of GcnShaderIsa.md and Vega.md; Navi4x.md names them only.
inline constexpr uint32_t kShMemAlignmentUnaligned = 3;
inline constexpr uint32_t kShMemAddressMode64 = 0;
uint32_t sh_mem_config_value();
void program_sh_mem(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t first_compute_vmid = 8);

// --- 7.3 step 7 constants. Neither register is in the KernelRegisters companion; the offsets and fields are taken from the GC 12.0.0
// register header (`regGRBM_CNTL` 0:0x0DA0 with READ_TIMEOUT [11:0], `regDB_RING_CONTROL` 0:0x13BB with COUNTER_CONTROL [1:0]; the
// same indices as Navi2x.KernelRegisters.md, whose GRBM_CNTL field is narrower): a fact, not code (status file F8).
inline constexpr reg::Reg kGrbmCntl{reg::Block::kGc, 0, 0x0DA0};
inline constexpr reg::Field kGrbmCntl_ReadTimeout{0, 12};
inline constexpr reg::Reg kDbRingControl{reg::Block::kGc, 0, 0x13BB};
inline constexpr reg::Field kDbRingControl_CounterControl{0, 2};
inline constexpr uint32_t kGrbmReadTimeout = 0xFF;
// GRBM_CNTL.READ_TIMEOUT = 0xFF (not on a virtual function); DB_RING_CONTROL.COUNTER_CONTROL = 1 when only one graphics pipe is used
// (the occlusion counters all go to that pipe). Both are read-modify-writes of their field.
void program_gfx_constants(AmdNavi4xMmio& mmio, bool virtual_function, bool single_gfx_pipe);

// --- 7.3.1 RLC
void rlc_stop(AmdNavi4xMmio& mmio);
// Steps 1-2 of a non-PSP start: stop, then RLC_CGCG_CGLS_CTRL = 0 and RLC_PG_CNTL = 0.
void rlc_prepare(AmdNavi4xMmio& mmio);
// Step 4: the clear-state buffer. False when the address is not 4-byte aligned or the size is 0.
[[nodiscard]] bool rlc_program_csib(AmdNavi4xMmio& mmio, uint64_t gpu_address, uint32_t bytes);
// Step 5: RLC_SRM_CNTL |= AUTO_INCR_ADDR | SRM_ENABLE.
void rlc_enable_srm(AmdNavi4xMmio& mmio);
// Step 6: SMU_HANDSHAKE_DISABLE when GFXOFF is not used, RLC_ENABLE_F32 = 1, 50 us.
void rlc_start(AmdNavi4xMmio& mmio, bool gfxoff_used);
// GRBM_SOFT_RESET.SOFT_RESET_RLC set, 50 us, clear, 50 us.
void rlc_soft_reset(AmdNavi4xMmio& mmio);
// 7.3.4 step 1 / 7.4 step 1: bits 31:8 kept, low byte 0x80 | me << 5 | pipe << 3 | queue.
constexpr uint32_t cp_schedulers_value(uint32_t old, uint32_t me, uint32_t pipe, uint32_t queue) {
  return (old & 0xFFFFFF00u) | 0x80u | ((me & 3u) << 5) | ((pipe & 3u) << 3) | (queue & 7u);
}
void set_kiq(AmdNavi4xMmio& mmio, uint32_t me, uint32_t pipe, uint32_t queue);

// --- 7.3.2 command processor
// The doorbell ranges of step 3 from the layout of section 4 (byte offsets in the doorbell BAR): 0x458, 0x7F8, 0x0, 0x450.
struct CpDoorbellRanges {
  uint32_t rb_lower, rb_upper, mec_lower, mec_upper;
};
CpDoorbellRanges cp_doorbell_ranges();
void program_cp_doorbell_ranges(AmdNavi4xMmio& mmio);
// Step 1: CNTX_BUSY, CNTX_EMPTY, CMP_BUSY, GFX_IDLE interrupt enables of CP_INT_CNTL_RING0 (`enable` false clears them).
void set_gui_idle_interrupts(AmdNavi4xMmio& mmio, bool enable);
// Step 4: clear ME_HALT and PFP_HALT, then poll CP_STAT = 0. False on a time-out.
[[nodiscard]] bool gfx_unhalt(AmdNavi4xMmio& mmio);
void gfx_halt(AmdNavi4xMmio& mmio);
// Step 4: MEC un-halt (resets 0, all pipes active, wait 50 us) or halt (invalidate, resets 1, inactive, MEC_HALT).
void mec_unhalt(AmdNavi4xMmio& mmio);
void mec_halt(AmdNavi4xMmio& mmio);
// Step 5: CP_MAX_CONTEXT = contexts - 1, CP_DEVICE_ID = 1.
void program_cp_constants(AmdNavi4xMmio& mmio, uint32_t hw_contexts = 8);
// 7.3 step 11: privileged-register, privileged-instruction, bad-opcode and end-of-pipe interrupts of CP_INT_CNTL_RING0.
void set_cp_fault_interrupts(AmdNavi4xMmio& mmio, bool enable);
// 7.3 step 1, direct load and the backdoor path with DPM: GPA_OVERRIDE in CPC_PSP_DEBUG and CPG_PSP_DEBUG.
void disable_gpa_mode(AmdNavi4xMmio& mmio);

// --- 15.1 graphics clock gating (CGCG, CGLS, MGCG, 3D CGCG/CGLS, repeater and graphics fine-grain gating), inside RLC safe mode.
// Enable: the nine override bits cleared, RLC_CGCG_CGLS_CTRL and _3D with idle threshold 0x36, CGCG_EN, delay 0xF and CGLS_EN,
// CP_RB_WPTR_POLL_CNTL poll frequency 0x100 / idle count 0x90, the CP_INT_CNTL idle interrupts, SDMA0/1_RLC_CGCG_CTRL.CGCG_INT_ENABLE.
// Disable: the override bits set, CGCG_EN and CGLS_EN cleared in both controls. PERFMON_CLOCK_STATE is left alone (see the status file).
// False when safe mode cannot be entered (nothing written then).
inline constexpr uint32_t kCgOverrideBits =
    reg::kRlcCgttMgcgOverride_GfxipMgcgOverride.mask() | reg::kRlcCgttMgcgOverride_GfxipCgcgOverride.mask() |
    reg::kRlcCgttMgcgOverride_GfxipCglsOverride.mask() | reg::kRlcCgttMgcgOverride_GfxipGfx3dCgOverride.mask() |
    reg::kRlcCgttMgcgOverride_GrbmCgttSclkOverride.mask() | reg::kRlcCgttMgcgOverride_RlcCgttSclkOverride.mask() |
    reg::kRlcCgttMgcgOverride_GfxipRepeaterFgcgOverride.mask() | reg::kRlcCgttMgcgOverride_RlcRepeaterFgcgOverride.mask() |
    reg::kRlcCgttMgcgOverride_GfxipFgcgOverride.mask();
[[nodiscard]] bool set_gfx_clock_gating(AmdNavi4xMmio& mmio, RlcSafeMode& safe_mode, bool enable);

}  // namespace hardware::amd_navi4x

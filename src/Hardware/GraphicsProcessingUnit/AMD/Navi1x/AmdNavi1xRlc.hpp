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

// The RLC of Navi1x.md 7.6 and the clear-state stream of 7.6/7.8: the primitive operations (stop, reset, start, clear-state pointer,
// save/restore machine, SPM VMID), the bring-up after a PSP autoload, the bring-up with direct RLC microcode loading (Cyan Skillfish
// without a PSP), the state checks of the backdoor-autoload path, and the clear-state PM4 stream built from the generated extents.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

enum class RlcStatus : uint8_t {
  kOk,
  kAutoloadTimeout,     // CP_STAT never 0 or BOOTLOAD_COMPLETE never 1 within 100 ms
  kBadImage,            // a microcode image that is empty or not a whole number of dwords
  kGuardedWriteFailed,  // a virtual function's RLC-guarded write was refused
  kNotBootable,         // backdoor autoload: no cold-boot/VDDGFX exit in RLC_HYP_RESET_VECTOR, or the RLC still running
  kBadArgument,         // a clear-state buffer address not 4-byte aligned or a length of 0
};

inline constexpr uint32_t kRlcWaitUs = 50;              // after reset edges and after start
inline constexpr uint32_t kAutoloadTimeoutUs = 100'000;
inline constexpr uint32_t kRlcPgHandshakeDisable = 1u << 23;   // RLC_PG_CNTL bit 23 (7.6 "Start")
inline constexpr uint32_t kRlcGpmLoadAddress = 0x2000;
inline constexpr uint32_t kSpmVmid = 0xF;

// Stop: clear RLC_CNTL.RLC_ENABLE_F32.
void rlc_stop(AmdNavi1xGc& gc);
// Reset: SOFT_RESET_RLC set, 50 us, clear, 50 us.
void rlc_reset(AmdNavi1xGc& gc);
// Start: RLC_PG_CNTL bit 23 when GFXOFF will not be used, RLC_ENABLE_F32, 50 us.
void rlc_start(AmdNavi1xGc& gc, bool gfxoff_used);
// The clear-state buffer pointer (through the RLC-guarded path on a VF).
[[nodiscard]] RlcStatus rlc_program_csib(AmdNavi1xGc& gc, uint64_t gpu_address, uint32_t bytes);
// The save/restore machine: RLC_SRM_CNTL |= AUTO_INCR_ADDR | SRM_ENABLE.
void rlc_enable_srm(AmdNavi1xGc& gc);
// RLC_SPM_MC_CNTL.RLC_SPM_VMID = 0xF.
void rlc_set_spm_vmid(AmdNavi1xGc& gc);
// Polls every microsecond up to 100 ms for CP_STAT == 0 and BOOTLOAD_COMPLETE == 1.
[[nodiscard]] RlcStatus rlc_wait_autoload(AmdNavi1xGc& gc);

// 7.6 bring-up after the PSP loaded the firmware: wait, clear-state pointer, SPM VMID, save/restore machine.
[[nodiscard]] RlcStatus rlc_bring_up_psp(AmdNavi1xGc& gc, uint64_t csib_address, uint32_t csib_bytes);
// 7.6 bring-up with direct loading: clear-state pointer, stop, gating off, microcode through RLC_GPM_UCODE_ADDR/DATA (the image's code
// section, little-endian dwords), version, pointer again, SPM VMID, start. Nothing is written for a bad image.
[[nodiscard]] RlcStatus rlc_bring_up_direct(AmdNavi1xGc& gc, ConstByteView ucode, uint32_t firmware_version, uint64_t csib_address,
                                            uint32_t csib_bytes, bool gfxoff_used);
// 7.6 backdoor autoload steps 3 to 6 once the autoload buffer is filled (the buffer layout is the RLC autoload companion's).
[[nodiscard]] RlcStatus rlc_backdoor_boot(AmdNavi1xGc& gc, uint64_t rlc_g_ucode_address, uint32_t rlc_g_ucode_bytes, uint64_t csib_address,
                                          uint32_t csib_bytes, bool gfxoff_used);

// The clear-state stream (7.6, 7.8 step 3). The buffer the RLC replays has no SET_BASE; the legacy ring's copy ends with it.
uint32_t clear_state_words(bool with_set_base);
// Writes the stream; false (and the writer failed) when it does not fit.
[[nodiscard]] bool write_clear_state(amd_core::AmdCorePm4Writer& writer, uint32_t tile_steering, bool with_set_base);
// The default of one context register of the clear-state table (0 for one the table does not set); false outside every extent.
[[nodiscard]] bool clear_state_default(uint32_t context_index, uint32_t* value);

}  // namespace hardware::amd_navi1x

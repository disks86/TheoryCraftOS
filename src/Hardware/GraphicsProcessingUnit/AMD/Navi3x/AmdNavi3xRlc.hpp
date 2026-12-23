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

// The RLC of GC 11 (Navi3x.md 7.4, 11.2, 15.2): the clear-state buffer (its layout, its size, the RLC's copy published through
// RLC_CSIB_*, and the submission on the kernel gfx rings with CP_MAX_CONTEXT / CP_DEVICE_ID), RLC safe mode, the RLC stop / start / reset,
// the save/restore machine, the GUI-idle interrupt, and the whole RLC resume per firmware load type.
//
// Like AmdNavi3xGc these functions do not lock: the holder of the device's GC lock calls them. Safe mode in particular brackets a group of
// clock- or power-gating writes made by one owner; RlcSafeMode is the scope of one such group.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

// --- 11.2 clear-state buffer -------------------------------------------------------------------------------------------------------------
// Size in dwords: 2 (PREAMBLE begin) + 3 (CONTEXT_CONTROL) + sum (2 + n) over the extents + 3 (tile steering) + 2 (PREAMBLE end) + 2
// (CLEAR_STATE) = 960 for the GFX11 extents.
uint32_t clear_state_words();
inline constexpr uint32_t kPreambleBeginClearState = 0x20000000, kPreambleEndClearState = 0x30000000;
inline constexpr uint32_t kContextControlLoad = 0x80000000;
// Fills `out` (at least clear_state_words() dwords) with the buffer; every context register 0 except the defaults of the companion, and
// PA_SC_TILE_STEERING_OVERRIDE = `tile_steering_override` (0 on every GC 11 chip, 7.3 step 9). False (nothing written) when `out` is short.
[[nodiscard]] bool build_clear_state(ArrayView<uint32_t> out, uint32_t tile_steering_override = 0);

// RLC_CSIB_ADDR_HI = address >> 32 (16 bits), RLC_CSIB_ADDR_LO = address & 0xFFFFFFFC, RLC_CSIB_LENGTH = bytes. False (nothing written)
// for an address beyond 48 bits, one that is not dword aligned, or a length of 0.
[[nodiscard]] bool publish_clear_state(AmdNavi3xGc& gc, uint64_t gpu_address, uint32_t bytes);

// The start of the kernel gfx queues (11.2): CP_MAX_CONTEXT = 7 and CP_DEVICE_ID = 1 through MMIO.
inline constexpr uint32_t kCpMaxContext = 7, kCpDeviceId = 1;
void program_gfx_context_limits(AmdNavi3xGc& gc);
// The clear-state submission of gfx ring `ring`: ring 0 gets the whole buffer, ring 1 (pipe 1) only CLEAR_STATE 0. The words of ring 0
// are those of build_clear_state(). False (writer refused) without room or for another ring.
[[nodiscard]] bool emit_clear_state(amd_core::AmdCorePm4Writer& writer, uint32_t ring, uint32_t tile_steering_override = 0);

// --- 15.2 safe mode ------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kSafeModeEnter = 0x3;   // CMD 1 | MESSAGE 1
inline constexpr uint32_t kSafeModeExit = 0x1;    // CMD 1 | MESSAGE 0
// Enter: write 0x3, then poll every microsecond until CMD reads 0 (usec timeout). False on a timeout: the RLC did not acknowledge, and the
// exit request is written so that the RLC is not left with a half-taken request.
[[nodiscard]] bool rlc_enter_safe_mode(AmdNavi3xGc& gc, driver::ITimeSource& time);
// Exit: write 0x1; the driver does not wait for it.
void rlc_exit_safe_mode(AmdNavi3xGc& gc);

// A scope in safe mode: entered on construction (check entered()), left on destruction when it was entered.
class RlcSafeMode {
 public:
  RlcSafeMode(AmdNavi3xGc& gc, driver::ITimeSource& time) : gc_(gc), entered_(rlc_enter_safe_mode(gc, time)) {}
  ~RlcSafeMode() {
    if (entered_) rlc_exit_safe_mode(gc_);
  }
  RlcSafeMode(const RlcSafeMode&) = delete;
  RlcSafeMode& operator=(const RlcSafeMode&) = delete;
  bool entered() const { return entered_; }

 private:
  AmdNavi3xGc& gc_;
  bool entered_;
};

// --- 7.4 -------------------------------------------------------------------------------------------------------------------------------
// CP_INT_CNTL_RING0: CNTX_BUSY, CNTX_EMPTY, CMP_BUSY and GFX_IDLE interrupt enables (7.3 step 14.1, 7.4 step 1).
void set_gui_idle_interrupt(AmdNavi3xGc& gc, bool enable);
// RLC_CNTL.RLC_ENABLE_F32 = 0.
void rlc_stop(AmdNavi3xGc& gc);
// Without GFXOFF: RLC_PG_CNTL.SMU_HANDSHAKE_DISABLE = 1 first. Then RLC_CNTL.RLC_ENABLE_F32 = 1 and wait 50 microseconds.
void rlc_start(AmdNavi3xGc& gc, driver::ITimeSource& time, bool gfxoff);
// GRBM_SOFT_RESET.SOFT_RESET_RLC = 1, 50 microseconds, = 0, 50 microseconds.
void rlc_reset(AmdNavi3xGc& gc, driver::ITimeSource& time);
// RLC_SRM_CNTL |= SRM_ENABLE | AUTO_INCR_ADDR.
void rlc_enable_srm(AmdNavi3xGc& gc);

struct RlcResumeConfig {
  amd_core::FirmwareLoadMethod load = amd_core::FirmwareLoadMethod::kPsp;
  uint64_t csb_gpu = 0;          // the RLC's copy of the clear-state buffer (VRAM)
  uint32_t csb_bytes = 0;
  bool gfxoff = true;            // false: the SMU handshake is turned off before the start
  const RlcV2* image = nullptr;  // the RLC images: needed for the direct load
};
// The whole of 7.4. PSP load: publish the CSB, enable the SRM. Otherwise: stop, GUI-idle interrupt off, coarse clock gating and power
// gating off, (direct load: the RLC images), publish the CSB, start. Fails before any write when the CSB address or length is not usable,
// when a direct load has no image, or for the SMU load method (not a GC 11 load type).
[[nodiscard]] LoadError rlc_resume(AmdNavi3xGc& gc, driver::ITimeSource& time, const RlcResumeConfig& config);

}  // namespace hardware::amd_navi3x

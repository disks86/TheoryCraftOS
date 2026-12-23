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

// The memory controller address map of docs/Hardware/AMD/SouthernSeaIslands.md section 7.4 (HDP surfaces, the display "MC stop", MC idle,
// VGA lock-out, system aperture, MC_VM_FB_LOCATION, HDP non-surface, no AGP, resume) and the reset-before-init decisions of 7.1 step 2.
//
// The display half of the MC stop (save VGA state, disable VGA rendering, blank the enabled CRTCs and wait a frame; and undoing it) is the
// display engine's (DisplayCore.md), reached through IAmdSiDisplayStop, which the device implements over the DisplayCore unit. Chips
// without a display engine (Hainan) need none.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

class IAmdSiDisplayStop {
 public:
  // 7.4 step 3, display half: VGA state saved, VGA rendering off, every enabled CRTC blanked and one frame waited. False when it could
  // not be done (the display is then left as it was).
  [[nodiscard]] virtual bool stop() = 0;
  // 7.4 step 10, display half: unblank what stop() blanked and restore the VGA state.
  virtual void resume() = 0;
  // 7.4 step 11: the VGA renderer off for good, so that it cannot overwrite driver memory.
  virtual void disable_vga_renderer() = 0;
  // 14.3 "disabling all sources", display half: every CRTC's vertical blank / line masks and page-flip enables cleared (the CRTC instance
  // offsets are DisplayCore's). The HPD pads are AmdSiIh's (their registers are in the Registers companion).
  virtual void mask_interrupts() = 0;

 protected:
  IAmdSiDisplayStop() = default;
  ~IAmdSiDisplayStop() = default;
};

enum class McMapStatus : uint8_t {
  Ok,
  NoDisplayStop,       // a chip with a display engine and no IAmdSiDisplayStop: nothing written
  DisplayStopFailed,   // the display could not be stopped: HDP steps 1-2 done, the MC untouched
  McBusy,              // SRBM_STATUS never showed the MC idle (step 4 or 10); the MC was taken out of blackout and the display resumed
  BadRange,            // a video memory range or scratch page the registers cannot hold: nothing written
};
const char* mc_map_status_name(McMapStatus status);

// 7.4 step 3: MC_SHARED_BLACKOUT_CNTL's blackout mode, bits 2:0 (open gap: the field position is not in the document).
inline constexpr uint32_t kMcBlackoutModeMask = 0x7;
inline constexpr uint32_t kMcBlackoutMode = 1;
// 7.4 step 4: SRBM_STATUS bits 8 to 12 (VMC, MCB, MCB non-display, MCC, MCD busy).
inline constexpr uint32_t kSrbmMcBusyMask = 0x1F00;
inline constexpr uint32_t kHdpSurfaceSlots = 32;

// 7.4 step 1 (repeated by 7.6 step 1): 0 to the five registers of each of the 32 HDP surface slots.
void clear_hdp_surfaces(AmdSiRegisterAccess& access);

// 7.4 step 3 and 4 (also step 2 of the resets of 15.6): the display stopped (when the chip has one), the MC in blackout, CPU framebuffer access
// blocked, then the MC idle wait. NoDisplayStop / DisplayStopFailed: nothing else written. McBusy: the MC stays stopped (the caller resumes it).
[[nodiscard]] McMapStatus mc_stop(AmdSiRegisterAccess& access, const ChipInfo& info, IAmdSiDisplayStop* display);
// 7.4 step 10, second half: out of blackout, BIF_FB_EN read and write enables, the display resumed.
void mc_resume(AmdSiRegisterAccess& access, const ChipInfo& info, IAmdSiDisplayStop* display);
// Steps 1 to 11 for `vram` (first and last byte, as MC_VM_FB_LOCATION holds them: 16 MiB granules) with the scratch page at `scratch_page`
// (page aligned, inside video memory).
[[nodiscard]] McMapStatus program_mc_address_map(AmdSiRegisterAccess& access, const ChipInfo& info, const FbRange& vram, uint64_t scratch_page,
                                                 IAmdSiDisplayStop* display);

// 7.1 step 2.
// "Posted": any CRTC enabled or CONFIG_MEMSIZE non-zero.
constexpr bool card_posted(bool any_crtc_enabled, uint32_t config_memsize) { return any_crtc_enabled || config_memsize != 0; }
struct PostFacts {
  bool any_crtc_enabled = false;
  uint32_t config_memsize = 0;
  bool smc_running = false;          // GFX7 discrete: SMC clock on and SMC_PC_C >= 0x20100 (AmdSiSmc::running)
  bool apple = false;                // the machine is an Apple one (SMBIOS / ACPI vendor, the caller's knowledge)
  uint32_t mc_vm_fb_location = 0;
};
enum class PostAction : uint8_t {
  None,          // posted: use the card as the firmware left it
  Post,          // not posted: run ASIC_Init (AtomBios)
  ResetAndPost,  // amdgpu's forced reset before init (GFX7 discrete with the SMC running; Apple with MC_VM_FB_LOCATION 0), then ASIC_Init
};
PostAction post_action(const ChipInfo& info, const PostFacts& facts);

}  // namespace hardware::amd_si

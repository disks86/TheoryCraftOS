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

// Scratch-register and FB-scratch setup, post detection and ASIC_Init (docs/Hardware/AMD/AtomBios.md 7.4, 7.5, 7.6, 18 item 4).
//
// The chip-specific parts of 7.4 (SR-IOV, AID APUs, the Fiji SMC rule, XGMI, reset-on-init, radeon's VM/Apple rule) belong to the chip
// unit, which knows them; this file gives it the register tests (BIOS_SCRATCH_7 bit 9, CONFIG_MEMSIZE, radeon's CRTC and CONFIG_MEMSIZE
// test with the generation the chip unit names) and the posting itself. The order
// a chip unit follows:
//
//   1. plan_scratch()          the scratch size, the BIOS_SCRATCH base and the VRAM the firmware owns (before the interpreter exists);
//   2. AmdAtomInterpreter::initialize({.scratch_bytes = plan.scratch_bytes, ...});
//   3. init_scratch_registers() (legacy images);
//   4. needs_post_*()          and, when the GPU needs posting, asic_init_legacy() or asic_init_v2_1() by the GC version (7.6).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

// The legacy BIOS_SCRATCH base of amdgpu (dword index, 7.5 step 1); radeon uses a per-family base the chip unit passes instead.
inline constexpr uint32_t kAmdgpuLegacyScratchBase = 0x5C9;
// The default FB scratch size (7.5).
inline constexpr uint32_t kDefaultScratchBytes = 20 * 1024;

// A block of VRAM the firmware owns and the driver must keep out of its allocator (7.5).
struct AtomVramReservation {
  uint64_t offset = 0;  // bytes from the start of VRAM
  uint64_t bytes = 0;
};

struct AtomScratchPlan {
  uint32_t scratch_bytes = kDefaultScratchBytes;   // pass to AmdAtomInterpreter::Config::scratch_bytes
  uint32_t scratch_base = 0;                       // BIOS_SCRATCH_0 as a dword index
  uint32_t firmware_capability = 0;                // atomfirmware: firmware_info.firmware_capability (0 on legacy images)
  bool atomfirmware = false;
  uint8_t reservation_count = 0;                   // 0, 1 or 2 entries of `reservations`
  AtomVramReservation reservations[2];
};

// 7.5 for the image's format (atomfirmware when the ROM header's format revision is 2 or more). `legacy_scratch_base` is the dword index of
// BIOS_SCRATCH_0 on a legacy image; `sriov_vf` selects the 2.2 reservations. Fails BadRevision for an atomfirmware image whose firmware info
// is missing or too short to hold bios_scratch_reg_startaddr; a missing VRAM usage table gives the default scratch size.
[[nodiscard]] AtomError plan_scratch(const AmdAtomImage& image, uint32_t legacy_scratch_base, bool sriov_vf, AtomScratchPlan* plan);

// 7.5 steps 2-3 of legacy images: S2 clears ATOM_S2_VRI_BRIGHT_ENABLE and (when `clear_dpms`: amdgpu always, radeon from DCE4) the DPMS
// state bit; S6 sets ATOM_S6_ACC_BLOCK_DISPLAY_SWITCH.
void init_scratch_registers(IAmdAtomHost& host, uint32_t scratch_base, bool clear_dpms);

// 7.4 rule 6: BIOS_SCRATCH_7 bit 9 clear means the GPU needs posting.
[[nodiscard]] bool needs_post_scratch(IAmdAtomHost& host, uint32_t scratch_base);
// 7.4 rule 7 (and radeon's step 3 read the other way round): CONFIG_MEMSIZE of 0 or all ones means not posted.
[[nodiscard]] constexpr bool needs_post_memsize(uint32_t config_memsize) { return config_memsize == 0 || config_memsize == 0xFFFFFFFFu; }

// radeon's post test (7.4 radeon steps 2-3; its step 1, a VM guest on Bonaire+ or an Apple EFI boot of R5xx and older, is the chip unit's
// "always post" decision and its step 4 the caller's). The display engine generation selects the CRTC enable registers; byte offsets of the
// document are turned into the dword indices the host takes.
enum class AtomRadeonDisplay : uint8_t {
  None,     // the chip has no display engine: only CONFIG_MEMSIZE is read
  Legacy,   // before AVIVO: CRTC_GEN_CNTL 0x50 | CRTC2_GEN_CNTL 0x3F8, bit 25 (CRTC_EN)
  Avivo,    // RS600-R7xx: D1CRTC_CONTROL 0x6080 | D2CRTC_CONTROL 0x6880, bit 0 (CRTC_EN)
  Dce4,     // DCE4 and later: CRTC_CONTROL 0x6E70 + CRTC offset of each CRTC the chip has, bit 0 (CRTC_MASTER_EN)
};
struct AtomRadeonPostCheck {
  AtomRadeonDisplay display = AtomRadeonDisplay::Dce4;
  uint8_t crtc_count = 6;     // DCE4+: how many of the six CRTC offsets the chip has (1-6)
  bool r600_or_later = true;  // CONFIG_MEMSIZE at byte 0x5428 (R600+) or 0xF8 (older)
};
// True when the card is posted: an enabled CRTC, or else a non-zero CONFIG_MEMSIZE. Fails BadArgument (and reads nothing) for a DCE4 check
// with a CRTC count of 0 or above 6.
[[nodiscard]] AtomError radeon_is_posted(IAmdAtomHost& host, const AtomRadeonPostCheck& check, bool* posted);

// The default engine and memory clocks (10 kHz units) at firmware info +8 and +0xC (7.6 legacy step 1, v2.1 step 2). NoClocks unless both are
// readable and non-zero.
[[nodiscard]] AtomError boot_clocks(const AmdAtomImage& image, uint32_t* sclk_10khz, uint32_t* mclk_10khz);

// 7.6 legacy form: ASIC_Init (command 0) with a 16-dword PS holding the boot clocks; then, when `speed_fan_control` (radeon before R600),
// SpeedFanControl (0x39) if present with a zeroed 16-dword PS. `run`, if given, receives the failing run.
[[nodiscard]] AtomError asic_init_legacy(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, bool speed_fan_control, AtomRun* run = nullptr);

// 7.6 v2.1 form: ASIC_Init must be 2.1 or later; PS = asic_init_ps_allocation_v2_1 with sclk | b3NORMAL_ENGINE_INIT << 24 and
// mclk | memflag << 24 (memflag: 0 after a frame-buffer reset, b3DRAM_SELF_REFRESH_EXIT to keep VRAM). The PSP bootloader wait of step 1 is
// the caller's (FirmwarePspSmu).
[[nodiscard]] AtomError asic_init_v2_1(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t memflag, AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Suspend, resume and reset (AtomBios.md 15.7, 18 item 8)

// The BIOS scratch registers around a suspend (radeon saves and restores all eight; amdgpu has sixteen).
inline constexpr uint32_t kMaxScratchRegisters = 16;
struct AtomScratchSave {
  uint32_t base = 0;
  uint8_t count = 0;
  uint32_t values[kMaxScratchRegisters] = {};
};
// Reads `count` (1-16) registers from `scratch_base`. BadArgument for a count outside 1-16.
[[nodiscard]] AtomError save_scratch_registers(IAmdAtomHost& host, uint32_t scratch_base, uint32_t count, AtomScratchSave* save);
void restore_scratch_registers(IAmdAtomHost& host, const AtomScratchSave& save);

// How the chip unit posts (7.6) and tests for posting (7.4 rules 6 and 7).
enum class AtomPostForm : uint8_t { Legacy, V2_1 };
enum class AtomPostTest : uint8_t {
  Scratch7,        // BIOS_SCRATCH_7 bit 9 (Bonaire and later, atomfirmware)
  ConfigMemsize,   // CONFIG_MEMSIZE 0 or all ones (SI; radeon's step 3 reads the same register the other way round)
};
struct AtomPostPlan {
  AtomPostForm form = AtomPostForm::Legacy;
  AtomPostTest test = AtomPostTest::Scratch7;
  uint32_t scratch_base = 0;          // BIOS_SCRATCH_0, dword index
  uint32_t config_memsize = 0x150A;   // CONFIG_MEMSIZE, dword index (amdgpu SI: 0x150A)
  bool speed_fan_control = false;     // legacy form on radeon before R600 (7.6 step 4)
};

struct AtomPostResult {
  AtomError error = AtomError::None;
  bool needed = false;   // the post test said the GPU was not posted (or the reset made posting mandatory)
  bool posted = false;   // ASIC_Init ran and succeeded
  AtomRun run;           // the ASIC_Init run (or the failing SpeedFanControl run)
};

// Resume: the 7.4 test again, and ASIC_Init only when it says the GPU lost its post (memflag 0 for the v2.1 form, as amdgpu posts).
[[nodiscard]] AtomPostResult post_on_resume(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, IAmdAtomHost& host, const AtomPostPlan& plan);
// After a full ASIC reset that loses the memory controller state: ASIC_Init unconditionally with memflag 0, then ATOM_S3_ASIC_GUI_ENGINE_HUNG
// cleared (it was set by mark_engine_hung while the hang was being recovered).
[[nodiscard]] AtomPostResult post_after_reset(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, IAmdAtomHost& host, const AtomPostPlan& plan);
// BIOS_SCRATCH_3 ATOM_S3_ASIC_GUI_ENGINE_HUNG: set while a hang is recovered, cleared after the reset (5.1).
void mark_engine_hung(IAmdAtomHost& host, uint32_t scratch_base, bool hung);

}  // namespace hardware::amd_atom

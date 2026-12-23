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

// The memory controller of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 7.4, 9.1 and 9.2): reading the memory
// configuration, choosing the VRAM and GTT ranges of the 32-bit MC address space, stopping and resuming the display controllers'
// memory access (rv515 "MC stop/resume"), and programming the address map.
//
// The placement arithmetic is the RadeonKmsCore unit's (amd_radeon::place_vram / place_gtt, RadeonKmsCore.md 9.1); this file adds the
// R6xx/R7xx inputs (the 0xE0000000 clamp, the IGP base kept from the firmware, 16 MiB framebuffer units) and the registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"

namespace hardware::amd_r600 {

// 9.1.
struct AmdR600MemoryConfig {
  uint32_t channel_bits = 0;      // 16, 32 or 64
  uint32_t channels = 0;          // 1, 2, 4 or 8
  uint32_t ramcfg = 0;            // RAMCFG / MC_ARB_RAMCFG as read (the tiling word of 7.5/7.6 takes fields from it)
  uint64_t vram_bytes = 0;        // CONFIG_MEMSIZE, clamped to 0xE0000000
  bool vram_clamped = false;
  uint64_t visible_bytes = 0;     // BAR 0 length, capped at the VRAM size
  uint64_t vram_base = 0;         // 0 on discrete boards; the firmware's base on IGPs: (MC_VM_FB_LOCATION & 0xFFFF) << 24
  uint32_t bus_bits() const { return channel_bits * channels; }
};
inline constexpr uint64_t kMaxVramBytes = 0xE0000000ull;

enum class AmdR600MemoryStatus : uint8_t { Ok, NoMemory, DeviceLost, NoGttRoom, BadAgp };
const char* memory_status_name(AmdR600MemoryStatus status);

// 9.1. `bar0_bytes`: the length of the framebuffer BAR. NoMemory: CONFIG_MEMSIZE reads 0 (not posted); DeviceLost: all-ones.
[[nodiscard]] AmdR600MemoryStatus read_memory_config(AmdR600Mmio& mmio, uint64_t bar0_bytes, AmdR600MemoryConfig* out);

// 9.2: the VRAM range at the config's base and a GTT of `gtt_bytes` (a multiple of 4 KiB) in the larger gap of the 32-bit space,
// or, on AGP, the AGP aperture. NoGttRoom: nothing fits.
struct AmdR600AddressMap {
  amd_radeon::AddressLayout layout;
  bool agp = false;
  uint64_t agp_base = 0;          // the AGP aperture's bus base (MC_VM_AGP_BASE source)
};
[[nodiscard]] AmdR600MemoryStatus choose_address_map(const AmdR600MemoryConfig& config, uint64_t gtt_bytes,
                                                     const amd_radeon::AgpAperture* agp, AmdR600AddressMap* out);

// 7.4 "MC stop" and "MC resume". The state saved between the two.
struct AmdR600McSave {
  uint32_t vga_render_control = 0;
  uint32_t vga_hdp_control = 0;
  bool crtc_enabled[2] = {false, false};
  bool blackout_set = false;    // stop wrote the blackout bits (so resume clears them)
  uint32_t timeouts = 0;        // waits of the sequence that ran out (the reference goes on; the caller logs them)
};
// The display registers the sequences use (AVIVO block, CRTC 2 at +0x800; RadeonKmsCore.md 12 and this document 7.4).
namespace display_reg {
inline constexpr uint32_t kCrtc2Offset = 0x800;
inline constexpr uint32_t kD1CrtcControl = 0x6080;
inline constexpr uint32_t kCrtcEn = 1u << 0;
inline constexpr uint32_t kCrtcDispReadRequestDisable = 1u << 24;
inline constexpr uint32_t kD1CrtcStatus = 0x609C;            // bit 0: in vertical blank
inline constexpr uint32_t kCrtcStatusVblank = 1u << 0;
inline constexpr uint32_t kD1CrtcFrameCount = 0x60A4;
inline constexpr uint32_t kD1CrtcUpdateLock = 0x60E8;
inline constexpr uint32_t kD1ModeMasterUpdateLock = 0x60E0;
inline constexpr uint32_t kD1ModeMasterUpdateMode = 0x60E4;
inline constexpr uint32_t kD1GrphUpdate = 0x6144;            // bit 2 surface update pending, bit 16 lock
inline constexpr uint32_t kGrphSurfaceUpdatePending = 1u << 2;
inline constexpr uint32_t kGrphUpdateLock = 1u << 16;
inline constexpr uint32_t kD1GrphPrimarySurfaceAddress = 0x6110;
inline constexpr uint32_t kD1GrphSecondarySurfaceAddress = 0x6118;
// R7xx high halves: CRTC 1 at 0x6914/0x691C, CRTC 2 at 0x6114/0x611C (7.4).
inline constexpr uint32_t kD1GrphPrimarySurfaceAddressHigh = 0x6914, kD1GrphSecondarySurfaceAddressHigh = 0x691C;
inline constexpr uint32_t kD2GrphPrimarySurfaceAddressHigh = 0x6114, kD2GrphSecondarySurfaceAddressHigh = 0x611C;
inline constexpr uint32_t kVgaRenderControl = 0x300;
inline constexpr uint32_t kVgaMemoryBaseAddress = 0x310;
inline constexpr uint32_t kVgaHdpControl = 0x328;
inline constexpr uint32_t kVgaMemoryDisable = 1u << 4;
inline constexpr uint32_t kD1VgaControl = 0x330, kD2VgaControl = 0x338;
inline constexpr uint32_t kBifFbEn = 0x5490;                 // bit 0 read enable, bit 1 write enable
inline constexpr uint32_t kBlackoutMask = 0x3;
}  // namespace display_reg
// Waits of the sequences (the reference's loop counts expressed as time).
inline constexpr uint64_t kVblankWaitUs = 100'000;
inline constexpr uint64_t kFrameWaitUs = 100'000;

void mc_stop(AmdR600Mmio& mmio, AmdR600McSave* save);
void mc_resume(AmdR600Mmio& mmio, AmdR600McSave* save, uint64_t vram_start);

// 7.4 steps 1 to 10. `scratch_page_mc`: the MC address of the 4 KiB VRAM scratch page (7.2 step 2). Returns the number of waits
// that ran out (MC idle, the sequences' waits); the registers are programmed whatever it is, as the reference does.
struct AmdR600McProgramResult {
  uint32_t timeouts = 0;
};
AmdR600McProgramResult program_mc(AmdR600Mmio& mmio, const AmdR600AddressMap& map, uint64_t scratch_page_mc);

// 7.4 step 1 / 7.5 step 1: the 32 HDP surface slots (five registers each, 0x18 bytes apart) to 0.
void clear_hdp_surfaces(AmdR600Mmio& mmio);
inline constexpr uint32_t kHdpSurfaceFirst = 0x2C14;
inline constexpr uint32_t kHdpSurfaceStride = 0x18;
inline constexpr uint32_t kHdpSurfaceSlots = 32;

// The MC_VM_FB_LOCATION value of 7.4 step 7.
constexpr uint32_t fb_location(uint64_t vram_start, uint64_t vram_end) {
  return static_cast<uint32_t>((((vram_end >> 24) & 0xFFFF) << 16) | ((vram_start >> 24) & 0xFFFF));
}

}  // namespace hardware::amd_r600

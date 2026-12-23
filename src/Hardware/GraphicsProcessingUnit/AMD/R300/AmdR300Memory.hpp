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

// Video memory of an R300-R500 Radeon or RS4xx-RS7xx chipset core (docs/Hardware/AMD/R300.md 9.1, 9.2, 12.2): sizing, bus width, the
// RS690/RS740 IntegratedSystemInfo clocks, the GPU address layout (frame buffer and GART window), and the MC programming with the
// display stop and resume around it, in the legacy and the AVIVO form.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"

namespace hardware::amd_r300 {

namespace mem_reg {
inline constexpr uint32_t kConfigMemsize = 0x00F8, kConfigAperSize = 0x0108, kHostPathCntl = 0x0130, kHdpAperCntl = 1u << 23;
inline constexpr uint32_t kHdpFbLocation = 0x0134;
inline constexpr uint32_t kMemCntl = 0x0140, kMcFbLocation = 0x0148, kMcAgpLocation = 0x014C, kAgpBase2 = 0x015C, kNbTom = 0x015C;
inline constexpr uint32_t kAgpBase = 0x0170;
inline constexpr uint32_t kCpCsqCntl = 0x0740;
// Legacy display.
inline constexpr uint32_t kGenmoWt = 0x03C2, kGenmoVgaRamEn = 1u << 1;
inline constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtcExtCntl = 0x0054, kCrtcStatus = 0x005C, kCurOffset = 0x0260, kCrtc2GenCntl = 0x03F8;
inline constexpr uint32_t kCrtc2Status = 0x03FC, kCur2Offset = 0x0360, kOv0ScaleCntl = 0x0420, kOv0Enable = 1u << 30;
inline constexpr uint32_t kDisplayBaseAddr = 0x023C, kCrtc2DisplayBaseAddr = 0x033C;
inline constexpr uint32_t kCrtcVlineCrntVline = 0x0210, kCrtc2VlineCrntVline = 0x0310;
inline constexpr uint32_t kCurLock = 1u << 31, kCrtcDisplayDis = 1u << 10, kCrtcCurEn = 1u << 16, kCrtcDispReqEnB = 1u << 26;
inline constexpr uint32_t kCrtcEn = 1u << 25, kCrtc2DisplayDis = 1u << 23;
// AVIVO display (CRTC 2 at +0x800).
inline constexpr uint32_t kVgaRenderControl = 0x0300, kVgaMemoryBaseAddress = 0x0310, kVgaHdpControl = 0x0328;
inline constexpr uint32_t kCrtcStride = 0x800;
inline constexpr uint32_t kD1CrtcControl = 0x6080, kD1CrtcStatus = 0x609C, kD1CrtcStatusPosition = 0x60A0, kD1CrtcFrameCount = 0x60A4;
inline constexpr uint32_t kD1ModeMasterUpdateLock = 0x60E0, kD1ModeMasterUpdateMode = 0x60E4, kD1CrtcUpdateLock = 0x60E8;
inline constexpr uint32_t kD1GrphPrimarySurfaceAddress = 0x6110, kD1GrphSecondarySurfaceAddress = 0x6118, kD1GrphUpdate = 0x6144;
inline constexpr uint32_t kAvivoCrtcEn = 1u << 0, kDispReadRequestDisable = 1u << 24, kGrphUpdateLock = 1u << 16;
inline constexpr uint32_t kGrphSurfaceUpdatePending = 1u << 2;
// MC indices (5.3).
inline constexpr uint32_t kRv515McFbLocation = 0x01, kRv515McAgpLocation = 0x02, kRv515McAgpBase = 0x03, kRv515McAgpBase2 = 0x04;
inline constexpr uint32_t kRv515McCntl = 0x05;
inline constexpr uint32_t kR520McFbLocation = 0x04, kR520McAgpLocation = 0x05, kR520McAgpBase = 0x06, kR520McAgpBase2 = 0x07;
inline constexpr uint32_t kR520McCntl0 = 0x08;
inline constexpr uint32_t kRs600McFbLocation = 0x04, kRs600McAgpLocation = 0x05, kRs600McAgpBase = 0x06, kRs600McAgpBase2 = 0x07;
inline constexpr uint32_t kRs690McFbLocation = 0x100;
}  // namespace mem_reg

inline constexpr uint64_t kMiB = 1024ull * 1024ull;

// What the PCI probe and the BIOS give the sizing (9.1).
struct MemoryInputs {
  uint64_t bar0_base = 0;          // bus address of the frame-buffer aperture
  uint64_t bar0_size = 0;
  bool sideport_present = false;   // RS690/RS740: from the IntegratedSystemInfo table
  uint64_t user_limit = 0;         // module option: shrinks the real size only (0: none)
  uint64_t gart_size = 512 * kMiB; // requested GART size (default 512 MiB)
  // AGP only: the bridge's aperture.
  uint64_t agp_base = 0;
  uint64_t agp_size = 0;
};

struct MemoryInfo {
  uint64_t aperture_size = 0;   // CPU-accessible size (step 1)
  uint64_t real_size = 0;       // video memory present
  uint64_t mc_size = 0;         // length of the frame-buffer window given to the MC
  uint64_t visible_size = 0;    // min(real, aperture)
  uint64_t igp_base = 0;        // IGPs: the frame buffer's GPU address as the BIOS left it (after the sideport skip)
  bool memsize_written = false; // CONFIG_MEMSIZE was 0 (discrete) or recomputed (RS400/RS480)
  uint32_t bus_width_bits = 128;
};

// 9.1 steps 1-6 and the bus width. Reads (and, where the document says so, writes) the registers.
[[nodiscard]] bool size_memory(AmdR300Access& access, const MemoryInputs& inputs, MemoryInfo* out);
uint32_t memory_bus_width(AmdR300Access& access);

// The RS690/RS740 IntegratedSystemInfo fields 9.1 reads; the caller copies them from the AtomBIOS table (crev 0: table absent).
struct IgpSystemInfo {
  uint8_t crev = 0;
  // crev 1
  uint32_t boot_memory_clock_10khz = 0;   // ulBootUpMemoryClock
  uint16_t k8_memory_clock_mhz = 0;       // usK8MemoryClock
  uint16_t fsb_clock_mhz = 0;             // usFSBClock
  uint8_t ht_link_width = 0;              // ucHTLinkWidth
  // crev 2
  uint32_t boot_sideport_clock_10khz = 0; // ulBootUpSidePortClock
  uint32_t boot_uma_clock_10khz = 0;      // ulBootUpUMAClock
  uint32_t ht_link_freq_10khz = 0;        // ulHTLinkFreq
  uint16_t min_ht_link_width = 0;         // usMinHTLinkWidth
};
struct IgpClocks {
  uint32_t sideport_mclk_mhz = 0, system_mclk_mhz = 0, ht_clk_mhz = 0, ht_width = 0;
  uint32_t k8_bandwidth = 0, ht_bandwidth = 0, sideport_bandwidth = 0;
};
// `bios_default_mclk_10khz`: the firmware-info default memory clock (0 if none).
IgpClocks igp_clocks(const IgpSystemInfo& info, uint32_t bios_default_mclk_10khz);

// 9.2: the GPU address layout.
struct AddressLayout {
  uint64_t vram_start = 0, vram_end = 0;
  uint64_t gtt_start = 0, gtt_end = 0, gtt_size = 0;
  uint64_t real_size = 0, mc_size = 0;   // after the cut to the BAR size
  bool cut_to_bar = false;
};
enum class LayoutError : uint8_t { Ok, NoRoomForGart, BadInputs };
// Allowed chipset GART sizes (9.5): 32 MiB to 2 GiB in powers of two; anything else becomes 32 MiB.
uint64_t chipset_gart_size(uint64_t requested);
// The chipset GART size code of MC 0x38 bits 3:1 (0 = 32 MiB ... 6 = 2 GiB).
uint32_t chipset_gart_size_code(uint64_t size);
[[nodiscard]] LayoutError compute_layout(const AmdR300Chip& chip, const MemoryInputs& inputs, const MemoryInfo& info, AddressLayout* out);
// The FB/AGP location encoding (start >> 16) | ((end >> 16) << 16).
constexpr uint32_t location_value(uint64_t start, uint64_t end) {
  return static_cast<uint32_t>(((start >> 16) & 0xFFFFu) | (((end >> 16) & 0xFFFFu) << 16));
}

// 12.2: wait for a vertical blank of `crtc` (0 or 1); returns at once for a disabled CRTC, false when the CRTC is not scanning.
[[nodiscard]] bool wait_vertical_blank(AmdR300Access& access, uint32_t crtc);

// 9.2: display stop, MC program, display resume.
struct LegacyDisplaySave {
  uint8_t genmo = 0;
  uint32_t crtc_ext = 0, crtc_gen = 0, cur_offset = 0, crtc2_gen = 0, cur2_offset = 0;
};
struct AvivoDisplaySave {
  uint32_t vga_render = 0, vga_hdp = 0;
  bool crtc_enabled[2] = {};
};

class AmdR300MemoryController {
 public:
  AmdR300MemoryController(AmdR300Access& access, const AddressLayout& layout) : access_(access), layout_(layout) {}
  void set_agp(uint64_t aperture_bus_address) { agp_ = true, agp_base_ = aperture_bus_address; }
  // The layout once memory is sized (the device builds the controller before that: the soft reset of 7.1 step 6 needs only the display
  // stop and resume, which do not use it).
  void set_layout(const AddressLayout& layout) { layout_ = layout; }

  void legacy_display_stop(LegacyDisplaySave* save);
  [[nodiscard]] Wait legacy_mc_program();
  void legacy_display_resume(const LegacyDisplaySave& save);

  // Returns the number of waits that expired (the sources go on).
  uint32_t avivo_display_stop(AvivoDisplaySave* save);
  [[nodiscard]] Wait avivo_mc_program();
  uint32_t avivo_display_resume(const AvivoDisplaySave& save);

  // The whole of 9.2 for the chip (stop, program, resume). Wait::Timeout when the MC never went idle.
  [[nodiscard]] Wait program();

 private:
  uint32_t wait_frame_change(uint32_t crtc);

  AmdR300Access& access_;
  AddressLayout layout_;
  bool agp_ = false;
  uint64_t agp_base_ = 0;
};

}  // namespace hardware::amd_r300

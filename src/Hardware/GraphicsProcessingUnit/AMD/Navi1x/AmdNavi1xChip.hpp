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

// Identification of a Navi 1x chip (docs/Hardware/AMD/Navi1x.md): the PCI device IDs of 1.1, the revision strap and the external revision of
// 1.2, the fixed IP versions of 1.3 (the values a chip without a discovery table uses), the limits of section 3, the firmware image names
// and the "wks" rule of section 8, the GC information of 7.5, the display resources of section 12, the clock- and power-gating features of
// 15.3, the peak and profiling clocks of 15.6 and the compute target versions of 17.1.
//
// Everything here is a pure function of its arguments or a constant table: no state, no allocation, usable from any context.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_navi1x {

// Two SDMA instances on every Navi 1x (1.3; Cyan Skillfish too).
inline constexpr uint32_t kSdmaInstances = 2;

using amd_core::IpVersion;

enum class Chip : uint8_t { kNavi10, kNavi14, kNavi12, kCyanSkillfish };

// Clock-gating and power-gating features (15.3), one bit each.
namespace cg {
inline constexpr uint32_t kGfxMgcg = 1u << 0;
inline constexpr uint32_t kGfxMgls = 1u << 1;
inline constexpr uint32_t kGfxCgcg = 1u << 2;
inline constexpr uint32_t kGfxCgls = 1u << 3;   // not set on any Navi1x chip (15.3 lists coarse-grain gating only)
inline constexpr uint32_t kCpLs = 1u << 4;
inline constexpr uint32_t kRlcLs = 1u << 5;
inline constexpr uint32_t kIhCg = 1u << 6;
inline constexpr uint32_t kHdpMgcg = 1u << 7;
inline constexpr uint32_t kHdpLs = 1u << 8;
inline constexpr uint32_t kSdmaMgcg = 1u << 9;
inline constexpr uint32_t kSdmaLs = 1u << 10;
inline constexpr uint32_t kMcMgcg = 1u << 11;
inline constexpr uint32_t kMcLs = 1u << 12;
inline constexpr uint32_t kAthubMgcg = 1u << 13;
inline constexpr uint32_t kAthubLs = 1u << 14;
inline constexpr uint32_t kVcnMgcg = 1u << 15;
inline constexpr uint32_t kJpegMgcg = 1u << 16;
inline constexpr uint32_t kBifMgcg = 1u << 17;
inline constexpr uint32_t kBifLs = 1u << 18;
inline constexpr uint32_t kGfxFgcg = 1u << 19;   // not advertised by any Navi1x chip (15.4, fine-grain)
inline constexpr uint32_t kGfx3dCgcg = 1u << 20; // not in the 15.3 table for any Navi1x chip: the 3D coarse-grain sequence stays off
}  // namespace cg
namespace pg {
inline constexpr uint32_t kVcn = 1u << 0;
inline constexpr uint32_t kVcnDpg = 1u << 1;
inline constexpr uint32_t kJpeg = 1u << 2;
inline constexpr uint32_t kAthub = 1u << 3;
inline constexpr uint32_t kMmhub = 1u << 4;   // never set on Navi1x (15.4)
}  // namespace pg

// The GC information of 7.5 (the gpu_info firmware files, mirrored by the discovery table). Not known for Cyan Skillfish (19, "No public
// source"): `known` is false there and the values come from the discovery table of a "2" part.
struct GcInfo {
  bool known = false;
  uint32_t shader_engines = 0;
  uint32_t cu_per_sh = 0;
  uint32_t sh_per_se = 0;
  uint32_t rb_per_se = 0;
  uint32_t tccs = 0;
  uint32_t gprs = 0;
  uint32_t max_gs_threads = 0;
  uint32_t gs_table_depth = 0;
  uint32_t gs_prim_buffer_depth = 0;
  uint32_t parameter_cache_depth = 0;
  uint32_t double_offchip_lds_buffer = 0;
  uint32_t wave_size = 0;
  uint32_t max_waves_per_simd = 0;
  uint32_t max_scratch_slots_per_cu = 0;
  uint32_t lds_kib = 0;
  uint32_t sc_per_sh = 0;
  uint32_t packer_per_sc = 0;
};

// The display resources of section 12.
struct DisplayResources {
  uint8_t pipes, timing_generators, output_pixel_processors, video_planes, stream_encoders, audio_endpoints, plls, ddc_channels, dsc_encoders,
      writeback, display_vmids;
};

// What section 3, 1.3 and 15.3 say about one chip.
struct ChipInfo {
  Chip chip;
  const char* name;           // "Navi 10"
  const char* family_name;    // linux-firmware's prefix: "navi10", "navi14", "navi12", "cyan_skillfish2"
  bool apu;
  // 1.3 (the fixed values; a chip with a discovery table reads its own). A revision written "x" in 1.3 is given as 0 here: the code paths
  // test only major and minor (1.3 notes 3 to 5).
  IpVersion gc, sdma, mmhub, athub, osssys, hdp, nbio, mp, thm, smuio, vcn, dcn;
  uint8_t external_revision_base;   // 1.2: external revision = strap revision + this
  uint8_t external_revision_end;    // the end of the chip's range (exclusive)
  // Section 3.
  uint32_t pc_lines;
  bool bvh_intersect;
  bool dot_instructions;
  bool sdma_compressed_copies;
  // 15.3.
  uint32_t cg_flags;
  uint32_t pg_flags;
  DisplayResources display;
  uint32_t kfd_target_version;       // 17.1: gfx_target_version
  const char* gfx_target_name;       // "gfx1010"
  GcInfo gc_info;                    // 7.5
};

inline constexpr uint8_t kFamilyNv = 0x8F;   // the "NV" family user mode sees (1.2, 17)
inline constexpr uint32_t kHardwareContexts = 8;
inline constexpr uint32_t kMaxWavesPerSimd = 20;
inline constexpr uint32_t kWave64VgprsPerSimd = 512;
inline constexpr uint32_t kSgprsPerWave = 108;
inline constexpr uint32_t kSimdsPerCu = 2;
inline constexpr uint32_t kGl2LineBytes = 128;
inline constexpr uint32_t kMaxWorkGroupsPerSe = 128;
inline constexpr uint32_t kVgprGranuleWave64 = 4, kVgprGranuleWave32 = 8;

// The table entry of a chip.
const ChipInfo& chip_info(Chip chip);
// 1.1: the chip of a PCI device ID (vendor 0x1002 assumed), or nullptr.
const ChipInfo* chip_for_device(uint16_t device);
// 1.1: the PCI device IDs of the family, for the registration's match list.
inline constexpr uint32_t kPciDeviceCount = 21;
uint16_t pci_device_id(uint32_t index);
// 1.1/7.1: Cyan Skillfish "2" (devices 0x13FE and 0x143F) has a discovery table and loads firmware through the PSP; the other Cyan Skillfish
// IDs have neither. Discrete chips always have both.
bool has_discovery_table(uint16_t device);
bool firmware_through_psp(uint16_t device);

// 1.2: the 4-bit revision of RCC_DEV0_EPF0_STRAP0 (STRAP_ATI_REV_ID_DEV0_F0 [27:24]); 0 under SR-IOV, where the strap is not readable.
uint8_t strap_revision(uint32_t strap0, bool virtual_function);
// The external revision user-mode address libraries use.
uint8_t external_revision(const ChipInfo& chip, uint8_t strap_revision);
// The chip an external revision falls in (1.2 ranges), or nullptr.
const ChipInfo* chip_for_external_revision(uint8_t external);

// 1.2 / 16: GFXOFF is allowed on Navi 10 only for PCI revisions 0xC2 and 0xC3, never on Cyan Skillfish, always on Navi 12 and 14.
bool gfxoff_allowed(const ChipInfo& chip, uint8_t pci_revision);
// Section 8 / 16: Navi 14 uses the "wks" CP images except on device 0x7340 with a PCI revision other than 0x00.
bool uses_wks_firmware(const ChipInfo& chip, uint16_t device, uint8_t pci_revision);

// The firmware images of section 8.
enum class Image : uint8_t {
  kSos, kAsd, kTa, kCap, kSmc,
  kPfp, kMe, kCe, kMec, kMec2, kRlc, kSdma, kSdma1,
  kVcn, kDmcu, kGpuInfo,
};
// A firmware name as linux-firmware spells it ("amdgpu/navi14_pfp_wks.bin").
struct FirmwareName {
  char text[48] = {};
  uint32_t length = 0;
  StringView view() const { return StringView(text, length); }
};
// The name of `image` for this chip and PCI function. False when the chip has no such image: the PSP images, SMC and VCN on Cyan Skillfish
// (linux-firmware ships none, and the non-"2" parts load directly), the capability table off Navi 12, the DMCU off Navi 12, gpu_info on
// Navi 10/14 is named (the files exist) but see needs_gpu_info().
[[nodiscard]] bool firmware_name(const ChipInfo& chip, Image image, uint16_t device, uint8_t pci_revision, FirmwareName* out);
// Section 8 / 7.5: whether the driver reads the gpu_info file: Navi 12 and Cyan Skillfish without a discovery table only.
bool needs_gpu_info(const ChipInfo& chip, uint16_t device);
// Section 8: the "mec2" image is optional; a VF does not load the RLC image; navi12_cap.bin only on a VF.
inline bool image_optional(Image image) { return image == Image::kMec2 || image == Image::kDmcu; }

// 15.6: the peak graphics clock in MHz by PCI revision (0 for Cyan Skillfish, which has no profiles), and the standard profiling clocks.
uint32_t peak_gfx_clock_mhz(const ChipInfo& chip, uint8_t pci_revision);
inline constexpr uint32_t kStandardGfxClockMhz = 1300, kStandardMemClockMhz = 625, kStandardSocClockMhz = 980;
inline constexpr uint32_t kOverdriveVoltageScale = 4;   // 1/4 mV units

// 15.6: the SMU driver-interface version the firmware is expected to report (0 for Cyan Skillfish, which has none).
uint32_t expected_driver_if_version(const ChipInfo& chip);

}  // namespace hardware::amd_navi1x

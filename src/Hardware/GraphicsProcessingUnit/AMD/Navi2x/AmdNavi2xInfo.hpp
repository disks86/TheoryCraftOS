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

// The GFX10.3 facts of the render node's INFO ioctl (docs/Hardware/AMD/Navi2x.md 17; the ioctl itself is AmdgpuCore's
// amd_info_ioctl over IAmdInfoDevice). This file turns the chip facts of section 1 and 3 and the topology the bring-up measured
// (7.5, AmdNavi2xGfx::GfxTopology) into the chip part of AmdInfoDeviceState, the IP blocks of HW_IP_INFO, the CP firmware versions of
// FW_VERSION and the codec tables of VIDEO_CAPS (13). The memory, clock, PCI Express and counter fields belong to the subsystems that
// own them (GMC, SMU, the PCI layer) and are left as the caller filled them.
//
// Pure functions of their arguments; nothing is kept.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

// 1.1: the GPU counter runs at 100 MHz on every GC 10.3 chip (10 kHz units), and the kernel reports 1024 shader-visible VGPRs.
inline constexpr uint32_t kInfoCounterClock10Khz = 10000;
inline constexpr uint32_t kInfoShaderVisibleVgprs = 1024;
// The graphics IP version reported to user mode (17): 10.3 on every chip of this unit; SDMA 5.2 (10.3).
inline constexpr uint32_t kInfoGfxMajor = 10, kInfoGfxMinor = 3;
inline constexpr uint32_t kInfoSdmaMajor = 5, kInfoSdmaMinor = 2;

// What the bring-up read besides the topology.
struct InfoChipInput {
  uint16_t device_id = 0;        // PCI device ID
  uint8_t pci_revision = 0;      // PCI revision ID
  uint32_t strap_revision = 0;   // STRAP_ATI_REV_ID of 1.2 (chip_rev)
  uint32_t max_cu_per_sa = 0;    // the discovery table's GC record (CUs per SA)
  uint32_t num_tcc = 0;          // the discovery table's GC record (gc_num_gl2c): TCCs before harvesting
  uint32_t wave_size = 0;        // the discovery table's GC record (gc_wave_size)
  bool sriov_vf = false;
};

// Why info_device_state refused.
enum class InfoStatus : uint8_t {
  kOk,
  kBadChip,       // Chip::kUnknown
  kBadTopology,   // more SEs or SAs per SE than GFX10.3 has (7.5), or no SA at all
  kBadInput,      // a zero CU, TCC or wave count from the discovery table
};

// The CU bitmap of one SA (17: "the CU bitmap per SE/SA, which reveals harvested SAs"): each active WGP w of the SA sets CUs 2w and
// 2w + 1. A disabled SA reads 0.
uint32_t info_cu_bitmap(const GfxTopology& topology, uint32_t se, uint32_t sa);

// Fills the chip and graphics fields of `out` (identity, family, external revision, APU flag, SE/SA counts, RB mask, CU bitmaps and
// count, TCC count and disable mask, MALL size, VGPRs, wave size, counter clock, hardware contexts, tile-steering override 0 (7.5
// step 7)). Leaves every other field as it was. On a failure `out` is not changed.
[[nodiscard]] InfoStatus info_device_state(const ChipInfo& chip, const GfxTopology& topology, const InfoChipInput& input,
                                           amd_core::AmdInfoDeviceState& out);

// HW_IP_INFO's block of GFX and SDMA (17: graphics 10.3, SDMA 5.2 with the chip's instances; `gc` and `sdma` are the discovery
// versions). VCN and JPEG come from the video engines of 13 and are answered by video_block / jpeg_block.
amd_core::AmdInfoBlock info_gfx_block(IpVersion gc, bool ready);
amd_core::AmdInfoBlock info_sdma_block(const ChipInfo& chip, IpVersion sdma, bool ready);
// VCN: `instances` the VCN instances that are not harvested. JPEG: absent on Navi 24 (13); one decode ring per instance.
amd_core::AmdInfoBlock info_vcn_block(IpVersion vcn, uint32_t instances, bool ready);
amd_core::AmdInfoBlock info_jpeg_block(Chip chip, IpVersion jpeg, uint32_t instances, bool ready);

// FW_VERSION for the CP images user mode checks (17: ME, PFP, MEC for predication, the cleaner shader and task/mesh). The second
// MEC reports the first one's image (GFX10.3 loads one MEC image for both). Absent for any other image.
Optional<amd_core::AmdInfoFirmware> info_cp_firmware(const CpFirmwareVersions& versions, amd_core::InfoFirmware which);

// The AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX of a codec of 13 (the index count for a value outside the enum).
uint32_t info_codec_index(VideoCodec codec);
// VIDEO_CAPS: the list of 13 in the UAPI's form (type, width, height, width x height pixels per frame, level). Returns the number of
// entries written, or an empty value when `out` is too small for the list (nothing is written then).
Optional<uint32_t> info_video_codecs(ArrayView<const VideoCap> caps, ArrayView<amd_core::AmdInfoVideoCodec> out);

}  // namespace hardware::amd_navi2x

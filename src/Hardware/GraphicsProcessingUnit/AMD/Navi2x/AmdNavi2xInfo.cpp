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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"

namespace hardware::amd_navi2x {

namespace {

// HW_IP_INFO's discovery word: major << 16 | minor << 8 | revision.
constexpr uint32_t discovery_word(IpVersion v) {
  return uint32_t{v.major} << 16 | uint32_t{v.minor} << 8 | uint32_t{v.revision};
}

// Each WGP bit w becomes CU bits 2w and 2w + 1 (bit interleave of the WGP mask with itself). WGP masks are at most 16 bits wide
// (GFX10.3 has at most 5 WGPs per SA), so the result fits 32 bits.
constexpr uint32_t spread_wgps(uint32_t wgp) {
  uint32_t x = wgp & 0xFFFFu;
  x = (x | x << 8) & 0x00FF00FFu;
  x = (x | x << 4) & 0x0F0F0F0Fu;
  x = (x | x << 2) & 0x33333333u;
  x = (x | x << 1) & 0x55555555u;
  return x | x << 1;
}
static_assert(spread_wgps(0b1) == 0b11 && spread_wgps(0b101) == 0b110011 && spread_wgps(0x1F) == 0x3FF);

// The index into the [4][4] CU bitmaps of the UAPI: [SE][SA]. GFX10.3 has at most 4 SEs and 2 SAs per SE (7.5), so the plain index
// is used and no SE folds into another row.
constexpr uint32_t bitmap_index(uint32_t se, uint32_t sa) { return se * 4 + sa; }

}  // namespace

uint32_t info_cu_bitmap(const GfxTopology& topology, uint32_t se, uint32_t sa) {
  if (se >= topology.shader_engines || sa >= topology.arrays_per_se || topology.arrays_per_se > kMaxArraysPerSe) [[unlikely]] {
    return 0;
  }
  const uint32_t index = se * topology.arrays_per_se + sa;
  if (index >= kMaxArrays) [[unlikely]] return 0;
  // A disabled SA's WGP map is 0 already (7.5 step 5), the SA mask check covers a caller that filled only the SA mask.
  const uint32_t enabled = 0u - ((topology.active_sa_mask >> index) & 1u);
  return spread_wgps(topology.active_wgp[index]) & enabled;
}

InfoStatus info_device_state(const ChipInfo& chip, const GfxTopology& topology, const InfoChipInput& input,
                             amd_core::AmdInfoDeviceState& out) {
  if (chip.chip == Chip::kUnknown) [[unlikely]] return InfoStatus::kBadChip;
  if (topology.shader_engines == 0 || topology.shader_engines > kMaxShaderEngines || topology.arrays_per_se == 0 ||
      topology.arrays_per_se > kMaxArraysPerSe) [[unlikely]] {
    return InfoStatus::kBadTopology;
  }
  if (input.max_cu_per_sa == 0 || input.num_tcc == 0 || input.wave_size == 0) [[unlikely]] return InfoStatus::kBadInput;

  uint32_t bitmap[16] = {};
  uint32_t cus = 0;
  for (uint32_t se = 0; se < topology.shader_engines; ++se) {
    for (uint32_t sa = 0; sa < topology.arrays_per_se; ++sa) {
      const uint32_t bits = info_cu_bitmap(topology, se, sa);
      bitmap[bitmap_index(se, sa)] = bits;
      cus += static_cast<uint32_t>(__builtin_popcount(bits));
    }
  }

  out.device_id = input.device_id;
  out.pci_rev = input.pci_revision;
  out.chip_rev = input.strap_revision;
  out.external_rev = external_revision(chip.chip, input.strap_revision, input.device_id);
  out.family = chip.family;
  out.apu = chip.apu;
  out.sriov_vf = input.sriov_vf;
  out.max_shader_engines = topology.shader_engines;
  out.max_sh_per_se = topology.arrays_per_se;
  out.xclk_10khz = kInfoCounterClock10Khz;
  out.backend_enable_mask = topology.active_rb_mask;
  out.max_backends_per_se = topology.rb_per_se;
  out.max_hw_contexts = GfxTopology::kHardwareContexts;
  out.cu_active_number = cus;
  for (uint32_t i = 0; i < 16; ++i) out.cu_bitmap[i] = bitmap[i];
  out.wave_front_size = input.wave_size;
  out.max_gprs = kInfoShaderVisibleVgprs;
  out.max_cu_per_sh = input.max_cu_per_sa;
  out.max_texture_channel_caches = input.num_tcc;
  out.tcc_disabled_mask = topology.disabled_tcc_mask;
  out.pa_sc_tile_steering_override = 0;   // 7.5 step 7: 0 in the clear state on GFX10.3
  out.mall_size = uint64_t{chip.mall_mib} << 20;
  return InfoStatus::kOk;
}

amd_core::AmdInfoBlock info_gfx_block(IpVersion gc, bool ready) {
  amd_core::AmdInfoBlock b;
  b.present = gc.present();
  b.valid = b.present && ready;
  b.major = kInfoGfxMajor;
  b.minor = kInfoGfxMinor;
  b.discovery = discovery_word(gc);
  b.instances = b.present ? 1u : 0u;
  return b;
}

amd_core::AmdInfoBlock info_sdma_block(const ChipInfo& chip, IpVersion sdma, bool ready) {
  amd_core::AmdInfoBlock b;
  b.present = sdma.present() && chip.sdma_instances != 0;
  b.valid = b.present && ready;
  b.major = kInfoSdmaMajor;
  b.minor = kInfoSdmaMinor;
  b.discovery = discovery_word(sdma);
  b.instances = b.present ? chip.sdma_instances : 0u;
  return b;
}

amd_core::AmdInfoBlock info_vcn_block(IpVersion vcn, uint32_t instances, bool ready) {
  amd_core::AmdInfoBlock b;
  b.present = vcn.present() && instances != 0;
  b.valid = b.present && ready;
  b.major = vcn.major;
  b.minor = vcn.minor;
  b.discovery = discovery_word(vcn);
  b.instances = b.present ? instances : 0u;
  return b;
}

amd_core::AmdInfoBlock info_jpeg_block(Chip chip, IpVersion jpeg, uint32_t instances, bool ready) {
  amd_core::AmdInfoBlock b;
  b.present = has_jpeg(chip) && jpeg.present() && instances != 0;
  b.valid = b.present && ready;
  b.major = jpeg.major;
  b.minor = jpeg.minor;
  b.discovery = discovery_word(jpeg);
  b.instances = b.present ? instances : 0u;
  b.rings_per_instance = b.present ? 1u : 0u;
  return b;
}

Optional<amd_core::AmdInfoFirmware> info_cp_firmware(const CpFirmwareVersions& versions, amd_core::InfoFirmware which) {
  switch (which) {
    case amd_core::InfoFirmware::kMe:
      return amd_core::AmdInfoFirmware{versions.me, versions.me_feature};
    case amd_core::InfoFirmware::kPfp:
      return amd_core::AmdInfoFirmware{versions.pfp, 0};
    case amd_core::InfoFirmware::kMec1:
    case amd_core::InfoFirmware::kMec2:
      return amd_core::AmdInfoFirmware{versions.mec, 0};
    default:
      return {};
  }
}

uint32_t info_codec_index(VideoCodec codec) {
  namespace d = amd_core::uapi::drm;
  constexpr uint32_t kIndex[] = {
      d::kAmdgpuInfoVideoCapsCodecIdxMpeg2, d::kAmdgpuInfoVideoCapsCodecIdxMpeg4, d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc,
      d::kAmdgpuInfoVideoCapsCodecIdxVc1,   d::kAmdgpuInfoVideoCapsCodecIdxHevc,  d::kAmdgpuInfoVideoCapsCodecIdxJpeg,
      d::kAmdgpuInfoVideoCapsCodecIdxVp9,   d::kAmdgpuInfoVideoCapsCodecIdxAv1,
  };
  static_assert(sizeof(kIndex) / sizeof(kIndex[0]) == static_cast<uint32_t>(VideoCodec::kAv1) + 1);
  const uint32_t i = static_cast<uint32_t>(codec);
  // A value outside the enum maps to the count, which the ioctl leaves out of the answer.
  if (i >= sizeof(kIndex) / sizeof(kIndex[0])) [[unlikely]] return d::kAmdgpuInfoVideoCapsCodecIdxCount;
  return kIndex[i];
}

Optional<uint32_t> info_video_codecs(ArrayView<const VideoCap> caps, ArrayView<amd_core::AmdInfoVideoCodec> out) {
  if (caps.size() > out.size()) [[unlikely]] return {};
  uint32_t n = 0;
  for (const VideoCap& c : caps) {
    amd_core::AmdInfoVideoCodec& e = out[n++];
    e.type = info_codec_index(c.codec);
    e.max_width = c.max_width;
    e.max_height = c.max_height;
    e.max_pixels_per_frame = uint32_t{c.max_width} * c.max_height;
    e.max_level = c.max_level;
  }
  return n;
}

}  // namespace hardware::amd_navi2x

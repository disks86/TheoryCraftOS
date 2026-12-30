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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xUserRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace d = amd_core::uapi::drm;
using amd_core::AmdInfoBlock;
using amd_core::AmdInfoFirmware;
using amd_core::AmdInfoVideoCodec;
using amd_core::InfoBlock;
using amd_core::InfoFirmware;

// The CU-bitmap layout of drm_amdgpu_info_device: [4 SEs][4 arrays].
constexpr uint32_t kBitmapArrays = 4;

constexpr uint32_t discovery_version(IpVersion v) { return uint32_t{v.major} << 16 | uint32_t{v.minor} << 8 | v.revision; }

constexpr AmdInfoVideoCodec codec(uint32_t type, uint32_t width, uint32_t height, uint32_t level) {
  return AmdInfoVideoCodec{type, width, height, width * height, level};
}

// Section 13, in its order. Levels as the UAPI codes them (H.264 5.2 = 52, HEVC 6.2 = 186); none for VP9 and JPEG.
constexpr AmdInfoVideoCodec kDecode[] = {
    codec(d::kAmdgpuInfoVideoCapsCodecIdxMpeg2, 1920, 1088, 3),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxMpeg4, 1920, 1088, 5),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxVc1, 1920, 1088, 4),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, 4096, 4096, 52),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxHevc, 8192, 4352, 186),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxVp9, 8192, 4352, 0),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxJpeg, 8192, 8192, 0),
};
constexpr AmdInfoVideoCodec kEncode[] = {
    codec(d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, 4096, 4096, 0),
    codec(d::kAmdgpuInfoVideoCapsCodecIdxHevc, 4096, 4096, 0),
};

constexpr AmdInfoFirmware fw(uint32_t version, uint32_t feature) { return AmdInfoFirmware{version, feature}; }

}  // namespace

InfoStatus info_device_state(const ChipInfo& chip, const GcInfo& gc, const GcConfig& config, const InfoChipInput& input,
                             amd_core::AmdInfoDeviceState& out) {
  if (gc.shader_engines == 0 || gc.shader_engines > kMaxShaderEngines || gc.sh_per_se == 0 || gc.sh_per_se > kMaxArraysPerSe ||
      gc.cu_per_sh == 0) [[unlikely]]
    return InfoStatus::kBadTopology;
  amd_core::AmdInfoDeviceState s = out;
  s.device_id = input.device_id;
  s.chip_rev = input.strap_revision;
  s.external_rev = external_revision(chip, input.strap_revision);
  s.pci_rev = input.pci_revision;
  s.family = kFamilyNv;
  s.max_shader_engines = gc.shader_engines;
  s.max_sh_per_se = gc.sh_per_se;
  s.xclk_10khz = input.xclk_10khz;
  s.backend_enable_mask = config.rb_bitmap;
  s.max_backends_per_se = gc.rb_per_se;
  s.max_hw_contexts = kHardwareContexts;
  s.apu = chip.apu;
  s.sriov_vf = input.virtual_function;
  s.va_bits = kInfoVaBits;
  s.max_pfn = (1ull << kInfoVaBits) / kInfoPageBytes;
  s.cpu_page_size = kInfoPageBytes;
  s.cu_active_number = config.active_cus;
  for (uint32_t i = 0; i < 16; ++i) s.cu_bitmap[i] = 0;
  for (uint32_t se = 0; se < kMaxShaderEngines; ++se) {
    for (uint32_t sh = 0; sh < kMaxArraysPerSe; ++sh) s.cu_bitmap[se * kBitmapArrays + sh] = config.cu_bitmap[se][sh];
  }
  s.wave_front_size = gc.wave_size;
  s.max_gprs = gc.gprs;
  s.max_cu_per_sh = gc.cu_per_sh;
  s.max_texture_channel_caches = gc.tccs;
  s.gs_vgt_table_depth = gc.gs_table_depth;
  s.gs_prim_buffer_depth = gc.gs_prim_buffer_depth;
  s.max_gs_threads = gc.max_gs_threads;
  s.double_offchip_lds_buf = gc.double_offchip_lds_buffer;
  s.pa_sc_tile_steering_override = config.tile_steering;
  s.tcc_disabled_mask = input.tcc_disabled_mask;
  out = s;
  return InfoStatus::kOk;
}

AmdInfoBlock info_block(const ChipInfo& chip, InfoBlock which, bool ready) {
  AmdInfoBlock b;
  const bool video = chip.chip != Chip::kCyanSkillfish;
  switch (which) {
    case InfoBlock::kGfx:
      b = AmdInfoBlock{true, ready, kInfoGfxMajor, kInfoGfxMinor, discovery_version(chip.gc), 1, 0};
      break;
    case InfoBlock::kSdma:
      b = AmdInfoBlock{true, ready, chip.sdma.major, chip.sdma.minor, discovery_version(chip.sdma), kSdmaInstances, 0};
      break;
    case InfoBlock::kVcn:
      if (video) b = AmdInfoBlock{true, ready, chip.vcn.major, chip.vcn.minor, discovery_version(chip.vcn), 1, 0};
      break;
    case InfoBlock::kJpeg:
      // JPEG 2.0 sits in the VCN IP: its discovery version is the VCN's (UVD hardware IP).
      if (video) b = AmdInfoBlock{true, ready, kInfoJpegMajor, kInfoJpegMinor, discovery_version(chip.vcn), 1, 1};
      break;
    case InfoBlock::kUvd:
    case InfoBlock::kVce:
    case InfoBlock::kVpe:
      break;
  }
  return b;
}

Optional<AmdInfoFirmware> info_firmware(const FirmwareVersions& v, InfoFirmware which, uint32_t index) {
  switch (which) {
    case InfoFirmware::kMe: return fw(v.me, v.me_feature);
    case InfoFirmware::kPfp: return fw(v.pfp, v.pfp_feature);
    case InfoFirmware::kCe: return fw(v.ce, v.ce_feature);
    case InfoFirmware::kRlc: return fw(v.rlc, v.rlc_feature);
    case InfoFirmware::kRlcSrlc: return fw(v.rlc_srlc, 0);
    case InfoFirmware::kRlcSrlg: return fw(v.rlc_srlg, 0);
    case InfoFirmware::kRlcSrls: return fw(v.rlc_srls, 0);
    case InfoFirmware::kMec1: return fw(v.mec, v.mec_feature);
    case InfoFirmware::kMec2: return fw(v.mec2, v.mec2_feature);
    case InfoFirmware::kSdma:
      if (index >= kSdmaInstances) [[unlikely]] return {};
      return fw(index == 0 ? v.sdma : v.sdma1, 0);
    case InfoFirmware::kVcn: return fw(v.vcn, 0);
    case InfoFirmware::kSmc: return fw(v.smc, 0);
    case InfoFirmware::kSos: return fw(v.sos, 0);
    case InfoFirmware::kAsd: return fw(v.asd, 0);
    default: return {};
  }
}

Optional<ArrayView<const AmdInfoVideoCodec>> info_video_codecs(const ChipInfo& chip, bool encode) {
  if (chip.chip == Chip::kCyanSkillfish) return {};
  if (encode) return ArrayView<const AmdInfoVideoCodec>(kEncode, sizeof(kEncode) / sizeof(kEncode[0]));
  return ArrayView<const AmdInfoVideoCodec>(kDecode, sizeof(kDecode) / sizeof(kDecode[0]));
}

Optional<uint32_t> info_hdp_flush_page(bool virtual_function) {
  if (virtual_function) return {};
  return kInfoHdpFlushPage;
}

// ------------------------------------------------------------------------------------------------------------------------------- READ_MMR_REG

bool AmdNavi1xMmrSource::read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  if (dword_offset > 0x3FFFFFFFu) [[unlikely]] return false;
  const uint32_t byte_offset = dword_offset * 4;
  if (!user_readable_register(byte_offset)) [[unlikely]] return false;
  const bool all_se = se == amd_core::kReadMmrBroadcast;
  const bool all_sh = sh == amd_core::kReadMmrBroadcast;
  if (all_se && all_sh) {
    *value = gc_.read(byte_offset);
    return true;
  }
  gc_.with_instances([&](auto select) {
    select(all_se ? kAll : static_cast<int32_t>(se), all_sh ? kAll : static_cast<int32_t>(sh), kAll);
    *value = gc_.read(byte_offset);
  });
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------- device

Optional<uint32_t> AmdNavi1xInfoDevice::crtc_index(uint32_t) {
  return {};   // the display is not started (section 12): no CRTC has an ID
}

AmdInfoBlock AmdNavi1xInfoDevice::block(InfoBlock which) {
  bool ready = false;
  switch (which) {
    case InfoBlock::kGfx: ready = snapshot_.gfx_ready; break;
    case InfoBlock::kSdma: ready = snapshot_.sdma_ready; break;
    case InfoBlock::kVcn: ready = snapshot_.vcn_ready; break;
    case InfoBlock::kJpeg: ready = snapshot_.jpeg_ready; break;
    default: break;
  }
  return info_block(chip_, which, ready);
}

AmdInfoFirmware AmdNavi1xInfoDevice::firmware(InfoFirmware which, uint32_t index) {
  Optional<AmdInfoFirmware> answer = info_firmware(snapshot_.firmware, which, index);
  return answer.has_value() ? *answer : AmdInfoFirmware{};
}

void AmdNavi1xInfoDevice::mmr_begin() {
  if (power_ == nullptr) return;
  kernel::ScopedMutex guard(mmr_lock_);
  if (power_->begin_gfx_access()) {
    ++mmr_open_;
    ++mmr_brackets_;
  }
}

void AmdNavi1xInfoDevice::mmr_end() {
  if (power_ == nullptr) return;
  kernel::ScopedMutex guard(mmr_lock_);
  if (mmr_open_ == 0) return;   // the matching begin was refused
  --mmr_open_;
  power_->end_gfx_access();
}

bool AmdNavi1xInfoDevice::dpm_enabled() { return power_ != nullptr && power_->dpm_enabled(); }

int AmdNavi1xInfoDevice::read_sensor(amd_core::InfoSensor sensor, uint32_t* value) {
  if (power_ == nullptr) [[unlikely]] return amd_core::info_err::kEinval;
  return power_->read_sensor(sensor, value);
}

Optional<ArrayView<const AmdInfoVideoCodec>> AmdNavi1xInfoDevice::video_codecs(bool encode) {
  return info_video_codecs(chip_, encode);
}

}  // namespace hardware::amd_navi1x

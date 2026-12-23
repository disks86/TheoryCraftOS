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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"

namespace hardware::amd_core {

namespace {

namespace d = uapi::drm;
using namespace info_err;

constexpr uint64_t kGpuPage = 4096;
// VCE firmware before 53.45 handles only 40-bit addresses (DEV_INFO caps the VA size).
constexpr uint32_t kVceFw5345 = (53u << 24) | (45u << 16);
constexpr uint32_t kMilliwattPerWatt = 1000;
// The CAIL masks of the PCI Express speeds and widths: ASIC support in the low 16 bits, the platform's in the high 16.
constexpr uint32_t kCailSupportShift = 16;
constexpr uint32_t kWidthX2 = 0x02, kWidthX4 = 0x04, kWidthX8 = 0x08, kWidthX12 = 0x10, kWidthX16 = 0x20,
                   kWidthX32 = 0x40;
// TA firmware indices (enum ta_fw_type).
constexpr uint32_t kTaXgmi = 2, kTaRas = 3, kTaHdcp = 4, kTaDtm = 5, kTaRap = 6, kTaSecureDisplay = 7;

uint64_t get(ConstByteView bytes, const uapi::UapiField& field) { return uapi_get(bytes, field).value_or(0); }
void put(ByteView bytes, const uapi::UapiField& field, uint64_t value, uint32_t index = 0) {
  (void)uapi_put(bytes, field, value, index);   // (the answer buffers are sized for their structures)
}
uint64_t saturating_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }
uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

// Copies the first min(return_size, answer size) bytes of `answer` to the caller.
int answer(IAmdInfoFile& file, uint64_t out, uint32_t size, ConstByteView bytes) {
  const uint64_t n = min64(size, bytes.size());
  if (!file.copy_to_user(out, bytes.first(n))) [[unlikely]] return kEfault;
  return 0;
}
int answer_u32(IAmdInfoFile& file, uint64_t out, uint32_t size, uint32_t value) {
  uint8_t bytes[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16),
                      static_cast<uint8_t>(value >> 24)};
  return answer(file, out, size, ConstByteView(bytes, 4));
}
int answer_u64(IAmdInfoFile& file, uint64_t out, uint32_t size, uint64_t value) {
  uint8_t bytes[8];
  for (uint32_t i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
  return answer(file, out, size, ConstByteView(bytes, 8));
}

// The block a render-node IP type answers from (absent for a number that is no IP type).
Optional<InfoBlock> block_of(IAmdInfoDevice& device, uint32_t hw_ip) {
  switch (hw_ip) {
    case d::kAmdgpuHwIpGfx:
    case d::kAmdgpuHwIpCompute: return InfoBlock::kGfx;
    case d::kAmdgpuHwIpDma: return InfoBlock::kSdma;
    case d::kAmdgpuHwIpUvd:
    case d::kAmdgpuHwIpUvdEnc: return InfoBlock::kUvd;
    case d::kAmdgpuHwIpVce: return InfoBlock::kVce;
    case d::kAmdgpuHwIpVcnDec:
    case d::kAmdgpuHwIpVcnEnc: return InfoBlock::kVcn;
    case d::kAmdgpuHwIpVcnJpeg: return device.block(InfoBlock::kJpeg).present ? InfoBlock::kJpeg : InfoBlock::kVcn;
    case d::kAmdgpuHwIpVpe: return InfoBlock::kVpe;
    default: return {};
  }
}

struct IbAlignment {
  uint32_t start, size;
};
IbAlignment ib_alignment(uint32_t hw_ip) {
  switch (hw_ip) {
    case d::kAmdgpuHwIpGfx:
    case d::kAmdgpuHwIpCompute: return {32, 32};
    case d::kAmdgpuHwIpUvd:
    case d::kAmdgpuHwIpVcnDec:
    case d::kAmdgpuHwIpVcnJpeg: return {256, 64};
    default: return {256, 4};   // DMA, VCE, UVD_ENC, VCN_ENC, VPE
  }
}

int hw_ip_info(ConstByteView args, IAmdInfoDevice& device, ByteView out) {
  if (get(args, d::drm_amdgpu_info::query_hw_ip_ip_instance) >= d::kAmdgpuHwIpInstanceMaxCount) [[unlikely]] return kEinval;
  const uint32_t hw_ip = static_cast<uint32_t>(get(args, d::drm_amdgpu_info::query_hw_ip_type));
  const Optional<InfoBlock> which = block_of(device, hw_ip);
  if (!which) [[unlikely]] return kEinval;
  const AmdInfoBlock block = device.block(*which);
  if (!block.present || !block.valid) return 0;   // the answer stays zero
  namespace f = d::drm_amdgpu_info_hw_ip;
  const uint32_t slots = cs_entities_per_ip(hw_ip);
  const uint32_t ready = device.user_rings(hw_ip);
  const uint32_t rings = ready < slots ? ready : slots;
  const bool userq = hw_ip == d::kAmdgpuHwIpGfx || hw_ip == d::kAmdgpuHwIpCompute || hw_ip == d::kAmdgpuHwIpDma;
  const IbAlignment alignment = ib_alignment(hw_ip);
  put(out, f::hw_ip_version_major, block.major);
  put(out, f::hw_ip_version_minor, block.minor);
  put(out, f::ip_discovery_version, device.before_vega10() ? 0 : block.discovery);
  put(out, f::capabilities_flags, 0);
  put(out, f::available_rings, (uint64_t{1} << rings) - 1);
  put(out, f::userq_num_slots, userq ? device.userq_slots(hw_ip) : 0);
  put(out, f::ib_start_alignment, alignment.start);
  put(out, f::ib_size_alignment, alignment.size);
  return 0;
}

int hw_ip_count(ConstByteView args, IAmdInfoDevice& device, IAmdInfoFile& file, uint32_t* count) {
  const uint32_t hw_ip = static_cast<uint32_t>(get(args, d::drm_amdgpu_info::query_hw_ip_type));
  const Optional<InfoBlock> which = block_of(device, hw_ip);
  if (!which) [[unlikely]] return kEinval;
  const AmdInfoBlock block = device.block(*which);
  if (!block.present || !block.valid) [[unlikely]] return kEinval;
  if (file.in_partition()) {
    uint32_t mask = 0;
    int r = 0;
    switch (*which) {
      case InfoBlock::kGfx: r = file.partition_instances(InfoPartitionBlock::kGfx, &mask); break;
      case InfoBlock::kSdma: r = file.partition_instances(InfoPartitionBlock::kSdma, &mask); break;
      case InfoBlock::kVcn:
      case InfoBlock::kJpeg: r = file.partition_instances(InfoPartitionBlock::kVcn, &mask); break;
      default: return kEinval;
    }
    if (r != 0) [[unlikely]] return r;
    const uint32_t instances = static_cast<uint32_t>(__builtin_popcount(mask));
    *count = *which == InfoBlock::kJpeg ? instances * block.rings_per_instance : instances;
    return 0;
  }
  switch (*which) {
    case InfoBlock::kGfx:
    case InfoBlock::kVce: *count = 1; break;
    case InfoBlock::kJpeg: *count = block.instances * block.rings_per_instance; break;
    case InfoBlock::kSdma:
    case InfoBlock::kVcn:
    case InfoBlock::kUvd:
    case InfoBlock::kVpe: *count = block.instances; break;
  }
  return 0;
}

int firmware_info(ConstByteView args, IAmdInfoDevice& device, AmdInfoFirmware* fw) {
  if (get(args, d::drm_amdgpu_info::query_fw_ip_instance) != 0) [[unlikely]] return kEinval;
  const uint32_t type = static_cast<uint32_t>(get(args, d::drm_amdgpu_info::query_fw_fw_type));
  const uint32_t index = static_cast<uint32_t>(get(args, d::drm_amdgpu_info::query_fw_index));
  // The images whose feature version the kernel does not report.
  auto version_only = [&](InfoFirmware which) {
    *fw = device.firmware(which, 0);
    fw->feature = 0;
    return 0;
  };
  auto both = [&](InfoFirmware which, uint32_t at = 0) {
    *fw = device.firmware(which, at);
    return 0;
  };
  auto mes = [&](InfoFirmware which) {
    const MesVersion v = decode_mes_version(device.firmware(which, 0).version);
    fw->version = v.scheduler;
    fw->feature = v.feature_level;
    return 0;
  };
  switch (type) {
    case d::kAmdgpuInfoFwVce: return both(InfoFirmware::kVce);
    case d::kAmdgpuInfoFwUvd: return version_only(InfoFirmware::kUvd);
    case d::kAmdgpuInfoFwVcn: return version_only(InfoFirmware::kVcn);
    case d::kAmdgpuInfoFwGmc: return version_only(InfoFirmware::kGmc);
    case d::kAmdgpuInfoFwGfxMe: return both(InfoFirmware::kMe);
    case d::kAmdgpuInfoFwGfxPfp: return both(InfoFirmware::kPfp);
    case d::kAmdgpuInfoFwGfxCe: return both(InfoFirmware::kCe);
    case d::kAmdgpuInfoFwGfxRlc: return both(InfoFirmware::kRlc);
    case d::kAmdgpuInfoFwGfxRlcRestoreListCntl: return both(InfoFirmware::kRlcSrlc);
    case d::kAmdgpuInfoFwGfxRlcRestoreListGpmMem: return both(InfoFirmware::kRlcSrlg);
    case d::kAmdgpuInfoFwGfxRlcRestoreListSrmMem: return both(InfoFirmware::kRlcSrls);
    case d::kAmdgpuInfoFwGfxRlcp: return both(InfoFirmware::kRlcp);
    case d::kAmdgpuInfoFwGfxRlcv: return both(InfoFirmware::kRlcv);
    case d::kAmdgpuInfoFwGfxMec:
      if (index > 1) [[unlikely]] return kEinval;
      return both(index == 0 ? InfoFirmware::kMec1 : InfoFirmware::kMec2);
    case d::kAmdgpuInfoFwSmc: return version_only(InfoFirmware::kSmc);
    case d::kAmdgpuInfoFwMp5: return version_only(InfoFirmware::kMp5);
    case d::kAmdgpuInfoFwTa:
      switch (index) {
        case kTaXgmi: return both(InfoFirmware::kTaXgmi);
        case kTaRas: return both(InfoFirmware::kTaRas);
        case kTaHdcp: return both(InfoFirmware::kTaHdcp);
        case kTaDtm: return both(InfoFirmware::kTaDtm);
        case kTaRap: return both(InfoFirmware::kTaRap);
        case kTaSecureDisplay: return both(InfoFirmware::kTaSecureDisplay);
        default: return kEinval;
      }
    case d::kAmdgpuInfoFwSdma:
      if (index >= device.block(InfoBlock::kSdma).instances) [[unlikely]] return kEinval;
      return both(InfoFirmware::kSdma, index);
    case d::kAmdgpuInfoFwSos: return both(InfoFirmware::kSos);
    case d::kAmdgpuInfoFwAsd: return both(InfoFirmware::kAsd);
    case d::kAmdgpuInfoFwDmcu: return version_only(InfoFirmware::kDmcu);
    case d::kAmdgpuInfoFwDmcub: return version_only(InfoFirmware::kDmcub);
    case d::kAmdgpuInfoFwToc: return both(InfoFirmware::kToc);
    case d::kAmdgpuInfoFwCap: return both(InfoFirmware::kCap);
    case d::kAmdgpuInfoFwMesKiq: return mes(InfoFirmware::kMesKiq);
    case d::kAmdgpuInfoFwMes: return mes(InfoFirmware::kMes);
    case d::kAmdgpuInfoFwImu: return version_only(InfoFirmware::kImu);
    case d::kAmdgpuInfoFwVpe: return both(InfoFirmware::kVpe);
    default: return kEinval;
  }
}

void heap(ByteView out, const uapi::UapiField& total, const uapi::UapiField& usable, const uapi::UapiField& usage,
          const uapi::UapiField& max_allocation, uint64_t total_bytes, uint64_t usable_bytes, uint64_t usage_bytes) {
  put(out, total, total_bytes);
  put(out, usable, usable_bytes);
  put(out, usage, usage_bytes);
  put(out, max_allocation, usable_bytes / 4 * 3 + usable_bytes % 4 * 3 / 4);   // usable * 3 / 4 without overflow
}

int sensor(ConstByteView args, IAmdInfoDevice& device, uint32_t* value) {
  if (!device.dpm_enabled()) [[unlikely]] return kEnoent;
  const uint32_t type = static_cast<uint32_t>(get(args, d::drm_amdgpu_info::sensor_info_type));
  auto read = [&](InfoSensor which, uint32_t divisor) {
    uint32_t v = 0;
    if (device.read_sensor(which, &v) != 0) [[unlikely]] return kEinval;
    *value = v / divisor;
    return 0;
  };
  switch (type) {
    case d::kAmdgpuInfoSensorGfxSclk: return read(InfoSensor::kGfxSclk, 100);
    case d::kAmdgpuInfoSensorGfxMclk: return read(InfoSensor::kGfxMclk, 100);
    case d::kAmdgpuInfoSensorGpuTemp: return read(InfoSensor::kGpuTemp, 1);
    case d::kAmdgpuInfoSensorGpuLoad: return read(InfoSensor::kGpuLoad, 1);
    case d::kAmdgpuInfoSensorGpuAvgPower: {
      uint32_t v = 0;
      // Average power, or the input power for parts that only have that.
      if (device.read_sensor(InfoSensor::kGpuAvgPower, &v) != 0 && device.read_sensor(InfoSensor::kGpuInputPower, &v) != 0)
          [[unlikely]] {
        return kEinval;
      }
      *value = v / kMilliwattPerWatt;
      return 0;
    }
    case d::kAmdgpuInfoSensorGpuInputPower: return read(InfoSensor::kGpuInputPower, kMilliwattPerWatt);
    case d::kAmdgpuInfoSensorVddnb: return read(InfoSensor::kVddnb, 1);
    case d::kAmdgpuInfoSensorVddgfx: return read(InfoSensor::kVddgfx, 1);
    case d::kAmdgpuInfoSensorStablePstateGfxSclk: return read(InfoSensor::kStablePstateSclk, 100);
    case d::kAmdgpuInfoSensorStablePstateGfxMclk: return read(InfoSensor::kStablePstateMclk, 100);
    case d::kAmdgpuInfoSensorPeakPstateGfxSclk: return read(InfoSensor::kPeakPstateSclk, 100);
    case d::kAmdgpuInfoSensorPeakPstateGfxMclk: return read(InfoSensor::kPeakPstateMclk, 100);
    default: return kEinval;
  }
}

// Copies `text` into a byte-array field, cut at the field's size (the rest stays zero).
void put_text(ByteView out, const uapi::UapiField& field, ConstByteView text) {
  const uint64_t n = min64(text.size(), field.size);
  ByteView dest = out.subview(field.offset, field.size);
  (void)dest.first(n).copy_from(text.first(n));   // (same sizes: cannot fail)
}

int vbios(ConstByteView args, IAmdInfoDevice& device, IAmdInfoFile& file, uint64_t out, uint32_t size) {
  const ConstByteView image = device.vbios();
  const uint32_t bios_size = static_cast<uint32_t>(image.size());
  switch (get(args, d::drm_amdgpu_info::vbios_info_type)) {
    case d::kAmdgpuInfoVbiosSize: return answer_u32(file, out, size, bios_size);
    case d::kAmdgpuInfoVbiosImage: {
      const uint32_t offset = static_cast<uint32_t>(get(args, d::drm_amdgpu_info::vbios_info_offset));
      if (offset >= bios_size) [[unlikely]] return kEinval;
      return answer(file, out, size, image.subview(offset, bios_size - offset));
    }
    case d::kAmdgpuInfoVbiosInfo: {
      namespace f = d::drm_amdgpu_info_vbios;
      uint8_t bytes[f::kSize] = {};
      ByteView info(bytes, f::kSize);
      if (const Optional<AmdInfoVbiosAtom> atom = device.vbios_atom()) {
        put_text(info, f::name, atom->name);
        put_text(info, f::vbios_pn, atom->part_number);
        put(info, f::version, atom->version);
        put_text(info, f::vbios_ver_str, atom->version_string);
        put_text(info, f::date, atom->date);
      }
      return answer(file, out, size, info);
    }
    default: return kEinval;
  }
}

int video_caps(ConstByteView args, IAmdInfoDevice& device, ByteView out) {
  const uint64_t type = get(args, d::drm_amdgpu_info::video_cap_type);
  if (type != d::kAmdgpuInfoVideoCapsDecode && type != d::kAmdgpuInfoVideoCapsEncode) [[unlikely]] return kEinval;
  const Optional<ArrayView<const AmdInfoVideoCodec>> codecs = device.video_codecs(type == d::kAmdgpuInfoVideoCapsEncode);
  if (!codecs) [[unlikely]] return kEinval;
  namespace c = d::drm_amdgpu_info_video_codec_info;
  for (const AmdInfoVideoCodec& codec : *codecs) {
    if (codec.type >= d::kAmdgpuInfoVideoCapsCodecIdxCount) continue;   // a codec this interface has no slot for
    ByteView slot = out.subview(uint64_t{codec.type} * c::kSize, c::kSize);
    put(slot, c::valid, 1);
    put(slot, c::max_width, codec.max_width);
    put(slot, c::max_height, codec.max_height);
    put(slot, c::max_pixels_per_frame, codec.max_pixels_per_frame);
    put(slot, c::max_level, codec.max_level);
  }
  return 0;
}

int uq_fw_areas(ConstByteView args, IAmdInfoDevice& device, IAmdInfoFile& file, uint64_t out, uint32_t size) {
  namespace f = d::drm_amdgpu_info_uq_metadata;
  uint8_t bytes[f::kSize] = {};
  ByteView meta(bytes, f::kSize);
  switch (get(args, d::drm_amdgpu_info::query_hw_ip_type)) {
    case d::kAmdgpuHwIpGfx: {
      const Optional<AmdInfoGfxShadow> shadow = device.gfx_shadow(false);
      if (!shadow) [[unlikely]] return kEopnotsupp;
      put(meta, f::gfx_shadow_size, shadow->shadow_size);
      put(meta, f::gfx_shadow_alignment, shadow->shadow_alignment);
      put(meta, f::gfx_csa_size, shadow->csa_size);
      put(meta, f::gfx_csa_alignment, shadow->csa_alignment);
      break;
    }
    case d::kAmdgpuHwIpCompute: {
      const Optional<AmdInfoGfxShadow> shadow = device.gfx_shadow(false);
      if (!shadow) [[unlikely]] return kEopnotsupp;
      put(meta, f::compute_eop_size, shadow->eop_size);
      put(meta, f::compute_eop_alignment, shadow->eop_alignment);
      break;
    }
    case d::kAmdgpuHwIpDma: {
      const Optional<AmdInfoSdmaCsa> csa = device.sdma_csa();
      if (!csa) [[unlikely]] return kEopnotsupp;
      put(meta, f::sdma_csa_size, csa->size);
      put(meta, f::sdma_csa_alignment, csa->alignment);
      break;
    }
    default: return kEinval;
  }
  // The reference returns 0 here even when the copy failed: user mode sees the old contents of its buffer.
  (void)answer(file, out, size, meta);
  return 0;
}

}  // namespace

uint32_t info_pcie_gen(uint32_t pcie_gen_mask) {
  const uint32_t both = pcie_gen_mask & (pcie_gen_mask >> kCailSupportShift);
  return both == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(both));
}

uint32_t info_pcie_lanes(uint32_t pcie_mlw_mask) {
  const uint32_t both = pcie_mlw_mask & (pcie_mlw_mask >> kCailSupportShift);
  if (both & kWidthX32) return 32;
  if (both & kWidthX16) return 16;
  if (both & kWidthX12) return 12;
  if (both & kWidthX8) return 8;
  if (both & kWidthX4) return 4;
  if (both & kWidthX2) return 2;
  return 1;   // x1 (or nothing reported)
}

void build_device_info(const AmdInfoDeviceState& s, Optional<AmdInfoGfxShadow> shadow, ByteView out) {
  namespace f = d::drm_amdgpu_info_device;
  out.first(f::kSize).fill(0);
  put(out, f::device_id, s.device_id);
  put(out, f::chip_rev, s.chip_rev);
  put(out, f::external_rev, s.external_rev);
  put(out, f::pci_rev, s.pci_rev);
  put(out, f::family, s.family);
  put(out, f::num_shader_engines, s.max_shader_engines);
  put(out, f::num_shader_arrays_per_engine, s.max_sh_per_se);
  // Clocks in kHz from the 10 kHz units of the power manager.
  put(out, f::gpu_counter_freq, uint64_t{s.xclk_10khz} * 10);
  put(out, f::max_engine_clock, uint64_t{s.dpm_enabled ? s.dpm_sclk_max : s.default_sclk} * 10);
  put(out, f::max_memory_clock, uint64_t{s.dpm_enabled ? s.dpm_mclk_max : s.default_mclk} * 10);
  put(out, f::min_engine_clock, uint64_t{s.dpm_enabled ? s.dpm_sclk_min : s.default_sclk} * 10);
  put(out, f::min_memory_clock, uint64_t{s.dpm_enabled ? s.dpm_mclk_min : s.default_mclk} * 10);
  put(out, f::enabled_rb_pipes_mask, s.backend_enable_mask);
  put(out, f::num_rb_pipes, uint64_t{s.max_backends_per_se} * s.max_shader_engines);
  put(out, f::num_hw_gfx_contexts, s.max_hw_contexts);
  DeviceInfoFlags flags;
  flags.fusion = s.apu;
  flags.preemption = s.mcbp;
  flags.tmz = s.tmz;
  flags.conformant_trunc_coord = s.trunc_coord;
  flags.gang_submit = !s.sriov_vf;   // not under SR-IOV
  flags.mode = s.passthrough ? VirtualizationMode::kPassthrough : s.sriov_vf ? VirtualizationMode::kVf : VirtualizationMode::kPf;
  put(out, f::ids_flags, device_info_ids_flags(flags));
  // The VA layout: the VM's size less the reserved top, 40 bits for old VCE firmware, split by the hole (9.1, 9.10).
  const uint64_t max_bytes = s.max_pfn > ~uint64_t{0} / kGpuPage ? ~uint64_t{0} : s.max_pfn * kGpuPage;
  uint64_t vm_size = saturating_sub(max_bytes, gem::kVaReservedTop);
  if (s.vce_fw_version != 0 && s.vce_fw_version < kVceFw5345) vm_size = min64(vm_size, uint64_t{1} << 40);
  const uint8_t va_bits = s.va_bits >= 2 && s.va_bits <= 64 ? s.va_bits : 48;
  const uint64_t hole_start = va_hole_start(va_bits), hole_end = va_hole_end(va_bits);
  put(out, f::virtual_address_offset, gem::kVaReservedBottom);
  put(out, f::virtual_address_max, min64(vm_size, hole_start));
  if (vm_size > hole_start) {
    put(out, f::high_va_offset, hole_end);
    put(out, f::high_va_max, hole_end | vm_size);
  }
  const uint32_t page = s.cpu_page_size > kGpuPage ? s.cpu_page_size : static_cast<uint32_t>(kGpuPage);
  put(out, f::virtual_address_alignment, page);
  put(out, f::pte_fragment_size, s.fragment_size < 20 ? (uint64_t{1} << s.fragment_size) * kGpuPage : 0);
  put(out, f::gart_page_size, page);
  put(out, f::cu_active_number, s.cu_active_number);
  put(out, f::cu_ao_mask, s.cu_ao_mask);
  put(out, f::ce_ram_size, s.ce_ram_size);
  for (uint32_t i = 0; i < 16; ++i) {
    put(out, f::cu_ao_bitmap, s.cu_ao_bitmap[i], i);
    put(out, f::cu_bitmap, s.cu_bitmap[i], i);
  }
  put(out, f::vram_type, s.vram_type);
  put(out, f::vram_bit_width, s.vram_bit_width);
  put(out, f::vce_harvest_config, s.vce_harvest_config);
  put(out, f::gc_double_offchip_lds_buf, s.double_offchip_lds_buf);
  put(out, f::wave_front_size, s.wave_front_size);
  put(out, f::num_shader_visible_vgprs, s.max_gprs);
  put(out, f::num_cu_per_sh, s.max_cu_per_sh);
  put(out, f::num_tcc_blocks, s.max_texture_channel_caches);
  put(out, f::gs_vgt_table_depth, s.gs_vgt_table_depth);
  put(out, f::gs_prim_buffer_depth, s.gs_prim_buffer_depth);
  put(out, f::max_gs_waves_per_vgt, s.max_gs_threads);
  if (s.family >= d::kAmdgpuFamilyNv) put(out, f::pa_sc_tile_steering_override, s.pa_sc_tile_steering_override);
  put(out, f::tcc_disabled_mask, s.tcc_disabled_mask);
  put(out, f::pcie_gen, info_pcie_gen(s.pcie_gen_mask));
  put(out, f::pcie_num_lanes, info_pcie_lanes(s.pcie_mlw_mask));
  put(out, f::tcp_cache_size, s.tcp_cache_size);
  put(out, f::num_sqc_per_wgp, s.num_sqc_per_wgp);
  put(out, f::sqc_data_cache_size, s.sqc_data_cache_size);
  put(out, f::sqc_inst_cache_size, s.sqc_inst_cache_size);
  put(out, f::gl1c_cache_size, uint64_t{s.gl1c_size_per_instance} * s.gl1c_per_sa);
  put(out, f::gl2c_cache_size, s.gl2c_per_gpu);
  put(out, f::mall_size, s.mall_size);
  if (shadow) {
    put(out, f::shadow_size, shadow->shadow_size);
    put(out, f::shadow_alignment, shadow->shadow_alignment);
    put(out, f::csa_size, shadow->csa_size);
    put(out, f::csa_alignment, shadow->csa_alignment);
  }
  put(out, f::userq_ip_mask, s.userq_ip_mask);
}

int amd_info_ioctl(ConstByteView args, IAmdInfoDevice& device, IAmdInfoFile& file) {
  namespace i = d::drm_amdgpu_info;
  if (args.size() < i::kSize) [[unlikely]] return kEinval;
  const uint64_t out = get(args, i::return_pointer);
  const uint32_t size = static_cast<uint32_t>(get(args, i::return_size));
  if (size == 0 || out == 0) [[unlikely]] return kEinval;

  switch (get(args, i::query)) {
    case d::kAmdgpuInfoAccelWorking: return answer_u32(file, out, size, device.accel_working() ? 1 : 0);
    case d::kAmdgpuInfoCrtcFromId: {
      const Optional<uint32_t> index = device.crtc_index(static_cast<uint32_t>(get(args, i::mode_crtc_id)));
      if (!index) [[unlikely]] return kEinval;
      return answer_u32(file, out, size, *index);
    }
    case d::kAmdgpuInfoHwIpInfo: {
      uint8_t bytes[d::drm_amdgpu_info_hw_ip::kSize] = {};
      const int r = hw_ip_info(args, device, ByteView(bytes, sizeof(bytes)));
      if (r != 0) [[unlikely]] return r;
      return answer(file, out, size, ConstByteView(bytes, sizeof(bytes)));
    }
    case d::kAmdgpuInfoHwIpCount: {
      uint32_t count = 0;
      const int r = hw_ip_count(args, device, file, &count);
      if (r != 0) [[unlikely]] return r;
      return answer_u32(file, out, size, count);
    }
    case d::kAmdgpuInfoTimestamp: {
      const int r = device.runtime_resume();
      if (r != 0) [[unlikely]] return r;
      const uint64_t counter = device.gpu_clock_counter();
      device.runtime_put();
      return answer_u64(file, out, size, counter);
    }
    case d::kAmdgpuInfoFwVersion: {
      AmdInfoFirmware fw;
      const int r = firmware_info(args, device, &fw);
      if (r != 0) [[unlikely]] return r;
      namespace f = d::drm_amdgpu_info_firmware;
      uint8_t bytes[f::kSize] = {};
      put(ByteView(bytes, f::kSize), f::ver, fw.version);
      put(ByteView(bytes, f::kSize), f::feature, fw.feature);
      return answer(file, out, size, ConstByteView(bytes, f::kSize));
    }
    case d::kAmdgpuInfoNumBytesMoved: return answer_u64(file, out, size, device.counters().bytes_moved);
    case d::kAmdgpuInfoNumEvictions: return answer_u64(file, out, size, device.counters().evictions);
    case d::kAmdgpuInfoNumVramCpuPageFaults: return answer_u64(file, out, size, device.counters().vram_cpu_page_faults);
    case d::kAmdgpuInfoVramUsage: {
      const AmdInfoMemory m = device.memory();
      return answer_u64(file, out, size, m.vram_manager_used ? m.vram_usage : 0);
    }
    case d::kAmdgpuInfoVisVramUsage: return answer_u64(file, out, size, device.memory().visible_vram_usage);
    case d::kAmdgpuInfoGttUsage: return answer_u64(file, out, size, device.memory().gtt_usage);
    case d::kAmdgpuInfoGdsConfig: {
      namespace f = d::drm_amdgpu_info_gds;
      const AmdInfoGds gds = device.gds();
      uint8_t bytes[f::kSize] = {};
      ByteView v(bytes, f::kSize);
      put(v, f::compute_partition_size, gds.gds_size);
      put(v, f::gds_total_size, gds.gds_size);
      put(v, f::gws_per_compute_partition, gds.gws_size);
      put(v, f::oa_per_compute_partition, gds.oa_size);
      return answer(file, out, size, v);
    }
    case d::kAmdgpuInfoVramGtt: {
      namespace f = d::drm_amdgpu_info_vram_gtt;
      const AmdInfoMemory m = device.memory();
      const uint64_t vram = saturating_sub(saturating_sub(m.real_vram, m.vram_pinned), kInfoVmReservedVram);
      uint8_t bytes[f::kSize] = {};
      ByteView v(bytes, f::kSize);
      put(v, f::vram_size, vram);
      put(v, f::vram_cpu_accessible_size, min64(saturating_sub(m.visible_vram, m.visible_pinned), vram));
      put(v, f::gtt_size, saturating_sub(m.gtt_size, m.gart_pinned));
      return answer(file, out, size, v);
    }
    case d::kAmdgpuInfoMemory: {
      namespace f = d::drm_amdgpu_memory_info;
      const AmdInfoMemory m = device.memory();
      const uint64_t vram = saturating_sub(saturating_sub(m.real_vram, m.vram_pinned), kInfoVmReservedVram);
      uint8_t bytes[f::kSize] = {};
      ByteView v(bytes, f::kSize);
      heap(v, f::vram_total_heap_size, f::vram_usable_heap_size, f::vram_heap_usage, f::vram_max_allocation, m.real_vram, vram,
           m.vram_manager_used ? m.vram_usage : 0);
      heap(v, f::cpu_accessible_vram_total_heap_size, f::cpu_accessible_vram_usable_heap_size, f::cpu_accessible_vram_heap_usage,
           f::cpu_accessible_vram_max_allocation, m.visible_vram, min64(saturating_sub(m.visible_vram, m.visible_pinned), vram),
           m.visible_vram_usage);
      heap(v, f::gtt_total_heap_size, f::gtt_usable_heap_size, f::gtt_heap_usage, f::gtt_max_allocation, m.gtt_size,
           saturating_sub(m.gtt_size, m.gart_pinned), m.gtt_usage);
      return answer(file, out, size, v);
    }
    case d::kAmdgpuInfoReadMmrReg: {
      ReadMmrRequest request;
      int r = read_mmr_decode(args, request);
      if (r != 0) [[unlikely]] return r;
      r = device.runtime_resume();
      if (r != 0) [[unlikely]] return r;
      uint8_t words[kReadMmrMaxCount * 4];
      uint32_t copy = 0;
      device.mmr_begin();
      r = read_mmr_run(request, device.mmr(), size, ByteView(words, sizeof(words)), &copy);
      device.mmr_end();
      device.runtime_put();
      if (r != 0) [[unlikely]] return r;
      if (!file.copy_to_user(out, ConstByteView(words, copy))) [[unlikely]] return kEfault;
      return 0;
    }
    case d::kAmdgpuInfoDevInfo: {
      namespace f = d::drm_amdgpu_info_device;
      // The clock limits are read while the power manager is up.
      const int r = device.runtime_resume();
      if (r != 0) [[unlikely]] return r;
      AmdInfoDeviceState state;
      device.device_state(state);
      const Optional<AmdInfoGfxShadow> shadow = device.gfx_shadow(true);
      device.runtime_put();
      uint8_t bytes[f::kSize];
      build_device_info(state, shadow, ByteView(bytes, f::kSize));
      return answer(file, out, size, ConstByteView(bytes, f::kSize));
    }
    case d::kAmdgpuInfoVceClockTable: {
      namespace f = d::drm_amdgpu_info_vce_clock_table;
      namespace e = d::drm_amdgpu_info_vce_clock_table_entry;
      uint8_t bytes[f::kSize] = {};
      ByteView v(bytes, f::kSize);
      uint32_t valid = 0;
      for (uint32_t k = 0; k < d::kAmdgpuVceClockTableEntries; ++k) {
        const Optional<AmdInfoVceClock> state = device.vce_clock_state(k);
        if (!state) continue;
        ByteView entry = v.subview(f::entries.offset + uint64_t{k} * e::kSize, e::kSize);
        put(entry, e::sclk, state->sclk);
        put(entry, e::mclk, state->mclk);
        put(entry, e::eclk, state->eclk);
        ++valid;
      }
      put(v, f::num_valid_entries, valid);
      return answer(file, out, size, v);
    }
    case d::kAmdgpuInfoVbios: return vbios(args, device, file, out, size);
    case d::kAmdgpuInfoNumHandles: {
      if (get(args, i::query_hw_ip_type) != d::kAmdgpuHwIpUvd) [[unlikely]] return kEinval;
      // From Polaris 10 the UVD sessions are unlimited.
      if (!device.before_polaris10()) return kEnodata;
      namespace f = d::drm_amdgpu_info_num_handles;
      uint8_t bytes[f::kSize] = {};
      put(ByteView(bytes, f::kSize), f::uvd_max_handles, device.uvd_max_handles());
      put(ByteView(bytes, f::kSize), f::uvd_used_handles, device.uvd_used_handles());
      return answer(file, out, size, ConstByteView(bytes, f::kSize));
    }
    case d::kAmdgpuInfoSensor: {
      int r = device.runtime_resume();
      if (r != 0) [[unlikely]] return r;
      uint32_t value = 0;
      r = sensor(args, device, &value);
      device.runtime_put();
      if (r != 0) [[unlikely]] return r;
      return answer_u32(file, out, size, value);
    }
    case d::kAmdgpuInfoVramLostCounter: return answer_u32(file, out, size, device.counters().vram_lost);
    case d::kAmdgpuInfoRasEnabledFeatures: {
      const Optional<uint64_t> mask = device.ras_features();
      if (!mask) [[unlikely]] return kEinval;
      return answer_u64(file, out, size, *mask);
    }
    case d::kAmdgpuInfoVideoCaps: {
      uint8_t bytes[d::drm_amdgpu_info_video_caps::kSize] = {};
      const int r = video_caps(args, device, ByteView(bytes, sizeof(bytes)));
      if (r != 0) [[unlikely]] return r;
      return answer(file, out, size, ConstByteView(bytes, sizeof(bytes)));
    }
    case d::kAmdgpuInfoMaxIbs: {
      uint8_t bytes[d::kAmdgpuHwIpNum * 4];
      for (uint32_t ip = 0; ip < d::kAmdgpuHwIpNum; ++ip) {
        const uint32_t n = cs_max_ibs(ip);
        for (uint32_t b = 0; b < 4; ++b) bytes[ip * 4 + b] = static_cast<uint8_t>(n >> (8 * b));
      }
      return answer(file, out, size, ConstByteView(bytes, sizeof(bytes)));
    }
    case d::kAmdgpuInfoGpuvmFault: {
      namespace f = d::drm_amdgpu_info_gpuvm_fault;
      const AmdInfoGpuvmFault fault = file.gpuvm_fault();
      uint8_t bytes[f::kSize] = {};
      ByteView v(bytes, f::kSize);
      put(v, f::addr, fault.address);
      put(v, f::status, fault.status);
      put(v, f::vmhub, fault.vmhub);
      return answer(file, out, size, v);
    }
    case d::kAmdgpuInfoUqFwAreas: return uq_fw_areas(args, device, file, out, size);
    default: return kEinval;
  }
}

}  // namespace hardware::amd_core

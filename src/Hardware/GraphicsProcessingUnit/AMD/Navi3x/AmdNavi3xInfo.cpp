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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfo.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi3x {
namespace {

// Little-endian words at byte offsets of a view, bounds-checked.
[[nodiscard]] bool le16_at(ConstByteView bytes, uint64_t offset, uint16_t* out) {
  ConstByteView part;
  if (!bytes.try_subview(offset, 2, &part)) [[unlikely]] return false;
  ByteReader r(part);
  *out = r.le16();
  return r.ok();
}
[[nodiscard]] bool le32_at(ConstByteView bytes, uint64_t offset, uint32_t* out) {
  ConstByteView part;
  if (!bytes.try_subview(offset, 4, &part)) [[unlikely]] return false;
  ByteReader r(part);
  *out = r.le32();
  return r.ok();
}

// gc_info v1.2 to v1.5 (AmdgpuCore.IpBlocks.md): the cache fields lie at the same offsets in each, and the structures are 132, 164, 164
// and 184 bytes long.
constexpr uint32_t kGcTableIndex = 1;
constexpr uint32_t kGcInfoV1Bytes[] = {88, 100, 132, 164, 164, 184};
constexpr uint32_t kFirstCacheMinor = 2;
constexpr uint32_t kOffTcpL1 = 0x68, kOffSqcPerWgp = 0x6C, kOffSqcInst = 0x70, kOffSqcData = 0x74, kOffGl1cPerSa = 0x78,
                   kOffGl1cSize = 0x7C, kOffGl2cPerGpu = 0x80;

uint32_t popcount64(uint64_t v) { return static_cast<uint32_t>(__builtin_popcountll(v)); }

}  // namespace

Optional<QueueMode> queue_mode_from_setting(int setting) {
  switch (setting) {
    case -1:
    case 0: return QueueMode::kKernelOnly;
    case 1: return QueueMode::kKernelAndUser;
    case 2: return QueueMode::kUserOnly;
    default: break;
  }
  return {};
}

uint32_t userq_ip_mask(QueueMode mode, bool mes_running) {
  const uint32_t all = (1u << kHwIpGfx) | (1u << kHwIpCompute) | (1u << kHwIpDma);
  return user_queues_enabled(mode) && mes_running ? all : 0u;
}

amd_core::AmdInfoGfxShadow gfx_shadow_info() {
  amd_core::AmdInfoGfxShadow s;
  s.shadow_size = kGfxShadowBytes;
  s.shadow_alignment = kGfxShadowAlign;
  s.csa_size = kGfxCsaBytes;
  s.csa_alignment = kGfxCsaAlign;
  s.eop_size = kComputeEopBytes;
  s.eop_alignment = kComputeEopAlign;
  return s;
}

amd_core::AmdInfoSdmaCsa sdma_csa_info() {
  amd_core::AmdInfoSdmaCsa c;
  c.size = kSdmaCsaBytes;
  c.alignment = kSdmaCsaAlign;
  return c;
}

const char* cache_info_status_name(CacheInfoStatus status) {
  switch (status) {
    case CacheInfoStatus::kOk: return "ok";
    case CacheInfoStatus::kAbsent: return "no cache fields";
    case CacheInfoStatus::kTruncated: return "truncated";
    case CacheInfoStatus::kBadLayout: return "bad layout";
  }
  return "unknown";
}

CacheInfoStatus read_gc_cache_info(ConstByteView binary, GcCacheInfo* out) {
  *out = GcCacheInfo{};
  uint32_t signature = 0;
  uint16_t major = 0, binary_size = 0;
  if (!le32_at(binary, 0, &signature) || !le16_at(binary, 4, &major) || !le16_at(binary, 10, &binary_size)) [[unlikely]] {
    return CacheInfoStatus::kTruncated;
  }
  if (signature != amd_core::kDiscoveryBinarySignature) [[unlikely]] return CacheInfoStatus::kBadLayout;
  if (binary_size > binary.size()) [[unlikely]] return CacheInfoStatus::kTruncated;
  const ConstByteView bytes = binary.first(binary_size);   // nothing past binary_size belongs to the binary
  // The table list: 7 fixed entries at 0x0C (version 1), or `count` entries at 0x10 (version 2); 8 bytes each, offset in the first word.
  uint64_t list = 0x0C;
  uint32_t tables = amd_core::kDiscoveryTableCount;
  if (major == 2) {
    uint16_t count = 0;
    if (!le16_at(bytes, 0x0C, &count)) [[unlikely]] return CacheInfoStatus::kTruncated;
    tables = count;
    list = 0x10;
  }
  if (tables <= kGcTableIndex) return CacheInfoStatus::kAbsent;
  uint16_t table = 0;
  if (!le16_at(bytes, list + 8 * kGcTableIndex, &table)) [[unlikely]] return CacheInfoStatus::kTruncated;
  if (table == 0) return CacheInfoStatus::kAbsent;
  uint32_t id = 0, size = 0;
  uint16_t gc_major = 0, gc_minor = 0;
  if (!le32_at(bytes, table, &id) || !le16_at(bytes, uint64_t{table} + 4, &gc_major) || !le16_at(bytes, uint64_t{table} + 6, &gc_minor) ||
      !le32_at(bytes, uint64_t{table} + 8, &size)) [[unlikely]] {
    return CacheInfoStatus::kTruncated;
  }
  if (size == 0) return CacheInfoStatus::kAbsent;   // an empty GC entry: no table (as the discovery parser reads it)
  if (id != amd_core::kGcTableId) [[unlikely]] return CacheInfoStatus::kBadLayout;
  out->version_major = gc_major;
  out->version_minor = gc_minor;
  constexpr uint32_t kV1Versions = sizeof(kGcInfoV1Bytes) / sizeof(kGcInfoV1Bytes[0]);
  if (gc_major != 1 || gc_minor < kFirstCacheMinor || gc_minor >= kV1Versions) return CacheInfoStatus::kAbsent;
  if (size < kGcInfoV1Bytes[gc_minor]) [[unlikely]] return CacheInfoStatus::kBadLayout;
  ConstByteView gc;
  if (!bytes.try_subview(table, size, &gc)) [[unlikely]] return CacheInfoStatus::kTruncated;
  GcCacheInfo r;
  r.version_major = gc_major;
  r.version_minor = gc_minor;
  // Inside: the table holds at least kGcInfoV1Bytes[minor] >= 132 bytes, past every offset read.
  const bool ok = le32_at(gc, kOffTcpL1, &r.tcp_l1_size) && le32_at(gc, kOffSqcPerWgp, &r.num_sqc_per_wgp) &&
                  le32_at(gc, kOffSqcInst, &r.sqc_inst_cache_size) && le32_at(gc, kOffSqcData, &r.sqc_data_cache_size) &&
                  le32_at(gc, kOffGl1cPerSa, &r.gl1c_per_sa) && le32_at(gc, kOffGl1cSize, &r.gl1c_size_per_instance) &&
                  le32_at(gc, kOffGl2cPerGpu, &r.gl2c_per_gpu);
  if (!ok) [[unlikely]] return CacheInfoStatus::kTruncated;
  *out = r;
  return CacheInfoStatus::kOk;
}

uint64_t mall_size(const amd_core::MallInfo& mall, uint32_t umc_count, const ChipInfo& chip) {
  if (mall.state != amd_core::OptionalTableState::kValid || !chip.mall) return 0;
  const uint64_t per = mall.size_per_channel_kib;
  uint64_t total = 0;
  if (mall.version_major == 1) {
    if (umc_count > 32) [[unlikely]] return 0;
    for (uint32_t u = 0; u < umc_count; ++u) {
      const uint32_t bit = 1u << u;
      const bool doubled = (mall.channels_present & bit) != 0;
      const bool half = (mall.half_use & bit) != 0;
      total += doubled ? per * 2 : half ? per / 2 : per;
    }
  } else if (mall.version_major == 2) {
    total = per * umc_count;
  } else [[unlikely]] {
    return 0;
  }
  return chip.chip == Chip::kStrixHalo ? total * 2 : total;
}

bool fill_device_state(const DeviceInfoInputs& in, amd_core::AmdInfoDeviceState* out) {
  if (in.chip == nullptr || in.units == nullptr) [[unlikely]] return false;
  const ChipInfo& chip = *in.chip;
  uint8_t external = 0;
  if (!external_revision(chip, in.silicon_rev, &external)) [[unlikely]] return false;
  if ((in.units->rb_mask >> 32) != 0) [[unlikely]] return false;   // DEV_INFO's high RB word is not written by AmdCore (R6)
  if (popcount64(in.units->rb_mask) != in.units->rb_count) [[unlikely]] return false;   // units not from read_active_units
  amd_core::AmdInfoDeviceState s = *out;
  s.device_id = in.device_id;
  s.chip_rev = in.silicon_rev;
  s.external_rev = external;
  s.pci_rev = in.pci_rev;
  s.family = chip.family;
  s.apu = chip.apu;
  s.max_shader_engines = in.limits.max_shader_engines;
  s.max_sh_per_se = in.limits.max_sh_per_se;
  s.max_backends_per_se = in.limits.max_backends_per_se;
  s.max_cu_per_sh = in.limits.max_cu_per_sh;
  s.backend_enable_mask = static_cast<uint32_t>(in.units->rb_mask);
  s.max_hw_contexts = fixed_config(chip.apu).hw_contexts;
  s.cu_active_number = in.units->cu_count;
  for (uint32_t i = 0; i < 4; ++i) {
    for (uint32_t j = 0; j < 4; ++j) s.cu_bitmap[i * 4 + j] = in.units->cu_bitmap[i][j];
  }
  s.wave_front_size = in.wave_size;
  s.max_gprs = in.gprs != 0 ? in.gprs : chip.vgprs_per_simd;
  s.max_texture_channel_caches = in.gl2c_count;
  s.tcc_disabled_mask = in.tcc_disabled;
  s.trunc_coord = in.truncate_coord;
  s.pa_sc_tile_steering_override = 0;   // 7.3 step 9.8: 0 on every chip
  s.tcp_cache_size = in.cache.tcp_l1_size;
  s.num_sqc_per_wgp = in.cache.num_sqc_per_wgp;
  s.sqc_data_cache_size = in.cache.sqc_data_cache_size;
  s.sqc_inst_cache_size = in.cache.sqc_inst_cache_size;
  s.gl1c_size_per_instance = in.cache.gl1c_size_per_instance;
  s.gl1c_per_sa = in.cache.gl1c_per_sa;
  s.gl2c_per_gpu = in.cache.gl2c_per_gpu;
  s.mall_size = in.mall;
  s.userq_ip_mask = userq_ip_mask(in.queue_mode, in.mes_running);
  s.mcbp = in.mcbp;
  s.tmz = in.tmz;
  s.sriov_vf = in.sriov_vf;
  s.passthrough = in.passthrough;
  *out = s;
  return true;
}

}  // namespace hardware::amd_navi3x

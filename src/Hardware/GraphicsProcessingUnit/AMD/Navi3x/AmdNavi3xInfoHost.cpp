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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xClock.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace d = amd_core::uapi::drm;
using amd_fw::swsmu::Clock;

uint32_t instances(const amd_core::DiscoveryTable& table, amd_core::Ip ip) {
  return table.instance_count(amd_core::kIpHardwareId[static_cast<uint32_t>(ip)]);
}

amd_core::IpVersion version_of(const amd_core::DiscoveryTable& table, amd_core::Ip ip) {
  const amd_core::IpEntry* e = table.find(ip);
  return e ? e->version : amd_core::IpVersion{};
}

}  // namespace

const char* info_facts_error_name(InfoFactsError error) {
  switch (error) {
    case InfoFactsError::kNone: return "ok";
    case InfoFactsError::kBadConfig: return "bad configuration";
    case InfoFactsError::kDeviceState: return "device state refused";
    case InfoFactsError::kCacheInfo: return "discovery cache table";
  }
  return "unknown";
}

InfoFactsError build_info_facts(const InfoFactsInputs& in, InfoDeviceFacts* out) {
  if (!in.chip || !in.table || !in.gc) [[unlikely]] return InfoFactsError::kBadConfig;
  const amd_core::DiscoveryTable& table = *in.table;
  InfoDeviceFacts f;

  // The GC 11 fields.
  DeviceInfoInputs di;
  di.chip = in.chip;
  di.device_id = in.device_id;
  di.pci_rev = in.pci_revision;
  di.silicon_rev = in.silicon_revision;
  di.limits = GcLimits{table.gc.num_se, table.gc.num_sa_per_se, table.gc.num_rb_per_se, table.gc.max_cu_per_sa};
  di.units = &in.gc->constants.units;
  di.tcc_disabled = in.gc->constants.tcc_disabled;
  di.truncate_coord = in.gc->constants.truncate_coord_mode;
  di.wave_size = table.gc.wave_size;
  di.gprs = table.gc.num_gprs;
  di.gl2c_count = table.gc.num_gl2c;
  // A fixed table (no binary) has no cache sizes: they stay 0.
  if (!in.discovery_binary.empty()) {
    const CacheInfoStatus cache = read_gc_cache_info(in.discovery_binary, &di.cache);
    if (cache != CacheInfoStatus::kOk && cache != CacheInfoStatus::kAbsent) [[unlikely]] return InfoFactsError::kCacheInfo;
  }
  di.mall = mall_size(table.mall, instances(table, amd_core::Ip::kUmc), *in.chip);
  di.queue_mode = QueueMode::kKernelOnly;   // user queues are M2
  di.mes_running = in.mes_running;
  di.sriov_vf = in.sriov_vf;
  di.passthrough = in.passthrough;
  if (!fill_device_state(di, &f.state)) [[unlikely]] return InfoFactsError::kDeviceState;

  // The common fields.
  CommonStateInputs common;
  const bool smu_running = in.smu && in.smu->running();
  common.dpm = smu_running;
  common.gfx = smu_running ? in.smu->dpm_table(Clock::Gfxclk) : nullptr;
  common.uclk = smu_running ? in.smu->dpm_table(Clock::Uclk) : nullptr;
  if (in.vbios && in.vbios->present()) {
    const amd_atom::AmdAtomImage& atom = in.vbios->atom();
    uint32_t refclk_10khz = 0;
    if (amd_atom::core_reference_clock(atom, &refclk_10khz) == amd_atom::AtomError::None) {
      common.xclk_khz = reference_clock_khz(refclk_10khz * 10, in.chip->apu);
    }
    const amd_atom::AtomFirmwareInfo& fw = in.vbios->firmware_info();
    if (fw.boot_values_present) {
      common.boot_sclk_10khz = fw.boot_sclk_10khz;
      common.boot_mclk_10khz = fw.boot_mclk_10khz;
    }
    amd_atom::AtomMemoryInfo memory;
    const amd_atom::AtomError e = in.chip->apu ? amd_atom::memory_from_integrated_info(atom, &memory)
                                               : amd_atom::memory_from_vram_info(atom, in.bios_scratch4, &memory);
    if (e == amd_atom::AtomError::None) {
      common.memory = amd_atom::memory_kind(memory);
      common.memory_width_bits = memory.width_bits;
    }
  }
  fill_common_state(common, &f.state);

  // The blocks.
  f.gc = version_of(table, amd_core::Ip::kGc);
  f.sdma = version_of(table, amd_core::Ip::kSdma0);
  f.sdma_instances = instances(table, amd_core::Ip::kSdma0);
  f.sdma_instances = f.sdma_instances < 2 ? f.sdma_instances : 2;
  f.vcn = version_of(table, amd_core::Ip::kVcn);
  f.vcn_instances = instances(table, amd_core::Ip::kVcn);
  // JPEG is part of each VCN instance on GC 11 (one decode ring each).
  f.jpeg = f.vcn;
  f.jpeg_instances = f.vcn_instances;
  f.jpeg_rings_per_instance = f.vcn_instances ? 1 : 0;
  f.vpe = version_of(table, amd_core::Ip::kVpe);
  f.vpe_instances = instances(table, amd_core::Ip::kVpe);

  FirmwareVersionInputs fw = in.firmware;
  fw.smu_version = smu_running ? in.smu->firmware_version() : 0;
  fw.sdma_instances = f.sdma_instances;
  f.firmware.fill(fw);
  f.gb_addr_config = in.gc->addr_config.raw;
  if (in.vbios && in.vbios->present()) {
    f.vbios = in.vbios->image();
    f.atom = &in.vbios->atom();
  }
  if (smu_running) {
    f.smu_backend = in.smu->traits().backend;
    // The APUs have no power-play copy: no pstates (their sensors are not described yet, status file).
    if (!pstate_clocks(f.smu_backend, in.smu->pptable(), common.gfx, common.uclk, &f.pstates)) f.pstates = PstateClocks{};
  }
  *out = f;
  return InfoFactsError::kNone;
}

Optional<uint64_t> AmdNavi3xInfoHost::timestamp() {
  if (config_.smuio_segment1 == 0) [[unlikely]] return {};
  return read_gpu_timestamp(registers_, config_.smuio_segment1);
}

uint32_t AmdNavi3xInfoHost::ready_rings(uint32_t hw_ip) {
  // A running block has tested every one of its rings (the bring-up fails otherwise).
  AmdNavi3xGcBlock* g = bring_up_.running() ? bring_up_.gc_block() : nullptr;
  AmdNavi3xSdmaBlock* s = bring_up_.running() ? bring_up_.sdma_block() : nullptr;
  const QueueMode mode = config_.queue_mode;
  if (hw_ip == d::kAmdgpuHwIpGfx) return submission_rings(mode, g && g->running() ? g->topology().gfx_rings : 0);
  if (hw_ip == d::kAmdgpuHwIpCompute) return submission_rings(mode, g && g->running() ? g->topology().compute_rings : 0);
  if (hw_ip == d::kAmdgpuHwIpDma) return submission_rings(mode, s && s->running() ? s->instances() : 0);
  return 0;
}

amd_core::AmdInfoMemory AmdNavi3xInfoHost::memory() {
  const AmdNavi3xMemory& m = bring_up_.memory();
  amd_core::AmdInfoMemory out;
  out.real_vram = config_.real_vram;
  out.visible_vram = config_.visible_vram < config_.real_vram ? config_.visible_vram : config_.real_vram;
  // Every buffer the kernel holds is pinned and inside the CPU-visible part.
  out.vram_pinned = m.vram_bytes_held();
  out.visible_pinned = out.vram_pinned;
  out.gtt_size = m.layout().gart_bytes;
  out.gart_pinned = m.gart_pages_used() * kGpuPageBytes;
  out.vram_usage = out.vram_pinned;
  out.visible_vram_usage = out.vram_pinned;
  out.gtt_usage = out.gart_pinned;
  return out;
}

AmdNavi3xGc* AmdNavi3xInfoHost::gc() {
  AmdNavi3xGcBlock* g = bring_up_.gc_block();
  return g ? &g->gc() : nullptr;
}

amd_fw::SmuStatus AmdNavi3xInfoHost::set_gfxoff(bool allow) {
  AmdNavi3xSmu* smu = bring_up_.smu();
  if (!smu || !smu->running()) [[unlikely]] return amd_fw::SmuStatus::NotSupported;
  return smu->set_gfxoff(allow);
}

uint32_t AmdNavi3xInfoHost::metrics_bytes() {
  AmdNavi3xSmu* smu = bring_up_.smu();
  return smu && smu->running() ? smu->metrics_bytes() : 0;
}

amd_fw::SmuStatus AmdNavi3xInfoHost::read_metrics(ByteView out) {
  AmdNavi3xSmu* smu = bring_up_.smu();
  if (!smu) [[unlikely]] return amd_fw::SmuStatus::InvalidArgument;
  return smu->read_metrics(out);
}

}  // namespace hardware::amd_navi3x

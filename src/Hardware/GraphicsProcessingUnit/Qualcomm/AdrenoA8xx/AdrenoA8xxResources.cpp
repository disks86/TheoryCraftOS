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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxResources.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a8xx {

namespace {

constexpr StringView kClocksDefault[] = {"ahb", "gmu", "cxo", "axi", "memnoc", "hub"};
constexpr StringView kClocksA840[] = {"ahb", "gmu", "cxo", "memnoc", "hub"};
constexpr StringView kClocksGlymur[] = {"ahb", "gmu", "cxo", "axi", "memnoc", "hub", "rscc"};
constexpr StringView kDomains[] = {"cx", "gx"};
constexpr StringView kGmuRegionName = "gmu";

// The GMU node's register window: the range called "gmu", else its only range (decision: section 4 gives the window, not its reg-names).
const driver::PlatformRange* gmu_range(const driver::PlatformDevice& gmu) {
  const driver::PlatformRange* named = gmu.range(kGmuRegionName);
  if (named != nullptr) return named;
  return gmu.range_count == 1 ? &gmu.ranges[0] : nullptr;
}

}  // namespace

const char* resource_status_name(ResourceStatus status) {
  switch (status) {
    case ResourceStatus::Ok: return "ok";
    case ResourceStatus::NoGpuRegion: return "no kgsl_3d0_reg_memory region";
    case ResourceStatus::GpuRegionTooSmall: return "GPU region too small";
    case ResourceStatus::NoCxMem: return "no cx_mem region";
    case ResourceStatus::CxMemTooSmall: return "cx_mem region too small";
    case ResourceStatus::NoGpuInterrupt: return "no GPU interrupt";
    case ResourceStatus::NoGmuNode: return "no GMU node";
    case ResourceStatus::NotA8xxGmu: return "GMU node is not an A8xx GMU";
    case ResourceStatus::GmuDisabled: return "GMU node disabled";
    case ResourceStatus::NoGmuRegion: return "no GMU region";
    case ResourceStatus::GmuRegionTooSmall: return "GMU region too small";
    case ResourceStatus::BadGmuOffset: return "GMU region not above the GPU base";
    case ResourceStatus::NoHfiInterrupt: return "no hfi interrupt";
    case ResourceStatus::NoGmuInterrupt: return "no gmu interrupt";
    case ResourceStatus::MissingClock: return "GMU clock missing";
    case ResourceStatus::MissingDomain: return "GMU power domain missing";
    case ResourceStatus::NoGpuIommu: return "no GPU iommus";
    case ResourceStatus::NoGmuIommu: return "no GMU iommus";
  }
  return "?";
}

ArrayView<const StringView> gmu_clock_names(const ChipInfo& chip) {
  if (chip.chip == Chip::A840) return ArrayView<const StringView>(kClocksA840, sizeof(kClocksA840) / sizeof(kClocksA840[0]));
  if (chip.chip == Chip::X2) return ArrayView<const StringView>(kClocksGlymur, sizeof(kClocksGlymur) / sizeof(kClocksGlymur[0]));
  return ArrayView<const StringView>(kClocksDefault, sizeof(kClocksDefault) / sizeof(kClocksDefault[0]));
}

const driver::PlatformDevice* find_gmu_node(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu) {
  ConstByteView value;
  if (!bus.property(gpu, "qcom,gmu", &value)) return nullptr;
  ByteReader reader(value);
  const uint32_t phandle = reader.be32();
  if (!reader.ok() || phandle == 0) [[unlikely]] return nullptr;
  return bus.by_phandle(phandle);
}

ResourceStatus collect_resources(const ChipInfo& chip, const driver::PlatformDevice& gpu, const driver::PlatformDevice* gmu, Resources* out) {
  Resources r;
  const driver::PlatformRange* gpu_region = gpu.range(kGpuRegionName);
  if (gpu_region == nullptr) [[unlikely]] return ResourceStatus::NoGpuRegion;
  if (gpu_region->bytes < kGpuRegionMinBytes) [[unlikely]] return ResourceStatus::GpuRegionTooSmall;
  const driver::PlatformRange* cx = gpu.range(kCxMemName);
  if (cx == nullptr) [[unlikely]] return ResourceStatus::NoCxMem;
  if (cx->bytes < kCxMemMinBytes) [[unlikely]] return ResourceStatus::CxMemTooSmall;
  if (gpu.interrupt_count == 0) [[unlikely]] return ResourceStatus::NoGpuInterrupt;
  r.gpu = *gpu_region;
  r.cx_mem = *cx;
  if (const driver::PlatformRange* dbgc = gpu.range(kCxDbgcName)) r.cx_dbgc = *dbgc;
  r.rscc_base = gpu_region->base + kRsccOffset;
  r.gpu_irq = gpu.interrupts[0].number;
  r.gpu_iommu = gpu.reference(driver::PlatformReferenceKind::Iommu, "");
  if (r.gpu_iommu == nullptr) [[unlikely]] return ResourceStatus::NoGpuIommu;
  r.gpu_stream_id = r.gpu_iommu->cell_count > 0 ? r.gpu_iommu->cells[0] : 0;

  if (gmu == nullptr) [[unlikely]] return ResourceStatus::NoGmuNode;
  bool a8xx = false;
  for (uint32_t i = 0; i < gmu->compatible_count; ++i) a8xx = a8xx || is_a8xx_gmu_compatible(gmu->compatible[i].view());
  if (!a8xx) [[unlikely]] return ResourceStatus::NotA8xxGmu;
  if (!gmu->enabled) [[unlikely]] return ResourceStatus::GmuDisabled;
  const driver::PlatformRange* gmu_region = gmu_range(*gmu);
  if (gmu_region == nullptr) [[unlikely]] return ResourceStatus::NoGmuRegion;
  if (gmu_region->bytes < kGmuRegionMinBytes) [[unlikely]] return ResourceStatus::GmuRegionTooSmall;
  // The offset: above the GPU base, close enough to be this GPU's, dword aligned (the register map divides by four).
  if (gmu_region->base <= gpu_region->base || gmu_region->base - gpu_region->base > kGmuOffsetMax || ((gmu_region->base - gpu_region->base) & 3) != 0)
      [[unlikely]]
    return ResourceStatus::BadGmuOffset;
  r.gmu = *gmu_region;
  r.gmu_offset = gmu_region->base - gpu_region->base;
  const driver::PlatformInterrupt* hfi = gmu->interrupt(kHfiInterruptName);
  if (hfi == nullptr) [[unlikely]] return ResourceStatus::NoHfiInterrupt;
  const driver::PlatformInterrupt* line = gmu->interrupt(kGmuInterruptName);
  if (line == nullptr) [[unlikely]] return ResourceStatus::NoGmuInterrupt;
  r.hfi_irq = hfi->number;
  r.gmu_irq = line->number;
  for (StringView clock : gmu_clock_names(chip)) {
    if (gmu->reference(driver::PlatformReferenceKind::Clock, clock) == nullptr) [[unlikely]] {
      out->missing = clock.data();   // the names above are string literals: terminated
      return ResourceStatus::MissingClock;
    }
  }
  for (StringView domain : kDomains) {
    if (gmu->reference(driver::PlatformReferenceKind::PowerDomain, domain) == nullptr) [[unlikely]] {
      out->missing = domain.data();
      return ResourceStatus::MissingDomain;
    }
  }
  r.gmu_iommu = gmu->reference(driver::PlatformReferenceKind::Iommu, "");
  if (r.gmu_iommu == nullptr) [[unlikely]] return ResourceStatus::NoGmuIommu;
  r.gmu_stream_id = r.gmu_iommu->cell_count > 0 ? r.gmu_iommu->cells[0] : 0;
  r.gmu_stream_id_expected = r.gmu_stream_id == kGmuStreamId;
  r.gmu_node = gmu;
  *out = r;
  return ResourceStatus::Ok;
}

bool gpu_smmu_is_adreno(const driver::IPlatformBus& bus, const Resources& resources, const driver::PlatformDevice** smmu) {
  if (resources.gpu_iommu == nullptr) [[unlikely]] return false;
  const driver::PlatformDevice* node = bus.by_phandle(resources.gpu_iommu->provider);
  if (node == nullptr || !node->is_compatible(kAdrenoSmmuCompatible)) return false;
  if (smmu != nullptr) *smmu = node;
  return true;
}

}  // namespace hardware::adreno_a8xx

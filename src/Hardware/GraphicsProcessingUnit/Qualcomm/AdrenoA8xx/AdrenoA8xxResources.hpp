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

// The bus resources of an A8xx GPU (docs/Hardware/Qualcomm/AdrenoA8xx.md section 4, and step 1 of the probe in section 7): from the GPU node and
// the GMU node of the device tree, the three GPU regions (`kgsl_3d0_reg_memory`, `cx_mem`, and the optional `cx_dbgc` the state capture reads),
// the GMU region and its offset from the GPU base, RSCC at GPU base + 0x50000 (inside the GPU region on A8xx), the GPU interrupt and the GMU's
// `hfi` and `gmu` interrupts, the GMU clocks the chip needs (ahb, gmu, cxo, axi, memnoc, hub; no axi on the A840, rscc added on Glymur), the GMU
// power domains `cx` and `gx`, and the two SMMU streams (the GPU's on the `qcom,adreno-smmu`, the GMU's SID 5).
//
// The checks are the ones section 4 makes facts: a region smaller than the smallest size the three device trees give is refused, as is a GMU node
// that is not an A8xx GMU. Pure functions over driver::PlatformDevice; the bus is only asked for the `qcom,gmu` phandle and the referenced nodes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a8xx {

// Section 4.
inline constexpr uint64_t kRsccOffset = 0x50000;
inline constexpr uint64_t kGpuRegionMinBytes = 0x6c000;   // Kaanapali and Glymur (SM8750: 0x6d000)
inline constexpr uint64_t kCxMemMinBytes = 0x2000;
inline constexpr uint64_t kGmuRegionMinBytes = 0x32000;   // SM8750 and Glymur (Kaanapali: 0x68000)
inline constexpr uint64_t kGmuOffsetFromGpu = 0x6c000;    // the three device trees; the offset is computed, not assumed
inline constexpr uint64_t kGmuOffsetMax = 0x100000;       // a GMU node further away is not this GPU's
inline constexpr uint32_t kGmuStreamId = 5;
inline constexpr StringView kGpuRegionName = "kgsl_3d0_reg_memory", kCxMemName = "cx_mem", kCxDbgcName = "cx_dbgc";
inline constexpr StringView kHfiInterruptName = "hfi", kGmuInterruptName = "gmu";
inline constexpr StringView kAdrenoSmmuCompatible = "qcom,adreno-smmu";

enum class ResourceStatus : uint8_t {
  Ok,
  NoGpuRegion,         // no `kgsl_3d0_reg_memory` range
  GpuRegionTooSmall,   // it does not reach past RSCC and the GPU registers (kGpuRegionMinBytes)
  NoCxMem,
  CxMemTooSmall,
  NoGpuInterrupt,
  NoGmuNode,           // no `qcom,gmu` phandle, or no node behind it
  NotA8xxGmu,          // the GMU node is not an A8xx GMU (is_a8xx_gmu_compatible)
  GmuDisabled,
  NoGmuRegion,
  GmuRegionTooSmall,
  BadGmuOffset,        // the GMU region does not lie above the GPU base within kGmuOffsetMax, or not dword aligned
  NoHfiInterrupt,
  NoGmuInterrupt,
  MissingClock,        // a GMU clock the chip needs (Resources::missing names it)
  MissingDomain,       // the GMU's `cx` or `gx` power domain (Resources::missing)
  NoGpuIommu,          // no `iommus` on the GPU node
  NoGmuIommu,          // no `iommus` on the GMU node
};
const char* resource_status_name(ResourceStatus status);

struct Resources {
  driver::PlatformRange gpu{}, cx_mem{}, gmu{};
  driver::PlatformRange cx_dbgc{};   // bytes 0 when the node has none
  uint64_t gmu_offset = 0;           // gmu.base - gpu.base
  uint64_t rscc_base = 0;            // gpu.base + kRsccOffset (physical)
  uint32_t gpu_irq = 0, hfi_irq = 0, gmu_irq = 0;
  const driver::PlatformReference* gpu_iommu = nullptr;   // in the GPU node
  const driver::PlatformReference* gmu_iommu = nullptr;   // in the GMU node
  uint32_t gpu_stream_id = 0;        // the first cell of the GPU's iommus entry
  uint32_t gmu_stream_id = 0;        // the GMU's (5 on the three SoCs; reported, not enforced)
  bool gmu_stream_id_expected = false;
  const driver::PlatformDevice* gmu_node = nullptr;
  const char* missing = nullptr;     // MissingClock / MissingDomain: the name
};

// The GMU clocks of `chip` (section 4), in the order the device trees list them.
ArrayView<const StringView> gmu_clock_names(const ChipInfo& chip);
// The `qcom,gmu` phandle of the GPU node resolved on `bus`; nullptr when there is none.
const driver::PlatformDevice* find_gmu_node(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu);
// Collects and checks everything above. `gmu` is the GPU's GMU node (find_gmu_node), may be null (NoGmuNode).
[[nodiscard]] ResourceStatus collect_resources(const ChipInfo& chip, const driver::PlatformDevice& gpu, const driver::PlatformDevice* gmu,
                                               Resources* out);
// The SMMU node behind the GPU's iommus entry is the Adreno SMMU (section 4). False when the bus does not know the node or it is another SMMU.
bool gpu_smmu_is_adreno(const driver::IPlatformBus& bus, const Resources& resources, const driver::PlatformDevice** smmu = nullptr);

}  // namespace hardware::adreno_a8xx

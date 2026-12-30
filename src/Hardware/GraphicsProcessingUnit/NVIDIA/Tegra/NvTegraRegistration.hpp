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

// The registration function the manifest names (Driver.unit), and the compatible strings it registers.
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_tegra {

class NvTegraDisplay;
class NvTegraDrmDevice;
class NvTegraEngine;
class NvTegraVideoDevice;
class NvTegraVic;
class NvTegraJpegDevice;
class NvTegraNvencDevice;
class NvTegraIovaSpace;
class NvTegraMemoryContexts;
class INvTegraIommu;
class INvTegraSocFuses;
class INvTegraPmc;
class INvTegraCpuMapper;
class NvTegraGpuDevice;
class NvTegraDceDisplay;
class INvTegraBpmp;

void register_nv_tegra(driver::DriverRegistry& registry);
ArrayView<const StringView> host1x_compatibles();
// The DRM device of a running host1x instance of this unit (null for any other instance, or while it is stopped): what the render node opens files on.
NvTegraDrmDevice* nv_tegra_drm_device(driver::IDriverInstance& instance);
// The platform display of a host1x instance of this unit (null for any other instance); running() says whether it was built.
NvTegraDisplay* nv_tegra_display(driver::IDriverInstance& instance);
// The engine of a running host1x instance that serves `host1x_class` (null: none).
NvTegraEngine* nv_tegra_engine(driver::IDriverInstance& instance, uint32_t host1x_class);
// The video codec device of a running host1x instance (its first NVDEC engine; null when it has none): also what the instance's video_codec() offers.
NvTegraVideoDevice* nv_tegra_video_device(driver::IDriverInstance& instance);
// The VIC compositor of a running host1x instance (null when it has no VIC engine or its memory ran out).
NvTegraVic* nv_tegra_vic(driver::IDriverInstance& instance);
// The JPEG decoding device of a running host1x instance (its NVJPG engine; null when it has none or its memory ran out). The instance's video_codec()
// offers the NVDEC device only: integration request R23 asks for a second codec device per instance.
NvTegraJpegDevice* nv_tegra_jpeg_device(driver::IDriverInstance& instance);
// The H.264 encoding device of a running host1x instance (its NVENC engine; null when it has none or its memory ran out). The instance's
// video_codec() hands encoding to it.
NvTegraNvencDevice* nv_tegra_nvenc_device(driver::IDriverInstance& instance);
// The platform's IOMMUs for the host1x instances started from now on (integration request R5: the IOMMU layer sets it at boot, before the driver host
// starts instances). Null (the default): no instance uses an IOMMU (9.1, "without an IOMMU").
void set_nv_tegra_iommu(INvTegraIommu* iommu);
INvTegraIommu* nv_tegra_iommu();
// The shared domain and the memory contexts of a running host1x instance (null: not in use).
NvTegraIovaSpace* nv_tegra_shared_domain(driver::IDriverInstance& instance);
NvTegraMemoryContexts* nv_tegra_memory_contexts(driver::IDriverInstance& instance);

// The integrated GPU (`nv-tegra-gpu`: nvidia,gk20a, nvidia,gm20b, nvidia,gp10b): the device of an instance of it (null for any other instance).
NvTegraGpuDevice* nv_tegra_gpu_device(driver::IDriverInstance& instance);
ArrayView<const StringView> gpu_compatibles();
// The SoC services the GPU instances started from now on use (integration requests R14 fuses, R15 PMC, R16 CPU mappings; set at boot before the
// driver host starts instances). Null: no speedo (GK20A and GM20B cannot pick a voltage table), no PMC clamp removal (GK20A and GM20B nodes without
// a power domain do not power up), no scattered-page mappings. The GPU's IOMMU domain comes from set_nv_tegra_iommu (R5).
void set_nv_tegra_gpu_platform(INvTegraSocFuses* fuses, INvTegraPmc* pmc, INvTegraCpuMapper* cpu);

// The Tegra234/264 display through the DCE (`nv-tegra-display`: nvidia,tegra234-display, nvidia,tegra264-display): the display of an instance of it (null
// for any other instance).
NvTegraDceDisplay* nv_tegra_dce_display(driver::IDriverInstance& instance);
ArrayView<const StringView> dce_display_compatibles();
// The BPMP's message requests for the display instances started from now on (integration request R18). Null: set_refresh_limit() answers NoBpmp.
void set_nv_tegra_bpmp(INvTegraBpmp* bpmp);

}  // namespace hardware::nv_tegra

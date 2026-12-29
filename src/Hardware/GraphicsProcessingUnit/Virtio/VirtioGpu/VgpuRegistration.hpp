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

// What a virtio-gpu instance holds, for the layers above that need more than IDriverInstance offers (the 3D layer: contexts, blobs, the
// render resources) and for the host tests. The registry knows instances only as IDriverInstance; with no RTTI in the kernel the instance
// is recognised by its name, which no other unit uses.
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/RegisterMapper.hpp"

namespace graphics::virtgpu {
class IVirtGpuHost;
}

namespace hardware::virtio_gpu {

class VgpuDevice;
class VgpuContexts;
class VgpuBlobs;
class VgpuResources;
class VgpuDisplay;
class VgpuCapsets;

struct VgpuParts {
  VgpuDevice* device = nullptr;
  VgpuDisplay* display = nullptr;
  VgpuCapsets* capsets = nullptr;
  VgpuResources* render = nullptr;     // 3D resources and blobs (with VIRGL or RESOURCE_BLOB)
  VgpuContexts* contexts = nullptr;
  VgpuBlobs* blobs = nullptr;
  // Maps host-visible memory (MAP_BLOB ranges) for the CPU: what VgpuNativeContext and the Venus rings need. May be null (host tests that lend
  // windows instead); then no native context or ring can be opened.
  IRegisterMapper* mapper = nullptr;
  // The device side of the DRM uAPI (section 17: VgpuVirtGpuHost) for graphics::virtgpu::Session, the render node and the kernel's Vulkan.
  // Null without VIRGL and RESOURCE_BLOB.
  graphics::virtgpu::IVirtGpuHost* virtgpu_host = nullptr;
};

// False if `instance` is not a started virtio-gpu instance of this unit.
[[nodiscard]] bool vgpu_parts(driver::IDriverInstance& instance, VgpuParts* out);

}  // namespace hardware::virtio_gpu

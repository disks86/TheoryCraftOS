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

// The render node's UALINK_HANDLE ioctl (docs/Hardware/AMD/AmdgpuCore.md 17.1; union drm_amdgpu_ualink_handle in AmdgpuCore.Uapi.md):
// export (operation 0) a GEM buffer of the calling file as a 128-bit handle for the UALink fabric, or import (1) such a handle from
// another accelerator of the fabric as a dma-buf file descriptor.
//
// The ioctl exists on every device. It is EOPNOTSUPP unless the device has a UALink manager (the UALink IP block of the accelerators
// built into a UALink pod) whose accelerator is ACTIVE in its virtual pod. Then: every input is read before anything is written (the
// input and output members alias); EXPORT gives out.export_ualink_handle[0..1] (low, high); IMPORT takes in.import_ualink_handle[0..1]
// and gives out.import_dmabuf_handle; any other operation EINVAL; on an error nothing is written back. The fabric itself (the PSP's UAL
// interface, the HELLO/NPA message protocol with the other accelerators, the NPA address space and its VM) is the manager's, behind
// IAmdUalinkManager.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

struct AmdUalinkHandle {
  uint64_t low = 0, high = 0;
};

class IAmdUalinkManager {
 public:
  // The accelerator is in the ACTIVE state of its virtual pod.
  virtual bool active() = 0;
  // EXPORT of `gem_handle` of the calling file: 0 and the handle, or a negative errno.
  [[nodiscard]] virtual int export_handle(uint32_t gem_handle, AmdUalinkHandle* out) = 0;
  // IMPORT of `handle`: 0 and the new dma-buf descriptor, or a negative errno.
  [[nodiscard]] virtual int import_handle(const AmdUalinkHandle& handle, int32_t* fd) = 0;

 protected:
  constexpr IAmdUalinkManager() = default;
  ~IAmdUalinkManager() = default;
};

// UALINK_HANDLE on the kernel's copy of the union (24 bytes). `manager` null: the device has no UALink block. 0 or a negative errno.
[[nodiscard]] int amd_ualink_handle_ioctl(ByteView args, IAmdUalinkManager* manager);

}  // namespace hardware::amd_core

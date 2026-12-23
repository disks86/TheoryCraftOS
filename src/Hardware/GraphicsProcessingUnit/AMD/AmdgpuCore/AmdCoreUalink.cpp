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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUalink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

namespace hardware::amd_core {

namespace {
constexpr int kEinval = -22, kEopnotsupp = -95;
}  // namespace

int amd_ualink_handle_ioctl(ByteView args, IAmdUalinkManager* manager) {
  namespace f = uapi::drm::drm_amdgpu_ualink_handle;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  // Every device registers the ioctl; only an active UALink accelerator serves it.
  if (manager == nullptr || !manager->active()) [[unlikely]] return kEopnotsupp;
  // The input members are read whole before the output members (which alias them) are written.
  const uint32_t op = static_cast<uint32_t>(uapi_get(args, f::in_op).value_or(~0u));
  const uint32_t gem_handle = static_cast<uint32_t>(uapi_get(args, f::in_gem_handle).value_or(0));
  AmdUalinkHandle handle;
  handle.low = uapi_get(args, f::in_import_ualink_handle, 0).value_or(0);
  handle.high = uapi_get(args, f::in_import_ualink_handle, 1).value_or(0);
  switch (op) {
    case uapi::drm::kDrmAmdgpuUalinkHandleOpExport: {
      AmdUalinkHandle out;
      const int r = manager->export_handle(gem_handle, &out);
      if (r != 0) [[unlikely]] return r;
      (void)uapi_put(args, f::out_export_ualink_handle, out.low, 0);
      (void)uapi_put(args, f::out_export_ualink_handle, out.high, 1);
      return 0;
    }
    case uapi::drm::kDrmAmdgpuUalinkHandleOpImport: {
      int32_t fd = -1;
      const int r = manager->import_handle(handle, &fd);
      if (r != 0) [[unlikely]] return r;
      (void)uapi_put(args, f::out_import_dmabuf_handle, static_cast<uint32_t>(fd));
      return 0;
    }
    default: return kEinval;
  }
}

}  // namespace hardware::amd_core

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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

namespace hardware::amd_core {

using namespace uapi_err;

namespace {

// The byte range of element `index` of an integer field, or false.
bool element_range(const uapi::UapiField& field, uint32_t index, uint64_t size, uint64_t* offset) {
  if (!field.scalar) [[unlikely]] return false;
  const uint32_t count = field.count == 0 ? 0xFFFFFFFFu : field.count;   // a flexible array: bounded by the bytes only
  if (index >= count) [[unlikely]] return false;
  const uint32_t width = field.element;
  if (width != 1 && width != 2 && width != 4 && width != 8) [[unlikely]] return false;
  const uint64_t at = uint64_t{field.offset} + uint64_t{index} * width;
  if (at > size || width > size - at) [[unlikely]] return false;
  *offset = at;
  return true;
}

}  // namespace

Optional<uint64_t> uapi_get(ConstByteView bytes, const uapi::UapiField& field, uint32_t index) {
  uint64_t at = 0;
  if (!element_range(field, index, bytes.size(), &at)) [[unlikely]] return {};
  const uint32_t width = field.element;
  uint64_t value = 0;
  for (uint32_t i = 0; i < width; ++i) value |= uint64_t{bytes[at + i]} << (8 * i);
  if (field.is_signed && width < 8) {
    const uint64_t sign = uint64_t{1} << (8 * width - 1);
    value = (value ^ sign) - sign;   // sign extension without a branch
  }
  return value;
}

bool uapi_put(ByteView bytes, const uapi::UapiField& field, uint64_t value, uint32_t index) {
  uint64_t at = 0;
  if (!element_range(field, index, bytes.size(), &at)) [[unlikely]] return false;
  for (uint32_t i = 0; i < field.element; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

ConstByteView uapi_bytes(ConstByteView bytes, const uapi::UapiField& field) {
  ConstByteView out;
  if (!bytes.try_subview(field.offset, field.size, &out)) [[unlikely]] return {};
  return out;
}

int kfd_ioctl_plan(uint32_t request, IoctlPlan& out) {
  const IoctlCode code = ioctl_decode(request);
  if (code.nr < uapi::kfd::kAmdkfdCommandStart || code.nr >= uapi::kfd::kAmdkfdCommandEnd) [[unlikely]] return kEnotty;
  for (const uapi::UapiIoctl& ioctl : uapi::kfd::kIoctls) {
    if (ioctl.nr != code.nr) continue;
    const IoctlCode own = ioctl_decode(ioctl.request);
    IoctlPlan plan;
    plan.ioctl = &ioctl;
    plan.in_bytes = (own.direction & uapi::kIocDirWrite) != 0 ? code.size : 0;
    plan.out_bytes = (own.direction & uapi::kIocDirRead) != 0 ? code.size : 0;
    plan.kernel_bytes = own.direction == 0 ? 0 : (own.size > code.size ? own.size : code.size);
    out = plan;
    return 0;
  }
  return kEnotty;
}

int drm_ioctl_plan(uint32_t request, IoctlPlan& out) {
  const IoctlCode code = ioctl_decode(request);
  if (code.type != uapi::drm::kIoctlType) [[unlikely]] return kEnotty;
  if (code.nr < uapi::drm::kCommandBase || code.nr >= kDrmCommandEnd) return kDrmCoreIoctl;
  for (const uapi::UapiIoctl& ioctl : uapi::drm::kIoctls) {
    if (ioctl.nr != code.nr) continue;
    const IoctlCode own = ioctl_decode(ioctl.request);
    const uint32_t both = code.direction & own.direction;
    IoctlPlan plan;
    plan.ioctl = &ioctl;
    plan.in_bytes = (both & uapi::kIocDirWrite) != 0 ? code.size : 0;
    plan.out_bytes = (both & uapi::kIocDirRead) != 0 ? code.size : 0;
    uint32_t bytes = plan.in_bytes > plan.out_bytes ? plan.in_bytes : plan.out_bytes;
    bytes = bytes > own.size ? bytes : own.size;
    plan.kernel_bytes = bytes;
    out = plan;
    return 0;
  }
  return kEinval;
}

int ioctl_prepare_argument(const IoctlPlan& plan, ConstByteView user, ByteView kernel) {
  if (kernel.size() < plan.kernel_bytes || plan.in_bytes > plan.kernel_bytes) [[unlikely]] return kEinval;
  ByteView buffer = kernel.first(plan.kernel_bytes);
  buffer.fill(0);
  if (plan.in_bytes == 0) return 0;
  if (user.size() < plan.in_bytes) [[unlikely]] return kEfault;
  if (!buffer.copy_from(user.first(plan.in_bytes))) [[unlikely]] return kEinval;
  return 0;
}

ConstByteView ioctl_result_bytes(const IoctlPlan& plan, ConstByteView kernel) {
  ConstByteView out;
  if (!kernel.try_subview(0, plan.out_bytes, &out)) [[unlikely]] return {};
  return out;
}

uint64_t device_info_ids_flags(const DeviceInfoFlags& flags) {
  using namespace uapi::drm;
  uint64_t value = 0;
  value |= flags.fusion ? kAmdgpuIdsFlagsFusion : 0;
  value |= flags.preemption ? kAmdgpuIdsFlagsPreemption : 0;
  value |= flags.tmz ? kAmdgpuIdsFlagsTmz : 0;
  value |= flags.conformant_trunc_coord ? kAmdgpuIdsFlagsConformantTruncCoord : 0;
  value |= flags.gang_submit ? kAmdgpuIdsFlagsGangSubmit : 0;
  uint64_t mode = kAmdgpuIdsFlagsModePf;
  mode = flags.mode == VirtualizationMode::kVf ? kAmdgpuIdsFlagsModeVf : mode;
  mode = flags.mode == VirtualizationMode::kPassthrough ? kAmdgpuIdsFlagsModePt : mode;
  value |= (mode << kAmdgpuIdsFlagsModeShift) & kAmdgpuIdsFlagsModeMask;
  return value;
}

int read_mmr_decode(ConstByteView info, ReadMmrRequest& out) {
  namespace f = uapi::drm::drm_amdgpu_info;
  const Optional<uint64_t> offset = uapi_get(info, f::read_mmr_reg_dword_offset);
  const Optional<uint64_t> count = uapi_get(info, f::read_mmr_reg_count);
  const Optional<uint64_t> instance = uapi_get(info, f::read_mmr_reg_instance);
  if (!offset || !count || !instance) [[unlikely]] return kEfault;
  using namespace uapi::drm;
  uint32_t se = static_cast<uint32_t>(*instance >> kAmdgpuInfoMmrSeIndexShift) & kAmdgpuInfoMmrSeIndexMask;
  uint32_t sh = static_cast<uint32_t>(*instance >> kAmdgpuInfoMmrShIndexShift) & kAmdgpuInfoMmrShIndexMask;
  if (se == kAmdgpuInfoMmrSeIndexMask) {
    se = kReadMmrBroadcast;
  } else if (se >= kGfxMaxShaderEngines) [[unlikely]] {
    return kEinval;
  }
  if (sh == kAmdgpuInfoMmrShIndexMask) {
    sh = kReadMmrBroadcast;
  } else if (sh >= kGfxMaxArraysPerEngine) [[unlikely]] {
    return kEinval;
  }
  if (*count > kReadMmrMaxCount) [[unlikely]] return kEinval;
  ReadMmrRequest request;
  request.dword_offset = static_cast<uint32_t>(*offset);
  request.count = static_cast<uint32_t>(*count);
  request.se = se;
  request.sh = sh;
  out = request;
  return 0;
}

int read_mmr_run(const ReadMmrRequest& request, IReadMmrSource& source, uint32_t return_size, ByteView out, uint32_t* copy_bytes) {
  const uint64_t bytes = uint64_t{request.count} * 4;
  if (out.size() < bytes) [[unlikely]] return kEinval;
  for (uint32_t i = 0; i < request.count; ++i) {
    uint32_t value = 0;
    // The offsets wrap as the reference's 32-bit sum does; the allow list refuses anything it does not know.
    if (!source.read(request.se, request.sh, request.dword_offset + i, &value)) [[unlikely]] return kEfault;
    for (uint32_t b = 0; b < 4; ++b) out[uint64_t{i} * 4 + b] = static_cast<uint8_t>(value >> (8 * b));
  }
  *copy_bytes = static_cast<uint32_t>(return_size < bytes ? return_size : bytes);
  return 0;
}

uint32_t cs_entities_per_ip(uint32_t hw_ip) {
  constexpr uint32_t kSlots[uapi::drm::kAmdgpuHwIpNum] = {1, 4, 2, 1, 1, 1, 1, 1, 1, 1};
  return hw_ip < uapi::drm::kAmdgpuHwIpNum ? kSlots[hw_ip] : 0;
}

uint32_t cs_max_ibs(uint32_t hw_ip) {
  // (by the IP type's number, which the kernel takes as its ring type: the two enumerations agree)
  if (hw_ip == uapi::drm::kAmdgpuHwIpGfx) return 192;
  if (hw_ip == uapi::drm::kAmdgpuHwIpCompute) return 125;
  if (hw_ip == uapi::drm::kAmdgpuHwIpVcnJpeg) return 16;
  return 49;
}

}  // namespace hardware::amd_core

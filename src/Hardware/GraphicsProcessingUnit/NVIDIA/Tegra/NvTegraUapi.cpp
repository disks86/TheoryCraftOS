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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr NvTegraIoctl kIoctls[] = {
    {ioctl_nr::kGemCreate, gem_create::kSize, "GEM_CREATE"},
    {ioctl_nr::kGemMmap, gem_mmap::kSize, "GEM_MMAP"},
    {ioctl_nr::kSyncptRead, syncpt_read::kSize, "SYNCPT_READ"},
    {ioctl_nr::kSyncptIncr, syncpt_incr::kSize, "SYNCPT_INCR"},
    {ioctl_nr::kSyncptWait, syncpt_wait::kSize, "SYNCPT_WAIT"},
    {ioctl_nr::kOpenChannel, open_channel::kSize, "OPEN_CHANNEL"},
    {ioctl_nr::kCloseChannel, close_channel::kSize, "CLOSE_CHANNEL"},
    {ioctl_nr::kGetSyncpt, get_syncpt::kSize, "GET_SYNCPT"},
    {ioctl_nr::kSubmit, submit::kSize, "SUBMIT"},
    {ioctl_nr::kGetSyncptBase, get_syncpt_base::kSize, "GET_SYNCPT_BASE"},
    {ioctl_nr::kGemSetTiling, gem_tiling::kSize, "GEM_SET_TILING"},
    {ioctl_nr::kGemGetTiling, gem_tiling::kSize, "GEM_GET_TILING"},
    {ioctl_nr::kGemSetFlags, gem_flags::kSize, "GEM_SET_FLAGS"},
    {ioctl_nr::kGemGetFlags, gem_flags::kSize, "GEM_GET_FLAGS"},
    {ioctl_nr::kChannelOpen, channel_open::kSize, "CHANNEL_OPEN"},
    {ioctl_nr::kChannelClose, channel_close::kSize, "CHANNEL_CLOSE"},
    {ioctl_nr::kChannelMap, channel_map::kSize, "CHANNEL_MAP"},
    {ioctl_nr::kChannelUnmap, channel_unmap::kSize, "CHANNEL_UNMAP"},
    {ioctl_nr::kChannelSubmit, channel_submit::kSize, "CHANNEL_SUBMIT"},
    {ioctl_nr::kSyncpointAllocate, syncpoint_allocate::kSize, "SYNCPOINT_ALLOCATE"},
    {ioctl_nr::kSyncpointFree, syncpoint_free::kSize, "SYNCPOINT_FREE"},
    {ioctl_nr::kSyncpointWait, syncpoint_wait::kSize, "SYNCPOINT_WAIT"},
};

constexpr uint32_t kDirectionBoth = kIocWrite | kIocRead;

// The sizes as tegra_drm.h has them (u64 members aligned to 8).
static_assert(gem_create::kSize == 16 && gem_mmap::kSize == 16 && syncpt_wait::kSize == 16 && open_channel::kSize == 16 && submit::kSize == 88);
static_assert(submit::kReserved + 5 * 4 == submit::kSize && channel_submit::kSyncptValue + 4 == channel_submit::kSize);
static_assert(submit_reloc::kPad + 4 == submit_reloc::kSize && submit_buf::kShift + 4 == submit_buf::kSize && submit_cmd::kSize == 8 + 16);
static_assert(syncpoint_wait::kPadding + 4 == syncpoint_wait::kSize && channel_open::kPadding + 4 == channel_open::kSize);

}  // namespace

const NvTegraIoctl* find_ioctl(uint32_t nr) {
  for (const NvTegraIoctl& ioctl : kIoctls) {
    if (ioctl.nr == nr) return &ioctl;
  }
  return nullptr;
}

uint32_t ioctl_request_of(const NvTegraIoctl& ioctl) { return ioctl_request(kDirectionBoth, ioctl.size, kDrmIoctlType, kDrmCommandBase + ioctl.nr); }

int ioctl_plan(uint32_t request, NvTegraIoctlPlan* out) {
  *out = NvTegraIoctlPlan{};
  const uint32_t direction = request >> 30, size = (request >> 16) & 0x3FFF, type = (request >> 8) & 0xFF, nr = request & 0xFF;
  if (type != kDrmIoctlType) [[unlikely]] return uapi_err::kEnotty;
  if (nr < kDrmCommandBase) return kDrmCoreIoctl;
  if (nr >= kDrmCommandEnd) [[unlikely]] return uapi_err::kEinval;
  const NvTegraIoctl* ioctl = find_ioctl(nr - kDrmCommandBase);
  if (!ioctl) [[unlikely]] return uapi_err::kEinval;
  out->ioctl = ioctl;
  out->in_bytes = (direction & kDirectionBoth & kIocWrite) ? size : 0;
  out->out_bytes = (direction & kDirectionBoth & kIocRead) ? size : 0;
  uint32_t kernel = out->in_bytes > out->out_bytes ? out->in_bytes : out->out_bytes;
  kernel = kernel > ioctl->size ? kernel : ioctl->size;
  out->kernel_bytes = kernel;
  return 0;
}

int ioctl_prepare_argument(const NvTegraIoctlPlan& plan, ConstByteView user, ByteView kernel) {
  if (kernel.size() < plan.kernel_bytes) [[unlikely]] return uapi_err::kEinval;
  if (user.size() < plan.in_bytes) [[unlikely]] return uapi_err::kEfault;
  ByteView buffer = kernel.first(plan.kernel_bytes);
  buffer.fill(0);
  if (plan.in_bytes != 0 && !buffer.first(plan.in_bytes).copy_from(user.first(plan.in_bytes))) [[unlikely]] return uapi_err::kEfault;
  return 0;
}

ConstByteView ioctl_result_bytes(const NvTegraIoctlPlan& plan, ConstByteView kernel) {
  return plan.out_bytes <= kernel.size() ? kernel.first(plan.out_bytes) : ConstByteView();
}

uint32_t uapi_get32(ConstByteView bytes, uint32_t offset) {
  if (offset > bytes.size() || bytes.size() - offset < 4) [[unlikely]] return 0;
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) value |= uint32_t{bytes[offset + i]} << (8 * i);
  return value;
}

uint64_t uapi_get64(ConstByteView bytes, uint32_t offset) {
  if (offset > bytes.size() || bytes.size() - offset < 8) [[unlikely]] return 0;
  return uint64_t{uapi_get32(bytes, offset)} | uint64_t{uapi_get32(bytes, offset + 4)} << 32;
}

void uapi_put32(ByteView bytes, uint32_t offset, uint32_t value) {
  if (offset > bytes.size() || bytes.size() - offset < 4) [[unlikely]] return;
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

void uapi_put64(ByteView bytes, uint32_t offset, uint64_t value) {
  if (offset > bytes.size() || bytes.size() - offset < 8) [[unlikely]] return;
  uapi_put32(bytes, offset, static_cast<uint32_t>(value));
  uapi_put32(bytes, offset + 4, static_cast<uint32_t>(value >> 32));
}

}  // namespace hardware::nv_tegra

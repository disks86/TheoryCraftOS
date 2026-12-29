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

// The Tegra DRM user interface at the byte level (docs/Hardware/Nvidia/Tegra.md 17.1, 17.2): the ioctl numbers, the layout of every argument
// structure and of the arrays the submit ioctls point at, the DRM core's rule for sizing and copying an argument (the request's own size and
// direction against the kernel's definition), and reading and writing fields of the copied bytes. Everything here works on bytes copied from user
// memory, so nothing a caller sends can make it read or write outside them. Errors are the negative Linux errno values the ioctls return.
//
//   NvTegraIoctlPlan plan;
//   int error = ioctl_plan(request, &plan);                         // ENOTTY / EINVAL / kDrmCoreIoctl, or 0
//   ... kernel buffer of plan.kernel_bytes, ioctl_prepare_argument(plan, user_bytes, kernel) ...
//   error = file.ioctl(plan.ioctl->nr, kernel);                     // NvTegraDrmFile
//   ... copy ioctl_result_bytes(plan, kernel) back ...
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

namespace uapi_err {
inline constexpr int kEperm = -1, kEnoent = -2, kEnxio = -6, kE2big = -7, kEagain = -11, kEnomem = -12, kEfault = -14, kEbusy = -16, kEnodev = -19,
                     kEinval = -22, kEnotty = -25, kEtimedout = -110, kEopnotsupp = -95, kEio = -5, kEnospc = -28, kEproto = -71, kErange = -34;
}  // namespace uapi_err

// Driver ioctl numbers, relative to DRM_COMMAND_BASE (17.1, 17.2).
namespace ioctl_nr {
inline constexpr uint32_t kGemCreate = 0x00, kGemMmap = 0x01, kSyncptRead = 0x02, kSyncptIncr = 0x03, kSyncptWait = 0x04, kOpenChannel = 0x05,
                          kCloseChannel = 0x06, kGetSyncpt = 0x07, kSubmit = 0x08, kGetSyncptBase = 0x09, kGemSetTiling = 0x0a, kGemGetTiling = 0x0b,
                          kGemSetFlags = 0x0c, kGemGetFlags = 0x0d, kChannelOpen = 0x10, kChannelClose = 0x11, kChannelMap = 0x12,
                          kChannelUnmap = 0x13, kChannelSubmit = 0x14, kSyncpointAllocate = 0x20, kSyncpointFree = 0x21, kSyncpointWait = 0x22;
}  // namespace ioctl_nr

inline constexpr uint32_t kDrmCommandBase = 0x40, kDrmCommandEnd = 0xA0, kDrmIoctlType = 'd';
inline constexpr uint32_t kIocWrite = 1, kIocRead = 2;   // the direction bits of a request: write = into the kernel (IOC_IN), read = out of it

// The Linux request encoding: dir << 30 | size << 16 | type << 8 | nr.
constexpr uint32_t ioctl_request(uint32_t direction, uint32_t size, uint32_t type, uint32_t nr) {
  return direction << 30 | (size & 0x3FFF) << 16 | (type & 0xFF) << 8 | (nr & 0xFF);
}

struct NvTegraIoctl {
  uint32_t nr;          // relative to DRM_COMMAND_BASE
  uint32_t size;        // the structure's size
  const char* name;
};
// Every driver ioctl of 17.1 and 17.2, by number; null for a number that has none. All are DRM_IOWR.
const NvTegraIoctl* find_ioctl(uint32_t nr);
// The request code of a driver ioctl (DRM_IOCTL_TEGRA_*).
uint32_t ioctl_request_of(const NvTegraIoctl& ioctl);

struct NvTegraIoctlPlan {
  const NvTegraIoctl* ioctl = nullptr;
  uint32_t in_bytes = 0, out_bytes = 0, kernel_bytes = 0;
};
// The DRM core's handling of a request: another type is ENOTTY; a number below DRM_COMMAND_BASE is a core ioctl (kDrmCoreIoctl, not the driver's);
// a driver number past the end or with no ioctl is EINVAL. The caller's size is copied in (out) when both its request and the kernel's definition
// have that direction; the kernel buffer is the largest of the two copies and the kernel's size, zero-filled past what was copied in.
inline constexpr int kDrmCoreIoctl = 1;
[[nodiscard]] int ioctl_plan(uint32_t request, NvTegraIoctlPlan* out);
// The kernel's argument buffer: the caller's first in_bytes, zeros after them. kEfault when `user` is shorter than in_bytes, kEinval when `kernel`
// is shorter than kernel_bytes.
[[nodiscard]] int ioctl_prepare_argument(const NvTegraIoctlPlan& plan, ConstByteView user, ByteView kernel);
// What goes back to the caller.
ConstByteView ioctl_result_bytes(const NvTegraIoctlPlan& plan, ConstByteView kernel);

// --- fields (little-endian, at the byte offsets below). A get past the end reads 0 and a put past it writes nothing: the kernel buffer is always at
// least the structure's size, so neither happens for the offsets of this header.
uint32_t uapi_get32(ConstByteView bytes, uint32_t offset);
uint64_t uapi_get64(ConstByteView bytes, uint32_t offset);
void uapi_put32(ByteView bytes, uint32_t offset, uint32_t value);
void uapi_put64(ByteView bytes, uint32_t offset, uint64_t value);

// --- layouts: <structure>::k<Field> is the byte offset, kSize the size (17.1, 17.2; tegra_drm.h).
namespace gem_create { inline constexpr uint32_t kSize = 16, kSizeField = 0, kFlags = 8, kHandle = 12; }
inline constexpr uint32_t kGemCreateTiled = 1u << 0, kGemCreateBottomUp = 1u << 1;
namespace gem_mmap { inline constexpr uint32_t kSize = 16, kHandle = 0, kPad = 4, kOffset = 8; }
namespace syncpt_read { inline constexpr uint32_t kSize = 8, kId = 0, kValue = 4; }
namespace syncpt_incr { inline constexpr uint32_t kSize = 8, kId = 0, kPad = 4; }
namespace syncpt_wait { inline constexpr uint32_t kSize = 16, kId = 0, kThresh = 4, kTimeout = 8, kValue = 12; }
inline constexpr uint32_t kSyncptWaitInfinite = 0xFFFFFFFFu;
namespace open_channel { inline constexpr uint32_t kSize = 16, kClient = 0, kPad = 4, kContext = 8; }
namespace close_channel { inline constexpr uint32_t kSize = 8, kContext = 0; }
namespace get_syncpt { inline constexpr uint32_t kSize = 16, kContext = 0, kIndex = 8, kId = 12; }
namespace get_syncpt_base { inline constexpr uint32_t kSize = 16, kContext = 0, kSyncpt = 8, kId = 12; }
namespace gem_tiling { inline constexpr uint32_t kSize = 16, kHandle = 0, kMode = 4, kValue = 8, kPad = 12; }
namespace gem_flags { inline constexpr uint32_t kSize = 8, kHandle = 0, kFlags = 4; }
inline constexpr uint32_t kGemBottomUp = 1u << 0;
namespace submit {
inline constexpr uint32_t kSize = 88, kContext = 0, kNumSyncpts = 8, kNumCmdbufs = 12, kNumRelocs = 16, kNumWaitchks = 20, kWaitchkMask = 24,
                          kTimeout = 28, kSyncpts = 32, kCmdbufs = 40, kRelocs = 48, kWaitchks = 56, kFence = 64, kReserved = 68;
}
namespace submit_cmdbuf { inline constexpr uint32_t kSize = 16, kHandle = 0, kOffset = 4, kWords = 8, kPad = 12; }
namespace submit_reloc { inline constexpr uint32_t kSize = 24, kCmdbufHandle = 0, kCmdbufOffset = 4, kTargetHandle = 8, kTargetOffset = 12, kShift = 16, kPad = 20; }
namespace submit_waitchk { inline constexpr uint32_t kSize = 16; }
namespace submit_syncpt { inline constexpr uint32_t kSize = 8, kId = 0, kIncrs = 4; }
namespace channel_open {
inline constexpr uint32_t kSize = 24, kHost1xClass = 0, kFlags = 4, kContext = 8, kVersion = 12, kCapabilities = 16, kPadding = 20;
}
inline constexpr uint32_t kChannelCapCacheCoherent = 1u << 0;
namespace channel_close { inline constexpr uint32_t kSize = 8, kContext = 0, kPadding = 4; }
namespace channel_map { inline constexpr uint32_t kSize = 16, kContext = 0, kHandle = 4, kFlags = 8, kMapping = 12; }
inline constexpr uint32_t kChannelMapRead = 1u << 0, kChannelMapWrite = 1u << 1, kChannelMapReadWrite = kChannelMapRead | kChannelMapWrite;
namespace channel_unmap { inline constexpr uint32_t kSize = 8, kContext = 0, kMapping = 4; }
namespace channel_submit {
inline constexpr uint32_t kSize = 64, kContext = 0, kNumBufs = 4, kNumCmds = 8, kGatherDataWords = 12, kBufsPtr = 16, kCmdsPtr = 24,
                          kGatherDataPtr = 32, kSyncobjIn = 40, kSyncobjOut = 44, kSyncptId = 48, kSyncptFlags = 52, kSyncptIncrements = 56,
                          kSyncptValue = 60;
}
namespace submit_buf { inline constexpr uint32_t kSize = 24, kMapping = 0, kFlags = 4, kTargetOffset = 8, kGatherOffsetWords = 16, kShift = 20; }
inline constexpr uint32_t kSubmitRelocSectorLayout = 1u << 0;
namespace submit_cmd { inline constexpr uint32_t kSize = 24, kType = 0, kFlags = 4, kWords = 8, kId = 8, kValue = 12, kReserved0 = 12, kWaitReserved0 = 16; }
inline constexpr uint32_t kSubmitCmdGatherUptr = 0, kSubmitCmdWaitSyncpt = 1, kSubmitCmdWaitSyncptRelative = 2;
namespace syncpoint_allocate { inline constexpr uint32_t kSize = 8, kId = 0, kPadding = 4; }
namespace syncpoint_free { inline constexpr uint32_t kSize = 8, kId = 0, kPadding = 4; }
namespace syncpoint_wait { inline constexpr uint32_t kSize = 24, kTimeoutNs = 0, kId = 8, kThreshold = 12, kValue = 16, kPadding = 20; }
// The arrays CHANNEL_SUBMIT copies (bufs, cmds) may not exceed 16 KiB each (10.8).
inline constexpr uint64_t kMaxSubmitArrayBytes = 0x4000;

}  // namespace hardware::nv_tegra

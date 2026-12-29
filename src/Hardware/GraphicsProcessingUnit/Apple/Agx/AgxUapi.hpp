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

// The asahi DRM interface (Agx.md 17.1 to 17.4): the ioctl numbers, every argument structure at its documented offsets, the decoders that
// apply each structure's own checks (pad and "must be zero" fields, unknown flags, alignment, ranges: EINVAL), the encoders of the fields
// the kernel writes back, drm_asahi_params_global (592 bytes) and the GET_TIME conversion.
//
// A decoder takes the whole argument block the ioctl number names (its size is in the number) and refuses any other size. Checks that need
// the device's state (unknown ids: ENOENT, object bounds) are the device's (AgxDevice.hpp).
#pragma once
#include <stdint.h>
#include "AgxIdentity.hpp"
#include "AgxStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

namespace uapi {
// _IOC encoding: direction in bits 31..30 (1 write, 2 read, 3 both), size in 29..16, type 'd' (0x64) in 15..8, number in 7..0.
inline constexpr uint32_t kDirWrite = 1, kDirReadWrite = 3;
constexpr uint32_t ioctl_number(uint32_t direction, uint32_t bytes, uint32_t nr) { return (direction << 30) | (bytes << 16) | (0x64u << 8) | (0x40u + nr); }
constexpr uint32_t ioctl_bytes(uint32_t number) { return (number >> 16) & 0x3fff; }
constexpr uint32_t ioctl_index(uint32_t number) { return (number & 0xff) - 0x40; }

inline constexpr uint32_t kGetParamsBytes = 24, kGetTimeBytes = 16, kVmCreateBytes = 24, kVmDestroyBytes = 8, kVmBindBytes = 24, kGemCreateBytes = 24,
                          kGemMmapOffsetBytes = 16, kGemBindObjectBytes = 40, kQueueCreateBytes = 24, kQueueDestroyBytes = 8, kSubmitBytes = 40;
inline constexpr uint32_t kGetParams = ioctl_number(kDirWrite, kGetParamsBytes, 0);
inline constexpr uint32_t kGetTime = ioctl_number(kDirReadWrite, kGetTimeBytes, 1);
inline constexpr uint32_t kVmCreate = ioctl_number(kDirReadWrite, kVmCreateBytes, 2);
inline constexpr uint32_t kVmDestroy = ioctl_number(kDirWrite, kVmDestroyBytes, 3);
inline constexpr uint32_t kVmBind = ioctl_number(kDirWrite, kVmBindBytes, 4);
inline constexpr uint32_t kGemCreate = ioctl_number(kDirReadWrite, kGemCreateBytes, 5);
inline constexpr uint32_t kGemMmapOffset = ioctl_number(kDirReadWrite, kGemMmapOffsetBytes, 6);
inline constexpr uint32_t kGemBindObject = ioctl_number(kDirReadWrite, kGemBindObjectBytes, 7);
inline constexpr uint32_t kQueueCreate = ioctl_number(kDirReadWrite, kQueueCreateBytes, 8);
inline constexpr uint32_t kQueueDestroy = ioctl_number(kDirWrite, kQueueDestroyBytes, 9);
inline constexpr uint32_t kSubmit = ioctl_number(kDirWrite, kSubmitBytes, 10);
static_assert(kGetParams == 0x40186440u && kGetTime == 0xC0106441u && kVmCreate == 0xC0186442u && kVmDestroy == 0x40086443u);
static_assert(kVmBind == 0x40186444u && kGemCreate == 0xC0186445u && kGemMmapOffset == 0xC0106446u && kGemBindObject == 0xC0286447u);
static_assert(kQueueCreate == 0xC0186448u && kQueueDestroy == 0x40086449u && kSubmit == 0x4028644Au);

inline constexpr uint64_t kPageBytes = 0x4000;          // buffer objects and binds are in 16 KiB pages
inline constexpr uint32_t kParamsGlobalBytes = 592;
inline constexpr uint64_t kFeatureSoftFaults = 1u << 0;
inline constexpr uint32_t kMaxClusters = 64;
inline constexpr uint32_t kMaxCommandsPerSubmission = 64, kMaxAttachments = 16;
inline constexpr uint64_t kCommandTimestampFrequencyHz = 1000000000ull;
inline constexpr uint64_t kCounterHz = 24000000ull;      // CNTPCT_EL0 on Apple SoCs (17.4 GET_TIME)

inline constexpr uint32_t kGemWriteback = 1u << 0, kGemVmPrivate = 1u << 1, kGemKnown = kGemWriteback | kGemVmPrivate;
inline constexpr uint32_t kBindOpBytes = 32;             // drm_asahi_gem_bind_op as this unit knows it
inline constexpr uint32_t kBindObjectBind = 0, kBindObjectUnbind = 1, kBindObjectTimestamps = 1u << 0;
inline constexpr uint32_t kPriorityLow = 0, kPriorityMedium = 1, kPriorityHigh = 2, kPriorityRealtime = 3;
inline constexpr uint32_t kSyncBytes = 16, kSyncBinary = 0, kSyncTimeline = 1;
inline constexpr uint32_t kTimestampBytes = 8;           // one timestamp the firmware writes
}  // namespace uapi

struct AgxGetParamsArgs {
  uint32_t param_group = 0;
  uint64_t pointer = 0, size = 0;
};
struct AgxGetTimeArgs {
  uint64_t flags = 0;
  uint64_t gpu_timestamp = 0;   // out
};
struct AgxVmCreateArgs {
  uint64_t kernel_start = 0, kernel_end = 0;
  uint32_t vm_id = 0;           // out
};
struct AgxIdArgs {               // drm_asahi_vm_destroy, drm_asahi_queue_destroy
  uint32_t id = 0;
};
struct AgxVmBindArgs {
  uint32_t vm_id = 0, num_binds = 0, stride = 0;
  uint64_t userptr = 0;
};
struct AgxBindOp {
  uint32_t flags = 0, handle = 0;
  uint64_t offset = 0, range = 0, addr = 0;
};
struct AgxGemCreateArgs {
  uint64_t size = 0;            // as given; the object is rounded up to 16 KiB
  uint32_t flags = 0, vm_id = 0;
  uint32_t handle = 0;          // out
};
struct AgxGemMmapOffsetArgs {
  uint32_t handle = 0, flags = 0;
  uint64_t offset = 0;          // out
};
struct AgxGemBindObjectArgs {
  uint32_t op = 0, flags = 0, handle = 0, vm_id = 0;
  uint64_t offset = 0, range = 0;
  uint32_t object_handle = 0;   // out for bind, in for unbind
};
struct AgxQueueCreateArgs {
  uint32_t flags = 0, vm_id = 0, priority = 0;
  uint32_t queue_id = 0;        // out
  uint64_t usc_exec_base = 0;
};
struct AgxSubmitArgs {
  uint64_t syncs = 0, cmdbuf = 0;
  uint32_t flags = 0, queue_id = 0, in_sync_count = 0, out_sync_count = 0, cmdbuf_size = 0;
};
struct AgxSync {
  uint32_t sync_type = 0, handle = 0;
  uint64_t timeline_value = 0;
};

// Decoders: Invalid for a block of the wrong size and for every structure-level check of 17.2 to 17.4.
[[nodiscard]] Status agx_decode_get_params(ConstByteView block, AgxGetParamsArgs* out);
[[nodiscard]] Status agx_decode_get_time(ConstByteView block, AgxGetTimeArgs* out);
// Also the window checks of 17.3: inside [vm_start, vm_end), at least vm_kernel_min_size long, 16 KiB-aligned ends.
[[nodiscard]] Status agx_decode_vm_create(ConstByteView block, AgxVmCreateArgs* out);
[[nodiscard]] Status agx_decode_id(ConstByteView block, AgxIdArgs* out);   // VM_DESTROY, QUEUE_DESTROY: nonzero pad refused
[[nodiscard]] Status agx_decode_vm_bind(ConstByteView block, AgxVmBindArgs* out);
// One element of a VM_BIND array (`stride` bytes): a shorter element is zero-extended (an older version), bytes past the 32 this unit knows
// must be zero (a newer version whose fields it would ignore). Unknown flags, misalignment of offset/range/addr, overflow of offset + range
// or addr + range and neither READ nor WRITE (for a bind) are Invalid; the window and object checks are AgxVm::bind's.
[[nodiscard]] Status agx_decode_bind_op(ConstByteView element, AgxBindOp* out);
[[nodiscard]] Status agx_decode_gem_create(ConstByteView block, AgxGemCreateArgs* out);   // also size 0 or too large to round, VM_PRIVATE rules
[[nodiscard]] Status agx_decode_gem_mmap_offset(ConstByteView block, AgxGemMmapOffsetArgs* out);
[[nodiscard]] Status agx_decode_gem_bind_object(ConstByteView block, AgxGemBindObjectArgs* out);
// Nonzero flags and priorities above 3 are Invalid; 2 and 3 as well (the reference refuses them: 17.4).
[[nodiscard]] Status agx_decode_queue_create(ConstByteView block, AgxQueueCreateArgs* out);
[[nodiscard]] Status agx_decode_submit(ConstByteView block, AgxSubmitArgs* out);
// One drm_asahi_sync: Invalid for a type other than 0 and 1, and for a binary sync with a nonzero point.
[[nodiscard]] Status agx_decode_sync(ConstByteView element, AgxSync* out);

// Encoders of the out fields, into the caller's copy of the block (which has the ioctl's size). Invalid for a block of another size.
[[nodiscard]] Status agx_encode_get_time(const AgxGetTimeArgs& args, ByteView block);
[[nodiscard]] Status agx_encode_vm_create(const AgxVmCreateArgs& args, ByteView block);
[[nodiscard]] Status agx_encode_gem_create(const AgxGemCreateArgs& args, ByteView block);
[[nodiscard]] Status agx_encode_gem_mmap_offset(const AgxGemMmapOffsetArgs& args, ByteView block);
[[nodiscard]] Status agx_encode_gem_bind_object(const AgxGemBindObjectArgs& args, ByteView block);
[[nodiscard]] Status agx_encode_queue_create(const AgxQueueCreateArgs& args, ByteView block);

// drm_asahi_params_global (17.2).
struct AgxParamsGlobal {
  uint64_t features = 0;
  uint32_t gpu_generation = 0, gpu_variant = 0, gpu_revision = 0, chip_id = 0, num_dies = 0, num_clusters_total = 0, num_cores_per_cluster = 0,
           max_frequency_khz = 0;
  uint64_t core_masks[uapi::kMaxClusters] = {};
  uint64_t vm_start = 0, vm_end = 0, vm_kernel_min_size = 0;
  uint32_t max_commands_per_submission = 0, max_attachments = 0;
  uint64_t command_timestamp_frequency_hz = 0;
};
// The parameters of a running GPU: its identity, the chip's SoC number, the highest performance state's frequency, the fault mode (0xb gives
// SOFT_FAULTS) and the VM window of 9.1.6.
AgxParamsGlobal agx_params_global(const GpuIdentity& identity, uint32_t chip_id, uint64_t max_frequency_hz, uint32_t fault_control);
// The 592 bytes in the order of 17.2.
void agx_encode_params_global(const AgxParamsGlobal& params, ByteView out);

// GET_TIME: CNTPCT_EL0 ticks (24 MHz) to nanoseconds, ticks x (10^9 / g) / (24000000 / g) with g = gcd = 8000000, exact for every input
// (the result wraps only where 64 bits of nanoseconds would, after 584 years).
constexpr uint64_t agx_ticks_to_ns(uint64_t ticks) {
  const uint64_t q = ticks / 3, r = ticks % 3;
  return q * 125 + (r * 125) / 3;
}

}  // namespace hardware::agx

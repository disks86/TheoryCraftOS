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

// DRM_AMDGPU_USERQ_SIGNAL and DRM_AMDGPU_USERQ_WAIT on the render node (docs/Hardware/AMD/AmdgpuCore.md 10.11, 17.1; the argument
// layouts of AmdgpuCore.Uapi.md): the sync objects and buffer reservations around the user-queue fences of AmdCoreUserqManager.
//
//   SIGNAL: user queues on (ENOTSUPP 524) -> at most 65536 read and 65536 write buffer handles (EINVAL) -> the sync-object handles and,
//   when given, their points copied (EFAULT) -> every sync object must exist (ENOENT) -> the read, then the write buffer handles copied
//   (EFAULT) and looked up (ENOENT) -> the queue (ENOENT) -> its write pointer read through the VM -> a new user-queue fence -> the fence
//   added to the read buffers' reservations as a READ fence and to the write buffers' as a WRITE fence (a kernel-owned fence for CS's
//   implicit synchronization) -> each sync object given the fence: a timeline point when its point is not 0, else its fence replaced.
//
//   WAIT: user queues on -> the handle counts as for SIGNAL -> the sync-object handles, the timeline handles and their points copied
//   (EFAULT) -> the read, then the write buffers looked up -> then, with num_fences 0, only a count: one per timeline point and per
//   sync object (each waited for until it has a fence, ETIME after 5 s), plus every unsignalled fence of the read buffers that a read
//   must wait for (kernel, write and read fences) and of the write buffers that a write must wait for (kernel and write fences),
//   written back as num_fences (at most 65535). Otherwise the same fences collected in that order into room for num_fences of them
//   (the ones beyond it are waited for at once), the user-queue fences reduced to the newest of each queue and ordered by queue,
//   the waiting queue looked up (EINVAL), every fence of another kind waited for (interruptibly), and for each user-queue fence the
//   (slot address, value) pair the waiting queue must poll (out_fences, num_fences set to their count; EFAULT when they cannot be
//   copied), with the slots kept alive for the waiting queue (AmdCoreUserqManager::hold).
//
// Sync objects here hold single fences: there is no fence container in this unit, so a timeline point unwraps to its own fence.
// Without the system's sync-object layer (IAmdSyncObjects absent, integration request R6) every sync-object handle is ENOENT.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqManager.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

namespace userq_sync {
inline constexpr uint32_t kMaxHandles = 1u << 16;   // AMDGPU_USERQ_MAX_HANDLES: buffer handles per direction
inline constexpr uint32_t kMaxCount = 0xFFFF;       // num_fences is 16 bits wide
inline constexpr int kErestartsys = -512;
}  // namespace userq_sync

// The calling process as the two ioctls need it.
class IAmdUserqSyncPlatform {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView in) = 0;
  // The system's sync objects of this file, or null.
  virtual IAmdSyncObjects* sync_objects() = 0;
  // dma_fence_wait(fence, interruptible): 0 once `fence` has signalled, or -512 (ERESTARTSYS) when a signal interrupted the caller.
  [[nodiscard]] virtual int wait_interruptible(AmdCoreFence& fence) = 0;

 protected:
  constexpr IAmdUserqSyncPlatform() = default;
  ~IAmdUserqSyncPlatform() = default;
};

// The two ioctls of one render-node file.
class AmdCoreUserqSync {
 public:
  // `enabled`: the device has user queues (amdgpu_userq_enabled); otherwise both ioctls return ENOTSUPP (524).
  AmdCoreUserqSync(allocators::IAllocator& allocator, AmdCoreUserqManager& queues, AmdCoreGemFile& gem, IAmdUserqSyncPlatform& platform,
                   bool enabled)
      : allocator_(allocator), queues_(queues), gem_(gem), platform_(platform), enabled_(enabled) {}
  AmdCoreUserqSync(const AmdCoreUserqSync&) = delete;
  AmdCoreUserqSync& operator=(const AmdCoreUserqSync&) = delete;

  // On the kernel's copy of the argument (56 and 72 bytes; shorter is EINVAL). 0 or a negative errno. WAIT writes num_fences back.
  [[nodiscard]] int signal_ioctl(ByteView args);
  [[nodiscard]] int wait_ioctl(ByteView args);

 private:
  [[nodiscard]] int copy_handles(uint64_t address, uint32_t count, List<uint32_t>& out);
  [[nodiscard]] int copy_points(uint64_t address, uint32_t count, List<uint64_t>& out);
  [[nodiscard]] int lookup_buffers(uint64_t address, uint32_t count, List<AmdGemRef>& out);
  [[nodiscard]] int find_for_submit(uint32_t handle, uint64_t point, AmdFenceRef* out);
  [[nodiscard]] int wait_return(ByteView args, ArrayView<const uint32_t> syncobjs, ArrayView<const uint32_t> timelines,
                                ArrayView<const uint64_t> points, ArrayView<const AmdGemRef> reads, ArrayView<const AmdGemRef> writes);

  allocators::IAllocator& allocator_;
  AmdCoreUserqManager& queues_;
  AmdCoreGemFile& gem_;
  IAmdUserqSyncPlatform& platform_;
  bool enabled_;
};

}  // namespace hardware::amd_core

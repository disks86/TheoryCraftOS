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

// The GC 11 part of user-mode queues (Navi3x.md 17.2, 10.3, 10.7): the hardware descriptor (MQD) of a user queue built from AmdCore's
// UserqMqdProperties, and what the kernel reports about it.
//
//   gfx:     v11_gfx_mqd (512 dwords) with RB_NON_PRIV instead of KMD_QUEUE, the register shadow (shadow_va, 73728 bytes) and the CSA
//            (csa_va, 484 bytes) as fw_work_area, the kernel fence slot as fence_address, TMZ_MATCH for a SECURE queue;
//   compute: v11_compute_mqd (512 dwords) without PRIV_STATE / KMD_QUEUE, inactive (the MES maps it), the 2 KiB EOP buffer (eop_va), the
//            fence slot, TMZ for a SECURE queue;
//   SDMA:    v11_sdma_mqd (128 dwords) with the 32-byte CSA (csa_va), the fence slot in f32_dbg0/1 and the IB_CNTL value of instance 0.
//
// The ring is queue_va (a power of two), the read pointer report rptr_va and the write-pointer poll address wptr_va, all process
// virtual addresses; the doorbell is the 32-bit slot AmdCore gives. The queue's priority (flags bits 1:0) goes to the MES gang priority
// (AmdCoreMes, 10.2); the HQD priority fields of 10.3 ("user queues: from the queue's priority") take the values of userq_hqd_priority().
//
// The ioctls (DRM_AMDGPU_USERQ create / free, USERQ_SIGNAL, USERQ_WAIT) are AmdCoreUserqManager / AmdCoreUserqSync on top of these and
// of the device side in AmdNavi3xUserqDevice. Pure functions: nothing here touches the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqManager.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqdLayout.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

// Hardware descriptor sizes (Navi3x.MesApi.md).
inline constexpr uint32_t kUserqGfxMqdBytes = mqd::gfx::kDwords * 4;
inline constexpr uint32_t kUserqComputeMqdBytes = mqd::compute::kDwords * 4;
inline constexpr uint32_t kUserqSdmaMqdBytes = mqd::sdma::kDwords * 4;

// The hardware descriptor size of a user queue of `ip_type` (amd_core::userq::kIpGfx / kIpCompute / kIpDma); 0 when user queues are
// off (`enabled` false: the `amdgpu_user_queue` setting of 16.5 or no running MES) or the type is not one of the three.
uint32_t userq_mqd_bytes(uint32_t ip_type, bool enabled);
// 10.3 / 17.1: the GFX shadow-info answer (register shadow 73728 bytes, CSA 484 bytes).
amd_core::UserqGfxShadowInfo userq_gfx_shadow_info();

// What the descriptors take from the running device: the current SDMA0_QUEUE0_IB_CNTL of instance 0 (10.7, read_sdma_ib_cntl).
struct UserqRegisterDefaults {
  uint32_t sdma_ib_cntl = 0;
};

// The HQD priority fields of a user queue from its priority (flags bits 1:0: 0 normal-low, 1 low, 2 normal-high, 3 high). Navi3x.md
// names the values (pipe priority 1 normal, 2 high; queue priority 15 and gfx PRIORITY_LEVEL 1 for the maximum) but not the mapping
// from the four user priorities (status file: open gap): low takes pipe priority 0, the two normal levels 1, high 2 with queue
// priority 15 and the gfx high level.
struct UserqHqdPriority {
  uint32_t pipe = 1;
  uint32_t queue = 0;
  bool gfx_high = false;
};
UserqHqdPriority userq_hqd_priority(uint32_t priority);

// The descriptor of a user queue into `mqd` (at least userq_mqd_bytes() of the type, 4-byte aligned). 0, or -EINVAL when the type is
// not GFX / compute / DMA, the ring size is not a power of two the size field encodes, an address is beyond 48 bits or not aligned as
// its field needs (ring 256, shadow / CSA / EOP 256, SDMA CSA 4, read pointer 4, write pointer 4 (gfx, SDMA) or 8 (compute), MQD 4), the
// doorbell does not fit, or `mqd` is too short or misaligned. Nothing is written on failure.
[[nodiscard]] int userq_build_mqd(const amd_core::UserqMqdProperties& properties, const UserqRegisterDefaults& defaults, ByteView mqd);

// What the interrupt side calls (AmdNavi3xInterrupts' IH thread, under its processing mutex).
class IUserQueueInterrupts {
 public:
  // A CP end-of-pipe interrupt that no kernel ring claimed (src_data[0] = the queue's doorbell offset).
  virtual void user_end_of_pipe(uint32_t doorbell) = 0;
  // An SDMA fence interrupt of a user queue (the doorbell already decoded).
  virtual void user_sdma_fence(uint32_t doorbell) = 0;

 protected:
  constexpr IUserQueueInterrupts() = default;
  ~IUserQueueInterrupts() = default;
};

}  // namespace hardware::amd_navi3x

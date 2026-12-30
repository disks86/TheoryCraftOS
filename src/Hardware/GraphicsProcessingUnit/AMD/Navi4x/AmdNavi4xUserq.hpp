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

// The GFX12 part of user-mode queues (docs/Hardware/AMD/Navi4x.md 17, 10.3, 8.1): which queue types exist (graphics and compute need
// ME >= 3090, PFP >= 3190, MEC >= 3450 and MES scheduler >= 147; SDMA needs SDMA firmware >= 7966358), the buffers the kernel reports
// (register shadow 73728 bytes, firmware work area 484 bytes, end-of-pipe buffer 2048 bytes, each aligned to 256), and the queue
// descriptor of each type built from amd_core's UserqMqdProperties:
//
//   graphics: v12_gfx_mqd with RB_NON_PRIV, the shadow area and the firmware work area (the request's shadow_va and csa_va), the fence
//             address in dwords 510/511, TMZ_MATCH for a secure queue;
//   compute:  v12_compute_mqd of a user queue (no PRIV_STATE / KMD_QUEUE), its end-of-pipe buffer, the fence address in dwords 446/447,
//             TMZ for a secure queue;
//   SDMA:     v12_sdma_mqd with the context save area (csa_va) and the fence address in mcu_dbg0/1.
//
// The doorbell of every type is the 32-bit doorbell slot amd_core gives (the descriptor's DOORBELL_OFFSET is a dword index). The
// ioctls themselves (DRM_AMDGPU_USERQ 0x16 create/free, 0x17 signal, 0x18 wait) are AmdCoreUserqManager / AmdCoreUserqSync on top of
// these; ADD_QUEUE and REMOVE_QUEUE go to the MES scheduler pipe through amd_core::AmdCoreMesUserq (GC 12.0 gives context addresses,
// not firmware context indices).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserqManager.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMqd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

// The register values the descriptors take as "register default" or "current value" (10.3), read by the device under the matching
// selection once the graphics core runs.
struct UserqRegisterDefaults {
  uint32_t doorbell_control = 0;   // CP_HQD_PQ_DOORBELL_CONTROL
  uint32_t sdma_ib_cntl = 0;       // SDMA0_QUEUE0_IB_CNTL
};

// The hardware descriptor size of a user queue of `ip_type` (amd_core::userq::kIpGfx / kIpCompute / kIpDma), 0 when the IP has no user
// queues on this firmware (8.1) or is not one of the three.
uint32_t userq_mqd_bytes(uint32_t ip_type, const FeatureGates& gates);
// 10.3: the GFX shadow-info answer (register shadow and firmware work area sizes).
amd_core::UserqGfxShadowInfo userq_gfx_shadow_info();
// 10.3 alignment of the shadow, work area and end-of-pipe buffers.
inline constexpr uint64_t kUserqBufferAlignment = kUserBufferAlignment;

// The descriptor of a user queue into `mqd` (at least userq_mqd_bytes() of the type). 0, or -EINVAL when the type has no user queues,
// an address is misaligned or above 48 bits, the ring size cannot be encoded, the doorbell or the priority does not fit, or `mqd` is
// too short. Nothing is written on failure.
[[nodiscard]] int userq_build_mqd(const amd_core::UserqMqdProperties& properties, const UserqRegisterDefaults& defaults,
                                  const FeatureGates& gates, ByteView mqd);

}  // namespace hardware::amd_navi4x

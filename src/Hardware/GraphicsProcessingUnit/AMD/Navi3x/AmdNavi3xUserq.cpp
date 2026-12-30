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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xUserq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdma.hpp"

namespace hardware::amd_navi3x {

namespace {

namespace uq = amd_core::userq;

constexpr bool aligned(uint64_t address, uint64_t alignment) { return (address & (alignment - 1)) == 0; }

// The ring size as the 32-bit byte count the builders take (they check the power of two and the field range).
[[nodiscard]] bool ring_bytes32(uint64_t bytes, uint32_t* out) {
  if (bytes == 0 || bytes > 0x8000'0000ull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(bytes);
  return true;
}

}  // namespace

uint32_t userq_mqd_bytes(uint32_t ip_type, bool enabled) {
  if (!enabled) return 0;
  constexpr uint32_t kBytes[3] = {kUserqGfxMqdBytes, kUserqComputeMqdBytes, kUserqSdmaMqdBytes};
  return ip_type < 3 ? kBytes[ip_type] : 0u;
}

amd_core::UserqGfxShadowInfo userq_gfx_shadow_info() {
  amd_core::UserqGfxShadowInfo info;
  info.shadow_bytes = kGfxShadowBytes;
  info.csa_bytes = kGfxCsaBytes;
  return info;
}

UserqHqdPriority userq_hqd_priority(uint32_t priority) {
  constexpr uint8_t kPipe[4] = {1, 0, 1, 2};
  UserqHqdPriority p;
  const uint32_t level = priority & uq::kFlagPriorityMask;
  p.pipe = kPipe[level];
  p.queue = level == uq::kPriorityHigh ? 15u : 0u;
  p.gfx_high = level == uq::kPriorityHigh;
  return p;
}

int userq_build_mqd(const amd_core::UserqMqdProperties& p, const UserqRegisterDefaults& defaults, ByteView mqd) {
  const uint32_t need = userq_mqd_bytes(p.ip_type, true);
  if (need == 0) [[unlikely]] return uq::kEinval;
  ByteView bytes;
  ArrayView<uint32_t> words;
  if (!mqd.try_subview(0, need, &bytes) || !bytes.try_cast<uint32_t>(&words)) [[unlikely]] return uq::kEinval;
  uint32_t ring = 0;
  if (!ring_bytes32(p.queue_bytes, &ring)) [[unlikely]] return uq::kEinval;
  const UserqHqdPriority priority = userq_hqd_priority(p.priority);
  MqdError error = MqdError::None;
  switch (p.ip_type) {
    case uq::kIpGfx: {
      if (!aligned(p.shadow_va, kGfxShadowAlign) || !aligned(p.csa_va, kGfxCsaAlign)) [[unlikely]] return uq::kEinval;
      GfxQueueSpec s;
      s.mqd_gpu = p.mqd_gpu_address;
      s.ring_gpu = p.queue_va;
      s.ring_bytes = ring;
      s.rptr_report_gpu = p.rptr_va;
      s.wptr_poll_gpu = p.wptr_va;
      s.doorbell_slot = p.doorbell_index;
      s.kernel_queue = false;
      s.tmz = p.secure;
      s.high_priority = priority.gfx_high;
      s.shadow_gpu = p.shadow_va;
      s.csa_gpu = p.csa_va;
      s.fence_gpu = p.fence_address;
      error = build_gfx_mqd(words, s);
      break;
    }
    case uq::kIpCompute: {
      ComputeQueueSpec s;
      s.mqd_gpu = p.mqd_gpu_address;
      s.ring_gpu = p.queue_va;
      s.ring_bytes = ring;
      s.eop_gpu = p.eop_va;
      s.eop_bytes = kComputeEopBytes;
      s.rptr_report_gpu = p.rptr_va;
      s.wptr_poll_gpu = p.wptr_va;
      s.doorbell_slot = p.doorbell_index;
      s.kernel_queue = false;
      s.tmz = p.secure;
      s.pipe_priority = priority.pipe;
      s.queue_priority = priority.queue;
      s.active = false;
      s.fence_gpu = p.fence_address;
      error = build_compute_mqd(words, s);
      break;
    }
    default: {   // uq::kIpDma (need != 0 above)
      SdmaQueueSpec s;
      s.ring_gpu = p.queue_va;
      s.ring_bytes = ring;
      s.rptr_report_gpu = p.rptr_va;
      s.wptr_poll_gpu = p.wptr_va;
      s.doorbell_slot = p.doorbell_index;
      s.csa_gpu = p.csa_va;
      s.fence_gpu = p.fence_address;
      s.ib_cntl = defaults.sdma_ib_cntl;
      error = build_sdma_mqd(words, s);
      break;
    }
  }
  return error == MqdError::None ? 0 : uq::kEinval;
}

}  // namespace hardware::amd_navi3x

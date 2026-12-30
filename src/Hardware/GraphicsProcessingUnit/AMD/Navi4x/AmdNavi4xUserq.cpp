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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUserq.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi4x {

namespace {

constexpr int kEinval = amd_core::uapi_err::kEinval;
constexpr uint32_t kMaxDwords = mqd_gfx::kDwords > mqd_compute::kDwords ? mqd_gfx::kDwords : mqd_compute::kDwords;
static_assert(mqd_sdma::kDwords <= kMaxDwords, "one scratch descriptor holds every type");

bool ring_size_fits(uint64_t bytes) {
  // The descriptors take a 32-bit power-of-two size; amd_core has checked the range against the VM already.
  return bytes != 0 && bytes <= 0x80000000ull && (bytes & (bytes - 1)) == 0;
}

}  // namespace

uint32_t userq_mqd_bytes(uint32_t ip_type, const FeatureGates& gates) {
  switch (ip_type) {
    case amd_core::userq::kIpGfx: return gates.user_queues_gfx_compute ? mqd_gfx::kDwords * 4 : 0;
    case amd_core::userq::kIpCompute: return gates.user_queues_gfx_compute ? mqd_compute::kDwords * 4 : 0;
    case amd_core::userq::kIpDma: return gates.user_queues_sdma ? mqd_sdma::kDwords * 4 : 0;
    default: return 0;
  }
}

amd_core::UserqGfxShadowInfo userq_gfx_shadow_info() {
  amd_core::UserqGfxShadowInfo info;
  info.shadow_bytes = kUserShadowBytes;
  info.csa_bytes = kUserFwWorkAreaBytes;
  return info;
}

int userq_build_mqd(const amd_core::UserqMqdProperties& p, const UserqRegisterDefaults& defaults, const FeatureGates& gates, ByteView mqd) {
  const uint32_t bytes = userq_mqd_bytes(p.ip_type, gates);
  if (bytes == 0 || mqd.size() < bytes || !ring_size_fits(p.queue_bytes)) [[unlikely]] return kEinval;
  uint32_t words[kMaxDwords];
  ArrayView<uint32_t> out(words, bytes / 4);
  MqdStatus status = MqdStatus::kOk;
  switch (p.ip_type) {
    case amd_core::userq::kIpGfx: {
      GfxQueueConfig c;
      c.user = true;
      c.mqd_address = p.mqd_gpu_address;
      c.ring_address = p.queue_va;
      c.ring_bytes = static_cast<uint32_t>(p.queue_bytes);
      c.rptr_report_address = p.rptr_va;
      c.wptr_poll_address = p.wptr_va;
      c.doorbell_index = p.doorbell_index;
      c.tmz = p.secure;
      c.shadow_address = p.shadow_va;
      c.fw_work_area_address = p.csa_va;
      c.fence_address = p.fence_address;
      if (((p.shadow_va | p.csa_va) & (kUserqBufferAlignment - 1)) != 0) [[unlikely]] return kEinval;
      status = build_gfx_mqd(c, out);
      break;
    }
    case amd_core::userq::kIpCompute: {
      ComputeQueueConfig c;
      c.kind = ComputeQueueKind::kUser;
      c.mqd_address = p.mqd_gpu_address;
      c.ring_address = p.queue_va;
      c.ring_bytes = static_cast<uint32_t>(p.queue_bytes);
      c.eop_address = p.eop_va;
      c.rptr_report_address = p.rptr_va;
      c.wptr_poll_address = p.wptr_va;
      c.doorbell = true;
      c.doorbell_index = p.doorbell_index;
      c.doorbell_control_default = defaults.doorbell_control;
      // The queue's priority is its gang's (MES ADD_QUEUE, 10.11); the descriptor's pipe and queue priorities stay 0.
      c.tmz = p.secure;
      c.fence_address = p.fence_address;
      status = build_compute_mqd(c, out);
      break;
    }
    default: {   // kIpDma (userq_mqd_bytes() refused every other type)
      SdmaMqdConfig c;
      c.ring_address = p.queue_va;
      c.ring_bytes = static_cast<uint32_t>(p.queue_bytes);
      c.rptr_report_address = p.rptr_va;
      c.wptr_poll_address = p.wptr_va;
      c.ib_cntl = defaults.sdma_ib_cntl;
      c.doorbell_index = p.doorbell_index;
      c.csa_address = p.csa_va;
      c.fence_address = p.fence_address;
      status = build_sdma_mqd(c, out);
      break;
    }
  }
  if (status != MqdStatus::kOk) [[unlikely]] return kEinval;
  ByteWriter writer(mqd);
  for (uint32_t word : out) writer.le32(word);
  return writer.ok() ? 0 : kEinval;
}

}  // namespace hardware::amd_navi4x

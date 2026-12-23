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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSuspend.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware::amd_video {

void AmdVideoVcpuSave::drop() { release_view(allocator_, copy_); }

SuspendStatus AmdVideoVcpuSave::suspend(ConstByteView vcpu, const AmdVideoSuspendInfo& info, SuspendSave* what) {
  *what = SuspendSave::Skipped;
  drop();
  if (vcpu.empty()) [[unlikely]] return SuspendStatus::BadConfig;
  if (info.engine == VcpuEngine::Uvd) {
    if (!uvd_saves_always(info.version) && !info.session_open) return SuspendStatus::Ok;
    copy_ = allocate_view<uint8_t>(allocator_, vcpu.size());
    if (copy_.empty()) [[unlikely]] return SuspendStatus::NoMemory;
    if (info.ras_fatal) {
      copy_.fill(0);
      *what = SuspendSave::Zeros;
      return SuspendStatus::Ok;
    }
  } else {
    if (info.ras_fatal || info.dpc_recovery) return SuspendStatus::Ok;
    copy_ = allocate_view<uint8_t>(allocator_, vcpu.size());
    if (copy_.empty()) [[unlikely]] return SuspendStatus::NoMemory;
  }
  driver::dma_invalidate(vcpu);   // the VCPU wrote it
  copy_.copy_from(vcpu);
  *what = SuspendSave::Copied;
  return SuspendStatus::Ok;
}

SuspendStatus AmdVideoVcpuSave::resume(ByteView vcpu, ConstByteView firmware, VcpuEngine engine, ResumeResult* result) {
  *result = ResumeResult{};
  if (vcpu.empty()) [[unlikely]] return SuspendStatus::BadConfig;
  if (saved()) {
    if (copy_.size() != vcpu.size()) [[unlikely]] return SuspendStatus::BadConfig;
    vcpu.copy_from(copy_);
    driver::dma_clean(vcpu);
    drop();
    result->load = ResumeLoad::Restored;
    return SuspendStatus::Ok;
  }
  if (firmware.size() > vcpu.size()) [[unlikely]] return SuspendStatus::BadConfig;
  if (!firmware.empty()) vcpu.first(firmware.size()).copy_from(firmware);
  vcpu.subview(firmware.size()).fill(0);
  driver::dma_clean(vcpu);
  result->load = ResumeLoad::Reloaded;
  result->fail_fences = engine == VcpuEngine::Uvd;
  return SuspendStatus::Ok;
}

}  // namespace hardware::amd_video

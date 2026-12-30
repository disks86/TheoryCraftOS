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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Graphics.hpp"
#if !defined(__aarch64__)
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ShaderBackend.hpp"

namespace hardware::intel_xe2 {

Xe2RenderStatus IntelXe2Graphics::attach(allocators::IAllocator& allocator, IntelXe2XeBackend& backend, driver::ITimeSource& time,
                                         const Xe2Identity& identity, const Xe2GraphicsOptions& options) {
  if (device_.has_value()) return Xe2RenderStatus::Ok;
  // No render engine (1.3) or no compiler for the generation (11.6): there is nothing a 3D device could run on.
  if (identity.graphics == nullptr || !identity.graphics->has_render || !eu_device_traits(identity).has_value()) [[unlikely]] {
    return Xe2RenderStatus::NotReady;
  }
  Xe2RenderQueueConfig qc;
  qc.pat_index = pat_indices(identity.graphics_version()).write_back;   // 9.5
  qc.batch_dwords = options.batch_dwords;
  qc.job_timeout_us = options.job_timeout_us;
  qc.poll_backend = options.poll_backend;
  queue_.emplace(allocator, backend, time, qc);
  Xe2RenderStatus status = queue_->initialize();
  if (status != Xe2RenderStatus::Ok) [[unlikely]] {
    queue_.reset();
    return status;
  }
  device_.emplace(allocator, *queue_, identity, options.device);
  status = device_->initialize();
  if (status != Xe2RenderStatus::Ok) [[unlikely]] {
    detach();
    return status;
  }
  return Xe2RenderStatus::Ok;
}

void IntelXe2Graphics::detach() {
  device_.reset();   // gives its memory back to the queue
  queue_.reset();    // its exec queue and VM
}

}  // namespace hardware::intel_xe2

#endif  // !__aarch64__

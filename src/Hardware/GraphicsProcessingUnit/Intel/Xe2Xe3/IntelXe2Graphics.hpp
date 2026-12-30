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

// The 3D device an Xe2/Xe3 instance offers through graphics_device() (DriverArchitecture.md 4; docs/Hardware/Intel/Xe2Xe3.md 11): the
// render queue (IntelXe2RenderQueue: a VM and a render exec queue of the kernel's xe backend) and the IGraphicsDevice over it
// (IntelXe2GraphicsDevice), made together and given back together.
//
// attach() makes both over a running device's xe backend (IntelXe2Stack::xe_backend), with the write-back PAT index of the graphics
// version (9.5) and, when the backend has no worker thread, the queue polling it while it waits. A part without a render engine
// (Crescent Island, 1.4) or a generation without a shader back end gets none (NotReady); any other failure leaves nothing made and
// returns the queue's or the device's status. detach() destroys the device first (it gives its memory back to the queue), then the
// queue (its exec queue and VM); the owner calls it before the stack stops, while the backend exists.
//
// Suspend and resume keep it: its objects are system memory (never evicted), its VM's tables are in system memory, and the submission
// backend registers its context again after the GuC restarts (15.3); a batch that runs into a suspend fails or times out and is
// reported by submit().
//
// On AArch64 this file is empty: IGraphicsDevice.hpp needs floating-point registers that kernel is built without (status file,
// integration request R11), and the instance offers no graphics_device() there.
#pragma once
#if !defined(__aarch64__)
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

struct Xe2GraphicsOptions {
  bool poll_backend = false;         // the xe backend has no worker: the queue calls its poll() while waiting
  uint32_t batch_dwords = 16384;     // the longest batch (Xe2RenderQueueConfig::batch_dwords)
  uint64_t job_timeout_us = kXe2RenderJobTimeoutUs;
  Xe2GdConfig device;
};

class IntelXe2Graphics {
 public:
  IntelXe2Graphics() = default;
  ~IntelXe2Graphics() { detach(); }
  IntelXe2Graphics(const IntelXe2Graphics&) = delete;
  IntelXe2Graphics& operator=(const IntelXe2Graphics&) = delete;

  // The queue and the device over `backend` for the part `identity` names (both outlive the attachment). Ok, or nothing is made.
  [[nodiscard]] Xe2RenderStatus attach(allocators::IAllocator& allocator, IntelXe2XeBackend& backend, driver::ITimeSource& time,
                                       const Xe2Identity& identity, const Xe2GraphicsOptions& options = {});
  void detach();

  // Null when not attached.
  IntelXe2GraphicsDevice* device() { return device_.has_value() ? &*device_ : nullptr; }
  IntelXe2RenderQueue* queue() { return queue_.has_value() ? &*queue_ : nullptr; }

 private:
  Optional<IntelXe2RenderQueue> queue_;
  Optional<IntelXe2GraphicsDevice> device_;
};

}  // namespace hardware::intel_xe2

#endif  // !__aarch64__

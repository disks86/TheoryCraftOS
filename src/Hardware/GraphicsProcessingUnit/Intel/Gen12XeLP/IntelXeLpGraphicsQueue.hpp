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

// Where the 3D device (IntelXeLpGraphicsDevice.hpp, checklist I6) gets its memory and runs its batches: device memory mapped into one
// PPGTT (the GT's kernel address space, 9.3), and render batches run through the GT (IntelXeLpGt::run_kernel_batch, which runs them as
// privileged batches in a context from the render default image on that address space). The queue also gives the aux table (9.4) its
// table memory in the same address space, so every graphics address the device writes into a batch, a surface state or an aux entry is
// one translation of that PPGTT.
//
// The batch runner is an interface so that the host tests can put a model of the 3D pipeline behind the real queue (the queue's own
// mapping code, the PPGTT and the aux table are then the unit's real ones).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::intel_xelp {

class IntelXeLpGt;

// Runs one render batch (without its MI_BATCH_BUFFER_END, which the runner appends) and waits for it.
class IXeLpBatchRunner {
 public:
  [[nodiscard]] virtual intel_mem::MemStatus run_render_batch(ArrayView<const uint32_t> batch) = 0;
  // The most dwords one batch may have.
  virtual uint32_t max_batch_dwords() const = 0;

 protected:
  ~IXeLpBatchRunner() = default;
};

// The runner of a started GT: IntelXeLpGt::run_kernel_batch on the render engine, with the render class's preemption timeout (7.5 s).
class XeLpGtBatchRunner final : public IXeLpBatchRunner {
 public:
  static constexpr uint64_t kTimeoutUs = 7'500'000;
  explicit XeLpGtBatchRunner(IntelXeLpGt& gt) : gt_(gt) {}
  [[nodiscard]] intel_mem::MemStatus run_render_batch(ArrayView<const uint32_t> batch) override;
  uint32_t max_batch_dwords() const override;

 private:
  IntelXeLpGt& gt_;
};

// One block of device memory and where the GPU sees it.
struct XeLpGpuMemory {
  driver::DmaBuffer memory;
  uint64_t gpu = 0;
  uint64_t bytes() const { return memory.size(); }
  bool valid() const { return memory.valid(); }
};

// The queue: device memory in the PPGTT, the aux table's memory, and batches. Not locked: the device serialises its calls.
class XeLpRenderQueue final : public IXeLpAuxMemory {
 public:
  // The window of the address space the queue hands out: [kWindowStart, kWindowStart + kWindowBytes), below 2^36 so that every address
  // also fits the 47-bit space of DG1.
  static constexpr uint64_t kWindowStart = uint64_t{1} << 30;
  static constexpr uint64_t kWindowBytes = uint64_t{63} << 30;

  XeLpRenderQueue(allocators::IAllocator& allocator, XeLpPpgtt& vm, IXeLpBatchRunner& runner, const XeLpIdentity& identity,
                  const XeLpFeatures& features, const XeLpTopology& topology);
  ~XeLpRenderQueue();
  XeLpRenderQueue(const XeLpRenderQueue&) = delete;
  XeLpRenderQueue& operator=(const XeLpRenderQueue&) = delete;

  // `bytes` of zeroed device memory mapped write-back cached (9.5: the LLC keeps CPU and GPU coherent; DG1 snoops system memory) at an
  // address aligned to `alignment` (a power of two, at least 4 KiB). BadArgument for a size of 0 or a bad alignment, OutOfMemory, NoSpace
  // when the window is full, or the PPGTT's status (nothing is kept then).
  [[nodiscard]] intel_mem::MemStatus allocate(uint64_t bytes, uint64_t alignment, XeLpGpuMemory* out);
  // Unmaps and frees it (nothing for an empty one).
  void release(XeLpGpuMemory& memory);
  [[nodiscard]] intel_mem::MemStatus run(ArrayView<const uint32_t> batch) { return runner_.run_render_batch(batch); }
  uint32_t max_batch_dwords() const { return runner_.max_batch_dwords(); }

  // IXeLpAuxMemory: the aux table's blocks, mapped like any other memory (the hardware walks the table with these addresses).
  [[nodiscard]] intel_mem::MemStatus map_tables(uint64_t bus, uint64_t bytes, uint64_t alignment, uint64_t* gpu) override;
  void unmap_tables(uint64_t gpu, uint64_t bytes) override;

  allocators::IAllocator& allocator() const { return allocator_; }
  XeLpPpgtt& address_space() const { return vm_; }
  const XeLpIdentity& identity() const { return identity_; }
  const XeLpFeatures& features() const { return features_; }
  const XeLpTopology& topology() const { return topology_; }
  uint64_t mapped_bytes() const { return mapped_bytes_; }

 private:
  [[nodiscard]] intel_mem::MemStatus map_range(uint64_t bus, uint64_t bytes, uint64_t alignment, uint64_t* gpu);
  void unmap_range(uint64_t gpu);

  allocators::IAllocator& allocator_;
  XeLpPpgtt& vm_;
  IXeLpBatchRunner& runner_;
  XeLpIdentity identity_;
  XeLpFeatures features_;
  XeLpTopology topology_;
  RangeAllocator<1024> window_;
  bool window_ok_ = false;
  uint64_t mapped_bytes_ = 0;
};

}  // namespace hardware::intel_xelp

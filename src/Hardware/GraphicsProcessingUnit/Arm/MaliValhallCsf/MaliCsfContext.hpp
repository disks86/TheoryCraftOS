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

// A kernel-owned GPU context on a Mali CSF device (docs/Hardware/Arm/MaliValhallCsf.md 9.3, 10, 11, 18 item 10): a user VM of the device that only
// the kernel uses, one group with one queue on it, memory mapped into that VM, and the jobs the kernel's own clients (the 3D device, the compute
// path) run there: a user command stream in context memory, submitted through MaliCsfDevice::submit (10.8) and waited for on the queue's fence.
//
//   MaliCsfContext context(device, allocator);
//   if (context.create() != Status::Ok) ...
//   ContextMemory* data = nullptr;
//   if (context.allocate(4096, kMapNoExec, &data) != Status::Ok) ...
//   if (context.dispatch(dispatch, 1'000'000) != Status::Ok) ...   // a compute dispatch: descriptors, stream, submit, wait
//   data->invalidate();                                           // then read data->host()
//
// What a compute job's stream holds (MaliCsfCompute.hpp for the dispatch itself): the scoreboard selection (RUN_* signal entry 1, other work entry
// 2; entry 0 is the kernel sequence's flush, 10.8), REQ_RESOURCE compute, the dispatch, a WAIT for entry 1, FLUSH_CACHE2 L2 clean and LSC clean
// (so the CPU and the next job see what the shaders wrote; the flush ID register holds 0, so the flush is never skipped, 10.9), a WAIT for it,
// REQ_RESOURCE 0. One job at a time uses the context's job memory: submit_dispatch() answers Busy while the previous one runs.
//
// Unit decisions: memory whose unmap finds the MMU stuck (9.4) is kept until destroy() (the device's full reset empties the TLBs; destroy() runs after
// it or at the device's end); REQ_RESOURCE around RUN_* (the Commands companion names the instruction and its bits but no source says when it is
// needed: requesting what the stream runs and releasing it at its end is the safe reading).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"
#include "ObjectContainer/Hive.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kContextRingBytes = 16384;
inline constexpr uint64_t kContextArenaBytes = 64 * 1024;     // the descriptors of one job
inline constexpr uint32_t kContextStreamWords = 1024;          // 8 KiB of instructions per job
inline constexpr uint32_t kEndpointScoreboard = 1, kOtherScoreboard = 2;
// REQ_RESOURCE bits (Commands companion).
inline constexpr uint32_t kResourceCompute = 1, kResourceFragment = 2, kResourceTiler = 4, kResourceIdvs = 8;

// Memory of a context: DMA memory mapped at `va` in the context's VM.
struct ContextMemory {
  driver::DmaBuffer buffer;
  uint64_t va = 0;
  uint64_t flags = 0;
  bool stale = false;   // its unmap found the MMU stuck and the device could not take it yet
  ByteView host() const { return buffer.view(); }
  uint64_t bytes() const { return buffer.size(); }
  // Cache maintenance for a GPU that does not snoop the CPU's caches: clean() after the CPU wrote, invalidate() before it reads what the GPU wrote.
  void clean() const { buffer.clean(); }
  void invalidate() const { buffer.invalidate(); }
};

class MaliCsfContext {
 public:
  // `allocator`: where the context's memory comes from (the device's, MaliCsfDeviceConfig::allocator, normally).
  MaliCsfContext(MaliCsfDevice& device, allocators::IAllocator& allocator);
  ~MaliCsfContext() { destroy(); }
  MaliCsfContext(const MaliCsfContext&) = delete;
  MaliCsfContext& operator=(const MaliCsfContext&) = delete;

  // The VM, the group (every shader and tiler core of the GPU, one queue of kContextRingBytes) and the job memory. InvalidArgument when the device
  // is not running, Unsupported for an architecture without the encodings, the device's status otherwise; nothing is left on failure.
  [[nodiscard]] Status create(GroupPriority priority = GroupPriority::Medium);
  // Waits for nothing: the group is destroyed (its jobs end), then the memory and the VM.
  void destroy();
  bool ready() const { return ready_; }
  uint32_t vm() const { return vm_; }
  uint32_t group() const { return group_; }
  const CsEncoding& encoding() const { return encoding_; }
  uint32_t cs_reg_count() const { return cs_reg_count_; }
  MaliCsfDevice& device() const { return device_; }

  // `bytes` (rounded up to pages) of zeroed memory mapped with kMap* flags. InvalidArgument (0 bytes, not ready), OutOfMemory, MmuStuck (the
  // memory is kept until destroy()), the VM's status.
  [[nodiscard]] Status allocate(uint64_t bytes, uint64_t flags, ContextMemory** out);
  // Unmaps and frees (null: nothing). Memory whose unmap found the MMU stuck is kept until destroy().
  void free(ContextMemory* memory);
  uint32_t memory_count() const { return static_cast<uint32_t>(memory_.count()); }
  uint32_t stale_memory_count() const { return stale_count_; }

  // Runs the stream at `stream_va` (64-byte aligned, `bytes` a multiple of 8, in context memory, cleaned to memory by the caller).
  [[nodiscard]] Status submit(uint64_t stream_va, uint32_t bytes, uint64_t* fence);
  // Ok: the job finished. Timeout: it has not yet. Lost: it failed (job_error() says why) or the group is gone.
  [[nodiscard]] Status wait(uint64_t fence, uint64_t timeout_us);
  JobError job_error(uint64_t fence);

  // --- Compute (11, 18 item 10).
  // Encodes `dispatch` into the job memory (with the TLS and WLS memory it needs, grown as needed), submits it. Busy while the previous job of the job
  // memory runs; InvalidArgument / OutOfMemory / Unsupported from encode_compute; the submit's status.
  [[nodiscard]] Status submit_dispatch(const ComputeDispatch& dispatch, uint64_t* fence);
  // submit_dispatch() and wait().
  [[nodiscard]] Status dispatch(const ComputeDispatch& dispatch, uint64_t timeout_us);
  // Where the last job's stream and descriptors are (for tests and dumps).
  const ContextMemory* job_stream() const { return stream_; }
  const ContextMemory* job_arena() const { return arena_; }
  uint32_t job_stream_bytes() const { return stream_bytes_; }

 private:
  [[nodiscard]] Status ensure_scratch(ContextMemory** memory, uint64_t bytes);
  [[nodiscard]] Status job_memory_free();
  void release_memory(ContextMemory* memory);

  MaliCsfDevice& device_;
  allocators::IAllocator& allocator_;
  bool ready_ = false;
  uint32_t vm_ = 0, group_ = 0;
  bool have_vm_ = false, have_group_ = false;
  CsEncoding encoding_;
  uint32_t cs_reg_count_ = 0;
  Hive<ContextMemory> memory_;
  uint32_t stale_count_ = 0;
  ContextMemory* stream_ = nullptr;
  ContextMemory* arena_ = nullptr;
  ContextMemory* tls_ = nullptr;
  ContextMemory* wls_ = nullptr;
  uint32_t stream_bytes_ = 0;
  uint64_t last_job_ = 0;   // the fence of the last job that used the job memory (0: none)
};

}  // namespace hardware::mali_csf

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

// A video engine as the decode sessions see it (docs/Hardware/Nvidia/TuringAndLater.md 13.1 to 13.3, status file item I6): memory the
// engine reaches at a GPU virtual address, and a channel that runs a group of methods to its end. Video channels run only under GSP-RM
// (13.1), so the one implementation is NvTuringGspVideoEngine, a kernel channel of NvTuringGspHost on NVDEC0; the decode sessions are
// written against the interface so that their tests run against an engine model.
//
// Memory: system memory (driver::DmaBuffer, zeroed) mapped into the kernel address space with 4 KiB pages, pitch kind, coherent, at
// an address that is 256-byte aligned and below 2^40 (the 0x4xx NVDEC methods carry address >> 8 in 32 bits, 13.2). A mapping belongs
// to one start of the engine: after the engine was stopped (GSP-RM suspended or unloaded) release() only frees the memory.
//
// run() submits the words as one segment, closed by the kernel's fence (10.10, RELEASE_WFI: the engine is idle when it is written),
// and waits for that fence.
//
// Threading: NvTuringGspVideoEngine serializes every call with its own lock, and start()/stop() take it too, so a session's call on one
// thread and a suspend on another do not overlap. Not for interrupt context.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspHost.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// One block of engine memory: the CPU's view of it and the engine's address.
struct NvTuringVideoMemory {
  driver::DmaBuffer buffer;
  uint64_t va = 0;           // 0: not mapped
  uint64_t generation = 0;   // the engine start the mapping belongs to
  ByteView view() const { return buffer.view(); }
  uint64_t size() const { return buffer.size(); }
};

class INvTuringVideoEngine {
 public:
  // The engine's class (an NVDEC class of 11.1); 0 while the engine is not running.
  virtual uint32_t video_class() const = 0;
  // A new block of at least `bytes`, zeroed and mapped (any earlier contents of `*out` are released first). False when the engine is
  // not running, memory ran out or the address space is full; `*out` is then empty.
  [[nodiscard]] virtual bool allocate(uint64_t bytes, NvTuringVideoMemory* out) = 0;
  // Unmaps (in the start it was mapped in) and frees. Safe on an empty block.
  virtual void release(NvTuringVideoMemory& memory) = 0;
  // Whether the block's mapping belongs to the engine's current start: a session must not hand the engine an address of an earlier
  // one (the space was built again since, and the address may now be another block's).
  [[nodiscard]] virtual bool mapped(const NvTuringVideoMemory& memory) const = 0;
  // Runs `words` and waits up to `timeout_us` for them to finish: Ok, Timeout, Killed (RC on the channel), Unsupported (not running),
  // NoRoom, BadArgument, or what the channel reported.
  [[nodiscard]] virtual NvTuringFifoStatus run(ArrayView<const uint32_t> words, uint64_t timeout_us) = 0;

 protected:
  INvTuringVideoEngine() = default;
  ~INvTuringVideoEngine() = default;
};

// NVDEC0 through GSP-RM.
class NvTuringGspVideoEngine final : public INvTuringVideoEngine {
 public:
  explicit NvTuringGspVideoEngine(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~NvTuringGspVideoEngine() { stop(); }
  NvTuringGspVideoEngine(const NvTuringGspVideoEngine&) = delete;
  NvTuringGspVideoEngine& operator=(const NvTuringGspVideoEngine&) = delete;

  // Creates the NVDEC0 kernel channel on a running host. Ok, or the host's refusal (Unsupported when the GPU has no usable NVDEC).
  [[nodiscard]] NvTuringFifoStatus start(NvTuringGspHost& host);
  // Destroys the channel (before the host stops: GspRm.md 15.1). Blocks that are still allocated stay valid as memory; their mappings
  // went with the start.
  void stop();
  // The host went away without RM (a reset): the channel's memory is the host's to give back; nothing is freed here.
  void abandon();
  bool running() const;

  uint32_t video_class() const override;
  [[nodiscard]] bool allocate(uint64_t bytes, NvTuringVideoMemory* out) override;
  void release(NvTuringVideoMemory& memory) override;
  [[nodiscard]] bool mapped(const NvTuringVideoMemory& memory) const override;
  [[nodiscard]] NvTuringFifoStatus run(ArrayView<const uint32_t> words, uint64_t timeout_us) override;

 private:
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  NvTuringGspHost* host_ = nullptr;
  NvTuringGspChannel* channel_ = nullptr;
  uint32_t class_ = 0;
  uint64_t generation_ = 0;   // the host's start the channel was created in
};

}  // namespace hardware::nv_turing

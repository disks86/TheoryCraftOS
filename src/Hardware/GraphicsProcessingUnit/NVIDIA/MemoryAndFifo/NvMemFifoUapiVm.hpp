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

// The operations of VM_BIND (docs/Hardware/Nvidia/MemoryAndFifo.md 17.4) on a client's address space: MAP of a buffer range, MAP with
// SPARSE (a sparse region, 9.5), UNMAP (inside a sparse region the range becomes sparse again) and UNMAP with SPARSE (the region goes),
// with the document's alignment, range and kernel-range rules and its page-size choice (the buffer's page size when addr, range and
// bo_offset are aligned to it, else the largest smaller size the memory supports and they are aligned to; system memory with 4 KiB pages
// only).
//
// A MAP over mappings that already exist, and an UNMAP that cuts one, replace the covered part: the parts of the old mapping that stay are
// mapped again with the page size their own alignment allows (a big page cannot be cut). Every mapping holds a reference on its buffer
// object, so a GEM handle closed while mapped does not free the memory. Tables for the remaining parts and the new mapping are allocated
// before anything is taken out, so running out of table memory leaves the space as it was.
//
// TLB invalidation after run() is the caller's (nvmf_tlb_invalidate; `changed()` says whether it is needed). Not synchronized: the
// client's VM lock serializes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// The memory of a buffer object, as the GEM layer has it.
struct NvMemFifoUapiVmBuffer {
  uint64_t object = 0;                      // a stable id of the object (not the per-file GEM handle)
  uint64_t size = 0;
  uint8_t page_shift = 12;                  // the buffer's GPU page size (GEM_NEW)
  uint8_t kind = 0;                         // the buffer's kind (GEM_NEW tile_flags)
  uint8_t nv50_comp = 0;
  bool tags = false;                        // compression tags back the buffer from comptag_first
  uint32_t comptag_first = 0;
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;
  uint64_t physical = 0;                    // a physically contiguous buffer: the address of its first byte
  ArrayView<const uint64_t> chunks;         // or: the address of each 2^chunk_shift-byte chunk, in order
  uint8_t chunk_shift = 12;
};

class INvMemFifoUapiVmBuffers {
 public:
  // The object behind one of the client's GEM handles.
  virtual Optional<NvMemFifoUapiVmBuffer> lookup(uint32_t handle) = 0;
  // An object by its id while this space holds a reference on it.
  virtual Optional<NvMemFifoUapiVmBuffer> object(uint64_t object) = 0;
  virtual void reference(uint64_t object) = 0;
  virtual void release(uint64_t object) = 0;

 protected:
  constexpr INvMemFifoUapiVmBuffers() = default;
  ~INvMemFifoUapiVmBuffers() = default;
};

class NvMemFifoUapiVm {
 public:
  struct Mapping {
    uint64_t va = 0;
    uint64_t bytes = 0;
    uint64_t bo_offset = 0;
    uint64_t object = 0;
    uint8_t page_shift = 12;
  };

  // `space` covers the client's VA space and is initialized by the caller; `cpu_page_bytes` is the CPU page size (a power of two, 4 KiB
  // or more). `big_page_bytes` as for nvmf_uapi_page_caps.
  NvMemFifoUapiVm(const NvMemFifoChip& chip, allocators::IAllocator& allocator, NvMemFifoAddressSpace& space,
                  const NvMemFifoUapiClient& client, INvMemFifoUapiVmBuffers& buffers, uint64_t cpu_page_bytes);
  ~NvMemFifoUapiVm();
  NvMemFifoUapiVm(const NvMemFifoUapiVm&) = delete;
  NvMemFifoUapiVm& operator=(const NvMemFifoUapiVm&) = delete;

  // One operation's own rules: Enosys unless the client chose VM_BIND; Einval for an unknown op or flag, a pad that is not 0, a range not
  // aligned to the CPU page size, empty, outside the VA space or touching the kernel range, a bo_offset or range outside the buffer, or
  // a sparse MAP that names a buffer; Enoent for an unknown handle.
  [[nodiscard]] NvMemFifoErrno check(const NvMemFifoUapiVmBindOp& op);
  // Checks every operation, then runs them in order. An operation that fails at run time (Enomem for table memory, Einval for a sparse
  // region that does not exist, overlaps another or is not big-page aligned, or on a chip without sparse entries) ends the call with the
  // earlier operations done.
  [[nodiscard]] NvMemFifoErrno run(ArrayView<const NvMemFifoUapiVmBindOp> ops);
  // Takes every mapping and sparse region out (the client closes its file).
  void clear();

  bool changed() const { return changed_; }
  void reset_changed() { changed_ = false; }
  uint64_t mapping_count() const { return mappings_.count(); }
  uint64_t sparse_count() const { return sparse_.count(); }
  const Mapping* mapping(uint64_t index) const { return mappings_.get(index); }
  // The page size the document's rule chooses for a range of a buffer; 0 when none fits.
  uint8_t choose_page_shift(const NvMemFifoUapiVmBuffer& buffer, uint64_t va, uint64_t bytes, uint64_t bo_offset) const;

 private:
  struct Piece {
    uint64_t va = 0;
    uint64_t bytes = 0;
    uint64_t bo_offset = 0;
    uint8_t page_shift = 0;
  };
  [[nodiscard]] NvMemFifoErrno run_one(const NvMemFifoUapiVmBindOp& op);
  [[nodiscard]] NvMemFifoErrno replace(uint64_t va, uint64_t bytes, const NvMemFifoUapiVmBuffer* buffer, uint64_t bo_offset);
  [[nodiscard]] NvMemFifoErrno map_piece(const NvMemFifoUapiVmBuffer& buffer, const Piece& piece);
  [[nodiscard]] NvMemFifoErrno prepare(const Piece& piece);
  [[nodiscard]] bool insert(const Mapping& mapping);
  uint64_t first_ending_after(uint64_t va) const;

  NvMemFifoChip chip_;
  NvMemFifoAddressSpace& space_;
  const NvMemFifoUapiClient& client_;
  INvMemFifoUapiVmBuffers& buffers_;
  uint64_t cpu_page_ = 4096;
  struct Region {
    uint64_t va = 0;
    uint64_t bytes = 0;
  };
  List<Mapping> mappings_;   // sorted by va, never overlapping
  List<Region> sparse_;      // the sparse regions this client made
  bool changed_ = false;
};

}  // namespace hardware::nv_memfifo

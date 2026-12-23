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

// One GPU context's virtual address space (docs/Hardware/Arm/MaliBifrost.md section 9 "GPU virtual address space layout", "Growable heap"): its page
// tables in the Mali LPAE or the AArch64 4K format, the placement of buffers, the buffers themselves, and the tiler heaps that are backed 2 MiB at a time
// when the GPU faults on them.
//
//   MaliBifrostVm vm(allocator, config);
//   if (!vm.initialize()) ...
//   MaliBifrostBuffer* buffer = nullptr;
//   VmRange changed;
//   if (vm.create_buffer(64 * 1024, bo_flag::kNoExec, &buffer, &changed) != VmError::None) ...
//   ... flush `changed` if the context owns an address space (MaliBifrostAddressSpaces::flush) ...
//
// Layout (the Linux policy of 32 MiB to 4 GiB, with the executable zone of kbase): executable buffers go to [32 MiB, 512 MiB), aligned to their own
// size rounded up to a power of two and at most 16 MiB, so that none crosses a 16 MiB boundary (the 24-bit shader program counter) and the zone keeps far
// from every 4 GiB boundary; every other buffer goes to [512 MiB, 4 GiB), aligned to 2 MiB from 2 MiB up so that blocks can map it.
//
// Not synchronized: the device's lock is held around every call. map() allocates, so never in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostMmu.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::mali_bifrost {

// Buffer flags (the panfrost CREATE_BO flags of section 17).
namespace bo_flag {
inline constexpr uint32_t kNoExec = 1u << 0;   // not executable
inline constexpr uint32_t kHeap = 1u << 1;     // a growable heap: needs kNoExec, forbids kWbMmap, backed on GPU faults, never CPU-mapped
inline constexpr uint32_t kWbMmap = 1u << 2;   // the CPU maps it write-back (else write-combined without IO coherency)
inline constexpr uint32_t kAll = kNoExec | kHeap | kWbMmap;
}  // namespace bo_flag

namespace vm_layout {
inline constexpr uint64_t kMiB = uint64_t{1} << 20, kGiB = uint64_t{1} << 30;
inline constexpr uint64_t kStart = 32 * kMiB, kEnd = 4 * kGiB;
inline constexpr uint64_t kExecStart = kStart, kExecEnd = 512 * kMiB;
inline constexpr uint64_t kDataStart = kExecEnd, kDataEnd = kEnd;
inline constexpr uint64_t kExecMaxBytes = 16 * kMiB;      // the 24-bit program counter
inline constexpr uint64_t kHeapChunkBytes = 2 * kMiB;     // a heap grows by this much per fault
inline constexpr uint64_t kBlockAlignFrom = 2 * kMiB;     // non-executable buffers from this size are 2 MiB aligned
}  // namespace vm_layout

// The executable-placement rule of section 9 (Linux and kbase): no crossing of a 16 MiB or a 4 GiB boundary, no start or end exactly on a 4 GiB
// boundary, and no start 16 MiB or less below one.
[[nodiscard]] bool exec_placement_ok(uint64_t start, uint64_t bytes);

enum class PageFormat : uint8_t { MaliLpae, Aarch64 };

struct VmConfig {
  PageFormat format = PageFormat::MaliLpae;
  bool coherent = false;       // the page-table walk is IO-coherent (dma-coherent and a protocol other than NONE)
  uint32_t va_bits = 48;       // MMU_FEATURES[7:0]
  uint32_t pa_bits = 40;       // MMU_FEATURES[15:8]: physical addresses at or above 2^pa_bits are refused (and above the format's limit)
};

enum class VmError : uint8_t {
  None,
  NotReady,           // initialize() did not run or failed
  BadFlags,           // unknown flags, a heap without kNoExec or with kWbMmap
  BadSize,            // 0, or an executable buffer above 16 MiB
  OutOfMemory,
  OutOfAddressSpace,
  AddressTooWide,     // the memory lies above what the GPU's physical address bits (or the table format) reach
};
const char* vm_error_name(VmError error);

// A range whose translations changed (to be flushed with LOCK + FLUSH_PT). Empty: nothing changed.
struct VmRange {
  uint64_t start = 0, bytes = 0;
  bool empty() const { return bytes == 0; }
};

// A buffer of a context. Made and destroyed by its MaliBifrostVm, which owns it.
struct MaliBifrostBuffer {
  explicit MaliBifrostBuffer(allocators::IAllocator& allocator) : chunks(allocator) {}
  uint64_t gpu_va = 0;
  uint64_t bytes = 0;          // the mapped size (4 KiB multiple; a heap's is a 2 MiB multiple)
  uint32_t flags = 0;
  driver::DmaBuffer memory;    // the memory of an ordinary buffer
  List<driver::DmaBuffer> chunks;   // a heap's: chunk i backs [gpu_va + i * 2 MiB, ...); an invalid one is not backed yet
  bool heap() const { return (flags & bo_flag::kHeap) != 0; }
  bool executable() const { return (flags & bo_flag::kNoExec) == 0; }
  ByteView view() const { return memory.view(); }
  uint64_t backed_chunks() const;
};

class MaliBifrostVm {
 public:
  MaliBifrostVm(allocators::IAllocator& allocator, const VmConfig& config);
  ~MaliBifrostVm() { shutdown(); }
  MaliBifrostVm(const MaliBifrostVm&) = delete;
  MaliBifrostVm& operator=(const MaliBifrostVm&) = delete;

  // The empty root table and the two placement zones. False: out of memory.
  [[nodiscard]] bool initialize();
  // Frees every buffer and table. The GPU must not walk them any more (the context owns no address space).
  void shutdown();
  bool ready() const { return tables_.ready(); }
  const VmConfig& config() const { return config_; }

  // A zeroed buffer of `bytes` (rounded up to 4 KiB, a heap to 2 MiB), placed by the rules above and mapped read, write, cached (and executable unless
  // kNoExec). A heap is placed but not backed. `changed` is the range to flush. Nothing is left allocated on failure.
  [[nodiscard]] VmError create_buffer(uint64_t bytes, uint32_t flags, MaliBifrostBuffer** out, VmRange* changed);
  // Unmaps and frees it (heap chunks never backed are passed over). `changed` is the range to flush.
  void destroy_buffer(MaliBifrostBuffer* buffer, VmRange* changed);
  bool owns(const MaliBifrostBuffer* buffer) const { return buffer && buffers_.contains(buffer); }
  uint64_t buffer_count() const { return buffers_.count(); }
  // Calls f(MaliBifrostBuffer&) for every buffer (the crash dump).
  template <class F>
  void for_each_buffer(F&& f) {
    for (MaliBifrostBuffer& buffer : buffers_) f(buffer);
  }
  // The buffer whose range holds `address`, or nullptr.
  MaliBifrostBuffer* find(uint64_t address);

  enum class Grow : uint8_t {
    Grown,          // a new 2 MiB chunk is mapped; `changed` holds it
    AlreadyBacked,  // a second fault on a chunk that is mapped: nothing to do
    NotHeap,        // the address is in no heap (the fault is fatal)
    OutOfMemory,
  };
  // Section 9 "Growable heap" step 2 for a translation fault at `address`.
  [[nodiscard]] Grow grow_heap(uint64_t address, VmRange* changed);

  // TRANSTAB, MEMATTR and TRANSCFG for an address space that runs this context.
  AsSetup setup() const;
  Optional<uint64_t> translate(uint64_t address) const { return tables_.translate(address); }
  uint64_t table_count() const { return tables_.table_count(); }

  // The address space the context owns, -1 if none (MaliBifrostAddressSpaces keeps it).
  int32_t bound_as = -1;
  // Faults that were fatal for this context (section 9 step 3), and the last one.
  uint32_t fatal_faults = 0;
  uint32_t last_fault_status = 0;
  uint64_t last_fault_address = 0;
  uint32_t heap_growths = 0;

 private:
  [[nodiscard]] VmError place(uint64_t bytes, uint32_t flags, uint64_t* va);
  void release_place(uint64_t va, bool executable);
  // Maps [va, va + bytes) to [pa, ...) with 2 MiB blocks where both are aligned to them and 4 KiB pages elsewhere.
  [[nodiscard]] VmError map(uint64_t va, uint64_t pa, uint64_t bytes, uint64_t flags);
  [[nodiscard]] bool physical_ok(uint64_t pa, uint64_t bytes) const;

  allocators::IAllocator& allocator_;
  VmConfig config_;
  MaliLpaeFormat lpae_;
  MaliAarch64Format aarch64_;
  driver::PageTableBuilder tables_;
  RangeAllocator<256> exec_space_;
  RangeAllocator<1024> data_space_;
  Hive<MaliBifrostBuffer> buffers_;
  bool zones_ready_ = false;
};

}  // namespace hardware::mali_bifrost

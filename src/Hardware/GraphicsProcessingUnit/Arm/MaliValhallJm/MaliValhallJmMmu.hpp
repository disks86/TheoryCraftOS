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

// The MMU of a Mali Valhall JM GPU (docs/Hardware/Arm/MaliValhallJm.md section 9, registers 5.3): the two page-table formats, one GPU virtual
// address space per context (MaliValhallJmVm: tables, VA placement, heap buffers that grow on faults), and the hardware address spaces
// (MaliValhallJmMmu: assignment with LRU stealing, the lock/flush/update sequences, the `mmu` interrupt and the fault loop).
//
//   MaliValhallJmMmu mmu(registers, time, properties.as_present_mask, settings);
//   MaliValhallJmVm vm(allocator, mmu);
//   if (!vm.initialize()) ...
//   uint64_t va = 0;
//   if (vm.map(buffer.bus(), buffer.size(), kMapRead | kMapWrite, &va) != MapError::None) ...
//   const Optional<uint32_t> as = mmu.acquire(vm);          // before a job of the context runs: its AS number goes into JS_CONFIG_NEXT
//   ... the job runs ...
//   mmu.release(*as);
//
// Lock order: the MMU's fault mutex, then a VM's mutex, then the MMU's mutex. MaliValhallJmVm::map/unmap take the VM's mutex and then (for the
// flush) the MMU's; process_faults() holds the fault mutex throughout and calls into a VM with the MMU's mutex released. handle_interrupt() is the fast
// routine: registers and atomics only.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::mali_valhall_jm {

inline constexpr uint32_t kMaxAddressSpaces = 16;
inline constexpr uint64_t kAsPollUs = 10, kAsTimeoutUs = 100'000;   // AS_ACTIVE (9.3)
inline constexpr uint64_t kPageBytes = 4096, kBlockBytes = uint64_t{2} << 20;
inline constexpr uint64_t kVaStart = uint64_t{32} << 20;           // the first 32 MiB are never handed out (9.4)
inline constexpr uint64_t kExecutableWindow = uint64_t{16} << 20;   // the shader PC increments only its low 24 bits
inline constexpr uint64_t kFourGiB = uint64_t{1} << 32;

// AS_STATUS bit 0, MMU_IRQ bits, AS_TRANSCFG ADRMODE values, the LPAE TRANSTAB mode bits.
inline constexpr uint32_t kAsStatusActive = 1u << 0;
inline constexpr uint64_t kAdrmodeLegacy = 0, kAdrmodeUnmapped = 1, kAdrmodeIdentity = 2, kAdrmodeAarch64_4k = 6, kAdrmodeAarch64_64k = 8;
inline constexpr uint64_t kLpaeTranstabTableMode = 3, kLpaeTranstabReadInner = 1u << 2, kLpaeTranstabShareOuter = 1u << 4;
// MEMATTR of the Mali LPAE format (9.2): index 0 = 0x88, index 1 = 0x8D (normal cached memory), index 2 = 0x88.
inline constexpr uint64_t kLpaeMemattr = 0x0000000000888D88ULL;
inline constexpr uint32_t kLpaeAttrCached = 1, kLpaeAttrUncached = 0;
// The host MAIR the AArch64 MEMATTR is derived from (MaliValhallCsf.md 9.1): 0 normal non-cacheable, 1 write-back RW-allocate, 2 device, 3
// write-back outer / non-cacheable inner.
inline constexpr uint64_t kHostMair = 0x00000000F404FF44ULL;
inline constexpr uint32_t kAarch64AttrCached = 1, kAarch64AttrUncached = 0;

// What a mapping allows (the unit's own flags, turned into PTE bits by the format).
inline constexpr uint64_t kMapRead = 1u << 0, kMapWrite = 1u << 1, kMapExecute = 1u << 2, kMapUncached = 1u << 3;

enum class PageTableKind : uint8_t {
  MaliLpae,   // ADRMODE 0: the default for G57/G68 in Linux
  Aarch64,    // ADRMODE 6: forced on MT8188, MT8192, MT8370 (FORCE_AARCH64_PGTABLE), kbase's only format
};

// MEMATTR from a MAIR value (9.2, AArch64): per byte, outer = bits 7:4, inner = bits 3:0.
uint64_t aarch64_memattr(uint64_t mair, bool coherent);

// AS_LOCKADDR for the range [start, end) (9.3): width = max(fls64(start ^ (end - 1)), 15) - 1, base = start with bits width-1..0 cleared.
uint64_t lock_region(uint64_t start, uint64_t end);

// How a format encodes PTEs (9.2). Four levels of 512 eight-byte entries, 4 KiB pages, 2 MiB blocks at level 2. Every entry written is cleaned to
// memory: the GPU's walker does not snoop the CPU's caches on a non-coherent system (and the clean is harmless on a coherent one).
class MaliValhallJmPageFormat final : public driver::IPageTableFormat {
 public:
  MaliValhallJmPageFormat(PageTableKind kind, bool coherent) : kind_(kind), coherent_(coherent) {}
  static driver::PageTableShape shape();
  PageTableKind kind() const { return kind_; }
  bool coherent() const { return coherent_; }
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;

 private:
  PageTableKind kind_;
  bool coherent_;
};

// What a hardware address space is programmed with.
struct AsSettings {
  uint64_t transtab = 0, memattr = 0, transcfg = 0;
};

// The device-wide MMU parameters.
struct MmuSettings {
  PageTableKind kind = PageTableKind::MaliLpae;
  bool coherent = false;    // the selected coherency is not "none"
  uint32_t va_bits = 48;    // MMU_FEATURES[7:0] (at most 48 here: four levels of 9 bits on 4 KiB pages)
  uint32_t pa_bits = 40;    // MMU_FEATURES[15:8]
  uint32_t as_present = 0;  // AS_PRESENT
};

enum class MapError : uint8_t {
  None,
  BadArguments,     // empty, not page-aligned, executable above 16 MiB, a heap that is executable, beyond the physical address bits
  NoAddressSpace,   // no VA range left that the placement rules allow
  OutOfMemory,      // a page table or a record could not be allocated
  NotReady,         // initialize() was not called or failed
};
const char* map_error_name(MapError error);

class MaliValhallJmMmu;

// One GPU context's virtual address space.
class MaliValhallJmVm {
 public:
  static constexpr uint32_t kMaxMappings = 1024;

  MaliValhallJmVm(allocators::IAllocator& allocator, MaliValhallJmMmu& mmu);
  ~MaliValhallJmVm();   // takes the VM off its hardware address space (any job still running in it faults), frees the tables and the heap memory
  MaliValhallJmVm(const MaliValhallJmVm&) = delete;
  MaliValhallJmVm& operator=(const MaliValhallJmVm&) = delete;

  // Allocates the root table. False: out of memory, or fewer than 33 VA bits (no room for the data window above 4 GiB).
  [[nodiscard]] bool initialize();
  bool ready() const;
  // What a hardware AS is programmed with for this VM (9.2).
  AsSettings settings() const;
  uint64_t va_end() const { return va_end_; }

  // Maps [physical, physical + bytes) at an address the placement rules of 9.4 choose. `physical` page-aligned, `bytes` rounded up to pages.
  // Executable mappings (at most 16 MiB) are aligned to their size rounded up to a power of two, so none crosses a 16 MiB boundary, and come from the
  // window [32 MiB, 4 GiB - 16 MiB): none starts or ends on a 4 GiB boundary or crosses one, and every shader shares the upper 32 address bits that a
  // blend shader's PC takes from its caller (11.7). Everything else comes from [4 GiB, end of the VA space); 2 MiB or more is 2 MiB aligned and uses
  // 2 MiB blocks where the physical address allows. The hardware AS (if this VM has one) is flushed with FLUSH_PT.
  [[nodiscard]] MapError map(uint64_t physical, uint64_t bytes, uint64_t flags, uint64_t* va);
  // Maps [physical, physical + bytes) at the fixed address `va` (section 8: the payloads of the TTRX_3485 workaround blob). Page-aligned; the range
  // must not overlap another mapping and must lie below 32 MiB (never handed out), inside the executable window or inside the data window. Its VA
  // stays reserved for the life of the VM even after unmap(). BadArguments: misaligned, overlapping, outside the VA space, or across two windows.
  [[nodiscard]] MapError map_fixed(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags);
  // A heap buffer (9.4): rounded up to 2 MiB, 2 MiB aligned, mapped with no pages; grow_heap() maps 2 MiB at a time on translation faults.
  [[nodiscard]] MapError map_heap(uint64_t bytes, uint64_t* va);
  // Takes out a mapping that map() or map_heap() returned (its heap memory is freed); the hardware AS is flushed with FLUSH_MEM. False: no mapping
  // starts at `va`.
  [[nodiscard]] bool unmap(uint64_t va);
  Optional<uint64_t> translate(uint64_t va) const;
  uint32_t mapping_count() const;
  uint64_t heap_bytes_backed() const;

  enum class Grow : uint8_t {
    Grown,          // the 2 MiB chunk around the address is mapped now
    AlreadyMapped,  // it was mapped already (another fault got there first)
    NotHeap,        // the address is not inside a heap buffer: a real fault
    OutOfMemory,
  };
  // The fault path of 9.5 step 3. Flushes the hardware AS with FLUSH_PT after growing.
  [[nodiscard]] Grow grow_heap(uint64_t address);

 private:
  friend class MaliValhallJmMmu;
  struct Mapping {
    uint64_t va = 0, bytes = 0, flags = 0;
    bool heap = false;
    bool fixed = false;   // map_fixed(): its VA is reserved, not allocated
  };
  struct HeapChunk {
    uint64_t va = 0;
    driver::DmaBuffer memory;
  };
  [[nodiscard]] driver::PageTableBuilder::Result map_pages(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags);
  const Mapping* find(uint64_t va) const;

  allocators::IAllocator& allocator_;
  MaliValhallJmMmu& mmu_;
  MaliValhallJmPageFormat format_;
  driver::PageTableBuilder builder_;
  RangeAllocator<kMaxMappings> code_ranges_;   // executable mappings: [32 MiB, 4 GiB - 16 MiB)
  RangeAllocator<kMaxMappings> data_ranges_;   // the rest: [4 GiB, va_end_)
  List<Mapping> mappings_;
  List<HeapChunk> chunks_;
  uint64_t va_end_ = 0;
  uint32_t pa_bits_ = 40;
  mutable kernel::Mutex mutex_;
};

// A fault the loop of 9.5 did not resolve by growing a heap.
struct MmuFault {
  uint32_t as = 0;
  uint32_t status = 0;      // AS_FAULTSTATUS
  uint64_t address = 0;     // AS_FAULTADDRESS
  bool bus_fault = false;   // the bus-fault bit (16 + n) was set
  bool valid = false;
  // 15.7 PROTECTED_DEBUG_MODE: taken in protected mode (GPU_STATUS bit 7); the address is usable only with GPU_STATUS bit 8 (debug enabled). A fault
  // without a usable address is never answered by growing a heap.
  bool in_protected_mode = false;
  bool address_valid = true;
};

class MaliValhallJmMmu {
 public:
  MaliValhallJmMmu(driver::IRegisterSpace& registers, driver::ITimeSource& time, const MmuSettings& settings);
  MaliValhallJmMmu(const MaliValhallJmMmu&) = delete;
  MaliValhallJmMmu& operator=(const MaliValhallJmMmu&) = delete;

  const MmuSettings& settings() const { return settings_; }

  // 9.1: the AS of `vm` for a job, its user count raised: the one it holds, a free one, or the least recently used idle one (disabled and given
  // over). The AS is enabled (9.3) when it is newly assigned or was faulty. Empty: every AS is busy (an ordinary outcome: try again later), or an AS
  // command timed out (reset_needed() then says so).
  [[nodiscard]] Optional<uint32_t> acquire(MaliValhallJmVm& vm);
  // The job that acquired `as` has ended.
  void release(uint32_t as);
  // The AS `vm` holds, if any (no user count is taken).
  Optional<uint32_t> address_space_of(const MaliValhallJmVm& vm) const;
  uint32_t users(uint32_t as) const;
  bool faulty(uint32_t as) const;

  // 7.6 step 3: every assignment forgotten, MMU_IRQ_CLEAR and MMU_IRQ_MASK all ones. After a GPU reset (which has disabled every AS).
  void reset();
  // An AS command timed out: the GPU needs a reset (9.3).
  bool reset_needed() const { return __atomic_load_n(&reset_needed_, __ATOMIC_ACQUIRE); }
  void clear_reset_needed() { __atomic_store_n(&reset_needed_, false, __ATOMIC_RELEASE); }

  // The fast routine of the `mmu` line: reads MMU_IRQ_STATUS; 0 or all-ones (no power) is not ours. Otherwise masks the line and signals the
  // deferred work given to set_work() (or leaves it for process_faults() from a poll).
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<MaliValhallJmMmu*>(context)->handle_interrupt(); }
  void set_work(driver::DeferredWork* work) { work_ = work; }
  void set_powered(bool powered) { __atomic_store_n(&powered_, powered, __ATOMIC_RELEASE); }
  // Runtime suspend (15.2): the line ignored, a running deferred part waited for, MMU_IRQ_MASK = 0. set_powered(true) and reset() undo it.
  void quiesce();
  // The thread half (9.5): the fault loop, heap growth, the faulty address spaces disabled, the mask written again. May allocate (heap growth).
  void process_faults();
  uint32_t fault_count() const { return __atomic_load_n(&faults_, __ATOMIC_ACQUIRE) / 2; }
  MmuFault last_fault() const;
  uint32_t heap_growths() const { return __atomic_load_n(&growths_, __ATOMIC_ACQUIRE); }

 private:
  friend class MaliValhallJmVm;
  struct Slot {
    MaliValhallJmVm* vm = nullptr;
    uint32_t users = 0;
    uint64_t used = 0;     // LRU stamp
    bool faulty = false;
  };
  // Called by a VM with its own mutex held, after it changed [va, va + bytes): FLUSH_MEM when pages went away, FLUSH_PT otherwise.
  void flush_range(const MaliValhallJmVm& vm, uint64_t va, uint64_t bytes, bool removed);
  // Takes `vm` off its AS (disable sequence); waits for a fault being handled on it to finish.
  void detach(const MaliValhallJmVm& vm);

  // The AS sequences of 9.3, with mutex_ held. False: AS_ACTIVE did not clear (reset_needed_ is set).
  [[nodiscard]] bool wait_ready(uint32_t as);
  [[nodiscard]] bool command(uint32_t as, uint32_t value);
  [[nodiscard]] bool lock(uint32_t as, uint64_t start, uint64_t end);
  [[nodiscard]] bool flush(uint32_t as, uint64_t start, uint64_t end, bool memory);
  [[nodiscard]] bool program(uint32_t as, const AsSettings& settings);
  [[nodiscard]] bool enable(uint32_t as, const AsSettings& settings) { return program(as, settings); }
  [[nodiscard]] bool disable(uint32_t as);
  void record_fault(const MmuFault& fault);
  uint32_t faulty_mask() const;

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  MmuSettings settings_;
  Slot slots_[kMaxAddressSpaces];
  uint64_t stamp_ = 0;
  mutable kernel::Mutex mutex_;    // slots_ and every AS command
  kernel::Mutex fault_mutex_;      // process_faults() and detach()
  driver::DeferredWork* work_ = nullptr;
  bool powered_ = false;
  bool reset_needed_ = false;
  uint32_t faults_ = 0;            // seqlock count of the record below: two per fault
  uint32_t growths_ = 0;
  uint64_t fault_word0_ = 0;       // as | status << 32
  uint64_t fault_address_ = 0;
  uint32_t fault_flags_ = 0;       // bit 0 valid, bit 1 bus fault
};

}  // namespace hardware::mali_valhall_jm

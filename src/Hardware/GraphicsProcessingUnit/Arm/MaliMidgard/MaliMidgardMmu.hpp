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

// The Midgard MMU (docs/Hardware/Arm/MaliMidgard.md section 9): the Mali LPAE page-table format, the address-space command sequences, and one
// GPU address space (a context's page table with the allocator of its GPU addresses).
//
//   MaliMidgardAddressSpace space(allocator);
//   if (!space.initialize(coherent, pa_bits)) ...                  // the level-0 table
//   uint64_t va = 0;
//   if (space.map(buffer.bus(), buffer.size(), {}, &va) != MapStatus::kOk) ...    // read/write, no execute, at a placement of its choosing
//   MaliMidgardMmuHardware mmu(registers, time);
//   if (mmu.enable(as, space.transtab(), MaliMidgardMmuHardware::kMemattr) != AsStatus::kOk) ... // bind (9.4)
//
// Who serializes what: MaliMidgardMmuHardware's command sequence on one AS is one unit (6, "Locking"): its owner (the device's MMU lock) holds
// a lock around every call. MaliMidgardAddressSpace is not synchronized either: the context that owns it serializes map and unmap (map
// allocates: never from an interrupt routine). After a map or unmap of a bound address space it calls the IAddressSpaceFlush it was given, which
// issues FLUSH_PT under the MMU lock while the GPU is powered.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::mali_midgard {

// --- Entry bits (9.2).
namespace pte {
inline constexpr uint64_t kTypeMask = 0x3;
inline constexpr uint64_t kTypeTable = 0x3;          // levels 0 to 2
inline constexpr uint64_t kTypeLeaf = 0x1;           // a block at levels 1 to 2, a page at level 3 (0b01 at every level in the Mali format)
inline constexpr uint64_t kAttrIndexShift = 2;       // [4:2] index into AS_MEMATTR
inline constexpr uint64_t kAttrNonCacheable = 0u << kAttrIndexShift, kAttrCacheable = 1u << kAttrIndexShift, kAttrDevice = 2u << kAttrIndexShift;
inline constexpr uint64_t kRead = 1u << 6, kWrite = 1u << 7;
inline constexpr uint64_t kShareOuter = 2u << 8;     // [9:8] = 0b10 always
inline constexpr uint64_t kExecuteNever = uint64_t{3} << 53;
inline constexpr uint64_t kAddressMask = 0x000000FFFFFFF000ull;   // [39:12]
// What the reference writes for an ordinary buffer: readable, writable, cacheable, outer shareable (with the type bit: PA | 0x2C5).
inline constexpr uint64_t kReadWrite = kRead | kWrite | kAttrCacheable | kShareOuter;
static_assert((kReadWrite | kTypeLeaf) == 0x2C5);
// The flags map() may be given; anything else in the low or high bits is refused.
inline constexpr uint64_t kAllowedFlags = kRead | kWrite | (uint64_t{7} << kAttrIndexShift) | (uint64_t{3} << 8) | kExecuteNever;
}  // namespace pte

// The Mali LPAE format for driver::PageTableBuilder: four levels of 512 64-bit entries, 4 KiB pages at level 3, 2 MiB blocks at level 2 (1 GiB
// blocks at level 1 are refused: no source says the walker takes them, 9.2). When the integration is not coherent every entry written is cleaned
// to memory before the GPU may walk it.
class MaliMidgardPageFormat final : public driver::IPageTableFormat {
 public:
  static driver::PageTableShape shape() {
    driver::PageTableShape s;
    s.levels = 4;
    for (uint32_t i = 0; i < 4; ++i) s.index_bits[i] = 9;
    s.page_shift = 12;
    s.entry_bytes = 8;
    return s;
  }
  explicit MaliMidgardPageFormat(bool coherent = false) : coherent_(coherent) {}
  void set_coherent(bool coherent) { coherent_ = coherent; }
  uint64_t table_entry(uint64_t table_bus_address, uint32_t) const override { return (table_bus_address & pte::kAddressMask) | pte::kTypeTable; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override {
    return (physical & pte::kAddressMask) | (flags & pte::kAllowedFlags) | pte::kTypeLeaf;
  }
  bool present(uint64_t entry, uint32_t level) const override {
    const uint64_t type = entry & pte::kTypeMask;
    return type == pte::kTypeLeaf || (type == pte::kTypeTable && level < 3);
  }
  bool is_block(uint64_t entry, uint32_t) const override { return (entry & pte::kTypeMask) == pte::kTypeLeaf; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & pte::kAddressMask; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & pte::kAddressMask; }
  void entries_written(ConstByteView entries, bool) const override {
    if (!coherent_) driver::dma_clean(entries);
  }

 private:
  bool coherent_;
};

// --- AS_LOCKADDR (9.3, 9.4): the smallest naturally aligned power-of-two region of at least 32 KiB that covers [first, last].
// width = max(fls64(first XOR last), 15) - 1; the value is (first AND NOT(2^width - 1)) OR width, the region 2^(width + 1) bytes.
constexpr uint64_t lock_region(uint64_t first, uint64_t last) {
  const uint64_t differ = first ^ last;
  const uint32_t fls = differ == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(differ));
  const uint32_t width = (fls > 15 ? fls : 15) - 1;
  const uint64_t base = width >= 63 ? 0 : first & ~((uint64_t{1} << width) - 1);
  return base | width;
}
static_assert(lock_region(0, ~uint64_t{0}) == 63);
static_assert(lock_region(0x1000, 0x1FFF) == 14);   // the 32 KiB minimum
static_assert(lock_region(0x0200'0000, 0x0220'0000 - 1) == (0x0200'0000 | 20));   // a 2 MiB region

enum class AsStatus : uint8_t {
  kOk,
  kTimeout,      // AS_STATUS stayed active for 100 ms: the GPU is hung, a full reset is due
  kNoSuchAs,     // the AS is not in AS_PRESENT
};

// The address-space registers of the GPU (9.3, 9.4).
class MaliMidgardMmuHardware {
 public:
  static constexpr uint64_t kWaitStepUs = 10, kWaitLimitUs = 100'000;
  static constexpr uint64_t kMemattr = 0x0000'0000'0088'8D88ull;   // mainline's AS_MEMATTR: 0 non-cacheable, 1 write-allocate, 2 device
  static constexpr uint64_t kTranstabReadInner = 1u << 2, kTranstabModeTable = 3, kTranstabShareOuter = 1u << 4;

  MaliMidgardMmuHardware(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  void set_present(uint32_t as_present) { as_present_ = as_present; }
  uint32_t present() const { return as_present_; }

  // AS_TRANSTAB for a level-0 table: READ_INNER, ADRMODE table, SHARE_OUTER when the walks are coherent.
  static uint64_t transtab(uint64_t root, bool coherent) {
    return (root & ~uint64_t{0xFFF}) | kTranstabReadInner | kTranstabModeTable | (coherent ? kTranstabShareOuter : 0);
  }

  // The pattern of 9.4: wait for AS_ACTIVE to clear, lock [first, last] (every command but UNLOCK), the command, wait again.
  [[nodiscard]] AsStatus command(uint32_t as, uint32_t command, uint64_t first, uint64_t last);
  // Waits until AS_STATUS bit 0 reads 0 (10 us steps, 100 ms).
  [[nodiscard]] AsStatus wait_idle(uint32_t as);
  // Binds a page table: FLUSH_MEM over everything, TRANSTAB and MEMATTR (LO then HI), UPDATE. AS_TRANSCFG is not written on Midgard.
  [[nodiscard]] AsStatus enable(uint32_t as, uint64_t transtab_value, uint64_t memattr = kMemattr);
  // FLUSH_MEM over everything, TRANSTAB = 0 (unmapped: every access faults), MEMATTR = 0, UPDATE.
  [[nodiscard]] AsStatus disable(uint32_t as);
  // FLUSH_PT over [va, va + bytes): after page-table entries of a bound AS changed.
  [[nodiscard]] AsStatus flush_range(uint32_t as, uint64_t va, uint64_t bytes);
  // UNLOCK of the region last locked (errata workarounds, MMU fault paths).
  [[nodiscard]] AsStatus unlock(uint32_t as);
  // Erratum 9630 (T600 r0p0_15dev0, kbase): after every lock-and-flush command (FLUSH_PT, FLUSH_MEM) issue UNLOCK twice, so the MMU and the
  // uTLBs re-read the updated entries.
  void set_unlock_after_flush(bool on) { unlock_after_flush_ = on; }
  bool unlock_after_flush() const { return unlock_after_flush_; }

 private:
  bool exists(uint32_t as) const { return as < 8 && ((as_present_ >> as) & 1) != 0; }
  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  uint32_t as_present_ = 0xFF;
  bool unlock_after_flush_ = false;
};

class MaliMidgardAddressSpace;

// Called after page-table entries of an address space changed, with the range: the device issues FLUSH_PT on the AS the space is bound to, if
// it is bound and the GPU is powered (9.4), under its MMU lock. False: the flush timed out (the device has scheduled a full reset, which
// reprograms the AS).
class IAddressSpaceFlush {
 public:
  [[nodiscard]] virtual bool flush(const MaliMidgardAddressSpace& space, uint64_t va, uint64_t bytes) = 0;

 protected:
  constexpr IAddressSpaceFlush() = default;
  ~IAddressSpaceFlush() = default;
};

enum class MapStatus : uint8_t {
  kOk,
  kBadArguments,    // unaligned physical address, zero size, flags the format does not have, writable and executable at once
  kOutsideBus,      // the physical range does not fit the GPU's physical address bits (MMU_FEATURES[15:8])
  kNoAddress,       // no GPU address range of that size is left
  kOutOfMemory,     // a page table could not be allocated (nothing was changed)
  kAlreadyMapped,   // map_at: part of the range is mapped
  kFlushFailed,     // the entries are written but FLUSH_PT timed out: the GPU is being reset
  kNotReady,        // initialize() did not succeed
  kTooMany,         // reserve_growable: every growable record is in use
};
const char* map_status_name(MapStatus status);

struct MapFlags {
  bool writable = true;
  bool executable = false;   // shader code, blend shaders: placed by the rules of 9.6 and mapped read-only
  bool cacheable = true;     // AttrIndx 1; false: AttrIndx 0 ("non-cacheable", 9.3)
};

// One GPU address space: the page table of one context and its GPU addresses, from 32 MiB to 4 GiB (9.1).
class MaliMidgardAddressSpace {
 public:
  static constexpr uint64_t kVaStart = 0x0200'0000;              // the low 32 MiB stay unmapped, so small null-pointer offsets fault
  static constexpr uint64_t kVaEnd = 0x1'0000'0000;               // exclusive
  static constexpr uint64_t kPageBytes = 4096;
  static constexpr uint64_t kExecutableAlignment = 0x0100'0000;   // kbase's 16 MiB (the 24-bit program counter, 9.6)
  static constexpr uint64_t kFourGiB = 0x1'0000'0000;
  static constexpr uint32_t kMaxMappings = 1024;

  static constexpr uint64_t kHeapChunkBytes = 0x20'0000;           // growable buffers grow by 2 MiB chunks (9.5)
  static constexpr uint32_t kMaxGrowable = 4;                     // growable buffers per space
  static constexpr uint32_t kMaxHeapChunks = 64;                  // 128 MiB per growable buffer: the reference's tiler heap (10.6)

  enum class GrowStatus : uint8_t {
    kGrown,           // the 2 MiB chunk around the address is backed, mapped and flushed
    kAlreadyBacked,   // a repeat fault on a chunk already backed (9.5 step 2, erratum 9630): handled
    kNotGrowable,     // the address lies in no growable buffer: the fault is fatal
    kOutOfMemory,     // no memory for the chunk or a page table: the fault is fatal
    kFlushFailed,     // mapped, but FLUSH_PT timed out (a full reset is due)
  };

  explicit MaliMidgardAddressSpace(allocators::IAllocator& allocator) : allocator_(allocator), builder_(allocator, format_) {}
  MaliMidgardAddressSpace(const MaliMidgardAddressSpace&) = delete;
  MaliMidgardAddressSpace& operator=(const MaliMidgardAddressSpace&) = delete;
  ~MaliMidgardAddressSpace() = default;   // (unbind first: the tables go with the builder)

  // Allocates the level-0 table. `coherent`: walks snoop the CPU caches (no cleaning). `pa_bits`: MMU_FEATURES[15:8]; with 32 or fewer the
  // tables come from memory below 4 GiB. False: out of memory or a bad width.
  [[nodiscard]] bool initialize(bool coherent, uint32_t pa_bits);
  bool ready() const { return builder_.ready(); }
  uint64_t root() const { return builder_.root(); }
  bool coherent() const { return coherent_; }
  // AS_TRANSTAB for this space.
  uint64_t transtab() const { return MaliMidgardMmuHardware::transtab(builder_.root(), coherent_); }
  void set_flush(IAddressSpaceFlush* flush) { flush_ = flush; }

  // Maps [physical, physical + bytes) at a GPU address of the space's choosing (9.6: executable buffers 16 MiB aligned, never starting or ending
  // on a 4 GiB boundary nor crossing one; others 4 KiB aligned, execute-never). `bytes` is rounded up to 4 KiB. Nothing is changed on a failure
  // other than kFlushFailed.
  [[nodiscard]] MapStatus map(uint64_t physical, uint64_t bytes, const MapFlags& flags, uint64_t* gpu_va);
  // Takes out a range map() returned (the size given to it). The entries are gone and flushed from the GPU when it returns true, so the pages may
  // be freed. False: no mapping starts at `gpu_va` with that size (nothing changed).
  [[nodiscard]] bool unmap(uint64_t gpu_va, uint64_t bytes);
  // The physical address behind a GPU address.
  Optional<uint64_t> translate(uint64_t gpu_va) const { return builder_.translate(gpu_va); }
  [[nodiscard]] bool entry_for(uint64_t gpu_va, uint64_t* entry, uint32_t* level) const { return builder_.entry_for(gpu_va, entry, level); }
  uint32_t mapping_count() const { return mappings_; }

  // --- Growable buffers (9.5): a range of GPU addresses, 2 MiB aligned and a multiple of 2 MiB long, of which only the chunks the GPU touched
  // are backed. Never executable (a HEAP buffer is NOEXEC). The backing comes from DMA memory the space owns.
  [[nodiscard]] MapStatus reserve_growable(uint64_t bytes, uint64_t* gpu_va);
  // Backs the chunk around a translation fault at `fault_va`: 512 pages, read/write, no execute, AttrIndx 1, then FLUSH_PT over the chunk.
  // Not from an interrupt routine (it allocates).
  [[nodiscard]] GrowStatus grow(uint64_t fault_va);
  // Takes out a growable buffer: every backed chunk is unmapped, flushed and freed. False: no growable buffer starts at `gpu_va`.
  [[nodiscard]] bool release_growable(uint64_t gpu_va);
  // Backed chunks of the growable buffer starting at `gpu_va` (0 when there is none).
  uint32_t backed_chunks(uint64_t gpu_va) const;
  // Erratum 8316 (T600 r0p0_15dev0): every allocation a multiple of `bytes` (16 KiB, four pages), so that a valid and an invalid page never
  // share a 16 KiB block. A power of two of at least 4 KiB; set before the first map().
  void set_allocation_granule(uint64_t bytes) { granule_ = (bytes >= kPageBytes && (bytes & (bytes - 1)) == 0) ? bytes : kPageBytes; }
  uint64_t allocation_granule() const { return granule_; }
  // A fatal MMU fault disabled this space's AS (14.3); the job manager fails the context's work. Cleared by the owner.
  bool faulted() const { return __atomic_load_n(&faulted_, __ATOMIC_ACQUIRE); }
  void set_faulted(bool faulted) { __atomic_store_n(&faulted_, faulted, __ATOMIC_RELEASE); }
  uint32_t table_count() const { return builder_.table_count(); }

  // The page-table flags of map() for `flags`.
  static uint64_t entry_flags(const MapFlags& flags);
  // Whether [va, va + bytes) satisfies the executable placement rules (9.6).
  static bool executable_placement_ok(uint64_t va, uint64_t bytes);

 private:
  [[nodiscard]] bool flush(uint64_t va, uint64_t bytes);

  struct Growable {
    uint64_t va = 0, bytes = 0;   // bytes 0: the record is free
    uint32_t backed = 0;
    driver::DmaBuffer chunks[kMaxHeapChunks];
  };
  Growable* growable_at(uint64_t va);
  uint64_t round_up(uint64_t bytes) const { return (bytes + granule_ - 1) & ~(granule_ - 1); }

  allocators::IAllocator& allocator_;
  MaliMidgardPageFormat format_;
  driver::PageTableBuilder builder_;
  Growable growable_[kMaxGrowable];
  uint64_t granule_ = kPageBytes;
  bool faulted_ = false;
  RangeAllocator<kMaxMappings> ranges_;
  IAddressSpaceFlush* flush_ = nullptr;
  uint64_t pa_limit_ = 0;     // 1 << pa_bits (0: 2^64)
  uint32_t mappings_ = 0;
  bool coherent_ = false;
};

}  // namespace hardware::mali_midgard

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

// The global GTT of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 9.2): the 64-bit entry format, the entries at BAR 0 + 8 MiB,
// the usable range from the WOPCM size up to 0xFEE00000, the scratch page every unused entry points at, the invalidation after a
// change (VF_CAP_REG, then the GuC's TLB through the GuC or by MMIO), and workaround 22019338487 (a dummy GMD_ID write after every
// 1100 entry writes, 63 when the media GT is the affected one).
//
// The GGTT is shared by both GTs of the tile. Kernel-owned objects take address ranges from it with allocate(); a released range is
// pointed at the scratch page again before it can be handed out.
//
// Copies for D3cold (15.3 resume step 3): with Xe2GgttConfig::shadow_allocator every allocated or reserved range keeps a copy of
// the entries written into it (taken when the range is handed out, so map and unmap never allocate), and restore() writes the whole
// GGTT again from them (scratch everywhere else) after a power loss emptied it. Without an allocator there is no copy and restore()
// answers NoCopy.
//
// Threading: one mutex serialises the allocator, the entry writes and the workaround counter. map(), unmap() and invalidate() may be
// called from any thread (not interrupt context).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kGgttEntriesOffset = 8u << 20;   // BAR 0 + 8 MiB
inline constexpr uint64_t kGgttPageBytes = 4096;
inline constexpr uint64_t kGgttTop = 0xFEE00000;          // the GuC reserves everything above
inline constexpr uint64_t kGgttMaxBytes = uint64_t{1} << 32;

// --- 9.2 entry format
inline constexpr uint64_t kGgttPresent = 1u << 0;
inline constexpr uint64_t kGgttDeviceMemory = 1u << 1;
inline constexpr uint32_t kGgttVfShift = 2;                       // bits 11:2
inline constexpr uint64_t kGgttAddressMask = 0x000FFFFFFFFFF000ull;   // bits 51:12
inline constexpr uint64_t kGgttPat0 = uint64_t{1} << 52;
inline constexpr uint64_t kGgttPat1 = uint64_t{1} << 53;
inline constexpr uint32_t kGgttMaxPatIndex = 3;

// An entry; false for an address that is not 4 KiB aligned or above bit 51, a PAT index above 3, or a VF number above 1023.
[[nodiscard]] bool ggtt_entry(uint64_t address, bool device_memory, uint32_t pat_index, uint32_t vf, uint64_t* out);
constexpr uint64_t ggtt_entry_address(uint64_t entry) { return entry & kGgttAddressMask; }
constexpr uint32_t ggtt_entry_pat(uint64_t entry) { return static_cast<uint32_t>((entry >> 52) & 3u); }
constexpr uint64_t ggtt_entry_offset(uint64_t gpu_address) { return kGgttEntriesOffset + 8 * (gpu_address >> 12); }

// --- workaround 22019338487 (9.2): media 20.00, graphics 20.01, media 30.00 steppings A0 up to B0. Not on a VF (this unit is the PF).
struct Xe2GgttFlushWa {
  bool active = false;
  Gt gt = Gt::Primary;        // the GT whose GMD_ID gets the dummy write
  uint32_t every = 0;         // entry writes between two flushes: 1100 on the primary GT, 63 on the media GT
};
Xe2GgttFlushWa ggtt_flush_workaround(const Xe2Identity& identity);

// The GuC path of the invalidation (9.2, 9.4): a GuC-TLB request on one GT. False when that GT's GuC transport is not running.
class IXe2GucTlb {
 public:
  [[nodiscard]] virtual bool invalidate_guc_tlb(Gt gt) = 0;

 protected:
  ~IXe2GucTlb() = default;
};

enum class GgttStatus : uint8_t {
  Ok,
  BadArgument,     // unaligned, empty, outside the usable range or not inside one allocation, a bad page address or PAT index
  NotInitialised,  // init() has not run (or failed)
  NoCopy,          // restore() without the copies (no shadow allocator)
};
const char* ggtt_status_name(GgttStatus status);

struct Xe2GgttConfig {
  uint64_t size_bytes = kGgttMaxBytes;   // the span the entries cover (4 GiB on these parts; less in a test)
  uint64_t wopcm_bytes = 0;              // the GuC cannot use addresses below it (9.1)
  uint64_t scratch_address = 0;          // the scratch page: system memory address, or offset in device memory
  bool scratch_device_memory = false;
  uint32_t write_back_pat = 2;           // the scratch entries' PAT index (the write-back index of 9.5)
  bool has_media_gt = true;              // invalidate on the media GT too
  Xe2GgttFlushWa flush_wa;
  allocators::IAllocator* shadow_allocator = nullptr;   // the copies restore() writes back (null: none)
};

class IntelXe2Ggtt {
 public:
  static constexpr uint32_t kAllocations = 1024;
  static constexpr uint32_t kReservations = 16;

  IntelXe2Ggtt(IntelXe2Mmio& mmio, const Xe2GgttConfig& config);
  IntelXe2Ggtt(const IntelXe2Ggtt&) = delete;
  IntelXe2Ggtt& operator=(const IntelXe2Ggtt&) = delete;

  // Points every entry at the scratch page and makes [WOPCM, min(size, 0xFEE00000)) allocatable. BadArgument for a configuration
  // that leaves no usable range or a scratch page that cannot be expressed.
  [[nodiscard]] GgttStatus init();
  bool initialised() const { return usable_end_ != 0; }
  uint64_t usable_start() const { return config_.wopcm_bytes; }
  uint64_t usable_end() const { return usable_end_; }

  // A range of `bytes` (rounded up to 4 KiB) aligned to `alignment` (a power of two, at least 4 KiB). Empty when full (or, with
  // copies, when there is no memory for the range's copy).
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment = kGgttPageBytes);
  // Takes a fixed range for good (a framebuffer the firmware placed, for example): it can be mapped but is never released. False
  // unless all of it is free, or when kReservations ranges are already reserved.
  [[nodiscard]] bool reserve(uint64_t address, uint64_t bytes);
  // Points the range at the scratch page and frees it. False when no allocation starts at `address`.
  [[nodiscard]] bool release(uint64_t address);

  // Maps one page per element of `pages` from `address` on; the whole range must lie inside one allocation.
  [[nodiscard]] GgttStatus map(uint64_t address, ArrayView<const uint64_t> pages, bool device_memory, uint32_t pat_index);
  // Maps `count` contiguous pages starting at `physical`.
  [[nodiscard]] GgttStatus map_contiguous(uint64_t address, uint64_t physical, uint64_t count, bool device_memory, uint32_t pat_index);
  // Points `count` pages from `address` at the scratch page.
  [[nodiscard]] GgttStatus unmap(uint64_t address, uint64_t count);

  // 9.2: reads VF_CAP_REG to push the entry writes through the bridge, then invalidates the GuC's TLB on each GT: through `guc` when its
  // transport runs, else by MMIO (PVC_GUC_TLB_INV_DESC1 bit 6, then DESC0 bit 0), and on a wedged device not at all.
  void invalidate(IXe2GucTlb* guc, bool wedged);

  // 15.3 resume step 3: every entry written again, the scratch entry where nothing is mapped and the copy of each range elsewhere
  // (through the workaround 22019338487 counter like any entry write). The caller invalidates afterwards. NoCopy without copies.
  [[nodiscard]] GgttStatus restore();
  bool restorable() const { return shadows_.has_value(); }
  // The entry the copy holds for `address` (the scratch entry outside every range); 0 without copies.
  uint64_t copied_entry(uint64_t address);

  // The entry at `address` as last written by this class (reads the BAR).
  uint64_t read_entry(uint64_t address);
  uint64_t entry_writes() const { return __atomic_load_n(&entry_writes_, __ATOMIC_RELAXED); }

 private:
  void write_entry_locked(uint64_t address, uint64_t entry);
  bool inside_allocation_locked(uint64_t address, uint64_t bytes) const;
  void scratch_fill_locked(uint64_t address, uint64_t count);
  // The copy of the range holding `address` and the index of its entry (null without copies, or outside every range).
  List<uint64_t>* shadow_locked(uint64_t address, uint64_t* index);
  [[nodiscard]] bool add_shadow_locked(uint64_t start, uint64_t bytes);

  struct Shadow {
    explicit Shadow(allocators::IAllocator& a) : entries(a) {}
    List<uint64_t> entries;
  };

  IntelXe2Mmio& mmio_;
  Xe2GgttConfig config_;
  kernel::Mutex mutex_;
  RangeAllocator<kAllocations> space_;
  struct Reserved {
    uint64_t start = 0, bytes = 0;
  };
  Reserved reserved_[kReservations] = {};
  uint32_t reserved_count_ = 0;
  uint64_t scratch_entry_ = 0;
  uint64_t usable_end_ = 0;
  uint64_t entry_writes_ = 0;
  uint32_t since_flush_ = 0;
  Optional<Dictionary<uint64_t, SharedPointer<Shadow>>> shadows_;   // by range start
};

}  // namespace hardware::intel_xe2

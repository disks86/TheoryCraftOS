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

// The Rockchip IOMMU (v2) in front of each RKNN NPU core, and the address space it translates (docs/Hardware/Rockchip/RknnNpu.md, section 9).
//
// The NPU sees memory only through its IOMMU: every address in a register command and in the PC registers is a 32-bit IOVA.
//
//   RknnAddressSpace space(allocator);                       // one directory, page tables as needed, the IOVA allocator
//   if (!space.initialize()) ...
//   uint32_t iova = 0;
//   if (!space.map(buffer, &iova)) ...                       // a driver::DmaBuffer; 4 KiB granularity, read-write
//   driver::IRegisterSpace* instances[] = {&mmu_a, &mmu_b};  // core 0 has two MMU instances, cores 1 and 2 one
//   RknnIommu iommu(instances, time);
//   if (iommu.enable(space) != IommuStatus::Ok) ...          // before a job starts on the core
//   ... the job runs; RknnIommu::interrupt_routine is attached to the core's (shared) interrupt line ...
//   (void)iommu.disable();                                   // when the job is done or the core is reset
//   space.unmap(iova, buffer.size());
//
// Who serializes what:
//   - RknnAddressSpace locks itself (a Mutex): map, unmap and translate may come from any thread. Not from interrupt handlers (map allocates).
//   - RknnIommu::enable(), disable() and zap_all() are serialized by the owner: the core's mutex, which is also what keeps a job from starting while they
//     run. They wait (polls up to 1 ms, the reset wait 25 ms).
//   - RknnIommu::zap() is called by the address space, under the space's mutex, for the IOMMUs enabled on it.
//   - RknnIommu::handle_interrupt() is the fast routine of the shared line: no lock, registers and atomics only, safe beside all of the above.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::rknn {

// --- Registers of one MMU instance (0x100 bytes).
namespace iommu {
inline constexpr uint32_t kDteAddr = 0x00, kStatus = 0x04, kCommand = 0x08, kPageFaultAddr = 0x0C, kZapOneLine = 0x10, kIntRawStat = 0x14, kIntClear = 0x18,
                          kIntMask = 0x1C, kIntStatus = 0x20, kAutoGating = 0x24;
inline constexpr uint32_t kInstanceBytes = 0x100;
inline constexpr uint32_t kStatusPagingEnabled = 1u << 0, kStatusPageFaultActive = 1u << 1, kStatusStallActive = 1u << 2, kStatusIdle = 1u << 3,
                          kStatusReplayBufferEmpty = 1u << 4, kStatusPageFaultIsWrite = 1u << 5, kStatusStallNotActive = 1u << 31;
inline constexpr uint32_t kCommandEnablePaging = 0, kCommandDisablePaging = 1, kCommandEnableStall = 2, kCommandDisableStall = 3, kCommandZapCache = 4,
                          kCommandPageFaultDone = 5, kCommandForceReset = 6;
inline constexpr uint32_t kInterruptPageFault = 1u << 0, kInterruptBusError = 1u << 1;
inline constexpr uint32_t kAutoGatingDisableFetchLimit = 1u << 31;   // must be set, or the IOMMU can block
inline constexpr uint32_t kResetTestPattern = 0xCAFEB000;            // 0xCAFEBABE as a v2 address, cut to 32 bits: what DTE_ADDR must read back
inline constexpr uint64_t kPollIntervalUs = 100, kPollLimitUs = 1000, kResetSecondLookUs = 25'000;
}  // namespace iommu

// --- The v2 entry encoding: a 40-bit physical address of a 4 KiB page packed into bits 31:4 of a 32-bit word.
inline constexpr uint32_t kPageBytes = 4096;
inline constexpr uint64_t kPhysicalAddressLimit = uint64_t{1} << 40;
inline constexpr uint32_t kEntryValid = 1u << 0, kEntryReadable = 1u << 1, kEntryWritable = 1u << 2;
// Bits 31:12 stay, bits 35:32 go to 11:8, bits 39:36 to 7:4. The low 12 bits of the address and everything from bit 40 up are dropped.
constexpr uint32_t pack_address(uint64_t physical) {
  return static_cast<uint32_t>(physical & 0xFFFFF000u) | static_cast<uint32_t>((physical >> 32) & 0xFu) << 8 | static_cast<uint32_t>((physical >> 36) & 0xFu) << 4;
}
constexpr uint64_t unpack_address(uint32_t entry) {
  return uint64_t{entry & 0xFFFFF000u} | uint64_t{(entry >> 8) & 0xFu} << 32 | uint64_t{(entry >> 4) & 0xFu} << 36;
}
static_assert(pack_address(0x0000'0012'3456'7000) == 0x34567210 && pack_address(0x0000'00AB'CDEF'0000) == 0xCDEF0BA0 && pack_address(0x8000'1FFF) == 0x80001000);
static_assert(unpack_address(0x34567210) == 0x0000'0012'3456'7000 && unpack_address(0xCDEF0BA7) == 0x0000'00AB'CDEF'0000);
static_assert(static_cast<uint32_t>(unpack_address(0xCAFEBABE)) == iommu::kResetTestPattern);

// The format for driver::PageTableBuilder: two levels of 1024 32-bit entries. A directory entry is the packed table address with the valid bit; a page
// entry is the packed page address with the flags given to map() (kEntryReadable | kEntryWritable) and the valid bit. The IOMMU does not look into the
// CPU's caches, so every entry written is cleaned to memory.
class RknnPageFormat final : public driver::IPageTableFormat {
 public:
  static driver::PageTableShape shape() {
    driver::PageTableShape s;
    s.levels = 2;
    s.index_bits[0] = 10;
    s.index_bits[1] = 10;
    s.page_shift = 12;
    s.entry_bytes = 4;
    return s;
  }
  uint64_t table_entry(uint64_t table_bus_address, uint32_t) const override { return pack_address(table_bus_address) | kEntryValid; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override {
    return pack_address(physical) | (static_cast<uint32_t>(flags) & (kEntryReadable | kEntryWritable)) | kEntryValid;
  }
  bool present(uint64_t entry, uint32_t) const override { return (entry & kEntryValid) != 0; }
  bool is_block(uint64_t, uint32_t) const override { return false; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return unpack_address(static_cast<uint32_t>(entry)); }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return unpack_address(static_cast<uint32_t>(entry)); }
  void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
};

enum class IommuStatus : uint8_t {
  Ok,
  NotResponding,     // DTE_ADDR did not read back the test pattern: no clock, no power, or no MMU there
  ResetFailed,       // DTE_ADDR was not 0 after the force reset, at once or 25 ms later
  StallTimeout,      // an instance with paging on did not report stall within 1 ms
  EnableTimeout,     // paging did not come on within 1 ms
  UnstallTimeout,    // stall did not end within 1 ms
  DisableTimeout,    // paging did not go off within 1 ms
  NoAddressSpace,    // the address space has no directory (initialize() failed or was not called), or its directory lies above 1 TiB
  TooManyAttached,   // the address space already serves RknnAddressSpace::kMaxAttached IOMMUs
};
const char* iommu_status_name(IommuStatus status);

class RknnIommu;

// One translation: the directory, the page tables and the IOVA ranges handed out. IOVAs go from 0x1000 to 0xFFFFEFFF (page 0 is never handed out, so that
// 0 can mean "no address"; neither is the last page, so that no range ends at 2^32).
class RknnAddressSpace {
 public:
  static constexpr uint32_t kMaxMappings = 1024;   // ranges mapped at one time
  static constexpr uint32_t kMaxAttached = 4;      // IOMMUs enabled on this space at one time (three cores)

  explicit RknnAddressSpace(allocators::IAllocator& allocator) : builder_(allocator, format_) {}
  ~RknnAddressSpace() = default;   // (the tables go with the builder; every IOMMU must have been disabled)
  RknnAddressSpace(const RknnAddressSpace&) = delete;
  RknnAddressSpace& operator=(const RknnAddressSpace&) = delete;

  // Allocates the directory. False: out of memory.
  [[nodiscard]] bool initialize();
  bool ready() const;
  // The physical address of the directory (0 before initialize()).
  uint64_t directory() const;

  // Maps [physical, physical + bytes) read-write at an IOVA of its choosing. `physical` must be a multiple of 4 KiB below 1 TiB; `bytes` is rounded up to
  // 4 KiB. False (and nothing changed): bad arguments, no IOVA range left, kMaxMappings reached, or out of memory for a page table. Afterwards the first
  // and the last page of the range are flushed from the IOTLB of every attached IOMMU.
  [[nodiscard]] bool map(uint64_t physical, uint64_t bytes, uint32_t* iova);
  // The whole of a DMA buffer (page-aligned by DmaBuffer's default alignment).
  [[nodiscard]] bool map(const driver::DmaBuffer& buffer, uint32_t* iova) { return buffer.valid() && map(buffer.bus(), buffer.size(), iova); }
  // Takes out a range that map() returned (`bytes` as given to map()). False (and nothing changed) if no mapping starts at `iova` with that size. Every
  // page is flushed from the IOTLB of every attached IOMMU.
  [[nodiscard]] bool unmap(uint32_t iova, uint64_t bytes);
  // The physical address behind an IOVA, if it is mapped.
  Optional<uint64_t> translate(uint32_t iova) const;
  uint32_t mapping_count() const;
  uint64_t free_bytes() const;
  uint32_t table_count() const;

 private:
  friend class RknnIommu;
  [[nodiscard]] bool attach(RknnIommu* iommu);
  void detach(RknnIommu* iommu);

  RknnPageFormat format_;
  driver::PageTableBuilder builder_;
  RangeAllocator<kMaxMappings> ranges_;
  RknnIommu* attached_[kMaxAttached] = {};
  mutable kernel::Mutex mutex_;
};

// What handle_interrupt() last saw.
struct IommuFault {
  uint32_t address = 0;   // the IOVA
  bool write = false;
  bool valid = false;     // false: no page fault yet
};

// The IOMMU of one core: one or two MMU instances that are always programmed alike.
class RknnIommu {
 public:
  static constexpr uint32_t kMaxInstances = 2;

  // `instances`: 1 or 2 register spaces of iommu::kInstanceBytes (more are ignored; null entries are skipped). They and `time` outlive this object.
  RknnIommu(ArrayView<driver::IRegisterSpace* const> instances, driver::ITimeSource& time);
  ~RknnIommu() = default;   // disable() first
  RknnIommu(const RknnIommu&) = delete;
  RknnIommu& operator=(const RknnIommu&) = delete;

  uint32_t instance_count() const { return count_; }
  // The devicetree's "rockchip,disable-mmu-reset": leave the force reset out of enable().
  void set_skip_reset(bool skip) { skip_reset_ = skip; }

  // Points the IOMMU at `space` and turns translation on (RknnNpu.md 9.2, steps 1 to 5). The core's aclk and hclk must be on. On a failure the IOMMU is
  // left as far as the sequence got, translation not on, and not attached to the space; calling enable() again starts from the beginning.
  [[nodiscard]] IommuStatus enable(RknnAddressSpace& space);
  // Turns translation off and forgets the directory. The IOMMU is detached from the space whatever the result; an error is the first poll that ran out.
  IommuStatus disable();
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }
  // Flushes the whole IOTLB / the entry of one page, on every instance. Nothing happens while the IOMMU is not enabled.
  void zap_all();
  void zap(uint32_t iova);

  // The fast routine of the shared interrupt line: true if an instance had interrupt status (a page fault or a bus error), which it has then recorded and
  // acknowledged. False, touching nothing, while the IOMMU is not enabled (its clocks may be off) or when the interrupt is the NPU core's.
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<RknnIommu*>(context)->handle_interrupt(); }
  uint32_t fault_count() const { return __atomic_load_n(&faults_, __ATOMIC_ACQUIRE); }
  uint32_t bus_error_count() const { return __atomic_load_n(&bus_errors_, __ATOMIC_ACQUIRE); }
  IommuFault last_fault() const;

 private:
  template <class Each>
  void each(Each&& body) {
    for (uint32_t i = 0; i < count_; ++i) body(*instances_[i]);
  }
  void command(uint32_t value);
  // Every instance has (STATUS & mask) == expected, within 1 ms.
  [[nodiscard]] bool poll_status(uint32_t mask, uint32_t expected);
  [[nodiscard]] bool stall();
  [[nodiscard]] bool unstall();
  [[nodiscard]] IommuStatus force_reset();

  driver::IRegisterSpace* instances_[kMaxInstances] = {};
  uint32_t count_ = 0;
  driver::ITimeSource& time_;
  RknnAddressSpace* space_ = nullptr;
  bool skip_reset_ = false;
  bool enabled_ = false;      // translation is on (zap and the interrupt routine look at it)
  bool armed_ = false;        // between the start of enable() and the end of disable(): the interrupt routine may touch the registers
  uint32_t faults_ = 0;
  uint32_t bus_errors_ = 0;
  uint64_t last_fault_ = 0;   // address | write << 32 | valid << 33, in one word so that a reader never sees half of a record
};

}  // namespace hardware::rknn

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

// The MMU of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md section 9): the AArch64 LPAE stage-1 page format, the AS_MEMATTR and
// AS_TRANSCFG values, the AS command handshake and the enable / disable / lock sequences (MaliCsfMmu), MMU faults, and the GPU virtual address
// spaces (MaliCsfVm: page tables, the VA layout of 9.3 and the update sequence of 9.4 when the VM is active on an address space).
//
//   MaliCsfMmu mmu(gpu, time, control, info.as_present, coherent);
//   mmu.enable_interrupts();                                              // 7.1 step 8
//   MaliCsfVm vm(allocator, coherent);
//   if (vm.initialize_mcu(info.va_bits()) != Status::Ok) ...              // the MCU VM (AS0)
//   if (vm.map(0x0400'0000, buffer.bus(), buffer.size(), kMapNoExec | kMapUncached) != Status::Ok) ...
//   if (mmu.enable(0, vm) != Status::Ok) ...                               // 9.4 AS enable; the VM is now active on AS0
//   ...                                                                   // later maps lock, write, flush and unlock (9.4)
//   (void)mmu.disable(0);                                                 // 9.4 AS disable
//
// Locking: MaliCsfVm has a mutex for its tables and VA ranges; MaliCsfMmu one for its AS registers. Lock order: a VM's mutex, then the MMU's
// (a VM update on an active AS sends AS commands while it holds its own). MaliCsfMmu::enable() and disable() take only the MMU's. Neither may be
// taken in an interrupt routine (the sequences poll and wait).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::mali_csf {

// --- The page format (9.1).

// Mapping flags (the unit's own, given to MaliCsfVm::map). Without flags a mapping is read/write, executable and cached (write-back).
inline constexpr uint64_t kMapReadOnly = 1u << 0, kMapNoExec = 1u << 1, kMapUncached = 1u << 2;

namespace pte {
inline constexpr uint64_t kTypeMask = 3, kTable = 3, kPage = 3, kBlock = 1;
inline constexpr uint64_t kAttrIndexShift = 2;                  // AttrIndx: 1 cached (MAIR index 1), 0 non-cacheable
inline constexpr uint64_t kApUnprivileged = uint64_t{1} << 6;   // AP[1], set for every GPU mapping
inline constexpr uint64_t kApReadOnly = uint64_t{1} << 7;       // AP[2]
inline constexpr uint64_t kShInner = uint64_t{3} << 8, kShOuter = uint64_t{2} << 8;
inline constexpr uint64_t kAccessFlag = uint64_t{1} << 10, kNotGlobal = uint64_t{1} << 11;
inline constexpr uint64_t kExecuteNever = uint64_t{3} << 53;
inline constexpr uint64_t kAddressMask = 0x0000'FFFF'FFFF'F000ull;   // bits 47:12
}  // namespace pte

// The attribute bits of a leaf entry for the mapping flags.
constexpr uint64_t leaf_attributes(uint64_t flags) {
  const bool uncached = (flags & kMapUncached) != 0;
  return (uncached ? 0 : uint64_t{1} << pte::kAttrIndexShift) | pte::kApUnprivileged | ((flags & kMapReadOnly) ? pte::kApReadOnly : 0) |
         (uncached ? pte::kShOuter : pte::kShInner) | pte::kAccessFlag | pte::kNotGlobal | ((flags & kMapNoExec) ? pte::kExecuteNever : 0);
}

// The level of the LPAE walk the root table is at for a VA width: 0 above 39 bits, 1 above 30, 2 otherwise (4 KiB granule).
constexpr uint32_t lpae_start_level(uint32_t va_bits) { return va_bits > 39 ? 0 : va_bits > 30 ? 1 : 2; }
inline constexpr uint32_t kMinVaBits = 25, kMaxVaBits = 48;   // INA_BITS 30 .. 7 (5.5)
inline constexpr uint64_t kPageBytes = 4096, kBlockBytes = 2ull << 20;

class MaliCsfPageFormat final : public driver::IPageTableFormat {
 public:
  constexpr MaliCsfPageFormat() = default;
  // `va_bits` in kMinVaBits..kMaxVaBits. `coherent`: the page-table walker sees the CPU's caches (ACE-Lite), so entries need not be cleaned.
  void configure(uint32_t va_bits, bool coherent) {
    start_level_ = lpae_start_level(va_bits);
    coherent_ = coherent;
  }
  // The builder's shape for a VA width: 4 - start level levels of 9 index bits, the root taking what is left.
  static driver::PageTableShape shape(uint32_t va_bits);
  // The builder level of 2 MiB blocks (LPAE level 2).
  uint32_t block_level() const { return 2 - start_level_; }

  uint64_t table_entry(uint64_t table_bus_address, uint32_t) const override { return (table_bus_address & pte::kAddressMask) | pte::kTable; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override {
    const bool last = level + start_level_ == 3;
    return (physical & pte::kAddressMask) | leaf_attributes(flags) | (last ? pte::kPage : pte::kBlock);
  }
  bool present(uint64_t entry, uint32_t) const override { return (entry & 1) != 0; }
  bool is_block(uint64_t entry, uint32_t level) const override { return level + start_level_ < 3 && (entry & pte::kTypeMask) == pte::kBlock; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & pte::kAddressMask; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & pte::kAddressMask; }
  void entries_written(ConstByteView entries, bool) const override {
    if (!coherent_) driver::dma_clean(entries);
  }

 private:
  uint32_t start_level_ = 0;
  bool coherent_ = false;
};

// --- AS_MEMATTR and AS_TRANSCFG (9.1, 9.4).

// One AS_MEMATTR byte from one byte of the host MAIR (9.1).
constexpr uint8_t mair_to_memattr(uint8_t mair, bool coherent) {
  const uint8_t outer = mair >> 4, inner = mair & 0xF;
  if ((outer & 3) == 0 || (outer & 4) == 0 || (inner & 4) == 0) return 0x4C;   // non-cacheable, ALLOC_SEL 3, no allocation
  return static_cast<uint8_t>(2u << 6 | 3u << 2 | (inner & 1u) | ((inner >> 1) & 1u) << 1 | (coherent ? 1u << 4 : 0u));
}
// The host MAIR of 9.1: index 0 normal non-cacheable, 1 write-back RW-allocate, 2 device, 3 write-back outer / non-cacheable inner, 4..7 zero.
inline constexpr uint64_t kHostMair = 0x00000000'F404FF44ull;
constexpr uint64_t as_memattr(bool coherent) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{mair_to_memattr(static_cast<uint8_t>(kHostMair >> (8 * i)), coherent)} << (8 * i);
  return value;
}
static_assert(as_memattr(false) == 0x4C4C4C4C'8C4C8F4Cull && as_memattr(true) == 0x4C4C4C4C'9C4C9F4Cull);

constexpr uint64_t as_transcfg(uint32_t va_bits, bool coherent) {
  return 6u | uint64_t{55 - va_bits} << 6 | uint64_t{2} << 24 | uint64_t{1} << 30 | (coherent ? uint64_t{2} << 28 : 0);
}
inline constexpr uint64_t kTranscfgUnmapped = 1;
static_assert(as_transcfg(48, false) == 0x0000'0000'4200'01C6ull);

// AS_COMMAND values (5.5).
inline constexpr uint32_t kAsNop = 0, kAsUpdate = 1, kAsLock = 2, kAsUnlock = 3, kAsFlushPt = 4, kAsFlushMem = 5;
inline constexpr uint64_t kAsTimeoutUs = 100'000, kAsPollUs = 10;
inline constexpr uint64_t kShaderTransTimeoutUs = 50'000, kShaderTransPollUs = 10;   // GPU2019_3901 (16)

// AS_LOCKADDR for the range [start, end) (9.4): width = max(fls64(start ^ (end - 1)), 15) - 1, base = start & ~((1 << width) - 1). The hardware
// locks the naturally aligned 2^(width + 1) bytes around base, at least 32 KiB.
constexpr uint64_t lock_region(uint64_t start, uint64_t end) {
  const uint64_t span = start ^ (end - 1);
  const uint32_t fls = span ? 64 - static_cast<uint32_t>(__builtin_clzll(span)) : 0;
  const uint32_t width = (fls > 15 ? fls : 15) - 1;
  return (start & ~((uint64_t{1} << width) - 1)) | width;
}
static_assert(lock_region(0, 0x1000) == 14 && lock_region(0x10000, 0x18000) == (0x10000 | 14) && lock_region(0x1FF000, 0x201000) == 21 && lock_region(0x40'0000'0000, 0x40'0000'1000) == (0x40'0000'0000 | 14));

// One MMU fault (9.5).
struct MmuFault {
  uint32_t as = 0;
  uint8_t exception = 0;        // 5.7
  uint8_t access = 0;           // 0 atomic, 1 execute, 2 read, 3 write
  bool decoder = false;         // decoder fault (vs slave)
  uint16_t source = 0;
  uint64_t address = 0;
};
constexpr MmuFault decode_mmu_fault(uint32_t as, uint32_t status, uint64_t address) {
  MmuFault f;
  f.as = as;
  f.exception = static_cast<uint8_t>(status);
  f.access = static_cast<uint8_t>((status >> 8) & 3);
  f.decoder = (status >> 10) & 1;
  f.source = static_cast<uint16_t>(status >> 16);
  f.address = address;
  return f;
}

class MaliCsfVm;

class MaliCsfMmu {
 public:
  static constexpr uint32_t kMaxAs = 16;

  MaliCsfMmu(driver::IRegisterSpace& gpu, driver::ITimeSource& time, MaliCsfGpuControl& control, uint32_t as_present, bool coherent)
      : gpu_(gpu), time_(time), control_(control), as_present_(as_present & 0xFFFF), coherent_(coherent) {}
  MaliCsfMmu(const MaliCsfMmu&) = delete;
  MaliCsfMmu& operator=(const MaliCsfMmu&) = delete;

  uint32_t as_present() const { return as_present_; }
  // Erratum GPU2019_3901 (16; erratum_gpu2019_3901() in MaliCsfPowerOps.hpp): the flush of a page-table update becomes GPU_CMD LSC clean+invalidate
  // (0x3004), a wait (up to 50 ms) for SHADER_PWRTRANS to read 0, then AS FLUSH_PT, which cleans and invalidates the L2 and unlocks. Set before use.
  void set_gpu2019_3901(bool applies) { gpu2019_3901_ = applies; }
  bool gpu2019_3901() const { return gpu2019_3901_; }
  // How often SHADER_PWRTRANS was still busy after the 50 ms of the erratum sequence (the flush went on: the document bounds the wait, nothing more).
  uint32_t shader_trans_timeouts() const { return __atomic_load_n(&shader_trans_timeouts_, __ATOMIC_ACQUIRE); }
  // User address spaces (10.3): popcount(AS_PRESENT & ~1).
  uint32_t user_as_count() const { return static_cast<uint32_t>(__builtin_popcount(as_present_ & ~1u)); }
  bool coherent() const { return coherent_; }

  // 7.1 step 8: clear and unmask the page-fault bits [15:0] of the present ASes (the command-completed bits [31:16] stay masked).
  void enable_interrupts();
  void mask_interrupts();
  // The AS bits unmasked now (written under the MMU's lock, read lock-free): the MASK the MMU interrupt thread restores (14).
  uint32_t interrupt_mask() const { return __atomic_load_n(&irq_mask_, __ATOMIC_ACQUIRE); }

  // 9.4 handshake: AS_STATUS idle, AS_COMMAND, AS_STATUS idle again (10 us, 100 ms each). MmuStuck on a timeout (reset_requested() turns true).
  [[nodiscard]] Status send_command(uint32_t as, uint32_t command);
  // 9.4 AS enable: clear a pending fault of the AS, unmask its interrupt, TRANSTAB / MEMATTR / TRANSCFG (LO then HI each), UPDATE. The VM is
  // then active on `as` (its updates lock and flush through this MMU) until disable(). Busy: `as` is active with another VM, or `vm` with another AS.
  [[nodiscard]] Status enable(uint32_t as, MaliCsfVm& vm);
  // 9.4 AS disable: mask its interrupt, UNLOCK if a lock is held, TRANSTAB = MEMATTR = 0, TRANSCFG = UNMAPPED, UPDATE, then the cache flush
  // 0x3304. The VM is inactive afterwards whatever the result; the first failure is returned.
  [[nodiscard]] Status disable(uint32_t as);
  // 9.4: lock the region covering [start, end) (widened over a lock already held on the AS), and its release.
  [[nodiscard]] Status lock(uint32_t as, uint64_t start, uint64_t end);
  [[nodiscard]] Status unlock(uint32_t as);
  // Steps 4 and 5 of the page-table update: GPU_CMD 0x3304, then UNLOCK. A failure requests a reset.
  [[nodiscard]] Status flush_and_unlock(uint32_t as);

  // 9.5, from the interrupt thread with MMU_IRQ_STATUS (or RAWSTAT & mask): for each AS bit in [15:0], lowest first: read AS_FAULTSTATUS and
  // AS_FAULTADDRESS, clear the bit, mark the AS faulty and disable it. A fault on AS0 is a firmware bug (16): it is recorded, a reset is
  // requested and the other bits are left for the reset. Records up to `out.size()` faults; returns how many ASes had a fault.
  uint32_t handle_faults(uint32_t status, ArrayView<MmuFault> out);
  bool faulty(uint32_t as) const { return as < kMaxAs && (__atomic_load_n(&faulty_, __ATOMIC_ACQUIRE) >> as & 1u) != 0; }
  MaliCsfVm* active_vm(uint32_t as) const { return as < kMaxAs ? active_[as] : nullptr; }

  // An AS command or a flush timed out (9.4 step 4): the owner must do a full reset (15.4). clear_reset_request() after it.
  bool reset_requested() const { return __atomic_load_n(&reset_requested_, __ATOMIC_ACQUIRE); }
  void clear_reset_request() { __atomic_store_n(&reset_requested_, false, __ATOMIC_RELEASE); }
  // After a reset or resume (9.2, 15.4 step 5): every assignment forgotten (the hardware state is gone), lock and fault state cleared.
  void forget_all();

 private:
  friend class MaliCsfVm;
  uint32_t as_offset(uint32_t as, uint32_t reg) const { return 0x2400 + 0x40 * as + reg; }
  [[nodiscard]] Status send_locked(uint32_t as, uint32_t command);
  [[nodiscard]] Status lock_locked(uint32_t as, uint64_t start, uint64_t end);
  // For a VM update (9.4): lock [start, end) on `as` if `vm` is still active there (`*locked` tells); then the flush and unlock if so.
  [[nodiscard]] Status lock_for(const MaliCsfVm& vm, uint32_t as, uint64_t start, uint64_t end, bool* locked);
  [[nodiscard]] Status finish_for(const MaliCsfVm& vm, uint32_t as);
  [[nodiscard]] Status disable_locked(uint32_t as);
  [[nodiscard]] Status flush_and_unlock_locked(uint32_t as);
  void request_reset() { __atomic_store_n(&reset_requested_, true, __ATOMIC_RELEASE); }
  void write_mask();

  driver::IRegisterSpace& gpu_;
  driver::ITimeSource& time_;
  MaliCsfGpuControl& control_;
  uint32_t as_present_;
  bool coherent_;
  bool gpu2019_3901_ = false;
  uint32_t shader_trans_timeouts_ = 0;
  uint32_t irq_mask_ = 0;
  uint32_t faulty_ = 0;                 // bit n: AS n had a fault that was not handled by re-enabling it
  bool reset_requested_ = false;
  MaliCsfVm* active_[kMaxAs] = {};
  uint64_t lock_start_[kMaxAs] = {}, lock_end_[kMaxAs] = {};
  bool locked_[kMaxAs] = {};
  kernel::Mutex mutex_;
};

// --- Address spaces (9.3).

// The VA split of a user VM (9.3).
struct UserVaLayout {
  uint64_t full = 0;            // 2^va_bits
  uint64_t user = 0;            // [0, user): the user range
  uint64_t kernel_start = 0;    // [kernel_start, full): the kernel range, the largest power of two that fits in full - user
};
// `requested`: VM_CREATE's user_va_range (0: choose); `cpu_task_size`: the CPU's user address-space size (0: unknown). False for a request above
// full - 256 MiB (EINVAL) or a bad VA width.
[[nodiscard]] bool user_va_layout(uint32_t va_bits, uint64_t requested, uint64_t cpu_task_size, UserVaLayout* out);
// The alignment of a kernel auto-VA allocation (9.3): 2 MiB at 2 MiB and more, else 4 KiB.
constexpr uint64_t kernel_va_alignment(uint64_t bytes) { return bytes >= kBlockBytes ? kBlockBytes : kPageBytes; }

inline constexpr uint64_t kMcuVmBytes = 4ull << 30, kMcuAutoVaStart = 0x0400'0000, kMcuAutoVaEnd = 0x0800'0000;
inline constexpr uint64_t kUserVaReserve = 256ull << 20;

class MaliCsfVm {
 public:
  static constexpr uint32_t kMaxRanges = 512;

  MaliCsfVm(allocators::IAllocator& allocator, bool coherent) : coherent_(coherent), builder_(allocator, format_) {}
  ~MaliCsfVm() = default;   // (disable its AS first: the tables go with the builder)
  MaliCsfVm(const MaliCsfVm&) = delete;
  MaliCsfVm& operator=(const MaliCsfVm&) = delete;

  // The MCU VM (9.3): 4 GiB, kernel auto-VA in 0x04000000..0x08000000. The tables use the hardware's VA width.
  [[nodiscard]] Status initialize_mcu(uint32_t va_bits);
  // A user VM (9.3) with the layout of user_va_layout(). InvalidArgument for a bad request; OutOfMemory for the root table.
  [[nodiscard]] Status initialize_user(uint32_t va_bits, uint64_t requested_user_va, uint64_t cpu_task_size);
  bool ready() const { return builder_ready_; }
  bool is_mcu() const { return mcu_; }
  uint32_t va_bits() const { return va_bits_; }
  uint64_t root() const;
  const UserVaLayout& layout() const { return layout_; }
  // The start and end of the kernel auto-VA range.
  uint64_t auto_va_start() const { return auto_start_; }
  uint64_t auto_va_end() const { return auto_end_; }

  // Maps [va, va + bytes) to [physical, ...) with kMap* flags: 4 KiB pages, or 2 MiB blocks when va, physical and bytes are all 2 MiB aligned.
  // A fixed VA inside the auto-VA range is reserved there for the VM's lifetime. On an active AS the update is locked, flushed and unlocked
  // (9.4). InvalidArgument: unaligned, empty, outside the VM, or already mapped. OutOfMemory: a table could not be allocated (nothing changed).
  // MmuStuck: the tables were changed but an AS command or the flush failed: a reset is needed.
  [[nodiscard]] Status map(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags);
  // Maps at a VA it chooses in the auto-VA range (9.3 alignment rule). The VA comes back in `va`, and only when the range is mapped: on Ok, and on
  // MmuStuck after the tables were written (the caller must unmap it, and keep the memory if that is MmuStuck too). `va` is left alone otherwise.
  [[nodiscard]] Status map_auto(uint64_t physical, uint64_t bytes, uint64_t flags, uint64_t* va);
  [[nodiscard]] Status map_auto(const driver::DmaBuffer& buffer, uint64_t flags, uint64_t* va) {
    return buffer.valid() ? map_auto(buffer.bus(), buffer.size(), flags, va) : Status::InvalidArgument;
  }
  // Takes [va, va + bytes) out (and gives an auto-VA range back when [va, va + bytes) is one). InvalidArgument for a bad range or a range that cuts
  // a block. MmuStuck (also when the LOCK itself failed): the entries are gone, but the GPU may hold stale TLB entries until the reset, so the memory
  // must be kept.
  [[nodiscard]] Status unmap(uint64_t va, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t va) const;
  [[nodiscard]] bool entry_for(uint64_t va, uint64_t* entry, uint32_t* level) const;
  uint32_t table_count() const;
  uint32_t auto_range_count() const;

  // The AS this VM is active on (-1: none). Set by MaliCsfMmu::enable/disable (atomically: the MMU changes it holding only its own mutex).
  int32_t active_as() const { return __atomic_load_n(&as_, __ATOMIC_ACQUIRE); }
  bool unhandled_fault() const { return __atomic_load_n(&fault_, __ATOMIC_ACQUIRE); }

 private:
  friend class MaliCsfMmu;
  [[nodiscard]] Status initialize(uint32_t va_bits, bool mcu);
  [[nodiscard]] Status update_region(uint64_t va, uint64_t bytes, bool mapping, uint64_t physical, uint64_t flags);

  bool coherent_;
  bool mcu_ = false;
  bool builder_ready_ = false;
  uint32_t va_bits_ = 0;
  UserVaLayout layout_;
  uint64_t auto_start_ = 0, auto_end_ = 0, limit_ = 0;
  MaliCsfPageFormat format_;            // (before builder_, which keeps a reference to it)
  driver::PageTableBuilder builder_;
  RangeAllocator<kMaxRanges> auto_ranges_;
  MaliCsfMmu* mmu_ = nullptr;   // while active
  int32_t as_ = -1;
  bool fault_ = false;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::mali_csf

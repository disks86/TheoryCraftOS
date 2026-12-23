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

// The GPU MMU (UAT, Agx.md 9.1): entry formats and protections (9.1.1), the three-level tables of one half of an address space, the TLB
// invalidation operands and their kernel implementation (9.1.4), the handoff structure with its Dekker lock (9.1.3) and the TTB slots
// (9.1.2).
//
// The UAT walker is coherent with the CPU's caches (the document's sequence has no cache maintenance: store, full barrier, TLBI, dsb sy),
// so tables are plain memory written with single 64-bit stores. AgxUatTables is not synchronized: the address space that owns it
// serializes; map() allocates, so not under a spin lock or in an interrupt routine.
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::agx {

namespace uat {
inline constexpr uint32_t kPageShift = 14;
inline constexpr uint64_t kPageBytes = uint64_t{1} << kPageShift;   // 16 KiB
inline constexpr uint32_t kEntries = 2048;                          // per table (16 KiB of 8-byte entries)
inline constexpr uint32_t kLevel0Entries = 8;                       // the first level uses bits 38..36 only
inline constexpr uint32_t kLevelShift[3] = {36, 25, 14};
inline constexpr uint32_t kInputBits = 39;                          // per half
inline constexpr uint64_t kHalfBytes = uint64_t{1} << kInputBits;
inline constexpr uint64_t kUpperHalfBase = ~uint64_t{0} << kInputBits;   // 0xffff_ff80_0000_0000
inline constexpr uint32_t kContexts = 64;

inline constexpr uint64_t kTypeMask = 3, kTypeValid = 3;
inline constexpr uint32_t kAttrShift = 2, kApShift = 6;
inline constexpr uint64_t kAccessFlag = uint64_t{1} << 10;
inline constexpr uint64_t kNotGlobal = uint64_t{1} << 11;
inline constexpr uint64_t kPxn = uint64_t{1} << 53;
inline constexpr uint64_t kUxn = uint64_t{1} << 54;
inline constexpr uint64_t kGpuAccess = uint64_t{1} << 55;   // "OS" in m1n1: set in every mapping the OS makes

// Memory attribute indices.
inline constexpr uint32_t kAttrCached = 0, kAttrDevice = 1, kAttrShared = 2;

// The protections of 9.1.1: which row of the permission table and which attribute.
enum class Protection : uint8_t {
  FwMmioRw, FwMmioRo,           // firmware RW / RO, device
  FwSharedRw, FwSharedRo,       // firmware RW / RO, uncached
  FwPrivateRw,                  // firmware RW, cached
  GpuFwSharedRw,                // both RW, uncached
  GpuFwPrivateRw,               // both RW, cached
  GpuRoFwPrivateRw,             // firmware RW, GPU RO, cached
  GpuSharedRw, GpuSharedRo, GpuSharedWo,   // GPU only, uncached (user bindings)
};
struct ProtectionBits {
  uint8_t ap, uxn, pxn, attr;
};
constexpr ProtectionBits protection_bits(Protection protection) {
  constexpr ProtectionBits kBits[] = {
      {1, 1, 0, kAttrDevice}, {1, 0, 0, kAttrDevice}, {1, 1, 0, kAttrShared}, {1, 0, 0, kAttrShared}, {1, 1, 0, kAttrCached},
      {0, 1, 1, kAttrShared}, {0, 1, 1, kAttrCached}, {1, 1, 1, kAttrCached}, {2, 1, 0, kAttrShared}, {2, 0, 0, kAttrShared}, {2, 0, 1, kAttrShared},
  };
  return kBits[static_cast<uint8_t>(protection)];
}
// Firmware-cached mappings need the firmware's cache flush before they are unmapped (9.1.4).
constexpr bool firmware_cached(Protection protection) {
  const ProtectionBits bits = protection_bits(protection);
  return bits.attr == kAttrCached && bits.ap != 2;
}

// What a combination of AP, UXN and PXN allows (the table of 9.1.1).
struct Access {
  bool firmware_read, firmware_write, gpu_read, gpu_write;
};
Access access_of(uint32_t ap, uint32_t uxn, uint32_t pxn);

constexpr uint64_t output_mask(uint32_t oas) { return ((uint64_t{1} << oas) - 1) & ~(kPageBytes - 1); }
constexpr uint64_t table_entry(uint64_t table_physical, uint32_t oas) { return (table_physical & output_mask(oas)) | kTypeValid; }
// `user`: a per-context mapping (nG set); firmware mappings are global.
constexpr uint64_t page_entry(uint64_t physical, Protection protection, bool user, uint32_t oas) {
  const ProtectionBits bits = protection_bits(protection);
  return kTypeValid | (uint64_t{bits.attr} << kAttrShift) | (uint64_t{bits.ap} << kApShift) | kAccessFlag | (user ? kNotGlobal : 0) |
         (physical & output_mask(oas)) | (bits.pxn ? kPxn : 0) | (bits.uxn ? kUxn : 0) | kGpuAccess;
}
constexpr bool entry_valid(uint64_t entry) { return (entry & kTypeMask) == kTypeValid; }
constexpr uint64_t entry_address(uint64_t entry, uint32_t oas) { return entry & output_mask(oas); }

// A TTB value: the first-level table, valid, the ASID in bits 63..48 (9.1.2).
constexpr uint64_t ttb(uint64_t table_physical, uint32_t asid) { return table_physical | 1 | (uint64_t{asid} << 48); }

// --- TLB invalidation operands (9.1.4).
constexpr uint64_t tlbi_asid_operand(uint32_t asid) { return uint64_t{asid} << 48; }
constexpr uint64_t tlbi_page_operand(uint32_t asid, uint64_t va) { return (uint64_t{asid} << 48) | ((va >> 12) & 0xFFFFFFFFFFCull); }
constexpr uint64_t tlbi_range_operand(uint32_t asid, uint32_t scale, uint32_t units, uint64_t va) {
  return (uint64_t{asid} << 48) | (uint64_t{2} << 46) | (uint64_t{scale} << 44) | (uint64_t{units - 1} << 39) | ((va >> kPageShift) & ((uint64_t{1} << 37) - 1));
}
}  // namespace uat

// The TLB maintenance the OS issues for the GPU from the CPU (outer-shareable broadcast). The kernel's is AgxCpuTlb; tests record calls.
class IAgxTlb {
 public:
  virtual void invalidate_all() = 0;                       // tlbi vmalle1os
  virtual void invalidate_asid(uint64_t operand) = 0;      // tlbi aside1os
  virtual void invalidate_page(uint64_t operand) = 0;      // tlbi vae1os
  virtual void invalidate_range(uint64_t operand) = 0;     // tlbi rvae1os
  virtual void sync() = 0;                                 // dsb sy

 protected:
  constexpr IAgxTlb() = default;
  ~IAgxTlb() = default;
};

#if defined(__aarch64__)
class AgxCpuTlb final : public IAgxTlb {
 public:
  void invalidate_all() override;
  void invalidate_asid(uint64_t operand) override;
  void invalidate_page(uint64_t operand) override;
  void invalidate_range(uint64_t operand) override;
  void sync() override;
};
#endif

// Invalidates `pages` 16 KiB pages from `va` for `asid` and ends with dsb sy: one page with vae1os, more with rvae1os in as few instructions
// as the encoding allows. Unlike the reference driver (9.1.4) the start address advances from one instruction to the next, so a range of any
// size is covered. Preceded by a full barrier, as the document's sequence requires after page-table stores.
void uat_invalidate_range(IAgxTlb& tlb, uint32_t asid, uint64_t va, uint64_t pages);
void uat_invalidate_context(IAgxTlb& tlb, uint32_t asid);

// The tables of one half (39 bits) of a UAT address space. The first-level table is given (it may lie in a reserved region, as the
// firmware's upper table does); the lower levels are allocated as 16 KiB device memory and freed by shutdown().
class AgxUatTables {
 public:
  // `upper`: the half that addresses with bits 63..39 all ones use. `oas`: the chip's output-address size.
  AgxUatTables(allocators::IAllocator& allocator, uint32_t oas, bool upper) : allocator_(allocator), tables_(allocator), oas_(oas), upper_(upper) {}
  ~AgxUatTables() { shutdown(); }
  AgxUatTables(const AgxUatTables&) = delete;
  AgxUatTables& operator=(const AgxUatTables&) = delete;

  // Uses `root` (16 KiB, at bus address `root_bus`) as the first-level table; `clear` zeroes it (a fresh context) or keeps what is there
  // (entries Apple's firmware set up). Invalid for a view that is not one whole 16 KiB table at a 16 KiB-aligned address.
  [[nodiscard]] Status attach_root(ByteView root, uint64_t root_bus, bool clear);
  // Allocates a fresh first-level table.
  [[nodiscard]] Status allocate_root();
  void shutdown();
  bool ready() const { return !root_.empty(); }
  uint64_t root_bus() const { return root_bus_; }
  uint32_t table_count() const { return static_cast<uint32_t>(tables_.count()); }

  // Maps [va, va + bytes) to [physical, ...): every page aligned, inside this half, not mapped yet (Busy otherwise, nothing changed).
  // `repeat`: map the single page at `physical` over the whole range (BIND_SINGLE_PAGE). OutOfMemory takes out what this call mapped.
  [[nodiscard]] Status map(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool user, bool repeat = false);
  // Clears the entries of [va, va + bytes); pages not mapped are passed over. Invalid for a bad range. `pages_cleared` counts the rest.
  [[nodiscard]] Status unmap(uint64_t va, uint64_t bytes, uint64_t* pages_cleared = nullptr);
  // Rewrites the entries of mapped pages with another protection (the uncached remap before a firmware flush, 9.1.4).
  [[nodiscard]] Status protect(uint64_t va, uint64_t bytes, uat::Protection protection, bool user);
  // Step 1 of the firmware-cached unmap (9.1.4): every mapped page of the range whose protection the firmware may cache gets the uncached
  // (shared) attribute, its permissions unchanged. `any` says whether one did. Invalid for a bad range.
  [[nodiscard]] Status make_uncached(uint64_t va, uint64_t bytes, bool* any);
  Optional<uint64_t> translate(uint64_t va) const;
  // The last-level entry for `va`; false if a table on the way is missing.
  [[nodiscard]] bool entry_for(uint64_t va, uint64_t* entry) const;

 private:
  [[nodiscard]] bool range_ok(uint64_t va, uint64_t bytes) const;
  uint64_t index(uint64_t va, uint32_t level) const;
  // The last-level table for `va`, allocated on the way when `create`; empty when missing or out of memory.
  ByteView leaf_table(uint64_t va, bool create);
  ByteView table_at(uint64_t bus) const;
  uint64_t load(ByteView table, uint64_t index) const;
  void store(ByteView table, uint64_t index, uint64_t value) const;

  allocators::IAllocator& allocator_;
  List<uint64_t> tables_;   // the bus address of every table this object allocated
  ByteView root_;
  uint64_t root_bus_ = 0;
  bool root_owned_ = false;
  uint32_t oas_;
  bool upper_;
};

// The handoff structure shared with the firmware (9.1.3), over the `handoff` region (uncached shared memory).
class AgxHandoff {
 public:
  static constexpr uint64_t kMagic = 0x4b1d000000000002ull;
  static constexpr uint64_t kBytes = 0x648;
  static constexpr uint32_t kFlushSlots = 65;          // 0..63 the contexts, 64 the firmware
  static constexpr uint32_t kFirmwareFlushSlot = 64;
  static constexpr uint64_t kReadyTimeoutUs = 1'000'000, kReadyPollUs = 10'000;   // 10 ms polls for at most 1000 ms
  static constexpr uint64_t kLockTimeoutUs = 1'000'000;   // a firmware that holds its side longer than this is taken as dead

  explicit AgxHandoff(ByteView region) : region_(region) {}
  [[nodiscard]] bool valid() const;

  // magic_ap, cur_slot = 0, word 0x640 = 0; under the lock, wait for magic_fw (Io after 1000 ms); zero the 65 flush slots.
  [[nodiscard]] Status initialize(driver::ITimeSource& time);
  // The Dekker lock. TimedOut when the firmware keeps its side for longer than kLockTimeoutUs (the lock is then not held).
  [[nodiscard]] Status lock(driver::ITimeSource& time);
  void unlock();

  uint32_t cur_slot() const;
  // A flush slot's fields.
  uint64_t flush_state(uint32_t slot) const;
  void set_flush(uint32_t slot, uint64_t address, uint64_t size, uint64_t state);
  void set_flush_state(uint32_t slot, uint64_t state);

 private:
  // The one place this region's bytes become typed atomics: every offset used is naturally aligned inside a region checked by valid().
  template <class T>
  T* at(uint64_t offset) const;

  ByteView region_;
};

// The TTB slots of the `ttbs` region (9.1.2): 64 pairs {TTB0, TTB1}.
class AgxTtbs {
 public:
  static constexpr uint64_t kBytes = uat::kContexts * 16;
  explicit AgxTtbs(ByteView region) : region_(region) {}
  [[nodiscard]] bool valid() const;

  // Context 0: TTB0 = the firmware's lower table | 1, TTB1 = the `pagetables` region's table | 1; every other pair zero.
  void install_firmware_context(uint64_t lower_root, uint64_t upper_root);
  // Binds a user VM to context `context` (1..63) under the handoff lock, then invalidates the context's TLB entries. On G14X TTB1 is the
  // firmware's upper table with the context's ASID; otherwise 0. Busy when the firmware is running that context (cur_slot).
  [[nodiscard]] Status bind(AgxHandoff& handoff, driver::ITimeSource& time, IAgxTlb& tlb, uint32_t context, uint64_t vm_root, bool g14x,
                            uint64_t firmware_upper_root);
  // Unbinds when a VM is destroyed: if the context still holds the VM's TTB0, both are zeroed and the context invalidated.
  [[nodiscard]] Status unbind(AgxHandoff& handoff, driver::ITimeSource& time, IAgxTlb& tlb, uint32_t context, uint64_t vm_root);
  uint64_t ttb0(uint32_t context) const;
  uint64_t ttb1(uint32_t context) const;

 private:
  uint64_t* slot(uint32_t context, uint32_t which) const;   // the one cast: 8-byte aligned inside a region checked by valid()
  ByteView region_;
};

}  // namespace hardware::agx

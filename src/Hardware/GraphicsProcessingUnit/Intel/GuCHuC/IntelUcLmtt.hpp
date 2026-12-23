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

// The local memory translation table of a discrete part's tile (docs/Hardware/Intel/GuCHuC.SrIov.md 8), PF side: it maps each VF's local
// memory (what the VF sees as offset 0 of its LMEM) to real VRAM in 2 MiB pages.
//
//   two-level (graphics IP < 12.60): root of 64 32-bit entries by VFID (entry 0 unused): bits (HAW-13):4 = page table / 64 KiB, bit 0
//       valid. Page table: one 32-bit entry per 2 MiB, bits (HAW-17):5 = VRAM / 2 MiB, bit 0 valid. HAW 35 (32 GiB per VF), or 37.
//   multi-level (graphics IP >= 12.60), HAW 48: root (level 2) of 64 64-bit entries by VFID; level 1 of 8192 64-bit entries, one per
//       32 GiB; level 0 of 16384 32-bit entries, one per 2 MiB. Directory entries: bits 35:4 = next table / 64 KiB, bit 0 valid. Leaf:
//       bits 31:5 = VRAM / 2 MiB, bit 0 valid.
//
// All tables live in VRAM, 64 KiB aligned. The root is published in LMEM_CFG (bit 31 LMEM_EN, bits 30:0 root / 64 KiB): 0xcf58 before Xe2;
// 0x48b0 from Xe2 (on the primary GT a multicast register, written to every instance); on Crescent Island also MERT_LMEM_CFG 0x1448b0.
// After entries change, every GuC of the tile does a full TLB invalidation.
//
// Tables are always whole (a VF's page table covers its HAW, its last level-0 table all 32 GiB), so that an access past the VF's size finds
// invalid entries, never memory of another table. Entries are written leaves first, then directories, then the VF's root entry; a VF is
// dropped root entry first, and its tables are given back only once the invalidation succeeded.
//
// Threads: every call takes one mutex for its whole length, owner callbacks included (they must not call back into this object).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSriov.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

inline constexpr uint64_t kLmttPageBytes = 2ull << 20;      // one leaf entry
inline constexpr uint64_t kLmttTableAlign = 64ull << 10;    // tables and LMEM_CFG/PDE address unit
inline constexpr uint32_t kLmttRootEntries = 64;            // by VFID
inline constexpr uint32_t kLmttHaw = 35, kLmttHawLarge = 37, kLmttHawMultiLevel = 48;
inline constexpr uint32_t kLmttMlL1Entries = 8192;          // one per 32 GiB
inline constexpr uint32_t kLmttMlL0Entries = 16384;         // one per 2 MiB
inline constexpr uint64_t kLmttMlL0Span = uint64_t{kLmttMlL0Entries} * kLmttPageBytes;   // 32 GiB
inline constexpr uint32_t kLmttValid = 1u << 0;

// LMEM_CFG.
inline constexpr uint32_t kLmemCfg = 0xcf58;          // before Xe2
inline constexpr uint32_t kXe2LmemCfg = 0x48b0;       // Xe2 and later
inline constexpr uint32_t kMertLmemCfg = 0x1448b0;    // Crescent Island
inline constexpr uint32_t kLmemCfgEnable = 1u << 31;
inline constexpr uint32_t kLmemCfgPointerMask = 0x7FFFFFFFu;

enum class UcLmttLayout : uint8_t { TwoLevel, MultiLevel };
constexpr bool uc_has_lmtt(const UcPlatform& p) { return p.discrete; }
constexpr UcLmttLayout uc_lmtt_layout(const UcPlatform& p) { return p.graphics_ip < 1260 ? UcLmttLayout::TwoLevel : UcLmttLayout::MultiLevel; }

// Entry encodings. The caller has checked alignment and range (uc_lmtt_* below).
constexpr uint32_t uc_lmtt2_pde(uint64_t table) { return static_cast<uint32_t>(table / kLmttTableAlign) << 4 | kLmttValid; }
constexpr uint32_t uc_lmtt2_pte(uint64_t vram) { return static_cast<uint32_t>(vram / kLmttPageBytes) << 5 | kLmttValid; }
constexpr uint64_t uc_lmttml_pde(uint64_t table) { return (table / kLmttTableAlign) << 4 | kLmttValid; }
constexpr uint32_t uc_lmttml_pte(uint64_t vram) { return static_cast<uint32_t>(vram / kLmttPageBytes) << 5 | kLmttValid; }
constexpr uint32_t uc_lmem_cfg(uint64_t root) { return kLmemCfgEnable | (static_cast<uint32_t>(root / kLmttTableAlign) & kLmemCfgPointerMask); }

struct UcLmttBlock {
  ByteView cpu;          // the CPU's mapping of the block
  uint64_t vram = 0;     // device address of cpu[0] in the tile's VRAM
  uint64_t cookie = 0;   // the owner's own handle, returned to release()
};

// A run of the VF's local memory: `bytes` of VRAM at `vram`, both multiples of 2 MiB.
struct UcLmttExtent {
  uint64_t vram = 0, bytes = 0;
};

class IUcLmttOwner {
 public:
  // A zeroed block of the tile's VRAM of at least `bytes`, 64 KiB aligned, mapped for the CPU. False when there is none.
  [[nodiscard]] virtual bool allocate_table(uint64_t bytes, UcLmttBlock* out) = 0;
  virtual void release_table(const UcLmttBlock& block) = 0;
  // The CPU wrote `range` of a table: make it visible to the device (write-combining flush).
  virtual void table_written(ConstByteView range) = 0;
  // Xe2 primary GT: write `value` to the multicast register `offset` in every instance (the GT's steering is the owner's).
  virtual void multicast_write32(uint32_t offset, uint32_t value) = 0;
  // A full GuC TLB invalidation on every GuC of the tile (UcTlb on each GT). False when one failed.
  [[nodiscard]] virtual bool invalidate_lmtt() = 0;

 protected:
  ~IUcLmttOwner() = default;
};

enum class UcLmttStatus : uint8_t {
  Ok,
  NotDiscrete,      // integrated parts have no LMTT
  NotReady,         // init() has not run (or failed)
  BadVf,            // not 1..63
  BadSize,          // 0, not a multiple of 2 MiB, or more than the layout maps per VF
  BadAddress,       // an offset or extent not 2 MiB aligned, VRAM beyond what the entries can hold, or an extent that wraps
  OutOfMemory,      // no VRAM for a table
  BadTable,         // the owner gave a table that is too small, misaligned or beyond what a directory entry or LMEM_CFG can hold
  AlreadyPrepared,  // prepare() twice without drop()
  NotPrepared,
  OutOfRange,       // the extents go past the size given to prepare()
  InvalidateFailed, // the TLB invalidation failed (after drop(): the tables are kept until a drop() succeeds)
  ReadBackMismatch, // LMEM_CFG did not read back what was written (media GT of media version 35 and later)
};
const char* uc_lmtt_status_name(UcLmttStatus status);

struct UcLmttOptions {
  bool large_haw = false;   // two-level layout with HAW 37 (128 GiB per VF) instead of 35
};

class UcLmtt {
 public:
  UcLmtt(IUcLmttOwner& owner, const UcPlatform& platform, const UcLmttOptions& options = UcLmttOptions());
  ~UcLmtt();
  UcLmtt(const UcLmtt&) = delete;
  UcLmtt& operator=(const UcLmtt&) = delete;

  // The root table.
  [[nodiscard]] UcLmttStatus init();
  // LMEM_CFG of one GT of the tile (`gt_platform` tells primary or media), after init() and after every hardware reset.
  [[nodiscard]] UcLmttStatus program(driver::IRegisterSpace& gt, const UcPlatform& gt_platform);
  // The tables for `bytes` of local memory of `vfid` (all entries invalid), linked into the root.
  [[nodiscard]] UcLmttStatus prepare(uint32_t vfid, uint64_t bytes);
  // Maps the VF's local memory from `offset` on to `extents`, one after the other.
  [[nodiscard]] UcLmttStatus populate(uint32_t vfid, uint64_t offset, ArrayView<const UcLmttExtent> extents);
  // Unlinks the VF, invalidates, and gives its tables back.
  [[nodiscard]] UcLmttStatus drop(uint32_t vfid);
  // Gives every table back (the root included). LMEM_CFG must have been turned off or the device reset before.
  void release();

  // Walks the tables as the hardware does: the VRAM address behind `offset` of `vfid`'s local memory; false when not mapped.
  [[nodiscard]] bool translate(uint32_t vfid, uint64_t offset, uint64_t* vram) const;

  UcLmttLayout layout() const { return layout_; }
  uint32_t haw() const { return haw_; }
  uint64_t max_vf_bytes() const { return uint64_t{1} << haw_; }
  uint64_t root_vram() const { return root_.vram; }
  uint64_t prepared_bytes(uint32_t vfid) const;

 private:
  struct Vf {
    UcLmttBlock directory;   // multi-level: the level-1 table
    UcLmttBlock leaves;      // two-level: the page table; multi-level: the level-0 tables, one after the other
    uint64_t bytes = 0;
    uint32_t l0_tables = 0;
    bool prepared = false;
  };
  [[nodiscard]] UcLmttStatus allocate(uint64_t bytes, uint64_t address_limit, UcLmttBlock* out);
  void free_block(UcLmttBlock* block);
  void free_vf(Vf& vf);
  uint64_t leaf_table_bytes() const;
  uint64_t vram_limit() const;   // first VRAM address a leaf cannot hold
  uint64_t table_limit() const;  // first table address a directory entry cannot hold

  IUcLmttOwner& owner_;
  const UcPlatform platform_;
  const UcLmttLayout layout_;
  const uint32_t haw_;
  mutable kernel::Mutex mutex_;
  UcLmttBlock root_;
  bool ready_ = false;
  Vf vf_[kUcMaxVfs + 1];
};

}  // namespace hardware::intel_uc

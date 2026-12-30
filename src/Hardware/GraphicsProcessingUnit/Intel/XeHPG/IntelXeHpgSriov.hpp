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

// The SR-IOV pieces of the physical-function driver that need no GuC (docs/Hardware/Intel/XeHPG.md 13.4), ATS-M only:
//
//  - detecting a virtual function (VF_CAP_REG 0x1901f8 bit 0) and the number of VFs the function may enable (0 off ATS-M);
//  - GGTT partitioning: the entries the PF hands to VF n carry n in bits 11:2 and the present bit, written through IntelMemGgtt;
//  - the two-level local memory translation table (LMTT) of version 12.55: a root directory of 64 four-byte entries (index = VF, entry 0
//    unused), each with bit 0 valid and the page table's local-memory address in 64 KiB units in bits 24:4; page tables of four-byte
//    entries, one per 2 MiB of the VF's memory, bit 0 valid and the physical address in 2 MiB units in bits 20:5 (the 37-bit hardware
//    layout; the 35-bit variant keeps the top two bits of each pointer zero and has 16384 instead of 65536 entries per table). Tables
//    live in 64 KiB-aligned, CPU-visible local memory and are written through the BAR 2 window; LMEM_CFG (0xcf58) = bit 31 | directory
//    / 64 KiB turns the table on.
//
// Giving the GuC the VF's resources (GGTT range, contexts, doorbells, local memory) through the provisioning KLVs, and so any VF that
// runs, needs the running GuC (item G4b): this file only builds what the GuC is then told about.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgLocalMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint32_t kVfCapReg = 0x1901f8;
inline constexpr uint32_t kVfCapIsVf = 1u << 0;
inline constexpr uint32_t kLmemCfg = 0xcf58;
inline constexpr uint32_t kLmemCfgEnable = 1u << 31;
inline constexpr uint32_t kLmemCfgDirectoryMask = 0x7fffffffu;   // LMTT_DIR_PTR, bits 30:0: the directory address / 64 KiB

inline constexpr uint32_t kSriovMaxVfs = 63;                  // root entries 1 to 63 (entry 0 is the PF's and unused)
inline constexpr uint32_t kLmttRootEntries = 64;
inline constexpr uint32_t kLmttEntryBytes = 4;
inline constexpr uint64_t kLmttTableAlignment = 64 * 1024;    // the directory and the page tables; also the unit of a root pointer
inline constexpr uint64_t kLmttPageBytes = 2ull << 20;        // VF memory per page-table entry; also the unit of a PTE pointer
inline constexpr uint32_t kLmttValid = 1u << 0;
inline constexpr uint64_t kGgttVfShift = 2;                   // GGTT entry bits 11:2: the owning VF (0 = the PF)
inline constexpr uint64_t kGgttVfMask = 0x3ffull << kGgttVfShift;
inline constexpr uint64_t kGgttPresent = 1;

// Whether the function is a virtual function. Dead when the register reads all-ones.
[[nodiscard]] XeHpgStatus detect_virtual_function(driver::IRegisterSpace& bar0, bool* is_vf);
// The VFs the PF may enable: on ATS-M what the SR-IOV capability advertises (TotalVFs), at most kSriovMaxVfs; 0 on every other part
// (13.4: xe sets the total to 0 on a function of this family that is not an SR-IOV PF).
uint32_t sriov_total_vfs(const XeHpgIdentity& identity, uint16_t advertised);

// --- GGTT partitioning
// The entry of a GGTT page handed to `vf`: vf << 2 | present (the VF fills in addresses through its own view). Unsupported off ATS-M,
// BadArgument for vf 0 or above kSriovMaxVfs.
[[nodiscard]] XeHpgStatus ggtt_vf_entry(const XeHpgIdentity& identity, uint32_t vf, uint64_t* entry);
// The owner of a GGTT entry (bits 11:2).
constexpr uint32_t ggtt_entry_vf(uint64_t entry) { return static_cast<uint32_t>((entry & kGgttVfMask) >> kGgttVfShift); }
// Hands [address, address + bytes) of `ggtt` (pages, inside one allocation or reservation the PF made) to `vf`, then flushes. The
// checks of ggtt_vf_entry; BadArgument for an unaligned or empty range; IntelMemGgtt's status otherwise. Giving it back to the PF is
// IntelMemGgtt::unbind (the entries go back to the scratch page).
[[nodiscard]] XeHpgStatus assign_ggtt_to_vf(const XeHpgIdentity& identity, intel_mem::IntelMemGgtt& ggtt, uint64_t address, uint64_t bytes,
                                            uint32_t vf);

// --- LMTT
enum class LmttWidth : uint8_t { Bits37, Bits35 };
struct LmttFormat {
  uint32_t root_high_bit;      // 24 (37-bit) or 22 (35-bit): the root pointer is bits high:4
  uint32_t pte_high_bit;       // 20 or 18: the PTE pointer is bits high:5
  uint32_t entries_per_table;  // 65536 or 16384
  uint64_t space_bytes;        // 2^37 or 2^35: local memory and every VF's space lie below it
};
LmttFormat lmtt_format(LmttWidth width);
inline uint64_t lmtt_table_bytes(LmttWidth width) { return uint64_t{lmtt_format(width).entries_per_table} * kLmttEntryBytes; }
// The encoders. False for an address not aligned to its unit (64 KiB, 2 MiB) or not below the width's space.
[[nodiscard]] bool lmtt_root_entry(LmttWidth width, uint64_t page_table, uint32_t* entry);
[[nodiscard]] bool lmtt_page_entry(LmttWidth width, uint64_t physical, uint32_t* entry);
// The decoders (0 for an entry without the valid bit).
uint64_t lmtt_root_address(LmttWidth width, uint32_t entry);
uint64_t lmtt_page_address(LmttWidth width, uint32_t entry);
// LMEM_CFG for a directory at `directory` (64 KiB aligned, below the space): bit 31 | directory / 64 KiB. False otherwise.
[[nodiscard]] bool lmem_cfg_value(LmttWidth width, uint64_t directory, uint32_t* value);

class XeHpgLmtt {
 public:
  // `window` is the CPU's view of local memory (BAR 2: local offset o at window offset o, as far as the window reaches); the tables are
  // allocated CPU-visible from `local`. The 37-bit layout is the hardware's (13.4); the 35-bit one is only valid while everything stays
  // below 32 GiB.
  XeHpgLmtt(const XeHpgIdentity& identity, XeHpgLocalMemory& local, driver::IRegisterSpace& window, LmttWidth width = LmttWidth::Bits37)
      : identity_(identity), local_(local), window_(window), width_(width) {}
  XeHpgLmtt(const XeHpgLmtt&) = delete;
  XeHpgLmtt& operator=(const XeHpgLmtt&) = delete;
  ~XeHpgLmtt() { shutdown(); }

  // Allocates the directory and writes its 64 entries invalid. Unsupported off ATS-M; Busy when initialized already; the allocator's
  // NoSpace / NotReady; Invalid when the window does not reach the directory; Dead when the directory reads back all-ones.
  [[nodiscard]] XeHpgStatus initialize();
  // LMEM_CFG with the directory and the enable bit, read back. NotReady before initialize(); NoWake; Dead (all-ones) or Invalid (another
  // value) on the read-back.
  [[nodiscard]] XeHpgStatus enable(intel_mem::IntelMemUncore& primary);
  // LMEM_CFG 0 (the table off), read back.
  [[nodiscard]] XeHpgStatus disable(intel_mem::IntelMemUncore& primary);
  // Gives every page table and the directory back to the allocator (after disable(): the hardware must no longer walk them).
  void shutdown();

  // Maps VF `vf`'s local memory: its 2 MiB page i to the physical local-memory offset chunks[i] (2 MiB aligned, inside the usable
  // memory; the caller allocated them and owns them). Unused entries of the table are written invalid, the root entry last.
  // BadArgument for vf 0 or above kSriovMaxVfs, no chunks or more than a table holds, a chunk not aligned or outside; Busy when the VF
  // has a table already (release it first); NotReady before initialize(); the allocator's NoSpace; Invalid when the window does not
  // reach the table; Dead when the root entry reads back all-ones (nothing left behind on any failure).
  [[nodiscard]] XeHpgStatus assign(uint32_t vf, ArrayView<const uint64_t> chunks);
  // Takes VF `vf`'s table out: the root entry invalid first, then the table freed. BadArgument for a VF without one. The VF must not be
  // running (the GuC stops it before its memory is taken: G4b).
  [[nodiscard]] XeHpgStatus release(uint32_t vf);

  // The physical local-memory offset of byte `offset` of VF `vf`'s memory, by walking the tables in local memory as the hardware does.
  Optional<uint64_t> translate(uint32_t vf, uint64_t offset);
  bool ready() const { return directory_.bytes != 0; }
  uint64_t directory() const { return directory_.offset; }
  uint64_t table_of(uint32_t vf) const;
  LmttWidth width() const { return width_; }

 private:
  bool window_reaches(uint64_t offset, uint64_t bytes) const;
  void write_entry(uint64_t table, uint32_t index, uint32_t value) { window_.write32(table + uint64_t{index} * kLmttEntryBytes, value); }
  uint32_t read_entry(uint64_t table, uint32_t index) { return window_.read32(table + uint64_t{index} * kLmttEntryBytes); }
  void clear_table(uint64_t table, uint64_t bytes);
  void shutdown_locked();

  XeHpgIdentity identity_;   // a copy: the identity is small and the caller's may be a temporary
  XeHpgLocalMemory& local_;
  driver::IRegisterSpace& window_;
  LmttWidth width_;
  LocalAllocation directory_;
  LocalAllocation tables_[kLmttRootEntries] = {};   // tables_[vf]; [0] unused
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_xehpg

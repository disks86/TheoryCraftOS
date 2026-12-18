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

#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.hpp"

namespace hardware {

// 4 KiB pages of the video memory handed out and taken back: one carve-out block (the carve-out itself never takes memory back) cut into pages,
// for GPU page tables and the MES's queue descriptors and contexts. Pages are zeroed when handed out. Owned by one driver; not for sharing
// between cores.
class AmdCarvePagePool {
 public:
  static constexpr uint32_t kMostPages = 1024;
  static constexpr uint64_t kPageBytes = 4096;

  // Takes `pages` (at most kMostPages) from `memory`. False if there is no room or it was set up already.
  [[nodiscard]] bool init(AmdCarveOut& memory, uint32_t pages);
  bool valid() const { return memory_ != nullptr; }
  // A zeroed page, or an empty block when every page is out.
  [[nodiscard]] AmdCarveOut::Block take();
  // Gives back a page this pool handed out; anything else (or a page already given back) is refused.
  [[nodiscard]] bool give_back(const AmdCarveOut::Block& page);
  // The pool's page at system address `physical` (its start), or an empty block.
  AmdCarveOut::Block page_at(uint64_t physical) const;
  uint32_t free_pages() const { return free_; }
  uint32_t pages() const { return pages_; }
  AmdCarveOut& memory() const { return *memory_; }

 private:
  AmdCarveOut* memory_ = nullptr;
  AmdCarveOut::Block block_;
  uint32_t pages_ = 0, free_ = 0;
  uint64_t used_[kMostPages / 64] = {};   // a bit per page: handed out
};

// One process's GPU address space on graphics 11 (amdgpu_vm with gmc_v11_0's layout): a 48-bit space in 4 KiB pages through four levels of
// 512-entry tables (PDB2, PDB1, PDB0, PTB: amdgpu_vm_adjust_size(256 TiB, 9, 3, 48), no further translation), the tables in the video memory.
// A PDE holds the next table's system address with VALID (gmc_v11_0_get_vm_pde for a table in the video memory); a PTE holds the page's system
// address (vram_base_offset plus its offset) with VALID, READABLE, WRITEABLE, EXECUTABLE and the memory type (gmc_v11_0_get_vm_pte). The MES
// loads the root (root_pde) into the VMID it gives a queue of this process.
// Drops one VMID's translations from the TLBs of every hub the GPU has (the device owns the hubs): invalidation engine 17, the engine amdgpu's
// kernel flushes use, with the flush type given. False if a hub did not acknowledge.
class AmdTlbFlusher {
 public:
  [[nodiscard]] virtual bool flush_vmid(uint32_t vmid, uint32_t flush_type) = 0;

 protected:
  ~AmdTlbFlusher() = default;
};

class AmdGpuVm {
 public:
  enum class Error : uint8_t { None, NoMemory, BadAddress, Overlap, NotMapped, BadState };
  // gmc_v11_0's PTE bits (amdgpu_vm.h).
  static constexpr uint64_t kValid = 1ull << 0, kSystem = 1ull << 1, kSnooped = 1ull << 2, kExecutable = 1ull << 4, kReadable = 1ull << 5,
                            kWriteable = 1ull << 6;
  static constexpr uint32_t kMtypeShift = 48;   // AMDGPU_PTE_MTYPE_NV10
  enum class Mtype : uint8_t { NonCoherent = 0, Write = 1, Coherent = 2, Uncached = 3 };
  struct Access {
    bool read = true, write = false, execute = false;
    Mtype mtype = Mtype::NonCoherent;
  };
  // amdgpu's VA hole: the low half of the 48-bit space is what a process maps (AMDGPU_GMC_HOLE_START).
  static constexpr uint64_t kVaEnd = 1ull << 47, kPages = 1ull << 36;
  static constexpr uint32_t kLevels = 4, kEntries = 512;

  AmdGpuVm() = default;
  ~AmdGpuVm() { destroy(); }
  AmdGpuVm(const AmdGpuVm&) = delete;
  AmdGpuVm& operator=(const AmdGpuVm&) = delete;

  // An empty space: the root table from `pool`.
  [[nodiscard]] Error create(AmdCarvePagePool& pool);
  // Gives every table back to the pool. The space must no longer be in use by any queue.
  void destroy();
  bool valid() const { return root_.valid(); }

  // Maps `bytes` (whole pages) of `block` from `offset` at `va`. Refused without change if any page is mapped already (Overlap), if the range
  // leaves the low half or the block (BadAddress), or if a table cannot be had (NoMemory: what was mapped by this call is taken back).
  [[nodiscard]] Error map(uint64_t va, const AmdCarveOut::Block& block, uint64_t offset, uint64_t bytes, Access access);
  // Makes `bytes` (whole pages) at `va` invalid. NotMapped if any page in it was not mapped (the others are unmapped anyway). The GPU may keep
  // the old translation until its TLBs are flushed for this space's PASID.
  [[nodiscard]] Error unmap(uint64_t va, uint64_t bytes);
  // The PTE for `va`, 0 if nothing is mapped there.
  uint64_t pte(uint64_t va) const;
  // amdgpu_gmc_pd_addr: the root table's system address with VALID, as the MES wants it in ADD_QUEUE's page_table_base_addr.
  uint64_t root_pde() const { return root_.physical | kValid; }
  // Tables in use (the root included).
  uint32_t tables() const { return tables_; }

 private:
  static uint32_t index(uint64_t va, uint32_t level) { return static_cast<uint32_t>(va >> (39 - 9 * level)) & (kEntries - 1); }
  uint64_t entry(const AmdCarveOut::Block& table, uint32_t i) const;
  void set_entry(const AmdCarveOut::Block& table, uint32_t i, uint64_t value) const;
  // The PTB for `va`, made if `make`; empty if there is none (or none could be had).
  AmdCarveOut::Block leaf(uint64_t va, bool make);
  void free_table(const AmdCarveOut::Block& table, uint32_t level);

  AmdCarvePagePool* pool_ = nullptr;
  AmdCarveOut::Block root_;
  uint32_t tables_ = 0;
};

}  // namespace hardware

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

// A GPU virtual address space of every NVIDIA MMU format (docs/Hardware/Nvidia/MemoryAndFifo.md 9.4, 9.5 and 9.6): the page-table walker
// that allocates and fills the tables of the NV50, GF100, VER2 and VER3 formats, maps and unmaps pages of every size the format has (4 KiB,
// the 16/64/128 KiB big pages, the VER2/VER3 2 MiB PD0 pages), keeps the GK104+ LPT "use the small-page table" markers in step with the
// small pages under each big page, writes the GM200+/VER2/VER3 sparse markers at the highest level a sparse region covers whole, and on
// the NV50 family copies every PDE into each instance block joined to the space (the NV50 page directory is a per-instance copy, not a
// pointer). The PageTableBuilder of the shared layer cannot be used: these formats have dual PDEs pointing at two sibling tables, 128-bit
// entries, and (NV50) a page size chosen per PDE.
//
// The tables live in memory the caller provides through INvMemFifoTableMemory (VRAM seen through BAR2 or the PRAMIN window, or system
// memory). Entries are written as two 32-bit halves, the half holding the valid bit last when an entry becomes valid and first when it
// stops being valid, so a walker never sees half an entry. TLB invalidation after map()/unmap() is the caller's (nvmf_tlb_invalidate,
// nvmf_nv50_tlb_flush): the space does not know which engines use it. Tables a change empties are kept until shutdown(), so no table
// is freed while a TLB may still hold a path through it.
//
// Not synchronized: the owner of the space serializes. map() allocates, so not under a spin lock or in an interrupt handler.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

// One page table (or page directory) in GPU-visible memory.
struct NvMemFifoTable {
  uint64_t address = 0;                                   // where the GPU finds it
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;   // VRAM, coherent or non-coherent system memory
  ByteView view;                                          // the CPU's view of it, at least the size asked for
  uint64_t handle = 0;                                    // the memory's own reference, passed back to free_table
};

// Where the tables come from. Implemented by the family unit (or a test).
class INvMemFifoTableMemory {
 public:
  // `bytes` of memory aligned to `align` (a power of two, 256 to 4096 here). The content may be anything: the space fills it. False when
  // there is no memory.
  [[nodiscard]] virtual bool allocate_table(uint64_t bytes, uint32_t align, NvMemFifoTable* out) = 0;
  virtual void free_table(const NvMemFifoTable& table) = 0;
  // A change to the tables is complete: flush the CPU's writes on their way to the GPU (the BAR flush of 6.2 for VRAM tables). Called once
  // at the end of every call that wrote entries, before it returns.
  virtual void tables_written() {}

 protected:
  constexpr INvMemFifoTableMemory() = default;
  ~INvMemFifoTableMemory() = default;
};

struct NvMemFifoSpaceConfig {
  uint64_t start = 0;            // the first address of the space (NV50 BAR2: 4 GiB), 4 KiB aligned
  uint64_t bytes = 0;            // its size, a multiple of 4 KiB; start + bytes within the format's VA bits
  uint32_t big_page_bytes = 0;   // GF100-GM20x: 64 or 128 KiB (0: 128 KiB before GM200, 64 KiB from GM200); ignored otherwise
  uint64_t stolen_base = 0;      // MCP7x/MCP89: the stolen-memory base (0x100e10 << 12) that "VRAM" mappings are offset by (9.5.1)
};

enum class NvMemFifoMapResult : uint8_t {
  Done,
  OutOfMemory,        // a table could not be allocated: what this call mapped has been taken out again
  BadRange,           // not aligned to the page size, empty, outside the space, or (unmap) cutting a larger page
  BadArgument,        // an invalid kind, an aperture the page size cannot map, a field the PTE cannot hold, a short page list
  AlreadyMapped,      // part of the range is mapped: nothing changed
  PageSizeConflict,   // NV50: the 512 MiB PDE already holds a table of another page size with pages in it
  Unsupported,        // the format has no such thing (sparse before GM200, a 2 MiB page before GP100, 16 KiB pages outside GT215)
  NotReady,
};
const char* nvmf_map_result_name(NvMemFifoMapResult result);

// One map() request.
struct NvMemFifoMapRequest {
  uint64_t va = 0;
  uint64_t bytes = 0;
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;
  uint64_t physical = 0;                 // the first page of a physically contiguous range (VRAM: its offset in VRAM)
  ArrayView<const uint64_t> pages;       // or: one physical address per page (non-empty: `page_shift` must be given)
  uint8_t page_shift = 0;                // 12, 14 (GT215-class NV50), 16, 17 (GF100 128 KiB), 21 (VER2/VER3); 0: the largest that fits
  uint8_t kind = 0;                      // the storage kind (9.5.5); validated and, for compressed kinds, possibly replaced
  uint8_t nv50_comp = 0;                 // NV50: compression mode 0-2
  bool tags = false;                     // compression tags back this mapping, starting at `comptag_first`
  uint32_t comptag_first = 0;
  // The PTE bits the caller chooses: read_only, privileged, volatile_, encrypted, atomic_disable, access_counting, lock, read_disable,
  // write_disable, peer. The address, kind, aperture, compression and markers are the space's.
  NvMemFifoPte attributes;
};

// What translate() finds.
struct NvMemFifoTranslation {
  NvMemFifoPte pte;          // the decoded entry
  uint8_t page_shift = 0;    // the page size that maps the address
  uint64_t physical = 0;     // pte.address + the offset inside the page
};

class NvMemFifoAddressSpace {
 public:
  static constexpr uint32_t kMaxSparse = 64;   // sparse regions at one time

  NvMemFifoAddressSpace(allocators::IAllocator& allocator, INvMemFifoTableMemory& memory);
  ~NvMemFifoAddressSpace();
  NvMemFifoAddressSpace(const NvMemFifoAddressSpace&) = delete;
  NvMemFifoAddressSpace& operator=(const NvMemFifoAddressSpace&) = delete;

  // Allocates and fills the root (GF100+; the NV50 root is the shadow page directory). False for a chip without an MMU, a GSP-only chip
  // whose page tables the host does build (VER3 is allowed: the host builds them, 9.5.4), a bad range or big page size, or no memory.
  [[nodiscard]] bool initialize(const NvMemFifoChip& chip, const NvMemFifoSpaceConfig& config);
  // Frees every table. Every instance block must have been unbound (or parted) and the TLBs flushed.
  void shutdown();
  bool ready() const { return ready_; }

  uint64_t start() const { return start_; }
  uint64_t end() const { return end_; }
  uint32_t big_page_bytes() const { return levels_.big_page_bytes; }
  const NvMemFifoLevels& levels() const { return levels_; }
  uint32_t table_count() const { return static_cast<uint32_t>(nodes_.count()); }

  // GF100+: the root for the instance block (nvmf_bind_instance_pdb): address, aperture, VOL for coherent system memory, the big page size
  // bit, limit = end - 1. Empty on NV50 (join() instead) or before initialize().
  [[nodiscard]] Optional<NvMemFifoPdb> pdb() const;

  // NV50 family: copies the space's PDEs (the indices its range covers) into the instance block (its CPU view, from offset 0: the page
  // directory is at chip.nv50_pd_offset) and keeps it, so later PDE changes reach it too. Several spaces may join one block when their
  // ranges do not share a PDE (BAR1 and BAR2 in the BAR block, 9.4). False outside the NV50 family, for a block too small, or when the
  // block is already joined.
  [[nodiscard]] bool join(ByteView block);
  // Forgets the block and writes the unused PDE into the indices the space covers. False if it was not joined.
  [[nodiscard]] bool part(ByteView block);
  uint32_t joined() const { return static_cast<uint32_t>(joined_.count()); }

  [[nodiscard]] NvMemFifoMapResult map(const NvMemFifoMapRequest& request);
  // Takes [va, va + bytes) out; pages that are not mapped are passed over. Refused (nothing changed) when the range would cut a big or 2 MiB
  // page. Inside a sparse region the entries return to the sparse marker.
  [[nodiscard]] NvMemFifoMapResult unmap(uint64_t va, uint64_t bytes);
  // Allocates every table [va, va + bytes) needs for pages of `page_shift` (4 KiB, or the big page size) without mapping anything: the
  // NV50 and GF100+ BAR2 spaces must never allocate while in use, since tables are themselves written through BAR2 (7.5, 7.6).
  [[nodiscard]] NvMemFifoMapResult preallocate(uint64_t va, uint64_t bytes, uint8_t page_shift = 12);

  // Sparse regions (GM200+ and VER2/VER3, 9.5.2-9.5.4): addresses inside read as zero and ignore writes instead of faulting, where nothing
  // is mapped. Aligned to the big page size; regions must not overlap. clear_sparse() takes exactly a region set_sparse() made.
  [[nodiscard]] NvMemFifoMapResult set_sparse(uint64_t va, uint64_t bytes);
  [[nodiscard]] NvMemFifoMapResult clear_sparse(uint64_t va, uint64_t bytes);
  uint32_t sparse_count() const { return static_cast<uint32_t>(sparse_.count()); }

  // The page that maps `va`, if one does.
  [[nodiscard]] Optional<NvMemFifoTranslation> translate(uint64_t va) const;
  // The raw entry the walk ends at for `va` with a page of `page_shift` (12, the big size, 21): for tests and fault reports. Empty when a
  // table on the way is missing.
  [[nodiscard]] Optional<uint64_t> entry(uint64_t va, uint8_t page_shift) const;
  // The raw 64-bit entry (low quadword for a dual entry) of directory level `level` (0 = root) for `va`. NV50: the shadow PDE.
  [[nodiscard]] Optional<uint64_t> directory_entry(uint64_t va, uint32_t level) const;

 private:
  struct Node;
  struct Range {
    uint64_t start = 0;
    uint64_t end = 0;
  };
  // The leaf tables of a dual entry: [0] the big-page table (NV50: the 64/16 KiB table), [1] the small-page table.
  static constexpr uint32_t kBig = 0;
  static constexpr uint32_t kSmall = 1;

  uint32_t dual_level() const { return levels_.count - 2; }
  bool nv50() const { return chip_.mmu == NvMemFifoMmuFormat::Nv50; }
  bool has_2m() const { return chip_.mmu == NvMemFifoMmuFormat::Ver2 || chip_.mmu == NvMemFifoMmuFormat::Ver3; }
  bool lpt_marker() const { return chip_.at_least(NvMemFifoGeneration::Kepler) && !nv50(); }
  uint8_t big_shift() const;
  bool page_shift_ok(uint8_t shift) const;
  bool aperture_ok(uint8_t shift, NvMemFifoAperture aperture) const;

  // Sparse ranges.
  bool covered(uint64_t start, uint64_t bytes) const;
  bool touched(uint64_t start, uint64_t bytes) const;

  // Tables.
  Node* new_node(uint32_t level, uint8_t leaf, uint8_t page_shift, uint64_t base, uint64_t entries, uint64_t entry_bytes, uint32_t align);
  [[nodiscard]] bool fill_upper(Node* node);
  [[nodiscard]] bool fill_leaf(Node* node, Node* dual, uint64_t dual_index);
  Node* child(const Node* node, uint64_t index) const;
  Node* leaf(const Node* dual, uint64_t index, uint32_t which) const;
  void set_child(Node* node, uint64_t index, Node* value);
  void set_leaf(Node* dual, uint64_t index, uint32_t which, Node* value);
  // Descends to the dual-level node for `va`, creating directories when `create`; null when missing or out of memory (`oom` set).
  Node* dual_for(uint64_t va, bool create, bool* oom);
  // The leaf table of `which` under the dual entry, created when `create` (NV50: of page size `shift`).
  Node* leaf_for(Node* dual, uint64_t index, uint32_t which, uint8_t shift, bool create, bool* oom);

  // Entries.
  [[nodiscard]] bool write64(const Node* node, uint64_t index, uint64_t value, bool becomes_valid);
  uint64_t read64(const Node* node, uint64_t index, uint32_t half = 0) const;
  [[nodiscard]] bool write_upper(Node* node, uint64_t index);
  [[nodiscard]] bool write_dual(Node* dual, uint64_t index);
  [[nodiscard]] bool write_nv50_pde(uint64_t index, uint64_t value);
  NvMemFifoDualPde read_dual(const Node* dual, uint64_t index) const;
  bool two_mib(const Node* dual, uint64_t index) const;
  uint64_t empty_pte(uint64_t va, uint64_t bytes, bool lpt, bool small_pages) const;
  bool pte_valid(uint64_t entry) const;
  uint32_t small_pages_in(const Node* dual, uint64_t index, uint64_t big_va) const;
  [[nodiscard]] bool refresh_lpt(Node* dual, uint64_t index, uint64_t big_va);

  NvMemFifoMapResult check_free(uint64_t va, uint64_t bytes, uint8_t shift) const;
  NvMemFifoMapResult map_pages(const NvMemFifoMapRequest& r, uint8_t shift, const NvMemFifoKindChoice& kind, uint64_t* done);
  bool encode_page(const NvMemFifoMapRequest& r, const NvMemFifoKindChoice& kind, uint8_t shift, uint64_t offset, uint8_t contiguous,
                   uint64_t* out) const;
  void unmap_range(uint64_t va, uint64_t bytes);
  void fix_contiguous(Node* table, uint64_t first, uint64_t last);
  [[nodiscard]] bool refresh(uint64_t va, uint64_t bytes);
  [[nodiscard]] bool refresh_node(Node* node, uint64_t va, uint64_t end);
  [[nodiscard]] bool refresh_dual(Node* dual, uint64_t va, uint64_t end);

  allocators::IAllocator& allocator_;
  INvMemFifoTableMemory& memory_;
  NvMemFifoChip chip_;
  NvMemFifoLevels levels_;
  uint64_t start_ = 0;
  uint64_t end_ = 0;
  uint64_t stolen_base_ = 0;
  Node* root_ = nullptr;
  Hive<Node> nodes_;
  List<uint64_t> nv50_pd_;      // NV50: the shadow page directory (2048 PDEs)
  List<ByteView> joined_;       // NV50: the instance blocks the PDEs are copied into
  List<Range> sparse_;
  bool ready_ = false;
};

// The NV50 BAR spaces of 7.5 steps 2 and 6 in the BAR instance block: BAR2 at 4 GiB with all of its 4 KiB tables allocated up front, BAR1
// at 0, both joined to `bars.block` (whose whole page directory is first set to the unused PDE). Then nvmf_nv50_bar_setup() programs the
// registers. False outside the NV50 family, for a block or sizes that do not fit, or out of memory.
[[nodiscard]] bool nvmf_nv50_bar_spaces(const NvMemFifoChip& chip, ByteView block, uint64_t bar1_bytes, uint64_t bar2_bytes,
                                        NvMemFifoAddressSpace& bar1, NvMemFifoAddressSpace& bar2);

// Writes the unused PDE into all 2048 entries of an NV50-family instance block's page directory.
[[nodiscard]] bool nvmf_nv50_clear_page_directory(const NvMemFifoChip& chip, ByteView block);

}  // namespace hardware::nv_memfifo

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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using F = NvMemFifoMmuFormat;
using R = NvMemFifoMapResult;

constexpr uint64_t kSmallPage = 4096;
constexpr uint8_t kSmallShift = 12;
constexpr uint8_t k2MShift = 21;
constexpr uint32_t kNv50Pdes = 2048;            // 9.5.1: 2^11 PDEs of 8 bytes, 512 MiB each
constexpr uint8_t kNv50PdeShift = 29;
constexpr uint32_t kNv50PdBytes = 0x4000;

constexpr bool is_system(A a) { return a == A::SystemCoherent || a == A::SystemNonCoherent; }
constexpr uint64_t page_bytes(uint8_t shift) { return uint64_t{1} << shift; }
constexpr uint64_t align_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }

// Every format here keeps the valid (NV50: present) bit of a PTE in bit 0 (9.5.1-9.5.4), so the walk tests it without a full decode.
constexpr bool valid_pte(uint64_t entry) { return (entry & 1) != 0; }

}  // namespace

struct NvMemFifoAddressSpace::Node {
  explicit Node(allocators::IAllocator& allocator) : children(allocator) {}
  NvMemFifoTable table;
  uint64_t base = 0;         // the VA of entry 0
  uint64_t entries = 0;
  uint8_t entry_bytes = 8;
  uint8_t level = 0;         // directory level (0 = root); leaves: the dual level they hang under
  uint8_t leaf = 0;          // 0 directory, 1 big-page table, 2 small-page table
  uint8_t shift = 0;         // what one entry covers: 1 << shift bytes
  uint8_t nv50_table_size = 0;
  bool memory = true;        // false for the NV50 root, whose entries are the shadow page directory
  uint64_t used = 0;         // leaves: valid PTEs
  List<Node*> children;      // directories: one per entry; the dual level: two per entry ([2i] big, [2i + 1] small)
};

const char* nvmf_map_result_name(NvMemFifoMapResult result) {
  switch (result) {
    case R::Done: return "done";
    case R::OutOfMemory: return "out of memory";
    case R::BadRange: return "bad range";
    case R::BadArgument: return "bad argument";
    case R::AlreadyMapped: return "already mapped";
    case R::PageSizeConflict: return "page size conflict";
    case R::Unsupported: return "unsupported";
    case R::NotReady: return "not ready";
  }
  return "?";
}

NvMemFifoAddressSpace::NvMemFifoAddressSpace(allocators::IAllocator& allocator, INvMemFifoTableMemory& memory)
    : allocator_(allocator), memory_(memory), nodes_(allocator), nv50_pd_(allocator), joined_(allocator), sparse_(allocator) {}

NvMemFifoAddressSpace::~NvMemFifoAddressSpace() { shutdown(); }

// ---- Set-up ----

bool NvMemFifoAddressSpace::initialize(const NvMemFifoChip& chip, const NvMemFifoSpaceConfig& config) {
  if (ready_) [[unlikely]] return false;
  uint32_t big = config.big_page_bytes;
  if (chip.mmu == F::Gf100 && big == 0) big = chip.big_page_per_instance ? 64 * 1024 : 128 * 1024;
  if (!nvmf_page_levels(chip, big, &levels_)) [[unlikely]] return false;
  if ((config.start & (kSmallPage - 1)) != 0 || config.bytes == 0 || (config.bytes & (kSmallPage - 1)) != 0) [[unlikely]] return false;
  const uint64_t limit = uint64_t{1} << levels_.va_bits;
  if (config.start >= limit || config.bytes > limit - config.start) [[unlikely]] return false;
  chip_ = chip;
  start_ = config.start;
  end_ = config.start + config.bytes;
  stolen_base_ = config.stolen_base;

  if (nv50()) {
    if (!nv50_pd_.reserve(kNv50Pdes)) [[unlikely]] return false;
    for (uint32_t i = 0; i < kNv50Pdes; ++i) {
      if (!nv50_pd_.push_back(kNvmfNv50UnusedPde)) [[unlikely]] return false;
    }
    Node* root = nodes_.emplace(allocator_);
    if (root == nullptr || !root->children.reserve(2 * kNv50Pdes)) [[unlikely]] {
      shutdown();
      return false;
    }
    root->memory = false;
    root->entries = kNv50Pdes;
    root->shift = kNv50PdeShift;
    for (uint32_t i = 0; i < 2 * kNv50Pdes; ++i) {
      if (!root->children.push_back(nullptr)) [[unlikely]] {
        shutdown();
        return false;
      }
    }
    root_ = root;
    ready_ = true;
    return true;
  }
  const NvMemFifoLevel& top = levels_.levels[0];
  // The root's address goes into the PDB, whose address field starts at bit 12 (9.4): 4 KiB alignment whatever the table size.
  root_ = new_node(0, 0, top.va_shift, 0, top.entries(), top.entry_bytes, 4096);
  if (root_ == nullptr || !fill_upper(root_)) [[unlikely]] {
    shutdown();
    return false;
  }
  ready_ = true;
  memory_.tables_written();
  return true;
}

void NvMemFifoAddressSpace::shutdown() {
  for (Node& node : nodes_) {
    if (node.memory) memory_.free_table(node.table);
  }
  nodes_.clear();
  // Give the lists' memory back too: a space that is shut down holds no host memory.
  nv50_pd_.clear();
  nv50_pd_.shrink_to_fit();
  joined_.clear();
  joined_.shrink_to_fit();
  sparse_.clear();
  sparse_.shrink_to_fit();
  root_ = nullptr;
  ready_ = false;
}

Optional<NvMemFifoPdb> NvMemFifoAddressSpace::pdb() const {
  if (!ready_ || nv50()) return {};
  NvMemFifoPdb p;
  p.aperture = root_->table.aperture;
  p.address = root_->table.address;
  p.volatile_ = p.aperture == A::SystemCoherent;
  p.big_page_64k = chip_.big_page_per_instance && levels_.big_page_bytes == 64 * 1024;
  p.limit = end_ - 1;
  return p;
}

// ---- Geometry and rules ----

uint8_t NvMemFifoAddressSpace::big_shift() const {
  return static_cast<uint8_t>(levels_.big.va_shift);
}

bool NvMemFifoAddressSpace::page_shift_ok(uint8_t shift) const {
  if (shift == kSmallShift) return true;
  if (shift == k2MShift) return has_2m();
  if (nv50()) {
    NvMemFifoLevel probe;
    return (shift == 14 || shift == 16) && nvmf_nv50_page_table(chip_, shift, 0, &probe);
  }
  return shift == big_shift();
}

// 9.5.1: NV50 64 KiB (and 16 KiB) pages map VRAM only ("xVxC"/"xVxx"), 4 KiB pages VRAM or host. GF100 and later: the document gives host
// capability for big pages only on Tegra ("xxHC", GP10B every size host-capable, 9.5.2); discrete chips map big and 2 MiB pages from VRAM
// (or a peer's VRAM) only (status file).
bool NvMemFifoAddressSpace::aperture_ok(uint8_t shift, A aperture) const {
  if (shift == kSmallShift) return true;
  if (chip_.tegra) return true;
  return !is_system(aperture);
}

bool NvMemFifoAddressSpace::covered(uint64_t start, uint64_t bytes) const {
  for (const Range& r : sparse_) {
    if (start >= r.start && start - r.start <= r.end - r.start && bytes <= r.end - start) return true;
  }
  return false;
}

bool NvMemFifoAddressSpace::touched(uint64_t start, uint64_t bytes) const {
  const uint64_t end = start + bytes;
  for (const Range& r : sparse_) {
    if (r.start < end && start < r.end) return true;
  }
  return false;
}

// ---- Tables ----

NvMemFifoAddressSpace::Node* NvMemFifoAddressSpace::new_node(uint32_t level, uint8_t leaf_kind, uint8_t shift, uint64_t base, uint64_t entries,
                                                             uint64_t entry_bytes, uint32_t align) {
  NvMemFifoTable table;
  const uint64_t bytes = entries * entry_bytes;
  if (!memory_.allocate_table(bytes, align, &table)) [[unlikely]] return nullptr;
  if (table.view.size() < bytes || (table.address & (align - 1)) != 0) [[unlikely]] {
    memory_.free_table(table);
    return nullptr;
  }
  Node* node = nodes_.emplace(allocator_);
  if (node == nullptr) [[unlikely]] {
    memory_.free_table(table);
    return nullptr;
  }
  node->table = table;
  node->level = static_cast<uint8_t>(level);
  node->leaf = leaf_kind;
  node->shift = shift;
  node->base = base;
  node->entries = entries;
  node->entry_bytes = static_cast<uint8_t>(entry_bytes);
  if (leaf_kind == 0) {
    const uint64_t slots = level == dual_level() ? 2 * entries : entries;
    bool ok = node->children.reserve(slots);
    for (uint64_t i = 0; ok && i < slots; ++i) ok = node->children.push_back(nullptr);
    if (!ok) [[unlikely]] {
      memory_.free_table(node->table);
      nodes_.erase(node);
      return nullptr;
    }
  }
  return node;
}

NvMemFifoAddressSpace::Node* NvMemFifoAddressSpace::child(const Node* node, uint64_t index) const {
  Node* const* c = node->children.get(index);
  return c ? *c : nullptr;
}

NvMemFifoAddressSpace::Node* NvMemFifoAddressSpace::leaf(const Node* dual, uint64_t index, uint32_t which) const {
  return child(dual, 2 * index + which);
}

void NvMemFifoAddressSpace::set_child(Node* node, uint64_t index, Node* value) {
  if (Node** c = node->children.get(index)) *c = value;
}

void NvMemFifoAddressSpace::set_leaf(Node* dual, uint64_t index, uint32_t which, Node* value) { set_child(dual, 2 * index + which, value); }

bool NvMemFifoAddressSpace::fill_upper(Node* node) {
  for (uint64_t i = 0; i < node->entries; ++i) {
    const bool ok = node->level == dual_level() ? write_dual(node, i) : write_upper(node, i);
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

bool NvMemFifoAddressSpace::fill_leaf(Node* node, Node* dual, uint64_t dual_index) {
  const uint64_t size = page_bytes(node->shift);
  const bool lpt = node->leaf == 1 && !nv50();
  for (uint64_t i = 0; i < node->entries; ++i) {
    const uint64_t va = node->base + i * size;
    const bool small = lpt && small_pages_in(dual, dual_index, va) != 0;
    if (!write64(node, i, empty_pte(va, size, lpt, small), false)) [[unlikely]] return false;
  }
  return true;
}

NvMemFifoAddressSpace::Node* NvMemFifoAddressSpace::dual_for(uint64_t va, bool create, bool* oom) {
  Node* node = root_;
  for (uint32_t level = 0; level < dual_level(); ++level) {
    const uint64_t index = (va - node->base) >> node->shift;
    Node* next = child(node, index);
    if (next == nullptr) {
      if (!create) return nullptr;
      const NvMemFifoLevel& l = levels_.levels[level + 1];
      const uint64_t base = node->base + (index << node->shift);
      next = new_node(level + 1, 0, l.va_shift, base, l.entries(), l.entry_bytes, l.table_align < 4096 ? 4096 : l.table_align);
      if (next == nullptr || !fill_upper(next)) [[unlikely]] {
        *oom = true;
        return nullptr;   // a node that was allocated but not linked stays in the hive until shutdown()
      }
      set_child(node, index, next);
      if (!write_upper(node, index)) [[unlikely]] {
        set_child(node, index, nullptr);
        *oom = true;
        return nullptr;
      }
    }
    node = next;
  }
  return node;
}

NvMemFifoAddressSpace::Node* NvMemFifoAddressSpace::leaf_for(Node* dual, uint64_t index, uint32_t which, uint8_t shift, bool create, bool* oom) {
  Node* existing = leaf(dual, index, which);
  if (existing != nullptr && (!nv50() || existing->shift == shift)) return existing;
  if (!create) return nullptr;
  const uint64_t base = dual->base + (index << dual->shift);
  uint64_t entries = 0;
  uint8_t table_size = 0;
  uint32_t align = 4096;
  if (nv50()) {
    // NV50: one table per PDE. A 4 KiB table may be cut to a quarter, an eighth or a sixteenth when the space ends inside the PDE (9.5.1).
    if (shift == kSmallShift) {
      const uint64_t span_end = base + page_bytes(kNv50PdeShift);
      const uint64_t needed = (end_ < span_end ? end_ : span_end) - base;
      static constexpr uint8_t kShrink[4] = {0, 2, 3, 4};
      for (uint8_t s = 3; s > 0; --s) {
        if ((page_bytes(kNv50PdeShift) >> kShrink[s]) >= needed) {
          table_size = s;
          break;
        }
      }
    }
    NvMemFifoLevel l;
    if (!nvmf_nv50_page_table(chip_, shift, table_size, &l)) [[unlikely]] return nullptr;
    entries = l.entries();
    // The PDE holds one page size: an empty table of the other size (checked by the caller) is unlinked; it stays allocated until
    // shutdown(), since a TLB may still hold it.
    set_leaf(dual, index, kBig, nullptr);
    set_leaf(dual, index, kSmall, nullptr);
  } else if (which == kSmall) {
    entries = levels_.levels[levels_.count - 1].entries();
  } else {
    entries = levels_.big.entries();
    align = levels_.big.table_align;
  }
  Node* node = new_node(dual->level, which == kBig ? 1 : 2, shift, base, entries, 8, align);
  if (node == nullptr) [[unlikely]] {
    *oom = true;
    return nullptr;
  }
  node->nv50_table_size = table_size;
  if (!fill_leaf(node, dual, index)) [[unlikely]] {
    *oom = true;
    return nullptr;
  }
  set_leaf(dual, index, which, node);
  // A dual entry inside a sparse region with a small-page table needs its big-page table too: the big-page entries carry the sparse and
  // "use the small-page table" markers (9.5.2-9.5.4).
  if (!nv50() && which == kSmall && leaf(dual, index, kBig) == nullptr && touched(base, page_bytes(dual->shift))) {
    if (leaf_for(dual, index, kBig, big_shift(), true, oom) == nullptr) [[unlikely]] return nullptr;
  }
  if (!write_dual(dual, index)) [[unlikely]] {
    *oom = true;
    return nullptr;
  }
  return node;
}

// ---- Entries ----

// Writes an entry so that the GPU never walks half of it: when the low word changes from a non-zero value and higher words change too, the
// low word is cleared first (the entry reads as absent or invalid meanwhile); then the high words; the low word, which holds the valid,
// present and aperture bits of every format, last.
bool NvMemFifoAddressSpace::write64(const Node* node, uint64_t index, uint64_t value, bool) {
  if (!node->memory || index >= node->entries) [[unlikely]] return false;
  const uint64_t at = index * node->entry_bytes;
  uint64_t old = 0;
  if (!nvmf_load64(node->table.view, at, &old)) [[unlikely]] return false;
  if (old == value) return true;
  const uint32_t old_lo = static_cast<uint32_t>(old), new_lo = static_cast<uint32_t>(value);
  const uint32_t old_hi = static_cast<uint32_t>(old >> 32), new_hi = static_cast<uint32_t>(value >> 32);
  bool ok = true;
  if (old_lo != new_lo && old_lo != 0 && old_hi != new_hi) ok = nvmf_store32(node->table.view, at, 0);
  if (old_hi != new_hi) ok = ok && nvmf_store32(node->table.view, at + 4, new_hi);
  if (old_lo != new_lo) ok = ok && nvmf_store32(node->table.view, at, new_lo);
  return ok;
}

uint64_t NvMemFifoAddressSpace::read64(const Node* node, uint64_t index, uint32_t half) const {
  uint64_t v = 0;
  if (!node->memory || index >= node->entries) return 0;
  if (!nvmf_load64(node->table.view, index * node->entry_bytes + 8 * half, &v)) return 0;
  return v;
}

bool NvMemFifoAddressSpace::write_nv50_pde(uint64_t index, uint64_t value) {
  uint64_t* shadow = nv50_pd_.get(index);
  if (shadow == nullptr) [[unlikely]] return false;
  *shadow = value;
  bool ok = true;
  for (const ByteView& block : joined_) {
    const uint64_t at = chip_.nv50_pd_offset + 8 * index;
    // High word first: the PDE's present bits are in the low word.
    ok = nvmf_store32(block, at + 4, static_cast<uint32_t>(value >> 32)) && nvmf_store32(block, at, static_cast<uint32_t>(value)) && ok;
  }
  return ok;
}

namespace {

NvMemFifoPdeTable table_pointer(const NvMemFifoChip& chip, const NvMemFifoTable& t) {
  if (chip.mmu == F::Ver3) return nvmf_ver3_default_pde(t.aperture, t.address);
  NvMemFifoPdeTable p;
  p.present = true;
  p.aperture = t.aperture;
  p.address = t.address;
  p.volatile_ = chip.mmu != F::Nv50 && t.aperture == A::SystemCoherent;   // nouveau: VOL with coherent system memory (9.5.2, 9.5.3)
  return p;
}

}  // namespace

bool NvMemFifoAddressSpace::write_upper(Node* node, uint64_t index) {
  NvMemFifoPde d;
  const Node* c = child(node, index);
  if (c != nullptr) {
    d.table = table_pointer(chip_, c->table);
  } else {
    const uint64_t base = node->base + (index << node->shift);
    d.sparse = covered(base, page_bytes(node->shift));
  }
  uint64_t value = 0;
  if (!nvmf_encode_pde(chip_, d, &value)) [[unlikely]] return false;
  return write64(node, index, value, c != nullptr);
}

NvMemFifoDualPde NvMemFifoAddressSpace::read_dual(const Node* dual, uint64_t index) const {
  NvMemFifoEntry128 e;
  e.lo = read64(dual, index, 0);
  e.hi = dual->entry_bytes == 16 ? read64(dual, index, 1) : 0;
  return nvmf_decode_dual_pde(chip_, e);
}

bool NvMemFifoAddressSpace::two_mib(const Node* dual, uint64_t index) const {
  if (!has_2m()) return false;
  return (read64(dual, index, 0) & 1) != 0;   // VER2/VER3 PD0 bit 0: the entry is a 2 MiB PTE
}

bool NvMemFifoAddressSpace::write_dual(Node* dual, uint64_t index) {
  const Node* big = leaf(dual, index, kBig);
  const Node* small = leaf(dual, index, kSmall);
  if (nv50()) {
    const Node* t = big != nullptr ? big : small;
    NvMemFifoPde d;
    if (t != nullptr) {
      d.table = table_pointer(chip_, t->table);
      d.nv50_page = t->shift == 16 ? NvMemFifoNv50PageSize::Large64K
                                   : (t->shift == 14 ? NvMemFifoNv50PageSize::Medium16K : NvMemFifoNv50PageSize::Small4K);
      d.nv50_table_size = t->nv50_table_size;
    }
    uint64_t value = 0;
    if (!nvmf_encode_pde(chip_, d, &value)) [[unlikely]] return false;
    return write_nv50_pde(index, value);
  }
  if (two_mib(dual, index)) return true;   // the tables become visible when the 2 MiB page is unmapped
  NvMemFifoDualPde d;
  if (big != nullptr) d.big = table_pointer(chip_, big->table);
  if (small != nullptr) d.small = table_pointer(chip_, small->table);
  if (big == nullptr && small == nullptr) d.sparse = covered(dual->base + (index << dual->shift), page_bytes(dual->shift));
  NvMemFifoEntry128 e;
  if (!nvmf_encode_dual_pde(chip_, d, &e)) [[unlikely]] return false;
  if (dual->entry_bytes == 16) {
    // The small-table half first, then the big half that holds bit 0.
    const uint64_t at = index * 16;
    uint64_t old_hi = 0;
    if (!nvmf_load64(dual->table.view, at + 8, &old_hi)) [[unlikely]] return false;
    if (old_hi != e.hi && !(nvmf_store32(dual->table.view, at + 12, static_cast<uint32_t>(e.hi >> 32)) &&
                            nvmf_store32(dual->table.view, at + 8, static_cast<uint32_t>(e.hi)))) [[unlikely]] {
      return false;
    }
  }
  return write64(dual, index, e.lo, big != nullptr || small != nullptr);
}

uint64_t NvMemFifoAddressSpace::empty_pte(uint64_t va, uint64_t bytes, bool lpt, bool small_pages) const {
  NvMemFifoPte p;
  if (lpt && small_pages && lpt_marker()) {
    p.use_small_table = true;
  } else if (chip_.sparse && covered(va, bytes)) {
    p.sparse = true;
  }
  uint64_t value = 0;
  if (!nvmf_encode_pte(chip_, p, &value)) return 0;
  return value;
}

bool NvMemFifoAddressSpace::pte_valid(uint64_t entry) const { return valid_pte(entry); }

uint32_t NvMemFifoAddressSpace::small_pages_in(const Node* dual, uint64_t index, uint64_t big_va) const {
  const Node* spt = leaf(dual, index, kSmall);
  if (spt == nullptr) return 0;
  const uint64_t first = (big_va - spt->base) >> kSmallShift;
  const uint64_t count = page_bytes(big_shift()) >> kSmallShift;
  uint32_t n = 0;
  for (uint64_t i = first; i < first + count && i < spt->entries; ++i) n += pte_valid(read64(spt, i)) ? 1u : 0u;
  return n;
}

// Rewrites a big-page entry that maps nothing to the marker it should hold: "use the small-page table" while small pages are mapped
// beneath it (GK104+), sparse inside a sparse region, invalid otherwise.
bool NvMemFifoAddressSpace::refresh_lpt(Node* dual, uint64_t index, uint64_t big_va) {
  Node* lpt = leaf(dual, index, kBig);
  if (lpt == nullptr || nv50()) return true;
  const uint64_t i = (big_va - lpt->base) >> lpt->shift;
  if (pte_valid(read64(lpt, i))) return true;
  return write64(lpt, i, empty_pte(big_va, page_bytes(lpt->shift), true, small_pages_in(dual, index, big_va) != 0), false);
}

// ---- NV50 instance blocks ----

bool nvmf_nv50_clear_page_directory(const NvMemFifoChip& chip, ByteView block) {
  if (chip.mmu != F::Nv50 || block.size() < chip.nv50_pd_offset + kNv50PdBytes) [[unlikely]] return false;
  for (uint32_t i = 0; i < kNv50Pdes; ++i) {
    if (!nvmf_store64(block, chip.nv50_pd_offset + 8 * i, kNvmfNv50UnusedPde)) [[unlikely]] return false;
  }
  return true;
}

bool NvMemFifoAddressSpace::join(ByteView block) {
  if (!ready_ || !nv50() || block.size() < chip_.nv50_pd_offset + kNv50PdBytes) [[unlikely]] return false;
  for (const ByteView& b : joined_) {
    if (b.data() == block.data()) [[unlikely]] return false;
  }
  if (!joined_.push_back(block)) [[unlikely]] return false;
  const uint64_t first = start_ >> kNv50PdeShift, last = (end_ - 1) >> kNv50PdeShift;
  for (uint64_t i = first; i <= last; ++i) {
    const uint64_t at = chip_.nv50_pd_offset + 8 * i;
    if (!nvmf_store32(block, at + 4, static_cast<uint32_t>(nv50_pd_[i] >> 32)) || !nvmf_store32(block, at, static_cast<uint32_t>(nv50_pd_[i])))
        [[unlikely]] {
      return false;
    }
  }
  return true;
}

bool NvMemFifoAddressSpace::part(ByteView block) {
  if (!ready_ || !nv50()) [[unlikely]] return false;
  for (uint64_t j = 0; j < joined_.count(); ++j) {
    if (joined_[j].data() != block.data()) continue;
    if (!joined_.remove_at(j)) [[unlikely]] return false;
    const uint64_t first = start_ >> kNv50PdeShift, last = (end_ - 1) >> kNv50PdeShift;
    for (uint64_t i = first; i <= last; ++i) {
      if (!nvmf_store64(block, chip_.nv50_pd_offset + 8 * i, kNvmfNv50UnusedPde)) [[unlikely]] return false;
    }
    return true;
  }
  return false;
}

// ---- Mapping ----

R NvMemFifoAddressSpace::check_free(uint64_t va, uint64_t bytes, uint8_t shift) const {
  const uint64_t end = va + bytes;
  for (uint64_t at = va; at < end;) {
    // Find the dual entry for `at` without creating anything.
    const Node* node = root_;
    for (uint32_t level = 0; node != nullptr && level < dual_level(); ++level) node = child(node, (at - node->base) >> node->shift);
    const uint64_t slot = align_down(at, page_bytes(levels_.levels[dual_level()].va_shift));
    const uint64_t slot_end = slot + page_bytes(levels_.levels[dual_level()].va_shift);
    const uint64_t stop = end < slot_end ? end : slot_end;
    if (node != nullptr) {
      const uint64_t index = (at - node->base) >> node->shift;
      if (two_mib(node, index)) [[unlikely]] return R::AlreadyMapped;
      for (uint32_t which = kBig; which <= kSmall; ++which) {
        const Node* t = leaf(node, index, which);
        if (t == nullptr) continue;
        if (nv50() && t->shift != shift && t->used != 0) [[unlikely]] return R::PageSizeConflict;
        if (t->used == 0) continue;
        const uint64_t first = (at - t->base) >> t->shift;
        const uint64_t last = (stop - 1 - t->base) >> t->shift;
        for (uint64_t i = first; i <= last && i < t->entries; ++i) {
          if (pte_valid(read64(t, i))) [[unlikely]] return R::AlreadyMapped;
        }
      }
    }
    at = stop;
  }
  return R::Done;
}

bool NvMemFifoAddressSpace::encode_page(const NvMemFifoMapRequest& r, const NvMemFifoKindChoice& kind, uint8_t shift, uint64_t offset,
                                        uint8_t contiguous, uint64_t* out) const {
  uint64_t physical = r.physical + offset;
  if (r.pages.size() != 0) {
    if (!r.pages.try_get(offset >> shift, &physical)) [[unlikely]] return false;
  }
  if ((physical & (page_bytes(shift) - 1)) != 0) [[unlikely]] return false;
  NvMemFifoPte p = r.attributes;
  p.valid = true;
  p.sparse = p.use_small_table = p.mapped_nowhere = false;
  p.kind = kind.kind;
  p.aperture = r.aperture;
  p.address = physical;
  p.comptag = 0;
  p.comp_mode = 0;
  p.contiguous_log2 = contiguous;
  if (nv50() && chip_.stolen_memory && r.aperture == A::Vram) {
    if (!nvmf_nv50_vram_target(chip_, stolen_base_, physical, &p.aperture, &p.address)) [[unlikely]] return false;
  }
  if (kind.compressed) {
    const Optional<uint32_t> tag = nvmf_comptagline(chip_, levels_.big_page_bytes, r.comptag_first, offset, physical, r.nv50_comp);
    if (!tag.has_value()) [[unlikely]] return false;
    p.comptag = tag.value();
    if (nv50()) p.comp_mode = r.nv50_comp;
  }
  return nvmf_encode_pte(chip_, p, out);
}

R NvMemFifoAddressSpace::map_pages(const NvMemFifoMapRequest& r, uint8_t shift, const NvMemFifoKindChoice& kind, uint64_t* done) {
  const uint64_t end = r.va + r.bytes;
  const uint64_t size = page_bytes(shift);
  bool oom = false;
  for (uint64_t at = r.va; at < end;) {
    Node* dual = dual_for(at, true, &oom);
    if (dual == nullptr) [[unlikely]] return oom ? R::OutOfMemory : R::BadArgument;
    const uint64_t index = (at - dual->base) >> dual->shift;
    if (shift == k2MShift) {
      uint64_t value = 0;
      if (!encode_page(r, kind, shift, at - r.va, 0, &value)) [[unlikely]] return R::BadArgument;
      // A 2 MiB page fills the PD0 entry's low quadword; the high quadword is zero (9.5.3, 9.5.4). Invalidate first, then the high half.
      const uint64_t base = index * 16;
      if (!nvmf_store32(dual->table.view, base, 0) || !nvmf_store64(dual->table.view, base + 8, 0) ||
          !nvmf_store32(dual->table.view, base + 4, static_cast<uint32_t>(value >> 32)) ||
          !nvmf_store32(dual->table.view, base, static_cast<uint32_t>(value))) [[unlikely]] {
        return R::BadArgument;
      }
      at += size;
      *done = at - r.va;
      continue;
    }
    const uint32_t which = shift == kSmallShift ? kSmall : kBig;
    Node* t = leaf_for(dual, index, which, shift, true, &oom);
    if (t == nullptr) [[unlikely]] return oom ? R::OutOfMemory : R::BadArgument;
    const uint64_t slot_end = dual->base + ((index + 1) << dual->shift);
    const uint64_t stop = end < slot_end ? end : slot_end;
    const uint64_t first = (at - t->base) >> shift;
    const uint64_t count = (stop - at) >> shift;
    for (uint64_t i = 0; i < count;) {
      // NV50: runs of 2^k PTEs (up to 128) aligned in the table and inside the mapping carry k in [9:7] (9.5.1). The physical range is
      // contiguous only for a contiguous mapping.
      uint8_t k = 0;
      if (nv50() && r.pages.size() == 0) {
        while (k < 7 && ((first + i) & ((uint64_t{2} << k) - 1)) == 0 && i + (uint64_t{2} << k) <= count) ++k;
      }
      const uint64_t run = uint64_t{1} << k;
      for (uint64_t j = 0; j < run; ++j) {
        uint64_t value = 0;
        const uint64_t va = at + ((i + j) << shift);
        if (!encode_page(r, kind, shift, va - r.va, k, &value)) [[unlikely]] return R::BadArgument;
        if (!write64(t, first + i + j, value, true)) [[unlikely]] return R::BadArgument;
        ++t->used;
        *done = va + size - r.va;
      }
      i += run;
    }
    // GK104+: the big-page entries above newly mapped small pages say "use the small-page table".
    if (which == kSmall && leaf(dual, index, kBig) != nullptr) {
      const uint64_t big = page_bytes(big_shift());
      for (uint64_t b = align_down(at, big); b < stop; b += big) {
        if (!refresh_lpt(dual, index, b)) [[unlikely]] return R::BadArgument;
      }
    }
    at = stop;
  }
  return R::Done;
}

R NvMemFifoAddressSpace::map(const NvMemFifoMapRequest& r) {
  if (!ready_) [[unlikely]] return R::NotReady;
  uint8_t shift = r.page_shift;
  if (shift != 0 && !page_shift_ok(shift)) [[unlikely]] return (shift == k2MShift || shift == 14) ? R::Unsupported : R::BadArgument;
  if (r.bytes == 0 || r.va < start_ || r.va >= end_ || r.bytes > end_ - r.va) [[unlikely]] return R::BadRange;
  if (r.pages.size() != 0 && shift == 0) [[unlikely]] return R::BadArgument;
  if (shift == 0) {
    // The largest page size the alignment of the address, the physical address and the length allow, and the aperture may use.
    const uint8_t candidates[4] = {k2MShift, nv50() ? uint8_t{16} : big_shift(), kSmallShift, kSmallShift};
    for (uint8_t c : candidates) {
      const uint64_t mask = page_bytes(c) - 1;
      if (page_shift_ok(c) && aperture_ok(c, r.aperture) && ((r.va | r.physical | r.bytes) & mask) == 0) {
        shift = c;
        break;
      }
    }
    if (shift == 0) [[unlikely]] return R::BadRange;
  }
  const uint64_t size = page_bytes(shift);
  if (((r.va | r.bytes) & (size - 1)) != 0) [[unlikely]] return R::BadRange;
  if (!aperture_ok(shift, r.aperture)) [[unlikely]] return R::BadArgument;
  if (r.pages.size() != 0 && r.pages.size() != r.bytes >> shift) [[unlikely]] return R::BadArgument;
  if (r.pages.size() == 0 && ((r.physical & (size - 1)) != 0 || r.physical + r.bytes < r.physical)) [[unlikely]] return R::BadArgument;

  NvMemFifoKindChoice kind;
  if (nvmf_choose_kind(chip_, r.kind, r.aperture, shift, r.tags, r.nv50_comp, &kind) != NvMemFifoKindStatus::Ok) [[unlikely]] {
    return R::BadArgument;
  }
  // Every page must encode: the first and last of a contiguous range bound every field; a page list is checked page by page.
  uint64_t probe = 0;
  if (r.pages.size() == 0) {
    if (!encode_page(r, kind, shift, 0, 0, &probe) || !encode_page(r, kind, shift, r.bytes - size, 0, &probe)) [[unlikely]] return R::BadArgument;
  } else {
    for (uint64_t offset = 0; offset < r.bytes; offset += size) {
      if (!encode_page(r, kind, shift, offset, 0, &probe)) [[unlikely]] return R::BadArgument;
    }
  }
  const R free = check_free(r.va, r.bytes, shift);
  if (free != R::Done) [[unlikely]] return free;

  uint64_t done = 0;
  const R result = map_pages(r, shift, kind, &done);
  if (result != R::Done) [[unlikely]] {
    if (done != 0) unmap_range(r.va, done);
    memory_.tables_written();
    return result;
  }
  memory_.tables_written();
  return R::Done;
}

// NV50: a run of PTEs that claims a contiguous block (9.5.1) must hold the same value in every entry; after entries of the block were
// unmapped, the survivors around the edges [first, last] of the unmapped part of `table` lose the claim.
void NvMemFifoAddressSpace::fix_contiguous(Node* table, uint64_t first, uint64_t last) {
  constexpr uint64_t kWindow = 128;
  const uint64_t edges[2] = {first, last};
  for (uint64_t edge : edges) {
    const uint64_t from = align_down(edge, kWindow);
    for (uint64_t i = from; i < from + kWindow && i < table->entries; ++i) {
      const uint64_t e = read64(table, i);
      if (!pte_valid(e)) continue;
      NvMemFifoPte p = nvmf_decode_pte(chip_, e);
      if (p.contiguous_log2 == 0) continue;
      const uint64_t block = uint64_t{1} << p.contiguous_log2;
      const uint64_t block_first = align_down(i, block);
      if (block_first <= last && first < block_first + block) {
        p.contiguous_log2 = 0;
        uint64_t value = 0;
        if (nvmf_encode_pte(chip_, p, &value)) (void)write64(table, i, value, true);
      }
    }
  }
}

void NvMemFifoAddressSpace::unmap_range(uint64_t va, uint64_t bytes) {
  const uint64_t end = va + bytes;
  for (uint64_t at = va; at < end;) {
    bool oom = false;
    const uint64_t slot_bytes = page_bytes(levels_.levels[dual_level()].va_shift);
    const uint64_t slot_end = align_down(at, slot_bytes) + slot_bytes;
    const uint64_t stop = end < slot_end ? end : slot_end;
    Node* dual = dual_for(at, false, &oom);
    if (dual == nullptr) {
      at = stop;
      continue;
    }
    const uint64_t index = (at - dual->base) >> dual->shift;
    if (two_mib(dual, index)) {
      // The whole 2 MiB page lies inside the range (unmap() refuses cuts). Clear the PTE, then point the entry at its tables again.
      if (nvmf_store32(dual->table.view, index * 16, 0)) (void)write_dual(dual, index);
      at = stop;
      continue;
    }
    for (uint32_t which = kBig; which <= kSmall; ++which) {
      Node* t = leaf(dual, index, which);
      if (t == nullptr || t->used == 0) continue;
      const uint64_t first = (at - t->base) >> t->shift;
      const uint64_t last = (stop - 1 - t->base) >> t->shift;
      bool any = false;
      for (uint64_t i = first; i <= last && i < t->entries; ++i) {
        if (!pte_valid(read64(t, i))) continue;
        const uint64_t page_va = t->base + (i << t->shift);
        // A small page's empty value never carries the LPT marker; a big page's is recomputed below by refresh_lpt.
        if (write64(t, i, empty_pte(page_va, page_bytes(t->shift), false, false), false)) {
          --t->used;
          any = true;
        }
      }
      if (any && nv50()) fix_contiguous(t, first, last);
      if (which == kBig && any) {
        const uint64_t big = page_bytes(t->shift);
        for (uint64_t b = align_down(at, big); b < stop; b += big) (void)refresh_lpt(dual, index, b);
      }
      if (which == kSmall && any && leaf(dual, index, kBig) != nullptr) {
        const uint64_t big = page_bytes(big_shift());
        for (uint64_t b = align_down(at, big); b < stop; b += big) (void)refresh_lpt(dual, index, b);
      }
    }
    at = stop;
  }
}

Optional<NvMemFifoTranslation> NvMemFifoAddressSpace::translate(uint64_t va) const {
  if (!ready_ || va < start_ || va >= end_) return {};
  const Node* node = root_;
  for (uint32_t level = 0; node != nullptr && level < dual_level(); ++level) node = child(node, (va - node->base) >> node->shift);
  if (node == nullptr) return {};
  const uint64_t index = (va - node->base) >> node->shift;
  NvMemFifoTranslation t;
  if (two_mib(node, index)) {
    t.pte = nvmf_decode_pte(chip_, read64(node, index, 0));
    t.page_shift = k2MShift;
    t.physical = t.pte.address + (va & (page_bytes(k2MShift) - 1));
    return t;
  }
  for (uint32_t which = kBig; which <= kSmall; ++which) {
    const Node* table = leaf(node, index, which);
    if (table == nullptr) continue;
    const uint64_t e = read64(table, (va - table->base) >> table->shift);
    if (!pte_valid(e)) continue;
    t.pte = nvmf_decode_pte(chip_, e);
    t.page_shift = table->shift;
    t.physical = t.pte.address + (va & (page_bytes(table->shift) - 1));
    return t;
  }
  return {};
}

Optional<uint64_t> NvMemFifoAddressSpace::entry(uint64_t va, uint8_t page_shift) const {
  if (!ready_ || va >= (uint64_t{1} << levels_.va_bits)) return {};
  const Node* node = root_;
  for (uint32_t level = 0; node != nullptr && level < dual_level(); ++level) node = child(node, (va - node->base) >> node->shift);
  if (node == nullptr) return {};
  const uint64_t index = (va - node->base) >> node->shift;
  if (page_shift == k2MShift) {
    if (!has_2m()) return {};
    return read64(node, index, 0);
  }
  const Node* table = leaf(node, index, page_shift == kSmallShift ? kSmall : kBig);
  if (table == nullptr || table->shift != page_shift) return {};
  return read64(table, (va - table->base) >> table->shift);
}

Optional<uint64_t> NvMemFifoAddressSpace::directory_entry(uint64_t va, uint32_t level) const {
  if (!ready_ || level > dual_level() || va >= (uint64_t{1} << levels_.va_bits)) return {};
  if (nv50()) return nv50_pd_[va >> kNv50PdeShift];
  const Node* node = root_;
  for (uint32_t l = 0; node != nullptr && l < level; ++l) node = child(node, (va - node->base) >> node->shift);
  if (node == nullptr) return {};
  return read64(node, (va - node->base) >> node->shift, 0);
}

R NvMemFifoAddressSpace::unmap(uint64_t va, uint64_t bytes) {
  if (!ready_) [[unlikely]] return R::NotReady;
  if (bytes == 0 || ((va | bytes) & (kSmallPage - 1)) != 0 || va < start_ || va >= end_ || bytes > end_ - va) [[unlikely]] return R::BadRange;
  // A page larger than 4 KiB that starts before the range or ends after it would be cut.
  const Optional<NvMemFifoTranslation> head = translate(va);
  if (head.has_value() && (va & (page_bytes(head.value().page_shift) - 1)) != 0) [[unlikely]] return R::BadRange;
  const Optional<NvMemFifoTranslation> tail = translate(va + bytes - 1);
  if (tail.has_value() && ((va + bytes) & (page_bytes(tail.value().page_shift) - 1)) != 0) [[unlikely]] return R::BadRange;
  unmap_range(va, bytes);
  memory_.tables_written();
  return R::Done;
}

R NvMemFifoAddressSpace::preallocate(uint64_t va, uint64_t bytes, uint8_t page_shift) {
  if (!ready_) [[unlikely]] return R::NotReady;
  if (page_shift == k2MShift || !page_shift_ok(page_shift)) [[unlikely]] return R::BadArgument;
  const uint64_t size = page_bytes(page_shift);
  if (bytes == 0 || ((va | bytes) & (size - 1)) != 0 || va < start_ || va >= end_ || bytes > end_ - va) [[unlikely]] return R::BadRange;
  const uint64_t end = va + bytes;
  bool oom = false;
  for (uint64_t at = va; at < end;) {
    Node* dual = dual_for(at, true, &oom);
    if (dual == nullptr) [[unlikely]] {
      memory_.tables_written();
      return oom ? R::OutOfMemory : R::BadArgument;
    }
    const uint64_t index = (at - dual->base) >> dual->shift;
    const uint32_t which = page_shift == kSmallShift ? kSmall : kBig;
    if (nv50()) {
      const Node* other = leaf(dual, index, which == kSmall ? kBig : kSmall);
      const Node* same = leaf(dual, index, which);
      if ((other != nullptr && other->used != 0) || (same != nullptr && same->shift != page_shift && same->used != 0)) [[unlikely]] {
        memory_.tables_written();
        return R::PageSizeConflict;
      }
    }
    if (leaf_for(dual, index, which, page_shift, true, &oom) == nullptr) [[unlikely]] {
      memory_.tables_written();
      return oom ? R::OutOfMemory : R::BadArgument;
    }
    at = dual->base + ((index + 1) << dual->shift);
  }
  memory_.tables_written();
  return R::Done;
}

// ---- Sparse regions ----

bool NvMemFifoAddressSpace::refresh(uint64_t va, uint64_t bytes) {
  const uint64_t end = va + bytes;
  return root_->level == dual_level() ? refresh_dual(root_, va, end) : refresh_node(root_, va, end);
}

bool NvMemFifoAddressSpace::refresh_node(Node* node, uint64_t va, uint64_t end) {
  const uint64_t span = page_bytes(node->shift);
  for (uint64_t at = va; at < end;) {
    const uint64_t index = (at - node->base) >> node->shift;
    const uint64_t base = node->base + (index << node->shift);
    const uint64_t stop = end < base + span ? end : base + span;
    Node* c = child(node, index);
    if (c == nullptr && !covered(base, span) && touched(base, span)) {
      // Partly sparse with no table: the table below carries the markers.
      const NvMemFifoLevel& l = levels_.levels[node->level + 1];
      c = new_node(node->level + 1, 0, l.va_shift, base, l.entries(), l.entry_bytes, l.table_align < 4096 ? 4096 : l.table_align);
      if (c == nullptr || !fill_upper(c)) [[unlikely]] return false;
      set_child(node, index, c);
    }
    if (!write_upper(node, index)) [[unlikely]] return false;
    if (c != nullptr) {
      const bool ok = c->level == dual_level() ? refresh_dual(c, at, stop) : refresh_node(c, at, stop);
      if (!ok) [[unlikely]] return false;
    }
    at = stop;
  }
  return true;
}

bool NvMemFifoAddressSpace::refresh_dual(Node* dual, uint64_t va, uint64_t end) {
  const uint64_t span = page_bytes(dual->shift);
  for (uint64_t at = va; at < end;) {
    const uint64_t index = (at - dual->base) >> dual->shift;
    const uint64_t base = dual->base + (index << dual->shift);
    const uint64_t stop = end < base + span ? end : base + span;
    at = stop;
    if (two_mib(dual, index)) continue;   // the 2 MiB page stays; its tables are refreshed below only when they exist
    Node* big = leaf(dual, index, kBig);
    Node* small = leaf(dual, index, kSmall);
    const bool part = touched(base, span) && !covered(base, span);
    if (big == nullptr && (part || (small != nullptr && touched(base, span)))) {
      bool oom = false;
      big = leaf_for(dual, index, kBig, big_shift(), true, &oom);
      if (big == nullptr) [[unlikely]] return false;
    }
    const uint64_t lo = va > base ? va : base;
    if (big != nullptr) {
      for (uint64_t b = align_down(lo, page_bytes(big->shift)); b < stop; b += page_bytes(big->shift)) {
        if (!refresh_lpt(dual, index, b)) [[unlikely]] return false;
      }
    }
    if (small != nullptr) {
      for (uint64_t p = lo; p < stop; p += kSmallPage) {
        const uint64_t i = (p - small->base) >> kSmallShift;
        if (pte_valid(read64(small, i))) continue;
        if (!write64(small, i, empty_pte(p, kSmallPage, false, false), false)) [[unlikely]] return false;
      }
    }
    if (!write_dual(dual, index)) [[unlikely]] return false;
  }
  return true;
}

R NvMemFifoAddressSpace::set_sparse(uint64_t va, uint64_t bytes) {
  if (!ready_) [[unlikely]] return R::NotReady;
  if (!chip_.sparse || nv50()) [[unlikely]] return R::Unsupported;
  const uint64_t big = page_bytes(big_shift());
  if (bytes == 0 || ((va | bytes) & (big - 1)) != 0 || va < start_ || va >= end_ || bytes > end_ - va) [[unlikely]] return R::BadRange;
  if (touched(va, bytes)) [[unlikely]] return R::AlreadyMapped;
  if (sparse_.count() >= kMaxSparse) [[unlikely]] return R::OutOfMemory;
  Range range;
  range.start = va;
  range.end = va + bytes;
  if (!sparse_.push_back(range)) [[unlikely]] return R::OutOfMemory;
  if (!refresh(va, bytes)) [[unlikely]] {
    // Take the region out again; the markers written so far return to invalid (that walk allocates nothing, see clear_sparse()).
    (void)sparse_.remove_at(sparse_.count() - 1);
    (void)refresh(va, bytes);
    memory_.tables_written();
    return R::OutOfMemory;
  }
  memory_.tables_written();
  return R::Done;
}

R NvMemFifoAddressSpace::clear_sparse(uint64_t va, uint64_t bytes) {
  if (!ready_) [[unlikely]] return R::NotReady;
  if (!chip_.sparse || nv50()) [[unlikely]] return R::Unsupported;
  for (uint64_t i = 0; i < sparse_.count(); ++i) {
    if (sparse_[i].start != va || sparse_[i].end - sparse_[i].start != bytes) continue;
    if (!sparse_.remove_at(i)) [[unlikely]] return R::BadArgument;
    // Every entry without a table inside the region was either covered by it whole or not touched by any region; no other region
    // touches it now, so this walk only rewrites markers and allocates nothing.
    const bool ok = refresh(va, bytes);
    memory_.tables_written();
    return ok ? R::Done : R::BadArgument;
  }
  return R::BadRange;
}

// ---- NV50 BARs (7.5) ----

bool nvmf_nv50_bar_spaces(const NvMemFifoChip& chip, ByteView block, uint64_t bar1_bytes, uint64_t bar2_bytes, NvMemFifoAddressSpace& bar1,
                          NvMemFifoAddressSpace& bar2) {
  if (chip.mmu != F::Nv50 || block.size() < kNvmfNv50BarBlockBytes) [[unlikely]] return false;
  if (bar1_bytes == 0 || bar1_bytes > kNvmfNv50Bar2Start || bar2_bytes == 0) [[unlikely]] return false;
  if (!nvmf_nv50_clear_page_directory(chip, block)) [[unlikely]] return false;
  NvMemFifoSpaceConfig c2;
  c2.start = kNvmfNv50Bar2Start;
  c2.bytes = bar2_bytes;
  NvMemFifoSpaceConfig c1;
  c1.start = 0;
  c1.bytes = bar1_bytes;
  if (!bar2.initialize(chip, c2)) [[unlikely]] return false;
  // Every BAR2 table up front: tables are written through BAR2 itself.
  if (bar2.preallocate(c2.start, c2.bytes, 12) != R::Done) [[unlikely]] return false;
  if (!bar2.join(block)) [[unlikely]] return false;
  if (!bar1.initialize(chip, c1) || !bar1.join(block)) [[unlikely]] return false;
  return true;
}

}  // namespace hardware::nv_memfifo

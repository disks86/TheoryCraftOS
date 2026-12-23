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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_maxwell {
namespace {

using nv_memfifo::NvMemFifoAperture;
using nv_memfifo::NvMemFifoMapResult;
using A = NvMemFifoAperture;

constexpr uint32_t k64K = 0x10000, k128K = 0x20000;
constexpr uint8_t kSmallShift = 12, k2MShift = 21;
constexpr uint64_t kBit40 = uint64_t{1} << 40;

bool is_gm107(const NvMaxwellChip& chip) { return chip.id == NvMaxwellChipId::Gm107 || chip.id == NvMaxwellChipId::Gm108; }
bool is_system(A aperture) { return aperture == A::SystemCoherent || aperture == A::SystemNonCoherent; }

NvMaxwellStatus from_map(NvMemFifoMapResult result) {
  switch (result) {
    case NvMemFifoMapResult::Done: return NvMaxwellStatus::Ok;
    case NvMemFifoMapResult::OutOfMemory: return NvMaxwellStatus::OutOfMemory;
    case NvMemFifoMapResult::AlreadyMapped: return NvMaxwellStatus::InUse;
    case NvMemFifoMapResult::Unsupported: return NvMaxwellStatus::Unsupported;
    case NvMemFifoMapResult::BadRange:
    case NvMemFifoMapResult::BadArgument:
    case NvMemFifoMapResult::PageSizeConflict:
    case NvMemFifoMapResult::NotReady: break;
  }
  return NvMaxwellStatus::BadArgument;
}

// The big page size a mode gives on the chip; 0 when the chip cannot run in that mode or the size does not belong to it (9.1).
bool mode_allows(const NvMaxwellChip& chip, NvMaxwellBigPage mode, uint32_t big) {
  if (chip.is_pascal()) return mode == NvMaxwellBigPage::PerSpace && big == k64K;
  switch (mode) {
    case NvMaxwellBigPage::Global128K: return big == k128K;
    case NvMaxwellBigPage::Global64K: return big == k64K;
    case NvMaxwellBigPage::PerSpace: return !is_gm107(chip) && (big == k64K || big == k128K);
  }
  return false;
}

// The width of the PTE tag field (9.2): GP10B 18 (PTE v2 53:36); GM200+ with USE_FULL_COMP_TAG_LINE (0x100c80 bit 12, set by the 64 KiB
// and per-space modes) 16, else 17. The Pascal dGPUs take no tags (0).
uint32_t tag_field_bits(const NvMaxwellChip& chip, NvMaxwellBigPage mode) {
  if (chip.is_pascal()) return chip.tegra ? 18 : 0;
  if (is_gm107(chip) || mode == NvMaxwellBigPage::Global128K) return 17;
  return 16;
}

}  // namespace

// ---- Tables ----

bool NvMaxwellAddressSpace::Tables::allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) {
  if (!inner_.allocate_table(bytes, align, out)) [[unlikely]] return false;
  if (out->view.size() < bytes) [[unlikely]] {   // the memory broke its contract: the walker would write past the view
    inner_.free_table(*out);
    return false;
  }
  // Tegra has no VRAM (4): a table there would point the walker at nothing.
  if (tegra && (out->aperture == A::Vram || out->aperture == A::Peer)) [[unlikely]] {
    inner_.free_table(*out);
    return false;
  }
  if (remember && !known_.put(key(out->aperture, out->address), *out)) [[unlikely]] {
    inner_.free_table(*out);
    return false;
  }
  // Zeroed before the walker fills it: the walker takes a v2 PD0 entry with bit 0 set for a 2 MiB page and leaves it alone, so stale
  // memory with that bit would never get its directory entry written (status file, R2).
  out->view.first(bytes).fill(0);
  return true;
}

void NvMaxwellAddressSpace::Tables::free_table(const nv_memfifo::NvMemFifoTable& table) {
  if (remember) (void)known_.remove(key(table.aperture, table.address));
  inner_.free_table(table);
}

const nv_memfifo::NvMemFifoTable* NvMaxwellAddressSpace::Tables::find(A aperture, uint64_t address) const {
  return known_.find(key(aperture, address));
}

// ---- The space ----

NvMaxwellAddressSpace::NvMaxwellAddressSpace(allocators::IAllocator& allocator, nv_memfifo::INvMemFifoTableMemory& memory)
    : tables_(allocator, memory), space_(allocator, tables_) {}

NvMaxwellStatus NvMaxwellAddressSpace::initialize(const NvMaxwellChip& chip, const NvMaxwellSpaceSetup& setup) {
  if (space_.ready()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;
  if (!mode_allows(chip, setup.mode, setup.big_page_bytes)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint32_t bits = tag_field_bits(chip, setup.mode);
  if (setup.tag_lines != 0) {
    if (bits == 0 || setup.tag_lines > (uint64_t{1} << bits)) [[unlikely]] return NvMaxwellStatus::BadArgument;
    if (!setup.bar0 || !setup.time || !setup.ltc) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  nv_memfifo::NvMemFifoSpaceConfig config;
  const NvMaxwellStatus configured = nvmaxwell_space_config(chip, setup.start, setup.bytes, setup.big_page_bytes, &config);
  if (configured != NvMaxwellStatus::Ok) [[unlikely]] return configured;
  tables_.tegra = chip.tegra;
  tables_.remember = chip.tegra && setup.tag_lines != 0;
  if (!space_.initialize(mf, config)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;   // the limits were checked above
  chip_ = chip;
  mf_ = mf;
  setup_ = setup;
  tag_bits_ = bits;
  return NvMaxwellStatus::Ok;
}

void NvMaxwellAddressSpace::shutdown() {
  space_.shutdown();
  setup_ = NvMaxwellSpaceSetup{};
  tag_bits_ = 0;
}

NvMaxwellStatus NvMaxwellAddressSpace::root(bool replayable, nv_memfifo::NvMemFifoPdb* out) const {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const Optional<nv_memfifo::NvMemFifoPdb> pdb = space_.pdb();
  if (!pdb.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nv_memfifo::NvMemFifoPdb value = pdb.value();
  // GM107/GM108 have one global big page size (0x100c80 bit 0); bit 11 of the PDB word is GM200+ only (9.1). Pascal sets it always.
  value.big_page_64k = is_gm107(chip_) ? false : (chip_.is_pascal() || space_.big_page_bytes() == k64K);
  return nvmaxwell_instance_pdb(chip_, value, replayable, out);
}

NvMaxwellStatus NvMaxwellAddressSpace::invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time, bool bar_space) const {
  nv_memfifo::NvMemFifoPdb pdb;
  const NvMaxwellStatus rooted = root(false, &pdb);
  if (rooted != NvMaxwellStatus::Ok) [[unlikely]] return rooted;
  return nvmaxwell_tlb_invalidate(chip_, bar0, time, pdb.aperture, pdb.address,
                                  bar_space ? NvMaxwellInvalidateScope::BarSpace : NvMaxwellInvalidateScope::Space);
}

// The largest page the alignment of the address, the physical address and the length allow (the walker's own rule, made here so that the
// kind is chosen for the page size that is really used): 2 MiB on Pascal, the big page, 4 KiB. A dGPU's big pages map VRAM only.
uint8_t NvMaxwellAddressSpace::pick_shift(const NvMaxwellMapRequest& r) const {
  if (r.page_shift != 0) return r.page_shift;
  if (r.pages.size() != 0) return 0;   // a page list names its page size
  const uint8_t big = static_cast<uint8_t>(space_.levels().big.va_shift);
  const uint8_t candidates[3] = {chip_.is_pascal() ? k2MShift : big, big, kSmallShift};
  const uint64_t bits = r.va | r.physical | r.bytes;
  for (uint8_t c : candidates) {
    if (c != kSmallShift && !chip_.tegra && is_system(r.aperture)) continue;
    if ((bits & ((uint64_t{1} << c) - 1)) == 0) return c;
  }
  return 0;
}

// Whether the pages of a compressed mapping can carry their tags (see the header): GM20x 64 KiB pages need bit 16 of each page's address
// equal to bit 16 of its offset in the mapping (else two pages share a line half); GP10B needs 64 KiB pages below 2^40.
bool NvMaxwellAddressSpace::placement_compressible(const NvMaxwellMapRequest& r, uint8_t shift) const {
  const uint64_t page = uint64_t{1} << shift;
  if (chip_.id == NvMaxwellChipId::Gp10b) {
    if (shift != 16) return false;
    if (r.pages.size() == 0) return r.physical < kBit40 && r.bytes <= kBit40 - r.physical;
    for (uint64_t address : r.pages) {
      if (address >= kBit40) return false;
    }
    return true;
  }
  const bool gm20x_half_lines = !is_gm107(chip_) && !chip_.is_pascal() && shift == 16;
  if (!gm20x_half_lines) return true;
  if (r.pages.size() == 0) return (r.physical & k64K) == 0;   // then page n at physical + n * 64 KiB has bit 16 = bit 0 of n
  uint64_t offset = 0;
  for (uint64_t address : r.pages) {
    if (((address ^ offset) & k64K) != 0) return false;
    offset += page;
  }
  return true;
}

// Tegra: the pages were mapped with the uncompressed kind; each PTE's high half now gets the compressed kind and its tag (v1: kind 43:36,
// tag 60:44 as nvmf_comptagline gives it; v2: kind 63:56, tag 53:36). Both fields lie in bits 63:32, so one 32-bit store per entry changes
// a valid entry from one consistent state to the other.
bool NvMaxwellAddressSpace::write_tegra_tags(const NvMaxwellMapRequest& r, uint8_t kind) {
  const nv_memfifo::NvMemFifoLevels& levels = space_.levels();
  const uint32_t dual_level = levels.count - 2u;
  const uint8_t big_shift = levels.big.va_shift;
  const uint8_t dual_shift = levels.levels[dual_level].va_shift;
  const uint64_t index_mask = (uint64_t{1} << (dual_shift - big_shift)) - 1;
  const uint64_t page = uint64_t{1} << big_shift;
  const bool v2 = chip_.is_pascal();
  for (uint64_t offset = 0; offset < r.bytes; offset += page) {
    const uint64_t va = r.va + offset;
    uint64_t physical = r.physical + offset;
    if (r.pages.size() != 0 && !r.pages.try_get(offset >> big_shift, &physical)) [[unlikely]] return false;
    const Optional<uint64_t> pde = space_.directory_entry(va, dual_level);
    if (!pde.has_value()) [[unlikely]] return false;
    const nv_memfifo::NvMemFifoDualPde dual = nv_memfifo::nvmf_decode_dual_pde(mf_, nv_memfifo::NvMemFifoEntry128{pde.value(), 0});
    if (dual.is_pte || !dual.big.present) [[unlikely]] return false;
    const nv_memfifo::NvMemFifoTable* table = tables_.find(dual.big.aperture, dual.big.address);
    if (!table) [[unlikely]] return false;
    const uint64_t at = ((va >> big_shift) & index_mask) * 8;
    uint64_t entry = 0;
    if (!nv_memfifo::nvmf_load64(table->view, at, &entry) || (entry & 1) == 0) [[unlikely]] return false;
    const Optional<uint32_t> tag = nv_memfifo::nvmf_comptagline(mf_, space_.big_page_bytes(), r.comptag_first, offset, physical);
    if (!tag.has_value()) [[unlikely]] return false;
    const uint64_t kind_mask = v2 ? (uint64_t{0xff} << 56) : (uint64_t{0xff} << 36);
    const uint64_t tag_mask = v2 ? (uint64_t{0x3ffff} << 36) : (uint64_t{0x1ffff} << 44);
    if ((entry & tag_mask) != 0) [[unlikely]] return false;   // v2: an address bit above 2^40 would be lost (checked before the map)
    const uint64_t fields = v2 ? ((uint64_t{kind} << 56) | (uint64_t{tag.value()} << 36)) : ((uint64_t{kind} << 36) | (uint64_t{tag.value()} << 44));
    const uint64_t updated = (entry & ~(kind_mask | tag_mask)) | fields;
    if (!nv_memfifo::nvmf_store32(table->view, at + 4, static_cast<uint32_t>(updated >> 32))) [[unlikely]] return false;
  }
  tables_.tables_written();
  return true;
}

NvMaxwellStatus NvMaxwellAddressSpace::map(const NvMaxwellMapRequest& r, NvMaxwellMapping* out) {
  if (!space_.ready()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip_.tegra && (r.aperture == A::Vram || r.aperture == A::Peer)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (r.tags && setup_.tag_lines == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint8_t shift = pick_shift(r);
  if (shift == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (shift == k2MShift && !chip_.is_pascal()) [[unlikely]] return NvMaxwellStatus::Unsupported;

  NvMaxwellKindChoice choice;
  const NvMaxwellStatus chosen = nvmaxwell_choose_kind(chip_, r.kind, r.aperture, shift, r.tags, &choice);
  if (chosen != NvMaxwellStatus::Ok) [[unlikely]] return chosen;
  const bool compressed = choice.compressed && placement_compressible(r, shift);
  const uint8_t fallback = nvmaxwell_kind_table(chip_)[r.kind];
  const uint8_t kind = compressed ? r.kind : fallback;

  uint32_t first = 0, last = 0;
  if (compressed) {
    // One tag line per big page on GM107/GM108, per 128 KiB on GM20x, per 64 KiB on GP10B (9.2, 9.3).
    const uint64_t line_bytes = is_gm107(chip_) ? space_.big_page_bytes() : (chip_.is_pascal() ? k64K : k128K);
    const uint64_t end = uint64_t{r.comptag_first} + (r.bytes - 1) / line_bytes;
    if (end >= setup_.tag_lines || end >= (uint64_t{1} << tag_bits_)) [[unlikely]] return NvMaxwellStatus::BadArgument;
    first = r.comptag_first;
    last = static_cast<uint32_t>(end);
  }

  // The walker writes the tags itself for VRAM; on Tegra (system memory) this space writes them after the map.
  const bool walker_tags = compressed && !chip_.tegra;
  nv_memfifo::NvMemFifoMapRequest request;
  request.va = r.va;
  request.bytes = r.bytes;
  request.aperture = r.aperture;
  request.physical = r.physical;
  request.pages = r.pages;
  request.page_shift = shift;
  request.kind = walker_tags ? r.kind : fallback;
  request.tags = walker_tags;
  request.comptag_first = walker_tags ? first : 0;
  request.attributes = r.attributes;

  if (compressed) {
    // 9.3 step 3: the tag range is cleared before any PTE points at it. A range that turns out to be mapped is refused by the walker
    // next; clearing the lines reserved for this mapping first does no harm.
    const NvMaxwellStatus cleared = nvmaxwell_cbc_clear(*setup_.bar0, *setup_.time, *setup_.ltc, first, last);
    if (cleared != NvMaxwellStatus::Ok) [[unlikely]] return cleared;
  }
  const NvMaxwellStatus mapped = from_map(space_.map(request));
  if (mapped != NvMaxwellStatus::Ok) [[unlikely]] return mapped;
  if (compressed && chip_.tegra && !write_tegra_tags(r, kind)) [[unlikely]] {
    (void)space_.unmap(r.va, r.bytes);
    return NvMaxwellStatus::BadArgument;
  }
  if (out) {
    NvMaxwellMapping m;
    m.kind = kind;
    m.compressed = compressed;
    m.page_shift = shift;
    m.first_tag = first;
    m.last_tag = last;
    *out = m;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellAddressSpace::unmap(uint64_t va, uint64_t bytes) {
  if (!space_.ready()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return from_map(space_.unmap(va, bytes));
}

NvMaxwellStatus NvMaxwellAddressSpace::preallocate(uint64_t va, uint64_t bytes, uint8_t page_shift) {
  if (!space_.ready()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return from_map(space_.preallocate(va, bytes, page_shift));
}

NvMaxwellStatus NvMaxwellAddressSpace::set_sparse(uint64_t va, uint64_t bytes) {
  if (!space_.ready()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (is_gm107(chip_)) [[unlikely]] return NvMaxwellStatus::Unsupported;   // the sparse encodings are GM200+ (9.2)
  return from_map(space_.set_sparse(va, bytes));
}

NvMaxwellStatus NvMaxwellAddressSpace::clear_sparse(uint64_t va, uint64_t bytes) {
  if (!space_.ready()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (is_gm107(chip_)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  return from_map(space_.clear_sparse(va, bytes));
}

Optional<nv_memfifo::NvMemFifoTranslation> NvMaxwellAddressSpace::translate(uint64_t va) const {
  Optional<nv_memfifo::NvMemFifoTranslation> found = space_.translate(va);
  if (!found.has_value() || chip_.id != NvMaxwellChipId::Gp10b) return found;
  nv_memfifo::NvMemFifoTranslation t = found.value();
  const uint8_t entry_kind = t.pte.kind;
  const uint8_t fallback = nvmaxwell_kind_table(chip_)[entry_kind];
  if (t.page_shift != 16 || !is_system(t.pte.aperture) || fallback == kNvMaxwellKindInvalid || fallback == entry_kind) return found;
  // A compressed GP10B system-memory page: address bits 35:8 (below 2^40), tag 53:36.
  const Optional<uint64_t> raw = space_.entry(va, 16);
  if (!raw.has_value()) [[unlikely]] return found;
  t.pte.address = ((raw.value() >> 8) & 0xfffffffull) << 12;
  t.pte.comptag = static_cast<uint32_t>((raw.value() >> 36) & 0x3ffff);
  t.physical = t.pte.address + (va & (k64K - 1));
  return t;
}

}  // namespace hardware::nv_maxwell

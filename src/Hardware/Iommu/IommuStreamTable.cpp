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

#include "Hardware/Iommu/IommuStreamTable.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint32_t kPageWords = kPage / 8;
constexpr uint32_t kFewestBits = 16;       // the requester ids of a PCI segment: one that is plugged in later is covered
constexpr uint32_t kMostBits = 25, kMostLinearBits = 18, kRiscvIdBits = 24;

// SMMUv3 (ARM IHI 0070). First-level descriptor (5.1.1): how many ids the leaf covers (power of two, plus one), and its address.
constexpr uint64_t kSpan = IommuStreamTable::kArmLeafBits + 1, kLeafAddress = 0x000FFFFFFFFFFFC0ull;
// Stream table entry (5.2), word 0: valid, what happens to requests.
constexpr uint64_t kStreamValid = 1, kStreamBypass = uint64_t{4} << 1, kStreamStage1 = uint64_t{5} << 1, kStreamStage2 = uint64_t{6} << 1;
// Word 1: how the context descriptor is read (write-back, inner shareable), refusing instead of holding requests, the shareability stays the request's.
constexpr uint64_t kContextCached = 1u << 2 | 1u << 4 | 3u << 6, kNoStall = 1u << 27, kIncomingShareability = uint64_t{1} << 44;
// Word 2, stage 2: AArch64 tables, note refused requests, hold them.
constexpr uint64_t kStage2Tables64 = uint64_t{1} << 51, kStage2Stall = uint64_t{1} << 57, kStage2Record = uint64_t{1} << 58;
constexpr uint32_t kStage2ControlShift = 32;
// What both stages say about the table walks, at bit 8 of their control: write-back inner and outer, inner shareable; or past the caches, outer shareable.
constexpr uint64_t kWalksCached = 1u << 8 | 1u << 10 | 3u << 12, kWalksUncached = 2u << 12;
// Context descriptor (5.4), word 0.
constexpr uint64_t kContextNoUpperHalf = 1u << 30, kContextValid = 1u << 31, kContextTables64 = uint64_t{1} << 41, kContextStall = uint64_t{1} << 44,
                   kContextRecord = uint64_t{1} << 45, kContextAbort = uint64_t{1} << 46, kContextOwnId = uint64_t{1} << 47;
constexpr uint32_t kContextSizeShift = 32, kContextIdShift = 48;
constexpr uint64_t kMemoryTypes = 0x04FF;  // 0: write-back, 1: device nGnRE

// RISC-V IOMMU 1.0, 2.1: a directory entry is valid | page number << 10; a device context has the words tc, iohgatp, ta, fsc, and four for messages.
constexpr uint64_t kDirectoryValid = 1, kContextIsValid = 1;
constexpr uint32_t kDirectoryPageShift = 10, kTableModeShift = 60, kSecondStageIdShift = 44, kFirstStageIdShift = 12;
constexpr uint32_t kWordControl = 0, kWordSecondStage = 1, kWordAttributes = 2, kWordFirstStage = 3;

// Identity mapped memory of the allocator, as everywhere in src/Hardware/Iommu.
uint64_t address_of(ArrayView<uint64_t> table) { return reinterpret_cast<uint64_t>(table.data()); }
void store(uint64_t& slot, uint64_t value) { __atomic_store_n(&slot, value, __ATOMIC_RELEASE); }
uint64_t load(const uint64_t& slot) { return __atomic_load_n(&slot, __ATOMIC_RELAXED); }

// ARM's code for the length of physical addresses, in both stages.
uint64_t physical_size_code(uint8_t bits) {
  constexpr uint8_t kLengths[] = {32, 36, 40, 42, 44, 48};
  uint64_t code = 0;
  for (uint64_t i = 0; i < 6; ++i) code = bits >= kLengths[i] ? i : code;
  return code;
}
uint32_t bits_for(uint32_t highest) { return highest ? 32 - static_cast<uint32_t>(__builtin_clz(highest)) : 1; }
}  // namespace

uint32_t IommuStreamTable::switch_word() const {
  if (arm()) return 0;
  return format_.pages.wide_root ? kWordSecondStage : kWordFirstStage;
}

// The two entries differ in one word only, so a change of access is one store.
bool IommuStreamTable::build_entries(uint64_t device_memory) {
  for (uint64_t(&words)[8] : entry_)
    for (uint64_t& word : words) word = 0;
  const IommuPageFormat& pages = format_.pages;
  uint64_t reach[8] = {};
  if (!arm()) {
    const uint64_t mode = pages.levels + 5u;   // 8: three levels, 9: four
    reach[kWordControl] = kContextIsValid;
    reach[kWordAttributes] = uint64_t{kIommuDomainDeviceMemory} << kFirstStageIdShift;
    const uint64_t table = mode << kTableModeShift | device_memory >> 12;
    if (pages.wide_root) reach[kWordSecondStage] = table | uint64_t{kIommuDomainDeviceMemory} << kSecondStageIdShift;
    else reach[kWordFirstStage] = table;
    for (uint32_t w = 0; w < 8; ++w) entry_[0][w] = entry_[1][w] = reach[w];
    entry_[1][switch_word()] = 0;              // ("bare")
    return true;
  }
  const bool stage1 = pages.entries == IommuPageFormat::Entries::ArmStage1, held = format_.stalls == IommuStreamFormat::Stalls::Always;
  const uint64_t walks = pages.coherent ? kWalksCached : kWalksUncached, size = physical_size_code(format_.physical_bits);
  reach[1] = kIncomingShareability;
  if (stage1) {
    context_ = allocate_view<uint64_t>(*allocator_, 8, 64);
    if (context_.empty()) [[unlikely]] return false;
    context_.fill(0);
    const uint64_t input = 64 - (12 + 9u * pages.levels);
    context_[0] = input | walks | kContextNoUpperHalf | kContextValid | size << kContextSizeShift | kContextTables64 | (held ? kContextStall : 0) | kContextRecord |
                  kContextAbort | kContextOwnId | uint64_t{kIommuDomainDeviceMemory} << kContextIdShift;
    context_[1] = device_memory;
    context_[3] = kMemoryTypes;
    iommu_publish(context_.data(), 64, pages.coherent);
    reach[0] = kStreamValid | kStreamStage1 | address_of(context_);
    reach[1] |= (pages.coherent ? kContextCached : 0) | (format_.stalls == IommuStreamFormat::Stalls::Optional ? kNoStall : 0);
  } else {
    const uint64_t input = 64 - uint64_t{pages.address_bits ? pages.address_bits : 12 + 9u * pages.levels};
    const uint64_t start = pages.levels == 4 ? 2 : 1;   // the level that the walk starts at, in the unit's code
    reach[0] = kStreamValid | kStreamStage2;
    reach[2] = kIommuDomainDeviceMemory | (input | start << 6 | walks | size << 16) << kStage2ControlShift | kStage2Tables64 | kStage2Record | (held ? kStage2Stall : 0);
    reach[3] = device_memory;
  }
  for (uint32_t w = 0; w < 8; ++w) entry_[0][w] = entry_[1][w] = reach[w];
  entry_[1][0] = kStreamValid | kStreamBypass;          // (the other words do not count then)
  return true;
}

uint64_t IommuStreamTable::link(ArrayView<uint64_t> leaf) const {
  return arm() ? address_of(leaf) | kSpan : (address_of(leaf) >> 12) << kDirectoryPageShift | kDirectoryValid;
}

ArrayView<uint64_t> IommuStreamTable::leaf_of(uint32_t slot) const {
  if (!linear_.empty()) return linear_.subview(uint64_t{slot} * leaf_words(), leaf_words());
  const uint64_t entry = load(slots_[slot]), address = arm() ? entry & kLeafAddress : (entry >> kDirectoryPageShift) << 12;
  return ArrayView<uint64_t>(reinterpret_cast<uint64_t*>(address), leaf_words());   // (written by link(), from a leaf of this size)
}

void IommuStreamTable::fill_leaf(ArrayView<uint64_t> leaf, DmaAccess access) const {
  const uint64_t(&entry)[8] = entry_[access == DmaAccess::Everything];
  for (uint64_t w = 0; w < leaf.size(); ++w) leaf[w] = entry[w & (entry_words() - 1)];
  iommu_publish(leaf.data(), leaf.size() * 8, format_.pages.coherent);
}

ArrayView<uint64_t> IommuStreamTable::allocate_spare(allocators::IAllocator& allocator, bool arm) {
  const uint64_t words = arm ? 8u << kArmLeafBits : kPageWords;
  return allocate_view<uint64_t>(allocator, words, words * 8);   // (aligned to its size, as ARM wants it)
}

IommuStreamTable::Shape IommuStreamTable::shape_for(const IommuStreamFormat& format) {
  const bool arm = format.pages.entries != IommuPageFormat::Entries::RiscV;
  const uint32_t unit_bits = arm || format.id_bits < kRiscvIdBits ? format.id_bits : kRiscvIdBits;
  Shape shape{bits_for(format.last_stream), arm && (!format.two_levels || unit_bits <= kArmLeafBits), false};
  shape.bits = shape.bits < kFewestBits ? kFewestBits : shape.bits;
  shape.bits = shape.bits < unit_bits ? shape.bits : unit_bits;
  shape.possible = shape.bits <= (shape.linear ? kMostLinearBits : kMostBits);
  return shape;
}

bool IommuStreamTable::covers_devices(const IommuStreamFormat& format) { return shape_for(format).possible; }

bool IommuStreamTable::initialize(allocators::IAllocator& allocator, IommuStreamFormat format, const IommuPageTable& device_memory) {
  shutdown();
  allocator_ = &allocator;
  format_ = format;
  const Shape shape = shape_for(format);
  if (!shape.possible) [[unlikely]] return false;
  const bool linear = shape.linear;
  uint32_t bits = shape.bits;
  if (!arm() && bits < leaf_bits() + 9) bits = leaf_bits() + 9;      // (a whole page of slots)
  bits_ = static_cast<uint8_t>(bits);
  const bool coherent = format.pages.coherent;
  bool ok = build_entries(device_memory.root());
  if (linear) {
    const uint64_t words = uint64_t{8} << (bits < kArmLeafBits ? kArmLeafBits : bits);   // (at least a leaf, which leaf_of() hands out)
    if (ok) linear_ = allocate_view<uint64_t>(allocator, words, words * 8);
    if (linear_.empty()) [[unlikely]] {
      shutdown();
      return false;
    }
    fill_leaf(linear_, DmaAccess::DeviceMemory);
    return true;
  }
  const uint64_t slots = uint64_t{1} << (bits - leaf_bits());
  for (ArrayView<uint64_t>& leaf : shared_) {
    leaf = allocate_spare(allocator, arm());
    ok = ok && !leaf.empty();
  }
  if (ok) fill_leaf(shared_[0], DmaAccess::DeviceMemory);
  if (ok) fill_leaf(shared_[1], DmaAccess::Everything);
  if (ok) slots_ = allocate_view<uint64_t>(allocator, slots, slots * 8 < kPage ? kPage : slots * 8);
  if (slots_.empty()) [[unlikely]] {
    shutdown();
    return false;
  }
  slots_.fill(link(shared_[0]));
  if (!arm()) {
    // The first leaf is all of a directory with one level, whose address the unit has: it must not be exchanged later.
    const ArrayView<uint64_t> first = allocate_spare(allocator, false);
    top_ = allocate_view<uint64_t>(allocator, kPageWords, kPage);
    if (!first.empty()) {
      fill_leaf(first, DmaAccess::DeviceMemory);
      slots_[0] = link(first);
    }
    if (first.empty() || top_.empty()) [[unlikely]] {
      shutdown();
      return false;
    }
    top_.fill(0);
    for (uint64_t page = 0; page * kPageWords < slots; ++page) top_[page] = link(slots_.subview(page * kPageWords, kPageWords));
    iommu_publish(top_.data(), kPage, coherent);
  }
  iommu_publish(slots_.data(), slots * 8, coherent);
  return true;
}

void IommuStreamTable::shutdown() {
  if (!allocator_) return;
  for (uint32_t slot = 0; slot < slots_.size(); ++slot) {
    ArrayView<uint64_t> leaf = leaf_of(slot);
    if (leaf.data() != shared_[0].data() && leaf.data() != shared_[1].data()) release_view(*allocator_, leaf);
  }
  release_view(*allocator_, slots_);
  release_view(*allocator_, top_);
  release_view(*allocator_, shared_[0]);
  release_view(*allocator_, shared_[1]);
  release_view(*allocator_, linear_);
  release_view(*allocator_, context_);
  allocator_ = nullptr;
  bits_ = 0;
}

uint64_t IommuStreamTable::root(uint32_t levels) const {
  if (arm()) return address_of(linear_.empty() ? slots_ : linear_);
  if (levels == 3) return address_of(top_);
  const uint32_t reached = leaf_bits() + (levels == 2 ? 9 : 0);
  if (levels < 1 || levels > 2 || (format_.last_stream >> reached) != 0) return 0;
  return address_of(levels == 2 ? slots_ : leaf_of(0));
}

DmaAccess IommuStreamTable::access(uint32_t stream) const {
  if (!covers(stream)) return DmaAccess::DeviceMemory;
  const uint32_t in_leaf = stream & ((1u << leaf_bits()) - 1);
  const uint64_t word = load(leaf_of(stream >> leaf_bits())[uint64_t{in_leaf} * entry_words() + switch_word()]);
  return word == switch_value(DmaAccess::Everything) ? DmaAccess::Everything : DmaAccess::DeviceMemory;
}

bool IommuStreamTable::set(uint32_t stream, DmaAccess access, ArrayView<uint64_t>* spare) {
  if (!covers(stream)) [[unlikely]] return false;
  if (this->access(stream) == access) return true;
  const bool coherent = format_.pages.coherent;
  const uint32_t slot = stream >> leaf_bits();
  const uint64_t word = uint64_t{stream & ((1u << leaf_bits()) - 1)} * entry_words() + switch_word();
  ArrayView<uint64_t> leaf = leaf_of(slot);
  const bool shared = linear_.empty() && (leaf.data() == shared_[0].data() || leaf.data() == shared_[1].data());
  if (!shared) {
    store(leaf[word], switch_value(access));
    iommu_publish(&leaf[word], 8, coherent);
    return true;
  }
  if (spare->size() != leaf_words()) [[unlikely]] return false;
  if (!spare->copy_from(leaf)) [[unlikely]] return false;
  leaf = *spare;
  *spare = {};
  leaf[word] = switch_value(access);
  iommu_publish(leaf.data(), leaf.size() * 8, coherent);
  store(slots_[slot], link(leaf));
  iommu_publish(&slots_[slot], 8, coherent);
  return true;
}

bool IommuStreamTable::set_range(uint32_t first, uint32_t last, DmaAccess access) {
  const uint32_t highest = static_cast<uint32_t>((uint64_t{1} << bits_) - 1), run = 1u << leaf_bits();
  last = last < highest ? last : highest;
  for (uint64_t at = first; at <= last;) {
    const uint32_t slot = static_cast<uint32_t>(at >> leaf_bits());
    if (linear_.empty() && (at & (run - 1)) == 0 && last - at >= run - 1 && leaf_of(slot).data() == shared_[access != DmaAccess::Everything].data()) {
      slots_[slot] = link(shared_[access == DmaAccess::Everything]);
      iommu_publish(&slots_[slot], 8, format_.pages.coherent);
      at += run;
      continue;
    }
    ArrayView<uint64_t> none;
    if (!set(static_cast<uint32_t>(at), access, &none)) {
      ArrayView<uint64_t> spare = allocate_spare(*allocator_, arm());
      if (spare.empty() || !set(static_cast<uint32_t>(at), access, &spare)) [[unlikely]] {
        release_view(*allocator_, spare);
        return false;
      }
    }
    ++at;
  }
  return true;
}

}  // namespace hardware

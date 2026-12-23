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

#include "AgxUat.hpp"
#include "AgxBarriers.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::agx {

using namespace uat;

uat::Access uat::access_of(uint32_t ap, uint32_t uxn, uint32_t pxn) {
  const uint32_t key = (uxn << 1) | pxn;
  switch (ap) {
    case 0: {
      constexpr Access kRows[4] = {{false, false, false, false}, {true, false, true, false}, {false, true, false, true}, {true, true, true, true}};
      return kRows[key];
    }
    case 1: {
      constexpr Access kRows[4] = {{true, false, false, false}, {false, false, false, false}, {true, true, false, false}, {true, true, true, false}};
      return kRows[key];
    }
    case 2: {
      constexpr Access kRows[4] = {{false, false, true, false}, {false, false, false, true}, {false, false, true, true}, {false, false, false, false}};
      return kRows[key];
    }
    default: return {false, false, false, false};
  }
}

// --- TLB

#if defined(__aarch64__)
// The outer-shareable TLBI forms are ARMv8.4 (TLBIOS, TLBIRANGE); they are written as SYS instructions so that the kernel's -march need not
// name the extensions. Encodings: op1 0, CRn 8; VMALLE1OS CRm 1 op2 0, VAE1OS CRm 1 op2 1, ASIDE1OS CRm 1 op2 2, RVAE1OS CRm 5 op2 1.
void AgxCpuTlb::invalidate_all() { __asm__ volatile("sys #0, c8, c1, #0" ::: "memory"); }
void AgxCpuTlb::invalidate_asid(uint64_t operand) { __asm__ volatile("sys #0, c8, c1, #2, %0" ::"r"(operand) : "memory"); }
void AgxCpuTlb::invalidate_page(uint64_t operand) { __asm__ volatile("sys #0, c8, c1, #1, %0" ::"r"(operand) : "memory"); }
void AgxCpuTlb::invalidate_range(uint64_t operand) { __asm__ volatile("sys #0, c8, c5, #1, %0" ::"r"(operand) : "memory"); }
void AgxCpuTlb::sync() { __asm__ volatile("dsb sy" ::: "memory"); }
#endif

void uat_invalidate_range(IAgxTlb& tlb, uint32_t asid, uint64_t va, uint64_t pages) {
  full_barrier();
  while (pages > 0) {
    if (pages == 1) {
      tlb.invalidate_page(tlbi_page_operand(asid, va));
      break;
    }
    const uint64_t half = (pages + 1) / 2;
    const uint32_t bit_length = 64 - static_cast<uint32_t>(__builtin_clzll(half));
    const uint32_t scale = bit_length / 5 < 3 ? bit_length / 5 : 3;
    const uint64_t unit_pages = uint64_t{1} << (5 * scale + 1);
    const uint64_t per_unit = uint64_t{1} << (5 * scale);
    uint64_t units = (half + per_unit - 1) / per_unit;
    units = units < 32 ? units : 32;
    tlb.invalidate_range(tlbi_range_operand(asid, scale, static_cast<uint32_t>(units), va));
    const uint64_t covered = units * unit_pages;
    if (covered >= pages) break;
    pages -= covered;
    va += covered << kPageShift;
  }
  tlb.sync();
}

void uat_invalidate_context(IAgxTlb& tlb, uint32_t asid) {
  full_barrier();
  tlb.invalidate_asid(tlbi_asid_operand(asid));
  tlb.sync();
}

// --- Tables

namespace {
// The one place a table's bytes become 64-bit entries: tables are 16 KiB aligned, so every entry is naturally aligned.
uint64_t* entry_slot(ByteView table, uint64_t index) { return reinterpret_cast<uint64_t*>(table.subview(index * 8, 8).data()); }
}  // namespace

uint64_t AgxUatTables::load(ByteView table, uint64_t index) const { return __atomic_load_n(entry_slot(table, index), __ATOMIC_RELAXED); }
void AgxUatTables::store(ByteView table, uint64_t index, uint64_t value) const { __atomic_store_n(entry_slot(table, index), value, __ATOMIC_RELAXED); }

ByteView AgxUatTables::table_at(uint64_t bus) const { return ByteView(driver::dma_pointer(bus), kPageBytes); }

uint64_t AgxUatTables::index(uint64_t va, uint32_t level) const {
  const uint64_t offset = va & (kHalfBytes - 1);
  return (offset >> kLevelShift[level]) & (level == 0 ? kLevel0Entries - 1 : kEntries - 1);
}

Status AgxUatTables::attach_root(ByteView root, uint64_t root_bus, bool clear) {
  if (ready()) [[unlikely]] return Status::Busy;
  if (root.size() != kPageBytes || (root_bus & (kPageBytes - 1)) != 0 || (driver::dma_bus_address(root.data()) & 7) != 0) [[unlikely]] return Status::Invalid;
  if (clear) root.fill(0);
  root_ = root;
  root_bus_ = root_bus;
  root_owned_ = false;
  return Status::Ok;
}

Status AgxUatTables::allocate_root() {
  if (ready()) [[unlikely]] return Status::Busy;
  void* memory = allocator_.allocate_device(kPageBytes, kPageBytes);
  if (!memory) [[unlikely]] return Status::OutOfMemory;
  root_ = ByteView(static_cast<uint8_t*>(memory), kPageBytes);
  root_.fill(0);
  root_bus_ = driver::dma_bus_address(memory);
  root_owned_ = true;
  return Status::Ok;
}

void AgxUatTables::shutdown() {
  for (uint64_t bus : tables_) allocator_.deallocate(driver::dma_pointer(bus));
  tables_.clear();
  if (root_owned_ && root_.data()) allocator_.deallocate(root_.data());
  root_ = ByteView();
  root_bus_ = 0;
  root_owned_ = false;
}

bool AgxUatTables::range_ok(uint64_t va, uint64_t bytes) const {
  if (bytes == 0 || ((va | bytes) & (kPageBytes - 1)) != 0) return false;
  if (upper_) return va >= kUpperHalfBase && bytes - 1 <= ~va;
  return va < kHalfBytes && bytes <= kHalfBytes - va;
}

ByteView AgxUatTables::leaf_table(uint64_t va, bool create) {
  ByteView table = root_;
  for (uint32_t level = 0; level < 2; ++level) {
    const uint64_t slot = index(va, level);
    const uint64_t entry = load(table, slot);
    if (entry_valid(entry)) {
      table = table_at(entry_address(entry, oas_));
      continue;
    }
    if (!create) return ByteView();
    void* memory = allocator_.allocate_device(kPageBytes, kPageBytes);
    if (!memory) [[unlikely]] return ByteView();
    const uint64_t bus = driver::dma_bus_address(memory);
    if (!tables_.push_back(bus)) [[unlikely]] {
      allocator_.deallocate(memory);
      return ByteView();
    }
    ByteView fresh(static_cast<uint8_t*>(memory), kPageBytes);
    fresh.fill(0);
    full_barrier();   // the zeroed table is visible before the entry that points at it
    store(table, slot, table_entry(bus, oas_));
    table = fresh;
  }
  return table;
}

bool AgxUatTables::entry_for(uint64_t va, uint64_t* entry) const {
  if (!ready()) return false;
  ByteView table = root_;
  for (uint32_t level = 0; level < 2; ++level) {
    const uint64_t e = load(table, index(va, level));
    if (!entry_valid(e)) return false;
    table = table_at(entry_address(e, oas_));
  }
  *entry = load(table, index(va, 2));
  return true;
}

Optional<uint64_t> AgxUatTables::translate(uint64_t va) const {
  uint64_t entry = 0;
  if (!entry_for(va, &entry) || !entry_valid(entry)) return {};
  return entry_address(entry, oas_) | (va & (kPageBytes - 1));
}

Status AgxUatTables::map(uint64_t va, uint64_t physical, uint64_t bytes, Protection protection, bool user, bool repeat) {
  if (!ready()) [[unlikely]] return Status::Invalid;
  if (!range_ok(va, bytes) || (physical & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  const uint64_t limit = uint64_t{1} << oas_;
  const uint64_t span = repeat ? kPageBytes : bytes;
  if (physical >= limit || span > limit - physical) [[unlikely]] return Status::Invalid;
  const uint64_t pages = bytes >> kPageShift;
  // Nothing in the range may be mapped: checked before anything changes.
  for (uint64_t page = 0; page < pages;) {
    const uint64_t address = va + (page << kPageShift);
    ByteView leaf = leaf_table(address, false);
    if (leaf.empty()) {
      // No last-level table: the rest of its 32 MiB is free.
      const uint64_t next = ((address >> kLevelShift[1]) + 1) << kLevelShift[1];
      page += (next - address) >> kPageShift;
      continue;
    }
    if (entry_valid(load(leaf, index(address, 2)))) [[unlikely]] return Status::Busy;
    ++page;
  }
  for (uint64_t page = 0; page < pages; ++page) {
    const uint64_t address = va + (page << kPageShift);
    ByteView leaf = leaf_table(address, true);
    if (leaf.empty()) [[unlikely]] {
      if (page > 0) (void)unmap(va, page << kPageShift);
      return Status::OutOfMemory;
    }
    store(leaf, index(address, 2), page_entry(repeat ? physical : physical + (page << kPageShift), protection, user, oas_));
  }
  full_barrier();
  return Status::Ok;
}

Status AgxUatTables::unmap(uint64_t va, uint64_t bytes, uint64_t* pages_cleared) {
  if (pages_cleared) *pages_cleared = 0;
  if (!ready() || !range_ok(va, bytes)) [[unlikely]] return Status::Invalid;
  const uint64_t pages = bytes >> kPageShift;
  uint64_t cleared = 0;
  for (uint64_t page = 0; page < pages;) {
    const uint64_t address = va + (page << kPageShift);
    ByteView leaf = leaf_table(address, false);
    if (leaf.empty()) {
      const uint64_t next = ((address >> kLevelShift[1]) + 1) << kLevelShift[1];
      page += (next - address) >> kPageShift;
      continue;
    }
    const uint64_t slot = index(address, 2);
    if (entry_valid(load(leaf, slot))) {
      store(leaf, slot, 0);
      ++cleared;
    }
    ++page;
  }
  full_barrier();
  if (pages_cleared) *pages_cleared = cleared;
  return Status::Ok;
}

Status AgxUatTables::protect(uint64_t va, uint64_t bytes, Protection protection, bool user) {
  if (!ready() || !range_ok(va, bytes)) [[unlikely]] return Status::Invalid;
  const uint64_t pages = bytes >> kPageShift;
  for (uint64_t page = 0; page < pages; ++page) {
    const uint64_t address = va + (page << kPageShift);
    ByteView leaf = leaf_table(address, false);
    if (leaf.empty()) continue;
    const uint64_t slot = index(address, 2);
    const uint64_t entry = load(leaf, slot);
    if (entry_valid(entry)) store(leaf, slot, page_entry(entry_address(entry, oas_), protection, user, oas_));
  }
  full_barrier();
  return Status::Ok;
}

Status AgxUatTables::make_uncached(uint64_t va, uint64_t bytes, bool* any) {
  *any = false;
  if (!ready() || !range_ok(va, bytes)) [[unlikely]] return Status::Invalid;
  const uint64_t pages = bytes >> kPageShift;
  constexpr uint64_t kAttrMask = uint64_t{7} << kAttrShift, kApMask = uint64_t{3} << kApShift;
  for (uint64_t page = 0; page < pages; ++page) {
    const uint64_t address = va + (page << kPageShift);
    ByteView leaf = leaf_table(address, false);
    if (leaf.empty()) continue;
    const uint64_t slot = index(address, 2);
    const uint64_t entry = load(leaf, slot);
    const uint64_t attr = (entry & kAttrMask) >> kAttrShift, ap = (entry & kApMask) >> kApShift;
    if (!entry_valid(entry) || attr != kAttrCached || ap == 2) continue;   // only firmware-visible cached pages (firmware_cached())
    store(leaf, slot, (entry & ~kAttrMask) | (uint64_t{kAttrShared} << kAttrShift));
    *any = true;
  }
  full_barrier();
  return Status::Ok;
}

// --- Handoff

template <class T>
T* AgxHandoff::at(uint64_t offset) const {
  return reinterpret_cast<T*>(region_.subview(offset, sizeof(T)).data());
}

bool AgxHandoff::valid() const { return region_.size() >= kBytes && (driver::dma_bus_address(region_.data()) & 7) == 0; }

namespace {
constexpr uint64_t kMagicAp = 0x000, kMagicFw = 0x008, kLockAp = 0x010, kLockFw = 0x011, kTurn = 0x014, kCurSlot = 0x018, kFlushSlotsOffset = 0x020, kUnk640 = 0x640;
constexpr uint64_t kFlushSlotBytes = 24;
}  // namespace

uint32_t AgxHandoff::cur_slot() const { return __atomic_load_n(at<uint32_t>(kCurSlot), __ATOMIC_ACQUIRE); }

uint64_t AgxHandoff::flush_state(uint32_t slot) const {
  return __atomic_load_n(at<uint64_t>(kFlushSlotsOffset + uint64_t{slot} * kFlushSlotBytes), __ATOMIC_ACQUIRE);
}

void AgxHandoff::set_flush(uint32_t slot, uint64_t address, uint64_t size, uint64_t state) {
  const uint64_t base = kFlushSlotsOffset + uint64_t{slot} * kFlushSlotBytes;
  __atomic_store_n(at<uint64_t>(base + 8), address, __ATOMIC_RELAXED);
  __atomic_store_n(at<uint64_t>(base + 16), size, __ATOMIC_RELAXED);
  __atomic_store_n(at<uint64_t>(base), state, __ATOMIC_SEQ_CST);   // the state last: the fields are visible when it is
}

void AgxHandoff::set_flush_state(uint32_t slot, uint64_t state) {
  __atomic_store_n(at<uint64_t>(kFlushSlotsOffset + uint64_t{slot} * kFlushSlotBytes), state, __ATOMIC_SEQ_CST);
}

Status AgxHandoff::lock(driver::ITimeSource& time) {
  uint8_t* lock_ap = at<uint8_t>(kLockAp);
  uint8_t* lock_fw = at<uint8_t>(kLockFw);
  uint32_t* turn = at<uint32_t>(kTurn);
  const uint64_t start = time.now_us();
  __atomic_store_n(lock_ap, uint8_t{1}, __ATOMIC_SEQ_CST);
  full_barrier();
  while (__atomic_load_n(lock_fw, __ATOMIC_SEQ_CST) != 0) {
    if (__atomic_load_n(turn, __ATOMIC_SEQ_CST) != 0) {
      // The firmware's turn: step back until it is ours.
      __atomic_store_n(lock_ap, uint8_t{0}, __ATOMIC_SEQ_CST);
      full_barrier();
      while (__atomic_load_n(turn, __ATOMIC_SEQ_CST) != 0) {
        if (time.now_us() - start >= kLockTimeoutUs) [[unlikely]] return Status::TimedOut;
        time.delay_us(1);
      }
      __atomic_store_n(lock_ap, uint8_t{1}, __ATOMIC_SEQ_CST);
      full_barrier();
      continue;
    }
    if (time.now_us() - start >= kLockTimeoutUs) [[unlikely]] {
      __atomic_store_n(lock_ap, uint8_t{0}, __ATOMIC_SEQ_CST);
      return Status::TimedOut;
    }
    time.delay_us(1);
  }
  return Status::Ok;
}

void AgxHandoff::unlock() {
  __atomic_store_n(at<uint32_t>(kTurn), 1u, __ATOMIC_SEQ_CST);
  __atomic_store_n(at<uint8_t>(kLockAp), uint8_t{0}, __ATOMIC_RELEASE);
}

Status AgxHandoff::initialize(driver::ITimeSource& time) {
  if (!valid()) [[unlikely]] return Status::Invalid;
  __atomic_store_n(at<uint64_t>(kMagicAp), kMagic, __ATOMIC_SEQ_CST);
  __atomic_store_n(at<uint32_t>(kCurSlot), 0u, __ATOMIC_SEQ_CST);
  __atomic_store_n(at<uint64_t>(kUnk640), uint64_t{0}, __ATOMIC_SEQ_CST);
  const Status locked = lock(time);
  if (locked != Status::Ok) [[unlikely]] return locked;
  const bool ready = driver::IRegisterSpace::poll(time, kReadyTimeoutUs, kReadyPollUs,
                                                  [&] { return __atomic_load_n(at<uint64_t>(kMagicFw), __ATOMIC_SEQ_CST) == kMagic; });
  unlock();
  if (!ready) [[unlikely]] return Status::Io;
  for (uint32_t slot = 0; slot < kFlushSlots; ++slot) set_flush(slot, 0, 0, 0);
  return Status::Ok;
}

// --- TTBs

bool AgxTtbs::valid() const { return region_.size() >= kBytes && (driver::dma_bus_address(region_.data()) & 7) == 0; }

uint64_t* AgxTtbs::slot(uint32_t context, uint32_t which) const {
  return reinterpret_cast<uint64_t*>(region_.subview(uint64_t{context} * 16 + uint64_t{which} * 8, 8).data());
}

uint64_t AgxTtbs::ttb0(uint32_t context) const { return __atomic_load_n(slot(context, 0), __ATOMIC_ACQUIRE); }
uint64_t AgxTtbs::ttb1(uint32_t context) const { return __atomic_load_n(slot(context, 1), __ATOMIC_ACQUIRE); }

void AgxTtbs::install_firmware_context(uint64_t lower_root, uint64_t upper_root) {
  for (uint32_t context = 1; context < kContexts; ++context) {
    __atomic_store_n(slot(context, 0), uint64_t{0}, __ATOMIC_RELAXED);
    __atomic_store_n(slot(context, 1), uint64_t{0}, __ATOMIC_RELAXED);
  }
  __atomic_store_n(slot(0, 0), ttb(lower_root, 0), __ATOMIC_RELAXED);
  __atomic_store_n(slot(0, 1), ttb(upper_root, 0), __ATOMIC_SEQ_CST);
}

Status AgxTtbs::bind(AgxHandoff& handoff, driver::ITimeSource& time, IAgxTlb& tlb, uint32_t context, uint64_t vm_root, bool g14x, uint64_t firmware_upper_root) {
  if (context == 0 || context >= kContexts) [[unlikely]] return Status::Invalid;
  const Status locked = handoff.lock(time);
  if (locked != Status::Ok) [[unlikely]] return locked;
  if (handoff.cur_slot() == context) [[unlikely]] {
    handoff.unlock();
    return Status::Busy;   // 9.1.2: the firmware is running this context
  }
  __atomic_store_n(slot(context, 0), ttb(vm_root, context), __ATOMIC_SEQ_CST);
  __atomic_store_n(slot(context, 1), g14x ? ttb(firmware_upper_root, context) : 0, __ATOMIC_SEQ_CST);
  handoff.unlock();
  uat_invalidate_context(tlb, context);
  return Status::Ok;
}

Status AgxTtbs::unbind(AgxHandoff& handoff, driver::ITimeSource& time, IAgxTlb& tlb, uint32_t context, uint64_t vm_root) {
  if (context == 0 || context >= kContexts) [[unlikely]] return Status::Invalid;
  const Status locked = handoff.lock(time);
  if (locked != Status::Ok) [[unlikely]] return locked;
  const bool ours = ttb0(context) == ttb(vm_root, context);
  if (ours) {
    __atomic_store_n(slot(context, 0), uint64_t{0}, __ATOMIC_SEQ_CST);
    __atomic_store_n(slot(context, 1), uint64_t{0}, __ATOMIC_SEQ_CST);
  }
  handoff.unlock();
  if (ours) uat_invalidate_context(tlb, context);
  return Status::Ok;
}

}  // namespace hardware::agx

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
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Process/PageMap.hpp"
#include "Process/Process.hpp"
#include "Utility/UniquePointer.hpp"

namespace process {

// A range of addresses the address space must keep free (the kernel's own pages that the CPU's user page tables have to map).
struct AddressRange {
  uint64_t base = 0, size = 0;
};

constexpr uint8_t kProtRead = 1, kProtWrite = 2, kProtExecute = 4;

// How the CPU caches a shared region's memory. Ordinary memory is write-back; memory another agent writes without the CPU's caches seeing it (a device's, a
// host's that a virtual GPU hands out uncached or write-combined) must be mapped the way that agent says, or the program reads stale cache lines.
enum class MemoryCache : uint8_t { WriteBack = 0, WriteCombining = 1, Uncached = 2 };

// The memory of one user-mode process: a set of page-aligned regions, each with its own permissions. A private region's pages get memory of their own only when
// they are first written (or touched by the program: the page fault asks for it), so reserving or committing even gigabytes costs nothing; a page without memory
// reads as zeros. A shared region (a section view) shows memory that is not the address space's own. This is the kernel's view of the address space (the
// bounds-checked way a system call reaches user memory); it does not touch the CPU's page tables, but it remembers which ranges changed since they were last
// brought up to date (take_change), so that only those are redone.
//
// Regions never overlap and the whole space is below kUserTop. A request that does not fit (overlap, beyond the top, out of memory) fails and changes nothing.
// Memory that several address spaces map at once (a section: CreateFileMapping). The owner counts the mappings and frees the memory when the last is gone.
class SharedMemory {
 public:
  virtual void retain() = 0;
  virtual void release() = 0;
  virtual void flush() {}      // write what is in the memory back to where it came from (FlushViewOfFile)

 protected:
  SharedMemory() = default;
  ~SharedMemory() = default;
};

// What the Windows layer knows about a run of pages beyond the permissions: the PAGE_* constant it was given (copy-on-write, guard ...), the one the allocation started
// with, what kind of memory it is and whether it is only reserved. protect == 0: nothing recorded, the Windows layer derives it from the permissions.
struct PageAttributes {
  enum Type : uint8_t { Private = 0, Mapped = 1, Image = 2 };
  uint32_t protect = 0, allocation_protect = 0;
  uint8_t type = Private;
  bool reserved = false;      // reserved, not committed
  bool file_view = false;     // a view of a file (a view of plain memory can still be committed)
  bool copied = false;        // a copy-on-write page that was written to: it has a copy of its own
  bool placeholder = false;        // a placeholder (MEM_RESERVE_PLACEHOLDER): address space held for a later allocation or view to replace
  bool from_placeholder = false;   // memory that replaced a placeholder: MEM_PRESERVE_PLACEHOLDER turns it back into one
  bool write_watch = false;        // private memory allocated with MEM_WRITE_WATCH: the writes to its pages are recorded (see AddressSpace::reset_write_watch)
  bool written = false;            // (write_watch) the page was written to since the watch was last reset; until then its hardware protection has no write permission
  bool write_latched = false;      // (write_watch) its protection was changed while it was written: a decommit keeps it written (as Windows does)
  bool operator==(const PageAttributes& o) const {
    return protect == o.protect && allocation_protect == o.allocation_protect && type == o.type && reserved == o.reserved && file_view == o.file_view && copied == o.copied &&
           placeholder == o.placeholder && from_placeholder == o.from_placeholder && write_watch == o.write_watch && written == o.written &&
           write_latched == o.write_latched;
  }
};

class AddressSpace final : public IUserMemory {
 public:
  static constexpr uint64_t kPageSize = 4096;
  static constexpr uint64_t kUserTop = 0x0000800000000000ull;      // the lower half of 48-bit addresses
  // The top of a 32-bit Windows program's addresses: the last 64 KiB below 2 GiB are no man's land, as on Windows (the shared user data page is just below).
  static constexpr uint64_t kUserTop32 = 0x7FFF0000ull;
  // Where find_free() starts looking when it is asked for a place above the top: the callers' hints are made for 64-bit programs.
  static constexpr uint64_t kLowHint32 = 0x10000000ull;

  // `max_bytes` limits what all regions together may span (kNoLimit: only memory itself limits what is touched).
  explicit AddressSpace(allocators::IAllocator& allocator, uint64_t max_bytes = kNoLimit) : allocator_(allocator), retired_(allocator), regions_(allocator), pages_(allocator), max_bytes_(max_bytes) {}
  ~AddressSpace();
  static constexpr uint64_t kNoLimit = ~uint64_t{0};
  // The end of the addresses regions may have (kUserTop unless set lower: a 32-bit program's pointers reach 4 GiB at most, and Windows gives such
  // a program the lower 2 GiB). Set before anything is mapped.
  uint64_t top() const { return top_; }
  void set_top(uint64_t top) { top_ = top < kUserTop ? round_down(top) : kUserTop; }
  bool is_32bit() const { return top_ <= 0x100000000ull; }
  AddressSpace(const AddressSpace&) = delete;
  AddressSpace& operator=(const AddressSpace&) = delete;

  // Where the space's own memory comes from (for memory made to be mapped into it).
  allocators::IAllocator& allocator() const { return allocator_; }

  static constexpr uint64_t round_down(uint64_t value) { return value & ~(kPageSize - 1); }
  // False on overflow (the value has no page-aligned ceiling).
  static bool round_up(uint64_t value, uint64_t* out) {
    if (value > ~uint64_t{0} - (kPageSize - 1)) return false;
    *out = (value + kPageSize - 1) & ~(kPageSize - 1);
    return true;
  }

  // Maps [address, address + size) with `protection` (size rounded up to whole pages), zero-filled (no memory is taken until a page is written). `address` must be
  // page-aligned and size non-zero; the regions together must stay within the byte budget.
  bool map(uint64_t address, uint64_t size, uint8_t protection);
  // Maps memory that is not the address space's own: `storage` (page-aligned, `size` bytes, rounded up to pages) stays as it is and is shared with whoever else maps it.
  // `owner` is told (retain) once for the mapping and again for every piece it is cut into, and (release) when a piece is unmapped, which with deferred freeing is when the
  // CPUs can no longer see it.
  // `cache`: how the CPU is to cache it (write-back unless the memory's owner says otherwise).
  bool map_shared(uint64_t address, uint64_t size, uint8_t protection, uint8_t* storage, SharedMemory* owner, MemoryCache cache = MemoryCache::WriteBack);
  bool is_shared(uint64_t address) const;
  SharedMemory* shared_at(uint64_t address) const;
  // The pieces of regions that map `owner`'s memory: where each lies and which bytes of the owner it shows. Returns how many there are (at most `capacity` are written).
  struct ViewPart { uint64_t base = 0, size = 0; const uint8_t* storage = nullptr; };
  uint32_t views_of(const SharedMemory* owner, ViewPart* out, uint32_t capacity) const;
  // The bytes of the owner's memory that `address` shows (nullptr if it is not a shared page).
  const uint8_t* storage_at(uint64_t address) const;
  // Unmaps whatever is mapped inside [address, address + size) (size rounded up); regions that stick out are cut. Gaps are fine. False for a bad range
  // or if cutting a region ran out of memory (nothing is unmapped then).
  bool unmap(uint64_t address, uint64_t size);
  // The lowest page-aligned address at or above `hint` where `size` bytes fit between regions and below the top. A hint at or above a lowered top
  // counts as kLowHint32.
  // (When nothing fits between the hint and the top, the search starts again from the bottom: a hole below the hint is better than no room.)
  bool find_free(uint64_t size, uint64_t hint, uint64_t* out) const;
  // A free place for `size` bytes (rounded up to pages) that starts on a multiple of `alignment` (a power of two, at least a page) inside [low, high) and below the top:
  // the lowest one, or with `top_down` the highest. Keeps away from the reserved ranges.
  bool find_free_in(uint64_t size, uint64_t low, uint64_t high, uint64_t alignment, bool top_down, uint64_t* out) const;
  // Where Windows puts memory it chooses the place of in a 32-bit program, which runs out of addresses long before memory: allocations and views from the bottom
  // up (the lowest 64 KiB-aligned place at or above 64 KiB), MEM_TOP_DOWN ones and moved images from the top down, so the middle stays one large free range.
  // (Below the shared user data page at 0x7FFE0000, which is mapped there after the libraries are loaded.)
  bool find_free_windows32(uint64_t size, bool top_down, uint64_t* out) const { return find_free_in(size, kWindowsLowest, kWindowsHighest32, kWindowsGranularity, top_down, out); }
  static constexpr uint64_t kWindowsLowest = 0x10000, kWindowsGranularity = 0x10000, kWindowsHighest32 = 0x7FFE0000;
  // The end of a 64-bit Windows program's addresses (MaximumUserModeAddress + 1): the 64 KiB below kUserTop are not the program's.
  static constexpr uint64_t kWindowsUserLimit64 = 0x00007FFFFFFF0000ull;
  // Changes the permissions of a range, cutting regions at its ends. Every page of the range must be mapped, or nothing changes.
  bool protect(uint64_t address, uint64_t size, uint8_t protection);
  // Makes the region that starts at `base` exactly `size` bytes (rounded up to pages) long: new pages are zero, a size of 0 removes it. Fails if the pages
  // after it are in use, past kUserTop, or over the byte budget. This is how a heap grows.
  bool resize(uint64_t base, uint64_t size);
  // Makes this (empty) address space a copy of `source`, for fork(): the same regions with the same permissions; every private page that has memory gets a copy of
  // its bytes, and what is shared (a view of a file in memory, a section) is mapped again, so both see the same memory there. False if this space is not
  // empty or memory ran out (the space is then to be thrown away).
  bool copy_from(const AddressSpace& source);
  // The region that contains `address`: where it starts and how long it is.
  bool region_extent(uint64_t address, uint64_t* base, uint64_t* size) const;
  // The whole allocation that contains `address`: the pages one map() call created, which stay together even after protect() or unmap() cut them into
  // several regions. Returns where the surviving pieces start and the total length up to the last contiguous piece.
  bool allocation_extent(uint64_t address, uint64_t* base, uint64_t* size) const;

  // With this on, the memory behind a region that is unmapped, cut or replaced is not given back at once but kept until reclaim(): hardware page tables that other CPUs
  // still run on may point at it. The user of the page tables calls reclaim() when no CPU can have the old mappings any more.
  void set_deferred_free(bool on) { retired_.deferred = on; }
  void reclaim();

  // Addresses no region may cover (map, resize and find_free keep away from them). The ranges must outlive the address space.
  void set_reserved(ArrayView<const AddressRange> ranges) { reserved_ = ranges; }

  // For building hardware page tables: region `index` (0 .. region_count() - 1, in address order). `storage` is the memory of a shared region (page-aligned, `size`
  // bytes, there until the layout changes); a private region has none of its own: page_memory() tells, page by page.
  struct RegionInfo {
    uint64_t base = 0, size = 0;
    uint8_t protection = 0;
    const uint8_t* storage = nullptr;
    uint64_t allocation = 0;
    PageAttributes attributes;
    MemoryCache cache = MemoryCache::WriteBack;
  };
  bool region_at(uint64_t index, RegionInfo* out) const;
  // The first region that ends above `address` (region_count() if none): where to start region_at() for a range.
  uint64_t region_index(uint64_t address) const { return first_ending_after(address); }
  // Counts every change to the layout (map, unmap, protect, resize).
  uint64_t generation() const { return generation_; }

  // The memory behind one page (page-aligned address): a private page's own (nullptr while it has none) or what a shared region shows there; nullptr if unmapped.
  const uint8_t* page_memory(uint64_t page) const;
  // The same, giving a private page its (zeroed) memory first if it has none. nullptr if the page is unmapped or memory ran out.
  uint8_t* materialize(uint64_t page);
  // Calls fn(page, memory) for every private page of [start, end) that has memory of its own.
  template <typename F>
  void for_each_private_page(uint64_t start, uint64_t end, F&& fn) const { pages_.for_each(start, end, fn); }
  // Lets go of the memory of the private pages of [address, address + size): they read as zeros again (MEM_DECOMMIT, MEM_RESET, DiscardVirtualMemory). The
  // range must be mapped.
  bool discard(uint64_t address, uint64_t size);
  // The ranges whose pages changed (mapped, unmapped, protected, given other memory) since they were last taken, one at a time, merged when there are many.
  bool take_change(uint64_t* start, uint64_t* end);
  bool has_changes() const { return change_count_ != 0; }
  // Whether memory waits for reclaim() (something the CPUs may still have been able to see was let go of).
  bool has_retired() const { return !retired_.storages.empty(); }

  // The kernel's own access, which ignores the permissions (a loader fills read-only code pages this way). Fails if any byte is unmapped.
  bool read_privileged(uint64_t address, ByteView out) const { return check(address, out.size(), 0) && copy_out(address, out); }
  bool write_privileged(uint64_t address, ConstByteView data) { return check(address, data.size(), 0) && copy_in(address, data); }

  // IUserMemory: the program's access. Needs read (or write) permission on every page; fails without changing anything otherwise.
  bool read(uint64_t address, ByteView out) override { return check(address, out.size(), kProtRead) && copy_out(address, out); }
  bool write(uint64_t address, ConstByteView data) override { return writable(address, data.size()) && copy_in(address, data); }
  bool writable(uint64_t address, uint64_t size) override { return check(address, size, kProtWrite) || (break_copy_on_write(address, size) && check(address, size, kProtWrite)); }
  // (atomic on the page itself, which the program's threads on other CPUs see through the page tables)
  bool compare_exchange32(uint64_t address, uint32_t expected, uint32_t desired, uint32_t* observed) override;

  // Is every byte of the range mapped with at least these permissions?
  bool check(uint64_t address, uint64_t size, uint8_t protection) const;
  bool protection_at(uint64_t address, uint8_t* out) const;
  // The Windows attributes of [address, address + size), which must be mapped; the regions are cut at its ends.
  bool set_attributes(uint64_t address, uint64_t size, const PageAttributes& attributes);
  bool attributes_at(uint64_t address, PageAttributes* out) const;
  // Makes the regions of [address, address + size) part of the allocation the region at `with` belongs to (an image is mapped piece by piece and is one allocation).
  bool join_allocation(uint64_t address, uint64_t size, uint64_t with);
  // Makes the regions of [address, address + size) an allocation of their own (a placeholder split in parts, the rest of an allocation a release cut in two).
  bool split_allocation(uint64_t address, uint64_t size);
  // The lowest address of the allocation that contains `address`, wherever its pieces lie.
  bool allocation_base(uint64_t address, uint64_t* base) const;
  // Unmaps every region of the allocation that contains `address`.
  bool unmap_allocation(uint64_t address);
  // Changes only the PAGE_* constant and the reserved flag of [address, address + size), keeping the rest of each region's attributes.
  // A write to copy-on-write pages (PAGE_WRITECOPY, PAGE_EXECUTE_WRITECOPY) of [address, address + size): each such page gets a copy of its own (a view of a section stops
  // sharing it), becomes writable and is PAGE_READWRITE / PAGE_EXECUTE_READWRITE from then on. False if the range holds no such page or memory ran out.
  bool break_copy_on_write(uint64_t address, uint64_t size);
  // Write watch (MEM_WRITE_WATCH): a watched page that was not written since the last reset has no write permission in the tables, whatever its protection says, so its
  // first write faults; break_copy_on_write (which every write that faults or that the kernel makes on the program's behalf goes through) then records the write and
  // gives the permission back. What can happen to the watch of the pages of [address, address + size): Reset forgets their writes (and takes the permission away
  // again); Latch (their protection was changed) makes the writes outlast a decommit; Decommit forgets the writes that were not latched.
  enum class WriteWatchChange : uint8_t { Reset, Latch, Decommit };
  bool change_write_watch(uint64_t address, uint64_t size, WriteWatchChange change);
  bool reset_write_watch(uint64_t address, uint64_t size) { return change_write_watch(address, size, WriteWatchChange::Reset); }
  // The watched pages of the range count as written (a read into a buffer: Windows records the whole buffer, whatever the read brought).
  bool record_watched_writes(uint64_t address, uint64_t size);
  bool set_page_protect(uint64_t address, uint64_t size, uint32_t protect, bool reserved);
  // What the regions span (reserved, committed or touched alike), and the memory the space really uses: private pages that have memory, and the shared regions.
  uint64_t mapped_bytes() const { return mapped_bytes_; }
  uint64_t resident_bytes() const { return pages_.count() * kPageSize + shared_bytes_; }
  uint64_t private_bytes() const { return pages_.count() * kPageSize; }      // (its own pages: what only this space uses; shared regions are counted by everyone who maps them)
  uint64_t region_count() const { return regions_.count(); }

 private:
  // Memory of regions that went away while deferred_free is on.
  struct RetiredPiece {
    uint8_t* storage = nullptr;
    SharedMemory* shared = nullptr;      // set: a mapping to let go of instead of memory to free
  };
  struct Retired {
    explicit Retired(allocators::IAllocator& allocator) : storages(allocator) {}
    List<RetiredPiece> storages;
    bool deferred = false;
  };
  // One run of pages and the page-aligned memory behind it (`capacity` may exceed `size` after a cut or a shrink).
  struct Region {
    Region(allocators::IAllocator& allocator, Retired& retired) : allocator_(allocator), retired_(retired) {}
    ~Region() { release(); }
    Region(const Region&) = delete;
    Region& operator=(const Region&) = delete;
    void release();      // lets go of the shared memory (private pages are in the page map)
    uint64_t base = 0, size = 0, allocation = 0;      // `allocation` ties together the pieces of one map() call
    uint8_t protection = 0;
    PageAttributes attributes;
    uint8_t* storage = nullptr;          // a shared region's memory (nullptr for a private one)
    SharedMemory* shared = nullptr;      // not ours: a section's memory, which we only map
    MemoryCache cache = MemoryCache::WriteBack;

   private:
    allocators::IAllocator& allocator_;
    Retired& retired_;
  };
  bool overlaps_reserved(uint64_t start, uint64_t end, uint64_t* reserved_end = nullptr) const;

  // The index of the first region whose end is above `address` (count() if none).
  uint64_t first_ending_after(uint64_t address) const;
  // Both assume check() passed for the range.
  bool copy_out(uint64_t address, ByteView out) const;
  bool copy_in(uint64_t address, ConstByteView data);
  // Makes `address` (page-aligned) a region boundary (the tail of the region it falls inside becomes a region of its own).
  bool split_at(uint64_t address);
  bool record_watched_write(uint64_t page);      // (break_copy_on_write, record_watched_writes: one page)
  bool prepare_range(uint64_t address, uint64_t size, uint64_t* end) const;
  // Joins the regions of [first, last] with the ones next to them where nothing tells them apart, so repeated protection changes do not leave many small pieces.
  void coalesce(uint64_t first, uint64_t last);
  bool same_kind(const Region& a, const Region& b) const;
  // Frees (or retires) the private pages of [start, end).
  void drop_pages(uint64_t start, uint64_t end);
  void retire(uint8_t* page);
  void note_change(uint64_t start, uint64_t end);
  // A shared region whose pages are copied before the kernel writes them: an image (shared by every process that maps it) or a copy-on-write view.
  static bool keeps_private_copies(const Region& r);
  // Gives the page of a shared region a private copy of what it shows (its protection and attributes stay). True if it is private now.
  bool privatize(uint64_t page);
  void remove_region(uint64_t index);

  allocators::IAllocator& allocator_;
  Retired retired_;
  List<UniquePointer<Region>> regions_;      // sorted by base
  PageMap pages_;                            // the memory of the private pages
  uint64_t max_bytes_;
  uint64_t top_ = kUserTop;
  uint64_t mapped_bytes_ = 0;
  uint64_t shared_bytes_ = 0;
  static constexpr uint32_t kMaxChanges = 16;
  struct Change { uint64_t start = 0, end = 0; };
  Change changes_[kMaxChanges];
  uint32_t change_count_ = 0;
  uint64_t next_allocation_ = 1;
  uint64_t generation_ = 0;
  ArrayView<const AddressRange> reserved_;
};

}  // namespace process

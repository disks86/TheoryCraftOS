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

// Where i915 GEM objects live in the GPU's address spaces (docs/Hardware/Intel/MemoryAndSubmission.md 17.1 step 6, 9.2 layout rules,
// 9.4 fenced placement): the execbuffer's address-space manager.
//
// Model:
//  - IntelMemI915AddressSpace is one address space: a full-PPGTT VM (gen 8 and later, one per IntelMemI915Vm), or the part of the GGTT
//    the family unit gives to user objects (contexts without their own address space: gen 2 to 7; on gen 6/7 the aliasing PPGTT uses the
//    same addresses, so a binding can be in the PPGTT ("local"), the GGTT ("global") or both). It keeps one binding per object: the range
//    it occupies, which tables hold its entries, the calls that use it (pins), and the last request that used it.
//  - pin() is step 6 for one object: an existing binding stays where it is unless the request says it is misplaced (smaller than
//    pad-to-size, misaligned, pinned elsewhere, a relocated batch below the 256 KiB bias, above 4 GiB without the 48-bit flag, or outside
//    the aperture or the fence layout it needs); otherwise it is rebound, at the soft-pinned address or the first range that fits,
//    evicting bindings that no call uses and whose last request has finished. No room: ENOSPC. A misplaced binding still in use by the
//    GPU is waited for before it moves (the reference's unbind waits too).
//  - The page-table writes, TLB invalidation and fence registers are the family unit's (IIntelMemI915BindBackend); the pages are the
//    GEM device's: a binding holds one page pin (IntelMemI915Gem::pin_pages) for as long as it exists.
//  - IntelMemI915Bindings is the device's registry of address spaces and the GEM objects' observer: an object being freed loses its
//    bindings everywhere, and the shrinker drops idle bindings of DONTNEED objects before it purges them.
//
// Lifetime: the registry outlives every address space; the GGTT's space is the registry's, a VM's space is destroyed with the VM (its
// IIntelMemI915VmAttachment). A request that uses a binding holds a reference to the object and to the VM until it retires, so neither
// goes while the GPU still reads through the binding (step 9).
//
// Locks: an address space's mutex is never held while calling into IntelMemI915Gem (page pins are taken before it and given back after
// it). The order is GEM device -> registry -> address space; the backend is called with the address space's mutex held and must not
// call back into these classes.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_mem {

// Batches that have relocations and are not pinned stay at or above this address (17.1 step 6).
inline constexpr uint64_t kI915BatchBias = 256 * 1024;

// Which tables hold a binding's entries.
inline constexpr uint8_t kI915BindLocal = 1;    // the address space's own table (a VM's PPGTT, gen 6/7 the aliasing PPGTT)
inline constexpr uint8_t kI915BindGlobal = 2;   // the GGTT

class IIntelMemI915BindBackend {
 public:
  // Writes the entries of address space `space` (I915SpaceConfig::token) from `address` for the object's pages (present and pinned),
  // with the object's cache level or PAT index, read-only for a read-only object, in the tables `tables` names. 0, or a negated errno
  // (ENOMEM for page tables); nothing stays written on failure.
  [[nodiscard]] virtual int32_t bind(uint64_t space, IntelMemI915Object& object, uint64_t address, uint8_t tables) = 0;
  // Points [address, address + bytes) of the tables `tables` names back at scratch and invalidates the TLBs (9.6).
  virtual void unbind(uint64_t space, uint64_t address, uint64_t bytes, uint8_t tables) = 0;
  // Gen 2/3: a fence register over `region` for the object `owner` (its id), pinned once more (IntelMemFences::pin). 0, or EDEADLK when
  // every fence is pinned (user space calls again).
  [[nodiscard]] virtual int32_t pin_fence(uint64_t owner, const FenceRegion& region) = 0;
  virtual void unpin_fence(uint64_t owner) = 0;
  // The object's binding went away: a fence it still has is given back (IntelMemFences::release).
  virtual void release_fence(uint64_t owner) = 0;

 protected:
  ~IIntelMemI915BindBackend() = default;
};

struct I915SpaceConfig {
  uint64_t token = 0;          // passed to the backend: 0 for the GGTT, the VM's token for a VM
  uint64_t start = 0;          // [start, end): where user objects may be placed
  uint64_t end = 0;
  uint64_t mappable_end = 0;   // the GGTT: the aperture's end (objects the CPU or a fence reaches through it lie below); 0: none
  bool ggtt = false;           // the GGTT (bindings are global)
  bool aliasing = false;       // gen 6/7: with ggtt, the aliasing PPGTT shares the addresses (local and global bindings differ)
  bool guard_page = false;     // Sandy Bridge's GGTT: one scratch page after every object (9.2 layout rules)
};

// What step 6 asks of one object's binding.
struct I915BindRequest {
  static constexpr uint64_t kNoFixedAddress = ~uint64_t{0};
  uint64_t pad_to_size = 0;                 // the binding covers at least this many bytes (EXEC_OBJECT_PAD_TO_SIZE)
  uint64_t alignment = 0;                   // a power of two, or 0
  uint64_t fixed = kNoFixedAddress;         // EXEC_OBJECT_PINNED: exactly here
  uint64_t bias = 0;                        // not below this address (a relocated, unpinned batch: kI915BatchBias)
  bool zone_4g = false;                     // without EXEC_OBJECT_SUPPORTS_48B_ADDRESS: the end, rounded up to a page, at most 4 GiB
  bool mappable = false;                    // the CPU or a fence reaches it through the aperture
  bool global = false;                      // also in the GGTT (gen 6/7 NEEDS_GTT, a secure batch, Sandy Bridge's instruction writes)
  bool fence = false;                       // gen 2/3: a fence register (tiled, NEEDS_FENCE); implies mappable
};

struct I915Binding {
  IntelMemI915Object* object = nullptr;     // valid while the binding exists: the observer drops it before the object goes
  uint64_t object_id = 0;
  uint64_t start = 0;
  uint64_t node_bytes = 0;                  // the range it occupies, without the guard page
  uint64_t fence_bytes = 0;                 // gen 2/3 with a fence: the fenced region (fence_layout)
  uint64_t fence_alignment = 0;
  SharedPointer<IntelMemDmaFence> active;   // the last request that used it (null: none)
  uint64_t used = 0;                        // eviction order: the oldest idle binding goes first
  uint32_t pins = 0;                        // calls using it now: never moved or evicted while non-zero
  uint32_t fence_pins = 0;
  uint8_t tables = 0;                       // kI915Bind*
  bool had_fence = false;
};

class IntelMemI915Bindings;

class IntelMemI915AddressSpace final : public IIntelMemI915VmAttachment {
 public:
  IntelMemI915AddressSpace(IntelMemI915Bindings& registry, const I915SpaceConfig& config);
  ~IntelMemI915AddressSpace();   // every binding dropped (entries back to scratch, pages unpinned)
  IntelMemI915AddressSpace(const IntelMemI915AddressSpace&) = delete;
  IntelMemI915AddressSpace& operator=(const IntelMemI915AddressSpace&) = delete;

  const I915SpaceConfig& config() const { return config_; }

  // Step 6 for one object: on success `*binding` is pinned for the caller (pins + 1, and the fence register with request.fence for a
  // tiled object: then `*fenced` is set, to be passed to unpin()) and `*address` is its start. EINVAL (a fixed address the space cannot hold: misaligned, past the end or past 4 GiB), ENOSPC (no room even
  // after evicting every idle binding, or the fixed range overlaps one that is in use), EFAULT (a purged object), ENOMEM, ERESTARTSYS
  // (interrupted while waiting for a misplaced binding to go idle), EDEADLK (no fence register), or the backend's error.
  [[nodiscard]] int32_t pin(IntelMemI915Object& object, const I915BindRequest& request, I915Binding** binding, uint64_t* address,
                            bool* fenced);
  // Adds the GGTT entries to a pinned binding (Sandy Bridge: a relocation with the instruction write domain targets it). 0 or the
  // backend's error.
  [[nodiscard]] int32_t make_global(I915Binding& binding);
  // The request `fence` uses the binding (step 9): it is not evicted until that fence has signalled.
  void mark_active(I915Binding& binding, const SharedPointer<IntelMemDmaFence>& fence);
  // Ends one pin() (with `fenced`: one that pinned a fence register).
  void unpin(I915Binding& binding, bool fenced);
  // Drops every binding no call uses and whose last request has finished (the execbuffer's second pass, when the first ran out of room;
  // `only` non-null: just that object's binding). Returns how many went.
  uint32_t evict_idle(const IntelMemI915Object* only = nullptr);

  // For tests and diagnostics: the binding of an object, copied out (false: none).
  [[nodiscard]] bool lookup(const IntelMemI915Object& object, I915Binding* out);
  uint64_t binding_count();
  // The ranges are sorted and never overlap (a test invariant).
  bool consistent();

 private:
  friend class IntelMemI915Bindings;

  struct Range {
    uint64_t lo = 0, hi = 0;
  };

  // `fence_bytes` / `fence_alignment`: the fence layout the object needs now (with request.fence).
  static bool misplaced(const I915Binding& binding, const I915BindRequest& request, uint64_t fence_bytes, uint64_t fence_alignment,
                        uint64_t mappable_end);
  uint64_t guard() const { return config_.guard_page ? kI915PageSize : 0; }
  uint64_t occupied_end(const I915Binding& binding) const { return binding.start + binding.node_bytes + guard(); }
  uint64_t lower_index(uint64_t address) const;   // the first binding (in order_) that ends after `address`
  bool idle(const I915Binding& binding) const;
  bool fit_gap(uint64_t gap_lo, uint64_t gap_hi, const Range& range, uint64_t bytes, uint64_t alignment, uint64_t* at) const;
  bool find_space(const Range& range, uint64_t bytes, uint64_t alignment, uint64_t* at) const;
  int32_t insert_locked(IntelMemI915Object& object, const I915BindRequest& request, uint64_t fence_bytes, uint64_t fence_alignment,
                        I915Binding** out);
  int32_t evict_for_range_locked(const Range& range, uint64_t bytes, uint64_t alignment, uint64_t* at);
  int32_t evict_overlapping_locked(uint64_t lo, uint64_t hi);
  int32_t add_tables_locked(I915Binding& binding, uint8_t tables);
  // Removes the binding: entries unbound, fence released, its page pin owed (`defer_unpin`: queued for unpin_deferred()).
  void remove_locked(I915Binding& binding, bool defer_unpin);
  void unpin_deferred();   // gives the owed page pins back; called without the mutex
  uint8_t tables_for(bool global) const;

  IntelMemI915Bindings& registry_;
  I915SpaceConfig config_;
  kernel::Mutex mutex_;
  Hive<I915Binding> bindings_;
  List<I915Binding*> order_;                          // by start
  Dictionary<uint64_t, I915Binding*> by_object_;
  // Object ids whose page pin is to be given back once the mutex is released. Its capacity is kept at least the number of bindings plus
  // the ids already owed, so that removing a binding never needs memory.
  List<uint64_t> owed_unpins_;
  uint64_t clock_ = 0;
};

class IntelMemI915Bindings final : public IIntelMemI915ObjectObserver {
 public:
  IntelMemI915Bindings(IntelMemI915Gem& gem, IIntelMemI915BindBackend& backend, IIntelMemFenceWaiter& waiter,
                       allocators::IAllocator& allocator);
  ~IntelMemI915Bindings();
  IntelMemI915Bindings(const IntelMemI915Bindings&) = delete;
  IntelMemI915Bindings& operator=(const IntelMemI915Bindings&) = delete;

  // The GGTT range user objects get (once, at device bring-up: the family unit reserves it from IntelMemGgtt). EINVAL for an empty or
  // unaligned range or a second call, ENOMEM.
  [[nodiscard]] int32_t set_ggtt(const I915SpaceConfig& config);
  IntelMemI915AddressSpace* ggtt() { return ggtt_.get(); }
  // A full-PPGTT VM's space, made at first use ([0, total)). ENOMEM.
  [[nodiscard]] int32_t space_for(IntelMemI915Vm& vm, IntelMemI915AddressSpace** out);
  // The address space a context's objects go into: its VM's, or the GGTT's. ENOMEM, or ENODEV when the GGTT was never given.
  [[nodiscard]] int32_t space_for_context(const IntelMemI915Context& context, IntelMemI915AddressSpace** out);

  void object_released(IntelMemI915Object& object) override;
  [[nodiscard]] uint32_t release_idle_bindings(IntelMemI915Object& object) override;

  IntelMemI915Gem& gem() { return gem_; }
  IIntelMemI915BindBackend& backend() { return backend_; }
  IIntelMemFenceWaiter& waiter() { return waiter_; }
  allocators::IAllocator& allocator() { return allocator_; }
  uint32_t space_count();

 private:
  friend class IntelMemI915AddressSpace;
  [[nodiscard]] bool attach(IntelMemI915AddressSpace* space);
  void detach(IntelMemI915AddressSpace* space);

  IntelMemI915Gem& gem_;
  IIntelMemI915BindBackend& backend_;
  IIntelMemFenceWaiter& waiter_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  List<IntelMemI915AddressSpace*> spaces_;
  UniquePointer<IntelMemI915AddressSpace> ggtt_;
};

}  // namespace hardware::intel_mem

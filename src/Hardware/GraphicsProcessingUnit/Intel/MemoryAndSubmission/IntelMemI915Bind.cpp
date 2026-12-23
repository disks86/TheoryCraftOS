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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint64_t kPage = kI915PageSize;
constexpr uint64_t k4GiB = uint64_t{1} << 32;

constexpr uint64_t page_round_up(uint64_t v) { return (v + (kPage - 1)) & ~(kPage - 1); }
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1u)) == 0; }
constexpr uint64_t max_of(uint64_t a, uint64_t b) { return a > b ? a : b; }
constexpr uint64_t min_of(uint64_t a, uint64_t b) { return a < b ? a : b; }

// `v` rounded up to `alignment` (a power of two); false when that wraps.
bool align_up(uint64_t v, uint64_t alignment, uint64_t* out) {
  const uint64_t mask = alignment - 1u;
  if (v > ~uint64_t{0} - mask) [[unlikely]] return false;
  *out = (v + mask) & ~mask;
  return true;
}

}  // namespace

// ---------------------------------------------------------------- address space

IntelMemI915AddressSpace::IntelMemI915AddressSpace(IntelMemI915Bindings& registry, const I915SpaceConfig& config)
    : registry_(registry), config_(config), bindings_(registry.allocator()), order_(registry.allocator()),
      by_object_(registry.allocator()), owed_unpins_(registry.allocator()) {}

IntelMemI915AddressSpace::~IntelMemI915AddressSpace() {
  registry_.detach(this);
  {
    kernel::ScopedMutex lock(mutex_);
    while (order_.count() != 0) remove_locked(*order_[order_.count() - 1], true);
  }
  unpin_deferred();
}

uint8_t IntelMemI915AddressSpace::tables_for(bool global) const {
  if (!config_.ggtt) return kI915BindLocal;
  if (!config_.aliasing) return kI915BindGlobal;   // gen 2 to 5: the GGTT is the only table
  return static_cast<uint8_t>(kI915BindLocal | (global ? kI915BindGlobal : 0));
}

bool IntelMemI915AddressSpace::idle(const I915Binding& binding) const {
  return binding.pins == 0 && (!binding.active || binding.active->signaled());
}

uint64_t IntelMemI915AddressSpace::lower_index(uint64_t address) const {
  uint64_t lo = 0, hi = order_.count();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    if (occupied_end(*order_[mid]) <= address) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

// 17.1 step 6: whether a binding no longer satisfies what this call asks of it.
bool IntelMemI915AddressSpace::misplaced(const I915Binding& b, const I915BindRequest& r, uint64_t fence_bytes, uint64_t fence_alignment,
                                         uint64_t mappable_end) {
  if (b.node_bytes < r.pad_to_size) return true;
  if (r.alignment != 0 && (b.start & (r.alignment - 1u)) != 0) return true;
  if (r.fixed != I915BindRequest::kNoFixedAddress && b.start != r.fixed) return true;
  if (b.start < r.bias) return true;
  // Without the 48-bit flag: the end, rounded up to a page, must not pass 4 GiB.
  if (r.zone_4g && b.start + page_round_up(b.node_bytes) > k4GiB) return true;
  if (r.mappable && b.start + b.node_bytes > mappable_end) return true;
  // A fence: the region it covers (the object's layout now: its tiling may have changed since it was bound) must lie inside the
  // binding, aligned as the generation needs, and below the aperture's end.
  if (r.fence) {
    if (b.node_bytes < fence_bytes || (b.start & (fence_alignment - 1u)) != 0 || b.start + fence_bytes > mappable_end) return true;
  }
  return false;
}

bool IntelMemI915AddressSpace::fit_gap(uint64_t gap_lo, uint64_t gap_hi, const Range& range, uint64_t bytes, uint64_t alignment,
                                       uint64_t* at) const {
  const uint64_t lo = max_of(gap_lo, range.lo);
  const uint64_t hi = min_of(gap_hi, range.hi);
  if (lo >= hi) return false;
  uint64_t aligned = 0;
  if (!align_up(lo, alignment, &aligned)) [[unlikely]] return false;
  // The binding and its guard page must fit before the gap's end; only the object itself must lie below the range's end.
  const uint64_t need = bytes + guard();
  if (aligned >= gap_hi || gap_hi - aligned < need) return false;
  if (aligned >= hi || hi - aligned < bytes) return false;
  *at = aligned;
  return true;
}

// First fit in [range.lo, range.hi) between the bindings in order_.
bool IntelMemI915AddressSpace::find_space(const Range& range, uint64_t bytes, uint64_t alignment, uint64_t* at) const {
  const uint64_t count = order_.count();
  uint64_t i = lower_index(range.lo);
  uint64_t gap_lo = i == 0 ? config_.start : occupied_end(*order_[i - 1]);
  for (; i <= count; ++i) {
    const uint64_t gap_hi = i == count ? config_.end : order_[i]->start;
    if (gap_lo >= range.hi) return false;
    if (fit_gap(gap_lo, gap_hi, range, bytes, alignment, at)) return true;
    if (i < count) gap_lo = occupied_end(*order_[i]);
  }
  return false;
}

void IntelMemI915AddressSpace::remove_locked(I915Binding& binding, bool defer_unpin) {
  registry_.backend().unbind(config_.token, binding.start, binding.node_bytes, binding.tables);
  if (binding.had_fence) registry_.backend().release_fence(binding.object_id);
  const uint64_t index = lower_index(binding.start);
  if (index < order_.count() && order_[index] == &binding) (void)order_.remove_at(index);
  (void)by_object_.remove(binding.object_id);
  // The capacity was reserved when the binding was made: this cannot need memory.
  if (defer_unpin) (void)owed_unpins_.push_back(binding.object_id);
  (void)bindings_.erase(&binding);
}

void IntelMemI915AddressSpace::unpin_deferred() {
  for (;;) {
    constexpr uint32_t kBatch = 32;
    uint64_t ids[kBatch];
    uint32_t n = 0;
    {
      kernel::ScopedMutex lock(mutex_);
      while (n < kBatch && owed_unpins_.count() != 0) {
        ids[n++] = owed_unpins_[owed_unpins_.count() - 1];
        (void)owed_unpins_.remove_at(owed_unpins_.count() - 1);
      }
    }
    if (n == 0) return;
    for (uint32_t i = 0; i < n; ++i) registry_.gem().unpin_pages_id(ids[i]);
  }
}

// Soft-pinning: the bindings overlapping [lo, hi) go if they are idle; one that is in use means no room.
int32_t IntelMemI915AddressSpace::evict_overlapping_locked(uint64_t lo, uint64_t hi) {
  uint64_t i = lower_index(lo);
  for (uint64_t j = i; j < order_.count() && order_[j]->start < hi; ++j) {
    if (!idle(*order_[j])) [[unlikely]] return -err::kNoSpc;
  }
  while (i < order_.count() && order_[i]->start < hi) remove_locked(*order_[i], true);
  return 0;
}

// No gap was large enough: idle bindings that reach into the range go, oldest first, until the gap left by one of them fits.
int32_t IntelMemI915AddressSpace::evict_for_range_locked(const Range& range, uint64_t bytes, uint64_t alignment, uint64_t* at) {
  for (;;) {
    I915Binding* victim = nullptr;
    for (uint64_t i = lower_index(range.lo); i < order_.count() && order_[i]->start < range.hi; ++i) {
      I915Binding* b = order_[i];
      if (!idle(*b)) continue;
      victim = (victim == nullptr || b->used < victim->used) ? b : victim;
    }
    if (victim == nullptr) [[unlikely]] return -err::kNoSpc;
    const uint64_t index = lower_index(victim->start);
    remove_locked(*victim, true);
    // The gap the victim left, merged with its neighbours' gaps: the only one that can have changed.
    const uint64_t gap_lo = index == 0 ? config_.start : occupied_end(*order_[index - 1]);
    const uint64_t gap_hi = index == order_.count() ? config_.end : order_[index]->start;
    if (fit_gap(gap_lo, gap_hi, range, bytes, alignment, at)) return 0;
  }
}

int32_t IntelMemI915AddressSpace::add_tables_locked(I915Binding& binding, uint8_t tables) {
  const uint8_t missing = static_cast<uint8_t>(tables & ~binding.tables);
  if (missing == 0) return 0;
  const int32_t bound = registry_.backend().bind(config_.token, *binding.object, binding.start, missing);
  if (bound != 0) [[unlikely]] return bound;
  binding.tables = static_cast<uint8_t>(binding.tables | missing);
  return 0;
}

int32_t IntelMemI915AddressSpace::insert_locked(IntelMemI915Object& object, const I915BindRequest& r, uint64_t fence_bytes,
                                                uint64_t fence_alignment, I915Binding** out) {
  uint64_t bytes = max_of(page_round_up(object.size), r.pad_to_size);
  bytes = max_of(bytes, fence_bytes);
  uint64_t alignment = max_of(r.alignment, kPage);
  alignment = max_of(alignment, fence_alignment);
  const bool mappable = r.mappable || r.fence;

  Range range{max_of(config_.start, r.bias), config_.end};
  if (r.zone_4g) range.hi = min_of(range.hi, k4GiB);
  if (mappable) {
    if (config_.mappable_end == 0) [[unlikely]] return -err::kNoSpc;   // no aperture
    range.hi = min_of(range.hi, config_.mappable_end);
  }

  // Room for the bookkeeping first, so that nothing below fails half-way for want of memory.
  if (!order_.reserve(order_.count() + 1) || !by_object_.reserve(by_object_.count() + 1) ||
      !owed_unpins_.reserve(owed_unpins_.count() + bindings_.count() + 1)) [[unlikely]] {
    return -err::kNoMem;
  }

  uint64_t at = 0;
  if (r.fixed != I915BindRequest::kNoFixedAddress) {
    at = r.fixed;
    if ((at & (alignment - 1u)) != 0) [[unlikely]] return -err::kInval;
    if (at > range.hi || range.hi - at < bytes) [[unlikely]] return -err::kInval;
    // Below the managed range (reserved by the kernel) nothing can be bound.
    if (at < range.lo) [[unlikely]] return -err::kNoSpc;
    const uint64_t end = at + bytes + guard();   // at + bytes <= range.hi <= config_.end: no wrap
    if (end > config_.end) [[unlikely]] return -err::kNoSpc;   // no room for the guard page
    // A neighbour's guard page reaching into the range counts as an overlap, as does ours reaching into the next one.
    const int32_t cleared = evict_overlapping_locked(at, end);
    if (cleared != 0) [[unlikely]] return cleared;
  } else {
    if (range.lo >= range.hi || range.hi - range.lo < bytes) [[unlikely]] return -err::kNoSpc;
    bool found = false;
    // In the GGTT, objects that do not need the aperture go above it first, keeping it for those that do.
    if (!mappable && config_.mappable_end > range.lo && config_.mappable_end < range.hi) {
      found = find_space(Range{config_.mappable_end, range.hi}, bytes, alignment, &at);
    }
    if (!found) found = find_space(range, bytes, alignment, &at);
    if (!found) {
      const int32_t evicted = evict_for_range_locked(range, bytes, alignment, &at);
      if (evicted != 0) [[unlikely]] return evicted;
    }
  }

  I915Binding* b = bindings_.emplace();
  if (b == nullptr) [[unlikely]] return -err::kNoMem;
  b->object = &object;
  b->object_id = object.id;
  b->start = at;
  b->node_bytes = bytes;
  b->fence_bytes = fence_bytes;
  b->fence_alignment = fence_alignment;
  b->used = ++clock_;
  const int32_t bound = registry_.backend().bind(config_.token, object, at, tables_for(r.global));
  if (bound != 0) [[unlikely]] {
    (void)bindings_.erase(b);
    return bound;
  }
  b->tables = tables_for(r.global);
  (void)order_.insert(lower_index(at), b);   // reserved above
  if (!by_object_.put(object.id, b)) [[unlikely]] {
    remove_locked(*b, false);
    return -err::kNoMem;
  }
  *out = b;
  return 0;
}

int32_t IntelMemI915AddressSpace::pin(IntelMemI915Object& object, const I915BindRequest& r, I915Binding** binding, uint64_t* address,
                                      bool* fenced) {
  *binding = nullptr;
  *fenced = false;
  if (r.alignment != 0 && !power_of_two(r.alignment)) [[unlikely]] return -err::kInval;
  // The fence layout a tiled object needs (gen 2/3); an untiled object needs no fence.
  uint64_t fence_bytes = 0, fence_alignment = 0;
  I915BindRequest request = r;
  if (request.fence) {
    if (object.tiling == Tiling::None) {
      request.fence = false;
    } else {
      const IntelMemDevice& device = registry_.gem().facts().device;
      if (fence_layout(device, object.size, object.stride, object.tiling, &fence_bytes, &fence_alignment) != MemStatus::Ok) [[unlikely]] {
        return -err::kInval;
      }
    }
  }
  // The binding's page pin, taken before the mutex (see the header's lock order); given back below if a binding already holds one.
  const int32_t pages = registry_.gem().pin_pages(object);
  if (pages != 0) [[unlikely]] return pages;

  int32_t result = 0;
  bool keep_page_pin = false;
  for (;;) {
    SharedPointer<IntelMemDmaFence> wait_for;
    {
      kernel::ScopedMutex lock(mutex_);
      I915Binding** found = by_object_.find(object.id);
      I915Binding* b = found ? *found : nullptr;
      if (b != nullptr && misplaced(*b, request, fence_bytes, fence_alignment, config_.mappable_end)) {
        if (b->pins != 0) [[unlikely]] {
          result = -err::kNoSpc;   // another call (or an earlier entry of this one) holds it where it is
          break;
        }
        if (b->active && !b->active->signaled()) {
          wait_for = b->active;   // still read by the GPU at its old address: wait outside the mutex, then look again
        } else {
          remove_locked(*b, true);
          b = nullptr;
        }
      }
      if (!wait_for) {
        if (b == nullptr) {
          result = insert_locked(object, request, fence_bytes, fence_alignment, &b);
          if (result != 0) [[unlikely]] break;
          keep_page_pin = true;
        } else {
          result = add_tables_locked(*b, tables_for(request.global));
          if (result != 0) [[unlikely]] break;
        }
        if (request.fence) {
          b->fence_bytes = fence_bytes;
          b->fence_alignment = fence_alignment;
          result = registry_.backend().pin_fence(object.id, FenceRegion{b->start, fence_bytes, object.stride, object.tiling});
          if (result != 0) [[unlikely]] {
            if (keep_page_pin && b->pins == 0 && !b->active) {
              remove_locked(*b, false);   // made for this call only: undone, and its page pin is the one given back below
              keep_page_pin = false;
            }
            break;
          }
          b->had_fence = true;
          ++b->fence_pins;
        }
        ++b->pins;
        b->used = ++clock_;
        *fenced = request.fence;
        *binding = b;
        *address = b->start;
        break;
      }
    }
    const IIntelMemFenceWaiter::Result waited = registry_.waiter().wait(*wait_for, IIntelMemFenceWaiter::kForeverNs);
    if (waited == IIntelMemFenceWaiter::Result::Interrupted) [[unlikely]] {
      result = -err::kRestartSys;
      break;
    }
    if (waited != IIntelMemFenceWaiter::Result::Signaled) [[unlikely]] {
      result = -err::kTime;
      break;
    }
  }
  unpin_deferred();
  if (!keep_page_pin) registry_.gem().unpin_pages(object);
  return result;
}

int32_t IntelMemI915AddressSpace::make_global(I915Binding& binding) {
  kernel::ScopedMutex lock(mutex_);
  return add_tables_locked(binding, tables_for(true));
}

void IntelMemI915AddressSpace::mark_active(I915Binding& binding, const SharedPointer<IntelMemDmaFence>& fence) {
  kernel::ScopedMutex lock(mutex_);
  binding.active = fence;
  binding.used = ++clock_;
}

void IntelMemI915AddressSpace::unpin(I915Binding& binding, bool fenced) {
  kernel::ScopedMutex lock(mutex_);
  if (fenced && binding.fence_pins != 0) {
    --binding.fence_pins;
    registry_.backend().unpin_fence(binding.object_id);
  }
  if (binding.pins != 0) --binding.pins;
}

uint32_t IntelMemI915AddressSpace::evict_idle(const IntelMemI915Object* only) {
  uint32_t evicted = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (only != nullptr) {
      I915Binding** found = by_object_.find(only->id);
      if (found != nullptr && idle(**found)) {
        remove_locked(**found, true);
        ++evicted;
      }
    } else {
      for (uint64_t i = order_.count(); i-- > 0;) {
        if (!idle(*order_[i])) continue;
        remove_locked(*order_[i], true);
        ++evicted;
      }
    }
  }
  unpin_deferred();
  return evicted;
}

bool IntelMemI915AddressSpace::lookup(const IntelMemI915Object& object, I915Binding* out) {
  kernel::ScopedMutex lock(mutex_);
  I915Binding** found = by_object_.find(object.id);
  if (found == nullptr) return false;
  *out = **found;
  return true;
}

uint64_t IntelMemI915AddressSpace::binding_count() {
  kernel::ScopedMutex lock(mutex_);
  return order_.count();
}

bool IntelMemI915AddressSpace::consistent() {
  kernel::ScopedMutex lock(mutex_);
  if (order_.count() != bindings_.count() || order_.count() != by_object_.count()) return false;
  uint64_t previous_end = config_.start;
  for (const I915Binding* b : order_) {
    if (b->start < previous_end || b->node_bytes == 0 || b->start + b->node_bytes > config_.end) return false;
    previous_end = occupied_end(*b);
  }
  return true;
}

// ---------------------------------------------------------------- registry

IntelMemI915Bindings::IntelMemI915Bindings(IntelMemI915Gem& gem, IIntelMemI915BindBackend& backend, IIntelMemFenceWaiter& waiter,
                                           allocators::IAllocator& allocator)
    : gem_(gem), backend_(backend), waiter_(waiter), allocator_(allocator), spaces_(allocator) {}

IntelMemI915Bindings::~IntelMemI915Bindings() { ggtt_.reset(); }

bool IntelMemI915Bindings::attach(IntelMemI915AddressSpace* space) {
  kernel::ScopedMutex lock(mutex_);
  return spaces_.push_back(space);
}

void IntelMemI915Bindings::detach(IntelMemI915AddressSpace* space) {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < spaces_.count(); ++i) {
    if (spaces_[i] != space) continue;
    spaces_[i] = spaces_[spaces_.count() - 1];
    (void)spaces_.remove_at(spaces_.count() - 1);
    return;
  }
}

int32_t IntelMemI915Bindings::set_ggtt(const I915SpaceConfig& config) {
  if (ggtt_) [[unlikely]] return -err::kInval;
  if (config.end <= config.start || ((config.start | config.end | config.mappable_end) & (kPage - 1u)) != 0) [[unlikely]] {
    return -err::kInval;
  }
  I915SpaceConfig c = config;
  c.ggtt = true;
  UniquePointer<IntelMemI915AddressSpace> space = UniquePointer<IntelMemI915AddressSpace>::make(allocator_, *this, c);
  if (!space) [[unlikely]] return -err::kNoMem;
  if (!attach(space.get())) [[unlikely]] return -err::kNoMem;
  ggtt_ = static_cast<UniquePointer<IntelMemI915AddressSpace>&&>(space);
  return 0;
}

int32_t IntelMemI915Bindings::space_for(IntelMemI915Vm& vm, IntelMemI915AddressSpace** out) {
  *out = nullptr;
  {
    kernel::ScopedMutex lock(mutex_);
    if (vm.attachment) {
      // Only this class sets the attachment, always to an IntelMemI915AddressSpace.
      *out = static_cast<IntelMemI915AddressSpace*>(vm.attachment.get());
      return 0;
    }
    if (!spaces_.reserve(spaces_.count() + 1)) [[unlikely]] return -err::kNoMem;
    I915SpaceConfig c;
    c.token = vm.token();
    c.start = 0;
    c.end = vm.total() & ~(kPage - 1u);
    UniquePointer<IntelMemI915AddressSpace> space = UniquePointer<IntelMemI915AddressSpace>::make(allocator_, *this, c);
    if (!space) [[unlikely]] return -err::kNoMem;
    (void)spaces_.push_back(space.get());   // reserved above
    *out = space.get();
    vm.attachment = static_cast<UniquePointer<IntelMemI915AddressSpace>&&>(space);
  }
  return 0;
}

int32_t IntelMemI915Bindings::space_for_context(const IntelMemI915Context& context, IntelMemI915AddressSpace** out) {
  if (context.vm) return space_for(*context.vm, out);
  *out = ggtt_.get();
  return *out != nullptr ? 0 : -err::kNoDev;
}

void IntelMemI915Bindings::object_released(IntelMemI915Object& object) {
  kernel::ScopedMutex lock(mutex_);
  for (IntelMemI915AddressSpace* space : spaces_) {
    kernel::ScopedMutex space_lock(space->mutex_);
    I915Binding** found = space->by_object_.find(object.id);
    if (found == nullptr) continue;
    // No call holds it (a call holds a reference to the object) and no request still runs (requests hold references until they
    // retire), so the binding can go now. Its page pin is moot: the object's pages are put next, whatever their pins.
    space->remove_locked(**found, false);
  }
}

uint32_t IntelMemI915Bindings::release_idle_bindings(IntelMemI915Object& object) {
  uint32_t released = 0;
  kernel::ScopedMutex lock(mutex_);
  for (IntelMemI915AddressSpace* space : spaces_) {
    kernel::ScopedMutex space_lock(space->mutex_);
    I915Binding** found = space->by_object_.find(object.id);
    if (found == nullptr || !space->idle(**found)) continue;
    space->remove_locked(**found, false);   // its page pin is returned to the caller, which holds the GEM device's mutex
    ++released;
  }
  return released;
}

uint32_t IntelMemI915Bindings::space_count() {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(spaces_.count());
}

}  // namespace hardware::intel_mem

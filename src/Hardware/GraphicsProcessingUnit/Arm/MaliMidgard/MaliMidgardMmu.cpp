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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

namespace hardware::mali_midgard {

const char* map_status_name(MapStatus status) {
  switch (status) {
    case MapStatus::kOk: return "ok";
    case MapStatus::kBadArguments: return "bad arguments";
    case MapStatus::kOutsideBus: return "outside the GPU's physical address range";
    case MapStatus::kNoAddress: return "no GPU address range left";
    case MapStatus::kOutOfMemory: return "out of memory for a page table";
    case MapStatus::kAlreadyMapped: return "already mapped";
    case MapStatus::kFlushFailed: return "the MMU flush timed out";
    case MapStatus::kNotReady: return "address space not initialized";
    case MapStatus::kTooMany: return "too many growable buffers";
  }
  return "unknown";
}

// --- MaliMidgardMmuHardware

AsStatus MaliMidgardMmuHardware::wait_idle(uint32_t as) {
  if (!exists(as)) [[unlikely]] return AsStatus::kNoSuchAs;
  const uint32_t status = reg::as_base(as) + reg::kAsStatus;
  if (!registers_.poll32(status, 1u, 0, time_, kWaitLimitUs, kWaitStepUs)) [[unlikely]] return AsStatus::kTimeout;
  return AsStatus::kOk;
}

AsStatus MaliMidgardMmuHardware::command(uint32_t as, uint32_t value, uint64_t first, uint64_t last) {
  const AsStatus ready = wait_idle(as);
  if (ready != AsStatus::kOk) [[unlikely]] return ready;
  const uint32_t base = reg::as_base(as);
  if (value != reg::kAsCommandUnlock) {
    registers_.write64_split(base + reg::kAsLockaddrLo, lock_region(first, last));
    registers_.write32(base + reg::kAsCommand, reg::kAsCommandLock);
  }
  registers_.write32(base + reg::kAsCommand, value);
  const AsStatus done = wait_idle(as);
  if (done != AsStatus::kOk || !unlock_after_flush_ || (value != reg::kAsCommandFlushPt && value != reg::kAsCommandFlushMem)) return done;
  // Erratum 9630: UNLOCK twice after the lock-and-flush command.
  for (uint32_t i = 0; i < 2; ++i) {
    registers_.write32(base + reg::kAsCommand, reg::kAsCommandUnlock);
    const AsStatus unlocked = wait_idle(as);
    if (unlocked != AsStatus::kOk) [[unlikely]] return unlocked;
  }
  return AsStatus::kOk;
}

AsStatus MaliMidgardMmuHardware::enable(uint32_t as, uint64_t transtab_value, uint64_t memattr) {
  const AsStatus flushed = command(as, reg::kAsCommandFlushMem, 0, ~uint64_t{0});
  if (flushed != AsStatus::kOk) [[unlikely]] return flushed;
  const uint32_t base = reg::as_base(as);
  registers_.write64_split(base + reg::kAsTranstabLo, transtab_value);
  registers_.write64_split(base + reg::kAsMemattrLo, memattr);
  // (UPDATE is written without a lock region: section 9.4's enable sequence, step 3.)
  registers_.write32(base + reg::kAsCommand, reg::kAsCommandUpdate);
  return wait_idle(as);
}

AsStatus MaliMidgardMmuHardware::disable(uint32_t as) {
  const AsStatus flushed = command(as, reg::kAsCommandFlushMem, 0, ~uint64_t{0});
  if (flushed != AsStatus::kOk) [[unlikely]] return flushed;
  const uint32_t base = reg::as_base(as);
  registers_.write64_split(base + reg::kAsTranstabLo, 0);
  registers_.write64_split(base + reg::kAsMemattrLo, 0);
  registers_.write32(base + reg::kAsCommand, reg::kAsCommandUpdate);
  return wait_idle(as);
}

AsStatus MaliMidgardMmuHardware::flush_range(uint32_t as, uint64_t va, uint64_t bytes) {
  if (bytes == 0) [[unlikely]] return AsStatus::kOk;
  const uint64_t last = bytes - 1 > ~uint64_t{0} - va ? ~uint64_t{0} : va + bytes - 1;
  return command(as, reg::kAsCommandFlushPt, va, last);
}

AsStatus MaliMidgardMmuHardware::unlock(uint32_t as) { return command(as, reg::kAsCommandUnlock, 0, 0); }

// --- MaliMidgardAddressSpace

bool MaliMidgardAddressSpace::initialize(bool coherent, uint32_t pa_bits) {
  if (builder_.ready()) return true;
  if (pa_bits == 0 || pa_bits > 64) [[unlikely]] return false;
  coherent_ = coherent;
  format_.set_coherent(coherent);
  pa_limit_ = pa_bits >= 64 ? 0 : uint64_t{1} << pa_bits;
  if (!ranges_.reset(kVaStart, kVaEnd - kVaStart)) [[unlikely]] return false;
  return builder_.initialize(MaliMidgardPageFormat::shape(), pa_bits <= 32);
}

uint64_t MaliMidgardAddressSpace::entry_flags(const MapFlags& flags) {
  uint64_t value = pte::kRead | pte::kShareOuter | (flags.cacheable ? pte::kAttrCacheable : pte::kAttrNonCacheable);
  if (flags.writable) value |= pte::kWrite;
  if (!flags.executable) value |= pte::kExecuteNever;
  return value;
}

bool MaliMidgardAddressSpace::executable_placement_ok(uint64_t va, uint64_t bytes) {
  if (bytes == 0 || bytes > ~uint64_t{0} - va) return false;
  const uint64_t end = va + bytes;
  if ((va & (kExecutableAlignment - 1)) != 0) return false;
  if ((va & (kFourGiB - 1)) == 0 || (end & (kFourGiB - 1)) == 0) return false;   // no start or end on a 4 GiB boundary
  return (va / kFourGiB) == ((end - 1) / kFourGiB);                                // no crossing
}

bool MaliMidgardAddressSpace::flush(uint64_t va, uint64_t bytes) { return !flush_ || flush_->flush(*this, va, bytes); }

MapStatus MaliMidgardAddressSpace::map(uint64_t physical, uint64_t bytes, const MapFlags& flags, uint64_t* gpu_va) {
  if (!builder_.ready()) [[unlikely]] return MapStatus::kNotReady;
  if (!gpu_va || bytes == 0 || (physical & (kPageBytes - 1)) != 0 || bytes > kVaEnd - kVaStart) [[unlikely]] return MapStatus::kBadArguments;
  if (flags.executable && flags.writable) [[unlikely]] return MapStatus::kBadArguments;   // executable buffers are GPU read-only (9.6)
  const uint64_t rounded = round_up(bytes);
  if (rounded > ~uint64_t{0} - physical || (pa_limit_ != 0 && (physical >= pa_limit_ || rounded > pa_limit_ - physical))) [[unlikely]]
    return MapStatus::kOutsideBus;
  // An executable buffer takes one page more of addresses, never mapped, so that it cannot end at 4 GiB (the end of the range); 16 MiB
  // alignment and the range keep it off every other 4 GiB boundary.
  const uint64_t reserved = flags.executable ? rounded + granule_ : rounded;
  const Optional<uint64_t> address = ranges_.allocate(reserved, flags.executable ? kExecutableAlignment : granule_);
  if (!address.has_value()) return MapStatus::kNoAddress;
  const uint64_t va = address.value();
  if (flags.executable && !executable_placement_ok(va, rounded)) [[unlikely]] {
    (void)ranges_.release(va);
    return MapStatus::kNoAddress;
  }
  const driver::PageTableBuilder::Result result = builder_.map(va, physical, rounded, entry_flags(flags));
  if (result != driver::PageTableBuilder::Result::Done) [[unlikely]] {
    (void)ranges_.release(va);
    if (result == driver::PageTableBuilder::Result::OutOfMemory) return MapStatus::kOutOfMemory;
    if (result == driver::PageTableBuilder::Result::AlreadyMapped) return MapStatus::kAlreadyMapped;
    return MapStatus::kBadArguments;
  }
  ++mappings_;
  *gpu_va = va;
  if (!flush(va, rounded)) [[unlikely]] return MapStatus::kFlushFailed;
  return MapStatus::kOk;
}

bool MaliMidgardAddressSpace::unmap(uint64_t gpu_va, uint64_t bytes) {
  if (!builder_.ready() || bytes == 0 || (gpu_va & (kPageBytes - 1)) != 0 || bytes > kVaEnd - kVaStart) [[unlikely]] return false;
  if (growable_at(gpu_va)) [[unlikely]] return false;   // growable buffers go through release_growable()
  const uint64_t rounded = round_up(bytes);
  // Check the record before changing anything: a mapping starts at `gpu_va` with this size (plus the guard page of an executable one).
  const auto record = ranges_.allocation_containing(gpu_va);
  if (!record || record->start != gpu_va || (record->bytes != rounded && record->bytes != rounded + granule_)) [[unlikely]] return false;
  if (!builder_.unmap(gpu_va, rounded)) [[unlikely]] return false;
  // (Release fails only with a full free-range table: the addresses then stay taken, which is safe; the pages are unmapped either way.)
  (void)ranges_.release(gpu_va);
  --mappings_;
  // (The pages may be freed once this returns: the flush has completed, or timed out and the GPU is being reset, 9.4.)
  (void)flush(gpu_va, rounded);
  return true;
}

MaliMidgardAddressSpace::Growable* MaliMidgardAddressSpace::growable_at(uint64_t va) {
  for (Growable& g : growable_) {
    if (g.bytes != 0 && va >= g.va && va - g.va < g.bytes) return &g;
  }
  return nullptr;
}

MapStatus MaliMidgardAddressSpace::reserve_growable(uint64_t bytes, uint64_t* gpu_va) {
  if (!builder_.ready()) [[unlikely]] return MapStatus::kNotReady;
  if (!gpu_va || bytes == 0 || bytes > uint64_t{kMaxHeapChunks} * kHeapChunkBytes) [[unlikely]] return MapStatus::kBadArguments;
  Growable* slot = nullptr;
  for (Growable& g : growable_) {
    if (g.bytes == 0) {
      slot = &g;
      break;
    }
  }
  if (!slot) [[unlikely]] return MapStatus::kTooMany;
  const uint64_t rounded = (bytes + kHeapChunkBytes - 1) & ~(kHeapChunkBytes - 1);
  const Optional<uint64_t> address = ranges_.allocate(rounded, kHeapChunkBytes);
  if (!address.has_value()) return MapStatus::kNoAddress;
  slot->va = address.value();
  slot->bytes = rounded;
  slot->backed = 0;
  *gpu_va = slot->va;
  return MapStatus::kOk;
}

MaliMidgardAddressSpace::GrowStatus MaliMidgardAddressSpace::grow(uint64_t fault_va) {
  Growable* g = growable_at(fault_va);
  if (!g) return GrowStatus::kNotGrowable;
  const uint64_t chunk_va = fault_va & ~(kHeapChunkBytes - 1);
  const uint64_t index = (chunk_va - g->va) / kHeapChunkBytes;
  if (index >= kMaxHeapChunks) [[unlikely]] return GrowStatus::kNotGrowable;
  driver::DmaBuffer& chunk = g->chunks[index];
  if (chunk.size() != 0) return GrowStatus::kAlreadyBacked;   // a repeat fault: the walk had not seen the new entries yet (9.5 step 2)
  const driver::DmaZone zone = (pa_limit_ != 0 && pa_limit_ <= kFourGiB) ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  if (!chunk.allocate(allocator_, kHeapChunkBytes, kPageBytes, zone)) [[unlikely]] return GrowStatus::kOutOfMemory;
  const uint64_t physical = chunk.bus();
  if (pa_limit_ != 0 && (physical >= pa_limit_ || kHeapChunkBytes > pa_limit_ - physical)) [[unlikely]] {
    chunk.release();
    return GrowStatus::kOutOfMemory;
  }
  chunk.clean();   // (zeroed by the allocation: make that visible before the GPU reads the chunk)
  MapFlags flags;  // read/write, no execute, AttrIndx 1
  const driver::PageTableBuilder::Result result = builder_.map(chunk_va, physical, kHeapChunkBytes, entry_flags(flags));
  if (result != driver::PageTableBuilder::Result::Done) [[unlikely]] {
    chunk.release();
    return GrowStatus::kOutOfMemory;
  }
  ++g->backed;
  if (!flush(chunk_va, kHeapChunkBytes)) [[unlikely]] return GrowStatus::kFlushFailed;
  return GrowStatus::kGrown;
}

bool MaliMidgardAddressSpace::release_growable(uint64_t gpu_va) {
  Growable* g = growable_at(gpu_va);
  if (!g || g->va != gpu_va) [[unlikely]] return false;
  for (uint32_t i = 0; i < kMaxHeapChunks; ++i) {
    if (g->chunks[i].size() == 0) continue;
    const uint64_t chunk_va = g->va + uint64_t{i} * kHeapChunkBytes;
    // (A chunk mapped with 4 KiB pages never cuts a block: unmap cannot fail here.)
    (void)builder_.unmap(chunk_va, kHeapChunkBytes);
    // The entries must be gone from the GPU before the pages are freed (9.4): flush, then release (a timed-out flush means a reset is due,
    // which stops the GPU from using the address space).
    (void)flush(chunk_va, kHeapChunkBytes);
    g->chunks[i].release();
  }
  (void)ranges_.release(g->va);
  g->va = g->bytes = 0;
  g->backed = 0;
  return true;
}

uint32_t MaliMidgardAddressSpace::backed_chunks(uint64_t gpu_va) const {
  for (const Growable& g : growable_) {
    if (g.bytes != 0 && g.va == gpu_va) return g.backed;
  }
  return 0;
}

}  // namespace hardware::mali_midgard

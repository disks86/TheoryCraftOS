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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFaultPath.hpp"

namespace hardware::amd_core {

using namespace fault_err;

// --- the soft IH ring -------------------------------------------------------------------------------------------------------------------

bool AmdCoreSoftIhRing::push(const IvEntry& iv) {
  const uint32_t tail = __atomic_load_n(&tail_, __ATOMIC_RELAXED);
  const uint32_t head = __atomic_load_n(&head_, __ATOMIC_ACQUIRE);
  if (tail - head >= kEntries) return false;
  entries_[tail % kEntries] = iv;
  __atomic_store_n(&tail_, tail + 1, __ATOMIC_RELEASE);
  return true;
}

Optional<IvEntry> AmdCoreSoftIhRing::pop() {
  const uint32_t head = __atomic_load_n(&head_, __ATOMIC_RELAXED);
  const uint32_t tail = __atomic_load_n(&tail_, __ATOMIC_ACQUIRE);
  if (head == tail) return {};
  const IvEntry iv = entries_[head % kEntries];
  __atomic_store_n(&head_, head + 1, __ATOMIC_RELEASE);
  return iv;
}

uint32_t AmdCoreSoftIhRing::size() const { return __atomic_load_n(&tail_, __ATOMIC_ACQUIRE) - __atomic_load_n(&head_, __ATOMIC_ACQUIRE); }

// --- the filter -------------------------------------------------------------------------------------------------------------------------

uint32_t AmdCoreRetryFaultFilter::bucket(uint64_t key) { return static_cast<uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 56); }

bool AmdCoreRetryFaultFilter::filter(uint64_t address, uint16_t pasid, uint64_t timestamp, uint64_t ring_processed) {
  if (!initialized_) {
    for (uint16_t& head : heads_) head = kNone;
    initialized_ = true;
  }
  // Older than what the ring already processed: stale.
  if (ring_processed != 0 && iv_timestamp_before(timestamp, ring_processed)) return true;
  // The window start, in the 48-bit timestamp space (it wraps).
  const uint64_t stamp = (timestamp - kDelayTicks) & ((1ull << 48) - 1);
  const auto recent = [stamp](uint64_t t) { return !iv_timestamp_before(t, stamp); };
  // The entry about to be overwritten is itself recent: the ring is full.
  const uint32_t next = (last_ + 1) % kRingEntries;
  if (ring_[next].used && recent(ring_[next].timestamp)) return true;
  const uint64_t k = key(address, pasid);
  const uint32_t b = bucket(k);
  uint16_t at = heads_[b];
  for (uint32_t steps = 0; at != kNone && steps < kRingEntries; ++steps) {   // (a reused slot can join chains: the walk is bounded)
    const Entry& e = ring_[at];
    if (!e.used || !recent(e.timestamp)) break;   // the rest of the chain is older still
    if (e.key == k) {
      if (e.expiry != 0 && iv_timestamp_before(e.expiry, timestamp)) break;   // expired: handle it again
      return true;
    }
    at = e.next;
  }
  // Record it in the oldest slot. A bucket whose newest entry was that slot holds nothing recent any more.
  Entry& slot = ring_[next];
  if (slot.used) {
    const uint32_t old = bucket(slot.key);
    if (heads_[old] == next) heads_[old] = kNone;
  }
  slot.key = k;
  slot.timestamp = timestamp;
  slot.expiry = 0;
  slot.next = heads_[b];
  slot.used = true;
  heads_[b] = static_cast<uint16_t>(next);
  last_ = next;
  return false;
}

bool AmdCoreRetryFaultFilter::expire(uint64_t address, uint16_t pasid, uint64_t ring_last_written) {
  if (!initialized_) return false;
  const uint64_t k = key(address, pasid);
  uint16_t at = heads_[bucket(k)];
  for (uint32_t steps = 0; at != kNone && steps < kRingEntries; ++steps) {
    Entry& e = ring_[at];
    if (!e.used) break;
    if (e.key == k) {
      e.expiry = ring_last_written != 0 ? ring_last_written : 1;
      return true;
    }
    at = e.next;
  }
  return false;
}

// --- steps 1 to 5 -----------------------------------------------------------------------------------------------------------------------

FaultHub fault_hub(const IvEntry& iv, IhClients clients, bool gc12_1) {
  FaultHub hub;
  const bool soc15 = clients == IhClients::kSoc15;
  const uint8_t vmc = soc15 ? reg::client_soc15::kVmc : reg::client_soc21::kVmc;
  if (iv.client == vmc || (soc15 && iv.client == reg::client_soc15::kVmc1)) {
    hub.mmhub = true;
    hub.instance = gc12_1 ? static_cast<uint8_t>(iv.node / 8) : static_cast<uint8_t>(iv.client == vmc ? 0 : 1);
    return hub;
  }
  hub.instance = iv.node;   // UTCL2: the GFXHUB of the XCC
  return hub;
}

KfdMemoryException fault_exception(const IvEntry& iv, uint32_t gpu_id) {
  KfdMemoryException e;
  const uint64_t page = uint64_t{iv.data[0]} | uint64_t{iv.data[1] & 0xF} << 32;
  e.va = page << 12;
  e.not_present = (iv.ring_id & 0x08) != 0 ? 1 : 0;
  e.read_only = (iv.ring_id & 0x20) != 0 ? 1 : 0;
  e.no_execute = 0;
  e.gpu_id = gpu_id;
  return e;
}

FaultPathConfig fault_path_config(IpVersion gc, IhClients clients, bool retry_cam, bool no_queue_eviction) {
  FaultPathConfig c;
  c.clients = clients;
  c.retry_cam = retry_cam;
  c.no_queue_eviction = no_queue_eviction;
  c.gc12_1 = gc.major == 12 && gc.minor == 1;
  c.fast_path = gc.major == 9 || c.gc12_1;
  const uint32_t v = gc.base();
  const auto is = [v](uint8_t major, uint8_t minor, uint8_t revision) { return v == (IpVersion{major, minor, revision, 0, 0}.base()); };
  c.gpr_cleaner = is(9, 4, 2) || is(9, 4, 3) || is(9, 4, 4) || is(9, 5, 0);
  return c;
}

FaultOutcome AmdCoreFaultPath::handle(const IvEntry& iv, FaultSource source, uint64_t ring_processed) {
  if (classify_iv(iv, config_.clients).kind != IrqKind::kVmFault) return FaultOutcome::kNotAFault;
  const VmFault fault = decode_vm_fault(iv, config_.gc12_1, config_.retry_cam);
  if (fault.retry) {
    if (config_.retry_cam) {
      // Step 2: ring 0 must not wait; elsewhere resolve, then let the hardware raise the next fault for the address.
      if (source == FaultSource::kRing0) return delegate(iv, fault);
      const bool consumed = resolve(fault, iv, source);
      platform_.write_retry_cam(fault.cam_index);
      if (consumed) return FaultOutcome::kResolved;
      return report(fault, iv, source);
    }
    // Step 3.
    if (source != FaultSource::kSoftRing && filter_.filter(fault.address, fault.pasid, iv.timestamp, ring_processed)) {
      return FaultOutcome::kFiltered;
    }
    if (source == FaultSource::kRing0) return delegate(iv, fault);
    if (resolve(fault, iv, source)) return FaultOutcome::kResolved;
  }
  return report(fault, iv, source);
}

FaultOutcome AmdCoreFaultPath::delegate(const IvEntry& iv, const VmFault& fault) {
  if (!soft_.push(iv)) [[unlikely]] {
    // The worker is behind. The access keeps replaying; with a CAM the hardware raises it again once the index is written.
    __atomic_fetch_add(&overflows_, 1u, __ATOMIC_RELAXED);
    if (config_.retry_cam) platform_.write_retry_cam(fault.cam_index);
    return FaultOutcome::kFiltered;
  }
  platform_.wake_fault_worker();
  return FaultOutcome::kDelegated;
}

bool AmdCoreFaultPath::resolve(const VmFault& fault, const IvEntry& iv, FaultSource source) {
  const VmKind kind = platform_.vm_kind(fault.pasid);
  if (kind == VmKind::kNone) return false;
  if (kind == VmKind::kCompute && platform_.svm_restore(fault, iv, source) == 0) return true;
  // The no-retry entry (compute) or the dummy page / silent retry (graphics): the replay completes or fails as a non-retry fault.
  return platform_.write_resolution_pte(fault.pasid, fault.address, kind);
}

FaultOutcome AmdCoreFaultPath::report(const VmFault& fault, const IvEntry& iv, FaultSource source) {
  const bool kfd = platform_.kfd_process(fault.pasid);
  // Step 5's fast path (GC 9 and GC 12.1, entries from the soft ring or ring 1): only a process's first fault goes on. (With a CAM the
  // index was written by step 2 already.)
  if (config_.fast_path && (source == FaultSource::kSoftRing || source == FaultSource::kRing1) && kfd) {
    if (platform_.test_and_set_faulted(fault.pasid) && !platform_.debugger_traps(fault.pasid)) return FaultOutcome::kDropped;
  }
  platform_.read_and_clear_fault_status(fault_hub(iv, config_.clients, config_.gc12_1));
  if (config_.no_queue_eviction || !kfd) return FaultOutcome::kReported;
  if (config_.gpr_cleaner) platform_.clean_queues(fault.pasid);
  platform_.report_compute(fault.pasid, fault_exception(iv, platform_.gpu_id()));
  return FaultOutcome::kReported;
}

uint32_t AmdCoreFaultPath::drain() {
  uint32_t n = 0;
  for (Optional<IvEntry> iv = soft_.pop(); iv; iv = soft_.pop()) {
    (void)handle(*iv, FaultSource::kSoftRing, 0);
    ++n;
  }
  return n;
}

// --- the SVM restore --------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> svm_best_location(const SvmRangeInfo& range, uint32_t gpu, bool apu_prefers_gtt, ISvmPlatform& platform) {
  if (apu_prefers_gtt) return kSvmLocationSystem;
  const uint32_t preferred = range.preferred;
  if (preferred == gpu || preferred == kSvmLocationSystem) return preferred;
  if (preferred != kSvmLocationUndefined && platform.same_hive(preferred, gpu)) return preferred;
  if (range.access) return gpu;
  if (range.access_in_place) {
    const uint32_t actual = range.actual;
    if (actual == kSvmLocationSystem || (actual != gpu && !platform.same_hive(actual, gpu))) return kSvmLocationSystem;
    return actual;
  }
  return {};
}

void svm_fault_block(const SvmRangeInfo& range, uint64_t page, uint64_t* first, uint64_t* last) {
  const uint32_t granularity = range.granularity < 63 ? range.granularity : 63;
  const uint64_t size = 1ull << granularity;
  const uint64_t start = page & ~(size - 1);
  const uint64_t end = start + (size - 1);
  *first = start > range.first_page ? start : range.first_page;
  *last = end < range.last_page ? end : range.last_page;
}

int AmdCoreSvmRestore::restore(uint16_t pasid, uint64_t address, uint64_t timestamp, bool write) {
  // Step 1.
  if (!platform_.process_exists(pasid) || platform_.draining(pasid)) return 0;
  const uint64_t checkpoint = platform_.checkpoint_timestamp(pasid);
  if (checkpoint != 0 && !iv_timestamp_before(checkpoint, timestamp)) return 0;   // not after the last unmap: stale
  // Step 2.
  const uint64_t page = address >> 12;
  SvmRangeInfo range;
  if (!platform_.find_range(pasid, page, &range)) {
    const int created = platform_.create_unregistered_range(pasid, page, &range);
    if (created != 0) [[unlikely]] return created;
  }
  const int r = restore_range(pasid, address, write, range);
  if (r == kEagain) platform_.expire_fault(address, pasid);
  return r;
}

int AmdCoreSvmRestore::restore_range(uint16_t pasid, uint64_t address, bool write, SvmRangeInfo& range) {
  // Step 3.
  if (range.skip_recovery) {
    platform_.expire_fault(address, pasid);
    return 0;
  }
  const uint64_t now = platform_.now_us();
  if (range.validated_us != 0 && now - range.validated_us < kSvmDuplicateUs) return 0;
  // Step 4.
  SvmCpuMapping mapping;
  if (!platform_.cpu_mapping(pasid, address, &mapping)) return 0;   // the CPU mapping is gone: a stale fault
  if (!mapping.readable || (write && !mapping.writable)) [[unlikely]] return kEperm;
  // Step 5.
  const uint32_t gpu = platform_.gpu_id();
  const Optional<uint32_t> best = svm_best_location(range, gpu, platform_.apu_prefers_gtt(), platform_);
  if (!best) [[unlikely]] return kEacces;
  uint32_t location = *best;
  // Steps 6 and 7.
  uint64_t first = 0, last = 0;
  svm_fault_block(range, address >> 12, &first, &last);
  platform_.smi(SmiEvent::kPageFaultStart, pasid, address, range.actual, location, write);
  int r = 0;
  if (location != kSvmLocationSystem && range.actual != location) {
    platform_.smi(SmiEvent::kMigrateStart, pasid, address, range.actual, location, write);
    r = platform_.migrate_to_vram(range.id, first, last, location);
    platform_.smi(SmiEvent::kMigrateEnd, pasid, address, range.actual, location, write);
    if (r != 0 && r != kEagain) location = kSvmLocationSystem;   // VRAM failed: the pages go to (or stay in) system memory
  }
  if (r != kEagain && location == kSvmLocationSystem && range.actual != kSvmLocationSystem) {
    platform_.smi(SmiEvent::kMigrateStart, pasid, address, range.actual, kSvmLocationSystem, write);
    r = platform_.migrate_to_system(range.id, first, last);
    platform_.smi(SmiEvent::kMigrateEnd, pasid, address, range.actual, kSvmLocationSystem, write);
  } else if (r != kEagain) {
    r = 0;
  }
  if (r == 0) r = platform_.validate_and_map(range.id, first, last, location);
  platform_.smi(SmiEvent::kPageFaultEnd, pasid, address, range.actual, location, write);
  return r;
}

}  // namespace hardware::amd_core

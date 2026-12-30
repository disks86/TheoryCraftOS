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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Faults.hpp"

namespace hardware::amd_gfx9 {

namespace core = amd_core;

AmdGfx9Faults::AmdGfx9Faults(Chip chip, AmdGfx9Gmc& gmc, driver::IRegisterSpace* doorbells, const FaultsConfig& config,
                             IAmdGfx9VmOwner* owner)
    : chip_(chip),
      gmc_(gmc),
      doorbells_(doorbells),
      config_(config),
      owner_(owner),
      retry_cam_(ih_has_retry_cam(chip)),
      config_path_(core::fault_path_config(core::IpVersion::decode(chip_info(chip).ip.gc), core::IhClients::kSoc15, retry_cam_,
                                           config.no_queue_eviction)),
      path_(*this, config_path_) {}

void AmdGfx9Faults::attach_ih(AmdGfx9Ih* ih) {
  if (ih_ != nullptr && ih_ != ih) ih_->set_fault_sink(nullptr);
  ih_ = ih;
  if (ih != nullptr) ih->set_fault_sink(this);
}

void AmdGfx9Faults::count(core::FaultOutcome outcome) {
  uint64_t* counter = nullptr;
  switch (outcome) {
    case core::FaultOutcome::kDelegated: counter = &delegated_; break;
    case core::FaultOutcome::kFiltered: counter = &filtered_; break;
    case core::FaultOutcome::kResolved: counter = &resolved_; break;
    case core::FaultOutcome::kDropped: counter = &dropped_; break;
    case core::FaultOutcome::kReported: counter = &reported_; break;
    case core::FaultOutcome::kNotAFault: return;
  }
  __atomic_fetch_add(counter, 1u, __ATOMIC_RELAXED);
}

bool AmdGfx9Faults::fault_entry(const core::IvEntry& iv, uint32_t ring, uint64_t ring_processed) {
  apply_expiries();
  // Rings 1 and 2 (ring 2 takes ring 1's overflow) are not ring 0: their entries are resolved where they are read.
  const core::FaultSource source = ring == 0 ? core::FaultSource::kRing0 : core::FaultSource::kRing1;
  const core::FaultOutcome outcome = path_.handle(iv, source, ring_processed);
  if (outcome == core::FaultOutcome::kNotAFault) return false;
  count(outcome);
  return true;
}

uint32_t AmdGfx9Faults::drain() {
  uint32_t n = 0;
  for (Optional<core::IvEntry> iv = path_.soft_ring().pop(); iv; iv = path_.soft_ring().pop()) {
    count(path_.handle(iv.value(), core::FaultSource::kSoftRing, 0));
    ++n;
  }
  return n;
}

void AmdGfx9Faults::expire(uint64_t address, uint16_t pasid) {
  if (retry_cam_ || ih_ == nullptr) return;
  uint64_t timestamp = 0;
  const uint32_t ring = ih_ring_present(chip_, 1) ? 1 : 0;
  if (!ih_->last_written_timestamp(ring, &timestamp)) [[unlikely]] return;
  kernel::ScopedMutex guard(expiry_mutex_);
  if (expiries_.count == kExpiryQueue) [[unlikely]] {
    __atomic_fetch_add(&expiries_lost_, 1u, __ATOMIC_RELAXED);
    return;
  }
  expiries_.entries[expiries_.count++] = Expiry{address, pasid, timestamp};
}

void AmdGfx9Faults::apply_expiries() {
  ExpiryQueue pending;
  {
    kernel::ScopedMutex guard(expiry_mutex_);
    if (expiries_.count == 0) return;
    pending = expiries_;
    expiries_.count = 0;
  }
  for (uint32_t i = 0; i < pending.count; ++i) {
    const Expiry& e = pending.entries[i];
    (void)path_.filter().expire(e.address, e.pasid, e.timestamp);
  }
}

LastFault AmdGfx9Faults::last_fault() {
  kernel::ScopedMutex guard(last_mutex_);
  return last_;
}

FaultCounts AmdGfx9Faults::counts() const {
  FaultCounts c;
  c.delegated = __atomic_load_n(&delegated_, __ATOMIC_RELAXED);
  c.filtered = __atomic_load_n(&filtered_, __ATOMIC_RELAXED);
  c.resolved = __atomic_load_n(&resolved_, __ATOMIC_RELAXED);
  c.dropped = __atomic_load_n(&dropped_, __ATOMIC_RELAXED);
  c.reported = __atomic_load_n(&reported_, __ATOMIC_RELAXED);
  c.cam_writes = __atomic_load_n(&cam_writes_, __ATOMIC_RELAXED);
  c.status_errors = __atomic_load_n(&status_errors_, __ATOMIC_RELAXED);
  c.expiries_lost = __atomic_load_n(&expiries_lost_, __ATOMIC_RELAXED);
  return c;
}

void AmdGfx9Faults::wake_fault_worker() {
  driver::DeferredWork* work = __atomic_load_n(&work_, __ATOMIC_ACQUIRE);
  if (work != nullptr) work->signal();
}

void AmdGfx9Faults::write_retry_cam(uint16_t cam_index) {
  // 14.1: the retry-CAM doorbell, dword (ih + 3) << 1, takes the CAM index (9.7: src_data[2] & 0x3FF).
  if (!retry_cam_ || doorbells_ == nullptr) [[unlikely]] return;
  const uint64_t at = 4ull * ih_retry_cam_doorbell_dword(config_.ih_doorbell_index);
  if (at + 4 > doorbells_->length()) [[unlikely]] return;
  doorbells_->write32(at, cam_index & 0x3FFu);
  __atomic_fetch_add(&cam_writes_, 1u, __ATOMIC_RELAXED);
}

core::VmKind AmdGfx9Faults::vm_kind(uint16_t pasid) { return owner_ != nullptr ? owner_->vm_kind(pasid) : core::VmKind::kNone; }

int AmdGfx9Faults::svm_restore(const core::VmFault& fault, const core::IvEntry& iv, core::FaultSource source) {
  return owner_ != nullptr ? owner_->svm_restore(fault, iv, source) : core::fault_err::kEfault;
}

bool AmdGfx9Faults::write_resolution_pte(uint16_t pasid, uint64_t address, core::VmKind kind) {
  return owner_ != nullptr && owner_->write_resolution_pte(pasid, address, kind);
}

bool AmdGfx9Faults::kfd_process(uint16_t pasid) { return owner_ != nullptr && owner_->kfd_process(pasid); }

bool AmdGfx9Faults::test_and_set_faulted(uint16_t pasid) { return owner_ != nullptr && owner_->test_and_set_faulted(pasid); }

bool AmdGfx9Faults::debugger_traps(uint16_t pasid) { return owner_ != nullptr && owner_->debugger_traps(pasid); }

void AmdGfx9Faults::read_and_clear_fault_status(const core::FaultHub& hub) {
  // 9.7: UTCL2 faults are the GFXHUB's (GC 9.0-9.4.2 have one), VMC MMHUB0's and VMC1 (Arcturus) MMHUB1's.
  const HubId id = !hub.mmhub ? HubId::kGfx : (hub.instance == 0 ? HubId::kMm0 : HubId::kMm1);
  if (static_cast<uint32_t>(id) >= gmc_.hub_count()) [[unlikely]] {
    __atomic_fetch_add(&status_errors_, 1u, __ATOMIC_RELAXED);
    return;
  }
  HubFault status;
  if (gmc_.hub(id).read_and_clear_fault(&status) != HubStatus::kOk) [[unlikely]] {
    __atomic_fetch_add(&status_errors_, 1u, __ATOMIC_RELAXED);
    return;
  }
  kernel::ScopedMutex guard(last_mutex_);
  last_.valid = true;
  last_.hub = id;
  last_.status = status;
}

void AmdGfx9Faults::clean_queues(uint16_t pasid) {
  if (owner_ != nullptr) owner_->clean_queues(pasid);
}

void AmdGfx9Faults::report_compute(uint16_t pasid, const core::KfdMemoryException& exception) {
  if (owner_ != nullptr) owner_->report_compute(pasid, exception);
}

}  // namespace hardware::amd_gfx9

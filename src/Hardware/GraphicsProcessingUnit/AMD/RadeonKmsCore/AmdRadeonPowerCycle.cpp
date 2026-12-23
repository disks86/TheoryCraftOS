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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPowerCycle.hpp"

namespace hardware::amd_radeon {

namespace {
uint32_t ring_bit(RingIndex index) { return 1u << static_cast<uint32_t>(index); }
}  // namespace

const char* power_status_name(PowerStatus status) {
  switch (status) {
    case PowerStatus::Ok: return "ok";
    case PowerStatus::VideoBusy: return "VCE sessions open";
    case PowerStatus::EvictFailed: return "eviction failed";
    case PowerStatus::SuspendFailed: return "family suspend failed";
    case PowerStatus::ResumeFailed: return "family resume failed";
    case PowerStatus::ResetFailed: return "family reset failed";
    case PowerStatus::IbTestFailed: return "IB tests failed";
    case PowerStatus::AgpFailed: return "AGP resume failed";
    case PowerStatus::CursorFailed: return "cursor pin failed";
    case PowerStatus::NotSuspended: return "not suspended";
  }
  return "?";
}

bool pci_config_reset(const AmdRadeonChip& chip, IAmdRadeonPciConfig& config) {
  if (chip.before(Family::Tahiti)) [[unlikely]] return false;
  return config.config_write32(power_cycle::kPciResetOffset, power_cycle::kPciResetValue);
}

uint32_t ring_backup(const AmdRadeonRing& ring, uint32_t rptr, ArrayView<uint32_t> out) {
  if (!ring.ready()) [[unlikely]] return 0;
  const uint32_t start = rptr & ring.mask();
  const uint32_t count = (ring.wptr() + ring.size_words() - start) & ring.mask();
  if (count > out.size()) [[unlikely]] return 0;
  for (uint32_t i = 0; i < count; ++i) out[i] = ring.word_at(start + i);
  return count;
}

bool ring_replay(AmdRadeonRing& ring, ArrayView<const uint32_t> words) {
  if (words.empty()) return true;
  if (words.size() > ring.size_words()) [[unlikely]] return false;
  if (ring.try_allocate(static_cast<uint32_t>(words.size())) != RingStatus::Ok) [[unlikely]] return false;
  for (const uint32_t word : words) ring.write(word);
  ring.commit(false);
  return true;
}

bool AmdRadeonPowerCycle::suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }

void AmdRadeonPowerCycle::drain(PowerReport* report) {
  for (const PowerRing& r : config_.rings) {
    if (r.fences == nullptr) continue;
    const uint64_t last = r.fences->last_emitted();
    if (last == 0 || r.fences->last_complete() >= last) continue;
    if (r.fences->wait(last, power_cycle::kDrainTimeoutUs) != FenceWait::Done) [[unlikely]] {
      r.fences->force_complete_failed();
      report->forced_rings |= ring_bit(r.index);
    }
  }
}

void AmdRadeonPowerCycle::force_all(PowerReport* report) {
  for (const PowerRing& r : config_.rings) {
    if (r.fences == nullptr) continue;
    r.fences->force_complete_failed();
    r.fences->clear_reset();
    report->forced_rings |= ring_bit(r.index);
  }
}

PowerStatus AmdRadeonPowerCycle::suspend(SuspendKind kind, PowerReport* report) {
  kernel::ScopedMutex guard(lock_);
  IAmdRadeonPowerHooks& h = *config_.hooks;
  *report = PowerReport{};
  // VCE keeps nothing across a suspend, so open encode sessions refuse it before anything is touched.
  if (config_.vce_sessions != nullptr && config_.vce_sessions->count() != 0) [[unlikely]] return PowerStatus::VideoBusy;
  // Step 1.
  h.displays_off();
  h.unpin_scanout();
  if (!h.evict_vram()) [[unlikely]] return PowerStatus::EvictFailed;
  report->uvd_close_failed = !h.close_uvd_sessions();
  // Step 2.
  drain(report);
  // Step 3.
  AmdRadeonBios::save_scratch(*config_.access, scratch_);
  h.pm_suspend();
  if (!h.family_suspend()) [[unlikely]] return PowerStatus::SuspendFailed;
  h.hpd_disable();
  h.agp_suspend();
  if (!h.evict_pinned()) [[unlikely]] return PowerStatus::EvictFailed;
  // Step 4.
  h.pci_save_state();
  const AmdRadeonChip& chip = config_.access->chip();
  const bool freeze_reset = kind == SuspendKind::Freeze && !chip.igp() && chip.at_least(Family::Cedar);
  if (freeze_reset) {
    if (!h.family_reset()) [[unlikely]] return PowerStatus::ResetFailed;
    report->asic_reset_freeze = true;
  } else {
    h.pci_d3hot();
  }
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
  return PowerStatus::Ok;
}

PowerStatus AmdRadeonPowerCycle::resume(PowerReport* report) {
  kernel::ScopedMutex guard(lock_);
  IAmdRadeonPowerHooks& h = *config_.hooks;
  *report = PowerReport{};
  if (!suspended()) [[unlikely]] return PowerStatus::NotSuspended;
  h.pci_d0();
  h.pci_restore_state();
  if (!h.agp_resume()) [[unlikely]] return PowerStatus::AgpFailed;
  if (!h.family_resume()) [[unlikely]] {
    force_all(report);
    return PowerStatus::ResumeFailed;
  }
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  report->ib_tests_failed = !h.ib_tests();
  h.pm_resume();
  AmdRadeonBios::restore_scratch(*config_.access, scratch_);
  const AmdRadeonChip& chip = config_.access->chip();
  const bool cursors = h.pin_cursors(chip.legacy_display() ? power_cycle::kLegacyCursorLimit : 0);
  if (config_.atom_bios) {
    h.encoder_init();
    if (chip.dce4()) h.display_pll_init();
    h.backlight_restore();
  }
  h.hpd_enable();
  h.restore_modes();
  if (!cursors) [[unlikely]] return PowerStatus::CursorFailed;
  return report->ib_tests_failed ? PowerStatus::IbTestFailed : PowerStatus::Ok;
}

PowerStatus AmdRadeonPowerCycle::reset_and_resume(bool replay, const uint32_t (&saved)[kRingCount], PowerReport* report, bool* replayed) {
  IAmdRadeonPowerHooks& h = *config_.hooks;
  *replayed = false;
  ++report->resets;
  PowerStatus status = PowerStatus::Ok;
  if (!h.family_reset()) [[unlikely]] {
    status = PowerStatus::ResetFailed;
  } else if (!h.family_resume()) [[unlikely]] {
    status = PowerStatus::ResumeFailed;
  }
  AmdRadeonBios::restore_scratch(*config_.access, scratch_);
  for (const PowerRing& r : config_.rings) {
    if (r.ring == nullptr || r.fences == nullptr) continue;
    const uint32_t count = saved[static_cast<uint32_t>(r.index)];
    bool done = false;
    if (status == PowerStatus::Ok && replay && count != 0) {
      done = ring_replay(*r.ring, ArrayView<const uint32_t>(r.backup.data(), count));
    }
    if (done) {
      report->replayed_rings |= ring_bit(r.index);
      *replayed = true;
    } else {
      r.fences->force_complete_failed();
      report->forced_rings |= ring_bit(r.index);
    }
    r.fences->clear_reset();
  }
  return status;
}

PowerStatus AmdRadeonPowerCycle::gpu_reset(PowerReport* report) {
  kernel::ScopedMutex guard(lock_);
  IAmdRadeonPowerHooks& h = *config_.hooks;
  *report = PowerReport{};
  // Step 1.
  AmdRadeonBios::save_scratch(*config_.access, scratch_);
  (void)h.family_suspend();   // the chip is locked up: a stop that does not finish is what the reset is for
  // Step 2.
  uint32_t saved[kRingCount] = {};
  for (const PowerRing& r : config_.rings) {
    if (r.ring == nullptr || static_cast<uint32_t>(r.index) >= kRingCount) [[unlikely]] continue;
    uint32_t rptr = 0;
    if (h.next_rptr(r.index, &rptr)) saved[static_cast<uint32_t>(r.index)] = ring_backup(*r.ring, rptr, r.backup);
  }
  bool replay = true;
  for (uint32_t attempt = 0; attempt < power_cycle::kMaxResetTries; ++attempt) {
    bool replayed = false;
    // Step 3, and step 4's replay or forced completion.
    const PowerStatus status = reset_and_resume(replay, saved, report, &replayed);
    h.pm_resume();
    if (config_.atom_bios) h.encoder_init();
    h.hpd_enable();
    if (status != PowerStatus::Ok) [[unlikely]] return status;
    if (h.ib_tests()) return PowerStatus::Ok;
    report->ib_tests_failed = true;
    if (!replayed) [[unlikely]] return PowerStatus::IbTestFailed;
    // The replayed commands may be what hangs the chip: once more without them.
    replay = false;
    report->ib_tests_failed = false;
    (void)h.family_suspend();
  }
  report->ib_tests_failed = true;
  return PowerStatus::IbTestFailed;
}

}  // namespace hardware::amd_radeon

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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"

namespace hardware::amd_radeon {

bool AmdRadeonIrq::install() {
  kernel::ScopedMutex guard(lock_);
  hardware_.clear_all();   // nothing stale may fire once the line is live
  const bool threaded = work_.start("radeon-irq", &AmdRadeonIrq::run_work, this);
  installed_ = true;
  program_locked();
  return threaded;
}

void AmdRadeonIrq::uninstall() {
  {
    kernel::ScopedMutex guard(lock_);
    if (!installed_) return;
    installed_ = false;
    hardware_.clear_all();
  }
  work_.stop();   // outside the lock: the work's last run may be waiting for nothing of ours, but never hold a lock across stop()
}

void AmdRadeonIrq::reset() {
  kernel::ScopedMutex guard(lock_);
  hardware_.clear_all();
  if (installed_) program_locked();
}

void AmdRadeonIrq::program_locked() {
  uint64_t enabled = 0;
  for (uint32_t i = 0; i < kIrqSourceCount; ++i) enabled |= counts_[i] != 0 ? uint64_t{1} << i : 0;
  hardware_.set_enables(enabled);
}

void AmdRadeonIrq::get(IrqSource source) {
  const uint32_t index = static_cast<uint32_t>(source);
  if (index >= kIrqSourceCount) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  if (counts_[index]++ == 0 && installed_) program_locked();
}

void AmdRadeonIrq::put(IrqSource source) {
  const uint32_t index = static_cast<uint32_t>(source);
  if (index >= kIrqSourceCount) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  if (counts_[index] == 0) [[unlikely]] return;   // unbalanced put: ignored rather than wrapping
  if (--counts_[index] == 0 && installed_) program_locked();
}

uint32_t AmdRadeonIrq::count(IrqSource source) const {
  const uint32_t index = static_cast<uint32_t>(source);
  if (index >= kIrqSourceCount) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  return counts_[index];
}

uint64_t AmdRadeonIrq::enabled() const {
  kernel::ScopedMutex guard(lock_);
  uint64_t bits = 0;
  for (uint32_t i = 0; i < kIrqSourceCount; ++i) bits |= counts_[i] != 0 ? uint64_t{1} << i : 0;
  return bits;
}

void AmdRadeonIrq::note_hotplug(uint32_t pin) {
  if (pin >= irq::kMaxHpdPins) [[unlikely]] return;
  __atomic_fetch_or(&pending_hotplug_, 1u << pin, __ATOMIC_RELEASE);
  work_.signal();
}

void AmdRadeonIrq::note_dp_short_pulse(uint32_t pin) {
  if (pin >= irq::kMaxHpdPins) [[unlikely]] return;
  __atomic_fetch_or(&pending_short_pulse_, 1u << pin, __ATOMIC_RELEASE);
  work_.signal();
}

void AmdRadeonIrq::note_audio_format(uint32_t encoder) {
  if (encoder >= irq::kMaxAfmt) [[unlikely]] return;
  __atomic_fetch_or(&pending_audio_, 1u << encoder, __ATOMIC_RELEASE);
  work_.signal();
}

void AmdRadeonIrq::note_thermal() {
  __atomic_store_n(&pending_thermal_, true, __ATOMIC_RELEASE);
  work_.signal();
}

bool AmdRadeonIrq::pump() {
  const bool pending = __atomic_load_n(&pending_hotplug_, __ATOMIC_ACQUIRE) != 0 ||
                       __atomic_load_n(&pending_short_pulse_, __ATOMIC_ACQUIRE) != 0 ||
                       __atomic_load_n(&pending_audio_, __ATOMIC_ACQUIRE) != 0 || __atomic_load_n(&pending_thermal_, __ATOMIC_ACQUIRE);
  if (!pending) return false;
  run_events();   // each kind is taken by exchange, so a run of the thread at the same time cannot report an event twice
  return true;
}

void AmdRadeonIrq::run_work(void* context) { static_cast<AmdRadeonIrq*>(context)->run_events(); }

void AmdRadeonIrq::run_events() {
  // Each kind is taken whole (exchange), so an event noted while its handler runs is kept for the next run.
  const uint32_t hotplug = __atomic_exchange_n(&pending_hotplug_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t short_pulse = __atomic_exchange_n(&pending_short_pulse_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t audio = __atomic_exchange_n(&pending_audio_, 0u, __ATOMIC_ACQ_REL);
  const bool thermal = __atomic_exchange_n(&pending_thermal_, false, __ATOMIC_ACQ_REL);
  if (hotplug != 0) events_.hotplug(hotplug);
  if (short_pulse != 0) events_.dp_short_pulse(short_pulse);
  if (audio != 0) events_.audio_format(audio);
  if (thermal) events_.thermal();
}

bool ih_writeback_wptr(ConstByteView page, uint32_t ring_bytes, uint32_t* wptr, uint32_t* raw) {
  if (ring_bytes < 16 || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return false;
  uint32_t value = 0;
  if (!writeback::read(page, writeback::kIhWptr, &value)) [[unlikely]] return false;
  *raw = value;
  *wptr = value & (ring_bytes - 1) & ~1u;
  return true;
}

}  // namespace hardware::amd_radeon

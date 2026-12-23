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

// The Gen7 concurrent-MMIO quirk (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15 "Software counters" item 3, section 16): two
// CPUs reading registers in the same 64-byte line of the register BAR at the same time can hang the machine, so every access to BAR 0
// is serialized.
//
// IntelGen7SerializedBar wraps the BAR 0 register space and is the only space the rest of the unit and the wave 1 parts it builds
// (forcewake, uncore, pcode, GGTT window, reset) are given: one lock around each single access, which is therefore the innermost lock
// of the unit (nothing is called while it is held). Threads wait for it by spinning, then yielding (an access holds it for one MMIO
// cycle). The interrupt routine must never wait for a lock a thread on its own core may hold: it uses try_read32 / try_write32, which
// fail at once when the lock is taken, and then hands its work to the deferred thread (the unit's message-signalled vector is its
// own, so the routine may claim the interrupt without reading a status register).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::intel_gen7 {

class IntelGen7SerializedBar final : public driver::IRegisterSpace {
 public:
  // Spins of the waiting loop before it yields the processor between tries.
  static constexpr uint32_t kSpinsBeforeYield = 64;

  explicit IntelGen7SerializedBar(driver::IRegisterSpace& bar) : bar_(&bar) {}
  IntelGen7SerializedBar(const IntelGen7SerializedBar&) = delete;
  IntelGen7SerializedBar& operator=(const IntelGen7SerializedBar&) = delete;

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return bar_->length(); }

  // For the interrupt routine: false (nothing accessed) when another access is in progress.
  [[nodiscard]] bool try_read32(uint32_t offset, uint32_t* value);
  [[nodiscard]] bool try_write32(uint32_t offset, uint32_t value);

  // How often an access had to wait, and how often a try_ call failed (diagnostics).
  uint64_t contended() const { return __atomic_load_n(&contended_, __ATOMIC_RELAXED); }
  uint64_t try_failures() const { return __atomic_load_n(&try_failures_, __ATOMIC_RELAXED); }

 private:
  void lock();
  bool try_lock() { return !__atomic_exchange_n(&locked_, true, __ATOMIC_ACQUIRE); }
  void unlock() { __atomic_store_n(&locked_, false, __ATOMIC_RELEASE); }

  // The lock word is written by every core that touches the GPU: on a line of its own, away from the read-mostly pointer below it.
  alignas(kCacheLineBytes) bool locked_ = false;
  uint64_t contended_ = 0;
  uint64_t try_failures_ = 0;
  alignas(kCacheLineBytes) driver::IRegisterSpace* bar_;   // never null
};

}  // namespace hardware::intel_gen7

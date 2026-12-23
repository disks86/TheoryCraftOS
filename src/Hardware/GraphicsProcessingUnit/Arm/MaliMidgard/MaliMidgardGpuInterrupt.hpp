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

// The "gpu" interrupt line of a Mali Midgard GPU (docs/Hardware/Arm/MaliMidgard.md 14.4) and the cache maintenance that shares its
// CLEAN_CACHES_COMPLETED bit: the GPU faults (reported, then GPU interrupts stay masked until the next reset), the performance-counter
// completion bits handed to MaliMidgardPerfCounters::handle_gpu_interrupt, and GPU_COMMAND = CLEAN_INV_CACHES with its completion wait,
// which the job manager needs for errata 6787 and 10676 (16, 15.1).
//
//   MaliMidgardGpuInterrupt gpu(registers, time);
//   gpu.set_powered(true);                       // after bring-up (and after every reset: rearm())
//   fast routine:   if (gpu.top_half()) work.signal();
//   thread half:    gpu.bottom_half(&counters);
//   job manager:    if (!gpu.clean_invalidate_caches()) ...   // a full reset is due
//   counters:       gpu.sample_counters(counters, dump_va);    // serialized against the cleans above
//
// Locking: the top half takes no lock (it reads GPU_IRQ_STATUS and writes GPU_IRQ_MASK, and an atomic says whether the GPU is powered). One
// kernel::Mutex (the "cache lock") serializes every user of bits 16 and 17: a clean of the job manager and a counter sample (whose dump needs
// its own clean); each polls GPU_IRQ_RAWSTAT for its bit while holding the lock. The bottom half only try_lock()s it: when a holder is
// waiting, bits 16 and 17 are left to that holder's poll; otherwise they are handed to the counters (which are idle then) and cleared.
// Nothing is called out under the lock except MaliMidgardPerfCounters (which takes none).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardCounters.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::mali_midgard {

// Cache maintenance outside job chains, as the job manager uses it (errata 6787 and 10676).
class IMaliMidgardCacheMaintenance {
 public:
  // GPU_COMMAND = CLEAN_INV_CACHES and wait for CLEAN_CACHES_COMPLETED. False: it did not complete (the GPU is hung: a full reset is due).
  [[nodiscard]] virtual bool clean_invalidate_caches() = 0;

 protected:
  constexpr IMaliMidgardCacheMaintenance() = default;
  ~IMaliMidgardCacheMaintenance() = default;
};

// One GPU fault (14.4 step 2).
struct GpuFault {
  uint32_t fault_status = 0;   // GPU_FAULT_STATUS: exception code [7:0], access type [9:8], decoder [10], source id [31:16]
  uint64_t address = 0;        // GPU_FAULT_ADDRESS
  bool multiple = false;       // MULTIPLE_GPU_FAULTS: more faults happened than this one record
  uint8_t exception() const { return static_cast<uint8_t>(fault_status & 0xFF); }
};

class MaliMidgardGpuInterrupt final : public IMaliMidgardCacheMaintenance {
 public:
  // The document gives no limit for a cache clean outside a counter dump; the counter dump's limit (15.4 step 6) bounds it here.
  static constexpr uint64_t kCleanLimitUs = 1'000'000, kCleanStepUs = 10;
  static constexpr uint32_t kFaultBits = 0x81;   // GPU_FAULT | MULTIPLE_GPU_FAULTS
  static constexpr uint32_t kCounterBits = 0x30000;

  MaliMidgardGpuInterrupt(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  MaliMidgardGpuInterrupt(const MaliMidgardGpuInterrupt&) = delete;
  MaliMidgardGpuInterrupt& operator=(const MaliMidgardGpuInterrupt&) = delete;

  // The GPU's power state: while it is off the fast routine ignores the line (15.3 step 2; it may be shared).
  void set_powered(bool powered) { __atomic_store_n(&powered_, powered, __ATOMIC_RELEASE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  // After a reset (the reset leaves GPU_IRQ_MASK as the bring-up wrote it): GPU interrupts may arrive again after a fault masked them.
  void rearm() { __atomic_store_n(&faults_masked_, false, __ATOMIC_RELEASE); }
  bool faults_masked() const { return __atomic_load_n(&faults_masked_, __ATOMIC_ACQUIRE); }

  // Fast routine: false when the GPU is off or GPU_IRQ_STATUS reads 0 (not ours); otherwise GPU_IRQ_MASK = 0 and true.
  bool top_half();
  // Thread half (14.4 steps 1 to 5): records a fault (and keeps GPU_IRQ_MASK = 0 until the next reset), hands bits 16 and 17 to
  // `counters` (may be null) unless a sample or a clean holds the cache lock (it takes them itself), clears what it handled, and writes the
  // running mask back unless a fault masked the line. Returns the status it handled (0: nothing pending).
  uint32_t bottom_half(MaliMidgardPerfCounters* counters);

  // IMaliMidgardCacheMaintenance. Polls GPU_IRQ_RAWSTAT, so it completes without the interrupt (and before the scheduler runs).
  [[nodiscard]] bool clean_invalidate_caches() override;
  // A counter sample under the cache lock (so no job-manager clean takes its CLEAN_CACHES_COMPLETED).
  [[nodiscard]] PerfStatus sample_counters(MaliMidgardPerfCounters& counters, uint64_t dump_gpu_va, MaliMidgardPerfCounters::Pump pump = nullptr,
                                           void* pump_context = nullptr);

  uint32_t fault_count() const { return __atomic_load_n(&fault_count_, __ATOMIC_ACQUIRE); }
  // The last fault seen (fault_count() > 0).
  [[nodiscard]] bool last_fault(GpuFault* out);
  uint32_t cleans() const { return __atomic_load_n(&cleans_, __ATOMIC_ACQUIRE); }

 private:
  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  kernel::Mutex cache_lock_;
  kernel::Mutex fault_lock_;
  GpuFault last_fault_;
  uint32_t fault_count_ = 0;
  uint32_t cleans_ = 0;
  bool powered_ = false;
  bool faults_masked_ = false;
};

}  // namespace hardware::mali_midgard

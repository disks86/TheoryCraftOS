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

// host1x syncpoints (docs/Hardware/Nvidia/Tegra.md 6.4, 7.1 steps 4-6, 14.1): the allocator, the hardware value and the software "max" (the value
// the work queued so far will bring it to), CPU increments, the bases, save and restore, and the threshold interrupts.
//
//   NvTegraSyncpoints syncpoints;
//   syncpoints.configure(config);                 // which syncpoints and status words this OS owns, which interrupt lines
//   syncpoints.initialize_hardware();             // INTR_DEST, every threshold interrupt off and cleared, values restored
//   Optional<uint32_t> id = syncpoints.allocate();
//   const uint32_t end = syncpoints.add_to_max(id, 3);         // three increments are on their way
//   if (syncpoints.arm(id, end)) ...already reached...         // else the line's routine reports it through take_pending()
//
// The interrupt routine (service_line) only reads and writes the status registers and ORs what it found into atomics; take_pending() hands the bits
// to the deferred work. Allocation is serialized by the caller (NvTegraHost1x's mutex); max values are atomics; the rest writes registers that need no
// read-modify-write, so the interrupt routine may run at any point of it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1xRegisters.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kMaxSyncpointBases = 64;
inline constexpr uint32_t kVblankSyncpointFirst = 26;   // DC0's; DC1's is 27 (6.4)

// The 32-bit comparison that survives wrap-around: `current` has reached `threshold` when their difference has bit 31 clear (6.4).
constexpr bool syncpoint_reached(uint32_t current, uint32_t threshold) { return static_cast<int32_t>(current - threshold) >= 0; }

class NvTegraSyncpoints {
 public:
  struct Config {
    const NvTegraSocInfo* soc = nullptr;
    driver::IRegisterSpace* sync = nullptr;         // the main aperture (HW01-05) or "vm" (HW06+)
    driver::IRegisterSpace* hypervisor = nullptr;   // HW06+, only when the OS owns it
    uint32_t first = 0, count = 0;                  // the syncpoints this OS may use (`nvidia,syncpoints`; all of them without it)
    uint32_t lines = 1;                             // syncpoint interrupt lines described (1..8)
  };

  NvTegraSyncpoints() = default;
  NvTegraSyncpoints(const NvTegraSyncpoints&) = delete;
  NvTegraSyncpoints& operator=(const NvTegraSyncpoints&) = delete;

  // False when the config does not fit the SoC (a range past its syncpoints, no line, more than 8 lines).
  [[nodiscard]] bool configure(const Config& config);
  // 7.1 steps 4-6: INTR_DEST (HW08+), every owned threshold interrupt disabled and its status cleared, then the values written back from the saved
  // copy (read from the hardware the first time, so nothing moves backwards), the bases, SYNCPT_PROT_EN (HW06+ with the hypervisor aperture).
  void initialize_hardware();
  // Runtime suspend: the interrupts off, the values and the bases saved.
  void save();
  // Runtime resume: as initialize_hardware(), from the saved copy.
  void restore() { initialize_hardware(); }

  // --- the allocator (serialized by the caller)
  [[nodiscard]] Optional<uint32_t> allocate();
  // Disarmed, unlocked, and the max brought back to the hardware value (a locked syncpoint's max counts work that was cancelled).
  void free(uint32_t id);
  bool allocated(uint32_t id) const { return owns(id) && (flags_[id] & kAllocated) != 0; }
  bool owns(uint32_t id) const { return id >= first_ && id - first_ < count_; }
  // A syncpoint whose job was cancelled by the timeout recovery: later submissions on it fail until it is freed (10.3).
  void lock(uint32_t id);
  bool locked(uint32_t id) const { return owns(id) && (flags_[id] & kLocked) != 0; }
  // HW01/02: the DC of `pipe` has been reset, so its vblank syncpoint (26 + pipe) may be handed out (6.4).
  void release_vblank_reservation(uint32_t pipe);
  bool reserved(uint32_t id) const { return owns(id) && (flags_[id] & kReserved) != 0; }
  [[nodiscard]] Optional<uint32_t> allocate_base();
  void free_base(uint32_t base);
  uint32_t base_count() const { return bases_; }

  // --- values
  uint32_t read(uint32_t id);
  uint32_t max(uint32_t id) const { return owns(id) ? __atomic_load_n(&max_[id], __ATOMIC_ACQUIRE) : 0; }
  // Adds `increments` to the max and returns the new max (the value the queued work brings the syncpoint to).
  uint32_t add_to_max(uint32_t id, uint32_t increments);
  // Increments the hardware value once from the CPU (and the max with it).
  void cpu_increment(uint32_t id);
  // Increments the hardware value from the CPU without touching the max (the timeout recovery releasing waiters for work already counted in it).
  void cpu_increment_counted(uint32_t id);
  bool reached(uint32_t id, uint32_t threshold) { return syncpoint_reached(read(id), threshold); }
  // Every increment queued so far has landed.
  bool idle(uint32_t id) { return reached(id, max(id)); }

  // --- threshold interrupts (14.1)
  // Interrupt when the syncpoint reaches `threshold`. True when it already has (nothing stays armed; handle it now).
  [[nodiscard]] bool arm(uint32_t id, uint32_t threshold);
  void disarm(uint32_t id);
  // The fast routine of line `line`: for every status word the line serves, disable and clear what is set and keep the bits for take_pending().
  // False when nothing of this OS's was set (the line is shared, or it was someone else's).
  bool service_line(uint32_t line);
  // Every line's words (polling without interrupts).
  bool service_all();
  // The syncpoints of status word `word` whose threshold interrupt fired since the last call.
  uint32_t take_pending(uint32_t word) { return word < kMaxSyncpointWords ? __atomic_exchange_n(&pending_[word].bits, 0u, __ATOMIC_ACQ_REL) : 0; }
  uint32_t words() const { return words_; }
  uint32_t lines() const { return lines_; }
  // Which status words line `line` reads (14.1), for tests and dumps: true if word `word` is among them.
  bool line_serves(uint32_t line, uint32_t word) const;

  uint32_t first() const { return first_; }
  uint32_t count() const { return count_; }

 private:
  static constexpr uint8_t kAllocated = 1, kLocked = 2, kReserved = 4;
  struct alignas(kCacheLineSeparation) Pending {
    uint32_t bits = 0;
  };
  uint32_t owned_mask(uint32_t word) const;   // the bits of status word `word` that belong to this OS
  bool service_word(uint32_t word);

  const NvTegraSocInfo* soc_ = nullptr;
  NvTegraHost1xLayout layout_;
  driver::IRegisterSpace* sync_ = nullptr;
  driver::IRegisterSpace* hypervisor_ = nullptr;
  uint32_t first_ = 0, count_ = 0, words_ = 0, lines_ = 1, bases_ = 0;
  bool saved_valid_ = false;
  Pending pending_[kMaxSyncpointWords];
  uint32_t max_[kMaxSyncpoints] = {};
  uint32_t saved_[kMaxSyncpoints] = {};
  uint8_t flags_[kMaxSyncpoints] = {};
  uint32_t saved_bases_[kMaxSyncpointBases] = {};
  uint64_t bases_used_ = 0;   // bit per base
};

}  // namespace hardware::nv_tegra

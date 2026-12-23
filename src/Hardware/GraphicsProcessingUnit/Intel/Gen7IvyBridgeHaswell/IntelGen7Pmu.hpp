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

// The software counters of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15 ("Software counters (the i915 PMU), all three
// chips"): a 5 ms timer samples the engines while the GT is awake and a counter is open; each sample adds its period to
//
//   per engine  "busy" (waiting, or RING_MI_MODE bit 9 MODE_IDLE clear), "wait" (RING_CTL bit 11), "sema" (RING_CTL bit 10); an engine
//               whose RING_CTL reads 0 has no ring and is idle;
//   GT          the actual frequency (RPS status, read without forcewake; the last requested one while the GT sleeps) and the
//               requested frequency, both as MHz x time; the time the GT was awake;
//
// and keeps a count of GPU interrupts (count_interrupt() from the interrupt routine: one atomic add) and reads the RC6 residency from
// IntelGen7Rc6 (the sum of the counters, monotonic across wraps and suspend). The register reads go through the unit's serialized BAR
// (IIntelGen7Mmio over IntelGen7SerializedBar), which is the uncore lock item 3 asks for (section 16's concurrent-MMIO quirk).
//
// Counter identifiers (perf `config`): engine counters `class << 12 | instance << 4 | sample` with the i915 engine classes (render 0,
// copy 1, video 2, video enhance 3) and samples busy 0, wait 1, sema 2; the others numbered after the engine range in the document's
// order (actual frequency, requested frequency, interrupts, RC6 residency, awake time); bits 63:60 the GT, always 0 here.
// Values: engine and awake counters in nanoseconds, frequencies in MHz x seconds (divide by the elapsed seconds for the average),
// interrupts a count, RC6 in nanoseconds.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rps.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen7 {

enum class Gen7PmuSample : uint8_t { Busy = 0, Wait = 1, Sema = 2 };
enum class Gen7PmuOther : uint8_t { ActualFrequency = 0, RequestedFrequency = 1, Interrupts = 2, Rc6Residency = 3, Awake = 4 };

inline constexpr uint64_t kPmuEngineClassShift = 12, kPmuEngineInstanceShift = 4;
inline constexpr uint64_t kPmuOtherBase = ((0xffull << kPmuEngineClassShift) | (0xffull << kPmuEngineInstanceShift) | 0xfull) + 1;
inline constexpr uint64_t kPmuGtShift = 60;
inline constexpr uint64_t pmu_engine_config(uint32_t engine_class, uint32_t instance, Gen7PmuSample sample) {
  return (uint64_t{engine_class & 0xffu} << kPmuEngineClassShift) | (uint64_t{instance & 0xffu} << kPmuEngineInstanceShift) |
         static_cast<uint64_t>(sample);
}
inline constexpr uint64_t pmu_other_config(Gen7PmuOther other) { return kPmuOtherBase + static_cast<uint64_t>(other); }

class IntelGen7Pmu {
 public:
  static constexpr uint64_t kPeriodNs = 5'000'000;   // 200 Hz
  static constexpr uint32_t kRingWait = 1u << 11, kRingWaitSemaphore = 1u << 10, kModeIdle = 1u << 9;
  static constexpr uint32_t kEngines = 4;   // render, video, blitter, video enhance (Haswell)

  // `rps` and `rc6` may be null: their counters then answer Unsupported.
  IntelGen7Pmu(IIntelGen7Mmio& mmio, const Gen7Variant& variant, IntelGen7Rps* rps, IntelGen7Rc6* rc6);
  IntelGen7Pmu(const IntelGen7Pmu&) = delete;
  IntelGen7Pmu& operator=(const IntelGen7Pmu&) = delete;

  // One timer tick, `period_ns` after the previous one. While the GT sleeps (`awake` false) the engines are not read (they are idle)
  // and the actual frequency counts as the requested one. A failed register read adds nothing for this tick (NoWake / Dead).
  [[nodiscard]] intel_mem::MemStatus sample(uint64_t period_ns, bool awake);
  // From the interrupt routine: one GPU interrupt.
  void count_interrupt() { __atomic_add_fetch(&interrupts_, 1, __ATOMIC_RELAXED); }
  // A counter's value. BadArgument for an identifier that names nothing on this chip (another GT, an engine it lacks, an unknown
  // sample or counter); Unsupported for the frequency and RC6 counters without RPS / RC6.
  [[nodiscard]] intel_mem::MemStatus read(uint64_t config, uint64_t* value);
  // Whether the chip has this engine (class and instance in i915 numbering).
  bool has_engine(uint32_t engine_class, uint32_t instance) const;

 private:
  struct EngineCounters {
    uint64_t busy_ns = 0, wait_ns = 0, sema_ns = 0;
  };
  static int32_t slot_of_class(uint32_t engine_class);

  IIntelGen7Mmio& mmio_;
  Gen7Variant variant_;
  IntelGen7Rps* rps_;
  IntelGen7Rc6* rc6_;
  kernel::Mutex mutex_;   // the accumulators below
  EngineCounters engines_[kEngines];
  unsigned __int128 actual_mhz_ns_ = 0, requested_mhz_ns_ = 0;
  uint64_t awake_ns_ = 0;
  uint64_t interrupts_ = 0;   // atomic
};

}  // namespace hardware::intel_gen7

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

// Sandy Bridge frequency scaling (docs/Hardware/Intel/Gen6SandyBridge.md section 15.2, registers 5.6 and 5.8):
//
//  - capabilities: RP0, RP1, RPn from GEN6_RP_STATE_CAP, the overclocked maximum from mailbox command 0x0C (bit 31 set); limits min = RPn,
//    max = RP0 or the overclocked value, efficient = RP1; start idle at min;
//  - time values in 1.28 us units, rounded up to a multiple of 25 (rp_units);
//  - enable: RP_DOWN_TIMEOUT = 50000, RP_IDLE_HYSTERSIS = 10, the events (up threshold, down threshold, down timeout), a power mode and a
//    frequency, then the PM events cleared twice and unmasked (through IntelGen6Interrupts);
//  - the three power modes (LOW 16 ms, BETWEEN 13 ms, HIGH 10 ms up intervals; 32 ms down; 95 % / 85 %) with the transition rules, the
//    interactive override, and registers rewritten only when the mode changes;
//  - a frequency: RPNSWREQ = f << 25, RP_INTERRUPT_LIMITS, PMINTRMSK with bit 2 (up interval expired) never masked;
//  - the deferred reaction to PM events with the signed step, boosting for waiting clients, parking and unparking, and disable.
//
// The ring frequency table of 15.3 is intel_mem::IntelMemRps::program_ring_frequencies (checked in IntelGen6PowerTest).
//
// Threading: one mutex around every call; the interrupt routine never calls in here (it only masks the events, IntelGen6Interrupts).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen6 {

// 15.2: microseconds to 1.28 us units, rounded up to a multiple of 25 on Sandy Bridge.
constexpr uint32_t rp_units(uint32_t microseconds) {
  const uint64_t units = (uint64_t{microseconds} * 100u + 127u) / 128u;
  return static_cast<uint32_t>((units + 24u) / 25u * 25u);
}

enum class RpsMode : uint8_t { Low, Between, High };
const char* rps_mode_name(RpsMode mode);

struct RpsModeValues {
  uint32_t up_ei_us, down_ei_us;
  uint32_t up_ei, up_threshold, down_ei, down_threshold;   // register values
};
// The table of 15.2 and the four register values of "Programming a mode".
RpsModeValues rps_mode_values(RpsMode mode);

struct RpsCapabilities {
  uint32_t rp0 = 0, rp1 = 0, rpn = 0;   // 50 MHz units
  bool overclock = false;               // mailbox 0x0C bit 31
  uint32_t overclock_max = 0;           // bits 7:0 when allowed
  uint32_t hardware_max = 0;            // RP0 or the overclocked maximum: the boost frequency and the clamp while boosting
};

// 15.2 "Mode choice": from `from` at `current` to `target`, with `rp1`, `rp0` and the limits.
RpsMode choose_rps_mode(RpsMode from, uint32_t current, uint32_t target, uint32_t rp1, uint32_t rp0, uint32_t min_limit,
                        uint32_t max_limit, bool interactive);
// GEN6_PMINTRMSK for frequency `f` (1 = masked): bit 2 always open; 4 and 6 while f > min; 5 while f < max.
constexpr uint32_t rps_pmintrmsk(uint32_t f, uint32_t min_limit, uint32_t max_limit) {
  uint32_t wanted = pm_irq::kUpEiExpired;
  wanted |= f > min_limit ? (pm_irq::kDownThreshold | pm_irq::kDownTimeout) : 0u;
  wanted |= f < max_limit ? pm_irq::kUpThreshold : 0u;
  return ~wanted;
}

class IntelGen6Rps {
 public:
  static constexpr uint32_t kDownTimeout = 50000, kIdleHysteresis = 10;
  static constexpr uint32_t kUpPercent = 95, kDownPercent = 85;
  static constexpr uint32_t kControl = (1u << 11) | (2u << 9) | (1u << 8) | (1u << 7) | (2u << 3) | 2u;   // 0xD92
  static constexpr uint32_t kEvents = pm_irq::kUpThreshold | pm_irq::kDownThreshold | pm_irq::kDownTimeout;
  static constexpr uint32_t kDisabledPmintrmsk = 0xFFFFFFFBu;
  static constexpr uint32_t kMaxRatio = 0x7F;   // RPNSWREQ bits 31:25

  // `pcode` may be null (no overclocking query: RP0 is the maximum).
  IntelGen6Rps(intel_mem::IntelMemUncore& uncore, IntelGen6Pcode* pcode, IntelGen6Interrupts& interrupts);
  IntelGen6Rps(const IntelGen6Rps&) = delete;
  IntelGen6Rps& operator=(const IntelGen6Rps&) = delete;

  // Capabilities, read once. Invalid if RPn <= RP1 <= RP0 does not hold or RP0 is 0 or above kMaxRatio; Dead on all-ones. A failed
  // mailbox query leaves RP0 as the maximum (counted). An overclocked maximum above kMaxRatio or below RP0 is ignored (counted).
  [[nodiscard]] intel_mem::MemStatus read_capabilities();
  const RpsCapabilities& capabilities() const { return caps_; }
  uint32_t ignored_overclock() const { return ignored_overclock_; }

  // Enable steps 1 to 4, starting idle at the minimum. NotReady without capabilities.
  [[nodiscard]] intel_mem::MemStatus enable();
  // RP_CONTROL = 0, PMINTRMSK = 0xFFFFFFFB, the PM events masked, disabled and cleared twice.
  [[nodiscard]] intel_mem::MemStatus disable();
  bool enabled() const;

  // A software request (min <= f <= max of the limits; BadArgument otherwise): the mode, then the frequency.
  [[nodiscard]] intel_mem::MemStatus request(uint32_t f);
  // The deferred work of "Reacting to PM interrupts": `events` are the PMIIR bits the interrupt routine took. Unmasks the PM events at the
  // end. Ignored (Ok) while disabled or parked.
  [[nodiscard]] intel_mem::MemStatus on_events(uint32_t events);
  // A client starts / stops waiting on a request. The first waiter applies case 1 at once.
  [[nodiscard]] intel_mem::MemStatus add_boost();
  [[nodiscard]] intel_mem::MemStatus remove_boost();
  // The display marked the GPU interactive (a flip pending on it): HIGH mode while set.
  [[nodiscard]] intel_mem::MemStatus set_interactive(bool interactive);
  // The user's limits, inside [RPn, the hardware maximum]; the current frequency is clamped into them.
  [[nodiscard]] intel_mem::MemStatus set_limits(uint32_t min, uint32_t max);

  // Parking (the GT idle) and unparking (15.2).
  [[nodiscard]] intel_mem::MemStatus park();
  [[nodiscard]] intel_mem::MemStatus unpark();
  bool parked() const;

  // GEN6_RPSTAT1 bits 14:8 (section 19 item 1 lists the layout check).
  [[nodiscard]] intel_mem::MemStatus actual(uint32_t* ratio);

  uint32_t current() const;
  int32_t last_step() const;
  RpsMode mode() const;
  uint32_t min_limit() const;
  uint32_t max_limit() const;

 private:
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus program_mode(RpsMode mode);
  [[nodiscard]] intel_mem::MemStatus program_frequency(uint32_t f);
  // The mode for `f` (written if it changed), then `f`.
  [[nodiscard]] intel_mem::MemStatus apply(uint32_t f);
  [[nodiscard]] intel_mem::MemStatus react(uint32_t events);
  uint32_t clamp_max() const;

  intel_mem::IntelMemUncore& uncore_;
  IntelGen6Pcode* pcode_;
  IntelGen6Interrupts& interrupts_;
  mutable kernel::Mutex mutex_;
  RpsCapabilities caps_;
  bool have_caps_ = false;
  bool enabled_ = false, parked_ = false, interactive_ = false, mode_valid_ = false;
  RpsMode mode_ = RpsMode::Low;
  uint32_t min_ = 0, max_ = 0;
  uint32_t current_ = 0, last_before_park_ = 0;
  int32_t adj_ = 0;
  uint32_t boosts_ = 0;
  uint32_t ignored_overclock_ = 0;
};

}  // namespace hardware::intel_gen6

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

// RPS, GT frequency scaling, of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15 ("RPS (frequency scaling), Ivy Bridge and
// Haswell" and "RPS, Bay Trail"):
//
//   IntelGen7RpsGovernor  the software side: the soft limits, the step algorithm on a PM interrupt (adj doubling, the down timeout to
//                         RPe or the minimum), boost, and the power-mode choice with its hysteresis against the current frequency.
//   IntelGen7Rps          the registers: the limits (GEN6_RP_STATE_CAP, the Haswell pcode RPe, the overclocking limit; on Bay Trail
//                         the NC fuses and the Punit minimum over the sideband), the request (GEN6_RPNSWREQ, the interrupt limits,
//                         GEN6_PMINTRMSK with bit 2 never masked; on Bay Trail Punit GPU_FREQ_REQ), the power-mode registers, the
//                         enable sequence of each chip, park and unpark, the current frequency, and Bay Trail's software up/down
//                         decision from the render and media C0 counters on each "up EI expired" event.
//
// The MemoryAndSubmission unit's IntelMemRps covers the same registers for every generation but chooses the power band without the
// Gen7 hysteresis, writes a fixed PMINTRMSK and its interrupt limits differently (integration request R9): the unit uses this class on
// Gen7. Frequencies are 8-bit values: 50 MHz units on Ivy Bridge and Haswell, Punit codes on Bay Trail.
//
// Interrupts: enable() names the PM events to deliver (events()); the caller hands them to IntelGen7Interrupts::set_rps_events and,
// after on_events(), calls rps_work_done() to unmask them again. Thread safety: every public call takes the instance's mutex.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen7 {

enum class Gen7PowerMode : uint8_t { Low, Between, High };

struct Gen7RpsLimits {
  uint8_t rp0 = 0;    // maximum without overclocking
  uint8_t rp1 = 0;    // guaranteed / default efficient
  uint8_t rpn = 0;    // minimum
  uint8_t rpe = 0;    // efficient (Haswell: pcode 0x1a; Ivy Bridge: RP1; Bay Trail: the NC fuses)
  uint8_t max = 0;    // the real maximum: RP0, or the overclocking limit pcode reports
};

class IntelGen7RpsGovernor {
 public:
  // Soft limits [rpn, max], current frequency RPe, no step.
  void reset(const Gen7RpsLimits& limits);
  // BadArgument when min > max or either lies outside [rpn, max].
  [[nodiscard]] intel_mem::MemStatus set_limits(uint32_t min, uint32_t max);
  // The frequency after a PM interrupt with these events (intel_mem::kPm* bits), the step state updated. One decision per interrupt,
  // in the document's order: up threshold, else down timeout, else down threshold; any other event leaves the frequency.
  uint32_t on_events(uint16_t events);
  // The boost: the boost frequency (the maximum soft limit unless set_boost() chose another), step cleared.
  uint32_t boost();
  void set_boost(uint32_t frequency) { boost_ = frequency; }
  // The idle frequency: the minimum soft limit, or RPe (clamped into the soft limits).
  uint32_t idle(bool at_efficient) const;
  uint32_t clamp(int64_t frequency) const;
  // The power mode for a new frequency `f` given the current mode and frequency (section 15 "Mode choice"), then forced Low at or
  // below the minimum and High at or above the maximum; `interactive` (a display flip pending) forces High.
  Gen7PowerMode choose_mode(Gen7PowerMode mode, uint32_t f, uint32_t cur, bool interactive) const;

  void set_current(uint32_t frequency) { cur_ = frequency; }
  uint32_t current() const { return cur_; }
  int32_t step() const { return adj_; }
  uint32_t min_limit() const { return min_; }
  uint32_t max_limit() const { return max_; }
  const Gen7RpsLimits& limits() const { return limits_; }

 private:
  Gen7RpsLimits limits_;
  uint32_t min_ = 0, max_ = 0, cur_ = 0, boost_ = 0;
  int32_t adj_ = 0;
};

struct Gen7RpsConfig {
  bool idle_at_efficient = false;   // park at RPe instead of the minimum soft limit
};

class IntelGen7Rps {
 public:
  // GEN6_RP_CONTROL of section 15: Ivy Bridge / Haswell (bit 11 | 2 << 9 | bit 8 | bit 7 | 2 << 3 | 2) and Bay Trail (... | 1).
  static constexpr uint32_t kRpControlIvbHsw = 0x00000d92u, kRpControlByt = 0x00000d91u;
  static constexpr uint32_t kPmIntrMskUnmaskedEi = 1u << 2;          // up EI expired: never masked on Gen7
  static constexpr uint32_t kParkedPmIntrMsk = ~kPmIntrMskUnmaskedEi;  // 0xfffffffb
  static constexpr uint32_t kIvbHswDownTimeout = 50000, kIdleHysteresis = 10;
  static constexpr uint16_t kIvbHswEvents = intel_mem::kPmUpThreshold | intel_mem::kPmDownThreshold | intel_mem::kPmDownTimeout;
  static constexpr uint16_t kBytEvents = intel_mem::kPmUpEiExpired;
  static constexpr uint32_t kUpPercent = 95, kDownPercent = 85, kDownIntervalUs = 32000;
  // Bay Trail.
  static constexpr uint32_t kBytDownTimeout = 1000000, kBytUpThreshold = 59400, kBytDownThreshold = 245000;
  static constexpr uint32_t kBytUpEi = 66000, kBytDownEi = 350000;
  static constexpr uint32_t kPunitTurboOverride = 0x04, kPunitTurboOverrideValue = 1u | 2u | (6u << 2);
  static constexpr uint32_t kPunitMinimum = 0xd3, kPunitRequest = 0xd4, kPunitStatus = 0xd8;
  static constexpr uint32_t kPunitGpllEnabled = 1u << 4;
  static constexpr uint32_t kNcFuse = 0x1c, kNcRpeLow = 0x30, kNcRpeHigh = 0x34;
  static constexpr uint32_t kBytMaxCode = 0xea, kBytMinCode = 0xc0, kBytCodeOffset = 0xb7;
  static constexpr uint32_t kRenderC0 = 0x138118, kMediaC0 = 0x13811c;

  // `pcode` (Ivy Bridge, Haswell) may be null: no RPe refinement and no overclocking then. `sideband` is needed on Bay Trail only.
  IntelGen7Rps(IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant, IntelGen7Pcode* pcode,
               intel_mem::IIntelMemSideband* sideband, const Gen7RpsConfig& config = {});
  IntelGen7Rps(const IntelGen7Rps&) = delete;
  IntelGen7Rps& operator=(const IntelGen7Rps&) = delete;

  // Reads the limits. Bay Trail needs `clocks` (the GPLL reference converts codes to MHz, the CZ clock times the C0 decision):
  // BadArgument without it; NotReady without a sideband. Dead for an all-ones capability register; Invalid when the minimum lies above
  // the maximum; Timeout when a sideband transaction fails. A pcode refinement that fails keeps the hardware value (pcode_failures()).
  [[nodiscard]] intel_mem::MemStatus read_limits(const BytClocks* clocks = nullptr);
  // The enable sequence of the chip, then the efficient frequency requested. NotReady before read_limits().
  [[nodiscard]] intel_mem::MemStatus enable();
  // GEN6_RP_CONTROL = 0 and every RPS event masked in GEN6_PMINTRMSK but bit 2 (the document gives no disable sequence; see the
  // status file). events() is 0 afterwards.
  [[nodiscard]] intel_mem::MemStatus disable();
  // Requests `f` (clamped into the soft limits): power mode if it changed, GEN6_RPNSWREQ, interrupt limits, GEN6_PMINTRMSK (Ivy
  // Bridge, Haswell); Punit GPU_FREQ_REQ (Bay Trail). NotReady unless enabled.
  [[nodiscard]] intel_mem::MemStatus request(uint32_t f);
  // A PM interrupt's RPS events (the deferred work): the algorithm's next frequency requested. Bay Trail turns "up EI expired" into
  // an up or down threshold event from the C0 counters first (the first sample after enable() only records them).
  [[nodiscard]] intel_mem::MemStatus on_events(uint16_t events);
  [[nodiscard]] intel_mem::MemStatus boost();
  // The GT idles: the idle frequency requested and every RPS event masked (GEN6_PMINTRMSK = 0xfffffffb).
  [[nodiscard]] intel_mem::MemStatus park();
  // The GT is busy again: the current frequency requested with its normal event mask.
  [[nodiscard]] intel_mem::MemStatus unpark();
  // A display flip is pending (Ivy Bridge, Haswell): forces the High power mode while set.
  [[nodiscard]] intel_mem::MemStatus set_interactive(bool interactive);
  // The user's limits (BadArgument outside [rpn, max]); the current frequency is requested again inside them.
  [[nodiscard]] intel_mem::MemStatus set_limits(uint32_t min, uint32_t max);
  // The frequency the GT runs at: GEN6_RPSTAT1 bits 14:8 (Ivy Bridge) or 13:7 (Haswell), Punit GPU_FREQ_STS bits 15:8 (Bay Trail,
  // `*gpll_enabled` bit 4).
  [[nodiscard]] intel_mem::MemStatus actual(uint32_t* f, bool* gpll_enabled = nullptr);

  // The register values of section 15.
  uint32_t request_value(uint32_t f) const;          // GEN6_RPNSWREQ
  uint32_t interrupt_limits(uint32_t f) const;       // GEN6_RP_INTERRUPT_LIMITS
  uint32_t pmintrmsk(uint32_t f) const;              // GEN6_PMINTRMSK
  struct ModeRegisters {
    uint32_t up_ei, up_threshold, down_ei, down_threshold;
  };
  static ModeRegisters mode_registers(Gen7PowerMode mode);
  static uint32_t to_gt_interval(uint64_t us) { return static_cast<uint32_t>(us * 1000 / 1280); }   // 1.28 us units
  // Bay Trail's decision: an up threshold event when busy > 95 % of the interval, a down threshold event below 85 %, else 0.
  static uint16_t byt_decide(uint32_t render_delta, uint32_t media_delta, uint64_t elapsed_us, uint32_t cz_khz);
  // Frequencies in MHz: 50 MHz units, or the Bay Trail code formulas over the GPLL reference (both rounded to nearest).
  uint32_t to_mhz(uint32_t f) const;
  uint32_t from_mhz(uint32_t mhz) const;

  uint16_t events() const;
  Gen7PowerMode mode() const;
  uint32_t current() const;
  uint32_t min_limit() const;
  uint32_t max_limit() const;
  Gen7RpsLimits limits() const;
  uint32_t pcode_failures() const;
  bool enabled() const;

 private:
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus read(uint32_t offset, uint32_t* value);
  [[nodiscard]] intel_mem::MemStatus sb_read(intel_mem::IIntelMemSideband::Unit unit, uint32_t reg, uint32_t* value);
  [[nodiscard]] intel_mem::MemStatus sb_write(intel_mem::IIntelMemSideband::Unit unit, uint32_t reg, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus read_limits_byt(const BytClocks& clocks);
  [[nodiscard]] intel_mem::MemStatus program_mode(Gen7PowerMode mode);
  [[nodiscard]] intel_mem::MemStatus request_locked(uint32_t f, bool parked);
  [[nodiscard]] intel_mem::MemStatus byt_sample(uint16_t* events);

  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  Gen7Variant variant_;
  IntelGen7Pcode* pcode_;
  intel_mem::IIntelMemSideband* sideband_;
  Gen7RpsConfig config_;
  BytClocks clocks_;
  IntelGen7RpsGovernor governor_;
  mutable kernel::Mutex mutex_;
  uint32_t pcode_failures_ = 0;
  bool have_limits_ = false, enabled_ = false, mode_valid_ = false, interactive_ = false, parked_ = false;
  Gen7PowerMode mode_ = Gen7PowerMode::Low;
  // Bay Trail C0 sampling.
  bool sampled_ = false;
  uint32_t c0_render_ = 0, c0_media_ = 0;
  uint64_t sample_us_ = 0;
};

}  // namespace hardware::intel_gen7

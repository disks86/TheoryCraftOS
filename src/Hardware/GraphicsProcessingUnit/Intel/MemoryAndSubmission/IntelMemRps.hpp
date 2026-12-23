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

// GT frequency control without the GuC (docs/Hardware/Intel/MemoryAndSubmission.md 15.2):
//
//  - the limits (RP0, RP1, RPn, the efficient frequency) per platform, with the 50 MHz to 16.67 MHz scaling, GEN10_FREQ_INFO_REC, the pcode
//    refinement of the efficient frequency and the overclocking limit;
//  - the request (GEN6_RPNSWREQ) and achieved-frequency (RPSTAT) encodings of every generation;
//  - the hardware-assisted up/down detection of gen 6 to 11 (intervals and thresholds per power band, RP_CONTROL, the interrupt limits,
//    PMINTRMSK with the bits that must always stay unmasked) and the step algorithm on each event, idle and boost;
//  - the gen 12 emulation with a sampling timer whose period doubles while nothing changes;
//  - the ring frequency table sent to pcode on parts with a shared last-level cache;
//  - Valleyview and Cherryview, whose frequency is requested from the Punit through the IOSF sideband: their limits, code conversions from
//    the CCK clocks, enable sequence, bias, and Valleyview's software up/down decision from the C0 counters.
//
// With the GuC running SLPC the firmware owns all of this: construct nothing from this file then.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;
class IntelMemInterrupts;

// The IOSF sideband of Valleyview and Cherryview (DisplayLegacy.md describes the transport, DisplayLegacy.Sideband.md the units): the family
// unit that owns the sideband implements this. False: the transaction failed.
class IIntelMemSideband {
 public:
  enum class Unit : uint8_t { Punit, Nc, Cck };
  [[nodiscard]] virtual bool read(Unit unit, uint32_t reg, uint32_t* value) = 0;
  [[nodiscard]] virtual bool write(Unit unit, uint32_t reg, uint32_t value) = 0;

 protected:
  IIntelMemSideband() = default;
  ~IIntelMemSideband() = default;
};

// Frequencies in the platform's units: ratios (50 MHz on gen 6 to 8, 50/3 MHz from gen 9) or Valleyview / Cherryview Punit codes.
struct RpsLimits {
  uint32_t rp0 = 0;            // maximum without overclocking
  uint32_t rp1 = 0;            // guaranteed / efficient (hardware's)
  uint32_t rpn = 0;            // minimum
  uint32_t efficient = 0;      // RPe: RP1 refined by pcode (or read directly)
  uint32_t overclock_max = 0;  // the real maximum (RP0 unless pcode reports overclocking)
};

enum class RpsBand : uint8_t { Low, Mid, High };

struct RpsConfig {
  GtClock clock;                    // the GT clock (15.5): converts the intervals to register units (gen 6 to 11)
  uint32_t up_percent = 95;
  uint32_t down_percent = 85;
  bool guc_submission = false;      // the GuC submits (not SLPC): PMINTRMSK bit 9 stays unmasked
  bool idle_at_efficient = false;   // drop to RPe instead of the minimum when idle (parts where leaving RC6 slowly costs more)
  bool media_gt = false;            // Meteor Lake and later: the media GT's capability registers
  // Valleyview / Cherryview.
  IIntelMemSideband* sideband = nullptr;
  uint32_t eu_count = 0;            // Cherryview: total EUs (8, 12 or 16) select the RP0 field
};

// The software side of 15.2's step algorithm, alone so that it can be checked without registers.
class IntelMemRpsGovernor {
 public:
  void reset(const RpsLimits& limits, bool even_codes);
  // Soft limits (the user's): BadArgument outside [rpn, overclock_max] or min > max.
  [[nodiscard]] MemStatus set_soft_limits(uint32_t min, uint32_t max);
  // The ratio after an interrupt with these PM events (kPm* bits), and the step state updated. Up threshold wins over the down events,
  // the down timeout over the down threshold (one decision per interrupt).
  uint32_t on_events(uint16_t events);
  uint32_t idle_ratio(bool at_efficient) const;
  uint32_t boost_ratio() const { return soft_max_; }
  // Records the ratio that was really requested (after idle, boost or a user change); the step state restarts.
  void set_current(uint32_t ratio);
  uint32_t current() const { return current_; }
  int32_t last_step() const { return last_step_; }
  uint32_t soft_min() const { return soft_min_; }
  uint32_t soft_max() const { return soft_max_; }
  // The power band of a ratio: low at or below RPe, high at or above the maximum soft limit, between otherwise.
  RpsBand band_of(uint32_t ratio) const;

 private:
  uint32_t clamp(int64_t ratio) const;
  RpsLimits limits_;
  bool even_ = false;
  uint32_t soft_min_ = 0, soft_max_ = 0, current_ = 0;
  int32_t last_step_ = 0;
};

class IntelMemRps {
 public:
  static constexpr uint32_t kRpStateCap = 0x145998, kBxtRpStateCap = 0x138170, kMtlRpStateCap = 0x138000, kMtlRpe = 0x13800c;
  static constexpr uint32_t kMtlMediaStateCap = 0x138020, kMtlMediaRpe = 0x13802c, kGen10FreqInfoRec = 0x145ef0;
  static constexpr uint32_t kRpStateLimits = 0x138148, kPerfLimitReasons = 0x1381a8, kMtlMediaPerfLimitReasons = 0x138030;
  static constexpr uint32_t kRpnSwReq = 0xa008, kRcVideoFreq = 0xa00c, kRpDownTimeout = 0xa010, kRpInterruptLimits = 0xa014;
  static constexpr uint32_t kRpStat1 = 0xa01c, kRpControl = 0xa024, kRpUpThreshold = 0xa02c, kRpDownThreshold = 0xa030;
  static constexpr uint32_t kRpUpEi = 0xa068, kRpDownEi = 0xa06c, kRpIdleHysteresis = 0xa070, kPmIntrMsk = 0xa168;
  static constexpr uint32_t kGen12RpStat1 = 0x1381b4, kMtlMirrorTargetWp1 = 0xc60, kDclk = 0x145e04;
  // RP_CONTROL.
  static constexpr uint32_t kRpEnable = 1u << 7, kRpMediaIsGfx = 1u << 8, kRpHwNormalMode = 2u << 9, kRpUpBusyAvg = 2u << 3;
  static constexpr uint32_t kRpDownIdleAvg = 2u, kRpDownIdleCont = 1u, kRpMediaTurbo = 1u << 11;
  // PMINTRMSK bits that must stay 0.
  static constexpr uint32_t kPmIntrRedirectToGuc = 1u << 31, kPmIntrAratExpired = 1u << 9;
  static constexpr uint32_t kDownEiUs = 32000, kLowEiUs = 16000, kMidEiUs = 13000, kHighEiUs = 10000;
  // Valleyview / Cherryview Punit and NC registers.
  static constexpr uint32_t kPunitBias = 0x04, kPunitVlvMin = 0xd3, kPunitRequest = 0xd4, kPunitStatus = 0xd8, kPunitChvRpe = 0xdf;
  static constexpr uint32_t kPunitChvFuse = 0x136, kPunitChvMin = 0x137;
  static constexpr uint32_t kNcVlvFuse = 0x1c, kNcVlvRpeLow = 0x30, kNcVlvRpeHigh = 0x34;
  static constexpr uint32_t kCckHpll = 0x8, kCckCz = 0x62, kCckGpll = 0x67;
  static constexpr uint32_t kVlvMinCode = 0xc0, kVlvMaxCode = 0xea, kVlvCodeOffset = 0xb7;
  static constexpr uint32_t kPunitGpllEnabled = 1u << 4, kPunitChangeInProgress = 1u << 0;
  static constexpr uint32_t kVlvRenderC0 = 0x138118, kVlvMediaC0 = 0x13811c;
  static constexpr uint64_t kTimerPeriodCapUs = kDownEiUs;

  IntelMemRps(IntelMemUncore& uncore, IntelMemPcode* pcode, IntelMemInterrupts* interrupts, const RpsConfig& config);
  IntelMemRps(const IntelMemRps&) = delete;
  IntelMemRps& operator=(const IntelMemRps&) = delete;

  // Reads the limits of this platform (once, before enable()). Unsupported before gen 6; NotReady on Valleyview / Cherryview without a
  // sideband (or the GPLL clock); Dead / NoWake / Timeout from the registers or the sideband. A pcode refinement that fails leaves the
  // hardware value (counted in pcode_failures()).
  [[nodiscard]] MemStatus read_limits();
  const RpsLimits& limits() const { return limits_; }
  uint32_t pcode_failures() const { return pcode_failures_; }

  // Unit conversions.
  uint32_t to_mhz(uint32_t ratio) const;
  uint32_t from_mhz(uint32_t mhz) const;
  // GEN6_RPNSWREQ for a ratio; the ratio in a GEN6_RPSTAT1 (or GEN12 / Meteor Lake) value.
  uint32_t request_value(uint32_t ratio) const;
  uint32_t decode_status(uint32_t value) const;
  // The interval and threshold register values of a power band (15.2 step 2).
  struct Thresholds {
    uint32_t up_ei, up_threshold, down_ei, down_threshold;
  };
  Thresholds thresholds(RpsBand band) const;
  // PMINTRMSK for the events this generation wants (15.2 step 5), with the always-unmasked bits.
  uint32_t pmintrmsk_value() const;
  // The PM events this generation unmasks.
  uint16_t wanted_events() const;

  // Programs frequency control (15.2 steps 1 to 5, or the Valleyview / Cherryview sequence; gen 12: requests the idle ratio, the timer does
  // the rest) and requests the idle frequency. Needs read_limits() first (NotReady otherwise).
  [[nodiscard]] MemStatus enable();
  // RP_CONTROL = 0 (hardware assistance off), PMINTRMSK all masked except the always-unmasked bits, and the PM events off.
  [[nodiscard]] MemStatus disable();
  // Requests a ratio (clamped to the soft limits) and reprograms the band and the interrupt limits when they change.
  [[nodiscard]] MemStatus request(uint32_t ratio);
  // The achieved frequency.
  [[nodiscard]] MemStatus actual(uint32_t* ratio, bool* change_in_progress = nullptr);
  // GT0_PERF_LIMIT_REASONS (the media GT's on Meteor Lake and later): why the frequency is held down (bits 0 to 11, sticky in 31:16).
  [[nodiscard]] MemStatus limit_reasons(uint32_t* value);

  // The step algorithm on PM events (kPm*): computes and requests the next ratio. Valleyview: pass the up-interval-expired event and the
  // C0 counters are sampled here to decide.
  [[nodiscard]] MemStatus on_events(uint16_t events);
  [[nodiscard]] MemStatus idle();
  [[nodiscard]] MemStatus boost();
  [[nodiscard]] MemStatus set_soft_limits(uint32_t min, uint32_t max);

  // Gen 12 without SLPC: a sample of the engines' busy time over `elapsed_us`; synthesises the up or down threshold event, applies it, and
  // gives the period after which to sample again (the band's up interval after a change, doubled up to kTimerPeriodCapUs while nothing changes).
  [[nodiscard]] MemStatus timer_sample(uint64_t busy_us, uint64_t elapsed_us, uint64_t* next_period_us);

  // Valleyview's software decision (WaGsvRC0ResidencyMethod) from two C0 samples: kPmUpThreshold, kPmDownThreshold or 0.
  uint16_t vlv_decide(uint64_t render_delta, uint64_t media_delta, uint64_t elapsed_us) const;

  // The ring frequency table (15.2): one pcode write per GT ratio from the maximum down to the minimum. `cpu_max_mhz` is CPU 0's maximum
  // frequency (Sandy Bridge and Ivy Bridge). Unsupported where there is no shared last-level cache; the first failing pcode write stops it.
  [[nodiscard]] MemStatus program_ring_frequencies(uint32_t cpu_max_mhz);
  // The pcode data word for one GT ratio g (in 50 MHz units) and the memory floor m (100 MHz units).
  uint32_t ring_frequency_entry(uint32_t g, uint32_t max_g, uint32_t m, uint32_t cpu_max_mhz) const;
  static bool has_shared_llc(const IntelMemDevice& device);

  // Valleyview / Cherryview clocks (kHz) from the CCK; GPLL is the reference of the code conversions. Busy while a divider change is in
  // progress (bits 12:8 differ from 4:0).
  [[nodiscard]] MemStatus read_vlv_clocks(uint32_t* cz_khz, uint32_t* gpll_khz);
  uint32_t gpll_khz() const { return gpll_khz_; }

  IntelMemRpsGovernor& governor() { return governor_; }
  RpsBand band() const { return band_; }

 private:
  bool is_vlv() const { return uncore_device().platform == Platform::Valleyview; }
  bool is_chv() const { return uncore_device().platform == Platform::Cherryview; }
  bool sideband_platform() const { return is_vlv() || is_chv(); }
  bool scaled_caps() const;
  const IntelMemDevice& uncore_device() const;
  [[nodiscard]] MemStatus read(uint32_t offset, uint32_t* value);
  [[nodiscard]] MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] MemStatus sb_read(IIntelMemSideband::Unit unit, uint32_t reg, uint32_t* value);
  [[nodiscard]] MemStatus sb_write(IIntelMemSideband::Unit unit, uint32_t reg, uint32_t value);
  [[nodiscard]] MemStatus read_limits_sideband();
  [[nodiscard]] MemStatus program_band(RpsBand band);
  [[nodiscard]] MemStatus write_interrupt_limits(uint32_t ratio);
  [[nodiscard]] MemStatus request_locked(uint32_t ratio);
  [[nodiscard]] MemStatus apply_locked(uint32_t target);
  [[nodiscard]] MemStatus cck_clock(uint32_t reg, uint32_t reference_khz, uint32_t* khz);
  [[nodiscard]] MemStatus vlv_c0_sample(uint16_t* events);

  IntelMemUncore& uncore_;
  IntelMemPcode* pcode_;
  IntelMemInterrupts* interrupts_;
  RpsConfig config_;
  RpsLimits limits_;
  bool have_limits_ = false;
  bool enabled_ = false;
  RpsBand band_ = RpsBand::Low;
  uint32_t pcode_failures_ = 0;
  uint32_t gpll_khz_ = 0;
  uint32_t cz_khz_ = 0;
  uint64_t timer_period_us_ = 0;
  // Valleyview: the last C0 sample.
  bool c0_started_ = false;
  uint32_t c0_render_ = 0, c0_media_ = 0;
  uint64_t c0_time_us_ = 0;
  IntelMemRpsGovernor governor_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_mem

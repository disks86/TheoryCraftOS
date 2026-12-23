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

// Forcewake bring-up, clocks and GT power of Gen11 (docs/Hardware/Intel/Gen11IceLake.md 6.1, 7.2, 7.3, 15.1, 15.2), on intel_mem:
//
//  - forcewake: the fuses are read through a first forcewake object that knows only the GT and render wells, so that no request
//    register of a fused-off video engine is ever written (6.1 last rule); the GT's real forcewake object is then built with the wells of
//    the engines that exist, and its reset (0xFFFF0000 to every request register it has) runs at load and on resume;
//  - clocks (7.2): the command-streamer timestamp frequency from CTC_MODE / RPM_CONFIG0 / TIMESTAMP_OVERRIDE and the fixed CTX_TIMESTAMP
//    clock, measured once at start and both kept;
//  - RC6 (15.1) with the GuC's max idle count (0xC3E4) as well, the residency counter (1.28 us units) and its check, park and unpark;
//  - RPS (15.2): limits, the hardware-assisted mode with the evaluation intervals converted with the measured timestamp frequency, the
//    event policy, and the ring (LLC) frequency table through PCODE command 0x08.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"

namespace hardware::intel_icl {

// 6.1: the forcewake configuration of a GT. `topology` null: the bootstrap configuration with only the GT and render wells.
intel_mem::IntelMemForcewake::Config forcewake_config(const IclDevice& device, const IclTopology* topology);

// 7.1 steps 3 and 4 before the GT's forcewake object exists: a bootstrap forcewake object is reset (only the GT and render request
// registers are written), the GT well is held for the fuse reads, and everything is released again. NoWake when the GT well does not
// wake, Dead when the device answers all-ones, Invalid for a topology that cannot run (decode_topology()).
[[nodiscard]] intel_mem::MemStatus boot_topology(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const IclDevice& device,
                                                 IclFuses* fuses, IclTopology* topology);

// 7.2.
struct IclClocks {
  intel_mem::GtClock timestamp;   // RING_TIMESTAMP and the RPS intervals (CTC_MODE / RPM_CONFIG0 / TIMESTAMP_OVERRIDE)
  intel_mem::GtClock context;     // CTX_TIMESTAMP: a fixed 13.75 MHz on Gen11 (72 ns per tick after integer division)
};
inline constexpr uint32_t kCtcMode = 0xA26C, kRpmConfig0 = 0xD00, kTimestampOverride = 0x44074;
[[nodiscard]] intel_mem::MemStatus measure_clocks(intel_mem::IntelMemUncore& uncore, IclClocks* out);
// The CTX_TIMESTAMP period in whole nanoseconds (72 for 13.75 MHz).
uint64_t context_tick_ns(const IclClocks& clocks);

// 15.1.
inline constexpr uint32_t kGucMaxIdleCount = 0xC3E4;
inline constexpr uint32_t kMaxIdleCount = 10;
inline constexpr uint32_t kRc6Residency = 0x138108;
inline constexpr uint32_t kRc6ControlValue = 0x88040000;   // hardware control | evaluation-interval mode | RC6
inline constexpr uint32_t kPgEnableValue = 0x7;            // render, media and media-sampler power gating
// 15.2.
inline constexpr uint32_t kRpControlValue = 0x592;
inline constexpr uint32_t kRpIdleHysteresisValue = 10;

class IntelIclPower {
 public:
  IntelIclPower(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemPcode* pcode, intel_mem::IntelMemInterrupts* interrupts,
                const IclTopology& topology, const IclClocks& clocks);
  IntelIclPower(const IntelIclPower&) = delete;
  IntelIclPower& operator=(const IntelIclPower&) = delete;

  // 15.1 steps 1 to 8 with every well held, the GuC's max idle count with the engines' (step 4).
  [[nodiscard]] intel_mem::MemStatus enable_rc6();
  [[nodiscard]] intel_mem::MemStatus disable_rc6();
  // 15.1 "park": the GT falls asleep at once on idle (RC_CONTROL = RC6 only, RC_STATE = 4 << 16); unpark() is enable_rc6() again.
  [[nodiscard]] intel_mem::MemStatus park();
  [[nodiscard]] intel_mem::MemStatus unpark() { return enable_rc6(); }
  // Residency since the first sample, in microseconds (counter x 1.28 us).
  [[nodiscard]] intel_mem::MemStatus rc6_residency_us(uint64_t* us);
  // 15.1 "a driver may check that RC6 residency advances": two samples `wait_us` apart. `*advanced` false when the counter stood still.
  [[nodiscard]] intel_mem::MemStatus check_rc6_residency(uint64_t wait_us, bool* advanced);

  // 15.2: limits, then the hardware-assisted mode with the idle request; then the ring frequency table. Unsupported from the ring table
  // is not an error here (every Gen11 part shares the LLC, so it never is).
  [[nodiscard]] intel_mem::MemStatus enable_rps();
  [[nodiscard]] intel_mem::MemStatus disable_rps();
  // 15.2 step 6 on the PM events the interrupt handler reported.
  [[nodiscard]] intel_mem::MemStatus on_pm_events(uint16_t events);
  // 15.2 end: the GT went idle (the minimum requested, the events masked); work arrived again (the events unmasked as the policy says);
  // a boost to the maximum soft limit.
  [[nodiscard]] intel_mem::MemStatus idle();
  [[nodiscard]] intel_mem::MemStatus busy();
  [[nodiscard]] intel_mem::MemStatus boost();
  // 15.2 step 5's PMINTRMSK for the current request: up threshold unmasked below the maximum, down threshold above the minimum.
  uint32_t pmintrmsk_policy();

  intel_mem::IntelMemRc6& rc6() { return rc6_; }
  intel_mem::IntelMemRps& rps() { return rps_; }
  const IclClocks& clocks() const { return clocks_; }
  bool rc6_on() const { return rc6_on_; }
  bool rps_on() const { return rps_on_; }

 private:
  [[nodiscard]] intel_mem::MemStatus write_pmintrmsk(uint32_t value);

  intel_mem::IntelMemUncore& uncore_;
  IclClocks clocks_;
  uint32_t video_engines_;   // IclEngine bits of the present VDBOXes
  intel_mem::IntelMemRc6 rc6_;
  intel_mem::IntelMemRps rps_;
  bool rc6_on_ = false;
  bool rps_on_ = false;
};

}  // namespace hardware::intel_icl

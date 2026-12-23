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

// RC6, render standby (docs/Hardware/Intel/MemoryAndSubmission.md 15.1): the programming of every column of the table (Sandy Bridge / Ivy
// Bridge / Haswell, Broadwell, gen 9, gen 11 and 12 without GuC power control, Valleyview, Cherryview), the GuC-controlled form and the xe
// driver's own form, the platform conditions (Sandy Bridge RC6 voltage through pcode, the Valleyview / Cherryview power context and
// counters, the Broxton / Geminilake firmware check), manual control, disable, and the residency counters with their units and wraps.
//
// Ironlake's render standby is a different mechanism (Gen4Gen5.md): enable() is Unsupported before gen 6.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

struct Rc6Config {
  EngineSet engines;            // RING_MAX_IDLE of each, and the per-video-engine power gating of gen 11 and later
  bool guc_controls = false;    // the GuC controls RC6 (gen 12 with GuC submission, everything later): RC_CONTROL = bit 18 only
  bool xe_flavour = false;      // gen 12 and later without GuC power control, programmed as the xe driver does it
  // Valleyview / Cherryview: the power context's address for VLV_PCBR (4 KiB aligned, below 4 GiB, power_context_bytes() long, at the top of
  // stolen memory). Used only when the firmware left VLV_PCBR empty.
  uint64_t power_context = 0;
  // Broxton / Geminilake: the reserved part of stolen memory, in the address space of RC6_CTX_BASE.
  uint64_t reserved_base = 0;
  uint64_t reserved_size = 0;
  // Valleyview / Cherryview residency units: the CZ clock in kHz (from the CCK, through the sideband).
  uint32_t cz_clock_khz = 0;
};

enum class Rc6Column : uint8_t { None, SandyBridge, Broadwell, Gen9, Gen11, Valleyview, Cherryview, Guc, XeOwn };
enum class Rc6ForcedState : uint8_t { HardwareDecides = 0, Rc6 = 4, Rc6p = 5, Rc6pp = 6 };
enum class Rc6Counter : uint8_t { Rc6, Rc6p, Rc6pp, MediaC6, VlvRender, VlvMedia, VlvRenderC0, VlvMediaC0 };

class IntelMemRc6 {
 public:
  static constexpr uint32_t kRcControl = 0xa090, kRcState = 0xa094;
  static constexpr uint32_t kRc1WakeRateLimit = 0xa098, kRc6WakeRateLimit = 0xa09c, kRc6ppWakeRateLimit = 0xa0a0;
  static constexpr uint32_t kEvaluationInterval = 0xa0a8, kIdleHysteresis = 0xa0ac, kRcSleep = 0xa0b0;
  static constexpr uint32_t kRc1eThreshold = 0xa0b4, kRc6Threshold = 0xa0b8, kRc6pThreshold = 0xa0bc, kRc6ppThreshold = 0xa0c0;
  static constexpr uint32_t kMediaPgHysteresis = 0xa0c4, kRenderPgHysteresis = 0xa0c8, kPgEnable = 0xa210;
  static constexpr uint32_t kVlvPcbr = 0x180000 + 0x2120;
  static constexpr uint32_t kVlvCounterControl = 0x138104;
  static constexpr uint32_t kRc6Location = 0xd40, kRc6CtxBase = 0xd48;
  static constexpr uint32_t kPushbusControl = 0xa248, kPushbusEnable = 0xa250, kPushbusShift = 0xa25c, kGfxPause = 0xa000, kMiscCtrl0 = 0xa180;
  // GEN6_RC_CONTROL bits.
  static constexpr uint32_t kHwControl = 1u << 31, kTimeoutMode = 1u << 28, kEiMode = 1u << 27, kVlvParallelReset = 1u << 24;
  static constexpr uint32_t kRc7 = 1u << 22, kRc1e = 1u << 20, kRc6Enable = 1u << 18, kRc6pEnable = 1u << 17, kRc6ppEnable = 1u << 16;
  // GEN9_PG_ENABLE bits.
  static constexpr uint32_t kPgRender = 1u << 0, kPgMedia = 1u << 1, kPgMediaSampler = 1u << 2;
  static constexpr uint32_t kSnbMinRc6Millivolts = 450;

  IntelMemRc6(IntelMemUncore& uncore, IntelMemPcode* pcode, const Rc6Config& config);
  IntelMemRc6(const IntelMemRc6&) = delete;
  IntelMemRc6& operator=(const IntelMemRc6&) = delete;

  // Which column of 15.1 this device and configuration use.
  Rc6Column column() const { return column_; }
  // The Valleyview / Cherryview power context size: 24 KiB / 32 KiB (0 elsewhere).
  static uint32_t power_context_bytes(const IntelMemDevice& device);

  // Programs RC6 (RC_CONTROL = 0 first, the column's registers, RC_CONTROL, power gating). Unsupported before gen 6; NotReady on Broxton /
  // Geminilake when the firmware has not set RC6 up (nothing enabled); BadArgument on Valleyview / Cherryview without a power context;
  // on Sandy Bridge a failed pcode voltage check leaves RC6 off and returns the pcode failure as Timeout / Invalid. Dead / NoWake if the GT
  // does not answer (RC6 then stays off: RC_CONTROL was written 0 first, or never reached).
  [[nodiscard]] MemStatus enable();
  // RC_CONTROL, RC_STATE and (gen 9 and later) GEN9_PG_ENABLE to 0.
  [[nodiscard]] MemStatus disable();
  // While the driver knows the GT is busy: RC_CONTROL = RC6 allowed without hardware timers, and the state forced through RC_STATE.
  [[nodiscard]] MemStatus force(Rc6ForcedState state);

  // The Broxton / Geminilake firmware check alone (true: RC6 may be enabled). False on a read failure as well.
  [[nodiscard]] bool broxton_setup_valid();
  // The Sandy Bridge RC6 voltage check: reads the voltage IDs and raises RC6's to 450 mV if lower. `*raised` says whether it wrote.
  [[nodiscard]] PcodeStatus sandybridge_voltage(bool* raised);

  // Residency of a counter in nanoseconds since the first sample, with the 32-bit (or Valleyview / Cherryview 40-bit) wrap handled in
  // software: call often enough (a 32-bit counter of 1.28 us units wraps after 91 minutes). Unsupported for a counter the device lacks;
  // BadArgument for the Valleyview counters without the CZ clock.
  [[nodiscard]] MemStatus residency_ns(Rc6Counter counter, uint64_t* ns);
  // A raw counter read (40 bits on Valleyview / Cherryview, through the bit-15 window of VLV_COUNTER_CONTROL).
  [[nodiscard]] MemStatus read_counter(Rc6Counter counter, uint64_t* raw);
  // The counter's units: nanoseconds for `count` ticks.
  uint64_t counter_ns(Rc6Counter counter, uint64_t count) const;

 private:
  struct Accumulator {
    bool started = false;
    uint64_t last = 0;
    uint64_t ticks = 0;
  };
  static constexpr uint32_t kCounters = 8;

  [[nodiscard]] MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] MemStatus write_max_idle();
  [[nodiscard]] MemStatus write_column();
  [[nodiscard]] MemStatus power_context();
  uint32_t pg_enable_value() const;
  bool counter_exists(Rc6Counter counter) const;
  uint32_t counter_offset(Rc6Counter counter) const;
  bool vlv_window() const;

  IntelMemUncore& uncore_;
  IntelMemPcode* pcode_;
  Rc6Config config_;
  Rc6Column column_;
  kernel::Mutex mutex_;   // the counter window and the accumulators
  Accumulator acc_[kCounters];
};

}  // namespace hardware::intel_mem

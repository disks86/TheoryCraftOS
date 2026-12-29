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

// The frequency control of one GT while the GuC manages it (docs/Hardware/Intel/Xe2Xe3.md 15.1, 9.7): the limits the driver sets on
// the GuC's SLPC, and the caps the platform rules put on them for a while.
//
//   start()          after the GuC load: the capabilities of the GT are read, the primary GT sends the ring-frequency table to pcode
//                    (a pcode error is reported, not fatal), and the start-up rules are checked on SLPC's limits: maximum <= RP0,
//                    minimum <= RP0, minimum at least the floor of 15.1 (1200 MHz on Battlemage and Crescent Island primary GT and under
//                    device workaround 14022085890). IntelUc's UcSlpc applies those rules when it starts; anything it left is corrected
//                    here. Limits the user set before (set_limits) are put back: SLPC starts from its own after every GuC load.
//   stop()           the GuC stops (suspend, reset, unload): nothing reaches SLPC until the next start().
//   set_limits()     the user's minimum and maximum (0: keep). Each must lie in [RPn, RP0], the minimum not below the floor, the
//                    minimum not above the maximum.
//   begin/end_ggtt_restore()   workaround 22019338487: while GGTT contents are restored the limits are minimum = min(RPe, cap),
//                    maximum = min(RP0, cap), cap 2133 MHz (primary) or 800 MHz (media); afterwards the previous limits come back.
//   cap_max()/restore_max()    IXe2FrequencyCap for the TD flush of 9.7: the maximum lowered to the cap, and a wait (100 ms, the
//                    GuCHuC.md bound) until the actual frequency is at or below it.
//
// The limits in force are always computed from the user's limits and the active caps (a cap lowers the maximum, and the minimum with
// it), so caps nest and a set_limits() during a cap takes effect when the cap ends (reported as Deferred).
//
// Threading: every call takes one mutex (none is for interrupt context: SLPC requests go over the CT channel and may sleep).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSlpc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Flush.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Frequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kFrequencyDropWaitUs = 100'000;   // the wait for the actual frequency under a cap (GuCHuC.md 15.1)
inline constexpr uint64_t kFrequencyDropPollUs = 10;

// The GuC's SLPC of one GT as this unit uses it.
class IXe2Slpc {
 public:
  virtual bool running() = 0;
  // The limits SLPC holds now.
  virtual uint32_t min_mhz() = 0;
  virtual uint32_t max_mhz() = 0;
  [[nodiscard]] virtual bool set_min(uint32_t mhz) = 0;
  [[nodiscard]] virtual bool set_max(uint32_t mhz) = 0;

 protected:
  ~IXe2Slpc() = default;
};

// IXe2Slpc over IntelUc's UcSlpc.
class IntelXe2UcSlpc final : public IXe2Slpc {
 public:
  explicit IntelXe2UcSlpc(intel_uc::UcSlpc& slpc) : slpc_(slpc) {}
  bool running() override { return slpc_.running(); }
  uint32_t min_mhz() override { return slpc_.min_mhz(); }
  uint32_t max_mhz() override { return slpc_.max_mhz(); }
  bool set_min(uint32_t mhz) override { return slpc_.set_min(mhz) == intel_uc::UcSlpcStatus::Ok; }
  bool set_max(uint32_t mhz) override { return slpc_.set_max(mhz) == intel_uc::UcSlpcStatus::Ok; }

 private:
  intel_uc::UcSlpc& slpc_;
};

enum class FrequencyStatus : uint8_t {
  Ok,
  Deferred,      // set_limits during a cap: kept, applied when the cap ends
  NotRunning,    // no SLPC (not started, stopped, or the GuC runs without it)
  OutOfRange,    // outside [RPn, RP0], below the floor, or minimum above maximum
  Refused,       // SLPC did not take a limit (transport, range): what was applied before it stays
  Timeout,       // cap_max: the actual frequency did not drop in time
  Dead,          // the capability register reads all-ones
  WrongState,    // end_ggtt_restore without a begin, a second begin
};
const char* frequency_status_name(FrequencyStatus status);

struct GtFrequencyState {
  Xe2FrequencyCaps caps;
  Xe2FrequencyLimits user;      // the user's limits (0: SLPC's own)
  Xe2FrequencyLimits applied;   // what SLPC holds, as far as this object set or read it
  uint32_t floor_mhz = 0;
  bool running = false;
  bool ggtt_restore = false;
  uint32_t flush_cap_mhz = 0;   // 0: no cap
  RingTableResult ring_table;   // the primary GT's start-up table (entries 0 and skipped false when not sent)
  bool ring_table_sent = false;
};

class IntelXe2GtFrequency final : public IXe2FrequencyCap {
 public:
  IntelXe2GtFrequency(IntelXe2Mmio& mmio, IntelXe2Forcewake& forcewake, driver::ITimeSource& time, const Xe2Identity& identity, Gt gt);
  IntelXe2GtFrequency(const IntelXe2GtFrequency&) = delete;
  IntelXe2GtFrequency& operator=(const IntelXe2GtFrequency&) = delete;

  // `slpc` null: the GuC runs without SLPC (NotRunning; the capabilities are still read). `pcode` null: no ring table.
  [[nodiscard]] FrequencyStatus start(IXe2Slpc* slpc, IntelXe2Pcode* pcode);
  void stop();

  [[nodiscard]] FrequencyStatus set_limits(uint32_t min_mhz, uint32_t max_mhz);
  // Workaround 22019338487 (Ok without doing anything where it does not apply).
  [[nodiscard]] FrequencyStatus begin_ggtt_restore();
  [[nodiscard]] FrequencyStatus end_ggtt_restore();

  // IXe2FrequencyCap (9.7).
  [[nodiscard]] bool cap_max(uint32_t mhz) override;
  void restore_max() override;

  // The actual frequency (takes the GT well; 0 when it cannot be woken).
  uint32_t actual_mhz();
  GtFrequencyState state();
  bool ggtt_restore_applies() const { return ggtt_wa_; }
  Gt gt() const { return gt_; }

 private:
  // The limits the user's limits and the caps give, given SLPC's own as the base where the user set none.
  Xe2FrequencyLimits wanted() const;
  // Brings SLPC to wanted(): the order keeps minimum <= maximum at every step. Caller holds mutex_.
  [[nodiscard]] FrequencyStatus push();
  [[nodiscard]] bool wait_below(uint32_t mhz);

  IntelXe2Mmio& mmio_;
  IntelXe2Forcewake& forcewake_;
  driver::ITimeSource& time_;
  const Gt gt_;
  const bool ggtt_wa_;
  const uint32_t floor_rule_mhz_;

  kernel::Mutex mutex_;
  IXe2Slpc* slpc_ = nullptr;
  Xe2FrequencyCaps caps_;
  Xe2FrequencyLimits base_;      // SLPC's limits after start() corrected them (what applies without user limits)
  Xe2FrequencyLimits user_;
  Xe2FrequencyLimits applied_;
  bool ggtt_restore_ = false;
  uint32_t flush_cap_mhz_ = 0;
  RingTableResult ring_table_;
  bool ring_table_sent_ = false;
};

}  // namespace hardware::intel_xe2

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

// Preemption and time slicing on Gen9 (docs/Hardware/Intel/Gen9Skylake.md 10.6): the reference's policy values and the two timers
// that enforce them in software (execlist mode has no hardware timeslice or watchdog):
//
//  - a 1 ms slice between contexts of equal priority (IntelMemTimeslicer with kTimesliceUs);
//  - IntelSklPreemptWatchdog: after a preempting ELSP write the running context must yield (a "preempted" status event) within
//    640 ms, otherwise the engine is reset;
//  - IntelSklHeartbeat: while an engine is busy a heartbeat request is submitted every 2.5 s; one that has not completed when the next
//    is due is resubmitted at the next higher priority, and one that misses an interval at the highest priority declares the running
//    context hung.
//
// Neither timer reads a clock or touches the hardware: the caller passes the time (ITimeSource microseconds) and acts on the verdict.
// Each object belongs to one engine's scheduler and is used under that scheduler's lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"

namespace hardware::intel_skl {

inline constexpr uint64_t kTimesliceUs = 1'000;
inline constexpr uint64_t kPreemptTimeoutUs = 640'000;
inline constexpr uint64_t kHeartbeatIntervalUs = 2'500'000;

// The slice timer of 10.6.
inline intel_mem::IntelMemTimeslicer gen9_timeslicer() { return intel_mem::IntelMemTimeslicer(kTimesliceUs); }

class IntelSklPreemptWatchdog {
 public:
  explicit IntelSklPreemptWatchdog(uint64_t timeout_us = kPreemptTimeoutUs) : timeout_us_(timeout_us) {}
  // A preempting submission was written at `now_us`. A second preemption while one is outstanding keeps the first deadline.
  void preempt_written(uint64_t now_us) {
    if (!armed_) deadline_ = now_us + timeout_us_;
    armed_ = true;
  }
  // The status buffer reported the preemption (or the engine went idle, or was reset).
  void yielded() { armed_ = false; }
  bool armed() const { return armed_; }
  uint64_t deadline() const { return deadline_; }
  // True when the context has not yielded in time: reset the engine (15.6), then yielded().
  bool expired(uint64_t now_us) const { return armed_ && now_us >= deadline_; }

 private:
  uint64_t timeout_us_;
  uint64_t deadline_ = 0;
  bool armed_ = false;
};

enum class HeartbeatPriority : uint8_t { Normal = 0, High = 1, Max = 2 };

enum class HeartbeatAction : uint8_t {
  None,       // nothing to do now
  Submit,     // submit a new heartbeat request at priority()
  Escalate,   // the last heartbeat is still outstanding: raise it to priority() (resubmit)
  Hung,       // it stayed outstanding at the highest priority for a whole interval: reset the engine
};

class IntelSklHeartbeat {
 public:
  explicit IntelSklHeartbeat(uint64_t interval_us = kHeartbeatIntervalUs) : interval_us_(interval_us) {}

  // One check at `now_us`. `busy`: the engine has requests outstanding (other than the heartbeat); `heartbeat_done`: the last heartbeat
  // submitted (if any) has completed.
  HeartbeatAction poll(uint64_t now_us, bool busy, bool heartbeat_done);
  HeartbeatPriority priority() const { return priority_; }
  bool outstanding() const { return outstanding_; }
  uint64_t next_due() const { return next_due_; }
  // After an engine reset: the heartbeat state starts over.
  void reset(uint64_t now_us);

 private:
  uint64_t interval_us_;
  uint64_t next_due_ = 0;
  bool started_ = false;
  bool outstanding_ = false;
  HeartbeatPriority priority_ = HeartbeatPriority::Normal;
};

}  // namespace hardware::intel_skl

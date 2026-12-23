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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklScheduling.hpp"

namespace hardware::intel_skl {

HeartbeatAction IntelSklHeartbeat::poll(uint64_t now_us, bool busy, bool heartbeat_done) {
  if (outstanding_ && heartbeat_done) {
    // The engine got through: the next heartbeat starts at normal priority again.
    outstanding_ = false;
    priority_ = HeartbeatPriority::Normal;
  }
  if (!started_) {
    started_ = true;
    next_due_ = now_us + interval_us_;
    return HeartbeatAction::None;
  }
  if (!busy && !outstanding_) {
    // Idle: nothing to prove; the interval restarts when work arrives.
    next_due_ = now_us + interval_us_;
    return HeartbeatAction::None;
  }
  if (now_us < next_due_) return HeartbeatAction::None;
  next_due_ = now_us + interval_us_;
  if (!outstanding_) {
    outstanding_ = true;
    priority_ = HeartbeatPriority::Normal;
    return HeartbeatAction::Submit;
  }
  if (priority_ == HeartbeatPriority::Max) [[unlikely]] return HeartbeatAction::Hung;
  priority_ = static_cast<HeartbeatPriority>(static_cast<uint8_t>(priority_) + 1);
  return HeartbeatAction::Escalate;
}

void IntelSklHeartbeat::reset(uint64_t now_us) {
  outstanding_ = false;
  priority_ = HeartbeatPriority::Normal;
  started_ = true;
  next_due_ = now_us + interval_us_;
}

}  // namespace hardware::intel_skl

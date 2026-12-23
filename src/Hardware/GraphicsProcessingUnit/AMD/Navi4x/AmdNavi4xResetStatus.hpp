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

// The outcome of the queue and pipe resets of docs/Hardware/AMD/Navi4x.md section 15.4 (AmdNavi4xReset for the command-processor queues,
// AmdNavi4xSdma for the SDMA queues), and the RLC safe-mode scope every register form runs in. A header of its own because the
// command-processor and SDMA headers are not included together.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"

namespace hardware::amd_navi4x {

enum class QueueResetStatus : uint8_t {
  kOk,
  kBadQueue,       // a pipe, queue, engine or VMID out of range, or a ring not set up (nothing written)
  kSafeMode,       // RLC safe mode was not acknowledged (nothing else written)
  kMutex,          // CP_GFX_INDEX_MUTEX could not be taken (nothing else written) or released
  kTimeout,        // the queue or pipe did not go inactive, the reset request did not clear, or MES failed the RESET
  kNotRestarted,   // the compute pipe's instruction pointer is not the firmware start after the reset
  kUnsupported,    // the firmware cannot reset this way (8.1 feature gates), or the ring kind has no such reset
  kRemapFailed,    // the queue was reset but restoring or mapping it again, or its ring test, failed
};

constexpr const char* queue_reset_status_name(QueueResetStatus status) {
  switch (status) {
    case QueueResetStatus::kOk: return "ok";
    case QueueResetStatus::kBadQueue: return "no such queue";
    case QueueResetStatus::kSafeMode: return "RLC safe mode not acknowledged";
    case QueueResetStatus::kMutex: return "graphics index mutex not taken";
    case QueueResetStatus::kTimeout: return "queue did not stop";
    case QueueResetStatus::kNotRestarted: return "pipe did not restart";
    case QueueResetStatus::kUnsupported: return "reset not supported by the firmware";
    case QueueResetStatus::kRemapFailed: return "queue not mapped again";
  }
  return "failed";
}

// Holds RLC safe mode (6.3) for a scope once enter() succeeded; entered() false when it was not acknowledged.
class RlcSafeModeScope {
 public:
  explicit RlcSafeModeScope(RlcSafeMode& mode) : mode_(mode), entered_(mode.enter()) {}
  ~RlcSafeModeScope() {
    if (entered_) mode_.leave();
  }
  RlcSafeModeScope(const RlcSafeModeScope&) = delete;
  RlcSafeModeScope& operator=(const RlcSafeModeScope&) = delete;
  bool entered() const { return entered_; }

 private:
  RlcSafeMode& mode_;
  bool entered_;
};

}  // namespace hardware::amd_navi4x

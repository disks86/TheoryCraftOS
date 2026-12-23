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

// Run-time power of one engine instance (docs/Hardware/AMD/VideoCodecs.md sections 7.1 step 8, 10.10, 15.3, 15.5, 18 step 9 and 12):
//
// - Idle power-down: 1 s after the last submission ended (UVD_IDLE_TIMEOUT, VCE_IDLE_TIMEOUT, VCN_IDLE_TIMEOUT: 1000 ms) the idle work
//   counts the fences in flight on every ring of the instance (decode, encode, unified and the JPEG rings, which share the instance's
//   power state) and the submissions being made; with none it powers the engine down, otherwise it waits another second.
// - Power-up on submit: the first submission after a power-down powers the engine up before the ring is written.
// - DPG pause (VCN 1.0 to 3.x in DPG mode, separate rings): paused while an encode submission is being made or an encode fence is in
//   flight, unpaused when only decode work remains, both at submission and in the idle work. From VCN 4 the firmware does this itself
//   (the unified queue): the manager never pauses there.
// - Suspend and resume (15.5): wait for the rings to drain (their jobs fail when they do not), power down, save the VCPU buffer
//   (AmdVideoVcpuSave); on resume restore it or reload the firmware, fail UVD's fences when its sessions were lost, power up.
//
// What powering up and down means is the family unit's: an AmdVideoPowerControl stops the engine and gates it (static power gating,
// clocks down through the SMU) and ungates and starts it again with each ring at its write pointer, re-attaching the ring ports. The
// manager is the AmdVideoRingUse of every ring it is given.
//
// Locks: the manager's kernel::Mutex is held across every AmdVideoPowerControl call; the control may take a ring's mutex (detach and
// attach) and the manager reads the rings only through their lock-free counters, so the order is manager, then ring, then fence timeline.
// begin_use() is called by a ring before it takes its own mutex.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSuspend.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

class AmdVideoPowerControl {
 public:
  // Ungate and start the engine, the rings at their write pointers and attached again. False: the engine did not come up.
  [[nodiscard]] virtual bool power_up() = 0;
  // Stop the engine (rings detached) and gate it. False: it could not be stopped and is still powered.
  [[nodiscard]] virtual bool power_down() = 0;
  // VCN 1.0-3.x DPG: pause (true) or unpause the dynamic power gating (AmdVideoVcn / AmdVideoVcn25 pause_dpg).
  [[nodiscard]] virtual bool set_dpg_pause(bool pause) = 0;

 protected:
  AmdVideoPowerControl() = default;
  ~AmdVideoPowerControl() = default;
};

struct AmdVideoPowerSetup {
  bool dpg_encode_pause = false;      // VCN 1.0-3.x started with DPG
  bool powered = true;                // the engine is running when the manager is made (after its start)
  uint64_t idle_timeout_us = 1'000'000;
};

enum class PowerEvent : uint8_t {
  None,          // nothing due, or nothing changed
  PoweredDown,   // the idle work powered the engine down
  Rearmed,       // work in flight: the idle work waits another timeout
  Failed,        // a power-down or DPG change the idle work asked for failed (it waits another timeout)
};

enum class PowerStatus : uint8_t { Ok, BadConfig, PowerFailed, NoMemory };

class AmdVideoPowerManager final : public AmdVideoRingUse {
 public:
  static constexpr uint32_t kMaxRings = 16;   // VCN 5.0.1: the unified ring and ten JPEG rings per instance

  AmdVideoPowerManager(driver::ITimeSource& time, AmdVideoPowerControl& control, const AmdVideoPowerSetup& setup)
      : time_(time), control_(control), setup_(setup), powered_(setup.powered) {}

  // A ring of this instance. False when kMaxRings are already known. Call before any submission.
  [[nodiscard]] bool add_ring(AmdVideoRing& ring);

  [[nodiscard]] bool begin_use(RingKind kind) override;
  void end_use(RingKind kind) override;

  // The idle work: due when deadline_us() has passed. Call it from a timer or a housekeeping thread.
  PowerEvent poll();
  // When the idle work is due (0: not armed).
  uint64_t deadline_us();
  bool powered();
  bool dpg_paused();

  // 15.5 suspend: every ring drained within `drain_timeout_us` (the jobs that are not finished then are failed), the engine powered
  // down, the VCPU buffer saved. PowerFailed when the engine could not be stopped (nothing saved, still powered).
  [[nodiscard]] PowerStatus suspend(AmdVideoVcpuSave& save, ConstByteView vcpu, const AmdVideoSuspendInfo& info, uint64_t drain_timeout_us,
                                    SuspendSave* what);
  // 15.5 resume: the VCPU buffer restored or reloaded (UVD then fails the fences in flight on every ring), the engine powered up, and the
  // idle work armed. When the power-up fails (PowerFailed) the buffer stays as the resume left it, and a second resume only powers up.
  [[nodiscard]] PowerStatus resume(AmdVideoVcpuSave& save, ByteView vcpu, ConstByteView firmware, VcpuEngine engine, ResumeResult* result);

 private:
  uint64_t encode_outstanding() const;
  uint64_t all_outstanding() const;
  [[nodiscard]] bool set_pause_locked(bool pause);

  driver::ITimeSource& time_;
  AmdVideoPowerControl& control_;
  const AmdVideoPowerSetup setup_;

  kernel::Mutex mutex_;
  AmdVideoRing* rings_[kMaxRings] = {};
  uint32_t ring_count_ = 0;
  uint32_t users_ = 0;            // submissions between begin_use and end_use
  uint32_t encode_users_ = 0;     // of which on encode rings (dpg_enc_submission_cnt)
  uint64_t deadline_ = 0;
  bool powered_ = true;
  bool paused_ = false;
  bool buffer_ready_ = false;     // the VCPU buffer was put back by a resume whose power-up failed
  ResumeResult last_resume_;
};

}  // namespace hardware::amd_video

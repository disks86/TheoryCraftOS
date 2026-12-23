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

// VF control and function-level reset on the PF, per GT (docs/Hardware/Intel/GuCHuC.SrIov.md 6): PF2GUC_VF_CONTROL commands, the
// GUC2PF_VF_STATE_NOTIFY events, the FLR sequence of 6.2 and the state machine and time-outs of 6.3.
//
//   pause()   Ready -> Pausing -> Paused: VF_CONTROL(pause), then the GuC's "pause done" within 0.5 s.
//   resume()  Paused -> Resuming -> Ready: VF_CONTROL(resume) (1 s, the default for a step).
//   stop()    Ready or Paused -> Stopping -> Stopped: VF_CONTROL(stop) (1 s).
//   flr()     any state -> Flr -> Ready: VF_CONTROL(FLR start), "FLR done" within 0.5 s, the clean-up (the owner rewrites the VF's GGTT
//             entries and clears its local memory, this object zeroes the VF's four VF_SW_FLAG registers through its window in the PF
//             BAR), VF_CONTROL(FLR finish); the whole sequence within 5 s, the owner's clean-up (which resets the configuration) within 5 s.
//             On parts with several GTs per tile (PVC) the owner runs flr_start() on every GT's object, the clean-up once, then
//             flr_finish() on every GT.
//
// A command the GuC refuses (RESPONSE_FAILURE) moves the VF to Mismatch, from which only an FLR recovers it; a GuC "busy" answer keeps
// the command waiting inside the CT channel (the "requeue" of 6.3). A missing notification within its time-out leaves the VF in Mismatch
// too. VF_STATE_NOTIFY(vf, 1) (the PCI FLR of that VF) goes to the owner, which schedules flr(); VF_STATE_NOTIFY(0, 1) says the VFs were
// enabled.
//
// Threads: the commands run on the owner's worker (one per VF at a time; several VFs may be handled at once). on_event() runs in the CT
// receive path. The per-VF state and the notifications seen are under one mutex, never held across a CT call.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSriov.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// 6.3 time-outs, in microseconds.
inline constexpr uint64_t kVfFlrDoneTimeoutUs = 500'000;
inline constexpr uint64_t kVfPauseDoneTimeoutUs = 500'000;
inline constexpr uint64_t kVfFlrTimeoutUs = 5'000'000;
inline constexpr uint64_t kVfFlrConfigResetTimeoutUs = 5'000'000;
inline constexpr uint64_t kVfRestoreTimeoutUs = 20'000'000;
inline constexpr uint64_t kVfStepTimeoutUs = 1'000'000;
inline constexpr uint64_t kVfNotifyPollUs = 100;

// 6.1 values.
enum class UcVfCommand : uint8_t { Pause = 1, Resume = 2, Stop = 3, FlrStart = 4, FlrFinish = 5 };
enum class UcVfNotify : uint8_t { EnabledOrFlr = 1, FlrDone = 2, PauseDone = 3, FixupDone = 4 };

enum class UcVfState : uint8_t { Ready, Pausing, Paused, Resuming, Stopping, Stopped, Flr, Mismatch };
const char* uc_vf_state_name(UcVfState state);

enum class UcVfControlStatus : uint8_t {
  Ok,
  BadVf,       // not 1..enabled VFs
  WrongState,  // the command does not apply in the VF's state (a VF in Mismatch accepts only an FLR)
  Rejected,    // the GuC refused the command: the VF is in Mismatch
  Timeout,     // a notification, the owner's clean-up or the whole FLR took too long: the VF is in Mismatch
  Transport,   // the CT channel failed (ct_status()); the VF's state is unchanged
  CleanupFailed,   // the owner's clean-up failed: the VF is in Mismatch
};
const char* uc_vf_control_status_name(UcVfControlStatus status);

// GGTT entry the PF writes over a VF's range at its FLR (and to assign a range): present, address 0, VFID in bits 11:2.
constexpr uint64_t uc_vf_ggtt_pte(uint32_t vfid) { return 1ull | (uint64_t{vfid & 0x3FF} << 2); }
// Stride of a VF's register window in the PF BAR: VF n's copy of a register sits at offset + n x stride.
constexpr uint32_t uc_vf_register_stride(const UcPlatform& p) { return p.graphics_ip > 1200 ? 0x400 : 0x1000; }

class IUcPfControlOwner {
 public:
  // VF_STATE_NOTIFY(vf, 1): the PCI function-level reset of `vfid` was seen; schedule a worker that calls flr(vfid). CT receive path.
  virtual void flr_requested(uint32_t vfid) = 0;
  // VF_STATE_NOTIFY(0, 1): the VFs were enabled. CT receive path.
  virtual void vfs_enabled() = 0;
  // VF_STATE_NOTIFY(vf, 4): the VF finished its post-migration fix-ups (9.2 step 6). CT receive path.
  virtual void fixup_done(uint32_t vfid) = 0;
  // 6.2 step 4, on the worker: rewrite every entry of the VF's GGTT range to uc_vf_ggtt_pte(vfid), clear its local memory (discrete
  // parts, a copy-engine clear), drop the PF's cached data for it (UcPfSriov::forget) and reset its configuration. False on failure.
  [[nodiscard]] virtual bool flr_cleanup(uint32_t vfid) = 0;

 protected:
  ~IUcPfControlOwner() = default;
};

class UcPfVfControl {
 public:
  UcPfVfControl(UcCtChannel& ct, driver::ITimeSource& time, driver::IRegisterSpace& gt, IUcPfControlOwner& owner, const UcPlatform& platform,
                uint32_t vfs);
  UcPfVfControl(const UcPfVfControl&) = delete;
  UcPfVfControl& operator=(const UcPfVfControl&) = delete;

  [[nodiscard]] UcVfControlStatus pause(uint32_t vfid);
  [[nodiscard]] UcVfControlStatus resume(uint32_t vfid);
  [[nodiscard]] UcVfControlStatus stop(uint32_t vfid);
  // The whole of 6.2 on a single-GT part.
  [[nodiscard]] UcVfControlStatus flr(uint32_t vfid);
  // 6.2 in parts, for parts with several GTs per tile: FLR start and its "FLR done" on this GT; the VF_SW_FLAG registers of this GT; FLR
  // finish on this GT (the VF is Ready after it).
  [[nodiscard]] UcVfControlStatus flr_start(uint32_t vfid);
  void flr_clear_registers(uint32_t vfid);
  [[nodiscard]] UcVfControlStatus flr_finish(uint32_t vfid);

  // CT receive path: true when the event was GUC2PF_VF_STATE_NOTIFY.
  bool on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload);

  UcVfState state(uint32_t vfid) const;
  UcCtStatus ct_status() const { return ct_status_; }
  uint32_t flrs(uint32_t vfid) const;   // FLRs completed

 private:
  enum : uint8_t { kSeenFlrDone = 1u << 0, kSeenPauseDone = 1u << 1, kSeenFixupDone = 1u << 2 };
  struct Vf {
    UcVfState state = UcVfState::Ready;
    uint8_t seen = 0;
    uint32_t flrs = 0;
  };
  [[nodiscard]] bool valid(uint32_t vfid) const { return vfid >= 1 && vfid <= vfs_; }
  [[nodiscard]] UcVfControlStatus command(uint32_t vfid, UcVfCommand command);
  [[nodiscard]] bool wait_seen(uint32_t vfid, uint8_t bit, uint64_t timeout_us);
  void set_state(uint32_t vfid, UcVfState state);
  void clear_seen(uint32_t vfid, uint8_t bits);
  // Moves the VF from one of `from` (a bit per UcVfState) to `to`; false (nothing changes) when it is in another state.
  [[nodiscard]] bool transition(uint32_t vfid, uint32_t from, UcVfState to);

  UcCtChannel& ct_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace& gt_;
  IUcPfControlOwner& owner_;
  const UcPlatform platform_;
  const uint32_t vfs_;
  UcCtStatus ct_status_ = UcCtStatus::Ok;
  mutable kernel::Mutex mutex_;
  Vf vf_[kUcMaxVfs + 1];
  uint64_t flr_started_us_[kUcMaxVfs + 1] = {};
};

}  // namespace hardware::intel_uc

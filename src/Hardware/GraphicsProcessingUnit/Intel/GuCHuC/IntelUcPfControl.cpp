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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPfControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t bit(UcVfState state) { return 1u << static_cast<uint32_t>(state); }
constexpr uint32_t kAnyState = 0xFFu;
}  // namespace

const char* uc_vf_state_name(UcVfState state) {
  switch (state) {
    case UcVfState::Ready: return "ready";
    case UcVfState::Pausing: return "pausing";
    case UcVfState::Paused: return "paused";
    case UcVfState::Resuming: return "resuming";
    case UcVfState::Stopping: return "stopping";
    case UcVfState::Stopped: return "stopped";
    case UcVfState::Flr: return "flr";
    case UcVfState::Mismatch: return "mismatch";
  }
  return "?";
}

const char* uc_vf_control_status_name(UcVfControlStatus status) {
  switch (status) {
    case UcVfControlStatus::Ok: return "ok";
    case UcVfControlStatus::BadVf: return "bad VF";
    case UcVfControlStatus::WrongState: return "wrong state";
    case UcVfControlStatus::Rejected: return "rejected";
    case UcVfControlStatus::Timeout: return "timeout";
    case UcVfControlStatus::Transport: return "transport";
    case UcVfControlStatus::CleanupFailed: return "clean-up failed";
  }
  return "?";
}

UcPfVfControl::UcPfVfControl(UcCtChannel& ct, driver::ITimeSource& time, driver::IRegisterSpace& gt, IUcPfControlOwner& owner,
                             const UcPlatform& platform, uint32_t vfs)
    : ct_(ct), time_(time), gt_(gt), owner_(owner), platform_(platform), vfs_(vfs <= kUcMaxVfs ? vfs : kUcMaxVfs) {}

UcVfState UcPfVfControl::state(uint32_t vfid) const {
  if (!valid(vfid)) [[unlikely]] return UcVfState::Mismatch;
  kernel::ScopedMutex hold(mutex_);
  return vf_[vfid].state;
}

uint32_t UcPfVfControl::flrs(uint32_t vfid) const {
  if (!valid(vfid)) [[unlikely]] return 0;
  kernel::ScopedMutex hold(mutex_);
  return vf_[vfid].flrs;
}

void UcPfVfControl::set_state(uint32_t vfid, UcVfState state) {
  kernel::ScopedMutex hold(mutex_);
  vf_[vfid].state = state;
}

void UcPfVfControl::clear_seen(uint32_t vfid, uint8_t bits) {
  kernel::ScopedMutex hold(mutex_);
  vf_[vfid].seen = static_cast<uint8_t>(vf_[vfid].seen & ~bits);
}

bool UcPfVfControl::transition(uint32_t vfid, uint32_t from, UcVfState to) {
  kernel::ScopedMutex hold(mutex_);
  if (!(from & bit(vf_[vfid].state))) return false;
  vf_[vfid].state = to;
  return true;
}

UcVfControlStatus UcPfVfControl::command(uint32_t vfid, UcVfCommand command) {
  const uint32_t message[] = {hxg_request(HxgType::Request, abi::kActionPf2gucVfControl), vfid, static_cast<uint32_t>(command)};
  UcCtReply reply;
  const UcCtStatus status = ct_.send_blocking(ArrayView<const uint32_t>(message, 3), ArrayView<uint32_t>(), &reply);
  ct_status_ = status;
  if (status == UcCtStatus::Ok) return UcVfControlStatus::Ok;
  return status == UcCtStatus::Failure ? UcVfControlStatus::Rejected : UcVfControlStatus::Transport;
}

bool UcPfVfControl::wait_seen(uint32_t vfid, uint8_t seen_bit, uint64_t timeout_us) {
  const uint64_t deadline = time_.now_us() + timeout_us;
  for (;;) {
    const uint64_t now = time_.now_us();   // (before the flag is read: a notification that came in time counts)
    (void)ct_.try_receive();
    {
      kernel::ScopedMutex hold(mutex_);
      if (vf_[vfid].seen & seen_bit) return true;
    }
    if (now >= deadline) [[unlikely]] return false;
    time_.delay_us(kVfNotifyPollUs);
  }
}

UcVfControlStatus UcPfVfControl::pause(uint32_t vfid) {
  if (!valid(vfid)) [[unlikely]] return UcVfControlStatus::BadVf;
  if (!transition(vfid, bit(UcVfState::Ready), UcVfState::Pausing)) [[unlikely]] return UcVfControlStatus::WrongState;
  clear_seen(vfid, kSeenPauseDone);   // (the GuC may send "pause done" before its answer to the command)
  const UcVfControlStatus sent = command(vfid, UcVfCommand::Pause);
  if (sent != UcVfControlStatus::Ok) [[unlikely]] {
    set_state(vfid, sent == UcVfControlStatus::Rejected ? UcVfState::Mismatch : UcVfState::Ready);
    return sent;
  }
  if (!wait_seen(vfid, kSeenPauseDone, kVfPauseDoneTimeoutUs)) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);
    return UcVfControlStatus::Timeout;
  }
  set_state(vfid, UcVfState::Paused);
  return UcVfControlStatus::Ok;
}

UcVfControlStatus UcPfVfControl::resume(uint32_t vfid) {
  if (!valid(vfid)) [[unlikely]] return UcVfControlStatus::BadVf;
  if (!transition(vfid, bit(UcVfState::Paused), UcVfState::Resuming)) [[unlikely]] return UcVfControlStatus::WrongState;
  const UcVfControlStatus sent = command(vfid, UcVfCommand::Resume);
  if (sent != UcVfControlStatus::Ok) [[unlikely]] {
    set_state(vfid, sent == UcVfControlStatus::Rejected ? UcVfState::Mismatch : UcVfState::Paused);
    return sent;
  }
  set_state(vfid, UcVfState::Ready);
  return UcVfControlStatus::Ok;
}

UcVfControlStatus UcPfVfControl::stop(uint32_t vfid) {
  if (!valid(vfid)) [[unlikely]] return UcVfControlStatus::BadVf;
  UcVfState before;
  {
    kernel::ScopedMutex hold(mutex_);
    before = vf_[vfid].state;
    if (before != UcVfState::Ready && before != UcVfState::Paused) [[unlikely]] return UcVfControlStatus::WrongState;
    vf_[vfid].state = UcVfState::Stopping;
  }
  const UcVfControlStatus sent = command(vfid, UcVfCommand::Stop);
  if (sent != UcVfControlStatus::Ok) [[unlikely]] {
    set_state(vfid, sent == UcVfControlStatus::Rejected ? UcVfState::Mismatch : before);
    return sent;
  }
  set_state(vfid, UcVfState::Stopped);
  return UcVfControlStatus::Ok;
}

UcVfControlStatus UcPfVfControl::flr_start(uint32_t vfid) {
  if (!valid(vfid)) [[unlikely]] return UcVfControlStatus::BadVf;
  if (!transition(vfid, kAnyState, UcVfState::Flr)) [[unlikely]] return UcVfControlStatus::WrongState;
  {
    kernel::ScopedMutex hold(mutex_);
    flr_started_us_[vfid] = time_.now_us();
  }
  clear_seen(vfid, kSeenFlrDone);
  const UcVfControlStatus sent = command(vfid, UcVfCommand::FlrStart);
  if (sent != UcVfControlStatus::Ok) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);   // the VF's state is unknown: only another FLR recovers it
    return sent;
  }
  if (!wait_seen(vfid, kSeenFlrDone, kVfFlrDoneTimeoutUs)) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);
    return UcVfControlStatus::Timeout;
  }
  return UcVfControlStatus::Ok;
}

void UcPfVfControl::flr_clear_registers(uint32_t vfid) {
  if (!valid(vfid)) [[unlikely]] return;
  const uint32_t window = vfid * uc_vf_register_stride(platform_);
  for (uint32_t i = 0; i < reg::kVfSwFlagCount; ++i) {
    gt_.write32((platform_.media_gt ? reg::kMedVfSwFlag(i) : reg::kVfSwFlag(i)) + window, 0);
  }
}

UcVfControlStatus UcPfVfControl::flr_finish(uint32_t vfid) {
  if (!valid(vfid)) [[unlikely]] return UcVfControlStatus::BadVf;
  uint64_t started = 0;
  {
    kernel::ScopedMutex hold(mutex_);
    if (vf_[vfid].state != UcVfState::Flr) [[unlikely]] return UcVfControlStatus::WrongState;
    started = flr_started_us_[vfid];
  }
  if (time_.now_us() - started > kVfFlrTimeoutUs) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);
    return UcVfControlStatus::Timeout;
  }
  const UcVfControlStatus sent = command(vfid, UcVfCommand::FlrFinish);
  if (sent != UcVfControlStatus::Ok) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);
    return sent;
  }
  kernel::ScopedMutex hold(mutex_);
  vf_[vfid].state = UcVfState::Ready;
  ++vf_[vfid].flrs;
  return UcVfControlStatus::Ok;
}

UcVfControlStatus UcPfVfControl::flr(uint32_t vfid) {
  const UcVfControlStatus started = flr_start(vfid);
  if (started != UcVfControlStatus::Ok) [[unlikely]] return started;
  const uint64_t cleanup_start = time_.now_us();
  if (!owner_.flr_cleanup(vfid)) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);
    return UcVfControlStatus::CleanupFailed;
  }
  if (time_.now_us() - cleanup_start > kVfFlrConfigResetTimeoutUs) [[unlikely]] {
    set_state(vfid, UcVfState::Mismatch);
    return UcVfControlStatus::Timeout;
  }
  flr_clear_registers(vfid);
  return flr_finish(vfid);
}

bool UcPfVfControl::on_event(uint16_t action, uint32_t, ArrayView<const uint32_t> payload) {
  if (action != abi::kActionGuc2pfVfStateNotify) return false;
  if (payload.size() < 2) [[unlikely]] return true;
  const uint32_t vfid = payload[0];
  const uint32_t event = payload[1];
  if (event == static_cast<uint32_t>(UcVfNotify::EnabledOrFlr)) {
    if (vfid == 0) {
      owner_.vfs_enabled();
    } else if (valid(vfid)) {
      owner_.flr_requested(vfid);
    }
    return true;
  }
  if (!valid(vfid)) [[unlikely]] return true;
  uint8_t seen = 0;
  if (event == static_cast<uint32_t>(UcVfNotify::FlrDone)) seen = kSeenFlrDone;
  if (event == static_cast<uint32_t>(UcVfNotify::PauseDone)) seen = kSeenPauseDone;
  if (event == static_cast<uint32_t>(UcVfNotify::FixupDone)) seen = kSeenFixupDone;
  if (seen == 0) [[unlikely]] return true;   // an event this ABI does not name
  {
    kernel::ScopedMutex hold(mutex_);
    vf_[vfid].seen = static_cast<uint8_t>(vf_[vfid].seen | seen);
  }
  if (seen == kSeenFixupDone) owner_.fixup_done(vfid);
  return true;
}

}  // namespace hardware::intel_uc

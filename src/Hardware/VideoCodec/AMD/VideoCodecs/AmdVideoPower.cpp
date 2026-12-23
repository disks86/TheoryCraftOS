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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPower.hpp"

namespace hardware::amd_video {

bool AmdVideoPowerManager::add_ring(AmdVideoRing& ring) {
  kernel::ScopedMutex guard(mutex_);
  if (ring_count_ == kMaxRings) [[unlikely]] return false;
  rings_[ring_count_++] = &ring;
  return true;
}

uint64_t AmdVideoPowerManager::encode_outstanding() const {
  uint64_t total = 0;
  for (uint32_t i = 0; i < ring_count_; ++i)
    if (rings_[i]->kind() == RingKind::Encode) total += rings_[i]->outstanding();
  return total;
}

uint64_t AmdVideoPowerManager::all_outstanding() const {
  uint64_t total = 0;
  for (uint32_t i = 0; i < ring_count_; ++i) total += rings_[i]->outstanding();
  return total;
}

bool AmdVideoPowerManager::set_pause_locked(bool pause) {
  if (pause == paused_) return true;
  if (!control_.set_dpg_pause(pause)) [[unlikely]] return false;
  paused_ = pause;
  return true;
}

bool AmdVideoPowerManager::begin_use(RingKind kind) {
  kernel::ScopedMutex guard(mutex_);
  ++users_;
  encode_users_ += kind == RingKind::Encode;
  deadline_ = 0;   // the idle work is cancelled while a submission is made
  if (!powered_) {
    if (!control_.power_up()) [[unlikely]] return false;
    powered_ = true;
    paused_ = false;   // a fresh start runs unpaused
  }
  if (setup_.dpg_encode_pause) {
    const bool pause = kind == RingKind::Encode || encode_users_ != 0 || encode_outstanding() != 0;
    if (!set_pause_locked(pause)) [[unlikely]] return false;
  }
  return true;
}

void AmdVideoPowerManager::end_use(RingKind kind) {
  kernel::ScopedMutex guard(mutex_);
  if (users_ != 0) --users_;
  if (kind == RingKind::Encode && encode_users_ != 0) --encode_users_;
  deadline_ = time_.now_us() + setup_.idle_timeout_us;
}

PowerEvent AmdVideoPowerManager::poll() {
  kernel::ScopedMutex guard(mutex_);
  const uint64_t now = time_.now_us();
  if (deadline_ == 0 || now < deadline_) return PowerEvent::None;
  deadline_ = 0;
  if (!powered_) return PowerEvent::None;
  bool failed = false;
  if (setup_.dpg_encode_pause) failed = !set_pause_locked(encode_users_ != 0 || encode_outstanding() != 0);
  if (users_ == 0 && all_outstanding() == 0) {
    if (control_.power_down()) {
      powered_ = false;
      paused_ = false;
      return PowerEvent::PoweredDown;
    }
    failed = true;
  }
  deadline_ = now + setup_.idle_timeout_us;
  return failed ? PowerEvent::Failed : PowerEvent::Rearmed;
}

uint64_t AmdVideoPowerManager::deadline_us() {
  kernel::ScopedMutex guard(mutex_);
  return deadline_;
}

bool AmdVideoPowerManager::powered() {
  kernel::ScopedMutex guard(mutex_);
  return powered_;
}

bool AmdVideoPowerManager::dpg_paused() {
  kernel::ScopedMutex guard(mutex_);
  return paused_;
}

PowerStatus AmdVideoPowerManager::suspend(AmdVideoVcpuSave& save, ConstByteView vcpu, const AmdVideoSuspendInfo& info,
                                          uint64_t drain_timeout_us, SuspendSave* what) {
  *what = SuspendSave::Skipped;
  kernel::ScopedMutex guard(mutex_);
  if (users_ != 0) [[unlikely]] return PowerStatus::BadConfig;   // a submission is being made
  deadline_ = 0;
  for (uint32_t i = 0; i < ring_count_; ++i) {
    AmdVideoRing& ring = *rings_[i];
    if (ring.outstanding() == 0) continue;
    const uint64_t last = ring.timeline().last_created();
    if (ring.poll_wait(last, time_, drain_timeout_us) == driver::FenceStatus::TimedOut) (void)ring.abandon_all();
  }
  if (powered_) {
    if (!control_.power_down()) [[unlikely]] return PowerStatus::PowerFailed;
    powered_ = false;
    paused_ = false;
  }
  buffer_ready_ = false;
  switch (save.suspend(vcpu, info, what)) {
    case SuspendStatus::Ok: return PowerStatus::Ok;
    case SuspendStatus::NoMemory: return PowerStatus::NoMemory;
    case SuspendStatus::BadConfig: return PowerStatus::BadConfig;
  }
  return PowerStatus::BadConfig;
}

PowerStatus AmdVideoPowerManager::resume(AmdVideoVcpuSave& save, ByteView vcpu, ConstByteView firmware, VcpuEngine engine,
                                         ResumeResult* result) {
  kernel::ScopedMutex guard(mutex_);
  if (powered_) [[unlikely]] return PowerStatus::BadConfig;   // the buffer is written only while the engine is stopped
  // A resume whose power-up failed already put the buffer back: a retry only powers up, so the restored sessions are not reloaded over.
  if (!buffer_ready_) {
    if (save.resume(vcpu, firmware, engine, &last_resume_) != SuspendStatus::Ok) [[unlikely]] return PowerStatus::BadConfig;
    if (last_resume_.fail_fences)
      for (uint32_t i = 0; i < ring_count_; ++i) (void)rings_[i]->abandon_all();
    buffer_ready_ = true;
  }
  *result = last_resume_;
  if (!control_.power_up()) [[unlikely]] return PowerStatus::PowerFailed;
  buffer_ready_ = false;
  powered_ = true;
  paused_ = false;
  deadline_ = time_.now_us() + setup_.idle_timeout_us;
  return PowerStatus::Ok;
}

}  // namespace hardware::amd_video

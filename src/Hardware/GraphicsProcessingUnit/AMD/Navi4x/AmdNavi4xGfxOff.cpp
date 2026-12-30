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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfxOff.hpp"

namespace hardware::amd_navi4x {

void AmdNavi4xGfxOff::attach(IGfxOffSmu& smu) {
  kernel::ScopedMutex guard(lock_);
  smu_ = &smu;
  bring_up_hold_ = true;
  allowed_ = false;   // the PMFW starts with GFXOFF disallowed
}

void AmdNavi4xGfxOff::send_allow_locked() {
  if (smu_->set_gfxoff(true) == amd_fw::SmuStatus::Ok) {
    allowed_ = true;
    ++counters_.allow_messages;
    return;
  }
  // The core stays on: safe, only power is lost.
  ++counters_.refused_allows;
}

GfxOffStatus AmdNavi4xGfxOff::release_bring_up() {
  kernel::ScopedMutex guard(lock_);
  if (!smu_ || !bring_up_hold_) [[unlikely]] return GfxOffStatus::kNotAttached;
  bring_up_hold_ = false;
  if (holds_ == 0) send_allow_locked();
  return GfxOffStatus::kOk;
}

void AmdNavi4xGfxOff::detach() {
  kernel::ScopedMutex guard(lock_);
  if (!smu_) return;
  if (allowed_) {
    if (smu_->set_gfxoff(false) == amd_fw::SmuStatus::Ok) {
      ++counters_.disallow_messages;
    } else {
      ++counters_.refused_disallows;
    }
  }
  allowed_ = false;
  bring_up_hold_ = false;
  smu_ = nullptr;
}

GfxOffStatus AmdNavi4xGfxOff::disallow() {
  kernel::ScopedMutex guard(lock_);
  if (holds_ == 0xFFFFFFFFu) [[unlikely]] return GfxOffStatus::kRefused;
  if (smu_ && allowed_) {
    if (smu_->set_gfxoff(false) != amd_fw::SmuStatus::Ok) [[unlikely]] {
      ++counters_.refused_disallows;
      return GfxOffStatus::kRefused;
    }
    ++counters_.disallow_messages;
    allowed_ = false;
  }
  ++holds_;
  return GfxOffStatus::kOk;
}

void AmdNavi4xGfxOff::allow() {
  kernel::ScopedMutex guard(lock_);
  if (holds_ == 0) [[unlikely]] return;
  --holds_;
  if (holds_ == 0 && smu_ && !bring_up_hold_ && !allowed_) send_allow_locked();
}

bool AmdNavi4xGfxOff::attached() const {
  kernel::ScopedMutex guard(lock_);
  return smu_ != nullptr;
}

bool AmdNavi4xGfxOff::allowed() const {
  kernel::ScopedMutex guard(lock_);
  return allowed_;
}

uint32_t AmdNavi4xGfxOff::holds() const {
  kernel::ScopedMutex guard(lock_);
  return holds_;
}

AmdNavi4xGfxOff::Counters AmdNavi4xGfxOff::counters() const {
  kernel::ScopedMutex guard(lock_);
  return counters_;
}

}  // namespace hardware::amd_navi4x

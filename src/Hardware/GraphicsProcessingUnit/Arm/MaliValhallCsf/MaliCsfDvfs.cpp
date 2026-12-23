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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDvfs.hpp"

namespace hardware::mali_csf {

Status MaliCsfDvfs::set_table(ArrayView<const OperatingPoint> table, uint64_t current_hz) {
  if (table.empty() || table.size() > kMaxOperatingPoints) [[unlikely]] return Status::InvalidArgument;
  uint64_t previous = 0;
  for (const OperatingPoint& p : table) {
    if (p.hertz <= previous) [[unlikely]] return Status::InvalidArgument;   // (zero, or not strictly ascending)
    previous = p.hertz;
  }
  kernel::ScopedMutex guard(mutex_);
  points_ = 0;
  for (const OperatingPoint& p : table) table_[points_++] = p;
  current_hz_ = current_hz;
  restart_window(time_.now_us());
  return Status::Ok;
}

void MaliCsfDvfs::restart_window(uint64_t now) {
  window_start_ = now;
  busy_since_ = now;
  busy_accumulated_ = 0;
}

void MaliCsfDvfs::set_busy(bool busy) {
  kernel::ScopedMutex guard(mutex_);
  if (busy == busy_) return;
  const uint64_t now = time_.now_us();
  if (busy_ && !suspended_) busy_accumulated_ += now - busy_since_;
  busy_since_ = now;
  busy_ = busy;
}

uint64_t MaliCsfDvfs::next_poll_us() {
  kernel::ScopedMutex guard(mutex_);
  if (points_ == 0 || !control_ || suspended_) return 0;
  return window_start_ + kDvfsPeriodUs;
}

Status MaliCsfDvfs::poll() {
  kernel::ScopedMutex guard(mutex_);
  if (points_ == 0 || !control_) [[unlikely]] return Status::Unsupported;
  if (suspended_) return Status::Ok;
  const uint64_t now = time_.now_us();
  const uint64_t total = now - window_start_;
  if (total < kDvfsPeriodUs) return Status::Ok;
  uint64_t busy = busy_accumulated_ + (busy_ ? now - busy_since_ : 0);
  busy = busy < total ? busy : total;
  last_load_ = static_cast<uint32_t>(busy * 100 / total);
  restart_window(now);
  const uint64_t max_hz = table_[points_ - 1].hertz;
  const uint64_t target = ondemand_target(busy, total, current_hz_, max_hz);
  // The lowest point at or above the target (the highest when none is).
  uint32_t pick = points_ - 1;
  for (uint32_t i = 0; i < points_; ++i) {
    if (table_[i].hertz >= target) {
      pick = i;
      break;
    }
  }
  const OperatingPoint& point = table_[pick];
  if (point.hertz == current_hz_) return Status::Ok;
  const driver::ResourceStatus set = control_->set_operating_point(device_, point.hertz, point.microvolts);
  if (set != driver::ResourceStatus::Ok) [[unlikely]] return set == driver::ResourceStatus::Unsupported ? Status::Unsupported : Status::NoPower;
  current_hz_ = point.hertz;
  ++changes_;
  return Status::Ok;
}

void MaliCsfDvfs::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (suspended_) return;
  const uint64_t now = time_.now_us();
  if (busy_) busy_accumulated_ += now - busy_since_;
  suspended_ = true;
}

void MaliCsfDvfs::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!suspended_) return;
  suspended_ = false;
  restart_window(time_.now_us());
}

uint64_t MaliCsfDvfs::current_hz() {
  kernel::ScopedMutex guard(mutex_);
  return current_hz_;
}

uint32_t MaliCsfDvfs::last_load_percent() {
  kernel::ScopedMutex guard(mutex_);
  return last_load_;
}

uint32_t MaliCsfDvfs::changes() {
  kernel::ScopedMutex guard(mutex_);
  return changes_;
}

}  // namespace hardware::mali_csf

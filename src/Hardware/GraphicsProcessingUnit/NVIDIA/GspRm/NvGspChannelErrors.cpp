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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChannelErrors.hpp"

namespace hardware::nv_gsp {

bool NvGspChannelTable::add(uint32_t handle, uint32_t engine_type, uint32_t chid) {
  if (handle == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (entries_.count() >= kMaxEntries) [[unlikely]] return false;
  for (const Entry& entry : entries_.view()) {
    if (entry.handle == handle || (entry.engine_type == engine_type && entry.chid == chid)) [[unlikely]] return false;
  }
  Entry entry;
  entry.handle = handle;
  entry.engine_type = engine_type;
  entry.chid = chid;
  return entries_.push_back(entry);
}

bool NvGspChannelTable::remove(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t i = 0; i < entries_.count(); ++i) {
    if (entries_[i].handle == handle) return entries_.remove_at(i);
  }
  return false;
}

void NvGspChannelTable::clear() {
  kernel::ScopedMutex guard(mutex_);
  entries_.clear();
}

bool NvGspChannelTable::mark_dead(const NvGspRcTriggered& rc, uint32_t* handle) {
  *handle = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    for (Entry& entry : entries_.view()) {
      if (entry.engine_type == rc.engine_type && entry.chid == rc.chid) {
        entry.dead = true;
        *handle = entry.handle;
        return true;
      }
    }
  }
  __atomic_add_fetch(&unmatched_, 1, __ATOMIC_RELAXED);
  return false;
}

bool NvGspChannelTable::dead(uint32_t handle) const {
  kernel::ScopedMutex guard(mutex_);
  for (const Entry& entry : entries_.view()) {
    if (entry.handle == handle) return entry.dead;
  }
  return false;
}

uint64_t NvGspChannelTable::count() const {
  kernel::ScopedMutex guard(mutex_);
  return entries_.count();
}

uint64_t NvGspChannelTable::dead_count() const {
  kernel::ScopedMutex guard(mutex_);
  uint64_t dead = 0;
  for (const Entry& entry : entries_.view()) dead += entry.dead;
  return dead;
}

bool NvGspChannelTable::collect_dead() {
  scratch_.clear();
  kernel::ScopedMutex guard(mutex_);
  if (!scratch_.reserve(entries_.count())) [[unlikely]] return false;
  for (const Entry& entry : entries_.view()) {
    if (entry.dead) (void)scratch_.push_back(entry.handle);
  }
  return true;
}

}  // namespace hardware::nv_gsp

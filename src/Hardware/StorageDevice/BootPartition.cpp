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

#include "Hardware/StorageDevice/BootPartition.hpp"

namespace hardware {

namespace {
Guid g_partition;
bool g_known = false;
}  // namespace

void set_boot_partition(const Guid& partition) {
  g_partition = partition;
  __atomic_store_n(&g_known, !partition.is_zero(), __ATOMIC_RELEASE);
}

bool boot_partition(Guid* out) {
  if (!__atomic_load_n(&g_known, __ATOMIC_ACQUIRE)) return false;
  *out = g_partition;
  return true;
}

}  // namespace hardware

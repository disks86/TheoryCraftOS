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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardL2Cache.hpp"

namespace hardware::mali_utgard {

L2CacheSize decode_l2_size(uint32_t size) {
  const auto power = [](uint32_t field) -> uint64_t { return field < 32 ? uint64_t{1} << field : 0; };
  L2CacheSize out;
  out.bus_width_bits = static_cast<uint32_t>(power(size >> 24 & 0xFF));
  out.cache_bytes = power(size >> 16 & 0xFF);
  out.associativity = static_cast<uint32_t>(power(size >> 8 & 0xFF));
  out.line_bytes = static_cast<uint32_t>(power(size & 0xFF));
  return out;
}

bool MaliUtgardL2Cache::wait_idle() {
  return l2_.poll32(reg::kL2Status, reg::kL2StatusCommandBusy, 0, time_, kBusyTimeoutUs, kBusyIntervalUs);
}

MaliUtgardL2Cache::Status MaliUtgardL2Cache::initialize() {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  l2_.write32(reg::kL2Enable, kEnable);
  l2_.write32(reg::kL2MaxReads, kMaxReads);
  return Status::Ok;
}

MaliUtgardL2Cache::Status MaliUtgardL2Cache::flush() {
  if (!wait_idle()) [[unlikely]] return Status::Timeout;
  l2_.write32(reg::kL2Command, reg::kL2CommandClearAll);
  if (!wait_idle()) [[unlikely]] return Status::Timeout;
  return Status::Ok;
}

MaliUtgardL2Cache::Status MaliUtgardL2Cache::invalidate_pages(ArrayView<const uint32_t> physical_pages) {
  if (physical_pages.empty()) return Status::Ok;
  if (physical_pages.size() > kMaxPageClears) return flush();
  for (const uint32_t page : physical_pages) {
    if (!wait_idle()) [[unlikely]] return Status::Timeout;
    l2_.write32(reg::kL2ClearPage, page & ~uint32_t{0xFFF});
  }
  if (!wait_idle()) [[unlikely]] return Status::Timeout;
  return Status::Ok;
}

}  // namespace hardware::mali_utgard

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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

bool needs_dummy_read_writes(Xe2Platform platform, uint8_t media_revision) {
  const bool ptl = platform == Xe2Platform::PantherLake || platform == Xe2Platform::WildcatLake;
  return platform == Xe2Platform::LunarLake || (ptl && media_revision < kStepB0);
}

uint64_t IntelXe2Mmio::read(uint64_t offset, uint8_t bytes) {
  if (dummy_writes()) {
    for (uint32_t i = 0; i < kDummyWrites; ++i) bar0_.write(kDummyRegister, 4, 0);
  }
  return bar0_.read(offset, bytes);
}

Read64Result IntelXe2Mmio::read64_halves(uint64_t offset) {
  Read64Result result;
  uint32_t upper = read32(offset + 4);
  uint32_t lower = 0;
  for (uint32_t attempt = 0; attempt < kRead64Tries; ++attempt) {
    const uint32_t first = upper;
    lower = read32(offset);
    upper = read32(offset + 4);
    if (upper == first) {
      result.consistent = true;
      break;
    }
  }
  result.value = (uint64_t{upper} << 32) | lower;
  return result;
}

bool IntelXe2Mmio::wait(uint64_t offset, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
                        uint64_t max_step_us, uint32_t* last) {
  const uint64_t start = time.now_us();
  uint64_t step = kPollFirstStepUs;
  uint32_t value = read32(offset);
  while ((value & mask) != expected) {
    const uint64_t elapsed = time.now_us() - start;
    if (elapsed >= timeout_us) {
      value = read32(offset);   // 6.1: one last read before the wait is declared failed
      if (last != nullptr) *last = value;
      return (value & mask) == expected;
    }
    const uint64_t left = timeout_us - elapsed;
    uint64_t wait_us = step < max_step_us ? step : max_step_us;
    wait_us = wait_us < left ? wait_us : left;
    time.delay_us(wait_us);
    step = step < kPollMaxStepUs ? step * 2 : kPollMaxStepUs;
    value = read32(offset);
  }
  if (last != nullptr) *last = value;
  return true;
}

bool IntelXe2Mmio::wait_for(uint64_t offset, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
                            uint32_t* last) {
  return wait(offset, mask, expected, time, timeout_us, kPollMaxStepUs, last);
}

bool IntelXe2Mmio::wait_for_atomic(uint64_t offset, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
                                   uint32_t* last) {
  return wait(offset, mask, expected, time, timeout_us, kPollAtomicMaxStepUs, last);
}

}  // namespace hardware::intel_xe2

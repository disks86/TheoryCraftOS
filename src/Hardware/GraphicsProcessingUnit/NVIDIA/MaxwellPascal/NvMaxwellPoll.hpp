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

// The one register wait of the unit: (value & mask) == expected, with the dead-GPU and PRI-error values ending the wait at once instead of
// running out the timeout (section 6). Every poll of the document is a 2 s wait unless it says otherwise (6); the interval follows the
// status file's decision: 10 us for waits up to 20 ms, 100 us for the 2 s waits.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint64_t kNvMaxwellPollTimeoutUs = 2'000'000;
inline constexpr uint64_t kNvMaxwellPollIntervalUs = 100;
inline constexpr uint64_t kNvMaxwellShortPollIntervalUs = 10;

[[nodiscard]] inline NvMaxwellStatus nvmaxwell_poll(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t offset, uint32_t mask,
                                                    uint32_t expected, uint64_t timeout_us = kNvMaxwellPollTimeoutUs,
                                                    uint64_t interval_us = kNvMaxwellPollIntervalUs, uint32_t* last = nullptr) {
  uint32_t value = 0;
  NvMaxwellStatus bad = NvMaxwellStatus::Ok;
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, interval_us, [&] {
    value = bar0.read32(offset);
    bad = nvmaxwell_check_read(value);
    return bad != NvMaxwellStatus::Ok || (value & mask) == expected;
  });
  if (last) *last = value;
  if (bad != NvMaxwellStatus::Ok) [[unlikely]] return bad;
  if (!done) [[unlikely]] return NvMaxwellStatus::Timeout;
  return NvMaxwellStatus::Ok;
}

// A read-modify-write whose old value tells whether the GPU is still there. A register may hold all-ones legitimately, so an all-ones old
// value counts as a lost device only when PMC_BOOT_0 (which never reads all-ones on a live chip) reads all-ones too.
[[nodiscard]] inline NvMaxwellStatus nvmaxwell_update(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t mask, uint32_t value,
                                                      uint32_t* old = nullptr) {
  const uint32_t before = bar0.update32(offset, mask, value);
  if (old) *old = before;
  if (nvmaxwell_is_dead(before) && nvmaxwell_is_dead(bar0.read32(0x000000))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell

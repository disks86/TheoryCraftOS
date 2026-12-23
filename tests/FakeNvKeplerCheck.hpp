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

// What every NvKepler host test shares: the CHECK macro, the end-of-test report, a chip description by chipset number and a BAR0
// register model of the 16 MiB window.
#pragma once
#include <stdio.h>
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "RegisterModel.hpp"

namespace nvktest {

inline int g_failed = 0;

inline int report(const char* name) {
  if (g_failed == 0) {
    printf("%s: all passed\n", name);
    return 0;
  }
  printf("%s: %d failed\n", name, g_failed);
  return 1;
}

inline hardware::nv_kepler::NvKeplerChip chip(uint16_t chipset) {
  hardware::nv_kepler::NvKeplerChip c;
  if (!hardware::nv_kepler::nv_kepler_describe(chipset, &c)) {
    printf("test set-up: chipset 0x%x unknown\n", chipset);
    ++g_failed;
  }
  return c;
}

inline constexpr uint64_t kBar0Bytes = 16u << 20;

// The writes of `model` from index `from` on, as (offset, value) pairs, printed on failure.
inline void dump_from(const drivertest::RegisterModel& model, uint64_t from) {
  const auto all = model.writes();
  for (uint64_t i = from; i < all.size(); ++i) printf("  w 0x%06llx 0x%08llx\n", (unsigned long long)all[i].offset, (unsigned long long)all[i].value);
}

}  // namespace nvktest

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      ++nvktest::g_failed;                                              \
    }                                                                   \
  } while (0)

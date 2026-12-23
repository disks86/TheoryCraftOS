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

// What every Nv50 host test shares: the CHECK macro, the end-of-test report, a chip description by chipset number, and the list of
// every chipset of table 1.1 of docs/Hardware/Nvidia/NV50Tesla.md.
#pragma once
#include <stdio.h>
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"

namespace nv50test {

inline int g_failed = 0;

inline int report(const char* name) {
  if (g_failed == 0) {
    printf("%s: all passed\n", name);
    return 0;
  }
  printf("%s: %d failed\n", name, g_failed);
  return 1;
}

inline hardware::nv_nv50::Nv50Chip chip(uint16_t chipset) {
  hardware::nv_nv50::Nv50Chip c;
  if (!hardware::nv_nv50::nv50_describe_chip(chipset, &c)) {
    printf("test set-up: chipset 0x%x unknown\n", chipset);
    ++g_failed;
  }
  return c;
}

inline constexpr uint16_t kChipsets[] = {0x50, 0x84, 0x86, 0x92, 0x94, 0x96, 0x98, 0xa0, 0xa3, 0xa5, 0xa8, 0xaa, 0xac, 0xaf};

}  // namespace nv50test

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      ++nv50test::g_failed;                                             \
    }                                                                   \
  } while (0)
